"use strict";

const assert = require("assert");
const path = require("path");
const { entryJs, rootDir, runStandinSync } = require("./_jobrun");

const phase1Suites = [
    "01-pointers.test.js",
    "02-js-to-native.test.js",
    "03-native-to-js.test.js",
    "04-no-js-stack.test.js",
    "05-gc-stress.test.js",
    "06-nesting-errors.test.js",
    "07-wrong-thread.test.js",
    "08-runtime-error.test.js",
];

for (const suite of phase1Suites) {
    console.log(`\n[02-phase1-in-host] Running ${suite} inside standin_server.exe (linked binding)...`);
    const suitePath = path.join(rootDir, "test", suite);
    const res = runStandinSync(["--expose-gc", entryJs, suitePath], { timeoutSec: 60 });
    process.stdout.write(res.stdout);
    if (res.stderr) process.stderr.write(res.stderr);
    assert.strictEqual(res.status, 0, `Phase 1 suite ${suite} failed in host with exit=${res.status}`);
}

console.log("[02-phase1-in-host] ALL 8 PHASE 1 SUITES PASSED INSIDE HOST!");
