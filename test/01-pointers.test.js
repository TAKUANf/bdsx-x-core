"use strict";

const assert = require("assert");
const fs = require("fs");
const path = require("path");

const core = require("../ts/bdsx/core");
const {
    VoidPointer,
    StaticPointer,
    PrivatePointer,
    AllocatedPointer,
    StructurePointer,
    NativePointer,
    cgate,
    chakraUtil,
    bedrock_server_exe,
    pdb,
    ipfilter,
} = core;
const { Encoding } = require("../ts/bdsx/common");
const { asm } = require("../ts/bdsx/assembler");
require("../ts/bdsx/codealloc");
const { bin } = require("../ts/bdsx/bin");
const { makefunc } = require("../ts/bdsx/makefunc");
const { int32_t } = require("../ts/bdsx/nativetype");

console.log("[01-pointers] Testing VoidPointer / StaticPointer / AllocatedPointer / StructurePointer / NativePointer / cgate / chakraUtil...");

// 1. Class hierarchy and aliases
assert.strictEqual(PrivatePointer, StaticPointer, "PrivatePointer must alias StaticPointer");
const ap = new AllocatedPointer(1024);
assert.ok(ap instanceof AllocatedPointer);
assert.ok(ap instanceof StaticPointer);
assert.ok(ap instanceof VoidPointer);
assert.ok(ap.isNotNull());
assert.strictEqual(ap.isNull(), false);

const nullVp = new VoidPointer();
assert.strictEqual(nullVp.isNull(), true);
assert.strictEqual(nullVp.isNotNull(), false);
assert.strictEqual(nullVp.getAddressLow(), 0);
assert.strictEqual(nullVp.getAddressHigh(), 0);
assert.strictEqual(nullVp.getAddressAsFloat(), 0);

// 2. VoidPointer address arithmetic & conversions
const addrLow = ap.getAddressLow();
const addrHigh = ap.getAddressHigh();
const rebuilt = VoidPointer.fromAddress(addrLow, addrHigh);
assert.ok(rebuilt instanceof VoidPointer);
assert.ok(rebuilt.equals(ap));
assert.ok(rebuilt.equalsptr(ap));
assert.strictEqual(rebuilt.subptr(ap), 0);

const rebuiltNp = NativePointer.fromAddress(addrLow, addrHigh);
assert.ok(rebuiltNp instanceof NativePointer);
assert.ok(rebuiltNp.equals(ap));

const apPlus16 = ap.add(16);
assert.ok(apPlus16 instanceof NativePointer);
assert.strictEqual(apPlus16.subptr(ap), 16);
assert.ok(apPlus16.sub(16).equals(ap));

const apBin = ap.getAddressBin();
assert.strictEqual(apBin.length, 4);
assert.ok(VoidPointer.fromAddressBin(apBin).equals(ap));
assert.ok(ap.addBin(bin.make64(32, 0)).subBin(bin.make64(32, 0)).equals(ap));
assert.strictEqual(ap.addBin(bin.make64(40, 0)).subptr(ap), 40);

const apAsSp = ap.as(StaticPointer);
assert.ok(apAsSp instanceof StaticPointer);
assert.ok(apAsSp.equals(ap));
assert.ok(ap.addAs(StaticPointer, 8).subAs(StaticPointer, 8).equals(ap));
assert.ok(ap.addBinAs(StaticPointer, bin.make64(8, 0)).subBinAs(StaticPointer, bin.make64(8, 0)).equals(ap));

const addrFloat = ap.getAddressAsFloat();
assert.ok(addrFloat > 0);
const fromFloat = VoidPointer.fromAddressFloat(addrFloat);
assert.ok(fromFloat.equals(ap));

// fromAddressBuffer
const backingU8 = new Uint8Array([0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88]);
const bufPtr = StaticPointer.fromAddressBuffer(backingU8);
assert.strictEqual(bufPtr.getUint8(0), 0x11);
assert.strictEqual(bufPtr.getUint8(7), 0x88);
bufPtr.setUint8(0xAA, 2);
assert.strictEqual(backingU8[2], 0xAA);

// addressOfThis returns pointer to PointerObject::address field itself
const aot = ap.addressOfThis();
assert.ok(aot.getPointer(0).equals(ap));

// toString
assert.match(ap.toString(), /^0x[0-9A-Fa-f]+$/);

