#include "bdsx_core.h"

#include <uv.h>

#include <cstdint>

namespace bdsx {

namespace {

// Test #4 helper: schedules a libuv timer whose C callback directly invokes a raw
// native thunk pointer `int32_t(*)(int32_t, int32_t)` with NO JavaScript frames on the stack.
struct LibuvTimerCall {
    uv_timer_t timer;
    int32_t (*fn)(int32_t, int32_t);
    int32_t a;
    int32_t b;
    int32_t* out_result;
};

void timer_close_cb(uv_handle_t* h) {
    delete reinterpret_cast<LibuvTimerCall*>(h);
}

void timer_fire_cb(uv_timer_t* h) {
    auto* ctx = reinterpret_cast<LibuvTimerCall*>(h);
    int32_t r = 0;
    if (ctx->fn) {
        r = ctx->fn(ctx->a, ctx->b);
    }
    if (ctx->out_result) {
        *ctx->out_result = r;
    }
    uv_close(reinterpret_cast<uv_handle_t*>(h), timer_close_cb);
}

napi_value cb_schedule_uv_thunk(napi_env env, napi_callback_info info) {
    size_t argc = 5;
    napi_value argv[5] = {};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 2) return throw_type_error(env, "scheduleUvThunk(delayMs, fnPtr, a?, b?, outPtr?)");

    int32_t delay = 0;
    napi_get_value_int32(env, argv[0], &delay);
    PointerObject* fn_ptr = unwrap_pointer(env, argv[1]);
    if (!fn_ptr || !fn_ptr->address) return throw_type_error(env, "fnPtr must be non-null VoidPointer");

    int32_t a = 0, b = 0;
    if (argc >= 3) napi_get_value_int32(env, argv[2], &a);
    if (argc >= 4) napi_get_value_int32(env, argv[3], &b);
    PointerObject* out_ptr = argc >= 5 ? unwrap_pointer(env, argv[4]) : nullptr;

    uv_loop_t* loop = nullptr;
    if (napi_get_uv_event_loop(env, &loop) != napi_ok || !loop) {
        return throw_error(env, "Failed to get uv event loop");
    }

    auto* ctx = new LibuvTimerCall{};
    ctx->fn = reinterpret_cast<int32_t (*)(int32_t, int32_t)>(fn_ptr->address);
    ctx->a = a;
    ctx->b = b;
    ctx->out_result = out_ptr ? reinterpret_cast<int32_t*>(out_ptr->address) : nullptr;

