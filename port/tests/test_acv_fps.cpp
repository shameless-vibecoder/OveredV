/*
 * Standalone unit tests for port/acv_fps.cpp pure flip-mode remapping & multi-instance
 * controller tracker (compile with -DACV_FPS_UNIT_TEST).
 */
#include "acv_fps.h"

#include <cassert>
#include <cstdio>

int main()
{
    std::printf("=== acv_fps unit tests ===\n");

    /* With 60 FPS OFF, every flip mode passes through untouched. */
    assert(acv::fps_remap_flip_mode(1, false) == 1);
    assert(acv::fps_remap_flip_mode(2, false) == 2);
    assert(acv::fps_remap_flip_mode(3, false) == 3);
    assert(acv::fps_remap_flip_mode(4, false) == 4);
    assert(acv::fps_remap_flip_mode(5, false) == 5);

    /* With 60 FPS ON, ONLY native 30 FPS (mode 2) remaps to 60 FPS (mode 1). */
    assert(acv::fps_remap_flip_mode(1, true) == 1);
    assert(acv::fps_remap_flip_mode(2, true) == 1);
    assert(acv::fps_remap_flip_mode(3, true) == 3);
    assert(acv::fps_remap_flip_mode(4, true) == 4);
    assert(acv::fps_remap_flip_mode(5, true) == 5);

    /* Live Flip() interval override only touches native mode 2 (30 FPS) controllers. */
    assert(acv::fps_effective_vblank_interval(2, true)  == 1u);
    assert(acv::fps_effective_vblank_interval(2, false) == 2u);
    assert(acv::fps_effective_vblank_interval(1, true)  == 0u);
    assert(acv::fps_effective_vblank_interval(1, false) == 0u);
    assert(acv::fps_effective_vblank_interval(0, true)  == 0u);
    assert(acv::fps_effective_vblank_interval(3, true)  == 0u);

    /* Codex Round 5 P1 regression: multiple controller instances (A & B) must preserve
     * each instance's original native cadence so disabling 60 FPS restores A back to 2! */
    {
        acv::FpsControllerTracker tr{};
        const uint32_t ctrlA = 0x021334E4u;
        const uint32_t ctrlB = 0x02133600u;
        /* Override A from 2 -> 1 */
        assert(tr.on_set_flip_mode(ctrlA, 2, true) == 1);
        /* Override B from 2 -> 1 */
        assert(tr.on_set_flip_mode(ctrlB, 2, true) == 1);
        /* Now disable 60 FPS live and flip A while A's guest memory still reads 1:
         * tracker MUST still remember A's native mode was 2 and return 2 to restore it! */
        int32_t natA = 0;
        assert(tr.on_flip(ctrlA, 1u, false, &natA) == 2u);
        assert(natA == 2);
        int32_t natB = 0;
        assert(tr.on_flip(ctrlB, 1u, false, &natB) == 2u);
        assert(natB == 2);
        /* Native 60 FPS instance C (mode 1) must stay un-overridden (returns 0). */
        const uint32_t ctrlC = 0x02133700u;
        assert(tr.on_set_flip_mode(ctrlC, 1, true) == 1);
        int32_t natC = 0;
        assert(tr.on_flip(ctrlC, 1u, false, &natC) == 0u);
        assert(natC == 1);
    }

    /* Multi-level performance monitor telemetry tracker (rolling FPS, 1% low, graph history). */
    {
        acv::FpsTelemetryTracker tel{};
        assert(!tel.snapshot().valid);

        /* First timestamp establishes baseline only. */
        uint64_t t = 1000000ull;
        tel.record(t);
        assert(!tel.snapshot().valid);

        /* 100 steady 60 FPS frames (16.667 ms each) */
        for (int i = 0; i < 100; ++i) {
            t += 16667ull;
            tel.record(t);
        }
        auto s = tel.snapshot();
        assert(s.valid);
        assert(s.fps > 59.5f && s.fps < 60.5f);
        assert(s.fps_1pct_low > 59.5f && s.fps_1pct_low < 60.5f);
        assert(s.frametime_ms > 16.5f && s.frametime_ms < 16.8f);
        assert(s.history_count == acv::FpsTelemetry::kGraphSamples);
        assert(s.frametime_max_ms > 16.5f && s.frametime_max_ms < 16.8f);

        /* Inject one 50 ms stutter frame -> 1% low drops to ~20 FPS, max tracks 50 ms,
         * latest graph entry is 50 ms while oldest remains 16.67 ms. */
        t += 50000ull;
        tel.record(t);
        auto s2 = tel.snapshot();
        assert(s2.valid);
        assert(s2.fps_1pct_low > 19.5f && s2.fps_1pct_low < 20.5f);
        assert(s2.frametime_max_ms > 49.5f && s2.frametime_max_ms < 50.5f);
        assert(s2.history_ms[s2.history_count - 1] > 49.5f);
        assert(s2.history_ms[0] < 17.0f);

        /* Multi-second pause (>2s) must NOT pollute 1% low or max frametime. */
        t += 5000000ull;
        tel.record(t);
        auto s3 = tel.snapshot();
        assert(s3.frametime_max_ms < 51.0f);
        assert(s3.fps_1pct_low > 19.5f);

        /* Backward timestamp is safely ignored without crashing or negative dt. */
        tel.record(t - 10000ull);
        auto s4 = tel.snapshot();
        assert(s4.valid && s4.frametime_ms > 0.0f);

        tel.reset();
        assert(!tel.snapshot().valid);
    }

    std::printf("ALL acv_fps TESTS PASSED\n");
    return 0;
}
