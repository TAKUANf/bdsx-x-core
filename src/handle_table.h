#pragma once

#include "bdsx_core.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace bdsx {

/*
 * 64-bit Handle Encoding (NEVER a raw V8 heap address):
 *   0x0000000000000000 : null / invalid sentinel (resolves to undefined)
 *   0xB1_000000_0000000X : immutable primitive singletons
 *       1 = undefined, 2 = null, 3 = false, 4 = true
 *   0xB2_000000_XXXXXXXX : inline int32_t (low 32 bits = bit pattern of int32_t)
 *   0xBA_000000_XXXXXXXX : call-frame local handle (index into active FrameHandles stack;
 *                          only used internally across a single napi_handle_scope)
 *   0xBD_GGGGGG_IIIIIIII : object/function slot in HandleTable (index = 1..N, gen = 24-bit)
 *                          Backed by napi_ref (weak when pin_count==0, strong when pin_count>0),
 *                          identity-mapped via JS WeakMap, and reclaimed via napi_add_finalizer.
 *   0xBE_GGGGGG_IIIIIIII : pinned boxed primitive (double / string / symbol / bigint) slot
 *                          Backed by { v: primitive } + strong napi_ref + JS Map<prim, index>.
 *   0xBF_GGGGGG_IIIIIIII : ephemeral boxed primitive slot in a bounded ring (4096 entries)
 *                          for unpinned double/string/symbol/bigint passed via setJsValueRef / asJsValueRef.
 */
constexpr uint8_t kTagSingleton = 0xB1;
constexpr uint8_t kTagInt32 = 0xB2;
constexpr uint8_t kTagFrame = 0xBA;
constexpr uint8_t kTagObjectSlot = 0xBD;
constexpr uint8_t kTagPinnedPrimSlot = 0xBE;
constexpr uint8_t kTagEphemeralPrimSlot = 0xBF;

constexpr uint64_t kHandleUndefined = (static_cast<uint64_t>(kTagSingleton) << 56) | 1ULL;
constexpr uint64_t kHandleNull = (static_cast<uint64_t>(kTagSingleton) << 56) | 2ULL;
constexpr uint64_t kHandleFalse = (static_cast<uint64_t>(kTagSingleton) << 56) | 3ULL;
constexpr uint64_t kHandleTrue = (static_cast<uint64_t>(kTagSingleton) << 56) | 4ULL;

inline uint8_t handle_tag(uint64_t h) noexcept {
    return static_cast<uint8_t>(h >> 56);
}
inline uint32_t handle_index(uint64_t h) noexcept {
    return static_cast<uint32_t>(h & 0xFFFFFFFFu);
}
inline uint32_t handle_gen(uint64_t h) noexcept {
    return static_cast<uint32_t>((h >> 32) & 0xFFFFFFu);
}
inline uint64_t make_handle(uint8_t tag, uint32_t gen, uint32_t index) noexcept {
    return (static_cast<uint64_t>(tag) << 56) |
           (static_cast<uint64_t>(gen & 0xFFFFFFu) << 32) |
           static_cast<uint64_t>(index);
}

class HandleTable : public std::enable_shared_from_this<HandleTable> {
public:
    static constexpr uint32_t kEphemeralRingSize = 4096;

    HandleTable() = default;
    ~HandleTable();

    napi_status init(napi_env env);
    void shutdown(napi_env env) noexcept;

    // Persistent / weak handle operations exposed through chakraUtil & StaticPointer.*JsValueRef
    uint64_t to_handle(napi_env env, napi_value val);
    uint32_t add_ref(napi_env env, napi_value val, uint64_t* out_handle = nullptr);
    uint32_t release_ref(napi_env env, napi_value val);
    uint32_t release_by_handle(napi_env env, uint64_t handle);

    // Resolve any handle (0, singleton, int32, frame, object, pinned-prim, ephemeral-prim) to napi_value.
    // Returns nullptr if invalid/stale.
    napi_value resolve(napi_env env, uint64_t handle) noexcept;

    // Frame-local zero-overhead handles valid only within the active napi_handle_scope.
    uint64_t push_frame(napi_value val);
    size_t frame_mark() const noexcept { return frame_stack_.size(); }
    void frame_restore(size_t mark) noexcept {
        if (mark <= frame_stack_.size()) {
            frame_stack_.resize(mark);
        }
    }

    // Diagnostics for tests
    size_t live_object_slots() const noexcept;
    size_t pinned_object_slots() const noexcept;
    size_t total_object_slots() const noexcept { return obj_slots_.size(); }

private:
    struct ObjectSlot {
        napi_ref ref = nullptr;
        uint32_t generation = 1;
        uint32_t pin_count = 0;
        bool in_use = false;
    };

    struct PrimSlot {
        napi_ref box_ref = nullptr; // strong ref to 1-element JS Array [val]
        uint32_t generation = 1;
        uint32_t pin_count = 0;
        bool in_use = false;
    };

    struct FinalizerCookie {
        std::weak_ptr<HandleTable> table;
        uint32_t slot_index = 0;
        uint32_t generation = 0;
    };

    static void object_finalizer(napi_env env, void* finalize_data, void* finalize_hint);

    bool is_object_like(napi_env env, napi_value val, napi_valuetype* out_type) noexcept;
    bool try_inline_handle(napi_env env, napi_value val, uint64_t* out_handle) noexcept;

    // WeakMap<object, slotIndex> helpers
    uint32_t weakmap_get(napi_env env, napi_value key) noexcept;
    void weakmap_set(napi_env env, napi_value key, uint32_t index) noexcept;

    // Map<primitive, slotIndex> helpers
    uint32_t primmap_get(napi_env env, napi_value key) noexcept;
    void primmap_set(napi_env env, napi_value key, uint32_t index) noexcept;
    void primmap_delete(napi_env env, napi_value key) noexcept;

    uint32_t alloc_object_slot(napi_env env, napi_value obj, bool pinned);
    uint32_t alloc_pinned_prim_slot(napi_env env, napi_value prim);
    uint64_t alloc_ephemeral_prim_handle(napi_env env, napi_value prim);

    napi_env env_ = nullptr;
    bool alive_ = false;

    // JS WeakMap + methods (for object/function identity without pinning)
    napi_ref weakmap_ref_ = nullptr;
    napi_ref weakmap_get_ref_ = nullptr;
    napi_ref weakmap_set_ref_ = nullptr;

    // JS Map + methods (for pinned primitive identity)
    napi_ref primmap_ref_ = nullptr;
    napi_ref primmap_get_ref_ = nullptr;
    napi_ref primmap_set_ref_ = nullptr;
    napi_ref primmap_delete_ref_ = nullptr;

    std::vector<ObjectSlot> obj_slots_;
    std::vector<uint32_t> obj_free_;

    std::vector<PrimSlot> prim_slots_;
    std::vector<uint32_t> prim_free_;

    std::vector<PrimSlot> ephemeral_ring_;
    uint32_t ephemeral_cursor_ = 0;

    std::vector<napi_value> frame_stack_;
};

// RAII guard for frame-local handle scope
class FrameHandleGuard {
public:
    explicit FrameHandleGuard(HandleTable* tbl) noexcept
        : table_(tbl), mark_(tbl ? tbl->frame_mark() : 0) {}
    ~FrameHandleGuard() noexcept {
        if (table_) table_->frame_restore(mark_);
    }
    FrameHandleGuard(const FrameHandleGuard&) = delete;
    FrameHandleGuard& operator=(const FrameHandleGuard&) = delete;

private:
    HandleTable* table_;
    size_t mark_;
};

} // namespace bdsx
