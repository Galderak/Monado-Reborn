// T-STG-RENAME: the translator proves where a vertex program's global-memory stores land (ShaderInfo.vstore_*). The
// palette-writer shape (storage buffer slot 0 + gl_VertexIndex * 48 + 0 / 16, 128-bit stores, the address built with
// XMAD / XMAD.PSL, IADD.CC / IADD.X over c[0][0x110], copied through a MOV) must be proven with the exact byte range;
// anything the executor could get wrong with it - mixed slots, a load, an address not from the vertex index, a
// clobbered or predicated part of the address - must not be. Programs are synthesized from field encoders (no game
// shaders).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
// [XCDE] T275: runtime/log.c is not linked into this focused test.
void rt_logf(const char *fmt, ...) { (void)fmt; }

#include "../../runtime/nvn/maxwell/shader.h"

ShaderInfo *maxwell_translate(const uint8_t *blob, size_t max_size, int stage, const ShaderKey *key);

static int fails;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

#define RZ 255
#define PT (7ull << 16)
#define EXIT_W 0xe30000000007000full
#define NOP_W 0x50b0000000070f00ull

static uint64_t ald(int d, int addr) { return 0xefd8000000000000ull | ((uint64_t)addr << 20) | ((uint64_t)RZ << 8) | PT | (uint64_t)d; }
static uint64_t xmad_lo(int d, int a, int imm) {
    return 0x3600000000000000ull | ((uint64_t)RZ << 39) | ((uint64_t)imm << 20) | ((uint64_t)a << 8) | PT | (uint64_t)d;
}
static uint64_t xmad_psl(int d, int a, int imm, int c) {
    return 0x3600000000000000ull | (1ull << 53) | (1ull << 36) | ((uint64_t)c << 39) | ((uint64_t)imm << 20) | ((uint64_t)a << 8) |
           PT | (uint64_t)d;
}
static uint64_t iadd_cb(int d, int a, int off, int x, int cc) {  // IADD Rd, Ra, c[0][off] (.X, .CC)
    return 0x4c10000000000000ull | ((uint64_t)cc << 47) | ((uint64_t)x << 43) | ((uint64_t)(off / 4) << 20) | ((uint64_t)a << 8) |
           PT | (uint64_t)d;
}
static uint64_t iadd32i(int d, int a, uint32_t imm) { return 0x1c00000000000000ull | ((uint64_t)imm << 20) | ((uint64_t)a << 8) | PT | (uint64_t)d; }
static uint64_t mov(int d, int b) { return 0x5c98000000000000ull | (0xFull << 39) | ((uint64_t)b << 20) | PT | (uint64_t)d; }
static uint64_t fmul(int d, int a, int b) { return 0x5c68000000000000ull | ((uint64_t)b << 20) | ((uint64_t)a << 8) | PT | (uint64_t)d; }
static uint64_t stg128(int a, int d, int off) {
    return 0xeed8000000000000ull | (6ull << 48) | (1ull << 45) | ((uint64_t)(off & 0xFFFFFF) << 20) | ((uint64_t)a << 8) | PT | (uint64_t)d;
}
static uint64_t ldg32(int d, int a) { return 0xeed0000000000000ull | (4ull << 48) | (1ull << 45) | ((uint64_t)a << 8) | PT | (uint64_t)d; }
static uint64_t pred_p0(uint64_t w) { return w & ~(0xFull << 16); }  // (guard: @P0)

static uint64_t bra(int rel) { return 0xe240000000000000ull | ((uint64_t)(rel & 0xFFFFFF) << 20) | PT | 0xFull; }

