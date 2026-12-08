#include "bdsx_core.h"
#include "handle_table.h"

#include <dbghelp.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace bdsx {

namespace {

std::mutex g_sym_mu;
bool g_sym_initialized = false;

void ensure_symbols_initialized() noexcept {
    std::lock_guard<std::mutex> lock(g_sym_mu);
    if (!g_sym_initialized) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS);
        if (SymInitialize(GetCurrentProcess(), nullptr, TRUE)) {
            g_sym_initialized = true;
        }
    }
}

const char* exception_code_to_cstr(uint32_t code) noexcept {
    switch (code) {
        case STILL_ACTIVE: return "STILL_ACTIVE";
        case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "EXCEPTION_DATATYPE_MISALIGNMENT";
        case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
        case EXCEPTION_SINGLE_STEP: return "EXCEPTION_SINGLE_STEP";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
        case EXCEPTION_FLT_DENORMAL_OPERAND: return "EXCEPTION_FLT_DENORMAL_OPERAND";
        case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
        case EXCEPTION_FLT_INEXACT_RESULT: return "EXCEPTION_FLT_INEXACT_RESULT";
        case EXCEPTION_FLT_INVALID_OPERATION: return "EXCEPTION_FLT_INVALID_OPERATION";
        case EXCEPTION_FLT_OVERFLOW: return "EXCEPTION_FLT_OVERFLOW";
        case EXCEPTION_FLT_STACK_CHECK: return "EXCEPTION_FLT_STACK_CHECK";
        case EXCEPTION_FLT_UNDERFLOW: return "EXCEPTION_FLT_UNDERFLOW";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
        case EXCEPTION_INT_OVERFLOW: return "EXCEPTION_INT_OVERFLOW";
        case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
        case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
        case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "EXCEPTION_NONCONTINUABLE_EXCEPTION";
        case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
        case EXCEPTION_INVALID_DISPOSITION: return "EXCEPTION_INVALID_DISPOSITION";
        case EXCEPTION_GUARD_PAGE: return "EXCEPTION_GUARD_PAGE";
        case EXCEPTION_INVALID_HANDLE: return "EXCEPTION_INVALID_HANDLE";
        case CONTROL_C_EXIT: return "CONTROL_C_EXIT";
        default: return "[INVALID ERROR CODE]";
    }
}

napi_value cb_code_to_string(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    uint32_t code = 0;
    if (argc >= 1) {
        napi_value num = nullptr;
        if (napi_coerce_to_number(env, argv[0], &num) == napi_ok) {
            napi_get_value_uint32(env, num, &code);
        }
    }
    napi_value out = nullptr;
    napi_create_string_utf8(env, exception_code_to_cstr(code), NAPI_AUTO_LENGTH, &out);
    return out;
}

napi_value cb_look_up_function_entry(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    PointerObject* ptr = argc >= 1 ? unwrap_pointer(env, argv[0]) : nullptr;
    if (!ptr) {
        napi_value out = nullptr;
        napi_get_null(env, &out);
        return out;
    }
    DWORD64 base = 0;
    DWORD64 addr = static_cast<DWORD64>(reinterpret_cast<uintptr_t>(ptr->address));
    PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(addr, &base, nullptr);
    if (rf != nullptr) {
        napi_value arr = nullptr;
        napi_create_array_with_length(env, 4, &arr);
        napi_value v1 = nullptr, v2 = nullptr, v3 = nullptr;
        napi_create_uint32(env, rf->BeginAddress, &v1);
        napi_create_uint32(env, rf->EndAddress, &v2);
        napi_create_uint32(env, rf->UnwindData, &v3);
        napi_set_element(env, arr, 0, make_void_pointer(env, reinterpret_cast<const void*>(static_cast<uintptr_t>(base))));
        napi_set_element(env, arr, 1, v1);
        napi_set_element(env, arr, 2, v2);
        napi_set_element(env, arr, 3, v3);
        return arr;
    }
    if (base != 0) {
        napi_value arr = nullptr;
        napi_create_array_with_length(env, 1, &arr);
        napi_set_element(env, arr, 0, make_void_pointer(env, reinterpret_cast<const void*>(static_cast<uintptr_t>(base))));
        return arr;
    }
    napi_value out = nullptr;
    napi_get_null(env, &out);
    return out;
}

