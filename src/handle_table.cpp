#include "handle_table.h"

#include <cmath>
#include <cstring>

namespace bdsx {

HandleTable::~HandleTable() {
    alive_ = false;
}

napi_status HandleTable::init(napi_env env) {
    env_ = env;
    alive_ = true;

    // Reserve slot 0 as unused sentinel so valid indices start at 1.
    obj_slots_.resize(1);
    prim_slots_.resize(1);
    ephemeral_ring_.resize(kEphemeralRingSize);
    frame_stack_.reserve(256);

    napi_value global = nullptr;
    napi_status st = napi_get_global(env, &global);
    if (st != napi_ok) return st;

    // Create internal JS WeakMap + cache .get and .set
    napi_value wm_ctor = nullptr;
    st = napi_get_named_property(env, global, "WeakMap", &wm_ctor);
    if (st != napi_ok) return st;

    napi_value wm = nullptr;
    st = napi_new_instance(env, wm_ctor, 0, nullptr, &wm);
    if (st != napi_ok) return st;

    napi_value wm_get = nullptr, wm_set = nullptr;
    st = napi_get_named_property(env, wm, "get", &wm_get);
    if (st != napi_ok) return st;
    st = napi_get_named_property(env, wm, "set", &wm_set);
    if (st != napi_ok) return st;

    if ((st = napi_create_reference(env, wm, 1, &weakmap_ref_)) != napi_ok) return st;
    if ((st = napi_create_reference(env, wm_get, 1, &weakmap_get_ref_)) != napi_ok) return st;
    if ((st = napi_create_reference(env, wm_set, 1, &weakmap_set_ref_)) != napi_ok) return st;

    // Create internal JS Map + cache .get, .set, .delete for pinned primitives
    napi_value map_ctor = nullptr;
    st = napi_get_named_property(env, global, "Map", &map_ctor);
    if (st != napi_ok) return st;

    napi_value pm = nullptr;
    st = napi_new_instance(env, map_ctor, 0, nullptr, &pm);
    if (st != napi_ok) return st;

    napi_value pm_get = nullptr, pm_set = nullptr, pm_del = nullptr;
    if ((st = napi_get_named_property(env, pm, "get", &pm_get)) != napi_ok) return st;
    if ((st = napi_get_named_property(env, pm, "set", &pm_set)) != napi_ok) return st;
    if ((st = napi_get_named_property(env, pm, "delete", &pm_del)) != napi_ok) return st;

    if ((st = napi_create_reference(env, pm, 1, &primmap_ref_)) != napi_ok) return st;
    if ((st = napi_create_reference(env, pm_get, 1, &primmap_get_ref_)) != napi_ok) return st;
    if ((st = napi_create_reference(env, pm_set, 1, &primmap_set_ref_)) != napi_ok) return st;
    if ((st = napi_create_reference(env, pm_del, 1, &primmap_delete_ref_)) != napi_ok) return st;

    return napi_ok;
}

void HandleTable::shutdown(napi_env env) noexcept {
    if (!alive_) return;
    alive_ = false;

    for (size_t i = 1; i < obj_slots_.size(); ++i) {
        if (obj_slots_[i].ref) {
            napi_delete_reference(env, obj_slots_[i].ref);
            obj_slots_[i].ref = nullptr;
        }
        obj_slots_[i].in_use = false;
        obj_slots_[i].pin_count = 0;
    }
    for (size_t i = 1; i < prim_slots_.size(); ++i) {
        if (prim_slots_[i].box_ref) {
            napi_delete_reference(env, prim_slots_[i].box_ref);
            prim_slots_[i].box_ref = nullptr;
        }
        prim_slots_[i].in_use = false;
        prim_slots_[i].pin_count = 0;
    }
    for (auto& slot : ephemeral_ring_) {
        if (slot.box_ref) {
            napi_delete_reference(env, slot.box_ref);
            slot.box_ref = nullptr;
        }
        slot.in_use = false;
    }
    auto del = [env](napi_ref& r) {
        if (r) {
            napi_delete_reference(env, r);
            r = nullptr;
        }
    };
    del(weakmap_ref_);
    del(weakmap_get_ref_);
    del(weakmap_set_ref_);
    del(primmap_ref_);
    del(primmap_get_ref_);
    del(primmap_set_ref_);
    del(primmap_delete_ref_);
    frame_stack_.clear();
}

void HandleTable::object_finalizer(napi_env env, void* finalize_data, void* /*finalize_hint*/) {
    std::unique_ptr<FinalizerCookie> cookie(static_cast<FinalizerCookie*>(finalize_data));
    auto tbl = cookie->table.lock();
    if (!tbl || !tbl->alive_) return;

    uint32_t idx = cookie->slot_index;
    if (idx == 0 || idx >= tbl->obj_slots_.size()) return;
    ObjectSlot& slot = tbl->obj_slots_[idx];
    if (!slot.in_use || slot.generation != cookie->generation) return;

    if (slot.ref) {
        napi_delete_reference(env, slot.ref);
        slot.ref = nullptr;
    }
    slot.in_use = false;
    slot.pin_count = 0;
    slot.generation = (slot.generation + 1u) & 0xFFFFFFu;
    if (slot.generation == 0) slot.generation = 1;
    tbl->obj_free_.push_back(idx);
}

bool HandleTable::is_object_like(napi_env env, napi_value val, napi_valuetype* out_type) noexcept {
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, val, &t) != napi_ok) {
        if (out_type) *out_type = napi_undefined;
        return false;
    }
    if (out_type) *out_type = t;
    return t == napi_object || t == napi_function;
}

