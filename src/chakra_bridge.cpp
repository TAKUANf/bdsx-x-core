#include "chakra_bridge.h"
#include "handle_table.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace bdsx {

namespace {

using JsNativeFn = uint64_t (*)(uint64_t callee, bool is_construct, uint64_t* args, uint16_t argc, void* state);

struct CreatedFuncData {
    JsNativeFn fn;
    void* state;
};

// Pure-POD SEH wrapper (no C++ objects with destructors allowed in a __try function under /EHsc).
static void seh_invoke_native(JsNativeFn fn,
                              uint64_t callee,
                              bool is_construct,
                              uint64_t* args,
                              uint16_t argc,
                              void* state,
                              uint64_t* out_ret,
                              SehFaultInfo* out_fault) noexcept {
    __try {
        *out_ret = fn(callee, is_construct, args, argc, state);
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
        *out_ret = kHandleUndefined;
    }
}

void created_func_finalizer(napi_env /*env*/, void* data, void* /*hint*/) {
    delete static_cast<CreatedFuncData*>(data);
}

// Borrow a depth-indexed reusable NativePointer for transient C stackptr wrappers
// (eliminates per-call napi_new_instance / napi_wrap / V8 finalizer churn).
static napi_value borrow_temp_stackptr(napi_env env, AddonState* state, void* addr) {
    size_t idx = state->stackptr_pool_depth;
    if (idx >= state->stackptr_pool.size()) {
        napi_value fresh = make_native_pointer(env, addr);
        if (!fresh) return nullptr;
        PointerObject* native = unwrap_pointer(env, fresh);
        napi_ref ref = nullptr;
        if (napi_create_reference(env, fresh, 1, &ref) != napi_ok || !ref) return fresh;
        state->stackptr_pool.push_back({ref, native});
        state->stackptr_pool_depth = idx + 1;
        return fresh;
    }
    TempStackPtr& slot = state->stackptr_pool[idx];
    if (slot.native_obj) {
        slot.native_obj->address = static_cast<uint8_t*>(addr);
    }
    napi_value val = nullptr;
    if (napi_get_reference_value(env, slot.js_ref, &val) != napi_ok || !val) {
        return make_native_pointer(env, addr);
    }
    state->stackptr_pool_depth = idx + 1;
    return val;
}

class StackPtrPoolGuard {
public:
    explicit StackPtrPoolGuard(AddonState* state) noexcept
        : state_(state), mark_(state->stackptr_pool_depth) {}
    ~StackPtrPoolGuard() noexcept {
        for (size_t i = mark_; i < state_->stackptr_pool_depth && i < state_->stackptr_pool.size(); ++i) {
            if (state_->stackptr_pool[i].native_obj) {
                state_->stackptr_pool[i].native_obj->address = nullptr;
            }
        }
        state_->stackptr_pool_depth = mark_;
    }
    StackPtrPoolGuard(const StackPtrPoolGuard&) = delete;
    StackPtrPoolGuard& operator=(const StackPtrPoolGuard&) = delete;

private:
    AddonState* state_;
    size_t mark_;
};

napi_value created_func_trampoline(napi_env env, napi_callback_info info) {
    AddonState* state = g_state;
    if (!state || !state->handles) {
        return throw_error(env, "bdsx_core is shut down");
    }

    // Fast single-call napi_get_cb_info for <= 16 arguments (callNativeFunction passes 4 args!)
    napi_value stack_argv[16];
    uint64_t stack_handles[17];
    std::vector<napi_value> heap_argv;
    std::vector<uint64_t> heap_handles;

    size_t argc = 16;
    napi_value this_arg = nullptr;
    void* raw_data = nullptr;
    napi_get_cb_info(env, info, &argc, stack_argv, &this_arg, &raw_data);

    auto* data = static_cast<CreatedFuncData*>(raw_data);
    if (!data || !data->fn) {
        return throw_error(env, "null native function");
    }

    napi_value* argv_ptr = stack_argv;
    uint64_t* handle_ptr = stack_handles;
    if (argc > 16) {
        heap_argv.resize(argc);
        heap_handles.resize(argc + 1);
        argv_ptr = heap_argv.data();
        handle_ptr = heap_handles.data();
        napi_get_cb_info(env, info, &argc, argv_ptr, &this_arg, nullptr);
    }

    napi_value new_target = nullptr;
    napi_get_new_target(env, info, &new_target);
    bool is_construct = (new_target != nullptr);

    FrameHandleGuard frame_guard(state->handles.get());
    StackPtrPoolGuard pool_guard(state);

    // Build [this, arg0, arg1, ...] as zero-overhead frame-local handles.
    handle_ptr[0] = state->handles->push_frame(this_arg);
    for (size_t i = 0; i < argc; ++i) {
        handle_ptr[i + 1] = state->handles->push_frame(argv_ptr[i]);
    }

    uint64_t ret_handle = kHandleUndefined;
    SehFaultInfo fault{};

    bool prev_js_err = state->trampoline_js_error;
    state->trampoline_js_error = false;
    state->js_entry_depth++;
    state->in_trampoline_depth++;
    seh_invoke_native(data->fn,
                      0,
                      is_construct,
                      handle_ptr,
                      static_cast<uint16_t>(argc + 1),
                      data->state,
                      &ret_handle,
                      &fault);
    state->in_trampoline_depth--;
    state->js_entry_depth--;
    bool had_js_err = state->trampoline_js_error;
    state->trampoline_js_error = prev_js_err;

    if (fault.faulted) {
        // Clear any pending JS exception before throwing the RuntimeError
        bool pending = false;
        if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
            napi_value ignored = nullptr;
            napi_get_and_clear_last_exception(env, &ignored);
        }
        napi_value err_obj = build_runtime_error_from_fault(env, fault);
        if (err_obj) {
            napi_throw(env, err_obj);
        } else {
            throw_error(env, "Native access violation");
        }
        return nullptr;
    }

