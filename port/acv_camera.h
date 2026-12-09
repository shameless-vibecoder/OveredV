#pragma once

#include <cstdint>
#include <string>

namespace acv {

enum class AspectMode : int {
    Auto       = 0, // Match window aspect automatically (16:9 on 16:9, 16:10 on Steam Deck, 21:9/32:9 on ultrawide)
    Native16x9 = 1, // Force vanilla 16:9 (letterbox/pillarbox in non-16:9 windows)
    Deck16x10  = 2, // Native 16:10 Vert+ (fills Steam Deck 1280x800 with zero cropping)
    Ultra21x9  = 3, // Native 21:9 Hor+ ultrawide
    Super32x9  = 4, // Native 32:9 Hor+ superwide
};

struct CameraProjectionResult {
    float aspect    = 16.0f / 9.0f;
    float fov_y_deg = 45.0f;
    bool  modified  = false;
};

/* Small fixed-size cache preventing double-application when ACV reuses a persistent
 * cam_desc or render_ctx across frames without rewriting its float fields. */
struct CameraFloatCache {
    static constexpr int kCapacity = 64;
    struct Entry {
        uint32_t addr         = 0;
        uint32_t written_bits = 0;
        float    orig_val     = 0.0f;
        bool     used         = false;
    };
    Entry entries[kCapacity]{};
    int   next_evict = 0;

    /* Returns the underlying game-authored float for `addr`.
     * If `cur_bits` matches our last write to `addr`, returns the cached original value;
     * otherwise updates the cached original to `cur_val`. */
    float resolve_original(uint32_t addr, uint32_t cur_bits, float cur_val);

    /* Records what bit pattern we just wrote to `addr` alongside the original value. */
    void record_write(uint32_t addr, uint32_t written_bits, float orig_val);

    void clear();
};

/* Tracks the last game-authored vs effective vertical FOV (degrees) per persistent
 * RenderCtx so func_0019AD40 (SetNearFar -> func_00196E40 -> func_0019A738), which
 * rebuilds a stack CamDesc from [render_ctx + 0x440] (radians), recovers the original
 * authored FOV instead of compounding fov_offset across render passes. */
struct RenderCtxFovCache {
    static constexpr int kCapacity = 16;
    struct Entry {
        uint32_t render_ctx      = 0;
        float    written_fov_deg = 0.0f;
        float    orig_fov_deg    = 0.0f;
        bool     used            = false;
    };
    Entry entries[kCapacity]{};
    int   next_evict = 0;

    /* Resolves the original game-authored FOV when `cur_fov_deg` came back from
     * [render_ctx + 0x440] via rad->deg conversion (tolerates float round-trip jitter). */
    float resolve_from_render_ctx(uint32_t render_ctx, float cur_fov_deg) const;

    /* Records the latest effective written FOV and original authored FOV for `render_ctx`. */
    void record(uint32_t render_ctx, float written_fov_deg, float orig_fov_deg);

    void clear();
};

/* Pure helpers (safe for unit tests without ps3recomp runtime). */
const char* aspect_mode_label(AspectMode mode);
const char* aspect_mode_short_label(AspectMode mode);
const char* aspect_mode_to_ini(AspectMode mode);
AspectMode  aspect_mode_from_ini(const char* s);
std::string fov_offset_label(int fov_offset_deg);
int         clamp_fov_offset(int fov_offset_deg);

/* Resolve target display aspect ratio and RSX_ASPECT env spec ("" means native 16:9). */
float camera_resolve_target_aspect(AspectMode mode, unsigned win_w, unsigned win_h,
                                   std::string* out_rsx_aspect_spec = nullptr);

/* Target aspect the 3D cameras must use. While the backend presents the frame as a clean
 * 16:9 letterbox on a taller-than-16:9 display (full-screen 2D menus / Workshop / title and
 * loading screens on 16:10), the cameras stay at native 16:9; otherwise `target_aspect`. */
float camera_effective_target_aspect(float target_aspect, bool ui_letterbox_16x9);

/* Compute adjusted 3D perspective aspect and vertical FOV (degrees).
 * - Square auxiliary cameras (1:1 shadow/env/cube maps) pass through untouched.
 * - Every other scene camera (orig aspect 1.15..3.50, incl. Workshop's 2.3616 sub-viewport)
 *   is scaled relative to native 16:9: aspect' = orig * target / (16/9).
 * - Target > 16:9 uses Hor+ (widens horizontal FOV while keeping vertical FOV constant).
 * - Target < 16:9 (e.g. 16:10 Steam Deck) uses Vert+ (preserves the full authored horizontal FOV).
 * - Custom FOV offset applies only to main full-screen cameras (orig aspect 1.55..1.95) and
 *   smoothly tapers down below 35 deg so Sniper/Scope zooms keep exact magnification. */
CameraProjectionResult camera_compute_projection(float orig_aspect, float orig_fov_deg,
                                                 float target_aspect, int fov_offset_deg);

/* Compute adjusted integer pixel width for ACV's DLFrustum::BuildPerspective (func_00212EE0),
 * which derives culling/occlusion aspect from float(width)/float(height) instead of reading
 * [render_ctx + 0x4C0]. Non-widescreen buffers (e.g. 1:1 shadow maps) pass through untouched. */
uint32_t camera_compute_cull_width(uint32_t orig_w, uint32_t orig_h, float target_aspect);

/* Runtime hooks & live controls (no-op in ACV_CAMERA_UNIT_TEST builds). */
void  camera_install_hooks();
void  camera_set_config(AspectMode mode, int fov_offset_deg, bool user_rsx_aspect_override);
void  camera_update_window_size(unsigned win_w, unsigned win_h);
float camera_get_last_orig_fov_deg();

/* Full-screen 2D menu / Workshop / Paint / Decal / Emblem screen is open outside combat:
 * on a taller-than-16:9 display the frame is presented as a pixel-aligned 16:9 letterbox
 * (rsx_d3d12_set_ui_letterbox) and the 3D cameras stay at native 16:9. No effect on
 * 16:9, 21:9 or 32:9. */
void  camera_set_menu_letterbox(bool active);
bool  camera_get_menu_letterbox();

} // namespace acv
