// [XCDE] The copy of a shader blob taken at registration (objects.c code_snapshot, T240) holds the code up to its
// constants, which for a small shader is as little as 0x80 bytes. exec.c's replacement matchers (bloom prefilter and
// tent, GTAO, character light, TMAA) hash 0x200 bytes from 0x30 of it, which read past a short copy - into whatever
// followed it, or off the end of the heap: a crash at boot when the copy ended at a page (2026-11-27, twice in play,
// "read of address ...000" at frame 7). A copy is now at least NVN_CODE_HEAD_END bytes, zeros after the code: a short
// shader hashes as its code and zeros, the same every run, and matches none of the replaced ones.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define NVN_CODE_HEAD_END 0x230  // (0x30 header + the 0x200 bytes the matchers hash)

// the size to allocate for a copy of len bytes of code
static inline size_t nvn_code_copy_size(size_t len) { return len < NVN_CODE_HEAD_END ? NVN_CODE_HEAD_END : len; }

// fill a copy of nvn_code_copy_size(len) bytes: the code, then zeros
static inline void nvn_code_copy_fill(uint8_t *dst, const void *code, size_t len) {
    memcpy(dst, code, len);
    size_t n = nvn_code_copy_size(len);
    if (n > len) memset(dst + len, 0, n - len);
}
