"use strict";

const assert = require("assert");

const { VoidPointer, jshook, chakraUtil } = require("../ts/bdsx/core");
const { asmcode } = require("../ts/bdsx/asm/asmcode");
const { makefunc } = require("../ts/bdsx/makefunc");
const { int32_t } = require("../ts/bdsx/nativetype");
const { asm } = require("../ts/bdsx/assembler");
require("../ts/bdsx/codealloc");

console.log("[06-nesting-errors] Testing 100-level JS<->native nesting and callback exception handling...");

// Native trampoline that calls `fn(depth)` with a real native stack frame (non-tail call!)
const trampolineCode = asm().compile(`
proc native_bounce
    sub rsp, 0x28
    mov rax, rcx
    mov ecx, edx
    call rax
    add rsp, 0x28
    ret
endp
`).allocs();

const nativeBounce = makefunc.js(trampolineCode.native_bounce, int32_t, null, VoidPointer, int32_t);

// 1. 100 levels deep: JS -> native -> JS -> native ...
let maxDepthSeen = 0;
const recurseThunk = makefunc.np(
    (depth) => {
        if (depth > maxDepthSeen) maxDepthSeen = depth;
        if (depth >= 100) return depth;
        return depth + nativeBounce(recurseThunk, depth + 1);
    },
    int32_t,
    null,
    int32_t,
);

const sum100 = nativeBounce(recurseThunk, 1);
assert.strictEqual(maxDepthSeen, 100, "Must reach depth 100");
assert.strictEqual(sum100, (100 * 101) / 2, "Sum 1..100 must be 5050");
makefunc.npRelease(recurseThunk);

// 2. JS exception thrown inside makefunc.np callback (matches makefunc.ts:111 onError + jshook.fireError)
const receivedErrors = [];
const prevOnError = jshook.getOnError();
jshook.setOnError((err) => {
    receivedErrors.push(err);
});

const thrownObj = new Error("callback-failure-test");
const failCb = makefunc.np(
    (x) => {
        if (x === 13) throw thrownObj;
        return x * 2;
    },
    int32_t,
    { onError: asmcode.jsend_returnZero },
    int32_t,
);

assert.strictEqual(nativeBounce(failCb, 5), 10);
assert.strictEqual(receivedErrors.length, 0);

// Trigger exception inside native -> JS callback
const errReturn = nativeBounce(failCb, 13);
assert.strictEqual(errReturn, 0, "jsend_returnZero must return 0 on JS exception");
assert.strictEqual(receivedErrors.length, 1, "jshook error handler must be invoked once");
assert.strictEqual(receivedErrors[0], thrownObj, "Exact thrown Error object must reach jshook.setOnError");

// Subsequent call must work cleanly with no stale pending exception!
assert.strictEqual(nativeBounce(failCb, 21), 42);
assert.strictEqual(receivedErrors.length, 1);
makefunc.npRelease(failCb);

// 3. Exception thrown deep inside nested JS -> native -> JS (depth 20)
let depthReached = 0;
const deepFailThunk = makefunc.np(
    (d) => {
        depthReached = d;
        if (d === 20) {
            throw new Error("deep-boom-at-20");
        }
        return d + nativeBounce(deepFailThunk, d + 1);
    },
    int32_t,
    { onError: asmcode.jsend_returnZero },
    int32_t,
);

const deepResult = nativeBounce(deepFailThunk, 1);
assert.strictEqual(depthReached, 20);
// Depth 20 threw -> returned 0 to depth 19 -> outer frames sum 1..19 = 190!
assert.strictEqual(deepResult, (19 * 20) / 2);
assert.strictEqual(receivedErrors.length, 2);
assert.strictEqual(receivedErrors[1].message, "deep-boom-at-20");
makefunc.npRelease(deepFailThunk);

// 4. Non-Error throw (string / object) also reaches jshook cleanly
const throwStringCb = makefunc.np(
    () => {
        throw "raw-string-exception";
    },
    int32_t,
    { onError: asmcode.jsend_returnZero },
    int32_t,
);
assert.strictEqual(nativeBounce(throwStringCb, 1), 0);
assert.strictEqual(receivedErrors.length, 3);
assert.strictEqual(receivedErrors[2], "raw-string-exception");
makefunc.npRelease(throwStringCb);

jshook.setOnError(prevOnError);

// 5. Exception thrown during makefunc.js argument marshalling (invalid arg type)
const strictFn = makefunc.js(trampolineCode.native_bounce, int32_t, null, VoidPointer, int32_t);
assert.throws(() => strictFn("not-a-pointer", 1), TypeError);
// Subsequent valid call succeeds
const okCb = makefunc.np((x) => x + 7, int32_t, null, int32_t);
assert.strictEqual(strictFn(okCb, 35), 42);
makefunc.npRelease(okCb);

console.log("[06-nesting-errors] ALL PASSED!");
