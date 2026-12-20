// [XCDE] Unit tests for custom FPS parsing/clamping and the RTSS / MangoHud "early" style limiter state machine.
#include <assert.h>
#include <stdio.h>
#include "../../runtime/fps_limiter.h"

int main(void) {
    // Clamping bounds (15..1000, 0 = unlimited)
    assert(xcde_fps_clamp(0) == 0);
    assert(xcde_fps_clamp(-5) == 0);
    assert(xcde_fps_clamp(1) == XCDE_FPS_MIN);
    assert(xcde_fps_clamp(14) == XCDE_FPS_MIN);
    assert(xcde_fps_clamp(15) == 15);
    assert(xcde_fps_clamp(45) == 45);
    assert(xcde_fps_clamp(72) == 72);
    assert(xcde_fps_clamp(240) == 240);
    assert(xcde_fps_clamp(1000) == 1000);
    assert(xcde_fps_clamp(1500) == XCDE_FPS_MAX);

    // INI parsing
    assert(xcde_fps_parse("30") == 30);
    assert(xcde_fps_parse("45") == 45);
    assert(xcde_fps_parse("72") == 72);
    assert(xcde_fps_parse("144") == 144);
    assert(xcde_fps_parse("240") == 240);
    assert(xcde_fps_parse("10") == XCDE_FPS_MIN);
    assert(xcde_fps_parse("5000") == XCDE_FPS_MAX);
    assert(xcde_fps_parse("unlimited") == 0);
    assert(xcde_fps_parse("0") == 0);
    assert(xcde_fps_parse("ilimitado") == 0);
    assert(xcde_fps_parse("60abc") == 30);
    assert(xcde_fps_parse("") == 30);
    assert(xcde_fps_parse("-10") == 30);

    // Limiter mode parsing
    assert(xcde_fps_limiter_parse("default") == FPS_LIMITER_DEFAULT);
    assert(xcde_fps_limiter_parse("guest") == FPS_LIMITER_DEFAULT);
    assert(xcde_fps_limiter_parse("early") == FPS_LIMITER_EARLY);
    assert(xcde_fps_limiter_parse("rtss") == FPS_LIMITER_EARLY);
    assert(xcde_fps_limiter_parse("1") == FPS_LIMITER_EARLY);
    assert(xcde_fps_limiter_parse("bogus") == FPS_LIMITER_DEFAULT);
    assert(xcde_fps_limiter_valid(FPS_LIMITER_EARLY) == FPS_LIMITER_EARLY);
    assert(xcde_fps_limiter_valid(99) == FPS_LIMITER_DEFAULT);

    // Background behaviour (GH-406): off / 15 / 30 caps, or Paused (a suspend, not an fps target)
    assert(xcde_bg_fps_parse("0") == BG_FPS_OFF);
    assert(xcde_bg_fps_parse("15") == 15);
    assert(xcde_bg_fps_parse("30") == 30);
    assert(xcde_bg_fps_parse("-1") == BG_FPS_PAUSED);
    assert(xcde_bg_fps_parse("pause") == BG_FPS_PAUSED);
    assert(xcde_bg_fps_parse("paused") == BG_FPS_PAUSED);
    assert(xcde_bg_fps_parse("99") == BG_FPS_OFF);
    assert(xcde_bg_fps_parse("-2") == BG_FPS_OFF);
    assert(xcde_bg_fps_parse("30abc") == BG_FPS_OFF);
    assert(xcde_bg_fps_parse("bogus") == BG_FPS_OFF);
    assert(xcde_bg_fps_parse("") == BG_FPS_OFF);
    assert(xcde_bg_fps_parse(NULL) == BG_FPS_OFF);
    assert(xcde_bg_fps_valid(BG_FPS_PAUSED) == BG_FPS_PAUSED);
    assert(xcde_bg_fps_valid(0) == 0 && xcde_bg_fps_valid(15) == 15 && xcde_bg_fps_valid(30) == 30);
    assert(xcde_bg_fps_valid(99) == 0 && xcde_bg_fps_valid(-2) == 0);
    // The suspend engages only when unfocused, and Paused never acts as an fps cap target
    assert(xcde_bg_pause_active(BG_FPS_PAUSED, false));
    assert(!xcde_bg_pause_active(BG_FPS_PAUSED, true));
    assert(!xcde_bg_pause_active(15, false) && !xcde_bg_pause_active(BG_FPS_OFF, false));
    assert(xcde_bg_cap_active(15, false) && xcde_bg_cap_active(30, false));
    assert(!xcde_bg_cap_active(BG_FPS_PAUSED, false) && !xcde_bg_cap_active(15, true));
    // Combo index mapping (F1 menu and launcher share it)
    assert(xcde_bg_fps_from_index(0) == BG_FPS_OFF && xcde_bg_fps_from_index(1) == 15);
    assert(xcde_bg_fps_from_index(2) == 30 && xcde_bg_fps_from_index(3) == BG_FPS_PAUSED);
    assert(xcde_bg_fps_from_index(99) == BG_FPS_OFF && xcde_bg_fps_from_index(-1) == BG_FPS_OFF);
    for (int i = 0; i < BG_FPS_CHOICE_COUNT; i++)
        assert(xcde_bg_fps_index(xcde_bg_fps_from_index(i)) == i);
    assert(xcde_bg_fps_index(99) == 0);

    // Early limiter fixed-cadence state machine
    XcdeEarlyLimiter lim = {0};
    uint64_t t = 1000000000ull;  // 1.0 s
    uint64_t p60 = xcde_fps_period_ns(60);
    assert(p60 == 16666667ull);

    // Frame 0: anchor only, no wait
    assert(xcde_early_limiter_step(&lim, t, 60) == 0);
    assert(lim.next_deadline_ns == t + p60);

    // Frame 1: arrives 5 ms later -> waits until exact t + p60, next deadline advances to t + 2*p60
    uint64_t w1 = xcde_early_limiter_step(&lim, t + 5000000ull, 60);
    assert(w1 == t + p60);
    assert(lim.next_deadline_ns == t + 2 * p60);

    // Frame 2: woke 25 us late, work took 4 ms -> still targets exact t + 2*p60 (no cumulative drift)
    uint64_t w2 = xcde_early_limiter_step(&lim, w1 + 25000ull + 4000000ull, 60);
    assert(w2 == t + 2 * p60);
    assert(lim.next_deadline_ns == t + 3 * p60);

    // Frame 3: hitch (arrives 10 ms past deadline) -> no wait, re-anchors to now + p60 (no burst catch-up)
    uint64_t hitch_now = t + 3 * p60 + 10000000ull;
    assert(xcde_early_limiter_step(&lim, hitch_now, 60) == 0);
    assert(lim.next_deadline_ns == hitch_now + p60);

    // Live FPS change to custom 72 FPS -> re-anchors cleanly
    uint64_t p72 = xcde_fps_period_ns(72);
    uint64_t t_switch = hitch_now + 5000000ull;
    assert(xcde_early_limiter_step(&lim, t_switch, 72) == 0);
    assert(lim.next_deadline_ns == t_switch + p72);
    assert(xcde_early_limiter_step(&lim, t_switch + 2000000ull, 72) == t_switch + p72);

    // Unlimited (0) -> resets state and never waits
    assert(xcde_early_limiter_step(&lim, t_switch + 20000000ull, 0) == 0);
    assert(lim.next_deadline_ns == 0 && lim.last_fps == 0);

    // Hybrid present-aligned pacer: flat present-to-present cadence despite moving work-time variance
    XcdePresentPacer pp = {0};
    uint64_t pt = 2000000000ull;  // 2.0 s
    // Frame 0: initial anchor (no start wait), work = 5 ms -> waits until pt + p60
    assert(xcde_present_pacer_frame_start(&pp, pt, 60) == 0);
    uint64_t p0 = xcde_present_pacer_before_present(&pp, pt + 5000000ull, 60);
    assert(p0 == pt + p60);

    // Frame 1 (moving: work jumps 5 ms -> 9 ms): starts late, presents at exact p0 + p60
    uint64_t s1 = xcde_present_pacer_frame_start(&pp, p0 + 30000ull, 60);
    assert(s1 > p0 && s1 < p0 + p60);  // starts late for low input latency
    uint64_t p1 = xcde_present_pacer_before_present(&pp, s1 + 9000000ull, 60);
    // If s1 + 9 ms < p0 + p60, p1 hits exact p0 + p60; otherwise re-anchors cleanly
    uint64_t prev_p = p1 ? p1 : (s1 + 9000000ull);
    // Subsequent frames with 5..9 ms fluctuating work must hit exact p60 intervals (0 jitter)
    uint64_t works[4] = {6000000ull, 9000000ull, 5000000ull, 8500000ull};
    for (int i = 0; i < 4; i++) {
        uint64_t s = xcde_present_pacer_frame_start(&pp, prev_p + 30000ull, 60);
        uint64_t start_actual = s ? s : (prev_p + 30000ull);
        uint64_t pres = xcde_present_pacer_before_present(&pp, start_actual + works[i], 60);
        assert(pres == prev_p + p60);
        prev_p = pres;
    }

    // GPU-bound frame (work = 20 ms > p60): 0 wait and clean re-anchor (no burst catch-up)
    uint64_t sb = xcde_present_pacer_frame_start(&pp, prev_p + 30000ull, 60);
    uint64_t sb_act = sb ? sb : (prev_p + 30000ull);
    uint64_t slow_now = sb_act + 20000000ull;
    assert(xcde_present_pacer_before_present(&pp, slow_now, 60) == 0);
    assert(pp.next_present_ns == slow_now + p60);

    // Async overlap regression (Issue #261): Frame N+1 calls frame_start() slightly past Frame N's
    // deadline BEFORE vk-render calls before_present() for Frame N. Frame N must NOT sleep an extra
    // full period, and Frame N's work time must still be measured against Frame N's own start time.
    XcdePresentPacer ap = {0};
    uint64_t at = 3000000000ull;
    assert(xcde_present_pacer_frame_start(&ap, at, 60) == 0);
    // Frame N+1 starts 0.5 ms after Frame N's target present (at + p60) while Frame N is still in flight
    uint64_t n1_start = xcde_present_pacer_frame_start(&ap, at + p60 + 500000ull, 60);
    assert(n1_start > at + p60 && n1_start < at + 2 * p60);
    // Frame N finishes 1.0 ms after its target present -> must present immediately (0 wait), not sleep ~16 ms!
    assert(xcde_present_pacer_before_present(&ap, at + p60 + 1000000ull, 60) == 0);
    // Frame N's measured work time was p60 + 1 ms, NOT 0.5 ms
    assert(ap.work_count == 1 && ap.work_hist[0] == p60 + 1000000ull);

    // Late start with nothing in flight (the cutscene trace, 120 fps, 2026-12-01): the game ended its frame 1.2 ms after
    // the present deadline; the present 2.3 ms later must go out at once, not ~6 ms later at "start + a period".
    {
        const uint64_t p120 = xcde_fps_period_ns(120);
        XcdePresentPacer lp = {0};
        uint64_t t = 5000000000ull;
        assert(xcde_present_pacer_frame_start(&lp, t, 120) == 0);
        assert(xcde_present_pacer_before_present(&lp, t + 2000000ull, 120) == t + p120);  // steady: waits to its slot
        uint64_t deadline = lp.next_present_ns;  // the next present's slot
        uint64_t late_start = deadline + 1200000ull;
        assert(xcde_present_pacer_frame_start(&lp, late_start, 120) == 0);
        assert(lp.next_present_ns == deadline);  // a late start leaves the deadline alone
        uint64_t ready = late_start + 2300000ull;
        assert(xcde_present_pacer_before_present(&lp, ready, 120) == 0);  // presents at once
        assert(lp.next_present_ns == ready + p120);  // and re-anchors from there
    }

    // Frame lag (start_free): frame starts are never paced, even when early; the present side keeps the cadence.
    {
        const uint64_t p120 = xcde_fps_period_ns(120);
        XcdePresentPacer fl = {0};
        uint64_t t = 6000000000ull;
        assert(xcde_present_pacer_frame_start(&fl, t, 120) == 0);
        fl.start_free = true;
        uint64_t prev = xcde_present_pacer_before_present(&fl, t + 2000000ull, 120);
        assert(prev == t + p120);
        for (int i = 0; i < 6; i++) {
            fl.start_free = true;
            // the game ends frame N (= starts N+1) 2 ms before frame N's present, well ahead of the slot
            assert(xcde_present_pacer_frame_start(&fl, prev + 1000000ull, 120) == 0);
            uint64_t pres = xcde_present_pacer_before_present(&fl, prev + 3000000ull, 120);
            assert(pres == prev + p120);  // flat cadence
            prev = pres;
        }
    }

    // Unlimited (0) resets pacer
    assert(xcde_present_pacer_frame_start(&pp, slow_now + 1000000ull, 0) == 0);
    assert(pp.next_present_ns == 0 && pp.work_count == 0);

    puts("fps limiter: custom FPS bounds/parsing, early limiter, and present-aligned pacer OK");
    return 0;
}
