"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, runStandinSync } = require("./_jobrun");

const script = path.join(rootDir, "ts-host", "scripts", "t11-callback-throw.js");
const res = runStandinSync([entryJs, script], { timeoutSec: 30 });
process.stdout.write(res.stdout);
if (res.stderr) process.stderr.write(res.stderr);

const m = res.stdout.match(/\[T11_HANDLER\] (\{[^\r\n]+\})/);
assert.ok(m, "Expected runtimeError handler to log [T11_HANDLER]");
const info = JSON.parse(m[1]);
assert.strictEqual(info.isRuntimeError, true, "Handler must receive a RuntimeError instance");
assert.strictEqual(info.code, 0xe0030001, `Expected RuntimeError code 0xE0030001, got ${info.codeHex}`);
assert.ok(info.frames >= 2, `Expected >= 2 nativeStack frames, got ${info.frames}`);
assert.strictEqual(info.jsGetErrRc, 0, `Expected JsGetAndClearException to return 0 (JsNoError), got ${info.jsGetErrRc}`);
assert.strictEqual(info.recoveredSameObject, true, "JsGetAndClearException must return the exact thrown JS Error object");
assert.strictEqual(info.recoveredMessage, "callback-default-onerror-boom");

const jobrunMatch = res.stdout.match(/\[jobrun\] exit=(-?\d+)/);
assert.ok(jobrunMatch, "Expected [jobrun] exit=... line");
const childCode = Number(jobrunMatch[1]);
assert.ok(
    childCode === 4294967295 || childCode === -1,
    `Expected process exit 0xFFFFFFFF (4294967295 / -1), got ${childCode}`,
);

console.log(`[11-callback-throw.test] PASS (code=${info.codeHex}, recovered='${info.recoveredMessage}', exit=${childCode})`);
