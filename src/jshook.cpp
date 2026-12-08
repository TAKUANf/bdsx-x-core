#include "bdsx_core.h"
#include "handle_table.h"

#include <cstdio>
#include <exception>
#include <stdexcept>

namespace bdsx {

namespace {

void invoke_on_error(napi_env env, AddonState* state, napi_value err) noexcept {
    if (state->jshook_on_error) {
        napi_value cb = nullptr;
        if (napi_get_reference_value(env, state->jshook_on_error, &cb) == napi_ok && cb) {
            napi_value undef = nullptr;
            napi_get_undefined(env, &undef);
            napi_value ignored = nullptr;
            bool top_level = (state->js_entry_depth == 0);
            napi_callback_scope cb_scope = nullptr;
            if (top_level && state->make_callback_resource && state->make_callback_ctx) {
                napi_value res_obj = nullptr;
                if (napi_get_reference_value(env, state->make_callback_resource, &res_obj) == napi_ok && res_obj) {
                    napi_open_callback_scope(env, res_obj, state->make_callback_ctx, &cb_scope);
                }
            }
            state->js_entry_depth++;
            napi_status st = napi_call_function(env, undef, cb, 1, &err, &ignored);
            state->js_entry_depth--;
            if (st != napi_ok) {
                // Clear any error thrown by the error handler itself before closing cb_scope
                bool pending = false;
                if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
                    napi_value inner = nullptr;
                    napi_get_and_clear_last_exception(env, &inner);
                }
            }
            if (cb_scope) {
                napi_close_callback_scope(env, cb_scope);
            }
            if (st == napi_ok) return;
        }
    }
    // Fallback: print stack / toString to stderr
    napi_value stack_val = nullptr;
    if (napi_get_named_property(env, err, "stack", &stack_val) != napi_ok || !stack_val) {
        stack_val = err;
    }
    napi_value str_val = nullptr;
    if (napi_coerce_to_string(env, stack_val, &str_val) == napi_ok && str_val) {
        size_t len = 0;
        napi_get_value_string_utf8(env, str_val, nullptr, 0, &len);
        std::string buf(len + 1, '\0');
        napi_get_value_string_utf8(env, str_val, buf.data(), buf.size(), &len);
        std::fprintf(stderr, "%s\n", buf.c_str());
    }
}

napi_value cb_set_on_error(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);

    napi_value prev = nullptr;
    if (g_state->jshook_on_error) {
        napi_get_reference_value(env, g_state->jshook_on_error, &prev);
        napi_delete_reference(env, g_state->jshook_on_error);
        g_state->jshook_on_error = nullptr;
    }
    if (!prev) napi_get_undefined(env, &prev);

    if (argc >= 1) {
        napi_valuetype t = napi_undefined;
        if (napi_typeof(env, argv[0], &t) == napi_ok && t == napi_function) {
            napi_create_reference(env, argv[0], 1, &g_state->jshook_on_error);
        }
    }
    return prev;
}

napi_value cb_get_on_error(napi_env env, napi_callback_info) {
    napi_value cur = nullptr;
    if (g_state->jshook_on_error) {
        napi_get_reference_value(env, g_state->jshook_on_error, &cur);
    }
    if (!cur) napi_get_undefined(env, &cur);
    return cur;
}

napi_value cb_fire_error(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    napi_value err = nullptr;
    if (argc >= 1) err = argv[0]; else napi_get_undefined(env, &err);
    invoke_on_error(env, g_state, err);
    return nullptr;
}

// cxxException native functions
struct BdsxCxxAbort {};

extern "C" void bdsx_cxx_trycatch(void* param, void (*fn)(void*), void (*on_catch)(void*, const char*)) noexcept {
    try {
        fn(param);
    } catch (const char* s) {
        on_catch(param, s ? s : "(null)");
    } catch (const BdsxCxxAbort&) {
        on_catch(param, "bdsx::CxxAbort");
    } catch (const std::exception& e) {
        on_catch(param, e.what());
    } catch (...) {
        on_catch(param, "Unknown exception");
    }
}

void bdsx_cxx_throw() {
    throw BdsxCxxAbort();
}

void bdsx_cxx_throw_string(const char* s) {
    throw s;
}

} // namespace

void jshook_fire_error_handle(uint64_t err_handle) noexcept {
    if (!is_js_thread()) return;
    AddonState* state = g_state;
    napi_env env = state->env;
    napi_handle_scope scope = nullptr;
    if (napi_open_handle_scope(env, &scope) != napi_ok) return;

    napi_value err = state->handles->resolve(env, err_handle);
    // Ownership of the stashed exception handle transfers here; release pin now that `err` is rooted in `scope`.
    state->handles->release_by_handle(env, err_handle);

    if (!err) napi_get_undefined(env, &err);
    invoke_on_error(env, state, err);
    napi_close_handle_scope(env, scope);
}

napi_status init_jshook_and_cxx_exception(napi_env env, napi_value exports, AddonState* /*state*/) {
    napi_value jshook = nullptr;
    napi_status st = napi_create_object(env, &jshook);
    if (st != napi_ok) return st;

    napi_set_named_property(env, jshook, "fireErrorPointer",
                            make_void_pointer(env, reinterpret_cast<const void*>(&jshook_fire_error_handle)));
    napi_property_descriptor jh_props[] = {
        {"setOnError", nullptr, cb_set_on_error, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"getOnError", nullptr, cb_get_on_error, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        {"fireError", nullptr, cb_fire_error, nullptr, nullptr, nullptr, napi_default_method, nullptr},
    };
    st = napi_define_properties(env, jshook, sizeof(jh_props) / sizeof(jh_props[0]), jh_props);
    if (st != napi_ok) return st;
    if ((st = napi_set_named_property(env, exports, "jshook", jshook)) != napi_ok) return st;

    napi_value cxx = nullptr;
    if ((st = napi_create_object(env, &cxx)) != napi_ok) return st;
    napi_set_named_property(env, cxx, "trycatch",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_cxx_trycatch)));
    napi_set_named_property(env, cxx, "cxxthrow",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_cxx_throw)));
    napi_set_named_property(env, cxx, "cxxthrowString",
                            make_void_pointer(env, reinterpret_cast<const void*>(&bdsx_cxx_throw_string)));
    return napi_set_named_property(env, exports, "cxxException", cxx);
}

} // namespace bdsx
