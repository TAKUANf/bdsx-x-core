"use strict";

const { spawnSync } = require("child_process");
const fs = require("fs");
const path = require("path");

const rootDir = path.resolve(__dirname, "..");

function run(cmd, args, label) {
    console.log(`[build] ${label}: ${cmd} ${args.join(" ")}`);
    const res = spawnSync(cmd, args, {
        cwd: rootDir,
        stdio: "inherit",
        windowsHide: true,
    });
    if (res.error) {
        console.error(`[build] Failed to launch ${label}:`, res.error);
        process.exit(1);
    }
    if (res.status !== 0) {
        console.error(`[build] ${label} failed with exit code ${res.status}`);
        process.exit(res.status || 1);
    }
}

function findNodeGyp() {
    const candidates = [
        path.join(path.dirname(process.execPath), "node_modules", "npm", "node_modules", "node-gyp", "bin", "node-gyp.js"),
        path.join(rootDir, "node_modules", "node-gyp", "bin", "node-gyp.js"),
    ];
    for (const c of candidates) {
        if (fs.existsSync(c)) return c;
    }
    throw new Error("Could not locate node-gyp.js next to node.exe or in node_modules");
}

function main() {
    const nodeExe = process.execPath;
    const nodeGypJs = findNodeGyp();
    const tscJs = path.join(rootDir, "node_modules", "typescript", "bin", "tsc");

    // 1. Build native Node-API addon (bdsx_core.node)
    const vcxproj = path.join(rootDir, "build", "bdsx_core.vcxproj");
    const gypAction = fs.existsSync(vcxproj) ? ["build"] : ["configure", "build"];
    run(nodeExe, [nodeGypJs, ...gypAction], "node-gyp native addon");

    // 2. Compile assembler bootstrap (ts/bdsx/asm/compile.ts) and generate asmcode.js + asmcode.d.ts
    run(
        nodeExe,
        [
            tscJs,
            "--target", "es2020",
            "--lib", "es2020",
            "--module", "CommonJS",
            "--moduleResolution", "Node",
            "--importHelpers",
            "--experimentalDecorators",
            "--inlineSourceMap",
            "--skipLibCheck",
            "--strictNullChecks",
            "ts/bdsx/externs/v8core-compat.d.ts",
            "ts/bdsx/asm/compile.ts",
        ],
        "tsc asm/compile.ts bootstrap",
    );

    const asmJsPath = path.join(rootDir, "ts", "bdsx", "asm", "asmcode.js");
    const asmDtsPath = path.join(rootDir, "ts", "bdsx", "asm", "asmcode.d.ts");
    const prevMtime = fs.existsSync(asmJsPath) ? fs.statSync(asmJsPath).mtimeMs : 0;

    run(nodeExe, [path.join("ts", "bdsx", "asm", "compile.js")], "bdsx-asm asmcode.asm");

    if (!fs.existsSync(asmJsPath) || !fs.existsSync(asmDtsPath) || fs.statSync(asmJsPath).mtimeMs <= prevMtime) {
        console.error("[build] bdsx-asm did not produce updated asmcode.js/asmcode.d.ts");
        process.exit(1);
    }

    // 3. Compile full TypeScript project (uses freshly generated asmcode.d.ts)
    run(nodeExe, [tscJs, "-p", "tsconfig.json"], "tsc full TypeScript build");

    console.log("[build] All steps succeeded.");
}

main();
