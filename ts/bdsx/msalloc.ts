import { NativePointer, StaticPointer, VoidPointer } from "./core";

const _Big_allocation_threshold = 4096;

let _malloc: ((size: number) => NativePointer) | null = null;
let _free: ((ptr: VoidPointer) => void) | null = null;

function ensureAlloc(): void {
    if (_malloc === null) {
        // Lazy load to avoid circular dependency: dll -> nativetype -> msalloc -> capi -> dll
        const { capi } = require("./capi") as typeof import("./capi");
        _malloc = capi.malloc;
        _free = capi.free;
    }
}

export namespace msAlloc {
    export function allocate(bytes: number): NativePointer {
        ensureAlloc();
        if (bytes >= _Big_allocation_threshold) {
            const raw = _malloc!(bytes + 0x27);
            if (raw.isNull()) return raw;
            const low = raw.getAddressLow() >>> 0;
            const alignedLow = (low + 0x27) & ~0x1f;
            const delta = alignedLow >= low ? alignedLow - low : alignedLow + 0x100000000 - low;
            const aligned = raw.add(delta);
            aligned.setPointer(raw, -8);
            return aligned;
        }
        return _malloc!(bytes);
    }
    export function deallocate(ptr: StaticPointer, bytes: number): void {
        ensureAlloc();
        if (bytes >= _Big_allocation_threshold) {
            ptr = ptr.getPointer(-8);
        }
        _free!(ptr);
    }
}