    // If a JS callback inside callNativeFunction threw, leave the pending exception for V8.
    if (had_js_err) {
        bool pending = false;
        if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
            return nullptr;
        }
    }

    napi_value ret_val = state->handles->resolve(env, ret_handle);
    if (!ret_val) {
        napi_get_undefined(env, &ret_val);
    }
    return ret_val;
}

// ============================================================================
// Direct Node-API JS -> native caller (eliminates closure allocation and
// nested writer/reader JS<->C++ round-trips for standard primitive/pointer
// makefunc.js signatures while preserving SEH RuntimeError & type checks).
// ============================================================================

enum DirectKind : uint32_t {
    kDirectVoid = 0,
    kDirectBool = 1,
    kDirectInt8 = 2,
    kDirectUint8 = 3,
    kDirectInt16 = 4,
    kDirectUint16 = 5,
    kDirectInt32 = 6,
    kDirectUint32 = 7,
    kDirectInt64Float = 8,
    kDirectUint64Float = 9,
    kDirectFloat32 = 10,
    kDirectFloat64 = 11,
    kDirectPointer = 12,
};

constexpr uint32_t kMaxDirectNativeArgs = 8;

struct DirectFuncData {
    void* fn_addr = nullptr;
    uint8_t ret_kind = kDirectVoid;
    uint8_t param_count = 0; // JS params (excluding optional `this`)
    bool has_this = false;
    bool ret_ctor_is_native = false;
    bool ret_ctor_is_static = false;
    bool ret_ctor_is_void = false;
    uint8_t param_kinds[kMaxDirectNativeArgs] = {};
    napi_ref ret_ctor_ref = nullptr;
};

using DirectFn0Void = void (*)();
using DirectFn4Gp = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t);
using DirectFn8Gp = uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t,
                                 uint64_t, uint64_t, uint64_t, uint64_t);
using DirectFn4F32 = float (*)(uint64_t, uint64_t, uint64_t, uint64_t);
using DirectFn8F32 = float (*)(uint64_t, uint64_t, uint64_t, uint64_t,
                               uint64_t, uint64_t, uint64_t, uint64_t);
using DirectFn4F64 = double (*)(uint64_t, uint64_t, uint64_t, uint64_t);
using DirectFn8F64 = double (*)(uint64_t, uint64_t, uint64_t, uint64_t,
                                uint64_t, uint64_t, uint64_t, uint64_t);

static void seh_invoke_direct_0_void(DirectFn0Void fn, SehFaultInfo* out_fault) noexcept {
    __try {
        fn();
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
    }
}

static void seh_invoke_direct_4_gp(DirectFn4Gp fn,
                                   uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                   uint64_t* out_ret, SehFaultInfo* out_fault) noexcept {
    __try {
        *out_ret = fn(a0, a1, a2, a3);
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
        *out_ret = 0;
    }
}

static void seh_invoke_direct_8_gp(DirectFn8Gp fn,
                                   const uint64_t* a,
                                   uint64_t* out_ret, SehFaultInfo* out_fault) noexcept {
    __try {
        *out_ret = fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
        *out_ret = 0;
    }
}

static void seh_invoke_direct_4_f32(DirectFn4F32 fn,
                                    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                    float* out_ret, SehFaultInfo* out_fault) noexcept {
    __try {
        *out_ret = fn(a0, a1, a2, a3);
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
        *out_ret = 0.0f;
    }
}

static void seh_invoke_direct_8_f32(DirectFn8F32 fn,
                                    const uint64_t* a,
                                    float* out_ret, SehFaultInfo* out_fault) noexcept {
    __try {
        *out_ret = fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
        *out_ret = 0.0f;
    }
}

static void seh_invoke_direct_4_f64(DirectFn4F64 fn,
                                    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3,
                                    double* out_ret, SehFaultInfo* out_fault) noexcept {
    __try {
        *out_ret = fn(a0, a1, a2, a3);
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
        *out_ret = 0.0;
    }
}

