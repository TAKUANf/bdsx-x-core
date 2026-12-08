#pragma once

#include "bdsx_core.h"

namespace bdsx {

// Native C bridge functions called directly by asmcode.asm
extern "C" {
void* bdsx_pointer_js2class(uint64_t handle) noexcept;
uint32_t bdsx_js_number_to_int(uint64_t handle, int32_t* out_val) noexcept;
uint32_t bdsx_js_call_function(uint64_t func_handle, const uint64_t* args, uint16_t argc, uint64_t* result_handle) noexcept;
uint32_t bdsx_js_construct_object(uint64_t ctor_handle, const uint64_t* args, uint16_t argc, uint64_t* result_handle) noexcept;
uint32_t bdsx_js_get_and_clear_exception(uint64_t* out_exception_handle) noexcept;
uint32_t bdsx_call_js_function(uint64_t func_handle, void* stackptr) noexcept;
}

} // namespace bdsx
