"use strict";

const assert = require("assert");

const { AllocatedPointer, StaticPointer, NativePointer, VoidPointer, StructurePointer } = require("../ts/bdsx/core");
const { dll } = require("../ts/bdsx/dll");
const { makefunc } = require("../ts/bdsx/makefunc");
const {
    void_t,
    bool_t,
    int8_t,
    uint8_t,
    int16_t,
    uint16_t,
    int32_t,
    uint32_t,
    int64_as_float_t,
    uint64_as_float_t,
    bin64_t,
    float32_t,
    float64_t,
    CxxString,
} = require("../ts/bdsx/nativetype");
const { NativeClass, nativeClass, nativeField } = require("../ts/bdsx/nativeclass");
const { bin } = require("../ts/bdsx/bin");
const { asm, Register, FloatRegister, OperationSize } = require("../ts/bdsx/assembler");
require("../ts/bdsx/codealloc");

console.log("[02-js-to-native] Testing JS -> native calls (ucrtbase, kernel32, 8 mixed args, all return types, structureReturn)...");

// 1. ucrtbase strlen & atoi & strcmp
const strlen = dll.ucrtbase.module.getFunction("strlen", int64_as_float_t, null, makefunc.Utf8);
assert.strictEqual(strlen(""), 0);
assert.strictEqual(strlen("hello world"), 11);
assert.strictEqual(strlen("日本語"), 9);

const atoi = dll.ucrtbase.module.getFunction("atoi", int32_t, null, makefunc.Utf8);
assert.strictEqual(atoi("42"), 42);
assert.strictEqual(atoi("-12345"), -12345);

const strcmp = dll.ucrtbase.module.getFunction("strcmp", int32_t, null, makefunc.Utf8, makefunc.Utf8);
assert.strictEqual(strcmp("abc", "abc"), 0);
assert.ok(strcmp("abc", "abd") < 0);
assert.ok(strcmp("abd", "abc") > 0);

// 2. kernel32 GetCurrentProcessId & MulDiv
const GetCurrentProcessId = dll.kernel32.module.getFunction("GetCurrentProcessId", uint32_t);
assert.strictEqual(GetCurrentProcessId(), process.pid);

const MulDiv = dll.kernel32.module.getFunction("MulDiv", int32_t, null, int32_t, int32_t, int32_t);
assert.strictEqual(MulDiv(100, 30, 6), 500);
assert.strictEqual(MulDiv(-100, 3, 5), -60);

// 3. Assembled x64 function with 8 mixed int & float/double args:
//    double mix8(int32 a, double b, int32 c, float d, int32 e, double f, int64 g, float h)
// Win64 ABI:
//   arg0 (int32 a):  ecx
//   arg1 (double b): xmm1
//   arg2 (int32 c):  r8d
//   arg3 (float d):  xmm3
//   arg4 (int32 e):  [rsp + 0x28]
//   arg5 (double f): [rsp + 0x30]
//   arg6 (int64 g):  [rsp + 0x38]
//   arg7 (float h):  [rsp + 0x40]
// Returns: (double)a + b + (double)c + (double)d + (double)e + f + (double)g + (double)h
const nativeFns = asm()
    // double mix8(int32 a, double b, int32 c, float d, int32 e, double f, int64 g, float h)
    .label("mix8", true)
    .cvtsi2sd_f_r(FloatRegister.xmm0, Register.rcx, OperationSize.dword)
    .write(0xf2, 0x0f, 0x58, 0xc1) // addsd xmm0, xmm1
    .cvtsi2sd_f_r(FloatRegister.xmm2, Register.r8, OperationSize.dword)
    .write(0xf2, 0x0f, 0x58, 0xc2) // addsd xmm0, xmm2
    .write(0xf3, 0x0f, 0x5a, 0xdb) // cvtss2sd xmm3, xmm3
    .write(0xf2, 0x0f, 0x58, 0xc3) // addsd xmm0, xmm3
    .mov_r_rp(Register.rax, Register.rsp, 1, 0x28, OperationSize.dword)
    .cvtsi2sd_f_r(FloatRegister.xmm2, Register.rax, OperationSize.dword)
    .write(0xf2, 0x0f, 0x58, 0xc2) // addsd xmm0, xmm2
    .movsd_f_rp(FloatRegister.xmm2, Register.rsp, 1, 0x30)
    .write(0xf2, 0x0f, 0x58, 0xc2) // addsd xmm0, xmm2
    .mov_r_rp(Register.rax, Register.rsp, 1, 0x38, OperationSize.qword)
    .cvtsi2sd_f_r(FloatRegister.xmm2, Register.rax, OperationSize.qword)
    .write(0xf2, 0x0f, 0x58, 0xc2) // addsd xmm0, xmm2
    .movss_f_rp(FloatRegister.xmm2, Register.rsp, 1, 0x40)
    .write(0xf3, 0x0f, 0x5a, 0xd2) // cvtss2sd xmm2, xmm2
    .write(0xf2, 0x0f, 0x58, 0xc2) // addsd xmm0, xmm2
    .ret()

    .label("ret_f32", true)
    .write(0xf3, 0x0f, 0x58, 0xc1) // addss xmm0, xmm1
    .ret()

    .label("ret_f64", true)
    .write(0xf2, 0x0f, 0x58, 0xc1) // addsd xmm0, xmm1
    .ret()

    // void make_vec3_member(This* self, Vec3* hiddenOut, int32 dx, double dz)
    .label("make_vec3_member", true)
    .mov_r_rp(Register.rax, Register.rcx, 1, 0, OperationSize.dword)
    .add_r_r(Register.rax, Register.r8, OperationSize.dword)
    .mov_rp_r(Register.rdx, 1, 0, Register.rax, OperationSize.dword)
    .movss_f_rp(FloatRegister.xmm0, Register.rcx, 1, 4)
    .movss_rp_f(Register.rdx, 1, 4, FloatRegister.xmm0)
    .movsd_f_rp(FloatRegister.xmm1, Register.rcx, 1, 8)
    .write(0xf2, 0x0f, 0x58, 0xcb) // addsd xmm1, xmm3
    .movsd_rp_f(Register.rdx, 1, 8, FloatRegister.xmm1)
    .mov_r_r(Register.rax, Register.rdx)
    .ret()

    .compile(`
export proc ret_i32
    mov eax, ecx
    add eax, edx
    ret
endp

export proc ret_i64
    mov rax, rcx
    add rax, rdx
    ret
endp

export proc ret_ptr
    lea rax, [rcx + rdx]
    ret
endp

export proc ret_bool
    test ecx, ecx
    setne al
    movzx eax, al
    ret
endp

export proc ret_jsref
    mov rax, rcx
    ret
endp

; void make_vec3(Vec3* hiddenOut, int32 x, float y, double z)
; rcx = hiddenOut, edx = x, xmm2 = y, xmm3 = z
export proc make_vec3
    mov dword ptr [rcx + 0], edx
    movss dword ptr [rcx + 4], xmm2
    movsd qword ptr [rcx + 8], xmm3
    mov rax, rcx
    ret
endp
`).allocs();