bool HandleTable::try_inline_handle(napi_env env, napi_value val, uint64_t* out_handle) noexcept {
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, val, &t) != napi_ok) return false;
    switch (t) {
        case napi_undefined:
            *out_handle = kHandleUndefined;
            return true;
        case napi_null:
            *out_handle = kHandleNull;
            return true;
        case napi_boolean: {
            bool b = false;
            napi_get_value_bool(env, val, &b);
            *out_handle = b ? kHandleTrue : kHandleFalse;
            return true;
        }
        case napi_number: {
            double d = 0.0;
            if (napi_get_value_double(env, val, &d) != napi_ok) return false;
            if (std::isfinite(d) && d >= -2147483648.0 && d <= 2147483647.0) {
                int32_t i = static_cast<int32_t>(d);
                if (static_cast<double>(i) == d && !(d == 0.0 && std::signbit(d))) {
                    *out_handle = (static_cast<uint64_t>(kTagInt32) << 56) | static_cast<uint32_t>(i);
                    return true;
                }
            }
            return false;
        }
        default:
            return false;
    }
}

uint32_t HandleTable::weakmap_get(napi_env env, napi_value key) noexcept {
    napi_value wm = nullptr, fn = nullptr, res = nullptr;
    if (napi_get_reference_value(env, weakmap_ref_, &wm) != napi_ok || !wm) return 0;
    if (napi_get_reference_value(env, weakmap_get_ref_, &fn) != napi_ok || !fn) return 0;
    if (napi_call_function(env, wm, fn, 1, &key, &res) != napi_ok || !res) return 0;
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, res, &t) != napi_ok || t != napi_number) return 0;
    uint32_t idx = 0;
    if (napi_get_value_uint32(env, res, &idx) != napi_ok) return 0;
    return idx;
}

void HandleTable::weakmap_set(napi_env env, napi_value key, uint32_t index) noexcept {
    napi_value wm = nullptr, fn = nullptr, idx_val = nullptr;
    if (napi_get_reference_value(env, weakmap_ref_, &wm) != napi_ok || !wm) return;
    if (napi_get_reference_value(env, weakmap_set_ref_, &fn) != napi_ok || !fn) return;
    if (napi_create_uint32(env, index, &idx_val) != napi_ok) return;
    napi_value args[2] = {key, idx_val};
    napi_value ignored = nullptr;
    napi_call_function(env, wm, fn, 2, args, &ignored);
}

uint32_t HandleTable::primmap_get(napi_env env, napi_value key) noexcept {
    napi_value pm = nullptr, fn = nullptr, res = nullptr;
    if (napi_get_reference_value(env, primmap_ref_, &pm) != napi_ok || !pm) return 0;
    if (napi_get_reference_value(env, primmap_get_ref_, &fn) != napi_ok || !fn) return 0;
    if (napi_call_function(env, pm, fn, 1, &key, &res) != napi_ok || !res) return 0;
    napi_valuetype t = napi_undefined;
    if (napi_typeof(env, res, &t) != napi_ok || t != napi_number) return 0;
    uint32_t idx = 0;
    if (napi_get_value_uint32(env, res, &idx) != napi_ok) return 0;
    return idx;
}

