// Pure-Win32 proxy DLL (VCRUNTIME140_1.dll) — zero CRT, zero C++ exceptions, zero libnode imports.
// Only kernel32.dll is called inside DllMain (under loader lock); MD5 verification,
// CommandLineToArgvW, and loading bdsx_core.dll/libnode.dll all run AFTER loader lock
// release inside bdsx_main_trampoline.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#pragma pack(push, 1)
struct PdbCacheHeaderRaw {
    uint32_t version;
    uint8_t md5[16];
    uint32_t mainRva;
    uint32_t hashMapCapacity;
};
#pragma pack(pop)

struct BdsxHostBootInfo {
    wchar_t exePath[MAX_PATH];
    wchar_t exeDir[MAX_PATH];
    uint8_t expectedMd5[16];
    uint32_t mainRva;
    void* mainAddr;
    uint8_t original12Bytes[12];
};

static BdsxHostBootInfo g_boot;
static volatile LONG g_boot_ready = 0;

static void write_stderr_ascii(const char* msg) {
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    DWORD len = 0;
    while (msg[len] != '\0') ++len;
    DWORD written = 0;
    WriteFile(h, msg, len, &written, nullptr);
}

static void copy_bytes(void* dst, const void* src, size_t n) {
    volatile uint8_t* d = static_cast<volatile uint8_t*>(dst);
    const volatile uint8_t* s = static_cast<const volatile uint8_t*>(src);
    for (size_t i = 0; i < n; ++i) {
        d[i] = s[i];
    }
}

static void zero_bytes(void* dst, size_t n) {
    volatile uint8_t* d = static_cast<volatile uint8_t*>(dst);
    for (size_t i = 0; i < n; ++i) {
        d[i] = 0;
    }
}

static size_t wlen(const wchar_t* s) {
    size_t n = 0;
    while (s[n] != L'\0') ++n;
    return n;
}

static void join_wpath(wchar_t* out, size_t cap, const wchar_t* dir, const wchar_t* leaf) {
    size_t pos = 0;
    for (size_t i = 0; dir[i] != L'\0' && pos + 1 < cap; ++i) {
        out[pos++] = dir[i];
    }
    for (size_t i = 0; leaf[i] != L'\0' && pos + 1 < cap; ++i) {
        out[pos++] = leaf[i];
    }
    out[pos] = L'\0';
}