const mix8 = makefunc.js(
    nativeFns.mix8,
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
const mixRes = mix8(10, 0.5, -3, 1.25, 100, 2.5, 1000000, -0.25);
assert.strictEqual(mixRes, 10 + 0.5 - 3 + 1.25 + 100 + 2.5 + 1000000 - 0.25);

// 4. Return types: int32, int64/bin64, float32, float64, bool, pointer, JsValueRef
const retI32 = makefunc.js(nativeFns.ret_i32, int32_t, null, int32_t, int32_t);
assert.strictEqual(retI32(123, -23), 100);

const retI64 = makefunc.js(nativeFns.ret_i64, int64_as_float_t, null, int64_as_float_t, int64_as_float_t);
assert.strictEqual(retI64(50000000000, 1234567890), 51234567890);

const retBin64 = makefunc.js(nativeFns.ret_i64, bin64_t, null, bin64_t, bin64_t);
assert.strictEqual(retBin64(bin.make64(10, 1), bin.make64(20, 2)), bin.make64(30, 3));

const retF32 = makefunc.js(nativeFns.ret_f32, float32_t, null, float32_t, float32_t);
assert.strictEqual(retF32(1.5, 2.25), 3.75);

const retF64 = makefunc.js(nativeFns.ret_f64, float64_t, null, float64_t, float64_t);
assert.strictEqual(retF64(1.125, -0.375), 0.75);

const retBool = makefunc.js(nativeFns.ret_bool, bool_t, null, int32_t);
assert.strictEqual(retBool(0), false);
assert.strictEqual(retBool(42), true);

const retPtr = makefunc.js(nativeFns.ret_ptr, NativePointer, null, VoidPointer, int64_as_float_t);
const baseBuf = new AllocatedPointer(64);
const offsetPtr = retPtr(baseBuf, 24);
assert.ok(offsetPtr instanceof NativePointer);
assert.strictEqual(offsetPtr.subptr(baseBuf), 24);

// JsValueRef roundtrip through native
const retJsRef = makefunc.js(nativeFns.ret_jsref, makefunc.JsValueRef, null, makefunc.JsValueRef);
const sentinel = { tag: "js-to-native-ref" };
assert.strictEqual(retJsRef(sentinel), sentinel);
assert.strictEqual(retJsRef(null), null);
assert.strictEqual(retJsRef(undefined), undefined);
assert.strictEqual(retJsRef(12345), 12345);
assert.strictEqual(retJsRef("hello ref"), "hello ref");
assert.strictEqual(retJsRef(3.25), 3.25);

// 5. structureReturn through hidden pointer (NativeClass + this + structureReturn)
class Vec3 extends NativeClass {}
Vec3.define({
    x: int32_t,
    y: float32_t,
    z: float64_t,
});

const makeVec3 = makefunc.js(nativeFns.make_vec3, Vec3, { structureReturn: true }, int32_t, float32_t, float64_t);
const v = makeVec3(7, 2.5, -19.75);
assert.ok(v instanceof Vec3);
assert.strictEqual(v.x, 7);
assert.strictEqual(v.y, 2.5);
assert.strictEqual(v.z, -19.75);

// Member method with both `this` and `structureReturn: true`
const addVec3 = makefunc.js(nativeFns.make_vec3_member, Vec3, { this: Vec3, structureReturn: true }, int32_t, float64_t);
const v2 = addVec3.call(v, 100, 0.75);
assert.ok(v2 instanceof Vec3);
assert.strictEqual(v2.x, 107);
assert.strictEqual(v2.y, 2.5);
assert.strictEqual(v2.z, -19.0);

console.log("[02-js-to-native] ALL PASSED!");
