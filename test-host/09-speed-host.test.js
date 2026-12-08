"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, runStandinSync } = require("./_jobrun");

const script = path.join(rootDir, "ts-host", "scripts", "t09-speed.js");
const res = runStandinSync(["--expose-gc", entryJs, script], { timeoutSec: 150 });
process.stdout.write(res.stdout);
if (res.stderr) process.stderr.write(res.stderr);

assert.strictEqual(res.status, 0, `Expected exit 0, got ${res.status}`);
assert.ok(res.stdout.includes("StaticPointer.getInt32"), "Missing getInt32 result");
assert.ok(res.stdout.includes("cgate.nodeLoop(0) idle tick"), "Missing idle nodeLoop result");
assert.ok(res.stdout.includes("[t09-speed] ALL PASSED!"), "Expected pass marker");
console.log("[09-speed-host.test] PASS");
