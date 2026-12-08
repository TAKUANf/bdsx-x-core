"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, runStandinSync } = require("./_jobrun");

const script = path.join(rootDir, "ts-host", "scripts", "t06-leaving.js");

const cases = [
    { mode: "stop", site: "tick", code: 0, expectCleanup: true },
    { mode: "stop", site: "timer", code: 0, expectCleanup: true },
    { mode: "exit", site: "tick", code: 42, expectCleanup: false },
    { mode: "exit", site: "timer", code: 43, expectCleanup: false },
    { mode: "forceKill", site: "tick", code: 17, expectCleanup: false },
    { mode: "forceKill", site: "timer", code: 19, expectCleanup: false },
];

for (const c of cases) {
    console.log(`[06-leaving.test] Case: mode=${c.mode} site=${c.site} code=${c.code}`);
    const res = runStandinSync([entryJs, script], {
        timeoutSec: 30,
        env: {
            BDSX_LOG_CLEANUP: "1",
            LEAVE_MODE: c.mode,
            LEAVE_SITE: c.site,
            LEAVE_CODE: String(c.code),
        },
    });
    process.stdout.write(res.stdout);
    if (res.stderr) process.stderr.write(res.stderr);

    assert.ok(
        res.stdout.includes(`[T06_TRIGGER] mode=${c.mode} site=${c.site} code=${c.code}`),
        `Expected trigger line for ${c.mode}/${c.site}`,
    );
    assert.strictEqual(res.status, c.code, `Expected exit ${c.code} for ${c.mode}/${c.site}, got ${res.status}`);
    if (c.expectCleanup) {
        assert.ok(
            res.stdout.includes("[bdsx_host] env_cleanup_hook=1"),
            `Expected env_cleanup_hook=1 for clean stop (${c.site})`,
        );
    }
}

console.log("[06-leaving.test] ALL 6 CASES PASSED!");
