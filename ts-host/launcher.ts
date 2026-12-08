import { asmcode } from "../ts/bdsx/asm/asmcode";
import { asm, Register } from "../ts/bdsx/assembler";
import "../ts/bdsx/codealloc";
import {
    AllocatedPointer,
    bedrock_server_exe,
    cgate,
    NativePointer,
    uv_async,
    VoidPointer,
} from "../ts/bdsx/core";
import { dll, ThreadHandle } from "../ts/bdsx/dll";
import { makefunc } from "../ts/bdsx/makefunc";
import {
    float32_t,
    float64_t,
    int32_t,
    int64_as_float_t,
    uint16_t,
    uint32_t,
    void_t,
} from "../ts/bdsx/nativetype";
import { PdbCacheReader } from "./pdbcache";

const PAGE_EXECUTE_READWRITE = 0x40;
const oldProtBuf = new Int32Array(1);

function patchBytes(target: VoidPointer, bytes: Uint8Array): void {
    if (!dll.kernel32.VirtualProtect(target, bytes.length, PAGE_EXECUTE_READWRITE, oldProtBuf)) {
        throw Error(`VirtualProtect failed at ${target}`);
    }
    target.add(0).setBuffer(bytes, 0);
    dll.kernel32.VirtualProtect(target, bytes.length, oldProtBuf[0], oldProtBuf);
}

function patchJmp64(target: VoidPointer, dest: VoidPointer): void {
    const code = asm().jmp64(dest, Register.rax).buffer();
    patchBytes(target, code);
}

export type TickListener = (tickIndex: number) => void;
export type WorkerListener = (a: number, b: number) => number;
export type CloseListener = () => void;

export interface StandinHandle {
    readonly symbols: PdbCacheReader;
    readonly mixedFn: (a: number, b: number, c: number, d: number, e: number, f: number) => number;
    readonly crashNow: (offset: number) => number;
    readonly requestTickCrash: () => void;
    readonly requestStop: () => void;
    readonly triggerWorker: (a: number, b: number) => void;
    readonly getWorkerDoneSeq: () => number;
    readonly getWorkerLastResult: () => number;
    readonly getTickCount: () => number;
    readonly getGameThreadId: () => number;
    readonly getConsoleLineCount: () => number;
    readonly getLastConsoleLine: () => string;
    readonly udpOpen: (port?: number) => number;
    readonly udpClose: () => void;
    readonly udpGetRecvCount: () => number;
    readonly udpGetBlockedCount: () => number;
    readonly udpGetSendBlockedCount: () => number;
    onTick(fn: TickListener): () => void;
    onWorker(fn: WorkerListener): void;
    onClose(fn: CloseListener): void;
    waitForTicks(count: number): Promise<number>;
    waitForClose(): Promise<void>;
    isClosed(): boolean;
}

let activeHandle: StandinHandle | null = null;

/**
 * Launches the stand-in server using the exact same core mechanism as bdsx/launcher.ts:
 *  1. Restores the 12 original bytes of main() from bedrock_server_exe.mainOriginal12Bytes.
 *  2. Hooks standin_game_thread_proc -> asmcode.gameThreadHook (moves game loop onto Node thread).
 *  3. Replaces standin_sleep_until -> cgate.nodeLoop (runs Node event loop between ticks).
 *  4. Hooks standin_on_tick -> makefunc.np (runs JS on every tick with no JS on stack).
 *  5. Hooks standin_worker_callback -> makefunc.np(..., { crossThread: true }).
 *  6. Starts asmcode.wrapped_main on a new Win32 thread with uv_async.open().
 */