// fromAddressString is intentionally disallowed on V8
assert.throws(() => VoidPointer.fromAddressString("abc"), /AllocatedPointer\.fromString/);

// Illegal receiver throws TypeError
assert.throws(() => VoidPointer.prototype.add.call({}, 1), TypeError);
assert.throws(() => StaticPointer.prototype.getInt32.call({}, 0), TypeError);

// 3. StaticPointer scalar getters & setters
ap.fill(0, 1024);

ap.setBoolean(true, 0);
assert.strictEqual(ap.getBoolean(0), true);
ap.setBoolean(false, 0);
assert.strictEqual(ap.getBoolean(0), false);

ap.setUint8(0xFE, 1);
assert.strictEqual(ap.getUint8(1), 0xFE);
ap.setInt8(-42, 2);
assert.strictEqual(ap.getInt8(2), -42);

ap.setUint16(0xBEEF, 4);
assert.strictEqual(ap.getUint16(4), 0xBEEF);
ap.setInt16(-12345, 6);
assert.strictEqual(ap.getInt16(6), -12345);

ap.setUint32(0xDEADBEEF, 8);
assert.strictEqual(ap.getUint32(8), 0xDEADBEEF);
ap.setInt32(-0x1234567, 12);
assert.strictEqual(ap.getInt32(12), -0x1234567);

ap.setUint64WithFloat(9007199254740991, 16); // Number.MAX_SAFE_INTEGER
assert.strictEqual(ap.getUint64AsFloat(16), 9007199254740991);
ap.setInt64WithFloat(-123456789012345, 24);
assert.strictEqual(ap.getInt64AsFloat(24), -123456789012345);

ap.setFloat32(3.5, 32);
assert.strictEqual(ap.getFloat32(32), 3.5);
ap.setFloat64(Math.PI, 40);
assert.strictEqual(ap.getFloat64(40), Math.PI);

// setInt32To64WithZero & setFloat32To64WithZero
ap.setUint64WithFloat(0xFFFFFFFFFFFF, 48);
ap.setInt32To64WithZero(0x12345678, 48);
assert.strictEqual(ap.getUint32(48), 0x12345678);
assert.strictEqual(ap.getUint32(52), 0);

ap.setUint64WithFloat(0xFFFFFFFFFFFF, 56);
ap.setFloat32To64WithZero(2.25, 56);
assert.strictEqual(ap.getFloat32(56), 2.25);
assert.strictEqual(ap.getUint32(60), 0);

// Pointer getters & setters
ap.setPointer(apPlus16, 64);
assert.ok(ap.getPointer(64).equals(apPlus16));
assert.ok(ap.getPointerAs(StaticPointer, 64) instanceof StaticPointer);
assert.ok(ap.getPointerAs(StaticPointer, 64).equals(apPlus16));
assert.ok(ap.getNullablePointer(64).equals(apPlus16));
assert.ok(ap.getNullablePointerAs(StaticPointer, 64).equals(apPlus16));

ap.setPointer(null, 72);
assert.strictEqual(ap.getNullablePointer(72), null);
assert.strictEqual(ap.getNullablePointerAs(StaticPointer, 72), null);
assert.strictEqual(ap.getPointer(72).isNull(), true);

// 4. Strings: UTF-8, UTF-16, ANSI, null-terminated, explicit length
ap.fill(0, 256, 128);
const utf8Sample = "Hello 世界 🚀!";
ap.setString(utf8Sample, 128, Encoding.Utf8);
assert.strictEqual(ap.getString(undefined, 128, Encoding.Utf8), utf8Sample);
const utf8Bytes = Buffer.from(utf8Sample, "utf8").length;
assert.strictEqual(ap.getString(utf8Bytes, 128, Encoding.Utf8), utf8Sample);
assert.strictEqual(ap.getString(5, 128, Encoding.Utf8), "Hello");

const utf16Sample = "UTF16-テスト-🎉";
ap.setString(utf16Sample, 200, Encoding.Utf16);
assert.strictEqual(ap.getString(undefined, 200, Encoding.Utf16), utf16Sample);
assert.strictEqual(ap.getString(utf16Sample.length, 200, Encoding.Utf16), utf16Sample);