static uint32_t get_image_size(HMODULE mod) {
    const uint8_t* base = reinterpret_cast<const uint8_t*>(mod);
    if (!base) return 0;
    const IMAGE_DOS_HEADER* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    const IMAGE_NT_HEADERS64* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

using HostMainFn = int (*)(const BdsxHostBootInfo*);

// Entered from the host executable's main() prologue jump.
// Loader lock is completely released here: safe to call LoadLibraryW, shell32, libnode, etc.
extern "C" int bdsx_main_trampoline(int /*argc*/, char** /*argv*/, char** /*envp*/) {
    if (!g_boot_ready) {
        write_stderr_ascii("[BDSX] Proxy bootstrap state not initialized\r\n");
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
    }

    wchar_t corePath[MAX_PATH];
    join_wpath(corePath, MAX_PATH, g_boot.exeDir, L"bdsx_core.dll");

    HMODULE coreMod = LoadLibraryW(corePath);
    if (!coreMod) {
        write_stderr_ascii("[BDSX] Failed to load bdsx_core.dll (check libnode.dll is beside the exe)\r\n");
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
    }

    HostMainFn hostMain = reinterpret_cast<HostMainFn>(GetProcAddress(coreMod, "bdsx_host_main"));
    if (!hostMain) {
        write_stderr_ascii("[BDSX] Failed to resolve bdsx_host_main in bdsx_core.dll\r\n");
        TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
    }

    return hostMain(&g_boot);
}

static bool install_main_hook_in_dllmain() {
    zero_bytes(&g_boot, sizeof(g_boot));

    DWORD pathLen = GetModuleFileNameW(nullptr, g_boot.exePath, MAX_PATH);
    if (pathLen == 0 || pathLen >= MAX_PATH) {
        write_stderr_ascii("[BDSX] GetModuleFileNameW failed\r\n");
        return false;
    }

    // Extract directory including trailing backslash
    size_t lastSlash = 0;
    for (size_t i = 0; i < pathLen; ++i) {
        if (g_boot.exePath[i] == L'\\' || g_boot.exePath[i] == L'/') {
            lastSlash = i + 1;
        }
    }
    for (size_t i = 0; i < lastSlash && i + 1 < MAX_PATH; ++i) {
        g_boot.exeDir[i] = g_boot.exePath[i];
    }
    g_boot.exeDir[lastSlash] = L'\0';

    // Read only the 28-byte PdbCacheHeader from <exeDir>\pdbcache.bin using pure kernel32.
    wchar_t cachePath[MAX_PATH];
    join_wpath(cachePath, MAX_PATH, g_boot.exeDir, L"pdbcache.bin");

    HANDLE hFile = CreateFileW(cachePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        write_stderr_ascii("[BDSX] Cannot read pdbcache.bin\r\n");
        write_stderr_ascii("[BDSX] Failed to locate main entry\r\n");
        return false;
    }

    PdbCacheHeaderRaw hdr;
    zero_bytes(&hdr, sizeof(hdr));
    DWORD bytesRead = 0;
    BOOL readOk = ReadFile(hFile, &hdr, sizeof(hdr), &bytesRead, nullptr);
    CloseHandle(hFile);

    if (!readOk || bytesRead != sizeof(hdr)) {
        write_stderr_ascii("[BDSX] Truncated pdbcache.bin header\r\n");
        return false;
    }
    if (hdr.version != 1) {
        write_stderr_ascii("[BDSX] pdbcache.bin version mismatch (expected 1)\r\n");
        return false;
    }

    HMODULE exeMod = GetModuleHandleW(nullptr);
    uint32_t imgSize = get_image_size(exeMod);
    if (!exeMod || hdr.mainRva == 0 || (imgSize != 0 && hdr.mainRva + 12 > imgSize)) {
        write_stderr_ascii("[BDSX] Invalid mainRva in pdbcache.bin\r\n");
        return false;
    }

    copy_bytes(g_boot.expectedMd5, hdr.md5, 16);
    g_boot.mainRva = hdr.mainRva;
    uint8_t* mainPtr = reinterpret_cast<uint8_t*>(exeMod) + hdr.mainRva;
    g_boot.mainAddr = mainPtr;

    // Save the original 12 bytes of main()
    copy_bytes(g_boot.original12Bytes, mainPtr, 12);

    // Patch first 12 bytes of main() with: mov rax, imm64; jmp rax
    uint8_t patch[12];
    patch[0] = 0x48;
    patch[1] = 0xB8;
    uint64_t target = reinterpret_cast<uint64_t>(&bdsx_main_trampoline);
    copy_bytes(patch + 2, &target, 8);
    patch[10] = 0xFF;
    patch[11] = 0xE0;

    DWORD oldProt = 0;
    if (!VirtualProtect(mainPtr, 12, PAGE_EXECUTE_READWRITE, &oldProt)) {
        write_stderr_ascii("[BDSX] VirtualProtect failed on main\r\n");
        return false;
    }
    copy_bytes(mainPtr, patch, 12);
    DWORD ignoredProt = 0;
    VirtualProtect(mainPtr, 12, oldProt, &ignoredProt);
    FlushInstructionCache(GetCurrentProcess(), mainPtr, 12);

    g_boot_ready = 1;
    return true;
}

extern "C" BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID /*lpvReserved*/) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        if (!install_main_hook_in_dllmain()) {
            TerminateProcess(GetCurrentProcess(), static_cast<UINT>(-1));
            return FALSE;
        }
    }
    return TRUE;
}