static void seh_invoke_direct_8_f64(DirectFn8F64 fn,
                                    const uint64_t* a,
                                    double* out_ret, SehFaultInfo* out_fault) noexcept {
    __try {
        *out_ret = fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7]);
        out_fault->faulted = false;
    } __except (seh_capture_filter_impl(GetExceptionInformation(), out_fault)) {
        out_fault->faulted = true;
        *out_ret = 0.0;
    }
}

static const char* direct_kind_name(uint8_t kind) noexcept {
    switch (kind) {
        case kDirectVoid: return "void_t";
        case kDirectBool: return "bool_t";
        case kDirectInt8: return "int8_t";
        case kDirectUint8: return "uint8_t";
        case kDirectInt16: return "int16_t";
        case kDirectUint16: return "uint16_t";
        case kDirectInt32: return "int32_t";
        case kDirectUint32: return "uint32_t";
        case kDirectInt64Float: return "int64_as_float_t";
        case kDirectUint64Float: return "uint64_as_float_t";
        case kDirectFloat32: return "float32_t";
        case kDirectFloat64: return "float64_t";
        case kDirectPointer: return "VoidPointer";
        default: return "unknown";
    }
}

static __declspec(noinline) napi_value throw_direct_param_error(napi_env env, uint32_t idx, uint8_t kind) {
    char msg[128];
    std::snprintf(msg, sizeof(msg), "unexpected parameter type (arg%u, expected=%s)", idx, direct_kind_name(kind));
    return throw_type_error(env, msg);
}

static __declspec(noinline) napi_value throw_direct_seh_fault(napi_env env, const SehFaultInfo& fault) {
    bool pending = false;
    if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
        napi_value ignored = nullptr;
        napi_get_and_clear_last_exception(env, &ignored);
    }
    napi_value err_obj = build_runtime_error_from_fault(env, fault);
    if (err_obj) {
        napi_throw(env, err_obj);
    } else {
        throw_error(env, "Native access violation");
    }
    return nullptr;
}

void direct_func_finalizer(napi_env env, void* raw, void* /*hint*/) {
    auto* data = static_cast<DirectFuncData*>(raw);
    if (!data) return;
    if (data->ret_ctor_ref) {
        napi_delete_reference(env, data->ret_ctor_ref);
        data->ret_ctor_ref = nullptr;
    }
    delete data;
}

// Fast path for 0-arg void native functions: 1 single Node-API call total!
napi_value direct_call_0_void(napi_env env, napi_callback_info info) {
    void* raw_data = nullptr;
    napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &raw_data);
    auto* data = static_cast<DirectFuncData*>(raw_data);
    AddonState* state = g_state;
    if (!state || !data) {
        return throw_error(env, "bdsx_core is shut down");
    }

    SehFaultInfo fault{};
    state->js_entry_depth++;
    seh_invoke_direct_0_void(reinterpret_cast<DirectFn0Void>(data->fn_addr), &fault);
    state->js_entry_depth--;

    if (fault.faulted) {
        return throw_direct_seh_fault(env, fault);
    }
    return nullptr;
}

