#pragma once

#include <cstdint>

namespace acv {

/* Pure flip-mode remapping helper (unit-tested standalone):
 * When fps60_active is true, converts ACV's 30 FPS flip mode (2 VBlanks)
 * into 60 FPS (1 VBlank). All other modes (native 60 FPS = 1, 20 FPS = 3,
 * 15 FPS = 4, unlocked HSYNC = 5) are passed through untouched. */
int32_t fps_remap_flip_mode(int32_t requested_mode, bool fps60_active);

/* Pure live-override helper for Flip(): returns the desired VBlank interval
 * (1 or 2) when the controller's native mode is 2 (30 FPS), or 0 when the
 * controller should not be overridden (e.g. menus already running at native 60 FPS). */
uint32_t fps_effective_vblank_interval(int32_t native_mode, bool fps60_active);

/* Per-instance flip controller tracker (unit-tested standalone) so switching between
 * multiple controller instances never loses an overridden instance's native 30 FPS cadence. */
struct FpsControllerTracker {
    static constexpr int kMaxControllers = 16;
    struct Entry {
        uint32_t obj_va       = 0u;
        int32_t  native_mode  = 0;
        bool     used         = false;
        bool     overridden   = false;
    };
    Entry entries[kMaxControllers]{};

    int32_t on_set_flip_mode(uint32_t obj_va, int32_t requested_mode, bool fps60_active);
    /* Returns desired VBlank interval (1 or 2) to write when native_mode == 2, or 0 for no change. */
    uint32_t on_flip(uint32_t obj_va, uint32_t current_interval, bool fps60_active,
                     int32_t* out_native_mode = nullptr);

private:
    Entry* find_or_alloc(uint32_t obj_va);
};

/* Install PPU hooks on DLDefaultFlipController_Ps3Gcm and DLFrameSkipFlipController_Ps3Gcm
 * (SetFlipMode + Flip) via ppu_register_function(). Call from ps3_title_options_init(). */
void fps_install_hooks();

/* Update 60 FPS mode live (thread-safe; callable from UI thread in both Offline and Online). */
void fps_set_60fps(bool enabled);

bool    fps_is_60fps_active();
float   fps_get_measured_fps();
int32_t fps_get_native_mode();

} // namespace acv
