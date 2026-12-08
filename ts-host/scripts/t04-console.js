"use strict";

const assert = require("assert");
const { launchStandin } = require("../launcher");

const standin = launchStandin();

let lastReported = 0;
standin.onTick(() => {
    const cnt = standin.getConsoleLineCount();
    if (cnt > lastReported) {
        lastReported = cnt;
        const last = standin.getLastConsoleLine();
        console.log(`[T04_LINE] count=${cnt} text=${last}`);
    }
});

(async () => {
    await standin.waitForTicks(3);
    console.log("[T04_READY]");
    await standin.waitForClose();
    assert.ok(standin.getConsoleLineCount() >= 3, `Expected >= 3 console lines (2 messages + stop), got ${standin.getConsoleLineCount()}`);
    assert.strictEqual(standin.getLastConsoleLine(), "stop");
    console.log("[t04-console] ALL PASSED!");
})().catch((err) => {
    console.error("[t04-console] FAILED:", err);
    standin.requestStop();
    process.exit(1);
});
