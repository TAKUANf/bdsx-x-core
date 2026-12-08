// Pure Node-API + Win32 host subsystems (ZERO v8.h / node.h!).
// Implements bdsx_host_main (MD5 verification, UTF-8 argv, top-level SEH),
// bedrock_server_exe, pdb, and ipfilter (ported from upstream netfilter.cpp).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>

#include "host_state.h"
#include "../src/bdsx_core.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace bdsx {

namespace {

// ============================================================================
// Self-contained RFC 1321 MD5 (no external crypto DLL dependencies)
// ============================================================================
struct Md5Ctx {
    uint32_t state[4];
    uint64_t count;
    uint8_t buffer[64];
};

static inline uint32_t md5_rotl(uint32_t x, uint32_t n) noexcept {
    return (x << n) | (x >> (32u - n));
}

static void md5_transform(uint32_t state[4], const uint8_t block[64]) noexcept {
    static constexpr uint32_t kS[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20, 5,  9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
    };
    static constexpr uint32_t kK[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu, 0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu, 0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau, 0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu, 0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu, 0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u, 0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u, 0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u, 0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
    };

    uint32_t M[16];
    std::memcpy(M, block, 64);

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (uint32_t i = 0; i < 64; ++i) {
        uint32_t f, g;
        if (i < 16) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | ((~d) & c);
            g = (5 * i + 1) & 15;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15;
        } else {
            f = c ^ (b | (~d));
            g = (7 * i) & 15;
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + md5_rotl(a + f + kK[i] + M[g], kS[i]);
        a = tmp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

static void md5_init(Md5Ctx* ctx) noexcept {
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xefcdab89u;
    ctx->state[2] = 0x98badcfeu;
    ctx->state[3] = 0x10325476u;
    ctx->count = 0;
}

static void md5_update(Md5Ctx* ctx, const uint8_t* data, size_t len) noexcept {
    size_t idx = static_cast<size_t>(ctx->count & 63u);
    ctx->count += len;
    size_t i = 0;
    if (idx > 0) {
        size_t fill = 64 - idx;
        if (len < fill) {
            std::memcpy(ctx->buffer + idx, data, len);
            return;
        }
        std::memcpy(ctx->buffer + idx, data, fill);
        md5_transform(ctx->state, ctx->buffer);
        i = fill;
    }
    for (; i + 64 <= len; i += 64) {
        md5_transform(ctx->state, data + i);
    }
    if (i < len) {
        std::memcpy(ctx->buffer, data + i, len - i);
    }
}

static void md5_final(Md5Ctx* ctx, uint8_t out[16]) noexcept {
    uint64_t bit_count = ctx->count * 8u;
    uint8_t pad = 0x80u;
    md5_update(ctx, &pad, 1);
    uint8_t zero = 0;
    while ((ctx->count & 63u) != 56u) {
        md5_update(ctx, &zero, 1);
    }
    uint8_t len_bytes[8];
    std::memcpy(len_bytes, &bit_count, 8);
    md5_update(ctx, len_bytes, 8);
    std::memcpy(out, ctx->state, 16);
}

static bool compute_file_md5(const wchar_t* path, uint8_t out[16]) noexcept {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    Md5Ctx ctx{};
    md5_init(&ctx);
    std::vector<uint8_t> buf(256 * 1024);
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) {
            CloseHandle(h);
            return false;
        }
        if (got == 0) break;
        md5_update(&ctx, buf.data(), got);
    }
    CloseHandle(h);
    md5_final(&ctx, out);
    return true;
}

static void bytes_to_hex_lower(const uint8_t in[16], char out[33]) noexcept {
    static constexpr char kHex[] = "0123456789abcdef";
    for (int i = 0; i < 16; ++i) {
        out[i * 2] = kHex[(in[i] >> 4) & 0xFu];
        out[i * 2 + 1] = kHex[in[i] & 0xFu];
    }
    out[32] = '\0';
}

// ============================================================================
// Boot state & UTF-8 argv buffer
// ============================================================================
BdsxHostBootInfo g_boot_copy{};
char g_md5_hex[33] = {};
int g_utf8_argc = 0;
std::vector<char> g_utf8_arg_storage;
std::vector<char*> g_utf8_argv_ptrs;

static void parse_process_args_utf8() {
    int argc = 0;
    LPWSTR* argv_w = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv_w || argc <= 0) {
        g_utf8_argc = 0;
        g_utf8_argv_ptrs = {nullptr};
        return;
    }

    std::vector<size_t> offsets;
    offsets.reserve(static_cast<size_t>(argc));
    g_utf8_arg_storage.clear();