// General fast path for 0..8 GP/pointer native args (including optional `this`)
// returning void, scalar integer/bool/float, or VoidPointer subclass.
napi_value direct_call_gp(napi_env env, napi_callback_info info) {
    size_t argc = kMaxDirectNativeArgs;
    napi_value argv[kMaxDirectNativeArgs];
    napi_value this_arg = nullptr;
    void* raw_data = nullptr;
    napi_get_cb_info(env, info, &argc, argv, &this_arg, &raw_data);

    auto* data = static_cast<DirectFuncData*>(raw_data);
    AddonState* state = g_state;
    if (!state || !data) {
        return throw_error(env, "bdsx_core is shut down");
    }

    uint64_t native_args[kMaxDirectNativeArgs] = {};
    uint32_t slot_base = 0;
    if (data->has_this) {
        PointerObject* self_ptr = unwrap_pointer(env, this_arg);
        native_args[0] = self_ptr ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(self_ptr->address)) : 0ULL;
        slot_base = 1;
    }

    const uint32_t n_js = data->param_count;
    for (uint32_t i = 0; i < n_js; ++i) {
        const uint8_t kind = data->param_kinds[i];
        const napi_value arg = (i < argc) ? argv[i] : nullptr;
        uint64_t val = 0;
        switch (kind) {
            case kDirectInt8:
            case kDirectUint8:
            case kDirectInt16:
            case kDirectUint16:
            case kDirectInt32:
            case kDirectUint32: {
                int32_t iv = 0;
                if (!arg || napi_get_value_int32(env, arg, &iv) != napi_ok) {
                    return throw_direct_param_error(env, i, kind);
                }
                val = static_cast<uint64_t>(static_cast<uint32_t>(iv));
                break;
            }
            case kDirectBool: {
                bool bv = false;
                if (arg && napi_get_value_bool(env, arg, &bv) != napi_ok) {
                    napi_valuetype t = napi_undefined;
                    if (napi_typeof(env, arg, &t) != napi_ok || t != napi_undefined) {
                        return throw_direct_param_error(env, i, kind);
                    }
                    bv = false;
                }
                val = bv ? 1ULL : 0ULL;
                break;
            }
            case kDirectInt64Float: {
                double dv = 0.0;
                if (!arg || napi_get_value_double(env, arg, &dv) != napi_ok) {
                    return throw_direct_param_error(env, i, kind);
                }
                val = static_cast<uint64_t>(double_to_int64_explicit(dv));
                break;
            }
            case kDirectUint64Float: {
                double dv = 0.0;
                if (!arg || napi_get_value_double(env, arg, &dv) != napi_ok) {
                    return throw_direct_param_error(env, i, kind);
                }
                val = double_to_uint64_explicit(dv);
                break;
            }
            case kDirectPointer: {
                if (!arg) {
                    val = 0;
                } else if (PointerObject* p = unwrap_pointer(env, arg)) {
                    val = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p->address));
                } else {
                    napi_valuetype t = napi_undefined;
                    if (napi_typeof(env, arg, &t) != napi_ok || (t != napi_null && t != napi_undefined)) {
                        return throw_direct_param_error(env, i, kind);
                    }
                    val = 0;
                }
                break;
            }
            default:
                return throw_error(env, "Unsupported direct native parameter kind");
        }
        native_args[slot_base + i] = val;
    }

    const uint32_t total_native_args = slot_base + n_js;
    const uint8_t ret_kind = data->ret_kind;
    SehFaultInfo fault{};
    uint64_t ret_u64 = 0;
    float ret_f32 = 0.0f;
    double ret_f64 = 0.0;

    state->js_entry_depth++;
    if (ret_kind == kDirectFloat32) {
        if (total_native_args <= 4) {
            seh_invoke_direct_4_f32(reinterpret_cast<DirectFn4F32>(data->fn_addr),
                                    native_args[0], native_args[1], native_args[2], native_args[3],
                                    &ret_f32, &fault);
        } else {
            seh_invoke_direct_8_f32(reinterpret_cast<DirectFn8F32>(data->fn_addr),
                                    native_args, &ret_f32, &fault);
        }
    } else if (ret_kind == kDirectFloat64) {
        if (total_native_args <= 4) {
            seh_invoke_direct_4_f64(reinterpret_cast<DirectFn4F64>(data->fn_addr),
                                    native_args[0], native_args[1], native_args[2], native_args[3],
                                    &ret_f64, &fault);
        } else {
            seh_invoke_direct_8_f64(reinterpret_cast<DirectFn8F64>(data->fn_addr),
                                    native_args, &ret_f64, &fault);
        }
    } else {
        if (total_native_args <= 4) {
            seh_invoke_direct_4_gp(reinterpret_cast<DirectFn4Gp>(data->fn_addr),
                                   native_args[0], native_args[1], native_args[2], native_args[3],
                                   &ret_u64, &fault);
        } else {
            seh_invoke_direct_8_gp(reinterpret_cast<DirectFn8Gp>(data->fn_addr),
                                   native_args, &ret_u64, &fault);
        }
    }
    state->js_entry_depth--;

    if (fault.faulted) {
        return throw_direct_seh_fault(env, fault);
    }

    napi_value out = nullptr;
    switch (ret_kind) {
        case kDirectVoid:
            return nullptr;
        case kDirectBool:
            napi_get_boolean(env, (ret_u64 & 0xFFu) != 0, &out);
            return out;
        case kDirectInt8:
            napi_create_int32(env, static_cast<int8_t>(ret_u64), &out);
            return out;
        case kDirectUint8:
            napi_create_uint32(env, static_cast<uint8_t>(ret_u64), &out);
            return out;
        case kDirectInt16:
            napi_create_int32(env, static_cast<int16_t>(ret_u64), &out);
            return out;
        case kDirectUint16:
            napi_create_uint32(env, static_cast<uint16_t>(ret_u64), &out);
            return out;
        case kDirectInt32:
            napi_create_int32(env, static_cast<int32_t>(ret_u64), &out);
            return out;
        case kDirectUint32:
            napi_create_uint32(env, static_cast<uint32_t>(ret_u64), &out);
            return out;
        case kDirectInt64Float:
            napi_create_double(env, static_cast<double>(static_cast<int64_t>(ret_u64)), &out);
            return out;
        case kDirectUint64Float:
            napi_create_double(env, static_cast<double>(ret_u64), &out);
            return out;
        case kDirectFloat32:
            napi_create_double(env, static_cast<double>(ret_f32), &out);
            return out;
        case kDirectFloat64:
            napi_create_double(env, ret_f64, &out);
            return out;
        case kDirectPointer: {
            if (ret_u64 == 0) {
                napi_get_null(env, &out);
                return out;
            }
            const void* ptr = reinterpret_cast<const void*>(static_cast<uintptr_t>(ret_u64));
            if (data->ret_ctor_is_native) return make_native_pointer(env, ptr);
            if (data->ret_ctor_is_static) return make_static_pointer(env, ptr);
            if (data->ret_ctor_is_void) return make_void_pointer(env, ptr);
            if (data->ret_ctor_ref) {
                napi_value ctor = nullptr;
                if (napi_get_reference_value(env, data->ret_ctor_ref, &ctor) == napi_ok && ctor) {
                    return make_pointer_as_ctor(env, ctor, ptr);
                }
            }
            return make_native_pointer(env, ptr);
        }
        default:
            return nullptr;
    }
}

