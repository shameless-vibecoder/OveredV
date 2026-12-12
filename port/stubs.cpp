/*
 * ps3recomp game project -- game-specific hooks and overrides.
 *
 * main.cpp is the runner and is game-agnostic. This file is where a port puts
 * everything that is not: the PRX loading hook it must answer, overrides for
 * firmware functions the HLE library gets wrong for this title, and patches
 * over recompiled code.
 *
 * It starts out as the empty version of all of that, which is what a game with
 * no lifted PRX and no overrides needs.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"
#include "acv_camera.h"
#include "acv_decal_fix.h"
#include "acv_fps.h"
#include "acv_glyphs.h"
#include "acv_menu.h"
#include "acv_mo_sync.h"
#include "acv_ui_mouse.h"
#include "acv_visual_clarity.h"
#include "acv_welcome.h"
#include "acv_world.h"

/* ---------------------------------------------------------------------------
 * PRX loading
 *
 * main.cpp calls this once, after the lifted function table is registered and
 * vm_base is live, before the game runs. A title that lifts a real system PRX
 * -- libsre, which is cellSpurs and cellSync -- loads its image into guest RAM
 * here and registers its exports. Most ports never need to: the HLE library
 * answers those modules instead.
 * -----------------------------------------------------------------------*/
/* ps3_load_prx_modules: provided by work/gen/prx_glue.c (firmware LLE); boot_main has a weak no-op. */

/* ---------------------------------------------------------------------------
 * Shadow stack storage (the lift was made with --shadow-stack).
 * ppu_recomp.h defines DS_SHADOW_STACK and each lifted function pushes its guest
 * address here for the length of the call, so a crash can print a guest
 * backtrace. ps3emu/ppu_lift.h declares the two and says the title defines them.
 * -----------------------------------------------------------------------*/
extern "C" {
#ifdef _MSC_VER
__declspec(thread) unsigned g_ds_sp = 0;
__declspec(thread) unsigned g_ds_stk[8192];
#else
__thread unsigned g_ds_sp = 0;
__thread unsigned g_ds_stk[8192];
#endif

void ps3_title_options_init(void)
{
    acv_launcher_options_init();
    acv::camera_install_hooks();
    acv::decal_fix_install_hooks();
    acv::fps_install_hooks();
    acv::mo_sync_install_hooks();
    acv::ui_mouse_install_hooks();
    acv::welcome_install_hooks();
    acv::visual_clarity_install_hooks();
    acv::glyphs_install_hooks();
}

extern uint8_t* vm_base;

static void apply_debug_init_scene_override(void)
{
    const char* scene = std::getenv("ACV_INIT_SCENE");
    if (!scene || !scene[0] || !vm_base) return;
    /* AppSceneContext::CreateInitScene (0x006F7508) loads the initial scene
     * name UTF-16BE pointer from literal-pool slot 0x01BC0294 -> 0x0194BDF0
     * (u16"ACVGameScene"). Verify the BLUS30516 v1.03 signature before
     * redirecting the pointer to an unused assert source-path buffer at
     * 0x019465D0 (62 bytes = 30 UTF-16 chars + NUL). */
    constexpr uint32_t kSlotPtr   = 0x01BC0294u;
    constexpr uint32_t kOrigStr   = 0x0194BDF0u;
    constexpr uint32_t kScratchVa = 0x019465D0u;
    constexpr size_t   kMaxChars  = 30u;
    const uint8_t* p = vm_base + kSlotPtr;
    const uint32_t cur = (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
                         (uint32_t(p[2]) << 8)  | uint32_t(p[3]);
    if (cur != kOrigStr) return;
    const size_t n = std::strlen(scene);
    if (n == 0u || n > kMaxChars) {
        std::fprintf(stderr, "[acv-debug] ACV_INIT_SCENE='%s' exceeds %zu chars; ignored\n",
                     scene, kMaxChars);
        return;
    }
    uint8_t* dst = vm_base + kScratchVa;
    for (size_t i = 0; i < n; ++i) {
        dst[i * 2u]      = 0u;
        dst[i * 2u + 1u] = static_cast<uint8_t>(scene[i]);
    }
    dst[n * 2u]      = 0u;
    dst[n * 2u + 1u] = 0u;
    uint8_t* slot = vm_base + kSlotPtr;
    slot[0] = static_cast<uint8_t>((kScratchVa >> 24) & 0xFFu);
    slot[1] = static_cast<uint8_t>((kScratchVa >> 16) & 0xFFu);
    slot[2] = static_cast<uint8_t>((kScratchVa >> 8)  & 0xFFu);
    slot[3] = static_cast<uint8_t>(kScratchVa & 0xFFu);
    std::printf("[acv-debug] ACV_INIT_SCENE override -> '%s'\n", scene);
}

void ps3_title_prework(void)
{
    acv_launcher_prework();
    acv::world_install_hooks();
    apply_debug_init_scene_override();
}
}