    for (int i = 0; i < argc; ++i) {
        offsets.push_back(g_utf8_arg_storage.size());
        int needed = WideCharToMultiByte(CP_UTF8, 0, argv_w[i], -1, nullptr, 0, nullptr, nullptr);
        if (needed <= 0) needed = 1;
        size_t old_sz = g_utf8_arg_storage.size();
        g_utf8_arg_storage.resize(old_sz + static_cast<size_t>(needed));
        WideCharToMultiByte(CP_UTF8, 0, argv_w[i], -1, g_utf8_arg_storage.data() + old_sz, needed, nullptr, nullptr);
        g_utf8_arg_storage.back() = '\0';
    }
    LocalFree(argv_w);

    g_utf8_argc = argc;
    g_utf8_argv_ptrs.resize(static_cast<size_t>(argc) + 1);
    for (int i = 0; i < argc; ++i) {
        g_utf8_argv_ptrs[static_cast<size_t>(i)] = g_utf8_arg_storage.data() + offsets[static_cast<size_t>(i)];
    }
    g_utf8_argv_ptrs[static_cast<size_t>(argc)] = nullptr;
}

static LONG WINAPI unhandled_seh_filter(EXCEPTION_POINTERS* ep) noexcept {
    if (ep && ep->ExceptionRecord && ep->ExceptionRecord->ExceptionCode == EXCEPTION_BREAKPOINT) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    bdsx_host_seh_filter(ep);
    return EXCEPTION_EXECUTE_HANDLER;
}

static int run_embedder_with_seh(int argc, char** argv) noexcept {
    __try {
        return bdsx_embedder_start(argc, argv);
    } __except (bdsx_host_seh_filter(GetExceptionInformation())) {
        return -1;
    }
}

// ============================================================================
// bedrock_server_exe namespace (core.ts:570-594)
// ============================================================================
napi_value cb_force_kill(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    int32_t code = 0;
    if (argc >= 1) {
        napi_value num = nullptr;
        if (napi_coerce_to_number(env, argv[0], &num) == napi_ok) {
            napi_get_value_int32(env, num, &code);
        }
    }
    std::fflush(nullptr);
    TerminateProcess(GetCurrentProcess(), static_cast<UINT>(code));
    return nullptr;
}

// ============================================================================
// pdb namespace (core.ts:533-547)
// ============================================================================
napi_value cb_pdb_get_options(napi_env env, napi_callback_info) {
    napi_value out = nullptr;
    napi_create_uint32(env, bdsx_pdb_get_options(), &out);
    return out;
}

napi_value cb_pdb_set_options(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    uint32_t opts = 0;
    if (argc >= 1) {
        napi_value num = nullptr;
        if (napi_coerce_to_number(env, argv[0], &num) == napi_ok) {
            napi_get_value_uint32(env, num, &opts);
        }
    }
    napi_value out = nullptr;
    napi_create_uint32(env, bdsx_pdb_set_options(opts), &out);
    return out;
}

napi_value cb_pdb_undecorate(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return throw_type_error(env, "pdb.undecorate(decorated, flags)");

    napi_value str_val = nullptr;
    if (napi_coerce_to_string(env, argv[0], &str_val) != napi_ok) return nullptr;
    size_t len = 0;
    napi_get_value_string_utf16(env, str_val, nullptr, 0, &len);
    std::u16string in_u16(len + 1, u'\0');
    napi_get_value_string_utf16(env, str_val, in_u16.data(), in_u16.size(), &len);

    uint32_t flags = 0;
    if (argc >= 2) {
        napi_value num = nullptr;
        if (napi_coerce_to_number(env, argv[1], &num) == napi_ok) {
            napi_get_value_uint32(env, num, &flags);
        }
    }

    wchar_t out_buf[4096] = {};
    if (bdsx_pdb_undecorate_w_flags(reinterpret_cast<const wchar_t*>(in_u16.c_str()), out_buf, 4096, flags)) {
        napi_value out = nullptr;
        napi_create_string_utf16(env, reinterpret_cast<const char16_t*>(out_buf), NAPI_AUTO_LENGTH, &out);
        return out;
    }
    return str_val;
}

