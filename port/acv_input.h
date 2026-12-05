#pragma once

#include <cstdint>
#include <string>

namespace acv {

/* Default ACV Type-A Keyboard + Mouse bindings for ps3recomp's PAD_KEYS parser.
 * Zero collisions with Esc / L3+R3 / F1 (in-game overlay) or F2 (mouse-look capture toggle).
 * Every key name matches cellPad.c s_key_names / s_pad_names / s_pad_key_targets (<= 4 alts/target). */
inline constexpr const char* kDefaultPadKeys =
    "ls_up=w,ls_down=s,ls_left=a,ls_right=d,walk=lalt,"
    "rs_up=i,rs_down=k,rs_left=j,rs_right=l,"
    "up=up,down=down,left=left,right=right,"
    "cross=space|enter,circle=c|backspace,square=lshift|f,triangle=r|1,"
    "l1=q|mouse4,r1=e|mouse3|mouse5,l2=mouse2|2,r2=mouse1|3,"
    "l3=lctrl|x,r3=v|g,start=p|f4,select=tab";

struct MouseLookConfig {
    bool  enabled        = true;
    bool  mouse_look     = true;
    bool  chase_reticle  = true;      /* true = turn-target pull cursor, false = fixed direct stick */
    bool  mouse_menus    = true;      /* true = Tier-1 in-game DRB menu hover/click/scroll */
    int   sensitivity    = 100;       /* 25..300 percent (100 = 1.0x) */
    int   y_scale        = 100;       /* 50..200 percent independent vertical aim scale */
    int   chase_elasticity = 100;     /* 25..200 percent Chase Reticle pull band & leash */
    bool  invert_y       = false;
    float deadzone       = 0.30f;     /* ACV right-stick inner deadzone compensation (0.15..0.45) */
    float base_gain      = 0.00115f;  /* counts/sec -> normalized deflection at 100% (direct mode) */
    float gamma          = 0.62f;     /* sub-linear curve (0.40..1.00) for crisp fine aim + turns */

    /* Chase-reticle (turn-target cursor) tuning in virtual 1280x720 pixels */
    float chase_gain_vpx    = 0.85f;  /* virtual pixels per raw mouse count at 100% sensitivity */
    float chase_max_x       = 260.0f; /* horizontal turn-target clamp radius at 100% elasticity */
    float chase_max_y       = 165.0f; /* vertical turn-target clamp radius at 100% elasticity */
    float chase_stop_px     = 1.25f;  /* snap-to-center deadband (vpx; tight for micro-aim) */
    float chase_full_px     = 38.0f;  /* offset (vpx) reaching 100% stick at 100% elasticity */
    float chase_drain_x     = 340.0f; /* fallback horizontal drain when camera telemetry inactive */
    float chase_drain_y     = 420.0f; /* fallback vertical drain when camera telemetry inactive */
    float chase_floor_drain = 115.0f; /* safety floor drain (vpx/sec) at pitch limits / stalls */
};

struct StickBytePair {
    uint8_t x = 128;
    uint8_t y = 128;
    bool    active = false;
};

struct AimReticleState {
    float x         = 0.0f;   /* turn-target offset X (vpx) from anchor */
    float y         = 0.0f;   /* turn-target offset Y (vpx) from anchor */
    float anchor_x  = 640.0f; /* target-cursor base X in 1280x720 virtual space */
    float anchor_y  = 360.0f; /* target-cursor base Y in 1280x720 virtual space */
    float reticle_x = 640.0f; /* live ACV targeting reticle X in 1280x720 */
    float reticle_y = 360.0f; /* live ACV targeting reticle Y in 1280x720 */
    bool  coupled   = false;  /* true when coupled to live CLockSightManager telemetry */
    bool  scan_mode = false;  /* true when ACV Scan Mode HUD is active */
    bool  visible   = false;
};

/* Live 3D camera & targeting-reticle telemetry passed through InputHostOps. */
struct CameraSightSample {
    bool     active     = false;
    bool     scan_mode  = false;
    float    screen_x   = 640.0f;
    float    screen_y   = 360.0f;
    float    px_per_deg = 12.62f;
    float    pitch_deg  = 0.0f;
    float    yaw_deg    = 0.0f;
    uint64_t seq        = 0;
};

/* Pure math (Direct Stick mode): convert velocity (dx, dy) over dt_sec into
 * deadzone-compensated PS3 right-stick byte coordinates (0..255, 128 = center). */
StickBytePair compute_mouse_stick(int dx, int dy, float dt_sec, const MouseLookConfig& cfg);

/* Pure math (Chase Reticle mode): convert turn-target offset (aim_x, aim_y) in virtual
 * 1280x720 pixels into deadzone-compensated PS3 right-stick byte coordinates. */
StickBytePair compute_chase_stick(float aim_x, float aim_y, const MouseLookConfig& cfg);

/* Parse plain (non-chord, non-menu:) mouse1..mouse5 bindings from a cellPad PAD_KEYS
 * string into per-button PS3 digital masks (CELL_PAD_CTRL_*). */
void parse_pad_keys_mouse_bindings(const char* pad_keys, unsigned out_masks[5]);

/* Dependency-injection hooks so the input controller state machine can be unit-tested
 * without linking SDL2, ps3recomp's cellPad runtime, or guest RAM. */
struct InputHostOps {
    void (*set_host_hold)(int hold) = nullptr;
    void (*set_mouse_buttons)(unsigned mask) = nullptr;
    void (*send_mouse_wheel)(int notches) = nullptr;
    void (*set_stick)(int stick, uint8_t x, uint8_t y, unsigned reads) = nullptr;
    int  (*keys_out)(void) = nullptr;
    int  (*no_user_input)(void) = nullptr;
    unsigned (*pad_triggers_held)(void) = nullptr;
    const char* (*get_pad_keys)(void) = nullptr;
    int  (*set_relative_mouse)(void* hwnd, int on) = nullptr;
    int  (*set_drag_capture)(void* hwnd, int on) = nullptr;
    uint64_t (*now_us)(void) = nullptr;

