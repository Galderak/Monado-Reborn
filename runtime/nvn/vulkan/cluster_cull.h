// Conservative 3D frustum-AABB cluster light culling for clustered lighting.
// Only prunes lights already listed by the guest that provably cannot reach
// any point inside a cluster's view-space bounding box. Preserves guest light
// order and falls back untouched when the header or projection is unrecognized.
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t orig_entries;
    uint32_t kept_entries;
    bool ran;
} ClusterCullStats;

static inline bool cluster_cull_tighten_ex(
    const uint32_t *hdr, uint32_t hdr_size,
    uint32_t *tbl, uint32_t tbl_size,
    uint8_t *lst, uint32_t lst_size,
    const float *cb3, uint32_t cb3_size,
    const float *cb4, uint32_t cb4_size,
    const float *cb5, uint32_t cb5_size,
    bool keep_culled_only,
    ClusterCullStats *out_stats)
{
    if (out_stats) *out_stats = (ClusterCullStats){0};
    if (!hdr || !tbl || !lst || !cb3 || !cb4) return false;
    if (hdr_size < 44u || cb3_size < 64u || lst_size == 0u) return false;

    uint32_t tile_x = hdr[0], tile_y = hdr[1];
    uint32_t gx = hdr[4], gy = hdr[5], gz = hdr[6];
    if (gx == 0u || gx > 64u || gy == 0u || gy > 64u || gz == 0u || gz > 64u) return false;
    if (tile_x * gx != 1280u || tile_y * gy != 720u) return false;
    uint32_t nclusters = gx * gy * gz;
    if ((uint64_t)nclusters * 8u > tbl_size) return false;

    // Require standard symmetric perspective inverse-projection in cb3[0..15].
    float tan_x = fabsf(cb3[0]), tan_y = fabsf(cb3[5]);
    if (!(tan_x > 0.01f && tan_x < 10.0f && tan_y > 0.01f && tan_y < 10.0f)) return false;
    if (fabsf(cb3[1]) > 1e-5f || fabsf(cb3[2]) > 1e-5f || fabsf(cb3[3]) > 1e-5f ||
        fabsf(cb3[4]) > 1e-5f || fabsf(cb3[6]) > 1e-5f || fabsf(cb3[7]) > 1e-5f ||
        fabsf(cb3[8]) > 1e-5f || fabsf(cb3[9]) > 1e-5f || fabsf(cb3[11] + 1.0f) > 1e-4f)
        return false;

    const float *fh = (const float *)hdr;
    float r4 = fh[8], r5 = fh[9];
    if (!isfinite(r4) || !isfinite(r5) || !(r5 > 0.01f)) return false;

    // Exact logarithmic depth slice boundaries (positive view-space depth d = -z).
    // Expand slightly to stay strictly conservative across float rounding.
    float d_bounds[65];
    d_bounds[0] = 0.0f;
    for (uint32_t s = 1u; s < gz; s++) {
        float d = expf(((float)(s - 1u) / r5) - r4);
        if (!isfinite(d) || d < 0.0f) return false;
        d_bounds[s] = d;
    }
    d_bounds[gz] = 1e6f;

    // Lazy per-light cache (0 = unseen, 1 = cullable, 2 = always keep).
    uint8_t pt_state[256] = {0}, sp_state[256] = {0};
    float pt_cx[256], pt_cy[256], pt_cz[256], pt_r2[256];
    float sp_cx[256], sp_cy[256], sp_cz[256], sp_r2[256];
    float sp_dx[256], sp_dy[256], sp_dz[256];
    uint8_t sp_half[256] = {0};

    // Temporary compacted list buffer (heap fallback only if guest list > 96 KB).
    uint8_t stack_buf[98304];
    uint8_t *tmp = lst_size <= sizeof stack_buf ? stack_buf : NULL;
    if (!tmp) return false;

    uint32_t orig_tot = 0, kept_tot = 0, write_off = 0;
    const float inv_gx = 2.0f / (float)gx;
    const float inv_gy = 2.0f / (float)gy;

    for (uint32_t ix = 0u; ix < gx; ix++) {
        float tx0 = (-1.0f + (float)ix * inv_gx) * tan_x;
        float tx1 = (-1.0f + (float)(ix + 1u) * inv_gx) * tan_x;
        for (uint32_t iy = 0u; iy < gy; iy++) {
            float ty0 = (-1.0f + (float)iy * inv_gy) * tan_y;
            float ty1 = (-1.0f + (float)(iy + 1u) * inv_gy) * tan_y;
            uint32_t base_c = (ix * gy + iy) * gz;
            for (uint32_t iz = 0u; iz < gz; iz++) {
                uint32_t c = base_c + iz;
                uint32_t off = tbl[c * 2u];
                uint32_t cnt = tbl[c * 2u + 1u];
                uint32_t np = cnt & 0xffffu;
                uint32_t ns = cnt >> 16;
                if ((np | ns) == 0u) continue;
                if ((uint64_t)off + (uint64_t)np + (uint64_t)ns > lst_size) return false;
                orig_tot += np + ns;

                float d0 = d_bounds[iz], d1 = d_bounds[iz + 1u];
                float x0 = tx0 < 0.0f ? tx0 * d1 : tx0 * d0;
                float x1 = tx1 > 0.0f ? tx1 * d1 : tx1 * d0;
                float y0 = ty0 < 0.0f ? ty0 * d1 : ty0 * d0;
                float y1 = ty1 > 0.0f ? ty1 * d1 : ty1 * d0;
                float z0 = -d1, z1 = -d0;

                uint32_t new_off = write_off, new_np = 0u, new_ns = 0u;
                for (uint32_t m = 0u; m < np; m++) {
                    uint8_t id = lst[off + m];
                    uint8_t st = pt_state[id];
                    if (st == 0u) {
                        if ((uint32_t)id * 48u + 48u <= cb4_size) {
                            const float *L = cb4 + (uint32_t)id * 12u;
                            float inv_r = L[8];
                            if (isfinite(inv_r) && inv_r > 1e-6f &&
                                isfinite(L[4]) && isfinite(L[5]) && isfinite(L[6])) {
                                float r = 1.002f / inv_r;
                                pt_cx[id] = L[4]; pt_cy[id] = L[5]; pt_cz[id] = L[6];
                                pt_r2[id] = r * r;
                                st = 1u;
                            } else {
                                st = 2u;
                            }
                        } else {
                            st = 2u;
                        }
                        pt_state[id] = st;
                    }
                    bool culled = false;
                    if (st == 1u) {
                        float cx = pt_cx[id], cy = pt_cy[id], cz = pt_cz[id];
                        float dx = cx < x0 ? x0 - cx : (cx > x1 ? cx - x1 : 0.0f);
                        float dy = cy < y0 ? y0 - cy : (cy > y1 ? cy - y1 : 0.0f);
                        float dz = cz < z0 ? z0 - cz : (cz > z1 ? cz - z1 : 0.0f);
                        if (dx * dx + dy * dy + dz * dz > pt_r2[id]) culled = true;
                    }
                    if (keep_culled_only ? culled : !culled) {
                        tmp[write_off++] = id;
                        new_np++;
                    }
                }
                for (uint32_t m = 0u; m < ns; m++) {
                    uint8_t id = lst[off + np + m];
                    uint8_t st = sp_state[id];
                    if (st == 0u) {
                        if (cb5 && (uint32_t)id * 64u + 64u <= cb5_size) {
                            const float *L = cb5 + (uint32_t)id * 16u;
                            float inv_r = L[15];
                            if (isfinite(inv_r) && inv_r > 1e-6f &&
                                isfinite(L[4]) && isfinite(L[5]) && isfinite(L[6])) {
                                float r = 1.002f / inv_r;
                                sp_cx[id] = L[4]; sp_cy[id] = L[5]; sp_cz[id] = L[6];
                                sp_r2[id] = r * r;
                                // If cos(outer) > 0, cone is inside half-space dot(center - p, cone) >= 0.
                                if (isfinite(L[8]) && L[8] > 0.01f &&
                                    isfinite(L[12]) && isfinite(L[13]) && isfinite(L[14])) {
                                    sp_dx[id] = L[12]; sp_dy[id] = L[13]; sp_dz[id] = L[14];
                                    sp_half[id] = 1u;
                                }
                                st = 1u;
                            } else {
                                st = 2u;
                            }
                        } else {
                            st = 2u;
                        }
                        sp_state[id] = st;
                    }
                    bool culled = false;
                    if (st == 1u) {
                        float cx = sp_cx[id], cy = sp_cy[id], cz = sp_cz[id];
                        float dx = cx < x0 ? x0 - cx : (cx > x1 ? cx - x1 : 0.0f);
                        float dy = cy < y0 ? y0 - cy : (cy > y1 ? cy - y1 : 0.0f);
                        float dz = cz < z0 ? z0 - cz : (cz > z1 ? cz - z1 : 0.0f);
                        if (dx * dx + dy * dy + dz * dz > sp_r2[id]) {
                            culled = true;
                        } else if (sp_half[id]) {
                            // Max of dot(center - p, cone) over AABB; if < -1e-3, entire AABB is outside cone.
                            float px = sp_dx[id] > 0.0f ? x0 : x1;
                            float py = sp_dy[id] > 0.0f ? y0 : y1;
                            float pz = sp_dz[id] > 0.0f ? z0 : z1;
                            float max_dot = (cx - px) * sp_dx[id] + (cy - py) * sp_dy[id] + (cz - pz) * sp_dz[id];
                            if (max_dot < -1e-3f) culled = true;
                        }
                    }
                    if (keep_culled_only ? culled : !culled) {
                        tmp[write_off++] = id;
                        new_ns++;
                    }
                }
                tbl[c * 2u] = new_off;
                tbl[c * 2u + 1u] = new_np | (new_ns << 16);
                kept_tot += new_np + new_ns;
            }
        }
    }
    if (write_off > 0u) memcpy(lst, tmp, write_off);
    if (out_stats) {
        out_stats->orig_entries = orig_tot;
        out_stats->kept_entries = kept_tot;
        out_stats->ran = true;
    }
    return true;
}

static inline bool cluster_cull_tighten(
    const uint32_t *hdr, uint32_t hdr_size,
    uint32_t *tbl, uint32_t tbl_size,
    uint8_t *lst, uint32_t lst_size,
    const float *cb3, uint32_t cb3_size,
    const float *cb4, uint32_t cb4_size,
    const float *cb5, uint32_t cb5_size,
    ClusterCullStats *out_stats)
{
    return cluster_cull_tighten_ex(hdr, hdr_size, tbl, tbl_size, lst, lst_size,
                                   cb3, cb3_size, cb4, cb4_size, cb5, cb5_size,
                                   false, out_stats);
}
