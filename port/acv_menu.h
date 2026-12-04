#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Called from ps3_title_options_init() (before ppu_fs_register & vblank_ticker). */
void acv_launcher_options_init(void);

/* Called from ps3_title_prework() (window + D3D12 open, before EBOOT entry). */
void acv_launcher_prework(void);

#ifdef __cplusplus
}
#endif
