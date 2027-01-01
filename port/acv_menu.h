#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Called from ps3_title_launch(&argc, &argv) at the very top of main() before vm_base/window.
 * Handles --help/--version/--rollback/--uninstall (returning >=0 exit code) and strips OveredV
 * CLI flags (--setup, --title, --portable, --safe-mode, --data-dir). Returns -1 to continue boot. */
int acv_launcher_cli_prelaunch(int* argc, char*** argv);

/* Called from ps3_title_hub_setup_boot() before ps3_game_load() when game files are absent
 * or OVEREDV_SETUP_ONLY=1. Returns >0 (elf_out filled) to boot, -1 on clean quit, -2 on error. */
int acv_launcher_hub_setup_boot(char* elf_out, size_t elf_cap);

/* Called from ps3_title_options_init() (before ppu_fs_register & vblank_ticker). */
void acv_launcher_options_init(void);

/* Called from ps3_title_prework() (window + D3D12 open, before EBOOT entry). */
void acv_launcher_prework(void);

#ifdef __cplusplus
}
#endif
