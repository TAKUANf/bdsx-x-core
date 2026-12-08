"use strict";

const assert = require("assert");

const core = require("../ts/bdsx/core");
const { uv_async } = core;
const { capi } = require("../ts/bdsx/capi");
const { dll } = require("../ts/bdsx/dll");
const { asmcode } = require("../ts/bdsx/asm/asmcode");
const { makefunc } = require("../ts/bdsx/makefunc");
const { int32_t } = require("../ts/bdsx/nativetype");
const { asm } = require("../ts/bdsx/assembler");
require("../ts/bdsx/codealloc");

console.log("[07-wrong-thread] Testing native worker thread calls (crossThread: false and crossThread: true)...");

// Custom onError handler that simply returns eax (the JSRT/Node-API error code, 0x10003 = JsErrorNoCurrentContext)
// directly to the native caller without touching V8 on the wrong thread!
const returnErrorCode = asm().compile(`
proc return_err_code
    ; eax already holds the error code from callJsFunctionBridge (0x10003)
    ret
endp
`).allocs().return_err_code;

async function main() {
    const jsThreadId = dll.kernel32.GetCurrentThreadId();
    assert.strictEqual(jsThreadId, capi.nodeThreadId);

    // 1. Wrong thread with crossThread: false -> must NOT touch V8; returns 0x10003 (JsErrorNoCurrentContext)
    let wrongThreadInvokedJs = false;
    const nonCrossThunk = makefunc.np(
        (a, b) => {
            wrongThreadInvokedJs = true;
            return a + b;
        },
        int32_t,
        { onError: returnErrorCode },
        int32_t,
        int32_t,
    );

    const r1 = await core.__testHelpers.callOnNativeThread(nonCrossThunk, 10, 20);
    assert.notStrictEqual(r1.workerThreadId, jsThreadId, "Worker must run on a distinct OS thread");
    assert.strictEqual(r1.result, 0x10003, `Expected JsErrorNoCurrentContext (0x10003), got 0x${(r1.result >>> 0).toString(16)}`);
    assert.strictEqual(wrongThreadInvokedJs, false, "JS callback MUST NOT run on wrong thread");
    makefunc.npRelease(nonCrossThunk);

    // 2. Wrong thread with default onError (jsend_returnZero) -> returns 0 cleanly without crashing
    const nonCrossZeroThunk = makefunc.np(
        (a, b) => a + b,
        int32_t,
        { onError: asmcode.jsend_returnZero },
        int32_t,
        int32_t,
    );
    const r2 = await core.__testHelpers.callOnNativeThread(nonCrossZeroThunk, 10, 20);
    assert.notStrictEqual(r2.workerThreadId, jsThreadId);
    assert.strictEqual(r2.result, 0, "jsend_returnZero must safely return 0 on wrong thread");
    makefunc.npRelease(nonCrossZeroThunk);

    // 3. Wrong thread with crossThread: true -> marshals via uv_async to JS thread, executes on JS thread, returns exact result!
    uv_async.open();
    try {
        let observedTid = 0;
        let callCount = 0;
        const crossThunk = makefunc.np(
            (a, b) => {
                observedTid = dll.kernel32.GetCurrentThreadId();
                callCount++;
                return a * 100 + b;
            },
            int32_t,
            { crossThread: true },
            int32_t,
            int32_t,
        );

        const r3 = await core.__testHelpers.callOnNativeThread(crossThunk, 42, 7);
        assert.notStrictEqual(r3.workerThreadId, jsThreadId, "Caller must be on a worker thread");
        assert.strictEqual(observedTid, jsThreadId, "Callback MUST execute on the JS thread");
        assert.strictEqual(callCount, 1);
        assert.strictEqual(r3.result, 4207, "Worker thread must receive exact return value from JS thread");

        // Run a second cross-thread call to verify repeatable event/async cleanup
        const r4 = await core.__testHelpers.callOnNativeThread(crossThunk, -3, 5);
        assert.strictEqual(callCount, 2);
        assert.strictEqual(r4.result, -295);

        makefunc.npRelease(crossThunk);
    } finally {
        uv_async.close();
    }

    console.log("[07-wrong-thread] ALL PASSED!");
}

main().catch((err) => {
    console.error("[07-wrong-thread] FAILED:", err);
    process.exit(1);
});
