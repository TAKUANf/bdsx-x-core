// Stand-in server executable mirroring bedrock_server.exe's process shape:
// - Built with dynamic CRT (/MD /EHsc) so it imports VCRUNTIME140_1.dll
// - Imports WS2_32.dll (recvfrom / sendto / WSACleanup) for ipfilter tests
// - main() spawns a 20 Hz game thread, a worker thread, and a stdin console thread
// - Exposes hookable C functions whose RVAs are packed into pdbcache.bin via packsymbols.js

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

std::atomic<bool> g_running{false};
std::atomic<int64_t> g_tick_count{0};
std::atomic<bool> g_tick_crash_requested{false};
std::atomic<uint32_t> g_game_thread_id{0};

std::mutex g_console_mu;
int32_t g_console_line_count = 0;
std::string g_last_console_line;

// Worker thread trigger state
std::mutex g_worker_mu;
std::condition_variable g_worker_cv;
bool g_worker_has_job = false;
int32_t g_worker_arg_a = 0;
int32_t g_worker_arg_b = 0;
int32_t g_worker_last_result = 0;
std::atomic<int32_t> g_worker_done_seq{0};

// Optional UDP loopback socket polled inside game loop (tests ipfilter IAT hooks on WS2_32.dll)
std::mutex g_udp_mu;
SOCKET g_udp_sock = INVALID_SOCKET;
uint16_t g_udp_port = 0;
std::atomic<int32_t> g_udp_recv_count{0};
std::atomic<int32_t> g_udp_blocked_count{0};
std::atomic<int32_t> g_udp_send_blocked_count{0};

// Prevent /OPT:ICF from folding functions and guarantee a real C++ FH4 unwind frame
// so standin_server.exe imports __CxxFrameHandler4 from VCRUNTIME140_1.dll.
__declspec(noinline) int force_fh4_import(int x) {
    struct Guard {
        int* p;
        ~Guard() { if (p) *p += 1; }
    };
    int v = x;
    try {
        Guard g{&v};
        if (x < 0) throw std::runtime_error("neg");
    } catch (const std::exception&) {
        return -1;
    }
    return v;
}

} // namespace

#define STANDIN_SYM extern "C" __declspec(dllexport) __declspec(noinline)

// ============================================================================
// Hookable native functions (all dllexport + noinline, RVA-indexed in pdbcache.bin)
// ============================================================================

// Called on every 50 ms tick (20 Hz). Launcher hooks this to run JS tick callbacks with no JS on stack.
// Padded with __nop() so its machine code is always >= 24 bytes for a 12-byte jmp64 patch.
STANDIN_SYM void standin_on_tick(int64_t tick_index) {
    __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop();
    __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop();
    volatile int64_t sink = tick_index;
    (void)sink;
}

// Sleeps until `deadline_ns` (steady_clock::time_point::time_since_epoch().count()).
// Launcher replaces this function with a jump to cgate.nodeLoop!
STANDIN_SYM void standin_sleep_until(uint64_t deadline_ns) {
    __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop();
    auto target = std::chrono::steady_clock::time_point(std::chrono::nanoseconds(deadline_ns));
    auto now = std::chrono::steady_clock::now();
    if (target > now) {
        std::this_thread::sleep_until(target);
    }
}

// Called from the worker thread. Launcher hooks this with makefunc.np(..., { crossThread: true }).
STANDIN_SYM int32_t standin_worker_callback(int32_t a, int32_t b) {
    __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop();
    __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop();
    return a + b;
}

// Mixed int & float/double arguments (6 args -> exercises GPR + XMM + stack slots).
STANDIN_SYM double standin_mixed_fn(int32_t a, double b, int32_t c, float d, int64_t e, double f) {
    return static_cast<double>(a) + b + static_cast<double>(c) + static_cast<double>(d) +
           static_cast<double>(e) + f;
}

// Intentionally dereferences null when called (for both JS->native RuntimeError and fatal game-loop crash tests).
STANDIN_SYM int32_t standin_crash_now(int32_t offset) {
    volatile int32_t* bad = reinterpret_cast<volatile int32_t*>(static_cast<uintptr_t>(offset));
    return *bad;
}

STANDIN_SYM void standin_request_tick_crash() {
    g_tick_crash_requested.store(true, std::memory_order_release);
}

