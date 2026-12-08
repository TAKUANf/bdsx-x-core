#pragma once

#include <windows.h>
#include <cstdint>

struct BdsxHostBootInfo {
    wchar_t exePath[MAX_PATH];
    wchar_t exeDir[MAX_PATH];
    uint8_t expectedMd5[16];
    uint32_t mainRva;
    void* mainAddr;
    uint8_t original12Bytes[12];
};

// Exported by bdsx_core.dll and invoked by VCRUNTIME140_1.dll's main trampoline
// AFTER Windows releases the loader lock.
extern "C" __declspec(dllexport) int bdsx_host_main(const BdsxHostBootInfo* boot);

namespace bdsx {

// Embedder entry & loop diagnostics (implemented in host/embedder.cpp — the ONLY file using node.h/v8.h)
int bdsx_embedder_start(int argc, char** argv) noexcept;
int bdsx_get_uv_run_max_depth() noexcept;
int bdsx_get_uv_run_current_depth() noexcept;
bool bdsx_did_env_cleanup_run() noexcept;

// Boot metadata populated by host_subsystems.cpp before starting Node
const BdsxHostBootInfo* host_get_boot_info() noexcept;
const char* host_get_md5_hex() noexcept;
int host_get_argc() noexcept;
char** host_get_argv() noexcept;

} // namespace bdsx
