"use strict";

// Core 2.0.1:
// 1. The native part of a dead pointer object that owns nothing is released as soon as the core
//    sees that its JS object was collected (it polls two earlier pointer objects whenever one is
//    created), not at the next turn of the event loop. One long synchronous loop therefore must not
//    pile up native memory, and live pointer objects must come through unharmed.
// 2. Memory that a pointer object owns still waits for the event loop, but no more than about
//    64 MiB of it: beyond that the oldest blocks are released at once. A block with a native
//    destructor always waits.
// 3. A construction that fails near the stack limit releases its buffer once and runs the native
//    destructor once.
// 4. Direct native functions that hold a class reference are created, dropped and collected.

const assert = require("assert");

const core = require("../ts/bdsx/core");
const { asm } = require("../ts/bdsx/assembler");
require("../ts/bdsx/codealloc");

const { makefunc } = require("../ts/bdsx/makefunc");
const { int32_t } = require("../ts/bdsx/nativetype");

const { VoidPointer, AllocatedPointer, StructurePointer, NativePointer, chakraUtil, cgate } = core;

const MiB = 1024 * 1024;

// Private commit of the process. The working set is no measure here: Windows trims it and pages
// it back in as it likes when the machine is short of memory.
const kernel32 = cgate.GetModuleHandleW("kernel32.dll");
const getCurrentProcess = makefunc.js(cgate.GetProcAddress(kernel32, "GetCurrentProcess"), VoidPointer);
const getProcessMemoryInfo = makefunc.js(cgate.GetProcAddress(kernel32, "K32GetProcessMemoryInfo"), int32_t, null, VoidPointer, VoidPointer, int32_t);
const currentProcess = getCurrentProcess();
const memoryCounters = new AllocatedPointer(80); // PROCESS_MEMORY_COUNTERS_EX
function commitMiB() {
    memoryCounters.setInt32(80, 0);
    if (getProcessMemoryInfo(currentProcess, memoryCounters, 80) === 0) throw Error("K32GetProcessMemoryInfo failed");
    return memoryCounters.getInt64AsFloat(72) / MiB; // PrivateUsage
}

// [pointer objects not known to be collected, collected ones whose buffer waits, bytes of those]
function trackerStats() {
    return core.__testHelpers.pointerTrackerStats();
}

function turn() {
    return new Promise((resolve) => setImmediate(resolve));
}

const counters = new AllocatedPointer(16);
counters.fill(0, 16);
const helpers = asm()
    .compile(
        `
export def counterPtr:qword
export proc native_ctor
    mov rax, counterPtr
    inc dword ptr [rax]
    ret
endp
export proc native_dtor
    mov rax, counterPtr
    inc dword ptr [rax + 4]
    ret
endp
export proc native_nop
    ret
endp
`,
    )
    .allocs();
helpers.counterPtr.setPointer(counters, 0);

class Counted extends StructurePointer {}
Counted[StructurePointer.contentSize] = 32;
Counted[StructurePointer.nativeCtor] = helpers.native_ctor;
Counted[StructurePointer.nativeDtor] = helpers.native_dtor;

// ---------------------------------------------------------------------------------------------
// 1. No pile-up inside one synchronous loop
// ---------------------------------------------------------------------------------------------
function growthInOneLoop(count, body) {
    for (let i = 0; i < 20000; i++) body(i);
    global.gc();
    const before = commitMiB();
    let peak = before;
    for (let i = 0; i < count; i++) {
        body(i);
        if ((i & 0x3ffff) === 0) {
            const now = commitMiB();
            if (now > peak) peak = now;
        }
    }
    const end = commitMiB();
    if (end > peak) peak = end;
    return peak - before;
}