STANDIN_SYM void standin_request_stop() {
    g_running.store(false, std::memory_order_release);
    g_worker_cv.notify_all();
}

STANDIN_SYM void standin_trigger_worker(int32_t a, int32_t b) {
    {
        std::lock_guard<std::mutex> lock(g_worker_mu);
        g_worker_arg_a = a;
        g_worker_arg_b = b;
        g_worker_has_job = true;
    }
    g_worker_cv.notify_one();
}

STANDIN_SYM int32_t standin_get_worker_done_seq() {
    return g_worker_done_seq.load(std::memory_order_acquire);
}

STANDIN_SYM int32_t standin_get_worker_last_result() {
    std::lock_guard<std::mutex> lock(g_worker_mu);
    return g_worker_last_result;
}

STANDIN_SYM int64_t standin_get_tick_count() {
    return g_tick_count.load(std::memory_order_acquire);
}

STANDIN_SYM uint32_t standin_get_game_thread_id() {
    return g_game_thread_id.load(std::memory_order_acquire);
}

STANDIN_SYM int32_t standin_get_console_line_count() {
    std::lock_guard<std::mutex> lock(g_console_mu);
    return g_console_line_count;
}

STANDIN_SYM int32_t standin_get_last_console_line(char* out_buf, int32_t cap) {
    std::lock_guard<std::mutex> lock(g_console_mu);
    if (!out_buf || cap <= 0) return static_cast<int32_t>(g_last_console_line.size());
    size_t n = g_last_console_line.size();
    if (n >= static_cast<size_t>(cap)) n = static_cast<size_t>(cap - 1);
    if (n > 0) std::memcpy(out_buf, g_last_console_line.data(), n);
    out_buf[n] = '\0';
    return static_cast<int32_t>(n);
}

// UDP loopback server helpers (go through WS2_32.dll IAT so ipfilter intercepts recvfrom/sendto)
STANDIN_SYM uint16_t standin_udp_open(uint16_t requested_port) {
    std::lock_guard<std::mutex> lock(g_udp_mu);
    if (g_udp_sock != INVALID_SOCKET) return g_udp_port;

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return 0;

    u_long nonblock = 1;
    ioctlsocket(s, FIONBIO, &nonblock);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(requested_port);
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return 0;
    }

    int namelen = sizeof(addr);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&addr), &namelen) == SOCKET_ERROR) {
        closesocket(s);
        return 0;
    }

    g_udp_sock = s;
    g_udp_port = ntohs(addr.sin_port);
    g_udp_recv_count.store(0);
    g_udp_blocked_count.store(0);
    g_udp_send_blocked_count.store(0);
    return g_udp_port;
}

STANDIN_SYM void standin_udp_close() {
    std::lock_guard<std::mutex> lock(g_udp_mu);
    if (g_udp_sock != INVALID_SOCKET) {
        closesocket(g_udp_sock);
        g_udp_sock = INVALID_SOCKET;
        g_udp_port = 0;
        WSACleanup();
    }
}

STANDIN_SYM int32_t standin_udp_get_recv_count() {
    return g_udp_recv_count.load(std::memory_order_acquire);
}

STANDIN_SYM int32_t standin_udp_get_blocked_count() {
    return g_udp_blocked_count.load(std::memory_order_acquire);
}

STANDIN_SYM int32_t standin_udp_get_send_blocked_count() {
    return g_udp_send_blocked_count.load(std::memory_order_acquire);
}

