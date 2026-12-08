"use strict";

const { spawnSync } = require("child_process");
const fs = require("fs");
const path = require("path");

const rootDir = path.resolve(__dirname, "..");
const testDir = path.join(rootDir, "test-host");

function main() {
    const args = process.argv.slice(2);
    const skipSoak = args.includes("--skip-soak");
    const filter = args.find((a) => !a.startsWith("--")) || null;

    if (!fs.existsSync(testDir)) {
        console.error("[test:host] No test-host/ directory found.");
        process.exit(1);
    }

    const files = fs
        .readdirSync(testDir)
        .filter((f) => {
            if (!f.endsWith(".test.js")) return false;
            if (skipSoak && f.includes("08-soak")) return false;
            if (filter && !f.includes(filter)) return false;
            return true;
        })
        .sort();

    if (files.length === 0) {
        console.error(`[test:host] No matching *.test.js files found.`);
        process.exit(1);
    }

    const results = [];
    let failed = 0;

    for (const file of files) {
        const fullPath = path.join(testDir, file);
        const isSoak = file.includes("08-soak");
        const outerTimeoutMs = isSoak ? 780_000 : 180_000;

        console.log(`\n============================================================`);
        console.log(`[test:host] Running ${file}`);
        console.log(`============================================================`);

        const t0 = Date.now();
        const res = spawnSync(process.execPath, [fullPath], {
            cwd: rootDir,
            stdio: "inherit",
            timeout: outerTimeoutMs,
            windowsHide: true,
        });
        const elapsedMs = Date.now() - t0;

        let statusText;
        let ok = false;
        if (res.error) {
            statusText = res.error.code === "ETIMEDOUT" ? `TIMEOUT (${elapsedMs} ms)` : `ERROR (${res.error.message})`;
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
        console.log(`[test:host] ${file}: ${statusText}`);
    }

    console.log(`\n==================== HOST TEST SUMMARY ====================`);
    for (const r of results) {
        console.log(`  ${r.ok ? "PASS" : "FAIL"}  ${r.file.padEnd(34)} ${r.statusText}`);
    }
    console.log(`===========================================================`);
    console.log(`Total: ${results.length}, Passed: ${results.length - failed}, Failed: ${failed}`);

    process.exit(failed === 0 ? 0 : 1);
}

main();
