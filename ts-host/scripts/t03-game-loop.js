"use strict";

const assert = require("assert");
const fs = require("fs");
const path = require("path");

const core = require("../../ts/bdsx/core");
const { cgate } = core;
const { capi } = require("../../ts/bdsx/capi");
const { dll } = require("../../ts/bdsx/dll");
const { launchStandin } = require("../launcher");

const MEASURE_DURATION_MS = Number(process.env.T03_MEASURE_MS || 60_000);

console.log(`[t03-game-loop] Launching stand-in server (measure=${MEASURE_DURATION_MS}ms)...`);
const standin = launchStandin();

// 1. Mixed int & float/double arguments check (6 args: int32, f64, int32, f32, int64, f64)
const mixedRes = standin.mixedFn(10, 0.5, -3, 1.25, 1_000_000, -0.25);
assert.strictEqual(mixedRes, 1_000_008.5, `Expected 1000008.5, got ${mixedRes}`);
console.log(`[t03-game-loop] mixedFn ok: ${mixedRes}`);

// 2. Worker callback routed to Node thread
let workerSeenTid = 0;
let workerCallCount = 0;
standin.onWorker((a, b) => {
    workerSeenTid = dll.kernel32.GetCurrentThreadId();
    workerCallCount++;
    return a * 10 + b;
});

// 3. Per-tick hook state
let firstTickChecked = false;
let plainNodeLoopOnceDone = false;
let tickStackSample = "";
let collecting = false;
let prevTickNs = 0n;
const tickIntervalsMs = [];

standin.onTick((tickIdx) => {
    const nowNs = process.hrtime.bigint();
    if (!firstTickChecked) {
        firstTickChecked = true;
        // Must run on Node thread
        const curTid = dll.kernel32.GetCurrentThreadId();
        assert.strictEqual(curTid, capi.nodeThreadId, "onTick must run on Node thread");
        assert.strictEqual(standin.getGameThreadId(), capi.nodeThreadId, "game loop thread must be Node thread");

        // Must have NO JS on stack above the tick thunk & uv_run depth must be 0
        assert.strictEqual(core.__hostDiagnostics.getUvRunCurrentDepth(), 0, "onTick must run with uv_run depth 0");
        const stack = String(new Error("tick-stack-probe").stack || "");
        tickStackSample = stack;
        const frames = stack.split("\n").slice(1).map((s) => s.trim());
        // Only this callback + launcher.js tickThunk wrapper should be in JS stack — no entry.js / Module._load / timers
        assert.ok(frames.length <= 4, `Expected shallow native-entry stack (no outer JS frames), got:\n${stack}`);
        assert.ok(!stack.includes("Module._load"), `Unexpected Module._load frame in native tick stack:\n${stack}`);
        assert.ok(!stack.includes("listOnTimeout"), `Unexpected timer frame in native tick stack:\n${stack}`);
    }

    if (!plainNodeLoopOnceDone && tickIdx >= 3) {
        plainNodeLoopOnceDone = true;
        // Call cgate.nodeLoopOnce() directly from plain JS (uv_run depth == 0)
        assert.strictEqual(core.__hostDiagnostics.getUvRunCurrentDepth(), 0);
        cgate.nodeLoopOnce();
        assert.strictEqual(core.__hostDiagnostics.getUvRunMaxDepth(), 1, "uv_run max depth must stay 1 after plain nodeLoopOnce");
    }

    if (collecting) {
        if (prevTickNs !== 0n) {
            tickIntervalsMs.push(Number(nowNs - prevTickNs) / 1e6);
        }
        prevTickNs = nowNs;
    }
});

