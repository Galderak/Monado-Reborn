// [XCDE] T-FV96: the game's fixed_vector<T, 96> push_back overflow (games/xcde/patches.py _FV96_SITES,
// games/xcde/fixed_vector_sites.py). The shipped game compiled its `size() < capacity()` assert out, so a push into a
// full 96-entry list wrote past the end: first over the list's own size, then (with that size wrecked) to a wild
// address. The original radius never filled these lists; actor_distance 3x did in a boss fight (crash 2026-12-20,
// f_70003eb990 write to 0x1f60de7b7f8). The patched overflow path calls this helper; true skips the push (the
// lifted code jumps past the size store), so the list keeps its 96 entries and its size.
//
// XCDE_FIXED_VECTOR_SKIP=0: return false, i.e. the game's original overflow (for A/B runs).
// Log: every site's 1st, 2nd, 4th, 8th... skip, so a fight that keeps a list full stays a few lines.
#include "../hle.h"
#include <stdatomic.h>
#include <stdlib.h>

enum { FV_SLOTS = 64 };   // 19 patched sites; open addressing, never full

static _Atomic uint64_t fv_site[FV_SLOTS];
static _Atomic uint64_t fv_count[FV_SLOTS];
static _Atomic uint64_t fv_total;

static int fv_skip_enabled(void) {
    static _Atomic int mode = -1;
    int m = atomic_load_explicit(&mode, memory_order_relaxed);
    if (m < 0) {
        const char *e = getenv("XCDE_FIXED_VECTOR_SKIP");
        m = !(e && e[0] == '0' && e[1] == 0);
        atomic_store_explicit(&mode, m, memory_order_relaxed);
    }
    return m;
}

static uint64_t fv_hit(uint64_t site) {
    unsigned h = (unsigned)((site >> 2) * 0x9E3779B1u) % FV_SLOTS;
    for (unsigned n = 0; n < FV_SLOTS; n++, h = (h + 1) % FV_SLOTS) {
        uint64_t cur = atomic_load_explicit(&fv_site[h], memory_order_acquire);
        if (cur == 0) {
            uint64_t expect = 0;
            if (atomic_compare_exchange_strong_explicit(&fv_site[h], &expect, site, memory_order_acq_rel,
                                                        memory_order_acquire))
                cur = site;
            else
                cur = expect;
        }
        if (cur == site)
            return atomic_fetch_add_explicit(&fv_count[h], 1, memory_order_relaxed) + 1;
    }
    return 0;   // unreachable with 19 sites; still skips, only unlogged
}

bool xcde_fixed_vector_full(Cpu *c, uint64_t site) {
    bool skip = fv_skip_enabled();
    uint64_t n = fv_hit(site);
    uint64_t total = atomic_fetch_add_explicit(&fv_total, 1, memory_order_relaxed) + 1;
    if (n && (n & (n - 1)) == 0)
        rt_logf("[fixed-vector] 96-entry list full at %#llx (guest lr %#llx): push %s, %llu time%s at this site, "
                "%llu in all\n", (unsigned long long)site, (unsigned long long)c->x[30],
                skip ? "skipped" : "overflowing (XCDE_FIXED_VECTOR_SKIP=0)", (unsigned long long)n,
                n == 1 ? "" : "s", (unsigned long long)total);
    return skip;
}
