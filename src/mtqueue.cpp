#include "bdsx_core.h"

#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

namespace bdsx {

namespace {

struct MtQueueNative {
    size_t item_size = 0;
    HANDLE event = nullptr;
    std::mutex mu;
    std::deque<std::vector<uint8_t>> queue;

    explicit MtQueueNative(size_t sz) : item_size(sz) {
        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    ~MtQueueNative() {
        if (event) CloseHandle(event);
    }

    void enqueue(const void* src) noexcept {
        std::vector<uint8_t> item(item_size);
        if (item_size > 0 && src) {
            std::memcpy(item.data(), src, item_size);
        }
        bool signal = false;
        {
            std::lock_guard<std::mutex> lock(mu);
            queue.push_back(std::move(item));
            signal = true;
        }
        if (signal && event) SetEvent(event);
    }

    void dequeue(void* dest) noexcept {
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(mu);
                if (!queue.empty()) {
                    if (item_size > 0 && dest) {
                        std::memcpy(dest, queue.front().data(), item_size);
                    }
                    queue.pop_front();
                    if (!queue.empty() && event) SetEvent(event);
                    return;
                }
            }
            if (event) WaitForSingleObject(event, INFINITE);
        }
    }

    bool try_dequeue(void* dest) noexcept {
        std::lock_guard<std::mutex> lock(mu);
        if (queue.empty()) return false;
        if (item_size > 0 && dest) {
            std::memcpy(dest, queue.front().data(), item_size);
        }
        queue.pop_front();
        return true;
    }
};

extern "C" void bdsx_mtq_enqueue(MtQueueNative* q, const void* src) noexcept {
    if (q) q->enqueue(src);
}
extern "C" void bdsx_mtq_dequeue(MtQueueNative* q, void* dest) noexcept {
    if (q) q->dequeue(dest);
}
extern "C" bool bdsx_mtq_try_dequeue(MtQueueNative* q, void* dest) noexcept {
    return q ? q->try_dequeue(dest) : false;
}

void mtq_finalizer(napi_env /*env*/, void* data, void* /*hint*/) {
    auto* ptr = static_cast<PointerObject*>(data);
    if (!ptr) return;
    delete reinterpret_cast<MtQueueNative*>(ptr->address);
    delete ptr;
}

napi_value ctor_mtqueue(napi_env env, napi_callback_info info) {
    napi_value new_target = nullptr;
    napi_get_new_target(env, info, &new_target);
    if (!new_target) return throw_type_error(env, "MultiThreadQueue constructor requires 'new'");

    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_value this_arg = nullptr;
    napi_get_cb_info(env, info, &argc, argv, &this_arg, nullptr);

    int32_t item_size = 0;
    if (argc >= 1) {
        napi_value num = nullptr;
        if (napi_coerce_to_number(env, argv[0], &num) == napi_ok) {
            napi_get_value_int32(env, num, &item_size);
        }
    }
    if (item_size < 0) return throw_error(env, "Invalid item size");

    auto* q = new MtQueueNative(static_cast<size_t>(item_size));
    auto* obj = new PointerObject{
        kPointerMagic,
        static_cast<uint64_t>(PointerKind::MultiThreadQueue),
        reinterpret_cast<uint8_t*>(q),
        nullptr,
        nullptr,
        0,
    };
    if (napi_wrap(env, this_arg, obj, mtq_finalizer, nullptr, nullptr) != napi_ok) {
        delete q;
        delete obj;
        return nullptr;
    }
    return this_arg;
}

MtQueueNative* unwrap_mtq(napi_env env, napi_value this_arg) noexcept {
    PointerObject* p = unwrap_pointer(env, this_arg);
    if (!p || p->kind() != PointerKind::MultiThreadQueue) return nullptr;
    return reinterpret_cast<MtQueueNative*>(p->address);
}

napi_value mtq_enqueue_js(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1] = {nullptr}, this_arg = nullptr;
    napi_get_cb_info(env, info, &argc, argv, &this_arg, nullptr);
    MtQueueNative* q = unwrap_mtq(env, this_arg);
    if (!q) return throw_type_error(env, "this must be MultiThreadQueue");
    PointerObject* src = argc >= 1 ? unwrap_pointer(env, argv[0]) : nullptr;
    if (!src) return throw_type_error(env, "src must be VoidPointer");
    q->enqueue(src->address);
    return nullptr;
}