function checkLoops() {
    const mem = new AllocatedPointer(64);
    let sink = null;
    const cases = [
        ["2,000,000 x ptr.add(8)", 2000000, 64, () => (sink = mem.add(8))],
        ["2,000,000 x ptr.as(NativePointer)", 2000000, 64, () => (sink = mem.as(NativePointer))],
        ["2,000,000 x new NativePointer(ptr)", 2000000, 64, () => (sink = new NativePointer(mem))],
        // Owned memory waits for the event loop, up to the cap of 64 MiB.
        ["3,000,000 x new AllocatedPointer(64)", 3000000, 128, () => (sink = new AllocatedPointer(64))],
    ];
    for (const [label, count, limitMiB, body] of cases) {
        const growth = growthInOneLoop(count, body);
        const [tracked, waiting, waitingBytes] = trackerStats();
        console.log(
            `[11-finalizers] ${label}: commit grew by ${growth.toFixed(1)} MiB in one synchronous loop (limit ${limitMiB}); ` +
                `${tracked} pointer objects tracked, ${waiting} buffers (${(waitingBytes / MiB).toFixed(1)} MiB) waiting for the event loop`,
        );
        assert.ok(growth < limitMiB, `${label}: commit grew by ${growth.toFixed(1)} MiB without returning to the event loop`);
        // What is tracked is what lives plus what was created since the last collections: a small
        // part of the loop, however long the loop is.
        assert.ok(tracked < count / 5, `${label}: ${tracked} pointer objects are still tracked after the loop`);
        assert.ok(waitingBytes <= 64 * MiB, `${label}: ${waitingBytes} bytes of owned memory wait for the event loop`);
    }
    assert.ok(sink !== null);
}

// ---------------------------------------------------------------------------------------------
// 1b. Polling releases only what was collected
// ---------------------------------------------------------------------------------------------
async function checkLiveOnesStay() {
    const base = new AllocatedPointer(64);
    const views = [];
    for (let i = 0; i < 50000; i++) views.push(base.add(i));
    const blocks = [];
    for (let i = 0; i < 5000; i++) {
        const block = new AllocatedPointer(16);
        block.setInt32(i, 0);
        blocks.push(block);
    }
    let sink = null;
    for (let round = 0; round < 6; round++) {
        // Every creation looks at two earlier pointer objects, so these loops go over all of the
        // kept ones several times, with collections and turns of the event loop in between.
        for (let i = 0; i < 200000; i++) sink = base.add(8);
        for (let i = 0; i < 20000; i++) sink = new AllocatedPointer(32);
        global.gc();
        if (round & 1) await turn();
    }
    for (let i = 0; i < views.length; i++) {
        if (views[i].subptr(base) !== i) assert.fail(`kept pointer ${i} no longer points to base + ${i}`);
    }
    for (let i = 0; i < blocks.length; i++) {
        if (blocks[i].getInt32(0) !== i) assert.fail(`kept block ${i} lost its content`);
    }
    assert.ok(sink !== null);
    console.log("[11-finalizers] 50,000 kept pointers and 5,000 kept blocks unharmed by 1,320,000 creations with polling");
}

// ---------------------------------------------------------------------------------------------
// 3. Constructions near the stack limit
// ---------------------------------------------------------------------------------------------
const LEVELS = 600;

// Calls `construct` once at each of the LEVELS frames nearest the stack limit.
function nearStackLimit(construct) {
    const results = [];
    function dive(depth) {
        try {
            dive(depth + 1);
        } catch (err) {
            // the deeper call overflowed
        }
        if (results.length < LEVELS) {
            try {
                construct();
                results.push(0);
            } catch (err) {
                results.push(err instanceof RangeError ? 1 : 2);
            }
        }
    }
    dive(0);
    return results;
}