const ansiSample = "Plain ASCII 123";
ap.setString(ansiSample, 280, Encoding.Ansi);
assert.strictEqual(ap.getString(undefined, 280, Encoding.Ansi), ansiSample);
assert.strictEqual(ap.getString(5, 280, Encoding.Ansi), "Plain");

// AllocatedPointer.fromString
const fromStrUtf8 = AllocatedPointer.fromString(utf8Sample, Encoding.Utf8);
assert.strictEqual(fromStrUtf8.getString(undefined, 0, Encoding.Utf8), utf8Sample);
const fromStrUtf16 = AllocatedPointer.fromString(utf16Sample, Encoding.Utf16);
assert.strictEqual(fromStrUtf16.getString(undefined, 0, Encoding.Utf16), utf16Sample);

// 5. Buffers, fill, copyFrom, copyTo
const srcData = new Uint8Array([10, 20, 30, 40, 50, 60, 70, 80]);
ap.setBuffer(srcData, 320);
const readBack = ap.getBuffer(8, 320);
assert.ok(readBack instanceof Uint8Array);
assert.deepStrictEqual(Array.from(readBack), Array.from(srcData));

const copyDest = new Uint8Array(8);
ap.copyTo(copyDest, 8, 320);
assert.deepStrictEqual(Array.from(copyDest), Array.from(srcData));

ap.fill(0x5A, 16, 336);
assert.deepStrictEqual(Array.from(ap.getBuffer(4, 336)), [0x5A, 0x5A, 0x5A, 0x5A]);

const ap2 = new AllocatedPointer(64);
ap2.copyFrom(ap, 8, 0, 320);
assert.deepStrictEqual(Array.from(ap2.getBuffer(8, 0)), Array.from(srcData));

// 6. bin / bin64
const b64 = bin.make64(0x78563412, 0x11223344);
ap.setBin(b64, 360);
assert.strictEqual(ap.getBin64(360), b64);
assert.strictEqual(ap.getUint32(360), 0x78563412);
assert.strictEqual(ap.getUint32(364), 0x11223344);
assert.strictEqual(ap.getBin(4, 360), b64);

// 7. CxxString (SSO short, heap medium >= 16, large aligned >= 4096)
const cxxBuf = new AllocatedPointer(0x20);
cxxBuf.fill(0, 0x20);
cxxBuf.setUint64WithFloat(15, 0x18); // empty MSVC SSO std::string
cxxBuf.setCxxString("short");
assert.strictEqual(cxxBuf.getCxxString(), "short");
assert.strictEqual(cxxBuf.getUint64AsFloat(0x10), 5);
assert.strictEqual(cxxBuf.getUint64AsFloat(0x18), 15);

const mediumStr = "this string is definitely longer than 15 bytes for heap allocation!";
cxxBuf.setCxxString(mediumStr);
assert.strictEqual(cxxBuf.getCxxString(), mediumStr);
assert.strictEqual(cxxBuf.getUint64AsFloat(0x10), mediumStr.length);
assert.ok(cxxBuf.getUint64AsFloat(0x18) >= 16);

const largeStr = "X".repeat(5000);
cxxBuf.setCxxString(largeStr);
assert.strictEqual(cxxBuf.getCxxString(), largeStr);
// Shrink back to short string to exercise freeing large aligned allocation cleanly
cxxBuf.setCxxString("back-to-sso");
assert.strictEqual(cxxBuf.getCxxString(), "back-to-sso");

// 8. Volatiles and Interlocked atomics
ap.isoVolatileStore8(0x7A, 400);
assert.strictEqual(ap.isoVolatileLoad8(400), 0x7A);
ap.isoVolatileStore16(0x1234, 402);
assert.strictEqual(ap.isoVolatileLoad16(402), 0x1234);
ap.isoVolatileStore32(0x12345678, 404);
assert.strictEqual(ap.isoVolatileLoad32(404), 0x12345678);
ap.isoVolatileStore64(b64, 408);
assert.strictEqual(ap.isoVolatileLoad64(408), b64);

ap.setInt16(10, 416);
assert.strictEqual(ap.interlockedIncrement16(416), 11);
assert.strictEqual(ap.interlockedDecrement16(416), 10);

ap.setInt32(100, 420);
assert.strictEqual(ap.interlockedIncrement32(420), 101);
assert.strictEqual(ap.interlockedDecrement32(420), 100);

