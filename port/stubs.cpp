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
#include <cstring>

#include "ps3emu/ps3types.h"
#include "ps3emu/error_codes.h"
#include "acv_camera.h"
#include "acv_fps.h"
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
 * Example: Override a specific NID
 *
 * The module system resolves function imports by NID.  To replace a default
 * HLE stub with custom logic, register your function at init time.
 * -----------------------------------------------------------------------*/

/*
 * Example: override cellGcmSetFlipMode (NID 0xA53D12AE) to force vsync.
 *
 *   static void my_cellGcmSetFlipMode(u32 mode)
 *   {
 *       printf("[hook] cellGcmSetFlipMode: forcing VSYNC (was %u)\n", mode);
 *       // Force vsync regardless of what the game requested
 *       cellGcmSetFlipMode(CELL_GCM_DISPLAY_VSYNC);
 *   }
 *
 * Then in your init code:
 *
 *   ps3::modules::override_nid(0xA53D12AE,
 *       reinterpret_cast<void*>(my_cellGcmSetFlipMode));
 */

/* ---------------------------------------------------------------------------
 * Example: Hook into module loading
 *
 * You can intercept cellSysmoduleLoadModule to perform custom actions
 * when a particular module is loaded.
 * -----------------------------------------------------------------------*/

/*
 *   static s32 my_loadmodule_hook(u16 id)
 *   {
 *       printf("[hook] Module 0x%04X loaded\n", id);
 *
 *       if (id == CELL_SYSMODULE_AUDIO) {
 *           // Perform custom audio backend initialization
 *           init_my_audio_backend();
 *       }
 *
 *       // Call the original implementation
 *       return cellSysmoduleLoadModule(id);
 *   }
 */

/* ---------------------------------------------------------------------------
 * Game-specific patches
 *
 * Sometimes you need to patch recompiled code at specific addresses.
 * Use the patch system to modify behavior without editing generated code.
 * -----------------------------------------------------------------------*/

/*
 *   // Skip an integrity check at guest address 0x00812FA0
 *   ps3::patches::nop_range(0x00812FA0, 0x00812FB0);
 *
 *   // Replace a function call with a direct return
 *   ps3::patches::force_return(0x009A1000, 0);  // return 0
 */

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
    acv::fps_install_hooks();
    acv::mo_sync_install_hooks();
    acv::ui_mouse_install_hooks();
    acv::welcome_install_hooks();
    acv::visual_clarity_install_hooks();
}

void ps3_title_prework(void)
{
    acv_launcher_prework();
    acv::world_install_hooks();
}
}
