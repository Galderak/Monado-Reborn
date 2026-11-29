// [XCDE] T-FOLIAGE-NATIVE: the MPF grass instance loop of f_700065e9f0 (guest 0x7000660194..0x7000660a80), native.
//
// Per visible grass instance (32-byte records, 0x58 into each patch) the game fades it by camera distance, bends it
// away from the nearest "bender" point, tilts it to the ground normal, rotates it by an angle from a hash of the
// record's address and writes a 56-byte 3x4 instance matrix into one of 16 buckets (fully faded in: filled upwards,
// fading: filled downwards with the fade in the top byte of the last word). At Ultra grass (3x radius) that is
// ~35,000 instances a frame and half of the game's render thread as lifted code (Gaur Plain: ~3.6 ms a frame).
//
// This is an instruction-order transcription: the same IEEE single operations in the same order (fused where the
// guest fuses: FMLA / FMLS), the guest's own sinf / cosf (called once per distinct angle: the angle is one of 256
// values a call) and the same memory writes. The patch (games/xcde/patches.py) runs it at the loop entry and resumes
// at the loop exit; it falls back to the lifted loop when the FPCR is not in its plain mode or a precondition fails.
// XCDE_GRASS_NATIVE=0: off. XCDE_GRASS_NATIVE=check: compute into a write log, let the lifted loop run, then compare
// every logged write with what the game wrote ("[grass-native] check" lines).
#include "../hle.h"
#include "../simd.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <tmmintrin.h>

typedef union { float f[4]; uint32_t u[4]; uint64_t d[2]; uint8_t b[16]; __m128i m; } V;

// ---- guest memory: direct, or through a write log (check mode)
static int g_mode = -1;  // 0 off, 1 on, 2 check
static bool g_log;       // check mode, this call
typedef struct { uint64_t addr, val; uint8_t size; } LogW;
static LogW *g_lw;
static uint32_t g_nlw, g_caplw;
static uint32_t *g_hash;  // open addressing over g_lw indices + 1 (last write per address)
#define HBITS 21
#define HSIZE (1u << HBITS)
static bool g_overflow;

