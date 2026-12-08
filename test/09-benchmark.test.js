"use strict";

const assert = require("assert");
const os = require("os");

const core = require("../ts/bdsx/core");
const { AllocatedPointer, VoidPointer, cgate } = core;
const { makefunc } = require("../ts/bdsx/makefunc");
const { void_t, int32_t, int64_as_float_t } = require("../ts/bdsx/nativetype");

const RUNS = 5;
const ITERS = Number(process.env.T09_ITERS || 1_000_000);
const WARMUP = Number(process.env.T09_WARMUP || 50_000);

const k32 = cgate.GetModuleHandleW("kernel32.dll");
const getCurrentThread = makefunc.js(cgate.GetProcAddress(k32, "GetCurrentThread"), VoidPointer);
const setThreadAffinityMask = makefunc.js(
    cgate.GetProcAddress(k32, "SetThreadAffinityMask"),
    int64_as_float_t,
    null,
    VoidPointer,
    int64_as_float_t,
);

function pinToCpu(cpuIndex) {
    const mask = 2 ** cpuIndex;
    const prev = setThreadAffinityMask(getCurrentThread(), mask);
    return prev;
}

function median(values) {
    const sorted = [...values].sort((a, b) => a - b);
    const mid = sorted.length >> 1;
    return sorted.length % 2 === 1 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

function bench(fn) {
    fn(WARMUP);
    if (typeof global.gc === "function") global.gc();

    const runsNsPerOp = [];
    for (let r = 0; r < RUNS; r++) {
        const t0 = process.hrtime.bigint();
        fn(ITERS);
        const elapsedNs = Number(process.hrtime.bigint() - t0);
        runsNsPerOp.push(elapsedNs / ITERS);
    }
    return { median: median(runsNsPerOp), runs: runsNsPerOp };
}

console.log(
    `[09-benchmark] Running ${RUNS} runs x ${ITERS.toLocaleString()} iterations on Node ${process.version} ` +
    `(cpus=${os.cpus().length}, gc=${typeof global.gc === "function"})...`
);

const mem = new AllocatedPointer(64);
mem.setInt32(123456, 0);

const emptyNative = makefunc.js(core.__testHelpers.emptyNativePtr, void_t);
const add4Native = makefunc.js(core.__testHelpers.add4NativePtr, int32_t, null, int32_t, int32_t, int32_t, int32_t);
const invokeThunkN = makefunc.js(core.__testHelpers.invokeThunkNPtr, void_t, null, VoidPointer, int32_t);

let npCalls = 0;
const emptyJsThunk = makefunc.np(() => {
    npCalls++;
}, void_t);

// Sanity check before timing
assert.strictEqual(mem.getInt32(0), 123456);
assert.strictEqual(add4Native(1, 2, 3, 4), 10);
invokeThunkN(emptyJsThunk, 5);
assert.strictEqual(npCalls, 5);

let sink = 0;
const ops = [
    {
        name: "StaticPointer.getInt32",
        fn: (n) => {
            let s = 0;
            for (let i = 0; i < n; i++) s += mem.getInt32(0);
            sink = s;
        },
    },
    {
        name: "StaticPointer.setInt32",
        fn: (n) => {
            for (let i = 0; i < n; i++) mem.setInt32(i, 0);
        },
    },
    {
        name: "JS -> native (0 args, void)",
        fn: (n) => {
            for (let i = 0; i < n; i++) emptyNative();
        },
    },
    {
        name: "JS -> native (4 int32 args)",
        fn: (n) => {
            let s = 0;
            for (let i = 0; i < n; i++) s += add4Native(i, 1, 2, 3);
            sink = s;
        },
    },
    {
        name: "native -> JS (0 args, void)",
        fn: (n) => {
            invokeThunkN(emptyJsThunk, n);
        },
    },
];

const cpuCount = os.cpus().length;
const coreConfigs = [{ label: "P-core (CPU 4)", cpu: Math.min(4, cpuCount - 1) }];
if (cpuCount > 16) {
    coreConfigs.push({ label: "E-core (CPU 16)", cpu: 16 });
}

const origMask = setThreadAffinityMask(getCurrentThread(), 2 ** coreConfigs[0].cpu);
assert.ok(origMask !== 0, "Initial SetThreadAffinityMask failed");

const table = ops.map((op) => ({ name: op.name, results: {} }));

try {
    for (const cfg of coreConfigs) {
        const prev = pinToCpu(cfg.cpu);
        assert.ok(prev !== 0, `SetThreadAffinityMask failed for CPU ${cfg.cpu}`);
        for (let i = 0; i < ops.length; i++) {
            table[i].results[cfg.label] = bench(ops[i].fn);
        }
    }
} finally {
    setThreadAffinityMask(getCurrentThread(), origMask);
}

makefunc.npRelease(emptyJsThunk);

// Print aligned P-core / E-core table
const headerCols = coreConfigs.map((c) => c.label.padStart(18)).join("  ");
console.log(`[09-benchmark] ${"Operation".padEnd(32)} ${headerCols}`);
for (const row of table) {
    const vals = coreConfigs
        .map((c) => `${row.results[c.label].median.toFixed(1)} ns/op`.padStart(18))
        .join("  ");
    console.log(`[09-benchmark] ${row.name.padEnd(32)} ${vals}`);
}
for (const cfg of coreConfigs) {
    for (const row of table) {
        const runs = row.results[cfg.label].runs.map((x) => x.toFixed(1)).join(", ");
        console.log(`[09-benchmark] [${cfg.label}] ${row.name.padEnd(30)} runs: ${runs}`);
    }
}

assert.ok(typeof sink === "number");
assert.strictEqual(npCalls, 5 + coreConfigs.length * (WARMUP + RUNS * ITERS));
console.log("[09-benchmark] ALL PASSED!");