export function launchStandin(): StandinHandle {
    if (activeHandle !== null) return activeHandle;

    const symbols = new PdbCacheReader();
    const tickListeners = new Set<TickListener>();
    const closeListeners = new Set<CloseListener>();
    let workerHandler: WorkerListener = (a, b) => a + b;
    let closed = false;
    let resolveClosed: (() => void) | null = null;
    const closedPromise = new Promise<void>((resolve) => {
        resolveClosed = resolve;
    });

    // Wire Win32 event functions expected by asmcode.asm
    asmcode.SetEvent = dll.kernel32.SetEvent.pointer;
    asmcode.CloseHandle = dll.kernel32.CloseHandle.pointer;
    asmcode.CreateEventW = dll.kernel32.CreateEventW.pointer;
    asmcode.WaitForSingleObject = dll.kernel32.WaitForSingleObject.pointer;
    asmcode.free = dll.ucrtbase.free.pointer;
    asmcode.cgateNodeLoop = cgate.nodeLoop;

    // 1. Restore original 12 bytes of main()
    const orig12 = bedrock_server_exe.mainOriginal12Bytes.add(0).getBuffer(12, 0);
    patchBytes(bedrock_server_exe.main, orig12);

    // 2. Hook game thread entry -> asmcode.gameThreadHook, pointing gameThreadInner at standin_game_thread_body
    asmcode.gameThreadStart = makefunc.np(() => {}, void_t, { name: "standin.gameThreadStart" });
    asmcode.gameThreadFinish = makefunc.np(() => {}, void_t, { name: "standin.gameThreadFinish" });
    asmcode.gameThreadInner = symbols.getPtr("standin_game_thread_body");
    patchJmp64(symbols.getPtr("standin_game_thread_proc"), asmcode.gameThreadHook);

    // 3. Replace tick sleep with cgate.nodeLoop(deadline_ns)
    patchJmp64(symbols.getPtr("standin_sleep_until"), cgate.nodeLoop);

    // 4. Hook standin_on_tick(int64_t tickIndex)
    const tickThunk = makefunc.np(
        (tickIndex: number) => {
            for (const fn of tickListeners) {
                fn(tickIndex);
            }
        },
        void_t,
        { onError: asmcode.jsend_returnZero, name: "standin.onTick" },
        int64_as_float_t,
    );
    patchJmp64(symbols.getPtr("standin_on_tick"), tickThunk);

    // 5. Hook standin_worker_callback(int32_t a, int32_t b) with crossThread: true
    const workerThunk = makefunc.np(
        (a: number, b: number) => workerHandler(a, b),
        int32_t,
        { crossThread: true, name: "standin.workerCallback" },
        int32_t,
        int32_t,
    );
    patchJmp64(symbols.getPtr("standin_worker_callback"), workerThunk);

    // 6. Prepare wrapped_main arguments & finishCallback
    bedrock_server_exe.args.as(NativePointer).setPointer(null, 8);
    asmcode.bedrock_server_exe_args = bedrock_server_exe.args;
    asmcode.bedrock_server_exe_argc = 1;
    asmcode.bedrock_server_exe_main = bedrock_server_exe.main;

    const gameThreadEndEvent = dll.kernel32.CreateEventW(null, 0, 0, null);
    if (gameThreadEndEvent === null || gameThreadEndEvent.isNull()) {
        throw Error("Could not create gameThreadEndEvent");
    }
    asmcode.evWaitGameThreadEnd = gameThreadEndEvent;

    let threadHandle: ThreadHandle;
    asmcode.finishCallback = makefunc.np(
        () => {
            closed = true;
            uv_async.close();
            if (threadHandle) threadHandle.close();
            dll.kernel32.CloseHandle(gameThreadEndEvent);
            for (const fn of closeListeners) {
                fn();
            }
            closeListeners.clear();
            if (resolveClosed) resolveClosed();
        },
        void_t,
        { name: "standin.finishCallback" },
    );

    uv_async.open();
    threadHandle = dll.kernel32.CreateThread(
        null,
        0,
        asmcode.wrapped_main,
        null,
        0,
        asmcode.addressof_bdsMainThreadId,
    );
    if (threadHandle === null || threadHandle.isNull()) {
        uv_async.close();
        dll.kernel32.CloseHandle(gameThreadEndEvent);
        throw Error("CreateThread(wrapped_main) failed");
    }

    // Bind native helper functions
    const mixedFn = makefunc.js(
        symbols.getPtr("standin_mixed_fn"),
        float64_t,
        null,
        int32_t,
        float64_t,
        int32_t,
        float32_t,
        int64_as_float_t,
        float64_t,
    );
    const crashNow = makefunc.js(symbols.getPtr("standin_crash_now"), int32_t, null, int32_t);
    const requestTickCrash = makefunc.js(symbols.getPtr("standin_request_tick_crash"), void_t);
    const requestStop = makefunc.js(symbols.getPtr("standin_request_stop"), void_t);
    const triggerWorker = makefunc.js(symbols.getPtr("standin_trigger_worker"), void_t, null, int32_t, int32_t);
    const getWorkerDoneSeq = makefunc.js(symbols.getPtr("standin_get_worker_done_seq"), int32_t);
    const getWorkerLastResult = makefunc.js(symbols.getPtr("standin_get_worker_last_result"), int32_t);
    const getTickCount = makefunc.js(symbols.getPtr("standin_get_tick_count"), int64_as_float_t);
    const getGameThreadId = makefunc.js(symbols.getPtr("standin_get_game_thread_id"), uint32_t);
    const getConsoleLineCount = makefunc.js(symbols.getPtr("standin_get_console_line_count"), int32_t);
    const getLastConsoleLineRaw = makefunc.js(
        symbols.getPtr("standin_get_last_console_line"),
        int32_t,
        null,
        VoidPointer,
        int32_t,
    );
    const udpOpenRaw = makefunc.js(symbols.getPtr("standin_udp_open"), uint16_t, null, uint16_t);
    const udpClose = makefunc.js(symbols.getPtr("standin_udp_close"), void_t);
    const udpGetRecvCount = makefunc.js(symbols.getPtr("standin_udp_get_recv_count"), int32_t);
    const udpGetBlockedCount = makefunc.js(symbols.getPtr("standin_udp_get_blocked_count"), int32_t);
    const udpGetSendBlockedCount = makefunc.js(symbols.getPtr("standin_udp_get_send_blocked_count"), int32_t);

    const lineBuf = new AllocatedPointer(1024);

    activeHandle = {
        symbols,
        mixedFn,
        crashNow,
        requestTickCrash,
        requestStop,
        triggerWorker,
        getWorkerDoneSeq,
        getWorkerLastResult,
        getTickCount,
        getGameThreadId,
        getConsoleLineCount,
        getLastConsoleLine: () => {
            const len = getLastConsoleLineRaw(lineBuf, 1024);
            return lineBuf.getString(len, 0);
        },
        udpOpen: (port = 0) => udpOpenRaw(port),
        udpClose,
        udpGetRecvCount,
        udpGetBlockedCount,
        udpGetSendBlockedCount,
        onTick(fn: TickListener) {
            tickListeners.add(fn);
            return () => tickListeners.delete(fn);
        },
        onWorker(fn: WorkerListener) {
            workerHandler = fn;
        },
        onClose(fn: CloseListener) {
            if (closed) fn();
            else closeListeners.add(fn);
        },
        waitForTicks(count: number): Promise<number> {
            return new Promise((resolve) => {
                let seen = 0;
                const off = this.onTick((tick) => {
                    seen++;
                    if (seen >= count) {
                        off();
                        resolve(tick);
                    }
                });
            });
        },
        waitForClose() {
            return closedPromise;
        },
        isClosed() {
            return closed;
        },
    };
    return activeHandle;
}