    /* Optional Tier-1 in-game menu mouse bridge */
    bool     (*ui_menu_active)(void) = nullptr;
    void     (*ui_menu_viewport)(unsigned w, unsigned h) = nullptr;
    void     (*ui_menu_move)(float wx, float wy) = nullptr;
    bool     (*ui_menu_lclick)(float wx, float wy) = nullptr;
    void     (*ui_menu_lbutton_up)(void) = nullptr;
    bool     (*ui_menu_rclick)(void) = nullptr;
    bool     (*ui_menu_wheel)(int notches) = nullptr;
    unsigned (*ui_menu_poll_pad)(void) = nullptr;
    void     (*ui_menu_reset_pulses)(void) = nullptr;
    bool     (*query_window_size)(void* hwnd, unsigned* out_w, unsigned* out_h) = nullptr;
    bool     (*query_lock_sight)(CameraSightSample* out) = nullptr;
};

/* Core controller state machine (owned as a singleton by OveredV, or instantiated in tests). */
class InputController {
public:
    explicit InputController(const InputHostOps& ops);

    void set_config(const MouseLookConfig& cfg);
    MouseLookConfig config() const;

    /* Called when the pre-boot launcher or in-game overlay (Esc / L3+R3) opens or closes.
     * Window thread passes hwnd != nullptr so OS mouse capture is released synchronously. */
    void set_overlay_visible(bool visible, void* hwnd = nullptr);
    bool overlay_visible() const;
    bool mouse_captured() const;
    unsigned mouse_buttons_mask() const;
    AimReticleState aim_reticle() const;

    /* Called from overlay_wndproc on the window thread ONLY while overlay is hidden.
     * Returns 1 if the message was consumed (F2 capture toggle, Esc capture release,
     * capture click, weapon mouse buttons, or Tier-1 menu clicks). */
    int handle_window_msg(void* hwnd, unsigned msg, unsigned long long wp, long long lp);

    /* Called from cellPadGetData(0) via g_pad_title_hook. Drives right-stick output
     * (Chase Reticle or fixed Direct Stick) and returns any pending Tier-1 menu
     * button pulse mask to OR into port 0 digital buttons. */
    unsigned poll_pad_hook();

    /* Force-release mouse capture and clear all held buttons/deltas (window thread). */
    void release_capture(void* hwnd);

private:
    void set_capture(void* hwnd, bool on);
    void clear_mouse_state(void* hwnd = nullptr);
    void start_orbit_drag(void* hwnd, unsigned btn, int x, int y);
    void clear_orbit_drag(void* hwnd = nullptr, bool release_os = true);
    void apply_chase_delta(int dx, int dy);
    bool is_3d_gameplay_active(CameraSightSample* out_cam = nullptr) const;
    void poll_orbit_drag(float dt);
    void sync_menu_handoff(void* hwnd, bool menu_active, bool in_3d);
    void record_mouse_motion(bool has_xy, int x, int y);
    bool keys_out_pointer_active(bool has_xy = false, int x = 0, int y = 0) const;
    unsigned keys_out_combat_buttons() const;

    InputHostOps    ops_;
    MouseLookConfig cfg_;
    bool            overlay_visible_            = false;
    bool            captured_                   = false;
    bool            os_relative_                = false;
    bool            restore_capture_after_menu_ = false;
    bool            menu_was_active_            = false;
    bool            stick_active_               = false;
    unsigned        mouse_mask_                 = 0;

    /* Non-combat (Workshop / Garage / View Mode) continuous click-drag camera orbit state */
    bool            orbit_drag_active_          = false;
    bool            orbit_drag_captured_        = false;
    unsigned        orbit_drag_btn_             = 0; /* 1=LMB, 2=MMB */
    int             orbit_anchor_x_             = 0;
    int             orbit_anchor_y_             = 0;
    int             orbit_cur_x_                = 0;
    int             orbit_cur_y_                = 0;
    bool            orbit_stick_active_         = false;
    uint64_t        orbit_last_poll_us_         = 0;

