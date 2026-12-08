"use strict";

const assert = require("assert");

const core = require("../ts/bdsx/core");
const {
    AllocatedPointer,
    NativePointer,
    VoidPointer,
    RuntimeError,
    runtimeError,
    jshook,
    cxxException,
    uv_async,
    MultiThreadQueue,
    chakraUtil,
} = core;
const { dll } = require("../ts/bdsx/dll");
const { capi } = require("../ts/bdsx/capi");
const { asmcode } = require("../ts/bdsx/asm/asmcode");
const { makefunc } = require("../ts/bdsx/makefunc");
const { void_t, bool_t, int32_t, int64_as_float_t } = require("../ts/bdsx/nativetype");
const { asm } = require("../ts/bdsx/assembler");
require("../ts/bdsx/codealloc");

console.log("[08-runtime-error] Testing Priority 2: RuntimeError (SEH), jshook, cxxException, uv_async, MultiThreadQueue...");

async function main() {
    // ========================================================================
    // 1. Hardware access violation (0xC0000005) -> JS RuntimeError & recovery
    // ========================================================================
    const nullDerefNested = makefunc.js(core.__testHelpers.nullDerefNestedPtr, int32_t, null, int32_t);
    const add4 = makefunc.js(core.__testHelpers.add4NativePtr, int32_t, null, int32_t, int32_t, int32_t, int32_t);

    let caught = null;
    try {
        nullDerefNested(0);
    } catch (e) {
        caught = e;
    }

    assert.ok(caught !== null, "Null dereference in native code must throw");
    assert.ok(caught instanceof Error, "Thrown object must be instanceof Error");
    assert.ok(caught instanceof RuntimeError, "Thrown object must be instanceof RuntimeError");
    assert.strictEqual(caught.code, 0xC0000005, `Expected code 0xC0000005, got 0x${(caught.code >>> 0).toString(16)}`);
    assert.strictEqual(runtimeError.codeToString(caught.code), "EXCEPTION_ACCESS_VIOLATION");
    assert.strictEqual(runtimeError.codeToString(0xC0000094), "EXCEPTION_INT_DIVIDE_BY_ZERO");

    // Check exceptionInfos: [read(0), faultingAddress(0x0)]
    assert.ok(Array.isArray(caught.exceptionInfos) && caught.exceptionInfos.length >= 2);
    assert.ok(caught.exceptionInfos[0] instanceof NativePointer);
    assert.strictEqual(caught.exceptionInfos[0].getAddressLow(), 0, "Fault type should be read (0)");
    assert.ok(caught.exceptionInfos[1] instanceof NativePointer);
    assert.strictEqual(caught.exceptionInfos[1].isNull(), true, "Faulting address should be 0x0");

    // Check nativeStack populated by StackWalk64
    assert.ok(Array.isArray(caught.nativeStack) && caught.nativeStack.length >= 2,
        `Expected >= 2 StackWalk64 frames, got ${caught.nativeStack && caught.nativeStack.length}`);
    const topFrame = caught.nativeStack[0];
    assert.ok(topFrame.address instanceof NativePointer && topFrame.address.isNotNull());
    assert.ok(topFrame.base instanceof NativePointer && topFrame.base.isNotNull(), "Top frame should resolve module base");
    const isHostMode = core.cgate.bdsxCoreVersion.includes("phase2");
    const expectedCoreMod = isHostMode ? "bdsx_core.dll" : "bdsx_core.node";
    assert.strictEqual(topFrame.moduleName, expectedCoreMod, `Expected moduleName ${expectedCoreMod}, got ${topFrame.moduleName}`);
    console.log(
        `[08-runtime-error] Caught RuntimeError: code=0x${caught.code.toString(16)}, frames=${caught.nativeStack.length}, ` +
        `top=${topFrame.moduleName}!${topFrame.functionName || "?"}`,
    );

    // Process MUST stay alive and subsequent JS -> native calls MUST succeed!
    assert.strictEqual(add4(10, 20, 30, 40), 100, "Subsequent native call after RuntimeError must succeed");

    // Also test assembled x64 null deref + repeated recovery (5 times in a row, no leaks)
    const asmFault = asm().compile(`
export proc deref_null
    xor rax, rax
    mov eax, dword ptr [rax]
    ret
endp
`).allocs().deref_null;
    const callAsmFault = makefunc.js(asmFault, int32_t);
    for (let i = 0; i < 5; i++) {
        let err = null;
        try {
            callAsmFault();
        } catch (e) {
            err = e;
        }
        assert.ok(err instanceof RuntimeError, `Iteration ${i}: must throw RuntimeError`);
        assert.strictEqual(err.code, 0xC0000005);
        assert.ok(err.nativeStack.length >= 1);
        assert.strictEqual(add4(i, 1, 2, 3), i + 6, `Iteration ${i}: call after recovery must succeed`);
    }

    // runtimeError.lookUpFunctionEntry on asmcode.callNativeFunction (registered via RtlAddFunctionTable)
    const entry = runtimeError.lookUpFunctionEntry(asmcode.callNativeFunction);
    assert.ok(Array.isArray(entry) && entry.length === 4, "asmcode.callNativeFunction must have a RUNTIME_FUNCTION entry");

    // runtimeError.setHandler & runtimeError.fire
    // Note: in host mode runtimeError.fire is [[noreturn]] (terminates with -1, verified by test-host/05-crashes).
    if (!isHostMode) {
        const firedErrors = [];
        runtimeError.setHandler((err) => {
            firedErrors.push(err);
        });
        const fireFn = makefunc.js(runtimeError.fire, void_t, null, makefunc.JsValueRef);
        const customRe = new RuntimeError("manual-fire-test");
        fireFn(customRe);
        assert.strictEqual(firedErrors.length, 1);
        assert.strictEqual(firedErrors[0], customRe);
        runtimeError.setHandler(null);
    }

    // ========================================================================
    // 2. jshook (setOnError / getOnError / fireError / fireErrorPointer)
    // ========================================================================
    const hooked = [];
    const prevHook = jshook.getOnError();
    const myHandler = (e) => hooked.push(e);
    const returnedPrev = jshook.setOnError(myHandler);
    assert.strictEqual(returnedPrev, prevHook);
    assert.strictEqual(jshook.getOnError(), myHandler);

    const errA = new Error("jshook-direct");
    jshook.fireError(errA);
    assert.strictEqual(hooked.length, 1);
    assert.strictEqual(hooked[0], errA);

    // Invoke jshook.fireErrorPointer directly from native (remember fireErrorPointer releases 1 pin!)
    const errB = new Error("jshook-native");
    chakraUtil.JsAddRef(errB);
    const firePtrFn = makefunc.js(jshook.fireErrorPointer, void_t, null, makefunc.JsValueRef);
    firePtrFn(errB);
    assert.strictEqual(hooked.length, 2);
    assert.strictEqual(hooked[1], errB);

    jshook.setOnError(prevHook);

    // ========================================================================
    // 3. cxxException (trycatch / cxxthrow / cxxthrowString)
    // ========================================================================
    const trycatch = makefunc.js(
        cxxException.trycatch,
        void_t,
        null,
        VoidPointer,
        VoidPointer,
        VoidPointer,
    );
    const cxxThrow = makefunc.js(cxxException.cxxthrow, void_t);
    const cxxThrowStr = makefunc.js(cxxException.cxxthrowString, void_t, null, makefunc.Utf8);

    const paramTag = new AllocatedPointer(8);
    paramTag.setInt32(0x55AA, 0);

    // Case A: no throw
    let tryRan = false;
    let catchRan = false;
    const onTryOk = makefunc.np((p) => {
        tryRan = (p.getInt32(0) === 0x55AA);
    }, void_t, null, NativePointer);
    const onCatch = makefunc.np((p, msgPtr) => {
        catchRan = true;
    }, void_t, null, NativePointer, NativePointer);
    trycatch(paramTag, onTryOk, onCatch);
    assert.strictEqual(tryRan, true);
    assert.strictEqual(catchRan, false);
    makefunc.npRelease(onTryOk);
    makefunc.npRelease(onCatch);

    // Case B: native tryFn tail-calls cxxException.cxxthrowString -> caught by C++ trycatch and delivered to JS onCatchMsg!
    // (Tail-call preserves bdsx_cxx_trycatch's return address on Win64 without needing .pdata unwind info for this test stub.)
    const errMsgBuf = AllocatedPointer.fromString("hello-from-cxx-throw");
    const nativeTryStubs = asm().compile(`
export def cxxThrowStrPtr:qword
export def msgPtr:qword
export proc try_throw_str
    mov rcx, msgPtr
    jmp cxxThrowStrPtr
endp
`).allocs();
    nativeTryStubs.cxxThrowStrPtr.setPointer(cxxException.cxxthrowString, 0);
    nativeTryStubs.msgPtr.setPointer(errMsgBuf, 0);

    let caughtMsg = null;
    let caughtParamOk = false;
    const onCatchMsg = makefunc.np((p, msgPtr) => {
        caughtParamOk = (p.getInt32(0) === 0x55AA);
        caughtMsg = msgPtr.getString();
    }, void_t, null, NativePointer, NativePointer);
    trycatch(paramTag, nativeTryStubs.try_throw_str, onCatchMsg);
    assert.strictEqual(caughtParamOk, true);
    assert.strictEqual(caughtMsg, "hello-from-cxx-throw");

    // Case C: pass cxxException.cxxthrow directly to trycatch -> caught cleanly
    caughtMsg = null;
    caughtParamOk = false;
    trycatch(paramTag, cxxException.cxxthrow, onCatchMsg);
    assert.strictEqual(caughtParamOk, true);
    assert.ok(typeof caughtMsg === "string" && caughtMsg.length > 0);
    makefunc.npRelease(onCatchMsg);

    // Case D: calling cxxthrowString directly from JS (no C++ trycatch) is safely caught by SEH as RuntimeError (0xE06D7363) without unwinding V8
    let rawCxxErr = null;
    try {
        cxxThrowStr("unhandled-cxx");
    } catch (e) {
        rawCxxErr = e;
    }
    assert.ok(rawCxxErr instanceof RuntimeError);
    assert.strictEqual(rawCxxErr.code, 0xE06D7363);

    // ========================================================================
    // 4. uv_async (open / close / call / alloc / post from native worker thread)
    // ========================================================================
    uv_async.open();
    try {
        assert.ok(uv_async.sizeOfTask >= 8);
        let asyncTid = 0;
        let asyncPayload = 0;
        let resolveAsync;
        const asyncDone = new Promise((r) => { resolveAsync = r; });

        const taskCb = makefunc.np(
            (taskPtr) => {
                asyncTid = dll.kernel32.GetCurrentThreadId();
                asyncPayload = taskPtr.getInt32(uv_async.sizeOfTask);
                resolveAsync();
            },
            void_t,
            null,
            NativePointer,
        );

        // Assemble a native worker function that allocates an AsyncTask, writes arg `a` at +sizeOfTask, and posts it!
        const postWorker = asm().compile(`
export def uvAlloc:qword
export def uvPost:qword
export def taskCbPtr:qword
export proc post_from_worker
    keep rbx
    stack 20h
    mov ebx, ecx            ; save payload int32 ` + "`a`" + `
    mov rcx, taskCbPtr
    mov rdx, 8
    call uvAlloc
    mov dword ptr [rax + ${uv_async.sizeOfTask}], ebx
    mov rcx, rax
    call uvPost
    mov eax, ebx
    unwind
    ret
endp
`).allocs();
        postWorker.uvAlloc.setPointer(uv_async.alloc, 0);
        postWorker.uvPost.setPointer(uv_async.post, 0);
        postWorker.taskCbPtr.setPointer(taskCb, 0);

        const wr = await core.__testHelpers.callOnNativeThread(postWorker.post_from_worker, 777123, 0);
        await asyncDone;
        assert.notStrictEqual(wr.workerThreadId, capi.nodeThreadId);
        assert.strictEqual(wr.result, 777123);
        assert.strictEqual(asyncTid, capi.nodeThreadId, "uv_async task must execute on JS thread");
        assert.strictEqual(asyncPayload, 777123, "uv_async payload must arrive intact");
        makefunc.npRelease(taskCb);
    } finally {
        uv_async.close();
    }

    // ========================================================================
    // 5. MultiThreadQueue (JS methods + native cross-thread enqueue/dequeue)
    // ========================================================================
    const q = new MultiThreadQueue(8);
    assert.ok(q instanceof MultiThreadQueue);
    assert.ok(q instanceof VoidPointer);

    const itemIn = new AllocatedPointer(8);
    const itemOut = new AllocatedPointer(8);
    assert.strictEqual(q.tryDequeue(itemOut), false, "Empty queue tryDequeue must return false");

    itemIn.setInt32(111, 0);
    itemIn.setInt32(222, 4);
    q.enqueue(itemIn);
    itemIn.setInt32(333, 0);
    itemIn.setInt32(444, 4);
    q.enqueue(itemIn);

    assert.strictEqual(q.tryDequeue(itemOut), true);
    assert.strictEqual(itemOut.getInt32(0), 111);
    assert.strictEqual(itemOut.getInt32(4), 222);

    q.dequeue(itemOut);
    assert.strictEqual(itemOut.getInt32(0), 333);
    assert.strictEqual(itemOut.getInt32(4), 444);
    assert.strictEqual(q.tryDequeue(itemOut), false);

    // Cross-thread native test: worker thread enqueues [a, b] using MultiThreadQueue.enqueue static pointer!
    const mtqWorker = asm().compile(`
export def mtqPtr:qword
export def mtqEnqueue:qword
export proc worker_enqueue
    stack 38h
    mov dword ptr [rsp + 20h], ecx
    mov dword ptr [rsp + 24h], edx
    mov rcx, mtqPtr
    lea rdx, [rsp + 20h]
    call mtqEnqueue
    mov eax, 1
    unwind
    ret
endp
`).allocs();
    mtqWorker.mtqPtr.setPointer(q, 0);
    mtqWorker.mtqEnqueue.setPointer(MultiThreadQueue.enqueue, 0);

    const mqRes = await core.__testHelpers.callOnNativeThread(mtqWorker.worker_enqueue, 888, 999);
    assert.strictEqual(mqRes.result, 1);
    assert.strictEqual(q.tryDequeue(itemOut), true);
    assert.strictEqual(itemOut.getInt32(0), 888);
    assert.strictEqual(itemOut.getInt32(4), 999);

    console.log("[08-runtime-error] ALL PASSED!");
}

main().catch((err) => {
    console.error("[08-runtime-error] FAILED:", err);
    process.exit(1);
});
