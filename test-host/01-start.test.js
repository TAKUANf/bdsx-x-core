"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, runStandinSync } = require("./_jobrun");

const script = path.join(rootDir, "ts-host", "scripts", "t01-start.js");
const res = runStandinSync([entryJs, script], { timeoutSec: 30 });
process.stdout.write(res.stdout);
if (res.stderr) process.stderr.write(res.stderr);

assert.strictEqual(res.status, 0, `Expected exit 0, got ${res.status}`);
assert.ok(res.stdout.includes("[t01-start] ALL PASSED!"), "Expected pass marker");
console.log("[01-start.test] PASS");