    uv_timer_init(loop, &ctx->timer);
    uv_timer_start(&ctx->timer, timer_fire_cb, delay >= 0 ? static_cast<uint64_t>(delay) : 0, 0);
    return nullptr;
}

// Test #7 helper: invokes a thunk `int32_t(*)(int32_t, int32_t)` on a freshly spawned Win32 worker thread,
// then resolves a JS Promise when the worker thread completes (works cleanly with crossThread: true via uv_async!).
struct WorkerThreadCall {
    int32_t (*fn)(int32_t, int32_t);
    int32_t a;
    int32_t b;
    int32_t result;
    DWORD worker_tid;
    napi_deferred deferred;
    uv_async_t done_async;
    HANDLE thread;
};

void worker_async_close_cb(uv_handle_t* h) {
    auto* ctx = static_cast<WorkerThreadCall*>(h->data);
    if (ctx->thread) CloseHandle(ctx->thread);
    delete ctx;
}

void worker_done_on_js_thread(uv_async_t* h) {
    auto* ctx = static_cast<WorkerThreadCall*>(h->data);
    if (is_js_thread()) {
        napi_env env = g_state->env;
        napi_handle_scope scope = nullptr;
        if (napi_open_handle_scope(env, &scope) == napi_ok) {
            napi_value res_obj = nullptr;
            napi_get_reference_value(env, g_state->make_callback_resource, &res_obj);
            napi_callback_scope cb_scope = nullptr;
            napi_open_callback_scope(env, res_obj, g_state->make_callback_ctx, &cb_scope);

            napi_value obj = nullptr;
            napi_create_object(env, &obj);
            napi_value res_v = nullptr, tid_v = nullptr;
            napi_create_int32(env, ctx->result, &res_v);
            napi_create_uint32(env, ctx->worker_tid, &tid_v);
            napi_set_named_property(env, obj, "result", res_v);
            napi_set_named_property(env, obj, "workerThreadId", tid_v);
            napi_resolve_deferred(env, ctx->deferred, obj);

            if (cb_scope) napi_close_callback_scope(env, cb_scope);
            napi_close_handle_scope(env, scope);
        }
    }
    uv_close(reinterpret_cast<uv_handle_t*>(h), worker_async_close_cb);
}

DWORD WINAPI worker_thread_proc(LPVOID param) {
    auto* ctx = static_cast<WorkerThreadCall*>(param);
    ctx->worker_tid = GetCurrentThreadId();
    if (ctx->fn) {
        ctx->result = ctx->fn(ctx->a, ctx->b);
    }
    uv_async_send(&ctx->done_async);
    return 0;
}

napi_value cb_call_on_native_thread(napi_env env, napi_callback_info info) {
    size_t argc = 3;
    napi_value argv[3] = {};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return throw_type_error(env, "callOnNativeThread(fnPtr, a?, b?)");
    PointerObject* fn_ptr = unwrap_pointer(env, argv[0]);
    if (!fn_ptr || !fn_ptr->address) return throw_type_error(env, "fnPtr must be non-null VoidPointer");

    int32_t a = 0, b = 0;
    if (argc >= 2) napi_get_value_int32(env, argv[1], &a);
    if (argc >= 3) napi_get_value_int32(env, argv[2], &b);

    uv_loop_t* loop = nullptr;
    if (napi_get_uv_event_loop(env, &loop) != napi_ok || !loop) {
        return throw_error(env, "Failed to get uv event loop");
    }

    auto* ctx = new WorkerThreadCall{};
    ctx->fn = reinterpret_cast<int32_t (*)(int32_t, int32_t)>(fn_ptr->address);
    ctx->a = a;
    ctx->b = b;
    ctx->done_async.data = ctx;

    napi_value promise = nullptr;
    if (napi_create_promise(env, &ctx->deferred, &promise) != napi_ok) {
        delete ctx;
        return nullptr;
    }

    uv_async_init(loop, &ctx->done_async, worker_done_on_js_thread);
    ctx->thread = CreateThread(nullptr, 0, worker_thread_proc, ctx, 0, nullptr);
    if (!ctx->thread) {
        uv_close(reinterpret_cast<uv_handle_t*>(&ctx->done_async), worker_async_close_cb);
        return throw_error(env, "CreateThread failed");
    }
    return promise;
}

// Test #8 helper: intentionally dereferences a null pointer to trigger 0xC0000005.
extern "C" __declspec(noinline) int32_t bdsx_test_null_deref(int32_t x) {
    volatile int32_t* p = reinterpret_cast<volatile int32_t*>(static_cast<uintptr_t>(x == 0 ? 0 : 0x10));
    return *p;
}

extern "C" __declspec(noinline) int32_t bdsx_test_null_deref_nested(int32_t x) {
    // Volatile prevents tail-call optimization so StackWalk64 sees multiple frames.
    volatile int32_t r = bdsx_test_null_deref(x);
    return r + 1;
}

// Test #9 helper: empty native function + 4-int native function + native loop calling a JS thunk N times
extern "C" __declspec(noinline) void bdsx_test_empty_native() noexcept {}

extern "C" __declspec(noinline) int32_t bdsx_test_add4_native(int32_t a, int32_t b, int32_t c, int32_t d) noexcept {
    return a + b + c + d;
}

extern "C" __declspec(noinline) void bdsx_test_invoke_thunk_n(void (*fn)(), int32_t count) noexcept {
    for (int32_t i = 0; i < count; ++i) {
        fn();
    }
}

napi_value cb_pointer_tracker_stats(napi_env env, napi_callback_info /*info*/) {
    size_t stats[3] = {0, 0, 0};
    pointer_tracker_stats(stats);
    napi_value result = nullptr;
    if (napi_create_array_with_length(env, 3, &result) != napi_ok) return nullptr;
    for (uint32_t i = 0; i < 3; ++i) {
        napi_value n = nullptr;
        if (napi_create_double(env, static_cast<double>(stats[i]), &n) != napi_ok) return nullptr;
        if (napi_set_element(env, result, i, n) != napi_ok) return nullptr;
    }
    return result;
}

} // namespace

napi_status init_test_helpers(napi_env env, napi_value exports, AddonState* /*state*/) {
    napi_value helpers = nullptr;
    napi_status st = napi_create_object(env, &helpers);
    if (st != napi_ok) return st;

    napi_set_named_property(env, helpers, "nullDerefPtr",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_test_null_deref)));
    napi_set_named_property(env, helpers, "nullDerefNestedPtr",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_test_null_deref_nested)));
    napi_set_named_property(env, helpers, "emptyNativePtr",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_test_empty_native)));
    napi_set_named_property(env, helpers, "add4NativePtr",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_test_add4_native)));
    napi_set_named_property(env, helpers, "invokeThunkNPtr",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_test_invoke_thunk_n)));

    napi_property_descriptor props[] = {
        {"scheduleUvThunk", nullptr, cb_schedule_uv_thunk, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"callOnNativeThread", nullptr, cb_call_on_native_thread, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"pointerTrackerStats", nullptr, cb_pointer_tracker_stats, nullptr, nullptr, nullptr, napi_default_method, nullptr},
    };
    st = napi_define_properties(env, helpers, sizeof(props) / sizeof(props[0]), props);
    if (st != napi_ok) return st;
    return napi_set_named_property(env, exports, "__testHelpers", helpers);
}

} // namespace bdsx