async function checkStackLimit() {
    const ctorBase = counters.getInt32(0);
    const dtorBase = counters.getInt32(4);
    let attempts = 0;
    let failures = 0;
    for (let run = 0; run < 3; run++) {
        const results = nearStackLimit(() => new Counted(true));
        attempts += results.length;
        failures += results.filter((v) => v === 1).length;
        assert.strictEqual(results.filter((v) => v === 2).length, 0, "only RangeError is expected near the stack limit");
    }
    for (let i = 0; i < 8; i++) {
        global.gc();
        await turn();
    }
    // An attempt can fail before the native constructor runs (the call itself overflows) or after it
    // (a step that runs JS fails once the buffer exists). Either way every buffer that was constructed
    // is destructed exactly once.
    const constructed = counters.getInt32(0) - ctorBase;
    const destructed = counters.getInt32(4) - dtorBase;
    console.log(
        `[11-finalizers] StructurePointer(true) near the stack limit: ${attempts} attempts, ${failures} failed ` +
            `(${constructed - (attempts - failures)} of them after nativeCtor), nativeCtor ran ${constructed} times, nativeDtor ran ${destructed} times`,
    );
    assert.ok(failures > 0, "no construction failed near the stack limit, so the test checked nothing");
    assert.ok(constructed >= attempts - failures && constructed <= attempts, "nativeCtor runs at most once per attempt");
    assert.strictEqual(destructed, constructed, "nativeDtor runs exactly once for every buffer nativeCtor built");

    let apAttempts = 0;
    let apFailures = 0;
    for (let run = 0; run < 3; run++) {
        const results = nearStackLimit(() => new AllocatedPointer(64));
        apAttempts += results.length;
        apFailures += results.filter((v) => v === 1).length;
    }
    for (let i = 0; i < 8; i++) {
        global.gc();
        await turn();
    }
    // A buffer freed twice corrupts the heap; the allocations below go through the same heap.
    const keep = [];
    for (let i = 0; i < 20000; i++) keep.push(new AllocatedPointer(64));
    for (const p of keep) p.setInt32(0x5a5a5a5a, 60);
    assert.strictEqual(keep[keep.length - 1].getInt32(60), 0x5a5a5a5a);
    console.log(`[11-finalizers] AllocatedPointer near the stack limit: ${apAttempts} attempts, ${apFailures} failed, heap still usable`);
    assert.ok(apFailures > 0, "no AllocatedPointer construction failed near the stack limit");

    // A construction that failed leaves no half-made object behind: the next ones work.
    const after = new Counted(true);
    assert.strictEqual(after.getInt32(0), 0);
}

// ---------------------------------------------------------------------------------------------
// 4. Direct native functions with a class reference
// ---------------------------------------------------------------------------------------------
async function checkDirectFunctions() {
    if (typeof chakraUtil.createDirectNativeFunction !== "function") {
        console.log("[11-finalizers] createDirectNativeFunction is not available; skipped");
        return;
    }
    class Result extends NativePointer {}
    const POINTER = 12;
    for (let round = 0; round < 4; round++) {
        for (let i = 0; i < 5000; i++) {
            chakraUtil.createDirectNativeFunction(helpers.native_nop, POINTER, [], false, Result, "dropped");
        }
        global.gc();
        await turn();
    }
    global.gc();
    await turn();
    const fn = chakraUtil.createDirectNativeFunction(helpers.native_nop, 0, [], false);
    assert.strictEqual(fn(), undefined);
    console.log("[11-finalizers] 20,000 direct functions with a class reference created, dropped and collected");
}

// ---------------------------------------------------------------------------------------------
// 2. Owned memory is not released by a collection in the same tick
// ---------------------------------------------------------------------------------------------
async function checkOwnedWaits() {
    const before = counters.getInt32(4);
    (() => new Counted(true))();
    for (let i = 0; i < 4; i++) global.gc();
    assert.strictEqual(counters.getInt32(4), before, "a collection in the same tick must not run nativeDtor");
    for (let i = 0; i < 4; i++) {
        await turn();
        global.gc();
    }
    assert.strictEqual(counters.getInt32(4), before + 1, "nativeDtor runs once after the event loop turned");
    console.log("[11-finalizers] owned memory outlives a collection in the same tick and is released from the event loop");
}

async function main() {
    checkLoops();
    await checkLiveOnesStay();
    await checkOwnedWaits();
    await checkStackLimit();
    await checkDirectFunctions();
    console.log("[11-finalizers] PASS");
}

main().catch((err) => {
    console.error(err);
    process.exit(1);
});
