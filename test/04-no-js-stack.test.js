"use strict";

const assert = require("assert");

const core = require("../ts/bdsx/core");
const { AllocatedPointer, jshook } = core;
const { asmcode } = require("../ts/bdsx/asm/asmcode");
const { makefunc } = require("../ts/bdsx/makefunc");
const { int32_t } = require("../ts/bdsx/nativetype");

console.log("[04-no-js-stack] Testing native -> JS entry from libuv timer with NO JS on stack...");

async function run() {
    const outSlot = new AllocatedPointer(8);
    outSlot.setInt32(0, 0);

    const events = [];
    let resolveDone;
    const donePromise = new Promise((r) => { resolveDone = r; });

    const thunk = makefunc.np(
        (a, b) => {
            events.push(`callback(${a},${b})`);
            process.nextTick(() => {
                events.push("nextTick");
            });
            Promise.resolve().then(() => {
                events.push("promise");
                if (events.includes("nextTick")) {
                    resolveDone();
                }
            });
            // Also resolve if nextTick runs after promise (Node runs nextTick before microtasks)
            process.nextTick(() => {
                Promise.resolve().then(() => {
                    events.push("nextTick->promise");
                    resolveDone();
                });
            });
            return a * 10 + b;
        },
        int32_t,
        null,
        int32_t,
        int32_t,
    );

    // Schedule native libuv timer (delay 20ms) that calls thunk directly from C with NO JS on stack
    core.__testHelpers.scheduleUvThunk(20, thunk, 7, 5, outSlot);

    // Schedule a later JS timer to verify microtasks/nextTick ran immediately after the native callback returned,
    // NOT deferred until some later JS turn!
    let laterTimerRanBeforeMicrotasks = false;
    const laterTimer = setTimeout(() => {
        if (!events.includes("nextTick") || !events.includes("promise")) {
            laterTimerRanBeforeMicrotasks = true;
        }
    }, 100);

    await donePromise;
    clearTimeout(laterTimer);

    // Note: napi_close_callback_scope drains nextTick & Promise microtasks right as the
    // JS thunk returns (even before timer_fire_cb stores `r` into `*ctx->out_result`),
    // so yield one macrotask tick to observe the native caller's stored return value.
    await new Promise((r) => setImmediate(r));
    makefunc.npRelease(thunk);

    assert.strictEqual(outSlot.getInt32(0), 75, "Native caller must observe return value 75");
    assert.strictEqual(events[0], "callback(7,5)");
    assert.ok(events.includes("nextTick"), "process.nextTick inside zero-JS-stack callback MUST run");
    assert.ok(events.includes("promise"), "Promise.then inside zero-JS-stack callback MUST run");
    assert.strictEqual(laterTimerRanBeforeMicrotasks, false, "Microtasks/nextTick must drain before later timers");
    // In Node.js, process.nextTick runs before Promise microtasks
    assert.ok(events.indexOf("nextTick") < events.indexOf("promise"), `Expected nextTick before promise, got: ${JSON.stringify(events)}`);

    // Also test JS exception thrown from a zero-JS-stack callback with onError: jsend_returnZero
    const errOut = new AllocatedPointer(8);
    errOut.setInt32(999, 0);
    const caughtErrors = [];
    const prevErr = jshook.getOnError();
    let resolveErrDone;
    const errDone = new Promise((r) => { resolveErrDone = r; });

    jshook.setOnError((err) => {
        caughtErrors.push(err);
        Promise.resolve().then(resolveErrDone);
    });

    const throwingThunk = makefunc.np(
        () => {
            throw new Error("boom-from-zero-js-stack");
        },
        int32_t,
        { onError: asmcode.jsend_returnZero },
        int32_t,
        int32_t,
    );

    core.__testHelpers.scheduleUvThunk(15, throwingThunk, 1, 2, errOut);
    await errDone;

    // Wait a tick for uv_timer callback to store return value into errOut
    await new Promise((r) => setTimeout(r, 20));
    jshook.setOnError(prevErr);
    makefunc.npRelease(throwingThunk);

    assert.strictEqual(errOut.getInt32(0), 0, "jsend_returnZero must return 0 to native caller");
    assert.strictEqual(caughtErrors.length, 1);
    assert.ok(caughtErrors[0] instanceof Error);
    assert.strictEqual(caughtErrors[0].message, "boom-from-zero-js-stack");

    console.log("[04-no-js-stack] ALL PASSED! Events:", events.join(" -> "));
}

run().catch((err) => {
    console.error("[04-no-js-stack] FAILED:", err);
    process.exit(1);
});
