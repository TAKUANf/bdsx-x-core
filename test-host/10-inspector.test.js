"use strict";

const assert = require("assert");
const http = require("http");
const path = require("path");
const { entryJs, rootDir, spawnStandin, waitForLine, waitForExit } = require("./_jobrun");

function fetchJson(url) {
    return new Promise((resolve, reject) => {
        const req = http.get(url, (res) => {
            let body = "";
            res.setEncoding("utf8");
            res.on("data", (chunk) => { body += chunk; });
            res.on("end", () => {
                resolve({ statusCode: res.statusCode, body });
            });
        });
        req.on("error", reject);
        req.setTimeout(5000, () => req.destroy(new Error("HTTP timeout")));
    });
}

async function main() {
    const port = 19229;
    const script = path.join(rootDir, "ts-host", "scripts", "t10-inspector.js");
    const child = spawnStandin([`--inspect=127.0.0.1:${port}`, entryJs, script], { timeoutSec: 40 });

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

    await waitForLine(child, (line) => line.includes("[T10_TICKING]"), 15000);

    // Query V8 inspector HTTP endpoint while the game loop is running!
    const resp = await fetchJson(`http://127.0.0.1:${port}/json/list`);
    assert.strictEqual(resp.statusCode, 200, `Expected HTTP 200 from /json/list, got ${resp.statusCode}`);
    const list = JSON.parse(resp.body);
    assert.ok(Array.isArray(list) && list.length >= 1, `Expected non-empty target list, got ${resp.body}`);
    const target = list[0];
    assert.strictEqual(target.type, "node", `Expected target.type='node', got ${target.type}`);
    assert.ok(
        typeof target.webSocketDebuggerUrl === "string" &&
            target.webSocketDebuggerUrl.startsWith(`ws://127.0.0.1:${port}/`),
        `Unexpected webSocketDebuggerUrl: ${target.webSocketDebuggerUrl}`,
    );
    console.log(`[10-inspector.test] /json/list ok: ws=${target.webSocketDebuggerUrl}`);

    // Confirm the game loop keeps ticking after inspector query
    await waitForLine(child, (line) => line.includes("[T10_HEARTBEAT]"), 10000);

    child.stdin.write("stop\n");
    child.stdin.end();
    const code = await waitForExit(child, 15000);
    assert.strictEqual(code, 0, `Expected exit 0, got ${code}`);
    assert.ok(collector.stdout.includes("[t10-inspector] ALL PASSED!"), "Expected pass marker");
    console.log("[10-inspector.test] PASS");
}

main().catch((err) => {
    console.error("[10-inspector.test] FAIL:", err);
    process.exit(1);
});
