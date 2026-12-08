import * as path from "path";

const targetScript = process.argv[2] || process.env.BDSX_HOST_SCRIPT;
if (!targetScript) {
    console.error("[ts-host/entry] Usage: standin_server.exe ts-host/entry.js <script.js>");
    process.exit(2);
}

require(path.resolve(targetScript));
