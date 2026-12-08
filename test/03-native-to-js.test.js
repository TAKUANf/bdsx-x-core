"use strict";

const assert = require("assert");

const { AllocatedPointer, NativePointer, VoidPointer, chakraUtil } = require("../ts/bdsx/core");
const { dll } = require("../ts/bdsx/dll");
const { makefunc } = require("../ts/bdsx/makefunc");
const {
    void_t,
    bool_t,
    int32_t,
    uint32_t,
    int64_as_float_t,
    bin64_t,
    float32_t,
    float64_t,
} = require("../ts/bdsx/nativetype");
const { NativeClass } = require("../ts/bdsx/nativeclass");
const { bin } = require("../ts/bdsx/bin");
const { asm } = require("../ts/bdsx/assembler");
require("../ts/bdsx/codealloc");

console.log("[03-native-to-js] Testing native -> JS (qsort, >4 mixed args, floats, all return types, structureReturn, onlyOnce)...");

// 1. ucrtbase qsort with a makefunc.np comparator
const qsort = dll.ucrtbase.module.getFunction(
    "qsort",
    void_t,
    null,
    VoidPointer,
    int64_as_float_t,
    int64_as_float_t,
    VoidPointer,
);

const arr = [42, -7, 100, 0, 19, -999, 5, 5, 12345, -1];
const mem = new AllocatedPointer(arr.length * 4);
for (let i = 0; i < arr.length; i++) mem.setInt32(arr[i], i * 4);

let compareCalls = 0;
const ascCmp = makefunc.np(
    (a, b) => {
        compareCalls++;
        const va = a.getInt32(0);
        const vb = b.getInt32(0);
        return va < vb ? -1 : va > vb ? 1 : 0;
    },
    int32_t,
    null,
    NativePointer,
    NativePointer,
);

qsort(mem, arr.length, 4, ascCmp);
const sortedAsc = [];
for (let i = 0; i < arr.length; i++) sortedAsc.push(mem.getInt32(i * 4));
assert.deepStrictEqual(sortedAsc, [...arr].sort((a, b) => a - b));
assert.ok(compareCalls > 0);
makefunc.npRelease(ascCmp);

const descCmp = makefunc.np(
    (a, b) => b.getInt32(0) - a.getInt32(0),
    int32_t,
    null,
    NativePointer,
    NativePointer,
);
qsort(mem, arr.length, 4, descCmp);
const sortedDesc = [];
for (let i = 0; i < arr.length; i++) sortedDesc.push(mem.getInt32(i * 4));
assert.deepStrictEqual(sortedDesc, [...arr].sort((a, b) => b - a));
makefunc.npRelease(descCmp);

// 2. Callback with 8 mixed int & float/double args (register + stack slots!)
let captured8 = null;
const cb8 = makefunc.np(
    (a, b, c, d, e, f, g, h) => {
        captured8 = [a, b, c, d, e, f, g, h];
        return a + b + c + d + e + f + g + h;
    },
    float64_t,
    null,
    int32_t,
    float64_t,
    int32_t,
    float32_t,
    int32_t,
    float64_t,
    int64_as_float_t,
    float32_t,
);
const callCb8 = makefunc.js(
    cb8,
    float64_t,
    null,
    int32_t,
    float64_t,
    int32_t,
    float32_t,
    int32_t,
    float64_t,
    int64_as_float_t,
    float32_t,
);
const res8 = callCb8(11, 2.5, -4, 0.75, 200, -1.5, 500000, 0.25);
assert.deepStrictEqual(captured8, [11, 2.5, -4, 0.75, 200, -1.5, 500000, 0.25]);
assert.strictEqual(res8, 11 + 2.5 - 4 + 0.75 + 200 - 1.5 + 500000 + 0.25);
makefunc.npRelease(cb8);

// 3. Every return type from makefunc.np
// void_t
let voidSideEffect = 0;
const cbVoid = makefunc.np((x) => { voidSideEffect = x * 3; }, void_t, null, int32_t);
makefunc.js(cbVoid, void_t, null, int32_t)(14);
assert.strictEqual(voidSideEffect, 42);
makefunc.npRelease(cbVoid);

// bool_t
const cbBool = makefunc.np((x) => x > 0, bool_t, null, int32_t);
const callBool = makefunc.js(cbBool, bool_t, null, int32_t);
assert.strictEqual(callBool(5), true);
assert.strictEqual(callBool(0), false);
makefunc.npRelease(cbBool);