// ============================================================================
// ipfilter namespace (core.ts:714-788, ported from upstream netfilter.cpp)
// ============================================================================
namespace netfilter {

using RecvFromFn = int (WSAAPI*)(SOCKET, char*, int, int, sockaddr*, int*);
using SendToFn = int (WSAAPI*)(SOCKET, const char*, int, int, const sockaddr*, int);
using WsaCleanupFn = int (WSAAPI*)();

std::shared_mutex g_filter_lock;
std::unordered_map<uint32_t, time_t> g_filter_map;
std::atomic<uint64_t> g_traffic_limit{static_cast<uint64_t>(-1)};
std::atomic<uint64_t> g_traffic_limit_period{0};
std::atomic<uint32_t> g_last_sender{0};

std::mutex g_traffic_mu;
std::wstring g_log_path;
std::chrono::steady_clock::time_point g_traffic_window_start = std::chrono::steady_clock::now();
std::unordered_map<uint32_t, uint64_t> g_traffic_current;

napi_ref g_exceeded_cb_ref = nullptr;
std::mutex g_exceeded_mu;
std::vector<uint32_t> g_exceeded_pending;

RecvFromFn g_orig_recvfrom = nullptr;
SendToFn g_orig_sendto = nullptr;
bool g_iat_hooked = false;

static bool parse_ipv4(const std::string& raw, uint32_t* out_ip) noexcept {
    // Strip optional "|port" suffix matching upstream netfilter.cpp:454
    size_t bar = raw.find('|');
    std::string ip_only = (bar == std::string::npos) ? raw : raw.substr(0, bar);
    if (ip_only.empty()) return false;
    IN_ADDR addr{};
    if (inet_pton(AF_INET, ip_only.c_str(), &addr) != 1) return false;
    *out_ip = addr.s_addr;
    return true;
}

static std::string format_ipv4(uint32_t ip_net) {
    char buf[INET_ADDRSTRLEN] = {};
    IN_ADDR addr{};
    addr.s_addr = ip_net;
    if (!inet_ntop(AF_INET, &addr, buf, sizeof(buf))) return "0.0.0.0";
    return std::string(buf);
}

static bool add_filter(uint32_t ip, time_t end_time) noexcept {
    std::unique_lock<std::shared_mutex> lock(g_filter_lock);
    auto [it, inserted] = g_filter_map.emplace(ip, end_time);
    if (!inserted && it->second != 0) {
        it->second = end_time;
    }
    return inserted;
}

static bool is_filtered(uint32_t ip) noexcept {
    time_t end_time = 0;
    {
        std::shared_lock<std::shared_mutex> lock(g_filter_lock);
        auto it = g_filter_map.find(ip);
        if (it == g_filter_map.end()) return false;
        end_time = it->second;
    }
    if (end_time == 0) return true;
    time_t now = std::time(nullptr);
    if (end_time > now) return true;

    // Expired: upgrade to write lock and recheck before erasing
    std::unique_lock<std::shared_mutex> lock(g_filter_lock);
    auto it = g_filter_map.find(ip);
    if (it == g_filter_map.end()) return false;
    if (it->second == 0) return true;
    if (it->second <= now) {
        g_filter_map.erase(it);
        return false;
    }
    return true;
}

static double get_time(uint32_t ip) noexcept {
    time_t end_time = 0;
    {
        std::shared_lock<std::shared_mutex> lock(g_filter_lock);
        auto it = g_filter_map.find(ip);
        if (it == g_filter_map.end()) return -1.0;
        end_time = it->second;
    }
    if (end_time == 0) return 0.0;
    time_t now = std::time(nullptr);
    if (end_time > now) return static_cast<double>(end_time);

    std::unique_lock<std::shared_mutex> lock(g_filter_lock);
    auto it = g_filter_map.find(ip);
    if (it == g_filter_map.end()) return -1.0;
    if (it->second == 0) return 0.0;
    if (it->second <= now) {
        g_filter_map.erase(it);
        return -1.0;
    }
    return static_cast<double>(it->second);
}

static void dispatch_exceeded_on_js_thread() noexcept {
    std::vector<uint32_t> batch;
    {
        std::lock_guard<std::mutex> lock(g_exceeded_mu);
        batch.swap(g_exceeded_pending);
    }
    if (batch.empty() || !is_js_thread()) return;
    AddonState* state = g_state;
    if (!state || state->shutting_down || !g_exceeded_cb_ref) return;

    napi_env env = state->env;
    napi_handle_scope scope = nullptr;
    if (napi_open_handle_scope(env, &scope) != napi_ok) return;

    napi_value cb = nullptr;
    if (napi_get_reference_value(env, g_exceeded_cb_ref, &cb) == napi_ok && cb) {
        napi_value undef = nullptr;
        napi_get_undefined(env, &undef);

        napi_callback_scope cb_scope = nullptr;
        if (state->js_entry_depth == 0 && state->make_callback_resource && state->make_callback_ctx) {
            napi_value res_obj = nullptr;
            if (napi_get_reference_value(env, state->make_callback_resource, &res_obj) == napi_ok && res_obj) {
                napi_open_callback_scope(env, res_obj, state->make_callback_ctx, &cb_scope);
            }
        }
        state->js_entry_depth++;
        for (uint32_t ip : batch) {
            std::string ip_str = format_ipv4(ip);
            napi_value arg = nullptr;
            napi_create_string_utf8(env, ip_str.c_str(), ip_str.size(), &arg);
            napi_value ignored = nullptr;
            if (napi_call_function(env, undef, cb, 1, &arg, &ignored) != napi_ok) {
                bool pending = false;
                if (napi_is_exception_pending(env, &pending) == napi_ok && pending) {
                    napi_value ex = nullptr;
                    napi_get_and_clear_last_exception(env, &ex);
                }
            }
        }
        state->js_entry_depth--;
        if (cb_scope) napi_close_callback_scope(env, cb_scope);
    }
    napi_close_handle_scope(env, scope);
}

static void record_traffic(uint32_t ip, uint64_t bytes) noexcept {
    uint64_t total = bytes;
    std::wstring flush_path;
    std::unordered_map<uint32_t, uint64_t> flush_snapshot;

    {
        std::lock_guard<std::mutex> lock(g_traffic_mu);
        auto now = std::chrono::steady_clock::now();
        if (now - g_traffic_window_start >= std::chrono::seconds(1)) {
            g_traffic_window_start = now;
            if (!g_log_path.empty() && !g_traffic_current.empty()) {
                flush_path = g_log_path;
                flush_snapshot.swap(g_traffic_current);
            } else {
                g_traffic_current.clear();
            }
        }
        total = (g_traffic_current[ip] += bytes);
    }

    if (!flush_path.empty()) {
        std::ofstream ofs(flush_path, std::ios::app | std::ios::binary);
        if (ofs) {
            for (const auto& [addr, val] : flush_snapshot) {
                ofs << format_ipv4(addr) << ": " << val << "\r\n";
            }
            ofs << "\r\n";
        }
    }

    uint64_t limit = g_traffic_limit.load(std::memory_order_relaxed);
    if (total >= limit) {
        uint64_t period = g_traffic_limit_period.load(std::memory_order_relaxed);
        time_t end_time = 0;
        if (period != 0) {
            time_t now = std::time(nullptr);
            end_time = now + static_cast<time_t>(period);
            if (end_time <= now) end_time = static_cast<time_t>(-1);
        }
        if (add_filter(ip, end_time)) {
            {
                std::lock_guard<std::mutex> lock(g_exceeded_mu);
                g_exceeded_pending.push_back(ip);
            }
            post_async_plain_task(dispatch_exceeded_on_js_thread);
        }
    }
}

static int WSAAPI recvfrom_hook(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) noexcept {
    RecvFromFn orig = g_orig_recvfrom ? g_orig_recvfrom : &recvfrom;
    int res = orig(s, buf, len, flags, from, fromlen);
    if (res == SOCKET_ERROR) return SOCKET_ERROR;
    if (from && fromlen && *fromlen >= static_cast<int>(sizeof(sockaddr_in)) && from->sa_family == AF_INET) {
        uint32_t ip = reinterpret_cast<const sockaddr_in*>(from)->sin_addr.s_addr;
        g_last_sender.store(ip, std::memory_order_relaxed);
        record_traffic(ip, static_cast<uint64_t>(res));
        if (is_filtered(ip)) {
            *fromlen = 0;
            WSASetLastError(WSAECONNREFUSED);
            return SOCKET_ERROR;
        }
    }
    return res;
}

static int WSAAPI sendto_hook(SOCKET s, const char* buf, int len, int flags, const sockaddr* to, int tolen) noexcept {
    if (to && tolen >= static_cast<int>(sizeof(sockaddr_in)) && to->sa_family == AF_INET) {
        uint32_t ip = reinterpret_cast<const sockaddr_in*>(to)->sin_addr.s_addr;
        if (is_filtered(ip)) {
            WSASetLastError(WSAECONNREFUSED);
            return SOCKET_ERROR;
        }
        SendToFn orig = g_orig_sendto ? g_orig_sendto : &sendto;
        int res = orig(s, buf, len, flags, to, tolen);
        if (res == SOCKET_ERROR) return SOCKET_ERROR;
        record_traffic(ip, static_cast<uint64_t>(res));
        return res;
    }
    SendToFn orig = g_orig_sendto ? g_orig_sendto : &sendto;
    return orig(s, buf, len, flags, to, tolen);
}

static int WSAAPI wsacleanup_hook() noexcept {
    return 0;
}

// Patches the host executable's PE Import Address Table for WS2_32.dll, matching
// both ordinal imports (17=recvfrom, 20=sendto, 116=WSACleanup) and named imports.
static void patch_ws2_32_iat() noexcept {
    if (g_iat_hooked) return;
    g_iat_hooked = true;

    HMODULE ws2 = GetModuleHandleW(L"WS2_32.dll");
    if (ws2) {
        g_orig_recvfrom = reinterpret_cast<RecvFromFn>(GetProcAddress(ws2, "recvfrom"));
        g_orig_sendto = reinterpret_cast<SendToFn>(GetProcAddress(ws2, "sendto"));
    }

    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return;
    uint8_t* base = reinterpret_cast<uint8_t*>(exe);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;

    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name != 0; ++desc) {
        const char* dll_name = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(dll_name, "WS2_32.dll") != 0) continue;

