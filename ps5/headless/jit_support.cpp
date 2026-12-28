// SPDX-License-Identifier: GPL-3.0-or-later
// What the frontend asks of a JIT whose guest cores share their compiled blocks. The core's JIT
// compiles per guest core and has no list to save or to compile ahead, so every request is refused.
#include <cstddef>

extern "C" {
bool eden_jit_shared = false;
void* eden_jit_list_open() { return nullptr; }
void eden_jit_list_close(void*) {}
int eden_jit_precompile(void*, unsigned long long) { return -1; }
std::size_t eden_jit_history(void*, unsigned long long*, std::size_t) { return 0; }
// The 64-bit fastmem window's list of demoted accesses, and its count of reused page checks: the
// core's JIT keeps neither. Defined here because the native packager has no import for them.
std::size_t eden_fastmem64_load_sites(const char*, unsigned long long, const unsigned char*) { return 0; }
std::size_t eden_fastmem64_save_sites(const char*, unsigned long long, unsigned long long, const unsigned char*) { return 0; }
unsigned long long eden_page_reuse_groups = 0;
}
