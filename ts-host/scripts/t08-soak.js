"use strict";

const assert = require("assert");
const core = require("../../ts/bdsx/core");
const { AllocatedPointer, VoidPointer, cgate } = core;
const { makefunc } = require("../../ts/bdsx/makefunc");
const { int32_t, uint32_t } = require("../../ts/bdsx/nativetype");
const { launchStandin } = require("../launcher");

const DURATION_SEC = Number(process.env.T08_DURATION_SEC || 600);
const SAMPLE_INTERVAL_MS = 15_000;
const GC_INTERVAL_MS = 5_000;

assert.strictEqual(typeof global.gc, "function", "t08-soak must run with --expose-gc");

// Bind kernel32!GetCurrentProcess and kernel32!K32GetProcessMemoryInfo for exact Win32 Private Bytes
const k32 = cgate.GetModuleHandleW("kernel32.dll");
const getCurrentProcess = makefunc.js(cgate.GetProcAddress(k32, "GetCurrentProcess"), VoidPointer);
const k32GetProcessMemoryInfo = makefunc.js(
    cgate.GetProcAddress(k32, "K32GetProcessMemoryInfo"),
    int32_t,
    null,
    VoidPointer,
    VoidPointer,
    uint32_t,
);

const pmcBuf = new AllocatedPointer(80); // sizeof(PROCESS_MEMORY_COUNTERS_EX) on x64 = 80
const selfHandle = getCurrentProcess();

function readWin32MemoryMiB() {
    pmcBuf.setUint32(80, 0); // cb = 80
    const ok = k32GetProcessMemoryInfo(selfHandle, pmcBuf, 80);
    assert.ok(ok !== 0, "K32GetProcessMemoryInfo failed");
    const ws = pmcBuf.getUint64AsFloat(16); // WorkingSetSize
    const peakCommit = pmcBuf.getUint64AsFloat(64); // PeakPagefileUsage
    const privateBytes = pmcBuf.getUint64AsFloat(72); // PrivateUsage
    const mib = 1024 * 1024;
    return {
        wsMiB: ws / mib,
        privateMiB: privateBytes / mib,
        peakCommitMiB: peakCommit / mib,
    };
}

console.log(`[t08-soak] Starting ${DURATION_SEC}s 20Hz soak test (pid=${process.pid})...`);
const standin = launchStandin();

// Lightweight scratch buffer & worker handler exercised continuously
const scratch = new AllocatedPointer(64);
standin.onWorker((a, b) => a + b);

let tickCount = 0;
let prevTickNs = 0n;
let maxTickMs = 0;
let sumTickMs = 0;
let tickIntervalCount = 0;
let timerTicks100 = 0;
let microtaskCount = 0;
let gcCount = 0;

standin.onTick((tick) => {
    tickCount++;
    const nowNs = process.hrtime.bigint();
    if (prevTickNs !== 0n) {
        const dtMs = Number(nowNs - prevTickNs) / 1e6;
        if (dtMs > maxTickMs) maxTickMs = dtMs;
        sumTickMs += dtMs;
        tickIntervalCount++;
    }
    prevTickNs = nowNs;

    // Exercise pointer read/write and JS->native call on every tick
    scratch.setInt32(tick & 0x7fffffff, 0);
    const v = scratch.getInt32(0);
    if ((tick & 15) === 0) {
        const m = standin.mixedFn(v & 0xff, 0.5, 1, 0.25, 10, 0.25);
        assert.ok(Number.isFinite(m));
    }
});

const samples = [];
let peakPrivateMiB = 0;
const tStartMs = Date.now();

function recordSample(tag) {
    global.gc();
    const elapsedSec = (Date.now() - tStartMs) / 1000;
    const win = readWin32MemoryMiB();
    const mu = process.memoryUsage();
    const mib = 1024 * 1024;
    if (win.privateMiB > peakPrivateMiB) peakPrivateMiB = win.privateMiB;
    const s = {
        elapsedSec: Number(elapsedSec.toFixed(1)),
        ticks: tickCount,
        privateMiB: Number(win.privateMiB.toFixed(2)),
        peakCommitMiB: Number(win.peakCommitMiB.toFixed(2)),
        wsMiB: Number(win.wsMiB.toFixed(2)),
        heapUsedMiB: Number((mu.heapUsed / mib).toFixed(2)),
        externalMiB: Number((mu.external / mib).toFixed(2)),
        workerSeq: standin.getWorkerDoneSeq(),
        uvMaxDepth: core.__hostDiagnostics.getUvRunMaxDepth(),
    };
    samples.push(s);
    console.log(
        `[T08_SAMPLE] tag=${tag} t=${s.elapsedSec.toFixed(1)}s ticks=${s.ticks} ` +
        `private=${s.privateMiB.toFixed(2)}MiB peakCommit=${s.peakCommitMiB.toFixed(2)}MiB ` +
        `heapUsed=${s.heapUsedMiB.toFixed(2)}MiB workerSeq=${s.workerSeq} uvMaxDepth=${s.uvMaxDepth}`
    );
}

