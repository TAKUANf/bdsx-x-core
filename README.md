# bdsx-x-core

The native core of [bdsx-x](https://github.com/TAKUANf/bdsx-x): [BDSX](https://github.com/bdsx/bdsx) for Bedrock Dedicated Server (Windows x64) running its scripts on node.js 22 with V8.

It is a rewrite of [bdsx-core](https://github.com/bdsx/bdsx-core) by karikera, which runs on ChakraCore. The JavaScript side of BDSX talks to this core through the same `bdsx/core` interface; underneath, everything goes through Node-API. This is not part of the BDSX project.

## What it builds

| File                 | What it is                                                                                                                                                                              |
| -------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `VCRUNTIME140_1.dll` | A small DLL without a C runtime that the server loads in place of the Visual C++ runtime of that name. It redirects `main` to `bdsx_core.dll` and forwards the runtime's own functions. |
| `bdsx_core.dll`      | The core: pointer objects, calls between JavaScript and native code, hooks, structured exception handling, and the embedded node.js.                                                    |
| `libnode.dll`        | node.js v22.12.0 as a shared library. It is not built here; it is the prebuilt one of [LiteLDev/node](https://github.com/LiteLDev/node), unchanged.                                     |
| `bdsx_core.node`     | The same core as an addon for a stock node.js 22, for the tests that need no server.                                                                                                    |

The three DLLs are released as `bdsx-core-<version>.zip`. The bdsx-x installer downloads that archive and checks its SHA-256.

## Layout

| Folder         | Content                                                                                                                                 |
| -------------- | --------------------------------------------------------------------------------------------------------------------------------------- |
| `src/`         | The core. It uses Node-API only; nothing here includes `node.h` or `v8.h`.                                                              |
| `host/`        | What makes the core run inside the server: the proxy DLL and the embedder, the one file that uses the node.js embedding API.            |
| `standin/`     | A small program that stands in for `bedrock_server.exe` in the host tests: a game thread with a tick loop, a console, worker threads.   |
| `ts/bdsx/`     | A copy of the parts of the BDSX TypeScript library that the tests need. The library itself lives in bdsx-x.                             |
| `test/`        | Suites that run the addon under a stock node.js.                                                                                        |
| `test-host/`   | Suites that run the DLLs inside the stand-in server, among them a ten-minute soak. `ts-host/` holds the scripts they load.              |
| `release/`     | `package-release.py` and the notices that go into the released archive.                                                                 |

## Building

Needed: Windows 10 or newer (x64), Visual Studio 2022 with the C++ workload, CMake on the `PATH`, node.js 22, and Python 3 for the host tests and for packaging.

```bat
npm ci
npm run build
npm test
```

builds the addon and runs the suites in `test/`.

```bat
npm run build:host
npm run test:host
```

builds the DLLs and the stand-in server and runs the suites in `test-host/`. The first build downloads the prebuilt node.js (about 38 MB) into `third_party/` and checks it against the SHA-256 values in `scripts/fetch-node.js`. The host tests take about twelve minutes; they start one process at a time inside a Windows job with a memory limit (`tools/jobrun.py`).

```bat
npm run build:release
npm run package
```

builds the DLLs without the test helpers and packs `release/bdsx-core-<version>.zip` with the notices. The archive is packed the same way every time, so the same DLLs give the same SHA-256.

## Notes on the design

-   **One environment.** The core serves the node.js environment that loaded it first; a `worker_thread` cannot load it.
-   **Pointer objects** (`VoidPointer`, `NativePointer`, `StructurePointer` and so on) are JavaScript objects wrapped around a small native record. The numeric accessors read the record through an ES private field that is put on at the first access, so creating a pointer object runs no JavaScript.
-   **Releasing them.** node.js runs the finalizer of a wrapped object from the event loop, never from the garbage collector, so one long synchronous loop would pile up the native part of every pointer object it drops. The core therefore keeps a weak reference to each pointer object and looks at two earlier ones whenever one is created: a collected one that owns nothing is released at once. Memory that a pointer object owns still waits for the event loop, up to 64 MiB; beyond that the oldest blocks are released. A block with a native destructor always waits, because the destructor may call back into JavaScript.
-   Registering the core with the experimental Node-API version, which lets finalizers run inside the collector, is not an option on node.js 22: the process aborts when such a finalizer runs while the exception of a native function is on its way back to JavaScript.

## Releasing

1. Set the version in `src/cgate.cpp` (`bdsxCoreVersion`), `scripts/build-host.js` and `package.json`.
2. `npm run build:release`, then `npm run package`.
3. Publish the archive as a release whose tag is the version.
4. In bdsx-x, set `bdsx/version-bdsx.json` to the version and add the archive's SHA-256 to `BDSX_CORE_SHA256` in `bdsx/installer/installerapi.ts`.

## Licence

MIT, see [LICENSE](LICENSE). `ts/bdsx/` comes from BDSX (MIT, karikera). `libnode.dll` is node.js with the software it bundles; its licence text is `release/notices/libnode-LICENSE.txt`.