        auto* orig_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* iat_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);

        for (; orig_thunk->u1.AddressOfData != 0; ++orig_thunk, ++iat_thunk) {
            void* replacement = nullptr;
            if (IMAGE_SNAP_BY_ORDINAL64(orig_thunk->u1.Ordinal)) {
                uint16_t ord = static_cast<uint16_t>(IMAGE_ORDINAL64(orig_thunk->u1.Ordinal));
                if (ord == 17) replacement = reinterpret_cast<void*>(&recvfrom_hook);
                else if (ord == 20) replacement = reinterpret_cast<void*>(&sendto_hook);
                else if (ord == 116) replacement = reinterpret_cast<void*>(&wsacleanup_hook);
            } else {
                auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig_thunk->u1.AddressOfData);
                const char* fn_name = reinterpret_cast<const char*>(ibn->Name);
                if (std::strcmp(fn_name, "recvfrom") == 0) replacement = reinterpret_cast<void*>(&recvfrom_hook);
                else if (std::strcmp(fn_name, "sendto") == 0) replacement = reinterpret_cast<void*>(&sendto_hook);
                else if (std::strcmp(fn_name, "WSACleanup") == 0) replacement = reinterpret_cast<void*>(&wsacleanup_hook);
            }
            if (replacement) {
                DWORD old_prot = 0;
                if (VirtualProtect(&iat_thunk->u1.Function, sizeof(ULONGLONG), PAGE_READWRITE, &old_prot)) {
                    iat_thunk->u1.Function = reinterpret_cast<ULONGLONG>(replacement);
                    DWORD ignored = 0;
                    VirtualProtect(&iat_thunk->u1.Function, sizeof(ULONGLONG), old_prot, &ignored);
                }
            }
        }
    }
}

