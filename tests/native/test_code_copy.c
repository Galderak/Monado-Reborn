// [XCDE] runtime/nvn/code_copy.h: a registered shader copy is long enough for exec.c's replacement matchers, which
// hash 0x200 bytes from 0x30 (a short copy was read past its end: a crash at boot).
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../runtime/nvn/code_copy.h"

// exec.c's matchers: FNV-1a over 0x200 bytes from 0x30
static uint64_t head_hash(const uint8_t *code) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < 0x200; i++) { h ^= code[0x30 + i]; h *= 0x100000001b3ull; }
    return h;
}

int main(void) {
    // sizes: short copies grow to the matchers' end, long ones stay
    assert(nvn_code_copy_size(0x80) == NVN_CODE_HEAD_END);
    assert(nvn_code_copy_size(NVN_CODE_HEAD_END - 8) == NVN_CODE_HEAD_END);
    assert(nvn_code_copy_size(NVN_CODE_HEAD_END) == NVN_CODE_HEAD_END);
    assert(nvn_code_copy_size(0x1000) == 0x1000);
    assert(NVN_CODE_HEAD_END >= 0x30 + 0x200);

    // a 0x80-byte shader: its copy is the code, then zeros up to the matchers' end, whatever followed the code
    uint8_t src[0x300];
    for (size_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)(0xA5 ^ i);
    size_t n = nvn_code_copy_size(0x80);
    uint8_t *a = malloc(n), *b = malloc(n);
    assert(a && b);
    nvn_code_copy_fill(a, src, 0x80);
    for (size_t i = 0; i < 0x80; i++) assert(a[i] == src[i]);
    for (size_t i = 0x80; i < n; i++) assert(a[i] == 0);
    // the hash of the whole matched range is in the copy and does not depend on the bytes after the code
    for (size_t i = 0x80; i < sizeof src; i++) src[i] = (uint8_t)~src[i];
    nvn_code_copy_fill(b, src, 0x80);
    assert(head_hash(a) == head_hash(b));

    // a long shader is copied as is
    uint8_t *c = malloc(nvn_code_copy_size(0x300));
    assert(c);
    nvn_code_copy_fill(c, src, 0x300);
    for (size_t i = 0; i < 0x300; i++) assert(c[i] == src[i]);
    free(a); free(b); free(c);

    puts("code copy: short copies padded to the matchers' range, long ones as is");
    return 0;
}
