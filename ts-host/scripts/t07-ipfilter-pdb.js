"use strict";

const assert = require("assert");
const core = require("../../ts/bdsx/core");
const { ipfilter, pdb } = core;
const { launchStandin } = require("../launcher");

// 1. Test pdb namespace: getOptions, setOptions, undecorate
console.log("[t07-ipfilter-pdb] Testing pdb.getOptions / setOptions / undecorate...");
const origOpts = pdb.getOptions();
assert.strictEqual(typeof origOpts, "number");
const SYMOPT_UNDNAME = 0x00000002;
const SYMOPT_DEBUG = 0x80000000;
const testOpts = (origOpts | SYMOPT_UNDNAME) & ~SYMOPT_DEBUG;
const newFromSet = pdb.setOptions(testOpts);
assert.strictEqual(newFromSet, testOpts, "SymSetOptions returns the newly applied options mask");
assert.strictEqual(pdb.getOptions(), testOpts, "getOptions must reflect setOptions");
const restored = pdb.setOptions(origOpts);
assert.strictEqual(restored, origOpts, "setOptions must return restored options mask");
assert.strictEqual(pdb.getOptions(), origOpts, "getOptions must reflect restored options");

const samples = [
    {
        sym: "?send@CommandOutputSender@@UEAAXAEBVCommandOrigin@@AEBVCommandOutput@@@Z",
        flags: 0,
        expectSubstr: "CommandOutputSender::send",
    },
    {
        sym: "??0DedicatedServer@@QEAA@XZ",
        flags: 0x1000, // UNDNAME_NAME_ONLY
        expectSubstr: "DedicatedServer::DedicatedServer",
    },
    {
        sym: "?runDedicatedServerLoop@DedicatedServer@@AEAAXXZ",
        flags: 0x1000,
        expectSubstr: "DedicatedServer::runDedicatedServerLoop",
    },
];
for (const s of samples) {
    const out = pdb.undecorate(s.sym, s.flags);
    assert.strictEqual(typeof out, "string");
    assert.ok(out.includes(s.expectSubstr), `Expected '${out}' to include '${s.expectSubstr}'`);
    console.log(`[t07-ipfilter-pdb] undecorate -> ${out}`);
}

// 2. Launch stand-in and initialize ipfilter IAT hooks on WS2_32.dll
const standin = launchStandin();
const exceededIps = [];
ipfilter.init((ip) => {
    exceededIps.push(ip);
    console.log(`[T07_EXCEEDED] ${ip}`);
});
ipfilter.clear();
ipfilter.logTraffic(null);

const port = standin.udpOpen(0);
assert.ok(port > 0 && port <= 65535, `Expected valid ephemeral UDP port, got ${port}`);

let lastCmdCount = 0;
let allPassed = false;

standin.onTick(() => {
    const cnt = standin.getConsoleLineCount();
    if (cnt === lastCmdCount) return;
    lastCmdCount = cnt;
    const cmd = standin.getLastConsoleLine().trim();

    if (cmd === "check_unblocked") {
        assert.ok(standin.udpGetRecvCount() >= 1, `Expected recvCount >= 1, got ${standin.udpGetRecvCount()}`);
        assert.strictEqual(ipfilter.getLastSender(), "127.0.0.1", `Expected lastSender=127.0.0.1, got ${ipfilter.getLastSender()}`);

        // Block 127.0.0.1 for 60 seconds
        ipfilter.add("127.0.0.1", 60);
        assert.strictEqual(ipfilter.has("127.0.0.1"), true, "ipfilter.has must be true after add");
        const expTime = ipfilter.getTime("127.0.0.1");
        const nowSec = Math.floor(Date.now() / 1000);
        assert.ok(expTime >= nowSec + 50 && expTime <= nowSec + 70, `Unexpected getTime: ${expTime} vs now=${nowSec}`);
        const entries = ipfilter.entries();
        assert.ok(
            entries.some(([ip, t]) => ip === "127.0.0.1" && t === expTime),
            `ipfilter.entries missing 127.0.0.1: ${JSON.stringify(entries)}`,
        );
        console.log("[T07_BLOCKED_ON]");
    } else if (cmd === "check_blocked") {
        assert.ok(standin.udpGetBlockedCount() >= 1, `Expected blockedCount >= 1, got ${standin.udpGetBlockedCount()}`);

        // Unblock and also test addAt + clear
        assert.strictEqual(ipfilter.remove("127.0.0.1"), true, "ipfilter.remove must return true");
        assert.strictEqual(ipfilter.has("127.0.0.1"), false, "ipfilter.has must be false after remove");
        assert.strictEqual(ipfilter.remove("127.0.0.1"), false, "second ipfilter.remove must return false");

        const futureTs = Math.floor(Date.now() / 1000) + 120;
        ipfilter.addAt("127.0.0.1", futureTs);
        assert.strictEqual(ipfilter.has("127.0.0.1"), true);
        assert.strictEqual(ipfilter.getTime("127.0.0.1"), futureTs);
        ipfilter.clear();
        assert.strictEqual(ipfilter.has("127.0.0.1"), false);
        assert.strictEqual(ipfilter.getTime("127.0.0.1"), -1);
        console.log("[T07_UNBLOCKED]");
    } else if (cmd === "arm_limit") {
        ipfilter.clear();
        ipfilter.setTrafficLimit(50);
        ipfilter.setTrafficLimitPeriod(60);
        console.log("[T07_LIMIT_ARMED]");
    } else if (cmd === "verify_limit") {
        assert.ok(exceededIps.includes("127.0.0.1"), `Expected traffic limit callback for 127.0.0.1, got ${JSON.stringify(exceededIps)}`);
        assert.strictEqual(ipfilter.has("127.0.0.1"), true, "127.0.0.1 must be auto-blocked after exceeding traffic limit");
        const expTime = ipfilter.getTime("127.0.0.1");
        assert.ok(expTime > Math.floor(Date.now() / 1000), `Expected future expiry time, got ${expTime}`);
        ipfilter.clear();
        allPassed = true;
        console.log("[t07-ipfilter-pdb] ALL PASSED!");
    }
});

(async () => {
    await standin.waitForTicks(3);
    console.log(`[T07_READY] port=${port}`);
    await standin.waitForClose();
    assert.ok(allPassed, "Test must complete all phases before stopping");
})().catch((err) => {
    console.error("[t07-ipfilter-pdb] FAILED:", err);
    standin.requestStop();
    process.exit(1);
});