napi_value mtq_dequeue_js(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1] = {nullptr}, this_arg = nullptr;
    napi_get_cb_info(env, info, &argc, argv, &this_arg, nullptr);
    MtQueueNative* q = unwrap_mtq(env, this_arg);
    if (!q) return throw_type_error(env, "this must be MultiThreadQueue");
    PointerObject* dest = argc >= 1 ? unwrap_pointer(env, argv[0]) : nullptr;
    if (!dest) return throw_type_error(env, "dest must be VoidPointer");
    q->dequeue(dest->address);
    return nullptr;
}

napi_value mtq_try_dequeue_js(napi_env env, napi_callback_info info) {
    size_t argc = 1; napi_value argv[1] = {nullptr}, this_arg = nullptr;
    napi_get_cb_info(env, info, &argc, argv, &this_arg, nullptr);
    MtQueueNative* q = unwrap_mtq(env, this_arg);
    if (!q) return throw_type_error(env, "this must be MultiThreadQueue");
    PointerObject* dest = argc >= 1 ? unwrap_pointer(env, argv[0]) : nullptr;
    if (!dest) return throw_type_error(env, "dest must be VoidPointer");
    bool ok = q->try_dequeue(dest->address);
    napi_value out = nullptr;
    napi_get_boolean(env, ok, &out);
    return out;
}

} // namespace

napi_status init_mtqueue(napi_env env, napi_value exports, AddonState* state) {
    napi_value static_enq = make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_mtq_enqueue));
    napi_value static_deq = make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_mtq_dequeue));
    napi_value static_try = make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_mtq_try_dequeue));

    napi_value ctor = nullptr;
    napi_status st = napi_define_class(env, "MultiThreadQueue", NAPI_AUTO_LENGTH, ctor_mtqueue, nullptr, 0, nullptr, &ctor);
    if (st != napi_ok) return st;

    napi_property_descriptor static_props[] = {
        {"enqueue", nullptr, nullptr, nullptr, nullptr, static_enq, napi_default_jsproperty, nullptr},
        {"dequeue", nullptr, nullptr, nullptr, nullptr, static_deq, napi_default_jsproperty, nullptr},
        {"tryDequeue", nullptr, nullptr, nullptr, nullptr, static_try, napi_default_jsproperty, nullptr},
    };
    st = napi_define_properties(env, ctor, sizeof(static_props) / sizeof(static_props[0]), static_props);
    if (st != napi_ok) return st;

    napi_value child_proto = nullptr;
    st = napi_get_named_property(env, ctor, "prototype", &child_proto);
    if (st != napi_ok) return st;
    napi_property_descriptor proto_props[] = {
        {"enqueue", nullptr, mtq_enqueue_js, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"dequeue", nullptr, mtq_dequeue_js, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"tryDequeue", nullptr, mtq_try_dequeue_js, nullptr, nullptr, nullptr, napi_default_method, nullptr},
    };
    st = napi_define_properties(env, child_proto, sizeof(proto_props) / sizeof(proto_props[0]), proto_props);
    if (st != napi_ok) return st;

    // Inherit from VoidPointer
    napi_value vp_ctor = nullptr;
    napi_get_reference_value(env, state->ctor_void_pointer, &vp_ctor);
    napi_value global = nullptr, obj_ctor = nullptr, set_proto = nullptr;
    napi_get_global(env, &global);
    napi_get_named_property(env, global, "Object", &obj_ctor);
    napi_get_named_property(env, obj_ctor, "setPrototypeOf", &set_proto);
    napi_value parent_proto = nullptr, ignored = nullptr;
    napi_get_named_property(env, vp_ctor, "prototype", &parent_proto);
    napi_value a1[2] = {child_proto, parent_proto};
    napi_call_function(env, obj_ctor, set_proto, 2, a1, &ignored);
    napi_value a2[2] = {ctor, vp_ctor};
    napi_call_function(env, obj_ctor, set_proto, 2, a2, &ignored);

    napi_create_reference(env, ctor, 1, &state->ctor_mtqueue);
    return napi_set_named_property(env, exports, "MultiThreadQueue", ctor);
}

} // namespace bdsx