ap.setBin(bin.make64(5, 0), 424);
assert.strictEqual(ap.interlockedIncrement64(424), bin.make64(6, 0));
assert.strictEqual(ap.interlockedDecrement64(424), bin.make64(5, 0));

ap.setInt8(7, 432);
assert.strictEqual(ap.interlockedCompareExchange8(9, 7, 432), 7);
assert.strictEqual(ap.getInt8(432), 9);

ap.setInt16(70, 434);
assert.strictEqual(ap.interlockedCompareExchange16(90, 70, 434), 70);
assert.strictEqual(ap.getInt16(434), 90);

ap.setInt32(700, 436);
assert.strictEqual(ap.interlockedCompareExchange32(900, 700, 436), 700);
assert.strictEqual(ap.getInt32(436), 900);

ap.setBin(bin.make64(7000, 0), 440);
assert.strictEqual(ap.interlockedCompareExchange64(bin.make64(9000, 0), bin.make64(7000, 0), 440), bin.make64(7000, 0));
assert.strictEqual(ap.getBin64(440), bin.make64(9000, 0));

// 9. NativePointer advancing reads & writes
const npBuf = new AllocatedPointer(512);
const w = npBuf.add(0);
assert.ok(w instanceof NativePointer);
w.writeBoolean(true);
w.writeUint8(0xAB);
w.writeInt8(-7);
w.writeUint16(0xCAFE);
w.writeInt16(-1234);
w.writeUint32(0x11223344);
w.writeInt32(-999999);
w.writeUint64WithFloat(1234567890123);
w.writeInt64WithFloat(-1234567890123);
w.writeFloat32(1.5);
w.writeFloat64(-987.654321);
w.writePointer(ap);
w.writeBin(b64);
w.writeBuffer(new Uint8Array([1, 2, 3, 4]));
w.writeString("hello-np", Encoding.Utf8);
w.writeUint8(0); // writeString writes raw bytes without NUL terminator (matching upstream bdsx-core)
w.writeString("wide-np", Encoding.Utf16);
w.writeUint16(0);
w.writeString("len-only", Encoding.Utf8);
w.writeVarUint(300);
w.writeVarInt(-150);
w.writeVarUintWithFloat(123456);
w.writeVarIntWithFloat(-654321);
w.writeVarString("var-str-テスト");

const r = npBuf.add(0);
assert.strictEqual(r.readBoolean(), true);
assert.strictEqual(r.readUint8(), 0xAB);
assert.strictEqual(r.readInt8(), -7);
assert.strictEqual(r.readUint16(), 0xCAFE);
assert.strictEqual(r.readInt16(), -1234);
assert.strictEqual(r.readUint32(), 0x11223344);
assert.strictEqual(r.readInt32(), -999999);
assert.strictEqual(r.readUint64AsFloat(), 1234567890123);
assert.strictEqual(r.readInt64AsFloat(), -1234567890123);
assert.strictEqual(r.readFloat32(), 1.5);
assert.strictEqual(r.readFloat64(), -987.654321);
assert.ok(r.readPointer().equals(ap));
assert.strictEqual(r.readBin64(), b64);
assert.deepStrictEqual(Array.from(r.readBuffer(4)), [1, 2, 3, 4]);
assert.strictEqual(r.readString(undefined, Encoding.Utf8), "hello-np");
assert.strictEqual(r.readUint8(), 0); // readString stops at NUL terminator (upstream behavior)
assert.strictEqual(r.readString(undefined, Encoding.Utf16), "wide-np");
assert.strictEqual(r.readUint16(), 0);
assert.strictEqual(r.readString(8, Encoding.Utf8), "len-only");
assert.strictEqual(r.readVarUint(), 300);
assert.strictEqual(r.readVarInt(), -150);
assert.strictEqual(r.readVarUintAsFloat(), 123456);
assert.strictEqual(r.readVarIntAsFloat(), -654321);
assert.strictEqual(r.readVarString(), "var-str-テスト");
assert.strictEqual(r.subptr(w), 0, "NativePointer read cursor must match write cursor");