napi_value cb_add_function_table(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3] = {nullptr, nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 3) {
        napi_value out = nullptr;
        napi_get_boolean(env, false, &out);
        return out;
    }
    PointerObject* table_ptr = unwrap_pointer(env, argv[0]);
    uint32_t count = 0;
    napi_value num = nullptr;
    if (napi_coerce_to_number(env, argv[1], &num) == napi_ok) {
        napi_get_value_uint32(env, num, &count);
    }
    PointerObject* base_ptr = unwrap_pointer(env, argv[2]);
    BOOLEAN ok = FALSE;
    if (table_ptr && base_ptr && table_ptr->address && base_ptr->address && count > 0) {
        ok = RtlAddFunctionTable(
            reinterpret_cast<PRUNTIME_FUNCTION>(table_ptr->address),
            count,
            static_cast<DWORD64>(reinterpret_cast<uintptr_t>(base_ptr->address)));
    }
    napi_value out = nullptr;
    napi_get_boolean(env, ok != FALSE, &out);
    return out;
}

napi_value cb_set_handler(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (g_state->runtime_error_handler) {
        napi_delete_reference(env, g_state->runtime_error_handler);
        g_state->runtime_error_handler = nullptr;
    }
    if (argc >= 1) {
        napi_valuetype t = napi_undefined;
        if (napi_typeof(env, argv[0], &t) == napi_ok && t == napi_function) {
            napi_create_reference(env, argv[0], 1, &g_state->runtime_error_handler);
        }
    }
    return nullptr;
}

void invoke_runtime_error_handler(napi_env env, AddonState* state, napi_value err_obj) noexcept {
    if (!state->runtime_error_handler) return;
    napi_value handler = nullptr;
    if (napi_get_reference_value(env, state->runtime_error_handler, &handler) != napi_ok || !handler) {
        return;
    }
    napi_value undef = nullptr;
    napi_get_undefined(env, &undef);
    napi_value ignored = nullptr;

    napi_callback_scope cb_scope = nullptr;
    bool top_level = (state->js_entry_depth == 0);
    if (top_level && state->make_callback_resource && state->make_callback_ctx) {
        napi_value res_obj = nullptr;
        if (napi_get_reference_value(env, state->make_callback_resource, &res_obj) == napi_ok && res_obj) {
            napi_open_callback_scope(env, res_obj, state->make_callback_ctx, &cb_scope);
        }
    }
    state->js_entry_depth++;
    napi_status st = napi_call_function(env, undef, handler, 1, &err_obj, &ignored);
    state->js_entry_depth--;
    if (st != napi_ok) {
        bool pending = false;
        if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
            napi_value inner = nullptr;
            napi_get_and_clear_last_exception(env, &inner);
        }
    }
    if (cb_scope) {
        napi_close_callback_scope(env, cb_scope);
    }
}

#ifdef BDSX_HOST_BUILD
std::atomic<DWORD> g_fatal_raising_tid{0};
SehFaultInfo g_fatal_fault{};

void fire_fatal_fault_on_js_thread() noexcept {
    AddonState* state = g_state;
    if (state && !state->shutting_down && state->env) {
        napi_env env = state->env;
        napi_handle_scope scope = nullptr;
        if (napi_open_handle_scope(env, &scope) == napi_ok) {
            napi_value err_obj = build_runtime_error_from_fault(env, g_fatal_fault);
            invoke_runtime_error_handler(env, state, err_obj);
            napi_close_handle_scope(env, scope);
        }
    }
    std::fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
}
#endif

extern "C" void bdsx_runtime_error_fire(uint64_t err_handle) noexcept {
    if (!is_js_thread()) return;
    AddonState* state = g_state;
    napi_env env = state->env;
    napi_handle_scope scope = nullptr;
    if (napi_open_handle_scope(env, &scope) != napi_ok) {
#ifdef BDSX_HOST_BUILD
        std::fflush(nullptr);
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
#else
        return;
#endif
    }

    napi_value err = state->handles->resolve(env, err_handle);
    if (!err) napi_get_undefined(env, &err);
    invoke_runtime_error_handler(env, state, err);
    napi_close_handle_scope(env, scope);
#ifdef BDSX_HOST_BUILD
    std::fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
#endif
}