const h100 = setInterval(() => {
    timerTicks100++;
    const tmp = { idx: timerTicks100, arr: [1, 2, 3, 4], str: `tick-${timerTicks100}` };
    Promise.resolve(tmp.idx).then(() => {
        microtaskCount++;
    });
}, 100);

const h1000 = setInterval(() => {
    const buf = Buffer.alloc(4096, timerTicks100 & 0xff);
    assert.strictEqual(buf.length, 4096);
}, 1000);

const hGc = setInterval(() => {
    global.gc();
    gcCount++;
    standin.triggerWorker(gcCount, 7);
}, GC_INTERVAL_MS);

const hSample = setInterval(() => {
    recordSample("periodic");
}, SAMPLE_INTERVAL_MS);

(async () => {
    await standin.waitForTicks(5);
    recordSample("start");

    await new Promise((resolve) => setTimeout(resolve, DURATION_SEC * 1000));

    clearInterval(h100);
    clearInterval(h1000);
    clearInterval(hGc);
    clearInterval(hSample);

    recordSample("end");

    const meanTickMs = tickIntervalCount > 0 ? sumTickMs / tickIntervalCount : 0;
    const minExpectedTicks = Math.floor(DURATION_SEC * 20 * 0.85);
    assert.ok(tickCount >= minExpectedTicks, `Too few ticks: ${tickCount} < ${minExpectedTicks}`);
    assert.strictEqual(core.__hostDiagnostics.getUvRunMaxDepth(), 1, "uv_run must never be re-entered");
    assert.ok(timerTicks100 >= Math.floor(DURATION_SEC * 5), `Too few 100ms timers fired: ${timerTicks100}`);
    assert.ok(microtaskCount >= Math.floor(DURATION_SEC * 5), `Too few microtasks ran: ${microtaskCount}`);
    assert.ok(standin.getWorkerDoneSeq() >= Math.floor(DURATION_SEC / 10), `Too few worker calls: ${standin.getWorkerDoneSeq()}`);

    // Compute plateau / leveling stats across samples (exclude the initial warmup sample)
    const periodic = samples.slice(1);
    const quarter = Math.max(1, Math.floor(periodic.length / 4));
    const earlySlice = periodic.slice(0, quarter);
    const lateSlice = periodic.slice(-quarter);
    const avg = (arr) => arr.reduce((a, b) => a + b.privateMiB, 0) / arr.length;
    const earlyAvg = avg(earlySlice);
    const lateAvg = avg(lateSlice);
    const driftMiB = lateAvg - earlyAvg;

    const finalWin = readWin32MemoryMiB();
    const summary = {
        durationSec: DURATION_SEC,
        ticks: tickCount,
        meanTickMs: Number(meanTickMs.toFixed(2)),
        maxTickMs: Number(maxTickMs.toFixed(2)),
        gcCount,
        timerTicks100,
        workerSeq: standin.getWorkerDoneSeq(),
        uvMaxDepth: core.__hostDiagnostics.getUvRunMaxDepth(),
        sampleCount: samples.length,
        earlyPrivateAvgMiB: Number(earlyAvg.toFixed(2)),
        latePrivateAvgMiB: Number(lateAvg.toFixed(2)),
        driftMiB: Number(driftMiB.toFixed(2)),
        peakSampledPrivateMiB: Number(peakPrivateMiB.toFixed(2)),
        peakCommitMiB: Number(finalWin.peakCommitMiB.toFixed(2)),
    };
    console.log(`[T08_SUMMARY] ${JSON.stringify(summary)}`);

    // Private bytes must level off (no steady leak) and stay far below 2 GiB cap
    assert.ok(driftMiB < 15.0, `Private bytes drifted upward by ${driftMiB.toFixed(2)} MiB (early=${earlyAvg.toFixed(2)}, late=${lateAvg.toFixed(2)})`);
    assert.ok(finalWin.peakCommitMiB < 256.0, `Peak commit too high: ${finalWin.peakCommitMiB.toFixed(2)} MiB`);

    standin.requestStop();
    await standin.waitForClose();
    console.log("[t08-soak] ALL PASSED!");
})().catch((err) => {
    console.error("[t08-soak] FAILED:", err);
    clearInterval(h100);
    clearInterval(h1000);
    clearInterval(hGc);
    clearInterval(hSample);
    standin.requestStop();
    process.exit(1);
});