static uint32_t h_slot(uint64_t a) {
    uint64_t h = a * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> (64 - HBITS));
}
static LogW *log_find(uint64_t a) {
    for (uint32_t s = h_slot(a), n = 0; n < HSIZE; s = (s + 1) & (HSIZE - 1), n++) {
        uint32_t k = g_hash[s];
        if (!k) return NULL;
        if (g_lw[k - 1].addr == a) return &g_lw[k - 1];
    }
    return NULL;
}
static void log_write(uint64_t a, uint64_t v, uint8_t size) {
    LogW *w = log_find(a);
    if (w) { w->val = v; w->size = size; return; }
    if (g_nlw == g_caplw || g_nlw >= HSIZE / 2) { g_overflow = true; return; }
    g_lw[g_nlw] = (LogW){a, v, size};
    uint32_t s = h_slot(a);
    while (g_hash[s]) s = (s + 1) & (HSIZE - 1);
    g_hash[s] = ++g_nlw;
}
static inline uint64_t rd(uint64_t a, int size) {
    if (__builtin_expect(g_log, 0)) {
        LogW *w = log_find(a);
        if (w && w->size == size) return w->val;
    }
    switch (size) {
    case 2: { uint16_t v; memcpy(&v, (const void *)(uintptr_t)a, 2); return v; }
    case 4: { uint32_t v; memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
    default: { uint64_t v; memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
    }
}
static inline void wr(uint64_t a, uint64_t v, int size) {
    if (__builtin_expect(g_log, 0)) { log_write(a, v, (uint8_t)size); return; }
    switch (size) {
    case 2: { uint16_t x = (uint16_t)v; memcpy((void *)(uintptr_t)a, &x, 2); break; }
    case 4: { uint32_t x = (uint32_t)v; memcpy((void *)(uintptr_t)a, &x, 4); break; }
    default: memcpy((void *)(uintptr_t)a, &v, 8); break;
    }
}
#define R16(a) ((uint16_t)rd((a), 2))
#define R32(a) ((uint32_t)rd((a), 4))
#define R64(a) rd((a), 8)
#define W16(a, v) wr((a), (uint16_t)(v), 2)
#define W32(a, v) wr((a), (uint32_t)(v), 4)
#define W64(a, v) wr((a), (uint64_t)(v), 8)
static inline float RF(uint64_t a) { uint32_t u = R32(a); float f; memcpy(&f, &u, 4); return f; }
static inline void WF(uint64_t a, float f) { uint32_t u; memcpy(&u, &f, 4); W32(a, u); }
static inline float lane0(__uint128_t v) { float f; memcpy(&f, &v, 4); return f; }
static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

// ---- AArch64 vector helpers (the guest's lane semantics)
static inline V v_d(uint64_t lo) { V r = {0}; r.d[0] = lo; return r; }           // ldr d / fmov d: upper 64 zero
static inline V v_s(float f) { V r = {0}; r.f[0] = f; return r; }                 // scalar result: upper 96 zero
// tbl vD.8b, {vT.16b}, vI.8b as pshufb: an index of 16 or more gives 0 (mask byte 0x80), the upper 8 bytes are 0
static inline V tbl_mask(uint64_t idx) {
    V m;
    for (int i = 0; i < 8; i++) {
        unsigned k = (unsigned)(idx >> (8 * i)) & 0xff;
        m.b[i] = (uint8_t)(k < 16 ? k : 0x80);
        m.b[8 + i] = 0x80;
    }
    return m;
}
static inline V tbl(V t, V mask) { V r; r.m = _mm_shuffle_epi8(t.m, mask.m); return r; }
static inline V mul2(V a, V b) { V r = {0}; r.f[0] = a.f[0] * b.f[0]; r.f[1] = a.f[1] * b.f[1]; return r; }
static inline V add2(V a, V b) { V r = {0}; r.f[0] = a.f[0] + b.f[0]; r.f[1] = a.f[1] + b.f[1]; return r; }
static inline V sub2(V a, V b) { V r = {0}; r.f[0] = a.f[0] - b.f[0]; r.f[1] = a.f[1] - b.f[1]; return r; }
static inline V mul4(V a, V b) { V r; for (int i = 0; i < 4; i++) r.f[i] = a.f[i] * b.f[i]; return r; }
static inline V fmla4(V acc, V a, V b) { V r; for (int i = 0; i < 4; i++) r.f[i] = fmaf(a.f[i], b.f[i], acc.f[i]); return r; }
static inline V fmls4(V acc, V a, V b) { V r; for (int i = 0; i < 4; i++) r.f[i] = fmaf(-a.f[i], b.f[i], acc.f[i]); return r; }
static inline float faddp(V a) { return a.f[0] + a.f[1]; }
static inline V hi_from(V dst, V src) { dst.d[1] = src.d[0]; return dst; }        // mov vD.d[1], vS.d[0]
static inline int32_t fcvtzs(float f) {
    if (f != f) return 0;
    if (f >= 2147483648.0f) return INT32_MAX;
    if (f <= -2147483648.0f) return INT32_MIN;
    return (int32_t)f;
}

static float rd_f(uint64_t a) { float f; memcpy(&f, (const void *)(uintptr_t)a, 4); return f; }

// ---- the guest's sinf / cosf / sqrtf (GOT of main: the SDK's own implementations)
#define GOT_SINF 0x7000b7f3c0ull
#define GOT_COSF 0x7000b7f3c8ull
#define GOT_SQRTF 0x7000b7f3d0ull
static float guest_f1(Cpu *c, uint64_t sp, uint64_t got, float x) {
    uint64_t fn, saved_sp = c->sp;
    memcpy(&fn, (const void *)(uintptr_t)got, 8);
    V a = v_s(x);
    memcpy(&c->v[0], &a, 16);
    c->sp = sp;
    guest_call(c, fn);
    c->sp = saved_sp;
    return lane0(c->v[0]);
}
static float guest_sqrt(Cpu *c, uint64_t sp, float x) {  // fsqrt, then the library's sqrtf when the result is NaN
    float r = sqrtf(x);
    if (r != r) r = guest_f1(c, sp, GOT_SQRTF, x);
    return r;
}

typedef struct {
    float k_ea4, k_ea8, k_eac, k_d14;
    uint64_t k_cc98, k_be0, k_bf0;
    float s100, s104, s7c, s1c, s9, s11, s13, s15;
    uint64_t k70, kc0, k60, kb0, k38, k40, s20;
    V q50;
    uint64_t sp, x21, x22, x26, se8;
    V m_kb0, m_k_be0, m_kc0, m_k_bf0, m_k70, m_k60, m_k38, m_k40;  // tbl masks of the index vectors
    float sin_[256], cos_[256];
    uint32_t key[256];
    uint8_t have[256];
} St;

// Bend from the nearest bender within reach (guest 0x70006602e0.. / 0x70006603a8..): 0 when none.
static inline __attribute__((always_inline)) float bend(Cpu *c, St *s, V xy, float z) {
    uint64_t m = R64(s->x22 + 0x30);
    int64_t i = (int32_t)R32(m + 0x7270);
    uint64_t cnt = R64(m + (uint64_t)i * 0x70 + 0x71f0);
    if (!cnt || !(cnt << 4)) return 0.0f;
    uint64_t p = m + (uint64_t)i * 0x70 + 0x7190, end = p + (cnt << 4);
    for (; p != end; p += 0x10) {
        V b0 = v_d(R64(p));
        V d0 = sub2(b0, xy);
        d0 = mul2(d0, d0);
        V dz = v_d(0);             // fsub v2.2s [bz, 0] - [z, 0]; lane 1 cleared again by fmov w0, s2 / fmov d2, x0
        dz.f[0] = RF(p + 8) - z;
        dz = mul2(dz, dz);
        V sum = add2(d0, dz);
        float d2 = faddp(sum);
        if (d2 <= s->s13) {        // b.ls
            if (d2 <= s->k_ea4) return s->k_d14;
            float r = guest_sqrt(c, s->sp, d2);
            float t = r + s->k_ea8;
            t = t / s->k_eac;
            t = t + s->s13;
            return t * s->k_d14;
        }
    }
    return 0.0f;
}

// The instance matrix (guest 0x7000660504.. / 0x70006607d4..): writes words 0..0x2c of the record at rec (not 0x30).
static inline __attribute__((always_inline)) void matrix(Cpu *c, St *s, uint64_t rec, uint64_t inst, V xy, float yb, float scale, float angle, uint32_t zbits) {
    V v0 = {0};
    v0.f[0] = RF(inst + 0x10);
    v0.f[1] = RF(inst + 0x14);
    uint32_t cb = R32(inst + 0x18), uzb = R32(s->x26 + 8);
    V v2 = v_d(R64(s->x26));
    V v3 = v_d(cb);
    V v4 = mul2(v0, v2);
    V v1 = v_d(uzb);
    v1 = mul2(v3, v1);
    v1 = add2(v4, v1);
    float dot = faddp(v1);
    V a, n;  // a: [sp+0xa0] (stored before the angle), then the 4-lane vector at [sp+0x90]
    if (dot < s->s7c) {            // b.mi / not b.pl: no tilt
        a = v_d(s->k_cc98);
        n = hi_from(a, v_d(0));
    } else {
        V u = hi_from(v2, v_d(uzb));               // [ux, uy, uz, 0]
        V w = hi_from(v0, v_d(cb));                // [a, b, c, 0]
        V t3 = tbl(u, s->m_kb0), t5 = tbl(u, s->m_k_be0), t6 = tbl(w, s->m_kc0), t16 = tbl(w, s->m_k_bf0);
        t6 = mul2(t3, t6);
        t3 = mul2(t5, t16);
        t6 = hi_from(t6, t3);
        V u17 = tbl(u, s->m_kc0), u7 = tbl(u, s->m_k_bf0);
        V p3 = hi_from(u17, u7);
        V w18 = tbl(w, s->m_kb0), w4 = tbl(w, s->m_k_be0);
        V p2 = hi_from(w18, w4);
        float s0 = dot + s->s13;
        float s1 = s0 + s0;
        t6 = fmls4(t6, p3, p2);
        float q = guest_sqrt(c, s->sp, s1);
        float inv = s->s13 / q;
        a = v_d(0);
        a.f[0] = t6.f[0] * inv;
        a.f[1] = t6.f[1] * inv;
        V l = v_s(inv);
        l.f[1] = q;
        V h = v_d(0);
        h.u[0] = 0x3f000000u; h.u[1] = 0x3f000000u;
        h.f[0] = t6.f[2];
        V hv = mul2(l, h);
        n = hi_from(a, hv);
    }
    float half = angle * 0.5f;
    float sn, cs;
    {   // the guest's own sinf / cosf, once per distinct argument (keyed by its bits: 256 angles a call)
        uint32_t hb = fbits(half);
        unsigned slot = (hb ^ (hb >> 8) ^ (hb >> 16) ^ (hb >> 24)) & 255;
        if (s->have[slot] && s->key[slot] == hb) { sn = s->sin_[slot]; cs = s->cos_[slot]; }
        else {
            sn = guest_f1(c, s->sp, GOT_SINF, half);
            cs = guest_f1(c, s->sp, GOT_COSF, half);
            s->sin_[slot] = sn; s->cos_[slot] = cs; s->key[slot] = hb; s->have[slot] = 1;
        }
    }
    V vs = {0};                    // v1 = [0, sin, 0, cos]
    vs.f[1] = sn; vs.f[3] = cs;
    V v0s = {0};                   // v0 = [0, sin, 0, 0]
    v0s.f[1] = sn;
    V q7 = n;                      // [sp+0x90]
    V t5 = tbl(q7, s->m_k60);
    V t2 = tbl(vs, s->m_k70);
    V t3 = tbl(vs, s->m_kc0);
    V t4 = tbl(q7, s->m_k70);
    t2 = hi_from(t2, t2);
    t4 = mul2(v0s, t4);
    t5 = mul2(t3, t5);
    t4 = hi_from(t4, t5);
    V r = mul4(q7, t2);
    V k = s->q50;
    r = fmla4(r, k, t4);
    V t4b = tbl(q7, s->m_kc0);
    V a6 = a; a6 = hi_from(a6, a6);
    V t1 = tbl(vs, s->m_kb0);
    t4b = mul2(t1, t4b);
    t3 = hi_from(t3, t1);
    V t1b = tbl(q7, s->m_k38);
    V t5b = tbl(a6, s->m_k40);
    V t0 = mul2(v0s, t5b);
    t4b = hi_from(t4b, t0);
    V t0b = tbl(q7, s->m_kb0);
    t0b = hi_from(t0b, t1b);
    r = fmla4(r, k, t4b);
    r = fmls4(r, t3, t0b);
    // quaternion r -> scaled rotation (guest order of operations)
    float x2 = r.f[0] + r.f[0], y2 = r.f[1] + r.f[1], z2 = r.f[2] + r.f[2];
    float xx = x2 * r.f[0], xy_ = y2 * r.f[0], xz = z2 * r.f[0];
    float yy = y2 * r.f[1], yz = z2 * r.f[1], zz = z2 * r.f[2];
    float xw = x2 * r.f[3], yw = y2 * r.f[3], zw = z2 * r.f[3];
    float m0 = scale * (s->s13 - (yy + zz));
    float m1 = scale * (xy_ + zw);
    float m2 = scale * (xz - yw);
    float m4 = scale * (xy_ - zw);
    float m5 = scale * (s->s13 - (xx + zz));
    float m6 = scale * (yz + xw);
    float m8 = scale * (xz + yw);
    float m9 = scale * (yz - xw);
    float m10 = scale * (s->s13 - (xx + yy));
    WF(rec + 0x00, m0); WF(rec + 0x04, m1); WF(rec + 0x08, m2); WF(rec + 0x0c, xy.f[0]);
    WF(rec + 0x10, m4); WF(rec + 0x14, m5); WF(rec + 0x18, m6); WF(rec + 0x1c, yb);
    WF(rec + 0x20, m8); WF(rec + 0x24, m9); WF(rec + 0x28, m10); W32(rec + 0x2c, zbits);
}

static bool mode_init(void) {
    if (g_mode < 0) {
        const char *e = getenv("XCDE_GRASS_NATIVE");
        g_mode = !e ? 1 : !strcmp(e, "check") ? 2 : atoi(e) != 0;
        if (g_mode) rt_logf("[grass-native] %s (T-FOLIAGE-NATIVE)\n", g_mode == 2 ? "check mode" : "on");
    }
    return g_mode != 0;
}

static uint64_t g_calls, g_fallbacks;

static inline __attribute__((always_inline)) bool grass_impl(Cpu *c, uint64_t sp, uint64_t list) {
    if (!mode_init()) return false;
    if ((c->fpcr & FPCR_SLOW) || R64(sp + 0x48) != c->x[21]) { g_fallbacks++; return false; }
    g_log = g_mode == 2;
    if (g_log) {
        if (!g_lw) {
            g_caplw = HSIZE / 2;
            g_lw = malloc(sizeof *g_lw * g_caplw);
            g_hash = malloc(sizeof *g_hash * HSIZE);
            if (!g_lw || !g_hash) { g_log = false; return false; }
        }
        memset(g_hash, 0, sizeof *g_hash * HSIZE);
        g_nlw = 0;
        g_overflow = false;
    }
    St s;
    memset(s.have, 0, sizeof s.have);
    s.k_ea4 = rd_f(0x70009d3ea4ull); s.k_ea8 = rd_f(0x70009d3ea8ull); s.k_eac = rd_f(0x70009d3eacull);
    s.k_d14 = rd_f(0x70009d3d14ull);
    memcpy(&s.k_cc98, (const void *)(uintptr_t)0x70009cfc98ull, 8);
    memcpy(&s.k_be0, (const void *)(uintptr_t)0x70009cfbe0ull, 8);
    memcpy(&s.k_bf0, (const void *)(uintptr_t)0x70009cfbf0ull, 8);
    s.s100 = RF(sp + 0x100); s.s104 = RF(sp + 0x104); s.s7c = RF(sp + 0x7c); s.s1c = RF(sp + 0x1c);
    s.k70 = R64(sp + 0x70); s.kc0 = R64(sp + 0xc0); s.k60 = R64(sp + 0x60); s.kb0 = R64(sp + 0xb0);
    s.k38 = R64(sp + 0x38); s.k40 = R64(sp + 0x40); s.s20 = R64(sp + 0x20);
    memcpy(&s.q50, (const void *)(uintptr_t)(sp + 0x50), 16);
    s.s9 = lane0(c->v[9]); s.s11 = lane0(c->v[11]); s.s13 = lane0(c->v[13]); s.s15 = lane0(c->v[15]);
    s.sp = sp; s.x21 = c->x[21]; s.x22 = c->x[22]; s.x26 = c->x[26]; s.se8 = R64(sp + 0xe8);
    if (s.s20 != s.k_cc98) { g_log = false; g_fallbacks++; return false; }  // (the fading path's no-tilt vector)
    s.m_kb0 = tbl_mask(s.kb0); s.m_k_be0 = tbl_mask(s.k_be0); s.m_kc0 = tbl_mask(s.kc0); s.m_k_bf0 = tbl_mask(s.k_bf0);
    s.m_k70 = tbl_mask(s.k70); s.m_k60 = tbl_mask(s.k60); s.m_k38 = tbl_mask(s.k38); s.m_k40 = tbl_mask(s.k40);
    for (uint64_t node = list; node; node = R64(node + 0x18)) {
        uint32_t np = R32(node);
        if ((int32_t)np < 1) continue;
        for (uint64_t pi = 0; pi != (uint64_t)np; pi++) {
            uint64_t patch = R64(R64(node + 8) + pi * 8);
            uint32_t ninst = R16(patch);
            if (!ninst) continue;
            float pr = RF(patch + 0x10);
            float r2 = pr * pr;
            uint64_t inst = patch + 0x58;
            for (uint32_t k = 0; k != ninst; k++, inst += 0x20) {
                uint32_t w25 = (uint32_t)inst;
                uint32_t h = (uint32_t)((inst >> 8) & 0xffffff);
                h = h + (w25 >> 16);
                h = h + (w25 >> 24);
                uint32_t w20 = h & 0xf;
                float sf = s.s100 * (float)(int32_t)w20;
                int64_t x27 = (int16_t)R16(sp + 0x108 + w20 * 2);
                uint32_t a8 = (w25 + (w25 >> 1) + (w25 >> 2)) & 0xff;
                float s8 = sf + s.s13;
                float angle = (float)a8 * s.s9;
                // (when angle equals s14 the guest also calls sinf / cosf of s14 and drops the results)
                float scale = s8 - s.s104;
                V xy = v_d(R64(inst));
                float z = RF(inst + 8);
                V d0 = sub2(xy, v_d(R64(s.x22 + 0x50)));
                d0 = mul2(d0, d0);
                V dz = v_d(0);
                dz.f[0] = z - RF(s.x22 + 0x58);
                dz.f[1] = 0.0f;
                dz = mul2(dz, dz);
                float dist2 = faddp(add2(d0, dz));
                float fade = RF(inst + 0x1c);
                uint64_t g = R64(R64(0x7000b93ea8ull));
                float step = RF(g + 0x3840) * s.s15;
                uint32_t flag = R32(s.se8 + 0x9b0);
                bool in = s.s11 < dist2 && dist2 < r2;
                bool full = false;
                if (in) {
                    if (flag) full = true;
                    else {
                        fade = fade + step;
                        if (fade > s.s13) full = true;   // (not b.le: greater, ordered)
                    }
                } else {
                    if (flag) { W32(inst + 0x1c, 0); continue; }
                    fade = fade - step;
                    if (fade < 0.0f) { W32(inst + 0x1c, 0); continue; }   // (not b.pl)
                }
                bool asc = false;
                if (full) {
                    W32(inst + 0x1c, 0x3f800000u);
                    fade = s.s13;
                } else {
                    WF(inst + 0x1c, fade);
                    if (fade == 0.0f) continue;
                }
                // fully faded in and the patch fully shown: the upward bucket (b.lt at 0x70006602dc: unordered goes down)
                if (full || fade >= s.s13) asc = RF(patch + 0x20) >= s.s13;
                uint64_t rec;
                if (asc) {
                    uint64_t base = R64(sp + 0x288 + (uint64_t)w20 * 8);
                    uint32_t n = R16(sp + 0x248 + w20 * 2);
                    W16(sp + 0x248 + w20 * 2, n + 1);
                    rec = base + (uint64_t)n * 0x38;
                } else {
                    uint64_t p = R64(sp + 0x148 + (uint64_t)w20 * 8);
                    W64(sp + 0x148 + (uint64_t)w20 * 8, p - 0x38);
                    rec = p - 0x38;
                }
                float yb = xy.f[1] + bend(c, &s, xy, z);
                uint32_t zbits = R32(inst + 8);
                matrix(c, &s, rec, inst, xy, yb, scale, angle, zbits);
                if (asc) {
                    W32(rec + 0x30, R32(inst + 0xc));
                    uint64_t a0 = R64(s.x21);
                    W16(a0 + (uint64_t)x27 * 2, R16(a0 + (uint64_t)x27 * 2) + 1);
                } else {
                    float al = fade * s.s1c;
                    float a3 = al * RF(patch + 0x20);
                    uint32_t w9 = (uint32_t)fcvtzs(a3);
                    uint32_t w8 = R32(inst + 0xc);
                    w8 = (w8 & 0x00ffffffu) | ((w9 & 0xffu) << 24);
                    W32(rec + 0x30, w8);
                    uint64_t a18 = R64(s.x21 + 0x18), a10 = R64(s.x21 + 0x10);
                    W32(a18 + (uint64_t)x27 * 4, R32(a18 + (uint64_t)x27 * 4) - 0x38);
                    W16(a10 + (uint64_t)x27 * 2, R16(a10 + (uint64_t)x27 * 2) + 1);
                    W32(sp + 0x30, 1);
                }
            }
        }
    }
    // (x21 stays: the guest reloads it from [sp+0x48], which equals it; s14 / s15 / v9 / v11 end as they began)
    g_calls++;
    if (g_log) { g_log = false; return false; }  // check: the lifted loop runs now; xcde_grass_check compares after it
    return true;
}

// The guest's FMLA / FMLS are fused: fmaf. Without the FMA instruction (the x86-64-v2 baseline) fmaf is a library
// call, ~10 % of the loop; with it, one instruction. Same results either way (both round once).
__attribute__((target("fma"))) static bool grass_fma(Cpu *c, uint64_t sp, uint64_t list) { return grass_impl(c, sp, list); }
static bool grass_base(Cpu *c, uint64_t sp, uint64_t list) { return grass_impl(c, sp, list); }

// sp: the guest frame (sp_ of f_700065e9f0); list: x11 at 0x7000660194. true: done, resume at 0x7000660a84.
bool xcde_grass_build(Cpu *c, uint64_t sp, uint64_t list) {
    static int fma = -1;
    if (fma < 0) {
        __builtin_cpu_init();
        fma = __builtin_cpu_supports("fma") ? 1 : 0;
        rt_logf("[grass-native] fused multiply-add: %s\n", fma ? "FMA instruction" : "library fmaf");
    }
    return fma ? grass_fma(c, sp, list) : grass_base(c, sp, list);
}

// At 0x7000660a84 (both paths): in check mode, compare the logged writes with what the lifted loop wrote.
void xcde_grass_check(Cpu *c, uint64_t sp) {
    (void)c; (void)sp;
    if (g_mode != 2 || !g_nlw) return;
    static uint64_t checks, bad_calls;
    uint64_t bad = 0;
    for (uint32_t i = 0; i < g_nlw; i++) {
        uint64_t m = 0;
        memcpy(&m, (const void *)(uintptr_t)g_lw[i].addr, g_lw[i].size);
        if (m != g_lw[i].val) {
            if (bad < 8 && bad_calls < 4)
                rt_logf("[grass-native] check: %llx (%u bytes) native %llx game %llx\n", (unsigned long long)g_lw[i].addr,
                        g_lw[i].size, (unsigned long long)g_lw[i].val, (unsigned long long)m);
            bad++;
        }
    }
    checks++;
    if (bad) bad_calls++;
    if (bad || (checks & (checks - 1)) == 0)
        rt_logf("[grass-native] check %llu: %u writes, %llu differ%s (%llu calls with differences so far)\n",
                (unsigned long long)checks, g_nlw, (unsigned long long)bad, g_overflow ? ", log overflowed" : "",
                (unsigned long long)bad_calls);
    g_nlw = 0;
}