extern "C" void bdsx_runtime_error_raise(EXCEPTION_POINTERS* ep) noexcept {
    if (!ep) return;
#ifdef BDSX_HOST_BUILD
    DWORD cur_tid = GetCurrentThreadId();
    DWORD expected = 0;
    if (!g_fatal_raising_tid.compare_exchange_strong(expected, cur_tid)) {
        Sleep(INFINITE);
        return;
    }
    g_fatal_fault = {};
    seh_capture_filter_impl(ep, &g_fatal_fault);
    if (is_js_thread()) {
        fire_fatal_fault_on_js_thread();
    } else {
        post_async_plain_task(fire_fatal_fault_on_js_thread);
        // Wait up to 3s for JS thread to report & terminate; if deadlocked, force terminate -1.
        Sleep(3000);
        std::fflush(nullptr);
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
    }
#else
    if (!is_js_thread()) return;
    SehFaultInfo fault{};
    seh_capture_filter_impl(ep, &fault);
    AddonState* state = g_state;
    napi_env env = state->env;
    napi_handle_scope scope = nullptr;
    if (napi_open_handle_scope(env, &scope) != napi_ok) return;

    napi_value err_obj = build_runtime_error_from_fault(env, fault);
    invoke_runtime_error_handler(env, state, err_obj);
    napi_close_handle_scope(env, scope);
#endif
}

} // namespace

#ifdef BDSX_HOST_BUILD
int bdsx_host_seh_filter(EXCEPTION_POINTERS* ep) noexcept {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_BREAKPOINT) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    bdsx_runtime_error_raise(ep);
    return EXCEPTION_EXECUTE_HANDLER;
}

uint32_t bdsx_pdb_get_options() noexcept {
    ensure_symbols_initialized();
    std::lock_guard<std::mutex> lock(g_sym_mu);
    return static_cast<uint32_t>(SymGetOptions());
}

uint32_t bdsx_pdb_set_options(uint32_t opts) noexcept {
    ensure_symbols_initialized();
    std::lock_guard<std::mutex> lock(g_sym_mu);
    return static_cast<uint32_t>(SymSetOptions(static_cast<DWORD>(opts)));
}

bool bdsx_pdb_undecorate_w_flags(const wchar_t* decorated, wchar_t* out_buf, uint32_t out_cap, uint32_t flags) noexcept {
    ensure_symbols_initialized();
    std::lock_guard<std::mutex> lock(g_sym_mu);
    return UnDecorateSymbolNameW(decorated, out_buf, out_cap, flags) != 0;
}
#endif

// Allow StackWalk64 to unwind through dynamically registered asmcode.js / JIT function tables
// (RtlAddFunctionTable) in addition to PE .pdata tables.
static PVOID CALLBACK bdsx_func_table_access64(HANDLE proc, DWORD64 addr) noexcept {
    PVOID p = SymFunctionTableAccess64(proc, addr);
    if (p) return p;
    DWORD64 base = 0;
    return RtlLookupFunctionEntry(addr, &base, nullptr);
}

static DWORD64 CALLBACK bdsx_get_module_base64(HANDLE proc, DWORD64 addr) noexcept {
    DWORD64 base = SymGetModuleBase64(proc, addr);
    if (base) return base;
    if (RtlLookupFunctionEntry(addr, &base, nullptr)) return base;
    return 0;
}

