"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, runStandinSync } = require("./_jobrun");

const script = path.join(rootDir, "ts-host", "scripts", "t03-game-loop.js");
const res = runStandinSync([entryJs, script], { timeoutSec: 120 });
process.stdout.write(res.stdout);
if (res.stderr) process.stderr.write(res.stderr);

assert.strictEqual(res.status, 0, `Expected exit 0, got ${res.status}`);
assert.ok(res.stdout.includes("[t03-game-loop] TICK_STATS"), "Expected tick timing statistics");
assert.ok(res.stdout.includes("[t03-game-loop] uv_run maxDepth=1"), "Expected non-reentrant uv_run proof");
assert.ok(res.stdout.includes("[t03-game-loop] ALL PASSED!"), "Expected pass marker");
console.log("[03-game-loop.test] PASS");
