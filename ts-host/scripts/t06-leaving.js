"use strict";

const { bedrock_server_exe } = require("../../ts/bdsx/core");
const { launchStandin } = require("../launcher");

const mode = process.env.LEAVE_MODE || "stop";
const site = process.env.LEAVE_SITE || "tick";
const code = Number(process.env.LEAVE_CODE || 0);

const standin = launchStandin();
let triggered = false;

function doLeave() {
    if (triggered) return;
    triggered = true;
    require("fs").writeSync(1, `[T06_TRIGGER] mode=${mode} site=${site} code=${code}\n`);
    if (mode === "stop") {
        standin.requestStop();
    } else if (mode === "exit") {
        process.exit(code);
    } else if (mode === "forceKill") {
        bedrock_server_exe.forceKill(code);
    } else {
        throw new Error(`Unknown LEAVE_MODE: ${mode}`);
    }
}

if (site === "tick") {
    standin.onTick((tick) => {
        if (tick >= 4) {
            doLeave();
        }
    });
} else if (site === "timer") {
    standin.waitForTicks(3).then(() => {
        setTimeout(() => {
            doLeave();
        }, 25);
    });
} else {
    throw new Error(`Unknown LEAVE_SITE: ${site}`);
}