// int32_t & uint32_t
const cbI32 = makefunc.np((x) => x * -2, int32_t, null, int32_t);
assert.strictEqual(makefunc.js(cbI32, int32_t, null, int32_t)(25), -50);
makefunc.npRelease(cbI32);

const cbU32 = makefunc.np((x) => (x + 1) >>> 0, uint32_t, null, uint32_t);
assert.strictEqual(makefunc.js(cbU32, uint32_t, null, uint32_t)(0xFFFFFFFE), 0xFFFFFFFF);
makefunc.npRelease(cbU32);

// int64_as_float_t & bin64_t
const cbI64 = makefunc.np((x) => x + 10000000000, int64_as_float_t, null, int64_as_float_t);
assert.strictEqual(makefunc.js(cbI64, int64_as_float_t, null, int64_as_float_t)(12345), 10000012345);
makefunc.npRelease(cbI64);

const cbBin64 = makefunc.np((x) => x, bin64_t, null, bin64_t);
const sampleBin = bin.make64(0x12345678, 0x01020304);
assert.strictEqual(makefunc.js(cbBin64, bin64_t, null, bin64_t)(sampleBin), sampleBin);
makefunc.npRelease(cbBin64);

// float32_t & float64_t
const cbF32 = makefunc.np((a, b) => a * b, float32_t, null, float32_t, float32_t);
assert.strictEqual(makefunc.js(cbF32, float32_t, null, float32_t, float32_t)(2.5, 4.0), 10.0);
makefunc.npRelease(cbF32);

const cbF64 = makefunc.np((a, b) => a - b, float64_t, null, float64_t, float64_t);
assert.strictEqual(makefunc.js(cbF64, float64_t, null, float64_t, float64_t)(10.5, 3.25), 7.25);
makefunc.npRelease(cbF64);

// VoidPointer / NativePointer
const targetBuf = new AllocatedPointer(32);
const cbPtr = makefunc.np((p, off) => p.add(off), NativePointer, null, VoidPointer, int32_t);
const gotPtr = makefunc.js(cbPtr, NativePointer, null, VoidPointer, int32_t)(targetBuf, 12);
assert.strictEqual(gotPtr.subptr(targetBuf), 12);
makefunc.npRelease(cbPtr);

// JsValueRef
const cbJsRef = makefunc.np((v) => v, makefunc.JsValueRef, null, makefunc.JsValueRef);
const callJsRef = makefunc.js(cbJsRef, makefunc.JsValueRef, null, makefunc.JsValueRef);
const myObj = { k: "native-to-js-ref" };
assert.strictEqual(callJsRef(myObj), myObj);
assert.strictEqual(callJsRef("str-ref"), "str-ref");
assert.strictEqual(callJsRef(987), 987);
makefunc.npRelease(cbJsRef);

// structureReturn: true in native -> JS callback
class Pair extends NativeClass {}
Pair.define({
    first: int32_t,
    second: float64_t,
});

const cbStruct = makefunc.np(
    (a, b) => {
        const p = new Pair(true);
        p.first = a * 2;
        p.second = b + 0.5;
        return p;
    },
    Pair,
    { structureReturn: true },
    int32_t,
    float64_t,
);
const callStruct = makefunc.js(cbStruct, Pair, { structureReturn: true }, int32_t, float64_t);
const pairRes = callStruct(21, 9.25);
assert.ok(pairRes instanceof Pair);
assert.strictEqual(pairRes.first, 42);
assert.strictEqual(pairRes.second, 9.75);
makefunc.npRelease(cbStruct);

// 4. onlyOnce: true automatically unpins after one invocation
const beforeStats = chakraUtil.getHandleTableStats();
const onceCb = makefunc.np((x) => x + 1, int32_t, { onlyOnce: true }, int32_t);
const midStats = chakraUtil.getHandleTableStats();
assert.strictEqual(midStats.pinnedObjectSlots, beforeStats.pinnedObjectSlots + 1);
assert.strictEqual(makefunc.js(onceCb, int32_t, null, int32_t)(99), 100);
const afterStats = chakraUtil.getHandleTableStats();
assert.strictEqual(afterStats.pinnedObjectSlots, beforeStats.pinnedObjectSlots, "onlyOnce must release pin");

console.log("[03-native-to-js] ALL PASSED!");
