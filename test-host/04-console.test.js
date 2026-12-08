"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, spawnStandin, waitForLine, waitForExit } = require("./_jobrun");

async function main() {
    const script = path.join(rootDir, "ts-host", "scripts", "t04-console.js");
    const child = spawnStandin([entryJs, script], {
        timeoutSec: 40,
        env: { BDSX_LOG_CLEANUP: "1" },
    });

    const collector = { stdout: "", stderr: "" };
    child.stdout.on("data", (d) => {
        const s = d.toString("utf8");
        collector.stdout += s;
        process.stdout.write(s);
    });
    child.stderr.on("data", (d) => {
        const s = d.toString("utf8");
        collector.stderr += s;
        process.stderr.write(s);
    });

    await waitForLine(child, (line) => line.includes("[T04_READY]"), 15000);

    // Send two console lines and confirm both reach the stand-in console thread
    child.stdin.write("hello from stdin\n");
    await waitForLine(child, (line) => line.includes("[T04_LINE] count=1 text=hello from stdin"), 10000);

    child.stdin.write("second line 456\n");
    await waitForLine(child, (line) => line.includes("[T04_LINE] count=2 text=second line 456"), 10000);

    // Send stop over stdin and verify clean exit + Phase 1 env cleanup hook
    child.stdin.write("stop\n");
    child.stdin.end();

    const code = await waitForExit(child, 15000);
    assert.strictEqual(code, 0, `Expected exit 0 after 'stop', got ${code}`);
    assert.ok(collector.stdout.includes("[standin-console] hello from stdin"), "Console thread must echo line 1");
    assert.ok(collector.stdout.includes("[standin-console] second line 456"), "Console thread must echo line 2");
    assert.ok(collector.stdout.includes("[standin-console] stop"), "Console thread must echo stop");
    assert.ok(collector.stdout.includes("[t04-console] ALL PASSED!"), "Script must finish cleanly");
    assert.ok(collector.stdout.includes("[bdsx_host] env_cleanup_hook=1"), "Phase 1 env_cleanup_hook MUST run on clean stop");
    console.log("[04-console.test] PASS");
}

main().catch((err) => {
    console.error("[04-console.test] FAIL:", err);
    process.exit(1);
});
