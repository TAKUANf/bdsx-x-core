"use strict";

const { spawnSync } = require("child_process");
const fs = require("fs");
const path = require("path");

const rootDir = path.resolve(__dirname, "..");
const testDir = path.join(rootDir, "test");

function main() {
    const filter = process.argv[2] || null;
    if (!fs.existsSync(testDir)) {
        console.error("[test] No test/ directory found.");
        process.exit(1);
    }

    const files = fs
        .readdirSync(testDir)
        .filter((f) => f.endsWith(".test.js") && (!filter || f.includes(filter)))
        .sort((a, b) => {
            const aBench = a.includes("benchmark") ? 1 : 0;
            const bBench = b.includes("benchmark") ? 1 : 0;
            return aBench !== bBench ? aBench - bBench : a.localeCompare(b);
        });

    if (files.length === 0) {
        console.error(`[test] No matching *.test.js files found${filter ? ` for filter "${filter}"` : ""}.`);
        process.exit(1);
    }

    const results = [];
    let failed = 0;

    for (const file of files) {
        const fullPath = path.join(testDir, file);
        console.log(`\n============================================================`);
        console.log(`[test] Running ${file}`);
        console.log(`============================================================`);

        const t0 = Date.now();
        const res = spawnSync(
            process.execPath,
            ["--expose-gc", "--max-old-space-size=512", fullPath],
            {
                cwd: rootDir,
                stdio: "inherit",
                timeout: file.includes("benchmark") ? 120000 : 60000,
                windowsHide: true,
            },
        );
        const elapsedMs = Date.now() - t0;

        let statusText;
        let ok = false;
        if (res.error) {
            if (res.error.code === "ETIMEDOUT") {
                statusText = `TIMEOUT (${elapsedMs} ms)`;
            } else {
                statusText = `ERROR (${res.error.message})`;
            }
        } else if (res.signal) {
            statusText = `SIGNAL ${res.signal} (${elapsedMs} ms)`;
        } else if (res.status !== 0) {
            statusText = `FAIL exit=${res.status} (${elapsedMs} ms)`;
        } else {
            statusText = `PASS (${elapsedMs} ms)`;
            ok = true;
        }

        if (!ok) failed++;
        results.push({ file, ok, statusText });
        console.log(`[test] ${file}: ${statusText}`);
    }

    console.log(`\n==================== TEST SUMMARY ====================`);
    for (const r of results) {
        console.log(`  ${r.ok ? "PASS" : "FAIL"}  ${r.file.padEnd(32)} ${r.statusText}`);
    }
    console.log(`======================================================`);
    console.log(`Total: ${results.length}, Passed: ${results.length - failed}, Failed: ${failed}`);

    process.exit(failed === 0 ? 0 : 1);
}

main();