// createDirectNativeFunction(fnPtr, retKind, paramKindsArray, hasThis, retCtor?, name?)
napi_value cb_create_direct_native_function(napi_env env, napi_callback_info info) {
    size_t argc = 6;
    napi_value argv[6] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

    if (argc < 4) {
        return throw_type_error(env, "createDirectNativeFunction requires at least 4 arguments");
    }
    PointerObject* fnptr = unwrap_pointer(env, argv[0]);
    if (!fnptr) {
        return throw_type_error(env, "fnPtr must be VoidPointer");
    }
    uint32_t ret_kind = kDirectVoid;
    if (napi_get_value_uint32(env, argv[1], &ret_kind) != napi_ok || ret_kind > kDirectPointer) {
        return throw_type_error(env, "Invalid return kind");
    }
    bool is_arr = false;
    if (napi_is_array(env, argv[2], &is_arr) != napi_ok || !is_arr) {
        return throw_type_error(env, "paramKinds must be an array");
    }
    uint32_t param_count = 0;
    if (napi_get_array_length(env, argv[2], &param_count) != napi_ok) {
        return throw_type_error(env, "Failed to read paramKinds length");
    }
    bool has_this = false;
    if (napi_get_value_bool(env, argv[3], &has_this) != napi_ok) {
        return throw_type_error(env, "hasThis must be a boolean");
    }
    const uint32_t total_native_args = param_count + (has_this ? 1u : 0u);
    if (total_native_args > kMaxDirectNativeArgs) {
        return throw_range_error(env, "Too many parameters for direct native function");
    }

    auto* data = new DirectFuncData{};
    data->fn_addr = fnptr->address;
    data->ret_kind = static_cast<uint8_t>(ret_kind);
    data->param_count = static_cast<uint8_t>(param_count);
    data->has_this = has_this;

    for (uint32_t i = 0; i < param_count; ++i) {
        napi_value elem = nullptr;
        uint32_t pk = 0;
        if (napi_get_element(env, argv[2], i, &elem) != napi_ok ||
            napi_get_value_uint32(env, elem, &pk) != napi_ok ||
            pk == kDirectVoid || pk == kDirectFloat32 || pk == kDirectFloat64 || pk > kDirectPointer) {
            delete data;
            return throw_type_error(env, "Unsupported direct parameter kind");
        }
        data->param_kinds[i] = static_cast<uint8_t>(pk);
    }

    if (ret_kind == kDirectPointer && argc >= 5 && argv[4]) {
        napi_valuetype t = napi_undefined;
        if (napi_typeof(env, argv[4], &t) == napi_ok && t == napi_function) {
            AddonState* state = g_state;
            auto matches_ref = [&](napi_ref ref) -> bool {
                if (!ref) return false;
                napi_value c = nullptr;
                bool eq = false;
                return napi_get_reference_value(env, ref, &c) == napi_ok && c &&
                       napi_strict_equals(env, argv[4], c, &eq) == napi_ok && eq;
            };
            if (state && matches_ref(state->ctor_native_pointer)) {
                data->ret_ctor_is_native = true;
            } else if (state && matches_ref(state->ctor_static_pointer)) {
                data->ret_ctor_is_static = true;
            } else if (state && matches_ref(state->ctor_void_pointer)) {
                data->ret_ctor_is_void = true;
            } else {
                if (napi_create_reference(env, argv[4], 1, &data->ret_ctor_ref) != napi_ok) {
                    delete data;
                    return nullptr;
                }
            }
        }
    }

    char name_buf[128] = "bdsx_direct";
    if (argc >= 6 && argv[5]) {
        napi_valuetype t = napi_undefined;
        if (napi_typeof(env, argv[5], &t) == napi_ok && t == napi_string) {
            size_t copied = 0;
            if (napi_get_value_string_utf8(env, argv[5], name_buf, sizeof(name_buf), &copied) != napi_ok || copied == 0) {
                std::strcpy(name_buf, "bdsx_direct");
            }
        }
    }

    napi_callback cb = (total_native_args == 0 && ret_kind == kDirectVoid) ? direct_call_0_void : direct_call_gp;
    napi_value fn = nullptr;
    napi_status st = napi_create_function(env, name_buf, NAPI_AUTO_LENGTH, cb, data, &fn);
    if (st != napi_ok) {
        if (data->ret_ctor_ref) napi_delete_reference(env, data->ret_ctor_ref);
        delete data;
        return nullptr;
    }
    if (napi_add_finalizer(env, fn, data, direct_func_finalizer, nullptr, nullptr) != napi_ok) {
        // The function is not handed out, so nothing can call into the data that is released here.
        if (data->ret_ctor_ref) napi_delete_reference(env, data->ret_ctor_ref);
        delete data;
        return throw_error(env, "Failed to attach the finalizer of a direct native function");
    }
    return fn;
}