    /* Chase Reticle turn-target offset (virtual 1280x720 px relative to anchor) */
    float           aim_x_                      = 0.0f;
    float           aim_y_                      = 0.0f;
    uint64_t        last_chase_input_us_        = 0;

    /* Live CLockSightManager coupling state */
    bool            cam_valid_                  = false;
    bool            cam_coupled_                = false;
    bool            scan_mode_                  = false;
    float           prev_cam_yaw_               = 0.0f;
    float           prev_cam_pitch_             = 0.0f;
    uint64_t        prev_cam_seq_               = 0;
    float           cam_dt_                     = 0.0f;
    float           anchor_x_                   = 640.0f;
    float           anchor_y_                   = 360.0f;
    float           reticle_x_                  = 640.0f;
    float           reticle_y_                  = 360.0f;

    /* Direct Stick leaky velocity accumulator (counts & counts/sec) */
    int             accum_dx_                   = 0;
    int             accum_dy_                   = 0;
    float           vel_x_                      = 0.0f;
    float           vel_y_                      = 0.0f;

    uint64_t        last_poll_us_               = 0;
    int             wheel_rem_                  = 0;

    /* Steam Deck / keys_out real-pointer activity tracking (distinguishes genuine
     * mouse/trackpad/touch input from Steam Desktop Layout lizard-mode R2->LMB). */
    bool            have_mouse_pos_             = false;
    bool            mouse_motion_seen_          = false;
    int             last_mouse_x_               = 0;
    int             last_mouse_y_               = 0;
#ifdef _WIN32
    int             win_center_x_               = 0;
    int             win_center_y_               = 0;
    bool            have_win_center_            = false;
#endif
};

/* Pure procedural 32x32 RGBA bitmap generator for the ACV orange chevron/caret
 * hardware mouse cursor (hotspot at (2, 2), RGBA byte order). */
void generate_chevron_cursor_rgba(uint8_t* out_rgba, int size = 32);

/* Edge-triggered L3+R3 (both sticks clicked together) chord detector with debounce. */
struct StickChordState {
    bool     latched = false;
    uint64_t last_toggle_us = 0;

    bool update(bool both_pressed, uint64_t now_us)
    {
        if (!both_pressed) {
            latched = false;
            return false;
        }
        if (latched) return false;
        latched = true;
        if (last_toggle_us != 0 && now_us >= last_toggle_us && (now_us - last_toggle_us) < 250000ull) {
            return false;
        }
        last_toggle_us = now_us;
        return true;
    }
};

/* Global runtime API used by acv_config.cpp and acv_menu.cpp. */
struct LauncherConfig;
void            input_init(const LauncherConfig& cfg);
void            input_apply_config(const LauncherConfig& cfg);
void            input_set_overlay_visible(bool visible, void* hwnd = nullptr);
bool            input_is_mouse_captured();
AimReticleState input_get_aim_reticle();
int             input_handle_window_msg(void* hwnd, unsigned msg, unsigned long long wp, long long lp);
bool            input_query_window_size(void* hwnd, unsigned* out_w, unsigned* out_h);
/* Poll physical gamepads for L3+R3 (both sticks clicked simultaneously); returns true once per press. */
bool            input_poll_stick_chord_toggle();
/* Enable/disable pre-boot SDL2 game controller polling (before cellPadInit runs on Linux). */
void            input_set_preboot_gamepad_active(bool active);
/* Returns true if at least one physical gamepad is currently attached/connected. */
bool            input_has_connected_gamepad(bool is_preboot);
/* Poll physical gamepads (SDL2 on Linux/Deck; XInput + Sony HID on Windows) into MenuPadBits. */
uint32_t        input_poll_menu_gamepad_raw(bool is_preboot);
/* Monotonic host microsecond clock for menu input repeaters. */
uint64_t        input_now_us();
/* Register a lightweight callback polled from cellPadGetData(0) so menu pad-release
 * guards still clear promptly even if the game pauses rendering while waiting on input. */
void            input_set_pad_release_guard_hook(void (*cb)());
/* Post an overlay toggle event safely onto the window thread (Linux SDL / Windows Win32). */
void            input_post_overlay_toggle(void* hwnd);
/* Install / apply the custom ACV orange chevron cursor on the window thread.
 * Returns 1 if a WM_SETCURSOR message was handled (Windows), 0 otherwise. */
int             input_apply_custom_cursor(void* hwnd, unsigned msg, long long lp, long long* result);
/* Copy / paste UTF-8 text via the OS clipboard (SDL2 + Wayland/X11 fallback on Linux, Win32 on Windows). */
void            input_note_window_thread();
bool            input_set_clipboard_text(const char* text);
std::string     input_get_clipboard_text();
/* Modifier state helpers for keyboard shortcuts (Ctrl+V / Ctrl+C / Shift+Insert). */
bool            input_ctrl_held();
bool            input_shift_held();

} // namespace acv
