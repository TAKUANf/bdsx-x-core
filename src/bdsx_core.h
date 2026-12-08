#pragma once

#ifndef NAPI_VERSION
#define NAPI_VERSION 8
#endif

#include <node_api.h>
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace bdsx {

// Unique 128-bit N-API type tag identifying any BDSX VoidPointer (or subclass) wrapper.
constexpr napi_type_tag kPointerTypeTag = {
    0x4244535850545231ULL, // "BDSXPTR1"
    0x56384E4150493031ULL  // "V8NAPI01"
};

constexpr uint64_t kPointerMagic = 0x4244535850545200ULL; // "BDSXPTR\0"

enum class PointerKind : uint8_t {
    Void = 0,
    Static = 1,
    Allocated = 2,
    Structure = 3,
    Native = 4,
    MultiThreadQueue = 5,
};

// Native backing object wrapped onto every VoidPointer / subclass JS instance.
// IMPORTANT: asmcode.asm (pointer_np2js & callNativeFunction) accesses m_address at offset +0x10!
struct PointerObject {
    uint64_t magic;            // +0x00
    uint64_t flags;            // +0x08 (low 8 bits = PointerKind)
    uint8_t* address;          // +0x10 (MUST stay at +0x10!)
    void* owned_buf;           // +0x18 (aligned buffer for AllocatedPointer / StructurePointer(true))
    void (*dtor_fn)(void*);    // +0x20 (nativeDtor for StructurePointer(true))
    size_t owned_size;         // +0x28
    // Lifetime tracking, used by pointers.cpp only (see "PointerObject lifetime" there).
    uint64_t track_slot = 0;   // +0x30
    uint32_t track_state = 0;  // +0x38

    PointerKind kind() const noexcept {
        return static_cast<PointerKind>(flags & 0xFFu);
    }
};

static_assert(offsetof(PointerObject, address) == 0x10,
              "PointerObject::address must be at offset +0x10 for asmcode.asm compatibility");

// Encoding enum values matching bdsx/common.ts
namespace Encoding {
constexpr int kUtf16 = -2;
constexpr int kBuffer = -1;
constexpr int kUtf8 = 0;
constexpr int kNone = 1;
constexpr int kAnsi = 2;
} // namespace Encoding

// ChakraCore JsErrorCode values expected by asmcode.asm
constexpr uint32_t kJsNoError = 0x0;
constexpr uint32_t kJsErrorInvalidArgument = 0x10001;
constexpr uint32_t kJsErrorNoCurrentContext = 0x10003;
constexpr uint32_t kJsErrorScriptException = 0x30001;
constexpr uint32_t kJsErrorFatal = 0x40001;

class HandleTable;

struct TempStackPtr {
    napi_ref js_ref = nullptr;
    PointerObject* native_obj = nullptr;
};

struct AddonState {
    napi_env env = nullptr;
    DWORD js_thread_id = 0;
    int js_entry_depth = 0;
    int in_trampoline_depth = 0;
    bool trampoline_js_error = false;
    bool shutting_down = false;

    napi_async_context make_callback_ctx = nullptr;
    napi_ref make_callback_resource = nullptr;

    // Class constructor refs
    napi_ref ctor_void_pointer = nullptr;
    napi_ref ctor_static_pointer = nullptr;
    napi_ref ctor_allocated_pointer = nullptr;
    napi_ref ctor_structure_pointer = nullptr;
    napi_ref ctor_native_pointer = nullptr;
    napi_ref ctor_mtqueue = nullptr;
    napi_ref ptr_brand_ctor = nullptr;
    uint64_t native_pointer_handle = 0;

    // Reusable depth-indexed NativePointer pool for callNativeFunction & callJsFunction stackptr
    std::vector<TempStackPtr> stackptr_pool;
    size_t stackptr_pool_depth = 0;

    // StructurePointer symbol refs
    napi_ref sym_content_size = nullptr;
    napi_ref sym_native_ctor = nullptr;
    napi_ref sym_native_dtor = nullptr;

    // RuntimeError class & handler refs (Priority 2)
    napi_ref ctor_runtime_error = nullptr;
    napi_ref runtime_error_handler = nullptr;

    // jshook error listener ref (Priority 2)
    napi_ref jshook_on_error = nullptr;

    // Stashed JS exception handle from callJsFunctionBridge (retrieved by JsGetAndClearException)
    uint64_t last_exception_handle = 0;

    // Handle table (owned via shared_ptr so GC finalizers during shutdown are always safe)
    std::shared_ptr<HandleTable> handles;
};

// Global active addon state (single env, single JS thread per design decision #4)
extern AddonState* g_state;

inline bool is_js_thread() noexcept {
    return g_state != nullptr && !g_state->shutting_down && GetCurrentThreadId() == g_state->js_thread_id;
}

// Helper utilities
napi_value throw_error(napi_env env, const char* msg);
napi_value throw_type_error(napi_env env, const char* msg);
napi_value throw_range_error(napi_env env, const char* msg);
napi_value throw_access_violation(napi_env env, const void* addr);

// Unwrap any VoidPointer (or subclass) JS value safely; returns nullptr if not a VoidPointer.
PointerObject* unwrap_pointer(napi_env env, napi_value val) noexcept;

// Create new pointer instances directly from C++
napi_value make_void_pointer(napi_env env, const void* addr);
napi_value make_static_pointer(napi_env env, const void* addr);
napi_value make_native_pointer(napi_env env, const void* addr);
napi_value make_pointer_as_ctor(napi_env env, napi_value ctor, const void* addr);

// Explicit UB-free conversions from double to int64 / uint64 (D6).
inline int64_t double_to_int64_explicit(double d) noexcept {
    constexpr double kNegTwo63 = -9223372036854775808.0;
    constexpr double kTwo63 = 9223372036854775808.0;
    if (!std::isfinite(d) || d < kNegTwo63 || d >= kTwo63) {
        return static_cast<int64_t>(0x8000000000000000ULL);
    }
    return static_cast<int64_t>(d);
}

inline uint64_t double_to_uint64_explicit(double d) noexcept {
    constexpr double kNegTwo63 = -9223372036854775808.0;
    constexpr double kTwo63 = 9223372036854775808.0;
    constexpr double kTwo64 = 18446744073709551616.0;
    if (!std::isfinite(d) || d < kNegTwo63 || d >= kTwo64) {
        return 0x8000000000000000ULL;
    }
    if (d < 0.0) {
        return static_cast<uint64_t>(static_cast<int64_t>(d));
    }
    if (d >= kTwo63) {
        return static_cast<uint64_t>(d - kTwo63) + 0x8000000000000000ULL;
    }
    return static_cast<uint64_t>(d);
}

// Extract raw buffer view from ArrayBuffer / TypedArray / DataView (returns false if not Bufferable)
bool extract_bufferable(napi_env env, napi_value val, uint8_t** data_out, size_t* len_out) noexcept;

// UTF-8 / UTF-16 / ANSI helpers
int bdsx_to_wide(const char* src, int srclen, char16_t* dest, int destlen) noexcept;
int bdsx_to_utf8(const char16_t* src, int srclen, char* dest, int destlen) noexcept;

// Subsystem initializers
napi_status init_pointers(napi_env env, napi_value exports, AddonState* state);
napi_status init_cgate(napi_env env, napi_value exports, AddonState* state);
napi_status init_chakra_util(napi_env env, napi_value exports, AddonState* state);
napi_status init_runtime_error(napi_env env, napi_value exports, AddonState* state);
napi_status init_jshook_and_cxx_exception(napi_env env, napi_value exports, AddonState* state);
napi_status init_uv_async(napi_env env, napi_value exports, AddonState* state);
napi_status init_mtqueue(napi_env env, napi_value exports, AddonState* state);
napi_status init_test_helpers(napi_env env, napi_value exports, AddonState* state);

#ifndef BDSX_RELEASE_BUILD
// For the tests: pointer objects not known to be collected, collected ones whose buffer waits for
// the event loop, and the bytes accounted for those.
void pointer_tracker_stats(size_t out[3]) noexcept;
#endif

// Clean up subsystems on env teardown
void cleanup_uv_async() noexcept;

// Internal cross-module entry points
void jshook_fire_error_handle(uint64_t err_handle) noexcept;

// SEH RuntimeError support used by JsCreateFunction trampoline
struct SehFaultInfo {
    bool faulted = false;
    DWORD code = 0;
    DWORD num_params = 0;
    ULONG_PTR params[EXCEPTION_MAXIMUM_PARAMETERS] = {};
    void* frames[64] = {};
    USHORT frame_count = 0;
    DWORD thread_id = 0;
};

int seh_capture_filter_impl(EXCEPTION_POINTERS* ep, SehFaultInfo* out) noexcept;
napi_value build_runtime_error_from_fault(napi_env env, const SehFaultInfo& fault);

#ifdef BDSX_HOST_BUILD
// Host-mode bridges implemented in host/ (keeping core Node-API only!)
napi_status init_host_subsystems(napi_env env, napi_value exports, AddonState* state);
void cleanup_host_subsystems(napi_env env) noexcept;
void host_notify_env_cleanup_ran() noexcept;
extern "C" void bdsx_node_loop(uint64_t deadline_ns) noexcept;
extern "C" void bdsx_node_loop_once() noexcept;
void drain_async_queue_top_level() noexcept;
bool has_pending_async_tasks() noexcept;
void post_async_plain_task(void (*fn)()) noexcept;
int bdsx_host_seh_filter(EXCEPTION_POINTERS* ep) noexcept;

// Shared DbgHelp helpers (synchronized by sehandler.cpp's g_sym_mu)
uint32_t bdsx_pdb_get_options() noexcept;
uint32_t bdsx_pdb_set_options(uint32_t opts) noexcept;
bool bdsx_pdb_undecorate_w(const wchar_t* decorated, wchar_t* out_buf, uint32_t out_cap) noexcept;
bool bdsx_pdb_undecorate_w_flags(const wchar_t* decorated, wchar_t* out_buf, uint32_t out_cap, uint32_t flags) noexcept;
#endif

} // namespace bdsx

// Module entry point shared between NAPI_MODULE_INIT (phase 1) and node::AddLinkedBinding (phase 2).
extern "C" napi_value bdsx_core_init(napi_env env, napi_value exports);