napi_value cb_js_create_function(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

    PointerObject* fnptr = argc >= 1 ? unwrap_pointer(env, argv[0]) : nullptr;
    if (!fnptr) {
        return throw_error(env, "Need *Pointer for the first parameter");
    }
    PointerObject* stateptr = argc >= 2 ? unwrap_pointer(env, argv[1]) : nullptr;

    auto* data = new CreatedFuncData{
        reinterpret_cast<JsNativeFn>(fnptr->address),
        stateptr ? static_cast<void*>(stateptr->address) : nullptr,
    };

    napi_value fn = nullptr;
    napi_status st = napi_create_function(env, "bdsx_native", NAPI_AUTO_LENGTH, created_func_trampoline, data, &fn);
    if (st != napi_ok) {
        delete data;
        return nullptr;
    }
    if (napi_add_finalizer(env, fn, data, created_func_finalizer, nullptr, nullptr) != napi_ok) {
        delete data;
        return throw_error(env, "Failed to attach the finalizer of a native function");
    }
    return fn;
}

napi_value cb_js_add_ref(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    napi_value v = nullptr;
    if (argc >= 1) {
        v = argv[0];
    } else {
        napi_get_undefined(env, &v);
    }
    uint32_t count = g_state->handles->add_ref(env, v);
    napi_value out = nullptr;
    napi_create_uint32(env, count, &out);
    return out;
}

napi_value cb_js_release(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    napi_value v = nullptr;
    if (argc >= 1) {
        v = argv[0];
    } else {
        napi_get_undefined(env, &v);
    }
    uint32_t count = g_state->handles->release_ref(env, v);
    napi_value out = nullptr;
    napi_create_uint32(env, count, &out);
    return out;
}

napi_value cb_release_handle(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    PointerObject* ptr = argc >= 1 ? unwrap_pointer(env, argv[0]) : nullptr;
    uint32_t count = 0;
    if (ptr) {
        uint64_t h = reinterpret_cast<uintptr_t>(ptr->address);
        count = g_state->handles->release_by_handle(env, h);
    }
    napi_value out = nullptr;
    napi_create_uint32(env, count, &out);
    return out;
}

napi_value cb_as_js_value_ref(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    napi_value v = nullptr;
    if (argc >= 1) {
        v = argv[0];
    } else {
        napi_get_undefined(env, &v);
    }
    uint64_t h = g_state->handles->to_handle(env, v);
    return make_void_pointer(env, reinterpret_cast<const void*>(static_cast<uintptr_t>(h)));
}

napi_value cb_get_handle_table_stats(napi_env env, napi_callback_info) {
    napi_value obj = nullptr;
    napi_create_object(env, &obj);
    napi_value live = nullptr, pinned = nullptr, total = nullptr;
    napi_create_uint32(env, static_cast<uint32_t>(g_state->handles->live_object_slots()), &live);
    napi_create_uint32(env, static_cast<uint32_t>(g_state->handles->pinned_object_slots()), &pinned);
    napi_create_uint32(env, static_cast<uint32_t>(g_state->handles->total_object_slots()), &total);
    napi_set_named_property(env, obj, "liveObjectSlots", live);
    napi_set_named_property(env, obj, "pinnedObjectSlots", pinned);
    napi_set_named_property(env, obj, "totalSlots", total);
    return obj;
}

void stash_last_exception(napi_env env, AddonState* state) noexcept {
    // Release any previously unconsumed stashed exception first.
    if (state->last_exception_handle != 0) {
        state->handles->release_by_handle(env, state->last_exception_handle);
        state->last_exception_handle = 0;
    }
    napi_value ex = nullptr;
    if (napi_get_and_clear_last_exception(env, &ex) == napi_ok && ex) {
        uint64_t h = 0;
        state->handles->add_ref(env, ex, &h);
        state->last_exception_handle = h;
    }
}

} // namespace