async function runChecks() {
    // Wait until game loop is actively ticking
    await standin.waitForTicks(5);
    assert.ok(firstTickChecked, "First tick assertions must have executed");
    assert.ok(plainNodeLoopOnceDone, "Plain JS cgate.nodeLoopOnce must have executed");
    console.log(`[t03-game-loop] Game thread=${standin.getGameThreadId()} === nodeThreadId=${capi.nodeThreadId}`);

    // 4. All 5 async mechanisms during the running game
    let timerFired = false;
    let timerNodeLoopOnceDepth = -1;
    await new Promise((resolve, reject) => {
        setTimeout(() => {
            try {
                timerFired = true;
                timerNodeLoopOnceDepth = core.__hostDiagnostics.getUvRunCurrentDepth();
                // Must be >= 1 inside uv_run callback; calling cgate.nodeLoopOnce() here MUST NOT re-enter uv_run!
                assert.strictEqual(timerNodeLoopOnceDepth, 1, `Expected uv_run depth 1 inside setTimeout, got ${timerNodeLoopOnceDepth}`);
                cgate.nodeLoopOnce();
                assert.strictEqual(core.__hostDiagnostics.getUvRunMaxDepth(), 1, "uv_run MUST NOT be re-entered when nodeLoopOnce is called from setTimeout!");
                resolve();
            } catch (e) {
                reject(e);
            }
        }, 30);
    });
    assert.ok(timerFired, "setTimeout must fire");

    let intervalCount = 0;
    await new Promise((resolve) => {
        const h = setInterval(() => {
            intervalCount++;
            if (intervalCount >= 3) {
                clearInterval(h);
                resolve();
            }
        }, 25);
    });
    assert.ok(intervalCount >= 3, "setInterval must fire >= 3 times");

    const promiseVal = await Promise.resolve(10)
        .then((v) => v * 3)
        .then((v) => v + 12);
    assert.strictEqual(promiseVal, 42, "Chained Promises must resolve");

    let nextTickRan = false;
    await new Promise((resolve) => {
        process.nextTick(() => {
            nextTickRan = true;
            resolve();
        });
    });
    assert.ok(nextTickRan, "process.nextTick must run");

    const fileContent = await fs.promises.readFile(__filename, "utf8");
    assert.ok(fileContent.includes("[t03-game-loop]"), "fs.promises.readFile must succeed during running game");

    console.log("[t03-game-loop] All 5 async mechanisms + timer-callback nodeLoopOnce ok (uv_run maxDepth=1)");

    // 5. Worker thread cross-thread routing
    const beforeSeq = standin.getWorkerDoneSeq();
    standin.triggerWorker(4, 2);
    const deadline = Date.now() + 5000;
    while (standin.getWorkerDoneSeq() <= beforeSeq) {
        if (Date.now() > deadline) {
            throw new Error("Timed out waiting for worker thread callback");
        }
        await new Promise((r) => setTimeout(r, 10));
    }
    assert.strictEqual(workerCallCount, 1, "Worker callback must run once");
    assert.strictEqual(workerSeenTid, capi.nodeThreadId, "Worker callback must execute on Node thread");
    assert.strictEqual(standin.getWorkerLastResult(), 42, "Worker return value must propagate back to worker thread");
    console.log(`[t03-game-loop] Worker routing ok: tid=${workerSeenTid} result=42`);

    // 6. Tick timing measurement over MEASURE_DURATION_MS (default 60 seconds)
    collecting = true;
    prevTickNs = 0n;
    const tStart = Date.now();
    await new Promise((resolve) => setTimeout(resolve, MEASURE_DURATION_MS));
    collecting = false;
    const elapsedMs = Date.now() - tStart;

    assert.ok(tickIntervalsMs.length >= Math.floor((MEASURE_DURATION_MS / 50) * 0.85),
        `Too few ticks collected: ${tickIntervalsMs.length} over ${elapsedMs}ms`);

    const sorted = [...tickIntervalsMs].sort((a, b) => a - b);
    const sum = sorted.reduce((acc, v) => acc + v, 0);
    const mean = sum / sorted.length;
    const min = sorted[0];
    const max = sorted[sorted.length - 1];
    const pct = (p) => sorted[Math.min(sorted.length - 1, Math.floor(sorted.length * p))];
    const median = pct(0.5);
    const p95 = pct(0.95);
    const p99 = pct(0.99);
    const worstLateness = Math.max(0, max - 50.0);

    console.log(
        `[t03-game-loop] TICK_STATS count=${sorted.length} elapsedMs=${elapsedMs} ` +
        `min=${min.toFixed(2)}ms mean=${mean.toFixed(2)}ms median=${median.toFixed(2)}ms ` +
        `p95=${p95.toFixed(2)}ms p99=${p99.toFixed(2)}ms max=${max.toFixed(2)}ms ` +
        `worstLateness=${worstLateness.toFixed(2)}ms`
    );

    // Final invariant: uv_run was NEVER re-entered throughout the entire run!
    const maxDepth = core.__hostDiagnostics.getUvRunMaxDepth();
    assert.strictEqual(maxDepth, 1, `uv_run max depth must be 1 (never re-entered), got ${maxDepth}`);
    console.log(`[t03-game-loop] uv_run maxDepth=${maxDepth} (strictly non-reentrant)`);

    // Stop cleanly
    standin.requestStop();
    await standin.waitForClose();
    console.log("[t03-game-loop] ALL PASSED!");
}

runChecks().catch((err) => {
    console.error("[t03-game-loop] FAILED:", err);
    standin.requestStop();
    process.exit(1);
});