void HandleTable::primmap_set(napi_env env, napi_value key, uint32_t index) noexcept {
    napi_value pm = nullptr, fn = nullptr, idx_val = nullptr;
    if (napi_get_reference_value(env, primmap_ref_, &pm) != napi_ok || !pm) return;
    if (napi_get_reference_value(env, primmap_set_ref_, &fn) != napi_ok || !fn) return;
    if (napi_create_uint32(env, index, &idx_val) != napi_ok) return;
    napi_value args[2] = {key, idx_val};
    napi_value ignored = nullptr;
    napi_call_function(env, pm, fn, 2, args, &ignored);
}

void HandleTable::primmap_delete(napi_env env, napi_value key) noexcept {
    napi_value pm = nullptr, fn = nullptr, ignored = nullptr;
    if (napi_get_reference_value(env, primmap_ref_, &pm) != napi_ok || !pm) return;
    if (napi_get_reference_value(env, primmap_delete_ref_, &fn) != napi_ok || !fn) return;
    napi_call_function(env, pm, fn, 1, &key, &ignored);
}

uint32_t HandleTable::alloc_object_slot(napi_env env, napi_value obj, bool pinned) {
    uint32_t idx = 0;
    if (!obj_free_.empty()) {
        idx = obj_free_.back();
        obj_free_.pop_back();
    } else {
        idx = static_cast<uint32_t>(obj_slots_.size());
        obj_slots_.emplace_back();
    }
    ObjectSlot& slot = obj_slots_[idx];
    slot.in_use = true;
    slot.pin_count = pinned ? 1u : 0u;
    if (slot.generation == 0) slot.generation = 1;

    napi_status st = napi_create_reference(env, obj, pinned ? 1u : 0u, &slot.ref);
    if (st != napi_ok) {
        slot.in_use = false;
        slot.pin_count = 0;
        obj_free_.push_back(idx);
        return 0;
    }

    auto* cookie = new FinalizerCookie{weak_from_this(), idx, slot.generation};
    st = napi_add_finalizer(env, obj, cookie, object_finalizer, nullptr, nullptr);
    if (st != napi_ok) {
        delete cookie;
        // Still valid, though uncollectible slot if add_finalizer somehow failed
    }

    weakmap_set(env, obj, idx);
    return idx;
}

uint32_t HandleTable::alloc_pinned_prim_slot(napi_env env, napi_value prim) {
    uint32_t idx = 0;
    if (!prim_free_.empty()) {
        idx = prim_free_.back();
        prim_free_.pop_back();
    } else {
        idx = static_cast<uint32_t>(prim_slots_.size());
        prim_slots_.emplace_back();
    }
    PrimSlot& slot = prim_slots_[idx];
    slot.in_use = true;
    slot.pin_count = 1;
    if (slot.generation == 0) slot.generation = 1;

    napi_value box = nullptr;
    napi_create_array_with_length(env, 1, &box);
    napi_set_element(env, box, 0, prim);
    napi_create_reference(env, box, 1, &slot.box_ref);

    primmap_set(env, prim, idx);
    return idx;
}

uint64_t HandleTable::alloc_ephemeral_prim_handle(napi_env env, napi_value prim) {
    uint32_t idx = ephemeral_cursor_;
    ephemeral_cursor_ = (ephemeral_cursor_ + 1u) % kEphemeralRingSize;

    PrimSlot& slot = ephemeral_ring_[idx];
    if (slot.box_ref) {
        napi_delete_reference(env, slot.box_ref);
        slot.box_ref = nullptr;
    }
    slot.generation = (slot.generation + 1u) & 0xFFFFFFu;
    if (slot.generation == 0) slot.generation = 1;
    slot.in_use = true;

    napi_value box = nullptr;
    napi_create_array_with_length(env, 1, &box);
    napi_set_element(env, box, 0, prim);
    napi_create_reference(env, box, 1, &slot.box_ref);

    return make_handle(kTagEphemeralPrimSlot, slot.generation, idx);
}

