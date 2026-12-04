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

    /* With SP 60 FPS test OFF, every flip mode passes through untouched. */
    assert(acv::fps_remap_flip_mode(1, false) == 1);
    assert(acv::fps_remap_flip_mode(2, false) == 2);
    assert(acv::fps_remap_flip_mode(3, false) == 3);
    assert(acv::fps_remap_flip_mode(4, false) == 4);
    assert(acv::fps_remap_flip_mode(5, false) == 5);

    /* With SP 60 FPS test ON, ONLY native 30 FPS (mode 2) remaps to 60 FPS (mode 1). */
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
        /* Now disable 60 FPS (or lock online) and flip A while A's guest memory still reads 1:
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

    std::printf("ALL acv_fps TESTS PASSED\n");
    return 0;
}