// Pure-POD SEH filter: captures exception code, parameters, and walks up to 64 native frames via StackWalk64.
// No C++ objects with destructors or heap allocations here so it is safe inside __except filters.
int seh_capture_filter_impl(EXCEPTION_POINTERS* ep, SehFaultInfo* out) noexcept {
    if (!ep || !ep->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code == EXCEPTION_BREAKPOINT) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    out->faulted = true;
    out->code = code;
    out->thread_id = GetCurrentThreadId();
    DWORD n = ep->ExceptionRecord->NumberParameters;
    if (n > EXCEPTION_MAXIMUM_PARAMETERS) n = EXCEPTION_MAXIMUM_PARAMETERS;
    out->num_params = n;
    for (DWORD i = 0; i < n; ++i) {
        out->params[i] = ep->ExceptionRecord->ExceptionInformation[i];
    }

    out->frame_count = 0;
    if (ep->ContextRecord) {
        CONTEXT ctx = *ep->ContextRecord;
        STACKFRAME64 sf{};
        sf.AddrPC.Offset = ctx.Rip;
        sf.AddrPC.Mode = AddrModeFlat;
        sf.AddrFrame.Offset = ctx.Rbp;
        sf.AddrFrame.Mode = AddrModeFlat;
        sf.AddrStack.Offset = ctx.Rsp;
        sf.AddrStack.Mode = AddrModeFlat;

        HANDLE proc = GetCurrentProcess();
        HANDLE thread = GetCurrentThread();

        // Always record the faulting RIP first.
        if (ctx.Rip != 0) {
            out->frames[out->frame_count++] = reinterpret_cast<void*>(static_cast<uintptr_t>(ctx.Rip));
        }

        for (int i = 0; i < 64 && out->frame_count < 64; ++i) {
            BOOL ok = StackWalk64(
                IMAGE_FILE_MACHINE_AMD64,
                proc,
                thread,
                &sf,
                &ctx,
                nullptr,
                bdsx_func_table_access64,
                bdsx_get_module_base64,
                nullptr);
            if (!ok || sf.AddrPC.Offset == 0) break;
            void* pc = reinterpret_cast<void*>(static_cast<uintptr_t>(sf.AddrPC.Offset));
            if (out->frame_count > 0 && out->frames[out->frame_count - 1] == pc) {
                continue;
            }
            out->frames[out->frame_count++] = pc;
        }
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

napi_value build_runtime_error_from_fault(napi_env env, const SehFaultInfo& fault) {
    ensure_symbols_initialized();

    char msg[128];
    std::snprintf(msg, sizeof(msg), "RuntimeError: %s(0x%08lX)",
                  exception_code_to_cstr(fault.code),
                  static_cast<unsigned long>(fault.code));
    napi_value msg_val = nullptr;
    napi_create_string_utf8(env, msg, NAPI_AUTO_LENGTH, &msg_val);

    napi_value err_obj = nullptr;
    napi_value re_ctor = nullptr;
    if (g_state->ctor_runtime_error &&
        napi_get_reference_value(env, g_state->ctor_runtime_error, &re_ctor) == napi_ok && re_ctor) {
        napi_new_instance(env, re_ctor, 1, &msg_val, &err_obj);
    }
    if (!err_obj) {
        napi_create_error(env, nullptr, msg_val, &err_obj);
    }

    napi_value code_val = nullptr;
    napi_create_uint32(env, fault.code, &code_val);
    napi_set_named_property(env, err_obj, "code", code_val);

    // core.ts: exceptionInfos: NativePointer[]
    napi_value infos_arr = nullptr;
    napi_create_array_with_length(env, fault.num_params, &infos_arr);
    for (DWORD i = 0; i < fault.num_params; ++i) {
        napi_set_element(env, infos_arr, i,
                         make_native_pointer(env, reinterpret_cast<const void*>(static_cast<uintptr_t>(fault.params[i]))));
    }
    napi_set_named_property(env, err_obj, "exceptionInfos", infos_arr);

    napi_value null_val = nullptr;
    napi_get_null(env, &null_val);

    napi_value stack_arr = nullptr;
    napi_create_array_with_length(env, fault.frame_count, &stack_arr);

    HANDLE proc = GetCurrentProcess();
    alignas(SYMBOL_INFO) uint8_t sym_storage[sizeof(SYMBOL_INFO) + MAX_SYM_NAME];

    for (USHORT i = 0; i < fault.frame_count; ++i) {
        void* addr = fault.frames[i];
        DWORD64 addr64 = static_cast<DWORD64>(reinterpret_cast<uintptr_t>(addr));

        napi_value frame = nullptr;
        napi_create_object(env, &frame);

        napi_value base_val = null_val;
        napi_value mod_name_val = null_val;
        napi_value func_name_val = null_val;
        napi_value file_name_val = null_val;
        int32_t line_no = 0;

        HMODULE hmod = nullptr;
        if (GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(addr),
                &hmod) && hmod) {
            base_val = make_native_pointer(env, hmod);
            wchar_t path_buf[MAX_PATH] = {};
            DWORD path_len = GetModuleFileNameW(hmod, path_buf, MAX_PATH);
            if (path_len > 0 && path_len < MAX_PATH) {
                const wchar_t* base_name = path_buf;
                for (DWORD k = path_len; k > 0; --k) {
                    if (path_buf[k - 1] == L'\\' || path_buf[k - 1] == L'/') {
                        base_name = path_buf + k;
                        break;
                    }
                }
                napi_create_string_utf16(env, reinterpret_cast<const char16_t*>(base_name), NAPI_AUTO_LENGTH, &mod_name_val);
            }
        } else {
            // Dynamically registered function table (e.g. asmcode.js / generated thunks)
            DWORD64 dyn_base = 0;
            if (RtlLookupFunctionEntry(addr64, &dyn_base, nullptr) && dyn_base != 0) {
                base_val = make_native_pointer(env, reinterpret_cast<const void*>(static_cast<uintptr_t>(dyn_base)));
            }
        }

        if (g_sym_initialized) {
            std::lock_guard<std::mutex> lock(g_sym_mu);
            auto* sym = reinterpret_cast<SYMBOL_INFO*>(sym_storage);
            std::memset(sym, 0, sizeof(SYMBOL_INFO));
            sym->SizeOfStruct = sizeof(SYMBOL_INFO);
            sym->MaxNameLen = MAX_SYM_NAME;
            DWORD64 disp = 0;
            if (SymFromAddr(proc, addr64, &disp, sym) && sym->NameLen > 0) {
                napi_create_string_utf8(env, sym->Name, sym->NameLen, &func_name_val);
            }

            IMAGEHLP_LINE64 line{};
            line.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
            DWORD line_disp = 0;
            if (SymGetLineFromAddr64(proc, addr64, &line_disp, &line) && line.FileName) {
                napi_create_string_utf8(env, line.FileName, NAPI_AUTO_LENGTH, &file_name_val);
                line_no = static_cast<int32_t>(line.LineNumber);
            }
        }

        napi_value line_val = nullptr;
        napi_create_int32(env, line_no, &line_val);

        napi_set_named_property(env, frame, "base", base_val);
        napi_set_named_property(env, frame, "address", make_native_pointer(env, addr));
        napi_set_named_property(env, frame, "moduleName", mod_name_val);
        napi_set_named_property(env, frame, "fileName", file_name_val);
        napi_set_named_property(env, frame, "functionName", func_name_val);
        napi_set_named_property(env, frame, "lineNumber", line_val);
        napi_set_element(env, stack_arr, i, frame);
    }
    napi_set_named_property(env, err_obj, "nativeStack", stack_arr);
    return err_obj;
}

napi_status init_runtime_error(napi_env env, napi_value exports, AddonState* state) {
    ensure_symbols_initialized();

    // Define JS class RuntimeError extends Error {}
    napi_value script = nullptr;
    napi_create_string_utf8(
        env,
        "(function(){ class RuntimeError extends Error { constructor(m){ super(m); this.name = 'RuntimeError'; } } return RuntimeError; })()",
        NAPI_AUTO_LENGTH,
        &script);
    napi_value re_ctor = nullptr;
    napi_status st = napi_run_script(env, script, &re_ctor);
    if (st != napi_ok) return st;

    napi_create_reference(env, re_ctor, 1, &state->ctor_runtime_error);
    napi_set_named_property(env, exports, "RuntimeError", re_ctor);

    napi_value ns = nullptr;
    napi_create_object(env, &ns);
    napi_set_named_property(env, ns, "fire", make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_runtime_error_fire)));
    napi_set_named_property(env, ns, "raise", make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_runtime_error_raise)));

    napi_property_descriptor props[] = {
        {"codeToString", nullptr, cb_code_to_string, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"setHandler", nullptr, cb_set_handler, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"lookUpFunctionEntry", nullptr, cb_look_up_function_entry, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"addFunctionTable", nullptr, cb_add_function_table, nullptr, nullptr, nullptr, napi_default_method, nullptr},
    };
    st = napi_define_properties(env, ns, sizeof(props) / sizeof(props[0]), props);
    if (st != napi_ok) return st;
    return napi_set_named_property(env, exports, "runtimeError", ns);
}

} // namespace bdsx