extern "C" {

void* bdsx_pointer_js2class(uint64_t handle) noexcept {
    if (!is_js_thread()) return nullptr;
    AddonState* state = g_state;
    napi_value val = state->handles->resolve(state->env, handle);
    if (!val) return nullptr;
    return unwrap_pointer(state->env, val);
}

uint32_t bdsx_js_number_to_int(uint64_t handle, int32_t* out_val) noexcept {
    if (!is_js_thread()) return kJsErrorNoCurrentContext;
    if (!out_val) return kJsErrorInvalidArgument;
    AddonState* state = g_state;
    napi_value val = state->handles->resolve(state->env, handle);
    if (!val) return kJsErrorInvalidArgument;
    // Fast path: argument is already a number (avoids extra napi_coerce_to_number crossing)
    if (napi_get_value_int32(state->env, val, out_val) == napi_ok) {
        return kJsNoError;
    }
    napi_value num_val = nullptr;
    if (napi_coerce_to_number(state->env, val, &num_val) != napi_ok) {
        state->trampoline_js_error = true;
        return kJsErrorScriptException;
    }
    if (napi_get_value_int32(state->env, num_val, out_val) != napi_ok) {
        return kJsErrorInvalidArgument;
    }
    return kJsNoError;
}

uint32_t bdsx_js_construct_object(uint64_t ctor_handle,
                                  const uint64_t* args,
                                  uint16_t argc,
                                  uint64_t* result_handle) noexcept {
    if (!is_js_thread()) return kJsErrorNoCurrentContext;
    AddonState* state = g_state;
    napi_env env = state->env;

    // JSRT convention: args[0] is receiver (ignored for construct), real args are args[1..argc-1].
    size_t real_argc = argc > 0 ? static_cast<size_t>(argc - 1) : 0;

    // Fast path for callNativeFunction's transient NativePointer stackptr wrapper:
    // borrow a depth-indexed reusable NativePointer scoped to the current trampoline call.
    if (real_argc == 0 && state->in_trampoline_depth > 0 && ctor_handle == state->native_pointer_handle) {
        napi_value inst = borrow_temp_stackptr(env, state, nullptr);
        if (!inst) {
            state->trampoline_js_error = true;
            return kJsErrorScriptException;
        }
        if (result_handle) {
            *result_handle = state->handles->push_frame(inst);
        }
        return kJsNoError;
    }

    napi_value ctor = state->handles->resolve(env, ctor_handle);
    if (!ctor) return kJsErrorInvalidArgument;
    napi_value stack_args[8];
    std::vector<napi_value> heap_args;
    napi_value* ptr = stack_args;
    if (real_argc > 8) {
        heap_args.resize(real_argc);
        ptr = heap_args.data();
    }
    for (size_t i = 0; i < real_argc; ++i) {
        ptr[i] = state->handles->resolve(env, args[i + 1]);
        if (!ptr[i]) napi_get_undefined(env, &ptr[i]);
    }

    napi_value inst = nullptr;
    napi_status st = napi_new_instance(env, ctor, real_argc, ptr, &inst);
    if (st != napi_ok) {
        state->trampoline_js_error = true;
        return kJsErrorScriptException;
    }
    if (result_handle) {
        *result_handle = state->handles->push_frame(inst);
    }
    return kJsNoError;
}

uint32_t bdsx_js_call_function(uint64_t func_handle,
                               const uint64_t* args,
                               uint16_t argc,
                               uint64_t* result_handle) noexcept {
    if (!is_js_thread()) return kJsErrorNoCurrentContext;
    AddonState* state = g_state;
    napi_env env = state->env;

    napi_value fn = state->handles->resolve(env, func_handle);
    if (!fn) return kJsErrorInvalidArgument;

    napi_value recv = nullptr;
    if (argc > 0) {
        recv = state->handles->resolve(env, args[0]);
    }
    if (!recv) napi_get_undefined(env, &recv);

    size_t real_argc = argc > 0 ? static_cast<size_t>(argc - 1) : 0;
    napi_value stack_args[8];
    std::vector<napi_value> heap_args;
    napi_value* ptr = stack_args;
    if (real_argc > 8) {
        heap_args.resize(real_argc);
        ptr = heap_args.data();
    }
    for (size_t i = 0; i < real_argc; ++i) {
        ptr[i] = state->handles->resolve(env, args[i + 1]);
        if (!ptr[i]) napi_get_undefined(env, &ptr[i]);
    }

    napi_value res = nullptr;
    napi_status st = napi_call_function(env, recv, fn, real_argc, ptr, &res);
    if (st != napi_ok) {
        state->trampoline_js_error = true;
        return kJsErrorScriptException;
    }
    if (result_handle) {
        *result_handle = state->handles->push_frame(res);
    }
    return kJsNoError;
}

uint32_t bdsx_js_get_and_clear_exception(uint64_t* out_exception_handle) noexcept {
    if (!is_js_thread()) return kJsErrorNoCurrentContext;
    if (!out_exception_handle) return kJsErrorInvalidArgument;
    AddonState* state = g_state;

    // First check exception stashed by bdsx_call_js_function (already cleared from V8).
    if (state->last_exception_handle != 0) {
        *out_exception_handle = state->last_exception_handle;
        state->last_exception_handle = 0;
        return kJsNoError;
    }

    // Fallback: check live pending exception in V8 (requires an active HandleScope).
    napi_env env = state->env;
    napi_handle_scope scope = nullptr;
    if (napi_open_handle_scope(env, &scope) != napi_ok) return kJsErrorFatal;
    bool pending = false;
    uint32_t rc = kJsErrorInvalidArgument;
    if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
        napi_value ex = nullptr;
        if (napi_get_and_clear_last_exception(env, &ex) == napi_ok && ex) {
            uint64_t h = 0;
            state->handles->add_ref(env, ex, &h);
            *out_exception_handle = h;
            rc = kJsNoError;
        }
    }
    napi_close_handle_scope(env, scope);
    return rc;
}

