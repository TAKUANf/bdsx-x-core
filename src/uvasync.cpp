#include "bdsx_core.h"

#include <uv.h>

#include <cstdlib>
#include <deque>
#include <mutex>

namespace bdsx {

namespace {

struct AsyncTask {
    void (*fn)(AsyncTask*);
    void (*plain_fn)();
};

std::mutex g_async_mu;
std::deque<AsyncTask*> g_async_queue;
uv_async_t* g_uv_async_handle = nullptr;
intptr_t g_async_ref = 0;

void drain_async_queue_impl() {
    for (;;) {
        AsyncTask* task = nullptr;
        {
            std::lock_guard<std::mutex> lock(g_async_mu);
            if (g_async_queue.empty()) break;
            task = g_async_queue.front();
            g_async_queue.pop_front();
        }
        if (task->fn) {
            task->fn(task);
        } else if (task->plain_fn) {
            task->plain_fn();
        }
        std::free(task);
    }
}

void uv_async_cb_handler(uv_async_t* handle) {
#ifdef BDSX_HOST_BUILD
    // Non-reentrant design: do NOT run arbitrary AsyncTasks (such as gameThreadEntry!)
    // inside uv_run. Wake uv_run via uv_stop so the outer driver / nodeLoop drains
    // g_async_queue at top level (uv_run depth == 0).
    uv_stop(uv_handle_get_loop(reinterpret_cast<uv_handle_t*>(handle)));
#else
    (void)handle;
    drain_async_queue_impl();
#endif
}

void uv_close_free_cb(uv_handle_t* h) {
    delete reinterpret_cast<uv_async_t*>(h);
}

extern "C" AsyncTask* bdsx_uv_async_alloc(void (*fn)(AsyncTask*), size_t extra_size) noexcept {
    auto* task = static_cast<AsyncTask*>(std::malloc(sizeof(AsyncTask) + extra_size));
    if (!task) return nullptr;
    task->fn = fn;
    task->plain_fn = nullptr;
    return task;
}

extern "C" void bdsx_uv_async_post(AsyncTask* task) noexcept {
    if (!task) return;
    uv_async_t* handle = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_async_mu);
        g_async_queue.push_back(task);
        handle = g_uv_async_handle;
    }
    if (handle) {
        uv_async_send(handle);
    }
}

extern "C" void bdsx_uv_async_call(void (*fn)()) noexcept {
    auto* task = static_cast<AsyncTask*>(std::malloc(sizeof(AsyncTask)));
    if (!task) return;
    task->fn = nullptr;
    task->plain_fn = fn;
    bdsx_uv_async_post(task);
}

napi_value cb_uv_async_open(napi_env env, napi_callback_info) {
    uv_loop_t* loop = nullptr;
    if (napi_get_uv_event_loop(env, &loop) != napi_ok || !loop) {
        return throw_error(env, "Failed to get uv event loop");
    }
    std::lock_guard<std::mutex> lock(g_async_mu);
    if (g_async_ref++ == 0) {
        g_uv_async_handle = new uv_async_t();
        uv_async_init(loop, g_uv_async_handle, uv_async_cb_handler);
    }
    return nullptr;
}

napi_value cb_uv_async_close(napi_env /*env*/, napi_callback_info) {
    uv_async_t* to_close = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_async_mu);
        if (g_async_ref <= 0) return nullptr;
        if (--g_async_ref == 0) {
            to_close = g_uv_async_handle;
            g_uv_async_handle = nullptr;
        }
    }
    if (to_close) {
        uv_close(reinterpret_cast<uv_handle_t*>(to_close), uv_close_free_cb);
    }
    return nullptr;
}

} // namespace

#ifdef BDSX_HOST_BUILD
void drain_async_queue_top_level() noexcept {
    drain_async_queue_impl();
}

bool has_pending_async_tasks() noexcept {
    std::lock_guard<std::mutex> lock(g_async_mu);
    return !g_async_queue.empty();
}

void post_async_plain_task(void (*fn)()) noexcept {
    bdsx_uv_async_call(fn);
}
#endif

void cleanup_uv_async() noexcept {
    uv_async_t* to_close = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_async_mu);
        g_async_ref = 0;
        to_close = g_uv_async_handle;
        g_uv_async_handle = nullptr;
        while (!g_async_queue.empty()) {
            std::free(g_async_queue.front());
            g_async_queue.pop_front();
        }
    }
    if (to_close && !uv_is_closing(reinterpret_cast<uv_handle_t*>(to_close))) {
        uv_close(reinterpret_cast<uv_handle_t*>(to_close), uv_close_free_cb);
    }
}

napi_status init_uv_async(napi_env env, napi_value exports, AddonState* /*state*/) {
    napi_value ns = nullptr;
    napi_status st = napi_create_object(env, &ns);
    if (st != napi_ok) return st;

    napi_value sz = nullptr;
    napi_create_uint32(env, static_cast<uint32_t>(sizeof(AsyncTask)), &sz);
    napi_set_named_property(env, ns, "sizeOfTask", sz);
    napi_set_named_property(env, ns, "call", make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_uv_async_call)));
    napi_set_named_property(env, ns, "alloc", make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_uv_async_alloc)));
    napi_set_named_property(env, ns, "post", make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_uv_async_post)));

    napi_property_descriptor props[] = {
        {"open", nullptr, cb_uv_async_open, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"close", nullptr, cb_uv_async_close, nullptr, nullptr, nullptr, napi_default_method, nullptr},
    };
    st = napi_define_properties(env, ns, sizeof(props) / sizeof(props[0]), props);
    if (st != napi_ok) return st;
    return napi_set_named_property(env, exports, "uv_async", ns);
}

} // namespace bdsx
