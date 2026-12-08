#include "bdsx_core.h"
#include "handle_table.h"

#include <cstdio>

namespace bdsx {

AddonState* g_state = nullptr;
static std::atomic<AddonState*> g_active_env_state{nullptr};

napi_value throw_error(napi_env env, const char* msg) {
    napi_throw_error(env, nullptr, msg);
    return nullptr;
}

napi_value throw_type_error(napi_env env, const char* msg) {
    napi_throw_type_error(env, nullptr, msg);
    return nullptr;
}

napi_value throw_range_error(napi_env env, const char* msg) {
    napi_throw_range_error(env, nullptr, msg);
    return nullptr;
}

napi_value throw_access_violation(napi_env env, const void* addr) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "Access Violation: 0x%016llX",
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr)));
    napi_throw_error(env, nullptr, buf);
    return nullptr;
}

namespace {

napi_value make_phase2_stub_fn(napi_env env, const char* msg) {
    napi_value fn = nullptr;
    napi_create_function(
        env,
        "phase2Stub",
        NAPI_AUTO_LENGTH,
        [](napi_env env, napi_callback_info info) -> napi_value {
            void* data = nullptr;
            napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data);
            return throw_error(env, data ? static_cast<const char*>(data) : "phase 2");
        },
        const_cast<char*>(msg),
        &fn);
    return fn;
}

napi_value cb_phase2_getter(napi_env env, napi_callback_info info) {
    void* data = nullptr;
    napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data);
    return throw_error(env, data ? static_cast<const char*>(data) : "phase 2");
}

napi_status init_phase2_stubs(napi_env env, napi_value exports) {
    // bedrock_server_exe (out of scope: phase 2)
    {
        napi_value obj = nullptr;
        napi_create_object(env, &obj);
        napi_property_descriptor props[] = {
            {"md5", nullptr, nullptr, cb_phase2_getter, nullptr, nullptr, napi_enumerable, const_cast<char*>("phase 2: bedrock_server_exe.md5")},
            {"argc", nullptr, nullptr, cb_phase2_getter, nullptr, nullptr, napi_enumerable, const_cast<char*>("phase 2: bedrock_server_exe.argc")},
            {"args", nullptr, nullptr, cb_phase2_getter, nullptr, nullptr, napi_enumerable, const_cast<char*>("phase 2: bedrock_server_exe.args")},
            {"argsLine", nullptr, nullptr, cb_phase2_getter, nullptr, nullptr, napi_enumerable, const_cast<char*>("phase 2: bedrock_server_exe.argsLine")},
            {"main", nullptr, nullptr, cb_phase2_getter, nullptr, nullptr, napi_enumerable, const_cast<char*>("phase 2: bedrock_server_exe.main")},
            {"mainOriginal12Bytes", nullptr, nullptr, cb_phase2_getter, nullptr, nullptr, napi_enumerable, const_cast<char*>("phase 2: bedrock_server_exe.mainOriginal12Bytes")},
            {"forceKill", nullptr, nullptr, nullptr, nullptr, make_phase2_stub_fn(env, "phase 2: bedrock_server_exe.forceKill"), napi_default, nullptr},
        };
        napi_define_properties(env, obj, sizeof(props) / sizeof(props[0]), props);
        napi_set_named_property(env, exports, "bedrock_server_exe", obj);
    }

    // pdb (out of scope: phase 2)
    {
        napi_value obj = nullptr;
        napi_create_object(env, &obj);
        napi_set_named_property(env, obj, "getOptions", make_phase2_stub_fn(env, "phase 2: pdb.getOptions"));
        napi_set_named_property(env, obj, "setOptions", make_phase2_stub_fn(env, "phase 2: pdb.setOptions"));
        napi_set_named_property(env, obj, "undecorate", make_phase2_stub_fn(env, "phase 2: pdb.undecorate"));
        napi_set_named_property(env, exports, "pdb", obj);
    }

    // ipfilter (out of scope: phase 2)
    {
        napi_value obj = nullptr;
        napi_create_object(env, &obj);
        const char* methods[] = {
            "add", "addAt", "remove", "clear", "has", "getTime",
            "logTraffic", "setTrafficLimit", "setTrafficLimitPeriod",
            "getLastSender", "init", "entries",
        };
        for (const char* m : methods) {
            napi_set_named_property(env, obj, m, make_phase2_stub_fn(env, "phase 2: ipfilter"));
        }
        napi_set_named_property(env, exports, "ipfilter", obj);
    }

    return napi_ok;
}