uint32_t bdsx_call_js_function(uint64_t func_handle, void* stackptr) noexcept {
    // 1. Thread guard FIRST before touching napi_env!
    if (!is_js_thread()) {
        return kJsErrorNoCurrentContext;
    }
    AddonState* state = g_state;
    napi_env env = state->env;

    // 2. Always open a balanced napi_handle_scope (mandatory when no JS is on the stack!).
    napi_handle_scope scope = nullptr;
    if (napi_open_handle_scope(env, &scope) != napi_ok) {
        return kJsErrorFatal;
    }

    uint32_t err_code = kJsNoError;
    {
        FrameHandleGuard frame_guard(state->handles.get());
        StackPtrPoolGuard pool_guard(state);

        napi_value fn = state->handles->resolve(env, func_handle);
        if (!fn) {
            err_code = kJsErrorInvalidArgument;
        } else {
            napi_value js_stackptr = borrow_temp_stackptr(env, state, stackptr);
            napi_value js_null = nullptr;
            napi_get_null(env, &js_null);

            if (!js_stackptr) {
                stash_last_exception(env, state);
                err_code = kJsErrorScriptException;
            } else {
                napi_value result = nullptr;
                napi_status st = napi_ok;
                bool top_level = (state->js_entry_depth == 0);
                napi_callback_scope cb_scope = nullptr;
                if (top_level && state->make_callback_resource && state->make_callback_ctx) {
                    // Entry with NO JS on the stack (e.g. libuv timer/async callback or BDS tick):
                    // Open a CallbackScope so Promise reactions and process.nextTick scheduled inside
                    // fn drain when the scope closes, while still passing null as `this`.
                    napi_value res_obj = nullptr;
                    if (napi_get_reference_value(env, state->make_callback_resource, &res_obj) == napi_ok && res_obj) {
                        napi_open_callback_scope(env, res_obj, state->make_callback_ctx, &cb_scope);
                    }
                }
                state->js_entry_depth++;
                st = napi_call_function(env, js_null, fn, 1, &js_stackptr, &result);
                state->js_entry_depth--;

                if (st != napi_ok) {
                    // Clear and stash the JS exception BEFORE closing cb_scope so Node does not
                    // treat it as an uncaught exception while draining microtasks.
                    stash_last_exception(env, state);
                    err_code = kJsErrorScriptException;
                }
                if (cb_scope) {
                    napi_close_callback_scope(env, cb_scope);
                }
            }
        }
    }

    napi_close_handle_scope(env, scope);
    return err_code;
}

} // extern "C"

napi_status init_chakra_util(napi_env env, napi_value exports, AddonState* /*state*/) {
    napi_value chakra = nullptr;
    napi_status st = napi_create_object(env, &chakra);
    if (st != napi_ok) return st;

    napi_set_named_property(env, chakra, "pointer_js2class",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_pointer_js2class)));

    // Node-API bridge pointers replacing ChakraCore.dll GetProcAddress lookups in makefunc.ts / asmcode.asm
    napi_set_named_property(env, chakra, "JsNumberToInt",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_js_number_to_int)));
    napi_set_named_property(env, chakra, "JsCallFunction",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_js_call_function)));
    napi_set_named_property(env, chakra, "JsConstructObject",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_js_construct_object)));
    napi_set_named_property(env, chakra, "JsGetAndClearException",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_js_get_and_clear_exception)));
    napi_set_named_property(env, chakra, "callJsFunctionBridge",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_call_js_function)));

    napi_property_descriptor props[] = {
        {"JsCreateFunction", nullptr, cb_js_create_function, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"createDirectNativeFunction", nullptr, cb_create_direct_native_function, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"JsAddRef", nullptr, cb_js_add_ref, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"JsRelease", nullptr, cb_js_release, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"asJsValueRef", nullptr, cb_as_js_value_ref, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"releaseHandle", nullptr, cb_release_handle, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"getHandleTableStats", nullptr, cb_get_handle_table_stats, nullptr, nullptr, nullptr, napi_default_method, nullptr},
    };
    st = napi_define_properties(env, chakra, sizeof(props) / sizeof(props[0]), props);
    if (st != napi_ok) return st;

    return napi_set_named_property(env, exports, "chakraUtil", chakra);
}

} // namespace bdsx
