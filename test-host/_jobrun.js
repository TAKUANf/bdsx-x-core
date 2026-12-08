"use strict";

const { spawn, spawnSync } = require("child_process");
const path = require("path");

const rootDir = path.resolve(__dirname, "..");
const jobrunPy = path.join(rootDir, "tools", "jobrun.py");
const standinExe = path.join(rootDir, "build-host", "run", "standin_server.exe");
const entryJs = path.join(rootDir, "ts-host", "entry.js");

function runStandinSync(args, opts = {}) {
    const limitGiB = opts.limitGiB ?? 2;
    const timeoutSec = opts.timeoutSec ?? 60;
    const env = { ...process.env, ...(opts.env || {}) };
    const pyArgs = [jobrunPy, String(limitGiB), String(timeoutSec), "--", standinExe, ...args];
    const res = spawnSync("python", pyArgs, {
        cwd: rootDir,
        env,
        input: opts.input,
        encoding: "utf8",
        timeout: (timeoutSec + 15) * 1000,
        windowsHide: true,
    });
    if (res.error) throw res.error;
    return {
        status: res.status,
        stdout: res.stdout || "",
        stderr: res.stderr || "",
    };
}

function spawnStandin(args, opts = {}) {
    const limitGiB = opts.limitGiB ?? 2;
    const timeoutSec = opts.timeoutSec ?? 60;
    const env = { ...process.env, ...(opts.env || {}) };
    const pyArgs = [jobrunPy, String(limitGiB), String(timeoutSec), "--", standinExe, ...args];
    return spawn("python", pyArgs, {
        cwd: rootDir,
        env,
        stdio: ["pipe", "pipe", "pipe"],
        windowsHide: true,
    });
}

function waitForLine(child, predicate, timeoutMs = 15000, logCollector = null) {
    return new Promise((resolve, reject) => {
        let buf = "";
        let settled = false;
        const timer = setTimeout(() => {
            if (!settled) {
                settled = true;
                reject(new Error(`Timed out after ${timeoutMs}ms waiting for expected output line`));
            }
        }, timeoutMs);

        function onData(chunk) {
            const text = chunk.toString("utf8");
            if (logCollector) logCollector.stdout += text;
            buf += text;
            let nl;
            while ((nl = buf.indexOf("\n")) !== -1) {
                const line = buf.slice(0, nl).replace(/\r$/, "");
                buf = buf.slice(nl + 1);
                const match = predicate(line);
                if (match && !settled) {
                    settled = true;
                    clearTimeout(timer);
                    child.stdout.off("data", onData);
                    resolve({ line, match });
                    return;
                }
            }
        }
        child.stdout.on("data", onData);
        child.once("exit", (code) => {
            if (!settled) {
                settled = true;
                clearTimeout(timer);
                reject(new Error(`Process exited early with code ${code} while waiting for line`));
            }
        });
    });
}

function waitForExit(child, timeoutMs = 20000) {
    return new Promise((resolve, reject) => {
        if (child.exitCode !== null) {
            resolve(child.exitCode);
            return;
        }
        const timer = setTimeout(() => reject(new Error(`Timed out waiting for exit`)), timeoutMs);
        child.once("exit", (code) => {
            clearTimeout(timer);
            resolve(code);
        });
    });
}

module.exports = {
    rootDir,
    jobrunPy,
    standinExe,
    entryJs,
    runStandinSync,
    spawnStandin,
    waitForLine,
    waitForExit,
};