static std::string js_arg_to_utf8(napi_env env, napi_value v) {
    if (!v) return {};
    napi_value s = v;
    napi_valuetype t = napi_undefined;
    napi_typeof(env, v, &t);
    if (t != napi_string) {
        if (napi_coerce_to_string(env, v, &s) != napi_ok) return {};
    }
    size_t len = 0;
    napi_get_value_string_utf8(env, s, nullptr, 0, &len);
    std::string out(len + 1, '\0');
    napi_get_value_string_utf8(env, s, out.data(), out.size(), &len);
    out.resize(len);
    return out;
}

static double js_arg_to_double_or_nan(napi_env env, napi_value v) {
    if (!v) return NAN;
    napi_valuetype t = napi_undefined;
    napi_typeof(env, v, &t);
    if (t == napi_undefined || t == napi_null) return NAN;
    double d = NAN;
    if (napi_get_value_double(env, v, &d) == napi_ok) return d;
    napi_value num = nullptr;
    if (napi_coerce_to_number(env, v, &num) == napi_ok) {
        napi_get_value_double(env, num, &d);
    }
    return d;
}

napi_value cb_add(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return nullptr;
    uint32_t ip = 0;
    if (!parse_ipv4(js_arg_to_utf8(env, argv[0]), &ip)) return nullptr;

    double period = argc >= 2 ? js_arg_to_double_or_nan(env, argv[1]) : NAN;
    time_t end_time = 0;
    if (!std::isnan(period)) {
        if (period <= 0.0) return nullptr;
        time_t now = std::time(nullptr);
        end_time = now + static_cast<time_t>(period);
        if (end_time < now) end_time = static_cast<time_t>(-1);
    }
    add_filter(ip, end_time);
    return nullptr;
}

