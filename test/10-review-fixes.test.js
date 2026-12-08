"use strict";

const assert = require("assert");
const path = require("path");
const { Worker } = require("worker_threads");

const core = require("../ts/bdsx/core");
const { Encoding } = require("../ts/bdsx/common");
const { CxxStringWrapper } = require("../ts/bdsx/pointer");
const { makefunc } = require("../ts/bdsx/makefunc");
const { void_t, int32_t, bool_t } = require("../ts/bdsx/nativetype");
const {
    VoidPointer,
    StaticPointer,
    AllocatedPointer,
    StructurePointer,
    NativePointer,
    MultiThreadQueue,
    RuntimeError,
    cgate,
} = core;

const MiB = 1024 * 1024;
const GiB = 1024 * MiB;

function maxRssMiB() {
    return process.resourceUsage().maxRSS / 1024;
}

function hex(u8) {
    return Array.from(u8, (b) => b.toString(16).padStart(2, "0")).join(" ");
}

function bytesAt(ptr, n, off = 0) {
    return hex(ptr.getBuffer(n, off));
}

async function main() {
    console.log("[10-review-fixes] Running all pointer-review defect & suspicion tests...");
    const ap = new AllocatedPointer(128);

    // =========================================================================
    // 1. D2 + S4: Probe-before-allocate (no multi-GiB commit, no abort under _HAS_EXCEPTIONS=0)
    // =========================================================================
    {
        // 1a. Fake heap-mode std::string claiming 1 GiB with unreadable data pointer (0x10)
        const fake = new AllocatedPointer(0x20);
        fake.setPointer(VoidPointer.fromAddress(0x10, 0), 0); // unreadable data pointer
        fake.setUint32(1 * GiB, 0x10); // size = 1 GiB
        fake.setUint32(0, 0x14);
        fake.setUint32(1 * GiB, 0x18); // capacity >= 16 -> heap mode
        fake.setUint32(0, 0x1c);

        const beforeRss = maxRssMiB();
        assert.throws(() => fake.getCxxString(), /Access Violation/);
        const npFake = fake.add();
        assert.throws(() => npFake.readCxxString(), /Access Violation/);
        assert.throws(() => fake.getCxxString(0, Encoding.Buffer), /Access Violation/);
        const afterCxxRss = maxRssMiB();
        assert.ok(afterCxxRss < 100 && afterCxxRss - beforeRss < 16,
            `maxRSS grew too high after fake 1 GiB CxxString: before=${beforeRss.toFixed(1)} MiB after=${afterCxxRss.toFixed(1)} MiB`);

        // 1b. Varint length of 3 GiB in front of an unmapped page
        const region = cgate.allocExecutableMemory(40000, 16); // 40960 committed bytes
        const at3g = region.add(40960 - 5);
        const w3g = at3g.add();
        w3g.writeVarUint(3 * GiB); // 5-byte varint ending right at unmapped page boundary
        assert.strictEqual(w3g.subptr(at3g), 5);
        const r3g = at3g.add();
        assert.throws(() => r3g.readVarString(), (e) => e instanceof RangeError || /Access Violation/.test(e.message));
        assert.ok(maxRssMiB() < 100, `maxRSS grew too high after 3 GiB varint: ${maxRssMiB().toFixed(1)} MiB`);

        // 1c. Varint length of 96 MiB (<= 0x7FFFFFFF) in front of an unmapped page -> hits page probe
        const at96m = region.add(40960 - 4);
        const w96m = at96m.add();
        w96m.writeVarUint(96 * MiB);
        assert.strictEqual(w96m.subptr(at96m), 4);
        const r96m = at96m.add();
        assert.throws(() => r96m.readVarString(), /Access Violation/);
        assert.ok(maxRssMiB() < 100, `maxRSS grew too high after 96 MiB varint: ${maxRssMiB().toFixed(1)} MiB`);

        // 1d. getBuffer / readBuffer of 1 GiB on unreadable address + > 0x7FFFFFFF refused with RangeError (S4)
        const badStatic = StaticPointer.fromAddress(0x10, 0);
        assert.throws(() => badStatic.getBuffer(1 * GiB, 0), /Access Violation/);
        const badNative = NativePointer.fromAddress(0x10, 0);
        assert.throws(() => badNative.readBuffer(1 * GiB), /Access Violation/);
        assert.throws(() => badStatic.getString(1 * GiB, 0, Encoding.Buffer), /Access Violation/);
        assert.throws(() => badStatic.getString(1 * GiB, 0, Encoding.Utf8), /Access Violation/);
        assert.throws(() => badStatic.getBin(512 * MiB, 0), /Access Violation/);
        assert.ok(maxRssMiB() < 100, `maxRSS grew too high after 1 GiB unreadable reads: ${maxRssMiB().toFixed(1)} MiB`);

        assert.throws(() => ap.getBuffer(0x80000000, 0), RangeError);
        assert.throws(() => ap.add().readBuffer(0x80000000), RangeError);
        assert.throws(() => ap.getString(0x80000000, 0, Encoding.Buffer), RangeError);
        assert.throws(() => ap.add().readString(0x80000000, Encoding.Buffer), RangeError);

        // 1e. Valid multi-page (> 8 KiB) string & buffer reads still work cleanly
        const bigLen = 10000;
        const bigStr = "A".repeat(bigLen);
        const bigBuf = new AllocatedPointer(bigLen + 32);
        bigBuf.setString(bigStr, 0, Encoding.Utf8);
        assert.strictEqual(bigBuf.getString(bigLen, 0, Encoding.Utf8), bigStr);
        assert.strictEqual(bigBuf.getString(undefined, 0, Encoding.Utf8), bigStr);
        assert.strictEqual(bigBuf.getBuffer(bigLen, 0).length, bigLen);

        console.log(`[10-review-fixes] D2 + S4 ok (maxRSS=${maxRssMiB().toFixed(1)} MiB)`);
    }

    // =========================================================================
    // 2. D1: writeVarUintWithFloat / writeVarIntWithFloat reject NaN, +/-Inf, out-of-64-bit-range
    // =========================================================================
    {
        for (const bad of [Infinity, -Infinity, NaN, -1, -0.5, 2 ** 64, 1e308]) {
            ap.fill(0xcc, 16, 0);
            const np = ap.add();
            assert.throws(() => np.writeVarUintWithFloat(bad), RangeError, `writeVarUintWithFloat(${bad}) must throw RangeError`);
            assert.strictEqual(np.subptr(ap), 0, `writeVarUintWithFloat(${bad}) must not advance pointer`);
            assert.strictEqual(bytesAt(ap, 4), "cc cc cc cc", `writeVarUintWithFloat(${bad}) must not write bytes`);
        }
        // Missing / undefined / null -> NaN -> rejected before writing any byte
        {
            ap.fill(0xcc, 16, 0);
            const np = ap.add();
            assert.throws(() => np.writeVarUintWithFloat(), RangeError);
            assert.throws(() => np.writeVarUintWithFloat(undefined), RangeError);
            assert.throws(() => np.writeVarUintWithFloat(null), RangeError);
            assert.strictEqual(bytesAt(ap, 4), "cc cc cc cc");
        }

        for (const bad of [Infinity, -Infinity, NaN, 2 ** 63, -(2 ** 63) * 2, 1e308, -1e308]) {
            ap.fill(0xcc, 16, 0);
            const np = ap.add();
            assert.throws(() => np.writeVarIntWithFloat(bad), RangeError, `writeVarIntWithFloat(${bad}) must throw RangeError`);
            assert.strictEqual(np.subptr(ap), 0, `writeVarIntWithFloat(${bad}) must not advance pointer`);
            assert.strictEqual(bytesAt(ap, 4), "cc cc cc cc", `writeVarIntWithFloat(${bad}) must not write bytes`);
        }

        // Valid values round-trip cleanly
        for (const v of [0, 1, 127, 128, 300, 1_000_000_000_000, Number.MAX_SAFE_INTEGER]) {
            ap.fill(0, 16, 0);
            const w = ap.add();
            w.writeVarUintWithFloat(v);
            const r = ap.add();
            assert.strictEqual(r.readVarUintAsFloat(), v);
            assert.strictEqual(r.subptr(ap), w.subptr(ap));
        }
        for (const v of [0, 1, -1, 63, -64, 1000, -1000, 1_000_000_000_000, -1_000_000_000_000, -(2 ** 63)]) {
            ap.fill(0, 16, 0);
            const w = ap.add();
            w.writeVarIntWithFloat(v);
            const r = ap.add();
            assert.strictEqual(r.readVarIntAsFloat(), v);
            assert.strictEqual(r.subptr(ap), w.subptr(ap));
        }
        console.log("[10-review-fixes] D1 ok");
    }

    // =========================================================================
    // 3. D3: StructurePointer(true) faulting nativeCtor caught, process lives, block freed
    // =========================================================================
    {
        let dtorCalls = 0;
        const dtorThunk = makefunc.np(() => { dtorCalls++; }, void_t, null, VoidPointer);
        try {
            class FaultingStruct extends StructurePointer {}
            FaultingStruct[StructurePointer.contentSize] = 4 * MiB;
            FaultingStruct[StructurePointer.nativeCtor] = core.__testHelpers.nullDerefPtr;
            FaultingStruct[StructurePointer.nativeDtor] = dtorThunk;

            // 100 x 4 MiB = 400 MiB cumulative -> must free every block so maxRSS stays < 100 MiB!
            for (let i = 0; i < 100; i++) {
                assert.throws(() => new FaultingStruct(true), /Access Violation/);
            }
            if (typeof global.gc === "function") global.gc();
            assert.strictEqual(dtorCalls, 0, "nativeDtor must NOT run when nativeCtor faulted");
            assert.ok(maxRssMiB() < 100, `Faulting StructurePointer leaked blocks: maxRSS=${maxRssMiB().toFixed(1)} MiB`);

            // Null nativeCtor stays skipped
            class NullCtorStruct extends StructurePointer {}
            NullCtorStruct[StructurePointer.contentSize] = 16;
            NullCtorStruct[StructurePointer.nativeCtor] = new VoidPointer();
            const ok = new NullCtorStruct(true);
            assert.strictEqual(ok.isNull(), false);
            assert.strictEqual(ok.getInt32(0), 0);
        } finally {
            makefunc.npRelease(dtorThunk);
        }
        console.log(`[10-review-fixes] D3 ok (maxRSS=${maxRssMiB().toFixed(1)} MiB)`);
    }

    // =========================================================================
    // 4. D4: Non-constructor class arguments throw TypeError (probe1 a1..a8)
    // =========================================================================
    {
        ap.setPointer(ap, 0);
        assert.throws(() => ap.as(123), TypeError); // a1
        assert.throws(() => ap.as(undefined), TypeError); // a2
        assert.throws(() => ap.addAs({}, 8), TypeError); // a3
        assert.throws(() => ap.subAs(null, 8), TypeError);
        assert.throws(() => ap.addBinAs(123, "\u0001"), TypeError);
        assert.throws(() => ap.subBinAs("bad", "\u0001"), TypeError);
        assert.throws(() => ap.getPointerAs(123, 0), TypeError); // a4
        assert.throws(() => ap.getNullablePointerAs("x", 0), TypeError); // a5 (non-null slot)
        assert.throws(() => VoidPointer.fromAddress.call(undefined, 1, 0), TypeError); // a6
        assert.throws(() => VoidPointer.fromAddressBin.call({}, "\u0001"), TypeError);
        assert.throws(() => VoidPointer.fromAddressBuffer.call(123, new Uint8Array(4)), TypeError);
        assert.throws(() => VoidPointer.fromAddressFloat.call(null, 1), TypeError);
        assert.throws(() => ap.as(Object), TypeError); // a7
        assert.throws(() => ap.as(() => 1), TypeError); // a8
        assert.throws(() => ap.as(), TypeError);
        console.log("[10-review-fixes] D4 ok (a1..a8)");
    }

    // =========================================================================
    // 5. D5: Argument conversion checks errors before writing & reads receiver address after conversion (probe1 e1..e3)
    // =========================================================================
    {
        // e1: setInt32(1n) throws TypeError without clobbering memory
        ap.setInt32(0x11111111, 0);
        assert.throws(() => ap.setInt32(1n, 0), TypeError);
        assert.strictEqual(ap.getInt32(0), 0x11111111);

        // e2: setInt32(Symbol()) throws TypeError without clobbering memory
        ap.setInt32(0x11111111, 0);
        assert.throws(() => ap.setInt32(Symbol("s"), 0), TypeError);
        assert.strictEqual(ap.getInt32(0), 0x11111111);

        // e3: setString(Symbol()) throws TypeError without writing NUL
        ap.setUint8(0x41, 0);
        assert.throws(() => ap.setString(Symbol("s"), 0), TypeError);
        assert.strictEqual(ap.getUint8(0), 0x41);

        // Offset conversion failure must not write
        ap.setInt32(0x22222222, 0);
        assert.throws(() => ap.setInt32(99, Symbol("off")), TypeError);
        assert.strictEqual(ap.getInt32(0), 0x22222222);

        // NativePointer write failure must not write or advance
        const np = ap.add();
        assert.throws(() => np.writeInt32(1n), TypeError);
        assert.strictEqual(np.subptr(ap), 0);
        assert.strictEqual(ap.getInt32(0), 0x22222222);

        // Receiver address is read AFTER argument conversion (valueOf moving NativePointer)
        ap.setInt32(0x11111111, 0);
        ap.setInt32(0x22222222, 4);
        const moving = ap.add();
        moving.setInt32({ valueOf() { moving.move(4); return 0x33333333; } }, 0);
        assert.strictEqual(ap.getInt32(0), 0x11111111, "old address must not be written");
        assert.strictEqual(ap.getInt32(4), 0x33333333, "updated address must receive the write");
        console.log("[10-review-fixes] D5 ok (e1..e3 + ordering)");
    }

    // =========================================================================
    // 6. D6: Missing / undefined / null float arguments become NaN (and 0x8000000000000000 for int64/uint64/addr)
    // =========================================================================
    {
        for (const args of [[], [undefined], [null]]) {
            ap.setFloat64(1.5, 0);
            ap.setFloat64(...args);
            assert.ok(Number.isNaN(ap.getFloat64(0)), `setFloat64(${args}) must write NaN`);

            ap.setFloat32(1.5, 0);
            ap.setFloat32(...args);
            assert.ok(Number.isNaN(ap.getFloat32(0)), `setFloat32(${args}) must write NaN`);

            ap.setInt32(0, 0);
            ap.setInt32(0, 4);
            ap.setInt64WithFloat(...args);
            assert.strictEqual(bytesAt(ap, 8), "00 00 00 00 00 00 00 80", `setInt64WithFloat(${args}) must store INT64_MIN`);

            ap.setInt32(0, 0);
            ap.setInt32(0, 4);
            ap.setUint64WithFloat(...args);
            assert.strictEqual(bytesAt(ap, 8), "00 00 00 00 00 00 00 80", `setUint64WithFloat(${args}) must store 0x8000000000000000`);

            const vp = VoidPointer.fromAddressFloat(...args);
            assert.strictEqual(vp.getAddressLow(), 0);
            assert.strictEqual(vp.getAddressHigh(), -2147483648);

            const np = ap.add();
            np.setAddressWithFloat(...args);
            assert.strictEqual(np.getAddressLow(), 0);
            assert.strictEqual(np.getAddressHigh(), -2147483648);
        }

        // setFloat32To64WithZero() writes float32 NaN in low 32 bits and 0 in high 32 bits
        ap.setFloat64(1.5, 0);
        ap.setFloat32To64WithZero();
        assert.ok(Number.isNaN(ap.getFloat32(0)));
        assert.strictEqual(ap.getUint32(4), 0);

        // Preserve m1/m2/m3 semantics for negative & 2^64 uint64 float writes
        ap.setUint64WithFloat(-1, 0);
        assert.strictEqual(bytesAt(ap, 8), "ff ff ff ff ff ff ff ff");
        ap.setUint64WithFloat(2 ** 64, 0);
        assert.strictEqual(bytesAt(ap, 8), "00 00 00 00 00 00 00 80");
        console.log("[10-review-fixes] D6 ok");
    }

    // =========================================================================
    // 7. D7 & D8: Strict encoding validation (no silent CP_ACP fallback), Latin-1 preserved
    // =========================================================================
    {
        const cs = new AllocatedPointer(0x20);
        cs.setUint32(15, 0x18); // SSO empty string
        cs.setCxxString("hello");

        // CxxString Buffer support agrees between getCxxString and readCxxString
        const b1 = cs.getCxxString(0, Encoding.Buffer);
        assert.ok(b1 instanceof Uint8Array);
        assert.strictEqual(hex(b1), "68 65 6c 6c 6f");
        const b2 = cs.add().readCxxString(Encoding.Buffer);
        assert.ok(b2 instanceof Uint8Array);
        assert.strictEqual(hex(b2), "68 65 6c 6c 6f");

        // CxxString Bufferable writes work raw
        cs.setCxxString(new Uint8Array([0x41, 0x42]));
        assert.strictEqual(cs.getCxxString(), "AB");
        cs.add().writeCxxString(new Uint8Array([0x43, 0x44]), Encoding.Buffer);
        assert.strictEqual(cs.getCxxString(), "CD");

        // Disallowed encodings throw TypeError naming the encoding value
        assert.throws(() => cs.getCxxString(0, Encoding.Utf16), (e) => e instanceof TypeError && e.message.includes("-2"));
        assert.throws(() => cs.getCxxString(0, 3), (e) => e instanceof TypeError && e.message.includes("3"));
        assert.throws(() => cs.add().readCxxString(Encoding.Utf16), (e) => e instanceof TypeError && e.message.includes("-2"));
        assert.throws(() => cs.setCxxString("hi", 0, Encoding.Utf16), (e) => e instanceof TypeError && e.message.includes("-2"));
        assert.throws(() => cs.setCxxString("hi", 0, Encoding.Buffer), (e) => e instanceof TypeError && e.message.includes("-1"));
        assert.throws(() => cs.add().writeCxxString("hi", Encoding.Utf16), (e) => e instanceof TypeError && e.message.includes("-2"));

        ap.setString("hi", 0);
        assert.throws(() => ap.getString(undefined, 0, 99), (e) => e instanceof TypeError && e.message.includes("99"));
        assert.throws(() => ap.getString(undefined, 0, 3), (e) => e instanceof TypeError && e.message.includes("3"));
        assert.throws(() => ap.setString("xyz", 0, 99), (e) => e instanceof TypeError && e.message.includes("99"));
        assert.throws(() => ap.add().readString(undefined, 99), (e) => e instanceof TypeError && e.message.includes("99"));
        assert.throws(() => ap.add().writeString("xy", 99), (e) => e instanceof TypeError && e.message.includes("99"));
        assert.throws(() => AllocatedPointer.fromString("xy", 99), (e) => e instanceof TypeError && e.message.includes("99"));

        // VarString rejects Buffer, Utf16, and unknown encodings without writing/advancing
        ap.fill(0xcc, 8, 0);
        const wv = ap.add();
        assert.throws(() => wv.writeVarString("ab", Encoding.Buffer), (e) => e instanceof TypeError && e.message.includes("-1"));
        assert.throws(() => wv.writeVarString("ab", Encoding.Utf16), (e) => e instanceof TypeError && e.message.includes("-2"));
        assert.throws(() => wv.writeVarString("ab", 99), (e) => e instanceof TypeError && e.message.includes("99"));
        assert.strictEqual(wv.subptr(ap), 0);
        assert.strictEqual(bytesAt(ap, 4), "cc cc cc cc");

        ap.setUint8(2, 0); ap.setUint8(0x61, 1); ap.setUint8(0x62, 2);
        assert.throws(() => ap.add().readVarString(Encoding.Buffer), (e) => e instanceof TypeError && e.message.includes("-1"));
        assert.throws(() => ap.add().readVarString(Encoding.Utf16), (e) => e instanceof TypeError && e.message.includes("-2"));

        // D8: Encoding.None decodes as Latin-1
        ap.setUint8(0xe9, 0); ap.setUint8(0, 1);
        assert.strictEqual(ap.getString(undefined, 0, Encoding.None).charCodeAt(0), 0x00e9);
        console.log("[10-review-fixes] D7 + D8 ok");
    }

    // =========================================================================
    // 8. D9: Static members & StructurePointer symbols are writable and configurable
    // =========================================================================
    {
        const dFromAddr = Object.getOwnPropertyDescriptor(VoidPointer, "fromAddress");
        assert.strictEqual(dFromAddr.writable, true);
        assert.strictEqual(dFromAddr.configurable, true);

        const dFromStr = Object.getOwnPropertyDescriptor(AllocatedPointer, "fromString");
        assert.strictEqual(dFromStr.writable, true);
        assert.strictEqual(dFromStr.configurable, true);

        for (const key of ["contentSize", "nativeCtor", "nativeDtor"]) {
            const d = Object.getOwnPropertyDescriptor(StructurePointer, key);
            assert.strictEqual(d.writable, true, `StructurePointer.${key} must be writable`);
            assert.strictEqual(d.configurable, true, `StructurePointer.${key} must be configurable`);
        }

        // Strict-mode subclass static assignment must succeed
        class SubNP extends NativePointer {}
        SubNP.fromAddress = function () { return 1; };
        assert.strictEqual(SubNP.fromAddress(), 1);

        class SubSP extends StructurePointer {}
        SubSP.contentSize = Symbol("custom");
        assert.strictEqual(typeof SubSP.contentSize, "symbol");
        console.log("[10-review-fixes] D9 ok");
    }

    // =========================================================================
    // 9. D10: Receiver checks restored + StructurePointer finalizer uses owned_buf (probe1 j1..j3)
    // =========================================================================
    {
        // j1: NativePointer.prototype.move.call(AllocatedPointer) throws TypeError
        const p = new AllocatedPointer(8);
        assert.throws(() => NativePointer.prototype.move.call(p, 8), TypeError);
        assert.throws(() => NativePointer.prototype.setAddress.call(p, 0, 0), TypeError);
        assert.throws(() => NativePointer.prototype.readInt32.call(p), TypeError);

        // j2: StaticPointer.prototype.getInt32.call(new VoidPointer()) throws TypeError
        assert.throws(() => StaticPointer.prototype.getInt32.call(new VoidPointer(), 0), TypeError);
        assert.throws(() => StaticPointer.prototype.setInt32.call(new VoidPointer(), 1, 0), TypeError);

        // MultiThreadQueue extends VoidPointer (NOT StaticPointer)
        const mtq = new MultiThreadQueue(8);
        assert.strictEqual(mtq.isNotNull(), true);
        assert.throws(() => StaticPointer.prototype.getInt32.call(mtq, 0), TypeError);
        assert.throws(() => NativePointer.prototype.move.call(mtq, 8), TypeError);

        // j3: VoidPointer.prototype.isNull.call({}) throws TypeError
        assert.throws(() => VoidPointer.prototype.isNull.call({}), TypeError);

        // StructurePointer cannot be passed to NativePointer mutators
        class MyStruct extends StructurePointer {}
        MyStruct[StructurePointer.contentSize] = 16;
        const st = new MyStruct(true);
        assert.throws(() => NativePointer.prototype.setAddress.call(st, 0, 0), TypeError);
        assert.strictEqual(st.getInt32(0), 0); // StaticPointer method allowed on StructurePointer

        // Constructors still copy address from any pointer
        const vp = VoidPointer.fromAddress(0x12345678, 0);
        assert.strictEqual(new NativePointer(vp).getAddressLow(), 0x12345678);
        assert.strictEqual(new StaticPointer(vp).getAddressLow(), 0x12345678);
        assert.strictEqual(new StructurePointer(vp).getAddressLow(), 0x12345678);

        // D11: toString(radix) stays lowercase & rejects out-of-range radix
        assert.strictEqual(VoidPointer.fromAddress(0xabcdef12, 0x1a).toString(16), "1aabcdef12");
        assert.throws(() => vp.toString(1), RangeError);
        assert.throws(() => vp.toString(37), RangeError);
        console.log("[10-review-fixes] D10 + D11 ok (j1..j3)");
    }

    // =========================================================================
    // 10. S1: Loading addon in a second environment (worker_thread) fails cleanly and leaves main env working
    // =========================================================================
    {
        const isHost = core.cgate.bdsxCoreVersion.includes("phase2");
        if (!isHost) {
            const addonPath = path.resolve(__dirname, "..", "build", "Release", "bdsx_core.node");
            const workerResult = await new Promise((resolve, reject) => {
                const w = new Worker(
                    `
                    const { parentPort, workerData } = require("worker_threads");
                    try {
                        require(workerData.addonPath);
                        parentPort.postMessage({ ok: false, error: "unexpectedly succeeded" });
                    } catch (e) {
                        parentPort.postMessage({ ok: true, name: e.name, message: e.message });
                    }
                    `,
                    { eval: true, workerData: { addonPath } },
                );
                let msg = null;
                w.on("message", (m) => { msg = m; });
                w.on("error", reject);
                w.on("exit", (code) => resolve({ code, msg }));
            });

            assert.strictEqual(workerResult.code, 0, `Worker exited with ${workerResult.code}`);
            assert.ok(workerResult.msg && workerResult.msg.ok, `Expected worker load to fail cleanly, got ${JSON.stringify(workerResult.msg)}`);
            assert.ok(workerResult.msg.message.includes("second environment"), `Unexpected worker error: ${workerResult.msg.message}`);

            // Main thread must remain 100% functional after worker exit!
            const sentinel = { tag: "still-alive" };
            ap.setJsValueRef(sentinel, 0);
            assert.strictEqual(ap.getJsValueRef(0), sentinel);
            const fromStr = AllocatedPointer.fromString("after-worker");
            assert.strictEqual(fromStr.getString(), "after-worker");
            class AfterStruct extends StructurePointer {}
            AfterStruct[StructurePointer.contentSize] = 16;
            const st2 = new AfterStruct(true);
            assert.strictEqual(st2.isNotNull(), true);
            const added = ap.add(4);
            assert.strictEqual(added.subptr(ap), 4);
            ap.setPointer(added, 8);
            assert.strictEqual(ap.getPointer(8).equals(added), true);
            assert.strictEqual(ap.add(8).readPointer().equals(added), true);
            console.log(`[10-review-fixes] S1 ok (worker rejected: '${workerResult.msg.message}')`);
        } else {
            console.log("[10-review-fixes] S1 skipped in linked-binding host mode");
        }
    }

    // =========================================================================
    // 11. TS CxxStringWrapper.reserve capacity + 1 big-block boundary (0xFFF -> 0x1000)
    // =========================================================================
    {
        const s = CxxStringWrapper.construct();
        try {
            s.value = "x".repeat(0xfff); // capacity 0xFFF -> capacity+1 == 0x1000 (big-block aligned!)
            assert.strictEqual(s.length, 0xfff);
            s.reserve(0x1200); // frees old 0xFFF buffer with capacity + 1 (0x1000) and copies terminator
            assert.strictEqual(s.valueptr.getUint8(0xfff), 0, "reserve must copy null terminator");
            assert.strictEqual(s.value, "x".repeat(0xfff));
        } finally {
            s.destruct();
        }
        console.log("[10-review-fixes] CxxStringWrapper.reserve ok");
    }

    // =========================================================================
    // 12. Optimization invariants: ES #p brand invisibility + direct makefunc.js edge cases
    // =========================================================================
    {
        // Private field #p must be completely invisible and non-inheritable via Object.create
        assert.deepStrictEqual(Reflect.ownKeys(ap), []);
        assert.deepStrictEqual(Object.getOwnPropertySymbols(ap), []);
        assert.throws(() => Object.create(ap).getInt32(0), TypeError);
        assert.throws(() => StaticPointer.prototype.getInt32.call(null, 0), TypeError);
        assert.throws(() => StaticPointer.prototype.setInt32.call(null, 1, 0), TypeError);
        assert.throws(() => NativePointer.prototype.readInt32.call(Object.create(ap.add())), TypeError);
        assert.strictEqual(StaticPointer.prototype.getInt32.name, "getInt32");
        assert.strictEqual(StaticPointer.prototype.setInt32.name, "setInt32");
        assert.strictEqual(NativePointer.prototype.readInt32.name, "readInt32");

        // Direct makefunc.js caller: pointer prop, TypeError validation, SEH RuntimeError on null target
        const add4 = makefunc.js(core.__testHelpers.add4NativePtr, int32_t, { name: "directAdd4" }, int32_t, int32_t, int32_t, int32_t);
        assert.strictEqual(add4.pointer, core.__testHelpers.add4NativePtr);
        assert.strictEqual(add4.name, "directAdd4");
        assert.strictEqual(add4(10, 20, 30, 40), 100);
        assert.throws(() => add4("10", 20, 30, 40), TypeError);
        assert.throws(() => add4(10, 20, 30), TypeError);

        // bool_t accepts boolean or undefined, rejects number
        const boolEcho = makefunc.js(core.__testHelpers.add4NativePtr, int32_t, null, bool_t, int32_t, int32_t, int32_t);
        assert.strictEqual(boolEcho(true, 1, 2, 3), 7);
        assert.strictEqual(boolEcho(undefined, 1, 2, 3), 6);
        assert.throws(() => boolEcho(1, 1, 2, 3), TypeError);

        // VoidPointer parameter accepts null/undefined/pointer, rejects plain objects
        const invokeThunk = makefunc.js(core.__testHelpers.invokeThunkNPtr, void_t, null, VoidPointer, int32_t);
        invokeThunk(null, 0);
        invokeThunk(undefined, 0);
        assert.throws(() => invokeThunk({}, 0), TypeError);

        // Null target via direct 0-arg void path still throws RuntimeError (SEH AV at 0x0)
        const callNull = makefunc.js(new VoidPointer(), void_t);
        assert.throws(() => callNull(), (e) => e instanceof RuntimeError && e.code === 0xc0000005);
        console.log("[10-review-fixes] optimization invariants ok");
    }

    console.log(`[10-review-fixes] ALL PASSED! (final maxRSS=${maxRssMiB().toFixed(1)} MiB)`);
}

main().catch((err) => {
    console.error("[10-review-fixes] FAILED:", err);
    process.exit(1);
});
