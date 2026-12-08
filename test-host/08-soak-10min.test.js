"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, spawnStandin, waitForExit } = require("./_jobrun");

async function main() {
    const durationSec = Number(process.env.T08_DURATION_SEC || 600);
    const script = path.join(rootDir, "ts-host", "scripts", "t08-soak.js");
    const child = spawnStandin(["--expose-gc", entryJs, script], {
        limitGiB: 2,
        timeoutSec: durationSec + 90,
        env: {
            BDSX_LOG_CLEANUP: "1",
            T08_DURATION_SEC: String(durationSec),
        },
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

    const code = await waitForExit(child, (durationSec + 120) * 1000);
    assert.strictEqual(code, 0, `Expected exit 0, got ${code}`);
    assert.ok(collector.stdout.includes("[T08_SUMMARY]"), "Missing soak summary");
    assert.ok(collector.stdout.includes("[t08-soak] ALL PASSED!"), "Missing pass marker");
    assert.ok(collector.stdout.includes("[bdsx_host] env_cleanup_hook=1"), "Expected Phase 1 env_cleanup_hook on clean stop");
    console.log("[08-soak-10min.test] PASS");
}

main().catch((err) => {
    console.error("[08-soak-10min.test] FAIL:", err);
    process.exit(1);
});