uint64_t HandleTable::to_handle(napi_env env, napi_value val) {
    uint64_t inline_h = 0;
    if (try_inline_handle(env, val, &inline_h)) {
        return inline_h;
    }
    if (is_object_like(env, val, nullptr)) {
        uint32_t idx = weakmap_get(env, val);
        if (idx == 0 || idx >= obj_slots_.size() || !obj_slots_[idx].in_use) {
            idx = alloc_object_slot(env, val, false);
            if (idx == 0) return 0;
        }
        return make_handle(kTagObjectSlot, obj_slots_[idx].generation, idx);
    }
    // Non-int32 primitive (double, string, symbol, bigint)
    uint32_t pidx = primmap_get(env, val);
    if (pidx != 0 && pidx < prim_slots_.size() && prim_slots_[pidx].in_use) {
        return make_handle(kTagPinnedPrimSlot, prim_slots_[pidx].generation, pidx);
    }
    return alloc_ephemeral_prim_handle(env, val);
}

uint32_t HandleTable::add_ref(napi_env env, napi_value val, uint64_t* out_handle) {
    uint64_t inline_h = 0;
    if (try_inline_handle(env, val, &inline_h)) {
        if (out_handle) *out_handle = inline_h;
        return 1;
    }
    if (is_object_like(env, val, nullptr)) {
        uint32_t idx = weakmap_get(env, val);
        if (idx != 0 && idx < obj_slots_.size() && obj_slots_[idx].in_use) {
            ObjectSlot& slot = obj_slots_[idx];
            if (slot.pin_count == 0) {
                napi_reference_ref(env, slot.ref, nullptr);
            }
            slot.pin_count++;
            if (out_handle) *out_handle = make_handle(kTagObjectSlot, slot.generation, idx);
            return slot.pin_count;
        }
        idx = alloc_object_slot(env, val, true);
        if (idx == 0) return 0;
        if (out_handle) *out_handle = make_handle(kTagObjectSlot, obj_slots_[idx].generation, idx);
        return 1;
    }
    // Non-int32 primitive
    uint32_t pidx = primmap_get(env, val);
    if (pidx != 0 && pidx < prim_slots_.size() && prim_slots_[pidx].in_use) {
        PrimSlot& slot = prim_slots_[pidx];
        slot.pin_count++;
        if (out_handle) *out_handle = make_handle(kTagPinnedPrimSlot, slot.generation, pidx);
        return slot.pin_count;
    }
    pidx = alloc_pinned_prim_slot(env, val);
    if (out_handle) *out_handle = make_handle(kTagPinnedPrimSlot, prim_slots_[pidx].generation, pidx);
    return 1;
}

uint32_t HandleTable::release_ref(napi_env env, napi_value val) {
    uint64_t inline_h = 0;
    if (try_inline_handle(env, val, &inline_h)) {
        return 0;
    }
    if (is_object_like(env, val, nullptr)) {
        uint32_t idx = weakmap_get(env, val);
        if (idx == 0 || idx >= obj_slots_.size() || !obj_slots_[idx].in_use) return 0;
        ObjectSlot& slot = obj_slots_[idx];
        if (slot.pin_count > 0) {
            slot.pin_count--;
            if (slot.pin_count == 0) {
                napi_reference_unref(env, slot.ref, nullptr);
            }
        }
        return slot.pin_count;
    }
    uint32_t pidx = primmap_get(env, val);
    if (pidx == 0 || pidx >= prim_slots_.size() || !prim_slots_[pidx].in_use) return 0;
    PrimSlot& slot = prim_slots_[pidx];
    if (slot.pin_count > 0) {
        slot.pin_count--;
        if (slot.pin_count == 0) {
            primmap_delete(env, val);
            if (slot.box_ref) {
                napi_delete_reference(env, slot.box_ref);
                slot.box_ref = nullptr;
            }
            slot.in_use = false;
            slot.generation = (slot.generation + 1u) & 0xFFFFFFu;
            if (slot.generation == 0) slot.generation = 1;
            prim_free_.push_back(pidx);
        }
    }
    return slot.pin_count;
}

