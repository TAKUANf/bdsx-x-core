"use strict";

const assert = require("assert");
const core = require("../../ts/bdsx/core");
const { RuntimeError, runtimeError } = core;
const { launchStandin } = require("../launcher");

const standin = launchStandin();

(async () => {
    await standin.waitForTicks(3);

    // Part A: Recoverable native crash inside JS -> native call
    let caught = null;
    try {
        standin.crashNow(0);
    } catch (err) {
        caught = err;
    }
    assert.ok(caught instanceof RuntimeError, `Expected RuntimeError, got ${caught}`);
    assert.strictEqual(caught.code, 0xc0000005, `Expected ACCESS_VIOLATION (0xC0000005), got 0x${caught.code.toString(16)}`);
    assert.ok(Array.isArray(caught.nativeStack) && caught.nativeStack.length >= 2,
        `Expected >= 2 nativeStack frames, got ${caught.nativeStack && caught.nativeStack.length}`);
    assert.strictEqual(caught.nativeStack[0].moduleName, "standin_server.exe",
        `Expected top frame in standin_server.exe, got ${caught.nativeStack[0].moduleName}`);

    // Verify server continues ticking after recoverable crash!
    const beforeTick = standin.getTickCount();
    const afterTick = await standin.waitForTicks(5);
    assert.ok(afterTick >= beforeTick + 5, "Game loop must keep running after caught RuntimeError");
    console.log(
        `[T05_RECOVERED] code=0x${caught.code.toString(16)} frames=${caught.nativeStack.length} ` +
        `topMod=${caught.nativeStack[0].moduleName} ticksAfter=${afterTick - beforeTick}`
    );

    // Part B: Fatal native crash inside the game loop (OUTSIDE any JS -> native call!)
    runtimeError.setHandler((err) => {
        const info = {
            isRuntimeError: err instanceof RuntimeError,
            code: err && err.code,
            frames: err && Array.isArray(err.nativeStack) ? err.nativeStack.length : 0,
            topMod: err && err.nativeStack && err.nativeStack[0] ? err.nativeStack[0].moduleName : null,
            topFn: err && err.nativeStack && err.nativeStack[0] ? err.nativeStack[0].functionName : null,
        };
        // Write synchronously to fd 1 so stdout is guaranteed flushed before TerminateProcess
        require("fs").writeSync(1, `[T05_FATAL] ${JSON.stringify(info)}\n`);
    });

    standin.requestTickCrash();
})().catch((err) => {
    console.error("[t05-crashes] UNEXPECTED ERROR:", err);
    standin.requestStop();
    process.exit(1);
});