static void poll_udp_once() {
    SOCKET s = INVALID_SOCKET;
    {
        std::lock_guard<std::mutex> lock(g_udp_mu);
        s = g_udp_sock;
    }
    if (s == INVALID_SOCKET) return;

    char buf[2048];
    for (int i = 0; i < 16; ++i) {
        sockaddr_in from{};
        int fromlen = sizeof(from);
        int n = recvfrom(s, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromlen);
        if (n == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK) break;
            if (err == WSAECONNREFUSED) {
                g_udp_blocked_count.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            break;
        }
        g_udp_recv_count.fetch_add(1, std::memory_order_relaxed);
        int sent = sendto(s, buf, n, 0, reinterpret_cast<const sockaddr*>(&from), fromlen);
        if (sent == SOCKET_ERROR && WSAGetLastError() == WSAECONNREFUSED) {
            g_udp_send_blocked_count.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

// Game thread body executed on the Node thread once launcher hooks standin_game_thread_proc.
STANDIN_SYM uint32_t standin_game_thread_body(void* /*arg*/) {
    g_game_thread_id.store(GetCurrentThreadId(), std::memory_order_release);

    constexpr auto kTickPeriod = std::chrono::milliseconds(50); // 20 ticks/sec
    auto next_tick = std::chrono::steady_clock::now() + kTickPeriod;

    while (g_running.load(std::memory_order_acquire)) {
        int64_t tick = g_tick_count.fetch_add(1, std::memory_order_relaxed) + 1;

        poll_udp_once();

        if (g_tick_crash_requested.load(std::memory_order_acquire)) {
            // Native crash directly inside the game loop (OUTSIDE JS -> native call!)
            standin_crash_now(0);
        }

        standin_on_tick(tick);

        uint64_t deadline_ns = static_cast<uint64_t>(next_tick.time_since_epoch().count());
        standin_sleep_until(deadline_ns);

        auto now = std::chrono::steady_clock::now();
        next_tick += kTickPeriod;
        // If we fell behind by more than 2 ticks, resync to avoid catch-up storm
        if (next_tick + kTickPeriod < now) {
            next_tick = now + kTickPeriod;
        }
    }

    standin_udp_close();
    return 0;
}

// Game thread entry invoked by std::thread in main().
// Launcher patches this with a 12-byte jump to asmcode.gameThreadHook, and sets
// asmcode.gameThreadInner = standin_game_thread_body!
STANDIN_SYM uint32_t standin_game_thread_proc(void* arg) {
    __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop();
    __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop(); __nop();
    return standin_game_thread_body(arg);
}

static void worker_thread_main() {
    while (g_running.load(std::memory_order_acquire)) {
        int32_t a = 0, b = 0;
        {
            std::unique_lock<std::mutex> lock(g_worker_mu);
            g_worker_cv.wait_for(lock, std::chrono::milliseconds(50), [] {
                return g_worker_has_job || !g_running.load(std::memory_order_acquire);
            });
            if (!g_running.load(std::memory_order_acquire)) break;
            if (!g_worker_has_job) continue;
            a = g_worker_arg_a;
            b = g_worker_arg_b;
            g_worker_has_job = false;
        }
        int32_t res = standin_worker_callback(a, b);
        {
            std::lock_guard<std::mutex> lock(g_worker_mu);
            g_worker_last_result = res;
        }
        g_worker_done_seq.fetch_add(1, std::memory_order_release);
    }
}

static void console_thread_main() {
    std::string line;
    while (g_running.load(std::memory_order_acquire)) {
        if (!std::getline(std::cin, line)) {
            break;
        }
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        {
            std::lock_guard<std::mutex> lock(g_console_mu);
            g_console_line_count++;
            g_last_console_line = line;
        }
        std::fprintf(stdout, "[standin-console] %s\n", line.c_str());
        std::fflush(stdout);
        if (line == "stop") {
            standin_request_stop();
            break;
        }
    }
}

// Keep main() non-inlined and large enough (> 12 bytes) for the 12-byte prologue jump.
__declspec(noinline) int main(int argc, char** argv) {
    volatile int check = force_fh4_import(argc);
    (void)argv;
    if (check < -100) return 1;

    g_running.store(true, std::memory_order_release);
    g_tick_count.store(0, std::memory_order_release);
    g_tick_crash_requested.store(false, std::memory_order_release);

    std::thread game_thread([]() { standin_game_thread_proc(nullptr); });
    std::thread worker_thread(worker_thread_main);
    std::thread console_thread(console_thread_main);

    if (game_thread.joinable()) game_thread.join();
    g_running.store(false, std::memory_order_release);
    g_worker_cv.notify_all();
    if (worker_thread.joinable()) worker_thread.join();

    // Console thread may still be blocked in std::getline(std::cin) if stop was triggered
    // programmatically (not via stdin). CancelSynchronousIo wakes it cleanly, or detach if stdin is a pipe.
    if (console_thread.joinable()) {
        HANDLE hConsoleThread = reinterpret_cast<HANDLE>(console_thread.native_handle());
        CancelSynchronousIo(hConsoleThread);
        if (WaitForSingleObject(hConsoleThread, 200) == WAIT_OBJECT_0) {
            console_thread.join();
        } else {
            console_thread.detach();
        }
    }

    return 0;
}