void env_cleanup_hook(void* arg) {
    auto* state = static_cast<AddonState*>(arg);
    if (!state || state->shutting_down) return;
    state->shutting_down = true;

    cleanup_uv_async();

    napi_env env = state->env;
#ifdef BDSX_HOST_BUILD
    cleanup_host_subsystems(env);
    host_notify_env_cleanup_ran();
#endif
    if (state->handles) {
        state->handles->shutdown(env);
    }

    auto del = [env](napi_ref& r) {
        if (r) {
            napi_delete_reference(env, r);
            r = nullptr;
        }
    };
    if (state->make_callback_ctx) {
        napi_async_destroy(env, state->make_callback_ctx);
        state->make_callback_ctx = nullptr;
    }
    for (auto& slot : state->stackptr_pool) {
        del(slot.js_ref);
        slot.native_obj = nullptr;
    }
    state->stackptr_pool.clear();
    state->stackptr_pool_depth = 0;

    del(state->make_callback_resource);
    del(state->ctor_void_pointer);
    del(state->ctor_static_pointer);
    del(state->ctor_allocated_pointer);
    del(state->ctor_structure_pointer);
    del(state->ctor_native_pointer);
    del(state->ctor_mtqueue);
    del(state->ptr_brand_ctor);
    del(state->sym_content_size);
    del(state->sym_native_ctor);
    del(state->sym_native_dtor);
    del(state->ctor_runtime_error);
    del(state->runtime_error_handler);
    del(state->jshook_on_error);

    if (g_state == state) {
        g_state = nullptr;
    }
    AddonState* expected = state;
    g_active_env_state.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void instance_data_finalize(napi_env /*env*/, void* data, void* /*hint*/) {
    auto* state = static_cast<AddonState*>(data);
    if (g_state == state) {
        g_state = nullptr;
    }
    AddonState* expected = state;
    g_active_env_state.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    delete state;
}

} // namespace

} // namespace bdsx

extern "C" napi_value bdsx_core_init(napi_env env, napi_value exports) {
    using namespace bdsx;

    auto* state = new AddonState();
    AddonState* expected = nullptr;
    if (!g_active_env_state.compare_exchange_strong(expected, state, std::memory_order_acq_rel)) {
        delete state;
        return throw_error(env, "bdsx_core cannot be loaded in a second environment (worker_thread)");
    }

    state->env = env;
    state->js_thread_id = GetCurrentThreadId();
    state->handles = std::make_shared<HandleTable>();
    g_state = state;

    auto fail_init = [&]() -> napi_value {
        if (g_state == state) g_state = nullptr;
        AddonState* cur = state;
        g_active_env_state.compare_exchange_strong(cur, nullptr, std::memory_order_acq_rel);
        return nullptr;
    };

    if (napi_set_instance_data(env, state, instance_data_finalize, nullptr) != napi_ok) {
        fail_init();
        delete state;
        return nullptr;
    }
    if (napi_add_env_cleanup_hook(env, env_cleanup_hook, state) != napi_ok) {
        return fail_init();
    }

    // Initialize persistent async context for napi_make_callback (zero-JS-on-stack entries).
    napi_value resource_name = nullptr;
    napi_value resource_obj = nullptr;
    napi_create_string_utf8(env, "bdsx_native_callback", NAPI_AUTO_LENGTH, &resource_name);
    napi_create_object(env, &resource_obj);
    napi_create_reference(env, resource_obj, 1, &state->make_callback_resource);
    napi_async_init(env, resource_obj, resource_name, &state->make_callback_ctx);

    if (state->handles->init(env) != napi_ok) return fail_init();
    if (init_pointers(env, exports, state) != napi_ok) return fail_init();
    if (init_cgate(env, exports, state) != napi_ok) return fail_init();
    if (init_chakra_util(env, exports, state) != napi_ok) return fail_init();
    if (init_runtime_error(env, exports, state) != napi_ok) return fail_init();
    if (init_jshook_and_cxx_exception(env, exports, state) != napi_ok) return fail_init();
    if (init_uv_async(env, exports, state) != napi_ok) return fail_init();
    if (init_mtqueue(env, exports, state) != napi_ok) return fail_init();
#ifdef BDSX_HOST_BUILD
    if (init_host_subsystems(env, exports, state) != napi_ok) return fail_init();
#else
    if (init_phase2_stubs(env, exports) != napi_ok) return fail_init();
#endif
#ifndef BDSX_RELEASE_BUILD
    if (init_test_helpers(env, exports, state) != napi_ok) return fail_init();
#endif

    return exports;
}

#ifndef BDSX_HOST_BUILD
NAPI_MODULE_INIT() {
    return bdsx_core_init(env, exports);
}
#endif