// NativePointer move / setAddress*
r.setAddressPointer(npBuf);
assert.ok(r.equals(npBuf));
r.move(16);
assert.strictEqual(r.subptr(npBuf), 16);
r.setAddress(npBuf.getAddressLow(), npBuf.getAddressHigh());
assert.ok(r.equals(npBuf));
r.setAddressBin(npBuf.getAddressBin());
assert.ok(r.equals(npBuf));
r.setAddressWithFloat(npBuf.getAddressAsFloat());
assert.ok(r.equals(npBuf));
r.setAddressFromBuffer(backingU8);
assert.strictEqual(r.getUint8(0), 0x11);
assert.throws(() => r.setAddressFromString("abc"), /not supported on V8/);

// 10. StructurePointer (contentSize, nativeCtor, nativeDtor)
const counterMem = new AllocatedPointer(16);
counterMem.fill(0, 16);

const structHelpers = asm().compile(`
export def counterPtr:qword
export proc native_ctor
    mov dword ptr [rcx], 0x1337BEEF
    mov rax, counterPtr
    inc dword ptr [rax]
    ret
endp
export proc native_dtor
    mov rax, counterPtr
    inc dword ptr [rax + 4]
    ret
endp
`).allocs();
structHelpers.counterPtr.setPointer(counterMem, 0);

class MyStruct extends StructurePointer {}
MyStruct[StructurePointer.contentSize] = 32;
MyStruct[StructurePointer.nativeCtor] = structHelpers.native_ctor;
MyStruct[StructurePointer.nativeDtor] = structHelpers.native_dtor;

