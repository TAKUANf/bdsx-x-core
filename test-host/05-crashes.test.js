"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, runStandinSync } = require("./_jobrun");

const script = path.join(rootDir, "ts-host", "scripts", "t05-crashes.js");
const res = runStandinSync([entryJs, script], { timeoutSec: 30 });
process.stdout.write(res.stdout);
if (res.stderr) process.stderr.write(res.stderr);

// 1. Recoverable JS -> native crash succeeded and game loop kept ticking
assert.ok(res.stdout.includes("[T05_RECOVERED] code=0xc0000005"), "Recoverable crash must be caught and server must continue");

// 2. Fatal native crash outside JS -> native fired runtimeError.setHandler
const m = res.stdout.match(/\[T05_FATAL\] (\{[^\r\n]+\})/);
assert.ok(m, "Fatal crash handler must run and log [T05_FATAL]");
const fatal = JSON.parse(m[1]);
assert.strictEqual(fatal.isRuntimeError, true, "Fatal handler arg must be RuntimeError");
assert.strictEqual(fatal.code, 0xc0000005, `Expected fatal code 0xC0000005, got ${fatal.code}`);
assert.ok(fatal.frames >= 2, `Expected >= 2 native frames in fatal stack, got ${fatal.frames}`);
assert.strictEqual(fatal.topMod, "standin_server.exe", `Expected top fatal module standin_server.exe, got ${fatal.topMod}`);

// 3. Process terminated with the old core's fatal exit code (-1 / 0xFFFFFFFF = 4294967295)
const jobrunMatch = res.stdout.match(/\[jobrun\] exit=(-?\d+)/);
assert.ok(jobrunMatch, "Expected [jobrun] exit=... line");
const childCode = Number(jobrunMatch[1]);
assert.ok(
    childCode === 4294967295 || childCode === -1,
    `Expected fatal crash exit code -1 / 4294967295 (0xFFFFFFFF), got ${childCode} (wrapper status=${res.status})`,
);

console.log(`[05-crashes.test] PASS (fatal child exit=${childCode}, topFn=${fatal.topFn || "<no-pdb>"})`);