uint32_t HandleTable::release_by_handle(napi_env env, uint64_t h) {
    uint8_t tag = handle_tag(h);
    uint32_t idx = handle_index(h);
    uint32_t gen = handle_gen(h);

    if (tag == kTagObjectSlot) {
        if (idx == 0 || idx >= obj_slots_.size()) return 0;
        ObjectSlot& slot = obj_slots_[idx];
        if (!slot.in_use || slot.generation != gen) return 0;
        if (slot.pin_count > 0) {
            slot.pin_count--;
            if (slot.pin_count == 0) {
                napi_reference_unref(env, slot.ref, nullptr);
            }
        }
        return slot.pin_count;
    }
    if (tag == kTagPinnedPrimSlot) {
        if (idx == 0 || idx >= prim_slots_.size()) return 0;
        PrimSlot& slot = prim_slots_[idx];
        if (!slot.in_use || slot.generation != gen) return 0;
        if (slot.pin_count > 0) {
            slot.pin_count--;
            if (slot.pin_count == 0) {
                napi_value box = nullptr;
                if (slot.box_ref && napi_get_reference_value(env, slot.box_ref, &box) == napi_ok && box) {
                    napi_value prim = nullptr;
                    if (napi_get_element(env, box, 0, &prim) == napi_ok && prim) {
                        primmap_delete(env, prim);
                    }
                }
                if (slot.box_ref) {
                    napi_delete_reference(env, slot.box_ref);
                    slot.box_ref = nullptr;
                }
                slot.in_use = false;
                slot.generation = (slot.generation + 1u) & 0xFFFFFFu;
                if (slot.generation == 0) slot.generation = 1;
                prim_free_.push_back(idx);
            }
        }
        return slot.pin_count;
    }
    return 0;
}

uint64_t HandleTable::push_frame(napi_value val) {
    uint32_t idx = static_cast<uint32_t>(frame_stack_.size());
    frame_stack_.push_back(val);
    return (static_cast<uint64_t>(kTagFrame) << 56) | static_cast<uint64_t>(idx);
}

napi_value HandleTable::resolve(napi_env env, uint64_t h) noexcept {
    napi_value out = nullptr;
    if (h == 0 || h == kHandleUndefined) {
        napi_get_undefined(env, &out);
        return out;
    }
    if (h == kHandleNull) {
        napi_get_null(env, &out);
        return out;
    }
    if (h == kHandleFalse) {
        napi_get_boolean(env, false, &out);
        return out;
    }
    if (h == kHandleTrue) {
        napi_get_boolean(env, true, &out);
        return out;
    }

    uint8_t tag = handle_tag(h);
    uint32_t idx = handle_index(h);
    uint32_t gen = handle_gen(h);

    switch (tag) {
        case kTagInt32: {
            int32_t v = static_cast<int32_t>(idx);
            napi_create_int32(env, v, &out);
            return out;
        }
        case kTagFrame: {
            if (idx < frame_stack_.size()) {
                return frame_stack_[idx];
            }
            return nullptr;
        }
        case kTagObjectSlot: {
            if (idx == 0 || idx >= obj_slots_.size()) return nullptr;
            ObjectSlot& slot = obj_slots_[idx];
            if (!slot.in_use || slot.generation != gen || !slot.ref) return nullptr;
            if (napi_get_reference_value(env, slot.ref, &out) != napi_ok) return nullptr;
            return out; // nullptr if weak ref was collected before finalizer ran
        }
        case kTagPinnedPrimSlot: {
            if (idx == 0 || idx >= prim_slots_.size()) return nullptr;
            PrimSlot& slot = prim_slots_[idx];
            if (!slot.in_use || slot.generation != gen || !slot.box_ref) return nullptr;
            napi_value box = nullptr;
            if (napi_get_reference_value(env, slot.box_ref, &box) != napi_ok || !box) return nullptr;
            if (napi_get_element(env, box, 0, &out) != napi_ok) return nullptr;
            return out;
        }
        case kTagEphemeralPrimSlot: {
            if (idx >= ephemeral_ring_.size()) return nullptr;
            PrimSlot& slot = ephemeral_ring_[idx];
            if (!slot.in_use || slot.generation != gen || !slot.box_ref) return nullptr;
            napi_value box = nullptr;
            if (napi_get_reference_value(env, slot.box_ref, &box) != napi_ok || !box) return nullptr;
            if (napi_get_element(env, box, 0, &out) != napi_ok) return nullptr;
            return out;
        }
        default:
            return nullptr;
    }
}

size_t HandleTable::live_object_slots() const noexcept {
    size_t count = 0;
    for (size_t i = 1; i < obj_slots_.size(); ++i) {
        if (obj_slots_[i].in_use) count++;
    }
    return count;
}

size_t HandleTable::pinned_object_slots() const noexcept {
    size_t count = 0;
    for (size_t i = 1; i < obj_slots_.size(); ++i) {
        if (obj_slots_[i].in_use && obj_slots_[i].pin_count > 0) count++;
    }
    return count;
}

} // namespace bdsx
