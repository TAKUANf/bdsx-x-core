"use strict";

const { launchStandin } = require("../launcher");

const standin = launchStandin();

let readyPrinted = false;
standin.onTick((tick) => {
    if (!readyPrinted && tick >= 4) {
        readyPrinted = true;
        console.log(`[T10_TICKING] tick=${tick}`);
    } else if (tick % 10 === 0) {
        console.log(`[T10_HEARTBEAT] tick=${tick}`);
    }
});

standin.waitForClose().then(() => {
    console.log(`[t10-inspector] ALL PASSED! finalTicks=${standin.getTickCount()}`);
});
