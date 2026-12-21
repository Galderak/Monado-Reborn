// XCDE G-buffer material provenance. Analyse the translator's scalar GLSL once per
// program, then resolve constants and texture handles anew on every captured draw.
#pragma once
#include "rt_common.h"
#include <stdio.h>

typedef enum { RT_SRC_NONE, RT_SRC_IMMEDIATE, RT_SRC_CB, RT_SRC_SAMPLE } RtSourceKind;
typedef struct {
    uint32_t bits; // literal bits, byte offset or one-based texture index
    uint8_t kind, channel, buffer;
} RtSource;

typedef struct {
    RtSource metal, smooth, threshold, opacity, alpha, color[3];
    uint8_t albedo, normal;          // one-based exact single-source ShaderInfo indices (0 if layered/unresolved)
    uint8_t albedo_fallback, normal_fallback; // first RGB/RG contributor for unseen multi-layer shaders
    bool ready, gbuffer, opacity_lt, foliage_mask, grass_mask;
} RtMaterialPlan;

typedef struct {
    uint64_t lanes[4]; // texture dependency set for each sampled component
    RtSource direct;
} RtMaterialReg;

static inline uint8_t rt_single_slot(uint64_t set) {
    return set && !(set & (set - 1)) ? (uint8_t)(__builtin_ctzll(set) + 1) : 0;
}

static inline RtSource rt_material_constant(unsigned cb, unsigned row, unsigned lane) {
    if ((cb != 1 && cb != 3 && cb != 4 && cb != 5) || row >= 4096 || lane >= 4)
        return (RtSource){0};
    return (RtSource){.kind = RT_SRC_CB, .bits = row * 16 + lane * 4, .buffer = (uint8_t)cb};
}

static inline bool rt_material_float_cb(RtSource src, const void *cb1, size_t size1,
                                        const void *cb3, size_t size3,
                                        const void *cb4, size_t size4,
                                        const void *cb5, size_t size5, float *out) {
    float f;
    if (src.kind == RT_SRC_IMMEDIATE)
        memcpy(&f, &src.bits, sizeof f);
    else if (src.kind == RT_SRC_CB) {
        const void *data = src.buffer == 1 ? cb1 : src.buffer == 3 ? cb3 : src.buffer == 4 ? cb4 : cb5;
        size_t bytes = src.buffer == 1 ? size1 : src.buffer == 3 ? size3 : src.buffer == 4 ? size4 : size5;
        if (!data || bytes < sizeof f || src.bits > bytes - sizeof f)
            return false;
        memcpy(&f, (const uint8_t *)data + src.bits, sizeof f);
    } else
        return false;
    if (!isfinite(f))
        return false;
    *out = f;
    return true;
}

static inline bool rt_material_float(RtSource src, const void *cb1, size_t size1, const void *cb4, size_t size4,
                                     float *out) {
    return rt_material_float_cb(src, cb1, size1, NULL, 0, cb4, size4, NULL, 0, out);
}

static inline RtSource rt_unique_sample(const RtMaterialReg *v) {
    RtSource result = {0};
    for (unsigned c = 0; c < 4; ++c) {
        if (!v->lanes[c])
            continue;
        unsigned slot = rt_single_slot(v->lanes[c]);
        if (!slot || result.kind)
            return (RtSource){0};
        result = (RtSource){.kind = RT_SRC_SAMPLE, .channel = (uint8_t)c, .bits = slot};
    }
    return result;
}

// Track direct scalar values separately from dependencies. E.g. a texture used
// in a blend is not equivalent to the result of that blend.
static inline RtMaterialReg rt_material_rhs(const char *rhs, const RtMaterialReg *regs, unsigned slot) {
    RtMaterialReg v = {0};
    unsigned a, b, c;
    int end = 0;
    if (sscanf(rhs, "as_u(t[%u]);%n", &a, &end) == 1 && end && a < 4 && slot) {
        v.lanes[a] = UINT64_C(1) << (slot - 1);
        v.direct = (RtSource){.kind = RT_SRC_SAMPLE, .bits = slot, .channel = (uint8_t)a};
    } else if (sscanf(rhs, "cb%u[%u][%u];%n", &a, &b, &c, &end) == 3 && end) {
        v.direct = rt_material_constant(a, b, c);
    } else if (sscanf(rhs, "r%u;%n", &a, &end) == 1 && end && a < 256) {
        return regs[a];
    } else if (sscanf(rhs, "%xu;%n", &a, &end) == 1 && end) {
        v.direct = (RtSource){.kind = RT_SRC_IMMEDIATE, .bits = a};
    } else {
        for (const char *q = rhs; *q; ++q) {
            if (*q != 'r' || !isdigit((unsigned char)q[1]))
                continue;
            unsigned long i = strtoul(q + 1, NULL, 10);
            if (i < 256)
                for (unsigned j = 0; j < 4; ++j)
                    v.lanes[j] |= regs[i].lanes[j];
        }
    }
    return v;
}

static inline const char *rt_skip_ws_comments(const char *t) {
    while (t && *t) {
        t += strspn(t, " \t\r\n");
        if (t[0] == '/' && t[1] == '/') {
            const char *e = strchr(t, '\n');
            t = e ? e + 1 : t + strlen(t);
            continue;
        }
        break;
    }
    return t;
}

