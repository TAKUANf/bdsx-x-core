"use strict";

const assert = require("assert");
const dgram = require("dgram");
const path = require("path");
const { entryJs, rootDir, spawnStandin, waitForLine, waitForExit } = require("./_jobrun");

function sendAndWaitEcho(sock, port, payload, timeoutMs) {
    return new Promise((resolve) => {
        let done = false;
        const onMsg = (msg) => {
            if (!done) {
                done = true;
                clearTimeout(timer);
                sock.off("message", onMsg);
                resolve(msg);
            }
        };
        const timer = setTimeout(() => {
            if (!done) {
                done = true;
                sock.off("message", onMsg);
                resolve(null);
            }
        }, timeoutMs);
        sock.on("message", onMsg);
        sock.send(payload, port, "127.0.0.1");
    });
}

async function main() {
    const script = path.join(rootDir, "ts-host", "scripts", "t07-ipfilter-pdb.js");
    const child = spawnStandin([entryJs, script], { timeoutSec: 45 });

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

    const ready = await waitForLine(child, (line) => {
        const m = line.match(/\[T07_READY\] port=(\d+)/);
        return m ? Number(m[1]) : null;
    }, 15000);
    const port = ready.match;

    const sock = dgram.createSocket("udp4");
    await new Promise((resolve) => sock.bind(0, "127.0.0.1", resolve));

    try {
        // Phase 1: Unblocked UDP echo succeeds
        const echo1 = await sendAndWaitEcho(sock, port, Buffer.from("hello-udp"), 2000);
        assert.ok(echo1 && echo1.toString("utf8") === "hello-udp", `Expected echo 'hello-udp', got ${echo1}`);
        console.log("[07-ipfilter-pdb.test] Phase 1 (unblocked echo) ok");

        child.stdin.write("check_unblocked\n");
        await waitForLine(child, (line) => line.includes("[T07_BLOCKED_ON]"), 10000);

        // Phase 2: Blocked UDP packets are dropped
        const echo2 = await sendAndWaitEcho(sock, port, Buffer.from("should-drop"), 400);
        assert.strictEqual(echo2, null, `Blocked packet should NOT be echoed back, got ${echo2}`);
        console.log("[07-ipfilter-pdb.test] Phase 2 (blocked drop) ok");

        child.stdin.write("check_blocked\n");
        await waitForLine(child, (line) => line.includes("[T07_UNBLOCKED]"), 10000);

        // Phase 3: Unblocked again -> echo succeeds
        const echo3 = await sendAndWaitEcho(sock, port, Buffer.from("after-unblock"), 2000);
        assert.ok(echo3 && echo3.toString("utf8") === "after-unblock", `Expected echo 'after-unblock', got ${echo3}`);
        console.log("[07-ipfilter-pdb.test] Phase 3 (unblocked echo) ok");

        // Phase 4: Traffic limit exceeded -> callback fires and IP gets auto-blocked
        child.stdin.write("arm_limit\n");
        await waitForLine(child, (line) => line.includes("[T07_LIMIT_ARMED]"), 10000);

        const exceededPromise = waitForLine(child, (line) => line.includes("[T07_EXCEEDED] 127.0.0.1"), 5000);
        const bigPayload = Buffer.alloc(100, 0x41);
        const echo4 = await sendAndWaitEcho(sock, port, bigPayload, 400);
        assert.strictEqual(echo4, null, "Over-limit packet should be dropped immediately");
        await exceededPromise;
        console.log("[07-ipfilter-pdb.test] Phase 4 (traffic limit callback + block) ok");

        child.stdin.write("verify_limit\n");
        await waitForLine(child, (line) => line.includes("[t07-ipfilter-pdb] ALL PASSED!"), 10000);

        child.stdin.write("stop\n");
        child.stdin.end();
        const code = await waitForExit(child, 15000);
        assert.strictEqual(code, 0, `Expected exit 0, got ${code}`);
    } finally {
        sock.close();
    }

    console.log("[07-ipfilter-pdb.test] PASS");
}

main().catch((err) => {
    console.error("[07-ipfilter-pdb.test] FAIL:", err);
    process.exit(1);
});
