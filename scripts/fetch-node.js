"use strict";

// Downloads the prebuilt Node.js v22.12.0 shared library into third_party/node-v22.12.0:
// the headers and import library the host build needs, and libnode.dll, which is released
// with the core as it is. The packages come from the releases of https://github.com/LiteLDev/node
// and are checked against the SHA-256 values below.
//
//   node scripts/fetch-node.js

const { spawnSync } = require("child_process");
const crypto = require("crypto");
const fs = require("fs");
const https = require("https");
const path = require("path");

const rootDir = path.resolve(__dirname, "..");
const targetDir = path.join(rootDir, "third_party", "node-v22.12.0");
const downloadDir = path.join(targetDir, "_downloads");
const baseUrl = "https://github.com/LiteLDev/node/releases/download/v22.12.0/";
const packages = [
    {
        name: "node-win-x86_64.zip",
        sha256: "23aabeb38b45d5fb6bf702e770261086a8a5ed90c5848fb280a82436cb46aef2",
        members: ["include", "lib"],
    },
    {
        name: "node-prebuilt.zip",
        sha256: "54152f9c9941143befe8aad390d02ee1c485e345c5bac0c9de20b6fccb261a59",
        members: ["libnode.dll"],
    },
];
const libnodeSha256 = "9bc2b94930d0c34069a5d05ceabed6e8492b51f69266a0e0ee0ddf6ec92e79a6";

function sha256File(filePath) {
    const hash = crypto.createHash("sha256");
    const fd = fs.openSync(filePath, "r");
    try {
        const buffer = Buffer.alloc(1 << 20);
        for (;;) {
            const n = fs.readSync(fd, buffer, 0, buffer.length, null);
            if (n === 0) break;
            hash.update(buffer.subarray(0, n));
        }
    } finally {
        fs.closeSync(fd);
    }
    return hash.digest("hex");
}

function isComplete() {
    const libnode = path.join(targetDir, "libnode.dll");
    return (
        fs.existsSync(path.join(targetDir, "include", "node.h")) &&
        fs.existsSync(path.join(targetDir, "lib", "libnode.lib")) &&
        fs.existsSync(libnode) &&
        sha256File(libnode) === libnodeSha256
    );
}

function download(url, dest, redirects = 0) {
    return new Promise((resolve, reject) => {
        https
            .get(url, (response) => {
                const status = response.statusCode;
                if (status >= 300 && status < 400 && response.headers.location) {
                    response.resume();
                    if (redirects >= 5) return reject(new Error(`Too many redirects for ${url}`));
                    return resolve(download(new URL(response.headers.location, url).href, dest, redirects + 1));
                }
                if (status !== 200) {
                    response.resume();
                    return reject(new Error(`${status} ${response.statusMessage} for ${url}`));
                }
                const file = fs.createWriteStream(dest);
                response.pipe(file);
                file.on("error", reject);
                file.on("close", resolve);
                response.on("error", reject);
            })
            .on("error", reject);
    });
}

async function main() {
    if (isComplete()) {
        console.log(`[fetch:node] ${path.relative(rootDir, targetDir)} is complete`);
        return;
    }
    fs.mkdirSync(downloadDir, { recursive: true });
    // The tar of Windows reads zip archives; the one of Git Bash does not.
    const tar = path.join(process.env.SystemRoot || "C:\\Windows", "System32", "tar.exe");
    for (const pkg of packages) {
        const archive = path.join(downloadDir, pkg.name);
        if (!fs.existsSync(archive) || sha256File(archive) !== pkg.sha256) {
            console.log(`[fetch:node] downloading ${baseUrl}${pkg.name}`);
            await download(baseUrl + pkg.name, archive);
        }
        const actual = sha256File(archive);
        if (actual !== pkg.sha256) {
            throw new Error(`${pkg.name} is not the expected file\nSHA-256 expected: ${pkg.sha256}\nSHA-256 received: ${actual}`);
        }
        const res = spawnSync(tar, ["-xf", archive, "-C", targetDir, ...pkg.members], { stdio: "inherit", windowsHide: true });
        if (res.error) throw res.error;
        if (res.status !== 0) throw new Error(`tar failed on ${pkg.name} with exit code ${res.status}`);
    }
    if (!isComplete()) throw new Error(`${targetDir} is incomplete after unpacking`);
    console.log(`[fetch:node] ${path.relative(rootDir, targetDir)} is ready`);
}

main().catch((err) => {
    console.error("[fetch:node] FAILED:", err.message);
    process.exit(1);
});