napi_value cb_add_at(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2] = {nullptr, nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (argc < 1) return nullptr;
    uint32_t ip = 0;
    if (!parse_ipv4(js_arg_to_utf8(env, argv[0]), &ip)) return nullptr;

    double uts = argc >= 2 ? js_arg_to_double_or_nan(env, argv[1]) : NAN;
    time_t now = std::time(nullptr);
    time_t end_time = 0;
    if (std::isnan(uts)) {
        end_time = now;
    } else if (uts < 0.0) {
        return nullptr;
    } else {
        end_time = static_cast<time_t>(uts);
        if (end_time != 0 && end_time <= now) return nullptr;
    }
    add_filter(ip, end_time);
    return nullptr;
}

napi_value cb_remove(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    bool removed = false;
    uint32_t ip = 0;
    if (argc >= 1 && parse_ipv4(js_arg_to_utf8(env, argv[0]), &ip)) {
        std::unique_lock<std::shared_mutex> lock(g_filter_lock);
        removed = g_filter_map.erase(ip) != 0;
    }
    napi_value out = nullptr;
    napi_get_boolean(env, removed, &out);
    return out;
}

napi_value cb_clear(napi_env /*env*/, napi_callback_info) {
    std::unique_lock<std::shared_mutex> lock(g_filter_lock);
    g_filter_map.clear();
    return nullptr;
}

napi_value cb_has(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    bool found = false;
    uint32_t ip = 0;
    if (argc >= 1 && parse_ipv4(js_arg_to_utf8(env, argv[0]), &ip)) {
        found = is_filtered(ip);
    }
    napi_value out = nullptr;
    napi_get_boolean(env, found, &out);
    return out;
}

napi_value cb_get_time(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    double t = -1.0;
    uint32_t ip = 0;
    if (argc >= 1 && parse_ipv4(js_arg_to_utf8(env, argv[0]), &ip)) {
        t = get_time(ip);
    }
    napi_value out = nullptr;
    napi_create_double(env, t, &out);
    return out;
}

napi_value cb_get_last_sender(napi_env env, napi_callback_info) {
    std::string ip_str = format_ipv4(g_last_sender.load(std::memory_order_relaxed));
    napi_value out = nullptr;
    napi_create_string_utf8(env, ip_str.c_str(), ip_str.size(), &out);
    return out;
}

napi_value cb_set_traffic_limit(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    double d = argc >= 1 ? js_arg_to_double_or_nan(env, argv[0]) : NAN;
    if (!std::isnan(d)) {
        g_traffic_limit.store(d <= 0.0 ? 0u : static_cast<uint64_t>(d), std::memory_order_relaxed);
    }
    return nullptr;
}

napi_value cb_set_traffic_limit_period(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    double d = argc >= 1 ? js_arg_to_double_or_nan(env, argv[0]) : NAN;
    if (!std::isnan(d)) {
        g_traffic_limit_period.store(d <= 0.0 ? 0u : static_cast<uint64_t>(d), std::memory_order_relaxed);
    }
    return nullptr;
}

napi_value cb_log_traffic(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    std::lock_guard<std::mutex> lock(g_traffic_mu);
    if (argc < 1) {
        g_log_path.clear();
        return nullptr;
    }
    napi_valuetype t = napi_undefined;
    napi_typeof(env, argv[0], &t);
    if (t == napi_null || t == napi_undefined) {
        g_log_path.clear();
        return nullptr;
    }
    napi_value s = nullptr;
    if (napi_coerce_to_string(env, argv[0], &s) == napi_ok) {
        size_t len = 0;
        napi_get_value_string_utf16(env, s, nullptr, 0, &len);
        std::u16string u16(len + 1, u'\0');
        napi_get_value_string_utf16(env, s, u16.data(), u16.size(), &len);
        g_log_path.assign(reinterpret_cast<const wchar_t*>(u16.data()), len);
    }
    return nullptr;
}

napi_value cb_init(napi_env env, napi_callback_info info) {
    size_t argc = 1;
    napi_value argv[1] = {nullptr};
    napi_get_cb_info(env, info, &argc, argv, nullptr, nullptr);
    if (g_exceeded_cb_ref) {
        napi_delete_reference(env, g_exceeded_cb_ref);
        g_exceeded_cb_ref = nullptr;
    }
    if (argc >= 1) {
        napi_valuetype t = napi_undefined;
        if (napi_typeof(env, argv[0], &t) == napi_ok && t == napi_function) {
            napi_create_reference(env, argv[0], 1, &g_exceeded_cb_ref);
        }
    }
    patch_ws2_32_iat();
    return nullptr;
}

