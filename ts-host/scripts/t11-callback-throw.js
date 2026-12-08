"use strict";

const assert = require("assert");
const fs = require("fs");
const core = require("../../ts/bdsx/core");
const { AllocatedPointer, RuntimeError, VoidPointer, chakraUtil, runtimeError } = core;
const { makefunc } = require("../../ts/bdsx/makefunc");
const { int32_t, uint32_t, void_t } = require("../../ts/bdsx/nativetype");

const invokeThunkN = makefunc.js(core.__testHelpers.invokeThunkNPtr, void_t, null, VoidPointer, int32_t);
const jsGetAndClearException = makefunc.js(chakraUtil.JsGetAndClearException, uint32_t, null, VoidPointer);

const thrownSentinel = new Error("callback-default-onerror-boom");
const outHandleBuf = new AllocatedPointer(8);

runtimeError.setHandler((err) => {
    const jsErrCode = jsGetAndClearException(outHandleBuf);
    const recovered = outHandleBuf.getJsValueRef(0);
    const info = {
        isRuntimeError: err instanceof RuntimeError,
        code: err ? err.code : null,
        codeHex: err ? "0x" + (err.code >>> 0).toString(16).toUpperCase() : null,
        frames: err && Array.isArray(err.nativeStack) ? err.nativeStack.length : 0,
        jsGetErrRc: jsErrCode,
        recoveredSameObject: recovered === thrownSentinel,
        recoveredMessage: recovered && recovered.message ? recovered.message : String(recovered),
    };
    fs.writeSync(1, `[T11_HANDLER] ${JSON.stringify(info)}\n`);
});

// Default onError (asmcode.jsend_crash -> raise_runtime_error -> 0xE0030001)
const throwingCb = makefunc.np(() => {
    throw thrownSentinel;
}, void_t);

// Invoke throwing callback from native code called from JS
invokeThunkN(throwingCb, 1);

// Should never reach here (runtimeErrorRaise terminates process with 0xFFFFFFFF)
assert.fail("Expected invokeThunkN(throwingCb, 1) to terminate via runtimeErrorRaise");