// These passes run before deferred lighting, but do not describe additional
// world surfaces. Keep the prepass opacity hook independent of this filter.
static inline bool rt_auxiliary_pass(uint64_t vs, uint64_t fs, unsigned vertices) {
    // Clip-space lighting and clear triangles pass a0 straight to gl_Position.
    if (vertices == 3 && (vs == 0xc648ca0620a78aceull || vs == 0xd7462b654cb5a163ull)) return true;
    if (vertices == 3 && (fs == 0x2344a67e71710689ull || fs == 0x7ab4184d6965feb0ull ||
                          fs == 0x13700128b75bf854ull || fs == 0x81b3228d49f528acull ||
                          fs == 0x17f15e8f3855a5b0ull)) return true;
    // Projected mask: output is (0, 0, CB3.x, sampled red), not surface RGB.
    if (vs == 0x8fccad58a4165305ull && fs == 0x569febf0b74b511eull) return true;
    // Skinning depth/dither variants. Their fragment programs have no color
    // output or encode only view depth. The actual shaded pass owns the pose.
    return (vs == 0xc03d6fbd7b8ee222ull && fs == 0xd11a4f9fa3e6a110ull) ||
           (vs == 0xa1fcdb99c5f674dcull && fs == 0x628c5247af3edb9cull) ||
           ((vs == 0x553a0cbb97f62c64ull || vs == 0xc5308281736d7257ull) && fs == 0x66b755258a8f8072ull) ||
           ((vs == 0x3b7e1a07196c1e46ull || vs == 0x58883f6ce854b199ull) && fs == 0x22546a71fccbb401ull);
}

static inline RtMaterialPlan rt_material_plan(const char *glsl) {
    RtMaterialPlan p = {.ready = true};
    const char *q = glsl ? strstr(glsl, "void main() {") : NULL;
    if (!q)
        return p;
    RtMaterialReg r[256] = {0}, out[3][4] = {0};
    struct {
        RtSource sample, thresh;
        bool valid, is_lt;
    } pred[8] = {0};
    RtSource pend_sample = {0}, pend_thresh = {0};
    bool pend_valid = false, pend_lt = false;
    unsigned slot = 0;
    while (*q) {
        const char *nl = strchr(q, '\n');
        size_t len = nl ? (size_t)(nl - q) : strlen(q);
        char line[1024];
        if (len >= sizeof line)
            return (RtMaterialPlan){.ready = true};
        memcpy(line, q, len);
        line[len] = 0;
        q += len + (nl != NULL);
        const char *s = line + strspn(line, " \t");
        if (s[0] == '/' && s[1] == '/')
            continue;
        unsigned a, b, c, d, pi;
        char op[4] = {0};
        int n = 0;
        if (!strncmp(s, "{ vec4 t =", 10)) {
            slot = sscanf(s, "{ vec4 t = texture(t%u,%n", &a, &n) == 1 && n && a < 64 ? a + 1 : 0;
        } else if (sscanf(s, "r%u = %n", &a, &n) == 1 && n && a < 256) {
            r[a] = rt_material_rhs(s + n, r, slot);
        } else if (sscanf(s, "c%u[%u] = as_f(r%u);%n", &a, &b, &c, &n) == 3 && n && a < 3 && b < 4 && c < 256) {
            out[a][b] = r[c];
            if (a == 1 && b == 3) {
                p.gbuffer = true;
                if (r[c].direct.kind == RT_SRC_IMMEDIATE && r[c].direct.bits == 0x3c06ed53u)
                    p.foliage_mask = true;
                if (r[c].direct.kind == RT_SRC_IMMEDIATE && r[c].direct.bits == 0x3f019b35u)
                    p.grass_mask = true;
            }
        } else if (strstr(s, "uint64_t(0x00000080u)")) {
            // XCDE dynamic grass/foliage shaders compute c1[3] = ((cb4[0][3] & 0xF) + 0x80) / 255.
            p.grass_mask = true;
        } else if (sscanf(s, "{ bool cmp = (as_f(r%u) %2[<=>] as_f(cb%u[%u][%u])); bool pp = true;%n",
                          &a, op, &b, &c, &d, &n) == 5 &&
                   n && a < 256 && (!strcmp(op, "<=") || !strcmp(op, "<"))) {
            pend_sample = rt_unique_sample(&r[a]);
            pend_thresh = rt_material_constant(b, c, d);
            pend_lt = (op[1] == 0);
            pend_valid = (pend_sample.kind == RT_SRC_SAMPLE && pend_thresh.kind != RT_SRC_NONE);
        } else if (sscanf(s, "p%u = cmp && pp;%n", &pi, &n) == 1 && n && pi < 8) {
            pred[pi].sample = pend_sample;
            pred[pi].thresh = pend_thresh;
            pred[pi].is_lt = pend_lt;
            pred[pi].valid = pend_valid;
            pend_valid = false;
        } else if (sscanf(s, "p%u =%n", &pi, &n) == 1 && n && pi < 8) {
            pred[pi].valid = false;
            pend_valid = false;
        } else if (sscanf(s, "if (p%u) {%n", &pi, &n) == 1 && n && pi < 8 && pred[pi].valid) {
            const char *t = rt_skip_ws_comments(s + n);
            if (!*t) t = rt_skip_ws_comments(q);
            if (t && !strncmp(t, "discard;", 8)) {
                p.opacity = pred[pi].sample;
                p.threshold = pred[pi].thresh;
                p.opacity_lt = pred[pi].is_lt;
            }
        } else if (sscanf(s, "if (!p%u) {%n", &pi, &n) == 1 && n && pi < 8 && pred[pi].valid) {
            // Early-exit discard form (single-line or multi-line):
            //   if (!p0) { break; } discard;
            //   if (!p0) {\n  break;\n}\n  discard;
            //   if (!p0) { exit_now = true; break; } discard;
            const char *t = rt_skip_ws_comments(s + n);
            if (!*t) t = rt_skip_ws_comments(q);
            if (t && !strncmp(t, "exit_now = true;", 16)) t = rt_skip_ws_comments(t + 16);
            if (t && !strncmp(t, "break;", 6)) {
                t = rt_skip_ws_comments(t + 6);
                if (t && *t == '}') {
                    t = rt_skip_ws_comments(t + 1);
                    if (t && !strncmp(t, "discard;", 8)) {
                        p.opacity = pred[pi].sample;
                        p.threshold = pred[pi].thresh;
                        p.opacity_lt = pred[pi].is_lt;
                    }
                }
            }
        } else if (!strncmp(s, "{ bool cmp =", 12)) {
            pend_valid = false;
        }
    }
    if (!p.gbuffer)
        return p;
    // XCDE MRT0.rgb = base color, MRT1.rg = metal/smoothness, MRT2.rg = encoded normal.
    // Accept a single RGB source only. Layered shaders stay on the raster fallback.
    uint64_t rgb = UINT64_MAX, any_rgb = 0;
    for (unsigned i = 0; i < 3; ++i) {
        rgb &= out[0][i].lanes[i];
        any_rgb |= out[0][i].lanes[i];
        p.color[i] = out[0][i].direct;
    }
    p.albedo = rt_single_slot(rgb);
    p.albedo_fallback = rgb ? (uint8_t)(__builtin_ctzll(rgb) + 1) : (any_rgb ? (uint8_t)(__builtin_ctzll(any_rgb) + 1) : 0);
    uint64_t nrm = (out[2][0].lanes[0] | out[2][1].lanes[0]) & (out[2][0].lanes[1] | out[2][1].lanes[1]);
    p.normal = rt_single_slot(nrm);
    p.normal_fallback = nrm ? (uint8_t)(__builtin_ctzll(nrm) + 1) : 0;
    p.alpha = out[0][3].direct;
    p.metal = out[1][0].direct;
    p.smooth = out[1][1].direct;
    return p;
}