napi_value cb_entries(napi_env env, napi_callback_info) {
    time_t now = std::time(nullptr);
    std::vector<std::pair<uint32_t, time_t>> live;
    std::vector<uint32_t> expired;

    {
        std::shared_lock<std::shared_mutex> lock(g_filter_lock);
        for (const auto& [ip, end_time] : g_filter_map) {
            if (end_time != 0 && end_time <= now) {
                expired.push_back(ip);
            } else {
                live.emplace_back(ip, end_time);
            }
        }
    }
    if (!expired.empty()) {
        std::unique_lock<std::shared_mutex> lock(g_filter_lock);
        for (uint32_t ip : expired) {
            auto it = g_filter_map.find(ip);
            if (it != g_filter_map.end() && it->second != 0 && it->second <= now) {
                g_filter_map.erase(it);
            }
        }
    }

    napi_value arr = nullptr;
    napi_create_array_with_length(env, live.size(), &arr);
    for (size_t i = 0; i < live.size(); ++i) {
        napi_value pair = nullptr;
        napi_create_array_with_length(env, 2, &pair);
        std::string ip_str = format_ipv4(live[i].first);
        napi_value s = nullptr, tm = nullptr;
        napi_create_string_utf8(env, ip_str.c_str(), ip_str.size(), &s);
        napi_create_double(env, static_cast<double>(live[i].second), &tm);
        napi_set_element(env, pair, 0, s);
        napi_set_element(env, pair, 1, tm);
        napi_set_element(env, arr, static_cast<uint32_t>(i), pair);
    }
    return arr;
}

void cleanup(napi_env env) noexcept {
    if (g_exceeded_cb_ref) {
        napi_delete_reference(env, g_exceeded_cb_ref);
        g_exceeded_cb_ref = nullptr;
    }
    std::lock_guard<std::mutex> lock(g_traffic_mu);
    g_log_path.clear();
}

} // namespace netfilter

#ifndef BDSX_RELEASE_BUILD
// ============================================================================
// Host diagnostics exposed for tests
// ============================================================================
napi_value cb_diag_max_depth(napi_env env, napi_callback_info) {
    napi_value v = nullptr;
    napi_create_int32(env, bdsx_get_uv_run_max_depth(), &v);
    return v;
}

napi_value cb_diag_cur_depth(napi_env env, napi_callback_info) {
    napi_value v = nullptr;
    napi_create_int32(env, bdsx_get_uv_run_current_depth(), &v);
    return v;
}
#endif

} // namespace

const BdsxHostBootInfo* host_get_boot_info() noexcept { return &g_boot_copy; }
const char* host_get_md5_hex() noexcept { return g_md5_hex; }
int host_get_argc() noexcept { return g_utf8_argc; }
char** host_get_argv() noexcept { return g_utf8_argv_ptrs.empty() ? nullptr : g_utf8_argv_ptrs.data(); }

void cleanup_host_subsystems(napi_env env) noexcept {
    netfilter::cleanup(env);
}