// lays the instructions out with a scheduling word before every three, then EXIT (and the self-branch padding the
// game's programs end with when pad is set: BRA -16, over the scheduling word)
static ShaderInfo *translate_pad(const uint64_t *insts, int n, int pad) {
    static uint8_t blob[0x80 + 8 * 256];
    memset(blob, 0, sizeof blob);
    uint64_t *code = (uint64_t *)(blob + 0x80);
    int at = 0;
    for (int i = 0; i < n; i++) {
        if (at % 4 == 0) code[at++] = 0;
        code[at++] = insts[i];
    }
    if (at % 4 == 0) code[at++] = 0;
    code[at++] = EXIT_W;
    if (pad) {
        while (at % 4 != 3) code[at++] = NOP_W;
        code[at++] = 0;  // (scheduling word)
        code[at++] = bra(-16);
    }
    while (at % 4) code[at++] = NOP_W;
    ShaderKey key;
    memset(&key, 0, sizeof key);
    key.glsl = 1;
    return maxwell_translate(blob, 0x80 + 8 * (size_t)at, STAGE_VERTEX, &key);
}

#define T(arr) translate_pad(arr, (int)(sizeof arr / sizeof arr[0]), 0)
#define TP(arr) translate_pad(arr, (int)(sizeof arr / sizeof arr[0]), 1)

int main(void) {
    {   // the same with the self-branch padding after EXIT (the translator sees a branch): still proven
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0), stg128(16, 8, 0x20),
        };
        ShaderInfo *s = TP(p);
        CHECK(s && s->msl && s->vstore_k == 0x30 && s->vstore_slot == 0 && s->vstore_lo == 0x20 && s->vstore_hi == 0x30);
    }
    {   // a branch before the end: not proven
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12), bra(8),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0), stg128(16, 8, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->vstore_k == 0);
    }
    {   // the palette writer's shape: two 128-bit stores at +0 and +0x10 of slot 0 + VertexIndex * 0x30
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0),
            fmul(15, 1, 2), iadd32i(0, 12, 0x10),
            iadd_cb(12, 0, 0x110, 0, 1), fmul(20, 3, 4), iadd_cb(15, RZ, 0x114, 1, 0), mov(13, 15),
            stg128(16, 8, 0), stg128(12, 4, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->uses_gmem_store && !s->uses_gmem_load);
        CHECK(s && s->vstore_k == 0x30 && s->vstore_slot == 0 && s->vstore_lo == 0 && s->vstore_hi == 0x20);
    }
    {   // slot 1 (c[0][0x120]) and a store offset: range +0x10 .. +0x20 of slot 1
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x120, 0, 1), iadd_cb(17, RZ, 0x124, 1, 0), stg128(16, 8, 0x10),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->vstore_k == 0x30 && s->vstore_slot == 1 && s->vstore_lo == 0x10 && s->vstore_hi == 0x20);
    }
    {   // two slots in one program: not proven
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0), stg128(16, 8, 0),
            iadd_cb(20, 12, 0x120, 0, 1), iadd_cb(21, RZ, 0x124, 1, 0), stg128(20, 8, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->vstore_k == 0);
    }
    {   // a load anywhere: not analysed
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0), ldg32(2, 16), stg128(16, 8, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->uses_gmem_load && s->vstore_k == 0);
    }
    {   // the address is the buffer's base, not from the vertex index
        uint64_t p[] = { iadd_cb(16, RZ, 0x110, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0), stg128(16, 8, 0) };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->vstore_k == 0);
    }
    {   // the high word clobbered after the copy
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(15, RZ, 0x114, 1, 0), mov(17, 15), fmul(17, 1, 2), stg128(16, 8, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->vstore_k == 0);
    }
    {   // a predicated half of the address
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x110, 0, 1), pred_p0(iadd_cb(17, RZ, 0x114, 1, 0)), stg128(16, 8, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->vstore_k == 0);
    }
    {   // the carry of another add between the low and the high word
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30), xmad_psl(12, 17, 0x30, 12),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(20, 3, 0x200, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0), stg128(16, 8, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->vstore_k == 0);
    }
    {   // only half of the multiply (XMAD without its .PSL part)
        uint64_t p[] = {
            ald(17, 0x2FC), xmad_lo(12, 17, 0x30),
            iadd_cb(16, 12, 0x110, 0, 1), iadd_cb(17, RZ, 0x114, 1, 0), stg128(16, 8, 0),
        };
        ShaderInfo *s = T(p);
        CHECK(s && s->msl && s->vstore_k == 0);
    }
    printf(fails ? "test_translate_vstore: %d failures\n" : "test_translate_vstore: OK\n", fails);
    return fails != 0;
}