// Layered XCDE programs verified against both translated stages. All indices
// are one-based ShaderInfo slots. An unrecognized pair cannot use these layouts.
typedef struct {
    const void *ptr;
    size_t size;
} RtCbView;
typedef struct {
    RtLayer layer;
    unsigned base, detail, mask, properties, extra[6];
} RtLayerBindings;

static inline bool rt_material_read(RtCbView cb, unsigned start, unsigned count, float *out) {
    if (!cb.ptr || cb.size / sizeof(float) < start + count)
        return false;
    memcpy(out, (const uint8_t *)cb.ptr + start * sizeof(float), count * sizeof(float));
    for (unsigned i = 0; i < count; ++i)
        if (!isfinite(out[i]))
            return false;
    return true;
}

static inline RtLayerBindings rt_layer_bindings(uint64_t vs, uint64_t fs, unsigned stride, RtCbView v3, RtCbView v4,
                                                RtCbView v5, RtCbView f4) {
    RtLayerBindings b = {0};
    RtLayer *l = &b.layer;
    float f[36], scale[2];
    if (vs == 0xdb75688f5366d5e7ull && stride == 32) {
        if (!rt_material_read(v4, 0, 2, l->uv_scale))
            return b;
        if (fs == 0x93f9e4adf7d7c78bull || fs == 0x50b20406f89508bfull) {
            if (!rt_material_read(f4, 0, 12, f) || !rt_material_read(v3, 89, 2, scale) ||
                !rt_material_read(v5, 8, 4, l->plane))
                return b;
            // v5.z is the transformed vertex projected onto CB5 row 2,
            // then offset and scaled by the vertex shader's CB3[22].yz.
            l->plane[3] -= scale[0];
            for (unsigned i = 0; i < 4; i++)
                l->plane[i] *= scale[1];
            for (unsigned i = 0; i < 2; i++)
                l->uv_scale[i] *= f[11];
            memcpy(l->params, f + 8, 3 * sizeof(float));
            l->mode = RT_LAYER_HEIGHT;
            l->gray = f[5];
            b.base = 4;
            b.detail = 5;
        } else if (fs == 0x1bb613a2e032c095ull) {
            if (!rt_material_read(f4, 0, 5, f))
                return b;
            l->mode = RT_LAYER_OVERLAY;
            l->gray = f[4];
            l->params[0] = f[2];
            b.base = 2;
            b.detail = 3;
        }
    } else if (vs == 0x7960fbaf029f984eull && fs == 0xb1d8b27e1cd6a6ceull && stride == 32) {
        if (!rt_material_read(v4, 2, 4, l->uv_scale) || !rt_material_read(f4, 0, 8, f))
            return b;
        l->mode = RT_LAYER_MASK;
        l->gray = f[7];
        l->params[0] = f[0];
        l->params[1] = f[1];
        b.base = 5;
        b.detail = 4;
        b.mask = 3;
        b.properties = 6;
    } else if (vs == 0x2c38457d6866d5e7ull && fs == 0x44440d8faeda8d77ull && stride == 32) {
        if (!rt_material_read(v4, 0, 2, l->uv_scale) || !rt_material_read(f4, 0, 8, f))
            return b;
        l->mode = RT_LAYER_PAINT;
        l->gray = f[7];
        l->params[0] = f[4];
        l->params[1] = f[5];
        l->params[2] = f[2];
        b.base = 5;
        b.detail = 4;
        b.mask = 3;
        b.properties = 7;
    } else if (vs == 0xa150793e3b4c1446ull && fs == 0x269d5e05547c5576ull && stride == 44) {
        if (!rt_material_read(v4, 4, 2, l->uv_scale) || !rt_material_read(f4, 0, 15, f))
            return b;
        l->mode = RT_LAYER_ADD;
        l->gray = f[8];
        memcpy(l->params, f + 12, 3 * sizeof(float));
        l->params[3] = f[0];
        l->plane[0] = f[1];
        b.base = 2;
        b.detail = 3;
    }
    // Scales are packed in sample order. Masked and height-blended variants
    // can use the same texture more than once with independent coordinates.
    float v[12];
    if (stride == 32 && vs == 0xef458bb1e2e6d5e7ull && fs == 0xf949e4bfb38f37c5ull) {
        if (!rt_material_read(v4, 2, 2, l->uv_scale) || !rt_material_read(f4, 0, 16, f))
            return b;
        l->uv_scale[2] = l->uv_scale[3] = f[15];
        l->gray = f[9];
        memcpy(l->params, f + 12, 12);
        b.base = 3;
        b.detail = 4;
        l->mode = RT_LAYER_SCALED_HEIGHT;
    } else if (stride == 32 && vs == 0x21dfd0dcf6062786ull &&
               (fs == 0x56baa90b75292250ull || fs == 0x9f52a90b75292250ull)) {
        if (!rt_material_read(v4, 0, 8, v) || !rt_material_read(f4, 0, 17, f))
            return b;
        memcpy(l->uv_scale, v, 16);
        memcpy(l->scales, v + 4, 16);
        l->gray = f[16];
        l->params[0] = f[10];
        b.base = 7;
        b.detail = 6;
        b.mask = 4;
        b.extra[0] = 8;
        l->mode = RT_LAYER_MASK_ADD;
    } else if (stride == 44 && ((vs == 0x97e5c77f497a6990ull && fs == 0x9556d39e451e18d7ull) ||
                                (vs == 0x6ac04c66bd6a2e01ull && fs == 0x9aa316b2a1e861e8ull))) {
        bool tiled = vs == 0x97e5c77f497a6990ull;
        unsigned row = tiled ? 16 : 12;
        if (!rt_material_read(v4, 0, tiled ? 10 : 8, v) || !rt_material_read(f4, 0, row + 8, f))
            return b;
        for (unsigned i = 0; i < 2; ++i) {
            l->uv_scale[i] = tiled ? v[8 + i] : 1;
            l->uv_scale[2 + i] = f[row + 3] * (tiled ? 1 : v[6 + i]);
            l->scales[i] = f[row + 7] * (tiled ? v[6 + i] : 1);
        }
        memcpy(l->params, f + row, 12);
        memcpy(l->second, f + row + 4, 12);
        l->params[3] = f[1];
        l->second[3] = f[0];
        l->gray = f[row - 3];
        b.base = tiled ? 9 : 1;
        b.detail = tiled ? 10 : 2;
        b.extra[0] = tiled ? 1 : 3;
        b.extra[1] = tiled ? 2 : 3;
        l->mode = RT_LAYER_DOUBLE_HEIGHT;
    } else if (stride == 44 && vs == 0x6128849e7354c9e9ull &&
               (fs == 0x9fa0b63106b0c267ull || fs == 0xdf60b63106b0c267ull)) {
        if (!rt_material_read(v4, 6, 6, v) || !rt_material_read(f4, 0, 36, f))
            return b;
        l->uv_scale[0] = f[14];
        l->uv_scale[1] = f[15];
        l->uv_scale[2] = l->uv_scale[3] = f[35];
        memcpy(l->scales, v, 24);
        memcpy(l->scales + 6, f + 12, 8);
        memcpy(l->params, f + 32, 12);
        l->params[3] = f[1];
        l->second[3] = f[0];
        l->second[0] = f[18];
        l->gray = f[24];
        b.base = 10;
        b.detail = 11;
        b.extra[0] = 5;
        b.extra[1] = 6;
        b.mask = 3;
        b.extra[2] = 8;
        l->mode = RT_LAYER_HEIGHT_MASK;
    } else if (stride == 40 && vs == 0x5b44009dae873fceull &&
               (fs == 0x290bd31626748756ull || fs == 0x083fd31626748756ull)) {
        if (!rt_material_read(v4, 0, 2, l->uv_scale) || !rt_material_read(f4, 5, 1, &l->gray))
            return b;
        b.base = 3;
        b.detail = 2;
        l->mode = RT_LAYER_SUM;
    } else if (stride == 32 && vs == 0xf7219bc510ec58a9ull && fs == 0xc2eb369707e4e533ull) {
        if (!rt_material_read(v4, 0, 4, l->uv_scale) || !rt_material_read(f4, 12, 1, &l->gray))
            return b;
        b.base = 8;
        b.detail = 7;
        b.mask = 6;
        l->mode = RT_LAYER_DARKEN;
    } else if (stride == 32 && vs == 0xc35caccfc16c58a9ull && fs == 0x9fc29dfa76b86ffbull) {
        if (!rt_material_read(v4, 0, 2, l->uv_scale) || !rt_material_read(f4, 0, 15, f))
            return b;
        b.base = 8;
        b.detail = 7;
        l->params[0] = f[8];
        l->gray = f[14];
        l->mode = RT_LAYER_LIGHTEN;
    } else if (((stride == 32 && vs == 0x62ba593f85124bb3ull) || (stride == 40 && vs == 0xc165a730b8e76281ull)) &&
               (fs == 0x3c191566eb03b6abull || fs == 0x1d6d1566eb03b6abull || fs == 0xfa116f959ecacfc7ull)) {
        if (!rt_material_read(v4, 0, 6, v) || !rt_material_read(f4, 0, 13, f))
            return b;
        memcpy(l->uv_scale, v, 16);
        memcpy(l->scales, v + 4, 8);
        memcpy(l->params, f + 6, 8);
        l->gray = f[12];
        l->params[2] = f[10];
        l->params[3] = f[9];
        b.base = 4;
        b.detail = 5;
        b.mask = 3;
        b.extra[0] = 6;
        b.properties = 7;
        if (fs == 0xfa116f959ecacfc7ull)
            b.extra[1] = 8;
        l->mode = RT_LAYER_TRIPLE;
    } else if (stride == 52 && vs == 0x57e01a7768240965ull && fs == 0xc00f1447e2dfb8adull) {
        if (!rt_material_read(v4, 0, 4, v) || !rt_material_read(f4, 0, 19, f))
            return b;
        memcpy(l->uv_scale, v + 2, 8);
        memcpy(l->uv_scale + 2, f + 4, 8);
        memcpy(l->scales, f + 6, 16);
        memcpy(l->scales + 4, v, 8);
        l->params[0] = f[12];
        l->gray = f[18];
        b.base = 6;
        b.detail = 7;
        b.mask = 3;
        b.extra[0] = 8;
        b.extra[1] = 9;
        l->mode = RT_LAYER_MASK_SUM;
    }
    if (stride == 32 && vs == 0xe90015cea126c8ddull && (fs == 0xd81936b38d83da40ull || fs == 0xd31d36b38d83da40ull)) {
        if (!rt_material_read(v4, 0, 4, l->uv_scale) || !rt_material_read(f4, 0, 11, f))
            return b;
        l->gray = f[10];
        l->params[0] = f[4];
        b.base = 6;
        b.detail = 7;
        b.mask = 4;
        b.extra[0] = 8;
        b.extra[1] = 9;
        l->mode = RT_LAYER_PAINT_ADD;
    } else if (stride == 32 && vs == 0x59e44499ac26c8ddull &&
               (fs == 0x9378a4bdfb6a5829ull || fs == 0x0d11bfad56a08e51ull)) {
        if (!rt_material_read(v4, 0, 4, l->uv_scale) || !rt_material_read(f4, 0, 10, f))
            return b;
        l->gray = f[9];
        l->params[0] = f[4];
        l->params[1] = f[7];
        l->params[2] = f[6];
        b.base = 4;
        b.detail = 5;
        b.mask = 3;
        b.properties = fs == 0x9378a4bdfb6a5829ull ? 6 : 7;
        l->params[3] = b.properties == 7 ? 1 : 0;
        l->mode = RT_LAYER_PAINT_SCALE;
    } else if (stride == 40 && vs == 0x4fbcb0153e0ab910ull && fs == 0xf3733c2545dc61b5ull) {
        if (!rt_material_read(f4, 0, 7, f))
            return b;
        l->gray = f[6];
        l->params[0] = f[0];
        b.base = 2;
        b.detail = 3;
        l->mode = RT_LAYER_SUBTRACT;
    } else if (stride == 32 && vs == 0x81f21a44551a93aaull && fs == 0x1e0da936056c7f11ull) {
        if (!rt_material_read(v4, 2, 10, v) || !rt_material_read(f4, 14, 1, &l->gray))
            return b;
        memcpy(l->uv_scale, v, 16);
        memcpy(l->scales, v + 4, 24);
        b.base = 1;
        b.detail = 4;
        b.mask = 5;
        b.extra[0] = 9;
        b.extra[1] = 11;
        l->mode = RT_LAYER_OVERLAYS;
    } else if (((stride == 32 && vs == 0x81f21a44551a93aaull) || (stride == 48 && vs == 0xef8ec182f56ea760ull)) &&
               fs == 0x5ee92265312280abull) {
        if (!rt_material_read(v4, 2, 10, v) || !rt_material_read(f4, 0, 19, f))
            return b;
        memcpy(l->uv_scale, v, 16);
        memcpy(l->scales, v + 4, 24);
        l->gray = f[18];
        l->params[0] = f[12];
        b.base = 4;
        b.detail = 5;
        b.mask = 3;
        b.extra[0] = 7;
        b.extra[1] = 8;
        b.extra[2] = 10;
        l->mode = RT_LAYER_MULTI_MASK;
    } else if (stride == 32 && vs == 0xa2d88592b676b39dull &&
               (fs == 0xa256df7f17521742ull || fs == 0xe2547ff82aaec0c0ull)) {
        // The underlying surface before depth-dependent framebuffer blending.
        if (!rt_material_read(v4, 2, 4, l->uv_scale) || !rt_material_read(f4, 0, 17, f))
            return b;
        l->gray = f[16];
        l->params[0] = f[10];
        b.base = 5;
        b.detail = 4;
        b.extra[0] = 6;
        l->mode = RT_LAYER_PROJECTED;
    } else if (stride == 32 && vs == 0x118bfae1d4877002ull && fs == 0x5070c5020898ba46ull) {
        if (!rt_material_read(v4, 0, 4, l->uv_scale) || !rt_material_read(f4, 14, 1, &l->gray))
            return b;
        b.base = 8;
        b.detail = 7;
        b.mask = 6;
        l->mode = RT_LAYER_DARKEN;
    }
    if (stride == 32 && vs == 0x4fe88cdcb88397cdull && fs == 0xb724a7b3d151dd10ull) {
        if (!rt_material_read(f4, 5, 1, &l->gray))
            return b;
        for (unsigned i = 0; i < 4; i++)
            l->uv_scale[i] = 1;
        b.base = 2;
        b.detail = 3;
        l->mode = RT_LAYER_SUM_SCALED;
    }
    if (stride == 52 && vs == 0xec5fc906d0eacf98ull && fs == 0x129034e7b43d521full) {
        if (!rt_material_read(v4, 4, 4, v) || !rt_material_read(f4, 0, 19, f))
            return b;
        memcpy(l->scales, v, 8);
        for (unsigned i = 0; i < 2; ++i)
            l->uv_scale[2 + i] = v[2 + i] * f[15];
        l->uv_scale[0] = l->uv_scale[1] = 1;
        memcpy(l->params, f + 12, 12);
        memcpy(l->second, f + 16, 12);
        memcpy(l->scales + 2, f, 12);
        l->gray = f[10];
        b.base = 1;
        b.detail = 2;
        b.extra[0] = 8;
        b.extra[1] = 9;
        l->mode = RT_LAYER_HEIGHT_SUM;
    } else if (stride == 44 && vs == 0xd08cd37281d8f183ull &&
               (fs == 0x127468c813c767aeull || fs == 0xcddc68c813c767aeull)) {
        if (!rt_material_read(v4, 6, 6, v) || !rt_material_read(f4, 0, 36, f))
            return b;
        memcpy(l->uv_scale, v + 2, 16);
        memcpy(l->scales, v, 8);
        memcpy(l->scales + 2, f + 12, 16);
        memcpy(l->params, f + 32, 16);
        l->second[0] = f[1];
        l->second[1] = f[0];
        l->second[2] = f[18];
        l->gray = f[24];
        b.base = 5;
        b.detail = 6;
        b.mask = 3;
        b.extra[0] = 10;
        b.extra[1] = 12;
        b.extra[2] = 13;
        l->mode = RT_LAYER_MASK_HEIGHT;
    }
    // Projected surfaces: evaluate their material before the engine's
    // depth-dependent blend with the current screen.
    if (stride == 32 && vs == 0x940d713ef05fb70bull && fs == 0xe1de23944ab9ee2dull) {
        if (!rt_material_read(v4, 0, 6, v) || !rt_material_read(f4, 0, 15, f))
            return b;
        memcpy(l->uv_scale, v, 16);
        memcpy(l->scales, v + 4, 8);
        memcpy(l->params, f + 8, 8);
        l->gray = f[14];
        b.base = 4;
        b.detail = 5;
        b.mask = 3;
        b.extra[0] = 6;
        l->mode = RT_LAYER_PROJECTED_PAINT;
    } else if (stride == 32 && vs == 0x7da752ae181d603eull && fs == 0x414c354eadda16e0ull) {
        if (!rt_material_read(v4, 0, 2, l->uv_scale) || !rt_material_read(f4, 0, 12, f))
            return b;
        l->gray = f[11];
        l->params[0] = f[4];
        b.base = 3;
        b.detail = 2;
        l->mode = RT_LAYER_PROJECTED_SUM;
    } else if (stride == 32 && vs == 0x56e35095852ac80cull && fs == 0x63a2092af0ed5261ull) {
        if (!rt_material_read(v4, 2, 4, l->uv_scale) || !rt_material_read(f4, 0, 16, f))
            return b;
        l->gray = f[15];
        l->params[0] = f[8];
        b.base = 6;
        b.detail = 5;
        b.mask = 3;
        b.extra[0] = 7;
        l->mode = RT_LAYER_PROJECTED_SUM;
    } else if (stride == 44 && vs == 0xc18e109999489476ull && fs == 0xfeac494f4cc08c6cull) {
        if (!rt_material_read(f4, 0, 23, f))
            return b;
        memcpy(l->uv_scale, f + 4, 16);
        memcpy(l->params, f + 12, 8);
        l->gray = f[22];
        b.base = 5;
        b.detail = 4;
        b.extra[0] = 7;
        l->mode = RT_LAYER_TILE_OVERLAY;
    } else if ((stride == 44 && vs == 0xc18e109999489476ull &&
                (fs == 0xd4d890319b7d97e2ull || fs == 0x0229ccf08797cb03ull)) ||
               (stride == 52 && vs == 0x76c9aa8fe4d50168ull && fs == 0xacaca92ff948992dull)) {
        unsigned first = stride == 52 ? 10 : 6;
        unsigned height = stride == 52 ? 32 : 24;
        if (!rt_material_read(f4, 0, height + 4, f) || !rt_material_read(v3, 20, 4, l->plane) ||
            !rt_material_read(v3, 89, 2, scale))
            return b;
        l->plane[3] -= scale[0];
        for (unsigned i = 0; i < 4; i++)
            l->plane[i] *= scale[1];
        memcpy(l->uv_scale, f + first, 16);
        memcpy(l->params, f + height, 16);
        l->gray = f[height - 3];
        l->second[0] = f[first + 8];
        l->second[1] = f[first + 9];
        l->second[2] = fs == 0x0229ccf08797cb03ull;
        b.base = 7;
        b.detail = 8;
        b.extra[0] = 9;
        b.extra[1] = 5;
        l->mode = RT_LAYER_TILE_HEIGHT;
    } else if (stride == 44 && vs == 0xc18e109999489476ull && fs == 0xf934ec04bdfac73full) {
        if (!rt_material_read(f4, 0, 17, f))
            return b;
        memcpy(l->uv_scale, f, 16);
        l->gray = f[16];
        b.base = 9;
        b.detail = 7;
        b.mask = 6;
        b.extra[0] = 10;
        l->mode = RT_LAYER_TILE_DARKEN;
    } else if (stride == 40 && vs == 0x2838cc38a154d942ull &&
               (fs == 0xc994f719a1eaf093ull || fs == 0xbc7b777f6bd45eb0ull)) {
        if (!rt_material_read(v4, 16, 6, v) || !rt_material_read(v4, 0, 8, l->scales) ||
            !rt_material_read(f4, 29, 1, &l->gray))
            return b;
        memcpy(l->uv_scale, v, 16);
        memcpy(l->params, v + 4, 8);
        b.base = 6;
        b.detail = 5;
        b.mask = 4;
        b.extra[0] = 7;
        b.extra[1] = 8;
        l->mode = RT_LAYER_DECAL_DARKEN;
    } else if (((stride == 32 && vs == 0x404d4d41c362e41dull) || (stride == 36 && vs == 0x5ac47f220c0df6b7ull)) &&
               fs == 0x6fba8e062bb78f98ull) {
        if (!rt_material_read(v4, 0, 6, v) || !rt_material_read(f4, 11, 1, &l->gray))
            return b;
        memcpy(l->uv_scale, v, 16);
        memcpy(l->params, v + 4, 8);
        b.base = 6;
        b.detail = 5;
        b.mask = 4;
        l->mode = RT_LAYER_DECAL_DARKEN;
    } else if (stride == 48 && vs == 0x9f8d24bd38c64d5dull && fs == 0x77ab0d72468541c7ull) {
        if (!rt_material_read(f4, 0, 23, f))
            return b;
        memcpy(l->uv_scale, f + 2, 16);
        memcpy(l->scales, f + 6, 16);
        l->params[0] = f[16];
        l->gray = f[22];
        b.base = 6;
        b.detail = 7;
        b.mask = 5;
        b.extra[0] = 8;
        l->mode = RT_LAYER_PROJECTED_UV;
    } else if (stride == 44 && vs == 0xb54e2669c314c9e9ull && fs == 0x081c9881faba514eull) {
        if (!rt_material_read(f4, 0, 23, f) || !rt_material_read(v4, 4, 6, v))
            return b;
        memcpy(l->uv_scale, f + 12, 16);
        memcpy(l->scales, v, 24);
        memcpy(l->scales + 6, f + 10, 8);
        l->params[0] = f[18];
        l->gray = f[22];
        b.base = 11;
        b.detail = 5;
        b.mask = 10;
        b.extra[0] = 6;
        b.extra[1] = 3;
        b.extra[2] = 8;
        l->mode = RT_LAYER_PAIR_MASK;
    } else if (stride == 52 && ((vs == 0xc66b7dc46614999full && fs == 0x0909142007e5162aull) ||
                                (vs == 0x583b021a72cf856bull && fs == 0x845e09ef27092d6bull) ||
                                (vs == 0xb48e289c4f5e07d9ull && fs == 0x43d3a7e2ea0bcfa3ull))) {
        if (!rt_material_read(f4, 0, 16, f) || !rt_material_read(v4, 0, 8, v))
            return b;
        bool swapped = vs == 0xb48e289c4f5e07d9ull;
        for (unsigned i = 0; i < 2; ++i) {
            l->uv_scale[i] = swapped ? v[6 + i] : 1;
            l->uv_scale[i + 2] = f[15] * (swapped ? 1 : v[4 + i]);
            l->scales[i] = vs == 0xc66b7dc46614999full ? v[2 + i] : 1;
        }
        memcpy(l->params, f + 12, 12);
        l->scales[2] = 0;
        l->scales[3] = f[0];
        l->scales[4] = f[1];
        l->gray = f[swapped ? 11 : 8];
        b.base = 1;
        b.detail = 2;
        b.extra[0] = vs == 0xc66b7dc46614999full ? 7 : vs == 0x583b021a72cf856bull ? 9 : 8;
        b.extra[1] = swapped ? 7 : 8;
        l->mode = RT_LAYER_HEIGHT_SUM;
    } else if (stride == 44 && vs == 0xa85593ad75495f68ull && fs == 0x22ff9e44f32c5894ull) {
        if (!rt_material_read(f4, 0, 16, f) || !rt_material_read(v4, 2, 2, l->scales))
            return b;
        memcpy(l->params, f + 12, 12);
        l->second[0] = f[4];
        l->second[1] = f[1];
        l->second[2] = f[0];
        l->uv_scale[0] = l->uv_scale[1] = 1;
        l->uv_scale[2] = f[15] * l->scales[0];
        l->uv_scale[3] = f[15] * l->scales[1];
        l->gray = f[8];
        b.base = 5;
        b.detail = 7;
        b.extra[0] = 8;
        l->mode = RT_LAYER_HEIGHT_MIX;
    }
    if (stride == 60 && vs == 0xd8bcf6fe97e88391ull && fs == 0x25d956f23c94c022ull) {
        if (!rt_material_read(f4, 0, 24, f))
            return b;
        memcpy(l->uv_scale, f + 10, 8);
        l->uv_scale[2] = l->uv_scale[3] = f[19];
        memcpy(l->params, f + 16, 16);
        memcpy(l->second, f + 20, 16);
        for (unsigned i = 0; i < 2; ++i)
            l->scales[i] = f[8 + i] * f[23];
        l->gray = f[15];
        b.base = 1;
        b.detail = 2;
        b.extra[0] = 6;
        b.extra[1] = 7;
        b.extra[2] = 8;
        b.extra[3] = 9;
        l->mode = RT_LAYER_HEIGHT_THREE;
    } else if ((stride == 60 && vs == 0xe6dc350c37e88391ull && fs == 0x7deb692a29ba4fadull) ||
               (stride == 68 && vs == 0xf816fd704b37390dull && fs == 0x943f6b7427a09f83ull) ||
               (stride == 44 && vs == 0x6fc0fbd2775d1918ull && fs == 0x63822a497c79df08ull) ||
               (stride == 76 && vs == 0xd7627a32d6b44ec3ull && fs == 0xd4a4b63fd76e837eull)) {
        if (!rt_material_read(f4, 0, stride == 76 ? 27 : stride == 68 ? 20 : stride == 60 ? 24 : 22, f))
            return b;
        if (stride == 60) {
            memcpy(l->uv_scale, f + 2, 16);
            memcpy(l->scales, f + 6, 24);
            l->params[0] = f[16];
            l->gray = f[23];
            b.base = 4;
            b.detail = 5;
            b.mask = 2;
            b.extra[0] = 6;
            b.extra[1] = 8;
            b.extra[2] = 10;
            b.extra[3] = 16;
            b.extra[4] = 17;
        } else if (stride == 68) {
            memcpy(l->uv_scale, f + 6, 8);
            memcpy(l->uv_scale + 2, f + 2, 8);
            memcpy(l->scales, f + 8, 16);
            memcpy(l->scales + 4, f + 4, 8);
            l->params[0] = f[12];
            l->gray = f[19];
            b.base = 5;
            b.detail = 7;
            b.mask = 3;
            b.extra[0] = 8;
            b.extra[1] = 4;
            b.extra[2] = 12;
            b.extra[3] = 15;
        } else if (stride == 44) {
            if (!rt_material_read(v4, 6, 2, l->uv_scale) || !rt_material_read(v4, 4, 2, l->scales + 6))
                return b;
            memcpy(l->uv_scale + 2, f + 10, 8);
            memcpy(l->scales, f + 8, 8);
            memcpy(l->scales + 2, f + 12, 8);
            memcpy(l->scales + 4, f + 4, 8);
            l->params[0] = f[14];
            l->gray = f[21];
            b.base = 6;
            b.detail = 7;
            b.mask = 3;
            b.extra[0] = 9;
            b.extra[1] = 5;
            b.extra[2] = 10;
            b.extra[3] = 12;
        } else {
            memcpy(l->uv_scale, f + 4, 16);
            memcpy(l->scales, f + 10, 16);
            memcpy(l->scales + 4, f + 8, 8);
            l->params[0] = f[18];
            l->gray = f[26];
            b.base = 10;
            b.detail = 12;
            b.mask = 9;
            b.extra[0] = 13;
            b.extra[1] = 6;
            b.extra[2] = 22;
            b.extra[3] = 17;
            b.extra[4] = 20;
            b.extra[5] = 21;
        }
        l->mode = RT_LAYER_MULTI_UV;
    } else if (stride == 40 && vs == 0x9a98abc8c364fbe3ull && fs == 0xb940e1d30f8f7498ull) {
        if (!rt_material_read(f4, 0, 8, f))
            return b;
        l->params[0] = f[0];
        l->params[1] = f[1];
        l->gray = f[7];
        b.base = 5;
        b.detail = 4;
        b.mask = 3;
        b.extra[0] = 6;
        l->mode = RT_LAYER_SKIN_PAINT;
    }
    if (stride == 44 && vs == 0x9e80671102c5356cull && fs == 0x4eafa65203f8e369ull) {
        if (!rt_material_read(v4, 2, 2, l->uv_scale) || !rt_material_read(f4, 0, 20, f))
            return b;
        l->uv_scale[2] = l->uv_scale[3] = f[15];
        memcpy(l->params, f + 12, 16);
        memcpy(l->second, f + 16, 16);
        b.base = 1;
        b.detail = 2;
        l->gray = f[9];
        l->mode = RT_LAYER_HEIGHT_TILED;
    } else if (stride == 60 && vs == 0xd2a36395c3e88391ull && fs == 0xa9efdf3bb3b02166ull) {
        if (!rt_material_read(f4, 0, 32, f))
            return b;
        l->uv_scale[0] = l->uv_scale[1] = 1;
        for (unsigned i = 0; i < 2; ++i)
            l->uv_scale[i + 2] = f[14 + i] * f[31];
        memcpy(l->params, f + 28, 12);
        l->params[3] = f[18];
        memcpy(l->scales, f + 6, 32);
        memcpy(l->second, f + 4, 8);
        b.base = 14;
        b.detail = 17;
        b.mask = 3;
        b.extra[0] = 1;
        b.extra[1] = 2;
        b.extra[2] = 4;
        b.extra[3] = 8;
        l->gray = f[23];
        l->mode = RT_LAYER_HEIGHT_MASK_SUM;
    }
    if (l->mode == RT_LAYER_HEIGHT_TILED || l->mode == RT_LAYER_HEIGHT_MASK_SUM || l->mode == RT_LAYER_HEIGHT_THREE ||
        l->mode == RT_LAYER_HEIGHT_MIX || l->mode == RT_LAYER_HEIGHT_SUM || l->mode == RT_LAYER_MASK_HEIGHT ||
        l->mode == RT_LAYER_SCALED_HEIGHT || l->mode == RT_LAYER_DOUBLE_HEIGHT || l->mode == RT_LAYER_HEIGHT_MASK) {
        if (!rt_material_read(v3, 89, 2, scale) || !rt_material_read(v5, 8, 4, l->plane))
            return (RtLayerBindings){0};
        l->plane[3] -= scale[0];
        for (unsigned i = 0; i < 4; i++)
            l->plane[i] *= scale[1];
    }
    return b;
}