napi_status init_host_subsystems(napi_env env, napi_value exports, AddonState* /*state*/) {
    // 1. bedrock_server_exe
    {
        napi_value obj = nullptr;
        napi_status st = napi_create_object(env, &obj);
        if (st != napi_ok) return st;

        napi_value md5_v = nullptr, argc_v = nullptr, args_line_v = nullptr;
        napi_create_string_utf8(env, g_md5_hex, NAPI_AUTO_LENGTH, &md5_v);
        napi_create_int32(env, g_utf8_argc, &argc_v);
        const wchar_t* cmdline = GetCommandLineW();
        napi_create_string_utf16(env, reinterpret_cast<const char16_t*>(cmdline ? cmdline : L""),
                                 NAPI_AUTO_LENGTH, &args_line_v);

        napi_set_named_property(env, obj, "md5", md5_v);
        napi_set_named_property(env, obj, "argc", argc_v);
        napi_set_named_property(env, obj, "args", make_void_pointer(env, host_get_argv()));
        napi_set_named_property(env, obj, "argsLine", args_line_v);
        napi_set_named_property(env, obj, "main", make_void_pointer(env, g_boot_copy.mainAddr));
        napi_set_named_property(env, obj, "mainOriginal12Bytes", make_void_pointer(env, g_boot_copy.original12Bytes));

        napi_property_descriptor props[] = {
            {"forceKill", nullptr, cb_force_kill, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        };
        if ((st = napi_define_properties(env, obj, 1, props)) != napi_ok) return st;
        if ((st = napi_set_named_property(env, exports, "bedrock_server_exe", obj)) != napi_ok) return st;
    }

    // 2. pdb
    {
        napi_value obj = nullptr;
        napi_status st = napi_create_object(env, &obj);
        if (st != napi_ok) return st;
        napi_property_descriptor props[] = {
            {"getOptions", nullptr, cb_pdb_get_options, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"setOptions", nullptr, cb_pdb_set_options, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"undecorate", nullptr, cb_pdb_undecorate, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        };
        if ((st = napi_define_properties(env, obj, sizeof(props) / sizeof(props[0]), props)) != napi_ok) return st;
        if ((st = napi_set_named_property(env, exports, "pdb", obj)) != napi_ok) return st;
    }

    // 3. ipfilter
    {
        napi_value obj = nullptr;
        napi_status st = napi_create_object(env, &obj);
        if (st != napi_ok) return st;
        napi_property_descriptor props[] = {
            {"add", nullptr, netfilter::cb_add, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"addAt", nullptr, netfilter::cb_add_at, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"remove", nullptr, netfilter::cb_remove, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"clear", nullptr, netfilter::cb_clear, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"has", nullptr, netfilter::cb_has, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"getTime", nullptr, netfilter::cb_get_time, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"logTraffic", nullptr, netfilter::cb_log_traffic, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"setTrafficLimit", nullptr, netfilter::cb_set_traffic_limit, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"setTrafficLimitPeriod", nullptr, netfilter::cb_set_traffic_limit_period, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"getLastSender", nullptr, netfilter::cb_get_last_sender, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"init", nullptr, netfilter::cb_init, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"entries", nullptr, netfilter::cb_entries, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        };
        if ((st = napi_define_properties(env, obj, sizeof(props) / sizeof(props[0]), props)) != napi_ok) return st;
        if ((st = napi_set_named_property(env, exports, "ipfilter", obj)) != napi_ok) return st;
    }

#ifndef BDSX_RELEASE_BUILD
    // 4. __hostDiagnostics (for verifying non-reentrant uv_run & cleanup hook)
    {
        napi_value diag = nullptr;
        napi_status st = napi_create_object(env, &diag);
        if (st != napi_ok) return st;
        napi_property_descriptor props[] = {
            {"getUvRunMaxDepth", nullptr, cb_diag_max_depth, nullptr, nullptr, nullptr, napi_default_method, nullptr},
            {"getUvRunCurrentDepth", nullptr, cb_diag_cur_depth, nullptr, nullptr, nullptr, napi_default_method, nullptr},
        };
        if ((st = napi_define_properties(env, diag, sizeof(props) / sizeof(props[0]), props)) != napi_ok) return st;
        if ((st = napi_set_named_property(env, exports, "__hostDiagnostics", diag)) != napi_ok) return st;
    }
#endif

    return napi_ok;
}

} // namespace bdsx

extern "C" __declspec(dllexport) int bdsx_host_main(const BdsxHostBootInfo* boot) {
    using namespace bdsx;
    if (!boot) {
        std::fprintf(stderr, "[BDSX] Null boot info\n");
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
    }

    g_boot_copy = *boot;

    // Verify full host exe MD5 against pdbcache.bin header (OUTSIDE DllMain loader lock!).
    uint8_t actual_md5[16] = {};
    if (!compute_file_md5(g_boot_copy.exePath, actual_md5)) {
        std::fprintf(stderr, "[BDSX] Cannot read host executable for MD5 verification\n");
        std::fflush(nullptr);
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
    }
    bytes_to_hex_lower(actual_md5, g_md5_hex);

    if (std::memcmp(actual_md5, g_boot_copy.expectedMd5, 16) != 0) {
        char expected_hex[33] = {};
        bytes_to_hex_lower(g_boot_copy.expectedMd5, expected_hex);
        std::fprintf(stderr, "[BDSX] MD5 Hash does not Matched\n");
        std::fprintf(stderr, "[BDSX] pdbcache.bin MD5 = %s\n", expected_hex);
        std::fprintf(stderr, "[BDSX] host exe MD5     = %s\n", g_md5_hex);
        std::fflush(nullptr);
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
    }

    // Parse command line into UTF-8 argc/argv (safe outside loader lock).
    parse_process_args_utf8();

    // Install top-level unhandled SEH filter for native crashes on any thread.
    SetUnhandledExceptionFilter(unhandled_seh_filter);

    int rc = run_embedder_with_seh(host_get_argc(), host_get_argv());

    // Optional marker for Test #4 verifying Phase 1's napi_add_env_cleanup_hook ran on clean `stop`.
    char log_cleanup[8] = {};
    if (GetEnvironmentVariableA("BDSX_LOG_CLEANUP", log_cleanup, sizeof(log_cleanup)) > 0 && log_cleanup[0] == '1') {
        std::fprintf(stdout, "[bdsx_host] env_cleanup_hook=%d\n", bdsx_did_env_cleanup_run() ? 1 : 0);
        std::fflush(stdout);
    }

    return rc;
}