function createAndVerifyStruct() {
    const s = new MyStruct(true);
    assert.ok(s instanceof MyStruct);
    assert.ok(s instanceof StructurePointer);
    assert.ok(s instanceof StaticPointer);
    assert.strictEqual(s.getUint32(0), 0x1337BEEF);
    assert.strictEqual(counterMem.getInt32(0), 1, "nativeCtor should have run once");
    assert.strictEqual(counterMem.getInt32(4), 0, "nativeDtor should not have run yet");
}
createAndVerifyStruct();
(async () => {
    for (let i = 0; i < 6; i++) {
        global.gc();
        await new Promise((r) => setImmediate(r));
    }
    assert.strictEqual(counterMem.getInt32(4), 1, "nativeDtor must run when StructurePointer is GC'd");

    // 11. SEH memory safety on null pointer deref
    assert.throws(() => new StaticPointer().getInt32(0), /Access violation/i);
    assert.throws(() => new StaticPointer().setInt32(1, 0), /Access violation/i);

    // 12. cgate checks
    const k32 = cgate.GetModuleHandleW("kernel32.dll");
    assert.ok(k32.isNotNull());
    const gcpid = cgate.GetProcAddress(k32, "GetCurrentProcessId");
    assert.ok(gcpid.isNotNull());
    assert.ok(cgate.toWide instanceof VoidPointer && cgate.toWide.isNotNull());
    assert.ok(cgate.toUtf8 instanceof VoidPointer && cgate.toUtf8.isNotNull());
    const toWideFn = makefunc.js(cgate.toWide, int32_t, null, VoidPointer, int32_t, VoidPointer, int32_t);
    const toUtf8Fn = makefunc.js(cgate.toUtf8, int32_t, null, VoidPointer, int32_t, VoidPointer, int32_t);
    const utf8In = AllocatedPointer.fromString("ABCテスト", Encoding.Utf8);
    const utf16Out = new AllocatedPointer(64);
    const wideCount = toWideFn(utf8In, -1, utf16Out, 32);
    assert.strictEqual(wideCount, 6);
    assert.strictEqual(utf16Out.getString(wideCount, 0, Encoding.Utf16), "ABCテスト");
    const utf8Back = new AllocatedPointer(64);
    const utf8Count = toUtf8Fn(utf16Out, wideCount, utf8Back, 64);
    assert.strictEqual(utf8Back.getString(utf8Count, 0, Encoding.Utf8), "ABCテスト");

    const execMem = cgate.allocExecutableMemory(64, 16);
    assert.ok(execMem instanceof StaticPointer);
    assert.ok(execMem.isNotNull());
    assert.strictEqual(execMem.getAddressLow() & 15, 0, "aligned to 16");

    // 13. chakraUtil: JsValueRef roundtrips, JsAddRef/JsRelease, pointer_js2class, JsCreateFunction (asmtest.asm!)
    const refSlot = new AllocatedPointer(64);
    const obj1 = { name: "v8core", n: 42 };
    refSlot.setJsValueRef(obj1, 0);
    assert.strictEqual(refSlot.getJsValueRef(0), obj1);
    refSlot.setJsValueRef(null, 8);
    assert.strictEqual(refSlot.getJsValueRef(8), null);
    refSlot.setJsValueRef(undefined, 16);
    assert.strictEqual(refSlot.getJsValueRef(16), undefined);
    refSlot.setJsValueRef(-987654, 24);
    assert.strictEqual(refSlot.getJsValueRef(24), -987654);
    refSlot.setJsValueRef("hello handle", 32);
    assert.strictEqual(refSlot.getJsValueRef(32), "hello handle");
    refSlot.setJsValueRef(3.14159, 40);
    assert.strictEqual(refSlot.getJsValueRef(40), 3.14159);

    const npRef = refSlot.add(0);
    assert.strictEqual(npRef.readJsValueRef(), obj1);
    assert.strictEqual(npRef.readJsValueRef(), null);
    assert.strictEqual(npRef.readJsValueRef(), undefined);
    assert.strictEqual(npRef.readJsValueRef(), -987654);
    assert.strictEqual(npRef.readJsValueRef(), "hello handle");
    assert.strictEqual(npRef.readJsValueRef(), 3.14159);

    // JsAddRef / JsRelease & asJsValueRef
    const statsBefore = chakraUtil.getHandleTableStats();
    const pinnedObj = { pin: true };
    chakraUtil.JsAddRef(pinnedObj);
    const statsMid = chakraUtil.getHandleTableStats();
    assert.strictEqual(statsMid.pinnedObjectSlots, statsBefore.pinnedObjectSlots + 1);
    const pinnedHandle = chakraUtil.asJsValueRef(pinnedObj);
    assert.ok(pinnedHandle.isNotNull());
    chakraUtil.JsRelease(pinnedObj);
    const statsAfter = chakraUtil.getHandleTableStats();
    assert.strictEqual(statsAfter.pinnedObjectSlots, statsBefore.pinnedObjectSlots);

    // Run BDSX's own asmtest.asm via chakraUtil.JsCreateFunction!
    const asmTestPath = path.join(__dirname, "../ts/bdsx/asm/test/asmtest.asm");
    const asmTestCode = asm().compile(fs.readFileSync(asmTestPath, "utf8"), null, asmTestPath);
    const asmTestBuf = asmTestCode.allocs();
    asmTestBuf.retvalue.setPointer(chakraUtil.asJsValueRef(123));
    asmTestBuf.retvalue2.setPointer(chakraUtil.asJsValueRef(456));
    asmTestBuf.testfn2.setPointer(asmTestBuf.testfn);
    const asmTestFn = chakraUtil.JsCreateFunction(asmTestBuf.test, null);
    assert.strictEqual(asmTestFn(), 123, "asmtest.asm via JsCreateFunction must return 123");

    // 14. Phase 2 stubs (standalone .node) vs live host APIs (linked binding)
    const isHostMode = cgate.bdsxCoreVersion.includes("phase2");
    if (!isHostMode) {
        assert.throws(() => cgate.nodeLoop, /phase 2/i);
        assert.throws(() => cgate.nodeLoopOnce(), /phase 2/i);
        assert.throws(() => pdb.getOptions(), /phase 2/i);
        assert.throws(() => pdb.setOptions(0), /phase 2/i);
        assert.throws(() => pdb.undecorate("?x@@YAXXZ", 0), /phase 2/i);
        assert.throws(() => ipfilter.add("127.0.0.1"), /phase 2/i);
        assert.throws(() => bedrock_server_exe.md5, /phase 2/i);
    } else {
        assert.ok(cgate.nodeLoop instanceof VoidPointer && cgate.nodeLoop.isNotNull());
        assert.strictEqual(typeof cgate.nodeLoopOnce, "function");
        assert.strictEqual(typeof pdb.getOptions(), "number");
        assert.match(bedrock_server_exe.md5, /^[0-9a-f]{32}$/);
        assert.strictEqual(typeof ipfilter.has("127.0.0.1"), "boolean");
    }

    console.log("[01-pointers] ALL PASSED!");
})().catch((err) => {
    console.error("[01-pointers] FAILED:", err);
    process.exit(1);
});
