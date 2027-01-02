#include "acv_menu.h"
#include "acv_ac_loadout.h"
#include "acv_ac_preview_d3d12.h"
#include "acv_camera.h"
#include "acv_config.h"
#include "acv_discord.h"
#include "acv_diagnostics.h"
#include "acv_emblem_tex.h"
#include "acv_flver_loader.h"
#include "acv_fps.h"
#include "acv_glyphs.h"
#include "acv_input.h"
#include "acv_launch_plan.h"
#include "acv_maintenance.h"
#include "acv_menu_nav.h"
#include "acv_menu_tooltips.h"
#include "acv_osk_logic.h"
#include "acv_overlay_d3d12.h"
#include "acv_cjk_font.h"
#include "acv_i18n.h"
#include "acv_save_backup.h"
#include "acv_save_pvp.h"
#include "acv_setup_engine.h"
#include "acv_shader_prework.h"
#include "acv_share_codes.h"
#include "acv_social.h"
#include "acv_tactical_map.h"
#include "acv_ui_mouse.h"
#include "acv_updater.h"
#include "acv_visual_clarity.h"
#include "acv_welcome.h"
#include "acv_world.h"
#include "cellOskDialog.h"
#include "overed_title.h"
#ifdef PS3_GAME_SPLIT
#include "titles/acvd/acvd_welcome.h"
#endif
extern "C" void cellAudioSetHostMute(int mute);
extern "C" void cellAudioSetHostVolume(float gain);
extern "C" int  cellAudioEnumOutputDevices(char names[][128], int max_count);
extern "C" void cellAudioSetOutputDevice(const char* name);
extern "C" int  cellPad_host_controller(int i, char* id, int idn, char* name, int namen);
#ifndef _WIN32
extern "C" void cellPad_sdl_set_external_pump(void (*kick_fn)(void));
extern "C" void cellPad_sdl_event_thread_sync(void);
extern "C" void rsx_d3d12_sdl_set_pad_sync(void (*fn)(void));
extern "C" void rsx_d3d12_sdl_kick_pad_sync(void);
#endif
#include "ps3emu/ps3_knob.h"
#include "rpcn/rpcn.h"
#include "rpcn/np_rpcn.h"
#include "rsx_d3d12_backend.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <clocale>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#  include <unistd.h>
extern char** environ;
#else
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace {

/* Win32 message / VK constants (matches rsx_d3d12_backend.c on both Windows and Linux SDL). */
enum : unsigned {
    kMsgSetFocus    = 0x0007,
    kMsgKillFocus   = 0x0008,
    kMsgClose       = 0x0010,
    kMsgActivateApp = 0x001C,
    kMsgKeyDown     = 0x0100,
    kMsgKeyUp       = 0x0101,
    kMsgChar        = 0x0102,
    kMsgMouseMove   = 0x0200,
    kMsgLButtonDown = 0x0201,
    kMsgLButtonUp   = 0x0202,
    kMsgRButtonDown = 0x0204,
    kMsgRButtonUp   = 0x0205,
    kMsgMButtonDown = 0x0207,
    kMsgMButtonUp   = 0x0208,
    kMsgMouseWheel  = 0x020A,
    kMsgXButtonDown = 0x020B,
};

enum : unsigned {
    kVkBack   = 0x08,
    kVkTab    = 0x09,
    kVkReturn = 0x0D,
    kVkEscape = 0x1B,
    kVkLeft   = 0x25,
    kVkUp     = 0x26,
    kVkRight  = 0x27,
    kVkDown   = 0x28,
    kVkDelete = 0x2E,
    kVkF1     = 0x70,
    kVkF12    = 0x7B,
};

/* Unified 5th-Gen V+VD "ACSIS Tactical MFD" hardware palette (0xRRGGBBAA):
 * - ACV matte carbon-gunmetal bolted chassis + oxidized vermilion-amber accents
 * - ACVD phosphor seafoam-teal selection bloom + petrol-slate dossiers + amber ticker */
constexpr uint32_t kColBezelTop      = 0x18191BFFu;
constexpr uint32_t kColBezelBot      = 0x0B0C0EFFu;
constexpr uint32_t kColScreenTop     = 0x0E1720FFu;
constexpr uint32_t kColScreenBot     = 0x060B10FFu;
constexpr uint32_t kColBackdrop      = 0x040609DCu;
constexpr uint32_t kColInsetBg       = 0x050709FFu;
constexpr uint32_t kColBracketCyan   = 0x32DEC8C4u; /* V+VD phosphor seafoam-teal rule */
constexpr uint32_t kColTitleOrange   = 0xE2582EFFu; /* ACV oxidized vermilion-amber */
constexpr uint32_t kColAccent        = 0xE86A34FFu; /* ACV warm amber-orange values & gauges */
constexpr uint32_t kColSeafoam       = 0x32DEC8FFu; /* ACV/VD phosphor seafoam-teal selection */
constexpr uint32_t kColAmberTicker   = 0xD89A2BFFu; /* ACVD Workshop bottom help ticker */
constexpr uint32_t kColCyan          = 0x52CBE8FFu; /* Technical ice-cyan */
constexpr uint32_t kColCyanSoft      = 0x7ED8EEFFu;
constexpr uint32_t kColDangerHover   = 0xFF5C57FFu;
constexpr uint32_t kColText          = 0xE6EEF2FFu;
constexpr uint32_t kColTextDim       = 0x93A8B6FFu;

[[maybe_unused]] constexpr uint32_t kOlBg = 0x060A0EFFu;
[[maybe_unused]] constexpr uint32_t kOlBgDeep = 0x04070AFFu;
[[maybe_unused]] constexpr uint32_t kOlPanel = 0x0A1219FFu;
[[maybe_unused]] constexpr uint32_t kOlPanel2 = 0x0E1821FFu;
[[maybe_unused]] constexpr uint32_t kOlTabOff = 0x070C11FFu;
[[maybe_unused]] constexpr uint32_t kOlTabHov = 0x0D1821FFu;
[[maybe_unused]] constexpr uint32_t kOlLine = 0x263946FFu;
[[maybe_unused]] constexpr uint32_t kOlLineHi = 0x3E5A6EFFu;
[[maybe_unused]] constexpr uint32_t kOlLineSub = 0x172530FFu;
[[maybe_unused]] constexpr uint32_t kOlFg = 0xE6EEF2FFu;
[[maybe_unused]] constexpr uint32_t kOlMuted = 0x93A8B6FFu;
[[maybe_unused]] constexpr uint32_t kOlDim = 0x768D9DFFu;
[[maybe_unused]] constexpr uint32_t kOlOr = 0xE2582EFFu;
[[maybe_unused]] constexpr uint32_t kOlOrHi = 0xF27342FFu;
[[maybe_unused]] constexpr uint32_t kOlCy = 0x52CBE8FFu;
[[maybe_unused]] constexpr uint32_t kOlOk = 0x4CD97BFFu;
[[maybe_unused]] constexpr uint32_t kOlErr = 0xFF5C57FFu;
[[maybe_unused]] constexpr uint32_t kOlOrBg = 0xE2582E22u;
[[maybe_unused]] constexpr uint32_t kOlCyBg = 0x32DEC81Cu;
[[maybe_unused]] constexpr uint32_t kOlOkBg = 0x4CD97B1Fu;
[[maybe_unused]] constexpr uint32_t kOlErrBg = 0xFF5C5724u;
[[maybe_unused]] constexpr uint32_t kOlScrimHi = 0x04070A99u;
[[maybe_unused]] constexpr uint32_t kOlScrimLo = 0x04070AD8u;
[[maybe_unused]] constexpr uint32_t kOlModalBk = 0x04070ACCu;

enum class Mode {
    PrebootMenu = 0,
    InGameHidden = 1,
    InGameOverlay = 2,
    InGameOsk = 3,
};

enum class Tab {
    Profiles   = 0,
    Server     = 1,
    Settings   = 2,
    Controls   = 3,
    AimReticle = 4,
};

enum class PrebootScreen : int {
    GameHub     = 0,
    PlaySelect  = 1,
    Options     = 2,
    News        = 3,
    Friends     = 4,
    SaveManager = 5,
    InlineSetup = 6,
};

enum class ModalKind {
    None = 0,
    NewProfile,
    CloneProfile,
    PvpProfile,
    DeleteConfirm,
    ResetDefaultConfirm,
    EditOnlineId,
    EditServerHost,
    EditServerPort,
    EditP2PPort,
    EditWorldHost,
    EditWorldPort,
    EditWorldPubkey,
    EditRpcnUser,
    EditRpcnPass,
    EditRpcnNewPass,
    EditRpcnEmail,
    EditRpcnToken,
    AddFriend,
    WorldSyncWarn,
    RebindKey,
    RebindGamepad,
    NewControlScheme,
    CloneControlScheme,
    RenameControlScheme,
    DeleteControlSchemeConfirm,
    MotdDetail,
    RpcnAuth,
    WorldForceUploadConfirm,
    BackupsRestore,
    Maintenance,
    DisplayRevertConfirm,
    AcvdAlphaPreview,
    ServerBookmarks,
    NewServerBookmark,
    VfsMods,
    DualAudioLang,
    EditSecondaryDisc,
};

struct HitRect {
    float x = 0, y = 0, w = 0, h = 0;
    int   action = 0;
    int   param  = 0;
};

using enum acv::MenuActionId;

struct MenuState {
    /* Lock hierarchy: osk_lifecycle_mtx -> mtx (never reversed).
     * osk_lifecycle_mtx serializes OSK open/close/finish transitions and their
     * host side effects (input hold, overlay repaint, cellOskDialog_host_finish). */
    std::mutex              osk_lifecycle_mtx;
    std::mutex              mtx;
    std::condition_variable cv;

    acv::LauncherConfig cfg;
    acv::LauncherConfig applied_cfg;
    bool                has_applied_cfg = false;
    bool                cfg_ready = false;
    int                 boot_server_idx = 0;
    acv::ServerProtocol boot_server_proto = acv::ServerProtocol::Psnr;
    bool                boot_world_mode = false;
    std::string         boot_world_host;
    int                 boot_world_port = 50017;
    std::string         boot_world_pubkey;

    /* Async pre-boot RPCN Account Creation / Test Sign-In worker state */
    bool                rpcn_auth_busy = false;
    bool                rpcn_auth_ok = false;
    bool                rpcn_auth_err = false;
    std::string         rpcn_auth_msg;
    std::thread         rpcn_auth_thread;
    std::thread         shader_rebuild_thread;
    bool                shader_rebuild_busy = false;
    int                 rpcn_panel = 0;      /* 0 = Sign In, 1 = Create, 2 = Recover */
    bool                rpcn_need_code = false;
    bool                rpcn_switch_account = false;
    std::string         rpcn_reset_new_pass; /* transient until ResetPassword succeeds */

    /* Async World Mode Force-Upload (Reset Server Save + Clone Local -> World) worker state */
    bool                world_reset_busy = false;
    bool                world_reset_err  = false;
    std::string         world_reset_msg;
    std::string         world_reset_src_profile_id;
    bool                world_reset_step2_armed = false;
    std::thread         world_reset_thread;

    Mode                mode = Mode::InGameHidden;
    Mode                osk_prev_mode = Mode::InGameHidden;
    std::atomic<int>      visible_fast{0};
    std::atomic<uint64_t> pad_release_guard_gen{0};
    uint64_t              pad_release_guard_seq = 0;
    std::atomic<int>      reticle_style_fast{0};
    std::atomic<int>      reticle_color_fast{0};
    std::atomic<int>    reticle_opacity_fast{65};
    std::atomic<int>    window_focused{1};
    std::atomic<int>    mute_unfocused_fast{0};
    std::atomic<int>    perf_overlay_fast{0};
    std::atomic<int>    perf_rsx_scale_fast{100};
    std::atomic<int>    perf_aspect_fast{0};
    std::atomic<int>    perf_preset_fast{3};
    std::atomic<int>    perf_vsync_fast{1};
    std::atomic<int>    perf_fps60_fast{0};
    bool                launch_requested = false;
    bool                quit_requested = false;
    bool                restart_requested = false;
    std::string         pending_open_url;

    int controls_scroll = 0, controls_subtab = 0, last_right_blade = 2;
    int remembered_action[4] = {}, remembered_param[4] = {}, remembered_zone[4] = {};
    int blade = 0, launch_blade = 0, settings_tab = 0, indep_submode = 0;
    PrebootScreen preboot_screen = PrebootScreen::GameHub;
    PrebootScreen preboot_prev_screen = PrebootScreen::GameHub;
    overed::TitleId selected_title = overed::TitleId::Acv;
    overed::TitleId loaded_title = overed::TitleId::Acv;
    bool cli_hdd0_override = false;
    bool cli_hdd1_override = false;
    bool cli_savedata_override = false;
    bool cli_shader_cache_override = false;
    bool cli_rif_key_override = false;
    int indep_net_choice = 0; /* 0 = Official Relay, 1 = Offline, 2 = Custom / LAN */
    float indep_save_scroll = 0.0f;
    float indep_save_scroll_target = 0.0f;
    bool indep_map = true;
    /* Smooth UI animation & transition state (60 Hz frame-rate independent) */
    uint64_t anim_last_ms = 0;
    float screen_anim_t = 1.0f;
    int   screen_anim_dir = 1;
    float tab_anim_t = 1.0f;
    int   tab_anim_dir = 1;
    float modal_anim_t = 1.0f;
    float earth_opacity_cur = 0.58f;
    float ui_lerp_k = 0.22f;
    float hub_card_anim[2] = { 0.0f, 0.0f };
    float play_col_alpha[2] = { 1.0f, 1.0f };
    float blade_w1 = 688, blade_w2 = 272, blade_off_h = 300;
    float blade_hover[4] = {};
    uint64_t blade_frame_ms = 0, play_blade_since_ms = 0, confirm_update_until_ms = 0,
             confirm_cancel_update_until_ms = 0, confirm_clean_rebuild_until_ms = 0,
             confirm_uninstall_until_ms = 0, confirm_reset_all_until_ms = 0,
             confirm_rollback_until_ms = 0;
    bool     maint_uninstall_keep_saves = true;
    bool     maint_uninstall_export_zip = true;
    std::string maint_status;
    bool        maint_status_err = false;
    bool        maint_uninstalled = false;
    bool        maint_verify_ran = false;
    acv::maint::VerifyInstallResult maint_verify_res;
    bool        maint_health_valid = false;
    acv::maint::HubHealthReport maint_health;

    /* 10-second Display Change Auto-Revert Modal state */
    bool     disp_revert_active = false;
    int      disp_revert_prev_mode = 0;
    int      disp_revert_prev_display = -1;
    uint64_t disp_revert_deadline_ms = 0;

    /* Async OveredLink Connection Self-Test worker */
    std::thread net_test_thread;
    bool        net_test_busy = false;
    bool        net_test_ran = false;
    bool        net_test_ok = false;
    std::string net_test_summary;

    /* Async Community Server Bookmarks Live Status Browser worker (Task #52) */
    std::thread server_probe_thread;
    bool        server_probe_busy = false;
    bool        server_bookmarks_return_after_save = false;
    int         server_bookmarks_scroll = 0;
    std::map<std::string, acv::ServerLiveStatus> server_live_cache;
    int         vfs_mods_scroll = 0;
    bool        vfs_mods_cache_valid = false;
    std::vector<acv::ModPackInfo> vfs_mods_cache;
    bool        dual_audio_return_after_edit = false;
    bool        dual_audio_cache_valid = false;
    acv::DualAudioMountPlan dual_audio_plan_cache;

    /* F12 Screenshot Corner Toast (works both hidden in-game and in Hub) */
    std::mutex  shot_toast_mtx;
    std::string shot_toast_msg;
    bool        shot_toast_err = false;
    std::atomic<uint64_t> shot_toast_until_ms{0};
    std::atomic<int>      ui_scale_fast{100};
    acv::WorldSaveGuardResult world_guard;
    bool confirm_world_overwrite = false;
    bool world_guard_confirmed = false;
    bool delete_world_armed = false;
    std::string dismissed_motd_id;
    Tab                 tab = Tab::Profiles;
    int                 overlay_page = acv::kOverlayPageDisplay; /* 0=Display/Audio, 1=Controls, 2=Aim, 3=Online */
    int                 selected_profile_row = 0;
    int                 profile_scroll = 0;

    /* Render-thread-only launcher texture cache (slots 1..63 in AcvUiDraw SRV heap) */
    bool                launcher_art_loaded = false;
    int                 tex_grey_earth = 0;
    int                 tex_acv_head   = 0;
    int                 tex_acv_logo   = 0;
    int                 acv_logo_w     = 0;
    int                 acv_logo_h     = 0;
    std::vector<uint8_t> acv_logo_rgba;
    int                 tex_acv_full   = 0;
    int                 tex_acvd_head  = 0;
    int                 tex_acvd_logo  = 0;
    int                 acvd_logo_w    = 0;
    int                 acvd_logo_h    = 0;
    std::vector<uint8_t> acvd_logo_rgba;
    int                 tex_acvd_full  = 0;
    int                 tex_v_chevron  = 0;
    int                 v_chevron_w    = 0;
    int                 v_chevron_h    = 0;
    int                 tex_rmb_icon   = 0;

    /* Stage 2: Native D3D12 offscreen 3D equipped AC preview (async off-thread asset load) */
    AcvAcPreviewD3D12*  ac_preview = nullptr;
    bool                ac_preview_3d_bound = false;
    bool                ac_preview_usrdir_probed = false;
    std::string         ac_preview_usrdir;
    std::string         ac_preview_loaded_key;
    std::string         ac_preview_inflight_key;
    std::string         ac_preview_ac_name;
    uint64_t            ac_preview_start_ms = 0;
    std::mutex          ac_preview_mtx;
    bool                ac_preview_worker_busy = false;
    bool                ac_preview_pending_done = false;
    std::string         ac_preview_pending_key;
    std::unique_ptr<acv::AcRenderScene> ac_preview_pending_scene;
    std::thread         ac_preview_thread;

    /* Parallel 3D equipped AC preview for Armored Core: Verdict Day (slots 6=head, 8=full) */
    AcvAcPreviewD3D12*  acvd_preview = nullptr;
    bool                acvd_preview_3d_bound = false;
    bool                acvd_preview_usrdir_probed = false;
    std::string         acvd_preview_usrdir;
    std::string         acvd_preview_loaded_key;
    std::string         acvd_preview_inflight_key;
    std::string         acvd_preview_ac_name;
    uint64_t            acvd_preview_start_ms = 0;
    std::mutex          acvd_preview_mtx;
    bool                acvd_preview_worker_busy = false;
    bool                acvd_preview_pending_done = false;
    std::string         acvd_preview_pending_key;
    std::unique_ptr<acv::AcRenderScene> acvd_preview_pending_scene;
    std::thread         acvd_preview_thread;

    /* Dynamic per-save 3D Hangar preview override (populated on PlaySelect/SaveManager hover/focus) */
    std::string         preview_target_profile_id;
    bool                preview_target_empty_slot = false;
    bool                workshop_world_selected = true;
    bool                workshop_selection_init = false;

    /* ACVD Save Manager state (UNAC share slot 0..8, ACV->ACVD carryover picker) */
    int                 unac_share_slot = 0;
    int                 acv_carryover_idx = 0;
    std::vector<acv::SaveProfileInfo> acv_carryover_cache;

    struct EmblemTexEntry {
        std::string key;
        int         slot = 0;
    };
    std::vector<EmblemTexEntry> emblem_tex_cache;
    int                 next_emblem_slot = 10;

    /* In-game Online & Friends (Mini-XMB) state */
    int                 social_subtab = 0; /* 0 = Friends, 1 = Recent / Room */
    int                 social_scroll = 0;
    std::string         social_focus_pilot;
    bool                social_invite_mode = false;
    bool                social_invite_sent = false;
    uint64_t            social_invite_room_id = 0;
    std::vector<std::string>       social_visible_list;
    std::vector<std::string>       social_room_members;
    std::vector<acv::SocialInvite> social_invites_cache;
    std::vector<std::string>       social_friend_reqs_cache;

    ModalKind           modal = ModalKind::None;
    int                 rebind_action_idx = -1;
    bool                rebind_gp_wait_release = false;
    uint64_t            rebind_gp_session_gen = 0;
    int                 rebind_gp_pending_bit = -1;
    uint64_t            rebind_gp_pending_since_us = 0;
    std::string         modal_input;
    std::string         modal_target_id;
    std::string         modal_err;
    bool                modal_untouched = false;
    bool                modal_show_pass = false;
    bool                modal_vkb_open = false;
    bool                modal_return_to_auth = false;
    bool                rpcn_auth_keep_local_save = false;
    bool                osk_vkb_open = false;
    int                 vkb_layer = 0; /* 0 = lower, 1 = UPPER, 2 = 123/symbols */
    uint64_t            confirm_quit_until_ms = 0;
    uint64_t            confirm_restart_until_ms = 0;

    acv::OskState       osk;
    bool                osk_host_registered = false;

    std::string         status_msg;
    bool                status_is_err = false;
    uint64_t            status_set_ms = 0;
    int                 status_anchor_action = ACT_NONE;
    int                 status_anchor_param = 0;
    int                 last_tip_action = ACT_NONE;
    int                 last_tip_param = 0;
    /* Delayed floating hover tooltip dwell tracking */
    int                 hover_tip_action = ACT_NONE;
    int                 hover_tip_param = 0;
    bool                hover_tip_stepper = false;
    bool                hover_tip_armed = false;
    uint64_t            hover_tip_since_ms = 0;
    float               hover_tip_x = 0.0f, hover_tip_y = 0.0f, hover_tip_w = 0.0f, hover_tip_h = 0.0f;
    int                 modal_return_action = ACT_NONE;
    int                 modal_return_param = 0;
    uint8_t             modal_return_zone = acv::kNavZoneContent;

    /* Pointer + hit-testing + controller navigation state (updated on render thread, read under mtx) */
    float                         mouse_x = -1.0f;
    float                         mouse_y = -1.0f;
    unsigned                      last_win_w = 1280;
    unsigned                      last_win_h = 720;
    std::vector<HitRect>          hits;
    std::vector<acv::MenuFocusItem> focus_items;
    acv::MenuNavState             nav;
    acv::MenuPadRepeater          pad_repeater;

    /* Render-thread-only D3D12 drawer */
    AcvUiDraw*          ui = nullptr;
    acv::ActivePathsInfo cached_paths;
    bool                cached_paths_valid = false;

    /* Milestone 2: Deferred Hub Boot, Inline 4-Box Setup & Unified Backups/Restore */
    bool                hub_deferred_mode = false;
    bool                hub_boot_completed = false;
    bool                game_files_ready = true;
    bool                game_files_probed = false;
    bool                acvd_files_ready = false;
    bool                acvd_files_probed = false;
    bool                setup_build_started_in_session = false;
    bool                setup_rebuilt_module = false;
    std::string         resolved_eboot_path;
    std::unique_ptr<acv::setup::SetupApp> setup_app;
    std::thread         setup_browse_thread;
    std::atomic<bool>   setup_browse_busy{false};
    uint64_t            setup_cancel_until_ms = 0;
    int                 setup_log_scroll = 0;
    std::vector<acv::Rpcs3SaveCandidate> setup_rpcs3_saves;
    int                 setup_rpcs3_save_idx = 0;
    std::vector<acv::RestoreBackupEntry> restore_backups;
    int                 restore_backups_scroll = 0;
    bool                pad_swap_unlocked = false;
};

MenuState g_menu;
acv::maint::SingleInstanceGuard g_instance_guard;

uint64_t now_steady_ms_early()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void set_status_locked(const std::string& msg, bool is_err = false)
{
    g_menu.status_msg = msg;
    g_menu.status_is_err = is_err;
    g_menu.status_set_ms = now_steady_ms_early();
    g_menu.status_anchor_action = g_menu.last_tip_action;
    g_menu.status_anchor_param = g_menu.last_tip_param;
}

void focus_default_for_overlay_page_locked()
{
    int act = ACT_CYCLE_WINDOW_MODE;
    int param = +1;
    if (g_menu.overlay_page == acv::kOverlayPageControls) {
        act = ACT_CYCLE_CONTROL_SCHEME;
        param = +1;
    } else if (g_menu.overlay_page == acv::kOverlayPageAim) {
        act = ACT_TOGGLE_MOUSE_AIM_MODE;
        param = +1;
    } else if (g_menu.overlay_page == acv::kOverlayPageOnline) {
        act = ACT_SOCIAL_SUBTAB;
        param = 0;
    }
    g_menu.nav.focus_target(act, param, acv::kNavZoneContent);
}

void capture_modal_return_locked()
{
    if (g_menu.nav.pad_focus_active() && g_menu.nav.focused_action() != ACT_NONE) {
        g_menu.modal_return_action = g_menu.nav.focused_action();
        g_menu.modal_return_param  = g_menu.nav.focused_param();
        g_menu.modal_return_zone   = g_menu.nav.focused_zone();
    } else if (g_menu.last_tip_action != ACT_NONE) {
        g_menu.modal_return_action = g_menu.last_tip_action;
        g_menu.modal_return_param  = g_menu.last_tip_param;
        g_menu.modal_return_zone   = acv::kNavZoneContent;
    } else {
        g_menu.modal_return_action = ACT_NONE;
        g_menu.modal_return_param  = 0;
        g_menu.modal_return_zone   = acv::kNavZoneContent;
    }
}

void restore_focus_after_modal_locked(bool activate_pad)
{
    g_menu.hits.clear();
    g_menu.focus_items.clear();
    g_menu.nav.reset(activate_pad);
    if (g_menu.mode == Mode::PrebootMenu) {
        if (g_menu.modal_return_action != ACT_NONE) {
            g_menu.nav.focus_target(g_menu.modal_return_action, g_menu.modal_return_param,
                                    g_menu.modal_return_zone);
        } else {
            g_menu.nav.focus_target(g_menu.blade == 3 ? ACT_SETTINGS_TAB : ACT_LAUNCH,
                                    g_menu.blade == 3 ? g_menu.settings_tab : 0);
        }
    } else if (g_menu.mode == Mode::InGameOverlay) {
        if (g_menu.modal_return_action != ACT_NONE) {
            g_menu.nav.focus_target(g_menu.modal_return_action, g_menu.modal_return_param,
                                    g_menu.modal_return_zone);
        } else {
            focus_default_for_overlay_page_locked();
        }
    }
    g_menu.modal_return_action = ACT_NONE;
}

void apply_live_settings_locked();

void save_config_locked()
{
    if (g_menu.maint_uninstalled || g_menu.cfg.safe_mode_active) return;
    std::string err;
    if (!acv::config_save(g_menu.cfg, &err)) {
        set_status_locked(err.empty() ? "Failed saving acv_launcher.ini" : err, true);
    }
}

/* ACVD does not record playtime in GPROG.DAT (Issue #17). Track elapsed
 * session time in <profile_dir>/overedv_playtime.txt, flushing every 60s
 * and on Return to Launcher / Quit / RSX shutdown. */
struct AcvdPlaytimeTracker {
    std::mutex mtx;
    std::string profile_dir;
    std::chrono::steady_clock::time_point last_flush{};
    std::atomic<bool> active{false};
};
static AcvdPlaytimeTracker g_acvd_playtime;

static void acvd_playtime_start(const std::string& profile_dir)
{
    if (profile_dir.empty()) return;
    std::lock_guard<std::mutex> lk(g_acvd_playtime.mtx);
    g_acvd_playtime.profile_dir = profile_dir;
    g_acvd_playtime.last_flush = std::chrono::steady_clock::now();
    g_acvd_playtime.active.store(true, std::memory_order_release);
}

static void acvd_playtime_flush(bool periodic_only = false)
{
    if (!g_acvd_playtime.active.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_acvd_playtime.mtx);
    if (!g_acvd_playtime.active.load(std::memory_order_relaxed) ||
        g_acvd_playtime.profile_dir.empty()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(now - g_acvd_playtime.last_flush).count();
    if (periodic_only && elapsed < 60.0) return;
    if (elapsed >= 1.0) {
        acv::add_acvd_playtime_sidecar(g_acvd_playtime.profile_dir, elapsed);
        g_acvd_playtime.last_flush = now;
    }
}

void trigger_restart(const std::string& default_savedata_dir, bool skip_menu, bool clear_launcher_pad_keys)
{
    acvd_playtime_flush(false);
#ifndef _WIN32
    acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
    g_instance_guard.release();
    std::ifstream in("/proc/self/cmdline", std::ios::binary);
    std::vector<std::string> args;
    if (in.is_open()) {
        std::string buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        size_t pos = 0;
        while (pos < buf.size()) {
            size_t nul = buf.find('\0', pos);
            if (nul == std::string::npos) nul = buf.size();
            if (nul > pos) args.push_back(buf.substr(pos, nul - pos));
            pos = nul + 1;
        }
    }
    if (!args.empty()) {
        std::vector<char*> argv_ptrs;
        argv_ptrs.reserve(args.size() + 1);
        for (auto& s : args) argv_ptrs.push_back(s.data());
        argv_ptrs.push_back(nullptr);

        /* Build an explicit envp snapshot instead of mutating environ via setenv/unsetenv
         * while worker threads may still be reading getenv(). */
        const bool hub_mode_argv = (args.size() <= 1u || (!args[1].empty() && args[1][0] == '-'));
        const bool drop_title_launch_env = hub_mode_argv && !skip_menu;
        const char* env_dd_raw = std::getenv("OVEREDV_DATA_DIR");
        const std::string env_dd = env_dd_raw ? std::string(env_dd_raw) : std::string();
        const char* env_pm_raw = std::getenv("OVEREDV_PORTABLE_MODE");
        const std::string custom_ov = acv::maint::read_custom_data_dir_override();
        /* Drop OVEREDV_DATA_DIR only when AppRun/launcher auto-populated it (OVEREDV_PORTABLE_MODE
         * present) or when Storage & Maintenance migrated to a different custom data dir.
         * Keep explicit caller-provided OVEREDV_DATA_DIR intact across Return to Launcher! */
        const bool drop_data_dir_env =
            (env_pm_raw && env_pm_raw[0]) ||
            (!custom_ov.empty() && !env_dd.empty() && custom_ov != env_dd);

        std::vector<std::string> env_store;
        auto should_drop = [&](const std::string& kv) -> bool {
            const size_t eq = kv.find('=');
            const std::string k = (eq == std::string::npos) ? kv : kv.substr(0, eq);
            if (k == "ACV_INTERNAL_REEXEC" || k == "ACV_SKIP_MENU" || k == "PAD_FILE" || k == "ACV_AUTOPAD" ||
                k == "RPCN_PASSWORD" || k == "RPCN_TOKEN" || k == "RPCN_SERVER" || k == "RPCN_USERNAME" ||
                k == "RPCN_INSECURE_TLS" || k == "PSNR_SERVER" || k == "PS3_NET_ONLINE" ||
                k == "PS3_NP_ONLINE_ID" || k == "ACV_NET_MODE" || k == "ACV_SERVER_PROTO" ||
                k == "ACV_SERVER_HOST" || k == "ACV_SERVER_PORT" || k == "RSX_SCALE" || k == "RSX_AA" ||
                k == "RSX_OUTFILTER" || k == "RSX_ANISO" || k == "ACV_60FPS" || k == "ACV_90FPS" ||
                k == "ACV_120FPS" || k == "ACV_SP_60FPS" || k == "VBLANK_MHZ" || k == "ACV_GAMEPLAY_VBLANK_MHZ" ||
                k == "VKD3D_VULKAN_DEVICE" || k == "RSX_GPU_ADAPTER" ||
                k == "ACV_REGULATION_URL" || k == "ACV_REGULATION_PUBKEY" ||
                k == "OVEREDV_PORTABLE_MODE" || k == "OVEREDV_SAFE_MODE")
                return true;
            if (drop_data_dir_env && k == "OVEREDV_DATA_DIR") return true;
            if (drop_title_launch_env &&
                (k == "OVERED_TITLE" || k == "PS3_GAME_MODULE" || k == "ACV_EBOOT" ||
                 k == "PS3_VFS_ROOT" || k == "PS3_HDD0_ROOT" || k == "PS3_HDD1_ROOT" ||
                 k == "PS3_SAVEDATA_ROOT" || k == "PS3_SAVEDATA_IMPORT_ROOT" ||
                 k == "ACV_DEFAULT_SAVEDATA_ROOT" ||
                 k == "PS3_SHADER_CACHE" || k == "PS3_NP_COMM_ID" || k == "PS3_NP_SERVICE_ID" ||
                 k == "PS3_NP_PRESENCE_TITLE" || k == "PS3_NP_PRESENCE_COMMENT" ||
                 k == "SPURS_ROUND_NOTIFY_SKIP" || k == "PS3_LIBSRE_IMAGE" ||
                 k == "PS3_LIBSPURS_JQ_IMAGE" || k == "PS3_RIF_KEY" || k == "PS3_TITLE"))
                return true;
            if (!skip_menu && k == "PS3_SAVEDATA_IMPORT_ROOT") return true;
            if (!drop_title_launch_env && !default_savedata_dir.empty()) {
                if (g_menu.selected_title == overed::TitleId::Acvd && k == "PS3_SAVEDATA_ROOT") return true;
                if (k == "PS3_SAVEDATA_ROOT" || k == "ACV_DEFAULT_SAVEDATA_ROOT") return true;
            }
            if (clear_launcher_pad_keys && (k == "PAD_KEYS" || k == "ACV_LAUNCHER_PAD_KEYS")) return true;
            if (k == "ACV_LAUNCHER_PAD_MAP" ||
                (std::getenv("ACV_LAUNCHER_PAD_MAP") && std::strcmp(std::getenv("ACV_LAUNCHER_PAD_MAP"), "1") == 0 && k == "PAD_MAP"))
                return true;
            if (k == "ACV_LAUNCHER_JQ_NATIVE" ||
                (std::getenv("ACV_LAUNCHER_JQ_NATIVE") && std::strcmp(std::getenv("ACV_LAUNCHER_JQ_NATIVE"), "1") == 0 && k == "ACV_JQ_NATIVE"))
                return true;
            return false;
        };
        if (environ) {
            for (char** ep = environ; *ep; ++ep) {
                std::string kv(*ep);
                if (skip_menu && hub_mode_argv && kv.rfind("OVERED_TITLE=", 0) == 0) continue;
                if (!should_drop(kv)) env_store.push_back(std::move(kv));
            }
        }
        if (skip_menu && hub_mode_argv) {
            env_store.push_back(std::string("OVERED_TITLE=") +
                                (g_menu.selected_title == overed::TitleId::Acvd ? "acvd" : "acv"));
        }
        if (!drop_title_launch_env && !default_savedata_dir.empty()) {
            if (g_menu.selected_title != overed::TitleId::Acvd) {
                env_store.push_back("PS3_SAVEDATA_ROOT=" + default_savedata_dir);
            }
            env_store.push_back("ACV_DEFAULT_SAVEDATA_ROOT=" + default_savedata_dir);
        }
        env_store.push_back("ACV_INTERNAL_REEXEC=1");
        env_store.push_back(std::string("ACV_SKIP_MENU=") + (skip_menu ? "1" : "0"));
        std::vector<char*> envp_ptrs;
        envp_ptrs.reserve(env_store.size() + 1);
        for (auto& s : env_store) envp_ptrs.push_back(s.data());
        envp_ptrs.push_back(nullptr);

        std::fflush(stdout);
        std::fflush(stderr);
        execve("/proc/self/exe", argv_ptrs.data(), envp_ptrs.data());
        std::fprintf(stderr, "[ACV-Menu] restart execve failed; exiting cleanly.\n");
        std::fflush(stderr);
    }
#else
    // Keep setup as the host's supervisor so an update request (43) still has
    // a receiver after returning to the launcher. Setup relaunches the host
    // with a fresh environment for 44 (launcher), 45 (straight to ACV), or
    // 47 (straight to ACVD).
    (void)default_savedata_dir;
    (void)clear_launcher_pad_keys;
    const int exit_code = !skip_menu ? 44
        : (g_menu.selected_title == overed::TitleId::Acvd ? 47 : 45);
    acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
    g_instance_guard.release();
    std::fflush(nullptr);
    std::_Exit(exit_code);

#endif
    acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
    std::_Exit(0);
}

void trigger_update_relaunch(const std::string &relaunch_path)
{
    acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
    g_instance_guard.release();
    std::fflush(nullptr);
#ifdef _WIN32
    (void)relaunch_path;
    std::_Exit(43);
#else
    if (relaunch_path.empty())
        return;
    // This is the swapped AppImage, never the currently mounted /proc/self/exe.
    const char *original = std::getenv("OVEREDV_ORIG_LD_LIBRARY_PATH");
    if (original)
        setenv("LD_LIBRARY_PATH", original, 1);
    else
        unsetenv("LD_LIBRARY_PATH");
    unsetenv("APPIMAGE");
    unsetenv("APPDIR");
    unsetenv("ARGV0");
    setenv("ACV_INTERNAL_REEXEC", "1", 1);
    char *args[] = {const_cast<char *>(relaunch_path.c_str()), nullptr};
    execv(relaunch_path.c_str(), args);
    // A failed exec is still a live session.
    acv::diagnostics_begin_session(acv::resolve_active_paths(g_menu.cfg).data_dir, OVEREDV_VERSION_STR);
    set_status_locked("Update restart failed; restart the AppImage manually", true);
#endif
}

struct ResolvedGameFiles {
    bool        ready = false;
    std::string data_dir;
    std::string gamedata_dir;
    std::string game_module;
    std::string eboot;
    std::string vfs_root;
    std::string libsre;
    std::string libspurs_jq;
    std::string dev_flash;
};

void parse_paths_env_file(const std::filesystem::path& env_path,
                          std::map<std::string, std::string>& kv)
{
    std::ifstream in(env_path);
    if (!in) return;
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
        size_t p = 0;
        while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
        if (p >= line.size() || line[p] == '#') continue;
        if (line.compare(p, 7, "export ") == 0) p += 7;
        const size_t eq = line.find('=', p);
        if (eq == std::string::npos || eq == p) continue;
        std::string key = line.substr(p, eq - p);
        std::string val = line.substr(eq + 1);
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
            val = val.substr(1, val.size() - 2);
        } else if (val.size() >= 2 && val.front() == '\'' && val.back() == '\'') {
            val = val.substr(1, val.size() - 2);
            /* Unescape POSIX shell single-quote apostrophe sequences ('"'"' and '\''). */
            auto replace_all = [&](const char* from, const char* to) {
                const size_t flen = std::strlen(from);
                const size_t tlen = std::strlen(to);
                size_t pos = 0;
                while ((pos = val.find(from, pos)) != std::string::npos) {
                    val.replace(pos, flen, to, tlen);
                    pos += tlen;
                }
            };
            replace_all("'\"'\"'", "'");
            replace_all("'\\''", "'");
        }
        if (!val.empty()) kv[key] = val;
    }
}

void sync_welcome_skip_boot_nags(bool enabled)
{
    acv::welcome_set_skip_boot_nags(enabled);
#ifdef PS3_GAME_SPLIT
    acvd::welcome_set_skip_boot_nags(enabled);
#endif
}

ResolvedGameFiles probe_game_files_locked(overed::TitleId tid)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    ResolvedGameFiles r;
    const auto& tdesc = overed::title_descriptor(tid);
    const auto ap = acv::resolve_active_paths(g_menu.cfg);
    const fs::path cwd = fs::current_path(ec);
    std::string base_dir;
    if (const char* d = std::getenv("OVEREDV_DATA_DIR"); d && *d) {
        base_dir = d;
    } else {
        base_dir = ap.data_dir;
        /* When running a split-host binary from <repo>/work/build_host/OveredV (or <repo>/build/OveredV)
         * without OVEREDV_DATA_DIR, ap.data_dir points to the build subfolder rather than <repo>,
         * hiding sibling <repo>/acvd installs. Fall back to acv_gamedata_root/.. or cwd if that root
         * actually hosts the requested title's files. */
        const fs::path cand_ap = acv::setup::u8_path(base_dir);
        const fs::path cand_ap_t = overed::title_root_dir(cand_ap, tid);
        const std::string probe_mod = overed::title_module_filename(tid);
        if (!fs::is_regular_file(cand_ap_t / "gamedata" / tdesc.paths_env_name, ec) &&
            !fs::is_regular_file(cand_ap_t / probe_mod, ec)) {
            std::vector<fs::path> alt_roots;
            if (!g_menu.cfg.acv_gamedata_root.empty()) {
                alt_roots.push_back(acv::setup::u8_path(g_menu.cfg.acv_gamedata_root).parent_path());
            }
            if (!cwd.empty()) {
                alt_roots.push_back(cwd);
            }
            for (const auto& ar : alt_roots) {
                if (ar.empty()) continue;
                const fs::path ar_t = overed::title_root_dir(ar, tid);
                if (fs::is_regular_file(ar_t / "gamedata" / tdesc.paths_env_name, ec) ||
                    fs::is_regular_file(ar_t / probe_mod, ec)) {
                    base_dir = acv::setup::path_u8(ar);
                    break;
                }
            }
        }
    }
    if (base_dir.empty()) {
        base_dir = acv::setup::path_u8(cwd);
    }
    const fs::path base_dd = acv::setup::u8_path(base_dir);
    const fs::path dd = overed::title_root_dir(base_dd, tid);
    const fs::path gd = dd / "gamedata";
    const fs::path cwd_t = overed::title_root_dir(cwd, tid);
    r.data_dir = acv::setup::path_u8(dd);
    r.gamedata_dir = acv::setup::path_u8(gd);

    std::map<std::string, std::string> env_kv;
    if (!fs::is_regular_file(gd / tdesc.paths_env_name, ec) &&
        fs::is_regular_file(cwd_t / "gamedata" / tdesc.paths_env_name, ec)) {
        parse_paths_env_file(cwd_t / "gamedata" / tdesc.paths_env_name, env_kv);
    }
    parse_paths_env_file(gd / tdesc.paths_env_name, env_kv);
    const bool env_matches_tid = (overed::active_title_from_env() == tid);
    auto pick_file = [&](const char* env_key, const std::vector<fs::path>& cands) -> std::string {
        if (env_matches_tid) {
            if (const char* ev = std::getenv(env_key); ev && *ev && fs::is_regular_file(acv::setup::u8_path(ev), ec)) {
                return ev;
            }
        }
        auto it = env_kv.find(env_key);
        if (it != env_kv.end() && fs::is_regular_file(acv::setup::u8_path(it->second), ec)) {
            return it->second;
        }
        for (const auto& c : cands) {
            if (!c.empty() && fs::is_regular_file(c, ec)) return acv::setup::path_u8(c);
        }
        return "";
    };
    auto pick_dir = [&](const char* env_key, const char* req_sub, const std::vector<fs::path>& cands) -> std::string {
        auto ok_d = [&](const fs::path& p) {
            if (p.empty() || !fs::is_directory(p, ec)) return false;
            return !req_sub || !req_sub[0] || fs::is_directory(p / req_sub, ec);
        };
        if (env_matches_tid) {
            if (const char* ev = std::getenv(env_key); ev && *ev && ok_d(acv::setup::u8_path(ev))) {
                return ev;
            }
        }
        auto it = env_kv.find(env_key);
        if (it != env_kv.end() && ok_d(acv::setup::u8_path(it->second))) {
            return it->second;
        }
        for (const auto& c : cands) {
            if (ok_d(c)) return acv::setup::path_u8(c);
        }
        return "";
    };

    const std::string mod_fn = overed::title_module_filename(tid);
    r.game_module = pick_file("PS3_GAME_MODULE", { dd / mod_fn, cwd_t / mod_fn, cwd / "work" / "build_host" / mod_fn });
    r.eboot       = pick_file("ACV_EBOOT",       { dd / "work" / "game" / "EBOOT.elf", gd / "EBOOT.elf", dd / "EBOOT.elf", cwd_t / "work" / "game" / "EBOOT.elf" });
    r.vfs_root    = pick_dir("PS3_VFS_ROOT", "PS3_GAME", { gd, dd / "game", dd, cwd_t / "gamedata", cwd_t });
    r.libsre      = pick_file("PS3_LIBSRE_IMAGE",      { dd / "work" / "libsre" / "libsre_image.bin", cwd_t / "work" / "libsre" / "libsre_image.bin" });
    r.libspurs_jq = pick_file("PS3_LIBSPURS_JQ_IMAGE", { dd / "work" / "libspurs_jq" / "libspurs_jq_image.bin", cwd_t / "work" / "libspurs_jq" / "libspurs_jq_image.bin" });
    (void)acv::maint::ensure_staged_flash_mp3_pic(acv::setup::path_u8(base_dd), tid);
    if (cwd != base_dd) {
        (void)acv::maint::ensure_staged_flash_mp3_pic(acv::setup::path_u8(cwd), tid);
    }
    r.dev_flash   = pick_dir("PS3_DEV_FLASH", "", { gd / "dev_flash", base_dd / "gamedata" / "dev_flash", cwd / "gamedata" / "dev_flash" });

    bool ok = !r.eboot.empty() && !r.vfs_root.empty() && !r.libsre.empty() && !r.libspurs_jq.empty();
#ifdef PS3_GAME_SPLIT
    if (r.game_module.empty()) ok = false;
#endif
    if (ok && !r.game_module.empty()) {
        const fs::path mf = acv::setup::u8_path(r.game_module).parent_path() / "build_manifest.json";
        if (fs::is_regular_file(mf, ec)) {
            std::ifstream in(mf);
            std::string txt((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            const int abi = static_cast<int>(acv::setup::json_get_number(txt, "abi", 0.0));
            const int spu = static_cast<int>(acv::setup::json_get_number(txt, "spu_schema", 0.0));
            const std::string mf_tid = acv::setup::json_get_string(txt, "title_id");
            if (abi != tdesc.expected_abi || spu != tdesc.expected_spu_schema) ok = false;
            if (!mf_tid.empty() && mf_tid != tdesc.title_id) ok = false;
        }
    }
    /* If boot_main already loaded this title's module & ELF before acv_launcher_prework(),
     * its files are live in-process even if EBOOT came from argv[1] instead of ACV_EBOOT. */
    if (!g_menu.hub_deferred_mode && env_matches_tid) {
        ok = true;
    }
    r.ready = ok;
    if (tid == overed::TitleId::Acvd) {
        g_menu.acvd_files_ready = ok;
        g_menu.acvd_files_probed = true;
    } else {
        g_menu.game_files_ready = ok;
        g_menu.game_files_probed = true;
    }
    if (tid == g_menu.selected_title) {
        g_menu.resolved_eboot_path = r.eboot;
    }
    return r;
}

void apply_resolved_game_env(const ResolvedGameFiles& r, overed::TitleId tid = g_menu.selected_title)
{
    const auto& tdesc = overed::title_descriptor(tid);
    const bool is_acvd = (tid == overed::TitleId::Acvd);
    if (r.ready) {
        static int s_last_logged_tid = -1;
        const int tid_i = static_cast<int>(tid);
        if (s_last_logged_tid != tid_i) {
            s_last_logged_tid = tid_i;
            std::fprintf(stderr, "[OveredV] Selected title runtime: %s (Host OveredV %s)\n",
                         overed::title_version_summary(tid, OVEREDV_VERSION_STR).c_str(),
                         OVEREDV_VERSION_STR);
            std::fflush(stderr);
        }
    }
    if (!r.game_module.empty()) ps3_setenv("PS3_GAME_MODULE", r.game_module.c_str());
    if (!r.vfs_root.empty())    ps3_setenv("PS3_VFS_ROOT", r.vfs_root.c_str());
    if (!r.libsre.empty())      ps3_setenv("PS3_LIBSRE_IMAGE", r.libsre.c_str());
    if (!r.libspurs_jq.empty()) ps3_setenv("PS3_LIBSPURS_JQ_IMAGE", r.libspurs_jq.c_str());
    if (!r.dev_flash.empty())   ps3_setenv("PS3_DEV_FLASH", r.dev_flash.c_str());
    if (!r.gamedata_dir.empty()) {
        const auto gd = acv::setup::u8_path(r.gamedata_dir);
        std::error_code ec;
        std::filesystem::create_directories(gd / "dev_hdd0", ec);
        std::filesystem::create_directories(gd / "dev_hdd1" / "cache", ec);
        std::filesystem::path save_root = gd / "savedata";
        if (is_acvd) {
            if (g_menu.cfg.save_title_is_acvd) {
                const std::string prof_dir = acv::active_profile_savedata_dir(g_menu.cfg);
                if (!prof_dir.empty()) save_root = acv::setup::u8_path(prof_dir);
            } else if (!g_menu.cfg.acvd_active_profile.empty() &&
                       g_menu.cfg.acvd_active_profile != "default") {
                const auto cand = gd / "profiles" / acv::setup::u8_path(g_menu.cfg.acvd_active_profile);
                if (std::filesystem::is_directory(cand, ec)) save_root = cand;
            }
        }
        if (!is_acvd) {
            const std::string prof_dir = acv::active_profile_savedata_dir(g_menu.cfg);
            if (!prof_dir.empty() && !g_menu.cfg.save_title_is_acvd) save_root = acv::setup::u8_path(prof_dir);
        }
        std::filesystem::create_directories(save_root, ec);
        if (!g_menu.cli_hdd0_override || is_acvd != (g_menu.loaded_title == overed::TitleId::Acvd)) {
            ps3_setenv("PS3_HDD0_ROOT", acv::setup::path_u8(gd / "dev_hdd0").c_str());
        }
        if (!g_menu.cli_hdd1_override || is_acvd != (g_menu.loaded_title == overed::TitleId::Acvd)) {
            ps3_setenv("PS3_HDD1_ROOT", acv::setup::path_u8(gd / "dev_hdd1").c_str());
        }
        if (!g_menu.cli_savedata_override || is_acvd != (g_menu.loaded_title == overed::TitleId::Acvd)) {
            ps3_setenv("PS3_SAVEDATA_ROOT", acv::setup::path_u8(save_root).c_str());
        }
        if (is_acvd) {
            const char* cur_imp = std::getenv("PS3_SAVEDATA_IMPORT_ROOT");
            if (!cur_imp || !*cur_imp) {
                const auto st = acv::inspect_acv_carryover_status(g_menu.cfg, acv::setup::path_u8(save_root));
                if (!st.disabled && st.has_acv_source && !st.source_dir.empty()) {
                    acv::ensure_acv_import_slot_metadata(st.source_dir);
                    ps3_setenv("PS3_SAVEDATA_IMPORT_ROOT", st.source_dir.c_str());
                    std::fprintf(stderr,
                        "[ACV-Menu] ACV -> ACVD read-only virtual save transfer mounted: '%s' (%s, acvd_registered=%d)\n",
                        st.source_profile_id.c_str(), st.source_dir.c_str(), st.acvd_registered ? 1 : 0);
                }
            }
        } else {
            ps3_setenv("PS3_SAVEDATA_IMPORT_ROOT", "");
        }
    }
    if (!r.data_dir.empty() &&
        (!g_menu.cli_shader_cache_override || is_acvd != (g_menu.loaded_title == overed::TitleId::Acvd))) {
        const auto sc = acv::setup::u8_path(r.data_dir) / "shader_cache";
        std::error_code ec;
        std::filesystem::create_directories(sc, ec);
        ps3_setenv("PS3_SHADER_CACHE", acv::setup::path_u8(sc).c_str());
    }
    auto set_default_env = [](const char* k, const char* v) {
        const char* cur = std::getenv(k);
        if (!cur || !*cur) ps3_setenv(k, v);
    };
    if (!r.gamedata_dir.empty()) {
        std::map<std::string, std::string> env_kv;
        parse_paths_env_file(acv::setup::u8_path(r.gamedata_dir) / tdesc.paths_env_name, env_kv);
        if (!g_menu.cli_rif_key_override || is_acvd != (g_menu.loaded_title == overed::TitleId::Acvd)) {
            auto it_rif = env_kv.find("PS3_RIF_KEY");
            if (it_rif != env_kv.end() && it_rif->second.size() == 32u) {
                ps3_setenv("PS3_RIF_KEY", it_rif->second.c_str());
            } else {
                /* Never leak a RIF key across titles when the active title has none. */
                ps3_setenv("PS3_RIF_KEY", "");
            }
        }
    }
    ps3_setenv("OVERED_TITLE", tdesc.key);
    ps3_setenv("PS3_NP_COMM_ID", tdesc.np_comm_id);
    ps3_setenv("PS3_NP_SERVICE_ID", tdesc.np_service_id);
    ps3_setenv("PS3_NP_PRESENCE_TITLE", tdesc.presence_title);
    ps3_setenv("PS3_TITLE", is_acvd ? "OveredV - Armored Core: Verdict Day"
                                    : "OveredV - Armored Core V");
    set_default_env("SPU_INTERP_UNLIFTED", "1");
    set_default_env("YDKJ_NO_REENTRY_ISO", "1");
    set_default_env("SPURS_PM_SONY_ABI", "1");
    set_default_env("SPURS_PM_YIELD_AFTER", "64");
    set_default_env("SPURS_BOOST_MULTI_SPUS", "4");
    ps3_setenv("SPURS_ROUND_NOTIFY_SKIP",
               is_acvd ? "48859180,01E28F80,01E29000,01E29080"
                       : "40459180,01D7A980,01D7AA00");
    set_default_env("GCM_JUMP_PARK_WAIT_MS", "3000");
    set_default_env("RSX_WRITE_COLOR_MAX_LOCAL_PX", "65536");
    set_default_env("LIBSRE_LLE", "1");
    set_default_env("LIBSRE_LLE_ONLY",
        "0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,"
        "C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F");
}

void refresh_setup_rpcs3_saves_locked()
{
    std::string hint;
    if (g_menu.setup_app) {
        std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
        hint = !g_menu.setup_app->override_rpcs3.empty() ? g_menu.setup_app->override_rpcs3 : g_menu.setup_app->scan.rpcs3_bin;
    }
    g_menu.setup_rpcs3_saves = acv::discover_rpcs3_saves(g_menu.cfg, hint);
    if (g_menu.setup_rpcs3_save_idx >= static_cast<int>(g_menu.setup_rpcs3_saves.size())) {
        g_menu.setup_rpcs3_save_idx = 0;
    }
    if (g_menu.setup_app) {
        std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
        if (!g_menu.setup_rpcs3_saves.empty()) {
            const auto& cand = g_menu.setup_rpcs3_saves[static_cast<size_t>(g_menu.setup_rpcs3_save_idx)];
            g_menu.setup_app->override_rpcs3_save = cand.savedata_root;
        }
    }
}

void ensure_setup_app_initialized_locked()
{
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!g_menu.setup_app) {
        g_menu.setup_app = std::make_unique<acv::setup::SetupApp>();
        auto& app = *g_menu.setup_app;
        const auto ap = acv::resolve_active_paths(g_menu.cfg);
        app.data_dir = ap.data_dir;
        if (app.data_dir.empty()) {
            if (const char* d = std::getenv("OVEREDV_DATA_DIR"); d && *d) app.data_dir = d;
            else app.data_dir = acv::setup::path_u8(fs::current_path(ec));
        }
        app.src_root = acv::setup::find_overedv_src_root(
            std::getenv("OVEREDV_SRC_ROOT") ? std::getenv("OVEREDV_SRC_ROOT") : "",
            app.data_dir);
        app.builder_script = acv::setup::path_u8(acv::setup::u8_path(app.src_root) / "scripts" / "overedv_builder.py");
        if (const char* pr = std::getenv("OVEREDV_PS3RECOMP_DIR"); pr && *pr) {
            app.ps3recomp_dir = pr;
        } else {
            const fs::path prp = acv::setup::u8_path(app.src_root) / "ps3recomp";
            if (fs::is_directory(prp, ec)) app.ps3recomp_dir = acv::setup::path_u8(prp);
        }
        acv::setup::cleanup_aborted_iso_extracts(app.data_dir);
        acv::setup::cleanup_aborted_iso_extracts(
            acv::setup::path_u8(overed::title_root_dir(acv::setup::u8_path(app.data_dir), overed::TitleId::Acvd)));
        app.title_id = g_menu.selected_title;
        refresh_setup_rpcs3_saves_locked();
    }
    if (!g_menu.setup_app->worker_running.load()) {
        g_menu.setup_app->set_title(g_menu.selected_title);
        bool need_scan = false;
        {
            std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
            need_scan = (!g_menu.setup_app->scan.loaded &&
                         g_menu.setup_app->mode == acv::setup::ViewMode::Configure);
        }
        if (need_scan) {
            g_menu.setup_app->start_scan();
        }
    }
}

void open_inline_setup_locked()
{
    ensure_setup_app_initialized_locked();
    refresh_setup_rpcs3_saves_locked();
    if (g_menu.preboot_screen == PrebootScreen::GameHub || g_menu.preboot_screen == PrebootScreen::PlaySelect) {
        g_menu.preboot_prev_screen = g_menu.preboot_screen;
    }
    g_menu.preboot_screen = PrebootScreen::InlineSetup;
    g_menu.screen_anim_dir = 1;
    g_menu.screen_anim_t = 0.0f;
    g_menu.hover_tip_armed = false;
    g_menu.hits.clear();
    g_menu.focus_items.clear();
    g_menu.nav.focus_target(ACT_SETUP_BROWSE_DISC, 0, acv::kNavZoneContent);
}

void start_setup_browse_locked(int action_id, int param = 0)
{
    ensure_setup_app_initialized_locked();
    if (!g_menu.setup_app || g_menu.setup_browse_busy.exchange(true)) return;
    if (g_menu.setup_browse_thread.joinable()) {
        std::thread old_t = std::move(g_menu.setup_browse_thread);
        g_menu.mtx.unlock();
        old_t.join();
        g_menu.mtx.lock();
    }
    void* hwnd = rsx_d3d12_hwnd();
    const overed::TitleId browse_tid = g_menu.selected_title;
    g_menu.setup_browse_thread = std::thread([action_id, param, hwnd, browse_tid]() {
        const auto& bdesc = overed::title_descriptor(browse_tid);
        acv::setup::OsPickResult res;
        if (action_id == ACT_SETUP_BROWSE_DISC) {
            const std::string prompt = std::string("Select ") + bdesc.display_name + " (" + bdesc.title_id + ") Disc Folder (contains PS3_GAME)";
            res = acv::setup::pick_os_path_native(hwnd, false, prompt.c_str());
        } else if (action_id == ACT_SETUP_BROWSE_ISO) {
            const std::string prompt = std::string("Select Decrypted ") + bdesc.display_name + " ISO";
            res = acv::setup::pick_os_path_native(hwnd, true, prompt.c_str(),
                                                  "PS3 ISO Image (*.iso *.ISO);;All Files (*)",
                                                  "PS3 ISO Image | *.iso *.ISO",
                                                  L"PS3 ISO Image (*.iso)\0*.iso\0All Files (*.*)\0*.*\0");
        } else if (action_id == ACT_SETUP_BROWSE_UPDATE) {
            const std::string prompt = std::string("Select Update ") + bdesc.update_version + " PKG, EBOOT.BIN, or EBOOT.elf";
            res = acv::setup::pick_os_path_native(hwnd, true, prompt.c_str(),
                                                  "Update PKG / EBOOT (*.pkg *.PKG *.BIN *.bin *.elf *.ELF);;All Files (*)",
                                                  "Update PKG / EBOOT | *.pkg *.PKG *.BIN *.bin *.elf *.ELF",
                                                  L"Update / EBOOT (*.pkg;*.bin;*.elf)\0*.pkg;*.bin;*.elf\0All Files (*.*)\0*.*\0");
        } else if (action_id == ACT_SETUP_BROWSE_RPCS3) {
            res = acv::setup::pick_os_path_native(hwnd, true,
                                                  "Select RPCS3 Emulator (rpcs3.AppImage / rpcs3 / rpcs3.exe)",
                                                  "RPCS3 (*.AppImage *.appimage *rpcs3* *RPCS3*);;All Files (*)",
                                                  "RPCS3 Executable | *.AppImage *.appimage *rpcs3* *RPCS3*",
                                                  L"RPCS3 Executable (rpcs3.exe)\0*rpcs3*.exe;*.exe\0All Files (*.*)\0*.*\0");
        } else if (action_id == ACT_SETUP_BROWSE_FW) {
            if (param == 1) {
                res = acv::setup::pick_os_path_native(hwnd, true,
                                                      "Select Sony PS3 Firmware File (PS3UPDAT.PUP)",
                                                      "PS3 Firmware PUP (*.PUP *.pup);;All Files (*)",
                                                      "PS3 Firmware PUP | *.PUP *.pup",
                                                      L"PS3 Firmware PUP (*.pup)\0*.pup\0All Files (*.*)\0*.*\0");
            } else {
                res = acv::setup::pick_os_path_native(hwnd, false, "Select PS3 dev_flash or Firmware Folder");
            }
        } else if (action_id == ACT_SETUP_CHANGE_DATA_DIR) {
            res = acv::setup::pick_os_path_native(hwnd, false, "Select OveredV Install / Data Folder");
        } else if (action_id == ACT_MAINT_MOVE_DATA_DIR) {
            res = acv::setup::pick_os_path_native(hwnd, false, "Select Empty Destination Folder for OveredV Data");
        } else if (action_id == ACT_MAINT_IMPORT_SETTINGS) {
            res = acv::setup::pick_os_path_native(hwnd, true, "Select Exported OveredV Settings (.ini)",
                                                  "OveredV Settings INI (*.ini *.INI);;All Files (*)",
                                                  "OveredV Settings INI | *.ini *.INI",
                                                  L"OveredV Settings (*.ini)\0*.ini\0All Files (*.*)\0*.*\0");
        }
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        g_menu.setup_browse_busy.store(false);
        if (!res.backend_available) {
            set_status_locked("No file picker found (install zenity or kdialog on Linux)", true);
            if (g_menu.modal == ModalKind::Maintenance) {
                g_menu.maint_status = "No native folder picker found (install zenity or kdialog on Linux).";
                g_menu.maint_status_err = true;
            }
            return;
        }
        if (res.path.empty()) return;
        if (action_id == ACT_MAINT_IMPORT_SETTINGS) {
            const std::string ini_path = g_menu.cfg.ini_path;
            g_menu.mtx.unlock();
            const acv::maint::MaintenanceResult mres = acv::maint::import_settings_ini(res.path, ini_path);
            g_menu.mtx.lock();
            if (mres.ok) {
                acv::config_reset_all_settings(g_menu.cfg);
                acv::config_load(g_menu.cfg);
                acv::profiles_refresh(g_menu.cfg);
                g_menu.has_applied_cfg = false;
                acv::config_apply_env(g_menu.cfg);
                rsx_d3d12_set_display(g_menu.cfg.display_index);
                apply_live_settings_locked();
            }
            g_menu.maint_status = mres.message;
            g_menu.maint_status_err = !mres.ok;
            set_status_locked(mres.message, !mres.ok);
            return;
        }
        if (action_id == ACT_MAINT_MOVE_DATA_DIR) {
            const std::string cur_dir = acv::resolve_active_paths(g_menu.cfg).data_dir;
            g_menu.maint_status = "Migrating OveredV data to " + res.path + "...";
            g_menu.maint_status_err = false;
            g_menu.mtx.unlock();
            const acv::maint::MaintenanceResult mres = acv::maint::migrate_data_directory(cur_dir, res.path, true);
            g_menu.mtx.lock();
            g_menu.cached_paths_valid = false;
            g_menu.maint_status = mres.message;
            g_menu.maint_status_err = !mres.ok;
            set_status_locked(mres.message, !mres.ok);
            return;
        }
        if (action_id == ACT_SETUP_CHANGE_DATA_DIR) {
            std::string perr;
            if (!acv::maint::write_custom_data_dir_override(res.path, &perr)) {
                set_status_locked("Cannot use install folder: " + perr, true);
                return;
            }
            std::string new_dd = acv::maint::read_custom_data_dir_override();
            if (new_dd.empty()) new_dd = res.path;
            g_menu.cached_paths_valid = false;
            if (g_menu.setup_app) {
                {
                    std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
                    g_menu.setup_app->data_dir = new_dd;
                }
                g_menu.setup_app->start_scan();
            }
            set_status_locked("Install folder updated to " + new_dd + " (re-scanning...)");
            return;
        }
        if (!g_menu.setup_app) return;
        {
            std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
            if (action_id == ACT_SETUP_BROWSE_DISC || action_id == ACT_SETUP_BROWSE_ISO) {
                g_menu.setup_app->override_disc = res.path;
            } else if (action_id == ACT_SETUP_BROWSE_UPDATE) {
                g_menu.setup_app->override_eboot = res.path;
            } else if (action_id == ACT_SETUP_BROWSE_RPCS3) {
                g_menu.setup_app->override_rpcs3 = res.path;
            } else if (action_id == ACT_SETUP_BROWSE_FW) {
                g_menu.setup_app->override_fw = res.path;
            }
        }
        refresh_setup_rpcs3_saves_locked();
        g_menu.setup_app->start_scan();
        set_status_locked("Updated path; re-scanning game files...");
    });
}

void trigger_setup_wizard_locked()
{
    open_inline_setup_locked();
}

void apply_live_settings_locked();
void save_config_locked();
bool auto_select_world_locked();

void apply_play_mode_locked(acv::NetMode mode)
{
    const int next_blade = (mode == acv::NetMode::Overed)  ? 0
                         : (mode == acv::NetMode::Offline) ? 2 : 1;
    if (g_menu.launch_blade != next_blade) {
        g_menu.play_blade_since_ms = now_steady_ms_early();
    }
    g_menu.blade = next_blade;
    g_menu.launch_blade = next_blade;
    g_menu.indep_submode = (mode == acv::NetMode::Custom) ? 1 : 0;
    if (mode != acv::NetMode::Overed) {
        g_menu.indep_net_choice = (mode == acv::NetMode::Offline) ? 1
                                : (mode == acv::NetMode::Custom)  ? 2 : 0;
    }
    for (size_t i = 0; i < g_menu.cfg.servers.size(); ++i) {
        if (g_menu.cfg.servers[i].mode == mode) {
            g_menu.cfg.active_server_idx = static_cast<int>(i);
            g_menu.cfg.online_without_psnr = false;
            break;
        }
    }
    if (mode == acv::NetMode::Overed && g_menu.cfg.world_mode) {
        auto_select_world_locked();
    }
    if (mode == acv::NetMode::Offline) {
        acv::tactical_map_clear();
        acv::server_announcement_clear();
        acv::updater_cancel_install();
    }
    apply_live_settings_locked();
    save_config_locked();
}

bool auto_select_world_locked()
{
    const int widx = acv::find_world_profile_for_account(
        g_menu.cfg, acv::active_world_account(g_menu.cfg), acv::active_world_host(g_menu.cfg));
    if (widx < 0 || widx >= static_cast<int>(g_menu.cfg.profiles.size())) return false;
    if (!g_menu.cfg.profiles[static_cast<size_t>(widx)].has_save) return false;
    if (acv::auto_select_world_profile_for_account(g_menu.cfg))
    {
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        g_menu.profile_scroll = std::max(0, g_menu.selected_profile_row - 6);
        set_status_locked("Selected this account's World save");
        return true;
    }
    return false;
}

bool is_online_mode(const acv::LauncherConfig& cfg)
{
    if (cfg.online_without_psnr) return true;
    int sidx = cfg.active_server_idx;
    if (sidx < 0 || sidx >= static_cast<int>(cfg.servers.size())) return false;
    return cfg.servers[static_cast<size_t>(sidx)].mode != acv::NetMode::Offline;
}

void sync_perf_overlay_fast_locked()
{
    const int lvl = acv::valid_perf_overlay(g_menu.cfg.perf_overlay)
                        ? g_menu.cfg.perf_overlay : acv::kPerfOverlayOff;
    g_menu.perf_overlay_fast.store(lvl, std::memory_order_release);
    g_menu.perf_rsx_scale_fast.store(g_menu.cfg.rsx_scale, std::memory_order_release);
    g_menu.perf_aspect_fast.store(std::clamp(g_menu.cfg.aspect_mode, 0, 4), std::memory_order_release);
    g_menu.perf_preset_fast.store(std::clamp(g_menu.cfg.graphics_preset, 0, 3), std::memory_order_release);
    g_menu.perf_vsync_fast.store(g_menu.cfg.vsync ? 1 : 0, std::memory_order_release);
    g_menu.perf_fps60_fast.store(acv::effective_60fps(g_menu.cfg) ? 1 : 0, std::memory_order_release);
}

void apply_live_settings_locked()
{
    const bool first = !g_menu.has_applied_cfg;
    const acv::LauncherConfig& prev = g_menu.applied_cfg;
    const acv::LauncherConfig& cur  = g_menu.cfg;
    char buf[16];

    if (first || cur.rsx_scale != prev.rsx_scale) {
        std::snprintf(buf, sizeof(buf), "%d", cur.rsx_scale);
        ps3_setenv("RSX_SCALE", buf);
    }
    if (first || cur.rsx_aa != prev.rsx_aa) {
        std::snprintf(buf, sizeof(buf), "%d", cur.rsx_aa);
        ps3_setenv("RSX_AA", buf);
    }
    if (first || cur.rsx_outfilter != prev.rsx_outfilter) {
        rsx_d3d12_set_outfilter(cur.rsx_outfilter);
    }
    if (first || cur.rsx_aniso != prev.rsx_aniso) {
        std::snprintf(buf, sizeof(buf), "%d", cur.rsx_aniso);
        ps3_setenv("RSX_ANISO", buf);
    }
    if (first || cur.shadow_scale != prev.shadow_scale) {
        std::snprintf(buf, sizeof(buf), "%d", cur.shadow_scale);
        ps3_setenv("RSX_SHADOW_SCALE", buf);
    }
    if (first || cur.mip_bias != prev.mip_bias) {
        std::snprintf(buf, sizeof(buf), "%d", cur.mip_bias);
        ps3_setenv("RSX_MIP_BIAS", buf);
    }
    if (first || cur.vsync != prev.vsync) {
        const char* cur_vs = std::getenv("RSX_VSYNC");
        const int cur_v = (cur_vs && *cur_vs) ? std::atoi(cur_vs) : -1;
        if (cur_v < 2 || cur_v > 4) {
            ps3_setenv("RSX_VSYNC", cur.vsync ? "1" : "0");
        }
    }
    if (first || cur.display_index != prev.display_index) {
        std::snprintf(buf, sizeof(buf), "%d", cur.display_index);
        ps3_setenv("RSX_DISPLAY", buf);
    }
    const int cur_wm  = acv::runtime_window_mode(cur);
    const int prev_wm = acv::runtime_window_mode(prev);
    if (first || cur_wm != prev_wm) {
        std::snprintf(buf, sizeof(buf), "%d", cur_wm);
        ps3_setenv("RSX_WINDOW_MODE", buf);
    }
    if (first || cur.window_res != prev.window_res) {
        int ww = 1280, wh = 720;
        acv::window_res_dimensions(cur.window_res, ww, wh);
        if (cur.window_res > 0) {
            std::snprintf(buf, sizeof(buf), "%d", ww);
            ps3_setenv("RSX_WINDOW_W", buf);
            std::snprintf(buf, sizeof(buf), "%d", wh);
            ps3_setenv("RSX_WINDOW_H", buf);
        } else {
            ps3_setenv("RSX_WINDOW_W", "");
            ps3_setenv("RSX_WINDOW_H", "");
        }
        if (!first && cur_wm == 0) {
            rsx_d3d12_set_window_size(ww, wh);
        }
    }
    if (first || cur.gpu_adapter != prev.gpu_adapter) {
        ps3_setenv("RSX_GPU_ADAPTER", cur.gpu_adapter.c_str());
    }
    if (first) {
        ps3_setenv("ACV_LAUNCHER_GFX", "1");
    }
    if (first || cur.master_volume != prev.master_volume) {
        const int mv = std::clamp(cur.master_volume, 0, 100);
        std::snprintf(buf, sizeof(buf), "%d", mv);
        ps3_setenv("AUDIO_MASTER_VOLUME", buf);
        cellAudioSetHostVolume(static_cast<float>(mv) / 100.0f);
    }
    if (first || cur.audio_device != prev.audio_device) {
        ps3_setenv("AUDIO_DEVICE", cur.audio_device.c_str());
        cellAudioSetOutputDevice(cur.audio_device.c_str());
    }
    if (first || cur.audio_lag_blocks != prev.audio_lag_blocks) {
        std::snprintf(buf, sizeof(buf), "%d", cur.audio_lag_blocks);
        ps3_setenv("AUDIO_LAG_BLOCKS", buf);
    }
    if (first || cur.preferred_controller != prev.preferred_controller) {
        ps3_setenv("PAD_CONTROLLER", cur.preferred_controller.empty() ? "auto" : cur.preferred_controller.c_str());
    }
    if (first || cur.rumble_enabled != prev.rumble_enabled) {
        ps3_setenv("PAD_RUMBLE", cur.rumble_enabled ? "1" : "0");
    }
    if (first || cur.stick_deadzone != prev.stick_deadzone) {
        const int dz_pct = std::clamp(cur.stick_deadzone, 5, 40);
        std::snprintf(buf, sizeof(buf), "%d", (dz_pct * 32767 + 50) / 100);
        ps3_setenv("PAD_STICK_DEADZONE", buf);
        std::snprintf(buf, sizeof(buf), "%d", (dz_pct * 128 + 50) / 100);
        ps3_setenv("PAD_HID_DEADZONE", buf);
    }
    g_menu.ui_scale_fast.store(acv::valid_ui_scale(cur.ui_scale) ? cur.ui_scale : 100,
                               std::memory_order_release);
    if (first || cur.spurs_boost != prev.spurs_boost) {
        std::snprintf(buf, sizeof(buf), "%d", cur.spurs_boost);
        ps3_setenv("SPURS_BOOST_MULTI_SPUS", buf);
    }
    if (!cur.user_pad_keys_override) {
        const std::string eff_keys = acv::effective_pad_keys_for_config(cur);
        if (first || eff_keys != acv::effective_pad_keys_for_config(prev)) {
            ps3_setenv("PAD_KEYS", eff_keys.c_str());
            ps3_setenv("ACV_LAUNCHER_PAD_KEYS", "1");
        }
    }
    if (!cur.user_pad_map_override) {
        const std::string eff_map = acv::effective_pad_map_for_config(cur);
        if (first || eff_map != acv::effective_pad_map_for_config(prev)) {
            ps3_setenv("PAD_MAP", eff_map.c_str());
            ps3_setenv("ACV_LAUNCHER_PAD_MAP", "1");
        }
    }
    const bool session_online_lock = acv::is_online_session(cur);
    const bool prev_session_online_lock = acv::is_online_session(prev);
    if (first || session_online_lock != prev_session_online_lock) {
        acv::fps_set_online_locked(session_online_lock);
    }
    const bool online_lock = acv::is_competitive_online(cur);
    const bool prev_online_lock = acv::is_competitive_online(prev);
    if (first || online_lock != prev_online_lock) {
        acv::camera_set_online_locked(online_lock);
        acv::visual_clarity_set_online_locked(online_lock);
    }
    const bool mods_ok = acv::are_vfs_mods_permitted(cur);
    if (!mods_ok) {
        ps3_setenv("PS3_MOD_LOCKOUT", "1");
        ps3_setenv("PS3_MOD_OVERLAY_DIRS", "");
    } else if (g_menu.mode == Mode::PrebootMenu) {
        ps3_setenv("PS3_MOD_LOCKOUT", "0");
        std::string joined_mods;
        for (const auto& d : acv::resolve_active_mod_overlay_dirs(cur)) {
            if (!joined_mods.empty()) joined_mods.push_back('|');
            joined_mods += d;
        }
        ps3_setenv("PS3_MOD_OVERLAY_DIRS", joined_mods.c_str());
    }
    const int target_fps = (acv::fps_is_online_locked() && acv::effective_target_fps(cur) > 90)
                         ? 90 : acv::effective_target_fps(cur);
    const int prev_target_fps = (acv::fps_is_online_locked() && acv::effective_target_fps(prev) > 90)
                              ? 90 : acv::effective_target_fps(prev);
    if (first || target_fps != prev_target_fps) {
        const bool en60  = (target_fps >= 60);
        const bool en90  = (target_fps == 90);
        const bool en120 = (target_fps >= 120);
        ps3_setenv("ACV_60FPS", en60 ? "1" : "0");
        ps3_setenv("ACV_SP_60FPS", en60 ? "1" : "0");
        ps3_setenv("ACV_90FPS", en90 ? "1" : "0");
        ps3_setenv("ACV_120FPS", en120 ? "1" : "0");
        acv::fps_set_target_vblank_mhz(en120 ? 120000 : (en90 ? 90000 : 0));
        acv::fps_set_60fps(en60);
    }
    const int eff_fov = acv::effective_fov_offset(cur);
    const int prev_fov = acv::effective_fov_offset(prev);
    if (first || cur.aspect_mode != prev.aspect_mode || eff_fov != prev_fov ||
        cur.user_rsx_aspect_override != prev.user_rsx_aspect_override) {
        acv::camera_set_config(
            static_cast<acv::AspectMode>(std::clamp(cur.aspect_mode, 0, 4)),
            eff_fov,
            cur.user_rsx_aspect_override);
    }
    sync_welcome_skip_boot_nags(cur.skip_boot_nags);
    const int eff_scan = acv::effective_scan_tint(cur);
    const int prev_scan = acv::effective_scan_tint(prev);
    if (first || eff_scan != prev_scan || cur.screen_distortion != prev.screen_distortion) {
        acv::visual_clarity_set_modes(
            static_cast<acv::ScanTintMode>(eff_scan),
            static_cast<acv::ScreenDistortionMode>(std::clamp(cur.screen_distortion, 0, 2)));
    }
    if (first || cur.performance_mode != prev.performance_mode) {
        acv::camera_set_performance_mode(std::clamp(cur.performance_mode, 0, 2));
    }
    if (first || cur.detail_level != prev.detail_level) {
        acv::camera_set_detail_level(std::clamp(cur.detail_level, 0, 2));
    }
    if (first || cur.discord_rpc != prev.discord_rpc) {
        acv::discord_set_enabled(cur.discord_rpc);
    }
    if (first || cur.ui_language != prev.ui_language) {
        acv::i18n_set_locale_code(cur.ui_language.c_str());
        ps3_setenv("OVEREDV_UI_LANG", acv::ui_locale_code(acv::i18n_locale()));
    }
    g_menu.reticle_style_fast.store(static_cast<int>(cur.reticle_style),
                                    std::memory_order_release);
    g_menu.reticle_color_fast.store(static_cast<int>(cur.reticle_color),
                                    std::memory_order_release);
    g_menu.reticle_opacity_fast.store(acv::effective_reticle_opacity(cur),
                                      std::memory_order_release);
    g_menu.mute_unfocused_fast.store(cur.mute_unfocused ? 1 : 0, std::memory_order_release);
    sync_perf_overlay_fast_locked();
    cellAudioSetHostMute((cur.mute_unfocused &&
                          g_menu.window_focused.load(std::memory_order_acquire) == 0) ? 1 : 0);
    acv::input_apply_config(cur);
    if (first || cur_wm != prev_wm) {
        rsx_d3d12_set_window_mode(cur_wm);
    }
    g_menu.applied_cfg = cur;
    g_menu.has_applied_cfg = true;
}

std::string map_host_for_cfg(const acv::LauncherConfig& cfg)
{
    const auto ep = acv::active_server_endpoint(cfg);
    if (ep.mode == acv::NetMode::Offline) {
        return {};
    }
    const char* def_host = overed::title_descriptor(
        cfg.save_title_is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv).default_server_host;
    if (ep.mode == acv::NetMode::Custom) {
        if (cfg.world_mode && !cfg.world_server_host.empty()) return cfg.world_server_host;
        return ep.host.empty() ? std::string(def_host) : ep.host;
    }
    return def_host;
}

std::string world_target_host_for_cfg(const acv::LauncherConfig& cfg)
{
    const auto tid = cfg.save_title_is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv;
    const char* def_host = overed::title_descriptor(tid).default_server_host;
    const auto ep = acv::active_server_endpoint(cfg);
    if (ep.mode == acv::NetMode::Custom) {
        if (!cfg.world_server_host.empty()) return cfg.world_server_host;
        return ep.host.empty() ? std::string(def_host) : ep.host;
    }
    if (ep.mode == acv::NetMode::Offline && !cfg.rpcn_verified) {
        return {};
    }
    if (cfg.rpcn_verified && !cfg.rpcn_cred_host.empty() &&
        !overed::is_official_overed_host(cfg.rpcn_cred_host)) {
        return cfg.rpcn_cred_host;
    }
    return std::string(def_host);
}

uint64_t now_steady_ms()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string format_server_summary(const acv::LauncherConfig& cfg)
{
    const auto ep = acv::active_server_endpoint(cfg);
    switch (ep.mode) {
    case acv::NetMode::Overed:
        return cfg.world_mode ? "OVERED + WORLD" : "OVERED";
    case acv::NetMode::Independent:
        return "INDEPENDENT";
    case acv::NetMode::Custom:
        return ep.host + ":" + std::to_string(ep.port) +
               (ep.protocol == acv::ServerProtocol::Rpcn ? " [RPCN]" : " [PSNR]") +
               (cfg.world_mode ? " +W" : "");
    case acv::NetMode::Offline:
    default:
        return "Offline";
    }
}

std::string effective_pilot_name(const acv::LauncherConfig& cfg)
{
    const auto ep = acv::active_server_endpoint(cfg);
    if (ep.mode != acv::NetMode::Offline && ep.protocol == acv::ServerProtocol::Rpcn &&
        !cfg.rpcn_username.empty()) {
        return cfg.rpcn_username;
    }
    return cfg.online_id;
}

void scrub_string(std::string& s);

enum class RpcnAuthOp {
    CreateAccount,
    TestLogin,
    SendResetCode,
    ResetPassword,
};

void apply_play_mode_locked(acv::NetMode mode);
void close_modal_locked();
void open_rpcn_auth_modal_locked(int panel = 0);
void start_world_pilot_probe_locked(bool force = false);

bool ascii_iequals(const std::string& lhs, const std::string& rhs)
{
    if (lhs.size() != rhs.size()) return false;
    for (size_t i = 0; i < lhs.size(); ++i) {
        char a = lhs[i], b = rhs[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

bool wprobe_matches_account(const acv::WorldPilotProbe& p, const std::string& acct,
                            const std::string& expected_host = {})
{
    if (acct.empty() || !ascii_iequals(p.callsign, acct)) return false;
    if (!expected_host.empty() && !ascii_iequals(p.host, expected_host)) return false;
    return true;
}

void start_rpcn_auth_action_locked(RpcnAuthOp op)
{
    if (g_menu.rpcn_auth_busy) {
        set_status_locked("RPCN request already in progress...", false);
        return;
    }
    auto ep = acv::active_server_endpoint(g_menu.cfg);
    if (ep.mode == acv::NetMode::Offline || ep.protocol != acv::ServerProtocol::Rpcn) {
        /* Signing in or creating an account from the OVEREDV card automatically switches
         * connection mode to OVERED (RPCN) instead of blocking with a stale mode alert. */
        apply_play_mode_locked(acv::NetMode::Overed);
        ep = acv::active_server_endpoint(g_menu.cfg);
    }
    if (ep.mode == acv::NetMode::Offline || ep.protocol != acv::ServerProtocol::Rpcn) {
        set_status_locked("Could not locate an OveredLink RPCN server endpoint", true);
        return;
    }
    std::string verr;
    if (!acv::validate_online_id(g_menu.cfg.rpcn_username, &verr)) {
        g_menu.rpcn_auth_ok = false;
        g_menu.rpcn_auth_err = true;
        g_menu.rpcn_auth_msg = "Callsign: " + verr;
        set_status_locked(g_menu.rpcn_auth_msg, true);
        return;
    }
    const std::string active_pass = (op == RpcnAuthOp::ResetPassword)
        ? g_menu.rpcn_reset_new_pass
        : g_menu.cfg.rpcn_password;
    if (op == RpcnAuthOp::SendResetCode) {
        if (!acv::validate_email_basic(g_menu.cfg.rpcn_email, &verr)) {
            g_menu.rpcn_auth_ok = false;
            g_menu.rpcn_auth_err = true;
            g_menu.rpcn_auth_msg = "Email: " + verr;
            set_status_locked(g_menu.rpcn_auth_msg, true);
            return;
        }
    } else {
        if (!acv::validate_rpcn_password(active_pass, &verr)) {
            g_menu.rpcn_auth_ok = false;
            g_menu.rpcn_auth_err = true;
            g_menu.rpcn_auth_msg = (op == RpcnAuthOp::ResetPassword ? "New Password: " : "Password: ") + verr;
            set_status_locked(g_menu.rpcn_auth_msg, true);
            return;
        }
        if ((op == RpcnAuthOp::CreateAccount || op == RpcnAuthOp::ResetPassword) && active_pass.size() < 6) {
            g_menu.rpcn_auth_ok = false;
            g_menu.rpcn_auth_err = true;
            g_menu.rpcn_auth_msg = "Password must be at least 6 characters";
            set_status_locked(g_menu.rpcn_auth_msg, true);
            return;
        }
        if (op == RpcnAuthOp::CreateAccount) {
            const bool email_required = (ep.mode == acv::NetMode::Overed);
            if ((email_required && g_menu.cfg.rpcn_email.empty()) ||
                (!g_menu.cfg.rpcn_email.empty() && !acv::validate_email_basic(g_menu.cfg.rpcn_email, &verr))) {
                g_menu.rpcn_auth_ok = false;
                g_menu.rpcn_auth_err = true;
                g_menu.rpcn_auth_msg = g_menu.cfg.rpcn_email.empty()
                    ? "Email is required for verification and password recovery"
                    : ("Email: " + verr);
                set_status_locked(g_menu.rpcn_auth_msg, true);
                return;
            }
        }
        if (op == RpcnAuthOp::ResetPassword && g_menu.cfg.rpcn_token.empty()) {
            g_menu.rpcn_auth_ok = false;
            g_menu.rpcn_auth_err = true;
            g_menu.rpcn_auth_msg = "Paste the emailed reset code into Reset Code first";
            set_status_locked(g_menu.rpcn_auth_msg, true);
            return;
        }
    }
    save_config_locked();

    /* Previous worker (if any) already cleared rpcn_auth_busy before exiting its lock, so join is non-blocking. */
    if (g_menu.rpcn_auth_thread.joinable()) {
        g_menu.rpcn_auth_thread.join();
    }

    const std::string host  = ep.host;
    const uint16_t port     = static_cast<uint16_t>(ep.port);
    const bool insecure_tls = ep.insecure_tls;
    const std::string user  = g_menu.cfg.rpcn_username;
    const std::string pass  = active_pass;
    const std::string email = g_menu.cfg.rpcn_email;
    const std::string tok   = g_menu.cfg.rpcn_token;

    const char* verb = (op == RpcnAuthOp::CreateAccount) ? "Creating account on "
                     : (op == RpcnAuthOp::TestLogin)     ? "Signing in to "
                     : (op == RpcnAuthOp::SendResetCode) ? "Requesting reset email from "
                                                         : "Updating password on ";
    g_menu.rpcn_auth_busy = true;
    g_menu.rpcn_auth_ok = false;
    g_menu.rpcn_auth_err = false;
    g_menu.rpcn_auth_msg = std::string(verb) + host + ":" + std::to_string(port) + "...";
    set_status_locked(g_menu.rpcn_auth_msg, false);

    g_menu.rpcn_auth_thread = std::thread([op, host, port, insecure_tls, user, pass, email, tok]() {
        char msg[256] = {0};
        int rc = 0;
        if (op == RpcnAuthOp::CreateAccount) {
            rc = rpcn_create_account(host.c_str(), port, user.c_str(), pass.c_str(),
                                     user.c_str(), email.empty() ? nullptr : email.c_str(),
                                     insecure_tls ? 1 : 0, msg, sizeof(msg));
        } else if (op == RpcnAuthOp::TestLogin) {
            rc = rpcn_test_login(host.c_str(), port, user.c_str(), pass.c_str(),
                                 tok.empty() ? nullptr : tok.c_str(),
                                 insecure_tls ? 1 : 0, msg, sizeof(msg));
        } else if (op == RpcnAuthOp::SendResetCode) {
            rc = rpcn_send_reset_token(host.c_str(), port, user.c_str(), email.c_str(),
                                       insecure_tls ? 1 : 0, msg, sizeof(msg));
        } else {
            rc = rpcn_reset_password(host.c_str(), port, user.c_str(), tok.c_str(), pass.c_str(),
                                     insecure_tls ? 1 : 0, msg, sizeof(msg));
        }
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            g_menu.rpcn_auth_busy = false;
            g_menu.rpcn_auth_ok   = (rc == 0);
            g_menu.rpcn_auth_err  = (rc != 0);
            g_menu.rpcn_auth_msg  = msg[0] ? std::string(msg) : (rc == 0 ? "OK" : "RPCN request failed");
            if (rc == 0) {
                if (op == RpcnAuthOp::CreateAccount) {
                    g_menu.rpcn_panel = 0;
                    g_menu.rpcn_need_code = true;
                    g_menu.cfg.rpcn_verified = false;
                    g_menu.cfg.rpcn_cred_host = host;
                    save_config_locked();
                } else if (op == RpcnAuthOp::TestLogin) {
                    g_menu.cfg.rpcn_verified = true;
                    g_menu.cfg.rpcn_cred_host = host;
                    g_menu.cfg.rpcn_token.clear(); /* Returning logins no longer need the code */
                    g_menu.rpcn_need_code = false;
                    g_menu.rpcn_switch_account = false;
                    const bool keep_local = g_menu.rpcn_auth_keep_local_save;
                    g_menu.rpcn_auth_keep_local_save = false;
                    if (keep_local) {
                        g_menu.workshop_world_selected = false;
                        g_menu.workshop_selection_init = true;
                    } else {
                        g_menu.workshop_world_selected = true;
                        g_menu.workshop_selection_init = true;
                        if (auto_select_world_locked())
                            g_menu.rpcn_auth_msg += " - selected this account's World save";
                    }
                    start_world_pilot_probe_locked(true);
                    if (g_menu.modal == ModalKind::RpcnAuth) {
                        g_menu.modal_return_to_auth = false;
                        close_modal_locked();
                    }
                    save_config_locked();
                } else if (op == RpcnAuthOp::ResetPassword) {
                    g_menu.cfg.rpcn_password = pass;
                    g_menu.cfg.rpcn_token.clear();
                    g_menu.cfg.rpcn_cred_host = host;
                    g_menu.cfg.rpcn_verified = false;
                    scrub_string(g_menu.rpcn_reset_new_pass);
                    g_menu.rpcn_panel = 0;
                    g_menu.rpcn_need_code = false;
                    save_config_locked();
                }
            } else if (op == RpcnAuthOp::TestLogin) {
                std::string low = g_menu.rpcn_auth_msg;
                for (char& c : low) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                if (low.find("token") != std::string::npos || low.find("verif") != std::string::npos ||
                    low.find("code") != std::string::npos) {
                    g_menu.rpcn_need_code = true;
                }
            }
            set_status_locked(g_menu.rpcn_auth_msg, rc != 0);
        }
        rsx_d3d12_overlay_repaint(1);
        rsx_d3d12_overlay_wake();
    });
}

size_t modal_max_len_locked(ModalKind mk)
{
    if (mk == ModalKind::EditOnlineId || mk == ModalKind::AddFriend || mk == ModalKind::EditRpcnUser) return 16;
    if (mk == ModalKind::EditServerPort || mk == ModalKind::EditP2PPort || mk == ModalKind::EditWorldPort) return 5;
    if (mk == ModalKind::EditRpcnPass || mk == ModalKind::EditRpcnNewPass || mk == ModalKind::EditRpcnToken) return 64;
    if (mk == ModalKind::EditServerHost || mk == ModalKind::EditWorldHost || mk == ModalKind::EditRpcnEmail) return 128;
    if (mk == ModalKind::EditWorldPubkey || mk == ModalKind::EditSecondaryDisc) return 512;
    if (mk == ModalKind::NewControlScheme || mk == ModalKind::CloneControlScheme ||
        mk == ModalKind::RenameControlScheme) return 28;
    return 32;
}

struct ScopedMutexUnlock {
    std::mutex& m;
    explicit ScopedMutexUnlock(std::mutex& mu) : m(mu) { m.unlock(); }
    ~ScopedMutexUnlock() { m.lock(); }
};

void scrub_string(std::string& s)
{
    if (!s.empty()) {
        volatile char* p = s.data();
        for (size_t i = 0; i < s.size(); ++i) p[i] = '\0';
        s.clear();
    }
}

bool initial_vkb_open_locked()
{
    switch (g_menu.cfg.virtual_keyboard) {
    case acv::VirtualKeyboardMode::AlwaysOn:
        return true;
    case acv::VirtualKeyboardMode::Off:
        return false;
    case acv::VirtualKeyboardMode::Auto:
    default:
        /* Auto opens the on-screen key grid only for gamepad/Deck navigation or when KB+M is disabled. */
        return g_menu.nav.pad_focus_active() || !g_menu.cfg.kbm_enabled;
    }
}

void revert_display_change_locked()
{
    if (!g_menu.disp_revert_active) return;
    g_menu.disp_revert_active = false;
    g_menu.disp_revert_deadline_ms = 0;
    acv::config_set_window_mode(g_menu.cfg, g_menu.disp_revert_prev_mode);
    g_menu.cfg.display_index = g_menu.disp_revert_prev_display;
    rsx_d3d12_set_display(g_menu.cfg.display_index);
    apply_live_settings_locked();
    save_config_locked();
    set_status_locked("Display changes reverted to previous settings.");
}

void arm_display_revert_locked(int prev_mode, int prev_display)
{
    if (!g_menu.disp_revert_active) {
        g_menu.disp_revert_prev_mode = prev_mode;
        g_menu.disp_revert_prev_display = prev_display;
    }
    g_menu.disp_revert_active = true;
    g_menu.disp_revert_deadline_ms = now_steady_ms_early() + 10000ull;
    capture_modal_return_locked();
    g_menu.modal = ModalKind::DisplayRevertConfirm;
    g_menu.modal_anim_t = 0.0f;
    g_menu.nav.focus_target(ACT_DISPLAY_REVERT_KEEP, 0, acv::kNavZoneContent);
}

std::string current_app_binary_path_u8()
{
#ifdef _WIN32
    wchar_t buf[32768]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf) - 1));
    if (n == 0) return {};
    std::filesystem::path exe_p(std::wstring(buf, n));
    // Prefer parent OveredV.exe launcher when running from bin/OveredV-Host.exe
    std::error_code ec;
    const std::filesystem::path parent_launcher = exe_p.parent_path().parent_path() / L"OveredV.exe";
    if (std::filesystem::is_regular_file(parent_launcher, ec)) {
        return acv::maint::detail::path_to_u8(parent_launcher);
    }
    return acv::maint::detail::path_to_u8(exe_p);
#else
    if (const char* appimg = std::getenv("APPIMAGE"); appimg && *appimg) {
        return std::string(appimg);
    }
    std::error_code ec;
    const auto self = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::string() : acv::maint::detail::path_to_u8(self);
#endif
}

void start_net_self_test_locked()
{
    if (g_menu.net_test_busy) return;
    if (g_menu.net_test_thread.joinable()) {
        std::thread old_t = std::move(g_menu.net_test_thread);
        g_menu.mtx.unlock();
        old_t.join();
        g_menu.mtx.lock();
    }
    std::string host = "v.overed.link";
    int rpcn_port = 31313;
    int udp_port = 36100;
    const auto ep = acv::active_server_endpoint(g_menu.cfg);
    if (ep.mode == acv::NetMode::Custom && !ep.host.empty()) {
        host = ep.host;
        if (ep.protocol == acv::ServerProtocol::Rpcn && ep.port > 0) rpcn_port = ep.port;
        if (ep.protocol == acv::ServerProtocol::Psnr && ep.port > 0) udp_port = ep.port;
    }
    g_menu.net_test_busy = true;
    g_menu.net_test_ran = true;
    g_menu.net_test_ok = false;
    g_menu.net_test_summary = "Testing " + host + " (HTTPS API, RPCN :" +
                              std::to_string(rpcn_port) + ", UDP :" + std::to_string(udp_port) + ")...";
    set_status_locked(g_menu.net_test_summary);
    g_menu.net_test_thread = std::thread([host, rpcn_port, udp_port]() {
        const auto res = acv::net_self_test_overedlink(host, rpcn_port, udp_port);
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        g_menu.net_test_busy = false;
        g_menu.net_test_ok = res.ok;
        g_menu.net_test_summary = res.summary;
        set_status_locked(res.summary, !res.ok);
    });
}

void start_server_bookmarks_probe_locked()
{
    if (g_menu.server_probe_busy || ps3_no_user_input()) return;
    if (g_menu.server_probe_thread.joinable()) {
        std::thread old_t = std::move(g_menu.server_probe_thread);
        g_menu.mtx.unlock();
        old_t.join();
        g_menu.mtx.lock();
    }
    struct ProbeTarget {
        std::string key;
        std::string host;
        int         port = 36100;
        std::string world_host;
        int         world_port = 50017;
        int         status_port = 0;
        bool        insecure_tls = false;
    };
    std::vector<ProbeTarget> targets;
    targets.push_back(ProbeTarget{
        "__current__",
        g_menu.cfg.custom_server_host,
        g_menu.cfg.custom_server_port,
        g_menu.cfg.world_server_host,
        g_menu.cfg.world_server_port,
        g_menu.cfg.custom_status_port,
        g_menu.cfg.custom_insecure_tls
    });
    for (const auto& bm : g_menu.cfg.custom_server_bookmarks) {
        targets.push_back(ProbeTarget{
            bm.id,
            bm.host,
            bm.port,
            bm.world_host,
            bm.world_port,
            bm.status_port,
            bm.insecure_tls
        });
    }
    const char* title_slug = (g_menu.selected_title == overed::TitleId::Acvd) ? "acvd" : "acv";
    const std::string tslug(title_slug);
    g_menu.server_probe_busy = true;
    g_menu.server_probe_thread = std::thread([targets = std::move(targets), tslug]() {
        for (const auto& tgt : targets) {
            auto st = acv::probe_custom_server_status(
                tgt.host, tgt.port, tgt.world_host, tgt.world_port,
                tgt.status_port, tgt.insecure_tls, tslug.c_str());
            {
                std::lock_guard<std::mutex> lk(g_menu.mtx);
                g_menu.server_live_cache[tgt.key] = std::move(st);
            }
            rsx_d3d12_overlay_wake();
        }
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            g_menu.server_probe_busy = false;
        }
        rsx_d3d12_overlay_wake();
    });
}

void on_f12_screenshot_pixels(void* user, const uint8_t* rgba8, uint32_t width, uint32_t height, uint32_t stride)
{
    auto* data_dir_ptr = static_cast<std::string*>(user);
    const std::string data_dir = data_dir_ptr ? *data_dir_ptr : std::string();
    delete data_dir_ptr;
    if (!rgba8 || width == 0 || height == 0 || data_dir.empty()) return;

    const std::string out_path = acv::maint::make_screenshot_path(data_dir);
    std::string err;
    const bool ok = acv::maint::write_rgba_png_atomic(out_path, rgba8, width, height, stride, &err);
    const std::string fname = acv::maint::detail::path_to_u8(
        acv::maint::detail::u8_to_path(out_path).filename());
    const std::string msg = ok ? ("SCREENSHOT SAVED: " + fname) : ("SCREENSHOT FAILED: " + err);
    std::printf("[ACV-Shot] %s (%ux%u -> %s)\n", ok ? "Saved" : "Failed", width, height, out_path.c_str());
    std::fflush(stdout);
    {
        std::lock_guard<std::mutex> lk(g_menu.shot_toast_mtx);
        g_menu.shot_toast_msg = msg;
        g_menu.shot_toast_err = !ok;
    }
    g_menu.shot_toast_until_ms.store(now_steady_ms_early() + 3500ull, std::memory_order_release);
    if (g_menu.visible_fast.load(std::memory_order_acquire) != 0) {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        set_status_locked(msg, !ok);
    }
}

void trigger_f12_screenshot()
{
    std::string data_dir;
    bool include_overlay = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        data_dir = acv::resolve_active_paths(g_menu.cfg).data_dir;
        include_overlay = (g_menu.mode != Mode::InGameHidden);
    }
    if (data_dir.empty()) return;
    auto* payload = new std::string(std::move(data_dir));
    if (!rsx_d3d12_request_screenshot(on_f12_screenshot_pixels, payload, include_overlay ? 1 : 0)) {
        delete payload;
    }
}

void close_modal_locked()
{
    if (g_menu.modal == ModalKind::WorldForceUploadConfirm && g_menu.world_reset_busy) {
        return; /* Never dismiss mid-flight server reset */
    }
    if (g_menu.modal == ModalKind::DisplayRevertConfirm && g_menu.disp_revert_active) {
        revert_display_change_locked();
    }
    const bool return_auth = (g_menu.modal != ModalKind::RpcnAuth && g_menu.modal_return_to_auth);
    const bool return_bms = (g_menu.modal == ModalKind::NewServerBookmark && g_menu.server_bookmarks_return_after_save);
    const bool return_dual = (g_menu.modal == ModalKind::EditSecondaryDisc && g_menu.dual_audio_return_after_edit);
    g_menu.modal_return_to_auth = false;
    g_menu.server_bookmarks_return_after_save = false;
    g_menu.dual_audio_return_after_edit = false;
    g_menu.modal = return_auth ? ModalKind::RpcnAuth
                               : (return_bms ? ModalKind::ServerBookmarks
                                             : (return_dual ? ModalKind::DualAudioLang : ModalKind::None));
    g_menu.rebind_action_idx = -1;
    scrub_string(g_menu.modal_input);
    g_menu.modal_err.clear();
    g_menu.modal_untouched = false;
    g_menu.modal_show_pass = false;
    g_menu.modal_vkb_open = false;
    g_menu.rebind_gp_wait_release = false;
    g_menu.rebind_gp_pending_bit = -1;
    g_menu.rebind_gp_pending_since_us = 0;
    g_menu.world_reset_step2_armed = false;
}

void start_world_pilot_probe_locked(bool force)
{
    if (ps3_no_user_input()) return;
    const std::string host = world_target_host_for_cfg(g_menu.cfg);
    const std::string acct = acv::active_world_account(g_menu.cfg).empty()
        ? (g_menu.cfg.rpcn_verified ? g_menu.cfg.rpcn_username : std::string())
        : acv::active_world_account(g_menu.cfg);
    if (host.empty() || acct.empty()) return;
    const bool is_ip_or_local = acv::is_local_or_rfc1918_host(host);
    const bool use_https = !is_ip_or_local;
    const int web_port = use_https ? 443 : 36101;
    const char* wtitle = g_menu.cfg.save_title_is_acvd ? "acvd" : "acv";
    acv::world_pilot_probe_start(host, web_port, use_https, acct, force, wtitle);
}

int find_profile_index_by_id_locked(const std::string& id)
{
    for (size_t i = 0; i < g_menu.cfg.profiles.size(); ++i) {
        if (g_menu.cfg.profiles[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

std::string find_best_local_upload_source_locked()
{
    const int aidx = acv::active_profile_index(g_menu.cfg);
    if (aidx >= 0 && aidx < static_cast<int>(g_menu.cfg.profiles.size())) {
        const auto& ap = g_menu.cfg.profiles[static_cast<size_t>(aidx)];
        if (ap.has_save && !ap.world_synced) return ap.id;
    }
    int best = -1;
    for (size_t i = 0; i < g_menu.cfg.profiles.size(); ++i) {
        const auto& p = g_menu.cfg.profiles[i];
        if (!p.has_save || p.world_synced) continue;
        if (best < 0) {
            best = static_cast<int>(i);
        } else {
            const auto& bp = g_menu.cfg.profiles[static_cast<size_t>(best)];
            if (p.playtime_sec > bp.playtime_sec + 1.0f ||
                (std::fabs(p.playtime_sec - bp.playtime_sec) <= 1.0f && p.mtime > bp.mtime)) {
                best = static_cast<int>(i);
            }
        }
    }
    if (best >= 0) return g_menu.cfg.profiles[static_cast<size_t>(best)].id;
    if (aidx >= 0 && aidx < static_cast<int>(g_menu.cfg.profiles.size()) &&
        g_menu.cfg.profiles[static_cast<size_t>(aidx)].has_save) {
        return g_menu.cfg.profiles[static_cast<size_t>(aidx)].id;
    }
    return {};
}

void open_world_force_upload_modal_locked(const std::string& src_id)
{
    const int sidx = find_profile_index_by_id_locked(src_id);
    if (sidx < 0 || !g_menu.cfg.profiles[static_cast<size_t>(sidx)].has_save) {
        set_status_locked("No local save with GPROG.DAT available to force-upload.", true);
        return;
    }
    if (!g_menu.cfg.rpcn_verified || acv::active_world_account(g_menu.cfg).empty()) {
        open_rpcn_auth_modal_locked(0);
        set_status_locked("Sign in to OveredLink first to force-upload a local save to World Mode.", true);
        return;
    }
    if (g_menu.modal == ModalKind::None) {
        capture_modal_return_locked();
    }
    g_menu.modal_return_to_auth = false;
    g_menu.world_reset_src_profile_id = src_id;
    g_menu.world_reset_step2_armed = false;
    g_menu.world_reset_err = false;
    g_menu.world_reset_msg.clear();
    g_menu.modal = ModalKind::WorldForceUploadConfirm;
    g_menu.modal_anim_t = 0.0f;
    g_menu.modal_err.clear();
    g_menu.hits.clear();
    g_menu.focus_items.clear();
    g_menu.nav.reset(g_menu.nav.pad_focus_active());
    g_menu.nav.focus_target(ACT_MODAL_CANCEL, 0);
    start_world_pilot_probe_locked(true);
}

void start_world_force_upload_locked()
{
    if (g_menu.world_reset_busy) return;
    const std::string src_id = g_menu.world_reset_src_profile_id;
    const int sidx = find_profile_index_by_id_locked(src_id);
    if (sidx < 0 || !g_menu.cfg.profiles[static_cast<size_t>(sidx)].has_save) {
        g_menu.world_reset_err = true;
        g_menu.world_reset_msg = "Selected local save no longer has a GPROG.DAT file.";
        return;
    }
    // S1: Validate local GPROG.DAT structure & readability BEFORE wiping server World state.
    std::string val_err;
    if (!acv::validate_profile_gprog_for_force_upload(g_menu.cfg, src_id, &val_err)) {
        g_menu.world_reset_err = true;
        g_menu.world_reset_msg = val_err.empty()
            ? "Selected local GPROG.DAT is unreadable or invalid; server save untouched."
            : (val_err + " (server save untouched).");
        set_status_locked(g_menu.world_reset_msg, true);
        return;
    }
    const std::string user = acv::active_world_account(g_menu.cfg);
    if (user.empty() || !g_menu.cfg.rpcn_verified) {
        g_menu.world_reset_err = true;
        g_menu.world_reset_msg = "Sign in to OveredLink first.";
        return;
    }
    if (g_menu.cfg.rpcn_password.empty()) {
        g_menu.world_reset_err = true;
        g_menu.world_reset_msg = "Enter your account password in Sign In first to authorize server reset.";
        return;
    }
    const std::string host = world_target_host_for_cfg(g_menu.cfg);
    if (host.empty()) {
        g_menu.world_reset_err = true;
        g_menu.world_reset_msg = "No OveredLink host configured (switch out of Offline mode).";
        return;
    }
    // S2: Enforce credential host scope so credentials for v.overed.link are never sent to another host.
    auto lower_str = [](std::string s) {
        for (char& c : s) {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    };
    const std::string cred_scope =
        g_menu.cfg.rpcn_cred_host.empty() ? std::string("v.overed.link") : g_menu.cfg.rpcn_cred_host;
    const bool same_official_scope =
        overed::is_official_overed_host(cred_scope) && overed::is_official_overed_host(host);
    if (!same_official_scope && lower_str(cred_scope) != lower_str(host)) {
        g_menu.world_reset_err = true;
        g_menu.world_reset_msg = "Saved account credentials belong to " + cred_scope +
                                 ", not " + host + ". Sign in on " + host + " first.";
        set_status_locked(g_menu.world_reset_msg, true);
        return;
    }
    if (g_menu.world_reset_thread.joinable()) {
        g_menu.world_reset_thread.join();
    }
    const bool is_ip_or_local = acv::is_local_or_rfc1918_host(host);
    const bool use_https = !is_ip_or_local;
    const int web_port = use_https ? 443 : 36101;
    const std::string wtitle = g_menu.cfg.save_title_is_acvd ? "acvd" : "acv";
    std::string pass = g_menu.cfg.rpcn_password;

    g_menu.world_reset_busy = true;
    g_menu.world_reset_err = false;
    g_menu.world_reset_msg = "Authenticating & wiping server World record on " + host + "...";
    set_status_locked(g_menu.world_reset_msg, false);

    g_menu.world_reset_thread = std::thread([host, web_port, use_https, user, pass = std::move(pass), src_id, wtitle]() mutable {
        acv::WorldResetSaveResult res;
        acv::world_reset_server_save(host, web_port, use_https, user, pass, user, res, wtitle.c_str());
        scrub_string(pass);
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            g_menu.world_reset_busy = false;
            if (!res.ok) {
                g_menu.world_reset_err = true;
                g_menu.world_reset_step2_armed = false;
                g_menu.world_reset_msg = res.error.empty() ? "Failed to reset server World save" : res.error;
                set_status_locked(g_menu.world_reset_msg, true);
            } else {
                const auto ep = acv::active_server_endpoint(g_menu.cfg);
                if (ep.mode != acv::NetMode::Custom) {
                    apply_play_mode_locked(acv::NetMode::Overed);
                }
                g_menu.cfg.world_mode = true;
                std::string iso_id, prep_err;
                if (!acv::prepare_world_slot_for_force_upload(g_menu.cfg, src_id, &iso_id, &prep_err)) {
                    g_menu.world_reset_err = true;
                    g_menu.world_reset_step2_armed = false;
                    g_menu.world_reset_msg = "Server wiped, but local World slot prep failed: " + prep_err;
                    set_status_locked(g_menu.world_reset_msg, true);
                } else {
                    g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
                    g_menu.world_reset_err = false;
                    g_menu.world_reset_step2_armed = false;
                    const std::string bak_note = res.backup_taken ? " (server backup saved)" : " (no server backup)";
                    g_menu.world_reset_msg = "Server reset complete" + bak_note + "; launching with upload copy '" + iso_id + "'.";
                    acv::world_pilot_probe_clear();
                    start_world_pilot_probe_locked(true);
                    close_modal_locked();
                    save_config_locked();
                    set_status_locked("Server World record cleared" + bak_note + "; uploading copy of '" + src_id + "' -> '" + iso_id + "'");
                    g_menu.launch_requested = true;
                    g_menu.cv.notify_all();
                }
            }
        }
        rsx_d3d12_overlay_repaint(1);
        rsx_d3d12_overlay_wake();
    });
}

void open_rpcn_auth_modal_locked(int panel)
{
    capture_modal_return_locked();
    g_menu.modal_return_to_auth = false;
    g_menu.rpcn_auth_keep_local_save = false;
    g_menu.rpcn_panel = std::clamp(panel, 0, 2);
    g_menu.modal = ModalKind::RpcnAuth;
    g_menu.modal_anim_t = 0.0f;
    g_menu.modal_err.clear();
    if (!g_menu.rpcn_auth_busy) {
        g_menu.rpcn_auth_err = false;
        g_menu.rpcn_auth_msg.clear();
    }
    const auto ep = acv::active_server_endpoint(g_menu.cfg);
    if (ep.mode == acv::NetMode::Offline || ep.protocol != acv::ServerProtocol::Rpcn) {
        apply_play_mode_locked(acv::NetMode::Overed);
    }
}

void open_text_modal_locked(ModalKind mk, const std::string& initial)
{
    if (g_menu.modal == ModalKind::RpcnAuth) {
        g_menu.modal_return_to_auth = true;
    } else {
        g_menu.modal_return_to_auth = false;
        capture_modal_return_locked();
    }
    g_menu.modal = mk;
    g_menu.modal_anim_t = 0.0f;
    g_menu.modal_input = initial;
    g_menu.modal_err.clear();
    g_menu.modal_untouched = !initial.empty();
    g_menu.modal_show_pass = false;
    g_menu.modal_vkb_open = initial_vkb_open_locked();
    if (!g_menu.nav.pad_focus_active() && !g_menu.modal_vkb_open && acv::is_steam_deck_env()) {
        ScopedMutexUnlock unlock(g_menu.mtx);
        acv::open_steamos_virtual_keyboard();
    }
    g_menu.vkb_layer = (mk == ModalKind::EditServerPort || mk == ModalKind::EditP2PPort ||
                        mk == ModalKind::EditWorldPort) ? 2 : 0;
}

bool is_confirm_modal(ModalKind mk)
{
    return mk == ModalKind::DeleteConfirm || mk == ModalKind::ResetDefaultConfirm ||
           mk == ModalKind::DeleteControlSchemeConfirm || mk == ModalKind::WorldSyncWarn ||
           mk == ModalKind::WorldForceUploadConfirm || mk == ModalKind::MotdDetail ||
           mk == ModalKind::RebindKey || mk == ModalKind::RebindGamepad ||
           mk == ModalKind::RpcnAuth || mk == ModalKind::BackupsRestore ||
           mk == ModalKind::Maintenance || mk == ModalKind::DisplayRevertConfirm ||
           mk == ModalKind::AcvdAlphaPreview;
}

bool is_modal_action_id(int action)
{
    return (action >= ACT_MODAL_WORLD_SWITCH_SAVE && action <= ACT_MODAL_WORLD_PROCEED) ||
           action == ACT_MODAL_OK || action == ACT_MODAL_WORLD_CLONE_LAUNCH ||
           action == ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN || action == ACT_MODAL_WORLD_FORCE_UPLOAD_RUN ||
           action == ACT_MODAL_PASTE || action == ACT_MODAL_CLEAR ||
           action == ACT_MODAL_CANCEL || action == ACT_MODAL_TOGGLE_MASK ||
           action == ACT_MODAL_TOGGLE_VKB || action == ACT_MODAL_KEY ||
           action == ACT_MODAL_BACKSPACE || action == ACT_MODAL_SHIFT;
}

bool action_allowed_for_modal(ModalKind mk, int action)
{
    if (mk == ModalKind::None) return false;
    if (action == ACT_MODAL_CANCEL) return true;
    switch (mk) {
    case ModalKind::RpcnAuth:
        return action == ACT_PILOT_TAB || action == ACT_EDIT_RPCN_USER ||
               action == ACT_EDIT_RPCN_PASS || action == ACT_EDIT_RPCN_NEW_PASS ||
               action == ACT_EDIT_RPCN_EMAIL || action == ACT_EDIT_RPCN_TOKEN ||
               action == ACT_VERIFY_CODE || action == ACT_RPCN_TEST_LOGIN ||
               action == ACT_RPCN_CREATE_ACCOUNT || action == ACT_RPCN_SEND_RESET ||
               action == ACT_RPCN_RESET_PASS || action == ACT_MODAL_OK;
    case ModalKind::MotdDetail:
        return action == ACT_OPEN_MOTD_URL || action == ACT_DISMISS_MOTD || action == ACT_MODAL_OK;
    case ModalKind::WorldSyncWarn:
        return (action >= ACT_MODAL_WORLD_SWITCH_SAVE && action <= ACT_MODAL_WORLD_PROCEED) ||
               action == ACT_MODAL_WORLD_CLONE_LAUNCH || action == ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN ||
               action == ACT_MODAL_OK;
    case ModalKind::WorldForceUploadConfirm:
        return action == ACT_MODAL_WORLD_FORCE_UPLOAD_RUN || action == ACT_OPEN_RPCN_AUTH;
    case ModalKind::BackupsRestore:
        return action == ACT_RESTORE_BACKUP_ITEM || action == ACT_BACKUPS_SCROLL ||
               action == ACT_EXPORT_SAVE_ZIP || action == ACT_IMPORT_SAVE_ZIP ||
               action == ACT_OPEN_FOLDER;
    case ModalKind::Maintenance:
        return action == ACT_MAINT_CLEAR_SHADER_CACHE || action == ACT_MAINT_RECLAIM_SCRATCH ||
               action == ACT_MAINT_CLEAN_REBUILD || action == ACT_MAINT_MOVE_DATA_DIR ||
               action == ACT_MAINT_RESET_DATA_DIR || action == ACT_EXPORT_SUPPORT_ZIP ||
               action == ACT_MAINT_TOGGLE_UNINSTALL_SAVES || action == ACT_MAINT_TOGGLE_UNINSTALL_BACKUP ||
               action == ACT_MAINT_UNINSTALL_RUN || action == ACT_MAINT_VERIFY_INSTALL ||
               action == ACT_MAINT_VERIFY_REPAIR ||
               action == ACT_MAINT_INSTALL_SHORTCUTS || action == ACT_MAINT_REMOVE_SHORTCUTS ||
               action == ACT_MAINT_EXPORT_SETTINGS || action == ACT_MAINT_IMPORT_SETTINGS ||
               action == ACT_MAINT_RESET_ALL_SETTINGS || action == ACT_MAINT_ROLLBACK_UPDATE ||
               action == ACT_OPEN_FOLDER || action == ACT_QUIT;
    case ModalKind::DisplayRevertConfirm:
        return action == ACT_DISPLAY_REVERT_KEEP || action == ACT_DISPLAY_REVERT_NOW ||
               action == ACT_MODAL_OK;
    case ModalKind::AcvdAlphaPreview:
        return action == ACT_MODAL_OK || action == ACT_MODAL_CANCEL;
    case ModalKind::DeleteConfirm:
    case ModalKind::ResetDefaultConfirm:
    case ModalKind::DeleteControlSchemeConfirm:
    case ModalKind::RebindKey:
    case ModalKind::RebindGamepad:
        return action == ACT_MODAL_OK;
    default:
        return action == ACT_MODAL_OK || action == ACT_MODAL_PASTE ||
               action == ACT_MODAL_CLEAR || action == ACT_MODAL_TOGGLE_MASK ||
               action == ACT_MODAL_TOGGLE_VKB || action == ACT_MODAL_KEY ||
               action == ACT_MODAL_BACKSPACE || action == ACT_MODAL_SHIFT;
    }
}

void push_modal_char_locked(unsigned ch)
{
    if (g_menu.modal == ModalKind::None || is_confirm_modal(g_menu.modal)) return;
    if (ch < 32 || ch >= 127) return;
    const bool digits_only = (g_menu.modal == ModalKind::EditServerPort || g_menu.modal == ModalKind::EditP2PPort ||
                              g_menu.modal == ModalKind::EditWorldPort);
    if (digits_only && (ch < '0' || ch > '9')) return;
    if (g_menu.modal_untouched) {
        scrub_string(g_menu.modal_input);
        g_menu.modal_untouched = false;
    }
    const size_t max_len = modal_max_len_locked(g_menu.modal);
    if (g_menu.modal_input.size() < max_len) {
        g_menu.modal_input.push_back(static_cast<char>(ch));
        g_menu.modal_err.clear();
    }
}

void apply_runtime_env_and_creds_locked(const acv::LauncherConfig& cfg)
{
    const bool is_acvd = (g_menu.selected_title == overed::TitleId::Acvd) ||
                         (overed::active_title_from_env() == overed::TitleId::Acvd);
    struct SavedEnv { const char* key; std::string val; };
    std::vector<SavedEnv> preserved;
    if (is_acvd) {
        static const char* const kAcvdKeys[] = {
            "OVERED_TITLE", "PS3_TITLE", "PS3_NP_COMM_ID", "PS3_NP_SERVICE_ID",
            "PS3_NP_PRESENCE_TITLE", "PS3_GAME_MODULE", "PS3_VFS_ROOT",
            "PS3_HDD0_ROOT", "PS3_HDD1_ROOT", "PS3_SAVEDATA_ROOT",
            "PS3_SAVEDATA_IMPORT_ROOT", "PS3_SHADER_CACHE", "PS3_RIF_KEY",
            "SPURS_ROUND_NOTIFY_SKIP",
        };
        for (const char* k : kAcvdKeys) {
            if (const char* v = std::getenv(k); v && v[0]) {
                preserved.push_back({k, std::string(v)});
            }
        }
    }
    acv::config_apply_env(cfg);
    if (is_acvd) {
        for (const auto& kv : preserved) {
            ps3_setenv(kv.key, kv.val.c_str());
        }
    }
    const auto ep = acv::active_server_endpoint(cfg);
    if (ep.mode != acv::NetMode::Offline && ep.protocol == acv::ServerProtocol::Rpcn) {
        /* Scope credentials to the host they were saved for (treating official
         * v.overed.link / vd.overed.link as one unified Overed account scope) so
         * switching to an untrusted CUSTOM/LOCAL server never leaks OVERED credentials. */
        auto eq_ci_str = [](const std::string& a, const std::string& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
                char ca = a[i], cb = b[i];
                if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
                if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
                if (ca != cb) return false;
            }
            return true;
        };
        const std::string scope = cfg.rpcn_cred_host.empty() ? std::string("v.overed.link") : cfg.rpcn_cred_host;
        const bool same_official = overed::is_official_overed_host(ep.host) &&
                                   overed::is_official_overed_host(scope);
        if (eq_ci_str(ep.host, scope) || same_official) {
            np_rpcn_set_credentials(cfg.rpcn_username.c_str(), cfg.rpcn_password.c_str(), cfg.rpcn_token.c_str());
        } else {
            np_rpcn_set_credentials("", "", "");
        }
    } else {
        np_rpcn_set_credentials("", "", "");
    }
}

void paste_clipboard_into_modal_locked()
{
    const ModalKind mk = g_menu.modal;
    if (mk == ModalKind::None || is_confirm_modal(mk)) return;
    std::string clip;
    {
        ScopedMutexUnlock unlock(g_menu.mtx);
        clip = acv::input_get_clipboard_text();
    }
    if (g_menu.modal != mk) return;
    if (clip.empty()) {
        g_menu.modal_err = "Clipboard is empty";
        return;
    }
    const bool keep_spaces = (g_menu.modal == ModalKind::EditRpcnPass || g_menu.modal == ModalKind::EditRpcnNewPass);
    const bool digits_only = (g_menu.modal == ModalKind::EditServerPort || g_menu.modal == ModalKind::EditP2PPort ||
                              g_menu.modal == ModalKind::EditWorldPort);
    const size_t max_len = modal_max_len_locked(g_menu.modal);

    /* Trim leading/trailing newlines and (for non-passwords) surrounding whitespace. */
    size_t a = 0, b = clip.size();
    while (a < b && (clip[a] == '\r' || clip[a] == '\n' || (!keep_spaces && (clip[a] == ' ' || clip[a] == '\t')))) a++;
    while (b > a && (clip[b - 1] == '\r' || clip[b - 1] == '\n' || (!keep_spaces && (clip[b - 1] == ' ' || clip[b - 1] == '\t')))) b--;

    /* Replace untouched prefilled values on paste so pasting a password/code never silently concatenates. */
    if (g_menu.modal_untouched) {
        scrub_string(g_menu.modal_input);
        g_menu.modal_untouched = false;
    }

    size_t added = 0;
    for (size_t i = a; i < b && g_menu.modal_input.size() < max_len; ++i) {
        unsigned char ch = static_cast<unsigned char>(clip[i]);
        if (ch == '\r' || ch == '\n') break; /* stop at first line break */
        if (digits_only) {
            if (ch < '0' || ch > '9') continue;
        } else if (ch < 32 || ch >= 127) {
            continue;
        }
        g_menu.modal_input.push_back(static_cast<char>(ch));
        added++;
    }
    scrub_string(clip);
    if (added > 0) {
        g_menu.modal_err.clear();
    } else if (g_menu.modal_input.size() >= max_len) {
        g_menu.modal_err = "Input is already at maximum length (press Delete to clear)";
    } else {
        g_menu.modal_err = "Clipboard had no valid characters for this field";
    }
}

void paste_clipboard_into_osk_locked()
{
    if (!g_menu.osk.active) return;
    const uint64_t gen = g_menu.osk.generation;
    std::string clip;
    {
        ScopedMutexUnlock unlock(g_menu.mtx);
        clip = acv::input_get_clipboard_text();
    }
    if (!g_menu.osk.active || g_menu.osk.generation != gen || clip.empty()) return;
    const unsigned char* s = reinterpret_cast<const unsigned char*>(clip.data());
    const unsigned char* end = s + clip.size();
    while (s < end) {
        unsigned c = *s++;
        if (c == '\r' || c == '\n') break;
        if (c < 0x20 || c == 0x7Fu) continue;
        if (c >= 0x80u) {
            /* Skip invalid/lone UTF-8 continuation bytes (0x80..0xBF) or invalid lead bytes. */
            if (c < 0xC2u || c > 0xF4u) continue;
            int more = (c >= 0xF0u) ? 3 : (c >= 0xE0u) ? 2 : 1;
            if (end - s < more) break;
            c &= (more == 3) ? 0x07u : (more == 2) ? 0x0Fu : 0x1Fu;
            bool valid = true;
            for (int k = 0; k < more; ++k) {
                if ((s[k] & 0xC0u) != 0x80u) { valid = false; break; }
                c = (c << 6) | (s[k] & 0x3Fu);
            }
            if (!valid || c < 0x80u || c > 0x10FFFFu || (c >= 0xD800u && c <= 0xDFFFu)) continue;
            s += more;
        }
        g_menu.osk.on_char(static_cast<uint32_t>(c));
    }
}

void apply_kbm_rebind_locked(int action_idx, const std::string& tok)
{
    if (action_idx < 0 || action_idx >= acv::kRemapActionCount || tok.empty()) return;
    const bool was_builtin = acv::active_control_scheme_const(g_menu.cfg).builtin;
    std::string err;
    const int sidx = acv::control_scheme_ensure_editable(g_menu.cfg, &err);
    if (sidx < 0 || sidx >= static_cast<int>(g_menu.cfg.control_schemes.size())) {
        set_status_locked(err.empty() ? "Could not create editable control scheme" : err, true);
        return;
    }
    auto& sc = g_menu.cfg.control_schemes[static_cast<size_t>(sidx)];
    const auto& desc = acv::kRemapActions[action_idx];
    sc.pad_keys_overrides = acv::set_custom_pad_key(sc.pad_keys_overrides, desc.pad_target, tok);
    acv::control_scheme_sync_legacy_fields(g_menu.cfg);
    g_menu.cfg.kbm_enabled = true;
    apply_live_settings_locked();
    save_config_locked();
    std::string up = tok;
    for (char& c : up) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (was_builtin) {
        set_status_locked("Cloned preset -> '" + sc.name + "' & bound " + desc.label + " -> " + up);
    } else {
        set_status_locked(std::string("Bound ") + desc.label + " -> " + up + " (applied live)");
    }
}

void apply_gamepad_rebind_locked(int action_idx, const std::string& host_btn)
{
    if (action_idx < 0 || action_idx >= acv::kGamepadActionCount || host_btn.empty()) return;
    const bool was_builtin = acv::active_control_scheme_const(g_menu.cfg).builtin;
    std::string err;
    const int sidx = acv::control_scheme_ensure_editable(g_menu.cfg, &err);
    if (sidx < 0 || sidx >= static_cast<int>(g_menu.cfg.control_schemes.size())) {
        set_status_locked(err.empty() ? "Could not create editable control scheme" : err, true);
        return;
    }
    auto& sc = g_menu.cfg.control_schemes[static_cast<size_t>(sidx)];
    const auto& desc = acv::kGamepadActions[action_idx];
    sc.pad_map = acv::set_pad_map_binding(sc.pad_map, desc.pad_button, host_btn);
    acv::control_scheme_sync_legacy_fields(g_menu.cfg);
    apply_live_settings_locked();
    save_config_locked();
    const char* disp = acv::pad_button_display_name(host_btn);
    if (was_builtin) {
        set_status_locked("Cloned preset -> '" + sc.name + "' & mapped " + desc.label + " -> " + disp);
    } else {
        set_status_locked(std::string("Mapped ") + desc.label + " -> " + disp + " (applied live)");
    }
}

void clear_nav_targets_locked(bool activate_pad_focus);

void commit_modal_locked()
{
    std::string err;
    switch (g_menu.modal) {
    case ModalKind::BackupsRestore:
    case ModalKind::Maintenance:
    case ModalKind::AcvdAlphaPreview:
    case ModalKind::ServerBookmarks:
    case ModalKind::VfsMods:
    case ModalKind::DualAudioLang:
        g_menu.modal = ModalKind::None;
        break;
    case ModalKind::DisplayRevertConfirm:
        g_menu.disp_revert_active = false;
        g_menu.disp_revert_deadline_ms = 0;
        save_config_locked();
        g_menu.modal = ModalKind::None;
        set_status_locked("Display changes kept.");
        break;
    case ModalKind::NewProfile:
        if (acv::profile_create(g_menu.cfg, g_menu.modal_input, &err)) {
            if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = g_menu.cfg.active_profile;
            else g_menu.cfg.acv_active_profile = g_menu.cfg.active_profile;
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            g_menu.workshop_world_selected = false;
            g_menu.workshop_selection_init = true;
            save_config_locked();
            set_status_locked("Created & equipped local save '" + g_menu.cfg.active_profile + "'");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::CloneProfile:
        if (acv::profile_clone(g_menu.cfg, g_menu.modal_target_id, g_menu.modal_input, &err)) {
            if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = g_menu.cfg.active_profile;
            else g_menu.cfg.acv_active_profile = g_menu.cfg.active_profile;
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            g_menu.workshop_world_selected = false;
            g_menu.workshop_selection_init = true;
            save_config_locked();
            set_status_locked("Cloned '" + g_menu.modal_target_id + "' -> local save '" + g_menu.cfg.active_profile + "'");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::PvpProfile: {
        acv::PvpUnlockSummary sum{};
        if (acv::profile_create_pvp_ready(g_menu.cfg, g_menu.modal_target_id, g_menu.modal_input, {}, &sum, &err)) {
            if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = g_menu.cfg.active_profile;
            else g_menu.cfg.acv_active_profile = g_menu.cfg.active_profile;
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            g_menu.workshop_world_selected = false;
            g_menu.workshop_selection_init = true;
            save_config_locked();
            std::string msg = "Created PvP-Ready profile '" + g_menu.cfg.active_profile +
                              (g_menu.cfg.save_title_is_acvd ? "' (99,999,999 Au, Rank Bonus 9,999,999"
                                                             : "' (99,999,999 Au, Team Lv 50");
            if (sum.used_param_dir) {
                msg += ", " + std::to_string(sum.parts_total) + " parts, " +
                       std::to_string(sum.missions_cleared) + " missions";
            } else {
                msg += ", full Shop unlocked";
            }
            msg += " - source save untouched)";
            set_status_locked(msg);
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    }
    case ModalKind::DeleteConfirm: {
        bool target_is_world = false;
        for (const auto& p : g_menu.cfg.profiles) {
            if (p.id == g_menu.modal_target_id) {
                target_is_world = (p.world_synced || p.gprog_world_bound);
                break;
            }
        }
        if (target_is_world && !g_menu.delete_world_armed) {
            g_menu.delete_world_armed = true;
            g_menu.modal_err = "World slot armed - click CONFIRM MOVE TO TRASH again to move local files to .trash/";
            break;
        }
        std::string trash_path;
        if (acv::profile_delete(g_menu.cfg, g_menu.modal_target_id, &err, &trash_path)) {
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            set_status_locked("Moved profile '" + g_menu.modal_target_id + "' to recoverable trash (profiles/.trash/)");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
            g_menu.delete_world_armed = false;
        } else {
            g_menu.modal_err = err;
        }
        break;
    }
    case ModalKind::ResetDefaultConfirm: {
        std::string bkp_path;
        if (acv::profile_reset_default(g_menu.cfg, true, &bkp_path, &err)) {
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            set_status_locked(bkp_path.empty()
                ? "Default save profile cleared (empty)"
                : "Default profile cleared (backup saved to backups/)");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    }
    case ModalKind::NewServerBookmark: {
        std::string saved_id;
        if (acv::server_bookmark_save_current(g_menu.cfg, g_menu.modal_input, &saved_id, &err)) {
            const int bidx = acv::find_server_bookmark_index(g_menu.cfg, saved_id);
            const std::string saved_name =
                (bidx >= 0 && bidx < static_cast<int>(g_menu.cfg.custom_server_bookmarks.size()))
                    ? g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(bidx)].name
                    : saved_id;
            save_config_locked();
            set_status_locked("Saved community server bookmark '" + saved_name + "'");
            const bool reopen = g_menu.server_bookmarks_return_after_save;
            g_menu.server_bookmarks_return_after_save = false;
            g_menu.modal = reopen ? ModalKind::ServerBookmarks : ModalKind::None;
            g_menu.modal_err.clear();
            start_server_bookmarks_probe_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    }
    case ModalKind::EditOnlineId:
        if (acv::validate_online_id(g_menu.modal_input, &err)) {
            g_menu.cfg.online_id = g_menu.modal_input;
            acv::social_set_self_online_id(g_menu.cfg.online_id);
            save_config_locked();
            set_status_locked("Online ID set to '" + g_menu.cfg.online_id + "'");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditServerHost:
        if (acv::validate_server_host(g_menu.modal_input, &err)) {
            if (g_menu.cfg.custom_server_host != g_menu.modal_input) {
                /* Reset sticky self-signed TLS opt-in whenever the target host changes. */
                g_menu.cfg.custom_insecure_tls = false;
            }
            g_menu.cfg.custom_server_host = g_menu.modal_input;
            if (g_menu.cfg.servers.size() >= 4) g_menu.cfg.servers[3].host = g_menu.cfg.custom_server_host;
            set_status_locked("Custom / LAN server host set to '" + g_menu.cfg.custom_server_host + "'");
            save_config_locked();
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditServerPort: {
        int p = 0;
        if (acv::parse_port_strict(g_menu.modal_input, 1, 65535, p)) {
            g_menu.cfg.custom_server_port = p;
            if (g_menu.cfg.servers.size() >= 4) g_menu.cfg.servers[3].port = p;
            set_status_locked("Custom / LAN server port set to " + std::to_string(p));
            save_config_locked();
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = "Port must be an integer 1..65535";
        }
        break;
    }
    case ModalKind::EditP2PPort: {
        int p = 0;
        if (acv::parse_port_strict(g_menu.modal_input, 1024, 65535, p)) {
            g_menu.cfg.p2p_port = p;
            save_config_locked();
            set_status_locked("P2P UDP port set to " + std::to_string(p));
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = "P2P port must be an integer 1024..65535";
        }
        break;
    }
    case ModalKind::EditWorldHost:
        if (acv::validate_server_host(g_menu.modal_input, &err)) {
            g_menu.cfg.world_server_host = g_menu.modal_input;
            save_config_locked();
            set_status_locked("World Gate host set to '" + g_menu.cfg.world_server_host + "'");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditWorldPort: {
        int p = 0;
        if (acv::parse_port_strict(g_menu.modal_input, 1, 65535, p)) {
            g_menu.cfg.world_server_port = p;
            save_config_locked();
            set_status_locked("World Gate port set to " + std::to_string(p));
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = "Port must be an integer 1..65535";
        }
        break;
    }
    case ModalKind::EditWorldPubkey:
        if (acv::validate_world_pubkey_path(g_menu.modal_input, &err)) {
            g_menu.cfg.world_pubkey_path = g_menu.modal_input;
            save_config_locked();
            set_status_locked(g_menu.cfg.world_pubkey_path.empty()
                                  ? "World PublicKey.pem path cleared"
                                  : ("World PublicKey.pem path saved"));
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditSecondaryDisc:
        if (acv::validate_secondary_disc_path_syntax(g_menu.modal_input, &err)) {
            std::string& dst = g_menu.cfg.save_title_is_acvd
                ? g_menu.cfg.acvd_secondary_disc_path
                : g_menu.cfg.acv_secondary_disc_path;
            dst = g_menu.modal_input;
            g_menu.dual_audio_plan_cache = acv::resolve_dual_audio_mount_plan(g_menu.cfg);
            g_menu.dual_audio_cache_valid = true;
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked(dst.empty()
                ? "Secondary regional disc path cleared"
                : ("Secondary disc: " + g_menu.dual_audio_plan_cache.secondary.status_summary));
            const bool reopen = g_menu.dual_audio_return_after_edit;
            g_menu.dual_audio_return_after_edit = false;
            g_menu.modal = reopen ? ModalKind::DualAudioLang : ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditRpcnUser:
        if (g_menu.modal_input.empty() || acv::validate_online_id(g_menu.modal_input, &err)) {
            g_menu.cfg.rpcn_username = g_menu.modal_input;
            const auto ep = acv::active_server_endpoint(g_menu.cfg);
            if (!ep.host.empty()) g_menu.cfg.rpcn_cred_host = ep.host;
            g_menu.cfg.rpcn_env_creds = false;
            g_menu.cfg.rpcn_verified = false;
            if (!g_menu.cfg.rpcn_username.empty()) {
                acv::social_set_self_online_id(g_menu.cfg.rpcn_username);
            }
            g_menu.rpcn_auth_ok = false;
            g_menu.rpcn_auth_err = false;
            g_menu.rpcn_auth_msg.clear();
            save_config_locked();
            set_status_locked(g_menu.cfg.rpcn_username.empty()
                                  ? "Cleared callsign"
                                  : ("OVERED callsign set to '" + g_menu.cfg.rpcn_username + "'"));
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditRpcnPass:
        if (g_menu.modal_input.empty() || acv::validate_rpcn_password(g_menu.modal_input, &err)) {
            g_menu.cfg.rpcn_password = g_menu.modal_input;
            const auto ep = acv::active_server_endpoint(g_menu.cfg);
            if (!ep.host.empty()) g_menu.cfg.rpcn_cred_host = ep.host;
            g_menu.cfg.rpcn_env_creds = false;
            g_menu.cfg.rpcn_verified = false;
            g_menu.rpcn_auth_ok = false;
            g_menu.rpcn_auth_err = false;
            g_menu.rpcn_auth_msg.clear();
            save_config_locked();
            set_status_locked(g_menu.cfg.rpcn_password.empty()
                                  ? "Cleared password"
                                  : "Password saved privately to rpcn_account.ini");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditRpcnNewPass:
        if (g_menu.modal_input.empty() || acv::validate_rpcn_password(g_menu.modal_input, &err)) {
            g_menu.rpcn_reset_new_pass = g_menu.modal_input;
            set_status_locked(g_menu.rpcn_reset_new_pass.empty()
                                  ? "Cleared recovery new password"
                                  : "New password ready - select UPDATE PASS to apply");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditRpcnEmail:
        if (g_menu.modal_input.empty() || acv::validate_email_basic(g_menu.modal_input, &err)) {
            g_menu.cfg.rpcn_email = g_menu.modal_input;
            save_config_locked();
            set_status_locked(g_menu.cfg.rpcn_email.empty()
                                  ? "Cleared account email"
                                  : "Account email saved privately to rpcn_account.ini");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::EditRpcnToken:
        if (g_menu.modal_input.empty() || acv::validate_rpcn_token(g_menu.modal_input, &err)) {
            g_menu.cfg.rpcn_token = g_menu.modal_input;
            const auto ep = acv::active_server_endpoint(g_menu.cfg);
            if (!ep.host.empty()) g_menu.cfg.rpcn_cred_host = ep.host;
            g_menu.cfg.rpcn_env_creds = false;
            save_config_locked();
            set_status_locked(g_menu.cfg.rpcn_token.empty()
                                  ? "Cleared verification / reset code"
                                  : "Verification / reset code saved privately to rpcn_account.ini");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::AddFriend: {
        if (acv::social_add_friend(g_menu.modal_input, &err)) {
            g_menu.social_focus_pilot = g_menu.modal_input;
            g_menu.social_subtab = 0;
            acv::social_request_presence_now();
            set_status_locked("Added '" + g_menu.modal_input + "' to friends list");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    }
    case ModalKind::WorldSyncWarn:
        if (g_menu.world_guard.kind != acv::WorldSaveGuardKind::FirstBindFromIndep)
            break;
        g_menu.world_guard_confirmed = true;
        close_modal_locked();
        save_config_locked();
        g_menu.launch_requested = true;
        g_menu.cv.notify_all();
        break;
    case ModalKind::MotdDetail:
        close_modal_locked();
        break;
    case ModalKind::RpcnAuth:
        if (g_menu.rpcn_panel == 1) start_rpcn_auth_action_locked(RpcnAuthOp::CreateAccount);
        else if (g_menu.rpcn_panel == 2) start_rpcn_auth_action_locked(RpcnAuthOp::ResetPassword);
        else start_rpcn_auth_action_locked(RpcnAuthOp::TestLogin);
        break;
    case ModalKind::RebindKey:
        /* Clicking "BIND LMB (MOUSE1)" inside the RebindKey modal binds mouse1 cleanly. */
        if (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount) {
            apply_kbm_rebind_locked(g_menu.rebind_action_idx, "mouse1");
        }
        g_menu.rebind_action_idx = -1;
        close_modal_locked();
        break;
    case ModalKind::RebindGamepad:
        /* Clicking "RESET DEFAULT" resets this single gamepad button back to identity. */
        if (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kGamepadActionCount) {
            const auto& desc = acv::kGamepadActions[g_menu.rebind_action_idx];
            apply_gamepad_rebind_locked(g_menu.rebind_action_idx, desc.pad_button);
        }
        g_menu.rebind_action_idx = -1;
        g_menu.rebind_gp_wait_release = false;
        close_modal_locked();
        break;
    case ModalKind::NewControlScheme: {
        const auto& cur_sc = acv::active_control_scheme_const(g_menu.cfg);
        if (acv::control_scheme_create(g_menu.cfg, g_menu.modal_input, cur_sc.base_preset, &err)) {
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked("Created control scheme '" + acv::active_control_scheme_const(g_menu.cfg).name + "'");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    }
    case ModalKind::CloneControlScheme:
        if (acv::control_scheme_clone(g_menu.cfg, g_menu.modal_target_id, g_menu.modal_input, &err)) {
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked("Cloned scheme -> '" + acv::active_control_scheme_const(g_menu.cfg).name + "'");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::RenameControlScheme:
        if (acv::control_scheme_rename(g_menu.cfg, g_menu.modal_target_id, g_menu.modal_input, &err)) {
            save_config_locked();
            set_status_locked("Renamed control scheme to '" + acv::active_control_scheme_const(g_menu.cfg).name + "'");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::DeleteControlSchemeConfirm:
        if (acv::control_scheme_delete(g_menu.cfg, g_menu.modal_target_id, &err)) {
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked("Deleted custom control scheme");
            close_modal_locked();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::WorldForceUploadConfirm:
    case ModalKind::None:
        break;
    }
}

void clear_nav_targets_locked(bool activate_pad_focus)
{
    g_menu.hits.clear();
    g_menu.focus_items.clear();
    g_menu.nav.reset(activate_pad_focus);
}

void poll_pad_release_guard_unlocked()
{
    const uint64_t gen = g_menu.pad_release_guard_gen.load(std::memory_order_acquire);
    if (gen == 0ull) return;
    constexpr uint32_t kCloseBtns =
        acv::kMenuPadAccept | acv::kMenuPadCancel | acv::kMenuPadStart;
    if ((acv::input_poll_menu_gamepad_raw(false) & kCloseBtns) != 0u) {
        return;
    }
    std::lock_guard<std::mutex> life_lk(g_menu.osk_lifecycle_mtx);
    bool should_release = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode == Mode::InGameHidden &&
            g_menu.pad_release_guard_gen.load(std::memory_order_relaxed) == gen) {
            g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
            should_release = true;
        }
    }
    if (should_release) {
        acv::input_set_overlay_visible(false, rsx_d3d12_hwnd());
    }
}

void finish_osk_from_ui_unlocked(bool ok, uint64_t expected_gen, void* hwnd,
                                 bool wait_pad_release = false)
{
    static const CellOskDialogChar kEmpty = 0;
    std::lock_guard<std::mutex> life_lk(g_menu.osk_lifecycle_mtx);

    std::vector<uint16_t> out_text;
    bool restore_overlay = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (!g_menu.osk.finish_if_generation(ok, expected_gen, out_text)) return;
        Mode prev = (g_menu.osk_prev_mode == Mode::InGameOverlay)
                  ? Mode::InGameOverlay : Mode::InGameHidden;
        g_menu.osk_prev_mode = Mode::InGameHidden;
        g_menu.mode = prev;
        clear_nav_targets_locked(g_menu.nav.pad_focus_active());
        g_menu.pad_repeater.arm_suppress_on_next_poll();
        restore_overlay = (prev == Mode::InGameOverlay);
        g_menu.visible_fast.store(restore_overlay ? 1 : 0, std::memory_order_release);
        if (!restore_overlay && wait_pad_release) {
            g_menu.pad_release_guard_gen.store(++g_menu.pad_release_guard_seq, std::memory_order_release);
        } else {
            g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
        }
    }

    rsx_d3d12_overlay_repaint(restore_overlay ? 1 : 0);
    if (restore_overlay) {
        acv::input_set_overlay_visible(true, hwnd ? hwnd : rsx_d3d12_hwnd());
        rsx_d3d12_overlay_wake();
    } else if (!wait_pad_release) {
        acv::input_set_overlay_visible(false, hwnd ? hwnd : rsx_d3d12_hwnd());
    }
    /* Pass a non-null empty buffer on ok+empty so cellOskDialog clears s_text instead of keeping init_text. */
    const CellOskDialogChar* ptr = ok ? (out_text.empty() ? &kEmpty : out_text.data()) : nullptr;
    const u32 n = ok ? static_cast<u32>(out_text.size()) : 0u;
    cellOskDialog_host_finish(ok ? 1 : 0, ptr, n);
}

void hide_ingame_overlay_unlocked(void* hwnd, bool wait_pad_release = false)
{
    std::lock_guard<std::mutex> life_lk(g_menu.osk_lifecycle_mtx);
    bool did_hide = false;
    bool invite_sent = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode == Mode::InGameOverlay) {
            g_menu.mode = Mode::InGameHidden;
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
            invite_sent = g_menu.social_invite_sent;
            g_menu.social_invite_mode = false;
            g_menu.social_invite_sent = false;
            g_menu.social_invite_room_id = 0;
            g_menu.hits.clear();
            g_menu.focus_items.clear();
            g_menu.visible_fast.store(0, std::memory_order_release);
            g_menu.pad_release_guard_gen.store(wait_pad_release ? ++g_menu.pad_release_guard_seq : 0ull,
                                               std::memory_order_release);
            did_hide = true;
        }
    }
    if (did_hide) {
        acv::social_finish_active_gui(invite_sent);
        rsx_d3d12_overlay_repaint(0);
        if (!wait_pad_release) {
            acv::input_set_overlay_visible(false, hwnd ? hwnd : rsx_d3d12_hwnd());
        }
    }
}

void osk_host_open(const CellOskDialogChar* prompt, const CellOskDialogChar* text, u32 limit)
{
    static const CellOskDialogChar kEmpty = 0;
    std::lock_guard<std::mutex> life_lk(g_menu.osk_lifecycle_mtx);

    if (ps3_no_user_input()) {
        /* Dynamic PS3_NO_USER_INPUT toggle fallback: accept initial text immediately. */
        u32 cap = std::min<u32>(limit, acv::OskState::kMaxTextLen);
        u32 n = 0;
        if (text) {
            while (n < cap && text[n] != 0) n++;
        }
        cellOskDialog_host_finish(1, text ? text : &kEmpty, n);
        return;
    }

    bool open_steam_osk = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode != Mode::InGameOsk) {
            g_menu.osk_prev_mode = (g_menu.mode == Mode::InGameOverlay)
                                 ? Mode::InGameOverlay : Mode::InGameHidden;
        }
        g_menu.osk.open(prompt, text, limit);
        g_menu.osk_vkb_open = initial_vkb_open_locked();
        open_steam_osk = (!g_menu.nav.pad_focus_active() && !g_menu.osk_vkb_open && acv::is_steam_deck_env());
        g_menu.vkb_layer = 0;
        g_menu.mode = Mode::InGameOsk;
        clear_nav_targets_locked(g_menu.nav.pad_focus_active());
        g_menu.pad_repeater.arm_suppress_on_next_poll();
        g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
        g_menu.visible_fast.store(1, std::memory_order_release);
    }
    if (open_steam_osk) acv::open_steamos_virtual_keyboard();
    acv::input_set_overlay_visible(true, rsx_d3d12_hwnd());
    rsx_d3d12_overlay_repaint(1);
    rsx_d3d12_overlay_wake();
}

void osk_host_close(void)
{
    std::lock_guard<std::mutex> life_lk(g_menu.osk_lifecycle_mtx);
    bool restore_overlay = false;
    bool was_osk = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        was_osk = (g_menu.mode == Mode::InGameOsk) || g_menu.osk.active;
        g_menu.osk.abort_from_guest();
        if (g_menu.mode == Mode::InGameOsk) {
            Mode prev = (g_menu.osk_prev_mode == Mode::InGameOverlay)
                      ? Mode::InGameOverlay : Mode::InGameHidden;
            g_menu.osk_prev_mode = Mode::InGameHidden;
            g_menu.mode = prev;
            clear_nav_targets_locked(g_menu.nav.pad_focus_active());
            g_menu.pad_repeater.arm_suppress_on_next_poll();
            g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
            restore_overlay = (prev == Mode::InGameOverlay);
            g_menu.visible_fast.store(restore_overlay ? 1 : 0, std::memory_order_release);
        }
    }
    if (was_osk) {
        rsx_d3d12_overlay_repaint(restore_overlay ? 1 : 0);
        acv::input_set_overlay_visible(restore_overlay, rsx_d3d12_hwnd());
        if (restore_overlay) {
            rsx_d3d12_overlay_wake();
        }
    }
}

const CellOskDialogHost kOskHost = {
    osk_host_open,
    osk_host_close,
};

bool should_install_osk_host()
{
    if (ps3_no_user_input()) return false;
    if (const char* pad = std::getenv("PAD_FILE"); pad && *pad) return false;
    if (const char* ap = std::getenv("ACV_AUTOPAD"); ap && std::strcmp(ap, "1") == 0) return false;
    if (const char* ov = std::getenv("ACV_OSK_OVERLAY"); ov && std::strcmp(ov, "0") == 0) return false;
    return true;
}

void social_gui_wake()
{
    rsx_d3d12_overlay_repaint(1);
    rsx_d3d12_overlay_wake();
}

void install_osk_host_if_interactive()
{
    if (!should_install_osk_host()) return;
    std::lock_guard<std::mutex> lk(g_menu.mtx);
    if (g_menu.osk_host_registered) return;
    cellOskDialog_set_host(&kOskHost);
    acv::social_enable_gui_hooks(social_gui_wake);
    g_menu.osk_host_registered = true;
}

void start_tactical_map_fetch_for_host(const std::string& raw_host)
{
    if (ps3_no_user_input() || raw_host.empty() ||
        (g_menu.mode == Mode::PrebootMenu &&
         (g_menu.launch_blade == 2 || now_steady_ms() - g_menu.play_blade_since_ms < 400)))
    {
        acv::tactical_map_clear();
        return;
    }
    const bool is_ip_or_local = (raw_host == "localhost") ||
                                std::isdigit(static_cast<unsigned char>(raw_host[0])) != 0;
    const bool use_https = !is_ip_or_local;
    acv::tactical_map_start_fetch(raw_host, use_https ? 443 : 36101, use_https, /*use_v2=*/true);
}

void start_announcement_fetch_for_host(const std::string& raw_host)
{
    if (ps3_no_user_input() || raw_host.empty() ||
        (g_menu.mode == Mode::PrebootMenu &&
         (g_menu.launch_blade == 2 || now_steady_ms() - g_menu.play_blade_since_ms < 400)))
    {
        acv::server_announcement_clear();
        return;
    }
    const bool is_ip_or_local = (raw_host == "localhost") ||
                                std::isdigit(static_cast<unsigned char>(raw_host[0])) != 0;
    const bool use_https = !is_ip_or_local;
    acv::server_announcement_start_fetch(raw_host, use_https ? 443 : 36101, use_https);
}

void execute_action_locked(int action, int param, int* osk_finish_req = nullptr,
                           uint64_t* osk_finish_gen = nullptr, bool* resume_req = nullptr)
{
    switch (action) {
    case ACT_CONTROL_SCROLL: {
        const int total = (g_menu.controls_subtab == 2) ? acv::kGamepadActionCount : acv::kRemapActionCount;
        g_menu.controls_scroll = std::clamp(g_menu.controls_scroll + param, 0, std::max(0, total - 8));
        break;
    }
    case ACT_CONTROLS_SUBTAB:
        g_menu.controls_subtab = std::clamp(param, 0, 2);
        g_menu.controls_scroll = 0;
        break;
    case ACT_CYCLE_CONTROL_SCHEME: {
        acv::control_schemes_init_builtins(g_menu.cfg);
        const int n = static_cast<int>(g_menu.cfg.control_schemes.size());
        if (n > 0) {
            const int dir = (param < 0) ? -1 : 1;
            const int cur = std::max(0, acv::active_control_scheme_index(g_menu.cfg));
            const int next = (cur + n + dir) % n;
            acv::control_scheme_select(g_menu.cfg, g_menu.cfg.control_schemes[static_cast<size_t>(next)].id);
            apply_live_settings_locked();
            save_config_locked();
            const auto& sc = acv::active_control_scheme_const(g_menu.cfg);
            set_status_locked(std::string("Control Scheme: ") + (sc.builtin ? "[PRESET] " : "[CUSTOM] ") +
                              sc.name + " (applied live)");
        }
        break;
    }
    case ACT_NEW_CONTROL_SCHEME:
        open_text_modal_locked(ModalKind::NewControlScheme, "");
        break;
    case ACT_CLONE_CONTROL_SCHEME: {
        const auto& sc = acv::active_control_scheme_const(g_menu.cfg);
        g_menu.modal_target_id = sc.id;
        size_t cut = std::min<size_t>(sc.name.size(), 20u);
        while (cut > 0 && cut < sc.name.size() &&
               (static_cast<unsigned char>(sc.name[cut]) & 0xC0u) == 0x80u) {
            --cut;
        }
        open_text_modal_locked(ModalKind::CloneControlScheme, sc.name.substr(0, cut) + " Copy");
        break;
    }
    case ACT_RENAME_CONTROL_SCHEME: {
        const auto& sc = acv::active_control_scheme_const(g_menu.cfg);
        if (sc.builtin) {
            set_status_locked("Built-in presets are read-only - click CLONE to customize", true);
        } else {
            g_menu.modal_target_id = sc.id;
            open_text_modal_locked(ModalKind::RenameControlScheme, sc.name);
        }
        break;
    }
    case ACT_DELETE_CONTROL_SCHEME: {
        const auto& sc = acv::active_control_scheme_const(g_menu.cfg);
        if (sc.builtin) {
            set_status_locked("Built-in presets cannot be deleted", true);
        } else {
            capture_modal_return_locked();
            g_menu.modal_target_id = sc.id;
            g_menu.modal = ModalKind::DeleteControlSchemeConfirm;
            g_menu.modal_err.clear();
        }
        break;
    }
    case ACT_PROFILE_SCROLL:
        g_menu.profile_scroll = std::clamp(g_menu.profile_scroll + param, 0,
                                           std::max(0, static_cast<int>(g_menu.cfg.profiles.size()) - 1));
        break;
    case ACT_BLADE:
    {
        const int next = std::clamp(param, 0, 3);
        g_menu.blade = next;
        if (next >= 2)
            g_menu.last_right_blade = next;
        if (next < 3)
        {
            if (g_menu.launch_blade != next)
                g_menu.play_blade_since_ms = now_steady_ms();
            g_menu.launch_blade = next;
            const acv::NetMode mode =
                next == 0   ? acv::NetMode::Overed
                : next == 1 ? (g_menu.indep_submode ? acv::NetMode::Custom : acv::NetMode::Independent)
                            : acv::NetMode::Offline;
            for (size_t i = 0; i < g_menu.cfg.servers.size(); ++i)
                if (g_menu.cfg.servers[i].mode == mode)
                {
                    g_menu.cfg.active_server_idx = static_cast<int>(i);
                    g_menu.cfg.online_without_psnr = false;
                    break;
                }
            if (next == 0 && g_menu.cfg.world_mode)
            {
                auto_select_world_locked();
            }
            if (next == 2)
            {
                acv::tactical_map_clear();
                acv::server_announcement_clear();
                acv::updater_cancel_install();
            }
            apply_live_settings_locked();
            save_config_locked();
        }
        if (g_menu.remembered_action[next])
            g_menu.nav.focus_target(g_menu.remembered_action[next], g_menu.remembered_param[next],
                                    g_menu.remembered_zone[next]);
        else
            g_menu.nav.focus_target(next == 3                                ? ACT_SETTINGS_TAB
                                    : next == 0 && !g_menu.cfg.rpcn_verified ? ACT_RPCN_TEST_LOGIN
                                                                             : ACT_LAUNCH,
                                    next == 3 ? g_menu.settings_tab : 0,
                                    next == 3 ? acv::kNavZoneTopTabs : acv::kNavZoneContent);
        break;
    }
    case ACT_SETTINGS_TAB: {
        const int next_tab = std::clamp(param, 0, 4);
        if (next_tab != g_menu.settings_tab) {
            g_menu.tab_anim_dir = (next_tab > g_menu.settings_tab) ? 1 : -1;
            g_menu.tab_anim_t = 0.0f;
        }
        g_menu.settings_tab = next_tab;
        g_menu.blade = 3;
        g_menu.last_right_blade = 3;
        if (g_menu.preboot_screen != PrebootScreen::Options) {
            g_menu.preboot_prev_screen = g_menu.preboot_screen;
            g_menu.preboot_screen = PrebootScreen::Options;
            g_menu.screen_anim_dir = 1;
            g_menu.screen_anim_t = 0.0f;
        }
        g_menu.nav.focus_target(ACT_SETTINGS_TAB, g_menu.settings_tab, acv::kNavZoneTopTabs);
        break;
    }
    case ACT_HUB_SELECT_GAME:
        if (param == 10 || param == 11) {
            /* Inline active-title context switch in Options / SaveManager (keeps current screen). */
            const bool want_vd = (param == 11);
            g_menu.selected_title = want_vd ? overed::TitleId::Acvd : overed::TitleId::Acv;
            acv::config_set_save_title(g_menu.cfg, want_vd);
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            g_menu.profile_scroll = 0;
            g_menu.indep_save_scroll = 0.0f;
            g_menu.indep_save_scroll_target = 0.0f;
            g_menu.workshop_selection_init = false;
            g_menu.vfs_mods_cache_valid = false;
            g_menu.dual_audio_cache_valid = false;
            if (want_vd) {
                g_menu.acv_carryover_cache = acv::list_acv_carryover_profiles(g_menu.cfg);
                if (g_menu.acv_carryover_idx >= static_cast<int>(g_menu.acv_carryover_cache.size())) {
                    g_menu.acv_carryover_idx = 0;
                }
            }
            if (g_menu.cfg.rpcn_verified) start_world_pilot_probe_locked(false);
            start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            set_status_locked(want_vd
                ? "Active context switched to Armored Core: Verdict Day (saves, mods & voice/subs)"
                : "Active context switched to Armored Core V (saves, mods & voice/subs)");
            break;
        }
        if (param == 0) {
            g_menu.selected_title = overed::TitleId::Acv;
            acv::config_set_save_title(g_menu.cfg, false);
            g_menu.vfs_mods_cache_valid = false;
            g_menu.dual_audio_cache_valid = false;
            const auto gf = probe_game_files_locked(overed::TitleId::Acv);
            if (!gf.ready) {
                open_inline_setup_locked();
                break;
            }
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            g_menu.indep_save_scroll = 0.0f;
            g_menu.indep_save_scroll_target = 0.0f;
            g_menu.workshop_selection_init = false;
            g_menu.preview_target_profile_id.clear();
            g_menu.preview_target_empty_slot = false;
            g_menu.preboot_prev_screen = PrebootScreen::GameHub;
            g_menu.preboot_screen = PrebootScreen::PlaySelect;
            g_menu.screen_anim_dir = 1;
            g_menu.screen_anim_t = 0.0f;
            g_menu.hover_tip_armed = false;
            if (g_menu.cfg.rpcn_verified) start_world_pilot_probe_locked(false);
            start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            g_menu.hits.clear();
            g_menu.focus_items.clear();
            const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
            int sel_local = indep_idxs.empty() ? 0 : indep_idxs.front();
            for (int idx : indep_idxs) {
                if (g_menu.cfg.profiles[static_cast<size_t>(idx)].id == g_menu.cfg.active_profile) {
                    sel_local = idx;
                    break;
                }
            }
            const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
            const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
            const int wp = g_menu.cfg.rpcn_verified
                ? acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host) : -1;
            const bool def_world = g_menu.cfg.rpcn_verified &&
                (indep_idxs.empty() || (wp >= 0 && g_menu.cfg.profiles[static_cast<size_t>(wp)].has_save));
            if (def_world && g_menu.cfg.active_server_idx == 0) {
                apply_play_mode_locked(acv::NetMode::Overed);
                start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            }
            g_menu.workshop_world_selected = def_world;
            g_menu.workshop_selection_init = true;
            g_menu.nav.focus_target(def_world ? ACT_PLAY_OVERED : ACT_SELECT_PROFILE,
                                    def_world ? 0 : sel_local,
                                    acv::kNavZoneContent);
        } else if (param == 1) {
            g_menu.selected_title = overed::TitleId::Acvd;
            acv::config_set_save_title(g_menu.cfg, true);
            g_menu.vfs_mods_cache_valid = false;
            g_menu.dual_audio_cache_valid = false;
            const auto gf = probe_game_files_locked(overed::TitleId::Acvd);
            if (!gf.ready) {
                open_inline_setup_locked();
                break;
            }
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            g_menu.indep_save_scroll = 0.0f;
            g_menu.indep_save_scroll_target = 0.0f;
            g_menu.workshop_selection_init = false;
            g_menu.preview_target_profile_id.clear();
            g_menu.preview_target_empty_slot = false;
            g_menu.acv_carryover_cache = acv::list_acv_carryover_profiles(g_menu.cfg);
            if (g_menu.acv_carryover_idx >= static_cast<int>(g_menu.acv_carryover_cache.size())) {
                g_menu.acv_carryover_idx = 0;
            }
            g_menu.preboot_prev_screen = PrebootScreen::GameHub;
            g_menu.preboot_screen = PrebootScreen::PlaySelect;
            g_menu.screen_anim_dir = 1;
            g_menu.screen_anim_t = 0.0f;
            g_menu.hover_tip_armed = false;
            g_menu.hits.clear();
            g_menu.focus_items.clear();
            const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
            int sel_local = indep_idxs.empty() ? 0 : indep_idxs.front();
            for (int idx : indep_idxs) {
                if (g_menu.cfg.profiles[static_cast<size_t>(idx)].id == g_menu.cfg.active_profile) {
                    sel_local = idx;
                    break;
                }
            }
            const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
            const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
            const int wp = g_menu.cfg.rpcn_verified
                ? acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host) : -1;
            const bool def_world = g_menu.cfg.rpcn_verified &&
                (indep_idxs.empty() || (wp >= 0 && g_menu.cfg.profiles[static_cast<size_t>(wp)].has_save));
            if (def_world && g_menu.cfg.active_server_idx == 0) {
                apply_play_mode_locked(acv::NetMode::Overed);
            }
            g_menu.workshop_world_selected = def_world;
            g_menu.workshop_selection_init = true;
            g_menu.nav.focus_target(def_world ? ACT_PLAY_OVERED : ACT_SELECT_PROFILE,
                                    def_world ? 1 : sel_local,
                                    acv::kNavZoneContent);
            if (g_menu.cfg.rpcn_verified) {
                start_world_pilot_probe_locked(false);
            }
            start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
        }
        break;
    case ACT_PREBOOT_SCREEN: {
        const auto target = static_cast<PrebootScreen>(std::clamp(param, 0, 6));
        if (target == PrebootScreen::PlaySelect && !probe_game_files_locked(g_menu.selected_title).ready) {
            open_inline_setup_locked();
            break;
        }
        if (target != g_menu.preboot_screen) {
            if (g_menu.modal == ModalKind::ServerBookmarks) {
                g_menu.modal = ModalKind::None;
                if (target == PrebootScreen::Options) g_menu.settings_tab = 4; /* System / Network tab */
            }
            const bool going_back = (target == PrebootScreen::GameHub) ||
                                    (target == PrebootScreen::PlaySelect &&
                                     g_menu.preboot_screen != PrebootScreen::GameHub);
            if (target == PrebootScreen::Options || target == PrebootScreen::News ||
                target == PrebootScreen::Friends || target == PrebootScreen::SaveManager ||
                target == PrebootScreen::InlineSetup) {
                if (g_menu.preboot_screen == PrebootScreen::GameHub ||
                    g_menu.preboot_screen == PrebootScreen::PlaySelect) {
                    g_menu.preboot_prev_screen = g_menu.preboot_screen;
                }
            }
            g_menu.preboot_screen = target;
            g_menu.screen_anim_dir = going_back ? -1 : 1;
            g_menu.screen_anim_t = 0.0f;
            g_menu.hover_tip_armed = false;
            g_menu.preview_target_profile_id.clear();
            g_menu.preview_target_empty_slot = false;
            /* Always keep selected_title and save_title_is_acvd synchronized! */
            const bool is_vd = (g_menu.selected_title == overed::TitleId::Acvd);
            if (g_menu.cfg.save_title_is_acvd != is_vd) {
                acv::config_set_save_title(g_menu.cfg, is_vd);
                g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
                g_menu.vfs_mods_cache_valid = false;
                g_menu.dual_audio_cache_valid = false;
            }
            if (target == PrebootScreen::InlineSetup) {
                ensure_setup_app_initialized_locked();
            } else if (target == PrebootScreen::Friends) {
                acv::social_request_presence_now();
                start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            } else if (target == PrebootScreen::SaveManager || target == PrebootScreen::PlaySelect ||
                       target == PrebootScreen::Options) {
                g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
                if (target == PrebootScreen::SaveManager && g_menu.workshop_world_selected && g_menu.cfg.rpcn_verified) {
                    const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
                    const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                        ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
                    const int wp = acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host);
                    if (wp >= 0) g_menu.selected_profile_row = wp;
                }
                if (is_vd) {
                    g_menu.acv_carryover_cache = acv::list_acv_carryover_profiles(g_menu.cfg);
                    if (g_menu.acv_carryover_idx >= static_cast<int>(g_menu.acv_carryover_cache.size())) {
                        g_menu.acv_carryover_idx = 0;
                    }
                }
                if (target == PrebootScreen::PlaySelect && g_menu.cfg.rpcn_verified) {
                    start_world_pilot_probe_locked(false);
                }
            } else if (target == PrebootScreen::News) {
                start_announcement_fetch_for_host(map_host_for_cfg(g_menu.cfg));
                start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            }
            g_menu.hits.clear();
            g_menu.focus_items.clear();
            if (target == PrebootScreen::GameHub) {
                g_menu.nav.focus_target(ACT_HUB_SELECT_GAME,
                                        g_menu.selected_title == overed::TitleId::Acvd ? 1 : 0,
                                        acv::kNavZoneContent);
            } else if (target == PrebootScreen::PlaySelect) {
                const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
                int sel_local = indep_idxs.empty() ? 0 : indep_idxs.front();
                for (int idx : indep_idxs) {
                    if (g_menu.cfg.profiles[static_cast<size_t>(idx)].id == g_menu.cfg.active_profile) {
                        sel_local = idx;
                        break;
                    }
                }
                const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
                const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                    ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
                const int wp = g_menu.cfg.rpcn_verified
                    ? acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host) : -1;
                if (!g_menu.workshop_selection_init) {
                    g_menu.workshop_world_selected = g_menu.cfg.rpcn_verified &&
                        (indep_idxs.empty() || (wp >= 0 && g_menu.cfg.profiles[static_cast<size_t>(wp)].has_save));
                    g_menu.workshop_selection_init = true;
                }
                const bool use_w = g_menu.workshop_world_selected && g_menu.cfg.rpcn_verified;
                g_menu.nav.focus_target(use_w ? ACT_PLAY_OVERED : ACT_SELECT_PROFILE,
                                        use_w ? (is_vd ? 1 : 0) : sel_local,
                                        acv::kNavZoneContent);
            } else if (target == PrebootScreen::InlineSetup) {
                g_menu.nav.focus_target(ACT_SETUP_BROWSE_DISC, 0, acv::kNavZoneContent);
            } else if (target == PrebootScreen::Options) {
                g_menu.nav.focus_target(ACT_SETTINGS_TAB, g_menu.settings_tab, acv::kNavZoneTopTabs);
            } else if (target == PrebootScreen::SaveManager) {
                g_menu.nav.focus_target(ACT_SELECT_PROFILE, std::max(0, g_menu.selected_profile_row),
                                        acv::kNavZoneContent);
            } else if (target == PrebootScreen::Friends) {
                g_menu.nav.focus_target(ACT_SOCIAL_SUBTAB, g_menu.social_subtab, acv::kNavZoneContent);
            } else {
                g_menu.nav.focus_target(ACT_PREBOOT_SCREEN, static_cast<int>(g_menu.preboot_prev_screen),
                                        acv::kNavZoneTopBar);
            }
        }
        break;
    }
    case ACT_PLAY_OVERED: {
        if (!overed::title_descriptor(g_menu.selected_title).world_enabled) {
            set_status_locked("World Mode is currently unavailable for this title; use Free Battle or Independent.", true);
            break;
        }
        const bool is_vd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != is_vd) {
            acv::config_set_save_title(g_menu.cfg, is_vd);
        }
        const auto wprobe = acv::world_pilot_probe_snapshot();
        const std::string exp_host = overed::title_descriptor(g_menu.selected_title).default_server_host;
        const bool pm = wprobe_matches_account(wprobe, g_menu.cfg.rpcn_username, exp_host);
        const auto plan = acv::resolve_launch_plan(
            acv::LaunchIntent::WorldMode, g_menu.cfg, g_menu.indep_net_choice,
            g_menu.cfg.active_profile, pm && wprobe.checked, pm && wprobe.ok, pm && wprobe.found);
        if (plan.needs_auth) {
            open_rpcn_auth_modal_locked(0);
            g_menu.rpcn_auth_keep_local_save = true;
            set_status_locked(plan.block_reason, true);
            break;
        }
        g_menu.cfg.world_mode = true;
        apply_play_mode_locked(acv::NetMode::Overed);
        execute_action_locked(ACT_LAUNCH, 0, osk_finish_req, osk_finish_gen, resume_req);
        break;
    }
    case ACT_PLAY_FREE_BATTLE: {
        const bool is_vd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != is_vd) {
            acv::config_set_save_title(g_menu.cfg, is_vd);
        }
        const auto plan = acv::resolve_launch_plan(
            acv::LaunchIntent::FreeBattleOvered, g_menu.cfg, g_menu.indep_net_choice,
            g_menu.cfg.active_profile, false, false, false);
        if (plan.needs_auth) {
            open_rpcn_auth_modal_locked(0);
            g_menu.rpcn_auth_keep_local_save = true;
            set_status_locked(plan.block_reason, true);
            break;
        }
        if (plan.will_create_slot && plan.profile_id != "default") {
            std::string perr;
            (void)acv::profile_create(g_menu.cfg, plan.profile_id, &perr);
        }
        g_menu.cfg.active_profile = plan.profile_id;
        if (is_vd) g_menu.cfg.acvd_active_profile = plan.profile_id;
        else g_menu.cfg.acv_active_profile = plan.profile_id;
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        g_menu.cfg.world_mode = false;
        apply_play_mode_locked(acv::NetMode::Overed);
        execute_action_locked(ACT_LAUNCH, 0, osk_finish_req, osk_finish_gen, resume_req);
        break;
    }
    case ACT_PLAY_INDEP_SAVE: {
        const bool is_vd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != is_vd) {
            acv::config_set_save_title(g_menu.cfg, is_vd);
        }
        /* If launched from SaveManager on a [WORLD] profile, route to World/Verdict War!
         * Non-world cloned local saves (!world_synced) always launch locally as expected. */
        if (param >= 0 && param < static_cast<int>(g_menu.cfg.profiles.size()) &&
            g_menu.cfg.profiles[static_cast<size_t>(param)].world_synced) {
            execute_action_locked(ACT_PLAY_OVERED, 0, osk_finish_req, osk_finish_gen, resume_req);
            break;
        }
        std::string req_id = g_menu.cfg.active_profile;
        if (param >= 0 && param < static_cast<int>(g_menu.cfg.profiles.size())) {
            req_id = g_menu.cfg.profiles[static_cast<size_t>(param)].id;
        }
        const auto plan = acv::resolve_launch_plan(
            acv::LaunchIntent::Independent, g_menu.cfg, g_menu.indep_net_choice,
            req_id, false, false, false);
        if (plan.will_create_slot && plan.profile_id != "default") {
            std::string perr;
            (void)acv::profile_create(g_menu.cfg, plan.profile_id, &perr);
        }
        g_menu.cfg.active_profile = plan.profile_id;
        if (is_vd) g_menu.cfg.acvd_active_profile = plan.profile_id;
        else g_menu.cfg.acv_active_profile = plan.profile_id;
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        g_menu.cfg.world_mode = false;
        apply_play_mode_locked(plan.net_mode);
        execute_action_locked(ACT_LAUNCH, 0, osk_finish_req, osk_finish_gen, resume_req);
        break;
    }
    case ACT_PLAY_ACVD_SINGLEPLAYER: {
        g_menu.selected_title = overed::TitleId::Acvd;
        if (!g_menu.cfg.save_title_is_acvd) acv::config_set_save_title(g_menu.cfg, true);
        execute_action_locked(ACT_LAUNCH, 0, osk_finish_req, osk_finish_gen, resume_req);
        break;
    }
    case ACT_OPEN_BACKUPS_MODAL: {
        g_menu.restore_backups = acv::enumerate_restore_backups(g_menu.cfg);
        g_menu.restore_backups_scroll = 0;
        capture_modal_return_locked();
        g_menu.modal = ModalKind::BackupsRestore;
        g_menu.modal_anim_t = 0.0f;
        g_menu.modal_err.clear();
        g_menu.hits.clear();
        g_menu.focus_items.clear();
        g_menu.nav.reset(g_menu.nav.pad_focus_active());
        g_menu.nav.focus_target(ACT_MODAL_CANCEL, 0);
        break;
    }
    case ACT_BACKUPS_SCROLL: {
        const int max_s = std::max(0, static_cast<int>(g_menu.restore_backups.size()) - 5);
        g_menu.restore_backups_scroll = std::clamp(g_menu.restore_backups_scroll + param, 0, max_s);
        break;
    }
    case ACT_RESTORE_BACKUP_ITEM: {
        if (param < 0 || param >= static_cast<int>(g_menu.restore_backups.size())) break;
        const auto ent = g_menu.restore_backups[static_cast<size_t>(param)];
        std::string created_id, err;
        bool ok = false;
        if (ent.kind == acv::RestoreBackupKind::ZipArchive) {
            acv::BackupManifest man;
            const auto zp = acv::setup::u8_path(ent.path);
            if (acv::inspect_save_backup_zip(zp, &man, &err)) {
                const std::string base = man.profile_name.empty() ? "Backup" : man.profile_name;
                const std::string dst_name = acv::make_unique_profile_name(g_menu.cfg, base, "_restored");
                std::error_code ec;
                std::filesystem::create_directories(g_menu.cfg.profiles_root, ec);
                std::filesystem::path out_dir;
                if (acv::import_save_backup_zip(zp, g_menu.cfg.profiles_root, dst_name, false, &out_dir, &man, &err)) {
                    acv::profiles_refresh(g_menu.cfg);
                    g_menu.cfg.active_profile = dst_name;
                    created_id = dst_name;
                    ok = true;
                }
            }
        } else {
            ok = acv::restore_backup_as_new_profile(g_menu.cfg, ent, &created_id, &err);
        }
        if (ok) {
            if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = g_menu.cfg.active_profile;
            else g_menu.cfg.acv_active_profile = g_menu.cfg.active_profile;
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            g_menu.workshop_world_selected = false;
            g_menu.workshop_selection_init = true;
            save_config_locked();
            g_menu.modal = ModalKind::None;
            restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
            set_status_locked("Restored backup -> new profile '" + created_id + "'");
        } else {
            g_menu.modal_err = err.empty() ? "Restore failed" : err;
        }
        break;
    }
    case ACT_TOGGLE_PAD_SWAP_UNLOCK:
        g_menu.pad_swap_unlocked = !g_menu.pad_swap_unlocked;
        set_status_locked(g_menu.pad_swap_unlocked
            ? "Hardware Pad Swap unlocked (for normal controls, use ACV in-game Options -> Key Assign)"
            : "Hardware Pad Swap locked");
        break;
    case ACT_SETUP_BROWSE_DISC:
    case ACT_SETUP_BROWSE_ISO:
    case ACT_SETUP_BROWSE_UPDATE:
    case ACT_SETUP_BROWSE_RPCS3:
    case ACT_SETUP_BROWSE_FW:
    case ACT_SETUP_CHANGE_DATA_DIR:
    case ACT_MAINT_MOVE_DATA_DIR:
    case ACT_MAINT_IMPORT_SETTINGS:
        start_setup_browse_locked(action, param);
        break;
    case ACT_SETUP_CYCLE_RPCS3_USER: {
        refresh_setup_rpcs3_saves_locked();
        if (!g_menu.setup_rpcs3_saves.empty()) {
            const int n = static_cast<int>(g_menu.setup_rpcs3_saves.size());
            g_menu.setup_rpcs3_save_idx = (g_menu.setup_rpcs3_save_idx + n + (param < 0 ? -1 : 1)) % n;
            const auto& cand = g_menu.setup_rpcs3_saves[static_cast<size_t>(g_menu.setup_rpcs3_save_idx)];
            if (g_menu.setup_app) {
                std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
                g_menu.setup_app->override_rpcs3_save = cand.savedata_root;
            }
            set_status_locked("RPCS3 User " + cand.user_id +
                              (cand.pilot_name.empty() ? "" : (" (" + cand.pilot_name + ")")) + " selected");
        }
        break;
    }
    case ACT_SETUP_IMPORT_RPCS3_NOW: {
        refresh_setup_rpcs3_saves_locked();
        if (g_menu.setup_rpcs3_saves.empty()) {
            set_status_locked("No RPCS3 BLUS30516 save found yet - browse your RPCS3 folder first.", true);
            break;
        }
        const int idx = std::clamp(g_menu.setup_rpcs3_save_idx, 0,
                                   static_cast<int>(g_menu.setup_rpcs3_saves.size()) - 1);
        const auto& src = g_menu.setup_rpcs3_saves[static_cast<size_t>(idx)];
        const std::string base = !src.pilot_name.empty() ? src.pilot_name : ("rpcs3_" + src.user_id);
        const std::string dst_name = acv::make_unique_profile_name(g_menu.cfg, base, "_rpcs3");
        std::string created_id, err;
        if (acv::import_rpcs3_save_profile(g_menu.cfg, src.savedata_root, dst_name, &created_id, &err)) {
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            set_status_locked("Imported RPCS3 [" + src.user_id + "] save -> profile '" + created_id + "'");
        } else {
            set_status_locked(err.empty() ? "RPCS3 save import failed" : err, true);
        }
        break;
    }
    case ACT_SETUP_RESCAN:
        ensure_setup_app_initialized_locked();
        if (g_menu.setup_app && !g_menu.setup_app->worker_running.load()) {
            {
                std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
                g_menu.setup_app->mode = acv::setup::ViewMode::Configure;
                if (g_menu.setup_app->scan.loaded) {
                    if (!g_menu.setup_app->scan.disc_ok)  g_menu.setup_app->override_disc.clear();
                    if (!g_menu.setup_app->scan.eboot_ok) g_menu.setup_app->override_eboot.clear();
                    if (!g_menu.setup_app->scan.rpcs3_ok) g_menu.setup_app->override_rpcs3.clear();
                    if (!g_menu.setup_app->scan.fw_ok)    g_menu.setup_app->override_fw.clear();
                }
            }
            refresh_setup_rpcs3_saves_locked();
            g_menu.setup_app->start_scan();
            const auto& td = overed::title_descriptor(g_menu.selected_title);
            set_status_locked(std::string("Re-scanning ") + td.title_id + " disc, Update " +
                              td.update_version + ", RPCS3 & PS3 firmware...");
        }
        break;
    case ACT_SETUP_START_BUILD:
        ensure_setup_app_initialized_locked();
        if (g_menu.setup_app && !g_menu.setup_app->worker_running.load()) {
            bool can_b = false;
            {
                std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
                can_b = g_menu.setup_app->scan.loaded && g_menu.setup_app->scan.can_build;
            }
            if (!can_b) {
                set_status_locked("Complete the missing setup boxes above before building.", true);
                break;
            }
            g_menu.setup_log_scroll = 0;
            g_menu.setup_cancel_until_ms = 0;
            g_menu.setup_build_started_in_session = true;
            g_menu.setup_app->start_build();
            const auto& td = overed::title_descriptor(g_menu.selected_title);
            set_status_locked(std::string("Building local ") + td.display_name + " game files...");
        }
        break;
    case ACT_SETUP_CANCEL_BUILD:
        if (g_menu.setup_app && g_menu.setup_app->worker_running.load()) {
            const uint64_t now = now_steady_ms();
            if (now > g_menu.setup_cancel_until_ms) {
                g_menu.setup_cancel_until_ms = now + 4000ull;
                set_status_locked("Click CANCEL BUILD again within 4s to abort and clean temporary files.", true);
                break;
            }
            g_menu.setup_cancel_until_ms = 0;
            g_menu.setup_app->kill_child();
            set_status_locked("Cancelling build and cleaning temporary extraction folders...");
        }
        break;
    case ACT_SETUP_LOG_SCROLL:
        g_menu.setup_log_scroll = std::max(0, g_menu.setup_log_scroll + param);
        break;
    case ACT_SETUP_COPY_LOG:
        if (g_menu.setup_app) {
            const std::string txt = g_menu.setup_app->build_clipboard_error_text();
            ScopedMutexUnlock unlock(g_menu.mtx);
            acv::input_set_clipboard_text(txt.c_str());
            set_status_locked("Copied setup build log to clipboard");
        }
        break;
    case ACT_SETUP_OPEN_LOG:
        if (g_menu.setup_app) {
            std::string lp;
            {
                std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
                lp = g_menu.setup_app->error_log_path;
            }
            if (lp.empty()) {
                const auto tr = overed::title_root_dir(
                    acv::setup::u8_path(g_menu.setup_app->data_dir), g_menu.selected_title);
                lp = acv::setup::path_u8(tr / "setup" / "build.log");
            }
            acv::setup::open_file_in_os(lp);
        }
        break;
    case ACT_SETUP_GOTO_OVERED: {
        const auto gf = probe_game_files_locked(g_menu.selected_title);
        if (!gf.ready) {
            set_status_locked("Click BUILD GAME first to prepare local game files.", true);
            break;
        }
        execute_action_locked(ACT_PREBOOT_SCREEN, static_cast<int>(PrebootScreen::PlaySelect));
        if (overed::title_descriptor(g_menu.selected_title).online_enabled && !g_menu.cfg.rpcn_verified) {
            open_rpcn_auth_modal_locked(0);
        }
        break;
    }
    case ACT_SETUP_GOTO_INDEP: {
        const auto gf = probe_game_files_locked(g_menu.selected_title);
        if (!gf.ready) {
            set_status_locked("Click BUILD GAME first to prepare local game files.", true);
            break;
        }
        execute_action_locked(ACT_PREBOOT_SCREEN, static_cast<int>(PrebootScreen::PlaySelect));
        const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
        if (!indep_idxs.empty()) {
            g_menu.nav.focus_target(ACT_PLAY_INDEP_SAVE, indep_idxs.front(), acv::kNavZoneContent);
        } else if (g_menu.selected_title == overed::TitleId::Acvd) {
            g_menu.nav.focus_target(ACT_PLAY_INDEP_SAVE, 0, acv::kNavZoneContent);
        }
        break;
    }
    case ACT_OPEN_MAINTENANCE_MODAL: {
        capture_modal_return_locked();
        g_menu.modal = ModalKind::Maintenance;
        g_menu.modal_err.clear();
        g_menu.maint_status.clear();
        g_menu.maint_status_err = false;
        g_menu.maint_verify_ran = true;
        g_menu.maint_health_valid = false;
        g_menu.confirm_clean_rebuild_until_ms = 0;
        g_menu.confirm_uninstall_until_ms = 0;
        g_menu.confirm_reset_all_until_ms = 0;
        g_menu.confirm_rollback_until_ms = 0;
        g_menu.cached_paths_valid = false;
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        acv::maint::HubHealthReport hrep;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            hrep = acv::maint::inspect_hub_health(paths.data_dir);
        }
        g_menu.maint_health = std::move(hrep);
        g_menu.maint_health_valid = true;
        g_menu.nav.focus_target(ACT_MAINT_VERIFY_REPAIR, 0, acv::kNavZoneContent);
        break;
    }
    case ACT_MAINT_VERIFY_INSTALL: {
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        acv::maint::VerifyInstallResult vres;
        acv::maint::HubHealthReport hrep;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            vres = acv::maint::verify_installation(paths.data_dir, 4, 6, g_menu.selected_title);
            hrep = acv::maint::inspect_hub_health(paths.data_dir);
        }
        g_menu.maint_verify_ran = true;
        g_menu.maint_verify_res = vres;
        g_menu.maint_health = hrep;
        g_menu.maint_health_valid = true;
        const bool bad = hrep.issues_count > 0;
        g_menu.maint_status = hrep.summary;
        g_menu.maint_status_err = bad;
        set_status_locked(hrep.summary, bad);
        break;
    }
    case ACT_MAINT_VERIFY_REPAIR: {
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        acv::maint::HubRepairResult rres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            rres = acv::maint::verify_and_repair_hub(paths.data_dir);
        }
        g_menu.maint_verify_ran = true;
        g_menu.maint_health = rres.after;
        g_menu.maint_health_valid = true;
        g_menu.game_files_ready = probe_game_files_locked(g_menu.selected_title).ready;
        const bool bad = !rres.ok || (rres.actions_taken == 0 && rres.after.issues_count > 0);
        g_menu.maint_status = rres.message;
        g_menu.maint_status_err = bad;
        set_status_locked(rres.message, bad);
        break;
    }
    case ACT_MAINT_INSTALL_SHORTCUTS: {
        const std::string app_p = current_app_binary_path_u8();
        acv::maint::MaintenanceResult mres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            mres = acv::maint::install_desktop_shortcuts(app_p, false);
        }
        g_menu.maint_status = mres.message;
        g_menu.maint_status_err = !mres.ok;
        set_status_locked(mres.message, !mres.ok);
        break;
    }
    case ACT_MAINT_REMOVE_SHORTCUTS: {
        acv::maint::MaintenanceResult mres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            mres = acv::maint::remove_desktop_shortcuts();
        }
        g_menu.maint_status = mres.message;
        g_menu.maint_status_err = !mres.ok;
        set_status_locked(mres.message, !mres.ok);
        break;
    }
    case ACT_MAINT_EXPORT_SETTINGS: {
        save_config_locked();
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const std::string ini_p = g_menu.cfg.ini_path;
        acv::maint::MaintenanceResult mres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            mres = acv::maint::export_settings_ini(ini_p, paths.data_dir);
            if (mres.ok && !mres.output_path.empty()) {
                acv::input_set_clipboard_text(mres.output_path.c_str());
                const auto exp_dir = acv::maint::detail::path_to_u8(
                    acv::maint::detail::u8_to_path(mres.output_path).parent_path());
                (void)acv::open_folder_external(exp_dir, false);
            }
        }
        g_menu.maint_status = mres.ok ? (mres.message + " (path copied)") : mres.message;
        g_menu.maint_status_err = !mres.ok;
        set_status_locked(g_menu.maint_status, !mres.ok);
        break;
    }
    case ACT_MAINT_RESET_ALL_SETTINGS: {
        const uint64_t now = now_steady_ms();
        if (now > g_menu.confirm_reset_all_until_ms) {
            g_menu.confirm_reset_all_until_ms = now + 4500ull;
            g_menu.maint_status = "Click RESET ALL SETTINGS again within 4s to restore defaults (saves & logins kept).";
            g_menu.maint_status_err = true;
            set_status_locked(g_menu.maint_status, true);
            break;
        }
        g_menu.confirm_reset_all_until_ms = 0;
        acv::config_reset_all_settings(g_menu.cfg);
        rsx_d3d12_set_display(g_menu.cfg.display_index);
        apply_live_settings_locked();
        save_config_locked();
        g_menu.maint_status = "All settings reset to defaults (save profiles, World bindings & logins preserved).";
        g_menu.maint_status_err = false;
        set_status_locked(g_menu.maint_status);
        break;
    }
    case ACT_MAINT_ROLLBACK_UPDATE: {
        const uint64_t now = now_steady_ms();
        if (now > g_menu.confirm_rollback_until_ms) {
            g_menu.confirm_rollback_until_ms = now + 4500ull;
            g_menu.maint_status = "Click ROLLBACK PREVIOUS UPDATE again within 4s to restore the prior OveredV build.";
            g_menu.maint_status_err = true;
            set_status_locked(g_menu.maint_status, true);
            break;
        }
        g_menu.confirm_rollback_until_ms = 0;
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const std::string app_p = current_app_binary_path_u8();
        acv::maint::MaintenanceResult mres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            mres = acv::maint::apply_rollback(paths.data_dir, app_p);
        }
        g_menu.maint_status = mres.message;
        g_menu.maint_status_err = !mres.ok;
        set_status_locked(mres.message, !mres.ok);
        break;
    }
    case ACT_NET_SELF_TEST:
        start_net_self_test_locked();
        break;
    case ACT_OPEN_SERVER_BOOKMARKS:
        capture_modal_return_locked();
        g_menu.modal = ModalKind::ServerBookmarks;
        g_menu.modal_anim_t = 0.0f;
        g_menu.modal_err.clear();
        g_menu.hits.clear();
        g_menu.focus_items.clear();
        g_menu.nav.reset(g_menu.nav.pad_focus_active());
        g_menu.nav.focus_target(ACT_REFRESH_SERVER_BOOKMARKS, 0);
        start_server_bookmarks_probe_locked();
        break;
    case ACT_REFRESH_SERVER_BOOKMARKS:
        start_server_bookmarks_probe_locked();
        set_status_locked("Probing saved community servers (ping, online pilots & World Mode)...");
        break;
    case ACT_SERVER_BOOKMARKS_SCROLL: {
        const int max_s = std::max(0, static_cast<int>(g_menu.cfg.custom_server_bookmarks.size()) - 4);
        g_menu.server_bookmarks_scroll = std::clamp(g_menu.server_bookmarks_scroll + param, 0, max_s);
        break;
    }
    case ACT_OPEN_VFS_MODS_MODAL: {
        const bool want_vd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != want_vd) {
            acv::config_set_save_title(g_menu.cfg, want_vd);
        }
        capture_modal_return_locked();
        g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
        g_menu.vfs_mods_cache_valid = true;
        g_menu.vfs_mods_scroll = 0;
        g_menu.modal = ModalKind::VfsMods;
        g_menu.modal_anim_t = 0.0f;
        g_menu.modal_err.clear();
        g_menu.hits.clear();
        g_menu.focus_items.clear();
        g_menu.nav.reset(g_menu.nav.pad_focus_active());
        g_menu.nav.focus_target(ACT_TOGGLE_VFS_MODS, 0);
        break;
    }
    case ACT_RESCAN_VFS_MODS:
        g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
        g_menu.vfs_mods_cache_valid = true;
        set_status_locked("Rescanned mods folder (" + std::to_string(g_menu.vfs_mods_cache.size()) + " pack(s) found)");
        break;
    case ACT_TOGGLE_VFS_MODS:
        g_menu.cfg.vfs_mods_enabled = !g_menu.cfg.vfs_mods_enabled;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.vfs_mods_enabled
            ? "Sandboxed VFS Mod Loader enabled for Offline & Custom/LAN (automatically locked out on OVERED)"
            : "Sandboxed VFS Mod Loader disabled");
        break;
    case ACT_TOGGLE_VFS_MOD_PACK: {
        if (!g_menu.vfs_mods_cache_valid) {
            g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
            g_menu.vfs_mods_cache_valid = true;
        }
        if (param < 0 || param >= static_cast<int>(g_menu.vfs_mods_cache.size())) break;
        const auto target_pack = g_menu.vfs_mods_cache[static_cast<size_t>(param)];
        if (acv::set_mod_pack_enabled(g_menu.cfg, target_pack.id, !target_pack.enabled)) {
            if (!target_pack.enabled && !g_menu.cfg.vfs_mods_enabled) {
                g_menu.cfg.vfs_mods_enabled = true;
            }
            g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked((!target_pack.enabled ? "Enabled mod pack '" : "Disabled mod pack '") +
                              target_pack.display_name + "'");
        }
        break;
    }
    case ACT_MOVE_VFS_MOD_PACK_UP:
    case ACT_MOVE_VFS_MOD_PACK_DOWN: {
        if (!g_menu.vfs_mods_cache_valid) {
            g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
            g_menu.vfs_mods_cache_valid = true;
        }
        if (param < 0 || param >= static_cast<int>(g_menu.vfs_mods_cache.size())) break;
        const auto target_pack = g_menu.vfs_mods_cache[static_cast<size_t>(param)];
        const int delta = (action == ACT_MOVE_VFS_MOD_PACK_UP) ? -1 : +1;
        if (acv::move_mod_pack_priority(g_menu.cfg, target_pack.id, delta)) {
            g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked("Updated load priority for '" + target_pack.display_name + "'");
        }
        break;
    }
    case ACT_VFS_MODS_SCROLL: {
        if (!g_menu.vfs_mods_cache_valid) {
            g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
            g_menu.vfs_mods_cache_valid = true;
        }
        const int max_s = std::max(0, static_cast<int>(g_menu.vfs_mods_cache.size()) - 4);
        g_menu.vfs_mods_scroll = std::clamp(g_menu.vfs_mods_scroll + param, 0, max_s);
        break;
    }
    case ACT_OPEN_DUAL_AUDIO_MODAL: {
        const bool want_vd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != want_vd) {
            acv::config_set_save_title(g_menu.cfg, want_vd);
        }
        capture_modal_return_locked();
        g_menu.dual_audio_plan_cache = acv::resolve_dual_audio_mount_plan(g_menu.cfg);
        g_menu.dual_audio_cache_valid = true;
        g_menu.modal = ModalKind::DualAudioLang;
        g_menu.modal_anim_t = 0.0f;
        g_menu.modal_err.clear();
        g_menu.hits.clear();
        g_menu.focus_items.clear();
        g_menu.nav.reset(g_menu.nav.pad_focus_active());
        g_menu.nav.focus_target(ACT_CYCLE_VOICE_LANG, 0);
        break;
    }
    case ACT_CYCLE_VOICE_LANG: {
        const int dir = (param < 0) ? -1 : 1;
        std::string& vslot = g_menu.cfg.save_title_is_acvd
            ? g_menu.cfg.acvd_voice_language
            : g_menu.cfg.acv_voice_language;
        vslot = acv::cycle_voice_language_code(vslot, dir);
        g_menu.dual_audio_plan_cache = acv::resolve_dual_audio_mount_plan(g_menu.cfg);
        g_menu.dual_audio_cache_valid = true;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Voice Dubbing -> ") + acv::voice_language_label(vslot) + " (next launch)");
        break;
    }
    case ACT_CYCLE_TEXT_LANG: {
        const int dir = (param < 0) ? -1 : 1;
        std::string& tslot = g_menu.cfg.save_title_is_acvd
            ? g_menu.cfg.acvd_text_language
            : g_menu.cfg.acv_text_language;
        tslot = acv::cycle_text_language_code(tslot, dir);
        g_menu.dual_audio_plan_cache = acv::resolve_dual_audio_mount_plan(g_menu.cfg);
        g_menu.dual_audio_cache_valid = true;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("In-Game Subtitles -> ") + acv::text_language_label(tslot) + " (next launch)");
        break;
    }
    case ACT_EDIT_SECONDARY_DISC: {
        const bool from_dual = (g_menu.modal == ModalKind::DualAudioLang);
        const std::string& cur_p = g_menu.cfg.save_title_is_acvd
            ? g_menu.cfg.acvd_secondary_disc_path
            : g_menu.cfg.acv_secondary_disc_path;
        open_text_modal_locked(ModalKind::EditSecondaryDisc, cur_p);
        g_menu.dual_audio_return_after_edit = from_dual;
        break;
    }
    case ACT_CLEAR_SECONDARY_DISC: {
        std::string& dst = g_menu.cfg.save_title_is_acvd
            ? g_menu.cfg.acvd_secondary_disc_path
            : g_menu.cfg.acv_secondary_disc_path;
        dst.clear();
        g_menu.dual_audio_plan_cache = acv::resolve_dual_audio_mount_plan(g_menu.cfg);
        g_menu.dual_audio_cache_valid = true;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Secondary regional disc path cleared");
        break;
    }
    case ACT_SAVE_SERVER_BOOKMARK: {
        const bool from_browser = (g_menu.modal == ModalKind::ServerBookmarks);
        const int abm = acv::active_server_bookmark_index(g_menu.cfg);
        const std::string def_name = (abm >= 0 && abm < static_cast<int>(g_menu.cfg.custom_server_bookmarks.size()))
            ? g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(abm)].name
            : g_menu.cfg.custom_server_host;
        open_text_modal_locked(ModalKind::NewServerBookmark, acv::utf8_truncate_bytes(def_name, 28));
        g_menu.server_bookmarks_return_after_save = from_browser;
        break;
    }
    case ACT_SELECT_SERVER_BOOKMARK: {
        if (param < 0 || param >= static_cast<int>(g_menu.cfg.custom_server_bookmarks.size())) break;
        const std::string bid = g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(param)].id;
        const std::string bname = g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(param)].name;
        std::string err;
        if (acv::server_bookmark_select(g_menu.cfg, bid, &err)) {
            g_menu.indep_net_choice = 2; /* NET: CUSTOM / LAN */
            if (!g_menu.rpcn_auth_busy && !g_menu.cfg.rpcn_verified) {
                g_menu.rpcn_auth_ok = false;
                g_menu.rpcn_auth_err = false;
                g_menu.rpcn_auth_msg.clear();
            }
            apply_live_settings_locked();
            save_config_locked();
            const auto it = g_menu.server_live_cache.find(bid);
            if (it != g_menu.server_live_cache.end()) {
                g_menu.server_live_cache["__current__"] = it->second;
            } else {
                start_server_bookmarks_probe_locked();
            }
            set_status_locked("Switched to server '" + bname + "' (" +
                              g_menu.cfg.custom_server_host + ":" + std::to_string(g_menu.cfg.custom_server_port) + ")");
        } else {
            g_menu.modal_err = err;
            set_status_locked(err.empty() ? "Could not switch server bookmark" : err, true);
        }
        break;
    }
    case ACT_DELETE_SERVER_BOOKMARK: {
        if (param < 0 || param >= static_cast<int>(g_menu.cfg.custom_server_bookmarks.size())) break;
        const std::string bid = g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(param)].id;
        const std::string bname = g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(param)].name;
        std::string err;
        if (acv::server_bookmark_delete(g_menu.cfg, bid, &err)) {
            g_menu.server_live_cache.erase(bid);
            const int max_s = std::max(0, static_cast<int>(g_menu.cfg.custom_server_bookmarks.size()) - 4);
            g_menu.server_bookmarks_scroll = std::clamp(g_menu.server_bookmarks_scroll, 0, max_s);
            save_config_locked();
            set_status_locked("Deleted server bookmark '" + bname + "'");
        } else {
            g_menu.modal_err = err;
        }
        break;
    }
    case ACT_DISPLAY_REVERT_KEEP:
        g_menu.disp_revert_active = false;
        g_menu.disp_revert_deadline_ms = 0;
        save_config_locked();
        close_modal_locked();
        restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
        set_status_locked("Display changes kept.");
        break;
    case ACT_DISPLAY_REVERT_NOW:
        close_modal_locked();
        restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
        break;
    case ACT_MAINT_CLEAR_SHADER_CACHE: {
        if (g_menu.mode == Mode::InGameOverlay) {
            const auto paths = acv::resolve_active_paths(g_menu.cfg);
            std::error_code ec;
            if (const char* sc = rsx_d3d12_shader_cache_path(); sc && sc[0]) {
                const auto sc_dir = acv::setup::u8_path(sc);
                std::filesystem::remove(sc_dir / "precompile.stamp", ec);
                std::filesystem::remove(sc_dir / "pso_index.built", ec);
            }
            if (!paths.shader_cache_dir.empty()) {
                const auto sc_dir = acv::setup::u8_path(paths.shader_cache_dir);
                std::filesystem::remove(sc_dir / "precompile.stamp", ec);
                std::filesystem::remove(sc_dir / "pso_index.built", ec);
            }
            set_status_locked("Shader cache scheduled for full precompile on next launch (active session pipelines kept live).");
            break;
        }
        if (g_menu.shader_rebuild_busy || acv::shader_prework_status(nullptr, nullptr, 0)) {
            set_status_locked("Shader rebuild is already running.");
            break;
        }
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const bool rb_acvd = (g_menu.selected_title == overed::TitleId::Acvd);
        const ResolvedGameFiles rb_gf = probe_game_files_locked(g_menu.selected_title);
        if (rb_gf.ready) {
            apply_resolved_game_env(rb_gf, rb_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv);
        }
        const std::string rb_vfs  = rb_gf.ready && std::getenv("PS3_VFS_ROOT") ? std::getenv("PS3_VFS_ROOT") : "";
        const std::string rb_hdd0 = rb_gf.ready && std::getenv("PS3_HDD0_ROOT") ? std::getenv("PS3_HDD0_ROOT") : "";
        const std::string rb_sc   = std::getenv("PS3_SHADER_CACHE") ? std::getenv("PS3_SHADER_CACHE") : "";
        if (g_menu.shader_rebuild_thread.joinable()) {
            ScopedMutexUnlock unlock(g_menu.mtx);
            g_menu.shader_rebuild_thread.join();
        }
        g_menu.shader_rebuild_busy = true;
        set_status_locked("Rebuilding shader & pipeline cache...");
        g_menu.shader_rebuild_thread = std::thread([paths, rb_acvd, rb_gf, rb_vfs, rb_hdd0, rb_sc]() {
            acv::maint::MaintenanceResult mres{};
            try {
                rsx_d3d12_clear_pipeline_cache();
                const std::string active_sc =
                    !rb_sc.empty() ? rb_sc
                    : (rsx_d3d12_shader_cache_path() ? rsx_d3d12_shader_cache_path() : "");
                mres = acv::maint::clear_shader_cache(paths.data_dir,
                           !active_sc.empty() ? active_sc : paths.shader_cache_dir);
                rsx_d3d12_reload_pipeline_cache();
                if (rb_gf.ready && !rb_vfs.empty()) {
                    acv::ShaderPreworkParams sp;
                    sp.is_acvd    = rb_acvd;
                    sp.vfs_root   = rb_vfs;
                    sp.hdd0_root  = rb_hdd0;
                    sp.eboot_path = rb_gf.eboot;
                    sp.force      = true;
                    const auto sum = acv::shader_prework_run(sp, []() { rsx_d3d12_overlay_wake(); });
                    if (sum.result == acv::ShaderPreworkResult::Done ||
                        sum.result == acv::ShaderPreworkResult::UpToDate) {
                        char msg[192];
                        std::snprintf(msg, sizeof(msg),
                                      "Shader cache rebuilt: %u shaders (%u pipelines indexed) in %.1fs.",
                                      sum.built + sum.cached, sum.index_found, sum.seconds);
                        mres.ok = true;
                        mres.message = msg;
                    } else if (sum.result == acv::ShaderPreworkResult::Skipped) {
                        mres.ok = true;
                        mres.message = "Shader precompile skipped early (remaining shaders compile in play).";
                    }
                }
            } catch (const std::exception& e) {
                mres.ok = false;
                mres.message = std::string("Shader rebuild failed: ") + e.what();
            } catch (...) {
                mres.ok = false;
                mres.message = "Shader rebuild failed with an unexpected error.";
            }
            {
                std::lock_guard<std::mutex> lk(g_menu.mtx);
                g_menu.shader_rebuild_busy = false;
                g_menu.maint_health_valid = false;
                g_menu.maint_status = mres.message;
                g_menu.maint_status_err = !mres.ok;
                set_status_locked(mres.message, !mres.ok);
            }
            rsx_d3d12_overlay_wake();
        });
        break;
    }
    case ACT_SKIP_SHADER_PREWORK:
        acv::shader_prework_skip();
        set_status_locked("Skipping startup shader precompile (remaining shaders compile on demand).");
        break;
    case ACT_MAINT_RECLAIM_SCRATCH: {
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        acv::maint::MaintenanceResult mres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            mres = acv::maint::reclaim_build_scratch(paths.data_dir);
        }
        g_menu.maint_health_valid = false;
        g_menu.maint_status = mres.message;
        g_menu.maint_status_err = !mres.ok;
        set_status_locked(mres.message, !mres.ok);
        break;
    }
    case ACT_MAINT_CLEAN_REBUILD: {
        const uint64_t now = now_steady_ms();
        if (now > g_menu.confirm_clean_rebuild_until_ms) {
            g_menu.confirm_clean_rebuild_until_ms = now + 4500ull;
            g_menu.maint_status = "Click FORCE CLEAN REBUILD again within 4s to wipe compiled module & re-open Setup.";
            g_menu.maint_status_err = true;
            set_status_locked(g_menu.maint_status, true);
            break;
        }
        g_menu.confirm_clean_rebuild_until_ms = 0;
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        acv::maint::MaintenanceResult mres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            mres = acv::maint::force_clean_rebuild(paths.data_dir);
        }
        g_menu.maint_health_valid = false;
        g_menu.maint_status = mres.message;
        g_menu.maint_status_err = !mres.ok;
        set_status_locked(mres.message, !mres.ok);
        if (mres.ok) {
            g_menu.game_files_ready = false;
            close_modal_locked();
            open_inline_setup_locked();
        }
        break;
    }
    case ACT_MAINT_RESET_DATA_DIR: {
        std::string err;
        const bool ok = acv::maint::clear_custom_data_dir_override(&err);
        g_menu.cached_paths_valid = false;
        g_menu.maint_status = ok ? "Reset install folder override to default OS location. Restart OveredV to apply."
                                 : ("Could not clear custom folder pointer: " + err);
        g_menu.maint_status_err = !ok;
        set_status_locked(g_menu.maint_status, !ok);
        break;
    }
    case ACT_EXPORT_SUPPORT_ZIP: {
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const int idx = acv::active_profile_index(g_menu.cfg);
        const std::string pilot = idx >= 0 ? g_menu.cfg.profiles[static_cast<size_t>(idx)].pilot_name : "";
        std::vector<std::string> redact{
            g_menu.cfg.rpcn_username, g_menu.cfg.rpcn_email, g_menu.cfg.online_id,
            g_menu.cfg.custom_server_host, g_menu.cfg.world_server_host, pilot};
        for (const auto& bm : g_menu.cfg.custom_server_bookmarks) {
            if (!bm.host.empty()) redact.push_back(bm.host);
            if (!bm.world_host.empty()) redact.push_back(bm.world_host);
        }
        std::string summary = acv::build_bug_report_summary(g_menu.cfg, OVEREDV_VERSION_STR);
        const auto crash = acv::diagnostics_last_run_crash_info();
        if (crash.crashed) {
            summary += "\nLast run crash:\n" + acv::scrub_diagnostic_text(crash.scrubbed_summary, redact);
        }
        acv::maint::MaintenanceResult mres;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            mres = acv::maint::export_support_bundle_zip(paths.data_dir, summary, redact);
            if (mres.ok && !mres.output_path.empty()) {
                acv::input_set_clipboard_text(mres.output_path.c_str());
                const auto sup_dir = acv::maint::detail::path_to_u8(
                    acv::maint::detail::u8_to_path(mres.output_path).parent_path());
                (void)acv::open_folder_external(sup_dir, false);
            }
        }
        g_menu.maint_status = mres.ok ? (mres.message + " (path copied)") : mres.message;
        g_menu.maint_status_err = !mres.ok;
        set_status_locked(g_menu.maint_status, !mres.ok);
        break;
    }
    case ACT_MAINT_TOGGLE_UNINSTALL_SAVES:
        g_menu.maint_uninstall_keep_saves = !g_menu.maint_uninstall_keep_saves;
        g_menu.confirm_uninstall_until_ms = 0;
        break;
    case ACT_MAINT_TOGGLE_UNINSTALL_BACKUP:
        g_menu.maint_uninstall_export_zip = !g_menu.maint_uninstall_export_zip;
        g_menu.confirm_uninstall_until_ms = 0;
        break;
    case ACT_MAINT_UNINSTALL_RUN: {
        const uint64_t now = now_steady_ms();
        if (now > g_menu.confirm_uninstall_until_ms) {
            g_menu.confirm_uninstall_until_ms = now + 5000ull;
            g_menu.maint_status = g_menu.maint_uninstall_keep_saves
                ? "Click CONFIRM UNINSTALL within 5s to remove OveredV data (saves will be KEPT)."
                : "WARNING: Click CONFIRM UNINSTALL within 5s to remove OveredV data AND DELETE SAVES.";
            g_menu.maint_status_err = true;
            set_status_locked(g_menu.maint_status, true);
            break;
        }
        g_menu.confirm_uninstall_until_ms = 0;
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        acv::maint::UninstallOptions uopts;
        uopts.keep_saves = g_menu.maint_uninstall_keep_saves;
        uopts.clear_custom_pointer = true;
        uopts.portable_app_dir = paths.app_dir;
        uopts.remove_portable_txt = paths.portable_txt_present;
        if (g_menu.maint_uninstall_export_zip) {
            namespace fs = std::filesystem;
            const fs::path dd = acv::maint::detail::u8_to_path(paths.data_dir);
            const fs::path parent = dd.has_parent_path() ? dd.parent_path() : dd;
            const std::string zname = "OveredV_Uninstall_Saves_" + acv::maint::detail::timestamp_compact_utc() + ".zip";
            uopts.export_saves_zip_path = acv::maint::detail::path_to_u8(parent / zname);
        }
        acv::diagnostics_end_session_clean(paths.data_dir);
        g_instance_guard.release();
        acv::maint::MaintenanceResult ures;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            ures = acv::maint::uninstall_overedv_data(paths.data_dir, uopts);
        }
        g_menu.maint_status = ures.message;
        g_menu.maint_status_err = !ures.ok;
        g_menu.maint_uninstalled = ures.ok;
        if (ures.ok) {
            g_menu.game_files_ready = false;
            g_menu.cached_paths_valid = false;
            g_menu.cfg.rpcn_verified = false;
            g_menu.cfg.rpcn_username.clear();
            g_menu.cfg.rpcn_cred_host.clear();
            scrub_string(g_menu.cfg.rpcn_password);
            scrub_string(g_menu.cfg.rpcn_token);
            scrub_string(g_menu.rpcn_reset_new_pass);
            g_menu.rpcn_switch_account = false;
            g_menu.rpcn_need_code = false;
            g_menu.rpcn_panel = 0;
            g_menu.rpcn_auth_ok = false;
            g_menu.rpcn_auth_err = false;
            g_menu.rpcn_auth_msg.clear();
            np_rpcn_set_credentials("", "", "");
            acv::world_pilot_probe_clear();
        } else {
            (void)g_instance_guard.acquire(paths.data_dir);
        }
        set_status_locked(ures.message, !ures.ok);
        break;
    }
    case ACT_CYCLE_INDEP_NET: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.indep_net_choice = (g_menu.indep_net_choice + 3 + dir) % 3;
        const acv::NetMode m = (g_menu.indep_net_choice == 1) ? acv::NetMode::Offline
                             : (g_menu.indep_net_choice == 2) ? acv::NetMode::Custom
                                                              : acv::NetMode::Independent;
        apply_play_mode_locked(m);
        if (m == acv::NetMode::Custom) {
            start_server_bookmarks_probe_locked();
        }
        set_status_locked(g_menu.indep_net_choice == 0
                              ? "Independent Mode: Official Relay (IP-masked, no login)"
                          : g_menu.indep_net_choice == 1
                              ? "Independent Mode: Offline Solo (zero network traffic)"
                              : "Independent Mode: Custom / LAN Server (click SERVERS to browse or switch)");
        break;
    }
    case ACT_RPCN_LOGOUT: {
        g_menu.cfg.rpcn_verified = false;
        g_menu.workshop_world_selected = false;
        scrub_string(g_menu.cfg.rpcn_password);
        scrub_string(g_menu.cfg.rpcn_token);
        g_menu.rpcn_switch_account = false;
        g_menu.rpcn_need_code = false;
        g_menu.rpcn_panel = 0;
        g_menu.rpcn_auth_ok = false;
        g_menu.rpcn_auth_err = false;
        g_menu.rpcn_auth_msg.clear();
        np_rpcn_set_credentials("", "", "");
        acv::world_pilot_probe_clear();
        acv::social_set_self_online_id(g_menu.cfg.online_id);
        save_config_locked();
        set_status_locked("Signed out of OveredV (your local save files are untouched)");
        break;
    }
    case ACT_RUN_SETUP_WIZARD:
        trigger_setup_wizard_locked();
        break;
    case ACT_IMPORT_RPCS3_SAVE: {
        const auto cands = acv::discover_rpcs3_saves(g_menu.cfg);
        if (cands.empty()) {
            set_status_locked(g_menu.cfg.save_title_is_acvd
                ? "No RPCS3 Armored Core: Verdict Day (BLUS31194) save found automatically."
                : "No RPCS3 Armored Core V (BLUS30516) save found automatically.", true);
            break;
        }
        const auto& src = cands.front();
        const std::string base = !src.pilot_name.empty() ? src.pilot_name : std::string("rpcs3_save");
        const std::string dst_name = acv::make_unique_profile_name(g_menu.cfg, base, "_rpcs3");
        std::string created_id, err;
        if (acv::import_rpcs3_save_profile(g_menu.cfg, src.savedata_root, dst_name, &created_id, &err)) {
            if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = g_menu.cfg.active_profile;
            else g_menu.cfg.acv_active_profile = g_menu.cfg.active_profile;
            g_menu.workshop_world_selected = false;
            g_menu.workshop_selection_init = true;
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            set_status_locked("Imported RPCS3 save '" + base + "'" +
                              (src.has_paint ? " (with emblems!)" : "") + " -> profile '" + created_id + "'");
        } else {
            set_status_locked(err.empty() ? "Failed to import RPCS3 save" : err, true);
        }
        break;
    }
    case ACT_INDEP_SCROLL: {
        const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
        const float content_h = static_cast<float>(std::max<size_t>(1, indep_idxs.size())) * 62.0f + 6.0f;
        const float max_s = std::max(0.0f, content_h - 142.0f);
        g_menu.indep_save_scroll_target = std::clamp(g_menu.indep_save_scroll_target + static_cast<float>(param), 0.0f, max_s);
        break;
    }
    case ACT_OPEN_RPCN_AUTH:
        open_rpcn_auth_modal_locked(param);
        break;
    case ACT_INDEP_SUBMODE:
        g_menu.indep_submode = std::clamp(param, 0, 1);
        execute_action_locked(ACT_BLADE, 1);
        break;
    case ACT_TOGGLE_INDEP_MAP:
        g_menu.indep_map = !g_menu.indep_map;
        if (!g_menu.indep_map)
            acv::tactical_map_clear();
        break;
    case ACT_TAB:
        g_menu.tab = static_cast<Tab>(std::clamp(param, 0, 4));
        break;
    case ACT_OVERLAY_PAGE: {
        const int next_pg = std::clamp(param, 0, acv::kOverlayPageCount - 1);
        if (next_pg != g_menu.overlay_page) {
            g_menu.tab_anim_dir = (next_pg > g_menu.overlay_page) ? 1 : -1;
            g_menu.tab_anim_t = 0.0f;
        }
        g_menu.overlay_page = next_pg;
        if (g_menu.overlay_page == acv::kOverlayPageOnline) {
            acv::social_request_presence_now();
            start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
        }
        break;
    }
    case ACT_LAUNCH: {
        const bool want_vd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != want_vd) {
            acv::config_set_save_title(g_menu.cfg, want_vd);
        }
        if (!overed::title_descriptor(g_menu.selected_title).world_enabled) {
            g_menu.cfg.world_mode = false;
        }
        const auto gf_launch = probe_game_files_locked(g_menu.selected_title);
        if (!gf_launch.ready || gf_launch.eboot.empty()) {
            open_inline_setup_locked();
            break;
        }
        const auto ep_launch = acv::active_server_endpoint(g_menu.cfg);
        const bool world_armed = g_menu.cfg.world_mode &&
            (ep_launch.mode == acv::NetMode::Overed || ep_launch.mode == acv::NetMode::Custom);
        if (world_armed) {
            auto_select_world_locked();
            start_world_pilot_probe_locked(false);
        }
        const auto wprobe = acv::world_pilot_probe_snapshot();
        const bool probe_ok = wprobe.checked && wprobe.ok &&
                              wprobe_matches_account(wprobe, acv::active_world_account(g_menu.cfg),
                                                     world_target_host_for_cfg(g_menu.cfg));
        const bool server_found = (probe_ok && wprobe.found);
        g_menu.world_guard = acv::evaluate_world_save_launch_guard(g_menu.cfg, server_found);
        if (g_menu.world_guard.kind != acv::WorldSaveGuardKind::Allow)
        {
            capture_modal_return_locked();
            g_menu.modal = ModalKind::WorldSyncWarn;
            g_menu.modal_anim_t = 0.0f;
            g_menu.confirm_world_overwrite = false;
            g_menu.modal_target_id = g_menu.cfg.active_profile;
            g_menu.modal_err.clear();
            g_menu.hits.clear();
            g_menu.focus_items.clear();
            g_menu.nav.reset(g_menu.nav.pad_focus_active());
            g_menu.nav.focus_target(ACT_MODAL_CANCEL, 0);
            start_world_pilot_probe_locked(true);
            break;
        }
        /* Even when launching World Mode on ANY empty non-world local profile (default or named),
         * auto-provision an isolated per-account World slot so Local Saves stay untouched. */
        if (world_armed) {
            const int pidx = acv::active_profile_index(g_menu.cfg);
            const bool is_untagged_empty = (pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size()) &&
                                            !g_menu.cfg.profiles[static_cast<size_t>(pidx)].world_synced &&
                                            !g_menu.cfg.profiles[static_cast<size_t>(pidx)].has_save);
            if (is_untagged_empty && !acv::active_world_account(g_menu.cfg).empty()) {
                std::string iso_id, iso_err;
                if (acv::ensure_isolated_world_profile(g_menu.cfg, "", &iso_id, &iso_err)) {
                    g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
                } else {
                    set_status_locked(iso_err.empty() ? "Failed to create isolated World save slot" : iso_err, true);
                    break;
                }
            }
        }
        save_config_locked();
        g_menu.launch_requested = true;
        g_menu.cv.notify_all();
        break;
    }
    case ACT_QUIT:
    {
        const uint64_t now = now_steady_ms();
        if (now > g_menu.confirm_quit_until_ms)
        {
            g_menu.confirm_quit_until_ms = now + 4000ull;
            g_menu.confirm_restart_until_ms = 0;
            const bool quit_is_vd = (g_menu.selected_title == overed::TitleId::Acvd) ||
                                    (overed::active_title_from_env() == overed::TitleId::Acvd);
            set_status_locked(
                quit_is_vd ? "Press QUIT GAME again within 4s to exit Armored Core: Verdict Day."
                           : "Press QUIT GAME again within 4s to exit Armored Core V.", true);
            break;
        }
        save_config_locked();
        g_menu.quit_requested = true;
        g_menu.cv.notify_all();
        if (g_menu.mode == Mode::PrebootMenu)
            break;
        acvd_playtime_flush(false);
        std::fflush(stdout);
        std::fflush(stderr);
        acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
        std::_Exit(0);
    }
        break;
    case ACT_SELECT_PROFILE:
        if (g_menu.preboot_screen == PrebootScreen::PlaySelect) {
            const bool is_vd_sel = (g_menu.selected_title == overed::TitleId::Acvd);
            if (g_menu.cfg.save_title_is_acvd != is_vd_sel) {
                acv::config_set_save_title(g_menu.cfg, is_vd_sel);
            }
            if (param == -1) {
                if (!g_menu.cfg.rpcn_verified) {
                    open_rpcn_auth_modal_locked(0);
                    break;
                }
                g_menu.workshop_world_selected = true;
                g_menu.workshop_selection_init = true;
                if (acv::active_server_endpoint(g_menu.cfg).mode == acv::NetMode::Offline) {
                    apply_play_mode_locked(acv::NetMode::Overed);
                    start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
                    start_world_pilot_probe_locked(false);
                }
                const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
                const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                    ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
                const int wp = acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host);
                if (wp >= 0) g_menu.selected_profile_row = wp;
            } else if (param >= 0 && param < static_cast<int>(g_menu.cfg.profiles.size())) {
                const auto& p = g_menu.cfg.profiles[static_cast<size_t>(param)];
                if (p.world_synced) {
                    g_menu.workshop_world_selected = true;
                    g_menu.workshop_selection_init = true;
                    g_menu.selected_profile_row = param;
                } else {
                    g_menu.workshop_world_selected = false;
                    g_menu.workshop_selection_init = true;
                    g_menu.selected_profile_row = param;
                    g_menu.cfg.active_profile = p.id;
                    if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = p.id;
                    else g_menu.cfg.acv_active_profile = p.id;
                    save_config_locked();
                }
            }
        } else if (param >= 0 && param < static_cast<int>(g_menu.cfg.profiles.size())) {
            /* Inspecting a row in Save Manager selects it for inspection/actions without
             * silently mutating active_profile on disk until SET ACTIVE or PLAY THIS SAVE! */
            g_menu.selected_profile_row = param;
        }
        break;
    case ACT_USE_PROFILE:
        if (g_menu.selected_profile_row >= 0 &&
            g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& p = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
            g_menu.cfg.active_profile = p.id;
            if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = g_menu.cfg.active_profile;
            else g_menu.cfg.acv_active_profile = g_menu.cfg.active_profile;
            g_menu.workshop_world_selected = p.world_synced;
            g_menu.workshop_selection_init = true;
            save_config_locked();
            set_status_locked("Active profile: " + p.display_name);
        }
        break;
    case ACT_NEW_PROFILE:
        open_text_modal_locked(ModalKind::NewProfile, "");
        break;
    case ACT_CLONE_PROFILE: {
        int cidx = g_menu.selected_profile_row;
        if (g_menu.preboot_screen == PrebootScreen::PlaySelect && g_menu.workshop_world_selected) {
            const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
            const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
            cidx = g_menu.cfg.rpcn_verified
                ? acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host) : -1;
            if (cidx < 0 || !g_menu.cfg.profiles[static_cast<size_t>(cidx)].has_save) {
                set_status_locked("Launch Online once first to initialize your Server-Synced Save before cloning.", true);
                break;
            }
            g_menu.selected_profile_row = cidx;
        }
        if (cidx >= 0 && cidx < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& src = g_menu.cfg.profiles[static_cast<size_t>(cidx)];
            g_menu.modal_target_id = src.id;
            const std::string base = !src.online_pilot_name.empty()
                ? src.online_pilot_name
                : (!src.pilot_name.empty()
                       ? src.pilot_name
                       : (src.is_default ? std::string("Pilot") : src.id));
            std::string init = acv::make_unique_profile_name(
                g_menu.cfg, base, src.world_synced ? "_local" : "_copy");
            open_text_modal_locked(ModalKind::CloneProfile, init);
        } else {
            set_status_locked("Create or equip a save profile first before cloning.", true);
        }
        break;
    }
    case ACT_NEW_PVP_PROFILE: {
        int pidx = g_menu.selected_profile_row;
        if (g_menu.preboot_screen == PrebootScreen::PlaySelect && g_menu.workshop_world_selected) {
            const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
            const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
            pidx = g_menu.cfg.rpcn_verified
                ? acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host) : -1;
            if (pidx < 0 || !g_menu.cfg.profiles[static_cast<size_t>(pidx)].has_save) {
                const std::string best_local = find_best_local_upload_source_locked();
                pidx = best_local.empty() ? -1 : find_profile_index_by_id_locked(best_local);
            }
        }
        if (pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size())) {
            g_menu.selected_profile_row = pidx;
            const auto& src = g_menu.cfg.profiles[static_cast<size_t>(pidx)];
            if (!src.has_save) {
                set_status_locked("Selected profile has no GPROG.DAT yet - launch once to create a pilot first", true);
                break;
            }
            g_menu.modal_target_id = src.id;
            const std::string base = !src.pilot_name.empty()
                ? src.pilot_name
                : (src.is_default ? std::string("Pilot") : src.id);
            std::string init = acv::make_unique_profile_name(g_menu.cfg, base, "_pvp");
            open_text_modal_locked(ModalKind::PvpProfile, init);
        } else {
            set_status_locked("No populated save found yet - launch the game once to create a pilot first", true);
        }
        break;
    }
    case ACT_DELETE_PROFILE:
        if (g_menu.selected_profile_row >= 0 &&
            g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& tgt = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
            capture_modal_return_locked();
            g_menu.modal = tgt.is_default ? ModalKind::ResetDefaultConfirm : ModalKind::DeleteConfirm;
            g_menu.modal_target_id = tgt.id;
            g_menu.modal_err.clear();
            g_menu.delete_world_armed = false;
        }
        break;
    case ACT_SELECT_SERVER:
        if (param >= 0 && param < static_cast<int>(g_menu.cfg.servers.size())) {
            const bool changed = (g_menu.cfg.active_server_idx != param);
            g_menu.cfg.active_server_idx = param;
            g_menu.cfg.online_without_psnr = false;
            if (changed && !g_menu.rpcn_auth_busy) {
                g_menu.rpcn_auth_ok = false;
                g_menu.rpcn_auth_err = false;
                g_menu.rpcn_auth_msg.clear();
            }
            if (g_menu.cfg.servers[static_cast<size_t>(param)].mode == acv::NetMode::Offline) {
                acv::tactical_map_clear();
            }
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked("Online mode: " + g_menu.cfg.servers[static_cast<size_t>(param)].name);
        }
        break;
    case ACT_EDIT_ONLINE_ID:
        open_text_modal_locked(ModalKind::EditOnlineId, g_menu.cfg.online_id);
        break;
    case ACT_EDIT_HOST:
        open_text_modal_locked(ModalKind::EditServerHost, g_menu.cfg.custom_server_host);
        break;
    case ACT_EDIT_PORT:
        open_text_modal_locked(ModalKind::EditServerPort, std::to_string(g_menu.cfg.custom_server_port));
        break;
    case ACT_EDIT_P2P_PORT:
        open_text_modal_locked(ModalKind::EditP2PPort, std::to_string(g_menu.cfg.p2p_port));
        break;
    case ACT_EDIT_RPCN_USER:
        open_text_modal_locked(ModalKind::EditRpcnUser, g_menu.cfg.rpcn_username);
        break;
    case ACT_EDIT_RPCN_PASS:
        open_text_modal_locked(ModalKind::EditRpcnPass, g_menu.cfg.rpcn_password);
        break;
    case ACT_EDIT_RPCN_NEW_PASS:
        open_text_modal_locked(ModalKind::EditRpcnNewPass, g_menu.rpcn_reset_new_pass);
        break;
    case ACT_EDIT_RPCN_EMAIL:
        open_text_modal_locked(ModalKind::EditRpcnEmail, g_menu.cfg.rpcn_email);
        break;
    case ACT_EDIT_RPCN_TOKEN:
        open_text_modal_locked(ModalKind::EditRpcnToken, g_menu.cfg.rpcn_token);
        break;
    case ACT_RPCN_VIEW:
        g_menu.blade = 0;
        if (param == 3) {
            g_menu.rpcn_need_code = !g_menu.rpcn_need_code;
        } else {
            g_menu.rpcn_panel = std::clamp(param, 0, 2);
            if (!g_menu.rpcn_auth_busy) {
                g_menu.rpcn_auth_err = false;
                g_menu.rpcn_auth_msg.clear();
            }
        }
        break;
    case ACT_RPCN_SWITCH_ACCOUNT:
        g_menu.rpcn_switch_account = (param != 0);
        if (!g_menu.rpcn_switch_account) {
            g_menu.rpcn_panel = 0;
        }
        if (!g_menu.rpcn_auth_busy) {
            g_menu.rpcn_auth_err = false;
            g_menu.rpcn_auth_msg.clear();
        }
        break;
    case ACT_TOGGLE_SERVER_PROTO: {
        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        if (ep.mode == acv::NetMode::Custom) {
            const bool to_rpcn = (g_menu.cfg.custom_server_proto != acv::ServerProtocol::Rpcn);
            g_menu.cfg.custom_server_proto = to_rpcn ? acv::ServerProtocol::Rpcn : acv::ServerProtocol::Psnr;
            if (to_rpcn && g_menu.cfg.custom_server_port == 36100) g_menu.cfg.custom_server_port = 31313;
            else if (!to_rpcn && g_menu.cfg.custom_server_port == 31313) g_menu.cfg.custom_server_port = 36100;
            if (g_menu.cfg.servers.size() >= 4) g_menu.cfg.servers[3].port = g_menu.cfg.custom_server_port;
            save_config_locked();
            set_status_locked(std::string("CUSTOM / LAN protocol: ") + acv::server_protocol_label(g_menu.cfg.custom_server_proto));
        }
        break;
    }
    case ACT_TOGGLE_INSECURE_TLS:
        g_menu.cfg.custom_insecure_tls = !g_menu.cfg.custom_insecure_tls;
        save_config_locked();
        set_status_locked(g_menu.cfg.custom_insecure_tls
                              ? "Custom RPCN TLS: Self-Signed Certs Allowed"
                              : "Custom RPCN TLS: Strict Certificate Verification");
        break;
    case ACT_TOGGLE_WORLD_MODE:
    {
        g_menu.cfg.world_mode = !g_menu.cfg.world_mode;
        const bool switched = g_menu.cfg.world_mode && auto_select_world_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.world_mode
                              ? (switched ? "World Mode ON - selected this account's World save"
                                          : "World Mode ON - saves are checked before launch")
                              : "World Mode OFF - Independent saves never sync");
        break;
    }
    case ACT_EDIT_WORLD_HOST:
        open_text_modal_locked(ModalKind::EditWorldHost, g_menu.cfg.world_server_host);
        break;
    case ACT_EDIT_WORLD_PORT:
        open_text_modal_locked(ModalKind::EditWorldPort, std::to_string(g_menu.cfg.world_server_port));
        break;
    case ACT_EDIT_WORLD_PUBKEY:
        open_text_modal_locked(ModalKind::EditWorldPubkey, g_menu.cfg.world_pubkey_path);
        break;
    case ACT_RPCN_CREATE_ACCOUNT:
        start_rpcn_auth_action_locked(RpcnAuthOp::CreateAccount);
        break;
    case ACT_RPCN_TEST_LOGIN:
        start_rpcn_auth_action_locked(RpcnAuthOp::TestLogin);
        break;
    case ACT_RPCN_SEND_RESET:
        start_rpcn_auth_action_locked(RpcnAuthOp::SendResetCode);
        break;
    case ACT_RPCN_RESET_PASS:
        start_rpcn_auth_action_locked(RpcnAuthOp::ResetPassword);
        break;
    case ACT_CYCLE_SCALE: {
        static constexpr int kScales[4] = { 100, 150, 200, 300 };
        g_menu.cfg.rsx_scale = acv::step_preset_int(g_menu.cfg.rsx_scale, kScales, 4, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Internal Resolution: ") + acv::rsx_scale_label(g_menu.cfg.rsx_scale) +
                          " (applied live)");
        break;
    }
    case ACT_CYCLE_ASPECT_MODE: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.aspect_mode = (g_menu.cfg.aspect_mode + 5 + dir) % 5;
        apply_live_settings_locked();
        save_config_locked();
        const auto am = static_cast<acv::AspectMode>(g_menu.cfg.aspect_mode);
        set_status_locked(std::string("Aspect Ratio: ") + acv::aspect_mode_label(am) +
                          (g_menu.cfg.user_rsx_aspect_override
                               ? " (RSX_ASPECT env override active)"
                               : " (Hor+/Vert+, applied live)"));
        break;
    }
    case ACT_CYCLE_FOV_OFFSET: {
        static constexpr int kFovs[8] = { -10, -5, 0, 5, 10, 15, 20, 25 };
        g_menu.cfg.fov_offset = acv::step_preset_int(g_menu.cfg.fov_offset, kFovs, 8, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(acv::is_competitive_online(g_menu.cfg)
            ? ("Offline FOV saved (" + acv::fov_offset_label(g_menu.cfg.fov_offset) + ") - locked to 0 deg Online")
            : (std::string("Field of View (3D): ") + acv::fov_offset_label(g_menu.cfg.fov_offset) +
               " (sniper zoom preserved, applied live)"));
        break;
    }
    case ACT_CYCLE_AA: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.rsx_aa = (g_menu.cfg.rsx_aa + dir + 3) % 3;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Anti-Aliasing: ") + acv::rsx_aa_label(g_menu.cfg.rsx_aa) +
                          " (applied live to 3D scene before HUD)");
        break;
    }
    case ACT_CYCLE_OUTFILTER: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.rsx_outfilter = (g_menu.cfg.rsx_outfilter + dir + 4) % 4;
        rsx_d3d12_set_outfilter(g_menu.cfg.rsx_outfilter);
        if (g_menu.has_applied_cfg) g_menu.applied_cfg.rsx_outfilter = g_menu.cfg.rsx_outfilter;
        save_config_locked();
        set_status_locked(std::string("Output Filter: ") + acv::rsx_outfilter_label(g_menu.cfg.rsx_outfilter) +
                          " (applied live)");
        break;
    }
    case ACT_CYCLE_ANISO: {
        static constexpr int kAniso[4] = { 0, 4, 8, 16 };
        g_menu.cfg.rsx_aniso = acv::step_preset_int(g_menu.cfg.rsx_aniso, kAniso, 4, (param < 0) ? -1 : 1);
        g_menu.cfg.graphics_preset = acv::detect_graphics_preset(g_menu.cfg);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Anisotropic Filtering: ") + acv::rsx_aniso_label(g_menu.cfg.rsx_aniso) +
                          " (applied live)");
        break;
    }
    case ACT_CYCLE_GFX_PRESET: {
        const int dir = (param < 0) ? -1 : 1;
        int cur = g_menu.cfg.graphics_preset;
        int next = (cur < 0 || cur > 2) ? (dir < 0 ? 2 : 0) : ((cur + dir + 3) % 3);
        acv::apply_graphics_preset(g_menu.cfg, next);
        g_menu.cfg.detail_level = (next == acv::kGraphicsPresetHigh) ? 1 : 0;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Quality Preset: ") + acv::graphics_preset_label(g_menu.cfg.graphics_preset) +
                          " (AF " + acv::rsx_aniso_label(g_menu.cfg.rsx_aniso) +
                          ", Shadows " + acv::shadow_scale_label(g_menu.cfg.shadow_scale) + ")");
        break;
    }
    case ACT_CYCLE_SHADOW_SCALE: {
        /* Unified 4-tier Shadow & LOD Quality (eliminating redundant split controls):
         *   0: Low (50%, Vanilla LOD)
         *   1: Standard (100%, Vanilla LOD)
         *   2: High (200%, 1.5x cascade + LOD0)
         *   3: Ultra (200%, 2.0x cascade + LOD0) */
        const int cur_tier = (g_menu.cfg.shadow_scale <= 50) ? 0
                           : (g_menu.cfg.shadow_scale < 200) ? 1
                           : (g_menu.cfg.detail_level >= 2 ? 3 : 2);
        const int dir = (param < 0) ? -1 : 1;
        const int next_tier = (cur_tier + dir + 4) % 4;
        if (next_tier == 0)      { g_menu.cfg.shadow_scale = 50;  g_menu.cfg.detail_level = 0; }
        else if (next_tier == 1) { g_menu.cfg.shadow_scale = 100; g_menu.cfg.detail_level = 0; }
        else if (next_tier == 2) { g_menu.cfg.shadow_scale = 200; g_menu.cfg.detail_level = 1; }
        else                     { g_menu.cfg.shadow_scale = 200; g_menu.cfg.detail_level = 2; }
        g_menu.cfg.graphics_preset = acv::detect_graphics_preset(g_menu.cfg);
        apply_live_settings_locked();
        save_config_locked();
        const bool shadows_skipped = (g_menu.selected_title == overed::TitleId::Acv && g_menu.cfg.performance_mode > 0);
        const char* tname = next_tier == 0 ? "Low (50%)"
                          : next_tier == 1 ? "Standard (100%)"
                          : next_tier == 2 ? "High (200% + Far LOD)" : "Ultra (200% + Max Range)";
        set_status_locked(std::string("Shadow & LOD Quality: ") + tname +
                          (shadows_skipped ? " (cast shadows currently skipped by Combat Pass Budget)" : " (applied live)"));
        break;
    }
    case ACT_CYCLE_MIP_BIAS: {
        static constexpr int kMip[9] = { -100, -75, -50, -25, 0, 25, 50, 75, 100 };
        g_menu.cfg.mip_bias = acv::step_preset_int(g_menu.cfg.mip_bias, kMip, 9, (param < 0) ? -1 : 1);
        g_menu.cfg.graphics_preset = acv::detect_graphics_preset(g_menu.cfg);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Texture LOD Bias: " + acv::mip_bias_label(g_menu.cfg.mip_bias) +
                          " (negative=sharper, positive=softer, applied live)");
        break;
    }
    case ACT_TOGGLE_60FPS: {
        const bool online_session = acv::is_online_session(g_menu.cfg) || acv::fps_is_online_locked();
        const int dir = (param < 0) ? -1 : 1;
        const int eff_cur = (online_session && acv::effective_target_fps(g_menu.cfg) > 90)
                          ? 90 : acv::effective_target_fps(g_menu.cfg);
        if (online_session) {
            /* Online modes cycle 30 FPS (PS3 Native) <-> 60 FPS (Recommended) <-> 90 FPS (Online Max). */
            const int cur_tier  = (eff_cur >= 90) ? 2 : (eff_cur >= 60 ? 1 : 0);
            const int next_tier = (cur_tier + dir + 3) % 3;
            g_menu.cfg.fps_60  = (next_tier >= 1);
            g_menu.cfg.fps_90  = (next_tier == 2);
            g_menu.cfg.fps_120 = false;
        } else {
            /* Offline modes cycle 30 <-> 60 <-> 90 <-> 120 FPS (Unstable). */
            const int cur_tier  = (eff_cur >= 120) ? 3 : (eff_cur >= 90 ? 2 : (eff_cur >= 60 ? 1 : 0));
            const int next_tier = (cur_tier + dir + 4) % 4;
            g_menu.cfg.fps_60  = (next_tier >= 1);
            g_menu.cfg.fps_90  = (next_tier == 2);
            g_menu.cfg.fps_120 = (next_tier == 3);
        }
        apply_live_settings_locked();
        save_config_locked();
        const int eff_new = (online_session && acv::effective_target_fps(g_menu.cfg) > 90)
                          ? 90 : acv::effective_target_fps(g_menu.cfg);
        set_status_locked(
            eff_new >= 120
                ? "Frame Cap: 120 (Unstable, Offline Only)"
                : (eff_new >= 90
                    ? "Frame Cap: 90 (Unstable)"
                    : (eff_new >= 60
                        ? "Frame Cap: 60"
                        : "Frame Cap: 30 (Vanilla)")));
        break;
    }
    case ACT_TOGGLE_BORDERLESS:
        acv::config_set_window_mode(g_menu.cfg, rsx_d3d12_borderless() == 0 ? 1 : 0);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Window Mode: ") + acv::window_mode_label(acv::config_window_mode(g_menu.cfg)));
        break;
    case ACT_CYCLE_WINDOW_MODE: {
        const int dir = (param < 0) ? -1 : 1;
        const int max_modes = acv::is_steam_deck_env() ? 2 : 3;
        const int cur = acv::config_window_mode(g_menu.cfg);
        const int next = ((cur % max_modes) + dir + max_modes) % max_modes;
        const int prev_disp = g_menu.cfg.display_index;
        const bool arm_revert = (next == 2 && cur != 2);
        acv::config_set_window_mode(g_menu.cfg, next);
        apply_live_settings_locked();
        if (!arm_revert) {
            save_config_locked();
        }
        set_status_locked(std::string("Window Mode: ") + acv::window_mode_label(next) +
                          (arm_revert ? " (confirm within 10s or auto-reverts)" : ""));
        if (arm_revert) {
            arm_display_revert_locked(cur, prev_disp);
        }
        break;
    }
    case ACT_CYCLE_WINDOW_RES: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.window_res = (std::clamp(g_menu.cfg.window_res, 0, 3) + dir + 4) % 4;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Windowed Resolution: ") + acv::window_res_label(g_menu.cfg.window_res) +
                          (acv::config_window_mode(g_menu.cfg) == 0 ? " (applied live)" : " (applies in Windowed mode)"));
        break;
    }
    case ACT_CYCLE_GPU_ADAPTER: {
        const int dir = (param < 0) ? -1 : 1;
        std::vector<std::string> gpus;
        gpus.push_back(""); // Auto
        const int ngpu = std::clamp(rsx_d3d12_gpu_count(), 0, 16);
        for (int i = 0; i < ngpu; ++i) {
            char gname[128] = {};
            if (rsx_d3d12_gpu_name(i, gname, sizeof(gname)) > 0 && gname[0]) {
                gpus.push_back(gname);
            }
        }
        int cur_idx = 0;
        for (size_t i = 1; i < gpus.size(); ++i) {
            if (gpus[i] == g_menu.cfg.gpu_adapter) { cur_idx = static_cast<int>(i); break; }
        }
        const int n = static_cast<int>(gpus.size());
        const int next_idx = (n > 1) ? ((cur_idx + dir + n) % n) : 0;
        g_menu.cfg.gpu_adapter = gpus[static_cast<size_t>(next_idx)];
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("GPU Adapter: ") +
                          (g_menu.cfg.gpu_adapter.empty() ? "Auto (Discrete Default)" : g_menu.cfg.gpu_adapter) +
                          " (next launch)");
        break;
    }
    case ACT_CYCLE_UI_SCALE: {
        static const int kScales[4] = {90, 100, 115, 125};
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.ui_scale = acv::step_preset_int(g_menu.cfg.ui_scale, kScales, 4, dir);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("UI Text Scale: " + std::to_string(g_menu.cfg.ui_scale) + "% (applied live)");
        break;
    }
    case ACT_CYCLE_UI_LANGUAGE: {
        const int dir = (param < 0) ? -1 : 1;
        const auto cur_loc = acv::parse_ui_locale(g_menu.cfg.ui_language.c_str());
        const auto next_loc = acv::cycle_ui_locale(cur_loc, dir);
        g_menu.cfg.ui_language = acv::ui_locale_code(next_loc);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(next_loc == acv::UiLocale::ZhCn
            ? "UI Language -> 简体中文 (applied live)"
            : "UI Language -> English (applied live)");
        break;
    }
    case ACT_CYCLE_MASTER_VOLUME: {
        const int dir = (param < 0) ? -1 : 1;
        int cur = std::clamp(g_menu.cfg.master_volume, 0, 100);
        int next = cur + dir * 5;
        if (next > 100) next = 0;
        if (next < 0) next = 100;
        g_menu.cfg.master_volume = next;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Master Volume: " + std::to_string(next) + "% (applied live)");
        break;
    }
    case ACT_CYCLE_AUDIO_DEVICE: {
        const int dir = (param < 0) ? -1 : 1;
        std::vector<std::string> devs;
        devs.push_back(""); // System Default
        char names[16][128]{};
        const int ndev = cellAudioEnumOutputDevices(names, 16);
        for (int i = 0; i < ndev; ++i) {
            if (names[i][0]) devs.push_back(names[i]);
        }
        int cur_idx = 0;
        for (size_t i = 1; i < devs.size(); ++i) {
            if (devs[i] == g_menu.cfg.audio_device) { cur_idx = static_cast<int>(i); break; }
        }
        const int n = static_cast<int>(devs.size());
        const int next_idx = (n > 1) ? ((cur_idx + dir + n) % n) : 0;
        g_menu.cfg.audio_device = devs[static_cast<size_t>(next_idx)];
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Audio Output: ") +
                          (g_menu.cfg.audio_device.empty() ? "System Default" : g_menu.cfg.audio_device) +
                          " (applied live)");
        break;
    }
    case ACT_CYCLE_PREFERRED_CONTROLLER: {
        const int dir = (param < 0) ? -1 : 1;
        std::vector<std::pair<std::string, std::string>> pads;
        pads.push_back({"", "Auto"});
        for (int i = 0; i < 8; ++i) {
            char cid[24]{}, cname[96]{};
            if (!cellPad_host_controller(i, cid, sizeof(cid), cname, sizeof(cname))) break;
            if (cid[0]) {
                std::string lbl = cname[0] ? (std::string(cname) + " [" + cid + "]") : std::string(cid);
                pads.push_back({cid, lbl});
            }
        }
        int cur_idx = 0;
        for (size_t i = 1; i < pads.size(); ++i) {
            if (pads[i].first == g_menu.cfg.preferred_controller) { cur_idx = static_cast<int>(i); break; }
        }
        const int n = static_cast<int>(pads.size());
        const int next_idx = (n > 1) ? ((cur_idx + dir + n) % n) : 0;
        g_menu.cfg.preferred_controller = pads[static_cast<size_t>(next_idx)].first;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Preferred Controller: " + pads[static_cast<size_t>(next_idx)].second + " (applied live)");
        break;
    }
    case ACT_TOGGLE_RUMBLE:
        g_menu.cfg.rumble_enabled = !g_menu.cfg.rumble_enabled;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Controller Rumble: ") + (g_menu.cfg.rumble_enabled ? "ON" : "OFF") + " (applied live)");
        break;
    case ACT_CYCLE_STICK_DEADZONE: {
        static const int kDz[8] = {5, 10, 15, 20, 25, 30, 35, 40};
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.stick_deadzone = acv::step_preset_int(g_menu.cfg.stick_deadzone, kDz, 8, dir);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Analog Stick Deadzone: " + std::to_string(g_menu.cfg.stick_deadzone) + "% (applied live)");
        break;
    }
    case ACT_CYCLE_DISPLAY: {
        const int dir = (param < 0) ? -1 : 1;
        const int n = std::clamp(rsx_d3d12_display_count(), 0, 16);
        const int total = n + 1; /* -1 (Auto) plus 0..n-1 */
        const int prev_disp = g_menu.cfg.display_index;
        const int prev_mode = acv::config_window_mode(g_menu.cfg);
        int cur_slot = (g_menu.cfg.display_index >= 0 && g_menu.cfg.display_index < n)
            ? (g_menu.cfg.display_index + 1) : 0;
        int next_slot = (cur_slot + dir + total) % total;
        g_menu.cfg.display_index = next_slot - 1;
        const bool arm_revert = (n > 1 && g_menu.cfg.display_index != prev_disp);
        rsx_d3d12_set_display(g_menu.cfg.display_index);
        apply_live_settings_locked();
        if (!arm_revert) {
            save_config_locked();
        }
        if (g_menu.cfg.display_index < 0) {
            set_status_locked("Monitor: Auto (Primary display)");
        } else {
            char dname[64] = {};
            rsx_d3d12_display_name(g_menu.cfg.display_index, dname, sizeof(dname));
            set_status_locked("Monitor: " + std::to_string(g_menu.cfg.display_index + 1) +
                              (dname[0] ? (std::string(": ") + dname) : std::string()));
        }
        if (arm_revert) {
            arm_display_revert_locked(prev_mode, prev_disp);
        }
        break;
    }
    case ACT_TOGGLE_VSYNC: {
        g_menu.cfg.vsync = g_menu.cfg.vsync ? 0 : 1;
        apply_live_settings_locked();
        save_config_locked();
        if (g_menu.cfg.vsync) {
            set_status_locked("VSync: ON (tear-free, applied live)");
        } else {
            set_status_locked(rsx_d3d12_tearing_supported()
                ? "VSync: OFF (tearing enabled, lowest latency)"
                : "VSync: OFF (compositor-paced on this display)");
        }
        break;
    }
    case ACT_CYCLE_UNAC_SLOT: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.unac_share_slot = (g_menu.unac_share_slot + 9 + dir) % 9;
        set_status_locked("Selected UNAC share slot " + std::to_string(g_menu.unac_share_slot + 1) +
                          " (AI00" + std::to_string(g_menu.unac_share_slot) + ".DAT)");
        break;
    }
    case ACT_IMPORT_ACV_TO_ACVD: {
        if (g_menu.mode != Mode::PrebootMenu || !g_menu.cfg.save_title_is_acvd) {
            set_status_locked("ACV -> ACVD transfer is available in Verdict Day Save Manager.", true);
            break;
        }
        g_menu.acv_carryover_cache = acv::list_acv_carryover_profiles(g_menu.cfg);
        if (g_menu.acv_carryover_cache.empty()) {
            set_status_locked("No Armored Core V (BLUS30516) save found locally to transfer into Verdict Day.", true);
            break;
        }
        if (param == 1) {
            /* Cycle through all discovered ACV profiles + "none" (Off), persisting to INI. */
            const int n = static_cast<int>(g_menu.acv_carryover_cache.size());
            int cur = -1;
            if (g_menu.cfg.acvd_carryover_profile == "none") {
                cur = n;
            } else if (!g_menu.cfg.acvd_carryover_profile.empty()) {
                for (int i = 0; i < n; ++i) {
                    if (g_menu.acv_carryover_cache[static_cast<size_t>(i)].id == g_menu.cfg.acvd_carryover_profile) {
                        cur = i;
                        break;
                    }
                }
            }
            if (cur < 0) cur = 0;
            const int next = (cur + 1) % (n + 1);
            if (next == n) {
                g_menu.cfg.acvd_carryover_profile = "none";
                save_config_locked();
                set_status_locked("ACV -> ACVD save transfer set to Off (Verdict Day will not read ACV saves).");
            } else {
                g_menu.acv_carryover_idx = next;
                const auto& src = g_menu.acv_carryover_cache[static_cast<size_t>(next)];
                g_menu.cfg.acvd_carryover_profile = src.id;
                save_config_locked();
                set_status_locked("ACV -> ACVD read-only source: " + src.display_name +
                                  " (" + std::to_string(src.money_au) + " Au)");
            }
            break;
        }

        int pidx = g_menu.selected_profile_row;
        if (pidx < 0 || pidx >= static_cast<int>(g_menu.cfg.profiles.size())) {
            pidx = acv::active_profile_index(g_menu.cfg);
        }
        const std::string dst_dir = (pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size()))
            ? g_menu.cfg.profiles[static_cast<size_t>(pidx)].path
            : acv::active_profile_savedata_dir(g_menu.cfg);

        auto st = acv::inspect_acv_carryover_status(g_menu.cfg, dst_dir);
        if (st.disabled) {
            /* Re-enable with the first available ACV profile. */
            const auto& first = g_menu.acv_carryover_cache[0];
            g_menu.acv_carryover_idx = 0;
            g_menu.cfg.acvd_carryover_profile = first.id;
            save_config_locked();
            set_status_locked("Enabled read-only ACV -> ACVD transfer from '" + first.display_name + "'.");
            break;
        }
        if (!st.has_acv_source || st.source_dir.empty()) {
            set_status_locked("No Armored Core V (BLUS30516) save found locally to transfer.", true);
            break;
        }

        if (st.acvd_registered) {
            std::string created_id;
            std::string err;
            if (acv::create_acvd_profile_for_carryover(g_menu.cfg, st.source_profile_id, &created_id, &err)) {
                g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
                save_config_locked();
                set_status_locked("Created fresh Verdict Day profile '" + created_id +
                                  "' linked read-only to ACV '" + st.source_display_name +
                                  "' -> launch Verdict Day to trigger Save Transfer!");
            } else {
                set_status_locked("Could not create Verdict Day carryover profile: " + err, true);
            }
        } else {
            acv::ensure_acv_import_slot_metadata(st.source_dir);
            g_menu.cfg.acvd_carryover_profile = st.source_profile_id;
            save_config_locked();
            std::string slots = "Play";
            if (st.has_acv_designs) slots += " + AC";
            if (st.has_acv_paint)   slots += " + Paint";
            set_status_locked("Read-only ACV transfer ready (" + slots + " from '" +
                              st.source_display_name +
                              "') -> launch Verdict Day to trigger native Save Transfer!");
        }
        break;
    }
    case ACT_EXPORT_SAVE_ZIP:
    case ACT_IMPORT_SAVE_ZIP:
    case ACT_COPY_AC_CODE:
    case ACT_PASTE_AC_CODE:
    case ACT_COPY_EMBLEM_CODE:
    case ACT_PASTE_EMBLEM_CODE:
    case ACT_COPY_UNAC_CODE:
    case ACT_COPY_UNAC_CHIPS_CODE:
    case ACT_PASTE_UNAC_CODE: {
        if (g_menu.mode != Mode::PrebootMenu) {
            set_status_locked("Backup & Share Codes are available from the Pre-Boot Launcher -> SAVES tab", true);
            break;
        }
        auto trim_ws = [](std::string s) {
            size_t a = s.find_first_not_of(" \t\r\n");
            size_t b = s.find_last_not_of(" \t\r\n");
            return (a == std::string::npos) ? std::string() : s.substr(a, b - a + 1);
        };
        auto find_paint = [](const std::filesystem::path& dir) -> std::filesystem::path {
            std::error_code ec;
            for (std::filesystem::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
                auto name = it->path().filename().string();
                std::string lo = name;
                for (char& ch : lo) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                if (lo == "world_backups" || lo.find(".bak") != std::string::npos || lo.find(".tmp") != std::string::npos) {
                    it.disable_recursion_pending();
                    continue;
                }
                if (it->is_symlink(ec)) continue;
                if (lo == "paint.dat" && it->is_regular_file(ec)) return it->path();
            }
            return {};
        };
        int pidx = g_menu.selected_profile_row;
        if (pidx < 0 || pidx >= static_cast<int>(g_menu.cfg.profiles.size())) {
            pidx = acv::active_profile_index(g_menu.cfg);
        }
        if (action == ACT_IMPORT_SAVE_ZIP) {
            std::string clip;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                clip = acv::input_get_clipboard_text();
            }
            clip = trim_ws(clip);
            std::filesystem::path zip_path;
            std::error_code ec;
            if (!clip.empty() && clip.size() < 4096) {
                std::filesystem::path cand(clip);
                std::string ext = cand.extension().string();
                for (char& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                if (ext == ".zip" && std::filesystem::is_regular_file(cand, ec)) {
                    zip_path = cand;
                }
            }
            if (zip_path.empty()) {
                const auto paths = acv::resolve_active_paths(g_menu.cfg);
                std::filesystem::path bdir = g_menu.cfg.save_title_is_acvd
                    ? (std::filesystem::path(paths.data_dir) / "acvd" / "backups")
                    : (std::filesystem::path(paths.data_dir) / "backups");
                std::filesystem::file_time_type newest_t{};
                bool found = false;
                for (std::filesystem::directory_iterator it(bdir, ec), end; !ec && it != end; it.increment(ec)) {
                    if (!it->is_regular_file(ec)) continue;
                    std::string ext = it->path().extension().string();
                    for (char& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                    if (ext != ".zip") continue;
                    auto mt = it->last_write_time(ec);
                    if (!ec && (!found || mt > newest_t)) {
                        newest_t = mt;
                        zip_path = it->path();
                        found = true;
                    }
                }
            }
            if (zip_path.empty()) {
                set_status_locked("No .zip backup found in backups/ (or copy a .zip file path to clipboard)", true);
                break;
            }
            acv::BackupManifest man;
            std::string err;
            if (!acv::inspect_save_backup_zip(zip_path, &man, &err)) {
                set_status_locked("Invalid backup .zip: " + err, true);
                break;
            }
            const std::string base = man.profile_name.empty() ? "Backup" : man.profile_name;
            const std::string dst_name = acv::make_unique_profile_name(g_menu.cfg, base, "_restored");
            std::filesystem::create_directories(g_menu.cfg.profiles_root, ec);
            std::filesystem::path out_dir;
            if (!acv::import_save_backup_zip(zip_path, g_menu.cfg.profiles_root, dst_name, false, &out_dir, &man, &err)) {
                set_status_locked("Import failed: " + err, true);
                break;
            }
            acv::profiles_refresh(g_menu.cfg);
            g_menu.cfg.active_profile = dst_name;
            if (g_menu.cfg.save_title_is_acvd) g_menu.cfg.acvd_active_profile = dst_name;
            else g_menu.cfg.acv_active_profile = dst_name;
            g_menu.workshop_world_selected = false;
            g_menu.workshop_selection_init = true;
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            // If the restored ZIP contains a World-synced slot, bind account@host -> dst_name (S4)
            // so launch/auto-select uses the restored slot instead of being shadowed by "default".
            if (g_menu.selected_profile_row >= 0 &&
                g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
                const auto& rp = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
                if (rp.world_synced && !rp.world_account.empty()) {
                    const std::string bind_host = !rp.world_host.empty()
                        ? rp.world_host : acv::active_world_host(g_menu.cfg);
                    acv::bind_world_profile_for_account(g_menu.cfg, rp.world_account, bind_host, rp.id);
                }
            }
            save_config_locked();
            set_status_locked("Restored '" + zip_path.filename().string() + "' -> profile '" + dst_name +
                              "' (" + std::to_string(man.files.size()) + " files)");
            break;
        }
        if (pidx < 0 || pidx >= static_cast<int>(g_menu.cfg.profiles.size())) {
            set_status_locked("No save profile selected", true);
            break;
        }
        const auto prof = g_menu.cfg.profiles[static_cast<size_t>(pidx)];
        const std::filesystem::path prof_dir(prof.path);
        std::string err;
        if (action == ACT_EXPORT_SAVE_ZIP) {
            const auto paths = acv::resolve_active_paths(g_menu.cfg);
            std::filesystem::path bdir = g_menu.cfg.save_title_is_acvd
                ? (std::filesystem::path(paths.data_dir) / "acvd" / "backups")
                : (std::filesystem::path(paths.data_dir) / "backups");
            std::error_code ec;
            std::filesystem::create_directories(bdir, ec);
            auto now_t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
            std::tm tm_buf{};
#ifdef _WIN32
            localtime_s(&tm_buf, &now_t);
#else
            localtime_r(&now_t, &tm_buf);
#endif
            char ts[32];
            std::snprintf(ts, sizeof(ts), "%04d%02d%02d-%02d%02d%02d",
                          tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                          tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
            std::string safe_id = prof.id.empty() ? "default" : prof.id;
            std::filesystem::path out_zip = bdir / (safe_id + "_" + ts + ".zip");
            acv::BackupOptions opts;
            opts.profile_name = safe_id;
            acv::BackupSummary sum;
            if (!acv::export_save_profile_zip(prof_dir, out_zip, opts, &sum, &err)) {
                set_status_locked("Backup failed: " + err, true);
                break;
            }
            const std::string out_s = out_zip.string();
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                acv::input_set_clipboard_text(out_s.c_str());
            }
            set_status_locked("Backed up " + std::to_string(sum.file_count) + " files (" +
                              std::to_string((sum.total_bytes + 1023u) / 1024u) + " KB) -> " +
                              out_zip.filename().string() + " (path copied)");
        } else if (action == ACT_COPY_AC_CODE) {
            std::string code;
            if (!acv::export_ac_build(prof_dir, &code, &err)) {
                set_status_locked("AC Build export failed: " + err, true);
                break;
            }
            bool copied = false;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                copied = acv::input_set_clipboard_text(code.c_str());
            }
            set_status_locked(copied
                ? ("Copied AC Build code (" + std::to_string(code.size()) + " chars) from '" + prof.display_name + "'")
                : "Clipboard unavailable for AC Build code", !copied);
        } else if (action == ACT_PASTE_AC_CODE) {
            std::string clip;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                clip = acv::input_get_clipboard_text();
            }
            clip = trim_ws(clip);
            if (clip.empty()) {
                set_status_locked(g_menu.cfg.save_title_is_acvd
                    ? "Clipboard is empty - copy an OVAC2-... ACVD Build code first"
                    : "Clipboard is empty - copy an OVAC1-... AC Build code first", true);
                break;
            }
            if (!acv::import_ac_build(prof_dir, clip, &err)) {
                set_status_locked("AC Build import failed: " + err, true);
                break;
            }
            acv::profiles_refresh(g_menu.cfg);
            set_status_locked("Imported AC Build into '" + prof.display_name + "' (.bak saved)");
        } else if (action == ACT_COPY_UNAC_CODE) {
            std::string code;
            if (!acv::export_unac_slot(prof_dir, g_menu.unac_share_slot, &code, &err)) {
                set_status_locked("UNAC export failed: " + err, true);
                break;
            }
            bool copied = false;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                copied = acv::input_set_clipboard_text(code.c_str());
            }
            set_status_locked(copied
                ? ("Copied UNAC " + std::to_string(g_menu.unac_share_slot + 1) +
                   " code (" + std::to_string(code.size()) + " chars) from '" + prof.display_name + "'")
                : "Clipboard unavailable for UNAC code", !copied);
        } else if (action == ACT_COPY_UNAC_CHIPS_CODE) {
            std::string code;
            if (!acv::export_unac_chips_slot(prof_dir, g_menu.unac_share_slot, &code, &err)) {
                set_status_locked("UNAC AI Chips export failed: " + err, true);
                break;
            }
            bool copied = false;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                copied = acv::input_set_clipboard_text(code.c_str());
            }
            set_status_locked(copied
                ? ("Copied UNAC " + std::to_string(g_menu.unac_share_slot + 1) +
                   " AI Chips code (" + std::to_string(code.size()) + " chars) from '" + prof.display_name + "'")
                : "Clipboard unavailable for UNAC AI Chips code", !copied);
        } else if (action == ACT_PASTE_UNAC_CODE) {
            std::string clip;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                clip = acv::input_get_clipboard_text();
            }
            clip = trim_ws(clip);
            if (clip.empty()) {
                set_status_locked("Clipboard is empty - copy an OVUN1-..., OVUC1-..., or OVAC2-... code first", true);
                break;
            }
            if (clip.rfind("OVUC1-", 0) == 0) {
                if (!acv::import_unac_chips_slot(prof_dir, g_menu.unac_share_slot, clip, &err)) {
                    set_status_locked("UNAC AI Chips import failed: " + err, true);
                    break;
                }
                acv::profiles_refresh(g_menu.cfg);
                set_status_locked("Imported UNAC AI Chips into slot " + std::to_string(g_menu.unac_share_slot + 1) +
                                  " of '" + prof.display_name + "' (.bak saved)");
            } else if (clip.rfind("OVAC2-", 0) == 0) {
                if (!acv::import_unac_ac_build_slot(prof_dir, g_menu.unac_share_slot, clip, &err)) {
                    set_status_locked("UNAC AC schematic import failed: " + err, true);
                    break;
                }
                acv::profiles_refresh(g_menu.cfg);
                set_status_locked("Imported AC schematic onto UNAC slot " + std::to_string(g_menu.unac_share_slot + 1) +
                                  " of '" + prof.display_name + "' (.bak saved)");
            } else {
                if (!acv::import_unac_slot(prof_dir, g_menu.unac_share_slot, clip, &err)) {
                    set_status_locked("UNAC import failed: " + err, true);
                    break;
                }
                acv::profiles_refresh(g_menu.cfg);
                set_status_locked("Imported UNAC into slot " + std::to_string(g_menu.unac_share_slot + 1) +
                                  " of '" + prof.display_name + "' (.bak saved)");
            }
        } else if (action == ACT_COPY_EMBLEM_CODE) {
            std::string code;
            std::string src_label;
            const auto paint_path = find_paint(prof_dir);
            if (!paint_path.empty()) {
                auto slots = acv::list_paint_emblem_slots(paint_path, &err);
                if (!slots.empty() && acv::export_paint_emblem(paint_path, slots.front(), &code, &err)) {
                    src_label = "PAINT slot " + std::to_string(slots.front() + 1);
                }
            }
            if (code.empty()) {
                if (acv::export_equipped_emblem(prof_dir, &code, &err)) {
                    src_label = "equipped AC emblem";
                }
            }
            if (code.empty()) {
                set_status_locked("Emblem export failed: " + (err.empty() ? "no emblem found" : err), true);
                break;
            }
            bool copied = false;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                copied = acv::input_set_clipboard_text(code.c_str());
            }
            set_status_locked(copied
                ? ("Copied Emblem code (" + src_label + ", " + std::to_string(code.size()) + " chars)")
                : "Clipboard unavailable for Emblem code", !copied);
        } else if (action == ACT_PASTE_EMBLEM_CODE) {
            std::string clip;
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                clip = acv::input_get_clipboard_text();
            }
            clip = trim_ws(clip);
            if (clip.empty()) {
                set_status_locked("Clipboard is empty - copy an OVEM1-... Emblem code first", true);
                break;
            }
            const auto paint_path = find_paint(prof_dir);
            if (!paint_path.empty()) {
                int slot = acv::find_first_empty_emblem_slot(paint_path, &err);
                if (slot >= 0) {
                    if (!acv::import_paint_emblem(paint_path, slot, clip, &err)) {
                        set_status_locked("Emblem import failed: " + err, true);
                        break;
                    }
                    set_status_locked("Imported Emblem into PAINT.DAT slot " + std::to_string(slot + 1) + " (.bak saved)");
                    break;
                }
                if (!err.empty()) {
                    set_status_locked("Emblem import failed: " + err, true);
                    break;
                }
            }
            if (!acv::import_equipped_emblem(prof_dir, clip, &err)) {
                set_status_locked("Emblem import failed: " + err, true);
                break;
            }
            set_status_locked("Imported Emblem as equipped AC emblem (.bak saved)");
        }
        break;
    }
    case ACT_CYCLE_AUDIO_LAG: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.audio_lag_blocks = ((g_menu.cfg.audio_lag_blocks - 1 + dir + 4) % 4) + 1;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Audio buffer lag: " + std::to_string(g_menu.cfg.audio_lag_blocks) + " blocks");
        break;
    }
    case ACT_TOGGLE_MUTE_UNFOCUSED:
        g_menu.cfg.mute_unfocused = !g_menu.cfg.mute_unfocused;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.mute_unfocused
            ? "Mute Audio on Unfocus: ON (silences audio when Alt-Tabbed, applied live)"
            : "Mute Audio on Unfocus: OFF (audio stays audible in background)");
        break;
    case ACT_TOGGLE_SPURS:
        g_menu.cfg.spurs_boost = g_menu.cfg.spurs_boost > 0 ? 0 : 4;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.spurs_boost > 0 ? "SPU Multi-Core Boost: 4 SPUs" : "SPU Multi-Core Boost: Off");
        break;
    case ACT_CYCLE_GEOMETRY_THREADS: {
        static constexpr int kGeomSteps[9] = { -1, 0, 1, 2, 3, 4, 5, 6, 8 };
        g_menu.cfg.geometry_threads = acv::step_preset_int(
            g_menu.cfg.geometry_threads, kGeomSteps, 9, (param < 0) ? -1 : 1);
        save_config_locked();
        if (g_menu.cfg.user_jq_native_override) {
            set_status_locked("Geometry Threads: " + acv::geometry_threads_label(g_menu.cfg.geometry_threads) +
                              " (ACV_JQ_NATIVE env override active)");
        } else {
            set_status_locked("Geometry Threads: " + acv::geometry_threads_label(g_menu.cfg.geometry_threads) +
                              (g_menu.mode == Mode::PrebootMenu ? " (applies on launch)" : " (restart required)"));
        }
        break;
    }
    case ACT_TOGGLE_SKIP_MENU:
        g_menu.cfg.skip_menu_on_boot = !g_menu.cfg.skip_menu_on_boot;
        save_config_locked();
        set_status_locked(g_menu.cfg.skip_menu_on_boot
            ? (std::string("Boot menu will be skipped (ESC / ") +
               acv::overlay_pad_shortcut_short_hint(g_menu.cfg.overlay_pad_shortcut,
                   g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation) +
               " opens overlay in-game)")
            : "Boot menu enabled on startup");
        break;
    case ACT_TOGGLE_SKIP_BOOT_NAGS:
        g_menu.cfg.skip_boot_nags = !g_menu.cfg.skip_boot_nags;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.skip_boot_nags
            ? "Offline PSN boot pop-ups will be skipped straight to FromSoft logo"
            : "Vanilla PS3 offline sign-in boot pop-ups restored");
        break;
    case ACT_TOGGLE_CHECK_UPDATES:
        g_menu.cfg.check_updates = !g_menu.cfg.check_updates;
        save_config_locked();
        if (g_menu.cfg.check_updates && g_menu.launch_blade != 2)
        {
            acv::updater_start_check(OVEREDV_VERSION_STR, true);
        }
        set_status_locked(g_menu.cfg.check_updates
            ? "Startup update check enabled (GitHub releases/latest)"
            : "Startup update check disabled");
        break;
    case ACT_CYCLE_SCAN_TINT: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.scan_tint = (g_menu.cfg.scan_tint + 4 + dir) % 4;
        apply_live_settings_locked();
        save_config_locked();
        const auto m = static_cast<acv::ScanTintMode>(g_menu.cfg.scan_tint);
        set_status_locked(acv::is_competitive_online(g_menu.cfg)
            ? (std::string("Offline Scan Filter saved (") + acv::scan_tint_mode_label(m) + ") - locked Vanilla Online")
            : (std::string("Scan Mode Filter -> ") + acv::scan_tint_mode_label(m) + " (live)"));
        break;
    }
    case ACT_CYCLE_DISTORTION: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.screen_distortion = (g_menu.cfg.screen_distortion + 3 + dir) % 3;
        apply_live_settings_locked();
        save_config_locked();
        const auto m = static_cast<acv::ScreenDistortionMode>(g_menu.cfg.screen_distortion);
        set_status_locked(std::string("Boost Screen Distortion -> ") + acv::distortion_mode_label(m) + " (live)");
        break;
    }
    case ACT_CYCLE_PERF_MODE: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.performance_mode = (std::clamp(g_menu.cfg.performance_mode, 0, 2) + 3 + dir) % 3;
        apply_live_settings_locked();
        save_config_locked();
        const bool pm_is_acvd = (g_menu.mode == Mode::PrebootMenu)
            ? (g_menu.selected_title == overed::TitleId::Acvd)
            : (overed::active_title_from_env() == overed::TitleId::Acvd);
        const char* detail = g_menu.cfg.performance_mode == 1
            ? (pm_is_acvd
                ? " (live: skips velocity buffer; keeps shadows, water & Z-prepass)"
                : " (live: skips cast shadows & velocity; keeps water & Z-prepass)")
            : (g_menu.cfg.performance_mode == 2
                ? " (live: skips shadows, velocity, rain & trails; keeps water & Z-prepass)"
                : " (live: all vanilla shadows & VFX passes enabled)");
        set_status_locked(std::string("Combat Pass Budget -> ") +
                          acv::performance_mode_label(g_menu.cfg.performance_mode, pm_is_acvd) + detail);
        break;
    }
    case ACT_CYCLE_DETAIL_LEVEL: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.detail_level = (std::clamp(g_menu.cfg.detail_level, 0, 2) + 3 + dir) % 3;
        apply_live_settings_locked();
        save_config_locked();
        const char* detail = g_menu.cfg.detail_level == 1
            ? " (live: AC LOD0 + 1.5x shadow cascade range)"
            : (g_menu.cfg.detail_level == 2
                ? " (live: AC LOD0 + 2.0x shadow cascade range)"
                : " (live: vanilla PS3 LOD & shadow distances)");
        set_status_locked(std::string("Model & Shadow Detail -> ") +
                          acv::detail_level_label(g_menu.cfg.detail_level) + detail);
        break;
    }
    case ACT_CYCLE_PERF_OVERLAY: {
        const int dir = (param < 0) ? -1 : 1;
        const int cur = acv::valid_perf_overlay(g_menu.cfg.perf_overlay)
                            ? g_menu.cfg.perf_overlay : acv::kPerfOverlayOff;
        g_menu.cfg.perf_overlay = (cur + 4 + dir) % 4;
        sync_perf_overlay_fast_locked();
        save_config_locked();
        set_status_locked(std::string("Perf Monitor -> ") + acv::perf_overlay_label(g_menu.cfg.perf_overlay) + " (live)");
        break;
    }
    case ACT_TOGGLE_DISCORD_RPC:
        g_menu.cfg.discord_rpc = !g_menu.cfg.discord_rpc;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.discord_rpc
            ? "Discord Rich Presence enabled (optional; silently inactive if Discord is not running)"
            : "Discord Rich Presence disabled");
        break;
    case ACT_COPY_BUG_REPORT:
    case ACT_OPEN_GITHUB_ISSUES:
    case ACT_REPORT_BUG:
    {
        const int idx = acv::active_profile_index(g_menu.cfg);
        const std::string pilot = idx >= 0 ? g_menu.cfg.profiles[static_cast<size_t>(idx)].pilot_name : "";
        std::vector<std::string> redact{
            g_menu.cfg.rpcn_username, g_menu.cfg.rpcn_email, g_menu.cfg.online_id,
            g_menu.cfg.custom_server_host, g_menu.cfg.world_server_host, pilot};
        for (const auto& bm : g_menu.cfg.custom_server_bookmarks) {
            if (!bm.host.empty()) redact.push_back(bm.host);
            if (!bm.world_host.empty()) redact.push_back(bm.world_host);
        }
        std::string summary = acv::build_bug_report_summary(g_menu.cfg, OVEREDV_VERSION_STR);
        const auto crash = acv::diagnostics_last_run_crash_info();
        if (crash.crashed)
            summary += "\nLast run crash:\n" + acv::scrub_diagnostic_text(crash.scrubbed_summary, redact);
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const auto exp = acv::diagnostics_export_bug_report_log(paths.log_path, paths.prev_log_path, summary, redact);
        if (!exp.key_excerpt.empty())
            summary += "\nKey log lines:\n" + exp.key_excerpt;
        summary = acv::scrub_diagnostic_text(summary, redact, 12000);
#ifdef _WIN32
        const char *os = "Windows 11 (x64)";
#else
        const char *os = acv::is_steam_deck_env() ? "SteamOS (Steam Deck)" : "Other Linux";
#endif
        g_menu.pending_open_url = acv::build_github_bug_report_url(OVEREDV_VERSION_STR, os, summary, redact);
        bool copied;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            copied = acv::input_set_clipboard_text(summary.c_str());
            if (!exp.exported_dir.empty()) {
                (void)acv::open_folder_external(exp.exported_dir, acv::is_steam_deck_env());
            }
        }
        if (!exp.exported_path.empty()) {
            set_status_locked(copied ? "Bug summary copied + scrubbed overedv_bug_report.log saved (drag & drop onto GitHub)"
                                     : "Scrubbed overedv_bug_report.log saved + GitHub issue opened",
                              false);
        } else {
            set_status_locked(copied ? "Bug summary copied to clipboard - paste on GitHub Issues"
                                     : "Clipboard unavailable - bug report opened in browser",
                              !copied);
        }
        break;
    }
    case ACT_DISMISS_CRASH:
        acv::diagnostics_dismiss_crash();
        break;
    case ACT_OPEN_MOTD: {
        const auto motd = acv::server_announcement_snapshot();
        if (motd.active && !motd.message.empty()) {
            capture_modal_return_locked();
            g_menu.modal = ModalKind::MotdDetail;
            g_menu.modal_err.clear();
        }
        break;
    }
    case ACT_DISMISS_MOTD: {
        const auto motd = acv::server_announcement_snapshot();
        if (!motd.id.empty()) g_menu.dismissed_motd_id = motd.id;
        if (g_menu.modal == ModalKind::MotdDetail) close_modal_locked();
        break;
    }
    case ACT_OPEN_MOTD_URL: {
        const auto motd = acv::server_announcement_snapshot();
        if (motd.active && !motd.url.empty()) {
            g_menu.pending_open_url = motd.url;
        }
        break;
    }
    case ACT_OPEN_FOLDER:
    {
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const std::string mods_dir = acv::active_mods_root_dir(g_menu.cfg);
        if (param == 4 && !mods_dir.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(acv::setup::u8_path(mods_dir), ec);
        }
        const std::string dirs[] = {paths.config_dir, paths.savedata_dir, paths.data_dir,
                                    paths.shader_cache_dir, mods_dir};
        const std::string dir = dirs[std::clamp(param, 0, 4)];
        acv::OpenFolderResult result;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            result = acv::open_folder_external(dir, false);
        }
        if (result == acv::OpenFolderResult::CopiedForGameMode)
        {
            {
                ScopedMutexUnlock unlock(g_menu.mtx);
                acv::input_set_clipboard_text(dir.c_str());
            }
            set_status_locked("Folder path copied: " + dir);
        }
        else
            set_status_locked(result == acv::OpenFolderResult::Opened ? "Opened folder"
                                                                      : "Folder unavailable: " + dir,
                              result != acv::OpenFolderResult::Opened);
        break;
    }
    case ACT_TOGGLE_PORTABLE:
    {
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        std::string err;
        const bool ok = acv::set_portable_mode_sentinel(paths.app_dir, !paths.portable_txt_present, &err);
        g_menu.cached_paths_valid = false;
        set_status_locked(
            ok ? "Portable Mode changed - restart required. Saves stay in their current location." : err,
            !ok);
        break;
    }
    case ACT_UPDATE_ACTION:
    {
        const auto st = acv::updater_get_status();
        if (g_menu.launch_blade == 2)
        {
            set_status_locked("Updates paused while Offline is selected");
            break;
        }
        if (st.state == acv::UpdateStatus::Downloading)
        {
            if (now_steady_ms() > g_menu.confirm_cancel_update_until_ms)
            {
                g_menu.confirm_cancel_update_until_ms = now_steady_ms() + 4000;
                set_status_locked("Select download again within 4s to cancel");
            }
            else if (acv::updater_cancel_install())
                set_status_locked("Cancelling update download...");
        }
        else if (st.state == acv::UpdateStatus::ReadyToRestart)
        {
            if (now_steady_ms() > g_menu.confirm_update_until_ms)
            {
                g_menu.confirm_update_until_ms = now_steady_ms() + 4000;
                set_status_locked("Select RESTART TO APPLY again within 4s");
            }
            else
                trigger_update_relaunch(st.relaunch_path);
        }
        else if (st.state == acv::UpdateStatus::UpdateAvailable || st.state == acv::UpdateStatus::Failed)
        {
            if (st.can_self_update)
                acv::updater_start_install(acv::resolve_active_paths(g_menu.cfg).data_dir);
            else if (!st.release_url.empty())
                g_menu.pending_open_url = st.release_url;
            else
                g_menu.pending_open_url = "https://github.com/shameless-vibecoder/OveredV/releases";
        }
        else
            acv::updater_start_check(OVEREDV_VERSION_STR, g_menu.launch_blade != 2);
        break;
    }
    case ACT_PILOT_TAB:
        g_menu.rpcn_panel = std::clamp(param, 0, 2);
        break;
    case ACT_VERIFY_CODE:
        g_menu.rpcn_need_code = !g_menu.rpcn_need_code;
        break;
    case ACT_OPEN_UPDATE_URL: {
        const auto st = acv::updater_get_status();
        g_menu.pending_open_url = !st.release_url.empty()
            ? st.release_url
            : "https://github.com/shameless-vibecoder/OveredV/releases/latest";
        set_status_locked("Opened OveredV release page in your browser");
        break;
    }
    case ACT_TOGGLE_KBM:
        g_menu.cfg.kbm_enabled = !g_menu.cfg.kbm_enabled;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.kbm_enabled
            ? "KB+M Controls: ON (active control scheme applied live)"
            : "KB+M Controls: OFF (gamepad-only)");
        break;
    case ACT_TOGGLE_MOUSE_LOOK:
        g_menu.cfg.mouse_look = !g_menu.cfg.mouse_look;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.mouse_look
            ? "Mouse-Look Camera: ON (click in-game or press F2 to capture)"
            : "Mouse-Look Camera: OFF (use I/J/K/L or controller right stick)");
        break;
    case ACT_TOGGLE_MOUSE_AIM_MODE:
        g_menu.cfg.mouse_aim_mode = (g_menu.cfg.mouse_aim_mode == acv::MouseAimMode::ChaseReticle)
                                  ? acv::MouseAimMode::DirectStick
                                  : acv::MouseAimMode::ChaseReticle;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.mouse_aim_mode == acv::MouseAimMode::ChaseReticle
            ? "Mouse Aim Mode: Chase Reticle (turn-target cursor pulls AC smoothly)"
            : "Mouse Aim Mode: Direct Stick (fixed low-latency velocity stick)");
        break;
    case ACT_CYCLE_RETICLE_STYLE: {
        const int dir = (param < 0) ? -1 : 1;
        int next = (static_cast<int>(g_menu.cfg.reticle_style) + dir + 3) % 3;
        g_menu.cfg.reticle_style = static_cast<acv::ReticleStyle>(next);
        apply_live_settings_locked();
        save_config_locked();
        if (g_menu.cfg.reticle_style == acv::ReticleStyle::FcsBox)
            set_status_locked("Reticle Style: FCS Box (subtle HUD frame approximates pull direction)");
        else if (g_menu.cfg.reticle_style == acv::ReticleStyle::Crosshair)
            set_status_locked("Reticle Style: Crosshair (classic '+' chase cursor)");
        else
            set_status_locked("Reticle Style: Off (OveredV mouse aim reticle hidden)");
        break;
    }
    case ACT_CYCLE_RETICLE_COLOR: {
        const int dir = (param < 0) ? -1 : 1;
        int next = (static_cast<int>(g_menu.cfg.reticle_color) + dir + 5) % 5;
        g_menu.cfg.reticle_color = static_cast<acv::ReticleColor>(next);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Chase Reticle Color: ") +
                          acv::reticle_color_label(g_menu.cfg.reticle_color));
        break;
    }
    case ACT_CYCLE_RETICLE_OPACITY: {
        static constexpr int kOpSteps[7] = { 0, 25, 40, 55, 65, 80, 100 };
        g_menu.cfg.reticle_opacity = acv::step_preset_int(
            g_menu.cfg.reticle_opacity, kOpSteps, 7, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        const std::string op_lbl = (g_menu.cfg.reticle_opacity <= 0)
            ? std::string("OFF") : (std::to_string(g_menu.cfg.reticle_opacity) + "%");
        set_status_locked(acv::is_competitive_online(g_menu.cfg)
            ? ("Offline Reticle Opacity saved (" + op_lbl + ") - hidden Online for fair play")
            : ("Reticle Opacity: " + op_lbl + " (auto-hidden in Sniper/Zoom)"));
        break;
    }
    case ACT_CYCLE_CHASE_ELASTICITY: {
        static constexpr int kElSteps[8] = { 25, 50, 75, 100, 125, 150, 175, 200 };
        g_menu.cfg.chase_elasticity = acv::step_preset_int(
            g_menu.cfg.chase_elasticity, kElSteps, 8, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Chase Elasticity: " + std::to_string(g_menu.cfg.chase_elasticity) + "% (" +
                          acv::chase_elasticity_desc(g_menu.cfg.chase_elasticity) + ")");
        break;
    }
    case ACT_CYCLE_MOUSE_DEADZONE: {
        static constexpr int kDzSteps[9] = { 15, 20, 24, 27, 30, 33, 36, 40, 45 };
        g_menu.cfg.mouse_deadzone = acv::step_preset_int(
            g_menu.cfg.mouse_deadzone, kDzSteps, 9, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Stick Deadzone Comp.: " + std::to_string(g_menu.cfg.mouse_deadzone) +
                          "% (higher = instant micro-aim response)");
        break;
    }
    case ACT_CYCLE_MOUSE_GAMMA: {
        static constexpr int kGmSteps[6] = { 45, 52, 62, 72, 85, 100 };
        g_menu.cfg.mouse_gamma = acv::step_preset_int(
            g_menu.cfg.mouse_gamma, kGmSteps, 6, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        char gbuf[64];
        std::snprintf(gbuf, sizeof(gbuf), "Aim Response Curve: %.2f (%s)",
                      static_cast<double>(g_menu.cfg.mouse_gamma) / 100.0,
                      acv::mouse_gamma_desc(g_menu.cfg.mouse_gamma));
        set_status_locked(gbuf);
        break;
    }
    case ACT_RESET_AIM_DEFAULTS:
        g_menu.cfg.mouse_aim_mode    = acv::MouseAimMode::ChaseReticle;
        g_menu.cfg.reticle_style     = acv::ReticleStyle::FcsBox;
        g_menu.cfg.reticle_color     = acv::ReticleColor::Cyan;
        g_menu.cfg.reticle_opacity   = 65;
        g_menu.cfg.mouse_sensitivity = 100;
        g_menu.cfg.zoom_sensitivity  = 100;
        g_menu.cfg.mouse_y_scale     = 100;
        g_menu.cfg.chase_elasticity  = 100;
        g_menu.cfg.mouse_deadzone    = 30;
        g_menu.cfg.mouse_gamma       = 62;
        g_menu.cfg.mouse_invert_y    = false;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Aim & Reticle calibration restored to defaults");
        break;
    case ACT_CYCLE_BUTTON_GLYPHS: {
        const int dir = (param < 0) ? -1 : 1;
        int next = (static_cast<int>(g_menu.cfg.button_glyphs) + dir + 5) % 5;
        g_menu.cfg.button_glyphs = static_cast<acv::ButtonGlyphMode>(next);
        apply_live_settings_locked();
        save_config_locked();
        if (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::Auto)
            set_status_locked("Button Glyphs: Auto (switches live between KB+M / PS3 / Xbox 360 / Steam Deck)");
        else if (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::Kbm)
            set_status_locked("Button Glyphs: KB+M (always show keyboard/mouse icons)");
        else if (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation)
            set_status_locked("Button Glyphs: PlayStation (always show original PS3 icons)");
        else if (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::Xbox360)
            set_status_locked("Button Glyphs: Xbox 360 (always show Xbox 360 controller icons)");
        else
            set_status_locked("Button Glyphs: Steam Deck (always show Steam Deck controller icons)");
        break;
    }
    case ACT_CYCLE_VIRTUAL_KEYBOARD: {
        const int dir = (param < 0) ? -1 : 1;
        int next = (static_cast<int>(g_menu.cfg.virtual_keyboard) + dir + 3) % 3;
        g_menu.cfg.virtual_keyboard = static_cast<acv::VirtualKeyboardMode>(next);
        save_config_locked();
        if (g_menu.cfg.virtual_keyboard == acv::VirtualKeyboardMode::Auto)
            set_status_locked("On-Screen Keyboard: Auto (opens for gamepad / Steam Deck; hidden for PC KB+M)");
        else if (g_menu.cfg.virtual_keyboard == acv::VirtualKeyboardMode::AlwaysOn)
            set_status_locked("On-Screen Keyboard: Always ON in text modals and in-game OSK");
        else
            set_status_locked("On-Screen Keyboard: OFF (type with keyboard, or click KEYS anytime)");
        break;
    }
    case ACT_CYCLE_OVERLAY_PAD_SHORTCUT: {
        const int dir = (param < 0) ? -1 : 1;
        int next = (static_cast<int>(g_menu.cfg.overlay_pad_shortcut) + dir + 4) % 4;
        g_menu.cfg.overlay_pad_shortcut = static_cast<acv::OverlayPadShortcut>(next);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Overlay Gamepad Shortcut: ") +
                          acv::overlay_pad_shortcut_label(g_menu.cfg.overlay_pad_shortcut));
        break;
    }
    case ACT_TOGGLE_MOUSE_MENUS:
        g_menu.cfg.mouse_menus = !g_menu.cfg.mouse_menus;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.mouse_menus
            ? "Mouse In-Game Menus: ON (hover/click/scroll ACV menus + auto cursor handoff)"
            : "Mouse In-Game Menus: OFF (use keyboard / controller in menus)");
        break;
    case ACT_CYCLE_MOUSE_SENS: {
        static constexpr int kSteps[8] = { 50, 75, 100, 125, 150, 200, 250, 300 };
        g_menu.cfg.mouse_sensitivity = acv::step_preset_int(
            g_menu.cfg.mouse_sensitivity, kSteps, 8, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Mouse sensitivity: " + std::to_string(g_menu.cfg.mouse_sensitivity) + "%");
        break;
    }
    case ACT_CYCLE_ZOOM_SENS: {
        static constexpr int kZSteps[9] = { 25, 40, 50, 60, 70, 80, 100, 125, 150 };
        g_menu.cfg.zoom_sensitivity = acv::step_preset_int(
            g_menu.cfg.zoom_sensitivity, kZSteps, 9, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Sniper / Zoom sensitivity: " + std::to_string(g_menu.cfg.zoom_sensitivity) +
                          "% (scales mouse & gyro while zoomed)");
        break;
    }
    case ACT_CYCLE_MOUSE_Y_SCALE: {
        static constexpr int kYSteps[7] = { 50, 75, 100, 125, 150, 175, 200 };
        g_menu.cfg.mouse_y_scale = acv::step_preset_int(
            g_menu.cfg.mouse_y_scale, kYSteps, 7, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Mouse vertical (Y) scale: " + std::to_string(g_menu.cfg.mouse_y_scale) + "%");
        break;
    }
    case ACT_TOGGLE_MOUSE_INVERT_Y:
        g_menu.cfg.mouse_invert_y = !g_menu.cfg.mouse_invert_y;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.mouse_invert_y ? "Invert Mouse Y: ON" : "Invert Mouse Y: OFF");
        break;
    case ACT_CYCLE_GYRO_MODE: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.gyro_mode = (g_menu.cfg.gyro_mode + 4 + dir) % 4;
        apply_live_settings_locked();
        save_config_locked();
        const auto gm = static_cast<acv::GyroAimMode>(g_menu.cfg.gyro_mode);
#ifdef _WIN32
        set_status_locked(std::string("IMU Gyro Aim: ") +
                          acv::gyro_aim_mode_label(gm) + " (saved; SDL2 gyro active on Linux/SteamOS)");
#else
        set_status_locked(std::string("IMU Gyro Aim (Steam Deck / DualSense): ") +
                          acv::gyro_aim_mode_label(gm) + " (applied live)");
#endif
        break;
    }
    case ACT_CYCLE_GYRO_SENS: {
        static constexpr int kGSteps[8] = { 50, 75, 100, 125, 150, 200, 250, 300 };
        g_menu.cfg.gyro_sensitivity = acv::step_preset_int(
            g_menu.cfg.gyro_sensitivity, kGSteps, 8, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Gyro Aim sensitivity: " + std::to_string(g_menu.cfg.gyro_sensitivity) + "%");
        break;
    }
    case ACT_TOGGLE_GYRO_INVERT_Y:
        g_menu.cfg.gyro_invert_y = !g_menu.cfg.gyro_invert_y;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.gyro_invert_y ? "Gyro Invert Y: ON" : "Gyro Invert Y: OFF");
        break;
    case ACT_REBIND_KEY:
        if (g_menu.cfg.user_pad_keys_override) {
            set_status_locked("PAD_KEYS environment override is active; unset PAD_KEYS to remap in launcher", true);
        } else if (param >= 0 && param < acv::kRemapActionCount) {
            capture_modal_return_locked();
            g_menu.rebind_action_idx = param;
            g_menu.modal = ModalKind::RebindKey;
            g_menu.modal_err.clear();
        }
        break;
    case ACT_RESET_KEYBINDS: {
        const int sidx = acv::active_control_scheme_index(g_menu.cfg);
        if (sidx >= 0 && sidx < static_cast<int>(g_menu.cfg.control_schemes.size()) &&
            !g_menu.cfg.control_schemes[static_cast<size_t>(sidx)].builtin) {
            g_menu.cfg.control_schemes[static_cast<size_t>(sidx)].pad_keys_overrides.clear();
        }
        g_menu.cfg.pad_keys_custom.clear();
        acv::control_scheme_sync_legacy_fields(g_menu.cfg);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("KB+M binds reset to ") +
                          acv::kbm_preset_label(static_cast<acv::KbmPreset>(std::clamp(g_menu.cfg.kbm_preset, 0, 2))) +
                          " defaults");
        break;
    }
    case ACT_REBIND_GAMEPAD:
        if (g_menu.cfg.user_pad_map_override) {
            set_status_locked("PAD_MAP environment override is active; unset PAD_MAP to remap in launcher", true);
        } else if (param >= 0 && param < acv::kGamepadActionCount) {
            capture_modal_return_locked();
            g_menu.rebind_action_idx = param;
            g_menu.rebind_gp_wait_release = true;
            g_menu.rebind_gp_pending_bit = -1;
            g_menu.rebind_gp_pending_since_us = 0;
            ++g_menu.rebind_gp_session_gen;
            g_menu.modal = ModalKind::RebindGamepad;
            g_menu.modal_err.clear();
        }
        break;
    case ACT_RESET_GAMEPAD_BINDS: {
        const int sidx = acv::active_control_scheme_index(g_menu.cfg);
        if (sidx >= 0 && sidx < static_cast<int>(g_menu.cfg.control_schemes.size()) &&
            !g_menu.cfg.control_schemes[static_cast<size_t>(sidx)].builtin) {
            g_menu.cfg.control_schemes[static_cast<size_t>(sidx)].pad_map.clear();
            acv::control_scheme_sync_legacy_fields(g_menu.cfg);
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked("Gamepad button remaps cleared (1:1 stock layout applied live)");
        } else {
            set_status_locked("Built-in presets already use default gamepad layout");
        }
        break;
    }
    case ACT_MODAL_WORLD_SWITCH_SAVE:
        g_menu.cfg.active_profile = g_menu.world_guard.existing_world_profile_id;
        (g_menu.cfg.save_title_is_acvd ? g_menu.cfg.acvd_active_profile
                                       : g_menu.cfg.acv_active_profile) = g_menu.cfg.active_profile;
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        close_modal_locked();
        save_config_locked();
        set_status_locked("Selected account's World save - select Launch when ready");
        break;
    case ACT_MODAL_WORLD_OFF:
    {
        g_menu.cfg.world_mode = false;
        g_menu.workshop_world_selected = false;
        g_menu.workshop_selection_init = true;
        const int aidx = acv::active_profile_index(g_menu.cfg);
        if (aidx < 0 || g_menu.cfg.profiles[static_cast<size_t>(aidx)].world_synced) {
            const auto indep = acv::filter_independent_profile_indices(g_menu.cfg);
            if (!indep.empty()) {
                g_menu.cfg.active_profile = g_menu.cfg.profiles[static_cast<size_t>(indep.front())].id;
                (g_menu.cfg.save_title_is_acvd ? g_menu.cfg.acvd_active_profile
                                               : g_menu.cfg.acv_active_profile) = g_menu.cfg.active_profile;
                g_menu.selected_profile_row = indep.front();
            }
        }
        close_modal_locked();
        save_config_locked();
        set_status_locked("World Mode OFF - equipped Local Save for Free Battle / Offline");
        break;
    }
    case ACT_MODAL_WORLD_SWITCH_ACCOUNT:
        close_modal_locked();
        g_menu.rpcn_switch_account = true;
        open_rpcn_auth_modal_locked(0);
        break;
    case ACT_MODAL_WORLD_FRESH_SLOT:
    {
        std::string iso_id, err;
        if (!acv::ensure_isolated_world_profile(g_menu.cfg, "", &iso_id, &err))
        {
            g_menu.modal_err = err.empty() ? "Failed to create isolated World save slot" : err;
            break;
        }
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        g_menu.world_guard_confirmed = true;
        close_modal_locked();
        save_config_locked();
        set_status_locked("Using isolated World slot '" + iso_id + "' (local saves untouched)");
        g_menu.launch_requested = true;
        g_menu.cv.notify_all();
        break;
    }
    case ACT_MODAL_WORLD_CLONE_INDEP:
    {
        const int idx = acv::active_profile_index(g_menu.cfg);
        if (idx < 0)
            break;
        const auto src = g_menu.cfg.profiles[static_cast<size_t>(idx)];
        const std::string dst =
            acv::make_unique_profile_name(g_menu.cfg, src.is_default ? "Pilot" : src.id, "_indep");
        std::string err;
        if (!acv::profile_clone(g_menu.cfg, src.id, dst, &err))
        {
            g_menu.modal_err = err;
            break;
        }
        (g_menu.cfg.save_title_is_acvd ? g_menu.cfg.acvd_active_profile
                                       : g_menu.cfg.acv_active_profile) = g_menu.cfg.active_profile;
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        g_menu.cfg.world_mode = false;
        g_menu.workshop_world_selected = false;
        g_menu.workshop_selection_init = true;
        close_modal_locked();
        save_config_locked();
        set_status_locked("Independent clone selected - World Mode OFF");
        break;
    }
    case ACT_MODAL_WORLD_PROCEED:
        if (g_menu.world_guard.kind != acv::WorldSaveGuardKind::NewMachineServerOverwrite)
            break;
        if (g_menu.world_guard.active_profile_has_save && !g_menu.confirm_world_overwrite)
        {
            g_menu.confirm_world_overwrite = true;
            break;
        }
        g_menu.world_guard_confirmed = true;
        close_modal_locked();
        save_config_locked();
        g_menu.launch_requested = true;
        g_menu.cv.notify_all();
        break;
    case ACT_MODAL_OK:
        if (g_menu.modal == ModalKind::WorldSyncWarn &&
            g_menu.world_guard.kind != acv::WorldSaveGuardKind::FirstBindFromIndep)
            break;
        commit_modal_locked();
        break;
    case ACT_MODAL_WORLD_CLONE_LAUNCH:
        if (g_menu.modal == ModalKind::WorldSyncWarn &&
            (g_menu.world_guard.kind == acv::WorldSaveGuardKind::FirstBindFromIndep ||
             g_menu.world_guard.kind == acv::WorldSaveGuardKind::NewMachineServerOverwrite))
        {
            const std::string src_id = find_best_local_upload_source_locked();
            const int pidx = find_profile_index_by_id_locked(src_id);
            if (pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size())) {
                const auto src = g_menu.cfg.profiles[static_cast<size_t>(pidx)];
                std::string iso_id, err;
                if (acv::prepare_world_slot_for_force_upload(g_menu.cfg, src.id, &iso_id, &err)) {
                    g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
                    close_modal_locked();
                    save_config_locked();
                    set_status_locked("Copied '" + src.display_name + "' -> isolated World slot '" + iso_id + "' (local untouched)");
                    g_menu.launch_requested = true;
                    g_menu.cv.notify_all();
                } else {
                    g_menu.modal_err = err.empty() ? "Failed to prepare isolated World slot" : err;
                }
            } else {
                g_menu.modal_err = "No local save with GPROG.DAT found to copy.";
            }
        }
        break;
    case ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN: {
        const std::string src_id = find_best_local_upload_source_locked();
        open_world_force_upload_modal_locked(src_id);
        break;
    }
    case ACT_SAVE_FORCE_UPLOAD_WORLD: {
        if (param == 1) {
            /* Invoked from Save-First Workshop ("LOCAL -> WORLD"): pick active or best populated local save. */
            const std::string src_id = find_best_local_upload_source_locked();
            open_world_force_upload_modal_locked(src_id);
            break;
        }
        if (g_menu.selected_profile_row >= 0 &&
            g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& sel = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
            open_world_force_upload_modal_locked(sel.world_synced ? find_best_local_upload_source_locked() : sel.id);
        }
        break;
    }
    case ACT_MODAL_WORLD_FORCE_UPLOAD_RUN:
        if (g_menu.modal == ModalKind::WorldForceUploadConfirm && !g_menu.world_reset_busy) {
            if (!g_menu.world_reset_step2_armed) {
                g_menu.world_reset_step2_armed = true;
                g_menu.world_reset_err = false;
                g_menu.world_reset_msg = "Armed! Click the red CONFIRM button again to wipe server & upload.";
            } else {
                start_world_force_upload_locked();
            }
        }
        break;
    case ACT_MODAL_PASTE:
        paste_clipboard_into_modal_locked();
        break;
    case ACT_MODAL_CLEAR:
        scrub_string(g_menu.modal_input);
        g_menu.modal_untouched = false;
        g_menu.modal_err.clear();
        break;
    case ACT_MODAL_CANCEL:
        close_modal_locked();
        break;
    case ACT_MODAL_TOGGLE_MASK:
        g_menu.modal_show_pass = !g_menu.modal_show_pass;
        break;
    case ACT_MODAL_TOGGLE_VKB:
        g_menu.modal_vkb_open = !g_menu.modal_vkb_open;
        break;
    case ACT_MODAL_KEY:
        push_modal_char_locked(static_cast<unsigned>(param));
        break;
    case ACT_MODAL_BACKSPACE:
        g_menu.modal_untouched = false;
        while (!g_menu.modal_input.empty()) {
            const unsigned char b = static_cast<unsigned char>(g_menu.modal_input.back());
            g_menu.modal_input.pop_back();
            if ((b & 0xC0u) != 0x80u) break;
        }
        g_menu.modal_err.clear();
        break;
    case ACT_MODAL_SHIFT:
        g_menu.vkb_layer = (g_menu.vkb_layer + 1) % 3;
        break;
    case ACT_INGAME_RESUME:
        g_menu.confirm_quit_until_ms = 0;
        g_menu.confirm_restart_until_ms = 0;
        if (resume_req) *resume_req = true;
        break;
    case ACT_INGAME_RESTART_MENU: {
        const uint64_t now = now_steady_ms();
        if (now > g_menu.confirm_restart_until_ms) {
            g_menu.confirm_restart_until_ms = now + 4000ull;
            g_menu.confirm_quit_until_ms = 0;
            set_status_locked("Press RESTART again within 4s to return to the Launcher Menu.", true);
            break;
        }
        save_config_locked();
        g_menu.restart_requested = true;
        break;
    }
    case ACT_OSK_OK:
        if (osk_finish_req && osk_finish_gen && g_menu.osk.active) {
            *osk_finish_req = 1;
            *osk_finish_gen = g_menu.osk.generation;
        }
        break;
    case ACT_OSK_PASTE:
        paste_clipboard_into_osk_locked();
        break;
    case ACT_OSK_CLEAR:
        g_menu.osk.on_clear();
        break;
    case ACT_OSK_CANCEL:
        if (osk_finish_req && osk_finish_gen && g_menu.osk.active) {
            *osk_finish_req = -1;
            *osk_finish_gen = g_menu.osk.generation;
        }
        break;
    case ACT_OSK_TOGGLE_VKB:
        g_menu.osk_vkb_open = !g_menu.osk_vkb_open;
        break;
    case ACT_OSK_KEY:
        if (param >= 32 && param < 127) g_menu.osk.on_char(static_cast<uint32_t>(param));
        break;
    case ACT_OSK_BACKSPACE:
        g_menu.osk.on_backspace();
        break;
    case ACT_OSK_SHIFT:
        g_menu.vkb_layer = (g_menu.vkb_layer + 1) % 3;
        break;
    case ACT_SOCIAL_SUBTAB:
        g_menu.social_subtab = std::clamp(param, 0, 1);
        g_menu.social_scroll = 0;
        acv::social_request_presence_now();
        break;
    case ACT_SOCIAL_ADD_FRIEND:
        open_text_modal_locked(ModalKind::AddFriend, "");
        break;
    case ACT_SOCIAL_SELECT_PILOT:
        if (param >= 0 && static_cast<size_t>(param) < g_menu.social_visible_list.size()) {
            g_menu.social_focus_pilot = g_menu.social_visible_list[static_cast<size_t>(param)];
        }
        break;
    case ACT_SOCIAL_INVITE_ROW:
        if (param >= 0 && static_cast<size_t>(param) < g_menu.social_visible_list.size()) {
            const std::string target = g_menu.social_visible_list[static_cast<size_t>(param)];
            std::string err;
            if (acv::social_send_invite(target, g_menu.social_invite_room_id, &err)) {
                g_menu.social_invite_sent = true;
                set_status_locked("Sending room invite to " + target + "...");
            } else {
                set_status_locked(err, true);
            }
        }
        break;
    case ACT_SOCIAL_SCROLL:
        g_menu.social_scroll = std::max(0, g_menu.social_scroll + (param < 0 ? -1 : 1));
        break;
    case ACT_SOCIAL_CARD_TOGGLE_FRIEND:
        if (!g_menu.social_focus_pilot.empty()) {
            if (acv::social_is_friend(g_menu.social_focus_pilot)) {
                acv::social_remove_friend(g_menu.social_focus_pilot);
                set_status_locked("Removed '" + g_menu.social_focus_pilot + "' from friends");
            } else {
                std::string err;
                if (acv::social_add_friend(g_menu.social_focus_pilot, &err)) {
                    acv::social_request_presence_now();
                    set_status_locked("Added '" + g_menu.social_focus_pilot + "' to friends");
                } else {
                    set_status_locked(err, true);
                }
            }
        }
        break;
    case ACT_SOCIAL_CARD_INVITE:
        if (!g_menu.social_focus_pilot.empty()) {
            std::string err;
            if (acv::social_send_invite(g_menu.social_focus_pilot, g_menu.social_invite_room_id, &err)) {
                g_menu.social_invite_sent = true;
                set_status_locked("Sending room invite to " + g_menu.social_focus_pilot + "...");
            } else {
                set_status_locked(err, true);
            }
        }
        break;
    case ACT_SOCIAL_CARD_TOGGLE_BLOCK:
        if (!g_menu.social_focus_pilot.empty()) {
            if (acv::social_is_blocked(g_menu.social_focus_pilot)) {
                acv::social_unblock_pilot(g_menu.social_focus_pilot);
                set_status_locked("Unblocked '" + g_menu.social_focus_pilot + "'");
            } else {
                std::string err;
                if (acv::social_block_pilot(g_menu.social_focus_pilot, &err)) {
                    set_status_locked("Blocked '" + g_menu.social_focus_pilot + "'");
                } else {
                    set_status_locked(err, true);
                }
            }
        }
        break;
    case ACT_SOCIAL_CARD_CLOSE:
        if (acv::social_has_active_gui() && !g_menu.social_invite_mode) {
            g_menu.social_focus_pilot.clear();
            if (resume_req) *resume_req = true;
        } else {
            g_menu.social_focus_pilot.clear();
        }
        break;
    case ACT_SOCIAL_ROOM_MEMBER:
        if (param >= 0 && static_cast<size_t>(param) < g_menu.social_room_members.size()) {
            g_menu.social_focus_pilot = g_menu.social_room_members[static_cast<size_t>(param)];
        }
        break;
    case ACT_SOCIAL_COPY_ROOM: {
        auto snap = acv::social_get_snapshot();
        if (!snap.room.in_room) {
            set_status_locked("Join or create a Free Battle room first to copy room details", true);
            break;
        }
        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        const std::string host = ep.host.empty() ? std::string("v.overed.link") : ep.host;
        const int port = ep.port > 0 ? ep.port : 31313;
        std::string txt = acv::social_format_room_share_text(
            snap.room, snap.self_online_id.empty() ? effective_pilot_name(g_menu.cfg) : snap.self_online_id,
            host, port);
        bool copied = false;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            copied = acv::input_set_clipboard_text(txt.c_str());
        }
        if (copied) {
            set_status_locked("Copied room details: " + txt);
        } else {
            set_status_locked("Clipboard copy unavailable - share manually: " + txt, true);
        }
        break;
    }
    case ACT_SOCIAL_JOIN_INVITE: {
        if (param >= 0 && static_cast<size_t>(param) < g_menu.social_invites_cache.size()) {
            const auto inv = g_menu.social_invites_cache[static_cast<size_t>(param)];
            std::string err;
            if (acv::social_join_invite(static_cast<size_t>(param), &err)) {
                set_status_locked("Joining " + inv.from_name + "'s Room #" + std::to_string(inv.room_id) + "...");
                g_menu.confirm_quit_until_ms = 0;
                g_menu.confirm_restart_until_ms = 0;
                if (resume_req) *resume_req = true;
            } else {
                set_status_locked(err.empty() ? "Could not join room right now" : err, true);
            }
        }
        break;
    }
    case ACT_SOCIAL_VIEW_INVITE:
        if (param >= 0 && static_cast<size_t>(param) < g_menu.social_invites_cache.size()) {
            g_menu.social_focus_pilot = g_menu.social_invites_cache[static_cast<size_t>(param)].from_name;
        }
        break;
    case ACT_SOCIAL_DISMISS_INVITE:
        if (param >= 0) {
            acv::social_dismiss_invite(static_cast<size_t>(param));
            set_status_locked("Dismissed invite");
        }
        break;
    case ACT_SOCIAL_ACCEPT_FRIEND_REQ:
        if (param >= 0 && static_cast<size_t>(param) < g_menu.social_friend_reqs_cache.size()) {
            const std::string pilot = g_menu.social_friend_reqs_cache[static_cast<size_t>(param)];
            std::string err;
            if (acv::social_accept_friend_request(pilot, &err)) {
                acv::social_request_presence_now();
                set_status_locked("Accepted friend request from '" + pilot + "'");
            } else {
                set_status_locked(err, true);
            }
        }
        break;
    case ACT_SOCIAL_DECLINE_FRIEND_REQ:
        if (param >= 0 && static_cast<size_t>(param) < g_menu.social_friend_reqs_cache.size()) {
            const std::string pilot = g_menu.social_friend_reqs_cache[static_cast<size_t>(param)];
            acv::social_decline_friend_request(pilot);
            set_status_locked("Declined friend request from '" + pilot + "'");
        }
        break;
    case ACT_SOCIAL_REFRESH:
        acv::social_request_presence_now();
        start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
        set_status_locked("Refreshing live presence & global pilot radar...");
        break;
    default:
        break;
    }
}

bool point_in(const HitRect& r, float px, float py)
{
    return px >= r.x && px <= (r.x + r.w) && py >= r.y && py <= (r.y + r.h);
}

void apply_menu_nav_locked(uint32_t triggered, int *osk_finish_req = nullptr,
                           uint64_t *osk_finish_gen = nullptr, bool *resume_req = nullptr,
                           bool allow_blade_transition = true)
{
    if (triggered == acv::kMenuPadNone) return;
    if (g_menu.mode == Mode::InGameHidden) return;

    /* Inside text modals or OSK, X (StepBack) acts as quick Backspace on gamepad. */
    if (triggered & acv::kMenuPadStepBack) {
        if (g_menu.mode == Mode::InGameOsk) {
            execute_action_locked(ACT_OSK_BACKSPACE, 0, osk_finish_req, osk_finish_gen, nullptr);
            return;
        }
        if (g_menu.modal != ModalKind::None && !is_confirm_modal(g_menu.modal)) {
            execute_action_locked(ACT_MODAL_BACKSPACE, 0);
            return;
        }
    }

    if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None &&
        (g_menu.nav.focused_zone() == acv::kNavZoneContent ||
         g_menu.nav.focused_zone() == acv::kNavZoneTopTabs))
    {
        g_menu.remembered_action[g_menu.blade] = g_menu.nav.focused_action();
        g_menu.remembered_param[g_menu.blade] = g_menu.nav.focused_param();
        g_menu.remembered_zone[g_menu.blade] = g_menu.nav.focused_zone();
    }
    const acv::MenuNavCommand cmd =
        g_menu.nav.handle_input(triggered, g_menu.focus_items, allow_blade_transition);
    switch (cmd.kind) {
    case acv::MenuNavCmdKind::None:
        break;
    case acv::MenuNavCmdKind::FocusChanged:
        if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None &&
            cmd.action == ACT_BLADE && g_menu.nav.focused_zone() == acv::kNavZoneBlades)
        {
            execute_action_locked(ACT_BLADE, g_menu.blade < 2 && cmd.param >= 2 &&
                                                     (triggered & (acv::kMenuPadLeft | acv::kMenuPadRight))
                                                 ? g_menu.last_right_blade
                                                 : cmd.param);
            break;
        }
        if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None &&
            cmd.action == ACT_SETTINGS_TAB && g_menu.nav.focused_zone() == acv::kNavZoneTopTabs)
        {
            execute_action_locked(ACT_SETTINGS_TAB, cmd.param);
            break;
        }
        if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None &&
            cmd.action == ACT_TAB && g_menu.nav.focused_zone() == acv::kNavZoneLeftRail) {
            const Tab next_tab = static_cast<Tab>(std::clamp(cmd.param, 0, 4));
            if (next_tab != g_menu.tab) {
                g_menu.tab = next_tab;
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.nav.focus_target(g_menu.blade == 3 ? ACT_SETTINGS_TAB : ACT_LAUNCH,
                                        g_menu.blade == 3 ? g_menu.settings_tab : 0);
            }
        } else if (g_menu.mode == Mode::InGameOverlay && g_menu.modal == ModalKind::None &&
                   cmd.action == ACT_OVERLAY_PAGE &&
                   g_menu.nav.focused_zone() == acv::kNavZoneTopTabs) {
            const int next_page = std::clamp(cmd.param, 0, acv::kOverlayPageCount - 1);
            if (next_page != g_menu.overlay_page) {
                g_menu.overlay_page = next_page;
                if (g_menu.overlay_page == acv::kOverlayPageOnline) {
                    acv::social_request_presence_now();
                    start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
                }
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.nav.focus_target(ACT_OVERLAY_PAGE, g_menu.overlay_page, acv::kNavZoneTopTabs);
            }
        }
        break;
    case acv::MenuNavCmdKind::Activate: {
        const bool is_osk_act = (cmd.action == ACT_OSK_OK || cmd.action == ACT_OSK_PASTE ||
                                 cmd.action == ACT_OSK_CLEAR || cmd.action == ACT_OSK_CANCEL ||
                                 cmd.action == ACT_OSK_TOGGLE_VKB || cmd.action == ACT_OSK_KEY ||
                                 cmd.action == ACT_OSK_BACKSPACE || cmd.action == ACT_OSK_SHIFT);
        const bool is_modal_act = is_modal_action_id(cmd.action);
        if (g_menu.mode == Mode::InGameOsk) {
            if (is_osk_act) {
                execute_action_locked(cmd.action, cmd.param, osk_finish_req, osk_finish_gen, nullptr);
            }
        } else if (g_menu.modal != ModalKind::None) {
            if (action_allowed_for_modal(g_menu.modal, cmd.action)) {
                const ModalKind prev_modal = g_menu.modal;
                execute_action_locked(cmd.action, cmd.param, nullptr, nullptr, resume_req);
                if (g_menu.modal != prev_modal) {
                    if (g_menu.modal == ModalKind::None) {
                        restore_focus_after_modal_locked(true);
                    } else {
                        clear_nav_targets_locked(true);
                    }
                }
            }
        } else if (!is_osk_act && !is_modal_act) {
            /* Pressing A on an active sidebar / overlay tab steps straight into its content pane. */
            if (g_menu.mode == Mode::PrebootMenu && cmd.action == ACT_TAB &&
                g_menu.nav.focused_zone() == acv::kNavZoneLeftRail) {
                const Tab target_tab = static_cast<Tab>(std::clamp(cmd.param, 0, 4));
                if (target_tab == g_menu.tab) {
                    g_menu.nav.focus_first_in_zone(acv::kNavZoneContent, g_menu.focus_items);
                } else {
                    g_menu.tab = target_tab;
                    g_menu.nav.focus_target(g_menu.blade == 3 ? ACT_SETTINGS_TAB : ACT_LAUNCH,
                                            g_menu.blade == 3 ? g_menu.settings_tab : 0);
                }
                break;
            }
            if (g_menu.mode == Mode::InGameOverlay && cmd.action == ACT_OVERLAY_PAGE &&
                g_menu.nav.focused_zone() == acv::kNavZoneTopTabs) {
                const int target_page = std::clamp(cmd.param, 0, acv::kOverlayPageCount - 1);
                if (target_page == g_menu.overlay_page) {
                    g_menu.nav.focus_first_in_zone(acv::kNavZoneContent, g_menu.focus_items);
                } else {
                    g_menu.overlay_page = target_page;
                    if (g_menu.overlay_page == acv::kOverlayPageOnline) {
                        acv::social_request_presence_now();
                        start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
                    }
                    g_menu.nav.focus_target(ACT_OVERLAY_PAGE, g_menu.overlay_page, acv::kNavZoneTopTabs);
                }
                break;
            }
            const ModalKind prev_modal = g_menu.modal;
            const Tab prev_tab = g_menu.tab;
            const int prev_page = g_menu.overlay_page;
            execute_action_locked(cmd.action, cmd.param, nullptr, nullptr, resume_req);
            if (g_menu.modal != prev_modal) {
                clear_nav_targets_locked(true);
            } else if (g_menu.tab != prev_tab) {
                clear_nav_targets_locked(true);
                if (g_menu.tab == Tab::AimReticle) {
                    g_menu.nav.focus_target(ACT_TOGGLE_MOUSE_AIM_MODE, +1);
                } else {
                    g_menu.nav.focus_target(g_menu.blade == 3 ? ACT_SETTINGS_TAB : ACT_LAUNCH,
                                            g_menu.blade == 3 ? g_menu.settings_tab : 0);
                }
            } else if (g_menu.overlay_page != prev_page) {
                clear_nav_targets_locked(true);
                focus_default_for_overlay_page_locked();
            }
        }
        break;
    }
    case acv::MenuNavCmdKind::PrevTab:
    case acv::MenuNavCmdKind::NextTab: {
        const int tab_dir = (cmd.kind == acv::MenuNavCmdKind::NextTab) ? +1 : -1;
        if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None) {
            if (g_menu.preboot_screen == PrebootScreen::Options) {
                g_menu.settings_tab = (g_menu.settings_tab + 5 + tab_dir) % 5;
                g_menu.nav.focus_target(ACT_SETTINGS_TAB, g_menu.settings_tab, acv::kNavZoneTopTabs);
            } else if (g_menu.preboot_screen == PrebootScreen::Friends) {
                g_menu.social_subtab = (g_menu.social_subtab + 1) % 2;
                g_menu.social_scroll = 0;
                g_menu.nav.focus_target(ACT_SOCIAL_SUBTAB, g_menu.social_subtab, acv::kNavZoneContent);
            } else if (g_menu.preboot_screen == PrebootScreen::PlaySelect) {
                /* Cycle across Workshop Zones: 0 = Account Save, 1 = Local Saves, 2 = Launch, 3 = Utility Row */
                const int fa = g_menu.nav.focused_action();
                const int fp = g_menu.nav.focused_param();
                int cur_z = 2;
                if ((fa == ACT_SELECT_PROFILE && fp < 0) || fa == ACT_RPCN_LOGOUT ||
                    fa == ACT_RPCN_TEST_LOGIN || fa == ACT_OPEN_RPCN_AUTH) {
                    cur_z = 0;
                } else if ((fa == ACT_SELECT_PROFILE && fp >= 0) || fa == ACT_NEW_PROFILE ||
                           fa == ACT_NEW_PVP_PROFILE || (fa == ACT_CLONE_PROFILE && fp == 0)) {
                    cur_z = 1;
                } else if (fa == ACT_PREBOOT_SCREEN) {
                    cur_z = 3;
                }
                const int next_z = (cur_z + 4 + tab_dir) % 4;
                const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
                int sel_local = indep_idxs.empty() ? -1 : indep_idxs.front();
                for (int idx : indep_idxs) {
                    if (g_menu.cfg.profiles[static_cast<size_t>(idx)].id == g_menu.cfg.active_profile) {
                        sel_local = idx;
                        break;
                    }
                }
                const bool is_vd = (g_menu.selected_title == overed::TitleId::Acvd);
                if (next_z == 0) {
                    if (g_menu.cfg.rpcn_verified && !g_menu.rpcn_switch_account)
                        g_menu.nav.focus_target(ACT_SELECT_PROFILE, -1, acv::kNavZoneContent);
                    else
                        g_menu.nav.focus_target(ACT_OPEN_RPCN_AUTH, 0, acv::kNavZoneContent);
                } else if (next_z == 1) {
                    if (sel_local >= 0) g_menu.nav.focus_target(ACT_SELECT_PROFILE, sel_local, acv::kNavZoneContent);
                    else g_menu.nav.focus_target(ACT_NEW_PROFILE, 1, acv::kNavZoneContent);
                } else if (next_z == 2) {
                    if (g_menu.workshop_world_selected && g_menu.cfg.rpcn_verified) {
                        g_menu.nav.focus_target(ACT_PLAY_OVERED, is_vd ? 1 : 0, acv::kNavZoneContent);
                    } else if (g_menu.cfg.rpcn_verified && g_menu.indep_net_choice == 0 &&
                               g_menu.cfg.active_server_idx != 0) {
                        g_menu.nav.focus_target(ACT_PLAY_FREE_BATTLE, 0, acv::kNavZoneContent);
                    } else {
                        g_menu.nav.focus_target(ACT_PLAY_INDEP_SAVE, sel_local, acv::kNavZoneContent);
                    }
                } else {
                    g_menu.nav.focus_target(ACT_PREBOOT_SCREEN, static_cast<int>(PrebootScreen::Friends), acv::kNavZoneContent);
                }
            }
        } else if (g_menu.mode == Mode::InGameOverlay && g_menu.modal == ModalKind::None) {
            g_menu.overlay_page = (g_menu.overlay_page + acv::kOverlayPageCount + tab_dir) % acv::kOverlayPageCount;
            if (g_menu.overlay_page == acv::kOverlayPageOnline) {
                acv::social_request_presence_now();
                start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            }
            clear_nav_targets_locked(true);
            focus_default_for_overlay_page_locked();
        }
        break;
    }
    case acv::MenuNavCmdKind::Cancel:
        if (g_menu.mode == Mode::InGameOsk) {
            execute_action_locked(ACT_OSK_CANCEL, 0, osk_finish_req, osk_finish_gen, nullptr);
        } else if (g_menu.modal != ModalKind::None) {
            execute_action_locked(ACT_MODAL_CANCEL, 0);
            restore_focus_after_modal_locked(true);
        } else if (g_menu.mode == Mode::InGameOverlay) {
            execute_action_locked(ACT_INGAME_RESUME, 0, nullptr, nullptr, resume_req);
        } else if (g_menu.mode == Mode::PrebootMenu) {
            if (g_menu.preboot_screen == PrebootScreen::Options ||
                g_menu.preboot_screen == PrebootScreen::News ||
                g_menu.preboot_screen == PrebootScreen::Friends ||
                g_menu.preboot_screen == PrebootScreen::SaveManager ||
                g_menu.preboot_screen == PrebootScreen::InlineSetup) {
                if (g_menu.preboot_screen == PrebootScreen::InlineSetup && g_menu.setup_app &&
                    g_menu.setup_app->worker_running.load()) {
                    execute_action_locked(ACT_SETUP_CANCEL_BUILD, 0);
                } else {
                    execute_action_locked(ACT_PREBOOT_SCREEN, static_cast<int>(g_menu.preboot_prev_screen));
                }
            } else if (g_menu.preboot_screen == PrebootScreen::PlaySelect) {
                execute_action_locked(ACT_PREBOOT_SCREEN, static_cast<int>(PrebootScreen::GameHub));
            } else {
                g_menu.nav.focus_target(ACT_QUIT, 0, acv::kNavZoneBottomBar);
                g_menu.nav.set_pad_focus_active(true);
            }
        }
        break;
    case acv::MenuNavCmdKind::Start:
        if (g_menu.mode == Mode::InGameOsk) {
            execute_action_locked(ACT_OSK_OK, 0, osk_finish_req, osk_finish_gen, nullptr);
        } else if (g_menu.modal != ModalKind::None) {
            if (is_confirm_modal(g_menu.modal)) {
                /* Never confirm deletion or bypass save warning on a stray Start press. */
                break;
            }
            const ModalKind prev_modal = g_menu.modal;
            execute_action_locked(ACT_MODAL_OK, 0);
            if (g_menu.modal != prev_modal) {
                restore_focus_after_modal_locked(true);
            }
        } else if (g_menu.mode == Mode::PrebootMenu) {
            if (g_menu.preboot_screen == PrebootScreen::GameHub) {
                const int hub_param = (g_menu.nav.focused_action() == ACT_HUB_SELECT_GAME)
                                          ? g_menu.nav.focused_param()
                                          : 0;
                execute_action_locked(ACT_HUB_SELECT_GAME, hub_param);
            } else if (g_menu.preboot_screen == PrebootScreen::PlaySelect) {
                const ModalKind prev_modal = g_menu.modal;
                const int fa = g_menu.nav.focused_action();
                const int fp = g_menu.nav.focused_param();
                const bool world_allowed = overed::title_descriptor(g_menu.selected_title).world_enabled;
                const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
                int sel_local = indep_idxs.empty() ? -1 : indep_idxs.front();
                for (int idx : indep_idxs) {
                    if (g_menu.cfg.profiles[static_cast<size_t>(idx)].id == g_menu.cfg.active_profile) {
                        sel_local = idx;
                        break;
                    }
                }
                if (fa == ACT_PLAY_INDEP_SAVE) {
                    execute_action_locked(ACT_PLAY_INDEP_SAVE, fp);
                } else if (fa == ACT_PLAY_FREE_BATTLE) {
                    execute_action_locked(ACT_PLAY_FREE_BATTLE, 0);
                } else if (fa == ACT_PLAY_OVERED && world_allowed) {
                    execute_action_locked(ACT_PLAY_OVERED, fp);
                } else if (g_menu.workshop_world_selected && world_allowed && g_menu.cfg.rpcn_verified) {
                    execute_action_locked(ACT_PLAY_OVERED, 0);
                } else if (g_menu.cfg.rpcn_verified && g_menu.indep_net_choice == 0 &&
                           g_menu.cfg.active_server_idx != 0) {
                    execute_action_locked(ACT_PLAY_FREE_BATTLE, 0);
                } else {
                    execute_action_locked(ACT_PLAY_INDEP_SAVE, sel_local);
                }
                if (g_menu.modal != prev_modal) {
                    clear_nav_targets_locked(true);
                }
            }
        } else if (g_menu.mode == Mode::InGameOverlay) {
            execute_action_locked(ACT_INGAME_RESUME, 0, nullptr, nullptr, resume_req);
        }
        break;
    }
}

/* ---------------------------------------------------------------------------
 * Window-thread input callback (s_overlay.wndproc)
 * -----------------------------------------------------------------------*/
int overlay_wndproc(void* /*user*/, void* hwnd, unsigned msg,
                    unsigned long long wp, long long lp, long long* result)
{
    acv::input_note_window_thread();
    if (result) *result = 0;

    /* Install & maintain the ACV orange chevron/caret hardware mouse cursor on the window thread. */
    if (acv::input_apply_custom_cursor(hwnd, msg, lp, result)) {
        return 1;
    }

    /* Track window focus for Mute Audio on Unfocus (lock-free, never consumes the message). */
    if (msg == kMsgSetFocus) {
        g_menu.window_focused.store(1, std::memory_order_release);
        cellAudioSetHostMute(0);
    } else if (msg == kMsgKillFocus) {
        g_menu.window_focused.store(0, std::memory_order_release);
        cellAudioSetHostMute(g_menu.mute_unfocused_fast.load(std::memory_order_acquire) ? 1 : 0);
    } else if (msg == kMsgActivateApp) {
        const int focused = (wp != 0) ? 1 : 0;
        g_menu.window_focused.store(focused, std::memory_order_release);
        cellAudioSetHostMute((!focused && g_menu.mute_unfocused_fast.load(std::memory_order_acquire)) ? 1 : 0);
    }

    if (msg == kMsgClose) {
        acv::shader_prework_skip();
        bool cancel_osk = false;
        uint64_t cancel_gen = 0;
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            if (g_menu.mode == Mode::PrebootMenu) {
                g_menu.quit_requested = true;
                g_menu.cv.notify_all();
            } else if (g_menu.osk.active) {
                cancel_osk = true;
                cancel_gen = g_menu.osk.generation;
            }
        }
        if (cancel_osk) {
            finish_osk_from_ui_unlocked(false, cancel_gen, hwnd);
        }
        acv::social_finish_active_gui(false);
        acv::input_set_overlay_visible(true, hwnd);
        return 0; /* let backend close the window */
    }

    if (msg == kMsgKeyDown && wp == kVkEscape &&
        acv::shader_prework_status(nullptr, nullptr, 0)) {
        acv::shader_prework_skip();
        return 1;
    }

    /* ESC (primary), L3+R3 synthetic chord, or F1 (fallback) toggles the in-game settings overlay
     * when gameplay is running. In PrebootMenu / InGameOsk, ESC falls through to cancel/quit. */
    if (msg == kMsgKeyDown && (wp == kVkEscape || wp == kVkF1) && !(lp & (1LL << 30))) {
        std::lock_guard<std::mutex> life_lk(g_menu.osk_lifecycle_mtx);
        int toggled_to = -1; /* 1 = shown, 0 = hidden, -1 = not in-game */
        bool consume = false;
        bool invite_sent = false;
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            if (g_menu.mode == Mode::InGameOsk) {
                /* Let ESC cancel OSK below; ignore F1/L3+R3 while OSK is active. */
                if (wp == kVkF1) return 1;
            } else if (g_menu.mode == Mode::InGameOverlay && g_menu.modal != ModalKind::None) {
                /* Close active in-game modal (e.g. Add Friend / Rebind / Scheme) before closing overlay. */
                close_modal_locked();
                restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
                consume = true;
            } else if (g_menu.mode == Mode::InGameHidden) {
                g_menu.mode = Mode::InGameOverlay;
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.nav.reset(wp == kVkF1);
                focus_default_for_overlay_page_locked();
                if (g_menu.overlay_page == acv::kOverlayPageOnline) {
                    acv::social_request_presence_now();
                    start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
                }
                g_menu.pad_repeater.arm_suppress_on_next_poll();
                g_menu.visible_fast.store(1, std::memory_order_release);
                toggled_to = 1;
                consume = true;
            } else if (g_menu.mode == Mode::InGameOverlay) {
                g_menu.mode = Mode::InGameHidden;
                invite_sent = g_menu.social_invite_sent;
                g_menu.social_invite_mode = false;
                g_menu.social_invite_sent = false;
                g_menu.social_invite_room_id = 0;
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.visible_fast.store(0, std::memory_order_release);
                toggled_to = 0;
                consume = true;
            }
        }
        if (toggled_to == 1) {
            g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
            acv::input_set_overlay_visible(true, hwnd);
            rsx_d3d12_overlay_repaint(1);
            rsx_d3d12_overlay_wake();
        } else if (toggled_to == 0) {
            acv::social_finish_active_gui(invite_sent);
            g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
            acv::input_set_overlay_visible(false, hwnd);
            rsx_d3d12_overlay_repaint(0);
        }
        if (consume) return 1;
    }

    /* F12 built-in PNG screenshot capture (works in Hub, Overlay, and live gameplay) */
    if (msg == kMsgKeyDown && wp == kVkF12 && !(lp & (1LL << 30))) {
        trigger_f12_screenshot();
        return 1;
    }

    /* Fast path when hidden in-game: route mouse-look / capture / mouse buttons to ACV input */
    if (!g_menu.visible_fast.load(std::memory_order_acquire)) {
        return acv::input_handle_window_msg(hwnd, msg, wp, lp);
    }

    /* Ignore non-input window notifications (e.g. WM_CAPTURECHANGED, WM_WINDOWPOSCHANGED,
     * WM_SIZE, WM_PAINT) without acquiring g_menu.mtx so synchronous Win32 notifications
     * dispatched while an overlay action holds g_menu.mtx (e.g. input_apply_config ->
     * ReleaseCapture) can never re-enter and deadlock on Windows. */
    switch (msg) {
    case kMsgMouseMove:
    case kMsgLButtonDown:
    case kMsgLButtonUp:
    case kMsgRButtonDown:
    case kMsgRButtonUp:
    case kMsgMButtonDown:
    case kMsgMButtonUp:
    case kMsgXButtonDown:
    case kMsgMouseWheel:
    case kMsgChar:
    case kMsgKeyDown:
    case kMsgKeyUp:
        break;
    default:
        return 0;
    }

    bool need_restart = false;
    bool restart_clear_pad_keys = false;
    bool resume_overlay_req = false;
    std::string restart_savedata_dir;
    std::string open_url_req;
    int osk_finish_req = 0; /* +1 = confirm, -1 = cancel */
    uint64_t osk_finish_gen = 0;
    int consumed = 1;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode == Mode::InGameHidden) return 0;

        auto scale_mouse_to_drawable = [&](float raw_x, float raw_y, float* out_x, float* out_y) {
            unsigned lw = 0, lh = 0;
            if (acv::input_query_window_size(hwnd, &lw, &lh) && lw > 0 && lh > 0 &&
                g_menu.last_win_w > 0 && g_menu.last_win_h > 0) {
                *out_x = raw_x * (static_cast<float>(g_menu.last_win_w) / static_cast<float>(lw));
                *out_y = raw_y * (static_cast<float>(g_menu.last_win_h) / static_cast<float>(lh));
            } else {
                *out_x = raw_x;
                *out_y = raw_y;
            }
        };

        if (msg == kMsgMouseMove) {
            const float rx = static_cast<float>(static_cast<int16_t>(lp & 0xFFFF));
            const float ry = static_cast<float>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
            float nx = rx, ny = ry;
            scale_mouse_to_drawable(rx, ry, &nx, &ny);
            if (std::fabs(nx - g_menu.mouse_x) >= 2.0f || std::fabs(ny - g_menu.mouse_y) >= 2.0f) {
                g_menu.nav.set_pad_focus_active(false);
            }
            g_menu.mouse_x = nx;
            g_menu.mouse_y = ny;
            return 1;
        }
        if (msg == kMsgLButtonDown) {
            const float rx = static_cast<float>(static_cast<int16_t>(lp & 0xFFFF));
            const float ry = static_cast<float>(static_cast<int16_t>((lp >> 16) & 0xFFFF));
            float mx = rx, my = ry;
            scale_mouse_to_drawable(rx, ry, &mx, &my);
            g_menu.mouse_x = mx;
            g_menu.mouse_y = my;
            g_menu.nav.set_pad_focus_active(false);
            /* Search back-to-front so modals override underlying controls; restrict actions to current mode. */
            for (int i = static_cast<int>(g_menu.hits.size()) - 1; i >= 0; --i) {
                const auto& h = g_menu.hits[static_cast<size_t>(i)];
                if (point_in(h, mx, my)) {
                    const bool is_osk_act = (h.action == ACT_OSK_OK || h.action == ACT_OSK_PASTE ||
                                             h.action == ACT_OSK_CLEAR || h.action == ACT_OSK_CANCEL ||
                                             h.action == ACT_OSK_TOGGLE_VKB || h.action == ACT_OSK_KEY ||
                                             h.action == ACT_OSK_BACKSPACE || h.action == ACT_OSK_SHIFT);
                    const bool is_modal_act = is_modal_action_id(h.action);
                    if (g_menu.mode == Mode::InGameOsk) {
                        if (is_osk_act) execute_action_locked(h.action, h.param, &osk_finish_req, &osk_finish_gen, nullptr);
                    } else if (g_menu.modal != ModalKind::None) {
                        if (action_allowed_for_modal(g_menu.modal, h.action)) {
                            const ModalKind prev_modal = g_menu.modal;
                            execute_action_locked(h.action, h.param, nullptr, nullptr, &resume_overlay_req);
                            if (g_menu.modal != prev_modal) {
                                if (g_menu.modal == ModalKind::None) {
                                    restore_focus_after_modal_locked(false);
                                } else {
                                    clear_nav_targets_locked(false);
                                }
                            }
                        }
                    } else if (!is_osk_act && !is_modal_act) {
                        const ModalKind prev_modal = g_menu.modal;
                        const Tab prev_tab = g_menu.tab;
                        const int prev_page = g_menu.overlay_page;
                        if (h.action != ACT_NONE) {
                            g_menu.nav.focus_target(h.action, h.param < 0 ? +1 : h.param);
                        }
                        execute_action_locked(h.action, h.param, nullptr, nullptr, &resume_overlay_req);
                        if (g_menu.modal != prev_modal) {
                            clear_nav_targets_locked(false);
                        } else if (g_menu.tab != prev_tab) {
                            clear_nav_targets_locked(false);
                            g_menu.nav.focus_target(g_menu.blade == 3 ? ACT_SETTINGS_TAB : ACT_LAUNCH,
                                                    g_menu.blade == 3 ? g_menu.settings_tab : 0);
                        } else if (g_menu.overlay_page != prev_page) {
                            clear_nav_targets_locked(false);
                            g_menu.nav.focus_target(ACT_OVERLAY_PAGE, g_menu.overlay_page, acv::kNavZoneTopTabs);
                        }
                    }
                    break;
                }
            }
            need_restart = g_menu.restart_requested;
            if (need_restart) {
                restart_savedata_dir = g_menu.cfg.default_savedata_dir;
                restart_clear_pad_keys = !g_menu.cfg.user_pad_keys_override;
            }
        } else if (msg == kMsgRButtonDown || msg == kMsgMButtonDown || msg == kMsgXButtonDown) {
            if (g_menu.modal == ModalKind::RebindKey &&
                g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount) {
                const std::string tok = acv::vk_or_mouse_to_pad_key_name(msg, wp);
                if (!tok.empty()) {
                    apply_kbm_rebind_locked(g_menu.rebind_action_idx, tok);
                    close_modal_locked();
                    restore_focus_after_modal_locked(false);
                }
            }
            return 1;
        } else if (msg == kMsgLButtonUp || msg == kMsgRButtonUp || msg == kMsgMButtonUp) {
            return 1;
        } else if (msg == kMsgMouseWheel) {
            int16_t delta = static_cast<int16_t>((wp >> 16) & 0xFFFF);
            if (g_menu.modal == ModalKind::RebindKey &&
                g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount &&
                delta != 0) {
                apply_kbm_rebind_locked(g_menu.rebind_action_idx, delta > 0 ? "wheelup" : "wheeldown");
                close_modal_locked();
                restore_focus_after_modal_locked(false);
                return 1;
            }
            if (g_menu.modal == ModalKind::BackupsRestore) {
                const int max_s = std::max(0, static_cast<int>(g_menu.restore_backups.size()) - 5);
                g_menu.restore_backups_scroll = std::clamp(g_menu.restore_backups_scroll + (delta < 0 ? 1 : -1), 0, max_s);
            } else if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None)
            {
                if (g_menu.preboot_screen == PrebootScreen::PlaySelect) {
                    const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
                    const float content_h = static_cast<float>(std::max<size_t>(1, indep_idxs.size())) * 62.0f + 6.0f;
                    const float max_s = std::max(0.0f, content_h - 142.0f);
                    g_menu.indep_save_scroll_target = std::clamp(
                        g_menu.indep_save_scroll_target + (delta < 0 ? 62.0f : -62.0f), 0.0f, max_s);
                } else if (g_menu.preboot_screen == PrebootScreen::InlineSetup) {
                    g_menu.setup_log_scroll = std::max(0, g_menu.setup_log_scroll + (delta < 0 ? -3 : 3));
                } else if (g_menu.preboot_screen == PrebootScreen::SaveManager ||
                           (g_menu.preboot_screen == PrebootScreen::Options && g_menu.settings_tab == 3)) {
                    int max_scroll = std::max(0, static_cast<int>(g_menu.cfg.profiles.size()) - 6);
                    if (delta < 0) g_menu.profile_scroll = std::min(max_scroll, g_menu.profile_scroll + 1);
                    else if (delta > 0) g_menu.profile_scroll = std::max(0, g_menu.profile_scroll - 1);
                } else if (g_menu.preboot_screen == PrebootScreen::Options && g_menu.settings_tab == 1 &&
                           g_menu.controls_subtab > 0) {
                    const int total = (g_menu.controls_subtab == 2) ? acv::kGamepadActionCount : acv::kRemapActionCount;
                    g_menu.controls_scroll = std::clamp(g_menu.controls_scroll + (delta < 0 ? 1 : -1), 0,
                                                        std::max(0, total - 8));
                } else if (g_menu.preboot_screen == PrebootScreen::Friends) {
                    const int vis_rows = std::max(1, 5 - (!g_menu.social_invites_cache.empty() ? 1 : 0) -
                                                         (!g_menu.social_friend_reqs_cache.empty() ? 1 : 0));
                    int max_scroll = std::max(0, static_cast<int>(g_menu.social_visible_list.size()) - vis_rows);
                    if (delta < 0) g_menu.social_scroll = std::min(max_scroll, g_menu.social_scroll + 1);
                    else if (delta > 0) g_menu.social_scroll = std::max(0, g_menu.social_scroll - 1);
                }
            }
            else if (g_menu.mode == Mode::InGameOverlay && g_menu.overlay_page == acv::kOverlayPageOnline &&
                     g_menu.modal == ModalKind::None)
            {
                const int vis_rows = std::max(1, 5 - (!g_menu.social_invites_cache.empty() ? 1 : 0) -
                                                     (!g_menu.social_friend_reqs_cache.empty() ? 1 : 0));
                int max_scroll = std::max(0, static_cast<int>(g_menu.social_visible_list.size()) - vis_rows);
                if (delta < 0) g_menu.social_scroll = std::min(max_scroll, g_menu.social_scroll + 1);
                else if (delta > 0) g_menu.social_scroll = std::max(0, g_menu.social_scroll - 1);
            }
        } else if (msg == kMsgChar) {
            if (!acv::input_ctrl_held()) {
                unsigned ch = static_cast<unsigned>(wp);
                if (g_menu.mode == Mode::InGameOsk) {
                    if (ch >= 32) g_menu.osk.on_char(static_cast<uint32_t>(wp));
                } else if (g_menu.modal != ModalKind::None && !is_confirm_modal(g_menu.modal)) {
                    push_modal_char_locked(ch);
                }
            }
        } else if (msg == kMsgKeyDown) {
            const bool ctrl = acv::input_ctrl_held();
            const bool shift = acv::input_shift_held();
            const bool is_paste_key = (ctrl && wp == 0x56u /* 'V' */) || (shift && wp == 0x2Du /* VK_INSERT */);
            const bool is_copy_key  = (ctrl && wp == 0x43u /* 'C' */);
            if (g_menu.mode == Mode::InGameOsk) {
                if (is_paste_key) {
                    paste_clipboard_into_osk_locked();
                } else if (is_copy_key) {
                    std::string text = g_menu.osk.display_text_ascii();
                    ScopedMutexUnlock unlock(g_menu.mtx);
                    acv::input_set_clipboard_text(text.c_str());
                } else if (wp == kVkEscape && !(lp & (1LL << 30)) && g_menu.osk.active) {
                    osk_finish_req = -1;
                    osk_finish_gen = g_menu.osk.generation;
                } else if (wp == kVkReturn && !(lp & (1LL << 30)) && g_menu.osk.active) {
                    osk_finish_req = 1;
                    osk_finish_gen = g_menu.osk.generation;
                } else if (wp == kVkBack) {
                    g_menu.osk.on_backspace();
                } else if (wp == kVkDelete) {
                    g_menu.osk.on_clear();
                }
            } else if (g_menu.modal == ModalKind::RebindKey) {
                    if (wp == kVkEscape) {
                        execute_action_locked(ACT_MODAL_CANCEL, 0);
                        restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
                    } else if (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount) {
                        const std::string tok = acv::vk_or_mouse_to_pad_key_name(msg, wp);
                        if (!tok.empty()) {
                            apply_kbm_rebind_locked(g_menu.rebind_action_idx, tok);
                            close_modal_locked();
                            restore_focus_after_modal_locked(false);
                        } else {
                            g_menu.modal_err = "Key reserved (Esc/F1/F2) or unsupported - try another key";
                        }
                    }
                } else if (g_menu.modal == ModalKind::RebindGamepad) {
                    if (wp == kVkEscape) {
                        execute_action_locked(ACT_MODAL_CANCEL, 0);
                        restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
                    }
            } else if (g_menu.modal != ModalKind::None) {
                if (is_paste_key && !is_confirm_modal(g_menu.modal)) {
                    paste_clipboard_into_modal_locked();
                } else if (is_copy_key && !is_confirm_modal(g_menu.modal) &&
                           g_menu.modal != ModalKind::EditRpcnPass &&
                           g_menu.modal != ModalKind::EditRpcnNewPass) {
                    std::string text = g_menu.modal_input;
                    ScopedMutexUnlock unlock(g_menu.mtx);
                    acv::input_set_clipboard_text(text.c_str());
                } else if (wp == kVkEscape) {
                    execute_action_locked(ACT_MODAL_CANCEL, 0);
                    restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
                } else if (is_confirm_modal(g_menu.modal) && (wp == kVkLeft || wp == kVkRight || wp == kVkUp || wp == kVkDown)) {
                    const uint32_t dir = (wp == kVkLeft) ? acv::kMenuPadLeft
                                       : (wp == kVkRight) ? acv::kMenuPadRight
                                       : (wp == kVkUp) ? acv::kMenuPadUp : acv::kMenuPadDown;
                    apply_menu_nav_locked(dir, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkReturn && (lp & (1u << 30)) == 0) {
                    if (is_confirm_modal(g_menu.modal)) {
                        if (g_menu.nav.pad_focus_active()) {
                            apply_menu_nav_locked(acv::kMenuPadAccept, nullptr, nullptr, &resume_overlay_req);
                        } else if (g_menu.modal == ModalKind::RpcnAuth) {
                            execute_action_locked(ACT_MODAL_OK, 0);
                        }
                        /* Destructive / World sync confirm modals never auto-confirm on stray Enter
                         * when mouse focus is active; use arrows+Enter or click the chosen button. */
                    } else {
                        const ModalKind prev_modal = g_menu.modal;
                        execute_action_locked(ACT_MODAL_OK, 0);
                        if (g_menu.modal != prev_modal) {
                            if (g_menu.modal == ModalKind::None) {
                                restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
                            } else {
                                clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                            }
                        }
                    }
                } else if (wp == kVkBack && !is_confirm_modal(g_menu.modal)) {
                    g_menu.modal_untouched = false;
                    if (ctrl) scrub_string(g_menu.modal_input);
                    else {
                        while (!g_menu.modal_input.empty()) {
                            const unsigned char b = static_cast<unsigned char>(g_menu.modal_input.back());
                            g_menu.modal_input.pop_back();
                            if ((b & 0xC0u) != 0x80u) break;
                        }
                    }
                    g_menu.modal_err.clear();
                } else if (wp == kVkDelete && !is_confirm_modal(g_menu.modal)) {
                    g_menu.modal_input.clear();
                    g_menu.modal_err.clear();
                }
            } else if (g_menu.mode == Mode::PrebootMenu) {
                if (wp == kVkTab) {
                    apply_menu_nav_locked(shift ? acv::kMenuPadPrevTab : acv::kMenuPadNextTab, nullptr,
                                          nullptr, &resume_overlay_req);
                }
                else if (wp == 0x21 || wp == 0x22)
                {
                    apply_menu_nav_locked(wp == 0x21 ? acv::kMenuPadPrevTab : acv::kMenuPadNextTab, nullptr,
                                          nullptr, &resume_overlay_req);
                }
                else if (wp == kVkReturn && (lp & (1u << 30)) == 0)
                {
                    if (g_menu.nav.pad_focus_active()) {
                        apply_menu_nav_locked(acv::kMenuPadAccept, nullptr, nullptr, &resume_overlay_req);
                    } else if (g_menu.hover_tip_action != ACT_NONE) {
                        execute_action_locked(g_menu.hover_tip_action, g_menu.hover_tip_param);
                    } else if (g_menu.preboot_screen == PrebootScreen::GameHub) {
                        execute_action_locked(ACT_HUB_SELECT_GAME,
                                              g_menu.selected_title == overed::TitleId::Acvd ? 1 : 0);
                    }
                }
                else if (wp == kVkEscape)
                {
                    apply_menu_nav_locked(acv::kMenuPadCancel, nullptr, nullptr, &resume_overlay_req);
                }
                else if (wp == kVkBack)
                {
                    if (g_menu.nav.pad_focus_active()) {
                        apply_menu_nav_locked(acv::kMenuPadStepBack, nullptr, nullptr, &resume_overlay_req);
                    }
                }
                else if (wp == kVkUp)
                {
                    apply_menu_nav_locked(acv::kMenuPadUp, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                }
                else if (wp == kVkDown)
                {
                    apply_menu_nav_locked(acv::kMenuPadDown, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                }
                else if (wp == kVkLeft)
                {
                    apply_menu_nav_locked(acv::kMenuPadLeft, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                }
                else if (wp == kVkRight)
                {
                    apply_menu_nav_locked(acv::kMenuPadRight, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                }
                else if (wp == kVkDelete &&
                         (g_menu.preboot_screen == PrebootScreen::SaveManager ||
                          (g_menu.preboot_screen == PrebootScreen::Options && g_menu.settings_tab == 3)))
                {
                    const ModalKind prev_modal = g_menu.modal;
                    execute_action_locked(ACT_DELETE_PROFILE, 0);
                    if (g_menu.modal != prev_modal) {
                        clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                    }
                }
            } else if (g_menu.mode == Mode::InGameOverlay) {
                if (wp == kVkEscape) {
                    execute_action_locked(ACT_INGAME_RESUME, 0, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkTab) {
                    apply_menu_nav_locked(shift ? acv::kMenuPadPrevTab : acv::kMenuPadNextTab, nullptr,
                                          nullptr, &resume_overlay_req);
                } else if (wp == 0x21 || wp == 0x22) {
                    apply_menu_nav_locked(wp == 0x21 ? acv::kMenuPadPrevTab : acv::kMenuPadNextTab, nullptr,
                                          nullptr, &resume_overlay_req);
                } else if (wp == kVkBack) {
                    if (g_menu.nav.pad_focus_active()) {
                        apply_menu_nav_locked(acv::kMenuPadStepBack, nullptr, nullptr, &resume_overlay_req);
                    }
                } else if (wp == kVkUp) {
                    apply_menu_nav_locked(acv::kMenuPadUp, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                } else if (wp == kVkDown) {
                    apply_menu_nav_locked(acv::kMenuPadDown, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                } else if (wp == kVkLeft) {
                    apply_menu_nav_locked(acv::kMenuPadLeft, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                } else if (wp == kVkRight) {
                    apply_menu_nav_locked(acv::kMenuPadRight, nullptr, nullptr, &resume_overlay_req,
                                          !(lp & (1LL << 30)));
                } else if (wp == kVkReturn && (lp & (1LL << 30)) == 0) {
                    apply_menu_nav_locked(acv::kMenuPadAccept, nullptr, nullptr, &resume_overlay_req);
                }
            }
            need_restart = g_menu.restart_requested;
            if (need_restart) {
                restart_savedata_dir = g_menu.cfg.default_savedata_dir;
                restart_clear_pad_keys = !g_menu.cfg.user_pad_keys_override;
            }
        } else if (msg == kMsgKeyUp) {
            return 1;
        } else {
            consumed = 0;
        }
        if (!g_menu.pending_open_url.empty()) {
            open_url_req = std::move(g_menu.pending_open_url);
            g_menu.pending_open_url.clear();
        }
    }

    if (!open_url_req.empty()) {
        acv::open_url_external(open_url_req.c_str());
    }
    if (osk_finish_req != 0) {
        finish_osk_from_ui_unlocked(osk_finish_req > 0, osk_finish_gen, hwnd);
    }
    if (resume_overlay_req) {
        hide_ingame_overlay_unlocked(hwnd);
    }
    if (need_restart) {
        trigger_restart(restart_savedata_dir, false, restart_clear_pad_keys);
    }
    return consumed;
}

/* ---------------------------------------------------------------------------
 * Render-thread ACV-native HUD UI drawing helpers
 * -----------------------------------------------------------------------*/
struct DrawCtx {
    AcvUiDraw*                      ui;
    float                           sx, sy;   /* virtual 1280x720 -> window pixels */
    float                           ox, oy;   /* letterboxed origin inside window */
    float                           s;        /* uniform scale */
    float                           mx, my;   /* mouse in virtual coordinates */
    std::vector<HitRect>*           hits;
    std::vector<acv::MenuFocusItem>* focus_items;
    const acv::MenuNavState*        nav;
    mutable bool                    suppress_focus = false;
    mutable uint8_t                 focus_zone     = acv::kNavZoneDefault;
    mutable bool                    clip_active    = false;
    mutable float                   clip_x0 = 0.0f, clip_y0 = 0.0f, clip_x1 = 1280.0f, clip_y1 = 720.0f;
    int*                            active_tip_action  = nullptr;
    int*                            active_tip_param   = nullptr;
    bool*                           active_tip_stepper = nullptr;
    float*                          active_tip_x       = nullptr;
    float*                          active_tip_y       = nullptr;
    float*                          active_tip_w       = nullptr;
    float*                          active_tip_h       = nullptr;

    float fx = 0, fy = 0, fs = 1, opacity = 1;
    float dx = 0, dy = 0; /* Animated virtual-space translation offset */
    float text_scale = 1.0f; /* User UI Text Scale (0.90..1.25) */
    uint32_t color(uint32_t c) const
    {
        return (c & 0xffffff00u) | static_cast<uint32_t>(std::clamp(static_cast<float>(c & 255u) * opacity, 0.0f, 255.0f));
    }
    float px(float vx) const { return std::floor(ox + (vx + dx) * s); }
    float py(float vy) const { return std::floor(oy + (vy + dy) * s); }

    void image(int tex_id, float x, float y, float w, float h, uint32_t tint = 0xFFFFFFFFu,
               float u0 = 0.0f, float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f) const
    {
        if (tex_id <= 0) return;
        acv_ui_image(ui, tex_id, px(x), py(y), w * s, h * s, u0, v0, u1, v1, color(tint));
    }
    void scissor_push(float x, float y, float w, float h) const
    {
        const int ix = static_cast<int>(std::floor(px(x)));
        const int iy = static_cast<int>(std::floor(py(y)));
        const int iw = std::max(0, static_cast<int>(std::ceil(w * s)));
        const int ih = std::max(0, static_cast<int>(std::ceil(h * s)));
        acv_ui_scissor_push(ui, ix, iy, iw, ih);
        clip_active = true;
        clip_x0 = x;
        clip_y0 = y;
        clip_x1 = x + w;
        clip_y1 = y + h;
    }
    void scissor_pop() const
    {
        acv_ui_scissor_pop(ui);
        clip_active = false;
    }
    void rect(float x, float y, float w, float h, uint32_t col) const
    {
        acv_ui_rect(ui, px(x), py(y), w * s, h * s, color(col));
    }
    void grad(float x, float y, float w, float h, uint32_t top, uint32_t bot) const
    {
        acv_ui_rect_grad_v(ui, px(x), py(y), w * s, h * s, color(top), color(bot));
    }
    void grad_h(float x, float y, float w, float h, uint32_t left_c, uint32_t right_c) const
    {
        acv_ui_rect_grad_h(ui, px(x), py(y), w * s, h * s, color(left_c), color(right_c));
    }
    void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col) const
    {
        acv_ui_tri(ui, px(x0), py(y0), px(x1), py(y1), px(x2), py(y2), color(col));
    }
    void line(float x0, float y0, float x1, float y1, float th, uint32_t col) const
    {
        acv_ui_line(ui, px(x0), py(y0), px(x1), py(y1), std::max(1.0f, th * s), color(col));
    }
    void border(float x, float y, float w, float h, float th, uint32_t col) const
    {
        acv_ui_border(ui, px(x), py(y), w * s, h * s, std::max(1.0f, th * s), color(col));
    }
    float measure(const char* txt, float sc, bool raw = false) const
    {
        if (!txt || !txt[0]) return 0.0f;
        const char* s_txt = raw ? txt : acv::i18n_ui(txt);
        return acv_ui_text_width(s_txt ? s_txt : "", sc * text_scale);
    }
    void raw_text(float x, float y, float sc, uint32_t col, const char* txt, float max_w = 0.0f) const
    {
        acv_ui_text_clipped(ui, px(x), py(y), sc * text_scale * s, max_w * s, color(col), txt);
    }
    void text(float x, float y, float sc, uint32_t col, const char* txt, float max_w = 0.0f) const
    {
        acv_ui_text_clipped(ui, px(x), py(y), sc * text_scale * s, max_w * s, color(col),
                            acv::i18n_ui(txt));
    }
    bool add_hit(float x, float y, float w, float h, int action, int param = 0) const
    {
        float hx0 = x, hy0 = y, hx1 = x + w, hy1 = y + h;
        if (clip_active) {
            hx0 = std::max(hx0, clip_x0);
            hy0 = std::max(hy0, clip_y0);
            hx1 = std::min(hx1, clip_x1);
            hy1 = std::min(hy1, clip_y1);
            if (hx1 <= hx0 || hy1 <= hy0) return false;
        }
        HitRect r{ px(hx0), py(hy0), (hx1 - hx0) * s, (hy1 - hy0) * s, action, param };
        hits->push_back(r);
        if (nav && nav->pad_focus_active()) return false;
        const float lmx = mx - dx;
        const float lmy = my - dy;
        return lmx >= hx0 && lmx <= hx1 && lmy >= hy0 && lmy <= hy1;
    }
    bool add_focus_hit(float x, float y, float w, float h, int action, int param = 0,
                       int group = 0, bool is_stepper = false, bool* out_pad_focused = nullptr,
                       bool is_active_tab = false) const
    {
        const bool mouse_hov = add_hit(x, y, w, h, action, param);
        const bool pad_foc = (!suppress_focus && nav && nav->is_focused(action, param, focus_zone));
        if (!suppress_focus && focus_items) {
            focus_items->push_back(acv::MenuFocusItem{fx + (x + dx) * fs, fy + (y + dy) * fs, w * fs, h * fs, action, param,
                                                      group, is_stepper, focus_zone, is_active_tab});
        }
        if (out_pad_focused) *out_pad_focused = pad_foc;
        const bool active_item = (nav && nav->pad_focus_active()) ? pad_foc : mouse_hov;
        if (active_item && !suppress_focus && active_tip_action && action != ACT_NONE) {
            *active_tip_action = action;
            if (active_tip_param) *active_tip_param = param;
            if (active_tip_stepper) *active_tip_stepper = is_stepper;
            if (active_tip_x) *active_tip_x = x + dx;
            if (active_tip_y) *active_tip_y = y + dy;
            if (active_tip_w) *active_tip_w = w;
            if (active_tip_h) *active_tip_h = h;
        }
        return active_item;
    }
    void draw_focus_frame(float x, float y, float w, float h) const
    {
        /* Crisp glowing V+VD phosphor seafoam-teal outer frame + ACVD square/chevron pip for controller focus. */
        border(x - 2.0f, y - 2.0f, w + 4.0f, h + 4.0f, 1.8f, kColSeafoam);
        const float cy = y + h * 0.5f;
        rect(x + 3.0f, cy - 2.5f, 5.0f, 5.0f, kColTitleOrange);
    }

    /* Crisp ACV outer L-corner bracket ticks (matching ACV Basic Guide / Garage header bars). */
    void acv_corner_ticks(float x, float y, float w, float h, float len = 6.0f,
                          uint32_t col = 0x52DEC8AAu) const
    {
        const float t = 1.2f;
        rect(x, y, len, t, col);
        rect(x, y, t, len, col);
        rect(x + w - len, y, len, t, col);
        rect(x + w - t, y, t, len, col);
        rect(x, y + h - t, len, t, col);
        rect(x, y + h - len, t, len, col);
        rect(x + w - len, y + h - t, len, t, col);
        rect(x + w - t, y + h - len, t, len, col);
    }

    /* ACVD Workshop / Dossier ┌ ┐ └ ┘ micro-reticle corner crosshairs + petrol-slate bands. */
    void acvd_micro_reticle(float x, float y, float w, float h, uint32_t col = kColSeafoam) const
    {
        const float len = 7.0f;
        const float out = 2.5f;
        acv_corner_ticks(x, y, w, h, len, col);
        const uint32_t hair = (col & 0xFFFFFF00u) | 0x78u;
        rect(x - out, y, out, 1.0f, hair);
        rect(x, y - out, 1.0f, out, hair);
        rect(x + w, y, out, 1.0f, hair);
        rect(x + w - 1.0f, y - out, 1.0f, out, hair);
        rect(x - out, y + h - 1.0f, out, 1.0f, hair);
        rect(x, y + h, 1.0f, out, hair);
        rect(x + w, y + h - 1.0f, out, 1.0f, hair);
        rect(x + w - 1.0f, y + h, 1.0f, out, hair);
    }

    /* Faint ACV Assembly/Garage technical blueprint grid lines inside a viewport. */
    void acv_blueprint_grid(float x, float y, float w, float h, float step = 32.0f) const
    {
        const int max_cols = static_cast<int>(w / step);
        const int max_rows = static_cast<int>(h / step);
        for (int c = 1; c < max_cols; ++c) {
            const float gx = x + static_cast<float>(c) * step;
            rect(gx, y, 1.0f, h, (c % 4 == 0) ? 0x52CBE818u : 0x52CBE809u);
        }
        for (int r = 1; r < max_rows; ++r) {
            const float gy = y + static_cast<float>(r) * step;
            rect(x, gy, w, 1.0f, (r % 4 == 0) ? 0x52CBE818u : 0x52CBE809u);
        }
    }

    /* Authentic ACV/VD double-framed section title bar with top-right 45-deg chamfer cut & square pip. */
    void acv_section_header(float x, float y, float w, float h, const char* title,
                            uint32_t accent = kColCyan, float font_sc = 0.84f) const
    {
        const char* tr = acv::i18n_ui(title);
        const float mid = std::floor(h * 0.48f);
        const float ch = std::min(7.0f, h * 0.34f);
        grad(x, y, w, mid, 0x29323AF2u, 0x161D24F2u);
        grad(x, y + mid, w, h - mid, 0x0A0F14F2u, 0x131B23F2u);
        rect(x + 1.0f, y + 1.0f, w - ch - 2.0f, 1.0f, 0x9BB6CC3Cu);
        border(x, y, w, h, 1.0f, 0x364B5CDDu);
        /* Top-right 45-deg industrial chamfer cut */
        tri(x + w - ch - 1.0f, y, x + w + 0.5f, y, x + w + 0.5f, y + ch + 1.0f, kColScreenTop);
        line(x + w - ch - 1.0f, y + 0.5f, x + w - 0.5f, y + ch + 1.0f, 1.4f, accent);
        /* Left accent rail + square tactical pip */
        rect(x + 1.0f, y + 1.0f, 3.0f, h - 2.0f, accent);
        rect(x + 8.0f, y + h * 0.5f - 2.5f, 5.0f, 5.0f, accent);
        const float th = static_cast<float>(ACV_UI_FONT_H) * font_sc * text_scale;
        raw_text(x + 18.0f, y + (h - th) * 0.5f, font_sc, accent, tr, w - 28.0f);
    }

    /* ACV Options-style seafoam-cyan top & bottom bracket rules with short vertical end-ticks. */
    void acv_bracket_group(float x, float y, float w, float h, uint32_t col = kColBracketCyan) const
    {
        const float tk = 7.0f;
        rect(x, y, w, 1.0f, col);
        rect(x, y, 1.0f, tk, col);
        rect(x + w - 1.0f, y, 1.0f, tk, col);
        rect(x, y + h - 1.0f, w, 1.0f, col);
        rect(x, y + h - tk, 1.0f, tk, col);
        rect(x + w - 1.0f, y + h - tk, 1.0f, tk, col);
    }

    /* ACV Basic-Guide style chamfered cyan outer corner frame for floating overlays/modals. */
    void acv_chamfer_frame(float x, float y, float w, float h, float c, uint32_t col) const
    {
        const float th = 1.6f;
        line(x + c, y, x + w - c, y, th, col);
        line(x + c, y + h, x + w - c, y + h, th, col);
        line(x, y + c, x + c, y, th, col);
        line(x + w - c, y, x + w, y + c, th, col);
        line(x, y + h - c, x + c, y + h, th, col);
        line(x + w - c, y + h, x + w, y + h - c, th, col);
        /* Short vertical flank accents */
        line(x, y + c, x, y + c + 22.0f, th, col);
        line(x + w, y + c, x + w, y + c + 22.0f, th, col);
        line(x, y + h - c - 22.0f, x, y + h - c, th, col);
        line(x + w, y + h - c - 22.0f, x + w, y + h - c, th, col);
    }

    /* Authentic V+VD double-framed 48%/52% split-horizon metallic plate:
     * - hovered/focused: phosphor seafoam-teal inner bloom + specular horizon + vermilion/seafoam pip
     * - active/selected: deep petrol-steel + oxidized vermilion left bar
     * - idle: double-framed brushed carbon-gunmetal plate. */
    void acv_gloss_bar(float x, float y, float w, float h, bool active, bool hovered,
                       bool steel_blue_idle = false) const
    {
        const float mid = std::max(2.0f, std::floor(h * 0.48f));
        rect(x - 1.0f, y - 1.0f, w + 2.0f, h + 2.0f, 0x030508C8u);
        if (hovered) {
            grad(x, y, w, mid, 0x205A64FFu, 0x113640FFu);
            grad(x, y + mid, w, h - mid, 0x091F28FFu, 0x174854FFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0xB8FFF472u);
            rect(x + 1.0f, y + mid, w - 2.0f, 1.0f, 0x051016AAu);
            border(x, y, w, h, 1.0f, kColSeafoam);
            rect(x + 1.0f, y + 1.0f, 3.0f, h - 2.0f, kColTitleOrange);
        } else if (active) {
            grad(x, y, w, mid, 0x1F3442FFu, 0x111E28FFu);
            grad(x, y + mid, w, h - mid, 0x091219FFu, 0x162734FFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0x7ED8EE48u);
            border(x, y, w, h, 1.0f, 0x48768EFFu);
            rect(x + 1.0f, y + 1.0f, 3.0f, h - 2.0f, kColTitleOrange);
        } else if (steel_blue_idle) {
            grad(x, y, w, mid, 0x212932FFu, 0x131920FFu);
            grad(x, y + mid, w, h - mid, 0x0A0E13FFu, 0x131921FFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0x7A92A638u);
            border(x, y, w, h, 1.0f, 0x2E3F4DFFu);
        } else {
            grad(x, y, w, mid, 0x1F252CFFu, 0x12161CFFu);
            grad(x, y + mid, w, h - mid, 0x090C10FFu, 0x11151BFFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0x6E809032u);
            border(x, y, w, h, 1.0f, 0x293642FFu);
        }
    }

    /* ACV/VD Workshop-style left rail command row with square pip & top-right 45-deg bevel. */
    void acv_sidebar_tab(float x, float y, float w, float h, const char* label,
                         bool active, int action, int param) const
    {
        const char* tr = acv::i18n_ui(label);
        bool pad_foc = false;
        const bool hov = add_focus_hit(x, y, w, h, action, param, 0, false, &pad_foc, active);
        acv_gloss_bar(x, y, w, h, active, hov, true);
        if (pad_foc) draw_focus_frame(x, y, w, h);
        const float ch = 7.0f;
        line(x + w - ch - 1.0f, y + 1.0f, x + w - 1.0f, y + ch + 1.0f, 1.3f,
             active ? kColSeafoam : (hov ? 0x8EF8EAFFu : 0x4E788CCCu));
        rect(x + 9.0f, y + h * 0.5f - 2.5f, 5.0f, 5.0f,
             hov ? kColSeafoam : (active ? kColTitleOrange : 0x4E6A7CFFu));
        const float th = static_cast<float>(ACV_UI_FONT_H) * text_scale;
        const float tw = measure(tr, 1.0f, true);
        const float tx = x + std::max(20.0f, w - tw - 18.0f);
        raw_text(tx, y + (h - th) * 0.5f, 1.0f, (active || hov) ? 0xF8FDFFFFu : 0xD2E2ECFFu, tr, w - 32.0f);
    }

    /* ACV Options-style setting row: glossy metallic bar with directional < Value > or orange gauge bar. */
    void acv_setting_row(float x, float y, float w, float h, const char* label,
                         const char* value, int action, float gauge_frac = -1.0f,
                         uint32_t swatch_rgba = 0u) const
    {
        const char* lbl_tr = acv::i18n_ui(label);
        const char* val_tr = acv::i18n_ui(value);
        /* Full-row base hit advances (+1); left arrow / left half of value zone steps backward (-1)! */
        bool pad_foc = false;
        const bool hov = add_focus_hit(x, y, w, h, action, +1, 0, true, &pad_foc);
        acv_gloss_bar(x, y, w, h, false, hov, false);
        if (pad_foc) draw_focus_frame(x, y, w, h);

        const float row_sc = 0.88f;
        const float th = static_cast<float>(ACV_UI_FONT_H) * row_sc * text_scale;
        const float ty = y + (h - th) * 0.5f;
        const float cy = y + h * 0.5f;
        const uint32_t lbl_col = hov ? 0xF8FDFFFFu : kColText;
        const uint32_t v_col   = hov ? 0xFFF2E0FFu : kColAccent;
        const uint32_t arr_col = hov ? kColSeafoam : kColAccent;

        if (gauge_frac >= 0.0f && w >= 460.0f) {
            /* Wide Options-style gauge bar row (exact Music Volume aesthetic in ACV Options!) */
            const float label_max = w * 0.40f;
            raw_text(x + 12.0f, ty, row_sc, lbl_col, lbl_tr, label_max);

            const float gx = x + w * 0.43f;
            const float gw = w * 0.35f;
            const float gh = 6.0f;
            const float gy = cy - gh * 0.5f;
            /* Left arrow + left half of gauge steps backward (-1); right half advances (+1). */
            add_hit(gx - 22.0f, y, gw * 0.5f + 22.0f, h, action, -1);
            const uint32_t tri_c = hov ? kColSeafoam : 0x7BA4B8FFu;
            tri(gx - 12.0f, cy, gx - 5.0f, cy - 4.5f, gx - 5.0f, cy + 4.5f, tri_c);
            tri(gx + gw + 12.0f, cy, gx + gw + 5.0f, cy - 4.5f, gx + gw + 5.0f, cy + 4.5f, tri_c);
            rect(gx, gy, gw, gh, 0x05080BFFu);
            border(gx, gy, gw, gh, 1.0f, 0x4A5A68FFu);
            const float frac = std::clamp(gauge_frac, 0.0f, 1.0f);
            if (frac > 0.01f) {
                grad_h(gx + 1.0f, gy + 1.0f, std::max(2.0f, (gw - 2.0f) * frac), gh - 2.0f,
                       0xC8421CFFu, 0xF2843EFFu);
            }
            const float max_vw = w * 0.19f;
            const float vw = measure(val_tr, row_sc, true);
            const float vx = x + w - std::min(vw, max_vw) - 10.0f;
            raw_text(vx, ty, row_sc, v_col, val_tr, max_vw);
        } else {
            /* Compact stepper row (Auto Purge / Screen Settings style: Label   <  Value  >) */
            const float right_zone = std::min(w * 0.48f, 226.0f);
            const float label_max  = std::max(40.0f, w - right_zone - 20.0f);
            raw_text(x + 12.0f, ty, row_sc, lbl_col, lbl_tr, label_max);

            const float rx0 = x + w - right_zone;
            const float rx1 = x + w - 10.0f;
            /* Clicking left half of < Value > (including '<' arrow) steps backward (-1). */
            add_hit(rx0 - 6.0f, y, (rx1 - rx0) * 0.5f + 6.0f, h, action, -1);
            tri(rx0 + 2.0f, cy, rx0 + 9.0f, cy - 4.5f, rx0 + 9.0f, cy + 4.5f, arr_col);
            tri(rx1 - 2.0f, cy, rx1 - 9.0f, cy - 4.5f, rx1 - 9.0f, cy + 4.5f, arr_col);

            const float inner_l = rx0 + 13.0f;
            const float inner_w = std::max(24.0f, (rx1 - 13.0f) - inner_l);
            float use_sc = row_sc;
            float vw = measure(val_tr, use_sc, true);
            const float sw_pad = (swatch_rgba != 0u) ? 16.0f : 0.0f;
            if (vw + sw_pad > inner_w && vw > 0.0f) {
                use_sc = std::max(0.68f, use_sc * ((inner_w - sw_pad) / vw));
                vw = measure(val_tr, use_sc, true);
            }
            const float total_w = std::min(inner_w, vw + sw_pad);
            const float start_x = inner_l + std::max(0.0f, (inner_w - total_w) * 0.5f);
            if (swatch_rgba != 0u) {
                rect(start_x, cy - 5.0f, 10.0f, 10.0f, swatch_rgba);
                border(start_x, cy - 5.0f, 10.0f, 10.0f, 1.0f, 0xFFFFFF99u);
            }
            const float vth = static_cast<float>(ACV_UI_FONT_H) * use_sc * text_scale;
            raw_text(start_x + sw_pad, y + (h - vth) * 0.5f, use_sc, v_col, val_tr, inner_w - sw_pad);
        }
    }

    /* V+VD double-framed 48%/52% split-horizon metallic action button. */
    void acv_button(float x, float y, float w, float h, const char* label,
                    int action, int param, int style = 0, float font_sc = 1.0f,
                    int focus_group = 0) const
    {
        const char* tr = acv::i18n_ui(label);
        /* style: 0=V+VD metallic steel, 1=Primary oxidized vermilion, 2=Danger crimson, 3=Disabled */
        bool pad_foc = false;
        const bool hov = (style != 3) &&
                         add_focus_hit(x, y, w, h, action, param, focus_group, false, &pad_foc);
        if (style == 3 && !suppress_focus && active_tip_action && action != ACT_NONE &&
            !(nav && nav->pad_focus_active()) &&
            mx >= x && mx <= (x + w) && my >= y && my <= (y + h))
        {
            *active_tip_action = action;
            if (active_tip_param) *active_tip_param = param;
            if (active_tip_stepper) *active_tip_stepper = false;
        }
        const float mid = std::max(2.0f, std::floor(h * 0.48f));
        rect(x - 1.0f, y - 1.0f, w + 2.0f, h + 2.0f, 0x030508C8u);
        if (style == 3) {
            rect(x, y, w, h, 0x090D12E8u);
            border(x, y, w, h, 1.0f, 0x1D2832FFu);
        } else if (style == 1) {
            grad(x, y, w, mid, hov ? 0x9C3E20FFu : 0x6E2A14FFu, hov ? 0x5C220EFFu : 0x3F1709FFu);
            grad(x, y + mid, w, h - mid, hov ? 0x3A1407FFu : 0x250C04FFu, hov ? 0x742D15FFu : 0x4F1E0DFFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, hov ? 0xFFD8BE99u : 0xFFB89058u);
            border(x, y, w, h, 1.0f, hov ? 0xFF9868FFu : kColTitleOrange);
            rect(x + 1.0f, y + 1.0f, 3.0f, h - 2.0f, hov ? kColSeafoam : 0xFFA26EFFu);
        } else if (style == 2) {
            grad(x, y, w, mid, hov ? 0x8A2A2EFFu : 0x581C1FFFu, hov ? 0x52171AFFu : 0x310E10FFu);
            grad(x, y + mid, w, h - mid, hov ? 0x360F12FFu : 0x20090BFFu, hov ? 0x621D21FFu : 0x401316FFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, hov ? 0xFFC0BE77u : 0xFF888448u);
            border(x, y, w, h, 1.0f, hov ? 0xFF827EFFu : kOlErr);
        } else {
            acv_gloss_bar(x, y, w, h, false, hov, true);
        }
        const uint32_t fg = (style == 3) ? kOlDim : (hov || style == 1) ? 0xFFF8F2FFu : kOlFg;
        float use_sc = font_sc;
        float tw = measure(tr, use_sc, true);
        const float max_tw = std::max(12.0f, w - 16.0f);
        if (tw > max_tw && tw > 0.0f) {
            use_sc = std::max(0.64f, use_sc * (max_tw / tw));
            tw = measure(tr, use_sc, true);
        }
        const float th = static_cast<float>(ACV_UI_FONT_H) * use_sc * text_scale;
        raw_text(x + std::max(8.0f, (w - std::min(tw, max_tw)) * 0.5f),
                 y + (h - th) * 0.5f, use_sc, fg, tr, max_tw);
        if (pad_foc)
            draw_focus_frame(x, y, w, h);
    }

    /* Keycap badge like ACV's [P] Button Guide / [TAB] View Mode header prompts. */
    float acv_keycap(float x, float y, const char* key, const char* desc) const
    {
        const char* desc_tr = acv::i18n_ui(desc);
        const float kw = std::max(26.0f, measure(key, 0.78f, true) + 12.0f);
        const float kh = 20.0f;
        grad(x, y, kw, kh, 0x26313BFFu, 0x0E1318FFu);
        border(x, y, kw, kh, 1.0f, 0x7E98ADFFu);
        const float tw = measure(key, 0.78f, true);
        const float kth = static_cast<float>(ACV_UI_FONT_H) * 0.78f * text_scale;
        const float dth = static_cast<float>(ACV_UI_FONT_H) * 0.82f * text_scale;
        raw_text(x + (kw - tw) * 0.5f, y + (kh - kth) * 0.5f, 0.78f, 0xF4FAFFFFu, key);
        raw_text(x + kw + 6.0f, y + (kh - dth) * 0.5f, 0.82f, 0xCBD8E2FFu, desc_tr);
        return kw + 6.0f + measure(desc_tr, 0.82f, true) + 14.0f;
    }

    /* ACV/VD monitor bezel framing (bolted matte carbon-gunmetal chassis + recessed trenches). */
    void draw_acv_monitor_bezel(unsigned win_w, unsigned win_h, const char* title,
                                const char* footer_msg, bool footer_err, bool footer_ok) const
    {
        acv_ui_rect_grad_v(ui, 0, 0, static_cast<float>(win_w), static_cast<float>(win_h),
                           kColBezelTop, kColBezelBot);
        /* Side bezel industrial hex fasteners & seam lines */
        for (float ry : { 120.0f, 360.0f, 580.0f }) {
            rect(14, ry - 4, 8, 8, 0x22262BFFu);
            border(14, ry - 4, 8, 8, 1.0f, 0x3D4650FFu);
            rect(17, ry - 1, 2, 2, 0x0B0D10FFu);
            rect(1258, ry - 4, 8, 8, 0x22262BFFu);
            border(1258, ry - 4, 8, 8, 1.0f, 0x3D4650FFu);
            rect(1261, ry - 1, 2, 2, 0x0B0D10FFu);
        }
        /* Top/bottom chassis fasteners */
        for (float rx : { 340.0f, 940.0f }) {
            rect(rx - 7, 6, 14, 10, 0x22262BFFu);
            border(rx - 7, 6, 14, 10, 1.0f, 0x3E4752FFu);
            rect(rx - 7, 704, 14, 10, 0x22262BFFu);
            border(rx - 7, 704, 14, 10, 1.0f, 0x3E4752FFu);
        }
        raw_text(1246, 376, 0.68f, 0x5A6572FFu, "3R");
        raw_text(1246, 520, 0.68f, 0x5A6572FFu, "5A");

        /* Recessed Top Header Trench */
        rect(44, 22, 1192, 42, kColInsetBg);
        border(44, 22, 1192, 42, 1.0f, 0x2E3842FFu);
        rect(45, 23, 1190, 1, 0x000000CCu);
        rect(54, 39, 6, 6, kColTitleOrange);
        text(66, 31, 1.24f, kColTitleOrange, title, 280.0f);
        raw_text(348, 36, 0.86f, kColSeafoam, "// OVEREDV " OVEREDV_VERSION_STR);
        const bool kbm_glyphs = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::Kbm) ||
                                (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::Auto &&
                                 !(nav && nav->pad_focus_active()));
        const bool ps_glyphs = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation);
        float kx = 812.0f;
        if (kbm_glyphs) {
            kx += acv_keycap(kx, 33, "ARROWS", "Move");
            kx += acv_keycap(kx, 33, "ENTER", "Select");
            kx += acv_keycap(kx, 33, "TAB", "Page");
            acv_keycap(kx, 33, "ESC", "Resume");
        } else {
            const char* k_sel  = ps_glyphs ? "X" : "A";
            const char* k_tabs = ps_glyphs ? "L1/R1" : "LB/RB";
            kx += acv_keycap(kx, 33, "D-PAD", "Move");
            kx += acv_keycap(kx, 33, k_sel, "Select");
            kx += acv_keycap(kx, 33, k_tabs, "Tab");
            acv_keycap(kx, 33, "START", "Resume");
        }

        /* Main Inner CRT Glass Cavity */
        grad(44, 74, 1192, 570, kColScreenTop, kColScreenBot);
        acv_blueprint_grid(45.0f, 75.0f, 1190.0f, 568.0f, 32.0f);
        for (float sy_ln = 76.0f; sy_ln < 642.0f; sy_ln += 4.0f) {
            rect(45.0f, sy_ln, 1190.0f, 1.0f, 0x00000018u);
        }
        /* 3-step metal-to-glass gasket */
        border(44, 74, 1192, 570, 2.0f, 0x050709FFu);
        border(46, 76, 1188, 566, 1.0f, 0x2C3B48FFu);
        border(47, 77, 1186, 564, 1.0f, 0x52CBE826u);

        /* Recessed Bottom Help / Status Trench (ACVD warm amber-gold ticker) */
        rect(44, 654, 1192, 40, kColInsetBg);
        border(44, 654, 1192, 40, 1.0f, 0x2E3842FFu);
        const uint32_t fcol = footer_err ? kColDangerHover : (footer_ok ? kColSeafoam : kColAmberTicker);
        const auto upd_hdr = acv::updater_get_status();
        const bool has_upd_pill = (upd_hdr.state == acv::UpdateStatus::UpdateAvailable &&
                                   !upd_hdr.latest_version.empty());
        rect(54, 671, 5, 5, fcol);
        text(66, 666, 0.90f, fcol, footer_msg, has_upd_pill ? 590.0f : 782.0f);
    }
};

uint32_t reticle_base_rgb(acv::ReticleColor c)
{
    switch (c) {
    case acv::ReticleColor::Blue:   return 0x3CA4FF00u;
    case acv::ReticleColor::Green:  return 0x44E87800u;
    case acv::ReticleColor::Orange: return 0xF47C2800u;
    case acv::ReticleColor::White:  return 0xE8F2FA00u;
    case acv::ReticleColor::Cyan:
    default:                        return 0x46E6F200u;
    }
}

const char* glyph_mode_label(acv::ButtonGlyphMode m)
{
    switch (m) {
    case acv::ButtonGlyphMode::Kbm:         return "KB+M";
    case acv::ButtonGlyphMode::PlayStation: return "PlayStation";
    case acv::ButtonGlyphMode::Xbox360:     return "Xbox 360";
    case acv::ButtonGlyphMode::SteamDeck:   return "Steam Deck";
    case acv::ButtonGlyphMode::Auto:
    default:                                return "Auto";
    }
}

float scale_gauge_frac(int scale)
{
    if (scale >= 300) return 1.0f;
    if (scale >= 200) return 0.72f;
    if (scale >= 150) return 0.48f;
    return 0.25f;
}

float aniso_gauge_frac(int aniso)
{
    if (aniso >= 16) return 1.0f;
    if (aniso >= 8)  return 0.66f;
    if (aniso >= 4)  return 0.34f;
    return 0.08f;
}

const char* fps_mode_label(const acv::LauncherConfig& cfg)
{
    const bool online = acv::is_online_session(cfg) || acv::fps_is_online_locked();
    const int eff = (online && acv::effective_target_fps(cfg) > 90)
                  ? 90 : acv::effective_target_fps(cfg);
    if (eff >= 120) return "120 (Unstable, Offline Only)";
    if (eff >= 90)  return "90 (Unstable)";
    if (eff >= 60)  return "60";
    return "30 (Vanilla)";
}

const char* shadow_lod_quality_label(const acv::LauncherConfig& cfg, bool is_acvd)
{
    if (!is_acvd && cfg.performance_mode > 0) {
        return "OFF (Pass Budget)";
    }
    if (cfg.shadow_scale <= 50) return "Low (50%)";
    if (cfg.shadow_scale < 200) {
        return cfg.detail_level > 0 ? "Standard (100% + Far LOD)" : "Standard (100%)";
    }
    if (cfg.detail_level >= 2) return "Ultra (200% + Max Range)";
    if (cfg.detail_level == 1) return "High (200% + Far LOD)";
    return "High (200%)";
}

const char* effective_window_size_label(const acv::LauncherConfig& cfg)
{
    if (acv::config_window_mode(cfg) != 0) {
        return "Desktop (Windowed Only)";
    }
    return acv::window_res_label(cfg.window_res);
}

/* Crisp mitered caret (4 non-overlapping triangles, zero double-alpha seam at the
 * apex) oriented along unit forward vector (fx, fy) and centered on (cx, cy) for
 * Scan Mode optics. Defaults to upward '^' (0, -1) if (fx, fy) is near zero. */
void draw_scan_caret_px(AcvUiDraw* ui, float cx, float cy, float s,
                        float fx, float fy, uint32_t rgba)
{
    const float fl = std::hypot(fx, fy);
    if (fl < 1e-4f) {
        fx = 0.0f;
        fy = -1.0f;
    } else {
        fx /= fl;
        fy /= fl;
    }
    const float px = -fy;
    const float py =  fx;

    const float hw  = 9.5f * s;
    const float hh  = 8.5f * s;
    const float th  = std::max(1.8f, 2.0f * s);
    const float len = std::hypot(hw, hh);
    const float vt  = th * (len / hw);

    /* Apex tip leads 1 vpx along (fx, fy) so the miter spine centers cleanly on (cx, cy). */
    const float tx  = cx + fx * (1.0f * s);
    const float ty  = cy + fy * (1.0f * s);
    const float bx  = tx - fx * vt;
    const float by  = ty - fy * vt;

    const float lox = tx - fx * hh - px * hw;
    const float loy = ty - fy * hh - py * hw;
    const float rox = tx - fx * hh + px * hw;
    const float roy = ty - fy * hh + py * hw;

    /* Exact inward unit normals of each wing leg (parallel inner edge meets B cleanly). */
    const float c_f = hw / len;
    const float c_p = hh / len;
    const float lix = lox + (-fx * c_f + px * c_p) * th;
    const float liy = loy + (-fy * c_f + py * c_p) * th;
    const float rix = rox + (-fx * c_f - px * c_p) * th;
    const float riy = roy + (-fy * c_f - py * c_p) * th;

    acv_ui_tri(ui, tx, ty, lox, loy, lix, liy, rgba);
    acv_ui_tri(ui, tx, ty, lix, liy, bx,  by,  rgba);
    acv_ui_tri(ui, tx, ty, bx,  by,  rix, riy, rgba);
    acv_ui_tri(ui, tx, ty, rix, riy, rox, roy, rgba);
    /* Crisp AA hairline outline along outer & inner wing edges so diagonal chevron has zero jaggies */
    const float lw = std::max(1.0f, 1.15f * s);
    acv_ui_line(ui, lox, loy, tx,  ty,  lw, rgba);
    acv_ui_line(ui, tx,  ty,  rox, roy, lw, rgba);
    acv_ui_line(ui, lix, liy, bx,  by,  lw, rgba);
    acv_ui_line(ui, bx,  by,  rix, riy, lw, rgba);
}

void draw_aim_reticle_preview(const DrawCtx& d, float x, float y, float w, float h,
                              const acv::LauncherConfig& cfg)
{
    d.acv_bracket_group(x, y, w, h);
    d.acv_section_header(x + 10.0f, y + 6.0f, w - 20.0f, 22.0f, "OPTICS // LIVE RETICLE PREVIEW",
                         kColCyan, 0.82f);

    /* Dark FCS tactical viewport */
    const float vx = x + 12.0f;
    const float vy = y + 34.0f;
    const float vw = w - 24.0f;
    const float min_readout_h = 132.0f * std::max(1.0f, d.text_scale) + 46.0f;
    const float vh = std::max(118.0f, std::min(212.0f, h - min_readout_h));
    d.grad(vx, vy, vw, vh, 0x091118FFu, 0x05080CFFu);
    d.border(vx, vy, vw, vh, 1.0f, 0x3A586EFFu);

    const float cx = vx + vw * 0.5f;
    const float cy = vy + vh * 0.5f;
    /* Subtle tactical sight grid */
    d.rect(vx + 1.0f, cy, vw - 2.0f, 1.0f, 0x56A4BC22u);
    d.rect(cx, vy + 1.0f, 1.0f, vh - 2.0f, 0x56A4BC22u);
    /* ACV reference lock-box brackets at center */
    const float bk = 22.0f;
    const uint32_t ref_col = 0x5AA8CC66u;
    d.rect(cx - bk, cy - bk, 8.0f, 1.5f, ref_col);
    d.rect(cx - bk, cy - bk, 1.5f, 8.0f, ref_col);
    d.rect(cx + bk - 8.0f, cy - bk, 8.0f, 1.5f, ref_col);
    d.rect(cx + bk - 1.5f, cy - bk, 1.5f, 8.0f, ref_col);
    d.rect(cx - bk, cy + bk - 1.5f, 8.0f, 1.5f, ref_col);
    d.rect(cx - bk, cy + bk - 8.0f, 1.5f, 8.0f, ref_col);
    d.rect(cx + bk - 8.0f, cy + bk - 1.5f, 8.0f, 1.5f, ref_col);
    d.rect(cx + bk - 1.5f, cy + bk - 8.0f, 1.5f, 8.0f, ref_col);
    /* Dim ACV native blue-green center '+' */
    d.rect(cx - 0.75f, cy - 12.0f, 1.5f, 7.0f, 0x4EC2DC70u);
    d.rect(cx - 0.75f, cy + 5.0f,  1.5f, 7.0f, 0x4EC2DC70u);
    d.rect(cx - 12.0f, cy - 0.75f, 7.0f, 1.5f, 0x4EC2DC70u);
    d.rect(cx + 5.0f,  cy - 0.75f, 7.0f, 1.5f, 0x4EC2DC70u);

    const uint32_t base_rgb = reticle_base_rgb(cfg.reticle_color);
    const int eff_op = acv::effective_reticle_opacity(cfg);
    const uint32_t op_a = static_cast<uint32_t>(std::lround(
        std::clamp(eff_op, 0, 100) * 2.55f));
    const uint32_t arm_rgba = base_rgb | (op_a & 0xFFu);

    const bool is_chase = (cfg.mouse_aim_mode == acv::MouseAimMode::ChaseReticle);
    if (eff_op <= 0 || cfg.reticle_style == acv::ReticleStyle::Off) {
        d.text(vx + 8.0f, vy + vh - 20.0f, 0.82f, kColTextDim, "Mouse aim reticle hidden (Off)");
    } else if (is_chase) {
        /* Live Elasticity pull-band ring (20-segment dashed polygon) */
        const float max_r  = std::min(vw, vh) * 0.40f;
        const float el_t   = std::clamp((static_cast<float>(cfg.chase_elasticity) - 25.0f) / 175.0f, 0.0f, 1.0f);
        const float ring_r = 22.0f + el_t * (max_r - 22.0f);
        const uint32_t ring_col = base_rgb | 0x48u;
        constexpr int kSegs = 20;
        for (int i = 0; i < kSegs; i++) {
            const float a0 = static_cast<float>(i) * (6.2831853f / static_cast<float>(kSegs));
            const float a1 = static_cast<float>(i + 1) * (6.2831853f / static_cast<float>(kSegs));
            if (i % 2 == 0) {
                d.line(cx + std::cos(a0) * ring_r, cy + std::sin(a0) * ring_r,
                       cx + std::cos(a1) * ring_r, cy + std::sin(a1) * ring_r, 1.2f, ring_col);
            }
        }
        const float tx = cx + ring_r * 0.78f;
        const float ty = cy - ring_r * 0.36f;
        if (cfg.reticle_style == acv::ReticleStyle::FcsBox) {
            /* Subtle HUD-themed FCS lock square approximating pull direction */
            const float hw = 26.0f, hh = 21.0f, bl = 8.0f;
            const uint32_t brk_rgba = base_rgb | (static_cast<uint32_t>(std::lround(op_a * 0.65f)) & 0xFFu);
            const uint32_t frm_rgba = base_rgb | (static_cast<uint32_t>(std::lround(op_a * 0.22f)) & 0xFFu);
            d.border(tx - hw, ty - hh, hw * 2.0f, hh * 2.0f, 1.0f, frm_rgba);
            d.rect(tx - hw, ty - hh, bl, 1.5f, brk_rgba);
            d.rect(tx - hw, ty - hh, 1.5f, bl, brk_rgba);
            d.rect(tx + hw - bl, ty - hh, bl, 1.5f, brk_rgba);
            d.rect(tx + hw - 1.5f, ty - hh, 1.5f, bl, brk_rgba);
            d.rect(tx - hw, ty + hh - 1.5f, bl, 1.5f, brk_rgba);
            d.rect(tx - hw, ty + hh - bl, 1.5f, bl, brk_rgba);
            d.rect(tx + hw - bl, ty + hh - 1.5f, bl, 1.5f, brk_rgba);
            d.rect(tx + hw - 1.5f, ty + hh - bl, 1.5f, bl, brk_rgba);
            d.text(vx + 8.0f, vy + vh - 20.0f, 0.82f, kColTextDim, "FCS Box = subtle pull direction frame");
        } else {
            /* Sample pulled Chase Reticle crosshair + tether dots */
            const uint32_t dot_rgba = base_rgb | static_cast<uint32_t>(std::lround(op_a * 0.45f));
            for (int k = 1; k <= 3; k++) {
                const float f = static_cast<float>(k) * 0.25f;
                d.rect(cx + (tx - cx) * f - 1.5f, cy + (ty - cy) * f - 1.5f, 3.0f, 3.0f, dot_rgba);
            }
            d.rect(tx - 0.8f, ty - 17.0f, 1.6f, 10.5f, arm_rgba);
            d.rect(tx - 0.8f, ty + 6.5f,  1.6f, 10.5f, arm_rgba);
            d.rect(tx - 17.0f, ty - 0.8f, 10.5f, 1.6f, arm_rgba);
            d.rect(tx + 6.5f,  ty - 0.8f, 10.5f, 1.6f, arm_rgba);
            d.text(vx + 8.0f, vy + vh - 20.0f, 0.82f, kColTextDim, "Ring = Full-Turn Elasticity Band");
        }
    } else {
        /* Direct Stick mode: centered Scan Mode '^' caret */
        draw_scan_caret_px(d.ui, d.px(cx), d.py(cy), d.s, 0.0f, -1.0f, arm_rgba);
        d.text(vx + 8.0f, vy + vh - 20.0f, 0.82f, kColTextDim, "Direct Stick: fixed velocity (Scan caret shown)");
    }

    /* Live FCS Calibration Telemetry Readout */
    const float ty0 = vy + vh + 10.0f;
    const float th_box = y + h - ty0 - 12.0f;
    d.rect(vx, ty0, vw, th_box, 0x070B10DDu);
    d.border(vx, ty0, vw, th_box, 1.0f, 0x324252FFu);
    d.text(vx + 10.0f, ty0 + 8.0f, 0.88f, kColCyan, "FCS CALIBRATION READOUT");

    char b1[64], b2[64], b3[64], b4[64];
    const int full_vpx = static_cast<int>(std::lround(38.0f * (static_cast<float>(cfg.chase_elasticity) / 100.0f)));
    std::snprintf(b1, sizeof(b1), "Elasticity: %d%% (%s, %dvpx)",
                  cfg.chase_elasticity, acv::chase_elasticity_desc(cfg.chase_elasticity), full_vpx);
    std::snprintf(b2, sizeof(b2), "Deadzone:   %d%% (soft-axial)", cfg.mouse_deadzone);
    std::snprintf(b3, sizeof(b3), "Aim Curve:  %.2f (%s)",
                  static_cast<double>(cfg.mouse_gamma) / 100.0, acv::mouse_gamma_desc(cfg.mouse_gamma));
    std::snprintf(b4, sizeof(b4), "Optics:     %s %s @ %d%% | Zoom %d%%",
                  acv::reticle_style_label(cfg.reticle_style),
                  acv::reticle_color_label(cfg.reticle_color), eff_op,
                  std::clamp(cfg.zoom_sensitivity, 25, 200));

    const float ls = std::min(23.0f, std::max(18.0f, (th_box - 34.0f) / 4.2f));
    const float r_sc = (d.text_scale > 1.12f) ? 0.76f : 0.84f;
    d.text(vx + 10.0f, ty0 + 28.0f + ls * 0, r_sc, kColText,     b1, vw - 20.0f);
    d.text(vx + 10.0f, ty0 + 28.0f + ls * 1, r_sc, kColText,     b2, vw - 20.0f);
    d.text(vx + 10.0f, ty0 + 28.0f + ls * 2, r_sc, kColText,     b3, vw - 20.0f);
    d.text(vx + 10.0f, ty0 + 28.0f + ls * 3, r_sc, kColCyanSoft, b4, vw - 20.0f);
    if (th_box >= 28.0f + ls * 4 + 30.0f * d.text_scale) {
        d.text(vx + 10.0f, ty0 + 30.0f + ls * 4, 0.76f, kColTextDim,
               "Lower Elasticity = tighter snap. Raise Deadzone", vw - 20.0f);
        d.text(vx + 10.0f, ty0 + 30.0f + ls * 4 + 16.0f * d.text_scale, 0.76f, kColTextDim,
               "if micro-aim feels sluggish; lower if it jitters.", vw - 20.0f);
    }
}

void draw_aim_reticle_rows(const DrawCtx& d, float x, float y, float w, float row_h, float stride,
                           const acv::LauncherConfig& cfg)
{
    std::string aim_val = (cfg.mouse_aim_mode == acv::MouseAimMode::ChaseReticle)
                        ? "Chase Reticle" : "Direct Stick";
    char gbuf[16];
    std::snprintf(gbuf, sizeof(gbuf), "%.2f", static_cast<double>(cfg.mouse_gamma) / 100.0);

    d.acv_setting_row(x, y + stride * 0, w, row_h, "Mouse Aim Mode",
                      aim_val.c_str(), ACT_TOGGLE_MOUSE_AIM_MODE);
    const bool online_lock = acv::is_competitive_online(cfg);
    d.acv_setting_row(x, y + stride * 1, w, row_h, "Reticle Style",
                      online_lock ? "Off (Comp. Lock)" : acv::reticle_style_label(cfg.reticle_style),
                      ACT_CYCLE_RETICLE_STYLE);
    d.acv_setting_row(x, y + stride * 2, w, row_h, "Reticle Color",
                      acv::reticle_color_label(cfg.reticle_color), ACT_CYCLE_RETICLE_COLOR,
                      -1.0f, reticle_base_rgb(cfg.reticle_color) | 0xFFu);
    const int eff_op = acv::effective_reticle_opacity(cfg);
    const std::string op_lbl = online_lock
        ? std::string("OFF (Comp. Lock)")
        : (eff_op <= 0 ? std::string("OFF") : (std::to_string(eff_op) + "%"));
    d.acv_setting_row(x, y + stride * 3, w, row_h, "Reticle Opacity",
                      op_lbl.c_str(), ACT_CYCLE_RETICLE_OPACITY,
                      eff_op <= 0 ? 0.0f : (static_cast<float>(eff_op) / 100.0f));
    d.acv_setting_row(x, y + stride * 4, w, row_h, "Mouse Sensitivity",
                      (std::to_string(cfg.mouse_sensitivity) + "%").c_str(), ACT_CYCLE_MOUSE_SENS,
                      static_cast<float>(cfg.mouse_sensitivity - 50) / 250.0f);
    d.acv_setting_row(x, y + stride * 5, w, row_h, "Sniper / Zoom Sens.",
                      (std::to_string(std::clamp(cfg.zoom_sensitivity, 25, 200)) + "%").c_str(), ACT_CYCLE_ZOOM_SENS,
                      static_cast<float>(std::clamp(cfg.zoom_sensitivity, 25, 150) - 25) / 125.0f);
    d.acv_setting_row(x, y + stride * 6, w, row_h, "Mouse Vertical (Y) Scale",
                      (std::to_string(cfg.mouse_y_scale) + "%").c_str(), ACT_CYCLE_MOUSE_Y_SCALE,
                      static_cast<float>(cfg.mouse_y_scale - 50) / 150.0f);
    d.acv_setting_row(x, y + stride * 7, w, row_h, "Chase Elasticity",
                      (std::to_string(cfg.chase_elasticity) + "%").c_str(), ACT_CYCLE_CHASE_ELASTICITY,
                      static_cast<float>(cfg.chase_elasticity - 25) / 175.0f);
    d.acv_setting_row(x, y + stride * 8, w, row_h, "Stick Deadzone Comp.",
                      (std::to_string(cfg.mouse_deadzone) + "%").c_str(), ACT_CYCLE_MOUSE_DEADZONE,
                      static_cast<float>(cfg.mouse_deadzone - 15) / 30.0f);
    d.acv_setting_row(x, y + stride * 9, w, row_h, "Aim Response Curve",
                      gbuf, ACT_CYCLE_MOUSE_GAMMA,
                      static_cast<float>(cfg.mouse_gamma - 45) / 55.0f);
    d.acv_setting_row(x, y + stride * 10, w, row_h, "Invert Mouse Y",
                      cfg.mouse_invert_y ? "ON" : "OFF", ACT_TOGGLE_MOUSE_INVERT_Y);
}

void draw_modal_dialog_locked(const DrawCtx& d, unsigned win_w, unsigned win_h);

[[maybe_unused]] uint32_t mix_color(uint32_t a, uint32_t b, float t)
{
    uint32_t result = 0;
    for (int shift = 0; shift <= 24; shift += 8)
    {
        const float v =
            static_cast<float>((a >> shift) & 255u) +
            (static_cast<float>((b >> shift) & 255u) - static_cast<float>((a >> shift) & 255u)) * t;
        result |= static_cast<uint32_t>(std::lround(v)) << shift;
    }
    return result;
}

void draw_folder_tab(const DrawCtx &d, float x, float yb, float w, const char *label, bool active, int action,
                     int param, uint32_t accent = kOlOr)
{
    const float h = active ? 38.f : 34.f, y = yb - h + 1;
    bool pad = false;
    const bool hover = d.add_focus_hit(x, y, w, h, action, param, 0, false, &pad, active);
    const float mid = std::floor(h * 0.48f);
    if (active) {
        d.grad(x, y, w, mid, 0x263B4EFFu, 0x162432FFu);
        d.grad(x, y + mid, w, h - mid, 0x101923FFu, 0x0E151EFFu);
    } else if (hover) {
        d.grad(x, y, w, mid, 0x245674FFu, 0x133044FFu);
        d.grad(x, y + mid, w, h - mid, 0x0B1E2CFFu, 0x143348FFu);
    } else {
        d.grad(x, y, w, mid, 0x1C2530FFu, 0x10161EFFu);
        d.grad(x, y + mid, w, h - mid, 0x080C12FFu, 0x0D131BFFu);
    }
    const uint32_t line = active ? 0x56869EFFu : hover ? kColSeafoam : 0x2B3D4EFFu;
    d.rect(x, y, w, 1, line);
    d.rect(x, y, 1, h, line);
    d.rect(x + w - 1, y, 1, h, line);
    /* Crisp ACV Workshop top-right 45-deg HUD accent tick */
    const float ch = 6.0f;
    d.line(x + w - ch - 1.0f, y + 1.0f, x + w - 1.0f, y + ch + 1.0f, 1.2f,
           active ? accent : hover ? kColSeafoam : 0x4A6A8288u);
    if (active) {
        d.rect(x + 1, y + 1, w - 2, 2.5f, accent);
        d.rect(x + 1, yb, w - 2, 2.0f, 0x0E151EFFu);
    } else {
        d.rect(x, yb, w, 1, line);
    }
    const char* tr = acv::i18n_ui(label);
    float sc_tab = 0.84f;
    float tw = d.measure(tr, sc_tab, true);
    const float max_tw = std::max(16.0f, w - 16.0f);
    if (tw > max_tw && tw > 0.0f) {
        sc_tab = std::max(0.66f, sc_tab * (max_tw / tw));
        tw = d.measure(tr, sc_tab, true);
    }
    const float th = static_cast<float>(ACV_UI_FONT_H) * sc_tab * d.text_scale;
    const float tx = x + std::max(8.f, (w - std::min(tw, max_tw)) * 0.5f);
    const float ty = y + (h - th) * 0.5f;
    const std::string caption = tr;
    const auto badge = caption.find(" (");
    if (badge != std::string::npos)
    {
        const std::string name = caption.substr(0, badge);
        d.raw_text(tx, ty, sc_tab, active || hover ? 0xF8FDFFFFu : kOlMuted, name.c_str(), max_tw);
        const float prefix = d.measure(name.c_str(), sc_tab, true);
        if (prefix < max_tw) {
            d.raw_text(tx + prefix, ty, sc_tab, active ? accent : kOlOr, caption.substr(badge).c_str(),
                       max_tw - prefix);
        }
    }
    else
        d.raw_text(tx, ty, sc_tab, active || hover ? 0xF8FDFFFFu : kOlMuted, tr, max_tw);
    if (pad)
        d.draw_focus_frame(x, y, w, h);
}

void draw_v_chevron(const DrawCtx &d, float cx, float y, float s, bool word = true,
                    uint32_t v_col = kOlOr, const char *word_str = "OVERED")
{
    const float vh = 40.0f * s;
    const float vw = (g_menu.v_chevron_w > 0 && g_menu.v_chevron_h > 0)
        ? (vh * static_cast<float>(g_menu.v_chevron_w) / static_cast<float>(g_menu.v_chevron_h))
        : (50.0f * s);
    if (g_menu.tex_v_chevron > 0) {
        /* Official ACV "V" emblem extracted at runtime from disc (or AA vector fallback) */
        d.image(g_menu.tex_v_chevron, cx - vw * 0.5f, y - 2.0f * s, vw, vh, v_col);
    } else {
        const float hw = 21 * s, y1 = y + 36 * s, yi = y1 - 6 * s, t = 3.5f * s;
        d.tri(cx - hw, y, cx - hw + t, y, cx, yi, v_col);
        d.tri(cx - hw, y, cx, yi, cx, y1, v_col);
        d.tri(cx + hw, y, cx + hw - t, y, cx, yi, v_col);
        d.tri(cx + hw, y, cx, yi, cx, y1, v_col);
    }
    if (word && word_str && word_str[0])
    {
        const float tw = acv_ui_text_width(word_str, s);
        const float tx = cx - tw * 0.5f;
        /* Soft drop shadow instead of hard pixel outline */
        d.text(tx + 1.5f, y + 10.5f * s + 1.5f, s, 0x04070AC8u, word_str);
        d.text(tx, y + 10.5f * s, s, kOlFg, word_str);
    }
}

/* Halo 3 Matchmaking-style night-lit Live Global Population Radar Map:
 * - Exact 2.389:1 fitted CRT projection (0.0 px dot-to-continent drift!)
 * - Night-lit phosphor continents + cyan coastline rim + sweeping radar line
 * - Glowing city-light population flare beacons (strictly sans location names/IPs). */
void draw_blade_map(const DrawCtx &d, float x, float y, float w, float h, bool enabled)
{
    d.grad(x, y, w, h, 0x050C13FFu, 0x03070BFFu);
    d.border(x, y, w, h, 1.0f, 0x263B4CFFu);

    const float footer_h = 24.0f;
    const float map_box_h = std::max(48.0f, h - footer_h);
    float mx = x + 3.0f, my = y + 3.0f, mw = w - 6.0f, mh = map_box_h - 4.0f;
    acv::tactical_map_fit_viewport(x + 3.0f, y + 3.0f, w - 6.0f, map_box_h - 4.0f, mx, my, mw, mh);

    if (g_menu.tex_grey_earth > 0) {
        d.image(g_menu.tex_grey_earth, mx, my, mw, mh, enabled ? 0xFFFFFFFFu : 0x7A90A090u);
    }

    auto clip_line = [&](float x0, float y0, float x1, float y1, uint32_t col) {
        const float dx = x1 - x0, dy = y1 - y0;
        float a = 0.0f, b = 1.0f;
        const float p[] = {-dx, dx, -dy, dy};
        const float q[] = {x0 - mx, mx + mw - x0, y0 - my, my + mh - y0};
        for (int i = 0; i < 4; ++i) {
            if (p[i] == 0.0f) {
                if (q[i] < 0.0f) return;
            } else {
                const float r = q[i] / p[i];
                if (p[i] < 0.0f) a = std::max(a, r);
                else             b = std::min(b, r);
            }
        }
        if (a <= b) {
            d.line(x0 + a * dx, y0 + a * dy, x0 + b * dx, y0 + b * dy, 1.0f, col);
        }
    };

    size_t count = 0;
    const auto *polys = acv::tactical_map_world_outlines(count);
    const uint32_t coast_col = enabled ? 0x46B8D466u : 0x32526438u;
    for (size_t i = 0; i < count; ++i) {
        for (size_t j = 1; j < polys[i].count; ++j) {
            float x0, y0, x1, y1;
            acv::tactical_map_project_viewport(polys[i].pts[j - 1].lon, polys[i].pts[j - 1].lat,
                                               mx, my, mw, mh, x0, y0);
            acv::tactical_map_project_viewport(polys[i].pts[j].lon, polys[i].pts[j].lat,
                                               mx, my, mw, mh, x1, y1);
            clip_line(x0, y0, x1, y1, coast_col);
        }
    }

    /* Subtle CRT horizontal phosphor scanlines over the radar glass */
    for (float sy_ln = my + 2.0f; sy_ln < my + mh - 1.0f; sy_ln += 4.0f) {
        d.rect(mx, sy_ln, mw, 1.0f, 0x0000001Eu);
    }
    d.acvd_micro_reticle(mx, my, mw, mh, enabled ? 0x32DEC888u : 0x3A526466u);

    const bool offline_mode = (acv::active_server_endpoint(g_menu.cfg).mode == acv::NetMode::Offline);
    const uint64_t now_ms = now_steady_ms_early();

    if (enabled && !offline_mode && mw > 40.0f) {
        /* Gentle Halo 3 horizontal radar sweep line */
        const float phase = static_cast<float>(now_ms % 9000ull) / 9000.0f;
        const float sx_pos = mx + phase * mw;
        const float trail_w = std::min(36.0f, sx_pos - mx);
        if (trail_w > 1.5f) {
            d.grad_h(sx_pos - trail_w, my + 1.0f, trail_w, mh - 2.0f, 0x32DEC800u, 0x32DEC822u);
        }
        d.rect(sx_pos, my + 1.0f, 1.2f, mh - 2.0f, 0x64F2DC48u);
    }

    const auto snap = acv::tactical_map_snapshot();
    if (enabled && !offline_mode) {
        const float pulse = 0.82f + 0.18f * std::sin(static_cast<float>(now_ms % 3200ull) * (6.2831853f / 3200.0f));
        for (const auto &dot : snap.regions) {
            float px_d = 0.0f, py_d = 0.0f;
            acv::tactical_map_project_viewport(dot.lon, dot.lat, mx, my, mw, mh, px_d, py_d);
            if (px_d >= mx + 4.0f && px_d <= mx + mw - 4.0f &&
                py_d >= my + 4.0f && py_d <= my + mh - 4.0f) {
                const bool has_ov = dot.overed_pilots > 0;
                const bool has_in = dot.independent_pilots > 0;
                const uint32_t halo_rgb = has_ov ? 0xFF8C2E00u : 0x32DEC800u;
                const uint32_t mid_rgb  = has_ov ? 0xFFB44C00u : 0x5CE8F800u;
                const float r = std::clamp(2.4f + std::sqrt(static_cast<float>(std::max(1, dot.pilots))) * 0.90f,
                                           2.8f, 6.2f);
                const uint32_t a_outer = static_cast<uint32_t>(std::lround(46.0f * pulse));
                const uint32_t a_mid   = static_cast<uint32_t>(std::lround(118.0f * pulse));
                /* Halo 3 city-light population flare: soft outer bloom + warm corona + white-hot core */
                d.rect(px_d - r - 4.5f, py_d - r - 4.5f, (r + 4.5f) * 2.0f, (r + 4.5f) * 2.0f, halo_rgb | a_outer);
                d.rect(px_d - r - 1.8f, py_d - r - 1.8f, (r + 1.8f) * 2.0f, (r + 1.8f) * 2.0f, mid_rgb | a_mid);
                d.rect(px_d - r * 0.75f, py_d - r * 0.75f, r * 1.5f, r * 1.5f, mid_rgb | 0xF2u);
                d.rect(px_d - 1.2f, py_d - 1.2f, 2.4f, 2.4f, has_ov ? 0xFFF8E6FFu : 0xEEFFFFFFu);
                if (has_ov && has_in) {
                    d.border(px_d - r - 2.6f, py_d - r - 2.6f, (r + 2.6f) * 2.0f, (r + 2.6f) * 2.0f, 1.0f, 0x32DEC8D8u);
                }
                if (dot.open_rooms > 0) {
                    d.border(px_d - r - 4.8f, py_d - r - 4.8f, (r + 4.8f) * 2.0f, (r + 4.8f) * 2.0f, 1.0f, 0x52CBE8B8u);
                }
                if (dot.in_match > 0) {
                    d.line(px_d - r - 5.5f, py_d, px_d + r + 5.5f, py_d, 1.1f, 0xFF645CC8u);
                    d.line(px_d, py_d - r - 5.5f, px_d, py_d + r + 5.5f, 1.1f, 0xFF645CC8u);
                }
            }
        }
    }

    /* Telemetry footer strip inside the radar bezel */
    const float fy = y + h - footer_h;
    d.rect(x + 1.0f, fy, w - 2.0f, footer_h - 1.0f, 0x05080CEEu);
    d.rect(x + 1.0f, fy, w - 2.0f, 1.0f, 0x243848FFu);
    if (!enabled) {
        d.rect(x + 10.0f, fy + 9.0f, 5.0f, 5.0f, kOlDim);
        d.text(x + 20.0f, fy + 5.0f, 0.72f, kOlMuted, "RADAR PAUSED  //  NO NETWORK POLLING", w - 30.0f);
    } else if (offline_mode) {
        d.rect(x + 10.0f, fy + 9.0f, 5.0f, 5.0f, kOlDim);
        d.text(x + 20.0f, fy + 5.0f, 0.72f, kOlMuted, "OFFLINE SOLO MODE  //  GLOBAL RADAR STANDBY", w - 30.0f);
    } else if (snap.valid) {
        char tbuf[160];
        std::snprintf(tbuf, sizeof(tbuf), "%d %s   |   OVERED: %d   |   INDEP: %d   |   LOBBIES: %d   |   SORTIES: %d",
                      snap.total_pilots,
                      snap.total_pilots == 1 ? "PILOT ONLINE" : "PILOTS ONLINE",
                      snap.overed_pilots, snap.independent_pilots, snap.open_rooms, snap.in_match);
        d.rect(x + 10.0f, fy + 9.0f, 5.0f, 5.0f, snap.total_pilots > 0 ? kColAmberTicker : kColSeafoam);
        d.text(x + 20.0f, fy + 5.0f, 0.70f, snap.total_pilots > 0 ? 0xF2E6CEFFu : kColCyanSoft, tbuf, w - 28.0f);
    } else {
        d.rect(x + 10.0f, fy + 9.0f, 5.0f, 5.0f, kColSeafoam);
        d.text(x + 20.0f, fy + 5.0f, 0.72f, kColCyanSoft, "OVERED.LINK GLOBAL RADAR  //  ACQUIRING TELEMETRY...", w - 30.0f);
    }
}

std::string format_pilots_online_count(int n)
{
    return std::to_string(n) + (n == 1 ? " PILOT ONLINE" : " PILOTS ONLINE");
}

std::string update_action_label()
{
    const auto st = acv::updater_get_status();
    if (g_menu.launch_blade == 2)
        return "UPDATES PAUSED";
    switch (st.state)
    {
    case acv::UpdateStatus::Checking:
        return "CHECKING...";
    case acv::UpdateStatus::UpdateAvailable:
        return "UPDATE " + st.latest_version;
    case acv::UpdateStatus::Downloading:
        return "DOWNLOADING " +
               std::to_string(st.total_bytes ? st.downloaded_bytes * 100 / st.total_bytes : 0) + "%";
    case acv::UpdateStatus::Verifying:
        return "VERIFYING...";
    case acv::UpdateStatus::Applying:
        return "APPLYING...";
    case acv::UpdateStatus::ReadyToRestart:
        return "RESTART TO APPLY";
    case acv::UpdateStatus::Failed:
        return "UPDATE FAILED - RETRY";
    case acv::UpdateStatus::Idle:
        return g_menu.cfg.check_updates ? "CHECK FOR UPDATES" : "AUTO-CHECK OFF";
    default:
        return "UP TO DATE";
    }
}

void draw_update_pill(const DrawCtx &d, float x, float y, float w, float h, int group = 0)
{
    const auto st = acv::updater_get_status();
    const bool paused = g_menu.launch_blade == 2;
    const bool available = st.state == acv::UpdateStatus::UpdateAvailable;
    const bool ready = st.state == acv::UpdateStatus::ReadyToRestart;
    const bool failed = st.state == acv::UpdateStatus::Failed;
    const bool downloading = st.state == acv::UpdateStatus::Downloading;
    const bool idle_manual = (st.state == acv::UpdateStatus::Idle);
    const bool busy = downloading || st.state == acv::UpdateStatus::Verifying ||
                      st.state == acv::UpdateStatus::Applying || st.state == acv::UpdateStatus::Checking;
    const bool enabled = !paused && (available || ready || failed || downloading || idle_manual);
    const uint32_t accent = paused      ? kOlDim
                            : available ? kOlOr
                            : ready     ? kOlOk
                            : failed    ? kOlErr
                            : busy      ? kColSeafoam
                            : idle_manual ? kColCyanSoft
                                        : kOlDim;
    bool pad = false;
    if (enabled)
        d.add_focus_hit(x, y, w, h, ACT_UPDATE_ACTION, 0, group, false, &pad);
    d.rect(x, y, w, h,
           paused      ? kOlBgDeep
           : available ? kOlOrBg
           : ready     ? kOlOkBg
           : failed    ? kOlErrBg
                       : kOlBgDeep);
    d.border(x, y, w, h, 1, paused || (!busy && !enabled) ? kOlLineSub : accent);
    if (downloading && !paused && st.total_bytes)
    {
        const float fraction = std::clamp(static_cast<float>(st.downloaded_bytes) / st.total_bytes, 0.f, 1.f);
        d.rect(x + 1, y + 1, (w - 2) * fraction, h - 2, kOlCyBg);
    }
    const std::string label = update_action_label();
    const char* tr = acv::i18n_ui(label.c_str());
    const float tw = d.measure(tr, 0.76f, true);
    const float th = static_cast<float>(ACV_UI_FONT_H) * 0.76f * d.text_scale;
    d.raw_text(x + std::max(8.f, (w - std::min(tw, w - 16.f)) * 0.5f), y + (h - th) * 0.5f,
               0.76f, accent, tr, w - 16.f);
    if (pad)
        d.draw_focus_frame(x, y, w, h);
}

[[maybe_unused]] void draw_world_mode_bar(const DrawCtx &d, float x, float y, float w)
{
    bool pad = false;
    const bool hover = d.add_focus_hit(x, y, w, 46, ACT_TOGGLE_WORLD_MODE, 0, 0, false, &pad);
    const bool on = g_menu.cfg.world_mode;
    d.acv_gloss_bar(x, y, w, 46, on, hover, true);
    if (on && !hover)
        d.border(x, y, w, 46, 1.0f, kOlOr);
    d.text(x + 14, y + 6, .92f, hover ? 0xFFF8F0FFu : kOlFg, "WORLD MODE", w - 130);
    d.text(x + 14, y + 26, .72f, on ? kColTitleOrange : kOlMuted,
           on ? "1 synced save per account - don't mix saves across PCs"
              : "OFF (Free Battle only) - ON binds 1 synced save per account",
           w - 130);
    d.text(x + w - 106, y + 16, .85f, on ? kOlOr : kOlMuted, on ? "ON" : "OFF", 36);
    d.rect(x + w - 64, y + 12, 52, 22, on ? kOlOrBg : 0x070B10FFu);
    d.border(x + w - 64, y + 12, 52, 22, 1, on ? kOlOr : kOlLineHi);
    d.rect(x + w - (on ? 32 : 60), y + 14, 18, 18, on ? kOlOr : kOlDim);
    if (pad)
        d.draw_focus_frame(x, y, w, 46);
}

[[maybe_unused]] void draw_profile_row(const DrawCtx &d, float x, float y, float w, float h, const acv::SaveProfileInfo &p,
                                       int index)
{
    bool pad = false;
    const bool hover = d.add_focus_hit(x, y, w, h, ACT_SELECT_PROFILE, index, 0, false, &pad);
    const bool active = p.id == g_menu.cfg.active_profile;
    d.acv_gloss_bar(x, y, w, h, active, hover, false);
    if (active && !hover)
        d.rect(x + 1, y + 1, 3, h - 2, kOlCy);
    d.text(x + 12, y + 9, .85f, kOlCy, active ? ">" : "o", 16);
    d.text(x + 32, y + 9, .85f, hover || active ? 0xF8FDFFFFu : kOlFg, p.display_name.c_str(), 180);
    const std::string tag = acv::format_profile_save_badge(p);
    if (!tag.empty())
        d.text(x + 220, y + 9, .8f, p.world_synced ? kOlOr : kOlCy, ("[" + tag + "]").c_str(), w - 364);
    d.text(x + w - 136, y + 10, .7f, kOlDim, p.mtime_str.c_str(), 124);
    if (pad)
        d.draw_focus_frame(x, y, w, h);
}

/* Transient floating status / alert toast pill (appears ONLY briefly when an action
 * or error fires; completely invisible when idle). */
void draw_floating_status_toast_locked(const DrawCtx& d)
{
    if (g_menu.status_msg.empty()) return;
    const uint64_t now = now_steady_ms();
    const uint64_t ttl = g_menu.status_is_err ? 5500ull : 3600ull;
    const uint64_t age = (now >= g_menu.status_set_ms) ? (now - g_menu.status_set_ms) : 0ull;
    if (age >= ttl) return;

    float alpha = 1.0f;
    if (age < 160ull) alpha = static_cast<float>(age) / 160.0f;
    else if (age > ttl - 380ull) alpha = static_cast<float>(ttl - age) / 380.0f;
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    if (alpha <= 0.01f) return;

    DrawCtx td = d;
    td.dx = 0.0f;
    td.dy = (1.0f - alpha) * 6.0f;
    td.opacity = alpha;

    const char* tag = acv::i18n_ui(g_menu.status_is_err ? "ALERT" : "STATUS");
    const char* msg_tr = acv::i18n_ui(g_menu.status_msg.c_str());
    const uint32_t acc = g_menu.status_is_err ? kColDangerHover : kColSeafoam;
    const float tag_w = td.measure(tag, 0.72f, true) + 14.0f;
    const float msg_w = std::min(620.0f, td.measure(msg_tr, 0.80f, true));
    const float w = std::clamp(tag_w + msg_w + 42.0f, 240.0f, 740.0f);
    const float h = 34.0f;
    /* In PrebootMenu, dock top-center below the MFD header trench so toasts never cover
     * the lower-right Pilot Dossier, Discord toggle, or changelog action buttons! */
    const float x = (g_menu.mode == Mode::PrebootMenu) ? ((1280.0f - w) * 0.5f) : (1230.0f - w);
    const float y = (g_menu.mode == Mode::PrebootMenu) ? 60.0f : 576.0f;

    td.rect(x - 3.0f, y - 2.0f, w + 6.0f, h + 6.0f, 0x02040878u);
    td.grad(x, y, w, h, 0x0E1720F6u, 0x060A0FFAu);
    td.border(x, y, w, h, 1.0f, acc);
    td.rect(x + 1.0f, y + 1.0f, 3.0f, h - 2.0f, acc);
    td.rect(x + 12.0f, y + 8.0f, tag_w, 18.0f, g_menu.status_is_err ? kOlErrBg : kOlCyBg);
    td.border(x + 12.0f, y + 8.0f, tag_w, 18.0f, 1.0f, acc);
    const float th_tag = static_cast<float>(ACV_UI_FONT_H) * 0.72f * td.text_scale;
    const float th_msg = static_cast<float>(ACV_UI_FONT_H) * 0.80f * td.text_scale;
    td.raw_text(x + 18.0f, y + (h - th_tag) * 0.5f, 0.72f, acc, tag, tag_w - 8.0f);
    td.raw_text(x + 22.0f + tag_w, y + (h - th_msg) * 0.5f, 0.80f,
                g_menu.status_is_err ? 0xFFA8A4FFu : 0xF0F8FFFFu,
                msg_tr, w - tag_w - 34.0f);
}

/* Delayed floating hover tooltip (in-game overlay only; pre-boot screens route all
 * contextual help straight into the zero-occlusion bottom MFD amber ticker). */
void draw_delayed_hover_tooltip_locked(const DrawCtx& d, bool in_game)
{
    if (!in_game) return;
    if (g_menu.modal != ModalKind::None) return;
    if (!g_menu.hover_tip_armed || g_menu.hover_tip_action == ACT_NONE) return;
    const uint64_t now = now_steady_ms();
    constexpr uint64_t kHoverDelayMs = 850ull;
    constexpr float    kFadeMs       = 180.0f;
    if (now < g_menu.hover_tip_since_ms + kHoverDelayMs) return;

    auto tip = acv::menu_action_tooltip(g_menu.hover_tip_action, g_menu.hover_tip_param, in_game);
    if (!tip.valid()) return;
    tip.badge = acv::i18n_ui(tip.badge);
    tip.title = acv::i18n_ui(tip.title);
    tip.line1 = acv::i18n_ui(tip.line1);
    tip.line2 = tip.line2 ? acv::i18n_ui(tip.line2) : "";

    const float raw_a = static_cast<float>(now - (g_menu.hover_tip_since_ms + kHoverDelayMs)) / kFadeMs;
    const float alpha = std::clamp(raw_a, 0.0f, 1.0f);
    const float ease  = 1.0f - (1.0f - alpha) * (1.0f - alpha) * (1.0f - alpha);
    if (ease <= 0.01f) return;

    const bool has_l2 = (tip.line2 && tip.line2[0] != '\0');
    const float sc_title = 0.80f, sc_body = 0.78f;
    const float bw = acv_ui_text_width(tip.badge, 0.70f) + 12.0f;
    const float w_head = bw + 10.0f + acv_ui_text_width(tip.title, sc_title);
    const float w_l1 = acv_ui_text_width(tip.line1, sc_body);
    const float w_l2 = has_l2 ? acv_ui_text_width(tip.line2, sc_body) : 0.0f;
    const float tw = std::clamp(std::max({w_head, w_l1, w_l2}) + 28.0f, 240.0f, 620.0f);
    const float th = has_l2 ? 72.0f : 52.0f;

    /* For mouse hover, anchor gracefully near cursor; for gamepad focus, anchor cleanly
     * in the open margin below/above the focused widget without blocking neighbor buttons. */
    float tx = 0.0f, ty = 0.0f;
    bool flipped_up = false;
    if (!g_menu.nav.pad_focus_active()) {
        tx = std::clamp(d.mx + 16.0f, 16.0f, 1264.0f - tw);
        ty = d.my + 22.0f;
        if (ty + th > 704.0f) {
            ty = d.my - th - 14.0f;
            flipped_up = true;
        }
    } else if (g_menu.hover_tip_h > 200.0f) {
        tx = std::clamp(640.0f - tw * 0.5f, 16.0f, 1264.0f - tw);
        ty = 564.0f;
    } else {
        tx = std::clamp(g_menu.hover_tip_x + (g_menu.hover_tip_w - tw) * 0.5f, 16.0f, 1264.0f - tw);
        ty = g_menu.hover_tip_y + g_menu.hover_tip_h + 10.0f;
        if (ty + th > 704.0f) {
            ty = g_menu.hover_tip_y - th - 10.0f;
            flipped_up = true;
        }
    }
    ty = std::clamp(ty, 14.0f, 704.0f - th);

    DrawCtx td = d;
    td.dx = 0.0f;
    td.dy = (1.0f - ease) * (flipped_up ? 5.0f : -5.0f);
    td.opacity = ease;

    const uint32_t acc = tip.is_restart ? kColTitleOrange : kColCyan;
    td.rect(tx - 3.0f, ty - 2.0f, tw + 6.0f, th + 6.0f, 0x02040872u);
    td.grad(tx, ty, tw, th, 0x0C1520F4u, 0x060A10F8u);
    td.border(tx, ty, tw, th, 1.0f, 0x3A5870EEu);
    td.rect(tx + 1.0f, ty + 1.0f, tw - 2.0f, 2.0f, acc);

    td.rect(tx + 12.0f, ty + 9.0f, bw, 16.0f, tip.is_restart ? kOlOrBg : kOlCyBg);
    td.border(tx + 12.0f, ty + 9.0f, bw, 16.0f, 1.0f, acc);
    td.text(tx + 18.0f, ty + 11.0f, 0.70f, acc, tip.badge, bw - 8.0f);
    td.text(tx + 20.0f + bw, ty + 10.0f, sc_title, tip.is_restart ? kColTitleOrange : 0xB8F0FFFFu,
            tip.title, tw - bw - 32.0f);
    td.text(tx + 12.0f, ty + 31.0f, sc_body, kColText, tip.line1, tw - 24.0f);
    if (has_l2) {
        td.text(tx + 12.0f, ty + 50.0f, sc_body, kColTextDim, tip.line2, tw - 24.0f);
    }
}

void draw_ingame_online_page_locked(const DrawCtx& d, float px, float top_y, float grp_h);
void draw_ingame_controls_page_locked(const DrawCtx& d, float px, float pw, float top_y, float grp_h);

std::string format_au_short(uint32_t au)
{
    std::string raw = std::to_string(au);
    std::string out;
    const size_t n = raw.size();
    for (size_t i = 0; i < n; ++i) {
        if (i > 0 && (n - i) % 3 == 0) out.push_back(',');
        out.push_back(raw[i]);
    }
    return out + " Au";
}

std::string format_playtime_short(float sec)
{
    if (sec <= 1.0f) return "0m";
    const unsigned total_min = static_cast<unsigned>(sec / 60.0f);
    const unsigned hrs = total_min / 60u;
    const unsigned mins = total_min % 60u;
    char buf[32];
    if (hrs > 0) std::snprintf(buf, sizeof(buf), "%uh %02um", hrs, mins);
    else std::snprintf(buf, sizeof(buf), "%um", std::max(1u, mins));
    return buf;
}

bool read_gprog_emblem_blob(const std::string& profile_dir, std::vector<uint8_t>& out_blob)
{
    out_blob.clear();
    if (profile_dir.empty()) return false;
    namespace fs = std::filesystem;
    std::error_code ec;
    auto read_at = [&](const fs::path& fp, size_t off, size_t len) -> bool {
        std::error_code fec;
        if (fs::is_symlink(fp, fec) || fec) return false;
        if (!fs::is_regular_file(fp, fec) || fec) return false;
        const auto fsz = fs::file_size(fp, fec);
        if (fec || fsz < off + len) return false;
        std::ifstream in(fp, std::ios::binary);
        if (!in.is_open()) return false;
        in.seekg(static_cast<std::streamoff>(off), std::ios::beg);
        out_blob.resize(len);
        in.read(reinterpret_cast<char*>(out_blob.data()), static_cast<std::streamsize>(len));
        if (in.gcount() != static_cast<std::streamsize>(len)) {
            out_blob.clear();
            return false;
        }
        return true;
    };
    constexpr size_t kEmblemSize = 0x70Cu;
    /* ACV: BLUS30516GAMEDAT0C8/GPROG.DAT @ 0x1D170 + 0x5E98 = 0x23008 */
    if (read_at(fs::path(profile_dir) / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", 0x23008u, kEmblemSize)) {
        return true;
    }
    /* ACVD: BLUS31194GAME20C8/DESIGN.DAT @ 0x00E0 + 0x5E98 = 0x5F78 */
    if (read_at(fs::path(profile_dir) / "BLUS31194GAME20C8" / "DESIGN.DAT", 0x5F78u, kEmblemSize)) {
        return true;
    }
    return false;
}

void ensure_launcher_art_locked(AcvUiDraw* ui)
{
    if (!ui) return;
    if (g_menu.launcher_art_loaded) return;
    g_menu.launcher_art_loaded = true;
    const auto paths = acv::resolve_active_paths(g_menu.cfg);
    std::vector<uint8_t> rgba;
    if (acv::tactical_map_rasterize_grey_earth(860, 360, rgba) && rgba.size() == 860u * 360u * 4u) {
        g_menu.tex_grey_earth = acv_ui_tex_upload_rgba8(ui, 1, 860, 360, rgba.data());
    }
    const std::string& acv_gd = !g_menu.cfg.acv_gamedata_root.empty()
        ? g_menu.cfg.acv_gamedata_root : g_menu.cfg.gamedata_root;
    int lw = 0, lh = 0;
    if (acv::load_official_acv_logo_rgba8(false, lw, lh, rgba, acv_gd, paths.app_dir) &&
        lw > 0 && lh > 0 && rgba.size() == static_cast<size_t>(lw) * static_cast<size_t>(lh) * 4u) {
        g_menu.tex_acv_logo = acv_ui_tex_upload_rgba8(ui, 3, static_cast<unsigned>(lw), static_cast<unsigned>(lh), rgba.data());
        g_menu.acv_logo_w = lw;
        g_menu.acv_logo_h = lh;
        g_menu.acv_logo_rgba = rgba;
        if (g_menu.ac_preview) {
            acv_ac_preview_set_logo(g_menu.ac_preview, g_menu.acv_logo_rgba.data(),
                                    static_cast<unsigned>(lw), static_cast<unsigned>(lh));
        }
    }
    std::string acvd_gd;
    if (!paths.data_dir.empty()) {
        acvd_gd = acv::setup::path_u8(acv::setup::u8_path(paths.data_dir) / "acvd" / "gamedata");
    } else if (g_menu.cfg.save_title_is_acvd && !g_menu.cfg.gamedata_root.empty()) {
        acvd_gd = g_menu.cfg.gamedata_root;
    }
    int vdlw = 0, vdlh = 0;
    if (acv::load_official_acvd_logo_rgba8(vdlw, vdlh, rgba, acvd_gd, paths.app_dir) &&
        vdlw > 0 && vdlh > 0 && rgba.size() == static_cast<size_t>(vdlw) * static_cast<size_t>(vdlh) * 4u) {
        g_menu.tex_acvd_logo = acv_ui_tex_upload_rgba8(ui, 9, static_cast<unsigned>(vdlw), static_cast<unsigned>(vdlh), rgba.data());
        g_menu.acvd_logo_w = vdlw;
        g_menu.acvd_logo_h = vdlh;
        g_menu.acvd_logo_rgba = rgba;
        if (g_menu.acvd_preview) {
            acv_ac_preview_set_logo(g_menu.acvd_preview, g_menu.acvd_logo_rgba.data(),
                                    static_cast<unsigned>(vdlw), static_cast<unsigned>(vdlh));
        }
    }
    int vw = 0, vh = 0;
    if (acv::load_official_acv_logo_rgba8(true, vw, vh, rgba, acv_gd, paths.app_dir) &&
        vw > 0 && vh > 0 && rgba.size() == static_cast<size_t>(vw) * static_cast<size_t>(vh) * 4u) {
        g_menu.tex_v_chevron = acv_ui_tex_upload_rgba8(ui, 5, static_cast<unsigned>(vw), static_cast<unsigned>(vh), rgba.data());
        g_menu.v_chevron_w = vw;
        g_menu.v_chevron_h = vh;
    } else {
        acv::render_v_chevron_rgba8(256, 192, rgba);
        if (rgba.size() == 256u * 192u * 4u) {
            g_menu.tex_v_chevron = acv_ui_tex_upload_rgba8(ui, 5, 256, 192, rgba.data());
            g_menu.v_chevron_w = 256;
            g_menu.v_chevron_h = 192;
        }
    }
}

void clear_ac_3d_preview_pending_state()
{
    std::lock_guard<std::mutex> plk(g_menu.ac_preview_mtx);
    g_menu.ac_preview_pending_scene.reset();
    g_menu.ac_preview_pending_key.clear();
    g_menu.ac_preview_pending_done = false;
    g_menu.ac_preview_worker_busy  = false;
}

void release_ac_3d_preview_render_thread_locked()
{
    clear_ac_3d_preview_pending_state();
    g_menu.ac_preview_inflight_key.clear();
    if (!g_menu.ac_preview) return;
    if (g_menu.ui && g_menu.ac_preview_3d_bound) {
        if (!acv_ui_wait_idle(g_menu.ui)) {
            /* Keep external RTTs alive while overlay GPU submissions could still read them. */
            return;
        }
        acv_ui_tex_free(g_menu.ui, 2);
        acv_ui_tex_free(g_menu.ui, 4);
        g_menu.tex_acv_head = 0;
        g_menu.tex_acv_full = 0;
    }
    g_menu.ac_preview_3d_bound = false;
    acv_ac_preview_destroy(g_menu.ac_preview);
    g_menu.ac_preview = nullptr;
    g_menu.ac_preview_loaded_key.clear();
}

void pick_ac_preview_gprog_locked(std::string* out_path, std::string* out_key)
{
    out_path->clear();
    out_key->clear();
    namespace fs = std::filesystem;

    auto try_dir = [&](const fs::path& dir) -> bool {
        if (dir.empty()) return false;
        const fs::path gp = dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT";
        std::error_code ec;
        if (fs::is_symlink(gp, ec) || ec) return false;
        if (!fs::is_regular_file(gp, ec) || ec) return false;
        const auto fsz = fs::file_size(gp, ec);
        if (ec || fsz < 0x24000u) return false;
        const auto mt = fs::last_write_time(gp, ec);
        const auto mt_ticks = ec ? 0ll : static_cast<long long>(mt.time_since_epoch().count());
        const auto u8 = gp.u8string();
        out_path->assign(reinterpret_cast<const char*>(u8.data()), u8.size());
        *out_key = *out_path + "|" + std::to_string(mt_ticks) + "|" + std::to_string(fsz);
        return true;
    };
    auto try_prof = [&](const acv::SaveProfileInfo& p) -> bool {
        if (!p.has_save || p.path.empty()) return false;
        return try_dir(acv::setup::u8_path(p.path));
    };

    /* On ACV PlaySelect, dynamically populate the 3D Hangar with whichever save slot
     * is currently hovered by mouse or focused by gamepad/keyboard! */
    if (g_menu.preboot_screen == PrebootScreen::PlaySelect &&
        g_menu.selected_title == overed::TitleId::Acv) {
        if (g_menu.preview_target_empty_slot) {
            return;
        }
        if (!g_menu.preview_target_profile_id.empty()) {
            for (const auto& p : g_menu.cfg.profiles) {
                if (p.id == g_menu.preview_target_profile_id) {
                    (void)try_prof(p);
                    return;
                }
            }
        }
    }

    const auto paths = acv::resolve_active_paths(g_menu.cfg);
    const fs::path acv_gd = !g_menu.cfg.acv_gamedata_root.empty()
        ? acv::setup::u8_path(g_menu.cfg.acv_gamedata_root)
        : (acv::setup::u8_path(paths.data_dir) / "gamedata");

    if (!g_menu.cfg.save_title_is_acvd) {
        if (g_menu.cfg.rpcn_verified) {
            const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
                ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
            const std::string ov_host = "v.overed.link";
            const int widx = acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host);
            if (widx >= 0 && widx < static_cast<int>(g_menu.cfg.profiles.size())) {
                if (try_prof(g_menu.cfg.profiles[static_cast<size_t>(widx)])) return;
            }
        }
        for (const auto& p : g_menu.cfg.profiles) {
            if (p.id == g_menu.cfg.active_profile && try_prof(p)) return;
        }
        for (const auto& p : g_menu.cfg.profiles) {
            if (try_prof(p)) return;
        }
    } else {
        /* When save_title_is_acvd is active (e.g. returning to GameHub after ACVD),
         * still resolve ACV's 3D Hangar AC directly from ACV's gamedata root! */
        const std::string& acv_act = g_menu.cfg.acv_active_profile;
        if (!acv_act.empty() && acv_act != "default") {
            if (try_dir(acv_gd / "profiles" / acv::setup::u8_path(acv_act))) return;
        }
        if (try_dir(acv_gd / "savedata")) return;
        std::error_code ec;
        for (fs::directory_iterator it(acv_gd / "profiles", ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec) && try_dir(it->path())) return;
        }
    }
}

void tick_ac_3d_preview_locked(unsigned frame_index, uint64_t anim_now)
{
    if (!g_menu.ui || g_menu.mode != Mode::PrebootMenu) return;
    const bool want_head = (g_menu.preboot_screen == PrebootScreen::GameHub);
    const bool want_full = (g_menu.preboot_screen == PrebootScreen::PlaySelect);
    if (!want_head && !want_full) return;

    /* 1. Discover disc USRDIR once (cached). If no local ACV disc is installed, stay on 2D art. */
    if (!g_menu.ac_preview_usrdir_probed) {
        g_menu.ac_preview_usrdir_probed = true;
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const std::string& acv_gd = !g_menu.cfg.acv_gamedata_root.empty()
            ? g_menu.cfg.acv_gamedata_root : g_menu.cfg.gamedata_root;
        const auto found = acv::discover_acv_usrdir(acv_gd, paths.app_dir);
        if (!found.empty()) {
            const auto u8 = found.u8string();
            g_menu.ac_preview_usrdir.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
        }
    }
    if (g_menu.ac_preview_usrdir.empty()) return;

    /* 2. Consume completed background AC assembly if ready and upload to GPU. */
    std::unique_ptr<acv::AcRenderScene> ready_scene;
    std::string ready_key;
    bool worker_busy = false;
    bool finished_ok = false;
    {
        std::lock_guard<std::mutex> plk(g_menu.ac_preview_mtx);
        worker_busy = g_menu.ac_preview_worker_busy;
        if (g_menu.ac_preview_pending_done) {
            ready_scene = std::move(g_menu.ac_preview_pending_scene);
            ready_key   = std::move(g_menu.ac_preview_pending_key);
            g_menu.ac_preview_pending_done = false;
            finished_ok = true;
        }
    }
    if (finished_ok) {
        g_menu.ac_preview_inflight_key.clear();
        g_menu.ac_preview_loaded_key = ready_key;
        if (ready_scene && ready_scene->valid()) {
            if (!g_menu.ac_preview) {
                g_menu.ac_preview = acv_ac_preview_create(
                    rsx_d3d12_device(), rsx_d3d12_queue(), rsx_d3d12_back_buffer_count());
                if (g_menu.ac_preview) {
                    if (g_menu.acv_logo_rgba.empty()) {
                        const auto paths = acv::resolve_active_paths(g_menu.cfg);
                        const std::string& acv_gd = !g_menu.cfg.acv_gamedata_root.empty()
                            ? g_menu.cfg.acv_gamedata_root : g_menu.cfg.gamedata_root;
                        int lw = 0, lh = 0;
                        std::vector<uint8_t> lrgba;
                        if (acv::load_official_acv_logo_rgba8(false, lw, lh, lrgba, acv_gd, paths.app_dir) &&
                            lw > 0 && lh > 0 && lrgba.size() == static_cast<size_t>(lw) * static_cast<size_t>(lh) * 4u) {
                            g_menu.acv_logo_w = lw;
                            g_menu.acv_logo_h = lh;
                            g_menu.acv_logo_rgba = std::move(lrgba);
                        }
                    }
                    if (!g_menu.acv_logo_rgba.empty() && g_menu.acv_logo_w > 0 && g_menu.acv_logo_h > 0) {
                        acv_ac_preview_set_logo(g_menu.ac_preview, g_menu.acv_logo_rgba.data(),
                                                static_cast<unsigned>(g_menu.acv_logo_w),
                                                static_cast<unsigned>(g_menu.acv_logo_h));
                    }
                }
            }
            if (g_menu.ac_preview) {
                std::vector<AcvAcPreviewSubmesh> sms;
                sms.reserve(ready_scene->submeshes.size());
                for (const auto& s : ready_scene->submeshes) {
                    AcvAcPreviewSubmesh gs{};
                    gs.vertex_offset  = s.vertex_offset;
                    gs.vertex_count   = s.vertex_count;
                    gs.index_offset   = s.index_offset;
                    gs.index_count    = s.index_count;
                    gs.material_index = s.material_index;
                    sms.push_back(gs);
                }
                static_assert(sizeof(acv::AcVertex) == sizeof(AcvAcPreviewVertex),
                              "AcVertex and AcvAcPreviewVertex must match layout");
                std::vector<AcvAcPreviewMaterial> mats;
                mats.reserve(ready_scene->materials.size());
                for (const auto& m : ready_scene->materials) {
                    AcvAcPreviewMaterial gm{};
                    gm.diffuse_tex = m.diffuse_tex;
                    gm.mask_tex    = m.mask_tex;
                    gm.normal_tex  = m.normal_tex;
                    gm.spec_tex    = m.spec_tex;
                    gm.decal_tex   = m.decal_tex;
                    for (int k = 0; k < 6; ++k) gm.paint_rgba[k] = m.paint_rgba[k];
                    gm.extra_rgba  = m.extra_rgba;
                    gm.is_emissive = m.is_emissive ? 1 : 0;
                    mats.push_back(gm);
                }
                std::vector<AcvAcPreviewTexture> texs;
                texs.reserve(ready_scene->textures.size());
                for (const auto& t : ready_scene->textures) {
                    AcvAcPreviewTexture gt{};
                    gt.width  = t.width;
                    gt.height = t.height;
                    gt.rgba   = t.rgba.data();
                    texs.push_back(gt);
                }
                AcvAcPreviewSceneDesc desc{};
                desc.vertices       = reinterpret_cast<const AcvAcPreviewVertex*>(ready_scene->vertices.data());
                desc.vertex_count   = static_cast<uint32_t>(ready_scene->vertices.size());
                desc.indices        = ready_scene->indices.data();
                desc.index_count    = static_cast<uint32_t>(ready_scene->indices.size());
                desc.submeshes      = sms.data();
                desc.submesh_count  = static_cast<uint32_t>(sms.size());
                desc.materials      = mats.data();
                desc.material_count = static_cast<uint32_t>(mats.size());
                desc.textures       = texs.data();
                desc.texture_count  = static_cast<uint32_t>(texs.size());
                std::memcpy(desc.full_bb_min, ready_scene->full_bb_min, sizeof(desc.full_bb_min));
                std::memcpy(desc.full_bb_max, ready_scene->full_bb_max, sizeof(desc.full_bb_max));
                std::memcpy(desc.bust_bb_min, ready_scene->bust_bb_min, sizeof(desc.bust_bb_min));
                std::memcpy(desc.bust_bb_max, ready_scene->bust_bb_max, sizeof(desc.bust_bb_max));
                std::memcpy(desc.head_center, ready_scene->head_center, sizeof(desc.head_center));
                desc.head_radius    = ready_scene->head_radius;

                bool bound_ok = false;
                if (acv_ac_preview_upload_scene(g_menu.ac_preview, &desc)) {
                    unsigned hw = 0, hh = 0, fw = 0, fh = 0;
                    void* hres = acv_ac_preview_head_resource(g_menu.ac_preview, &hw, &hh);
                    void* fres = acv_ac_preview_full_resource(g_menu.ac_preview, &fw, &fh);
                    if (hres && fres) {
                        if (acv_ui_tex_bind_external_srv(g_menu.ui, 2, hres, hw, hh) == 2 &&
                            acv_ui_tex_bind_external_srv(g_menu.ui, 4, fres, fw, fh) == 4) {
                            g_menu.tex_acv_head = 2;
                            g_menu.tex_acv_full = 4;
                            g_menu.ac_preview_3d_bound = true;
                            g_menu.ac_preview_ac_name = ready_scene->ac_name;
                            if (g_menu.ac_preview_start_ms == 0) g_menu.ac_preview_start_ms = anim_now;
                            std::printf("[ACV-3D] Live 3D AC ready: %s (%zu verts, %zu tris, %zu tex)\n",
                                        ready_scene->ac_name.c_str(), ready_scene->vertices.size(),
                                        ready_scene->indices.size() / 3, ready_scene->textures.size());
                            std::fflush(stdout);
                            bound_ok = true;
                        }
                    }
                }
                if (!bound_ok && g_menu.ac_preview_3d_bound) {
                    acv_ui_tex_free(g_menu.ui, 2);
                    acv_ui_tex_free(g_menu.ui, 4);
                    g_menu.tex_acv_head = 0;
                    g_menu.tex_acv_full = 0;
                    g_menu.ac_preview_3d_bound = false;
                    g_menu.ac_preview_ac_name.clear();
                }
            }
        } else {
            /* New save failed to load/assemble: clear any stale preview from a previous profile. */
            if (g_menu.ui && g_menu.ac_preview_3d_bound) {
                acv_ui_tex_free(g_menu.ui, 2);
                acv_ui_tex_free(g_menu.ui, 4);
                g_menu.tex_acv_head = 0;
                g_menu.tex_acv_full = 0;
            }
            g_menu.ac_preview_3d_bound = false;
            g_menu.ac_preview_ac_name.clear();
        }
    }

    /* 3. Kick off background assembly if active profile / save changed.
     * If no player save exists, keep the card clean (centered ACV logo only — no default AC). */
    std::string gprog_path, want_key;
    pick_ac_preview_gprog_locked(&gprog_path, &want_key);
    if (gprog_path.empty() || want_key.empty()) {
        if (!worker_busy && (g_menu.ac_preview_3d_bound || !g_menu.ac_preview_loaded_key.empty())) {
            if (g_menu.ui && g_menu.ac_preview_3d_bound) {
                acv_ui_tex_free(g_menu.ui, 2);
                acv_ui_tex_free(g_menu.ui, 4);
                g_menu.tex_acv_head = 0;
                g_menu.tex_acv_full = 0;
            }
            g_menu.ac_preview_3d_bound = false;
            g_menu.ac_preview_loaded_key.clear();
            g_menu.ac_preview_ac_name.clear();
        }
        return;
    }
    if (!worker_busy && want_key != g_menu.ac_preview_loaded_key &&
        want_key != g_menu.ac_preview_inflight_key) {
        if (g_menu.ac_preview_thread.joinable()) {
            g_menu.ac_preview_thread.join();
        }
        g_menu.ac_preview_inflight_key = want_key;
        {
            std::lock_guard<std::mutex> plk(g_menu.ac_preview_mtx);
            g_menu.ac_preview_worker_busy = true;
        }
        const std::string usrdir_copy = g_menu.ac_preview_usrdir;
        try {
            g_menu.ac_preview_thread = std::thread([usrdir_copy, gprog_path, want_key]() {
                std::unique_ptr<acv::AcRenderScene> scene;
                try {
                    acv::AcEquippedLoadout parsed;
                    const std::filesystem::path gp(reinterpret_cast<const char8_t*>(gprog_path.c_str()));
                    if (acv::load_gprog_ac_loadout_file(gp, &parsed, nullptr)) {
                        auto built = std::make_unique<acv::AcRenderScene>();
                        const std::filesystem::path ud(reinterpret_cast<const char8_t*>(usrdir_copy.c_str()));
                        if (acv::assemble_ac_render_scene(ud, parsed, built.get(), nullptr)) {
                            scene = std::move(built);
                        }
                    }
                } catch (...) {
                    scene.reset();
                }
                std::lock_guard<std::mutex> plk(g_menu.ac_preview_mtx);
                g_menu.ac_preview_pending_scene = std::move(scene);
                g_menu.ac_preview_pending_key   = want_key;
                g_menu.ac_preview_pending_done  = true;
                g_menu.ac_preview_worker_busy   = false;
            });
        } catch (...) {
            g_menu.ac_preview_inflight_key.clear();
            std::lock_guard<std::mutex> plk(g_menu.ac_preview_mtx);
            g_menu.ac_preview_worker_busy = false;
        }
    }

    /* 4. Render only the currently visible offscreen 3D view(s) onto the GPU queue. */
    if (g_menu.ac_preview && g_menu.ac_preview_3d_bound && acv_ac_preview_has_scene(g_menu.ac_preview)) {
        const float t_sec = (g_menu.ac_preview_start_ms > 0 && anim_now >= g_menu.ac_preview_start_ms)
            ? static_cast<float>(anim_now - g_menu.ac_preview_start_ms) * 0.001f : 0.0f;
        acv_ac_preview_render(g_menu.ac_preview, frame_index, t_sec, want_head ? 1 : 0, want_full ? 1 : 0);
    }
}

void clear_acvd_3d_preview_pending_state()
{
    std::lock_guard<std::mutex> plk(g_menu.acvd_preview_mtx);
    g_menu.acvd_preview_pending_scene.reset();
    g_menu.acvd_preview_pending_key.clear();
    g_menu.acvd_preview_pending_done = false;
    g_menu.acvd_preview_worker_busy  = false;
}

void release_acvd_3d_preview_render_thread_locked()
{
    clear_acvd_3d_preview_pending_state();
    g_menu.acvd_preview_inflight_key.clear();
    if (!g_menu.acvd_preview) return;
    if (g_menu.ui && g_menu.acvd_preview_3d_bound) {
        if (!acv_ui_wait_idle(g_menu.ui)) {
            return;
        }
        acv_ui_tex_free(g_menu.ui, 6);
        acv_ui_tex_free(g_menu.ui, 8);
        g_menu.tex_acvd_head = 0;
        g_menu.tex_acvd_full = 0;
    }
    g_menu.acvd_preview_3d_bound = false;
    acv_ac_preview_destroy(g_menu.acvd_preview);
    g_menu.acvd_preview = nullptr;
    g_menu.acvd_preview_loaded_key.clear();
}

void pick_acvd_preview_design_locked(std::string* out_path, std::string* out_key)
{
    out_path->clear();
    out_key->clear();
    namespace fs = std::filesystem;
    auto try_dir = [&](const fs::path& dir) -> bool {
        if (dir.empty()) return false;
        const fs::path dp = dir / "BLUS31194GAME20C8" / "DESIGN.DAT";
        std::error_code ec;
        if (fs::is_symlink(dp, ec) || ec) return false;
        if (!fs::is_regular_file(dp, ec) || ec) return false;
        const auto fsz = fs::file_size(dp, ec);
        if (ec || fsz < 0xA698u) return false;
        const auto mt = fs::last_write_time(dp, ec);
        const auto mt_ticks = ec ? 0ll : static_cast<long long>(mt.time_since_epoch().count());
        const auto u8 = dp.u8string();
        out_path->assign(reinterpret_cast<const char*>(u8.data()), u8.size());
        *out_key = *out_path + "|" + std::to_string(mt_ticks) + "|" + std::to_string(fsz);
        return true;
    };

    /* On ACVD PlaySelect, dynamically populate the 3D Hangar with whichever save slot
     * is currently hovered by mouse or focused by gamepad/keyboard! */
    if (g_menu.preboot_screen == PrebootScreen::PlaySelect &&
        g_menu.selected_title == overed::TitleId::Acvd) {
        if (g_menu.preview_target_empty_slot) {
            return;
        }
        if (!g_menu.preview_target_profile_id.empty()) {
            for (const auto& p : g_menu.cfg.profiles) {
                if (p.id == g_menu.preview_target_profile_id) {
                    if (p.has_save && !p.path.empty()) (void)try_dir(acv::setup::u8_path(p.path));
                    return;
                }
            }
        }
    }

    const auto paths = acv::resolve_active_paths(g_menu.cfg);
    const fs::path vd_gd = overed::title_root_dir(acv::setup::u8_path(paths.data_dir), overed::TitleId::Acvd) / "gamedata";
    if (g_menu.cfg.save_title_is_acvd && g_menu.cfg.rpcn_verified) {
        const std::string vd_acct = !acv::active_world_account(g_menu.cfg).empty()
            ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
        const int widx = acv::find_world_profile_for_account(g_menu.cfg, vd_acct, "vd.overed.link");
        if (widx >= 0 && widx < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& wp = g_menu.cfg.profiles[static_cast<size_t>(widx)];
            if (wp.has_save && !wp.path.empty() && try_dir(acv::setup::u8_path(wp.path))) return;
        }
    }
    const std::string active_id = g_menu.cfg.save_title_is_acvd
        ? g_menu.cfg.active_profile : g_menu.cfg.acvd_active_profile;
    if (!active_id.empty() && active_id != "default") {
        if (try_dir(vd_gd / "profiles" / acv::setup::u8_path(active_id))) return;
    }
    if (try_dir(vd_gd / "savedata")) return;
    if (g_menu.cfg.save_title_is_acvd) {
        for (const auto& p : g_menu.cfg.profiles) {
            if (!p.path.empty() && try_dir(acv::setup::u8_path(p.path))) return;
        }
    } else {
        std::error_code ec;
        for (fs::directory_iterator it(vd_gd / "profiles", ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec) && try_dir(it->path())) return;
        }
    }
}

void tick_acvd_3d_preview_locked(unsigned frame_index, uint64_t anim_now)
{
    if (!g_menu.ui || g_menu.mode != Mode::PrebootMenu) return;
    const bool want_head = (g_menu.preboot_screen == PrebootScreen::GameHub);
    const bool want_full = (g_menu.preboot_screen == PrebootScreen::PlaySelect &&
                            g_menu.selected_title == overed::TitleId::Acvd);
    if (!want_head && !want_full) return;

    if (!g_menu.acvd_preview_usrdir_probed) {
        g_menu.acvd_preview_usrdir_probed = true;
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const std::string vd_gd = acv::setup::path_u8(
            overed::title_root_dir(acv::setup::u8_path(paths.data_dir), overed::TitleId::Acvd) / "gamedata");
        const auto found = acv::discover_acvd_usrdir(vd_gd, paths.app_dir);
        if (!found.empty()) {
            const auto u8 = found.u8string();
            g_menu.acvd_preview_usrdir.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
        }
    }
    if (g_menu.acvd_preview_usrdir.empty()) return;

    std::unique_ptr<acv::AcRenderScene> ready_scene;
    std::string ready_key;
    bool worker_busy = false;
    bool finished_ok = false;
    {
        std::lock_guard<std::mutex> plk(g_menu.acvd_preview_mtx);
        worker_busy = g_menu.acvd_preview_worker_busy;
        if (g_menu.acvd_preview_pending_done) {
            ready_scene = std::move(g_menu.acvd_preview_pending_scene);
            ready_key   = std::move(g_menu.acvd_preview_pending_key);
            g_menu.acvd_preview_pending_done = false;
            finished_ok = true;
        }
    }
    if (finished_ok) {
        g_menu.acvd_preview_inflight_key.clear();
        g_menu.acvd_preview_loaded_key = ready_key;
        if (ready_scene && ready_scene->valid()) {
            if (!g_menu.acvd_preview) {
                g_menu.acvd_preview = acv_ac_preview_create(
                    rsx_d3d12_device(), rsx_d3d12_queue(), rsx_d3d12_back_buffer_count());
                if (g_menu.acvd_preview) {
                    if (g_menu.acvd_logo_rgba.empty()) {
                        const auto paths = acv::resolve_active_paths(g_menu.cfg);
                        std::string acvd_gd;
                        if (!paths.data_dir.empty()) {
                            acvd_gd = acv::setup::path_u8(acv::setup::u8_path(paths.data_dir) / "acvd" / "gamedata");
                        } else if (g_menu.cfg.save_title_is_acvd && !g_menu.cfg.gamedata_root.empty()) {
                            acvd_gd = g_menu.cfg.gamedata_root;
                        }
                        int vdlw = 0, vdlh = 0;
                        std::vector<uint8_t> lrgba;
                        if (acv::load_official_acvd_logo_rgba8(vdlw, vdlh, lrgba, acvd_gd, paths.app_dir) &&
                            vdlw > 0 && vdlh > 0 && lrgba.size() == static_cast<size_t>(vdlw) * static_cast<size_t>(vdlh) * 4u) {
                            g_menu.acvd_logo_w = vdlw;
                            g_menu.acvd_logo_h = vdlh;
                            g_menu.acvd_logo_rgba = std::move(lrgba);
                        }
                    }
                    if (!g_menu.acvd_logo_rgba.empty() && g_menu.acvd_logo_w > 0 && g_menu.acvd_logo_h > 0) {
                        acv_ac_preview_set_logo(g_menu.acvd_preview, g_menu.acvd_logo_rgba.data(),
                                                static_cast<unsigned>(g_menu.acvd_logo_w),
                                                static_cast<unsigned>(g_menu.acvd_logo_h));
                    }
                }
            }
            if (g_menu.acvd_preview) {
                std::vector<AcvAcPreviewSubmesh> sms;
                sms.reserve(ready_scene->submeshes.size());
                for (const auto& s : ready_scene->submeshes) {
                    AcvAcPreviewSubmesh gs{};
                    gs.vertex_offset  = s.vertex_offset;
                    gs.vertex_count   = s.vertex_count;
                    gs.index_offset   = s.index_offset;
                    gs.index_count    = s.index_count;
                    gs.material_index = s.material_index;
                    sms.push_back(gs);
                }
                std::vector<AcvAcPreviewMaterial> mats;
                mats.reserve(ready_scene->materials.size());
                for (const auto& m : ready_scene->materials) {
                    AcvAcPreviewMaterial gm{};
                    gm.diffuse_tex = m.diffuse_tex;
                    gm.mask_tex    = m.mask_tex;
                    gm.normal_tex  = m.normal_tex;
                    gm.spec_tex    = m.spec_tex;
                    gm.decal_tex   = m.decal_tex;
                    for (int k = 0; k < 6; ++k) gm.paint_rgba[k] = m.paint_rgba[k];
                    gm.extra_rgba  = m.extra_rgba;
                    gm.is_emissive = m.is_emissive ? 1 : 0;
                    mats.push_back(gm);
                }
                std::vector<AcvAcPreviewTexture> texs;
                texs.reserve(ready_scene->textures.size());
                for (const auto& t : ready_scene->textures) {
                    AcvAcPreviewTexture gt{};
                    gt.width  = t.width;
                    gt.height = t.height;
                    gt.rgba   = t.rgba.data();
                    texs.push_back(gt);
                }
                AcvAcPreviewSceneDesc desc{};
                desc.vertices       = reinterpret_cast<const AcvAcPreviewVertex*>(ready_scene->vertices.data());
                desc.vertex_count   = static_cast<uint32_t>(ready_scene->vertices.size());
                desc.indices        = ready_scene->indices.data();
                desc.index_count    = static_cast<uint32_t>(ready_scene->indices.size());
                desc.submeshes      = sms.data();
                desc.submesh_count  = static_cast<uint32_t>(sms.size());
                desc.materials      = mats.data();
                desc.material_count = static_cast<uint32_t>(mats.size());
                desc.textures       = texs.data();
                desc.texture_count  = static_cast<uint32_t>(texs.size());
                std::memcpy(desc.full_bb_min, ready_scene->full_bb_min, sizeof(desc.full_bb_min));
                std::memcpy(desc.full_bb_max, ready_scene->full_bb_max, sizeof(desc.full_bb_max));
                std::memcpy(desc.bust_bb_min, ready_scene->bust_bb_min, sizeof(desc.bust_bb_min));
                std::memcpy(desc.bust_bb_max, ready_scene->bust_bb_max, sizeof(desc.bust_bb_max));
                std::memcpy(desc.head_center, ready_scene->head_center, sizeof(desc.head_center));
                desc.head_radius    = ready_scene->head_radius;

                bool bound_ok = false;
                if (acv_ac_preview_upload_scene(g_menu.acvd_preview, &desc)) {
                    unsigned hw = 0, hh = 0, fw = 0, fh = 0;
                    void* hres = acv_ac_preview_head_resource(g_menu.acvd_preview, &hw, &hh);
                    void* fres = acv_ac_preview_full_resource(g_menu.acvd_preview, &fw, &fh);
                    if (hres && fres) {
                        if (acv_ui_tex_bind_external_srv(g_menu.ui, 6, hres, hw, hh) == 6 &&
                            acv_ui_tex_bind_external_srv(g_menu.ui, 8, fres, fw, fh) == 8) {
                            g_menu.tex_acvd_head = 6;
                            g_menu.tex_acvd_full = 8;
                            g_menu.acvd_preview_3d_bound = true;
                            g_menu.acvd_preview_ac_name = ready_scene->ac_name;
                            if (g_menu.acvd_preview_start_ms == 0) g_menu.acvd_preview_start_ms = anim_now;
                            std::printf("[ACVD-3D] Live 3D AC ready: %s (%zu verts, %zu tris, %zu tex)\n",
                                        ready_scene->ac_name.c_str(), ready_scene->vertices.size(),
                                        ready_scene->indices.size() / 3, ready_scene->textures.size());
                            std::fflush(stdout);
                            bound_ok = true;
                        }
                    }
                }
                if (!bound_ok && g_menu.acvd_preview_3d_bound) {
                    acv_ui_tex_free(g_menu.ui, 6);
                    acv_ui_tex_free(g_menu.ui, 8);
                    g_menu.tex_acvd_head = 0;
                    g_menu.tex_acvd_full = 0;
                    g_menu.acvd_preview_3d_bound = false;
                    g_menu.acvd_preview_ac_name.clear();
                }
            }
        } else {
            if (g_menu.ui && g_menu.acvd_preview_3d_bound) {
                acv_ui_tex_free(g_menu.ui, 6);
                acv_ui_tex_free(g_menu.ui, 8);
                g_menu.tex_acvd_head = 0;
                g_menu.tex_acvd_full = 0;
            }
            g_menu.acvd_preview_3d_bound = false;
            g_menu.acvd_preview_ac_name.clear();
        }
    }

    std::string design_path, want_key;
    pick_acvd_preview_design_locked(&design_path, &want_key);
    if (design_path.empty() || want_key.empty()) {
        if (!worker_busy && (g_menu.acvd_preview_3d_bound || !g_menu.acvd_preview_loaded_key.empty())) {
            if (g_menu.ui && g_menu.acvd_preview_3d_bound) {
                acv_ui_tex_free(g_menu.ui, 6);
                acv_ui_tex_free(g_menu.ui, 8);
                g_menu.tex_acvd_head = 0;
                g_menu.tex_acvd_full = 0;
            }
            g_menu.acvd_preview_3d_bound = false;
            g_menu.acvd_preview_loaded_key.clear();
            g_menu.acvd_preview_ac_name.clear();
        }
        return;
    }
    if (!worker_busy && want_key != g_menu.acvd_preview_loaded_key &&
        want_key != g_menu.acvd_preview_inflight_key) {
        if (g_menu.acvd_preview_thread.joinable()) {
            g_menu.acvd_preview_thread.join();
        }
        g_menu.acvd_preview_inflight_key = want_key;
        {
            std::lock_guard<std::mutex> plk(g_menu.acvd_preview_mtx);
            g_menu.acvd_preview_worker_busy = true;
        }
        const std::string usrdir_copy = g_menu.acvd_preview_usrdir;
        try {
            g_menu.acvd_preview_thread = std::thread([usrdir_copy, design_path, want_key]() {
                std::unique_ptr<acv::AcRenderScene> scene;
                try {
                    acv::AcEquippedLoadout parsed;
                    const std::filesystem::path dp(reinterpret_cast<const char8_t*>(design_path.c_str()));
                    if (acv::load_acvd_design_ac_loadout_file(dp, &parsed, nullptr)) {
                        auto built = std::make_unique<acv::AcRenderScene>();
                        const std::filesystem::path ud(reinterpret_cast<const char8_t*>(usrdir_copy.c_str()));
                        if (acv::assemble_ac_render_scene(ud, parsed, built.get(), nullptr)) {
                            scene = std::move(built);
                        }
                    }
                } catch (...) {
                    scene.reset();
                }
                std::lock_guard<std::mutex> plk(g_menu.acvd_preview_mtx);
                g_menu.acvd_preview_pending_scene = std::move(scene);
                g_menu.acvd_preview_pending_key   = want_key;
                g_menu.acvd_preview_pending_done  = true;
                g_menu.acvd_preview_worker_busy   = false;
            });
        } catch (...) {
            g_menu.acvd_preview_inflight_key.clear();
            std::lock_guard<std::mutex> plk(g_menu.acvd_preview_mtx);
            g_menu.acvd_preview_worker_busy = false;
        }
    }

    if (g_menu.acvd_preview && g_menu.acvd_preview_3d_bound && acv_ac_preview_has_scene(g_menu.acvd_preview)) {
        const float t_sec = (g_menu.acvd_preview_start_ms > 0 && anim_now >= g_menu.acvd_preview_start_ms)
            ? static_cast<float>(anim_now - g_menu.acvd_preview_start_ms) * 0.001f : 0.0f;
        acv_ac_preview_render(g_menu.acvd_preview, frame_index, t_sec, want_head ? 1 : 0, want_full ? 1 : 0);
    }
}

int get_profile_emblem_tex_locked(AcvUiDraw* ui, const acv::SaveProfileInfo& p)
{
    if (!ui) return 0;
    const std::string key = std::string(g_menu.cfg.save_title_is_acvd ? "vd|" : "v|") +
                            p.id + "|" + std::to_string(static_cast<long long>(p.mtime)) + "|" +
                            std::to_string(p.total_bytes) + "|" + p.pilot_name;
    for (const auto& e : g_menu.emblem_tex_cache) {
        if (e.key == key && e.slot > 0) return e.slot;
    }
    int slot = 0;
    if (g_menu.next_emblem_slot <= 62) {
        slot = g_menu.next_emblem_slot++;
    } else if (!g_menu.emblem_tex_cache.empty()) {
        slot = g_menu.emblem_tex_cache.front().slot;
        g_menu.emblem_tex_cache.erase(g_menu.emblem_tex_cache.begin());
    } else {
        slot = 10;
    }
    std::vector<uint8_t> blob;
    const bool has_blob = p.has_save && read_gprog_emblem_blob(p.path, blob);
    std::vector<uint8_t> rgba;
    const std::string label = !p.pilot_name.empty() ? p.pilot_name : p.display_name;
    const std::string& emb_gd = !g_menu.cfg.acv_gamedata_root.empty()
        ? g_menu.cfg.acv_gamedata_root : g_menu.cfg.gamedata_root;
    const std::string& emb_ud = !g_menu.ac_preview_usrdir.empty()
        ? g_menu.ac_preview_usrdir : g_menu.acvd_preview_usrdir;
    acv::render_emblem_rgba8(has_blob ? blob.data() : nullptr, has_blob ? blob.size() : 0,
                             label, 192, rgba, emb_gd, emb_ud);
    if (rgba.size() != 192u * 192u * 4u) return 0;
    const int uploaded = acv_ui_tex_upload_rgba8(ui, slot, 192, 192, rgba.data());
    if (uploaded > 0) {
        g_menu.emblem_tex_cache.push_back({key, uploaded});
    }
    return uploaded;
}

bool has_visible_update_banner_locked()
{
    if (g_menu.indep_net_choice == 1 && g_menu.launch_blade == 2) return false;
    const auto st = acv::updater_get_status();
    return st.state == acv::UpdateStatus::UpdateAvailable ||
           st.state == acv::UpdateStatus::Downloading ||
           st.state == acv::UpdateStatus::Verifying ||
           st.state == acv::UpdateStatus::Applying ||
           st.state == acv::UpdateStatus::ReadyToRestart ||
           st.state == acv::UpdateStatus::Failed;
}

/* Universal V+VD "ACSIS Tactical MFD" pre-boot hardware shell:
 * - Full physical window gunmetal chassis fill (16:10 / 21:9 ultrawide clean)
 * - Bolted outer frame + 3R/5A/ACSIS stencils
 * - Recessed Top Hardware Trench (navigation, screen title, live OveredLink LED)
 * - 3-step CRT Glass Cavity (phosphor-slate gradient, 32px blueprint grid, faint scanlines)
 * - Recessed Bottom Hardware Trench (ACVD warm amber-gold live contextual help ticker
 *   on the left + flush UPDATE / BUG REPORT / QUIT switches on the right). */
void draw_v_vd_mfd_shell_locked(const DrawCtx& base_d, const DrawCtx& sd, unsigned win_w, unsigned win_h,
                                uint64_t now, const char* title, const char* default_hint,
                                bool show_watermark = true)
{
    /* 1. Full physical window matte carbon-gunmetal chassis fill */
    acv_ui_rect_grad_v(base_d.ui, 0.0f, 0.0f, static_cast<float>(win_w), static_cast<float>(win_h),
                       kColBezelTop, kColBezelBot);
    /* Subtle machined chassis seam lines & corner bolts */
    base_d.rect(0.0f, 56.0f, 1280.0f, 1.0f, 0x050608B0u);
    base_d.rect(0.0f, 653.0f, 1280.0f, 1.0f, 0x050608B0u);
    for (float ry : { 112.0f, 360.0f, 608.0f }) {
        base_d.rect(12.0f, ry - 4.0f, 8.0f, 8.0f, 0x22262BFFu);
        base_d.border(12.0f, ry - 4.0f, 8.0f, 8.0f, 1.0f, 0x3D4650FFu);
        base_d.rect(15.0f, ry - 1.0f, 2.0f, 2.0f, 0x090B0DFFu);
        base_d.rect(1260.0f, ry - 4.0f, 8.0f, 8.0f, 0x22262BFFu);
        base_d.border(1260.0f, ry - 4.0f, 8.0f, 8.0f, 1.0f, 0x3D4650FFu);
        base_d.rect(1263.0f, ry - 1.0f, 2.0f, 2.0f, 0x090B0DFFu);
    }
    for (float rx : { 320.0f, 960.0f }) {
        base_d.rect(rx - 7.0f, 3.0f, 14.0f, 7.0f, 0x22262BFFu);
        base_d.border(rx - 7.0f, 3.0f, 14.0f, 7.0f, 1.0f, 0x3B444EFFu);
        base_d.rect(rx - 7.0f, 710.0f, 14.0f, 7.0f, 0x22262BFFu);
        base_d.border(rx - 7.0f, 710.0f, 14.0f, 7.0f, 1.0f, 0x3B444EFFu);
    }
    base_d.raw_text(1248.0f, 232.0f, 0.64f, 0x56616DFFu, "3R");
    base_d.raw_text(1248.0f, 476.0f, 0.64f, 0x56616DFFu, "5A");

    /* 2. Recessed Top Hardware Trench (x=36, y=12, w=1208, h=40; optical center y=32) */
    (void)show_watermark;
    base_d.rect(36.0f, 12.0f, 1208.0f, 40.0f, kColInsetBg);
    base_d.border(36.0f, 12.0f, 1208.0f, 40.0f, 1.0f, 0x2C3640FFu);
    base_d.rect(37.0f, 13.0f, 1206.0f, 1.0f, 0x000000D0u);
    if (!title || !title[0]) {
        /* Centered [OVEREDV] [VERSION] lockup with orange trailing 'V' */
        const float brand_sc = 0.96f;
        const float ver_sc   = 0.74f;
        const float w_overed = base_d.measure("OVERED", brand_sc, true);
        const float w_v      = base_d.measure("V", brand_sc, true);
        const float w_ver_t  = base_d.measure(OVEREDV_VERSION_STR, ver_sc, true);
        const float pill_w   = w_ver_t + 16.0f;
        const float pill_h   = 22.0f;
        const float gap      = 10.0f;
        const float total_w  = w_overed + w_v + gap + pill_w;
        const float start_x  = 640.0f - total_w * 0.5f;
        const float bh_px    = static_cast<float>(ACV_UI_FONT_H) * brand_sc * base_d.text_scale;
        const float vh_px    = static_cast<float>(ACV_UI_FONT_H) * ver_sc   * base_d.text_scale;
        const float by       = 32.0f - bh_px * 0.5f;
        base_d.raw_text(start_x, by, brand_sc, 0xEDF4F8FFu, "OVERED");
        base_d.raw_text(start_x + w_overed, by, brand_sc, kColTitleOrange, "V");
        const float px = start_x + w_overed + w_v + gap;
        const float py = 32.0f - pill_h * 0.5f;
        base_d.rect(px, py, pill_w, pill_h, 0x0A1118F0u);
        base_d.border(px, py, pill_w, pill_h, 1.0f, 0x2F4454FFu);
        base_d.raw_text(px + (pill_w - w_ver_t) * 0.5f, 32.0f - vh_px * 0.5f, ver_sc, kColCyanSoft,
                        OVEREDV_VERSION_STR);
    } else {
        const char* tr_t = acv::i18n_ui(title);
        const float sc = 0.90f;
        const float tw = base_d.measure(tr_t, sc, true);
        const float th = static_cast<float>(ACV_UI_FONT_H) * sc * base_d.text_scale;
        const float tx = std::clamp(640.0f - tw * 0.5f, 366.0f, 914.0f - tw);
        const float ty = 32.0f - th * 0.5f;
        if (std::strncmp(tr_t, "OVEREDV", 7) == 0) {
            const float w_ov = base_d.measure("OVERED", sc, true);
            const float w_v  = base_d.measure("V", sc, true);
            base_d.raw_text(tx, ty, sc, 0xEDF4F8FFu, "OVERED");
            base_d.raw_text(tx + w_ov, ty, sc, kColTitleOrange, "V");
            base_d.raw_text(tx + w_ov + w_v, ty, sc, 0xEDF4F8FFu, tr_t + 7, 460.0f);
        } else {
            base_d.raw_text(tx, ty, sc, 0xEDF4F8FFu, tr_t, 520.0f);
        }
    }

    /* 3. Main CRT Glass Cavity (x=36, y=58, w=1208, h=590) */
    base_d.grad(36.0f, 58.0f, 1208.0f, 590.0f, kColScreenTop, kColScreenBot);
    base_d.acv_blueprint_grid(38.0f, 60.0f, 1204.0f, 586.0f, 32.0f);
    for (float sy_ln = 60.0f; sy_ln < 646.0f; sy_ln += 4.0f) {
        base_d.rect(38.0f, sy_ln, 1204.0f, 1.0f, 0x00000018u);
    }
    /* 3-step metal-to-glass gasket */
    base_d.border(36.0f, 58.0f, 1208.0f, 590.0f, 2.0f, 0x040608FFu);
    base_d.border(38.0f, 60.0f, 1204.0f, 586.0f, 1.0f, 0x2B3A46FFu);
    base_d.border(39.0f, 61.0f, 1202.0f, 584.0f, 1.0f, 0x32DEC820u);

    /* 4. Recessed Bottom Hardware Trench (x=36, y=654, w=1208, h=48) */
    base_d.rect(36.0f, 654.0f, 1208.0f, 48.0f, kColInsetBg);
    base_d.border(36.0f, 654.0f, 1208.0f, 48.0f, 1.0f, 0x2C3640FFu);
    base_d.rect(37.0f, 655.0f, 1206.0f, 1.0f, 0x000000D0u);

    /* Flush right-hand MFD switches: [UPDATE ...] (when active) | [BUG REPORT] | [QUIT] */
    DrawCtx bd = sd;
    bd.dx = 0.0f;
    bd.dy = 0.0f;
    bd.opacity = 1.0f;
    bd.focus_zone = acv::kNavZoneBottomBar;
    const bool show_upd = has_visible_update_banner_locked();
    float right_edge = 1236.0f;
    const float btn_y = 660.0f, btn_h = 36.0f;
    bd.acv_button(right_edge - 132.0f, btn_y, 132.0f, btn_h,
                  now <= g_menu.confirm_quit_until_ms ? "CONFIRM QUIT?" : "QUIT",
                  ACT_QUIT, 0, 2, 0.82f, 30);
    right_edge -= 140.0f;
    bd.acv_button(right_edge - 148.0f, btn_y, 148.0f, btn_h,
                  "BUG REPORT", ACT_REPORT_BUG, 0, 0, 0.80f, 30);
    right_edge -= 156.0f;
    if (show_upd) {
        draw_update_pill(bd, right_edge - 196.0f, btn_y, 196.0f, btn_h, 30);
        right_edge -= 204.0f;
    }

    /* Left side of Bottom Trench: ACVD Warm Amber-Gold Live Contextual Help Ticker! */
    const float ticker_max_w = std::max(260.0f, right_edge - 64.0f);
    const int tip_act = (g_menu.hover_tip_action != ACT_NONE) ? g_menu.hover_tip_action : g_menu.last_tip_action;
    const int tip_prm = (g_menu.hover_tip_action != ACT_NONE) ? g_menu.hover_tip_param  : g_menu.last_tip_param;
    const auto tip = (g_menu.modal == ModalKind::None && tip_act != ACT_NONE)
        ? acv::menu_action_tooltip(tip_act, tip_prm, false)
        : acv::MenuTooltip{};
    if (tip.valid()) {
        const char* b_tr = acv::i18n_ui(tip.badge);
        const char* t_tr = acv::i18n_ui(tip.title);
        const char* l1_tr = acv::i18n_ui(tip.line1);
        const char* l2_tr = (tip.line2 && tip.line2[0]) ? acv::i18n_ui(tip.line2) : "";
        const uint32_t acc = tip.is_restart ? kColTitleOrange : kColAmberTicker;
        base_d.rect(48.0f, 665.0f, 5.0f, 5.0f, acc);
        const std::string head_ln = std::string("[") + b_tr + "] " + t_tr + "  //  " + l1_tr;
        base_d.raw_text(60.0f, 659.0f, 0.76f, acc, head_ln.c_str(), ticker_max_w);
        if (l2_tr && l2_tr[0]) {
            base_d.raw_text(60.0f, 679.0f, 0.72f, kColTextDim, l2_tr, ticker_max_w);
        } else if (default_hint && default_hint[0]) {
            base_d.text(60.0f, 679.0f, 0.72f, kOlDim, default_hint, ticker_max_w);
        }
    } else {
        base_d.rect(48.0f, 666.0f, 5.0f, 5.0f, kColAmberTicker);
        base_d.text(60.0f, 660.0f, 0.78f, kColAmberTicker,
                    default_hint && default_hint[0]
                        ? default_hint
                        : "HOVER OR FOCUS ANY CONTROL FOR TACTICAL SPECIFICATIONS",
                    ticker_max_w);
        const bool kbm = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::Kbm) ||
                         (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::Auto &&
                          !g_menu.nav.pad_focus_active());
        const bool ps = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation);
        const char* nav_sub = kbm
            ? "[MOUSE / ARROWS] Navigate   [CLICK / ENTER] Select   [TAB] Switch Section   [ESC] Back"
            : (ps ? "[D-PAD] Navigate   [X] Select   [O] Back   [L1/R1] Switch Section"
                  : "[D-PAD] Navigate   [A] Select   [B] Back   [LB/RB] Switch Section");
        base_d.text(60.0f, 680.0f, 0.70f, kOlMuted, nav_sub, ticker_max_w);
    }
}

void draw_preboot_save_manager_body_locked(const DrawCtx& d, float px, float pw, float top_y, float grp_h)
{
    const auto& c = g_menu.cfg;
    const float lx = px + 16.0f;
    const float lw = 532.0f;
    const float rx = lx + lw + 16.0f;
    const float rw = (px + pw - 16.0f) - rx;

    /* Left column: scrollable emblem-illustrated save list */
    d.acv_bracket_group(lx, top_y, lw, grp_h);
    d.acv_section_header(lx + 10, top_y + 6, lw - 20, 22, "LOCAL SAVE PROFILES (SELECT TO INSPECT OR MANAGE)", kColCyan, 0.80f);

    const int visible_rows = 6;
    const int total = static_cast<int>(c.profiles.size());
    const int max_sc = std::max(0, total - visible_rows);
    if (g_menu.nav.pad_focus_active()) {
        for (int idx = 0; idx < total; ++idx) {
            if (g_menu.nav.is_focused(ACT_SELECT_PROFILE, idx, acv::kNavZoneContent)) {
                if (idx < g_menu.profile_scroll) g_menu.profile_scroll = idx;
                else if (idx >= g_menu.profile_scroll + visible_rows) g_menu.profile_scroll = idx - visible_rows + 1;
                break;
            }
        }
    }
    const int first = std::clamp(g_menu.profile_scroll, 0, max_sc);
    g_menu.profile_scroll = first;

    const float list_y = top_y + 36.0f;
    const float row_h = 48.0f;
    const float row_step = 52.0f;
    for (int idx = 0; idx < total; ++idx) {
        if (idx < first || idx >= first + visible_rows) {
            if (!d.suppress_focus && d.focus_items) {
                const float off_y = (idx < first) ? (list_y - 4.0f) : (list_y + visible_rows * row_step + 4.0f);
                d.focus_items->push_back(acv::MenuFocusItem{
                    lx + 12.0f, off_y, lw - 24.0f, 0.25f, ACT_SELECT_PROFILE, idx, 0, false, d.focus_zone, false });
            }
            continue;
        }
        const int i = idx - first;
        const auto& p = c.profiles[static_cast<size_t>(idx)];
        const float ry = list_y + static_cast<float>(i) * row_step;
        const bool sel = (idx == g_menu.selected_profile_row) || (p.id == c.active_profile && g_menu.selected_profile_row < 0);
        bool pad_f = false;
        const bool hov = d.add_focus_hit(lx + 12, ry, lw - 24, row_h, ACT_SELECT_PROFILE, idx, 0, false, &pad_f, sel);
        d.acv_gloss_bar(lx + 12, ry, lw - 24, row_h, sel, hov, true);
        if (pad_f) d.draw_focus_frame(lx + 12, ry, lw - 24, row_h);

        const int etex = get_profile_emblem_tex_locked(d.ui, p);
        const float ex = lx + 18.0f, ey = ry + 4.0f, es = 40.0f;
        d.rect(ex, ey, es, es, 0x060A0FFF);
        if (etex > 0) d.image(etex, ex + 1, ey + 1, es - 2, es - 2);
        d.border(ex, ey, es, es, 1.0f, p.world_synced ? kColTitleOrange : 0x4E7A96FFu);

        d.text(ex + es + 12.0f, ry + 6.0f, 0.92f, (sel || hov) ? 0xFFFFFFFFu : kColText, p.display_name.c_str(), 220.0f);
        const std::string tag = acv::format_profile_save_badge(p);
        const std::string meta = (tag.empty() ? std::string("[EMPTY]") : ("[" + tag + "]")) +
                                 (p.has_save ? ("  " + format_au_short(p.money_au) + "  -  " + format_playtime_short(p.playtime_sec))
                                             : "  Fresh save slot");
        d.text(ex + es + 12.0f, ry + 26.0f, 0.78f, p.world_synced ? kColTitleOrange : kColCyanSoft, meta.c_str(), 310.0f);
        d.text(lx + lw - 122.0f, ry + 16.0f, 0.72f, kOlDim, p.mtime_str.c_str(), 102.0f);
    }

    const float pg_y = top_y + grp_h - 38.0f;
    d.acv_button(lx + 12.0f,  pg_y, 112.0f, 28.0f, "PREV", ACT_PROFILE_SCROLL, -visible_rows, 0, 0.80f, 18);
    d.acv_button(lx + 132.0f, pg_y, 112.0f, 28.0f, "NEXT", ACT_PROFILE_SCROLL,  visible_rows, 0, 0.80f, 18);
    char cnt_buf[64];
    std::snprintf(cnt_buf, sizeof(cnt_buf), "%d save profile%s", total, total == 1 ? "" : "s");
    d.text(lx + 260.0f, pg_y + 7.0f, 0.80f, kOlMuted, cnt_buf, 250.0f);

    /* Right column: Selected profile emblem + stats + full action grid */
    d.acv_bracket_group(rx, top_y, rw, grp_h);
    d.acv_section_header(rx + 10, top_y + 6, rw - 20, 22, "SELECTED PROFILE  //  ACTIONS, BACKUPS & SHARE CODES", kColTitleOrange, 0.80f);

    const int sidx = (g_menu.selected_profile_row >= 0 && g_menu.selected_profile_row < total)
                         ? g_menu.selected_profile_row
                         : std::max(0, acv::active_profile_index(c));
    if (sidx >= 0 && sidx < total) {
        const auto& selp = c.profiles[static_cast<size_t>(sidx)];
        const float cx = rx + 14.0f, cy = top_y + 36.0f, cw = rw - 28.0f;
        d.rect(cx, cy, cw, 114.0f, kColInsetBg);
        d.border(cx, cy, cw, 114.0f, 1.0f, selp.world_synced ? kColTitleOrange : 0x3D5B74FFu);

        const int etex = get_profile_emblem_tex_locked(d.ui, selp);
        d.rect(cx + 10.0f, cy + 9.0f, 96.0f, 96.0f, 0x05080CFFu);
        if (etex > 0) d.image(etex, cx + 11.0f, cy + 10.0f, 94.0f, 94.0f);
        d.border(cx + 10.0f, cy + 9.0f, 96.0f, 96.0f, 1.2f, selp.world_synced ? kColTitleOrange : kColCyan);

        const float tx = cx + 118.0f, tw = cw - 128.0f;
        d.text(tx, cy + 12.0f, 1.18f, 0xFFFFFFFFu, selp.display_name.c_str(), tw);
        const std::string tag = acv::format_profile_save_badge(selp);
        d.text(tx, cy + 38.0f, 0.84f, selp.world_synced ? kColTitleOrange : kColCyan,
               (tag.empty() ? "EMPTY SLOT" : ("[" + tag + "]  (" + selp.id + ")")).c_str(), tw);
        if (selp.has_save) {
            const std::string st = format_au_short(selp.money_au) + "   |   Playtime: " +
                                   format_playtime_short(selp.playtime_sec);
            d.text(tx, cy + 62.0f, 0.84f, kColText, st.c_str(), tw);
            d.text(tx, cy + 84.0f, 0.78f, kColTextDim, ("Updated: " + selp.mtime_str).c_str(), tw);
        } else {
            d.text(tx, cy + 62.0f, 0.84f, kColTextDim, "No GPROG.DAT yet - launching starts a new pilot.", tw);
        }

        const float b0y = cy + 124.0f;
        const bool is_active_prof = (!g_menu.workshop_world_selected && selp.id == c.active_profile);
        const bool can_set_active = (!is_active_prof && !selp.world_synced && !selp.gprog_world_bound);
        if (can_set_active) {
            const float bw4 = (cw - 24.0f) / 4.0f;
            d.acv_button(cx,                 b0y, bw4, 34.0f, "PLAY SAVE",  ACT_PLAY_INDEP_SAVE, sidx, 1, 0.80f, 12);
            d.acv_button(cx + (bw4 + 8)*1,   b0y, bw4, 34.0f, "SET ACTIVE", ACT_USE_PROFILE,     0,    0, 0.80f, 12);
            d.acv_button(cx + (bw4 + 8)*2,   b0y, bw4, 34.0f, "+ NEW SAVE", ACT_NEW_PROFILE,     0,    0, 0.80f, 12);
            d.acv_button(cx + (bw4 + 8)*3,   b0y, bw4, 34.0f, "CLONE SAVE", ACT_CLONE_PROFILE,   0,    0, 0.80f, 12);
        } else {
            const float bw3_top = (cw - 16.0f) / 3.0f;
            d.acv_button(cx,                    b0y, bw3_top, 34.0f, "PLAY THIS SAVE", ACT_PLAY_INDEP_SAVE, sidx, 1, 0.84f, 12);
            d.acv_button(cx + bw3_top + 8.0f,   b0y, bw3_top, 34.0f, "+ NEW SAVE",     ACT_NEW_PROFILE,     0,    0, 0.84f, 12);
            d.acv_button(cx + (bw3_top + 8)*2,  b0y, bw3_top, 34.0f, "CLONE SAVE",     ACT_CLONE_PROFILE,   0,    0, 0.84f, 12);
        }
        const float bw3 = (cw - 16.0f) / 3.0f;

        const float b1y = b0y + 42.0f;
        d.acv_button(cx,                b1y, bw3, 34.0f, "+ PVP-READY",    ACT_NEW_PVP_PROFILE,   0, 0, 0.84f, 13);
        d.acv_button(cx + bw3 + 8.0f,   b1y, bw3, 34.0f, "IMPORT RPCS3",   ACT_IMPORT_RPCS3_SAVE, 0, 0, 0.84f, 13);
        d.acv_button(cx + (bw3 + 8)*2,  b1y, bw3, 34.0f, selp.is_default ? "RESET DEFAULT" : "DELETE SAVE",
                     ACT_DELETE_PROFILE, 0, 2, 0.82f, 13);

        const float b2y = b1y + 46.0f;
        const bool is_vd = c.save_title_is_acvd;
        d.text(cx, b2y, 0.78f, kColTitleOrange,
               is_vd ? "BACKUPS (.ZIP / SNAPSHOTS) & SHARE CODES (ACVD / UNAC)"
                     : "BACKUPS (.ZIP / SNAPSHOTS) & SHARE CODES", cw);
        const float bw2 = (cw - 8.0f) * 0.5f;
        d.acv_button(cx,                b2y + 20.0f, bw3, 30.0f, "BACKUP .ZIP",       ACT_EXPORT_SAVE_ZIP,    0, 0, 0.78f, 14);
        d.acv_button(cx + bw3 + 8.0f,   b2y + 20.0f, bw3, 30.0f, "IMPORT .ZIP",       ACT_IMPORT_SAVE_ZIP,    0, 0, 0.78f, 14);
        d.acv_button(cx + (bw3 + 8)*2,  b2y + 20.0f, bw3, 30.0f, "BACKUPS & RESTORE", ACT_OPEN_BACKUPS_MODAL, 0, 1, 0.74f, 14);
        d.acv_button(cx,            b2y + 54.0f, bw2, 28.0f, is_vd ? "COPY AC (OVAC2)" : "COPY AC CODE",  ACT_COPY_AC_CODE,      0, 0, 0.78f, 15);
        d.acv_button(cx + bw2 + 8,  b2y + 54.0f, bw2, 28.0f, is_vd ? "PASTE AC (OVAC2)" : "PASTE AC CODE", ACT_PASTE_AC_CODE,     0, 0, 0.78f, 15);
        d.acv_button(cx,            b2y + 86.0f, bw2, 28.0f, "COPY EMBLEM",   ACT_COPY_EMBLEM_CODE,  0, 0, 0.78f, 16);
        d.acv_button(cx + bw2 + 8,  b2y + 86.0f, bw2, 28.0f, "PASTE EMBLEM",  ACT_PASTE_EMBLEM_CODE, 0, 0, 0.78f, 16);

        if (is_vd) {
            /* UNAC AI & behavior chip share code row (AI000.DAT .. AI008.DAT) */
            char unac_lbl[32];
            std::snprintf(unac_lbl, sizeof(unac_lbl), "< UNAC %d/9 >", g_menu.unac_share_slot + 1);
            const float u_slot_w = 116.0f;
            const float u_btn_w  = (cw - u_slot_w - 24.0f) / 3.0f;
            const float ux1 = cx + u_slot_w + 8.0f;
            const float ux2 = ux1 + u_btn_w + 8.0f;
            const float ux3 = ux2 + u_btn_w + 8.0f;
            d.acv_button(cx,  b2y + 118.0f, u_slot_w, 28.0f, unac_lbl,     ACT_CYCLE_UNAC_SLOT,      +1, 0, 0.74f, 17);
            d.acv_button(ux1, b2y + 118.0f, u_btn_w,  28.0f, "COPY UNAC",  ACT_COPY_UNAC_CODE,        0, 0, 0.76f, 17);
            d.acv_button(ux2, b2y + 118.0f, u_btn_w,  28.0f, "COPY CHIPS", ACT_COPY_UNAC_CHIPS_CODE,  0, 0, 0.76f, 17);
            d.acv_button(ux3, b2y + 118.0f, u_btn_w,  28.0f, "PASTE UNAC", ACT_PASTE_UNAC_CODE,       0, 0, 0.76f, 17);

            /* Read-Only Virtual ACV -> ACVD Save Transfer */
            const float b3y = b2y + 152.0f;
            d.text(cx, b3y, 0.74f, kColTitleOrange, "ARMORED CORE V -> VERDICT DAY SAVE TRANSFER (READ-ONLY)", cw);
            if (!g_menu.acv_carryover_cache.empty()) {
                const auto st = acv::inspect_acv_carryover_status(c, selp.path);
                const float pick_w = 212.0f;
                const std::string pick_lbl = st.disabled
                    ? std::string("< ACV: Off >")
                    : ("< ACV: " + (st.source_display_name.empty() ? std::string("Auto") : st.source_display_name) + " >");
                d.acv_button(cx, b3y + 16.0f, pick_w, 28.0f, pick_lbl.c_str(),
                             ACT_IMPORT_ACV_TO_ACVD, 1, 0, 0.72f, 18);
                if (st.disabled) {
                    d.acv_button(cx + pick_w + 8.0f, b3y + 16.0f, cw - pick_w - 8.0f, 28.0f,
                                 "ENABLE ACV CARRYOVER",
                                 ACT_IMPORT_ACV_TO_ACVD, 0, 0, 0.76f, 18);
                    d.text(cx, b3y + 48.0f, 0.70f, kOlDim,
                           "Transfer Off - Verdict Day will not read local Armored Core V saves.", cw);
                } else if (st.acvd_registered) {
                    d.acv_button(cx + pick_w + 8.0f, b3y + 16.0f, cw - pick_w - 8.0f, 28.0f,
                                 "+ NEW VD PROFILE WITH ACV",
                                 ACT_IMPORT_ACV_TO_ACVD, 0, 1, 0.76f, 18);
                    d.text(cx, b3y + 48.0f, 0.70f, kColTextDim,
                           "Pilot already registered; VD only prompts for ACV transfer on a fresh save.", cw);
                } else {
                    std::string slots = "Play";
                    if (st.has_acv_designs) slots += "+AC";
                    if (st.has_acv_paint)   slots += "+Paint";
                    const std::string rdy_lbl = "READY ON LAUNCH (" + slots + ")";
                    d.acv_button(cx + pick_w + 8.0f, b3y + 16.0f, cw - pick_w - 8.0f, 28.0f,
                                 rdy_lbl.c_str(),
                                 ACT_IMPORT_ACV_TO_ACVD, 0, 1, 0.74f, 18);
                    d.text(cx, b3y + 48.0f, 0.70f, kColCyan,
                           "Fresh VD profile: ACV save auto-mounted read-only on launch (never modified).", cw);
                }
            } else {
                d.rect(cx, b3y + 16.0f, cw, 30.0f, 0x090F16CCu);
                d.border(cx, b3y + 16.0f, cw, 30.0f, 1.0f, 0x263848CCu);
                d.text(cx + 12.0f, b3y + 24.0f, 0.76f, kOlDim,
                       "No Armored Core V (BLUS30516) save found locally to transfer.",
                       cw - 24.0f);
            }
        } else {
            const float b3y = b2y + 132.0f;
            d.text(cx, b3y, 0.78f, kColTitleOrange, "OVEREDV WORLD MODE SYNC", cw);
            if (selp.has_save && c.rpcn_verified) {
                d.acv_button(cx, b3y + 20.0f, cw, 34.0f,
                             "FORCE UPLOAD THIS SAVE -> REPLACE WORLD SERVER...",
                             ACT_SAVE_FORCE_UPLOAD_WORLD, 0, 2, 0.82f, 17);
            } else {
                d.rect(cx, b3y + 20.0f, cw, 34.0f, 0x090F16CCu);
                d.border(cx, b3y + 20.0f, cw, 34.0f, 1.0f, 0x263848CCu);
                d.text(cx + 12.0f, b3y + 30.0f, 0.78f, kOlDim,
                       !c.rpcn_verified
                           ? "Sign in to OveredLink to force-upload a local save to World Mode."
                           : "Select a profile with GPROG.DAT to force-upload to World Mode.",
                       cw - 24.0f);
            }
        }
    }
}

void draw_preboot_options_locked(const DrawCtx& d, float px, float pw, float top_y, float grp_h)
{
    const auto& c = g_menu.cfg;
    if (g_menu.settings_tab == 0) {
        /* Tab 0: Streamlined 2-column Display, Frame Rate, Graphics Quality & Audio grid */
        const float col_w = 544.0f;
        const float lx = px + 16.0f;
        const float rx = lx + col_w + 16.0f;
        const float r0 = top_y + 31.0f;
        const float l_rs = 33.5f;
        const float l_rh = 27.0f;
        const float r_rs = 33.5f;
        const float r_rh = 27.0f;

        d.acv_bracket_group(lx, top_y, col_w, grp_h);
        d.acv_section_header(lx + 10, top_y + 6, col_w - 20, 22, "DISPLAY, HARDWARE & FRAME CAP", kColTitleOrange, 0.82f);

        std::string disp_lbl = "Auto";
        if (c.display_index >= 0) {
            char dname[64] = {};
            if (rsx_d3d12_display_name(c.display_index, dname, sizeof(dname)) > 0 && dname[0])
                disp_lbl = std::to_string(c.display_index + 1) + ": " + dname;
            else
                disp_lbl = acv::display_index_label(c.display_index);
        }
        std::string gpu_lbl = c.gpu_adapter.empty() ? "Auto" : c.gpu_adapter;
        if (c.gpu_adapter.empty()) {
            char agpu[128] = {};
            if (rsx_d3d12_active_gpu(agpu, sizeof(agpu)) > 0 && agpu[0]) {
                gpu_lbl = std::string("Auto (") + agpu + ")";
            }
        }
        const bool is_acvd = (g_menu.selected_title == overed::TitleId::Acvd);
        const bool online_lock = acv::is_competitive_online(c);
        const int eff_fov = acv::effective_fov_offset(c);
        const std::string fov_lbl = online_lock
            ? std::string("0 deg (Online Lock)")
            : (eff_fov == 0 ? std::string("Default (+0 deg)") : acv::fov_offset_label(eff_fov));
        const float fov_frac = static_cast<float>(acv::clamp_fov_offset(eff_fov) + 10) / 35.0f;
        const std::string vsync_lbl = c.vsync ? "ON" : (rsx_d3d12_tearing_supported() ? "OFF" : "OFF (comp)");

        d.acv_setting_row(lx + 12, r0 + l_rs * 0, col_w - 24, l_rh, "Window Mode",
                          acv::window_mode_label(acv::config_window_mode(c)), ACT_CYCLE_WINDOW_MODE);
        d.acv_setting_row(lx + 12, r0 + l_rs * 1, col_w - 24, l_rh, "Windowed Size",
                          effective_window_size_label(c), ACT_CYCLE_WINDOW_RES);
        d.acv_setting_row(lx + 12, r0 + l_rs * 2, col_w - 24, l_rh, "Monitor", disp_lbl.c_str(), ACT_CYCLE_DISPLAY);
        d.acv_setting_row(lx + 12, r0 + l_rs * 3, col_w - 24, l_rh, "GPU Adapter", gpu_lbl.c_str(), ACT_CYCLE_GPU_ADAPTER);
        d.acv_setting_row(lx + 12, r0 + l_rs * 4, col_w - 24, l_rh, "Render Resolution",
                          acv::rsx_scale_label(c.rsx_scale), ACT_CYCLE_SCALE, scale_gauge_frac(c.rsx_scale));
        d.acv_setting_row(lx + 12, r0 + l_rs * 5, col_w - 24, l_rh, "Aspect Ratio",
                          acv::aspect_mode_label(static_cast<acv::AspectMode>(std::clamp(c.aspect_mode, 0, 4))),
                          ACT_CYCLE_ASPECT_MODE);
        d.acv_setting_row(lx + 12, r0 + l_rs * 6, col_w - 24, l_rh, "Field of View (FOV)",
                          fov_lbl.c_str(), ACT_CYCLE_FOV_OFFSET, fov_frac);
        d.acv_setting_row(lx + 12, r0 + l_rs * 7, col_w - 24, l_rh, "Frame Cap", fps_mode_label(c), ACT_TOGGLE_60FPS);
        d.acv_setting_row(lx + 12, r0 + l_rs * 8, col_w - 24, l_rh, "VSync", vsync_lbl.c_str(), ACT_TOGGLE_VSYNC);
        d.acv_setting_row(lx + 12, r0 + l_rs * 9, col_w - 24, l_rh, "Perf Monitor",
                          acv::perf_overlay_label(c.perf_overlay), ACT_CYCLE_PERF_OVERLAY);
        d.acv_setting_row(lx + 12, r0 + l_rs * 10, col_w - 24, l_rh, "UI Text Scale",
                          (std::to_string(c.ui_scale) + "%").c_str(), ACT_CYCLE_UI_SCALE);
        d.acv_setting_row(lx + 12, r0 + l_rs * 11, col_w - 24, l_rh, "UI Language",
                          acv::ui_locale_display_name(acv::parse_ui_locale(c.ui_language.c_str())),
                          ACT_CYCLE_UI_LANGUAGE);

        d.acv_bracket_group(rx, top_y, col_w, grp_h);
        d.acv_section_header(rx + 10, top_y + 6, col_w - 20, 22, "GRAPHICS QUALITY, CLARITY & AUDIO", kColCyan, 0.82f);
        d.acv_setting_row(rx + 12, r0 + r_rs * 0, col_w - 24, r_rh, "Quality Preset",
                          acv::graphics_preset_label(c.graphics_preset), ACT_CYCLE_GFX_PRESET);
        d.acv_setting_row(rx + 12, r0 + r_rs * 1, col_w - 24, r_rh, "Combat Pass Budget",
                          acv::performance_mode_label(std::clamp(c.performance_mode, 0, 2), is_acvd), ACT_CYCLE_PERF_MODE);
        d.acv_setting_row(rx + 12, r0 + r_rs * 2, col_w - 24, r_rh, "Shadow & LOD Quality",
                          shadow_lod_quality_label(c, is_acvd), ACT_CYCLE_SHADOW_SCALE);
        d.acv_setting_row(rx + 12, r0 + r_rs * 3, col_w - 24, r_rh, "Anti-Aliasing",
                          acv::rsx_aa_label(c.rsx_aa), ACT_CYCLE_AA);
        d.acv_setting_row(rx + 12, r0 + r_rs * 4, col_w - 24, r_rh, "Upscaler / Sharpening",
                          acv::rsx_outfilter_label(c.rsx_outfilter), ACT_CYCLE_OUTFILTER);
        d.acv_setting_row(rx + 12, r0 + r_rs * 5, col_w - 24, r_rh, "Anisotropic Filtering",
                          acv::rsx_aniso_label(c.rsx_aniso), ACT_CYCLE_ANISO, aniso_gauge_frac(c.rsx_aniso));
        const std::string scan_lbl = online_lock ? std::string("VANILLA (Online Lock)")
            : std::string(acv::scan_tint_mode_label(static_cast<acv::ScanTintMode>(std::clamp(c.scan_tint, 0, 3))));
        d.acv_setting_row(rx + 12, r0 + r_rs * 6, col_w - 24, r_rh, "Scan Mode Filter",
                          scan_lbl.c_str(), ACT_CYCLE_SCAN_TINT);
        d.acv_setting_row(rx + 12, r0 + r_rs * 7, col_w - 24, r_rh, "Boost Screen Distortion",
                          acv::distortion_mode_label(static_cast<acv::ScreenDistortionMode>(std::clamp(c.screen_distortion, 0, 2))),
                          ACT_CYCLE_DISTORTION);
        const char* sh_lbl = g_menu.shader_rebuild_busy ? "Rebuilding..." : "Ready (Click to Rebuild)";
        d.acv_button(rx + 12, r0 + r_rs * 8, col_w - 24, r_rh,
                     (std::string("Shader Cache:  ") + sh_lbl).c_str(),
                     ACT_MAINT_CLEAR_SHADER_CACHE, 0, 0, 0.80f);
        const int mv = std::clamp(c.master_volume, 0, 100);
        d.acv_setting_row(rx + 12, r0 + r_rs * 9, col_w - 24, r_rh, "Master Volume",
                          (std::to_string(mv) + "%").c_str(), ACT_CYCLE_MASTER_VOLUME,
                          static_cast<float>(mv) / 100.0f);
        d.acv_setting_row(rx + 12, r0 + r_rs * 10, col_w - 24, r_rh, "Audio Output Device",
                          c.audio_device.empty() ? "System Default" : c.audio_device.c_str(),
                          ACT_CYCLE_AUDIO_DEVICE);
        d.acv_setting_row(rx + 12, r0 + r_rs * 11, col_w - 24, r_rh, "Mute When Unfocused",
                          c.mute_unfocused ? "ON" : "OFF", ACT_TOGGLE_MUTE_UNFOCUSED);
    } else if (g_menu.settings_tab == 1) {
        /* Tab 1: Full-width Controls (exact parity with Running Game Menu) */
        draw_ingame_controls_page_locked(d, px, pw, top_y, grp_h);
    } else if (g_menu.settings_tab == 2) {
        /* Tab 2: Full-width Aim & Reticle Calibration */
        const float lw = 640.0f;
        const float lx = px + 16.0f;
        const float pv_x = lx + lw + 16.0f;
        const float pv_w = (px + pw - 16.0f) - pv_x;
        d.acv_bracket_group(lx, top_y, lw, grp_h);
        d.acv_section_header(lx + 10, top_y + 6, lw - 20, 22, "AIM, ZOOM, ELASTICITY & RETICLE OPTICS", kColTitleOrange, 0.82f);
        draw_aim_reticle_rows(d, lx + 12.0f, top_y + 34.0f, lw - 24.0f, 28.0f, 32.0f, c);
        draw_aim_reticle_preview(d, pv_x, top_y, pv_w, grp_h - 46.0f, c);
        d.acv_button(pv_x, top_y + grp_h - 38.0f, pv_w, 38.0f, "RESET AIM & RETICLE DEFAULTS",
                     ACT_RESET_AIM_DEFAULTS, 0, 0, 0.90f);
    } else if (g_menu.settings_tab == 3) {
        /* Tab 3: Emblem-illustrated Save Profiles Manager */
        draw_preboot_save_manager_body_locked(d, px, pw, top_y, grp_h);
    } else {
        /* Tab 4: System, Health Inspector, Setup/Install Wizard, File Locations & Custom / LAN Server */
        if (!g_menu.cached_paths_valid) {
            g_menu.cached_paths = acv::resolve_active_paths(c);
            g_menu.cached_paths_valid = true;
            g_menu.maint_health_valid = false;
        }
        const auto& paths = g_menu.cached_paths;
        if (!g_menu.maint_health_valid) {
            g_menu.maint_health = acv::maint::inspect_hub_health(paths.data_dir);
            g_menu.maint_health_valid = true;
        }
        const auto& hrep = g_menu.maint_health;
        const float col_w = 544.0f;
        const float lx = px + 16.0f;
        const float rx = lx + col_w + 16.0f;

        d.acv_bracket_group(lx, top_y, col_w, grp_h);
        d.acv_section_header(lx + 10, top_y + 6, col_w - 20, 22, "SYSTEM, ENGINE & INSTALL SETUP", kColTitleOrange, 0.82f);
        const float r0 = top_y + 30.0f;
        const float rs = 26.2f;
        const float rh = 23.0f;
        const std::string port_lbl = paths.portable_txt_present
            ? std::string("ON (portable.txt)")
            : ((paths.portable_mode == "xdg" || paths.portable_mode == "appdata")
                   ? std::string("OFF (OS User Data)")
                   : std::string("ON (App Folder)"));
        const std::string geom_lbl = acv::geometry_threads_label(c.geometry_threads) +
                                     (c.user_jq_native_override ? " (ENV)" : "");
        d.acv_setting_row(lx + 12, r0 + rs * 0, col_w - 24, rh, "Portable Mode", port_lbl.c_str(), ACT_TOGGLE_PORTABLE);
        d.acv_setting_row(lx + 12, r0 + rs * 1, col_w - 24, rh, "Geometry Job Threads", geom_lbl.c_str(), ACT_CYCLE_GEOMETRY_THREADS);
        d.acv_setting_row(lx + 12, r0 + rs * 2, col_w - 24, rh, "SPU Multi-Core Boost", c.spurs_boost ? "4 SPUs" : "OFF", ACT_TOGGLE_SPURS);
        d.acv_setting_row(lx + 12, r0 + rs * 3, col_w - 24, rh, "Audio Buffer Lag",
                          (std::to_string(c.audio_lag_blocks) + " blocks").c_str(),
                          ACT_CYCLE_AUDIO_LAG, static_cast<float>(c.audio_lag_blocks) / 4.0f);
        d.acv_setting_row(lx + 12, r0 + rs * 4, col_w - 24, rh, "Skip Launcher on Boot", c.skip_menu_on_boot ? "ON" : "OFF", ACT_TOGGLE_SKIP_MENU);
        d.acv_setting_row(lx + 12, r0 + rs * 5, col_w - 24, rh, "Skip Offline Boot Nags", c.skip_boot_nags ? "ON" : "OFF", ACT_TOGGLE_SKIP_BOOT_NAGS);
        d.acv_setting_row(lx + 12, r0 + rs * 6, col_w - 24, rh, "Discord Rich Presence", c.discord_rpc ? "ON" : "OFF", ACT_TOGGLE_DISCORD_RPC);
        d.acv_setting_row(lx + 12, r0 + rs * 7, col_w - 24, rh, "Check for Updates", c.check_updates ? "ON" : "OFF", ACT_TOGGLE_CHECK_UPDATES);

        /* Inline Dual-Title Build, Schema & Shader-Cache Health Inspector (#46) */
        const float hy = top_y + 242.0f, hh = 86.0f;
        const uint32_t h_accent = !hrep.any_installed ? kColCyanSoft : (hrep.all_installed_healthy ? kOlOk : kOlErr);
        d.rect(lx + 12, hy, col_w - 24, hh, 0x09131CEEu);
        d.border(lx + 12, hy, col_w - 24, hh, 1.0f, 0x35546AFFu);
        d.rect(lx + 13, hy + 1, 3.0f, hh - 2.0f, h_accent);
        const char* h_hdr = !hrep.any_installed
            ? "BUILD, SCHEMA & CACHE HEALTH  [CLEAN HUB]"
            : (hrep.all_installed_healthy ? "BUILD, SCHEMA & CACHE HEALTH  [ALL HEALTHY]"
                                          : "BUILD, SCHEMA & CACHE HEALTH  [ATTENTION]");
        d.text(lx + 22, hy + 6, 0.70f, h_accent, h_hdr, col_w - 196.0f);
        d.acv_button(lx + col_w - 170.0f, hy + 4.0f, 152.0f, 22.0f,
                     "VERIFY & REPAIR", ACT_MAINT_VERIFY_REPAIR, 0, hrep.any_repairable ? 1 : 0, 0.68f, 17);
        for (int ti = 0; ti < overed::kTitleCount; ++ti) {
            const auto& tr = hrep.titles[ti];
            const float ty = hy + 30.0f + static_cast<float>(ti) * 26.0f;
            const uint32_t tcol = !tr.installed_or_partial ? kOlMuted : (tr.healthy ? kOlOk : kOlErr);
            std::string row_l1 = tr.short_name + " [" + tr.status_badge + "]  ";
            if (!tr.installed_or_partial) {
                row_l1 += tr.title_id + " not set up yet (click Setup Wizard to install)";
            } else {
                row_l1 += tr.schema_detail + " | " + (tr.firmware_ok ? "PRX OK" : "PRX!") +
                          " | " + (tr.disc_ok && tr.update_ok ? ("v" + tr.expected_update + " OK") : "Disc/Upd!") +
                          " | PSO: " + std::to_string(tr.shader_cache_files) +
                          (tr.shader_cache_corrupt_files > 0 ? " (CORRUPT!)" : (tr.shader_cache_stale ? " (STALE)" : ""));
            }
            d.text(lx + 22, ty, 0.68f, tcol, row_l1.c_str(), col_w - 40.0f);
        }

        const bool want_vd_tab4 = (g_menu.selected_title == overed::TitleId::Acvd);
        const std::string& tab4_vlang = want_vd_tab4 ? c.acvd_voice_language : c.acv_voice_language;
        const std::string& tab4_tlang = want_vd_tab4 ? c.acvd_text_language : c.acv_text_language;
        const bool dual_custom = (acv::normalize_voice_language_code(tab4_vlang) != "auto") ||
                                 (acv::normalize_text_language_code(tab4_tlang) != "auto");
        d.acv_button(lx + 12.0f, top_y + grp_h - 134.0f, 136.0f, 30.0f,
                     "HEALTH & MAINT",
                     ACT_OPEN_MAINTENANCE_MODAL, 0, 1, 0.72f, 18);
        d.acv_button(lx + 154.0f, top_y + grp_h - 134.0f, 122.0f, 30.0f,
                     c.vfs_mods_enabled
                         ? (acv::are_vfs_mods_permitted(c) ? "MODS (ON)..." : "MODS (LOCK)")
                         : "MODS...",
                     ACT_OPEN_VFS_MODS_MODAL, 0, (c.vfs_mods_enabled && acv::are_vfs_mods_permitted(c)) ? 1 : 0, 0.72f, 18);
        d.acv_button(lx + 282.0f, top_y + grp_h - 134.0f, 140.0f, 30.0f,
                     "VOICE / SUBS...",
                     ACT_OPEN_DUAL_AUDIO_MODAL, 0, dual_custom ? 1 : 0, 0.72f, 18);
        d.acv_button(lx + 428.0f, top_y + grp_h - 134.0f, 104.0f, 30.0f,
                     "SUPPORT .ZIP",
                     ACT_EXPORT_SUPPORT_ZIP, 0, 0, 0.72f, 18);
        d.acv_button(lx + 12, top_y + grp_h - 98.0f, col_w - 24, 30.0f,
                     "RE-RUN SETUP / INSTALL WIZARD (ISO, UPDATE, RPCS3, FIRMWARE)",
                     ACT_RUN_SETUP_WIZARD, 0, 1, 0.78f, 19);
        d.acv_button(lx + 12, top_y + grp_h - 62.0f, (col_w - 32.0f) * 0.5f, 26.0f,
                     "OPEN DATA FOLDER", ACT_OPEN_FOLDER, 0, 0, 0.76f, 20);
        d.acv_button(lx + 20 + (col_w - 32.0f) * 0.5f, top_y + grp_h - 62.0f, (col_w - 32.0f) * 0.5f, 26.0f,
                     "OPEN SAVES FOLDER", ACT_OPEN_FOLDER, 1, 0, 0.76f, 20);
        d.acv_button(lx + 12, top_y + grp_h - 32.0f, (col_w - 32.0f) * 0.5f, 26.0f,
                     "OPEN LOGS FOLDER", ACT_OPEN_FOLDER, 2, 0, 0.76f, 21);
        d.acv_button(lx + 20 + (col_w - 32.0f) * 0.5f, top_y + grp_h - 32.0f, (col_w - 32.0f) * 0.5f, 26.0f,
                     "OPEN SHADER CACHE", ACT_OPEN_FOLDER, 3, 0, 0.76f, 21);

        /* Right column: Independent Callsign, P2P Port & Custom / LAN Server Settings */
        d.acv_bracket_group(rx, top_y, col_w, grp_h);
        d.acv_section_header(rx + 10, top_y + 6, col_w - 20, 22, "NETWORK, INDEPENDENT CALLSIGN & CUSTOM / LAN", kColCyan, 0.80f);
        const float nrs = 31.0f;
        const float nrh = 26.0f;
        auto net_btn = [&](int row, const char* lbl, const std::string& val, int act) {
            const std::string txt = std::string(acv::i18n_ui(lbl)) + ":  " + acv::i18n_ui(val.c_str());
            d.acv_button(rx + 12, r0 + nrs * row, col_w - 24, nrh, txt.c_str(), act, 0, 0, 0.80f);
        };
        net_btn(0, "Independent / Offline Callsign", c.online_id, ACT_EDIT_ONLINE_ID);
        net_btn(1, "Local P2P UDP Port", std::to_string(c.p2p_port), ACT_EDIT_P2P_PORT);
        net_btn(2, "Custom / LAN Protocol", acv::server_protocol_label(c.custom_server_proto), ACT_TOGGLE_SERVER_PROTO);
        net_btn(3, "Custom / LAN Host", c.custom_server_host, ACT_EDIT_HOST);
        net_btn(4, "Custom / LAN Port", std::to_string(c.custom_server_port), ACT_EDIT_PORT);
        net_btn(5, "Custom TLS Allow Self-Signed", c.custom_insecure_tls ? "ON" : "OFF", ACT_TOGGLE_INSECURE_TLS);
        net_btn(6, "Custom World Host", c.world_server_host, ACT_EDIT_WORLD_HOST);
        net_btn(7, "Custom World Port", std::to_string(c.world_server_port), ACT_EDIT_WORLD_PORT);
        net_btn(8, "Custom World PublicKey.pem", c.world_pubkey_path.empty() ? "(required for Custom World)" : c.world_pubkey_path, ACT_EDIT_WORLD_PUBKEY);
        const float ntest_y = r0 + nrs * 9 + 4.0f;
        const float half_nw = (col_w - 30.0f) * 0.5f;
        d.acv_button(rx + 12, ntest_y, half_nw + 28.0f, 28.0f,
                     "SERVER BOOKMARKS & LIVE BROWSER...",
                     ACT_OPEN_SERVER_BOOKMARKS, 0, 1, 0.74f, 22);
        d.acv_button(rx + 18 + half_nw + 28.0f, ntest_y, half_nw - 28.0f, 28.0f,
                     g_menu.net_test_busy ? "TESTING..." : "SELF-TEST",
                     ACT_NET_SELF_TEST, 0, 0, 0.74f, 22);
        if (g_menu.net_test_ran && !g_menu.net_test_summary.empty()) {
            const uint32_t ncol = g_menu.net_test_busy ? kColCyanSoft : (g_menu.net_test_ok ? kOlOk : kOlErr);
            d.text(rx + 14, ntest_y + 31.0f, 0.70f, ncol, g_menu.net_test_summary.c_str(), col_w - 28.0f);
        }
        draw_update_pill(d, rx + 12, top_y + grp_h - 42.0f, col_w - 24, 32.0f);
    }
}

void draw_preboot_news_locked(const DrawCtx& d, float px, float pw, float top_y, float grp_h)
{
    const float lx = px + 16.0f;
    const float lw = 532.0f;
    const float rx = lx + lw + 16.0f;
    const float rw = (px + pw - 16.0f) - rx;

    /* Left: Live OveredLink Server Announcements & Pilot Telemetry */
    d.acv_bracket_group(lx, top_y, lw, grp_h);
    d.acv_section_header(lx + 10, top_y + 6, lw - 20, 22, "OVEREDLINK NETWORK STATUS & ANNOUNCEMENTS", kColTitleOrange, 0.80f);

    const auto snap = acv::tactical_map_snapshot();
    const float stat_y = top_y + 38.0f;
    d.rect(lx + 14, stat_y, lw - 28, 66.0f, kColInsetBg);
    d.border(lx + 14, stat_y, lw - 28, 66.0f, 1.0f, 0x3A5468FFu);
    if (snap.valid) {
        char line1[128], line2[128];
        std::snprintf(line1, sizeof(line1), "LIVE ON OVERED.LINK:  %s",
                      format_pilots_online_count(snap.total_pilots).c_str());
        std::snprintf(line2, sizeof(line2), "OveredV Accounts: %d   |   Independent: %d   |   Lobbies: %d   |   Sorties: %d",
                      snap.overed_pilots, snap.independent_pilots, snap.open_rooms, snap.in_match);
        d.text(lx + 26, stat_y + 12, 0.96f, kColSeafoam, line1, lw - 52);
        d.text(lx + 26, stat_y + 38, 0.78f, kColText, line2, lw - 52);
    } else {
        d.text(lx + 26, stat_y + 16, 0.90f, kOlMuted, "Live pilot radar standing by (overed.link).", lw - 52);
        d.text(lx + 26, stat_y + 38, 0.78f, kOlDim, "World Mode seasons rotate every 60 days (1 featured boss Mon-Fri, all 5 on weekends).", lw - 52);
    }

    const auto motd = acv::server_announcement_snapshot();
    const float motd_y = stat_y + 80.0f;
    const float motd_h = grp_h - 178.0f;
    d.rect(lx + 14, motd_y, lw - 28, motd_h, kColInsetBg);
    const uint32_t m_acc = (motd.level == "maint") ? kOlErr : (motd.level == "warn") ? 0xF5B841FFu : kColCyan;
    d.border(lx + 14, motd_y, lw - 28, motd_h, 1.0f, motd.active ? m_acc : 0x2A3B4AFFu);
    if (motd.active && !motd.message.empty()) {
        d.rect(lx + 15, motd_y + 1, 4, motd_h - 2, m_acc);
        d.text(lx + 28, motd_y + 14, 1.02f, m_acc, motd.title.empty() ? "SERVER NOTICE" : motd.title.c_str(), lw - 56);
        /* Wrap message across up to 6 pixel-accurate UTF-8/CJK lines (#47) */
        const auto motd_lines = acv::utf8_wrap_lines(motd.message, 0.84f, lw - 56.0f, acv_ui_text_width);
        for (size_t ln = 0; ln < motd_lines.size() && ln < 6u; ++ln) {
            std::string ltxt = motd_lines[ln];
            if (ln == 5u && motd_lines.size() > 6u) {
                ltxt = acv::utf8_clip_ellipsis(ltxt + "...", 0.84f, lw - 56.0f, acv_ui_text_width);
            }
            d.text(lx + 28, motd_y + 44.0f + static_cast<float>(ln) * 22.0f, 0.84f, kColText, ltxt.c_str(), lw - 56);
        }
        if (!motd.url.empty()) {
            d.acv_button(lx + 28, motd_y + motd_h - 42.0f, 220.0f, 30.0f, "OPEN NOTICE LINK", ACT_OPEN_MOTD_URL, 0, 1, 0.82f);
        }
    } else {
        d.text(lx + 28, motd_y + 20, 0.92f, kColText, "No active server announcement.", lw - 56);
        d.text(lx + 28, motd_y + 48, 0.82f, kColTextDim,
               snap.valid ? "OveredLink relays, RPCN crossplay, and World Mode servers responding."
                          : "Live server telemetry and notices refresh automatically while online.",
               lw - 56);
    }

    draw_update_pill(d, lx + 14, top_y + grp_h - 46.0f, lw - 28, 34.0f);

    /* Right: Current OveredV Patch Notes */
    d.acv_bracket_group(rx, top_y, rw, grp_h);
    d.acv_section_header(rx + 10, top_y + 6, rw - 20, 22, "OVEREDV " OVEREDV_VERSION_STR "  //  PATCH NOTES", kColCyan, 0.80f);
    static const char* const kNotes[] = {
        "- Setup: Auto-downloads headless RPCS3 & official PS3 firmware on demand",
        "- Launcher: V+VD MFD UI, Save-First 3D Hangar Workshop & Live Friends Radar",
        "- Workshop & Hangar: Fixed custom AC decal mipmap artifacts on zoom (#75)",
        "- High-FPS: 90 FPS Online (OveredLink 90Hz) & 120 FPS Offline frame caps",
        "- Multiplayer: Added Community Server Bookmarks & Live Status Browser (#52)",
        "- Stability: Fixed rare mission-exit crash & auto-staged PS3 MP3 audio (#70)",
        "- Performance: Smoother Windows combat frame-pacing on multi-CCD CPUs (#71)",
        "- Launcher: Built-in one-click self-updater & Dual-Title Health Inspector (#40)",
        "- Graphics: Fixed close-range explosion particle sky artifacts (#21)",
        "- Verdict Day: Fixed Workshop & Sortie Overed Weapon glow rendering (#34)",
    };
    float ny = top_y + 42.0f;
    for (const char* line : kNotes) {
        d.text(rx + 20.0f, ny, 0.84f, kColText, line, rw - 40.0f);
        ny += 28.0f;
    }
    d.acv_button(rx + 16.0f, top_y + grp_h - 46.0f, rw - 32.0f, 34.0f,
                 "OPEN GITHUB RELEASES / CHANGELOG", ACT_OPEN_UPDATE_URL, 0, 0, 0.84f);
}

void draw_preboot_game_hub_locked(const DrawCtx& d, unsigned win_w, unsigned win_h, uint64_t now)
{
    const float e = 1.0f - std::pow(1.0f - std::clamp(g_menu.screen_anim_t, 0.0f, 1.0f), 3.0f);
    DrawCtx sd = d;
    sd.dx = (1.0f - e) * static_cast<float>(g_menu.screen_anim_dir) * 24.0f;
    sd.opacity = d.opacity * (0.25f + 0.75f * e);

    draw_v_vd_mfd_shell_locked(
        d, sd, win_w, win_h, now,
        "",
        "SELECT A TITLE HANGAR BAY TO ENTER WORKSHOP & PLAY MODES, OR OPEN LIVE RADAR MAP",
        /*show_watermark=*/false);

    /* Top Hardware Trench: [_[# Pilots Online/Offline]_..._[OVEREDV]_[VERSION]_..._[LANG:EN]_] */
    const auto msnap = acv::tactical_map_snapshot();
    {
        DrawCtx hd = sd;
        hd.dx = 0.0f;
        hd.focus_zone = acv::kNavZoneTopBar;

        const bool is_offline = (g_menu.cfg.active_server_idx == 0) || !msnap.valid;
        const std::string ptxt = is_offline
            ? std::string(acv::i18n_ui("OFFLINE"))
            : format_pilots_online_count(msnap.total_pilots);
        const uint32_t led_col = is_offline
            ? 0x7A8C9CFFu
            : (msnap.total_pilots > 0 ? kColAmberTicker : kColSeafoam);
        const float p_sc = 0.76f;
        const float p_tw = hd.measure(ptxt.c_str(), p_sc, false);
        const float p_th = static_cast<float>(ACV_UI_FONT_H) * p_sc * hd.text_scale;
        const float pill_x = 46.0f, pill_y = 18.0f, pill_h = 28.0f;
        const float pill_w = std::max(108.0f, 26.0f + p_tw + 12.0f);
        hd.rect(pill_x, pill_y, pill_w, pill_h, 0x091017F0u);
        hd.border(pill_x, pill_y, pill_w, pill_h, 1.0f, 0x263846FFu);
        hd.rect(pill_x + 10.0f, 32.0f - 3.0f, 6.0f, 6.0f, led_col);
        hd.text(pill_x + 23.0f, 32.0f - p_th * 0.5f, p_sc, led_col, ptxt.c_str(), 220.0f);

        const char* lang_pill = (acv::i18n_locale() == acv::UiLocale::ZhCn) ? "LANG: 中文" : "LANG: EN";
        hd.acv_button(1234.0f - 118.0f, 18.0f, 118.0f, 28.0f, lang_pill, ACT_CYCLE_UI_LANGUAGE, +1, 0, 0.76f, 3);
    }

    /* Alert banners inside upper CRT cavity if Safe Mode, missing flashMP3, or last-run crash */
    float bay_y = 74.0f;
    float bay_h = 486.0f;
    {
        static uint64_t s_mp3_check_ms = 0;
        static bool     s_mp3_missing  = false;
        const uint64_t now_mp3 = now_steady_ms();
        if (!g_menu.cfg.safe_mode_active && (s_mp3_check_ms == 0 || (now_mp3 - s_mp3_check_ms) > 2000u)) {
            s_mp3_check_ms = now_mp3;
            const auto rt_acv  = probe_game_files_locked(overed::TitleId::Acv);
            const auto rt_acvd = probe_game_files_locked(overed::TitleId::Acvd);
            const bool any_installed = rt_acv.ready || rt_acvd.ready;
            auto has_mp3 = [](const std::string& df) {
                if (df.empty()) return false;
                std::error_code ec;
                return std::filesystem::is_regular_file(acv::setup::u8_path(df) / "sys" / "external" / "flashMP3.pic", ec);
            };
            s_mp3_missing = any_installed && !has_mp3(rt_acv.dev_flash) && !has_mp3(rt_acvd.dev_flash);
        }
        const bool has_crash = acv::diagnostics_last_run_crash_info().crashed;
        if (g_menu.cfg.safe_mode_active || s_mp3_missing || has_crash) {
            bay_y = 106.0f;
            bay_h = 454.0f;
            sd.focus_zone = acv::kNavZoneTopBar;
            if (g_menu.cfg.safe_mode_active) {
                sd.grad(56.0f, 68.0f, 440.0f, 30.0f, 0x3D240EEAu, 0x1E1004EAu);
                sd.border(56.0f, 68.0f, 440.0f, 30.0f, 1.0f, kColTitleOrange);
                sd.rect(57.0f, 69.0f, 4.0f, 28.0f, kColTitleOrange);
                sd.text(68.0f, 76.0f, 0.74f, kColTitleOrange, "SAFE MODE  //  720p WINDOWED / BALANCED", 416.0f);
            } else if (s_mp3_missing) {
                sd.grad(56.0f, 68.0f, 490.0f, 30.0f, 0x4A2C0AEAu, 0x241404EAu);
                sd.border(56.0f, 68.0f, 490.0f, 30.0f, 1.0f, kColTitleOrange);
                sd.rect(57.0f, 69.0f, 4.0f, 28.0f, kColTitleOrange);
                sd.text(68.0f, 76.0f, 0.74f, kColTitleOrange, "! NO AUDIO: flashMP3.pic MISSING (dev_flash)", 356.0f);
                sd.acv_button(434.0f, 70.0f, 106.0f, 26.0f, "OPEN DATA", ACT_OPEN_FOLDER, 0, 0, 0.72f, 4);
            }
            if (has_crash) {
                sd.grad(868.0f, 68.0f, 356.0f, 30.0f, 0x4A181AEAu, 0x240A0CEAu);
                sd.border(868.0f, 68.0f, 356.0f, 30.0f, 1.0f, kOlErr);
                sd.rect(869.0f, 69.0f, 4.0f, 28.0f, kOlErr);
                sd.text(880.0f, 76.0f, 0.76f, kOlFg, "! LAST RUN CRASHED", 190.0f);
                sd.acv_button(1078.0f, 70.0f, 110.0f, 26.0f, "REPORT", ACT_REPORT_BUG, 0, 0, 0.74f, 5);
                sd.acv_button(1194.0f, 70.0f, 26.0f, 26.0f, "X", ACT_DISMISS_CRASH, 0, 0, 0.74f, 5);
            }
        }
    }

    /* Twin Symmetric Hangar Sortie Bays (ARMORED CORE V | ARMORED CORE: VERDICT DAY) */
    sd.focus_zone = acv::kNavZoneContent;
    const float bay_w = 574.0f;
    const float x_acv = 56.0f, x_acvd = 650.0f;

    auto draw_hangar_bay_card = [&](int bay_idx, float bx, overed::TitleId tid, bool files_ok,
                                    bool has_3d, int tex_3d, int tex_logo, int lw, int lh,
                                    const std::string& ac_name, uint32_t title_acc) {
        bool pad_f = false;
        const bool hov = sd.add_focus_hit(bx, bay_y, bay_w, bay_h, ACT_HUB_SELECT_GAME, bay_idx, 10, false, &pad_f);
        g_menu.hub_card_anim[bay_idx] += ((hov ? 1.0f : 0.0f) - g_menu.hub_card_anim[bay_idx]) * g_menu.ui_lerp_k;
        const float cy = bay_y - 2.0f * g_menu.hub_card_anim[bay_idx];

        /* Recessed double-framed Dark Blue Hangar Viewport */
        sd.rect(bx - 1.0f, cy - 1.0f, bay_w + 2.0f, bay_h + 2.0f, 0x020408D8u);
        sd.grad(bx, cy, bay_w, bay_h, 0x07101AFCu, 0x03060BFCu);

        const auto& td = overed::title_descriptor(tid);
        const std::string sku  = overed::title_sku_patch_label(tid);

        if (files_ok && has_3d && tex_3d > 0) {
            /* Full-color painted 3D AC standing in front of the blue hangar back wall + centered V/VD logo */
            sd.image(tex_3d, bx + 2.0f, cy + 2.0f, bay_w - 4.0f, bay_h - 4.0f,
                     hov ? 0xFFFFFFFFu : 0xEAF2F8FCu);
            sd.grad(bx + 2.0f, cy + 2.0f, bay_w - 4.0f, 44.0f, 0x060C1488u, 0x060C1400u);
        } else {
            /* Clean blue hangar back wall with centered official disc logo (matching 3D back-wall placement) */
            sd.acv_blueprint_grid(bx + 8.0f, cy + 8.0f, bay_w - 16.0f, bay_h - 86.0f, 32.0f);
            if (tex_logo > 0 && lw > 0 && lh > 0) {
                const float aspect = static_cast<float>(lw) / static_cast<float>(lh);
                float dh = (bay_h - 4.0f) * 0.54f, dw = dh * aspect;
                const float max_dw = (bay_w - 4.0f) * 0.78f;
                if (dw > max_dw) { dw = max_dw; dh = dw / aspect; }
                const float lx = bx + (bay_w - dw) * 0.5f;
                const float ly = cy + 2.0f + (bay_h - 4.0f) * 0.34f - dh * 0.5f;
                sd.image(tex_logo, lx + 2.0f, ly + 2.0f, dw, dh, 0x03060AC8u);
                sd.image(tex_logo, lx, ly, dw, dh, files_ok ? 0xEBF4FAEEu : 0xB8CBE098u);
            } else {
                const float mid_y = cy + (bay_h - 82.0f) * 0.5f;
                draw_v_chevron(sd, bx + bay_w * 0.5f, mid_y - 36.0f, 1.85f, false,
                               files_ok ? title_acc : 0x7A8C9C99u);
                const float tw = sd.measure(td.display_name, 1.24f, true);
                sd.raw_text(bx + (bay_w - tw) * 0.5f, mid_y + 24.0f, 1.24f,
                            files_ok ? 0xEDF4F8FFu : 0xA4B4C2CCu, td.display_name);
            }
            if (!files_ok) {
                const float pw = 368.0f, ph = 34.0f;
                const float px = bx + (bay_w - pw) * 0.5f;
                const float py = cy + bay_h - 134.0f;
                sd.rect(px, py, pw, ph, 0x160A0AF0u);
                sd.border(px, py, pw, ph, 1.0f, hov ? 0xFF726CFFu : 0xB8423EFFu);
                sd.rect(px + 1.0f, py + 1.0f, 4.0f, ph - 2.0f, kOlErr);
                const char* ni_msg = (tid == overed::TitleId::Acvd)
                    ? "VERDICT DAY NOT INSTALLED  -  CLICK FOR SETUP"
                    : "ARMORED CORE V NOT INSTALLED  -  CLICK FOR SETUP";
                sd.text(px + 14.0f, py + 9.0f, 0.76f, hov ? 0xFFD8D6FFu : 0xF2B2AEFFu, ni_msg, pw - 24.0f);
            }
        }

        /* Top-right military maturity stencil tag ([BETA] / [ALPHA], no duplicate version string) */
        {
            const std::string tag_str = std::string("[") + td.maturity_badge + "]";
            const float tw = sd.measure(tag_str.c_str(), 0.74f, true);
            const float pw = tw + 20.0f, ph = 22.0f;
            const float px = bx + bay_w - pw - 14.0f, py = cy + 14.0f;
            sd.rect(px, py, pw, ph, 0x060B10E8u);
            sd.border(px, py, pw, ph, 1.0f, title_acc);
            sd.rect(px + 1.0f, py + 1.0f, 3.0f, ph - 2.0f, title_acc);
            const float th = static_cast<float>(ACV_UI_FONT_H) * 0.74f * sd.text_scale;
            sd.raw_text(px + 11.0f, py + (ph - th) * 0.5f, 0.74f, 0xF4FAFFFFu, tag_str.c_str());
        }

        /* Lower Hangar ACVD ┌ ┐ └ ┘ Micro-Reticle Dossier Strip (h=74) */
        const float dy = cy + bay_h - 76.0f, dh = 74.0f;
        sd.grad(bx + 2.0f, dy - 18.0f, bay_w - 4.0f, 18.0f, 0x05080C00u, 0x05080CECu);
        sd.rect(bx + 2.0f, dy, bay_w - 4.0f, dh, 0x081017F6u);
        sd.rect(bx + 10.0f, dy + 6.0f, bay_w - 20.0f, 30.0f, 0x0E1A24ECu);
        sd.rect(bx + 10.0f, dy + 38.0f, bay_w - 20.0f, 28.0f, 0x0A131BECu);
        sd.acvd_micro_reticle(bx + 10.0f, dy + 6.0f, bay_w - 20.0f, 60.0f,
                              hov ? kColSeafoam : (files_ok ? 0x3D6278CCu : 0x8A3C3ACCu));

        const std::string unit_ln = !files_ok
            ? (std::string("BAY 0") + std::to_string(bay_idx + 1) + "  //  AWAITING DISC OR ISO INSTALLATION")
            : (!ac_name.empty()
                   ? ("UNIT  //  " + ac_name)
                   : (std::string("BAY 0") + std::to_string(bay_idx + 1) + "  //  " + td.display_name));
        sd.rect(bx + 18.0f, dy + 18.0f, 5.0f, 5.0f, files_ok ? (hov ? kColSeafoam : title_acc) : kOlErr);
        sd.text(bx + 30.0f, dy + 13.0f, 0.80f, hov ? 0xFFFFFFFFu : kColText, unit_ln.c_str(), 330.0f);

        const char* cta = !files_ok
            ? (hov ? "RUN SETUP  >" : "SETUP REQUIRED")
            : (hov ? "ENTER WORKSHOP  >" : "SORTIE READY");
        const uint32_t cta_col = !files_ok
            ? (hov ? 0xFF8884FFu : 0xE26662FFu)
            : (hov ? kColSeafoam : title_acc);
        const float ctw = sd.measure(cta, 0.82f);
        sd.text(bx + bay_w - 22.0f - ctw, dy + 13.0f, 0.82f, cta_col, cta);

        const char* mode_desc = (tid == overed::TitleId::Acvd)
            ? "VERDICT WAR  |  FREE BATTLE  |  UNAC & RPCS3 CROSSPLAY"
            : "WORLD MODE  |  FREE BATTLE  |  INDEPENDENT & RPCS3 CROSSPLAY";
        sd.text(bx + 30.0f, dy + 45.0f, 0.72f, kOlMuted, mode_desc, 380.0f);
        const float skuw = sd.measure(sku.c_str(), 0.70f, true);
        sd.raw_text(bx + bay_w - 22.0f - skuw, dy + 45.0f, 0.70f, kOlDim, sku.c_str());

        /* Outer double-framed Hangar Bay border */
        const uint32_t rim = !files_ok
            ? (hov ? 0xFF6A66FFu : 0x7A2E30FFu)
            : (hov ? kColSeafoam : 0x364E60FFu);
        sd.rect(bx + 1.0f, cy + 1.0f, bay_w - 2.0f, hov ? 3.0f : 2.0f,
                !files_ok ? kOlErr : (hov ? kColSeafoam : title_acc));
        sd.border(bx, cy, bay_w, bay_h, hov ? 1.6f : 1.0f, rim);
        sd.acv_corner_ticks(bx, cy, bay_w, bay_h, 10.0f, !files_ok ? kOlErr : (hov ? kColSeafoam : title_acc));
        if (pad_f) sd.draw_focus_frame(bx, cy, bay_w, bay_h);
    };

    if (!g_menu.game_files_probed) probe_game_files_locked(overed::TitleId::Acv);
    if (!g_menu.acvd_files_probed) probe_game_files_locked(overed::TitleId::Acvd);

    draw_hangar_bay_card(0, x_acv, overed::TitleId::Acv, g_menu.game_files_ready,
                         g_menu.ac_preview_3d_bound, g_menu.tex_acv_head,
                         g_menu.tex_acv_logo, g_menu.acv_logo_w, g_menu.acv_logo_h,
                         g_menu.ac_preview_ac_name, kColTitleOrange);

    draw_hangar_bay_card(1, x_acvd, overed::TitleId::Acvd, g_menu.acvd_files_ready,
                         g_menu.acvd_preview_3d_bound, g_menu.tex_acvd_head,
                         g_menu.tex_acvd_logo, g_menu.acvd_logo_w, g_menu.acvd_logo_h,
                         g_menu.acvd_preview_ac_name, kColAmberTicker);

    /* Symmetric 3-Button Command Row: OPTIONS | FRIENDS & LIVE MAP | NEWS & PATCH NOTES */
    const float row_y = bay_y + bay_h + 14.0f, row_h = 46.0f;
    const float bw3 = (1168.0f - 24.0f) / 3.0f; /* 381.3 px each */
    sd.acv_button(56.0f, row_y, bw3, row_h, "OPTIONS", ACT_PREBOOT_SCREEN,
                  static_cast<int>(PrebootScreen::Options), 0, 0.94f, 0);

    const auto ssnap = acv::social_get_snapshot();
    const size_t unread = ssnap.invites.size() + ssnap.friend_requests.size();
    std::string fr_lbl = "FRIENDS & LIVE MAP";
    if (unread > 0) fr_lbl += "  (" + std::to_string(unread) + " NEW)";
    else if (msnap.valid && msnap.total_pilots > 0) fr_lbl += "  [" + std::to_string(msnap.total_pilots) + " LIVE]";
    sd.acv_button(56.0f + bw3 + 12.0f, row_y, bw3, row_h, fr_lbl.c_str(), ACT_PREBOOT_SCREEN,
                  static_cast<int>(PrebootScreen::Friends), 0, 0.90f, 0);

    const auto motd = acv::server_announcement_snapshot();
    const bool has_motd = motd.active && !motd.message.empty() && motd.id != g_menu.dismissed_motd_id;
    const float nx = 56.0f + (bw3 + 12.0f) * 2.0f;
    sd.acv_button(nx, row_y, bw3, row_h,
                  has_motd ? "NEWS & PATCH NOTES  [NOTICE]" : "NEWS & PATCH NOTES",
                  ACT_PREBOOT_SCREEN, static_cast<int>(PrebootScreen::News), 0, 0.90f, 0);
    if (has_motd) {
        sd.rect(nx + 1.0f, row_y + 1.0f, 4.0f, row_h - 2.0f, kColTitleOrange);
    }
}

void draw_preboot_inline_setup_locked(const DrawCtx& d, unsigned win_w, unsigned win_h, uint64_t now)
{
    const float e = 1.0f - std::pow(1.0f - std::clamp(g_menu.screen_anim_t, 0.0f, 1.0f), 3.0f);
    DrawCtx sd = d;
    sd.dx = (1.0f - e) * static_cast<float>(g_menu.screen_anim_dir) * 24.0f;
    sd.opacity = d.opacity * (0.20f + 0.80f * e);

    ensure_setup_app_initialized_locked();

    /* Snapshot SetupApp state safely without holding SetupApp::mtx during draw calls. */
    acv::setup::ViewMode vm = acv::setup::ViewMode::Configure;
    acv::setup::ScanState sc;
    std::string boot_st, step_name, step_detail, prog_lbl, err_msg, err_detail;
    int step_idx = 0, step_tot = 7;
    double prog_frac = 0.0, eta_s = -1.0;
    std::vector<std::string> log_snap;
    bool worker_busy = false;
    if (g_menu.setup_app) {
        worker_busy = g_menu.setup_app->worker_running.load();
        std::lock_guard<std::mutex> slk(g_menu.setup_app->mtx);
        vm = g_menu.setup_app->mode;
        sc = g_menu.setup_app->scan;
        boot_st = g_menu.setup_app->bootstrap_status;
        step_idx = g_menu.setup_app->step_index;
        step_tot = g_menu.setup_app->step_total;
        step_name = g_menu.setup_app->step_name;
        step_detail = g_menu.setup_app->step_detail;
        prog_frac = g_menu.setup_app->progress_frac;
        eta_s = g_menu.setup_app->eta_s;
        prog_lbl = g_menu.setup_app->progress_label;
        err_msg = g_menu.setup_app->error_msg;
        err_detail = g_menu.setup_app->error_detail;
        log_snap.assign(g_menu.setup_app->logs.begin(), g_menu.setup_app->logs.end());
    }
    const bool is_acvd_setup = (g_menu.selected_title == overed::TitleId::Acvd);
    const auto& sdesc = overed::title_descriptor(g_menu.selected_title);
    const bool title_ready = is_acvd_setup ? g_menu.acvd_files_ready : g_menu.game_files_ready;
    if (vm == acv::setup::ViewMode::Done &&
        (!title_ready || g_menu.setup_build_started_in_session)) {
        const bool built_in_session = g_menu.setup_build_started_in_session;
        g_menu.setup_build_started_in_session = false;
        probe_game_files_locked(g_menu.selected_title);
        if (built_in_session && !g_menu.hub_deferred_mode) {
            g_menu.setup_rebuilt_module = true;
        }
    }
    const bool built_ready = (is_acvd_setup ? g_menu.acvd_files_ready : g_menu.game_files_ready) ||
                             sc.already_built || vm == acv::setup::ViewMode::Done;

    const char* hdr = is_acvd_setup
        ? "ARMORED CORE: VERDICT DAY [ALPHA]  //  GAME SETUP"
        : "ARMORED CORE V  //  GAME SETUP & FILES";
    draw_v_vd_mfd_shell_locked(
        d, sd, win_w, win_h, now, hdr,
        "CONFIGURE DISC / ISO, OFFICIAL PATCH, RPCS3 DECRYPTION & PS3 FIRMWARE FOR ONE-TIME LOCAL BUILD");

    /* Top Hardware Trench switches */
    {
        DrawCtx hd = sd;
        hd.dx = 0.0f;
        hd.focus_zone = acv::kNavZoneTopBar;
        const PrebootScreen back_scr = (g_menu.preboot_prev_screen == PrebootScreen::PlaySelect && built_ready)
            ? PrebootScreen::PlaySelect : PrebootScreen::GameHub;
        const char* back_lbl = (back_scr == PrebootScreen::PlaySelect) ? "< WORKSHOP" : "< BACK TO GAMES";
        hd.acv_button(46.0f, 18.0f, 166.0f, 28.0f, back_lbl, ACT_PREBOOT_SCREEN,
                      static_cast<int>(back_scr), 0, 0.78f, 1);
        if (vm != acv::setup::ViewMode::Building) {
            hd.acv_button(934.0f, 18.0f, 154.0f, 28.0f, "INSTALL FOLDER...",
                          ACT_SETUP_CHANGE_DATA_DIR, 0, 0, 0.76f, 2);
            hd.acv_button(1096.0f, 18.0f, 138.0f, 28.0f, worker_busy ? "SCANNING..." : "RE-SCAN",
                          ACT_SETUP_RESCAN, 0, 0, 0.78f, 2);
        }
    }

    sd.focus_zone = acv::kNavZoneContent;
    const float bx = 196.0f, bw = 888.0f;

    if (vm == acv::setup::ViewMode::Building || vm == acv::setup::ViewMode::Error) {
        const bool is_err = (vm == acv::setup::ViewMode::Error);
        const float py = 82.0f, ph = 532.0f;
        sd.grad(bx, py, bw, ph, is_err ? 0x201014F6u : 0x0E1620F6u, 0x070B11F8u);
        sd.acv_chamfer_frame(bx, py, bw, ph, 14.0f, is_err ? kOlErr : kColTitleOrange);
        char st_hdr[128];
        if (is_err) {
            std::snprintf(st_hdr, sizeof(st_hdr), "SETUP ERROR  //  %s",
                          step_name.empty() ? "BUILD FAILED" : step_name.c_str());
        } else {
            std::snprintf(st_hdr, sizeof(st_hdr), "BUILDING GAME FILES  //  STEP %d OF %d: %s",
                          std::max(1, step_idx), std::max(1, step_tot), step_name.c_str());
        }
        sd.acv_section_header(bx + 18.0f, py + 14.0f, bw - 36.0f, 32.0f, st_hdr,
                              is_err ? kOlErr : kColTitleOrange, 0.90f);

        const std::string sub = is_err ? (err_msg.empty() ? "Build failed - inspect log below" : err_msg)
                                       : (!prog_lbl.empty() ? prog_lbl : step_detail);
        sd.text(bx + 20.0f, py + 56.0f, 0.86f, is_err ? 0xFFB8B4FFu : kColText, sub.c_str(), bw - 40.0f);

        if (!is_err) {
            const float bar_x = bx + 20.0f, bar_y = py + 84.0f, bar_w = bw - 40.0f, bar_h = 22.0f;
            sd.rect(bar_x, bar_y, bar_w, bar_h, 0x060A0FFF);
            sd.border(bar_x, bar_y, bar_w, bar_h, 1.0f, 0x3D5F78FFu);
            const float overall = std::clamp(
                (static_cast<float>(std::max(0, step_idx - 1)) + static_cast<float>(prog_frac)) /
                static_cast<float>(std::max(1, step_tot)), 0.0f, 1.0f);
            if (overall > 0.002f) {
                sd.grad(bar_x + 2.0f, bar_y + 2.0f, (bar_w - 4.0f) * overall, bar_h - 4.0f,
                        kColTitleOrange, 0xB85410FFu);
            }
            char pct[96];
            if (eta_s >= 1.0) {
                std::snprintf(pct, sizeof(pct), "%.0f%%  (ETA ~%ds)", overall * 100.0f, static_cast<int>(eta_s));
            } else {
                std::snprintf(pct, sizeof(pct), "%.0f%%", overall * 100.0f);
            }
            sd.text(bar_x + 10.0f, bar_y + 3.0f, 0.80f, 0xFFFFFFFFu, pct, bar_w - 20.0f);
        }

        const float lx = bx + 20.0f, ly = py + 116.0f, lw = bw - 40.0f, lh = 340.0f;
        sd.rect(lx, ly, lw, lh, 0x05080DE8u);
        sd.border(lx, ly, lw, lh, 1.0f, 0x263A4CFFu);
        const int vis_lines = 16;
        const int total_lines = static_cast<int>(log_snap.size());
        const int max_up = std::max(0, total_lines - vis_lines);
        g_menu.setup_log_scroll = std::clamp(g_menu.setup_log_scroll, 0, max_up);
        const int end_i = total_lines - g_menu.setup_log_scroll;
        const int start_i = std::max(0, end_i - vis_lines);
        for (int i = start_i; i < end_i; ++i) {
            const float row_y = ly + 8.0f + static_cast<float>(i - start_i) * 20.0f;
            const std::string& ln = log_snap[static_cast<size_t>(i)];
            const uint32_t col = (ln.rfind("ERROR:", 0) == 0) ? kOlErr
                               : (ln.rfind("==>", 0) == 0)    ? kColTitleOrange : kColCyanSoft;
            sd.text(lx + 10.0f, row_y, 0.74f, col, ln.c_str(), lw - 20.0f);
        }

        const float cy = py + ph - 58.0f;
        sd.acv_button(lx,           cy, 96.0f,  40.0f, "LOG UP",   ACT_SETUP_LOG_SCROLL, +5, 0, 0.80f, 15);
        sd.acv_button(lx + 104.0f,  cy, 108.0f, 40.0f, "LOG DOWN", ACT_SETUP_LOG_SCROLL, -5, 0, 0.80f, 15);
        sd.acv_button(lx + 220.0f,  cy, 134.0f, 40.0f, "COPY LOG", ACT_SETUP_COPY_LOG,    0, 0, 0.80f, 15);
        sd.acv_button(lx + 362.0f,  cy, 134.0f, 40.0f, "OPEN LOG", ACT_SETUP_OPEN_LOG,    0, 0, 0.80f, 15);
        if (is_err) {
            sd.acv_button(lx + lw - 220.0f, cy, 220.0f, 40.0f, "BACK TO SETUP",
                          ACT_SETUP_RESCAN, 0, 1, 0.88f, 16);
        } else {
            sd.acv_button(lx + lw - 220.0f, cy, 220.0f, 40.0f,
                          now <= g_menu.setup_cancel_until_ms ? "CONFIRM CANCEL?" : "CANCEL BUILD",
                          ACT_SETUP_CANCEL_BUILD, 0, 2, 0.86f, 16);
        }
    } else {
        if (!boot_st.empty()) {
            sd.text(bx, 70.0f, 0.78f, kColTitleOrange, boot_st.c_str(), bw);
        } else if (vm == acv::setup::ViewMode::Done) {
            sd.text(bx, 70.0f, 0.80f, kOlOk,
                    is_acvd_setup
                        ? "ACVD game files built and verified! Choose Verdict War or Independent below."
                        : "Game files built and verified! Choose Log Into OveredV or Launch Independent below.",
                    bw);
        } else {
            const std::string dd = g_menu.setup_app ? g_menu.setup_app->data_dir : acv::resolve_active_paths(g_menu.cfg).data_dir;
            const auto dsp = acv::maint::query_disk_space(dd);
            std::string dline = is_acvd_setup
                ? ("ACVD isolated data: " + acv::setup::path_u8(overed::title_root_dir(acv::setup::u8_path(dd), overed::TitleId::Acvd)) + "  (shares tools/)")
                : ("Install / Data folder: " + dd);
            if (dsp.ok) dline += "  (" + acv::maint::format_bytes_human(dsp.available_bytes) + " free)";
            sd.text(bx, 70.0f, 0.76f, kColCyanSoft, dline.c_str(), bw);
        }
        auto draw_setup_box = [&](float y, const char* num, const char* title, const char* subtitle,
                                  const std::string& status, bool ok, bool warn_only) {
            const float bh = 86.0f;
            const uint32_t strip = ok ? kOlOk : (warn_only ? kColTitleOrange : kOlErr);
            sd.grad(bx, y, bw, bh, 0x0F1722F2u, 0x070B11F6u);
            sd.border(bx, y, bw, bh, 1.1f, ok ? 0x3D6A5AFFu : 0x3C5D74FFu);
            sd.rect(bx + 1.0f, y + 1.0f, 5.0f, bh - 2.0f, strip);
            sd.acvd_micro_reticle(bx, y, bw, bh, ok ? kOlOk : kColSeafoam);

            sd.text(bx + 18.0f, y + 10.0f, 0.78f, strip, num, 42.0f);
            sd.text(bx + 52.0f, y + 8.0f,  1.00f, 0xF4FAFFFFu, title, 430.0f);
            sd.text(bx + 52.0f, y + 34.0f, 0.78f, ok ? kOlOk : (warn_only ? kColTitleOrange : 0xFFB8B4FFu),
                    status.c_str(), 490.0f);
            sd.text(bx + 52.0f, y + 58.0f, 0.72f, kOlMuted, subtitle, 490.0f);
        };

        const float y0 = 94.0f, step_y = 96.0f;
        /* Box 1: ISO INSTALL */
        const std::string disc_sub = std::string("Select ") + sdesc.title_id + " PS3_GAME folder or decrypted .iso.";
        const std::string disc_scan = std::string("Scanning for ") + sdesc.display_name + " disc...";
        draw_setup_box(y0 + step_y * 0, "01", "ISO INSTALL  //  GAME DISC",
                       disc_sub.c_str(),
                       sc.loaded ? sc.disc_msg : disc_scan,
                       sc.loaded && sc.disc_ok, !sc.loaded);
        sd.acv_button(bx + bw - 310.0f, y0 + 22.0f, 144.0f, 42.0f, "BROWSE FOLDER",
                      ACT_SETUP_BROWSE_DISC, 0, sc.disc_ok ? 0 : 1, 0.80f, 10);
        sd.acv_button(bx + bw - 158.0f, y0 + 22.0f, 144.0f, 42.0f, "BROWSE ISO",
                      ACT_SETUP_BROWSE_ISO, 0, 0, 0.80f, 10);

        /* Box 2: UPDATE INSTALL */
        const std::string upd_hdr = std::string("UPDATE INSTALL  //  PATCH ") + sdesc.update_version;
        const std::string upd_sub = std::string("Auto-downloads & verifies official ") + sdesc.title_id +
                                    " v" + sdesc.update_version + " PKG, or browse local PKG/EBOOT.";
        const std::string upd_scan = std::string("Checking Update ") + sdesc.update_version + "...";
        draw_setup_box(y0 + step_y * 1, "02", upd_hdr.c_str(),
                       upd_sub.c_str(),
                       sc.loaded ? sc.eboot_msg : upd_scan,
                       sc.loaded && sc.eboot_ok, !sc.loaded);
        sd.acv_button(bx + bw - 214.0f, y0 + step_y + 22.0f, 200.0f, 42.0f, "BROWSE UPDATE / EBOOT",
                      ACT_SETUP_BROWSE_UPDATE, 0, 0, 0.78f, 11);

        /* Box 3: RPCS3 // AUTO-DECRYPT & SAVE IMPORT */
        std::string rpcs3_sub = is_acvd_setup
            ? "Auto-downloads headless RPCS3 if needed, or browse existing RPCS3 for DLC/saves."
            : "Auto-downloads headless RPCS3 if needed, or browse existing RPCS3 to import saves.";
        if (!is_acvd_setup && !g_menu.setup_rpcs3_saves.empty()) {
            const int si = std::clamp(g_menu.setup_rpcs3_save_idx, 0, static_cast<int>(g_menu.setup_rpcs3_saves.size()) - 1);
            const auto& sv = g_menu.setup_rpcs3_saves[static_cast<size_t>(si)];
            rpcs3_sub = "RPCS3 Save [" + sv.user_id + "]: " +
                        (sv.pilot_name.empty() ? "Pilot" : sv.pilot_name) +
                        " (" + format_au_short(sv.money_au) + (sv.has_paint ? ", +emblems)" : ")");
        }
        draw_setup_box(y0 + step_y * 2, "03", "RPCS3  //  AUTO-DECRYPT & SAVE IMPORT",
                       rpcs3_sub.c_str(),
                       sc.loaded ? sc.rpcs3_msg : "Scanning RPCS3 installations...",
                       sc.loaded && sc.rpcs3_ok, !sc.loaded || !sc.rpcs3_needed);
        if (!is_acvd_setup && g_menu.setup_rpcs3_saves.size() > 1) {
            const int si = std::clamp(g_menu.setup_rpcs3_save_idx, 0, static_cast<int>(g_menu.setup_rpcs3_saves.size()) - 1);
            const std::string ulbl = "USER " + g_menu.setup_rpcs3_saves[static_cast<size_t>(si)].user_id;
            sd.acv_button(bx + bw - 348.0f, y0 + step_y * 2 + 22.0f, 108.0f, 42.0f, ulbl.c_str(),
                          ACT_SETUP_CYCLE_RPCS3_USER, +1, 0, 0.76f, 12);
            sd.acv_button(bx + bw - 234.0f, y0 + step_y * 2 + 22.0f, 112.0f, 42.0f, "IMPORT SAVE",
                          ACT_SETUP_IMPORT_RPCS3_NOW, 0, 0, 0.76f, 12);
            sd.acv_button(bx + bw - 116.0f, y0 + step_y * 2 + 22.0f, 102.0f, 42.0f, "RPCS3...",
                          ACT_SETUP_BROWSE_RPCS3, 0, 0, 0.76f, 12);
        } else if (!is_acvd_setup && !g_menu.setup_rpcs3_saves.empty()) {
            sd.acv_button(bx + bw - 310.0f, y0 + step_y * 2 + 22.0f, 144.0f, 42.0f, "IMPORT SAVE",
                          ACT_SETUP_IMPORT_RPCS3_NOW, 0, 0, 0.80f, 12);
            sd.acv_button(bx + bw - 158.0f, y0 + step_y * 2 + 22.0f, 144.0f, 42.0f, "BROWSE RPCS3",
                          ACT_SETUP_BROWSE_RPCS3, 0, 0, 0.80f, 12);
        } else {
            sd.acv_button(bx + bw - 214.0f, y0 + step_y * 2 + 22.0f, 200.0f, 42.0f, "BROWSE RPCS3",
                          ACT_SETUP_BROWSE_RPCS3, 0, 0, 0.80f, 12);
        }

        /* Box 4: FIRMWARE INSTALL // PS3 SYSTEM SOFTWARE */
        draw_setup_box(y0 + step_y * 3, "04", "FIRMWARE INSTALL  //  PS3 SYSTEM SOFTWARE",
                       "Auto-downloads official PS3 firmware (shared across ACV & ACVD), or browse dev_flash / PUP.",
                       sc.loaded ? sc.fw_msg : "Scanning PS3 dev_flash...",
                       sc.loaded && sc.fw_ok, !sc.loaded);
        sd.acv_button(bx + bw - 310.0f, y0 + step_y * 3 + 22.0f, 152.0f, 42.0f, "BROWSE DEV_FLASH",
                      ACT_SETUP_BROWSE_FW, 0, sc.fw_ok ? 0 : 1, 0.76f, 13);
        sd.acv_button(bx + bw - 150.0f, y0 + step_y * 3 + 22.0f, 136.0f, 42.0f, "BROWSE .PUP",
                      ACT_SETUP_BROWSE_FW, 1, 0, 0.78f, 13);

        const float act_y = y0 + step_y * 4 + 6.0f;
        if (!built_ready) {
            std::string reason;
            if (!sc.loaded) reason = "Scanning your system...";
            else if (!sc.disc_ok) reason = std::string("Missing Box 01: Select your ") + sdesc.display_name + " disc folder or decrypted ISO";
            else if (!sc.eboot_ok) reason = std::string("Missing Box 02: Select Update ") + sdesc.update_version + " PKG / EBOOT";
            else if (!sc.rpcs3_ok && sc.rpcs3_needed) reason = "Missing Box 03: Select RPCS3 to decrypt EBOOT/firmware";
            else if (!sc.fw_ok) reason = "Missing Box 04: Select RPCS3 dev_flash with PS3 firmware";
            else if (!sc.compiler_ok) reason = "Compiler: " + sc.compiler_msg;
            else reason = "All inputs ready (" + sc.compiler_msg + ") - click BUILD GAME to compile once locally.";

            sd.text(bx + 6.0f, act_y - 2.0f, 0.78f, sc.can_build ? kOlOk : kColTitleOrange, reason.c_str(), bw - 12.0f);
            sd.acv_button(bx, act_y + 20.0f, bw, 46.0f,
                          sc.can_build ? "BUILD GAME  (ONE-TIME LOCAL RECOMPILE)" : "BUILD GAME  (COMPLETE MISSING BOXES ABOVE)",
                          ACT_SETUP_START_BUILD, 0, sc.can_build ? 1 : 0, 0.98f, 14);
        } else {
            const float half_w = (bw - 14.0f) * 0.5f;
            sd.acv_button(bx, act_y, half_w, 46.0f,
                          is_acvd_setup ? "ENTER WORKSHOP  (VERDICT WAR)" : "ENTER WORKSHOP  (OVEREDV)",
                          ACT_SETUP_GOTO_OVERED, 0, 1, 0.92f, 14);
            sd.acv_button(bx + half_w + 14.0f, act_y, half_w, 46.0f,
                          "LAUNCH INDEPENDENT  (NO LOGIN)",
                          ACT_SETUP_GOTO_INDEP, 0, 0, 0.90f, 14);
            sd.acv_button(bx + bw - 224.0f, act_y + 50.0f, 224.0f, 24.0f,
                          is_acvd_setup ? "REBUILD ACVD FILES" : "REBUILD GAME FILES",
                          ACT_SETUP_START_BUILD, 0, 0, 0.74f, 15);
            sd.text(bx + 4.0f, act_y + 54.0f, 0.74f, kOlOk,
                    is_acvd_setup
                        ? "ACVD Alpha files verified (isolated under acvd/). Verdict War, Free Battle & Crossplay ready."
                        : "Game files verified and ready. Re-open Setup anytime from the Workshop top bar.",
                    bw - 240.0f);
        }
    }
}

/* Save-First ACVD Workshop PlaySelect:
 * - Zone 1 (Top Left):    1. ACCOUNT SAVE // SERVER-SYNCED (1 Overed World + Free Battle save)
 * - Zone 2 (Middle Left): 2. LOCAL SAVES  // SANDBOX & OFFLINE (click any save to equip it)
 * - Zone 3 (Lower Left):  3. LAUNCH       // SORTIE CONTROLS FOR EQUIPPED SAVE
 * - Zone 4 (Bottom Left): Utility strip (FRIENDS & MAP | SAVES & CODES | OPTIONS)
 * - Right Full-Stage 3D Hangar Bay: displays the equipped save's 3D AC (with live hover preview). */
void draw_preboot_play_select_locked(const DrawCtx& d, unsigned win_w, unsigned win_h, uint64_t now)
{
    const float e = 1.0f - std::pow(1.0f - std::clamp(g_menu.screen_anim_t, 0.0f, 1.0f), 3.0f);
    DrawCtx sd = d;
    sd.dx = (1.0f - e) * static_cast<float>(g_menu.screen_anim_dir) * 26.0f;
    sd.opacity = d.opacity * (0.20f + 0.80f * e);

    const bool is_vd = (g_menu.selected_title == overed::TitleId::Acvd);
    const auto& td = overed::title_descriptor(g_menu.selected_title);
    const char* hdr_title = is_vd
        ? "ARMORED CORE: VERDICT DAY  [ALPHA]  //  WORKSHOP"
        : "ARMORED CORE V  [BETA]  //  WORKSHOP";
    draw_v_vd_mfd_shell_locked(
        d, sd, win_w, win_h, now, hdr_title,
        "CLICK ANY SAVE SLOT ON THE LEFT TO EQUIP IT IN THE HANGAR, THEN CHOOSE HOW TO LAUNCH BELOW",
        /*show_watermark=*/false);

    /* Top Hardware Trench: < BACK | SETUP | Centered Workshop Title | Pilots Online/Offline + LANG */
    const auto msnap = acv::tactical_map_snapshot();
    {
        DrawCtx hd = sd;
        hd.dx = 0.0f;
        hd.focus_zone = acv::kNavZoneTopBar;
        hd.acv_button(46.0f, 18.0f, 146.0f, 28.0f, "< BACK TO GAMES", ACT_PREBOOT_SCREEN,
                      static_cast<int>(PrebootScreen::GameHub), 0, 0.76f, 1);
        hd.acv_button(198.0f, 18.0f, 152.0f, 28.0f, "SETUP / GAME FILES", ACT_PREBOOT_SCREEN,
                      static_cast<int>(PrebootScreen::InlineSetup), 0, 0.74f, 2);

        const char* lang_pill = (acv::i18n_locale() == acv::UiLocale::ZhCn) ? "LANG: 中文" : "LANG: EN";
        hd.acv_button(1234.0f - 110.0f, 18.0f, 110.0f, 28.0f, lang_pill, ACT_CYCLE_UI_LANGUAGE, +1, 0, 0.74f, 3);

        const bool is_offline = (g_menu.cfg.active_server_idx == 0) || !msnap.valid;
        const std::string pstr = is_offline
            ? std::string(acv::i18n_ui("OFFLINE"))
            : format_pilots_online_count(msnap.total_pilots);
        const uint32_t led = is_offline
            ? 0x7A8C9CFFu
            : (msnap.total_pilots > 0 ? kColAmberTicker : kColSeafoam);
        const float p_sc = 0.74f;
        const float pw = hd.measure(pstr.c_str(), p_sc, false);
        const float pth = static_cast<float>(ACV_UI_FONT_H) * p_sc * hd.text_scale;
        const float right_x = 1234.0f - 110.0f - 12.0f;
        hd.rect(right_x - pw - 13.0f, 32.0f - 3.0f, 6.0f, 6.0f, led);
        hd.text(right_x - pw, 32.0f - pth * 0.5f, p_sc, led, pstr.c_str());
    }

    sd.focus_zone = acv::kNavZoneContent;
    const auto& profs = g_menu.cfg.profiles;
    const auto wprobe = acv::world_pilot_probe_snapshot();
    const std::string ov_host = world_target_host_for_cfg(g_menu.cfg);
    const std::string ov_acct = !acv::active_world_account(g_menu.cfg).empty()
        ? acv::active_world_account(g_menu.cfg) : g_menu.cfg.rpcn_username;
    const int world_pidx = g_menu.cfg.rpcn_verified
        ? acv::find_world_profile_for_account(g_menu.cfg, ov_acct, ov_host) : -1;
    const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);

    /* Resolve currently selected Local Save index */
    int sel_local_pidx = indep_idxs.empty() ? -1 : indep_idxs.front();
    for (int idx : indep_idxs) {
        if (profs[static_cast<size_t>(idx)].id == g_menu.cfg.active_profile) {
            sel_local_pidx = idx;
            break;
        }
    }

    /* Initialize Save-First equipped selection cleanly on first entry */
    if (!g_menu.workshop_selection_init) {
        g_menu.workshop_world_selected = g_menu.cfg.rpcn_verified && td.world_enabled &&
            (indep_idxs.empty() || (world_pidx >= 0 && profs[static_cast<size_t>(world_pidx)].has_save));
        g_menu.workshop_selection_init = true;
    }
    if (!g_menu.cfg.rpcn_verified || g_menu.rpcn_switch_account || !td.world_enabled) {
        g_menu.workshop_world_selected = false;
    }
    const bool equip_is_world = g_menu.workshop_world_selected && g_menu.cfg.rpcn_verified;
    if (equip_is_world) {
        g_menu.selected_profile_row = world_pidx;
    } else {
        g_menu.selected_profile_row = sel_local_pidx;
    }

    /* Track transient hover/focus preview over save cards (falls back to equipped save!) */
    bool hover_override = false;
    bool hover_is_world = false;
    int  hover_pidx     = -1;

    /* =========================================================================
     * LEFT WORKSHOP COMMAND RAIL (x=50, y=68, w=388, h=572)
     * ========================================================================= */
    const float rx0 = 50.0f, rw0 = 388.0f;

    /* ---- Zone 1: 1. ACCOUNT SAVE // SERVER-SYNCED (y=68, h=136) ---- */
    const float s1_y = 68.0f, s1_h = 136.0f;
    sd.grad(rx0, s1_y, rw0, s1_h, equip_is_world ? 0x131D28F6u : 0x0B131BF4u, 0x070C12F8u);
    sd.acv_bracket_group(rx0, s1_y, rw0, s1_h, equip_is_world ? kColTitleOrange : 0x3A5062FFu);
    sd.acv_section_header(rx0 + 8.0f, s1_y + 5.0f, rw0 - 16.0f, 21.0f,
                          "1. ACCOUNT SAVE  //  SERVER-SYNCED",
                          equip_is_world ? kColTitleOrange : kOlMuted, 0.76f);

    if (g_menu.cfg.rpcn_verified && !g_menu.rpcn_switch_account) {
        /* Compact Pilot Account Strip (y=98, h=25) */
        const float ay = s1_y + 30.0f, ah = 25.0f;
        sd.rect(rx0 + 10.0f, ay, rw0 - 20.0f, ah, kColInsetBg);
        sd.border(rx0 + 10.0f, ay, rw0 - 20.0f, ah, 1.0f, 0x2B4254FFu);
        const bool net_off = (g_menu.cfg.active_server_idx == 0);
        sd.rect(rx0 + 18.0f, ay + 10.0f, 5.0f, 5.0f, net_off ? 0x7A8C9CFFu : kOlOk);
        sd.raw_text(rx0 + 28.0f, ay + 4.5f, 0.80f, 0xFFFFFFFFu, g_menu.cfg.rpcn_username.c_str(), 158.0f);
        const bool pm = wprobe_matches_account(wprobe, ov_acct, ov_host);
        const char* acct_st = net_off
            ? "OFFLINE"
            : ((pm && wprobe.checked && wprobe.ok && wprobe.found) ? "SYNCED" : "VERIFIED");
        sd.text(rx0 + 190.0f, ay + 5.5f, 0.66f, net_off ? kOlMuted : kOlOk, acct_st, 92.0f);
        sd.acv_button(rx0 + rw0 - 92.0f, ay + 2.0f, 78.0f, 21.0f, "LOG OUT",
                      ACT_RPCN_LOGOUT, 0, 0, 0.66f, 10);

        /* Clickable Account Server-Synced Save Card (y=129, h=67) */
        const float wy = s1_y + 61.0f, wh = 67.0f;
        bool pad_f = false;
        const bool hov = sd.add_focus_hit(rx0 + 10.0f, wy, rw0 - 20.0f, wh,
                                          ACT_SELECT_PROFILE, -1, 11, false, &pad_f, equip_is_world);
        sd.acv_gloss_bar(rx0 + 10.0f, wy, rw0 - 20.0f, wh, equip_is_world, hov, true);
        if (equip_is_world) {
            sd.border(rx0 + 10.0f, wy, rw0 - 20.0f, wh, 1.3f, hov ? kColSeafoam : kColTitleOrange);
            sd.rect(rx0 + 11.0f, wy + 1.0f, 3.5f, wh - 2.0f, kColTitleOrange);
        }
        if (pad_f) sd.draw_focus_frame(rx0 + 10.0f, wy, rw0 - 20.0f, wh);
        if (hov) {
            hover_override = true;
            hover_is_world = true;
            hover_pidx = world_pidx;
        }

        const acv::SaveProfileInfo* wprof =
            (world_pidx >= 0 && world_pidx < static_cast<int>(profs.size()))
                ? &profs[static_cast<size_t>(world_pidx)] : nullptr;
        const float ex = rx0 + 20.0f, ey = wy + 9.0f, es = 48.0f;
        sd.rect(ex, ey, es, es, 0x04070BFFu);
        int etex = 0;
        if (wprof) {
            etex = get_profile_emblem_tex_locked(sd.ui, *wprof);
        } else {
            acv::SaveProfileInfo stub;
            stub.id = "world_uninitialized";
            stub.display_name = g_menu.cfg.rpcn_username;
            stub.pilot_name = g_menu.cfg.rpcn_username;
            etex = get_profile_emblem_tex_locked(sd.ui, stub);
        }
        if (etex > 0) sd.image(etex, ex + 1.0f, ey + 1.0f, es - 2.0f, es - 2.0f);
        sd.border(ex, ey, es, es, 1.0f, equip_is_world ? kColTitleOrange : (hov ? kColSeafoam : 0x4A667CFFu));

        const float tx = ex + es + 10.0f;
        const std::string w_name = (wprof && !wprof->online_pilot_name.empty())
            ? wprof->online_pilot_name
            : (wprof && !wprof->pilot_name.empty() ? wprof->pilot_name : g_menu.cfg.rpcn_username);
        sd.raw_text(tx, wy + 10.0f, 0.90f, (equip_is_world || hov) ? 0xFFFFFFFFu : 0xE6F0F6FFu,
                    w_name.c_str(), rw0 - 188.0f);

        const char* eq_lbl = equip_is_world ? "[EQUIPPED]" : (hov ? "EQUIP >" : "EQUIP");
        const uint32_t eq_col = equip_is_world ? kColTitleOrange : (hov ? kColSeafoam : kOlMuted);
        const float eq_w = sd.measure(eq_lbl, 0.72f);
        sd.text(rx0 + rw0 - 20.0f - eq_w, wy + 12.0f, 0.72f, eq_col, eq_lbl);

        std::string wl2;
        if (wprof && wprof->has_save) {
            const uint32_t au = (wprof->online_money_au > 0) ? wprof->online_money_au : wprof->money_au;
            wl2 = std::string(is_vd ? "[VERDICT WAR + FREE BATTLE]  " : "[WORLD + FREE BATTLE]  ") +
                  format_au_short(au);
        } else if (pm && wprobe.checked && wprobe.ok && wprobe.found) {
            wl2 = "[SERVER SAVE READY]  Syncs on launch";
        } else {
            wl2 = "[NEW SERVER SLOT]  1 per account";
        }
        sd.text(tx, wy + 37.0f, 0.70f, equip_is_world ? 0xFFD2B2FFu : kColCyanSoft, wl2.c_str(), rw0 - 94.0f);
    } else {
        const bool has_saved_user = !g_menu.cfg.rpcn_username.empty();
        const bool has_saved_pass = !g_menu.cfg.rpcn_password.empty();
        sd.rect(rx0 + 10.0f, s1_y + 30.0f, rw0 - 20.0f, 56.0f, kColInsetBg);
        sd.border(rx0 + 10.0f, s1_y + 30.0f, rw0 - 20.0f, 56.0f, 1.0f, 0x2B4254FFu);
        sd.text(rx0 + 18.0f, s1_y + 38.0f, 0.78f, 0xF4FAFFFFu,
                has_saved_user ? ("SAVED PILOT: " + g_menu.cfg.rpcn_username).c_str()
                               : "SIGN IN FOR SERVER-SYNCED SAVE",
                rw0 - 36.0f);
        sd.text(rx0 + 18.0f, s1_y + 61.0f, 0.69f, kOlMuted,
                is_vd ? "1 synced save for Verdict War, Free Battle & Crossplay."
                      : "1 synced save for World Mode, Free Battle & Crossplay.",
                rw0 - 36.0f);
        const float bw_half = (rw0 - 28.0f) * 0.5f;
        if (has_saved_user && has_saved_pass) {
            sd.acv_button(rx0 + 10.0f, s1_y + 92.0f, bw_half, 36.0f,
                          g_menu.rpcn_auth_busy ? "SIGNING IN..." : "SIGN IN",
                          ACT_RPCN_TEST_LOGIN, 0, 1, 0.84f, 12);
            sd.acv_button(rx0 + 18.0f + bw_half, s1_y + 92.0f, bw_half, 36.0f,
                          "ACCOUNT...", ACT_OPEN_RPCN_AUTH, 0, 0, 0.80f, 12);
        } else {
            sd.acv_button(rx0 + 10.0f, s1_y + 92.0f, bw_half - 14.0f, 36.0f,
                          "SIGN IN", ACT_OPEN_RPCN_AUTH, 0, 1, 0.84f, 12);
            sd.acv_button(rx0 + 4.0f + bw_half, s1_y + 92.0f, bw_half + 14.0f, 36.0f,
                          "CREATE ACCOUNT", ACT_OPEN_RPCN_AUTH, 1, 0, 0.78f, 12);
        }
    }

    /* ---- Zone 2: 2. LOCAL SAVES // SANDBOX & OFFLINE (y=212, h=210) ---- */
    const float s2_y = 212.0f, s2_h = 210.0f;
    sd.grad(rx0, s2_y, rw0, s2_h, !equip_is_world ? 0x101E2AF6u : 0x0B131BF4u, 0x070C12F8u);
    sd.acv_bracket_group(rx0, s2_y, rw0, s2_h, !equip_is_world ? kColSeafoam : 0x3A5062FFu);
    sd.acv_section_header(rx0 + 8.0f, s2_y + 5.0f, rw0 - 16.0f, 21.0f,
                          "2. LOCAL SAVES  //  SANDBOX & OFFLINE",
                          !equip_is_world ? kColSeafoam : kOlMuted, 0.76f);

    /* Quick Save Creation / Clone Bar (y=242, h=24) */
    {
        const float qy = s2_y + 30.0f, qh = 24.0f;
        const float qw = (rw0 - 20.0f - 12.0f) / 3.0f;
        sd.acv_button(rx0 + 10.0f,                   qy, qw, qh, "+ NEW SAVE", ACT_NEW_PROFILE,     0, 0, 0.69f, 13);
        sd.acv_button(rx0 + 10.0f + qw + 6.0f,       qy, qw, qh, "+ PVP 100%", ACT_NEW_PVP_PROFILE, 0, 0, 0.69f, 13);
        sd.acv_button(rx0 + 10.0f + (qw + 6.0f) * 2, qy, qw, qh, "CLONE SAVE", ACT_CLONE_PROFILE,   0, 0, 0.69f, 13);
    }

    const float vx = rx0 + 10.0f, vy = s2_y + 60.0f, vw = rw0 - 20.0f, vh = s2_h - 68.0f;
    sd.rect(vx, vy, vw, vh, 0x05090DD8u);
    sd.border(vx, vy, vw, vh, 1.0f, 0x223646CCu);

    const float card_h = 56.0f, card_gap = 6.0f, stride = card_h + card_gap;
    const float content_h = static_cast<float>(std::max<size_t>(1, indep_idxs.size())) * stride + 6.0f;
    const float max_scroll = std::max(0.0f, content_h - vh);

    if (g_menu.nav.pad_focus_active()) {
        for (size_t row = 0; row < indep_idxs.size(); ++row) {
            const int idx = indep_idxs[row];
            if (g_menu.nav.is_focused(ACT_SELECT_PROFILE, idx, acv::kNavZoneContent)) {
                const float item_top = 5.0f + static_cast<float>(row) * stride;
                const float item_bot = item_top + card_h;
                if (item_top < g_menu.indep_save_scroll_target) g_menu.indep_save_scroll_target = item_top - 4.0f;
                else if (item_bot > g_menu.indep_save_scroll_target + vh) g_menu.indep_save_scroll_target = item_bot - vh + 4.0f;
                break;
            }
        }
    }
    g_menu.indep_save_scroll_target = std::clamp(g_menu.indep_save_scroll_target, 0.0f, max_scroll);
    g_menu.indep_save_scroll = std::clamp(g_menu.indep_save_scroll, 0.0f, max_scroll);

    const float inner_w = (max_scroll > 0.5f) ? (vw - 16.0f) : (vw - 10.0f);
    sd.scissor_push(vx + 1.0f, vy + 1.0f, vw - 2.0f, vh - 2.0f);
    if (indep_idxs.empty()) {
        sd.text(vx + 14.0f, vy + 18.0f, 0.78f, kOlMuted, "No Local Saves yet.", inner_w - 20.0f);
        sd.acv_button(vx + 14.0f, vy + 48.0f, inner_w - 20.0f, 38.0f, "+ CREATE NEW LOCAL SAVE",
                      ACT_NEW_PROFILE, 1, 1, 0.80f, 15);
    } else {
        for (size_t row = 0; row < indep_idxs.size(); ++row) {
            const int idx = indep_idxs[row];
            const auto& p = profs[static_cast<size_t>(idx)];
            const float sy = vy + 5.0f + static_cast<float>(row) * stride - g_menu.indep_save_scroll;
            const bool vis = (sy + card_h > vy) && (sy < vy + vh);
            if (!vis) {
                if (!sd.suppress_focus && sd.focus_items) {
                    const float proxy_y = (sy < vy) ? (vy + 1.0f) : (vy + vh - 2.0f);
                    sd.focus_items->push_back(acv::MenuFocusItem{
                        vx + 5.0f, proxy_y, inner_w, 0.25f, ACT_SELECT_PROFILE, idx, 15, false, sd.focus_zone, false });
                }
                continue;
            }
            const bool is_eq = (!equip_is_world && idx == sel_local_pidx);
            bool pad_f = false;
            const bool hov = sd.add_focus_hit(vx + 5.0f, sy, inner_w, card_h,
                                              ACT_SELECT_PROFILE, idx, 15, false, &pad_f, is_eq);
            sd.acv_gloss_bar(vx + 5.0f, sy, inner_w, card_h, is_eq, hov, true);
            if (is_eq) {
                sd.border(vx + 5.0f, sy, inner_w, card_h, 1.3f, kColSeafoam);
                sd.rect(vx + 6.0f, sy + 1.0f, 3.5f, card_h - 2.0f, kColSeafoam);
            }
            if (pad_f) sd.draw_focus_frame(vx + 5.0f, sy, inner_w, card_h);
            if (hov) {
                hover_override = true;
                hover_is_world = false;
                hover_pidx = idx;
            }

            const float ex = vx + 14.0f, ey = sy + 7.0f, es = 42.0f;
            sd.rect(ex, ey, es, es, 0x05080CFFu);
            const int etex = get_profile_emblem_tex_locked(sd.ui, p);
            if (etex > 0) sd.image(etex, ex + 1.0f, ey + 1.0f, es - 2.0f, es - 2.0f);
            sd.border(ex, ey, es, es, 1.0f, (is_eq || hov) ? kColSeafoam : 0x3E6078FFu);

            const float tx = ex + es + 10.0f;
            const float tw = inner_w - (es + 98.0f);
            sd.raw_text(tx, sy + 8.0f, 0.88f, (is_eq || hov) ? 0xFFFFFFFFu : 0xE6F0F6FFu, p.display_name.c_str(), tw);

            const char* eq_lbl = is_eq ? "[EQUIPPED]" : (hov ? "EQUIP >" : "EQUIP");
            const uint32_t eq_col = is_eq ? kColSeafoam : (hov ? kColSeafoam : 0x6C889BCCu);
            const float eq_w = sd.measure(eq_lbl, 0.70f);
            sd.text(vx + 5.0f + inner_w - 10.0f - eq_w, sy + 10.0f, 0.70f, eq_col, eq_lbl);

            const std::string l2 = std::string(p.has_save ? "[LOCAL]  " : "[FRESH]  ") +
                                   (p.has_save ? (format_au_short(p.money_au) + " | " + format_playtime_short(p.playtime_sec))
                                               : "Fresh pilot slot");
            sd.text(tx, sy + 31.0f, 0.70f, is_eq ? kColSeafoam : kColCyanSoft, l2.c_str(), inner_w - (es + 26.0f));
        }
    }
    sd.scissor_pop();

    if (max_scroll > 0.5f) {
        const float track_x = vx + vw - 7.0f, track_y = vy + 5.0f, track_h = vh - 10.0f;
        sd.rect(track_x, track_y, 3.5f, track_h, 0x15222EFFu);
        const float thumb_h = std::max(24.0f, track_h * (vh / content_h));
        const float thumb_y = track_y + (track_h - thumb_h) * (g_menu.indep_save_scroll / max_scroll);
        sd.rect(track_x, thumb_y, 3.5f, thumb_h, kColSeafoam);
    }

    /* ---- Zone 3: 3. LAUNCH // SORTIE CONTROLS FOR EQUIPPED SAVE (y=430, h=160) ---- */
    bool hov_free_battle_cta = false;
    bool hov_indep_cta = false;
    {
        const float s3_y = 430.0f, s3_h = 160.0f;
        const uint32_t s3_acc = equip_is_world ? kColTitleOrange : kColSeafoam;
        sd.grad(rx0, s3_y, rw0, s3_h, equip_is_world ? 0x161B22F6u : 0x0E1B26F6u, 0x070C12FAu);
        sd.acv_bracket_group(rx0, s3_y, rw0, s3_h, s3_acc);

        if (equip_is_world) {
            sd.acv_section_header(rx0 + 8.0f, s3_y + 5.0f, rw0 - 16.0f, 21.0f,
                                  "3. LAUNCH  //  ACCOUNT SYNCED SAVE",
                                  kColTitleOrange, 0.76f);

            /* Clear 2-line disambiguation banner (125%-safe 38px height) */
            sd.rect(rx0 + 10.0f, s3_y + 30.0f, rw0 - 20.0f, 38.0f, kColInsetBg);
            sd.border(rx0 + 10.0f, s3_y + 30.0f, rw0 - 20.0f, 38.0f, 1.0f, 0x3D4E5EFFu);
            sd.text(rx0 + 18.0f, s3_y + 32.5f, 0.70f, 0xF0F6FAFFu,
                    is_vd ? "Plays Verdict War, Online Free Battle, UNACs & Story"
                          : "Plays World Mode, Online Free Battle & Story",
                    rw0 - 36.0f);
            sd.text(rx0 + 18.0f, s3_y + 50.0f, 0.66f, kOlMuted,
                    "All on this 1 synced save. Local Saves stay untouched.",
                    rw0 - 36.0f);

            /* Big Primary Sortie Button */
            const float by = s3_y + 73.0f, bh = 43.0f;
            const char* w_lbl = is_vd ? "LAUNCH ONLINE  (VERDICT WAR + FREE BATTLE)"
                                      : "LAUNCH ONLINE  (WORLD + FREE BATTLE)";
            bool pad_f = false;
            const bool hov = sd.add_focus_hit(rx0 + 10.0f, by, rw0 - 20.0f, bh,
                                              ACT_PLAY_OVERED, is_vd ? 1 : 0, 17, false, &pad_f);
            const float mid = std::floor(bh * 0.48f);
            sd.rect(rx0 + 9.0f, by - 1.0f, rw0 - 18.0f, bh + 2.0f, 0x030508D0u);
            sd.grad(rx0 + 10.0f, by, rw0 - 20.0f, mid, hov ? 0xA84222FFu : 0x762D16FFu, hov ? 0x662510FFu : 0x44190AFFu);
            sd.grad(rx0 + 10.0f, by + mid, rw0 - 20.0f, bh - mid, hov ? 0x3E1608FFu : 0x280D05FFu, hov ? 0x7E3117FFu : 0x55200EFFu);
            sd.border(rx0 + 10.0f, by, rw0 - 20.0f, bh, 1.2f, hov ? kColSeafoam : kColTitleOrange);
            sd.rect(rx0 + 11.0f, by + 1.0f, 3.5f, bh - 2.0f, hov ? kColSeafoam : 0xFFA470FFu);
            float w_sc = 0.78f;
            const float w_max_tw = rw0 - 66.0f;
            const float w_meas = sd.measure(w_lbl, w_sc);
            if (w_meas > w_max_tw && w_meas > 1.0f) {
                w_sc = std::max(0.62f, w_sc * (w_max_tw / w_meas));
            }
            const float th = static_cast<float>(ACV_UI_FONT_H) * w_sc * sd.text_scale;
            sd.text(rx0 + 22.0f, by + (bh - th) * 0.5f, w_sc, 0xFFF8F2FFu, w_lbl, w_max_tw);
            sd.raw_text(rx0 + rw0 - 38.0f, by + (bh - th) * 0.5f, 0.80f, hov ? kColSeafoam : 0xFFD0B0FFu, ">>");
            if (pad_f) sd.draw_focus_frame(rx0 + 10.0f, by, rw0 - 20.0f, bh);

            /* Two-way Save Copy Helper Row (World -> Local AND Local -> World) */
            const float ty = s3_y + 122.0f, th_btn = 30.0f;
            const float hw2 = (rw0 - 20.0f - 8.0f) * 0.5f;
            const bool has_wsave = (world_pidx >= 0 && world_pidx < static_cast<int>(profs.size()) &&
                                    profs[static_cast<size_t>(world_pidx)].has_save);
            if (has_wsave) {
                sd.acv_button(rx0 + 10.0f, ty, hw2, th_btn, "CLONE -> LOCAL",
                              ACT_CLONE_PROFILE, 1, 0, 0.70f, 18);
                sd.acv_button(rx0 + 10.0f + hw2 + 8.0f, ty, hw2, th_btn, "LOCAL -> WORLD",
                              ACT_SAVE_FORCE_UPLOAD_WORLD, 1, 0, 0.70f, 18);
            } else {
                sd.acv_button(rx0 + 10.0f, ty, hw2 + 16.0f, th_btn, "UPLOAD LOCAL -> WORLD",
                              ACT_SAVE_FORCE_UPLOAD_WORLD, 1, 0, 0.70f, 18);
                sd.acv_button(rx0 + 10.0f + hw2 + 24.0f, ty, hw2 - 16.0f, th_btn, "MANAGE SAVES",
                              ACT_PREBOOT_SCREEN, static_cast<int>(PrebootScreen::SaveManager), 0, 0.69f, 18);
            }
        } else {
            const acv::SaveProfileInfo* lprof =
                (sel_local_pidx >= 0 && sel_local_pidx < static_cast<int>(profs.size()))
                    ? &profs[static_cast<size_t>(sel_local_pidx)] : nullptr;
            const std::string lname = lprof ? lprof->display_name : std::string("New Save");
            const std::string s3_hdr = "3. LAUNCH  //  LOCAL: " + lname;
            sd.acv_section_header(rx0 + 8.0f, s3_y + 5.0f, rw0 - 16.0f, 21.0f,
                                  s3_hdr.c_str(), kColSeafoam, 0.75f);

            sd.rect(rx0 + 10.0f, s3_y + 30.0f, rw0 - 20.0f, 24.0f, kColInsetBg);
            sd.border(rx0 + 10.0f, s3_y + 30.0f, rw0 - 20.0f, 24.0f, 1.0f, 0x263E50FFu);
            sd.text(rx0 + 18.0f, s3_y + 35.0f, 0.68f, kColCyanSoft,
                    "World Server OFF - never overwrites your Account Save.",
                    rw0 - 36.0f);

            const bool fb_is_primary = g_menu.cfg.rpcn_verified && g_menu.indep_net_choice == 0 &&
                                       g_menu.cfg.active_server_idx != 0;

            /* Option A: Overed Free Battle Crossplay on THIS equipped Local Save */
            const float fby = s3_y + 60.0f, fbh = 42.0f;
            const char* fb_lbl = g_menu.cfg.rpcn_verified
                ? "OVERED FREE BATTLE  (ACCOUNT CROSSPLAY)"
                : "OVERED FREE BATTLE  (SIGN IN FOR CROSSPLAY)";
            sd.acv_button(rx0 + 10.0f, fby, rw0 - 20.0f, fbh, fb_lbl,
                          ACT_PLAY_FREE_BATTLE, 0, fb_is_primary ? 1 : 0, 0.74f, 17);

            /* Option B: Zero-Login Independent Relay / Offline Solo / Custom Server on THIS Local Save */
            const float iy = s3_y + 108.0f, ih = 42.0f;
            const char* net_lbl = (g_menu.indep_net_choice == 0) ? "NET: RELAY"
                                : (g_menu.indep_net_choice == 1) ? "NET: OFFLINE"
                                                                 : "NET: CUSTOM";
            const char* go_lbl  = (g_menu.indep_net_choice == 0) ? "LAUNCH INDEPENDENT >>"
                                : (g_menu.indep_net_choice == 1) ? "LAUNCH OFFLINE SOLO >>"
                                                                 : "LAUNCH CUSTOM >>";
            const int launch_idx = sel_local_pidx;
            const int ind_style = fb_is_primary ? 0 : 1;
            if (g_menu.indep_net_choice == 2) {
                sd.acv_button(rx0 + 10.0f,  iy, 102.0f, ih, net_lbl, ACT_CYCLE_INDEP_NET, +1, 0, 0.68f, 0);
                sd.acv_button(rx0 + 118.0f, iy, 58.0f,  ih, "LIST",  ACT_OPEN_SERVER_BOOKMARKS, 0, 0, 0.68f, 0);
                sd.acv_button(rx0 + 182.0f, iy, rw0 - 192.0f, ih, go_lbl, ACT_PLAY_INDEP_SAVE, launch_idx, ind_style, 0.73f, 0);
            } else {
                sd.acv_button(rx0 + 10.0f,  iy, 114.0f, ih, net_lbl, ACT_CYCLE_INDEP_NET, +1, 0, 0.70f, 0);
                sd.acv_button(rx0 + 130.0f, iy, rw0 - 140.0f, ih, go_lbl, ACT_PLAY_INDEP_SAVE, launch_idx, ind_style, 0.75f, 0);
            }
            const int cur_act = (g_menu.hover_tip_action != ACT_NONE) ? g_menu.hover_tip_action : g_menu.nav.focused_action();
            hov_free_battle_cta = (cur_act == ACT_PLAY_FREE_BATTLE);
            hov_indep_cta = (cur_act == ACT_PLAY_INDEP_SAVE || cur_act == ACT_CYCLE_INDEP_NET ||
                             cur_act == ACT_OPEN_SERVER_BOOKMARKS);
        }
    }

    /* ---- Zone 4: Workshop Utility Row (FRIENDS & MAP | SAVES & CODES | OPTIONS) ---- */
    {
        const float uy = 598.0f, uh = 42.0f;
        const float uw = (rw0 - 16.0f) / 3.0f;
        const auto ssnap = acv::social_get_snapshot();
        const size_t unread = ssnap.invites.size() + ssnap.friend_requests.size();
        const std::string fr_lbl = unread > 0 ? ("FRIENDS (" + std::to_string(unread) + ")") : "FRIENDS & MAP";
        sd.acv_button(rx0, uy, uw, uh, fr_lbl.c_str(), ACT_PREBOOT_SCREEN,
                      static_cast<int>(PrebootScreen::Friends), 0, 0.74f, 20);
        sd.acv_button(rx0 + uw + 8.0f, uy, uw, uh, "SAVES & CODES", ACT_PREBOOT_SCREEN,
                      static_cast<int>(PrebootScreen::SaveManager), 0, 0.74f, 20);
        sd.acv_button(rx0 + (uw + 8.0f) * 2.0f, uy, uw, uh, "OPTIONS", ACT_PREBOOT_SCREEN,
                      static_cast<int>(PrebootScreen::Options), 0, 0.76f, 20);
    }

    /* Resolve displayed 3D Hangar & Dossier target:
     * - Hovering/focusing a save card temporarily previews that card;
     * - Otherwise always displays the persistently [EQUIPPED] save! */
    const int equipped_pidx = equip_is_world ? world_pidx : sel_local_pidx;
    const bool disp_is_world = hover_override ? hover_is_world : equip_is_world;
    const int  disp_pidx     = hover_override ? hover_pidx     : equipped_pidx;
    const bool is_previewing_other =
        hover_override && (hover_is_world != equip_is_world || (!hover_is_world && hover_pidx != equipped_pidx));

    const acv::SaveProfileInfo* dossier_prof =
        (disp_pidx >= 0 && disp_pidx < static_cast<int>(profs.size()))
            ? &profs[static_cast<size_t>(disp_pidx)] : nullptr;
    if (dossier_prof && dossier_prof->has_save) {
        g_menu.preview_target_profile_id = dossier_prof->id;
        g_menu.preview_target_empty_slot = false;
    } else {
        g_menu.preview_target_profile_id.clear();
        g_menu.preview_target_empty_slot = true;
    }

    /* =========================================================================
     * RIGHT FULL-STAGE 3D HANGAR BAY (x=450, y=68, w=778, h=572)
     * ========================================================================= */
    const float hx = 450.0f, hy = 68.0f, hw = 778.0f, hh = 572.0f;
    sd.rect(hx - 1.0f, hy - 1.0f, hw + 2.0f, hh + 2.0f, 0x020408D8u);
    sd.grad(hx, hy, hw, hh, 0x07101AFCu, 0x03060BFCu);

    const bool has_3d = is_vd
        ? (g_menu.acvd_preview_3d_bound && g_menu.tex_acvd_full > 0)
        : (g_menu.ac_preview_3d_bound && g_menu.tex_acv_full > 0);
    const int tex_3d = is_vd ? g_menu.tex_acvd_full : g_menu.tex_acv_full;
    const bool loading_3d = is_vd
        ? (!g_menu.acvd_preview_inflight_key.empty())
        : (!g_menu.ac_preview_inflight_key.empty());
    const std::string& ac_3d_name = is_vd ? g_menu.acvd_preview_ac_name : g_menu.ac_preview_ac_name;

    const int tex_logo = is_vd ? g_menu.tex_acvd_logo : g_menu.tex_acv_logo;
    const int lw = is_vd ? g_menu.acvd_logo_w : g_menu.acv_logo_w;
    const int lh = is_vd ? g_menu.acvd_logo_h : g_menu.acv_logo_h;

    if (has_3d && !g_menu.preview_target_empty_slot) {
        /* 3D AC standing in front of the blue hangar back wall + centered V/VD logo */
        sd.image(tex_3d, hx + 2.0f, hy + 2.0f, hw - 4.0f, hh - 4.0f, 0xFFFFFFFFu);
        sd.grad(hx + 2.0f, hy + 2.0f, hw - 4.0f, 44.0f, 0x060C1488u, 0x060C1400u);
        sd.grad(hx + 2.0f, hy + hh - 64.0f, hw - 4.0f, 62.0f, 0x050A1000u, 0x050A10E0u);
    } else {
        sd.acv_blueprint_grid(hx + 8.0f, hy + 8.0f, hw - 16.0f, hh - 16.0f, 32.0f);
        /* Centered V/VD logo on the blue hangar back wall (dimmed behind empty-slot schematic) */
        if (tex_logo > 0 && lw > 0 && lh > 0) {
            const float aspect = static_cast<float>(lw) / static_cast<float>(lh);
            float dh = (hh - 4.0f) * 0.52f, dw = dh * aspect;
            const float max_dw = (hw - 4.0f) * 0.66f;
            if (dw > max_dw) { dw = max_dw; dh = dw / aspect; }
            const float lx = hx + (hw - dw) * 0.5f;
            const float ly = hy + 2.0f + (hh - 4.0f) * 0.30f - dh * 0.5f;
            sd.image(tex_logo, lx + 2.0f, ly + 2.0f, dw, dh, 0x03060AA0u);
            sd.image(tex_logo, lx, ly, dw, dh, g_menu.preview_target_empty_slot ? 0xC8DCE82Au : 0xDCEAF4C0u);
        }
        /* Empty / Fresh Save Slot Schematic Reticle (positioned cleanly below back-wall V/VD logo) */
        const float cx = hx + hw * 0.50f, cy = hy + hh * 0.64f;
        sd.rect(cx - 190.0f, cy - 26.0f, 380.0f, 52.0f, 0x050A10E4u);
        sd.border(cx - 190.0f, cy - 26.0f, 380.0f, 52.0f, 1.0f, 0x264254CCu);
        sd.acvd_micro_reticle(cx - 190.0f, cy - 26.0f, 380.0f, 52.0f, 0x32DEC888u);
        const char* emp_t = loading_3d
            ? "ASSEMBLING 3D AC SCHEMATIC..."
            : (disp_is_world
                   ? "NEW SERVER-SYNCED SLOT  //  LAUNCH OR UPLOAD LOCAL SAVE"
                   : (g_menu.preview_target_empty_slot
                          ? "FRESH LOCAL SLOT  //  NO AC ASSEMBLED YET"
                          : "HANGAR BAY STANDBY"));
        const float etw = sd.measure(emp_t, 0.78f);
        const float eth = static_cast<float>(ACV_UI_FONT_H) * 0.78f * sd.text_scale;
        sd.text(cx - std::min(etw, 356.0f) * 0.5f, cy - eth * 0.5f, 0.78f,
                loading_3d ? kColSeafoam : 0xC8DCEAFFu, emp_t, 356.0f);
    }

    {
        std::string bay_tag;
        if (loading_3d) {
            bay_tag = "LOADING UNIT GEOMETRY...";
        } else if (is_previewing_other) {
            const std::string pname = disp_is_world
                ? std::string("ACCOUNT SYNCED SAVE")
                : (dossier_prof ? dossier_prof->display_name : std::string("LOCAL SAVE"));
            const bool pad_mode = g_menu.nav.pad_focus_active() &&
                                  g_menu.cfg.button_glyphs != acv::ButtonGlyphMode::Kbm;
            const char* eq_act = pad_mode
                ? (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation
                       ? "[PRESS X TO EQUIP]" : "[PRESS A TO EQUIP]")
                : "[CLICK TO EQUIP]";
            bay_tag = "PREVIEWING  //  " + pname + "  " + eq_act;
        } else if (disp_is_world) {
            bay_tag = is_vd
                ? "EQUIPPED  //  ACCOUNT SAVE [VERDICT WAR + FREE BATTLE]"
                : "EQUIPPED  //  ACCOUNT SAVE [WORLD + FREE BATTLE]";
        } else {
            bay_tag = "EQUIPPED  //  LOCAL SAVE [" +
                      (dossier_prof ? dossier_prof->display_name : std::string("LOCAL")) + "]";
        }
        const float max_bpw = hw - 28.0f;
        const float btw = std::min(max_bpw - 24.0f, sd.measure(bay_tag.c_str(), 0.72f));
        const float bpw = btw + 24.0f, bph = std::max(24.0f, 18.0f * sd.text_scale + 6.0f);
        const float bpx = hx + hw - bpw - 14.0f, bpy = hy + 14.0f;
        const uint32_t bcol = loading_3d ? kColSeafoam
            : (is_previewing_other ? kColAmberTicker : (disp_is_world ? kColTitleOrange : kColSeafoam));
        const float bth = static_cast<float>(ACV_UI_FONT_H) * 0.72f * sd.text_scale;
        sd.rect(bpx, bpy, bpw, bph, 0x05090EE8u);
        sd.border(bpx, bpy, bpw, bph, 1.0f, bcol);
        sd.rect(bpx + 8.0f, bpy + (bph - 5.0f) * 0.5f, 5.0f, 5.0f, bcol);
        sd.text(bpx + 17.0f, bpy + (bph - bth) * 0.5f, 0.72f, bcol, bay_tag.c_str(), max_bpw - 22.0f);
    }

    /* Lower-Left Active Launch Plan Telemetry Strip inside Hangar Stage (driven by EQUIPPED save!) */
    {
        const acv::SaveProfileInfo* eq_prof =
            (equipped_pidx >= 0 && equipped_pidx < static_cast<int>(profs.size()))
                ? &profs[static_cast<size_t>(equipped_pidx)] : nullptr;
        acv::LaunchIntent pill_intent = acv::LaunchIntent::Independent;
        if (equip_is_world) {
            pill_intent = acv::LaunchIntent::WorldMode;
        } else if (hov_indep_cta) {
            pill_intent = acv::LaunchIntent::Independent;
        } else if (hov_free_battle_cta) {
            pill_intent = acv::LaunchIntent::FreeBattleOvered;
        } else if (g_menu.cfg.rpcn_verified && g_menu.indep_net_choice == 0 &&
                   g_menu.cfg.active_server_idx != 0) {
            pill_intent = acv::LaunchIntent::FreeBattleOvered;
        }
        const std::string pill_indep_id = (eq_prof && !eq_prof->world_synced)
            ? eq_prof->id : g_menu.cfg.active_profile;
        const bool pm = wprobe_matches_account(wprobe, ov_acct, ov_host);
        const auto plan = acv::resolve_launch_plan(
            pill_intent, g_menu.cfg, g_menu.indep_net_choice, pill_indep_id,
            pm && wprobe.checked, pm && wprobe.ok, pm && wprobe.found);
        std::string pill_txt;
        if (plan.world_mode) {
            const char* w_tag = (pm && wprobe.checked && wprobe.ok)
                ? (wprobe.found ? "Server synced" : "New server slot")
                : "OveredLink synced";
            pill_txt = std::string(is_vd ? "VERDICT WAR + FREE BATTLE  //  "
                                         : "WORLD MODE + FREE BATTLE  //  ") + w_tag;
        } else if (pill_intent == acv::LaunchIntent::FreeBattleOvered) {
            pill_txt = "OVERED FREE BATTLE  //  " + plan.profile_label + " (World OFF)";
        } else {
            const char* n_pfx = (g_menu.indep_net_choice == 1) ? "OFFLINE SOLO  //  "
                              : (g_menu.indep_net_choice == 2) ? "CUSTOM / LAN  //  "
                                                               : "INDEPENDENT RELAY  //  ";
            pill_txt = std::string(n_pfx) + plan.profile_label;
        }
        const float px = hx + 14.0f, py = hy + hh - 42.0f, pw = 308.0f, ph = 28.0f;
        const uint32_t pcol = equip_is_world ? kColTitleOrange : kColSeafoam;
        const float pth = static_cast<float>(ACV_UI_FONT_H) * 0.68f * sd.text_scale;
        sd.rect(px, py, pw, ph, 0x060B10EAu);
        sd.border(px, py, pw, ph, 1.0f, 0x2F485AFFu);
        sd.rect(px + 1.0f, py + 1.0f, 3.0f, ph - 2.0f, pcol);
        sd.text(px + 10.0f, py + (ph - pth) * 0.5f, 0.68f, 0xDCEAF4FFu, pill_txt.c_str(), pw - 16.0f);
    }

    /* Lower-Right ACVD ┌ ┐ └ ┘ Micro-Reticle Pilot & Unit Dossier (x=786, y=506, w=428, h=120) */
    {
        const float dx = hx + hw - 442.0f, dy = hy + hh - 134.0f, dw = 428.0f, dh = 120.0f;
        sd.rect(dx, dy, dw, dh, 0x060C12F2u);
        sd.border(dx, dy, dw, dh, 1.0f, 0x2E4758EEu);
        sd.acvd_micro_reticle(dx, dy, dw, dh, kColSeafoam);

        /* Left 96x96 Emblem Frame */
        const float ex = dx + 12.0f, ey = dy + 12.0f, es = 96.0f;
        sd.rect(ex, ey, es, es, 0x04070BFFu);
        int etex = 0;
        if (dossier_prof) {
            etex = get_profile_emblem_tex_locked(sd.ui, *dossier_prof);
        } else if (g_menu.cfg.rpcn_verified && !g_menu.cfg.rpcn_username.empty()) {
            acv::SaveProfileInfo stub;
            stub.id = "world_uninitialized";
            stub.display_name = g_menu.cfg.rpcn_username;
            stub.pilot_name = g_menu.cfg.rpcn_username;
            etex = get_profile_emblem_tex_locked(sd.ui, stub);
        }
        if (etex > 0) sd.image(etex, ex + 1.0f, ey + 1.0f, es - 2.0f, es - 2.0f);
        sd.border(ex, ey, es, es, 1.0f,
                  (dossier_prof && dossier_prof->world_synced) ? kColTitleOrange : kColSeafoam);

        /* Right 3 Alternating Petrol-Slate / Charcoal Telemetry Bands */
        const float bx = ex + es + 12.0f, bw = dw - es - 36.0f;
        sd.rect(bx, dy + 12.0f, bw, 30.0f, 0x0F1C26F0u);
        sd.rect(bx, dy + 45.0f, bw, 30.0f, 0x0A131BF0u);
        sd.rect(bx, dy + 78.0f, bw, 30.0f, 0x0F1C26F0u);

        const std::string u_str = (!g_menu.preview_target_empty_slot && has_3d && !ac_3d_name.empty())
            ? ("UNIT // " + ac_3d_name)
            : (g_menu.preview_target_empty_slot ? "UNIT // UNINITIALIZED FRAME" : "UNIT // STANDARD AC");
        const std::string p_str = dossier_prof
            ? ("PILOT // " + (!dossier_prof->online_pilot_name.empty() ? dossier_prof->online_pilot_name
                              : (!dossier_prof->pilot_name.empty() ? dossier_prof->pilot_name : dossier_prof->display_name)))
            : ("PILOT // " + (g_menu.cfg.rpcn_username.empty() ? std::string("NEW RAVEN") : g_menu.cfg.rpcn_username));
        std::string f_str;
        if (dossier_prof && dossier_prof->has_save) {
            const uint32_t au = (dossier_prof->world_synced && dossier_prof->online_money_au > 0)
                ? dossier_prof->online_money_au
                : dossier_prof->money_au;
            f_str = format_au_short(au) + "   |   " + format_playtime_short(dossier_prof->playtime_sec);
        } else {
            f_str = "0 Au   |   NEW PILOT SLOT";
        }

        sd.rect(bx + 8.0f, dy + 24.5f, 4.5f, 4.5f, kColSeafoam);
        sd.text(bx + 18.0f, dy + 19.0f, 0.80f, 0xFFFFFFFFu, u_str.c_str(), bw - 24.0f);

        sd.rect(bx + 8.0f, dy + 57.5f, 4.5f, 4.5f, kColTitleOrange);
        sd.text(bx + 18.0f, dy + 52.0f, 0.78f, kColText, p_str.c_str(), bw - 24.0f);

        sd.rect(bx + 8.0f, dy + 90.5f, 4.5f, 4.5f, kColAmberTicker);
        sd.text(bx + 18.0f, dy + 85.0f, 0.76f, kColAmberTicker, f_str.c_str(), bw - 24.0f);
    }

    sd.border(hx, hy, hw, hh, 1.2f, 0x364F62FFu);
    sd.rect(hx + 1.0f, hy + 1.0f, hw - 2.0f, 2.5f, is_vd ? kColAmberTicker : kColTitleOrange);
    sd.acv_corner_ticks(hx, hy, hw, hh, 10.0f, kColSeafoam);
}

void draw_preboot_menu_locked(const DrawCtx &d, unsigned win_w, unsigned win_h)
{
    const uint64_t now = now_steady_ms();
    ensure_launcher_art_locked(d.ui);

    /* Non-blocking background refresh of map, announcements, and updater when online */
    if (g_menu.launch_blade != 2 && now - g_menu.play_blade_since_ms >= 300) {
        const std::string host = map_host_for_cfg(g_menu.cfg);
        if (!host.empty()) {
            start_tactical_map_fetch_for_host(host);
            start_announcement_fetch_for_host(host);
        }
        acv::updater_start_check(OVEREDV_VERSION_STR, g_menu.cfg.check_updates && !ps3_no_user_input());
    }

    d.suppress_focus = (g_menu.modal != ModalKind::None);

    if (g_menu.preboot_screen == PrebootScreen::GameHub) {
        draw_preboot_game_hub_locked(d, win_w, win_h, now);
        draw_modal_dialog_locked(d, win_w, win_h);
        return;
    }
    if (g_menu.preboot_screen == PrebootScreen::PlaySelect) {
        draw_preboot_play_select_locked(d, win_w, win_h, now);
        draw_modal_dialog_locked(d, win_w, win_h);
        return;
    }
    if (g_menu.preboot_screen == PrebootScreen::InlineSetup) {
        draw_preboot_inline_setup_locked(d, win_w, win_h, now);
        draw_modal_dialog_locked(d, win_w, win_h);
        return;
    }

    /* Universal V+VD MFD Sub-View Shell (Options / News / Friends / SaveManager) */
    const float se = 1.0f - std::pow(1.0f - std::clamp(g_menu.screen_anim_t, 0.0f, 1.0f), 3.0f);
    DrawCtx sd = d;
    sd.dx = (1.0f - se) * static_cast<float>(g_menu.screen_anim_dir) * 24.0f;
    sd.opacity = d.opacity * (0.20f + 0.80f * se);

    const char* sub_title = (g_menu.preboot_screen == PrebootScreen::Options)     ? "OVEREDV  //  SYSTEM & GAME OPTIONS"
                          : (g_menu.preboot_screen == PrebootScreen::News)        ? "OVEREDV  //  NEWS & PATCH NOTES"
                          : (g_menu.preboot_screen == PrebootScreen::Friends)     ? "OVEREDV  //  FRIENDS & GLOBAL RADAR"
                          : g_menu.cfg.save_title_is_acvd                         ? "VERDICT DAY  //  SAVE PROFILES & UNAC CODES"
                                                                                  : "ARMORED CORE V  //  SAVE PROFILES & CODES";
    const char* sub_hint = (g_menu.preboot_screen == PrebootScreen::Friends)
        ? "LIVE GLOBAL POPULATION RADAR  -  AMBER = OVERED PILOTS, SEAFOAM = INDEPENDENT PILOTS"
        : "HOVER OR FOCUS ANY SETTING OR ACTION FOR TACTICAL SPECIFICATIONS";

    draw_v_vd_mfd_shell_locked(d, sd, win_w, win_h, now, sub_title, sub_hint,
                               /*show_watermark=*/g_menu.preboot_screen != PrebootScreen::Friends);

    const float px = 72.0f, pw = 1136.0f;
    {
        DrawCtx hd = sd;
        hd.dx = 0.0f;
        hd.focus_zone = acv::kNavZoneTopBar;
        const char* back_lbl = (g_menu.preboot_prev_screen == PrebootScreen::PlaySelect)
            ? "< BACK TO WORKSHOP" : "< BACK TO GAMES";
        hd.acv_button(46.0f, 18.0f, 194.0f, 28.0f, back_lbl, ACT_PREBOOT_SCREEN,
                      static_cast<int>(g_menu.preboot_prev_screen), 0, 0.78f, 1);

        /* Active Title Context Switcher in Options (SAVES / SYSTEM) & SaveManager */
        const bool show_title_ctx =
            (g_menu.preboot_screen == PrebootScreen::SaveManager) ||
            (g_menu.preboot_screen == PrebootScreen::Options &&
             (g_menu.settings_tab == 3 || g_menu.settings_tab == 4));
        if (show_title_ctx) {
            const bool is_vd_ctx = g_menu.cfg.save_title_is_acvd;
            hd.acv_button(964.0f, 18.0f, 132.0f, 28.0f, "ACV (V)",
                          ACT_HUB_SELECT_GAME, 10, !is_vd_ctx ? 1 : 0, 0.76f, 2);
            hd.acv_button(1102.0f, 18.0f, 132.0f, 28.0f, "ACVD (VD)",
                          ACT_HUB_SELECT_GAME, 11, is_vd_ctx ? 1 : 0, 0.76f, 2);
        } else {
            const char* lang_pill = (acv::i18n_locale() == acv::UiLocale::ZhCn) ? "LANG: 中文" : "LANG: EN";
            hd.acv_button(1234.0f - 118.0f, 18.0f, 118.0f, 28.0f, lang_pill, ACT_CYCLE_UI_LANGUAGE, +1, 0, 0.76f, 3);
        }
    }

    if (g_menu.preboot_screen == PrebootScreen::Options) {
        sd.grad(px, 112.0f, pw, 524.0f, 0x0B121AF0u, 0x060A0FF5u);
        sd.border(px, 112.0f, pw, 524.0f, 1.0f, 0x355066EEu);
        sd.focus_zone = acv::kNavZoneTopTabs;
        const char* tab_names[5] = { "DISPLAY & AUDIO", "CONTROLS", "AIM & RETICLE", "SAVES", "SYSTEM & SETUP" };
        const float tab_w = 228.0f;
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < 5; ++i) {
                if ((i == g_menu.settings_tab) == (pass == 1)) {
                    draw_folder_tab(sd, px + static_cast<float>(i) * (tab_w - 1.0f), 112.0f, tab_w,
                                    tab_names[i], i == g_menu.settings_tab, ACT_SETTINGS_TAB, i,
                                    (i == 3) ? kColSeafoam : kColTitleOrange);
                }
            }
        }
        const float te = 1.0f - std::pow(1.0f - std::clamp(g_menu.tab_anim_t, 0.0f, 1.0f), 3.0f);
        DrawCtx td = sd;
        td.dx += (1.0f - te) * static_cast<float>(g_menu.tab_anim_dir) * 18.0f;
        td.opacity *= (0.30f + 0.70f * te);
        td.focus_zone = acv::kNavZoneContent;
        draw_preboot_options_locked(td, px, pw, 124.0f, 498.0f);
    } else if (g_menu.preboot_screen == PrebootScreen::News) {
        sd.focus_zone = acv::kNavZoneContent;
        draw_preboot_news_locked(sd, px, pw, 74.0f, 560.0f);
    } else if (g_menu.preboot_screen == PrebootScreen::Friends) {
        sd.focus_zone = acv::kNavZoneContent;
        draw_ingame_online_page_locked(sd, px, 74.0f, 560.0f);
    } else {
        sd.focus_zone = acv::kNavZoneContent;
        draw_preboot_save_manager_body_locked(sd, px, pw, 74.0f, 560.0f);
    }

    draw_modal_dialog_locked(d, win_w, win_h);
}

void draw_virtual_keyboard_grid(const DrawCtx& d, float gx, float gy, float gw,
                                int key_act, int bksp_act, int shift_act, bool digits_only)
{
    static const char* kRowsLower[4] = {
        "1234567890",
        "qwertyuiop",
        "asdfghjkl-",
        "zxcvbnm_.@",
    };
    static const char* kRowsUpper[4] = {
        "1234567890",
        "QWERTYUIOP",
        "ASDFGHJKL_",
        "ZXCVBNM.+-",
    };
    static const char* kRowsSym[4] = {
        "1234567890",
        "!@#$%^&*()",
        "-_=+[]{};:",
        ",.?/|~'\"\\`",
    };
    const char* const* rows = (g_menu.vkb_layer == 1) ? kRowsUpper
                            : (g_menu.vkb_layer == 2) ? kRowsSym : kRowsLower;
    const int n_rows = digits_only ? 1 : 4;
    const float gap = 5.0f;
    const float key_w = std::floor((gw - gap * 9.0f) / 10.0f);
    const float key_h = 34.0f;
    for (int r = 0; r < n_rows; ++r) {
        const float ry = gy + static_cast<float>(r) * (key_h + gap);
        for (int c = 0; c < 10 && rows[r][c] != '\0'; ++c) {
            const char ch = rows[r][c];
            char lbl[2] = { ch, '\0' };
            d.acv_button(gx + static_cast<float>(c) * (key_w + gap), ry, key_w, key_h,
                         lbl, key_act, static_cast<int>(static_cast<unsigned char>(ch)), 0, 0.96f, 25);
        }
    }
    const float util_y = gy + static_cast<float>(n_rows) * (key_h + gap) + 2.0f;
    if (digits_only) {
        d.acv_button(gx, util_y, gw, 32.0f, "BACKSPACE", bksp_act, 0, 0, 0.90f, 26);
    } else {
        const char* layer_lbl = (g_menu.vkb_layer == 0) ? "ABC (UPPER)"
                              : (g_menu.vkb_layer == 1) ? "!@# (SYM)" : "abc (lower)";
        d.acv_button(gx,             util_y, 168.0f, 32.0f, layer_lbl,  shift_act, 0, 0, 0.86f, 26);
        d.acv_button(gx + 176.0f,    util_y, gw - 352.0f, 32.0f, "SPACE", key_act, ' ', 0, 0.88f, 26);
        d.acv_button(gx + gw - 168.0f, util_y, 168.0f, 32.0f, "BKSP",   bksp_act,  0, 0, 0.88f, 26);
    }
}

void draw_modal_dialog_locked(const DrawCtx& base_d, unsigned win_w, unsigned win_h)
{
    if (g_menu.modal == ModalKind::None) return;
    const float me = 1.0f - std::pow(1.0f - std::clamp(g_menu.modal_anim_t, 0.0f, 1.0f), 3.0f);
    DrawCtx d = base_d;
    d.dx = 0.0f;
    d.dy = (1.0f - me) * 14.0f;
    d.opacity = base_d.opacity * (0.15f + 0.85f * me);
    d.suppress_focus = false;
    d.focus_zone = acv::kNavZoneDefault;
    {
        /* Full-window ultrawide dim (21:9 / 32:9 safe) for EVERY modal including WorldSyncWarn. */
        const uint32_t bk_a = static_cast<uint32_t>(static_cast<float>(kColBackdrop & 255u) * me);
        acv_ui_rect(d.ui, 0, 0, static_cast<float>(win_w), static_cast<float>(win_h),
                    (kColBackdrop & 0xFFFFFF00u) | bk_a);
    }
    const bool backdrop_can_cancel =
        (g_menu.modal != ModalKind::RebindKey && g_menu.modal != ModalKind::RebindGamepad &&
         !(g_menu.modal == ModalKind::RpcnAuth && g_menu.rpcn_auth_busy) &&
         !(g_menu.modal == ModalKind::WorldForceUploadConfirm && g_menu.world_reset_busy));
    d.add_hit(0, 0, 1280, 720, backdrop_can_cancel ? ACT_MODAL_CANCEL : ACT_NONE, 0);

    if (g_menu.modal == ModalKind::RpcnAuth)
    {
        const float mw = 560.0f;
        const float mh = (g_menu.rpcn_panel == 2) ? 438.0f : 388.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x131D29F8u, 0x080D14FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColCyan);

        const char* hdr_t = (g_menu.rpcn_panel == 1) ? "OVEREDLINK  //  CREATE ACCOUNT"
                          : (g_menu.rpcn_panel == 2) ? "OVEREDLINK  //  RECOVER PASSWORD"
                                                     : "OVEREDLINK  //  SIGN IN";
        d.acv_section_header(mx + 22.0f, my + 18.0f, mw - 44.0f, 34.0f, hdr_t, kColTitleOrange, 1.0f);

        /* Clean 3-tab selector */
        const char* rtabs[3] = { "SIGN IN", "CREATE ACCOUNT", "RECOVER" };
        const float tab_gap = 8.0f;
        const float tab_w = (mw - 44.0f - tab_gap * 2.0f) / 3.0f;
        for (int t = 0; t < 3; ++t) {
            d.acv_button(mx + 22.0f + (tab_w + tab_gap) * static_cast<float>(t), my + 64.0f,
                         tab_w, 32.0f, rtabs[t], ACT_PILOT_TAB, t, g_menu.rpcn_panel == t ? 1 : 0, 0.84f, 10);
        }

        /* Clean full-width stacked labeled field rows (spacious, zero clutter) */
        auto draw_field_row = [&](float y, float w_row, const char* label, const std::string& val,
                                  const char* placeholder, int act, bool masked = false) {
            const float lbl_w = 144.0f;
            d.text(mx + 24.0f, y + 12.0f, 0.86f, kColTextDim, label, lbl_w - 8.0f);
            const float fx = mx + 22.0f + lbl_w;
            const float fw = w_row - lbl_w;
            const std::string disp = val.empty()
                ? std::string(placeholder)
                : (masked ? std::string(val.size(), '*') : val);
            bool pf = false;
            const bool hov = d.add_focus_hit(fx, y, fw, 40.0f, act, 0, 12, false, &pf);
            d.grad(fx, y, fw, 40.0f, hov ? 0x162434FFu : 0x0A1119FFu, hov ? 0x0E1824FFu : 0x070B10FFu);
            d.border(fx, y, fw, 40.0f, hov ? 1.4f : 1.0f, hov ? kColCyan : 0x365066FFu);
            if (pf) d.draw_focus_frame(fx, y, fw, 40.0f);
            d.text(fx + 14.0f, y + 11.0f, 0.92f, val.empty() ? kOlDim : 0xF4FAFFFFu, disp.c_str(), fw - 28.0f);
        };

        const float full_w = mw - 44.0f;
        float ry = my + 114.0f;
        draw_field_row(ry, full_w, "CALLSIGN", g_menu.cfg.rpcn_username, "Click to enter callsign...", ACT_EDIT_RPCN_USER);
        ry += 52.0f;

        if (g_menu.rpcn_panel == 0) {
            draw_field_row(ry, full_w, "PASSWORD", g_menu.cfg.rpcn_password, "Click to enter password...", ACT_EDIT_RPCN_PASS, true);
            ry += 52.0f;
            if (g_menu.rpcn_need_code) {
                draw_field_row(ry, full_w, "VERIFY CODE", g_menu.cfg.rpcn_token, "Paste emailed verification code...", ACT_EDIT_RPCN_TOKEN);
            } else {
                d.text(mx + 24.0f, ry + 11.0f, 0.80f, kOlMuted, "New account waiting for email confirmation?", 310.0f);
                d.acv_button(mx + mw - 210.0f, ry + 4.0f, 188.0f, 32.0f, "ENTER VERIFY CODE",
                             ACT_VERIFY_CODE, 0, 0, 0.78f, 13);
            }
            ry += 52.0f;
        } else if (g_menu.rpcn_panel == 1) {
            draw_field_row(ry, full_w, "PASSWORD", g_menu.cfg.rpcn_password, "At least 6 characters...", ACT_EDIT_RPCN_PASS, true);
            ry += 52.0f;
            draw_field_row(ry, full_w, "EMAIL", g_menu.cfg.rpcn_email, "Used for verification & recovery...", ACT_EDIT_RPCN_EMAIL);
            ry += 52.0f;
        } else {
            draw_field_row(ry, full_w - 134.0f, "EMAIL", g_menu.cfg.rpcn_email, "Account email...", ACT_EDIT_RPCN_EMAIL);
            d.acv_button(mx + mw - 148.0f, ry, 126.0f, 40.0f, "SEND CODE",
                         ACT_RPCN_SEND_RESET, 0, 0, 0.82f, 12);
            ry += 52.0f;
            draw_field_row(ry, full_w, "RESET CODE", g_menu.cfg.rpcn_token, "Paste emailed reset code...", ACT_EDIT_RPCN_TOKEN);
            ry += 52.0f;
            draw_field_row(ry, full_w, "NEW PASS", g_menu.rpcn_reset_new_pass, "At least 6 characters...", ACT_EDIT_RPCN_NEW_PASS, true);
            ry += 52.0f;
        }

        /* Clean status / error feedback line */
        const bool has_msg = !g_menu.rpcn_auth_msg.empty();
        d.text(mx + 24.0f, my + mh - 92.0f, 0.82f,
               has_msg ? (g_menu.rpcn_auth_err ? kOlErr : kColCyanSoft) : kOlMuted,
               has_msg ? g_menu.rpcn_auth_msg.c_str()
                       : "Connects directly to OveredLink (v.overed.link) for World Mode & Crossplay.",
               full_w);

        /* Clean bottom action row */
        const float foot_y = my + mh - 62.0f;
        d.acv_button(mx + 22.0f, foot_y, 176.0f, 42.0f, "CANCEL", ACT_MODAL_CANCEL, 0, 0, 0.90f, 20);
        if (g_menu.rpcn_panel == 0) {
            d.acv_button(mx + 210.0f, foot_y, mw - 232.0f, 42.0f,
                         g_menu.rpcn_auth_busy ? "SIGNING IN..." : "SIGN IN TO OVEREDV",
                         ACT_RPCN_TEST_LOGIN, 0, 1, 0.96f, 20);
        } else if (g_menu.rpcn_panel == 1) {
            d.acv_button(mx + 210.0f, foot_y, mw - 232.0f, 42.0f,
                         g_menu.rpcn_auth_busy ? "CREATING..." : "CREATE ACCOUNT",
                         ACT_RPCN_CREATE_ACCOUNT, 0, 1, 0.96f, 20);
        } else {
            d.acv_button(mx + 210.0f, foot_y, mw - 232.0f, 42.0f,
                         g_menu.rpcn_auth_busy ? "UPDATING..." : "UPDATE PASSWORD",
                         ACT_RPCN_RESET_PASS, 0, 1, 0.96f, 20);
        }
        return;
    }

    if (g_menu.modal == ModalKind::WorldSyncWarn)
    {
        const auto &g = g_menu.world_guard;
        using K = acv::WorldSaveGuardKind;
        const auto wprobe = acv::world_pilot_probe_snapshot();
        const bool probe_match = wprobe_matches_account(wprobe, g.active_account,
                                                        world_target_host_for_cfg(g_menu.cfg));
        const bool server_found = (probe_match && wprobe.checked && wprobe.ok && wprobe.found);
        const bool server_new   = (probe_match && wprobe.checked && wprobe.ok && !wprobe.found);
        const std::string best_local_id = find_best_local_upload_source_locked();
        const int local_idx = find_profile_index_by_id_locked(best_local_id);
        const bool has_local_save = (local_idx >= 0 && local_idx < static_cast<int>(g_menu.cfg.profiles.size()));
        const bool overwrite = (g.kind == K::NewMachineServerOverwrite) ||
                               (g.kind == K::FirstBindFromIndep && server_found);

        const float mw = 768.0f, mh = 436.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x131E2AF8u, 0x070B11FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, overwrite ? kOlErr : kColCyan);

        std::string title;
        if (g.kind == K::ForeignWorldSave) {
            title = "WORLD SAVE BELONGS TO " + g.save_bound_account;
        } else if (g.kind == K::SwitchToExistingWorldSave) {
            title = "ONE WORLD SAVE PER ACCOUNT";
        } else if (overwrite) {
            title = "WORLD SAVE SYNC  //  SERVER RECORD EXISTS FOR " +
                    (g.active_account.empty() ? std::string("ACCOUNT") : g.active_account);
        } else {
            title = "WORLD SAVE SETUP  //  " +
                    (g.active_account.empty() ? std::string("ACCOUNT") : g.active_account);
        }
        d.acv_section_header(mx + 20.0f, my + 16.0f, mw - 40.0f, 34.0f, title.c_str(),
                             overwrite ? kOlErr : kColTitleOrange, 0.96f);

        /* ---- Side-by-side LOCAL SAVE vs SERVER RECORD panel ---- */
        const float box_y = my + 60.0f;
        const float box_h = 114.0f;
        const float col_w = (mw - 52.0f) * 0.5f;
        const float lx = mx + 20.0f;
        const float rx = lx + col_w + 12.0f;

        /* Left box: LOCAL SAVE ON THIS PC */
        d.rect(lx, box_y, col_w, box_h, 0x081018F2u);
        d.border(lx, box_y, col_w, box_h, 1.0f, has_local_save ? kColCyan : 0x304456FFu);
        d.text(lx + 12.0f, box_y + 10.0f, 0.78f, kColCyan, "LOCAL SAVE ON THIS PC (NEVER MODIFIED)", col_w - 24.0f);
        if (has_local_save) {
            const auto& lp = g_menu.cfg.profiles[static_cast<size_t>(local_idx)];
            d.text(lx + 12.0f, box_y + 34.0f, 0.98f, 0xFFFFFFFFu,
                   (lp.display_name + "  (" + lp.id + ")").c_str(), col_w - 24.0f);
            const std::string lstat = format_au_short(lp.money_au) + "  |  Playtime: " +
                                      format_playtime_short(lp.playtime_sec);
            d.text(lx + 12.0f, box_y + 60.0f, 0.82f, kColText, lstat.c_str(), col_w - 24.0f);
            d.text(lx + 12.0f, box_y + 84.0f, 0.76f, kOlMuted,
                   "Safe for Offline & Independent; copied if uploaded.", col_w - 24.0f);
        } else {
            d.text(lx + 12.0f, box_y + 38.0f, 0.92f, kOlMuted, "No local save data found on this PC.", col_w - 24.0f);
            d.text(lx + 12.0f, box_y + 64.0f, 0.78f, kOlDim,
                   "Starting fresh creates an isolated World slot.", col_w - 24.0f);
        }

        /* Right box: OVEREDLINK SERVER RECORD */
        d.rect(rx, box_y, col_w, box_h, 0x081018F2u);
        d.border(rx, box_y, col_w, box_h, 1.0f,
                 server_found ? kColTitleOrange : (server_new ? kOlOk : 0x4E6478FFu));
        d.text(rx + 12.0f, box_y + 10.0f, 0.78f,
               server_found ? kColTitleOrange : (server_new ? kOlOk : kColCyanSoft),
               "OVEREDLINK WORLD SERVER RECORD", col_w - 24.0f);
        if (server_found) {
            const std::string p_hdr = wprobe.name.empty() ? g.active_account : wprobe.name;
            d.text(rx + 12.0f, box_y + 34.0f, 0.98f, 0xFFFFFFFFu,
                   ("FOUND: " + p_hdr + (wprobe.team_name.empty() ? "" : (" [" + wprobe.team_name + "]"))).c_str(),
                   col_w - 24.0f);
            std::string sstat = std::to_string(wprobe.parts_count) + " parts owned";
            if (wprobe.grown_parts > 0) sstat += " (" + std::to_string(wprobe.grown_parts) + " grown/tuned)";
            d.text(rx + 12.0f, box_y + 60.0f, 0.82f, kColTitleOrange, sstat.c_str(), col_w - 24.0f);
            d.text(rx + 12.0f, box_y + 84.0f, 0.76f, kOlMuted,
                   "Server wins on connect unless wiped via Force Upload.", col_w - 24.0f);
        } else if (server_new) {
            d.text(rx + 12.0f, box_y + 34.0f, 0.98f, kOlOk, "NO SERVER RECORD YET (NEW PILOT)", col_w - 24.0f);
            d.text(rx + 12.0f, box_y + 60.0f, 0.82f, kColText,
                   "Clean first-time World Mode registration.", col_w - 24.0f);
            d.text(rx + 12.0f, box_y + 84.0f, 0.76f, kOlMuted,
                   "Copying your local save uploads it safely on launch.", col_w - 24.0f);
        } else if (wprobe.loading) {
            d.text(rx + 12.0f, box_y + 38.0f, 0.90f, kColCyanSoft, "Checking server record...", col_w - 24.0f);
            d.text(rx + 12.0f, box_y + 64.0f, 0.78f, kOlMuted,
                   "Querying OveredLink for existing World data.", col_w - 24.0f);
        } else {
            d.text(rx + 12.0f, box_y + 34.0f, 0.92f, 0xF5B841FFu, "SERVER STATUS UNKNOWN (UNVERIFIED)", col_w - 24.0f);
            d.text(rx + 12.0f, box_y + 60.0f, 0.78f, kOlMuted,
                   "If this account played World before, server data", col_w - 24.0f);
            d.text(rx + 12.0f, box_y + 82.0f, 0.78f, kOlMuted,
                   "will overwrite a copied local save on connect.", col_w - 24.0f);
        }

        /* ---- Plain-English Ownership Explainer ---- */
        const float exp_y = box_y + box_h + 12.0f;
        const float exp_h = 98.0f;
        d.rect(lx, exp_y, mw - 40.0f, exp_h, 0x0B131CE8u);
        d.border(lx, exp_y, mw - 40.0f, exp_h, 1.0f, 0x2F485EFFu);
        d.text(lx + 14.0f, exp_y + 10.0f, 0.82f, kColCyanSoft,
               g_menu.cfg.save_title_is_acvd
                   ? "HOW ACVD VERDICT WAR SAVES WORK (READ BEFORE CHOOSING):"
                   : "HOW ACV WORLD MODE SAVES WORK (READ BEFORE CHOOSING):",
               mw - 68.0f);
        d.text(lx + 14.0f, exp_y + 33.0f, 0.80f, kColText,
               "- LOCAL GPROG.DAT ONLY: Story progress, AC designs & emblems (NEVER stored on server).",
               mw - 68.0f);
        d.text(lx + 14.0f, exp_y + 54.0f, 0.80f, kColText,
               "- SERVER ONLY: Online Au, Shop/Grown weapon stats, Rank, Team & Conquest territories.",
               mw - 68.0f);
        d.text(lx + 14.0f, exp_y + 75.0f, 0.78f, kColTitleOrange,
               "Starting a blank slot pulls server Au/parts ONLY -> you start a Lv1 pilot with 0 story!",
               mw - 68.0f);

        /* Status / Error line */
        const float err_y = exp_y + exp_h + 12.0f;
        d.text(lx, err_y, 0.80f, g_menu.modal_err.empty() ? kOlMuted : kColDangerHover,
               g_menu.modal_err.empty()
                   ? "ESC / B / Cancel makes zero changes. Your local save files are NEVER altered here."
                   : g_menu.modal_err.c_str(),
               mw - 40.0f);

        /* ---- Clear, Unambiguous Action Buttons (2x2 Grid, CANCEL default-focused) ---- */
        const float by1 = err_y + 26.0f;
        const float by2 = by1 + 50.0f;
        const float bw = (mw - 52.0f) * 0.5f;

        if (g.kind == K::ForeignWorldSave) {
            if (!g.active_account.empty()) {
                d.acv_button(lx, by1, bw, 42.0f, "CREATE NEW WORLD SLOT", ACT_MODAL_WORLD_FRESH_SLOT, 0, 1, 0.88f, 40);
                d.acv_button(rx, by1, bw, 42.0f, "SWITCH ACCOUNT...", ACT_MODAL_WORLD_SWITCH_ACCOUNT, 0, 0, 0.88f, 40);
            } else {
                d.acv_button(lx, by1, bw, 42.0f, "SWITCH ACCOUNT...", ACT_MODAL_WORLD_SWITCH_ACCOUNT, 0, 1, 0.88f, 40);
                d.acv_button(rx, by1, bw, 42.0f, "CLONE AS [INDEP]", ACT_MODAL_WORLD_CLONE_INDEP, 0, 0, 0.88f, 40);
            }
            d.acv_button(lx, by2, bw, 42.0f, "TURN WORLD MODE OFF", ACT_MODAL_WORLD_OFF, 0, 0, 0.86f, 41);
        } else if (g.kind == K::SwitchToExistingWorldSave) {
            const std::string sw_lbl = "USE WORLD SLOT: " + g.existing_world_profile_name;
            d.acv_button(lx, by1, bw, 42.0f, sw_lbl.c_str(), ACT_MODAL_WORLD_SWITCH_SAVE, 0, 1, 0.86f, 40);
            if (has_local_save) {
                d.acv_button(rx, by1, bw, 42.0f, "FORCE UPLOAD LOCAL -> REPLACE SERVER...",
                             ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN, 0, 2, 0.82f, 40);
            } else {
                d.acv_button(rx, by1, bw, 42.0f, "SWITCH ACCOUNT...", ACT_MODAL_WORLD_SWITCH_ACCOUNT, 0, 0, 0.86f, 40);
            }
            d.acv_button(lx, by2, bw, 42.0f, "TURN WORLD MODE OFF", ACT_MODAL_WORLD_OFF, 0, 0, 0.86f, 41);
        } else if (server_new && has_local_save) {
            /* Clean first-time upload: server has no record yet */
            d.acv_button(lx, by1, bw, 42.0f, "COPY LOCAL -> WORLD & UPLOAD",
                         ACT_MODAL_WORLD_CLONE_LAUNCH, 0, 1, 0.86f, 40);
            d.acv_button(rx, by1, bw, 42.0f, "START BLANK LV1 WORLD PILOT",
                         ACT_MODAL_WORLD_FRESH_SLOT, 0, 0, 0.84f, 40);
            d.acv_button(lx, by2, bw, 42.0f, "TURN WORLD MODE OFF", ACT_MODAL_WORLD_OFF, 0, 0, 0.86f, 41);
        } else {
            /* Server record exists (or unknown): never offer a silent copy that server would overwrite! */
            d.acv_button(lx, by1, bw, 42.0f, "START BLANK LV1 (PULL SERVER AU/PARTS)",
                         ACT_MODAL_WORLD_FRESH_SLOT, 0, 0, 0.80f, 40);
            if (has_local_save) {
                d.acv_button(rx, by1, bw, 42.0f, "FORCE UPLOAD LOCAL -> REPLACE SERVER...",
                             ACT_MODAL_WORLD_FORCE_UPLOAD_OPEN, 0, 2, 0.80f, 40);
            } else {
                d.acv_button(rx, by1, bw, 42.0f, "SWITCH ACCOUNT...", ACT_MODAL_WORLD_SWITCH_ACCOUNT, 0, 0, 0.86f, 40);
            }
            d.acv_button(lx, by2, bw, 42.0f, "TURN WORLD MODE OFF", ACT_MODAL_WORLD_OFF, 0, 0, 0.86f, 41);
        }
        d.acv_button(rx, by2, bw, 42.0f, "CANCEL", ACT_MODAL_CANCEL, 0, 0, 0.90f, 41);
        return;
    }

    if (g_menu.modal == ModalKind::WorldForceUploadConfirm)
    {
        const float mw = 768.0f, mh = 438.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x221014F8u, 0x0B0709FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kOlErr);

        d.acv_section_header(mx + 20.0f, my + 16.0f, mw - 40.0f, 34.0f,
                             "DANGER  //  FORCE UPLOAD LOCAL SAVE & WIPE SERVER RECORD", kOlErr, 0.94f);

        const int sidx = find_profile_index_by_id_locked(g_menu.world_reset_src_profile_id);
        const std::string acct = acv::active_world_account(g_menu.cfg);
        const auto wprobe = acv::world_pilot_probe_snapshot();

        const float lx = mx + 20.0f;
        const float cw = mw - 40.0f;
        d.rect(lx, my + 60.0f, cw, 74.0f, 0x100A0DE8u);
        d.border(lx, my + 60.0f, cw, 74.0f, 1.0f, 0x7A3238FFu);
        if (sidx >= 0 && sidx < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& sp = g_menu.cfg.profiles[static_cast<size_t>(sidx)];
            const std::string src_line = "SOURCE LOCAL SAVE:  " + sp.display_name + " (" + sp.id + ")  -  " +
                                         format_au_short(sp.money_au) + " | " + format_playtime_short(sp.playtime_sec);
            d.text(lx + 14.0f, my + 72.0f, 0.88f, 0xFFFFFFFFu, src_line.c_str(), cw - 28.0f);
        }
        const std::string target_host = world_target_host_for_cfg(g_menu.cfg);
        std::string srv_line = "TARGET SERVER ACCOUNT:  " + acct + " @ " + target_host;
        if (wprobe_matches_account(wprobe, acct, target_host) && wprobe.checked && wprobe.ok && wprobe.found) {
            srv_line += "  (" + std::to_string(wprobe.parts_count) + " parts";
            if (wprobe.grown_parts > 0) srv_line += ", " + std::to_string(wprobe.grown_parts) + " grown";
            if (!wprobe.team_name.empty()) srv_line += ", Team " + wprobe.team_name;
            srv_line += ")";
        }
        d.text(lx + 14.0f, my + 100.0f, 0.84f, kColTitleOrange, srv_line.c_str(), cw - 28.0f);

        /* Explicit bulleted data-loss warning */
        const float wy = my + 146.0f;
        d.rect(lx, wy, cw, 166.0f, 0x150B0EE8u);
        d.border(lx, wy, cw, 166.0f, 1.0f, kOlErr);
        d.text(lx + 14.0f, wy + 12.0f, 0.86f, kColDangerHover,
               "WHAT WILL BE PERMANENTLY WIPED ON THE SERVER:", cw - 28.0f);
        d.text(lx + 14.0f, wy + 38.0f, 0.82f, kColText,
               "- ALL server-side grown/tuned weapon stats, online Shop purchases & Junk listings.", cw - 28.0f);
        d.text(lx + 14.0f, wy + 60.0f, 0.82f, kColText,
               "- Online Au balance, online Rank, and Team membership (solo teams & territories dissolve).", cw - 28.0f);
        d.text(lx + 14.0f, wy + 88.0f, 0.84f, kColCyanSoft,
               "WHAT WILL BE UPLOADED FROM YOUR LOCAL SAVE:", cw - 28.0f);
        d.text(lx + 14.0f, wy + 112.0f, 0.82f, kColText,
               "- Story progress, AC designs, Emblems, Local Au & Local inventory into a fresh World slot.", cw - 28.0f);
        const int existing_world_idx = acv::find_world_profile_for_account(
            g_menu.cfg, acct, acv::active_world_host(g_menu.cfg));
        const bool same_slot_upload =
            existing_world_idx >= 0 &&
            existing_world_idx < static_cast<int>(g_menu.cfg.profiles.size()) &&
            g_menu.cfg.profiles[static_cast<size_t>(existing_world_idx)].id == g_menu.world_reset_src_profile_id;
        d.text(lx + 14.0f, wy + 136.0f, 0.80f, kOlOk,
               same_slot_upload
                   ? "SAFETY: Server & current World slot are backed up first, then prepared for upload."
                   : "SAFETY: Server creates an automatic backup first; your local source save is NEVER modified.",
               cw - 28.0f);

        const bool has_pass = !g_menu.cfg.rpcn_password.empty();
        const float sy = wy + 178.0f;
        std::string msg = g_menu.world_reset_msg;
        uint32_t msg_col = g_menu.world_reset_err ? kColDangerHover : kColCyanSoft;
        if (msg.empty()) {
            if (!has_pass) {
                msg = "Password not loaded in memory - open Sign In to enter your password first.";
                msg_col = 0xF5B841FFu;
            } else if (g_menu.world_reset_step2_armed) {
                msg = "ARMED! Click the red CONFIRM button below to permanently wipe server & upload.";
                msg_col = kColDangerHover;
            } else {
                msg = "2-step safety lock: click the right button once to arm, and a second time to execute.";
                msg_col = kOlMuted;
            }
        }
        d.text(lx, sy, 0.84f, msg_col, msg.c_str(), cw);

        const float by = my + mh - 64.0f;
        const float bw = (cw - 14.0f) * 0.5f;
        d.acv_button(lx, by, bw, 44.0f, g_menu.world_reset_busy ? "WORKING..." : "CANCEL",
                     ACT_MODAL_CANCEL, 0, 0, 0.90f, 40);
        if (!has_pass) {
            d.acv_button(lx + bw + 14.0f, by, bw, 44.0f, "SIGN IN / ENTER PASSWORD...",
                         ACT_OPEN_RPCN_AUTH, 0, 1, 0.88f, 40);
        } else {
            const char* run_lbl = g_menu.world_reset_busy
                ? "WIPING SERVER & PREPARING..."
                : (g_menu.world_reset_step2_armed
                    ? "CONFIRM: WIPE SERVER & UPLOAD LOCAL SAVE"
                    : "I UNDERSTAND - ARM SERVER WIPE & UPLOAD");
            d.acv_button(lx + bw + 14.0f, by, bw, 44.0f, run_lbl,
                         ACT_MODAL_WORLD_FORCE_UPLOAD_RUN, 0, 2, 0.82f, 40);
        }
        return;
    }
    if (g_menu.modal == ModalKind::BackupsRestore)
    {
        const float mw = 820.0f, mh = 516.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x131E2AF8u, 0x070B11FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColCyan);
        d.acv_section_header(mx + 20.0f, my + 16.0f, mw - 40.0f, 34.0f,
                             "BACKUPS & RESTORE  //  .ZIP, WORLD SNAPSHOTS & TRASH",
                             kColTitleOrange, 0.94f);

        /* Second-PC .zip transfer callout */
        const float gx = mx + 20.0f, gy = my + 58.0f, gw = mw - 40.0f;
        d.rect(gx, gy, gw, 44.0f, 0x0A141EE8u);
        d.border(gx, gy, gw, 44.0f, 1.0f, 0x35546AFFu);
        d.rect(gx + 1.0f, gy + 1.0f, 4.0f, 42.0f, kColCyan);
        d.text(gx + 12.0f, gy + 6.0f,  0.78f, kColCyanSoft,
               "MOVING TO A SECOND PC? Click BACKUP CURRENT .ZIP below, copy the .zip from backups/ to your", gw - 20.0f);
        d.text(gx + 12.0f, gy + 24.0f, 0.78f, kColText,
               "new PC's backups/ folder (or copy its path to clipboard), then click IMPORT .ZIP. Restores never overwrite!", gw - 20.0f);

        /* Scrollable backup list (5 rows) */
        const float ly = gy + 54.0f, lh = 290.0f;
        d.rect(gx, ly, gw, lh, 0x05090EE8u);
        d.border(gx, ly, gw, lh, 1.0f, 0x263A4CFFu);
        const int total = static_cast<int>(g_menu.restore_backups.size());
        const int vis = 5;
        const int max_s = std::max(0, total - vis);
        g_menu.restore_backups_scroll = std::clamp(g_menu.restore_backups_scroll, 0, max_s);
        if (total == 0) {
            d.text(gx + 18.0f, ly + 22.0f, 0.88f, kOlMuted,
                   "No local backups found yet. Click BACKUP CURRENT .ZIP below to create one now.", gw - 36.0f);
        } else {
            for (int r = 0; r < vis && (g_menu.restore_backups_scroll + r) < total; ++r) {
                const int idx = g_menu.restore_backups_scroll + r;
                const auto& b = g_menu.restore_backups[static_cast<size_t>(idx)];
                const float ry = ly + 8.0f + static_cast<float>(r) * 55.0f;
                const uint32_t tag_c = (b.kind == acv::RestoreBackupKind::ZipArchive) ? kColCyan
                                     : (b.kind == acv::RestoreBackupKind::TrashedProfile) ? kOlErr : kColTitleOrange;
                d.rect(gx + 10.0f, ry, gw - 20.0f, 48.0f, 0x0C151FE8u);
                d.border(gx + 10.0f, ry, gw - 20.0f, 48.0f, 1.0f, 0x2C4458FFu);
                d.rect(gx + 11.0f, ry + 1.0f, 4.0f, 46.0f, tag_c);
                d.text(gx + 22.0f, ry + 6.0f,  0.86f, 0xF2FAFFFFu, b.label.c_str(), gw - 210.0f);
                d.text(gx + 22.0f, ry + 26.0f, 0.74f, kOlMuted,    b.detail.c_str(), gw - 210.0f);
                d.acv_button(gx + gw - 178.0f, ry + 7.0f, 160.0f, 34.0f, "RESTORE AS NEW",
                             ACT_RESTORE_BACKUP_ITEM, idx, 0, 0.78f, 12);
            }
        }
        if (!g_menu.modal_err.empty()) {
            d.text(gx, ly + lh + 6.0f, 0.80f, kOlErr, g_menu.modal_err.c_str(), gw);
        }
        const float fy = my + mh - 56.0f;
        d.acv_button(gx,           fy, 78.0f,  38.0f, "PREV",           ACT_BACKUPS_SCROLL,  -vis, 0, 0.80f, 20);
        d.acv_button(gx + 84.0f,   fy, 78.0f,  38.0f, "NEXT",           ACT_BACKUPS_SCROLL,   vis, 0, 0.80f, 20);
        d.acv_button(gx + 174.0f,  fy, 186.0f, 38.0f, "BACKUP CURRENT .ZIP", ACT_EXPORT_SAVE_ZIP, 0, 1, 0.78f, 20);
        d.acv_button(gx + 368.0f,  fy, 146.0f, 38.0f, "IMPORT .ZIP",    ACT_IMPORT_SAVE_ZIP,  0, 0, 0.78f, 20);
        d.acv_button(gx + 522.0f,  fy, 130.0f, 38.0f, "OPEN FOLDER",    ACT_OPEN_FOLDER,      1, 0, 0.78f, 20);
        d.acv_button(gx + gw - 118.0f, fy, 118.0f, 38.0f, "CLOSE",      ACT_MODAL_CANCEL,     0, 0, 0.86f, 20);
        return;
    }
    if (g_menu.modal == ModalKind::DisplayRevertConfirm)
    {
        const uint64_t now = now_steady_ms();
        const int secs_left = (g_menu.disp_revert_deadline_ms > now)
            ? static_cast<int>((g_menu.disp_revert_deadline_ms - now + 999ull) / 1000ull)
            : 0;
        const float mw = 540.0f, mh = 224.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x15202CF8u, 0x080D14FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColTitleOrange);
        d.acv_section_header(mx + 20.0f, my + 16.0f, mw - 40.0f, 32.0f,
                             "KEEP DISPLAY CHANGES?", kColTitleOrange, 0.94f);
        char msg[128];
        std::snprintf(msg, sizeof(msg),
                      "Reverting automatically to your previous display in %d second%s...",
                      secs_left, secs_left == 1 ? "" : "s");
        d.text(mx + 24.0f, my + 68.0f, 0.92f, kColText, msg, mw - 48.0f);
        d.text(mx + 24.0f, my + 96.0f, 0.78f, kOlMuted,
               "Confirm if the picture looks clear, or press ESC to revert immediately.", mw - 48.0f);
        const float frac = std::clamp(static_cast<float>(secs_left) / 10.0f, 0.0f, 1.0f);
        d.rect(mx + 24.0f, my + 126.0f, mw - 48.0f, 8.0f, 0x162230FFu);
        d.rect(mx + 24.0f, my + 126.0f, (mw - 48.0f) * frac, 8.0f, kColTitleOrange);
        d.acv_button(mx + 24.0f, my + mh - 58.0f, 236.0f, 38.0f, "KEEP CHANGES",
                     ACT_DISPLAY_REVERT_KEEP, 0, 1, 0.88f, 10);
        d.acv_button(mx + mw - 260.0f, my + mh - 58.0f, 236.0f, 38.0f, "REVERT NOW (ESC)",
                     ACT_DISPLAY_REVERT_NOW, 0, 0, 0.88f, 10);
        return;
    }
    if (g_menu.modal == ModalKind::AcvdAlphaPreview)
    {
        const auto paths = acv::resolve_active_paths(g_menu.cfg);
        const auto& vd = overed::title_descriptor(overed::TitleId::Acvd);
        const auto vd_root = overed::title_root_dir(acv::maint::detail::u8_to_path(paths.data_dir),
                                                    overed::TitleId::Acvd);
        const std::string vd_root_u8 = acv::maint::detail::path_to_u8(vd_root);

        const float mw = 680.0f, mh = 340.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        const uint32_t vd_ice   = 0x4CE2FFFFu;
        const uint32_t vd_ember = 0xE88A2EFFu;

        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x0F1C27F8u, 0x060C12FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, vd_ember);
        d.acv_section_header(mx + 20.0f, my + 16.0f, mw - 40.0f, 32.0f,
                             "ARMORED CORE: VERDICT DAY  [ALPHA]", vd_ember, 0.94f);

        /* Alpha notice strip */
        const float bx = mx + 24.0f, bw = mw - 48.0f;
        d.rect(bx, my + 58.0f, bw, 46.0f, 0x2B1508E0u);
        d.border(bx, my + 58.0f, bw, 46.0f, 1.0f, vd_ember);
        d.rect(bx + 1.0f, my + 59.0f, 4.0f, 44.0f, vd_ember);
        d.text(bx + 14.0f, my + 65.0f, 0.80f, 0xFFB85CFFu,
               "ALPHA (VERDICT WAR, FREE BATTLE & SINGLEPLAYER)  //  ACV IS PLAYABLE BETA", bw - 24.0f);
        d.text(bx + 14.0f, my + 84.0f, 0.74f, kColText,
               "ACVD shares this unified OveredV runtime with zero changes to your ACV saves.", bw - 24.0f);

        /* Status rows */
        float ry = my + 120.0f;
        auto row = [&](const char* k, const std::string& v, uint32_t vc) {
            d.text(bx, ry, 0.80f, vd_ice, k, 210.0f);
            d.text(bx + 216.0f, ry, 0.80f, vc, v.c_str(), bw - 216.0f);
            ry += 26.0f;
        };
        row("TARGET DISC / UPDATE:", std::string(vd.title_id) + " v" + vd.update_version + " (US Retail)", kColText);
        row("ONLINE FREE BATTLE:", "READY (RPCN TLS + OVRL NAT relay, RPCS3 crossplay)", 0x5EE8A0FFu);
        row("VERDICT WAR (WORLD):", "LIVE (vd.overed.link:50011, 3-Faction War, UNACs & Bosses)", 0x5EE8A0FFu);
        row("ISOLATED DATA PATH:", vd_root_u8 + " (shares tools/)", kOlMuted);
        row("NEXT MILESTONE:", "Phase M5 - Hardening, 60 FPS Polish & Windows Parity", 0xFFB85CFFu);

        d.acv_button(mx + (mw - 220.0f) * 0.5f, my + mh - 56.0f, 220.0f, 38.0f, "BACK TO HUB (ESC)",
                     ACT_MODAL_CANCEL, 0, 1, 0.88f, 10);
        return;
    }
    if (g_menu.modal == ModalKind::ServerBookmarks)
    {
        const float mw = 880.0f, mh = 548.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x131E2AF8u, 0x070B11FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColCyan);
        d.acv_section_header(mx + 20.0f, my + 14.0f, mw - 40.0f, 32.0f,
                             "COMMUNITY SERVER BOOKMARKS  //  LIVE STATUS BROWSER",
                             kColTitleOrange, 0.92f);

        const float gx = mx + 20.0f, gw = mw - 40.0f;
        const int active_bm = acv::active_server_bookmark_index(g_menu.cfg);

        /* Active Custom / LAN Server card + 1-click Save Bookmark */
        const float cy = my + 54.0f, ch = 76.0f;
        d.rect(gx, cy, gw, ch, 0x0A141EE8u);
        d.border(gx, cy, gw, ch, 1.0f, 0x3A5870FFu);
        d.rect(gx + 1.0f, cy + 1.0f, 4.0f, ch - 2.0f, kColTitleOrange);
        const std::string cur_proto = acv::server_protocol_label(g_menu.cfg.custom_server_proto);
        std::string cur_hdr = "CURRENT CUSTOM / LAN ENDPOINT:  " + g_menu.cfg.custom_server_host + ":" +
                              std::to_string(g_menu.cfg.custom_server_port) + "  [" + cur_proto + "]";
        if (active_bm >= 0 && active_bm < static_cast<int>(g_menu.cfg.custom_server_bookmarks.size())) {
            cur_hdr += "   //   PROFILE: " + g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(active_bm)].name;
        }
        d.text(gx + 14.0f, cy + 8.0f, 0.78f, 0xF4FAFFFFu, cur_hdr.c_str(), gw - 236.0f);

        std::string cur_w = "World Gate: " + g_menu.cfg.world_server_host + ":" +
                            std::to_string(g_menu.cfg.world_server_port) +
                            (g_menu.cfg.world_pubkey_path.empty() ? "  [No RSA Key Pinned]" : "  [RSA Key Pinned]");
        d.text(gx + 14.0f, cy + 30.0f, 0.72f, kColCyanSoft, cur_w.c_str(), gw - 236.0f);

        const std::string cur_key = (active_bm >= 0)
            ? g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(active_bm)].id
            : std::string("__current__");
        const auto cur_it = g_menu.server_live_cache.find(cur_key);
        std::string cur_live = g_menu.server_probe_busy ? "Probing live ping, pilots & World status..."
                                                        : "Click REFRESH STATUS to probe live server telemetry.";
        uint32_t cur_lcol = kOlMuted;
        if (cur_it != g_menu.server_live_cache.end() && cur_it->second.checked) {
            cur_live = "LIVE:  " + cur_it->second.summary;
            if (!cur_it->second.announcement_title.empty()) {
                cur_live += "  |  Notice: " + cur_it->second.announcement_title;
            }
            cur_lcol = cur_it->second.reachable ? kOlOk : kOlErr;
        }
        d.text(gx + 14.0f, cy + 51.0f, 0.74f, cur_lcol, cur_live.c_str(), gw - 236.0f);
        d.acv_button(gx + gw - 214.0f, cy + 16.0f, 200.0f, 44.0f,
                     active_bm >= 0 ? "UPDATE BOOKMARK..." : "+ SAVE BOOKMARK...",
                     ACT_SAVE_SERVER_BOOKMARK, 0, 1, 0.78f, 10);

        /* Scrollable Saved Bookmarks Browser (4 rows visible) */
        const float ly = cy + ch + 10.0f, lh = 318.0f;
        d.rect(gx, ly, gw, lh, 0x05090EE8u);
        d.border(gx, ly, gw, lh, 1.0f, 0x263A4CFFu);
        const int total = static_cast<int>(g_menu.cfg.custom_server_bookmarks.size());
        const int vis = 4;
        const int max_s = std::max(0, total - vis);
        g_menu.server_bookmarks_scroll = std::clamp(g_menu.server_bookmarks_scroll, 0, max_s);

        if (total == 0) {
            d.text(gx + 18.0f, ly + 24.0f, 0.88f, kOlMuted,
                   "No saved community server bookmarks yet.", gw - 36.0f);
            d.text(gx + 18.0f, ly + 52.0f, 0.78f, kColTextDim,
                   "Configure your server's host, port, protocol, and optional World PublicKey.pem in", gw - 36.0f);
            d.text(gx + 18.0f, ly + 74.0f, 0.78f, kColTextDim,
                   "Options -> System, then click '+ SAVE BOOKMARK...' above for instant 1-click switching.", gw - 36.0f);
        } else {
            for (int r = 0; r < vis && (g_menu.server_bookmarks_scroll + r) < total; ++r) {
                const int idx = g_menu.server_bookmarks_scroll + r;
                const auto& bm = g_menu.cfg.custom_server_bookmarks[static_cast<size_t>(idx)];
                const bool is_act = (idx == active_bm);
                const float ry = ly + 8.0f + static_cast<float>(r) * 76.0f;
                const auto st_it = g_menu.server_live_cache.find(bm.id);
                const bool has_st = (st_it != g_menu.server_live_cache.end() && st_it->second.checked);
                const uint32_t strip_c = is_act ? kColTitleOrange
                                       : (has_st ? (st_it->second.reachable ? kOlOk : kOlErr) : kColCyan);

                d.rect(gx + 10.0f, ry, gw - 20.0f, 68.0f, is_act ? 0x13202EEAu : 0x0C151FE8u);
                d.border(gx + 10.0f, ry, gw - 20.0f, 68.0f, 1.0f, is_act ? kColTitleOrange : 0x2C4458FFu);
                d.rect(gx + 11.0f, ry + 1.0f, 4.0f, 66.0f, strip_c);

                const std::string title_ln = bm.name + (is_act ? "   [ACTIVE]" : "");
                d.text(gx + 22.0f, ry + 6.0f, 0.88f, is_act ? kColTitleOrange : 0xF4FAFFFFu,
                       title_ln.c_str(), gw - 256.0f);

                std::string ep_ln = std::string(bm.proto == acv::ServerProtocol::Rpcn ? "RPCN " : "PSNR ") +
                                    bm.host + ":" + std::to_string(bm.port) +
                                    "  |  World: " + bm.world_host + ":" + std::to_string(bm.world_port) +
                                    (bm.world_pubkey_path.empty() ? " (No Key)" : " (Key Pinned)");
                d.text(gx + 22.0f, ry + 27.0f, 0.72f, kColCyanSoft, ep_ln.c_str(), gw - 256.0f);

                std::string live_ln = g_menu.server_probe_busy ? "Probing..." : "Status not checked yet";
                uint32_t live_c = kOlMuted;
                if (has_st) {
                    live_ln = st_it->second.summary;
                    live_c = st_it->second.reachable ? kOlOk : kOlErr;
                }
                d.text(gx + 22.0f, ry + 46.0f, 0.74f, live_c, live_ln.c_str(), gw - 256.0f);

                d.acv_button(gx + gw - 228.0f, ry + 15.0f, 134.0f, 38.0f,
                             is_act ? "SELECTED" : "SWITCH",
                             ACT_SELECT_SERVER_BOOKMARK, idx, is_act ? 0 : 1, 0.80f, 12 + r);
                d.acv_button(gx + gw - 86.0f, ry + 15.0f, 68.0f, 38.0f, "DEL",
                             ACT_DELETE_SERVER_BOOKMARK, idx, 2, 0.76f, 12 + r);
            }
        }

        if (!g_menu.modal_err.empty()) {
            d.text(gx, ly + lh + 6.0f, 0.78f, kOlErr, g_menu.modal_err.c_str(), gw);
        } else {
            d.text(gx, ly + lh + 6.0f, 0.74f, kOlMuted,
                   "Isolation: switching profiles swaps host, ports, and pinned World RSA key cleanly (never leaks keys or accounts).",
                   gw);
        }

        const float fy = my + mh - 50.0f;
        d.acv_button(gx,          fy, 78.0f,  36.0f, "PREV", ACT_SERVER_BOOKMARKS_SCROLL, -vis, 0, 0.78f, 20);
        d.acv_button(gx + 84.0f,  fy, 78.0f,  36.0f, "NEXT", ACT_SERVER_BOOKMARKS_SCROLL, +vis, 0, 0.78f, 20);
        d.acv_button(gx + 172.0f, fy, 224.0f, 36.0f,
                     g_menu.server_probe_busy ? "PROBING SERVERS..." : "REFRESH LIVE STATUS",
                     ACT_REFRESH_SERVER_BOOKMARKS, 0, 1, 0.78f, 20);
        d.acv_button(gx + 406.0f, fy, 224.0f, 36.0f, "EDIT ENDPOINT IN OPTIONS",
                     ACT_PREBOOT_SCREEN, static_cast<int>(PrebootScreen::Options), 0, 0.76f, 20);
        d.acv_button(gx + gw - 128.0f, fy, 128.0f, 36.0f, "CLOSE", ACT_MODAL_CANCEL, 0, 0, 0.84f, 20);
        return;
    }
    if (g_menu.modal == ModalKind::DualAudioLang)
    {
        if (!g_menu.dual_audio_cache_valid) {
            g_menu.dual_audio_plan_cache = acv::resolve_dual_audio_mount_plan(g_menu.cfg);
            g_menu.dual_audio_cache_valid = true;
        }
        const auto& dp = g_menu.dual_audio_plan_cache;
        const float mw = 860.0f, mh = 486.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x131E2AF8u, 0x070B11FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColCyan);
        d.acv_section_header(mx + 20.0f, my + 14.0f, mw - 40.0f, 32.0f,
                             "VOICE DUBBING & IN-GAME SUBTITLES  //  VFS SELECTOR",
                             kColTitleOrange, 0.92f);

        const float gx = mx + 20.0f, gw = mw - 40.0f;
        const bool is_vd = g_menu.cfg.save_title_is_acvd;
        const std::string& cur_v = is_vd ? g_menu.cfg.acvd_voice_language : g_menu.cfg.acv_voice_language;
        const std::string& cur_t = is_vd ? g_menu.cfg.acvd_text_language : g_menu.cfg.acv_text_language;
        const std::string& cur_sec = is_vd ? g_menu.cfg.acvd_secondary_disc_path : g_menu.cfg.acv_secondary_disc_path;

        const float cy = my + 54.0f, ch = 80.0f;
        const bool has_fb = (dp.voice_fell_back || dp.text_fell_back);
        const uint32_t strip_col = has_fb ? kColTitleOrange
                                          : ((dp.voice_routed || dp.text_routed) ? kOlOk : kColCyan);
        d.rect(gx, cy, gw, ch, 0x0A141EE8u);
        d.border(gx, cy, gw, ch, 1.0f, 0x3A5870FFu);
        d.rect(gx + 1.0f, cy + 1.0f, 4.0f, ch - 2.0f, strip_col);

        const std::string title_line = std::string("ACTIVE TITLE (") +
                                       (is_vd ? "ARMORED CORE: VERDICT DAY" : "ARMORED CORE V") +
                                       "):  Primary Disc " + dp.primary_serial +
                                       " (Native Audio: " + acv::voice_language_label(dp.primary_voice_lang) + ")";
        d.text(gx + 14.0f, cy + 9.0f, 0.78f, 0xF4FAFFFFu, title_line.c_str(), gw - 28.0f);

        std::string mount_line;
        if (has_fb) {
            mount_line = "FALLBACK ACTIVE: " + dp.fallback_reason;
        } else if (dp.voice_routed || dp.text_routed) {
            mount_line = std::string("VFS MOUNT ARMED: Voice = ") +
                         (dp.voice_routed ? (std::string(acv::voice_language_label(dp.requested_voice_lang)) + " [Secondary SKU]")
                                          : (std::string(acv::voice_language_label(dp.primary_voice_lang)) + " [Primary Disc]")) +
                         "   |   Text & Subtitles = " +
                         (dp.text_routed ? acv::text_language_label(dp.effective_vfs_text_lang)
                                         : acv::text_language_label(dp.primary_base_lang));
        } else {
            mount_line = "STATUS: Using native primary disc voice audio and text/subtitle FMGs.";
        }
        d.text(gx + 14.0f, cy + 33.0f, 0.73f, has_fb ? kColTitleOrange : ((dp.voice_routed || dp.text_routed) ? kOlOk : kColCyanSoft),
               mount_line.c_str(), gw - 28.0f);
        d.text(gx + 14.0f, cy + 54.0f, 0.70f, kOlMuted,
               "Read-only VFS routing: BGM, weapon SFX, regulation.bnd, and save profiles remain untouched (safe online & offline).",
               gw - 28.0f);

        const float sy = cy + ch + 16.0f;
        d.acv_setting_row(gx, sy, gw, 36.0f, "In-Game Voice Dubbing",
                          acv::voice_language_label(cur_v), ACT_CYCLE_VOICE_LANG);
        d.acv_setting_row(gx, sy + 46.0f, gw, 36.0f, "In-Game Text & Subtitles",
                          acv::text_language_label(cur_t), ACT_CYCLE_TEXT_LANG);

        const float py = sy + 100.0f, ph = 136.0f;
        d.rect(gx, py, gw, ph, 0x05090EE8u);
        d.border(gx, py, gw, ph, 1.0f, 0x263A4CFFu);
        const std::string sec_hdr = std::string("SECONDARY REGIONAL DISC (") +
                                    (is_vd ? "e.g. JP BLJM61014 / Asia BLAS50618" : "e.g. JP BLJM60378 / Asia BLAS50448") + ")";
        d.text(gx + 14.0f, py + 10.0f, 0.78f, kColCyan, sec_hdr.c_str(), gw - 28.0f);
        const std::string path_disp = cur_sec.empty()
            ? std::string("(not set - optional for subtitles; required for cross-region Japanese/English voice dubbing)")
            : cur_sec;
        d.text(gx + 14.0f, py + 36.0f, 0.74f, cur_sec.empty() ? kOlMuted : 0xF4FAFFFFu,
               path_disp.c_str(), gw - 28.0f);

        const uint32_t vcol = !dp.secondary.configured ? kOlMuted : (dp.secondary.valid ? kOlOk : kColTitleOrange);
        d.text(gx + 14.0f, py + 60.0f, 0.72f, vcol, dp.secondary.status_summary.c_str(), gw - 28.0f);

        d.acv_button(gx + 14.0f, py + 88.0f, 250.0f, 36.0f, "SET SECONDARY DISC PATH...",
                     ACT_EDIT_SECONDARY_DISC, 0, 1, 0.76f, 15);
        d.acv_button(gx + 274.0f, py + 88.0f, 140.0f, 36.0f, "CLEAR PATH",
                     ACT_CLEAR_SECONDARY_DISC, 0, 0, 0.76f, 15);

        const float fy = my + mh - 50.0f;
        d.text(gx, fy + 8.0f, 0.72f, kOlMuted,
               "Changes apply on next game launch. Missing or mismatched secondary files fall back automatically.",
               gw - 150.0f);
        d.acv_button(gx + gw - 128.0f, fy, 128.0f, 36.0f, "CLOSE", ACT_MODAL_CANCEL, 0, 0, 0.84f, 20);
        return;
    }
    if (g_menu.modal == ModalKind::VfsMods)
    {
        if (!g_menu.vfs_mods_cache_valid) {
            g_menu.vfs_mods_cache = acv::list_ordered_mod_packs(g_menu.cfg);
            g_menu.vfs_mods_cache_valid = true;
        }
        const float mw = 880.0f, mh = 548.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x131E2AF8u, 0x070B11FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColCyan);
        d.acv_section_header(mx + 20.0f, my + 14.0f, mw - 40.0f, 32.0f,
                             "SANDBOXED VFS MOD LOADER  //  OFFLINE & CUSTOM / LAN",
                             kColTitleOrange, 0.92f);

        const float gx = mx + 20.0f, gw = mw - 40.0f;
        const bool permitted = acv::are_vfs_mods_permitted(g_menu.cfg);
        const auto active_dirs = acv::resolve_active_mod_overlay_dirs(g_menu.cfg);
        const std::string mods_root = acv::active_mods_root_dir(g_menu.cfg);

        const float cy = my + 54.0f, ch = 76.0f;
        d.rect(gx, cy, gw, ch, 0x0A141EE8u);
        d.border(gx, cy, gw, ch, 1.0f, 0x3A5870FFu);
        d.rect(gx + 1.0f, cy + 1.0f, 4.0f, ch - 2.0f,
               !permitted ? kColTitleOrange : (!active_dirs.empty() ? kOlOk : kColCyan));

        const std::string title_tag = g_menu.cfg.save_title_is_acvd ? "ACVD" : "ACV";
        const std::string hdr_ln = "ACTIVE TITLE MOD ROOT (" + title_tag + "):  " +
                                   (mods_root.empty() ? std::string("(gamedata not configured)") : mods_root);
        d.text(gx + 14.0f, cy + 8.0f, 0.76f, 0xF4FAFFFFu, hdr_ln.c_str(), gw - 236.0f);

        std::string lock_ln;
        uint32_t lock_col = kColCyanSoft;
        if (!permitted) {
            lock_ln = "COMPETITIVE LOCKOUT ACTIVE: Connected to OVERED / Public Relay (all local mod mounts disabled).";
            lock_col = kColTitleOrange;
        } else if (!g_menu.cfg.vfs_mods_enabled) {
            lock_ln = "STATUS: VFS Mod Loader is OFF. Base PS3_GAME & official 01.03/01.02 update files run unmodified.";
            lock_col = kOlMuted;
        } else {
            lock_ln = "STATUS: " + std::to_string(active_dirs.size()) +
                      " mod pack(s) armed for Offline / Custom-LAN VFS overlay (read-only; saves & EBOOT isolated).";
            lock_col = !active_dirs.empty() ? kOlOk : kColCyanSoft;
        }
        d.text(gx + 14.0f, cy + 31.0f, 0.72f, lock_col, lock_ln.c_str(), gw - 236.0f);
        d.text(gx + 14.0f, cy + 51.0f, 0.70f, kOlMuted,
               "Layout: mods/<pack_name>/USRDIR/... (higher packs override lower packs; base files are never modified).",
               gw - 236.0f);
        d.acv_button(gx + gw - 214.0f, cy + 16.0f, 200.0f, 44.0f,
                     g_menu.cfg.vfs_mods_enabled ? "LOADER: ON" : "LOADER: OFF",
                     ACT_TOGGLE_VFS_MODS, 0, g_menu.cfg.vfs_mods_enabled ? 1 : 0, 0.80f, 10);

        const float ly = cy + ch + 10.0f, lh = 318.0f;
        d.rect(gx, ly, gw, lh, 0x05090EE8u);
        d.border(gx, ly, gw, lh, 1.0f, 0x263A4CFFu);
        const int total = static_cast<int>(g_menu.vfs_mods_cache.size());
        const int vis = 4;
        const int max_s = std::max(0, total - vis);
        g_menu.vfs_mods_scroll = std::clamp(g_menu.vfs_mods_scroll, 0, max_s);

        if (total == 0) {
            d.text(gx + 18.0f, ly + 24.0f, 0.88f, kOlMuted,
                   "No mod packs found in your active title's mods/ folder.", gw - 36.0f);
            d.text(gx + 18.0f, ly + 52.0f, 0.78f, kColTextDim,
                   "Click 'OPEN MODS FOLDER' below and place each mod inside its own subfolder:", gw - 36.0f);
            d.text(gx + 18.0f, ly + 76.0f, 0.78f, kColCyanSoft,
                   "  mods/<pack_name>/USRDIR/bind/patch.bnd   or   mods/<pack_name>/USRDIR/regulation.bnd", gw - 36.0f);
            d.text(gx + 18.0f, ly + 104.0f, 0.74f, kColTextDim,
                   "Optional: add mods/<pack_name>/mod.ini with 'name=My Pack Name' for a custom display label.", gw - 36.0f);
        } else {
            int enabled_rank = 0;
            for (int i = 0; i < g_menu.vfs_mods_scroll && i < total; ++i) {
                if (g_menu.vfs_mods_cache[static_cast<size_t>(i)].enabled) ++enabled_rank;
            }
            for (int r = 0; r < vis && (g_menu.vfs_mods_scroll + r) < total; ++r) {
                const int idx = g_menu.vfs_mods_scroll + r;
                const auto& mp = g_menu.vfs_mods_cache[static_cast<size_t>(idx)];
                if (mp.enabled) ++enabled_rank;
                const bool active_now = mp.enabled && g_menu.cfg.vfs_mods_enabled && permitted;
                const float ry = ly + 8.0f + static_cast<float>(r) * 76.0f;
                const uint32_t strip_c = active_now ? kOlOk : (mp.enabled ? kColTitleOrange : kOlMuted);

                d.rect(gx + 10.0f, ry, gw - 20.0f, 68.0f, mp.enabled ? 0x111E2AEAu : 0x0B131CE8u);
                d.border(gx + 10.0f, ry, gw - 20.0f, 68.0f, 1.0f, mp.enabled ? 0x3D6480FFu : 0x243848FFu);
                d.rect(gx + 11.0f, ry + 1.0f, 4.0f, 66.0f, strip_c);

                std::string t_ln = mp.enabled ? ("#" + std::to_string(enabled_rank) + "  " + mp.display_name)
                                              : mp.display_name;
                if (active_now) t_ln += "   [MOUNTED NEXT LAUNCH]";
                else if (mp.enabled && !permitted) t_ln += "   [LOCKED ONLINE]";
                else if (mp.enabled) t_ln += "   [ENABLED]";
                d.text(gx + 22.0f, ry + 6.0f, 0.86f, active_now ? kOlOk : 0xF4FAFFFFu, t_ln.c_str(), gw - 290.0f);

                std::string meta_ln = "Folder: mods/" + mp.id + "   |   Asset files: " + std::to_string(mp.file_count);
                if (mp.has_regulation) meta_ln += "   |   Overrides Regulation / Params";
                d.text(gx + 22.0f, ry + 28.0f, 0.72f, mp.has_regulation ? kColTitleOrange : kColCyanSoft,
                       meta_ln.c_str(), gw - 290.0f);
                d.text(gx + 22.0f, ry + 47.0f, 0.70f, kOlMuted,
                       "Read-only USRDIR overlay (symlinks, savedata & executables blocked).", gw - 290.0f);

                if (mp.enabled) {
                    d.acv_button(gx + gw - 266.0f, ry + 15.0f, 52.0f, 38.0f, "UP",
                                 ACT_MOVE_VFS_MOD_PACK_UP, idx, 0, 0.74f, 12 + r);
                    d.acv_button(gx + gw - 208.0f, ry + 15.0f, 52.0f, 38.0f, "DN",
                                 ACT_MOVE_VFS_MOD_PACK_DOWN, idx, 0, 0.74f, 12 + r);
                }
                d.acv_button(gx + gw - 148.0f, ry + 15.0f, 130.0f, 38.0f,
                             mp.enabled ? "DISABLE" : "ENABLE",
                             ACT_TOGGLE_VFS_MOD_PACK, idx, mp.enabled ? 0 : 1, 0.80f, 12 + r);
            }
        }

        d.text(gx, ly + lh + 6.0f, 0.74f, kOlMuted,
               "OVERED guarantee: switching to OVERED or Public Relay unmounts all local mods and enforces server regulations.",
               gw);

        const float fy = my + mh - 50.0f;
        d.acv_button(gx,          fy, 78.0f,  36.0f, "PREV", ACT_VFS_MODS_SCROLL, -vis, 0, 0.78f, 20);
        d.acv_button(gx + 84.0f,  fy, 78.0f,  36.0f, "NEXT", ACT_VFS_MODS_SCROLL, +vis, 0, 0.78f, 20);
        d.acv_button(gx + 172.0f, fy, 196.0f, 36.0f, "RESCAN MODS", ACT_RESCAN_VFS_MODS, 0, 0, 0.78f, 20);
        d.acv_button(gx + 378.0f, fy, 224.0f, 36.0f, "OPEN MODS FOLDER", ACT_OPEN_FOLDER, 4, 1, 0.78f, 20);
        d.acv_button(gx + gw - 128.0f, fy, 128.0f, 36.0f, "CLOSE", ACT_MODAL_CANCEL, 0, 0, 0.84f, 20);
        return;
    }
    if (g_menu.modal == ModalKind::Maintenance)
    {
        if (!g_menu.cached_paths_valid) {
            g_menu.cached_paths = acv::resolve_active_paths(g_menu.cfg);
            g_menu.cached_paths_valid = true;
            g_menu.maint_health_valid = false;
        }
        const auto& paths = g_menu.cached_paths;
        if (!g_menu.maint_health_valid) {
            g_menu.maint_health = acv::maint::inspect_hub_health(paths.data_dir);
            g_menu.maint_health_valid = true;
        }
        const auto& hrep = g_menu.maint_health;
        const auto dspace = acv::maint::query_disk_space(paths.data_dir);
        const auto sc_stat = acv::maint::query_desktop_shortcut_status();
        const auto rb_info = acv::maint::query_rollback_available(paths.data_dir, current_app_binary_path_u8());
        const uint64_t now = now_steady_ms();

        const float mw = 960.0f, mh = 592.0f;
        const float mx = (1280.0f - mw) * 0.5f;
        const float my = (720.0f - mh) * 0.5f;
        d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
        d.grad(mx, my, mw, mh, 0x131E2AF8u, 0x070B11FAu);
        d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColCyan);
        d.acv_section_header(mx + 20.0f, my + 14.0f, mw - 40.0f, 32.0f,
                             "MAINTENANCE, VERIFY, RECOVERY, SHORTCUTS & UNINSTALL",
                             kColTitleOrange, 0.90f);

        const float gx = mx + 20.0f, gw = mw - 40.0f;
        const float col_w = (gw - 16.0f) * 0.5f;
        const float lx = gx, rx = gx + col_w + 16.0f;
        const float top = my + 54.0f;

        /* Top strip: Active Install / Data Folder + Free Space */
        d.rect(gx, top, gw, 48.0f, 0x0A141EE8u);
        d.border(gx, top, gw, 48.0f, 1.0f, 0x35546AFFu);
        d.rect(gx + 1.0f, top + 1.0f, 4.0f, 46.0f, kColCyan);
        std::string mode_lbl = "ACTIVE INSTALL FOLDER  [" + paths.portable_mode + "]";
        if (dspace.ok) {
            mode_lbl += "   |   " + acv::maint::format_bytes_human(dspace.available_bytes) + " FREE";
        }
        d.text(gx + 14.0f, top + 5.0f,  0.74f, kColCyanSoft, mode_lbl.c_str(), gw - 28.0f);
        d.text(gx + 14.0f, top + 24.0f, 0.78f, kColText,     paths.data_dir.c_str(), gw - 28.0f);

        /* Left column: Install, Verify, Caches, Settings, Shortcuts, Rollback & Support */
        const float cy = top + 58.0f, ch = 392.0f;
        d.acv_bracket_group(lx, cy, col_w, ch);
        d.acv_section_header(lx + 10.0f, cy + 6.0f, col_w - 20.0f, 22.0f, "INSTALL, CACHE, SETTINGS & RECOVERY", kColCyan, 0.78f);
        const float bx = lx + 12.0f, bw = col_w - 24.0f;
        const float half_w = (bw - 8.0f) * 0.5f;
        const bool has_custom = !acv::maint::read_custom_data_dir_override().empty();

        if (has_custom) {
            d.acv_button(bx, cy + 34.0f, half_w + 26.0f, 32.0f, "MOVE INSTALL FOLDER...", ACT_MAINT_MOVE_DATA_DIR, 0, 0, 0.76f, 10);
            d.acv_button(bx + half_w + 34.0f, cy + 34.0f, half_w - 26.0f, 32.0f, "RESET PATH", ACT_MAINT_RESET_DATA_DIR, 0, 0, 0.74f, 10);
        } else {
            d.acv_button(bx, cy + 34.0f, bw, 32.0f, "MOVE / CHANGE INSTALL FOLDER...", ACT_MAINT_MOVE_DATA_DIR, 0, 0, 0.78f, 10);
        }
        d.acv_button(bx, cy + 72.0f, half_w, 32.0f, "INSPECT HEALTH", ACT_MAINT_VERIFY_INSTALL, 0, 0, 0.74f, 11);
        d.acv_button(bx + half_w + 8.0f, cy + 72.0f, half_w, 32.0f, "VERIFY & REPAIR", ACT_MAINT_VERIFY_REPAIR, 0, 1, 0.76f, 11);

        d.acv_button(bx, cy + 110.0f, half_w, 32.0f, "CLEAR SHADER CACHE", ACT_MAINT_CLEAR_SHADER_CACHE, 0, 0, 0.74f, 12);
        d.acv_button(bx + half_w + 8.0f, cy + 110.0f, half_w, 32.0f, "RECLAIM SCRATCH", ACT_MAINT_RECLAIM_SCRATCH, 0, 0, 0.74f, 12);

        d.acv_button(bx, cy + 148.0f, half_w, 32.0f, "EXPORT SETTINGS .INI", ACT_MAINT_EXPORT_SETTINGS, 0, 0, 0.74f, 13);
        d.acv_button(bx + half_w + 8.0f, cy + 148.0f, half_w, 32.0f, "IMPORT SETTINGS .INI", ACT_MAINT_IMPORT_SETTINGS, 0, 0, 0.74f, 13);

        const char* sc_lbl = sc_stat.menu_shortcut_present ? "UPDATE OS SHORTCUT" : "CREATE OS SHORTCUT";
        d.acv_button(bx, cy + 186.0f, half_w, 32.0f, sc_lbl, ACT_MAINT_INSTALL_SHORTCUTS, 0, 0, 0.74f, 14);
        d.acv_button(bx + half_w + 8.0f, cy + 186.0f, half_w, 32.0f, "REMOVE SHORTCUTS", ACT_MAINT_REMOVE_SHORTCUTS, 0, 0, 0.74f, 14);

        d.acv_button(bx, cy + 224.0f, half_w, 32.0f,
                     now <= g_menu.confirm_reset_all_until_ms ? "CONFIRM RESET ALL?" : "RESET ALL SETTINGS",
                     ACT_MAINT_RESET_ALL_SETTINGS, 0, 2, 0.74f, 15);
        d.acv_button(bx + half_w + 8.0f, cy + 224.0f, half_w, 32.0f,
                     now <= g_menu.confirm_clean_rebuild_until_ms ? "CONFIRM REBUILD?" : "FORCE CLEAN REBUILD",
                     ACT_MAINT_CLEAN_REBUILD, 0, 2, 0.74f, 15);

        if (rb_info.available) {
            const std::string rbl = (now <= g_menu.confirm_rollback_until_ms)
                ? "CONFIRM ROLLBACK TO PREVIOUS BUILD?"
                : ("ROLLBACK UPDATE: " + rb_info.label);
            d.acv_button(bx, cy + 266.0f, bw, 34.0f, rbl.c_str(), ACT_MAINT_ROLLBACK_UPDATE, 0, 2, 0.76f, 16);
        } else {
            d.rect(bx, cy + 266.0f, bw, 34.0f, 0x0A1018CCu);
            d.border(bx, cy + 266.0f, bw, 34.0f, 1.0f, 0x263848CCu);
            d.text(bx + 10.0f, cy + 276.0f, 0.74f, kOlMuted,
                   "Rollback: no previous update backup (.old) present yet.", bw - 20.0f);
        }
        d.acv_button(bx, cy + 312.0f, bw, 36.0f, "EXPORT SUPPORT BUNDLE (.ZIP)", ACT_EXPORT_SUPPORT_ZIP, 0, 1, 0.80f, 17);
        d.text(bx + 4.0f, cy + 356.0f, 0.72f, kOlMuted,
               "Safe Mode: launch with --safe-mode (or via OS shortcut action).", bw - 8.0f);

        /* Right column: Dual-Title Build, Schema & Cache Health Inspector + Safe Uninstaller */
        d.acv_bracket_group(rx, cy, col_w, ch);
        const float ux = rx + 12.0f, uw = col_w - 24.0f;
        const uint32_t hh_col = !hrep.any_installed ? kColCyanSoft : (hrep.all_installed_healthy ? kOlOk : kOlErr);
        const char* hh_lbl = !hrep.any_installed
            ? "HEALTH INSPECTOR: CLEAN HUB FOLDER"
            : (hrep.all_installed_healthy ? "HEALTH INSPECTOR: ALL TITLES HEALTHY"
                                          : "HEALTH INSPECTOR: ISSUES DETECTED");
        d.acv_section_header(rx + 10.0f, cy + 6.0f, col_w - 20.0f, 22.0f, hh_lbl, hh_col, 0.76f);
        for (int ti = 0; ti < overed::kTitleCount; ++ti) {
            const auto& tr = hrep.titles[ti];
            const float ty = cy + 32.0f + static_cast<float>(ti) * 68.0f;
            const uint32_t tcol = !tr.installed_or_partial ? kOlMuted : (tr.healthy ? kOlOk : kOlErr);
            d.rect(ux, ty, uw, 63.0f, 0x09131CDCu);
            d.border(ux, ty, uw, 63.0f, 1.0f, 0x2C475BFFu);
            d.rect(ux + 1.0f, ty + 1.0f, 3.0f, 61.0f, tcol);
            const std::string hline = tr.short_name + " (" + tr.title_id + " v" + tr.expected_update + ")  [" + tr.status_badge + "]";
            d.text(ux + 10.0f, ty + 4.0f, 0.70f, tcol, hline.c_str(), uw - 16.0f);
            if (!tr.installed_or_partial) {
                d.text(ux + 10.0f, ty + 23.0f, 0.68f, kOlMuted, "Not installed yet -- open Setup Wizard to build.", uw - 16.0f);
                d.text(ux + 10.0f, ty + 41.0f, 0.66f, kOlDim, "PSO / Shader Cache: empty", uw - 16.0f);
            } else {
                const std::string l1 = "Module/Schema: " + tr.schema_detail + " | " + tr.firmware_detail;
                const std::string l2 = tr.disc_update_detail + " | PSO: " + tr.shader_cache_detail;
                d.text(ux + 10.0f, ty + 23.0f, 0.66f, tr.schema_ok && tr.firmware_ok ? kColText : kOlErr, l1.c_str(), uw - 16.0f);
                d.text(ux + 10.0f, ty + 41.0f, 0.66f, (tr.disc_ok && tr.update_ok && tr.shader_cache_ok) ? kOlMuted : kOlErr, l2.c_str(), uw - 16.0f);
            }
        }

        const float uy = cy + 174.0f;
        d.acv_section_header(rx + 10.0f, uy, col_w - 20.0f, 22.0f, "UNINSTALL OVEREDV DATA", kOlErr, 0.78f);
        d.acv_setting_row(ux, uy + 30.0f, uw, 32.0f, "Keep Save Profiles",
                          g_menu.maint_uninstall_keep_saves ? "YES (SAFE)" : "NO (DELETE)",
                          ACT_MAINT_TOGGLE_UNINSTALL_SAVES);
        d.acv_setting_row(ux, uy + 68.0f, uw, 32.0f, "Export Save .ZIP First",
                          g_menu.maint_uninstall_export_zip ? "ON (SAFE)" : "OFF",
                          ACT_MAINT_TOGGLE_UNINSTALL_BACKUP);
        d.text(ux + 2.0f, uy + 110.0f, 0.72f, kOlMuted,
               "After uninstalling, delete OveredV.exe / AppImage if desired.", uw - 4.0f);
        if (g_menu.maint_uninstalled) {
            d.acv_button(ux, uy + 144.0f, uw, 44.0f, "QUIT OVEREDV NOW", ACT_QUIT, 0, 1, 0.88f, 18);
        } else {
            const char* ulbl = (now <= g_menu.confirm_uninstall_until_ms)
                ? (g_menu.maint_uninstall_keep_saves ? "CONFIRM UNINSTALL (KEEP SAVES)?" : "CONFIRM UNINSTALL (DELETE SAVES)?")
                : "UNINSTALL OVEREDV DATA";
            d.acv_button(ux, uy + 144.0f, uw, 44.0f, ulbl, ACT_MAINT_UNINSTALL_RUN, 0, 2, 0.82f, 18);
        }

        /* Status readout & footer */
        const float sy = cy + ch + 8.0f;
        if (!g_menu.maint_status.empty()) {
            d.text(gx + 4.0f, sy, 0.76f, g_menu.maint_status_err ? kOlErr : kOlOk,
                   g_menu.maint_status.c_str(), gw - 8.0f);
        }
        const float fy = my + mh - 48.0f;
        d.acv_button(gx, fy, 180.0f, 34.0f, "OPEN DATA FOLDER", ACT_OPEN_FOLDER, 2, 0, 0.78f, 20);
        d.acv_button(gx + gw - 128.0f, fy, 128.0f, 34.0f, "CLOSE", ACT_MODAL_CANCEL, 0, 0, 0.84f, 20);
        return;
    }
    if (g_menu.modal == ModalKind::MotdDetail)
    {
        const auto motd = acv::server_announcement_snapshot();
        const bool is_maint = (motd.level == "maint");
        const bool is_warn  = (motd.level == "warn");
        const bool is_event = (motd.level == "event");
        const uint32_t accent = is_maint ? kOlErr : is_warn ? 0xF5B841FFu : is_event ? kOlOr : kOlCy;
        const char *tag       = is_maint ? "MAINTENANCE" : is_warn ? "ALERT" : is_event ? "EVENT" : "SERVER NOTICE";
        d.add_hit(312, 204, 656, 268, ACT_NONE, 0);
        d.grad(312, 204, 656, 268, 0x15202CF6u, 0x080D14F8u);
        d.acv_chamfer_frame(312, 204, 656, 268, 14.0f, accent);
        const std::string heading = motd.title.empty() ? std::string(tag) : (std::string(tag) + " // " + motd.title);
        d.acv_section_header(332, 220, 616, 34, heading.c_str(), accent, 1.0f);
        // Pixel-accurate UTF-8 & CJK Kinsoku-aware word-wrap across up to 4 lines (#47)
        const auto lines = acv::utf8_wrap_lines(motd.message, 0.95f, 608.0f, acv_ui_text_width);
        for (size_t li = 0; li < lines.size() && li < 4u; ++li) {
            std::string ltxt = lines[li];
            if (li == 3u && lines.size() > 4u) {
                ltxt = acv::utf8_clip_ellipsis(ltxt + "...", 0.95f, 608.0f, acv_ui_text_width);
            }
            d.text(336, 274.f + 24.f * static_cast<float>(li), .95f, kOlFg, ltxt.c_str(), 608);
        }
        if (!motd.url.empty())
            d.text(336, 378, .8f, kColCyanSoft, motd.url.c_str(), 608);
        else
            d.text(336, 378, .8f, kOlMuted, "ESC / B closes this announcement.", 608);
        if (!motd.url.empty())
        {
            d.acv_button(336, 408, 196, 40, "OPEN LINK", ACT_OPEN_MOTD_URL, 0, 1, .9f, 40);
            d.acv_button(542, 408, 196, 40, "DISMISS", ACT_DISMISS_MOTD, 0, 0, .9f, 40);
            d.acv_button(748, 408, 196, 40, "CLOSE", ACT_MODAL_CANCEL, 0, 0, .9f, 40);
        }
        else
        {
            d.acv_button(336, 408, 298, 40, "DISMISS", ACT_DISMISS_MOTD, 0, 0, .9f, 40);
            d.acv_button(646, 408, 298, 40, "CLOSE", ACT_MODAL_CANCEL, 0, 1, .9f, 40);
        }
        return;
    }
    const bool is_del = (g_menu.modal == ModalKind::DeleteConfirm ||
                         g_menu.modal == ModalKind::ResetDefaultConfirm ||
                         g_menu.modal == ModalKind::DeleteControlSchemeConfirm);
    const bool is_rebind = (g_menu.modal == ModalKind::RebindKey);
    const bool is_rebind_gp = (g_menu.modal == ModalKind::RebindGamepad);
    const bool is_pw  = (g_menu.modal == ModalKind::EditRpcnPass || g_menu.modal == ModalKind::EditRpcnNewPass);
    const bool digits_only = (g_menu.modal == ModalKind::EditServerPort || g_menu.modal == ModalKind::EditP2PPort ||
                              g_menu.modal == ModalKind::EditWorldPort);
    const bool show_vkb = (!is_del && !is_rebind && !is_rebind_gp && g_menu.modal_vkb_open);

    const float mw = (is_del || is_rebind || is_rebind_gp) ? 600.0f : 680.0f;
    const float mh =
        (is_rebind || is_rebind_gp) ? 256.0f : (is_del ? 286.0f : (show_vkb ? (digits_only ? 380.0f : 504.0f) : 238.0f));
    const float mx = (1280.0f - mw) * 0.5f;
    const float my = (720.0f - mh) * 0.5f;
    d.add_hit(mx, my, mw, mh, ACT_NONE, 0);
    d.grad(mx, my, mw, mh, 0x161E28F6u, 0x0A0E14F6u);
    d.acv_chamfer_frame(mx, my, mw, mh, 16.0f, kColCyan);

    const char* title = "INPUT";
    if (g_menu.modal == ModalKind::NewProfile)                   title = "CREATE NEW SAVE PROFILE";
    else if (g_menu.modal == ModalKind::CloneProfile)            title = "CLONE SAVE PROFILE";
    else if (g_menu.modal == ModalKind::PvpProfile)              title = "CREATE PVP-READY CLONE (99M AU + ALL PARTS)";
    else if (g_menu.modal == ModalKind::DeleteConfirm)           title = "CONFIRM PROFILE DELETION";
    else if (g_menu.modal == ModalKind::ResetDefaultConfirm)     title = "RESET DEFAULT SAVE PROFILE";
    else if (g_menu.modal == ModalKind::DeleteControlSchemeConfirm) title = "DELETE CONTROL SCHEME";
    else if (g_menu.modal == ModalKind::NewControlScheme)        title = "CREATE NEW CONTROL SCHEME";
    else if (g_menu.modal == ModalKind::NewServerBookmark)       title = "SAVE COMMUNITY SERVER BOOKMARK";
    else if (g_menu.modal == ModalKind::CloneControlScheme)      title = "CLONE CONTROL SCHEME";
    else if (g_menu.modal == ModalKind::RenameControlScheme)     title = "RENAME CONTROL SCHEME";
    else if (g_menu.modal == ModalKind::RebindKey)               title = "REBIND KB+M ACTION";
    else if (g_menu.modal == ModalKind::RebindGamepad)           title = "REBIND GAMEPAD BUTTON";
    else if (g_menu.modal == ModalKind::EditOnlineId)    title = "EDIT CALLSIGN";
    else if (g_menu.modal == ModalKind::EditServerHost)  title = "EDIT SERVER HOSTNAME / IP";
    else if (g_menu.modal == ModalKind::EditServerPort)  title = "EDIT SERVER PORT";
    else if (g_menu.modal == ModalKind::EditP2PPort)     title = "EDIT P2P UDP PORT";
    else if (g_menu.modal == ModalKind::EditWorldHost)   title = "EDIT WORLD GATE HOSTNAME / IP";
    else if (g_menu.modal == ModalKind::EditWorldPort)   title = "EDIT WORLD GATE PORT";
    else if (g_menu.modal == ModalKind::EditWorldPubkey) title = "EDIT WORLD PUBLICKEY.PEM PATH";
    else if (g_menu.modal == ModalKind::EditSecondaryDisc) title = "SET SECONDARY REGIONAL PS3 DISC FOLDER";
    else if (g_menu.modal == ModalKind::EditRpcnUser)    title = "EDIT OVERED CALLSIGN";
    else if (g_menu.modal == ModalKind::EditRpcnPass)    title = "EDIT OVERED PASSWORD";
    else if (g_menu.modal == ModalKind::EditRpcnNewPass) title = "SET NEW RECOVERY PASSWORD";
    else if (g_menu.modal == ModalKind::EditRpcnEmail)   title = "EDIT ACCOUNT EMAIL";
    else if (g_menu.modal == ModalKind::EditRpcnToken)   title = "EDIT VERIFICATION / RESET CODE";
    else if (g_menu.modal == ModalKind::AddFriend)       title = "ADD FRIEND BY CALLSIGN";

    d.grad(mx + 22, my + 16, mw - 44, 34, 0x1E3D58EEu, 0x0D1E2EEEu);
    d.border(mx + 22, my + 16, mw - 44, 34, 1.0f, 0x62B8DCAAu);
    d.text(mx + 36, my + 24, 1.12f, kColTitleOrange, title, mw - 72.0f);

    if (is_rebind) {
        const char* act_lbl = (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount)
            ? acv::kRemapActions[g_menu.rebind_action_idx].label : "Action";
        std::string l1 = std::string("Press any key, mouse button, or scroll wheel for: ") + act_lbl;
        d.text(mx + 28, my + 78, 0.94f, kColText, l1.c_str(), mw - 56.0f);
        d.text(mx + 28, my + 112, 0.88f, kColCyanSoft,
               "Esc, F1, F2, and F12 stay reserved for Overlay, Mouse-Look, and Screenshots.", mw - 56.0f);
        if (!g_menu.modal_err.empty()) {
            d.text(mx + 28, my + 144, 0.88f, kColDangerHover, g_menu.modal_err.c_str(), mw - 56.0f);
        }
        d.acv_button(mx + 28,  my + 186, 260, 46, "CANCEL (ESC)",     ACT_MODAL_CANCEL, 0, 0, 0.96f, 20);
        d.acv_button(mx + 312, my + 186, 260, 46, "BIND LMB (MOUSE1)", ACT_MODAL_OK,     0, 1, 0.94f, 20);
    } else if (is_rebind_gp) {
        const char* act_lbl = (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kGamepadActionCount)
            ? acv::kGamepadActions[g_menu.rebind_action_idx].label : "Button";
        std::string l1 = std::string("Press any physical gamepad button / trigger for: ") + act_lbl;
        d.text(mx + 28, my + 78, 0.94f, kColText, l1.c_str(), mw - 56.0f);
        d.text(mx + 28, my + 112, 0.88f, kColCyanSoft,
               "Press ESC (or Start+Select on gamepad) to cancel. Changes apply live.", mw - 56.0f);
        if (!g_menu.modal_err.empty()) {
            d.text(mx + 28, my + 144, 0.88f, kColDangerHover, g_menu.modal_err.c_str(), mw - 56.0f);
        }
        d.acv_button(mx + 28,  my + 186, 260, 46, "CANCEL (ESC)",  ACT_MODAL_CANCEL, 0, 0, 0.96f, 20);
        d.acv_button(mx + 312, my + 186, 260, 46, "RESET DEFAULT", ACT_MODAL_OK,     0, 1, 0.94f, 20);
    } else if (is_del) {
        const bool is_scheme_del = (g_menu.modal == ModalKind::DeleteControlSchemeConfirm);
        const bool is_default_reset = (g_menu.modal == ModalKind::ResetDefaultConfirm);
        bool target_is_world = false;
        std::string target_badge;
        if (!is_scheme_del && !is_default_reset) {
            for (const auto& p : g_menu.cfg.profiles) {
                if (p.id == g_menu.modal_target_id) {
                    target_is_world = (p.world_synced || p.gprog_world_bound);
                    target_badge = acv::format_profile_save_badge(p);
                    break;
                }
            }
        }
        std::string q = is_scheme_del
            ? ("Permanently delete custom control scheme '" + acv::active_control_scheme_const(g_menu.cfg).name + "'?")
            : is_default_reset
            ? std::string("Clear all save data & World binding from the Default profile?")
            : target_is_world
            ? ("WARNING: WORLD SLOT '" + g_menu.modal_target_id + "'" +
               (target_badge.empty() ? "" : (" (" + target_badge + ")")) + " - move to trash?")
            : ("Move profile '" + g_menu.modal_target_id + "' to recoverable trash?");
        const char* sub = is_scheme_del
            ? "Built-in presets remain untouched. Active scheme will return to ACV Classic."
            : is_default_reset
            ? "A full safety backup will be copied into backups/ before clearing Default."
            : target_is_world
            ? "Moves local save/emblems to profiles/.trash/ (recoverable). Server Au/parts stay on server."
            : "Local files move to gamedata/profiles/.trash/ so they can still be recovered.";
        d.text(mx + 28, my + 82, 1.0f, target_is_world ? kColDangerHover : kColText, q.c_str(), mw - 56.0f);
        d.text(mx + 28, my + 114, 0.90f, kColTextDim, sub, mw - 56.0f);
        if (!g_menu.modal_err.empty()) {
            d.text(mx + 28, my + 156, 0.88f, kColDangerHover, g_menu.modal_err.c_str(), mw - 56.0f);
        }
        const char* ok_lbl = is_default_reset
            ? "BACKUP & RESET"
            : is_scheme_del
            ? "DELETE"
            : target_is_world
            ? (g_menu.delete_world_armed ? "CONFIRM MOVE TO TRASH" : "ARM MOVE TO TRASH")
            : "MOVE TO TRASH";
        /* Register CANCEL first so default focus lands on the safe choice! */
        d.acv_button(mx + 28,  my + 210, 260, 48, "CANCEL", ACT_MODAL_CANCEL, 0, 0, 1.0f, 20);
        d.acv_button(mx + 312, my + 210, 260, 48, ok_lbl, ACT_MODAL_OK, 0, 2, 0.94f, 20);
    } else {
        const char* hint = show_vkb
            ? (g_menu.modal_untouched
                ? "Type, use keys below, or PASTE (replaces current value)  |  Enter/Start: Confirm  |  Esc/B: Cancel"
                : "Type, use keys below, or Ctrl+V / PASTE  |  Enter/Start: Confirm  |  Esc/B: Cancel")
            : (g_menu.modal_untouched
                ? "Type or Ctrl+V / PASTE (replaces current value)  |  Enter: Confirm  |  Esc: Cancel"
                : "Type or Ctrl+V / PASTE  |  Enter: Confirm  |  Esc: Cancel");
        d.text(mx + 24, my + 60, 0.84f, kColTextDim, hint, mw - 48.0f);

        const float box_w = is_pw ? (mw - 144.0f) : (mw - 48.0f);
        d.rect(mx + 24, my + 82, box_w, 44, kColInsetBg);
        d.border(mx + 24, my + 82, box_w, 44, 1.5f, g_menu.modal_untouched ? kColAccent : kColCyan);
        std::string raw = (is_pw && !g_menu.modal_show_pass)
            ? std::string(g_menu.modal_input.size(), '*')
            : g_menu.modal_input;
        std::string disp = acv::utf8_tail_fit_ellipsis(raw + "_", 1.0f, box_w - 28.0f, acv_ui_text_width);
        d.raw_text(mx + 36, my + 96, 1.0f, kColText, disp.c_str(), box_w - 24.0f);
        if (is_pw) {
            d.acv_button(mx + 24 + box_w + 8.0f, my + 82, 88.0f, 44.0f,
                         g_menu.modal_show_pass ? "HIDE" : "SHOW",
                         ACT_MODAL_TOGGLE_MASK, 0, 0, 0.88f, 22);
        }

        if (!g_menu.modal_err.empty()) {
            d.text(mx + 24, my + 134, 0.88f, kColDangerHover, g_menu.modal_err.c_str(), mw - 48.0f);
        }

        if (show_vkb) {
            /* Gamepad & Mouse virtual key grid (toggleable via Controls -> On-Screen Keyboard or KEYS button) */
            draw_virtual_keyboard_grid(d, mx + 24.0f, my + 162.0f, mw - 48.0f,
                                       ACT_MODAL_KEY, ACT_MODAL_BACKSPACE, ACT_MODAL_SHIFT, digits_only);
        }

        const float by = my + mh - 62.0f;
        d.acv_button(mx + 24,  by, 156, 44, "CONFIRM", ACT_MODAL_OK,         0, 1, 0.94f, 20);
        d.acv_button(mx + 188, by, 108, 44, "PASTE",   ACT_MODAL_PASTE,      0, 0, 0.90f, 20);
        d.acv_button(mx + 304, by, 102, 44, "CLEAR",   ACT_MODAL_CLEAR,      0, 0, 0.90f, 20);
        d.acv_button(mx + 414, by, 122, 44, show_vkb ? "HIDE KEYS" : "KEYS",
                     ACT_MODAL_TOGGLE_VKB, 0, 0, 0.88f, 20);
        d.acv_button(mx + 544, by, 112, 44, "CANCEL",  ACT_MODAL_CANCEL,     0, 0, 0.90f, 20);
    }
}

void draw_ingame_online_page_locked(const DrawCtx& d, float px, float top_y, float grp_h)
{
    acv::social_mark_notifications_read();
    const auto snap = acv::social_get_snapshot();
    g_menu.social_invites_cache = snap.invites;
    g_menu.social_friend_reqs_cache = snap.friend_requests;
    g_menu.social_room_members = snap.room.members;

    const float col_w = 544.0f;
    const float lx = px + 16.0f;
    const float rx = px + 16.0f + col_w + 16.0f;

    /* ---- Left Column: FRIENDS, RECENT PILOTS & INCOMING INVITES ---- */
    d.acv_bracket_group(lx, top_y, col_w, grp_h);
    d.acv_section_header(lx + 10, top_y + 6, col_w - 20, 22,
                         g_menu.social_invite_mode ? "INVITE FRIEND TO ACTIVE ROOM" : "FRIENDS, RECENT PILOTS & INVITES",
                         kColTitleOrange, 0.82f);

    char ftab[32], rtab[32];
    std::snprintf(ftab, sizeof(ftab), "FRIENDS (%zu)", snap.friends.size());
    std::snprintf(rtab, sizeof(rtab), "RECENT (%zu)", snap.recent.size());
    d.acv_button(lx + 12,  top_y + 34, 162, 28, ftab, ACT_SOCIAL_SUBTAB, 0, g_menu.social_subtab == 0 ? 1 : 0, 0.84f);
    d.acv_button(lx + 182, top_y + 34, 162, 28, rtab, ACT_SOCIAL_SUBTAB, 1, g_menu.social_subtab == 1 ? 1 : 0, 0.84f);
    d.acv_button(lx + 352, top_y + 34, 180, 28, "+ ADD FRIEND", ACT_SOCIAL_ADD_FRIEND, 0, 1, 0.84f);

    float list_y = top_y + 70.0f;
    int max_rows = 5;

    /* Incoming invite banner (if any pending; JOIN triggers native ACV invite flow ONLY on click) */
    if (!snap.invites.empty()) {
        const auto& inv = snap.invites[0];
        d.grad(lx + 12, list_y, col_w - 24, 44, 0x3D2E14EEu, 0x1D160BEEu);
        d.border(lx + 12, list_y, col_w - 24, 44, 1.2f, kColTitleOrange);
        char iline[128];
        if (snap.invites.size() > 1) {
            std::snprintf(iline, sizeof(iline), "INVITE: %s (#%llu, %u/%u) +%zu",
                          inv.from_name.c_str(), static_cast<unsigned long long>(inv.room_id),
                          static_cast<unsigned>(inv.cur_players), static_cast<unsigned>(inv.max_players),
                          snap.invites.size() - 1u);
        } else {
            std::snprintf(iline, sizeof(iline), "INVITE: %s -> Room #%llu (%u/%u)",
                          inv.from_name.c_str(), static_cast<unsigned long long>(inv.room_id),
                          static_cast<unsigned>(inv.cur_players), static_cast<unsigned>(inv.max_players));
        }
        d.text(lx + 20, list_y + 6, 0.88f, kColTitleOrange, iline, 280.0f);
        d.text(lx + 20, list_y + 24, 0.82f, kColTextDim,
               "Click JOIN to enter room directly", 280.0f);
        d.acv_button(lx + 312, list_y + 8, 70, 28, "JOIN", ACT_SOCIAL_JOIN_INVITE, 0, 1, 0.84f);
        d.acv_button(lx + 388, list_y + 8, 62, 28, "CARD", ACT_SOCIAL_VIEW_INVITE, 0, 0, 0.82f);
        d.acv_button(lx + 456, list_y + 8, 58, 28, "HIDE", ACT_SOCIAL_DISMISS_INVITE, 0, 2, 0.82f);
        list_y += 50.0f;
        max_rows -= 1;
    }

    /* Incoming RPCN friend request banner (OveredV <-> RPCS3 mutual friends) */
    if (!snap.friend_requests.empty()) {
        const std::string& req_pilot = snap.friend_requests[0];
        d.grad(lx + 12, list_y, col_w - 24, 42, 0x163846EEu, 0x0B1E28EEu);
        d.border(lx + 12, list_y, col_w - 24, 42, 1.2f, kColCyan);
        char fline[128];
        if (snap.friend_requests.size() > 1) {
            std::snprintf(fline, sizeof(fline), "FRIEND REQUEST: %s (+%zu more)",
                          req_pilot.c_str(), snap.friend_requests.size() - 1u);
        } else {
            std::snprintf(fline, sizeof(fline), "FRIEND REQUEST: %s", req_pilot.c_str());
        }
        d.text(lx + 22, list_y + 6, 0.86f, kColCyan, fline, 326.0f);
        d.text(lx + 22, list_y + 23, 0.78f, kColTextDim,
               "OveredLink RPCN friend request (OveredV / RPCS3)", 326.0f);
        d.acv_button(lx + 356, list_y + 7, 80, 28, "ACCEPT", ACT_SOCIAL_ACCEPT_FRIEND_REQ, 0, 1, 0.80f);
        d.acv_button(lx + 442, list_y + 7, 72, 28, "DENY",   ACT_SOCIAL_DECLINE_FRIEND_REQ, 0, 2, 0.80f);
        list_y += 48.0f;
        max_rows -= 1;
    }

    const auto& src_list = (g_menu.social_subtab == 0) ? snap.friends : snap.recent;
    g_menu.social_visible_list.clear();
    for (const auto& p : src_list) g_menu.social_visible_list.push_back(p.online_id);

    const int total = static_cast<int>(src_list.size());
    const int max_scroll = std::max(0, total - max_rows);
    if (g_menu.nav.pad_focus_active()) {
        for (int idx = 0; idx < total; ++idx) {
            if (g_menu.nav.is_focused(ACT_SOCIAL_SELECT_PILOT, idx, acv::kNavZoneContent)) {
                if (idx < g_menu.social_scroll) g_menu.social_scroll = idx;
                else if (idx >= g_menu.social_scroll + max_rows) g_menu.social_scroll = idx - max_rows + 1;
                break;
            }
        }
    }
    g_menu.social_scroll = std::clamp(g_menu.social_scroll, 0, max_scroll);

    const bool can_invite_now = snap.psnr_connected && (snap.room.in_room || g_menu.social_invite_room_id != 0);

    if (src_list.empty()) {
        d.rect(lx + 12, list_y + 6, col_w - 24, 96, kColInsetBg);
        d.border(lx + 12, list_y + 6, col_w - 24, 96, 1.0f, 0x2F3B48FFu);
        d.text(lx + 26, list_y + 24, 0.92f, kColCyanSoft,
               g_menu.social_subtab == 0 ? "No friends saved yet." : "No recent pilots met yet.", col_w - 52);
        d.text(lx + 26, list_y + 50, 0.84f, kColTextDim,
               g_menu.social_subtab == 0
                   ? "Click + ADD FRIEND above or select a pilot in a lobby to add them."
                   : "Pilots you meet in Free Battle lobbies appear here automatically.",
               col_w - 52);
    } else {
        const float row_h = 46.0f;
        const float row_step = 50.0f;
        for (int idx = 0; idx < total; ++idx) {
            const bool visible = (idx >= g_menu.social_scroll && idx < g_menu.social_scroll + max_rows);
            if (!visible) {
                if (!d.suppress_focus && d.focus_items) {
                    const float off_y = (idx < g_menu.social_scroll)
                        ? (list_y - 4.0f)
                        : (list_y + static_cast<float>(max_rows) * row_step + 4.0f);
                    d.focus_items->push_back(acv::MenuFocusItem{
                        lx + 12, off_y, col_w - 24, 0.25f, ACT_SOCIAL_SELECT_PILOT, idx, 0, false,
                        d.focus_zone, false });
                }
                continue;
            }
            const int i = idx - g_menu.social_scroll;
            const auto& p = src_list[static_cast<size_t>(idx)];
            const float ry = list_y + static_cast<float>(i) * row_step;
            const bool selected = (!g_menu.social_focus_pilot.empty() &&
                                   g_menu.social_focus_pilot == p.online_id);
            const bool show_inv = can_invite_now && (p.status != acv::PilotPresenceStatus::Offline);
            const float main_w = show_inv ? (col_w - 122.0f) : (col_w - 24.0f);

            bool pad_f = false;
            const bool hov = d.add_focus_hit(lx + 12, ry, main_w, row_h, ACT_SOCIAL_SELECT_PILOT, idx,
                                             0, false, &pad_f, selected);
            d.acv_gloss_bar(lx + 12, ry, main_w, row_h, selected, hov, true);
            if (pad_f) d.draw_focus_frame(lx + 12, ry, main_w, row_h);

            uint32_t dot_col = 0x8FA4B8FFu;
            char st_txt[64] = "OFFLINE";
            if (p.status == acv::PilotPresenceStatus::InMatch) {
                dot_col = kColTitleOrange;
                std::snprintf(st_txt, sizeof(st_txt), "SORTIE  |  Lobby #%llu (%u/%u)",
                              static_cast<unsigned long long>(p.room_id),
                              static_cast<unsigned>(p.cur_players), static_cast<unsigned>(p.max_players));
            } else if (p.status == acv::PilotPresenceStatus::InRoom) {
                dot_col = kColCyan;
                std::snprintf(st_txt, sizeof(st_txt), "LOBBY #%llu (%u/%u)",
                              static_cast<unsigned long long>(p.room_id),
                              static_cast<unsigned>(p.cur_players), static_cast<unsigned>(p.max_players));
            } else if (p.status == acv::PilotPresenceStatus::Online) {
                dot_col = 0x4CE88CFFu;
                std::snprintf(st_txt, sizeof(st_txt), "ONLINE");
            }
            d.rect(lx + 24, ry + 17, 10, 10, dot_col);
            d.text(lx + 42, ry + 7, 0.94f, (selected || hov) ? 0xFFFFFFFFu : kColText, p.online_id.c_str(), main_w - 42);
            d.text(lx + 42, ry + 26, 0.84f, dot_col, st_txt, main_w - 42);

            if (show_inv) {
                d.acv_button(lx + 12 + main_w + 8, ry + 6, 90, 34, "INVITE", ACT_SOCIAL_INVITE_ROW, idx, 1, 0.86f);
            }
        }
        if (max_scroll > 0) {
            const float sy = top_y + grp_h - 32.0f;
            d.acv_button(lx + 12,  sy, 90, 24, "^ UP",   ACT_SOCIAL_SCROLL, -1, 0, 0.78f);
            d.acv_button(lx + 108, sy, 90, 24, "v DOWN", ACT_SOCIAL_SCROLL, +1, 0, 0.78f);
            char sc[48];
            std::snprintf(sc, sizeof(sc), "Showing %d-%d of %d",
                          g_menu.social_scroll + 1, std::min(total, g_menu.social_scroll + max_rows), total);
            d.text(lx + 210, sy + 5, 0.80f, kColTextDim, sc, 300.0f);
        }
    }

    /* ---- Right Column Top: Compact PILOT PROFILE CARD or ACTIVE ROOM HUB (188px) ---- */
    const float card_h = 188.0f;
    d.acv_bracket_group(rx, top_y, col_w, card_h);
    if (!g_menu.social_focus_pilot.empty()) {
        const std::string& pid = g_menu.social_focus_pilot;
        const auto pinfo = acv::social_lookup_pilot(pid);
        const bool is_fr = acv::social_is_friend(pid);
        const bool is_bl = acv::social_is_blocked(pid);

        d.acv_section_header(rx + 10, top_y + 6, col_w - 20, 22, "PILOT PROFILE", kColSeafoam, 0.80f);
        d.rect(rx + 14, top_y + 32, col_w - 28, 72, kColInsetBg);
        d.border(rx + 14, top_y + 32, col_w - 28, 72, 1.0f, kColSeafoam);

        d.raw_text(rx + 26, top_y + 38, 1.08f, 0xFFFFFFFFu, pid.c_str(), 320.0f);
        if (is_fr) d.text(rx + col_w - 118, top_y + 41, 0.78f, 0x4CE88CFFu, "[FRIEND]", 96.0f);
        else if (is_bl) d.text(rx + col_w - 126, top_y + 41, 0.78f, kColDangerHover, "[BLOCKED]", 104.0f);

        uint32_t scol = kColTextDim;
        char sline[96] = "Status: Offline (or on another server)";
        if (pinfo.status == acv::PilotPresenceStatus::InMatch) {
            scol = kColTitleOrange;
            std::snprintf(sline, sizeof(sline), "Status: IN MATCH  (Room #%llu, %u/%u pilots)",
                          static_cast<unsigned long long>(pinfo.room_id),
                          static_cast<unsigned>(pinfo.cur_players), static_cast<unsigned>(pinfo.max_players));
        } else if (pinfo.status == acv::PilotPresenceStatus::InRoom) {
            scol = kColSeafoam;
            std::snprintf(sline, sizeof(sline), "Status: IN LOBBY  (Room #%llu, %u/%u pilots)",
                          static_cast<unsigned long long>(pinfo.room_id),
                          static_cast<unsigned>(pinfo.cur_players), static_cast<unsigned>(pinfo.max_players));
        } else if (pinfo.status == acv::PilotPresenceStatus::Online) {
            scol = 0x4CE88CFFu;
            const auto ep_p = acv::active_server_endpoint(g_menu.cfg);
            std::snprintf(sline, sizeof(sline), "Status: ONLINE on %s",
                          ep_p.host.empty() ? "v.overed.link" : ep_p.host.c_str());
        }
        d.text(rx + 26, top_y + 62, 0.80f, scol, sline, col_w - 52);
        const auto ep_card = acv::active_server_endpoint(g_menu.cfg);
        d.text(rx + 26, top_y + 82, 0.72f, kColTextDim,
               (ep_card.protocol == acv::ServerProtocol::Rpcn)
                   ? "Connected via OveredLink RPCN (RPCS3 crossplay)"
                   : "Peer IP protected by forced relay (198.18.x.x)",
               col_w - 52);

        d.acv_button(rx + 14,  top_y + 111, 250, 32, is_fr ? "REMOVE FRIEND" : "+ ADD FRIEND",
                     ACT_SOCIAL_CARD_TOGGLE_FRIEND, 0, is_fr ? 0 : 1, 0.80f);
        d.acv_button(rx + 272, top_y + 111, 258, 32, "INVITE TO LOBBY",
                     ACT_SOCIAL_CARD_INVITE, 0, can_invite_now ? 1 : 3, 0.80f);
        d.acv_button(rx + 14,  top_y + 149, 250, 32, is_bl ? "UNBLOCK PILOT" : "BLOCK PILOT",
                     ACT_SOCIAL_CARD_TOGGLE_BLOCK, 0, is_bl ? 0 : 2, 0.80f);
        d.acv_button(rx + 272, top_y + 149, 258, 32,
                     (acv::social_has_active_gui() && !g_menu.social_invite_mode) ? "CLOSE PROFILE -> GAME" : "BACK TO ROOM HUB",
                     ACT_SOCIAL_CARD_CLOSE, 0, 0, 0.78f);
    } else {
        d.acv_section_header(rx + 10, top_y + 6, col_w - 20, 22, "ACTIVE ONLINE SESSION & ROOM HUB", kColSeafoam, 0.80f);
        d.rect(rx + 14, top_y + 32, col_w - 28, 108, kColInsetBg);
        d.border(rx + 14, top_y + 32, col_w - 28, 108, 1.0f, 0x324656FFu);

        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        const std::string self_id = snap.self_online_id.empty() ? effective_pilot_name(g_menu.cfg) : snap.self_online_id;
        char srv_line[160];
        char rpcn_err_buf[128] = {0};
        if (ep.protocol == acv::ServerProtocol::Rpcn) {
            np_rpcn_last_error(rpcn_err_buf, sizeof(rpcn_err_buf));
        }
        uint32_t srv_col = snap.psnr_connected ? 0x4CE88CFFu : kColTextDim;
        const bool world_on = acv::world_is_enabled();
        np_rpcn_net_status net_st{};
        net_st.rtt_ms = -1;
        if (ep.protocol == acv::ServerProtocol::Rpcn) np_rpcn_get_net_status(&net_st);
        if (snap.psnr_connected) {
            char ping[24] = {0};
            if (net_st.rtt_ms >= 0) std::snprintf(ping, sizeof(ping), "  PING %d ms", net_st.rtt_ms);
            std::snprintf(srv_line, sizeof(srv_line), "ONLINE [%s%s]: %s @ %s:%d (%s)%s",
                          ep.mode_tag.c_str(), world_on ? "+WORLD" : "",
                          self_id.c_str(), ep.host.c_str(), ep.port,
                          ep.protocol == acv::ServerProtocol::Rpcn ? "Own RPCN" : "Forced Relay", ping);
        } else if (net_st.reconnecting) {
            srv_col = kColTitleOrange;
            std::snprintf(srv_line, sizeof(srv_line), "CONNECTION LOST [%s]: reconnecting to %s (attempt %d)...",
                          ep.mode_tag.c_str(), ep.host.c_str(),
                          net_st.reconnect_attempts > 0 ? net_st.reconnect_attempts : 1);
        } else if (ep.mode == acv::NetMode::Offline) {
            std::snprintf(srv_line, sizeof(srv_line), "OFFLINE MODE  (Switch to OVERED or INDEPENDENT in Workshop)");
        } else if (rpcn_err_buf[0]) {
            srv_col = kColDangerHover;
            std::snprintf(srv_line, sizeof(srv_line), "RPCN ERROR [%s]: %s", ep.mode_tag.c_str(), rpcn_err_buf);
        } else {
            std::snprintf(srv_line, sizeof(srv_line), "STANDBY [%s%s]: %s:%d (%s)",
                          ep.mode_tag.c_str(), world_on ? "+WORLD" : "", ep.host.c_str(), ep.port,
                          ep.protocol == acv::ServerProtocol::Rpcn ? "Own RPCN" : "PSNR");
        }
        d.text(rx + 24, top_y + 39, 0.80f, srv_col, srv_line, col_w - 48);

        if (snap.room.in_room) {
            const bool in_match = ((snap.room.flags & 0x40000001u) != 0);
            char rline[128];
            std::snprintf(rline, sizeof(rline), "ACTIVE ROOM #%llu  |  %zu / %u Pilots  |  %s",
                          static_cast<unsigned long long>(snap.room.room_id),
                          snap.room.members.size(), static_cast<unsigned>(snap.room.max_members),
                          in_match ? "IN SORTIE" : "LOBBY");
            d.text(rx + 24, top_y + 62, 0.82f, in_match ? kColTitleOrange : kColSeafoam, rline, col_w - 48);
            float cx = rx + 24.0f;
            float cy = top_y + 84.0f;
            const size_t show_n = (snap.room.members.size() > 6) ? 5u : snap.room.members.size();
            for (size_t i = 0; i < show_n; i++) {
                const float chip_w = 152.0f;
                d.acv_button(cx, cy, chip_w, 24, snap.room.members[i].c_str(),
                             ACT_SOCIAL_ROOM_MEMBER, static_cast<int>(i), 0, 0.76f);
                cx += chip_w + 8.0f;
                if (cx + chip_w > rx + col_w - 20.0f) {
                    cx = rx + 24.0f;
                    cy += 27.0f;
                }
            }
            if (snap.room.members.size() > 6) {
                char more_buf[24];
                std::snprintf(more_buf, sizeof(more_buf), "+%zu MORE", snap.room.members.size() - 5u);
                d.rect(cx, cy, 152.0f, 24.0f, 0x091620DDu);
                d.border(cx, cy, 152.0f, 24.0f, 1.0f, 0x4E82A6AAu);
                d.text(cx + 38.0f, cy + 5.0f, 0.76f, kColCyanSoft, more_buf, 130.0f);
            }
        } else {
            if (world_on) {
                const auto& wc = acv::world_config();
                char wline[128];
                std::snprintf(wline, sizeof(wline), "WORLD / VERDICT WAR: ACTIVE @ %s:%u",
                              wc.gate_host.c_str(), static_cast<unsigned>(wc.gate_port));
                d.text(rx + 24, top_y + 64, 0.80f, kColAccent, wline, col_w - 48);
                d.text(rx + 24, top_y + 88, 0.78f, kColTextDim,
                       "Create or join a Free Battle lobby to invite friends directly.", col_w - 48);
                d.text(rx + 24, top_y + 110, 0.76f, kColCyanSoft,
                       "Accept incoming OveredV & RPCS3 friend requests on the left.", col_w - 48);
            } else {
                d.text(rx + 24, top_y + 66, 0.82f, kColText, "Not currently in a Free Battle lobby.", col_w - 48);
                d.text(rx + 24, top_y + 90, 0.78f, kColTextDim,
                       "Create or join a Free Battle lobby in-game to invite friends directly.", col_w - 48);
                d.text(rx + 24, top_y + 112, 0.76f, kColCyanSoft,
                       "Accept incoming OveredV & RPCS3 friend requests on the left.", col_w - 48);
            }
        }

        d.acv_button(rx + 14,  top_y + 147, 340, 32, "COPY ROOM DETAILS",
                     ACT_SOCIAL_COPY_ROOM, 0, snap.room.in_room ? 1 : 3, 0.82f);
        d.acv_button(rx + 362, top_y + 147, 168, 32, "REFRESH", ACT_SOCIAL_REFRESH, 0, 0, 0.82f);
    }

    /* ---- Right Column Bottom: HALO 3-STYLE LIVE GLOBAL POPULATION RADAR MAP ---- */
    const float bot_y = top_y + card_h + 10.0f;
    const float bot_h = grp_h - card_h - 10.0f;
    d.acv_bracket_group(rx, bot_y, col_w, bot_h);
    d.acv_section_header(rx + 10, bot_y + 6, col_w - 20, 22,
                         "LIVE GLOBAL POPULATION RADAR  //  OVERED.LINK", kColAmberTicker, 0.78f);

    const float map_h = std::max(120.0f, bot_h - 70.0f);
    draw_blade_map(d, rx + 12.0f, bot_y + 32.0f, col_w - 24.0f, map_h, g_menu.indep_map);

    const float ctrl_y = bot_y + 36.0f + map_h;
    const float half_cw = (col_w - 32.0f) * 0.5f;
    d.acv_button(rx + 12.0f, ctrl_y, half_cw, 26.0f,
                 g_menu.indep_map ? "RADAR: LIVE" : "RADAR: PAUSED",
                 ACT_TOGGLE_INDEP_MAP, 0, g_menu.indep_map ? 1 : 0, 0.74f);
    d.acv_button(rx + 20.0f + half_cw, ctrl_y, half_cw, 26.0f,
                 g_menu.cfg.discord_rpc ? "DISCORD RPC: ON" : "DISCORD RPC: OFF",
                 ACT_TOGGLE_DISCORD_RPC, 0, 0, 0.74f);
    if (!snap.last_feedback.empty()) {
        d.text(rx + 16.0f, bot_y + 9.0f, 0.70f, snap.last_feedback_err ? kColDangerHover : 0x4CE88CFFu,
               snap.last_feedback.c_str(), col_w - 32.0f);
    }
}

/* Dedicated Running Game Menu & Launcher Options CONTROLS page:
 * 3 clean sub-tabs:
 *   0 = GENERAL & GYRO (KB+M toggle, Mouse-Look, Mouse Menus, Gyro, Glyphs, Shortcut)
 *   1 = KB+M BINDS (17) (Control Scheme CRUD + Type-A note + full 2-column live rebind grid)
 *   2 = HARDWARE PAD SWAP (RAW) (explicit ACV Key Assign guidance + 16 raw PS3 button swaps) */
void draw_ingame_controls_page_locked(const DrawCtx& d, float px, float pw, float top_y, float grp_h)
{
    const auto& c = g_menu.cfg;
    const float bx = px + 16.0f;
    const float bw = pw - 32.0f; /* 1104px */
    const auto& sc = acv::active_control_scheme_const(c);

    /* 3-way Controls sub-tabs right at top */
    const char* sub_names[3] = { "GENERAL & GYRO", "KB+M BINDS (17)", "ADVANCED: PAD SWAP" };
    const float sub_w = 360.0f;
    for (int i = 0; i < 3; ++i) {
        d.acv_button(bx + (sub_w + 12.0f) * static_cast<float>(i), top_y, sub_w, 30.0f, sub_names[i],
                     ACT_CONTROLS_SUBTAB, i, g_menu.controls_subtab == i ? 1 : 0, 0.84f, 15);
    }

    const float body_y = top_y + 38.0f;
    const float body_h = (top_y + grp_h) - body_y; /* 360px */

    auto build_kbm_summary = [&](std::string& l1, std::string& l2) {
        const std::string pk = acv::effective_pad_keys_for_config(c);
        auto kprim = [&](const char* tgt, const char* fb) -> std::string {
            std::string v = acv::extract_pad_key_binding(pk, tgt);
            if (v.empty()) v = fb;
            const size_t bar = v.find('|');
            if (bar != std::string::npos) v.resize(bar);
            if (v == "mouse1") return "LMB";
            if (v == "mouse2") return "RMB";
            if (v == "mouse3") return "MMB";
            if (v == "mouse4") return "M4";
            if (v == "mouse5") return "M5";
            if (v == "space")  return "Space";
            if (v == "lshift") return "LShift";
            if (v == "rshift") return "RShift";
            if (v == "lctrl")  return "LCtrl";
            if (v == "rctrl")  return "RCtrl";
            if (v == "tab")    return "Tab";
            for (char& ch : v) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
            return v;
        };
        const std::string mv = kprim("ls_up", "w") + kprim("ls_left", "a") +
                               kprim("ls_down", "s") + kprim("ls_right", "d");
        l1 = mv + ":Move   Mouse(Click/F2):Aim   " + kprim("l2", "mouse1") + "/" + kprim("r2", "mouse2") +
             ":Arms   " + kprim("l1", "q") + "/" + kprim("r1", "e") + ":Boost/Shldr   " +
             kprim("cross", "space") + ":Jump/OK";
        l2 = kprim("square", "lshift") + ":HiBoost   " + kprim("circle", "c") + ":Scan/Back   " +
             kprim("triangle", "r") + ":Bay   " + kprim("l3", "lctrl") + ":Glide   " +
             kprim("r3", "v") + ":Recon   " + kprim("select", "tab") + ":View   " +
             kprim("start", "p") + ":Guide";
    };

    if (g_menu.controls_subtab == 0) {
        /* Subtab 0: GENERAL, GAMEPAD & GYRO (spacious 6x2 grid + Active Binding Quick Reference) */
        const float col_w = 544.0f;
        const float lx = bx;
        const float rx = bx + col_w + 16.0f;
        const float grp_top_h = 252.0f;

        std::string pad_lbl = "Auto";
        if (!c.preferred_controller.empty()) {
            pad_lbl = c.preferred_controller;
            for (int i = 0; i < 8; ++i) {
                char cid[24]{}, cname[96]{};
                if (!cellPad_host_controller(i, cid, sizeof(cid), cname, sizeof(cname))) break;
                if (c.preferred_controller == cid) {
                    pad_lbl = cname[0] ? std::string(cname) : std::string(cid);
                    break;
                }
            }
        }

        d.acv_bracket_group(lx, body_y, col_w, grp_top_h);
        d.acv_section_header(lx + 10, body_y + 6, col_w - 20, 22, "INPUT, CONTROLLER & PROMPTS (LIVE)", kColTitleOrange, 0.82f);
        const float r0 = body_y + 33.0f;
        const float rs = 35.0f;
        const float rh = 29.0f;
        d.acv_setting_row(lx + 12, r0 + rs * 0, col_w - 24, rh, "KB+M Controls",
                          c.kbm_enabled ? "ON" : "OFF (Gamepad Only)", ACT_TOGGLE_KBM);
        d.acv_setting_row(lx + 12, r0 + rs * 1, col_w - 24, rh, "Mouse-Look Camera",
                          c.mouse_look ? "ON (Click/F2)" : "OFF", ACT_TOGGLE_MOUSE_LOOK);
        d.acv_setting_row(lx + 12, r0 + rs * 2, col_w - 24, rh, "Mouse In-Game Menus",
                          c.mouse_menus ? "ON" : "OFF", ACT_TOGGLE_MOUSE_MENUS);
        d.acv_setting_row(lx + 12, r0 + rs * 3, col_w - 24, rh, "Button Glyphs",
                          glyph_mode_label(c.button_glyphs), ACT_CYCLE_BUTTON_GLYPHS);
        d.acv_setting_row(lx + 12, r0 + rs * 4, col_w - 24, rh, "Overlay Pad Shortcut",
                          acv::overlay_pad_shortcut_label(c.overlay_pad_shortcut), ACT_CYCLE_OVERLAY_PAD_SHORTCUT);
        d.acv_setting_row(lx + 12, r0 + rs * 5, col_w - 24, rh, "Preferred Controller",
                          pad_lbl.c_str(), ACT_CYCLE_PREFERRED_CONTROLLER);

        d.acv_bracket_group(rx, body_y, col_w, grp_top_h);
        d.acv_section_header(rx + 10, body_y + 6, col_w - 20, 22, "RUMBLE, DEADZONE, GYRO & OSK (LIVE)", kColCyan, 0.82f);
        d.acv_setting_row(rx + 12, r0 + rs * 0, col_w - 24, rh, "Controller Rumble",
                          c.rumble_enabled ? "ON" : "OFF", ACT_TOGGLE_RUMBLE);
        const int sdz = std::clamp(c.stick_deadzone, 5, 40);
        d.acv_setting_row(rx + 12, r0 + rs * 1, col_w - 24, rh, "Analog Stick Deadzone",
                          (std::to_string(sdz) + "%").c_str(), ACT_CYCLE_STICK_DEADZONE,
                          static_cast<float>(sdz - 5) / 35.0f);
#ifdef _WIN32
        d.acv_setting_row(rx + 12, r0 + rs * 2, col_w - 24, rh, "Gyro Aim",
                          "Linux / SteamOS only", ACT_NONE);
        d.acv_setting_row(rx + 12, r0 + rs * 3, col_w - 24, rh, "Gyro Sensitivity",
                          "--", ACT_NONE);
        d.acv_setting_row(rx + 12, r0 + rs * 4, col_w - 24, rh, "Gyro Invert Y",
                          "--", ACT_NONE);
#else
        const auto ov_gyro = static_cast<acv::GyroAimMode>(std::clamp(c.gyro_mode, 0, 3));
        d.acv_setting_row(rx + 12, r0 + rs * 2, col_w - 24, rh, "Gyro Aim (Deck / DualSense)",
                          acv::gyro_aim_mode_label(ov_gyro), ACT_CYCLE_GYRO_MODE);
        d.acv_setting_row(rx + 12, r0 + rs * 3, col_w - 24, rh, "Gyro Sensitivity",
                          (std::to_string(std::clamp(c.gyro_sensitivity, 25, 300)) + "%").c_str(),
                          ACT_CYCLE_GYRO_SENS,
                          static_cast<float>(std::clamp(c.gyro_sensitivity, 50, 300) - 50) / 250.0f);
        d.acv_setting_row(rx + 12, r0 + rs * 4, col_w - 24, rh, "Gyro Invert Y",
                          c.gyro_invert_y ? "ON" : "OFF", ACT_TOGGLE_GYRO_INVERT_Y);
#endif
        d.acv_setting_row(rx + 12, r0 + rs * 5, col_w - 24, rh, "On-Screen Keyboard",
                          acv::virtual_keyboard_mode_label(c.virtual_keyboard), ACT_CYCLE_VIRTUAL_KEYBOARD);

        /* Active Scheme & Live Binding Quick Reference Card */
        const float ref_y = body_y + grp_top_h + 10.0f;
        const float ref_h = (body_y + body_h) - ref_y;
        d.acv_bracket_group(bx, ref_y, bw, ref_h);
        d.acv_section_header(bx + 10, ref_y + 6, bw - 20, 22,
                             c.kbm_enabled ? "ACTIVE KB+M SCHEME  //  OPEN KB+M BINDS ABOVE TO CHANGE PRESET OR REMAP"
                                           : "GAMEPAD MODE ACTIVE  //  CONFIGURE COMBAT CONTROLS IN IN-GAME OPTIONS -> KEY ASSIGN",
                             kColCyan, 0.80f);
        if (c.kbm_enabled) {
            std::string l1, l2;
            build_kbm_summary(l1, l2);
            d.text(bx + 18, ref_y + 36, 0.86f, kColText, l1.c_str(), bw - 36);
            d.text(bx + 18, ref_y + 60, 0.84f, kColCyanSoft, l2.c_str(), bw - 36);
        } else {
            d.text(bx + 18, ref_y + 36, 0.86f, kColText,
                   "KB+M gameplay input is OFF. Toggle KB+M Controls ON above anytime without restarting.", bw - 36);
            d.text(bx + 18, ref_y + 64, 0.86f, kColCyanSoft,
                   "For physical controller accessibility swaps, open HARDWARE PAD SWAP (RAW) above.", bw - 36);
        }
        const std::string scheme_note = std::string("KB+M Scheme: ") +
            (sc.builtin ? "[PRESET] " : "[CUSTOM] ") + sc.name +
            "  |  KB+M layouts expect ACV in-game Control Type A.";
        d.text(bx + 18, ref_y + 94, 0.80f, kColTextDim, scheme_note.c_str(), bw - 36);
    } else if (g_menu.controls_subtab == 1) {
        /* Subtab 1: KB+M CONTROL SCHEME CRUD + ALL 17 KB+M BINDS IN 2-COLUMN GRID */
        d.acv_bracket_group(bx, body_y, bw, body_h);
        const std::string scheme_val = (sc.builtin ? "[PRESET] " : "[CUSTOM] ") + sc.name;
        const float sch_y = body_y + 8.0f;
        d.acv_setting_row(bx + 12.0f, sch_y, 608.0f, 28.0f, "KB+M Scheme", scheme_val.c_str(), ACT_CYCLE_CONTROL_SCHEME);
        d.acv_button(bx + 628.0f, sch_y, 110.0f, 28.0f, "NEW",    ACT_NEW_CONTROL_SCHEME,    0, 0, 0.80f, 14);
        d.acv_button(bx + 746.0f, sch_y, 110.0f, 28.0f, "CLONE",  ACT_CLONE_CONTROL_SCHEME,  0, 0, 0.80f, 14);
        d.acv_button(bx + 864.0f, sch_y, 110.0f, 28.0f, "RENAME", ACT_RENAME_CONTROL_SCHEME, 0, sc.builtin ? 3 : 0, 0.80f, 14);
        d.acv_button(bx + 982.0f, sch_y, 110.0f, 28.0f, "DELETE", ACT_DELETE_CONTROL_SCHEME, 0, sc.builtin ? 3 : 2, 0.80f, 14);
        d.text(bx + 14.0f, body_y + 40.0f, 0.78f, kColCyanSoft,
               "Maps keyboard & mouse keys to virtual PS3 buttons (expects ACV in-game Control Type A).", bw - 28.0f);

        const std::string base_pk = acv::kbm_preset_pad_keys(
            static_cast<acv::KbmPreset>(std::clamp(sc.base_preset, 0, 2)));
        const std::string eff_pk = acv::build_effective_pad_keys(
            static_cast<acv::KbmPreset>(std::clamp(sc.base_preset, 0, 2)), sc.pad_keys_overrides);

        const float col_w = 532.0f;
        const float lx = bx + 12.0f;
        const float rx = lx + col_w + 16.0f;
        const float r0 = body_y + 60.0f;
        const float rs = 28.0f;
        const float rh = 24.0f;
        for (int idx = 0; idx < acv::kRemapActionCount; ++idx) {
            const bool right_col = (idx >= 9);
            const float x = right_col ? rx : lx;
            const float y = r0 + rs * static_cast<float>(right_col ? (idx - 9) : idx);
            const auto& a = acv::kRemapActions[idx];
            const std::string cur_b  = acv::extract_pad_key_binding(eff_pk, a.pad_target);
            const std::string base_b = acv::extract_pad_key_binding(base_pk, a.pad_target);
            std::string disp = cur_b.empty() ? "---" : cur_b;
            for (char& ch : disp) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
            const bool custom = (cur_b != base_b);
            bool pad_foc = false;
            const bool hov = d.add_focus_hit(x, y, col_w, rh, ACT_REBIND_KEY, idx, 0, false, &pad_foc);
            d.acv_gloss_bar(x, y, col_w, rh, custom, hov, false);
            if (pad_foc) d.draw_focus_frame(x, y, col_w, rh);
            const float ty = y + (rh - static_cast<float>(ACV_UI_FONT_H) * 0.84f) * 0.5f;
            d.text(x + 12.0f, ty, 0.84f, hov ? 0xF8FDFFFFu : kColText, a.label, 300.0f);
            const uint32_t vcol = custom ? kOlOr : (hov ? 0xFFF2E0FFu : kColCyan);
            const float vw = acv_ui_text_width(disp.c_str(), 0.84f);
            d.text(x + col_w - 12.0f - std::min(vw, 200.0f), ty, 0.84f, vcol, disp.c_str(), 200.0f);
        }
        const float foot_y = body_y + body_h - 38.0f;
        d.text(lx, foot_y + 8.0f, 0.80f, kColTextDim,
               "Click any action to capture a keyboard key or Mouse button  |  Orange = custom override", 740.0f);
        d.acv_button(bx + bw - 260.0f, foot_y, 248.0f, 30.0f, "RESET KB+M BINDS", ACT_RESET_KEYBINDS, 0, 0, 0.82f, 16);
    } else {
        /* Subtab 2: ADVANCED / ACCESSIBILITY: RAW HARDWARE PAD SWAP (opt-in OFF by default) */
        const bool has_custom_map = !sc.pad_map.empty();
        const bool unlocked = g_menu.pad_swap_unlocked || has_custom_map;
        d.acv_bracket_group(bx, body_y, bw, body_h);
        const float ban_x = bx + 12.0f, ban_y = body_y + 8.0f, ban_w = bw - 24.0f, ban_h = 44.0f;
        d.rect(ban_x, ban_y, ban_w, ban_h, 0x261708E0u);
        d.border(ban_x, ban_y, ban_w, ban_h, 1.0f, kColTitleOrange);
        d.rect(ban_x + 1.0f, ban_y + 1.0f, 4.0f, ban_h - 2.0f, kColTitleOrange);
        d.text(ban_x + 14.0f, ban_y + 5.0f, 0.84f, kColTitleOrange,
               "TIP: FOR NORMAL CONTROLLER COMBAT CONTROLS, USE ACV'S IN-GAME OPTIONS -> KEY ASSIGN.", ban_w - 24.0f);
        d.text(ban_x + 14.0f, ban_y + 24.0f, 0.78f, kColText,
               "Accessibility raw button swap (OFF by default): swaps physical pad pins before the game sees them.",
               ban_w - 24.0f);

        if (!unlocked) {
            d.text(bx + 24.0f, body_y + 84.0f, 0.92f, kColText,
                   "Hardware Pad Swap is locked OFF to prevent conflicting with ACV's in-game Key Assign.", bw - 48.0f);
            d.text(bx + 24.0f, body_y + 112.0f, 0.82f, kOlMuted,
                   "Only enable this if you need OS-level accessibility swaps (e.g. swapping broken bumpers or X/O).", bw - 48.0f);
            d.acv_button(bx + 24.0f, body_y + 154.0f, 380.0f, 44.0f,
                         "ENABLE ACCESSIBILITY HARDWARE PAD SWAP",
                         ACT_TOGGLE_PAD_SWAP_UNLOCK, 0, 0, 0.86f, 16);
        } else {
            const float col_w = 532.0f;
            const float lx = bx + 12.0f;
            const float rx = lx + col_w + 16.0f;
            const float r0 = body_y + 60.0f;
            const float rs = 31.5f;
            const float rh = 27.0f;
            for (int idx = 0; idx < acv::kGamepadActionCount; ++idx) {
                const bool right_col = (idx >= 8);
                const float x = right_col ? rx : lx;
                const float y = r0 + rs * static_cast<float>(right_col ? (idx - 8) : idx);
                const auto& g = acv::kGamepadActions[idx];
                const std::string mapped = acv::extract_pad_map_binding(sc.pad_map, g.pad_button);
                const bool custom = (mapped != g.pad_button);
                std::string disp = custom
                    ? (std::string("-> ") + acv::pad_button_display_name(mapped))
                    : std::string(acv::pad_button_display_name(mapped));
                bool pad_foc = false;
                const bool hov = d.add_focus_hit(x, y, col_w, rh, ACT_REBIND_GAMEPAD, idx, 0, false, &pad_foc);
                d.acv_gloss_bar(x, y, col_w, rh, custom, hov, false);
                if (pad_foc) d.draw_focus_frame(x, y, col_w, rh);
                const float ty = y + (rh - static_cast<float>(ACV_UI_FONT_H) * 0.86f) * 0.5f;
                d.text(x + 12.0f, ty, 0.86f, hov ? 0xF8FDFFFFu : kColText, g.label, 300.0f);
                const uint32_t vcol = custom ? kOlOr : (hov ? 0xFFF2E0FFu : kColCyan);
                const float vw = acv_ui_text_width(disp.c_str(), 0.86f);
                d.text(x + col_w - 12.0f - std::min(vw, 200.0f), ty, 0.86f, vcol, disp.c_str(), 200.0f);
            }
            const float foot_y = body_y + body_h - 38.0f;
            d.text(lx, foot_y + 8.0f, 0.80f, kColTextDim,
                   "Select any virtual PS3 button, then press a physical button to swap  |  Start+Select cancels", 640.0f);
            d.acv_button(bx + bw - 404.0f, foot_y, 148.0f, 30.0f, "LOCK / HIDE", ACT_TOGGLE_PAD_SWAP_UNLOCK, 0, 0, 0.80f, 16);
            d.acv_button(bx + bw - 248.0f, foot_y, 236.0f, 30.0f, "RESET PAD SWAPS", ACT_RESET_GAMEPAD_BINDS, 0, 0, 0.82f, 16);
        }
    }
}

void draw_ingame_overlay_locked(const DrawCtx& d, unsigned win_w, unsigned win_h)
{
    acv_ui_rect(d.ui, 0, 0, static_cast<float>(win_w), static_cast<float>(win_h), 0x04070AC6u);
    d.suppress_focus = g_menu.modal != ModalKind::None;

    /* Outer ACV monitor HUD bezel & chamfered ice-cyan corner frame */
    const float fx = 56.0f, fy = 26.0f, fw = 1168.0f, fh = 664.0f;
    d.grad(fx, fy, fw, fh, 0x101822EBu, 0x070B10F2u);
    d.acv_blueprint_grid(fx + 10.0f, fy + 10.0f, fw - 20.0f, fh - 20.0f, 32.0f);
    d.acv_chamfer_frame(fx, fy, fw, fh, 16.0f, kColCyan);

    const float px = 72.0f, pw = 1136.0f;

    /* ACV glossy sapphire-metallic top header bar + adaptive PS/Xbox/KB+M keycaps */
    d.grad(px, 38.0f, 328.0f, 16.0f, 0x20425EEEu, 0x112536EEu);
    d.grad(px, 54.0f, 328.0f, 16.0f, 0x0A1622EEu, 0x162E44EEu);
    d.border(px, 38.0f, 328.0f, 32.0f, 1.0f, 0x5696BCFFu);
    d.acv_corner_ticks(px - 2.0f, 36.0f, 332.0f, 36.0f, 5.0f, 0x70DAF8AAu);
    if (g_menu.tex_v_chevron > 0) {
        d.image(g_menu.tex_v_chevron, px + 7.0f, 43.0f, 24.0f, 20.0f, kColTitleOrange);
    } else {
        d.tri(px + 10, 44, px + 14, 44, px + 19, 55, kColTitleOrange);
        d.tri(px + 10, 44, px + 19, 55, px + 19, 62, kColTitleOrange);
        d.tri(px + 28, 44, px + 24, 44, px + 19, 55, kColTitleOrange);
        d.tri(px + 28, 44, px + 19, 55, px + 19, 62, kColTitleOrange);
    }
    d.text(px + 38.0f, 46.0f, 0.96f, 0xF4FAFFFFu, "OVEREDV // SYSTEM OVERLAY", 280.0f);

    const bool ps_g = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation);
    const std::string pad_hint = acv::overlay_pad_shortcut_short_hint(g_menu.cfg.overlay_pad_shortcut, ps_g);
    const std::string close_kc = (g_menu.cfg.overlay_pad_shortcut == acv::OverlayPadShortcut::Off)
        ? (ps_g ? "O / ESC / F1" : "B / ESC / F1")
        : ((ps_g ? "O / ESC / " : "B / ESC / ") + pad_hint);
    float kx = 564.0f;
    kx += d.acv_keycap(kx, 44.0f, ps_g ? "L1/R1" : "LB/RB", "Page");
    kx += d.acv_keycap(kx, 44.0f, ps_g ? "X / Sq" : "A / X", "Adjust");
    d.acv_keycap(kx, 44.0f, close_kc.c_str(), "Close");

    /* Main tabbed content frame */
    d.grad(px, 118.0f, pw, 486.0f, 0x0F1722F2u, 0x080C12F6u);
    d.border(px, 118.0f, pw, 486.0f, 1.0f, 0x4E7492FFu);
    d.acv_corner_ticks(px, 118.0f, pw, 486.0f, 7.0f, 0x54D4F799u);

    /* 4 ACV Metallic Folder Tabs */
    d.focus_zone = acv::kNavZoneTopTabs;
    const auto snap = acv::social_get_snapshot();
    const size_t count = snap.invites.size() + snap.friend_requests.size();
    const std::string online = "ONLINE & FRIENDS" + (count ? " (" + std::to_string(count) + ")" : "");
    const char *labels[acv::kOverlayPageCount] = {
        "DISPLAY & AUDIO", "CONTROLS", "AIM & RETICLE", online.c_str()
    };
    const float xs[acv::kOverlayPageCount] = { 72.0f, 291.0f, 460.0f, 643.0f };
    const float ws[acv::kOverlayPageCount] = { 220.0f, 170.0f, 184.0f, 238.0f };
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < acv::kOverlayPageCount; ++i)
            if ((i == g_menu.overlay_page) == (pass == 1))
                draw_folder_tab(d, xs[i], 118.0f, ws[i], labels[i], i == g_menu.overlay_page,
                                ACT_OVERLAY_PAGE, i, i == acv::kOverlayPageOnline ? kOlCy : kOlOr);

    /* Right-of-tabs live telemetry pill (Pilot | Server | FPS) */
    d.grad(892.0f, 84.0f, 316.0f, 14.0f, 0x1C3144EEu, 0x0E1B28EEu);
    d.grad(892.0f, 98.0f, 316.0f, 14.0f, 0x09121CEEu, 0x122232EEu);
    d.border(892.0f, 84.0f, 316.0f, 28.0f, 1.0f, 0x426882DDu);
    d.text(902.0f, 91.0f, 0.80f, kColCyan, effective_pilot_name(g_menu.cfg).c_str(), 102.0f);
    d.text(1010.0f, 91.0f, 0.78f, kOlMuted, format_server_summary(g_menu.cfg).c_str(), 126.0f);
    const float fps = acv::fps_get_measured_fps();
    const int raw_target_fps = (acv::fps_is_online_locked() && acv::effective_target_fps(g_menu.cfg) > 90)
                             ? 90 : acv::effective_target_fps(g_menu.cfg);
    const int target_fps = (acv::fps_get_native_mode() == 1) ? 60 : raw_target_fps;
    const float fps_tol = (target_fps >= 90) ? 4.0f : 2.0f;
    char fps_text[24];
    std::snprintf(fps_text, sizeof(fps_text), "%.0f FPS", fps);
    d.text(1144.0f, 91.0f, 0.80f,
           std::fabs(fps - static_cast<float>(target_fps)) <= fps_tol ? kOlOk : kOlOr,
           fps_text, 58.0f);

    const float te = 1.0f - std::pow(1.0f - std::clamp(g_menu.tab_anim_t, 0.0f, 1.0f), 3.0f);
    DrawCtx pd = d;
    pd.dx = (1.0f - te) * static_cast<float>(g_menu.tab_anim_dir) * 18.0f;
    pd.opacity = d.opacity * (0.30f + 0.70f * te);
    pd.focus_zone = acv::kNavZoneContent;
    const float top_y = 130.0f;
    const float grp_h = 462.0f;

    if (g_menu.overlay_page == acv::kOverlayPageDisplay) {
        /* Page 0: Streamlined live Display, Frame Rate, Graphics Quality & Audio grid */
        const float col_w = 544.0f;
        const float lx = px + 16.0f;
        const float rx = px + 16.0f + col_w + 16.0f;
        const float r0 = top_y + 31.0f;
        const float l_rs = 34.8f;
        const float l_rh = 27.5f;
        const float r_rs = 34.8f;
        const float r_rh = 27.5f;

        pd.acv_bracket_group(lx, top_y, col_w, grp_h);
        pd.acv_section_header(lx + 10, top_y + 6, col_w - 20, 22, "DISPLAY, HARDWARE & FRAME CAP (LIVE)", kColTitleOrange, 0.82f);

        std::string ov_disp = "Auto";
        if (g_menu.cfg.display_index >= 0) {
            char dname[64] = {};
            if (rsx_d3d12_display_name(g_menu.cfg.display_index, dname, sizeof(dname)) > 0 && dname[0]) {
                ov_disp = std::to_string(g_menu.cfg.display_index + 1) + ": " + dname;
            } else {
                ov_disp = acv::display_index_label(g_menu.cfg.display_index);
            }
        }
        std::string ov_gpu = g_menu.cfg.gpu_adapter.empty() ? "Auto" : g_menu.cfg.gpu_adapter;
        if (g_menu.cfg.gpu_adapter.empty()) {
            char agpu[128] = {};
            if (rsx_d3d12_active_gpu(agpu, sizeof(agpu)) > 0 && agpu[0]) {
                ov_gpu = std::string("Auto (") + agpu + ")";
            }
        }
        const bool ov_is_acvd = (g_menu.selected_title == overed::TitleId::Acvd);
        const bool ov_online = acv::is_competitive_online(g_menu.cfg);
        const auto ov_aspect = static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4));
        const int ov_eff_fov = acv::effective_fov_offset(g_menu.cfg);
        const std::string ov_fov = ov_online
            ? std::string("0 deg (Online Lock)")
            : (ov_eff_fov == 0 ? std::string("Default (+0 deg)") : acv::fov_offset_label(ov_eff_fov));
        const float ov_fov_frac = static_cast<float>(acv::clamp_fov_offset(ov_eff_fov) + 10) / 35.0f;
        const std::string ov_vsync = g_menu.cfg.vsync
            ? "ON" : (rsx_d3d12_tearing_supported() ? "OFF" : "OFF (compositor)");

        pd.acv_setting_row(lx + 12, r0 + l_rs * 0, col_w - 24, l_rh, "Window Mode",
                           acv::window_mode_label(acv::config_window_mode(g_menu.cfg)), ACT_CYCLE_WINDOW_MODE);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 1, col_w - 24, l_rh, "Windowed Size",
                           effective_window_size_label(g_menu.cfg), ACT_CYCLE_WINDOW_RES);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 2, col_w - 24, l_rh, "Monitor",
                           ov_disp.c_str(), ACT_CYCLE_DISPLAY);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 3, col_w - 24, l_rh, "GPU Adapter [Restart]",
                           ov_gpu.c_str(), ACT_CYCLE_GPU_ADAPTER);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 4, col_w - 24, l_rh, "Render Resolution",
                           acv::rsx_scale_label(g_menu.cfg.rsx_scale), ACT_CYCLE_SCALE,
                           scale_gauge_frac(g_menu.cfg.rsx_scale));
        pd.acv_setting_row(lx + 12, r0 + l_rs * 5, col_w - 24, l_rh, "Aspect Ratio",
                           acv::aspect_mode_label(ov_aspect), ACT_CYCLE_ASPECT_MODE);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 6, col_w - 24, l_rh, "Field of View (FOV)",
                           ov_fov.c_str(), ACT_CYCLE_FOV_OFFSET, ov_fov_frac);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 7, col_w - 24, l_rh, "Frame Cap",
                           fps_mode_label(g_menu.cfg), ACT_TOGGLE_60FPS);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 8, col_w - 24, l_rh, "VSync",
                           ov_vsync.c_str(), ACT_TOGGLE_VSYNC);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 9, col_w - 24, l_rh, "Perf Monitor",
                           acv::perf_overlay_label(g_menu.cfg.perf_overlay), ACT_CYCLE_PERF_OVERLAY);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 10, col_w - 24, l_rh, "UI Text Scale",
                           (std::to_string(g_menu.cfg.ui_scale) + "%").c_str(), ACT_CYCLE_UI_SCALE);
        pd.acv_setting_row(lx + 12, r0 + l_rs * 11, col_w - 24, l_rh, "UI Language",
                           acv::ui_locale_display_name(acv::parse_ui_locale(g_menu.cfg.ui_language.c_str())),
                           ACT_CYCLE_UI_LANGUAGE);

        pd.acv_bracket_group(rx, top_y, col_w, grp_h);
        pd.acv_section_header(rx + 10, top_y + 6, col_w - 20, 22, "GRAPHICS QUALITY, CLARITY & AUDIO (LIVE)", kColCyan, 0.82f);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 0, col_w - 24, r_rh, "Quality Preset",
                           acv::graphics_preset_label(g_menu.cfg.graphics_preset), ACT_CYCLE_GFX_PRESET);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 1, col_w - 24, r_rh, "Combat Pass Budget",
                           acv::performance_mode_label(std::clamp(g_menu.cfg.performance_mode, 0, 2), ov_is_acvd),
                           ACT_CYCLE_PERF_MODE);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 2, col_w - 24, r_rh, "Shadow & LOD Quality",
                           shadow_lod_quality_label(g_menu.cfg, ov_is_acvd), ACT_CYCLE_SHADOW_SCALE);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 3, col_w - 24, r_rh, "Anti-Aliasing",
                           acv::rsx_aa_label(g_menu.cfg.rsx_aa), ACT_CYCLE_AA);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 4, col_w - 24, r_rh, "Upscaler / Sharpening",
                           acv::rsx_outfilter_label(g_menu.cfg.rsx_outfilter), ACT_CYCLE_OUTFILTER);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 5, col_w - 24, r_rh, "Anisotropic Filtering",
                           acv::rsx_aniso_label(g_menu.cfg.rsx_aniso), ACT_CYCLE_ANISO,
                           aniso_gauge_frac(g_menu.cfg.rsx_aniso));
        const std::string ov_scan_lbl = ov_online
            ? std::string("VANILLA (Online Lock)")
            : std::string(acv::scan_tint_mode_label(
                  static_cast<acv::ScanTintMode>(std::clamp(g_menu.cfg.scan_tint, 0, 3))));
        pd.acv_setting_row(rx + 12, r0 + r_rs * 6, col_w - 24, r_rh, "Scan Mode Filter",
                           ov_scan_lbl.c_str(),
                           ACT_CYCLE_SCAN_TINT);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 7, col_w - 24, r_rh, "Boost Screen Distortion",
                           acv::distortion_mode_label(static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2))),
                           ACT_CYCLE_DISTORTION);
        pd.acv_button(rx + 12, r0 + r_rs * 8, col_w - 24, r_rh,
                      "Shader Cache:  Rebuild on Next Launch",
                      ACT_MAINT_CLEAR_SHADER_CACHE, 0, 0, 0.80f);
        const int ov_mv = std::clamp(g_menu.cfg.master_volume, 0, 100);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 9, col_w - 24, r_rh, "Master Volume",
                           (std::to_string(ov_mv) + "%").c_str(), ACT_CYCLE_MASTER_VOLUME,
                           static_cast<float>(ov_mv) / 100.0f);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 10, col_w - 24, r_rh, "Audio Output Device",
                           g_menu.cfg.audio_device.empty() ? "System Default" : g_menu.cfg.audio_device.c_str(),
                           ACT_CYCLE_AUDIO_DEVICE);
        pd.acv_setting_row(rx + 12, r0 + r_rs * 11, col_w - 24, r_rh, "Mute When Unfocused",
                           g_menu.cfg.mute_unfocused ? "ON" : "OFF", ACT_TOGGLE_MUTE_UNFOCUSED);
    } else if (g_menu.overlay_page == acv::kOverlayPageControls) {
        draw_ingame_controls_page_locked(pd, px, pw, top_y, grp_h);
    } else if (g_menu.overlay_page == acv::kOverlayPageAim) {
        const float lw = 640.0f;
        const float lx = px + 16.0f;
        const float pv_x = lx + lw + 16.0f;
        const float pv_w = (px + pw - 16.0f) - pv_x;

        pd.acv_bracket_group(lx, top_y, lw, grp_h);
        pd.acv_section_header(lx + 10, top_y + 6, lw - 20, 22, "AIM, ZOOM, ELASTICITY & RETICLE OPTICS (LIVE)", kColTitleOrange, 0.82f);
        draw_aim_reticle_rows(pd, lx + 12.0f, top_y + 38.0f, lw - 24.0f, 32.0f, 36.0f, g_menu.cfg);

        draw_aim_reticle_preview(pd, pv_x, top_y, pv_w, grp_h - 46.0f, g_menu.cfg);
        pd.acv_button(pv_x, top_y + grp_h - 38.0f, pv_w, 38.0f, "RESET AIM & RETICLE DEFAULTS",
                      ACT_RESET_AIM_DEFAULTS, 0, 0, 0.92f);
    } else {
        draw_ingame_online_page_locked(pd, px, top_y, grp_h);
    }

    const uint64_t now_ov = now_steady_ms();
    const bool arm_restart = (now_ov <= g_menu.confirm_restart_until_ms);
    const bool arm_quit    = (now_ov <= g_menu.confirm_quit_until_ms);
    d.focus_zone = acv::kNavZoneBottomBar;
    d.acv_button(72.0f,  618.0f, 336.0f, 48.0f, "RESUME GAME", ACT_INGAME_RESUME, 0, 1, 0.96f, 30);
    d.acv_button(420.0f, 618.0f, 296.0f, 48.0f, arm_restart ? "CONFIRM RESTART?" : "LAUNCHER MENU",
                 ACT_INGAME_RESTART_MENU, 0, 0, 0.90f, 30);
    d.acv_button(728.0f, 618.0f, 248.0f, 48.0f, "REPORT A BUG", ACT_REPORT_BUG, 0, 0, 0.92f, 30);
    d.acv_button(988.0f, 618.0f, 220.0f, 48.0f, arm_quit ? "CONFIRM QUIT?" : "QUIT GAME", ACT_QUIT, 0, 2, 0.96f, 30);

    draw_modal_dialog_locked(d, win_w, win_h);
}

void draw_ingame_osk_locked(const DrawCtx& d, unsigned win_w, unsigned win_h)
{
    acv_ui_rect(d.ui, 0, 0, static_cast<float>(win_w), static_cast<float>(win_h), 0x04070ACCu);
    d.add_hit(0, 0, 1280, 720, ACT_NONE, 0);

    const bool show_vkb = g_menu.osk_vkb_open;
    const float pw = 700.0f;
    const float ph = show_vkb ? 528.0f : 238.0f;
    const float px = (1280.0f - pw) * 0.5f;
    const float py = (720.0f - ph) * 0.5f;
    d.grad(px, py, pw, ph, 0x161E28F6u, 0x0A0E14F6u);
    d.acv_chamfer_frame(px, py, pw, ph, 16.0f, kColCyan);

    d.grad(px + 22, py + 16, pw - 44, 36, 0x1E3D58EEu, 0x0D1E2EEEu);
    d.border(px + 22, py + 16, pw - 44, 36, 1.0f, 0x62B8DCAAu);

    std::string prompt = g_menu.osk.display_prompt_ascii();
    d.text(px + 34, py + 24, 1.12f, kColTitleOrange, prompt.c_str(), pw - 170.0f);
    char cnt_buf[32];
    std::snprintf(cnt_buf, sizeof(cnt_buf), "%u / %u",
                  static_cast<unsigned>(g_menu.osk.text.size()),
                  static_cast<unsigned>(g_menu.osk.limit));
    d.text(px + pw - 118, py + 26, 0.95f, kColCyan, cnt_buf, 92.0f);

    d.text(px + 24, py + 62, 0.86f, kColTextDim,
           show_vkb
               ? "Type, use keys below, or Ctrl+V / PASTE  |  Start/Enter: Confirm  |  B/Esc: Cancel"
               : "Type on keyboard or Ctrl+V / PASTE  |  Enter/Start: Confirm  |  Esc/B: Cancel",
           pw - 48.0f);

    d.rect(px + 24, py + 86, pw - 48, 48, kColInsetBg);
    d.border(px + 24, py + 86, pw - 48, 48, 1.5f, kColCyan);
    std::string disp = acv::utf8_tail_fit_ellipsis(
        g_menu.osk.display_text_ascii() + "_", 1.0f, pw - 80.0f, acv_ui_text_width);
    d.raw_text(px + 38, py + 102, 1.0f, kColText, disp.c_str(), pw - 76.0f);

    if (show_vkb) {
        /* Real gamepad-navigable virtual keyboard grid (toggleable via Controls -> On-Screen Keyboard or KEYS) */
        draw_virtual_keyboard_grid(d, px + 24.0f, py + 150.0f, pw - 48.0f,
                                   ACT_OSK_KEY, ACT_OSK_BACKSPACE, ACT_OSK_SHIFT, false);
    }

    const float by = py + ph - 62.0f;
    d.acv_button(px + 24,  by, 166, 44, "CONFIRM (START)", ACT_OSK_OK,         0, 1, 0.92f, 40);
    d.acv_button(px + 198, by, 108, 44, "PASTE",           ACT_OSK_PASTE,      0, 0, 0.90f, 40);
    d.acv_button(px + 314, by, 102, 44, "CLEAR",           ACT_OSK_CLEAR,      0, 0, 0.90f, 40);
    d.acv_button(px + 424, by, 122, 44, show_vkb ? "HIDE KEYS" : "KEYS",
                 ACT_OSK_TOGGLE_VKB, 0, 0, 0.88f, 40);
    d.acv_button(px + 554, by, 122, 44, "CANCEL (B)",      ACT_OSK_CANCEL,     0, 0, 0.90f, 40);
}

bool ui_mouse_debug_on()
{
    static int s_dbg = -1;
    if (s_dbg < 0) {
        const char* e = std::getenv("ACV_UI_MOUSE_DEBUG");
        s_dbg = (e && e[0] && e[0] != '0') ? 1 : 0;
    }
    return s_dbg != 0;
}

void draw_hud_cursors(AcvUiDraw* ui, unsigned width, unsigned height,
                      const acv::AimReticleState& ret, const acv::UiHoverOverlay& hov)
{
    acv::PresentationRect pr{};
    const float ar = acv::parse_rsx_aspect(std::getenv("RSX_ASPECT"));
    const bool lb = (rsx_d3d12_ui_letterbox_active() != 0);
    const bool un = (rsx_d3d12_ui_unstretch_active() != 0);
    if (!acv::compute_ui_presentation_rect(width, height, ar, &pr, lb, un)) return;
    const float sx = pr.vw / 1280.0f;
    const float sy = pr.vh / 720.0f;
    const float s  = std::min(sx, sy);
    auto px = [&](float vx) { return pr.ox + vx * sx; };
    auto py = [&](float vy) { return pr.oy + vy * sy; };

    constexpr float kPi     = 3.14159265358979323846f;
    constexpr float kHalfPi = 1.57079632679489661923f;
    static float    s_caret_angle = -kHalfPi;
    static bool     s_caret_rest  = true;
    static uint64_t s_caret_us    = 0u;

    const auto rstyle = static_cast<acv::ReticleStyle>(
        std::clamp(g_menu.reticle_style_fast.load(std::memory_order_acquire), 0, 2));
    const int op_raw = g_menu.reticle_opacity_fast.load(std::memory_order_acquire);
    const bool draw_ret = ret.visible && (op_raw > 0) && (rstyle != acv::ReticleStyle::Off) &&
                          !ret.sniper_mode && !ret.zoomed;

    if (!draw_ret || !ret.scan_mode) {
        s_caret_angle = -kHalfPi;
        s_caret_rest  = true;
        s_caret_us    = 0u;
    }

    if (draw_ret) {
        const float tx = std::clamp(ret.anchor_x + ret.x, 16.0f, 1264.0f);
        const float ty = std::clamp(ret.anchor_y + ret.y, 16.0f, 704.0f);
        const float r_off = std::hypot(ret.x, ret.y);
        const float r_pull = std::hypot(ret.pull_x, ret.pull_y);
        const float pull_fade = std::clamp((std::max(r_off, r_pull) - 2.0f) / 10.0f, 0.0f, 1.0f);
        const float op_scale = std::clamp(op_raw, 0, 100) / 100.0f;
        /* In Scan Mode, ACV omits its center '+' crosshair, so keep a crisp resting reticle
         * visible even at center and brighten smoothly as you aim. In Combat Mode, fade in
         * seamlessly up to the user's configured reticle opacity as you pull off center. */
        const float alpha_f = ret.scan_mode
            ? std::min(1.0f, op_scale * (0.68f + 0.32f * pull_fade))
            : (op_scale * pull_fade);
        const uint32_t arm_a = static_cast<uint32_t>(std::lround(255.0f * alpha_f));
        const uint32_t dot_a = static_cast<uint32_t>(std::lround(115.0f * op_scale * pull_fade));
        const uint32_t base_rgb = reticle_base_rgb(static_cast<acv::ReticleColor>(
            g_menu.reticle_color_fast.load(std::memory_order_acquire)));
        const uint32_t arm_rgba = base_rgb | (arm_a & 0xFFu);
        const uint32_t dot_rgba = base_rgb | (dot_a & 0xFFu);

        /* Subtle translucent tether dots from ACV's live targeting reticle toward tx/ty
         * (classic Crosshair style only; omitted in FCS Box mode so there is no pinpoint line). */
        const float vx = tx - ret.reticle_x;
        const float vy = ty - ret.reticle_y;
        const float dist = std::hypot(vx, vy);
        const float forward_dot = vx * ret.x + vy * ret.y;
        if (rstyle == acv::ReticleStyle::Crosshair && dot_a > 0u && dist >= 22.0f && forward_dot > 0.0f) {
            for (int k = 1; k <= 3; k++) {
                float f = static_cast<float>(k) * 0.25f;
                float dx = ret.reticle_x + vx * f;
                float dy = ret.reticle_y + vy * f;
                const float dot = std::max(1.6f, 2.2f * s);
                acv_ui_rect(ui, px(dx) - dot * 0.5f, py(dy) - dot * 0.5f, dot, dot, dot_rgba);
            }
        }
        if (arm_a > 0u) {
            const float cx = px(tx);
            const float cy = py(ty);

            if (ret.scan_mode) {
                /* Point the caret smoothly in the direction the mouse is pulling;
                 * snap immediately on first flick from rest and glide back upright at rest. */
                const uint64_t now_us = acv::input_now_us();
                float dt = (s_caret_us != 0u && now_us > s_caret_us)
                    ? static_cast<float>(now_us - s_caret_us) * 1e-6f
                    : (1.0f / 60.0f);
                dt = std::clamp(dt, 0.004f, 0.050f);
                s_caret_us = now_us;

                const bool pulling = (r_pull >= 2.0f);
                const float target_angle = pulling ? std::atan2(ret.pull_y, ret.pull_x) : -kHalfPi;
                if (pulling && s_caret_rest) {
                    s_caret_angle = target_angle;
                } else {
                    float diff = target_angle - s_caret_angle;
                    while (diff >  kPi) diff -= 2.0f * kPi;
                    while (diff < -kPi) diff += 2.0f * kPi;
                    const float tau = pulling ? 0.020f : 0.085f;
                    s_caret_angle += diff * (1.0f - std::exp(-dt / tau));
                    while (s_caret_angle >  kPi) s_caret_angle -= 2.0f * kPi;
                    while (s_caret_angle < -kPi) s_caret_angle += 2.0f * kPi;
                }
                s_caret_rest = !pulling;
                draw_scan_caret_px(ui, cx, cy, s,
                                   std::cos(s_caret_angle), std::sin(s_caret_angle), arm_rgba);
            } else if (rstyle == acv::ReticleStyle::FcsBox) {
                /* Subtle HUD-themed transparent FCS lock square: conveys mouse pull
                 * direction at FCS scale without giving a pinpoint sniper predictor. */
                const float hw = 58.0f * s;
                const float hh = 48.0f * s;
                const float bl = 16.0f * s;
                const float th = std::max(1.3f, 1.5f * s);
                const float tk = 4.5f * s;
                const uint32_t brk_a = static_cast<uint32_t>(std::lround(255.0f * alpha_f * 0.62f));
                const uint32_t frm_a = static_cast<uint32_t>(std::lround(255.0f * alpha_f * 0.20f));
                const uint32_t tck_a = static_cast<uint32_t>(std::lround(255.0f * alpha_f * 0.42f));
                const uint32_t brk_rgba = base_rgb | (brk_a & 0xFFu);
                const uint32_t frm_rgba = base_rgb | (frm_a & 0xFFu);
                const uint32_t tck_rgba = base_rgb | (tck_a & 0xFFu);
                if (frm_a > 0u) {
                    acv_ui_border(ui, cx - hw, cy - hh, hw * 2.0f, hh * 2.0f, std::max(1.0f, 1.0f * s), frm_rgba);
                }
                if (brk_a > 0u) {
                    /* Four corner L-brackets */
                    acv_ui_rect(ui, cx - hw,      cy - hh,      bl, th, brk_rgba);
                    acv_ui_rect(ui, cx - hw,      cy - hh,      th, bl, brk_rgba);
                    acv_ui_rect(ui, cx + hw - bl, cy - hh,      bl, th, brk_rgba);
                    acv_ui_rect(ui, cx + hw - th, cy - hh,      th, bl, brk_rgba);
                    acv_ui_rect(ui, cx - hw,      cy + hh - th, bl, th, brk_rgba);
                    acv_ui_rect(ui, cx - hw,      cy + hh - bl, th, bl, brk_rgba);
                    acv_ui_rect(ui, cx + hw - bl, cy + hh - th, bl, th, brk_rgba);
                    acv_ui_rect(ui, cx + hw - th, cy + hh - bl, th, bl, brk_rgba);
                }
                if (tck_a > 0u) {
                    /* Subtle outer mid-edge orientation ticks */
                    acv_ui_rect(ui, cx - th * 0.5f, cy - hh - tk, th, tk, tck_rgba);
                    acv_ui_rect(ui, cx - th * 0.5f, cy + hh,      th, tk, tck_rgba);
                    acv_ui_rect(ui, cx - hw - tk,   cy - th * 0.5f, tk, th, tck_rgba);
                    acv_ui_rect(ui, cx + hw,        cy - th * 0.5f, tk, th, tck_rgba);
                }
            } else {
                /* Translucent customizable '+' crosshair matching ACV's targeting reticle geometry. */
                const float gap = 6.5f * s;
                const float len = 10.5f * s;
                const float th  = std::max(1.3f, 1.5f * s);
                const float half_th = th * 0.5f;
                acv_ui_rect(ui, cx - half_th, cy - gap - len, th, len, arm_rgba); /* Top */
                acv_ui_rect(ui, cx - half_th, cy + gap,       th, len, arm_rgba); /* Bottom */
                acv_ui_rect(ui, cx - gap - len, cy - half_th, len, th, arm_rgba); /* Left */
                acv_ui_rect(ui, cx + gap,       cy - half_th, len, th, arm_rgba); /* Right */
            }
        }
    }

    if (hov.active && hov.has_hit) {
        acv::PresentationRect upr = pr;
        acv::compute_ui_presentation_rect(
            width, height, ar, &upr,
            rsx_d3d12_ui_letterbox_active() != 0,
            rsx_d3d12_ui_unstretch_active() != 0);
        const float usx = upr.vw / 1280.0f;
        const float usy = upr.vh / 720.0f;
        acv_ui_border(ui, upr.ox + hov.left * usx, upr.oy + hov.top * usy,
                      (hov.right - hov.left) * usx, (hov.bottom - hov.top) * usy,
                      std::max(1.5f, 2.0f * std::min(usx, usy)), 0x45BFA8B0u);
    }
}

/* One-line live network summary for the Perf Monitor (OVERED / own-RPCN sessions only):
 * round trip to the server, whether peers are direct or relayed, and link trouble. */
struct NetHudLine {
    bool     show = false;
    uint32_t col  = 0;
    char     text[48] = {0};
};

NetHudLine net_hud_line()
{
    NetHudLine out;
    /* Read cached net telemetry published off-thread by acv_social so the RSX
     * Submit thread NEVER contends on np_rpcn RLOCK() or TLS socket I/O. */
    const acv::SocialNetStatus st = acv::social_get_net_status();
    if (!st.enabled) return out;
    if (st.reconnecting) {
        out.show = true;
        out.col  = kOlErr;
        std::snprintf(out.text, sizeof(out.text), "NET  RECONNECTING...");
        return out;
    }
    if (!st.connected) return out;
    out.show = true;
    const char* route = (st.relayed_peers > 0) ? "RELAY" : (st.direct_peers > 0) ? "P2P" : "";
    if (st.rtt_ms < 0) {
        out.col = kOlMuted;
        std::snprintf(out.text, sizeof(out.text), "NET  -- ms  %s", route);
        return out;
    }
    /* No answer for three probe periods, or the server has gone quiet: the number is stale. */
    const bool stale = st.link_suspect || st.reply_age_ms > 16000;
    out.col = stale ? kOlOr : (st.rtt_ms < 90) ? kOlOk : (st.rtt_ms < 180) ? kOlOr : kOlErr;
    std::snprintf(out.text, sizeof(out.text), "NET  %d ms%s  %s", st.rtt_ms, stale ? " ?" : "", route);
    return out;
}

void draw_top_bar_back_prompt(AcvUiDraw* ui, unsigned width, unsigned height,
                              const acv::TopBarGuideState& tb)
{
    if (!ui || !tb.visible || tb.slot_count <= 0) return;

    const float ar = acv::parse_rsx_aspect(std::getenv("RSX_ASPECT"));
    acv::PresentationRect upr{};
    if (!acv::compute_ui_presentation_rect(
            width, height, ar, &upr,
            rsx_d3d12_ui_letterbox_active() != 0,
            rsx_d3d12_ui_unstretch_active() != 0)) {
        return;
    }

    const float usx = upr.vw / 1280.0f;
    const float usy = upr.vh / 720.0f;
    const float s   = std::min(usx, usy);
    const int n = std::clamp(tb.slot_count, 0, acv::TopBarGuideState::kMaxSlots);

    for (int i = 0; i < n; ++i) {
        const acv::TopBarSlot& slot = tb.slots[i];
        if (!tb.modal_active && slot.hovered && slot.pad_bit != 0u) {
            const float rx = upr.ox + slot.rect.left * usx;
            const float ry = upr.oy + slot.rect.top  * usy;
            const float rw = (slot.rect.right - slot.rect.left) * usx;
            const float rh = (slot.rect.bottom - slot.rect.top) * usy;
            const float px = 5.0f * usx;
            const float py = 2.0f * usy;
            acv_ui_rect(ui, rx - px, ry - py, rw + 2.0f * px, rh + 2.0f * py, 0x78DCFF2Cu);
            acv_ui_border(ui, rx - px, ry - py, rw + 2.0f * px, rh + 2.0f * py,
                          std::max(1.0f, 1.0f * s), 0x8CE8FFCCu);
        }

        if (slot.is_back) {
            if (g_menu.tex_rmb_icon <= 0) {
                /* Square 104x104 canvas: renders ONLY the ergonomic mouse silhouette with the
                 * amber right-button highlight (no wide "RMB" text pill). ACV renders "Back"
                 * itself inside ShortKeyGuide's native Text_k slot (exact native font & size). */
                constexpr unsigned kIconSz = 104u;
                std::vector<uint8_t> rgba(static_cast<size_t>(kIconSz) * kIconSz * 4u, 0u);
                acv::glyph_rasterize_mouse_icon_rgba8(2, kIconSz, kIconSz, rgba.data());
                g_menu.tex_rmb_icon = acv_ui_tex_upload_rgba8(ui, 7, kIconSz, kIconSz, rgba.data());
            }
            if (g_menu.tex_rmb_icon > 0) {
                const float ic_cx = upr.ox + 0.5f * (slot.icon_rect.left + slot.icon_rect.right) * usx;
                const float ic_cy = upr.oy + 0.5f * (slot.icon_rect.top  + slot.icon_rect.bottom) * usy;
                const float ic_h_v = std::clamp((slot.icon_rect.bottom - slot.icon_rect.top) * 1.12f, 20.0f, 26.0f);
                const float iw = ic_h_v * usx;
                const float ih = ic_h_v * usy;
                const uint32_t itint = slot.hovered ? 0xFFFFFFFFu : 0xF0F4FAF4u;
                acv_ui_image(ui, g_menu.tex_rmb_icon,
                             ic_cx - 0.5f * iw, ic_cy - 0.5f * ih, iw, ih,
                             0.0f, 0.0f, 1.0f, 1.0f, itint);
            }
        }
    }
}

void draw_decoration_canvas_panel(AcvUiDraw* ui, unsigned width, unsigned height,
                                  const acv::DecorationOverlayState& d)
{
    if (!ui || d.mode == acv::DecorationEditMode::None || d.modal_active) return;

    const float ar = acv::parse_rsx_aspect(std::getenv("RSX_ASPECT"));
    acv::PresentationRect upr{};
    if (!acv::compute_ui_presentation_rect(
            width, height, ar, &upr,
            rsx_d3d12_ui_letterbox_active() != 0,
            rsx_d3d12_ui_unstretch_active() != 0)) {
        return;
    }

    acv::DecorToolButton btns[16]{};
    acv::UiSubRect panel{};
    const int nbtns = acv::build_decoration_toolbar(d.mode, d.emblem.flip_flags, btns, 16, &panel);
    if (panel.right <= panel.left || panel.bottom <= panel.top) return;

    const float usx = upr.vw / 1280.0f;
    const float usy = upr.vh / 720.0f;
    const float s   = std::min(usx, usy);
    auto vx = [&](float x) { return upr.ox + x * usx; };
    auto vy = [&](float y) { return upr.oy + y * usy; };

    const float px = vx(panel.left);
    const float py = vy(panel.top);
    const float pw = (panel.right - panel.left) * usx;
    const float ph = (panel.bottom - panel.top) * usy;

    /* Native ACV dark-slate framed panel matching EmblemParameter / @EmblemColorPalette above it. */
    acv_ui_rect_grad_v(ui, px, py, pw, ph, 0x0A1016F6u, 0x05090DFAu);
    acv_ui_border(ui, px, py, pw, ph, std::max(1.0f, 1.1f * s), 0x426474D8u);

    /* Slim title bar inside panel. */
    const float hh = 22.0f * usy;
    acv_ui_rect_grad_h(ui, px + 3.0f * usx, py + 3.0f * usy, pw - 6.0f * usx, hh, 0x1A2C38F0u, 0x0E1820E4u);
    acv_ui_rect(ui, px + 10.0f * usx, py + 11.0f * usy, 5.0f * s, 5.0f * s, kColTitleOrange);

    const char* title = (d.mode == acv::DecorationEditMode::EmblemEdit)    ? "EMBLEM CANVAS (KB+M)"
                      : (d.mode == acv::DecorationEditMode::EmblemPreview) ? "EMBLEM PREVIEW"
                      : (d.mode == acv::DecorationEditMode::DecalPaste)    ? "DECAL POSITIONING (KB+M)"
                                                                           : "DECAL PREVIEW";
    acv_ui_text_clipped(ui, px + 21.0f * usx, py + 6.5f * usy, 0.78f * s, pw * 0.48f, 0xD8E8F2F0u, title);

    char stat_buf[96]{};
    if (d.mode == acv::DecorationEditMode::EmblemEdit || d.mode == acv::DecorationEditMode::EmblemPreview) {
        const float deg = static_cast<float>(d.emblem.angle_fixed4) / 16.0f;
        const int sx_pct = static_cast<int>(std::lround(static_cast<double>(d.emblem.scale_x) * 100.0 / 32.0));
        const int sy_pct = static_cast<int>(std::lround(static_cast<double>(d.emblem.scale_y) * 100.0 / 32.0));
        std::snprintf(stat_buf, sizeof(stat_buf), "POS %+d,%+d  SZ %d%%/%d%%  ROT %.0f  ALPHA %d%%",
                      d.emblem.pos_x, d.emblem.pos_y, sx_pct, sy_pct, deg, d.emblem.opacity);
    } else {
        std::snprintf(stat_buf, sizeof(stat_buf), "DECAL SIZE %d x %d", d.decal_size_x, d.decal_size_y);
    }
    const float sw = acv_ui_text_width(stat_buf, 0.72f * s);
    acv_ui_text_clipped(ui, px + pw - sw - 10.0f * usx, py + 7.5f * usy, 0.72f * s, pw * 0.50f,
                        0x8CB8C8E0u, stat_buf);

    /* Clickable tool buttons (exact same rects as hit_test_decoration_toolbar). */
    for (int i = 0; i < nbtns; i++) {
        const auto& b = btns[i];
        const bool hov = (d.hovered_btn == b.action);
        const float bx = vx(b.rect.left);
        const float by = vy(b.rect.top);
        const float bw = (b.rect.right - b.rect.left) * usx;
        const float bh = (b.rect.bottom - b.rect.top) * usy;

        uint32_t bg_top = 0x13202AE6u;
        uint32_t bg_bot = 0x0B131AE8u;
        uint32_t brd    = 0x3A5868CCu;
        uint32_t fg     = 0xD8E6F0F4u;
        if (b.primary) {
            bg_top = hov ? 0xB8541AE8u : 0x7E3810DCu;
            bg_bot = hov ? 0x7A340CEEu : 0x4E2008E4u;
            brd    = hov ? 0xFFB058FFu : 0xE88230E0u;
            fg     = 0xFFF4E8FFu;
        } else if (b.active) {
            bg_top = hov ? 0x8E4A16E8u : 0x623210DCu;
            bg_bot = hov ? 0x5A2C0CEEu : 0x3C1E08E4u;
            brd    = 0xF0923CE8u;
            fg     = 0xFFE8C8FFu;
        } else if (hov) {
            bg_top = 0x203848EEu;
            bg_bot = 0x12222CEEu;
            brd    = 0x68CBE0F0u;
            fg     = 0xFFFFFFFFu;
        }
        acv_ui_rect_grad_v(ui, bx, by, bw, bh, bg_top, bg_bot);
        acv_ui_border(ui, bx, by, bw, bh, std::max(1.0f, 1.1f * s), brd);
        const float lsc = 0.78f * s;
        const float lw  = acv_ui_text_width(b.label, lsc);
        const float lx  = bx + std::max(3.0f * usx, (bw - lw) * 0.5f);
        const float ly  = by + (bh - 16.0f * lsc) * 0.5f;
        acv_ui_text_clipped(ui, lx, ly, lsc, bw - 6.0f * usx, fg, b.label);
    }

    /* Two-line compact mouse gesture legend inside the lower band of the panel. */
    if (d.mode == acv::DecorationEditMode::EmblemEdit) {
        const float ly1 = vy(512.0f);
        const float ly2 = vy(536.0f);
        acv_ui_text_clipped(ui, px + 14.0f * usx, ly1, 0.72f * s, pw - 24.0f * usx, 0xB8D0DCE6u,
                            "LMB DRAG: Move   |   RMB DRAG: Rotate (Shift: 15 deg)   |   MMB / CTRL+LMB: Stretch");
        acv_ui_text_clipped(ui, px + 14.0f * usx, ly2, 0.72f * s, pw - 24.0f * usx, 0x8AA6B6D8u,
                            "WHEEL: Scale   |   SHIFT+WHEEL: Rotate   |   CTRL+WHEEL: Opacity   |   ALT: Fine   |   Click RMB: Back");
    } else if (d.mode == acv::DecorationEditMode::DecalPaste) {
        const float ly1 = vy(516.0f);
        const float ly2 = vy(540.0f);
        acv_ui_text_clipped(ui, px + 14.0f * usx, ly1, 0.70f * s, pw - 24.0f * usx, 0xB8D0DCE6u,
                            "DRAG: LMB Pan / RMB Orbit (Shift: Roll)   |   STEP: Arrows Pan / Q,E Yaw / R,F Pitch / [,] Roll");
        acv_ui_text_clipped(ui, px + 14.0f * usx, ly2, 0.70f * s, pw - 24.0f * usx, 0x8AA6B6D8u,
                            "WHEEL or -/=: Zoom   |   SHIFT+WHEEL: Size   |   CTRL/ALT+WHEEL: X/Y   |   SHIFT: Fine Step");
    }
}

void draw_perf_monitor_overlay(AcvUiDraw* ui, unsigned width, unsigned height,
                               int level, unsigned cold_pso, bool shader_busy)
{
    if (!ui || level <= acv::kPerfOverlayOff) return;
    const float sx = static_cast<float>(width) / 1280.0f;
    const float sy = static_cast<float>(height) / 720.0f;
    const float s  = std::min(sx, sy);
    const float ox = 0.0f;
    const float oy = 0.0f;

    const acv::FpsTelemetry tel = acv::fps_get_telemetry();
    const bool fps60 = (g_menu.perf_fps60_fast.load(std::memory_order_acquire) != 0);
    const float target_fps = fps60 ? 60.0f : 30.0f;
    const float target_ms  = 1000.0f / target_fps;

    auto fps_color = [&](float v) -> uint32_t {
        if (!tel.valid || v <= 0.1f) return kColCyanSoft;
        if (v >= target_fps * 0.92f) return kOlOk;
        if (v >= target_fps * 0.72f) return kOlOr;
        return kOlErr;
    };
    auto ft_color = [&](float ms) -> uint32_t {
        if (ms <= target_ms * 1.15f) return kOlOk;
        if (ms <= target_ms * 1.55f) return kOlOr;
        return kOlErr;
    };

    const uint32_t main_col = fps_color(tel.fps);
    const float bx = ox + 16.0f * s;
    const float by = oy + 16.0f * s;

    if (level == acv::kPerfOverlayFps) {
        const float bw = 96.0f * s;
        const float bh = 26.0f * s;
        acv_ui_rect(ui, bx, by, bw, bh, 0x080D14CCu);
        acv_ui_border(ui, bx, by, bw, bh, std::max(1.0f, 1.1f * s), kOlLineHi);
        acv_ui_rect(ui, bx, by, 3.0f * s, bh, main_col);
        char buf[32];
        if (tel.valid) std::snprintf(buf, sizeof(buf), "%3.0f FPS", tel.fps);
        else           std::snprintf(buf, sizeof(buf), " -- FPS");
        acv_ui_text_clipped(ui, bx + 10.0f * s, by + 6.0f * s, 0.86f * s, bw - 14.0f * s, main_col, buf);
        return;
    }

    auto draw_graph = [&](float gx, float gy, float gw, float gh) {
        acv_ui_rect(ui, gx, gy, gw, gh, 0x05090FE0u);
        acv_ui_border(ui, gx, gy, gw, gh, std::max(1.0f, 1.0f * s), kOlLine);
        const float scale_max = std::max(fps60 ? 36.0f : 50.0f,
                                         std::min(100.0f, tel.frametime_max_ms * 1.15f));
        /* Target frame-time reference lines (16.7ms green-dim, 33.3ms amber-dim). */
        auto draw_ref = [&](float ref_ms, uint32_t col) {
            if (ref_ms >= scale_max) return;
            const float ry = gy + gh - (ref_ms / scale_max) * (gh - 2.0f * s) - 1.0f * s;
            acv_ui_rect(ui, gx + 1.0f * s, ry, gw - 2.0f * s, std::max(1.0f, 1.0f * s), col);
        };
        draw_ref(16.67f, 0x4CD97B48u);
        draw_ref(33.33f, 0xFF8A2A48u);

        if (tel.history_count <= 0) return;
        const int slots = acv::FpsTelemetry::kGraphSamples;
        const float inner_w = gw - 4.0f * s;
        const float inner_h = gh - 4.0f * s;
        const float step = inner_w / static_cast<float>(slots);
        const float bar_w = std::max(1.0f, step - std::max(0.5f, 0.6f * s));
        const int start_slot = slots - tel.history_count;
        for (int i = 0; i < tel.history_count; ++i) {
            const float ms = tel.history_ms[i];
            const float frac = std::clamp(ms / scale_max, 0.04f, 1.0f);
            const float bh = std::max(1.5f, frac * inner_h);
            const float rx = gx + 2.0f * s + static_cast<float>(start_slot + i) * step;
            const float ry = gy + gh - 2.0f * s - bh;
            acv_ui_rect(ui, rx, ry, bar_w, bh, ft_color(ms));
        }
    };

    const NetHudLine net = net_hud_line();

    if (level == acv::kPerfOverlayCompact) {
        const float bw = 224.0f * s;
        const float bh = (net.show ? 76.0f : 60.0f) * s;
        acv_ui_rect(ui, bx, by, bw, bh, 0x080D14D0u);
        acv_ui_border(ui, bx, by, bw, bh, std::max(1.0f, 1.2f * s), kOlLineHi);
        acv_ui_rect(ui, bx, by, 3.0f * s, bh, main_col);

        char b_fps[24], b_ft[24], b_low[24];
        if (tel.valid) {
            std::snprintf(b_fps, sizeof(b_fps), "%4.1f FPS", tel.fps);
            std::snprintf(b_ft,  sizeof(b_ft),  "%4.1fms", tel.frametime_ms);
            std::snprintf(b_low, sizeof(b_low), "1%% %2.0f", tel.fps_1pct_low);
        } else {
            std::snprintf(b_fps, sizeof(b_fps), "--.- FPS");
            std::snprintf(b_ft,  sizeof(b_ft),  "--.-ms");
            std::snprintf(b_low, sizeof(b_low), "1%% --");
        }
        acv_ui_text_clipped(ui, bx + 10.0f * s,  by + 7.0f * s, 0.84f * s, 82.0f * s, main_col, b_fps);
        acv_ui_text_clipped(ui, bx + 98.0f * s,  by + 7.0f * s, 0.80f * s, 58.0f * s, kColCyanSoft, b_ft);
        acv_ui_text_clipped(ui, bx + 162.0f * s, by + 7.0f * s, 0.80f * s, 56.0f * s,
                            fps_color(tel.fps_1pct_low), b_low);
        draw_graph(bx + 10.0f * s, by + 28.0f * s, bw - 18.0f * s, 24.0f * s);
        if (net.show) {
            acv_ui_text_clipped(ui, bx + 10.0f * s, by + 57.0f * s, 0.74f * s, bw - 18.0f * s, net.col, net.text);
        }
        return;
    }

    /* Level 3 (Detailed): FPS, 1% low, avg/max frame time, 60-sample graph, render/shader summary. */
    const float bw = 296.0f * s;
    const float bh = (net.show ? 131.0f : 114.0f) * s;
    acv_ui_rect_grad_v(ui, bx, by, bw, bh, 0x0C131CD8u, 0x060A10E0u);
    acv_ui_border(ui, bx, by, bw, bh, std::max(1.0f, 1.2f * s), kColCyan);
    acv_ui_rect(ui, bx, by, 4.0f * s, bh, main_col);

    char l_fps[32], l_low[32], l_cap[20], l_ft[64], l_meta[96];
    if (tel.valid) {
        std::snprintf(l_fps, sizeof(l_fps), "%4.1f FPS", tel.fps);
        std::snprintf(l_low, sizeof(l_low), "1%% LOW %4.1f", tel.fps_1pct_low);
        std::snprintf(l_ft,  sizeof(l_ft),  "FT %4.1fms  MAX %4.1fms  VSYNC %s",
                      tel.frametime_ms, tel.frametime_max_ms,
                      g_menu.perf_vsync_fast.load(std::memory_order_acquire) ? "ON" : "OFF");
    } else {
        std::snprintf(l_fps, sizeof(l_fps), "--.- FPS");
        std::snprintf(l_low, sizeof(l_low), "1%% LOW --.-");
        std::snprintf(l_ft,  sizeof(l_ft),  "FT --.-ms  MAX --.-ms  VSYNC %s",
                      g_menu.perf_vsync_fast.load(std::memory_order_acquire) ? "ON" : "OFF");
    }
    const int vblank_mhz = acv::fps_get_target_vblank_mhz();
    std::snprintf(l_cap, sizeof(l_cap), "CAP %d",
                  !fps60 ? 30 : (vblank_mhz >= 120000 ? 120 : (vblank_mhz >= 90000 ? 90 : 60)));

    const int sc = g_menu.perf_rsx_scale_fast.load(std::memory_order_acquire);
    const auto am = static_cast<acv::AspectMode>(g_menu.perf_aspect_fast.load(std::memory_order_acquire));
    const int gp = g_menu.perf_preset_fast.load(std::memory_order_acquire);
    const char* gp_short = (gp == acv::kGraphicsPresetSteamDeck) ? "DECK"
                         : (gp == acv::kGraphicsPresetBalanced)  ? "BAL"
                         : (gp == acv::kGraphicsPresetHigh)      ? "HIGH" : "CUST";
    std::snprintf(l_meta, sizeof(l_meta), "%d%% | %s | %s | PSO %u%s",
                  sc, acv::aspect_mode_short_label(am), gp_short, cold_pso,
                  shader_busy ? " *" : "");

    acv_ui_text_clipped(ui, bx + 12.0f * s,  by + 8.0f * s,  0.96f * s, 96.0f * s, main_col, l_fps);
    acv_ui_text_clipped(ui, bx + 114.0f * s, by + 10.0f * s, 0.80f * s, 110.0f * s,
                        fps_color(tel.fps_1pct_low), l_low);
    acv_ui_text_clipped(ui, bx + 230.0f * s, by + 10.0f * s, 0.78f * s, 58.0f * s, kColTitleOrange, l_cap);
    acv_ui_text_clipped(ui, bx + 12.0f * s,  by + 30.0f * s, 0.76f * s, bw - 20.0f * s, kOlFg, l_ft);
    draw_graph(bx + 12.0f * s, by + 48.0f * s, bw - 22.0f * s, 40.0f * s);
    acv_ui_text_clipped(ui, bx + 12.0f * s,  by + 93.0f * s, 0.74f * s, bw - 20.0f * s,
                        shader_busy ? kColTitleOrange : kOlMuted, l_meta);
    if (net.show) {
        acv_ui_text_clipped(ui, bx + 12.0f * s, by + 110.0f * s, 0.74f * s, bw - 20.0f * s, net.col, net.text);
    }
}

void overlay_frame(void* /*user*/, void* back_buffer, unsigned index,
                   unsigned width, unsigned height)
{
    if (!back_buffer || !width || !height) return;
    acv::fps_record_present_frame();
    acv::camera_update_window_size(width, height);
    acvd_playtime_flush(true);

    /* Clicking both analog sticks (L3 + R3) toggles the in-game overlay on the window thread. */
    if (acv::input_poll_stick_chord_toggle()) {
        acv::input_post_overlay_toggle(rsx_d3d12_hwnd());
    }

    /* Drive OveredV Mini-XMB social presence + room sync + auto-open on ACV Profile / Invite GUI. */
    acv::social_tick(g_menu.visible_fast.load(std::memory_order_acquire) != 0);
    const auto np_gui = acv::social_take_pending_gui_open();
    if (np_gui.kind != acv::PendingNpGuiKind::None) {
        const bool has_pad = acv::input_has_connected_gamepad(false);
        bool opened_gui = false;
        std::string poll_host;
        {
            std::lock_guard<std::mutex> life_lk(g_menu.osk_lifecycle_mtx);
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            if (g_menu.mode == Mode::InGameHidden || g_menu.mode == Mode::InGameOverlay) {
                g_menu.mode = Mode::InGameOverlay;
                g_menu.overlay_page = acv::kOverlayPageOnline;
                g_menu.modal = ModalKind::None;
                g_menu.modal_err.clear();
                g_menu.social_focus_pilot = np_gui.target_online_id;
                g_menu.social_invite_mode = (np_gui.kind == acv::PendingNpGuiKind::Invite);
                g_menu.social_invite_room_id = np_gui.room_id;
                g_menu.social_invite_sent = false;
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.nav.reset(has_pad);
                if (g_menu.social_invite_mode) {
                    g_menu.nav.focus_target(ACT_SOCIAL_SUBTAB, 0);
                    set_status_locked("Select an online friend below to send a room invite (or close with B / ESC)");
                } else {
                    g_menu.nav.focus_target(ACT_SOCIAL_CARD_CLOSE, 0);
                    set_status_locked("Viewing Pilot Card for '" + np_gui.target_online_id + "' (press B / ESC to return to ACV)");
                }
                g_menu.pad_repeater.arm_suppress_on_next_poll();
                g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
                g_menu.visible_fast.store(1, std::memory_order_release);
                poll_host = map_host_for_cfg(g_menu.cfg);
                opened_gui = true;
            }
        }
        if (opened_gui) {
            acv::social_request_presence_now();
            start_tactical_map_fetch_for_host(poll_host);
            acv::input_set_overlay_visible(true, rsx_d3d12_hwnd());
            rsx_d3d12_overlay_repaint(1);
            rsx_d3d12_overlay_wake();
        } else {
            /* Never let ACV hang waiting on an NP GUI if we're in OSK/Preboot. */
            acv::social_finish_active_gui(false);
        }
    }

    if (!g_menu.visible_fast.load(std::memory_order_acquire)) {
        poll_pad_release_guard_unlocked();
        const acv::AimReticleState ret = acv::input_get_aim_reticle();
        const acv::UiHoverOverlay  hov = ui_mouse_debug_on()
            ? acv::ui_mouse_get_hover_overlay() : acv::UiHoverOverlay{};
        const bool show_welcome_bar = acv::welcome_is_active_now();
        acv::SocialSnapshot ssnap;
        bool show_toast = false;
        size_t unread_total = 0;
        if (acv::social_has_hud_alert()) {
            ssnap = acv::social_get_snapshot();
            show_toast = ssnap.toast.active;
            unread_total = ssnap.unread_invites + ssnap.unread_friend_requests;
        }
        const bool show_pip = (!show_toast && unread_total > 0);

        /* First-run shader compile corner toast (latched on cold PSO bursts; never blocks gameplay). */
        static unsigned s_last_cold_pso = 0u;
        static unsigned s_burst_pso     = 0u;
        static uint64_t s_shader_until  = 0u;
        static uint64_t s_shader_bump   = 0u;
        static bool     s_shader_armed  = true;
        const uint64_t  now_sh = now_steady_ms();
        const unsigned  cur_cold = rsx_d3d12_shader_cold_compiles();
        const bool      sh_busy  = (rsx_d3d12_shader_busy() != 0);
        const unsigned  cold_delta = (cur_cold >= s_last_cold_pso) ? (cur_cold - s_last_cold_pso) : 0u;
        s_last_cold_pso = cur_cold;
        if (sh_busy) {
            s_shader_until = now_sh + 1500u;
            s_shader_bump  = now_sh;
        }
        if (cold_delta > 0u) {
            if (!s_shader_armed) {
                if (s_shader_bump == 0u || now_sh > s_shader_bump + 2000u) s_burst_pso = cold_delta;
                else s_burst_pso += cold_delta;
                if (s_burst_pso >= 4u) s_shader_armed = true;
            }
            if (s_shader_armed) {
                s_shader_until = now_sh + 1500u;
            }
            s_shader_bump = now_sh;
        } else if (s_shader_armed && s_shader_bump != 0u && now_sh > s_shader_bump + 8000u) {
            s_shader_armed = false;
            s_burst_pso    = 0u;
        }
        const bool show_shader_toast = (now_sh < s_shader_until);
        const bool show_shot_toast = (now_sh < g_menu.shot_toast_until_ms.load(std::memory_order_acquire));
        const int  perf_lvl = g_menu.perf_overlay_fast.load(std::memory_order_acquire);
        const bool show_perf = (perf_lvl > acv::kPerfOverlayOff);
        const bool kbm_prompts = (acv::glyphs_active_scheme() == acv::GlyphScheme::Kbm);
        const acv::TopBarGuideState top_bar = acv::ui_mouse_get_top_bar_guide();
        bool show_top_back = false;
        if (top_bar.visible) {
            const int ntb = std::clamp(top_bar.slot_count, 0, acv::TopBarGuideState::kMaxSlots);
            for (int i = 0; i < ntb; ++i) {
                if (top_bar.slots[i].is_back || (!top_bar.modal_active && top_bar.slots[i].hovered)) {
                    show_top_back = true;
                    break;
                }
            }
        }
        const acv::DecorationOverlayState decor = kbm_prompts
            ? acv::ui_mouse_get_decoration_overlay() : acv::DecorationOverlayState{};
        const bool show_decor = (decor.mode != acv::DecorationEditMode::None && !decor.modal_active);

        static const bool s_has_shot_trig = []() {
            const char* e = std::getenv("ACV_OVERLAY_SHOT_TRIGGER");
            return e && e[0] != '\0';
        }();
        if (!ret.visible && !(hov.active && hov.has_hit) && !show_welcome_bar &&
            !show_toast && !show_pip && !show_shader_toast && !show_shot_toast && !show_perf &&
            !show_top_back && !show_decor && !s_has_shot_trig) {
            if (g_menu.ac_preview || g_menu.acvd_preview) {
                std::lock_guard<std::mutex> lk(g_menu.mtx);
                release_ac_3d_preview_render_thread_locked();
                release_acvd_3d_preview_render_thread_locked();
            }
            return;
        }
        if (g_menu.ac_preview || g_menu.acvd_preview) {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            release_ac_3d_preview_render_thread_locked();
            release_acvd_3d_preview_render_thread_locked();
        }
        if (!g_menu.ui) {
            g_menu.ui = acv_ui_create(rsx_d3d12_device(), rsx_d3d12_queue(), rsx_d3d12_back_buffer_count());
            if (!g_menu.ui) return;
        }
        acv_ui_begin(g_menu.ui, width, height);
        if (show_top_back) {
            draw_top_bar_back_prompt(g_menu.ui, width, height, top_bar);
        }
        if (show_decor) {
            draw_decoration_canvas_panel(g_menu.ui, width, height, decor);
        }
        if (ret.visible || (hov.active && hov.has_hit)) {
            draw_hud_cursors(g_menu.ui, width, height, ret, hov);
        }
        if (show_perf) {
            draw_perf_monitor_overlay(g_menu.ui, width, height, perf_lvl, cur_cold, sh_busy);
        }
        if (show_shader_toast) {
            const float sx = static_cast<float>(width) / 1280.0f;
            const float sy = static_cast<float>(height) / 720.0f;
            const float s  = std::min(sx, sy);
            const float ox = (static_cast<float>(width)  - 1280.0f * s) * 0.5f;
            const float oy = (static_cast<float>(height) -  720.0f * s) * 0.5f;
            const float tx = ox + 18.0f * s;
            const float ty = oy + 676.0f * s;
            const float tw = 216.0f * s;
            const float th = 28.0f * s;
            acv_ui_rect(g_menu.ui, tx, ty, tw, th, 0x0A1018CCu);
            acv_ui_border(g_menu.ui, tx, ty, tw, th, std::max(1.0f, 1.2f * s), kColCyan);
            acv_ui_rect(g_menu.ui, tx, ty, 4.0f * s, th, kColTitleOrange);
            const char* dots = ((now_sh / 350u) % 3u == 0u) ? "." : (((now_sh / 350u) % 3u == 1u) ? ".." : "...");
            char sbuf[96];
            std::snprintf(sbuf, sizeof(sbuf), "COMPILING SHADERS%s", dots);
            acv_ui_text_clipped(g_menu.ui, tx + 12.0f * s, ty + 7.0f * s, 0.80f * s,
                                tw - 18.0f * s, kColCyanSoft, sbuf);
        }
        if (show_shot_toast) {
            std::string smsg;
            bool serr = false;
            {
                std::lock_guard<std::mutex> slk(g_menu.shot_toast_mtx);
                smsg = g_menu.shot_toast_msg;
                serr = g_menu.shot_toast_err;
            }
            if (!smsg.empty()) {
                const float sx = static_cast<float>(width) / 1280.0f;
                const float sy = static_cast<float>(height) / 720.0f;
                const float s  = std::min(sx, sy);
                const float ox = (static_cast<float>(width)  - 1280.0f * s) * 0.5f;
                const float oy = (static_cast<float>(height) -  720.0f * s) * 0.5f;
                const float tx = ox + 18.0f * s;
                const float ty = oy + (show_shader_toast ? 640.0f : 676.0f) * s;
                const float tw = 380.0f * s;
                const float th = 28.0f * s;
                const uint32_t acc = serr ? kOlErr : kOlOk;
                acv_ui_rect(g_menu.ui, tx, ty, tw, th, 0x0A1018D8u);
                acv_ui_border(g_menu.ui, tx, ty, tw, th, std::max(1.0f, 1.2f * s), acc);
                acv_ui_rect(g_menu.ui, tx, ty, 4.0f * s, th, acc);
                acv_ui_text_clipped(g_menu.ui, tx + 12.0f * s, ty + 7.0f * s, 0.78f * s,
                                    tw - 18.0f * s, acc, smsg.c_str());
            }
        }
        if (show_toast || show_pip) {
            const float sx = static_cast<float>(width) / 1280.0f;
            const float sy = static_cast<float>(height) / 720.0f;
            const float s  = std::min(sx, sy);
            const float ox = (static_cast<float>(width)  - 1280.0f * s) * 0.5f;
            const float oy = (static_cast<float>(height) -  720.0f * s) * 0.5f;
            auto px = [&](float x) { return ox + x * s; };
            auto py = [&](float y) { return oy + y * s; };
            const bool use_pad_hint = !g_menu.cfg.kbm_enabled || acv::input_has_connected_gamepad(false);
            const bool ps_hint = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation);
            const char* hint_key = (use_pad_hint && g_menu.cfg.overlay_pad_shortcut != acv::OverlayPadShortcut::Off)
                ? acv::overlay_pad_shortcut_short_hint(g_menu.cfg.overlay_pad_shortcut, ps_hint)
                : "ESC";

            if (show_toast) {
                const bool is_fr = (ssnap.toast.kind == acv::SocialToastKind::FriendRequest);
                const uint32_t acc = is_fr ? kColCyan : kColTitleOrange;
                const float tx = 816.0f, ty = 16.0f, tw = 446.0f, th = 62.0f;
                acv_ui_rect_grad_v(g_menu.ui, px(tx), py(ty), tw * s, th * s, 0x16202CE4u, 0x090D14ECu);
                acv_ui_border(g_menu.ui, px(tx), py(ty), tw * s, th * s, std::max(1.2f, 1.5f * s), acc);
                acv_ui_rect(g_menu.ui, px(tx), py(ty), 5.0f * s, th * s, acc);
                char detail_buf[160];
                if (ssnap.toast.queued_more > 0) {
                    std::snprintf(detail_buf, sizeof(detail_buf), "%s  |  [%s] Menu (+%zu)",
                                  ssnap.toast.detail.c_str(), hint_key, ssnap.toast.queued_more);
                } else {
                    std::snprintf(detail_buf, sizeof(detail_buf), "%s  |  [%s] Online & Friends",
                                  ssnap.toast.detail.c_str(), hint_key);
                }
                acv_ui_text_clipped(g_menu.ui, px(tx + 15.0f), py(ty + 10.0f), 0.94f * s, (tw - 26.0f) * s,
                                    acc, ssnap.toast.title.c_str());
                acv_ui_text_clipped(g_menu.ui, px(tx + 15.0f), py(ty + 35.0f), 0.86f * s, (tw - 26.0f) * s,
                                    kColCyanSoft, detail_buf);
            } else {
                /* Subtle non-blocking corner pip after toast fades; clears when Online & Friends opens */
                const bool has_inv = (ssnap.unread_invites > 0);
                const uint32_t acc = has_inv ? kColTitleOrange : kColCyan;
                char pip[64];
                if (ssnap.unread_invites > 0 && ssnap.unread_friend_requests > 0) {
                    std::snprintf(pip, sizeof(pip), "%zu INV / %zu REQ  [%s]",
                                  ssnap.unread_invites, ssnap.unread_friend_requests, hint_key);
                } else if (ssnap.unread_invites > 0) {
                    std::snprintf(pip, sizeof(pip), "%zu INVITE%s  [%s]",
                                  ssnap.unread_invites, ssnap.unread_invites == 1 ? "" : "S", hint_key);
                } else {
                    std::snprintf(pip, sizeof(pip), "%zu FRIEND REQ  [%s]",
                                  ssnap.unread_friend_requests, hint_key);
                }
                const float pw_pip = 212.0f, ph_pip = 28.0f;
                const float tx = 1262.0f - pw_pip, ty = 16.0f;
                acv_ui_rect(g_menu.ui, px(tx), py(ty), pw_pip * s, ph_pip * s, 0x0A1018CCu);
                acv_ui_border(g_menu.ui, px(tx), py(ty), pw_pip * s, ph_pip * s, std::max(1.0f, 1.2f * s), acc);
                acv_ui_rect(g_menu.ui, px(tx), py(ty), 4.0f * s, ph_pip * s, acc);
                acv_ui_text_clipped(g_menu.ui, px(tx + 12.0f), py(ty + 7.0f), 0.84f * s, (pw_pip - 18.0f) * s,
                                    acc, pip);
            }
        }
        acv_ui_end_and_submit(g_menu.ui, back_buffer, index, width, height);
        return;
    }

    if (!g_menu.ui) {
        g_menu.ui = acv_ui_create(rsx_d3d12_device(), rsx_d3d12_queue(), rsx_d3d12_back_buffer_count());
        if (!g_menu.ui) return;
    }

    bool is_preboot = false;
    bool is_rebind_gp = false;
    uint64_t rebind_gp_gen = 0;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode == Mode::InGameHidden) return;
        is_preboot = (g_menu.mode == Mode::PrebootMenu);
        is_rebind_gp = (g_menu.modal == ModalKind::RebindGamepad);
        if (is_rebind_gp) rebind_gp_gen = g_menu.rebind_gp_session_gen;
    }

    /* Poll physical gamepads outside g_menu.mtx so SDL/XInput never nests inside UI locks. */
    const uint32_t raw_pad = acv::input_poll_menu_gamepad_raw(is_preboot);
    const uint16_t raw_gp_btns = is_rebind_gp ? acv::input_poll_raw_gamepad_buttons(is_preboot) : 0u;
    const uint64_t now_us  = acv::input_now_us();

    bool need_restart = false;
    bool restart_clear_pad_keys = false;
    bool resume_overlay_req = false;
    std::string restart_savedata_dir;
    std::string open_url_req;
    int osk_finish_req = 0;
    uint64_t osk_finish_gen = 0;

    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode == Mode::InGameHidden) return;
        is_preboot = (g_menu.mode == Mode::PrebootMenu);

        if (g_menu.modal == ModalKind::RebindGamepad) {
            /* Only consume a sample captured for this exact modal session; prevents a race
             * where the window thread opens RebindGamepad after our first lock and a stale
             * placeholder 0 clears rebind_gp_wait_release prematurely. */
            if (is_rebind_gp && rebind_gp_gen == g_menu.rebind_gp_session_gen) {
                constexpr uint16_t kCancelChord = 0x0001u | 0x0008u; /* Select + Start */
                constexpr uint64_t kChordWindowUs = 280000ull;       /* 280ms to complete chord */
                auto commit_gp_bit_locked = [&](int bit) {
                    const char* host_btn = acv::pad_bit_to_button_name(bit);
                    if (host_btn && *host_btn) {
                        apply_gamepad_rebind_locked(g_menu.rebind_action_idx, host_btn);
                    }
                    close_modal_locked();
                    g_menu.pad_repeater.arm_suppress_on_next_poll();
                    restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
                };
                if (g_menu.rebind_gp_wait_release) {
                    if (raw_gp_btns == 0u) g_menu.rebind_gp_wait_release = false;
                } else if ((raw_gp_btns & kCancelChord) == kCancelChord) {
                    close_modal_locked();
                    g_menu.pad_repeater.arm_suppress_on_next_poll();
                    restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
                } else if (g_menu.rebind_gp_pending_bit >= 0) {
                    const uint16_t pmask = static_cast<uint16_t>(1u << g_menu.rebind_gp_pending_bit);
                    const bool released = (raw_gp_btns & pmask) == 0u;
                    const bool expired  = (now_us >= g_menu.rebind_gp_pending_since_us &&
                                           (now_us - g_menu.rebind_gp_pending_since_us) >= kChordWindowUs);
                    if (released || expired) {
                        commit_gp_bit_locked(g_menu.rebind_gp_pending_bit);
                    }
                } else if (raw_gp_btns != 0u) {
                    if (raw_gp_btns == 0x0001u || raw_gp_btns == 0x0008u) {
                        /* Defer binding solo Select or Start briefly so Start+Select across
                         * adjacent frames reliably cancels instead of saving one of them. */
                        g_menu.rebind_gp_pending_bit = (raw_gp_btns == 0x0001u) ? 0 : 3;
                        g_menu.rebind_gp_pending_since_us = now_us;
                    } else {
                        for (int bit = 0; bit < 16; ++bit) {
                            if ((raw_gp_btns & (1u << bit)) != 0u) {
                                commit_gp_bit_locked(bit);
                                break;
                            }
                        }
                    }
                }
            }
        } else {
            const uint32_t triggered = g_menu.pad_repeater.poll(raw_pad, now_us);
            if (acv::shader_prework_status(nullptr, nullptr, 0)) {
                if ((triggered & acv::kMenuPadCancel) != 0u) {
                    acv::shader_prework_skip();
                }
            } else if (triggered != acv::kMenuPadNone) {
                apply_menu_nav_locked(
                    triggered, &osk_finish_req, &osk_finish_gen, &resume_overlay_req,
                    (triggered & acv::kMenuPadDirMask & ~g_menu.pad_repeater.fresh_directions()) == 0);
                need_restart = g_menu.restart_requested;
                if (need_restart) {
                    restart_savedata_dir = g_menu.cfg.default_savedata_dir;
                    restart_clear_pad_keys = !g_menu.cfg.user_pad_keys_override;
                }
                if (!g_menu.pending_open_url.empty()) {
                    open_url_req = std::move(g_menu.pending_open_url);
                    g_menu.pending_open_url.clear();
                }
            }
        }

        g_menu.last_win_w = width;
        g_menu.last_win_h = height;
        g_menu.hits.clear();
        g_menu.focus_items.clear();

        const float sx = static_cast<float>(width) / 1280.0f;
        const float sy = static_cast<float>(height) / 720.0f;
        const float s = std::min(sx, sy);
        const float ox = (static_cast<float>(width) - 1280.0f * s) * 0.5f;
        const float oy = (static_cast<float>(height) - 720.0f * s) * 0.5f;

        /* Advance frame-rate-independent UI animations & scroll inertia */
        const uint64_t anim_now = now_steady_ms();
        if (g_menu.modal == ModalKind::DisplayRevertConfirm && g_menu.disp_revert_active &&
            anim_now >= g_menu.disp_revert_deadline_ms) {
            revert_display_change_locked();
            g_menu.modal = ModalKind::None;
            restore_focus_after_modal_locked(g_menu.nav.pad_focus_active());
        }
        const float dt = (g_menu.anim_last_ms == 0ull || anim_now <= g_menu.anim_last_ms)
            ? (1.0f / 60.0f)
            : std::clamp(static_cast<float>(anim_now - g_menu.anim_last_ms) * 0.001f, 0.001f, 0.05f);
        g_menu.anim_last_ms = anim_now;
        g_menu.screen_anim_t = std::min(1.0f, g_menu.screen_anim_t + dt / 0.24f);
        g_menu.tab_anim_t    = std::min(1.0f, g_menu.tab_anim_t    + dt / 0.16f);
        g_menu.modal_anim_t  = std::min(1.0f, g_menu.modal_anim_t  + dt / 0.18f);
        const float earth_target = (g_menu.preboot_screen == PrebootScreen::GameHub)    ? 0.58f
                                 : (g_menu.preboot_screen == PrebootScreen::PlaySelect) ? 0.28f : 0.22f;
        const float lerp_k = 1.0f - std::exp(-dt * 10.0f);
        g_menu.earth_opacity_cur += (earth_target - g_menu.earth_opacity_cur) * lerp_k;
        g_menu.ui_lerp_k = 1.0f - std::exp(-dt * 12.0f);
        const float scroll_k = 1.0f - std::exp(-dt * 16.0f);
        g_menu.indep_save_scroll += (g_menu.indep_save_scroll_target - g_menu.indep_save_scroll) * scroll_k;
        if (std::fabs(g_menu.indep_save_scroll_target - g_menu.indep_save_scroll) < 0.25f) {
            g_menu.indep_save_scroll = g_menu.indep_save_scroll_target;
        }

        int active_tip_action = ACT_NONE;
        int active_tip_param = 0;
        bool active_tip_stepper = false;
        float active_tip_x = 0.0f, active_tip_y = 0.0f, active_tip_w = 0.0f, active_tip_h = 0.0f;
        DrawCtx d;
        d.ui = g_menu.ui;
        d.sx = sx;
        d.sy = sy;
        d.s  = s;
        d.ox = ox;
        d.oy = oy;
        d.text_scale = static_cast<float>(std::clamp(g_menu.ui_scale_fast.load(std::memory_order_acquire), 90, 125)) / 100.0f;
        d.mx = (g_menu.mouse_x - ox) / s;
        d.my = (g_menu.mouse_y - oy) / s;
        d.hits = &g_menu.hits;
        d.focus_items = &g_menu.focus_items;
        d.nav = &g_menu.nav;
        d.active_tip_action = &active_tip_action;
        d.active_tip_param = &active_tip_param;
        d.active_tip_stepper = &active_tip_stepper;
        d.active_tip_x = &active_tip_x;
        d.active_tip_y = &active_tip_y;
        d.active_tip_w = &active_tip_w;
        d.active_tip_h = &active_tip_h;

        acv_ui_begin(g_menu.ui, width, height);
        if (g_menu.mode == Mode::PrebootMenu) {
            ensure_launcher_art_locked(g_menu.ui);
            tick_ac_3d_preview_locked(index, anim_now);
            tick_acvd_3d_preview_locked(index, anim_now);
            draw_preboot_menu_locked(d, width, height);
        } else if (g_menu.mode == Mode::InGameOverlay) {
            draw_ingame_overlay_locked(d, width, height);
        } else if (g_menu.mode == Mode::InGameOsk) {
            draw_ingame_osk_locked(d, width, height);
        }
        /* Update hover dwell timer & draw delayed floating hover tooltip + transient toast on top */
        static float s_last_mx = -1.0f, s_last_my = -1.0f;
        if (std::fabs(g_menu.mouse_x - s_last_mx) > 1.5f || std::fabs(g_menu.mouse_y - s_last_my) > 1.5f) {
            s_last_mx = g_menu.mouse_x;
            s_last_my = g_menu.mouse_y;
            if (active_tip_action != ACT_NONE) {
                g_menu.hover_tip_armed = true;
                g_menu.hover_tip_since_ms = anim_now;
            }
        }
        if (active_tip_action != g_menu.hover_tip_action || active_tip_param != g_menu.hover_tip_param) {
            if (active_tip_action != ACT_NONE &&
                (g_menu.hover_tip_action != ACT_NONE || g_menu.nav.pad_focus_active())) {
                g_menu.hover_tip_armed = true;
            } else if (active_tip_action == ACT_NONE) {
                g_menu.hover_tip_armed = false;
            }
            g_menu.hover_tip_action = active_tip_action;
            g_menu.hover_tip_param = active_tip_param;
            g_menu.hover_tip_stepper = active_tip_stepper;
            g_menu.hover_tip_since_ms = anim_now;
        }
        if (active_tip_action != ACT_NONE) {
            g_menu.hover_tip_x = active_tip_x;
            g_menu.hover_tip_y = active_tip_y;
            g_menu.hover_tip_w = active_tip_w;
            g_menu.hover_tip_h = active_tip_h;
        }
        if (g_menu.mode == Mode::PrebootMenu || g_menu.mode == Mode::InGameOverlay) {
            float sh_frac = 0.0f;
            char  sh_line[192] = {};
            if (acv::shader_prework_status(&sh_frac, sh_line, sizeof(sh_line))) {
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                active_tip_action = ACT_NONE;
                d.rect(0.0f, 0.0f, 1280.0f, 720.0f, 0x04070CDCu);
                const float mx = 310.0f, my = 228.0f, mw = 660.0f, mh = 252.0f;
                d.grad(mx, my, mw, mh, 0x131F2DF8u, 0x080D14FAu);
                d.acv_chamfer_frame(mx, my, mw, mh, 14.0f, kColTitleOrange);
                d.acv_section_header(mx + 20.0f, my + 16.0f, mw - 40.0f, 30.0f,
                                     "OVEREDV // OPTIMIZING SHADERS", kColTitleOrange, 0.96f);
                d.text(mx + 24.0f, my + 60.0f, 0.84f, kOlFg,
                       "Precompiling shaders & pipeline cache for stutter-free combat", mw - 48.0f);
                d.text(mx + 24.0f, my + 92.0f, 0.80f, kColCyanSoft, sh_line, mw - 48.0f);

                const float bx = mx + 24.0f, by = my + 126.0f, bw = mw - 48.0f, bh = 22.0f;
                d.rect(bx, by, bw, bh, 0x0A1119FFu);
                d.border(bx, by, bw, bh, 1.0f, 0x35506AFFu);
                const float fill_w = std::clamp(sh_frac, 0.02f, 1.0f) * (bw - 4.0f);
                d.grad(bx + 2.0f, by + 2.0f, fill_w, bh - 4.0f, kColTitleOrange, 0xC85A1EFFu);
                char pct_buf[16];
                std::snprintf(pct_buf, sizeof(pct_buf), "%3.0f%%", std::clamp(sh_frac, 0.0f, 1.0f) * 100.0f);
                d.text(bx + bw - 54.0f, by - 24.0f, 0.84f, kColTitleOrange, pct_buf, 54.0f);

                d.text(mx + 24.0f, my + 160.0f, 0.74f, kOlMuted,
                       "Runs once on first launch or after an OveredV / GPU driver update.", mw - 48.0f);
                d.acv_button(mx + mw * 0.5f - 150.0f, my + 194.0f, 300.0f, 38.0f,
                             "SKIP  (COMPILE IN PLAY - ESC)", ACT_SKIP_SHADER_PREWORK, 0, 0, 0.84f, 50);
            } else {
                draw_delayed_hover_tooltip_locked(d, g_menu.mode == Mode::InGameOverlay);
                draw_floating_status_toast_locked(d);
            }
        }
        g_menu.last_tip_action = active_tip_action;
        g_menu.last_tip_param = active_tip_param;
        g_menu.nav.sync_items(g_menu.focus_items);
        acv_ui_end_and_submit(g_menu.ui, back_buffer, index, width, height);
    }

    if (!open_url_req.empty()) {
        acv::open_url_external(open_url_req.c_str());
    }
    if (osk_finish_req != 0) {
        finish_osk_from_ui_unlocked(osk_finish_req > 0, osk_finish_gen, rsx_d3d12_hwnd(), true);
    }
    if (resume_overlay_req) {
        hide_ingame_overlay_unlocked(rsx_d3d12_hwnd(), true);
    }
    if (need_restart) {
        trigger_restart(restart_savedata_dir, false, restart_clear_pad_keys);
    }
    /* Pace pre-boot menu to ~60 Hz so it does not spin a core at 150+ FPS while idle. */
    if (is_preboot) {
        std::this_thread::sleep_for(std::chrono::milliseconds(14));
    }
}

void overlay_release(void* /*user*/)
{
    /* NOTE: s_overlay.release() is also invoked on swapchain resize (e.g. switching
     * 1280x720 -> Borderless at boot), so do NOT cancel startup shader prework here
     * (window close cancels via kMsgClose). */
    acvd_playtime_flush(false);
    std::thread join_preview, join_vd_preview, join_shader;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        join_preview    = std::move(g_menu.ac_preview_thread);
        join_vd_preview = std::move(g_menu.acvd_preview_thread);
        join_shader     = std::move(g_menu.shader_rebuild_thread);
    }
    if (join_preview.joinable()) join_preview.join();
    if (join_vd_preview.joinable()) join_vd_preview.join();
    if (join_shader.joinable()) join_shader.join();
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        release_ac_3d_preview_render_thread_locked();
        release_acvd_3d_preview_render_thread_locked();
    }
    g_menu.launcher_art_loaded = false;
    g_menu.tex_grey_earth = 0;
    g_menu.tex_acv_head = 0;
    g_menu.tex_acv_logo = 0;
    g_menu.acv_logo_w = 0;
    g_menu.acv_logo_h = 0;
    g_menu.acv_logo_rgba.clear();
    g_menu.tex_acv_full = 0;
    g_menu.tex_acvd_head = 0;
    g_menu.tex_acvd_logo = 0;
    g_menu.acvd_logo_w = 0;
    g_menu.acvd_logo_h = 0;
    g_menu.acvd_logo_rgba.clear();
    g_menu.tex_acvd_full = 0;
    g_menu.tex_v_chevron = 0;
    g_menu.v_chevron_w = 0;
    g_menu.v_chevron_h = 0;
    g_menu.tex_rmb_icon = 0;
    g_menu.emblem_tex_cache.clear();
    g_menu.next_emblem_slot = 10;
    if (g_menu.ui) {
        acv_ui_destroy(g_menu.ui);
        g_menu.ui = nullptr;
    }
}

} // namespace

extern "C" void acv_launcher_options_init(void)
{
    /* Force C numeric locale so comma-decimal locales never corrupt HLSL shaders or float parsing. */
    std::setlocale(LC_NUMERIC, "C");
    std::lock_guard<std::mutex> lk(g_menu.mtx);
    if (g_menu.cfg_ready) return;
    if (!ps3_no_user_input()) {
        const std::string inst_dir = acv::resolve_active_paths(g_menu.cfg).data_dir;
        std::string gerr;
        if (!g_instance_guard.acquire(inst_dir, &gerr)) {
            std::fprintf(stderr, "[OveredV] %s\n", gerr.c_str());
#ifdef _WIN32
            acv::maint::focus_existing_overedv_window();
            MessageBoxW(nullptr, L"OveredV is already running for this data folder.",
                        L"OveredV Already Running", MB_OK | MB_ICONINFORMATION);
#endif
            std::_Exit(0);
        }
    }
    /* Capture explicit CLI overrides before config_apply_env / apply_resolved_game_env run. */
    const std::string pre_savedata = std::getenv("PS3_SAVEDATA_ROOT") ? std::getenv("PS3_SAVEDATA_ROOT") : "";
    const std::string pre_hdd0     = std::getenv("PS3_HDD0_ROOT")     ? std::getenv("PS3_HDD0_ROOT")     : "";
    const std::string pre_hdd1     = std::getenv("PS3_HDD1_ROOT")     ? std::getenv("PS3_HDD1_ROOT")     : "";
    const std::string pre_scache   = std::getenv("PS3_SHADER_CACHE")  ? std::getenv("PS3_SHADER_CACHE")  : "";
    const std::string pre_rif      = std::getenv("PS3_RIF_KEY")       ? std::getenv("PS3_RIF_KEY")       : "";
    const overed::TitleId env_tid  = overed::active_title_from_env();
    g_menu.selected_title = env_tid;
    g_menu.loaded_title   = env_tid;
    std::fprintf(stderr, "%s\n",
                 overed::format_overed_log_version_header(env_tid, OVEREDV_VERSION_STR).c_str());
    std::fflush(stderr);

    acv::config_init(g_menu.cfg, std::getenv("PS3_SAVEDATA_ROOT"));
    if (const char* env_lang = std::getenv("OVEREDV_UI_LANG"); env_lang && env_lang[0]) {
        g_menu.cfg.ui_language = acv::ui_locale_code(acv::parse_ui_locale(env_lang));
    } else if (!ps3_no_user_input()) {
        std::error_code ini_ec;
        if (g_menu.cfg.ini_path.empty() ||
            !std::filesystem::is_regular_file(acv::setup::u8_path(g_menu.cfg.ini_path), ini_ec)) {
            /* First unconfigured interactive boot: honor OS Chinese locale automatically. */
            acv::UiLocale os_loc = acv::UiLocale::En;
#ifdef _WIN32
            wchar_t wloc[64] = {};
            if (GetUserDefaultLocaleName(wloc, 64) > 0) {
                char u8loc[64] = {};
                for (size_t i = 0; i < 63 && wloc[i]; ++i) {
                    u8loc[i] = (wloc[i] < 128) ? static_cast<char>(wloc[i]) : '?';
                }
                os_loc = acv::parse_ui_locale(u8loc);
            }
#else
            const char* lc = std::getenv("LC_ALL");
            if (!lc || !lc[0]) lc = std::getenv("LC_MESSAGES");
            if (!lc || !lc[0]) lc = std::getenv("LANG");
            if (lc && lc[0]) os_loc = acv::parse_ui_locale(lc);
#endif
            if (os_loc == acv::UiLocale::ZhCn) {
                g_menu.cfg.ui_language = "zh-CN";
            }
        }
    }
    acv::i18n_set_locale_code(g_menu.cfg.ui_language.c_str());
    if (env_tid == overed::TitleId::Acvd) {
        acv::config_set_save_title(g_menu.cfg, true);
        g_menu.acv_carryover_cache = acv::list_acv_carryover_profiles(g_menu.cfg);
    }
    /* Distinguish genuine user CLI overrides from wrapper-exported default paths so
     * direct ACVD boots still honor acvd_active_profile and Hub title switches never leak. */
    auto is_wrapper_default_path = [](const std::string& env_val, const std::filesystem::path& def_p) {
        if (env_val.empty()) return true;
        std::error_code ec;
        const auto a = std::filesystem::weakly_canonical(acv::setup::u8_path(env_val), ec);
        const auto b = std::filesystem::weakly_canonical(def_p, ec);
        return !ec && a == b;
    };
    const auto boot_paths = acv::resolve_active_paths(g_menu.cfg);
    const auto boot_title_dir = (env_tid == overed::TitleId::Acvd)
                                    ? (acv::setup::u8_path(boot_paths.data_dir) / "acvd")
                                    : acv::setup::u8_path(boot_paths.data_dir);
    const char* reexec_env = std::getenv("ACV_INTERNAL_REEXEC");
    const bool is_internal_reexec = (reexec_env && std::strcmp(reexec_env, "1") == 0);
    g_menu.cli_savedata_override = !is_internal_reexec && !is_wrapper_default_path(pre_savedata, boot_title_dir / "gamedata" / "savedata");
    g_menu.cli_hdd0_override     = !is_internal_reexec && !is_wrapper_default_path(pre_hdd0,     boot_title_dir / "gamedata" / "dev_hdd0");
    g_menu.cli_hdd1_override     = !is_internal_reexec && !is_wrapper_default_path(pre_hdd1,     boot_title_dir / "gamedata" / "dev_hdd1");
    g_menu.cli_shader_cache_override = !is_internal_reexec &&
                                       !is_wrapper_default_path(pre_scache, boot_title_dir / "shader_cache") &&
                                       !is_wrapper_default_path(pre_scache, acv::setup::u8_path(boot_paths.data_dir) / "shader_cache");
    g_menu.cli_rif_key_override  = !is_internal_reexec && !pre_rif.empty();
    {
        std::string gamedata_dir;
        const size_t sep = g_menu.cfg.ini_path.find_last_of("/\\");
        if (sep != std::string::npos) gamedata_dir = g_menu.cfg.ini_path.substr(0, sep);
        acv::social_init(gamedata_dir, g_menu.cfg.online_id);
    }
    /* Apply persisted env BEFORE ppu_sysprx_register() selects host/offline socket handlers. */
    const bool boot_session_online_lock = acv::is_online_session(g_menu.cfg);
    const bool boot_online_lock = acv::is_competitive_online(g_menu.cfg);
    acv::fps_set_online_locked(boot_session_online_lock);
    acv::camera_set_online_locked(boot_online_lock);
    acv::visual_clarity_set_online_locked(boot_online_lock);
    if (env_tid == overed::TitleId::Acvd) {
        const auto gf_vd = probe_game_files_locked(overed::TitleId::Acvd);
        apply_resolved_game_env(gf_vd, overed::TitleId::Acvd);
        apply_runtime_env_and_creds_locked(g_menu.cfg);
        if (g_menu.cli_savedata_override && !pre_savedata.empty()) ps3_setenv("PS3_SAVEDATA_ROOT", pre_savedata.c_str());
        if (g_menu.cli_hdd0_override && !pre_hdd0.empty())         ps3_setenv("PS3_HDD0_ROOT", pre_hdd0.c_str());
    } else {
        apply_runtime_env_and_creds_locked(g_menu.cfg);
    }
    acv::fps_set_target_vblank_mhz(acv::effective_vblank_mhz(g_menu.cfg));
    acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
    sync_welcome_skip_boot_nags(g_menu.cfg.skip_boot_nags);
    acv::visual_clarity_set_modes(
        static_cast<acv::ScanTintMode>(acv::effective_scan_tint(g_menu.cfg)),
        static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
    acv::camera_set_performance_mode(std::clamp(g_menu.cfg.performance_mode, 0, 2));
    acv::camera_set_detail_level(std::clamp(g_menu.cfg.detail_level, 0, 2));
    if (const char* app_id = std::getenv("ACV_DISCORD_APP_ID"); app_id && app_id[0] && !ps3_no_user_input()) {
        acv::discord_init(app_id, g_menu.cfg.discord_rpc);
        acv::DiscordActivity act;
        act.details = (g_menu.selected_title == overed::TitleId::Acvd)
                          ? "Armored Core: Verdict Day"
                          : "Armored Core V";
        act.state   = is_online_mode(g_menu.cfg) ? "Online - OveredV" : "Offline - Workshop / Sortie";
        acv::discord_set_activity(act);
    }
    const auto initial_mode = acv::active_server_endpoint(g_menu.cfg).mode;
    g_menu.blade = g_menu.launch_blade = initial_mode == acv::NetMode::Offline  ? 2
                                         : initial_mode == acv::NetMode::Overed ? 0
                                                                                : 1;
    g_menu.indep_submode = initial_mode == acv::NetMode::Custom ? 1 : 0;
    g_menu.indep_net_choice = initial_mode == acv::NetMode::Offline ? 1
                            : initial_mode == acv::NetMode::Custom  ? 2 : 0;
    g_menu.preboot_screen = PrebootScreen::GameHub;
    g_menu.preboot_prev_screen = PrebootScreen::GameHub;
    g_menu.play_blade_since_ms = now_steady_ms();
    // First check starts after the active play blade has settled (Offline stays silent).
    g_menu.reticle_style_fast.store(static_cast<int>(g_menu.cfg.reticle_style),
                                    std::memory_order_release);
    g_menu.reticle_color_fast.store(static_cast<int>(g_menu.cfg.reticle_color),
                                    std::memory_order_release);
    g_menu.reticle_opacity_fast.store(acv::effective_reticle_opacity(g_menu.cfg),
                                      std::memory_order_release);
    g_menu.ui_scale_fast.store(acv::valid_ui_scale(g_menu.cfg.ui_scale) ? g_menu.cfg.ui_scale : 100,
                               std::memory_order_release);
    acv::input_init(g_menu.cfg);
    acv::input_set_pad_release_guard_hook(poll_pad_release_guard_unlocked);
    g_menu.boot_server_idx = g_menu.cfg.active_server_idx;
    g_menu.boot_server_proto = acv::active_server_endpoint(g_menu.cfg).protocol;
    g_menu.boot_world_mode = g_menu.cfg.world_mode;
    g_menu.boot_world_host = g_menu.cfg.world_server_host;
    g_menu.boot_world_port = g_menu.cfg.world_server_port;
    g_menu.boot_world_pubkey = g_menu.cfg.world_pubkey_path;
    g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
    if (const char* itab = std::getenv("ACV_MENU_INITIAL_TAB"); itab && itab[0]) {
        if (std::strcmp(itab, "setup") == 0) {
            g_menu.preboot_screen = PrebootScreen::InlineSetup;
        } else if (std::strcmp(itab, "system") == 0) {
            g_menu.blade = 3;
            g_menu.settings_tab = 4;
            g_menu.preboot_screen = PrebootScreen::Options;
        } else if (std::strcmp(itab, "maintenance") == 0) {
            g_menu.blade = 3;
            g_menu.settings_tab = 4;
            g_menu.preboot_screen = PrebootScreen::Options;
            g_menu.modal = ModalKind::Maintenance;
        } else if (std::strcmp(itab, "bookmarks") == 0) {
            g_menu.blade = 3;
            g_menu.settings_tab = 4;
            g_menu.preboot_screen = PrebootScreen::Options;
            g_menu.modal = ModalKind::ServerBookmarks;
        } else if (std::strcmp(itab, "mods") == 0) {
            g_menu.blade = 3;
            g_menu.settings_tab = 4;
            g_menu.preboot_screen = PrebootScreen::Options;
            g_menu.modal = ModalKind::VfsMods;
        } else if (std::strcmp(itab, "dualaudio") == 0) {
            g_menu.blade = 3;
            g_menu.settings_tab = 4;
            g_menu.preboot_screen = PrebootScreen::Options;
            g_menu.modal = ModalKind::DualAudioLang;
        } else if (std::strcmp(itab, "news") == 0) {
            g_menu.preboot_screen = PrebootScreen::News;
        } else if (std::strcmp(itab, "friends") == 0) {
            g_menu.preboot_screen = PrebootScreen::Friends;
        } else {
            const int old = std::clamp(std::atoi(itab), 0, 4);
            if (old == 1) {
                g_menu.blade = g_menu.launch_blade;
                g_menu.preboot_screen = PrebootScreen::PlaySelect;
            } else {
                g_menu.blade = 3;
                g_menu.settings_tab = old == 0 ? 3 : old == 2 ? 0 : old == 3 ? 1 : 2;
                g_menu.preboot_screen = (old == 0) ? PrebootScreen::SaveManager : PrebootScreen::Options;
            }
        }
    }
    if (const char* open_setup = std::getenv("OVEREDV_OPEN_SETUP"); open_setup && open_setup[0] && open_setup[0] != '0') {
        g_menu.preboot_screen = PrebootScreen::InlineSetup;
    }
    g_menu.cfg_ready = true;
}

static void run_launch_shader_prework_ui(overed::TitleId title, const std::string& explicit_eboot = std::string())
{
    if (ps3_no_user_input()) return;
    acv::ShaderPreworkParams sp;
    sp.is_acvd   = (title == overed::TitleId::Acvd);
    sp.vfs_root  = std::getenv("PS3_VFS_ROOT") ? std::getenv("PS3_VFS_ROOT") : "";
    sp.hdd0_root = std::getenv("PS3_HDD0_ROOT") ? std::getenv("PS3_HDD0_ROOT") : "";
    if (!explicit_eboot.empty()) {
        sp.eboot_path = explicit_eboot;
    } else if (const char* eb = std::getenv("ACV_EBOOT"); eb && *eb) {
        sp.eboot_path = eb;
    } else {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        sp.eboot_path = probe_game_files_locked(title).eboot;
    }
    rsx_d3d12_reload_pipeline_cache();
    if (acv::shader_prework_needed(sp)) {
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            g_menu.mode = Mode::PrebootMenu;
            g_menu.visible_fast.store(1, std::memory_order_release);
            acv::input_set_overlay_visible(true, rsx_d3d12_hwnd());
        }
        rsx_d3d12_overlay_repaint(1);
        rsx_d3d12_overlay_wake();
        acv::shader_prework_run(sp, []() { rsx_d3d12_overlay_wake(); });
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            g_menu.mode = Mode::InGameHidden;
            g_menu.hits.clear();
            g_menu.focus_items.clear();
            g_menu.visible_fast.store(0, std::memory_order_release);
            acv::input_set_overlay_visible(false, nullptr);
        }
    } else {
        rsx_d3d12_pso_index_game(acv::shader_prework_game_tag(sp.is_acvd));
    }
    rsx_d3d12_overlay_repaint(0);
}

extern "C" int acv_launcher_hub_setup_boot(char* elf_out, size_t elf_cap)
{
    if (elf_out && elf_cap > 0) elf_out[0] = '\0';
    acv_launcher_options_init();

    for (int i = 0; i < 600; i++) {
        if (rsx_d3d12_device() && rsx_d3d12_queue() && rsx_d3d12_hwnd() &&
            rsx_d3d12_back_buffer_count() > 0) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!rsx_d3d12_device() || !rsx_d3d12_queue() || rsx_d3d12_back_buffer_count() == 0) {
        std::fprintf(stderr, "[OveredV] FATAL: Failed to initialize GPU display backend for Overed Hub.\n");
        std::fflush(stderr);
        return -2;
    }

#ifndef _WIN32
    cellPad_sdl_set_external_pump(rsx_d3d12_sdl_kick_pad_sync);
    rsx_d3d12_sdl_set_pad_sync(cellPad_sdl_event_thread_sync);
    if (!ps3_no_user_input()) {
        rsx_d3d12_sdl_kick_pad_sync();
    }
#endif

    rsx_d3d12_overlay ov{};
    ov.wndproc = overlay_wndproc;
    ov.frame   = overlay_frame;
    ov.release = overlay_release;
    ov.user    = nullptr;

    /* Honor Skip Launcher / ACV_SKIP_MENU=1 cleanly in Deferred Multi-Title Hub Mode
     * (applying the exact same World-Mode isolation & auth safety checks as acv_launcher_prework). */
    ResolvedGameFiles skip_gf;
    const bool skip_hub = [&]() -> bool {
        const char* open_setup = std::getenv("OVEREDV_OPEN_SETUP");
        if (open_setup && open_setup[0] && open_setup[0] != '0') return false;
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        g_menu.hub_deferred_mode = true;
        probe_game_files_locked(overed::TitleId::Acv);
        probe_game_files_locked(overed::TitleId::Acvd);
        if (!acv::should_skip_boot_menu(g_menu.cfg)) return false;
        const bool is_acvd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != is_acvd) {
            acv::config_set_save_title(g_menu.cfg, is_acvd);
        }
        skip_gf = probe_game_files_locked(is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv);
        if (!skip_gf.ready) return false;
        bool one_shot_world_ok = false;
        if (!g_menu.cfg.gamedata_root.empty()) {
            const std::filesystem::path tok_path =
                std::filesystem::path(reinterpret_cast<const char8_t*>(g_menu.cfg.gamedata_root.c_str())) /
                ".world_launch_once";
            std::error_code ec;
            if (std::filesystem::exists(tok_path, ec)) {
                std::string tok_prof;
                long long tok_sec = 0;
                {
                    std::ifstream in(tok_path);
                    if (std::getline(in, tok_prof)) in >> tok_sec;
                }
                std::filesystem::remove(tok_path, ec);
                const long long now_sec = static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
                if (!tok_prof.empty() && tok_prof == g_menu.cfg.active_profile &&
                    tok_sec > 0 && std::llabs(now_sec - tok_sec) <= 45) {
                    one_shot_world_ok = true;
                }
            }
        }
        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        acv::LaunchIntent skip_intent = acv::LaunchIntent::Independent;
        int skip_indep_choice = 0;
        if (ep.mode == acv::NetMode::Overed) {
            skip_intent = g_menu.cfg.world_mode ? acv::LaunchIntent::WorldMode
                                                : acv::LaunchIntent::FreeBattleOvered;
        } else if (ep.mode == acv::NetMode::Offline) {
            skip_indep_choice = 1;
        } else if (ep.mode == acv::NetMode::Custom) {
            skip_indep_choice = 2;
        }
        const auto plan = acv::resolve_launch_plan(
            skip_intent, g_menu.cfg, skip_indep_choice, g_menu.cfg.active_profile,
            false, false, false);
        if (!plan.ready || plan.needs_auth) return false;
        if (plan.needs_world_guard) {
            if (!(one_shot_world_ok && plan.world_guard.kind == acv::WorldSaveGuardKind::NewMachineServerOverwrite)) {
                return false;
            }
        }
        if (plan.world_mode) {
            const std::string acct = acv::active_world_account(g_menu.cfg);
            const std::string host = acv::active_world_host(g_menu.cfg);
            if (!acct.empty() && !host.empty()) {
                const int pidx = acv::active_profile_index(g_menu.cfg);
                const int bound_idx = acv::find_world_profile_for_account(g_menu.cfg, acct, host);
                const bool already_isolated =
                    pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size()) &&
                    !g_menu.cfg.profiles[static_cast<size_t>(pidx)].is_default &&
                    bound_idx == pidx;
                if (!already_isolated) {
                    std::string iso_id, err;
                    if (!acv::ensure_isolated_world_profile(g_menu.cfg, "", &iso_id, &err)) return false;
                    acv::config_save(g_menu.cfg);
                }
            }
        } else {
            if (plan.will_create_slot || plan.profile_id.empty()) return false;
            const auto* target_prof = acv::find_profile_by_id(g_menu.cfg, plan.profile_id);
            if (!target_prof || target_prof->world_synced) return false;
            if (g_menu.cfg.active_profile != plan.profile_id) {
                g_menu.cfg.active_profile = plan.profile_id;
                if (is_acvd) g_menu.cfg.acvd_active_profile = plan.profile_id;
                else g_menu.cfg.acv_active_profile = plan.profile_id;
                acv::config_save(g_menu.cfg);
            }
        }
        const char* skip_env_cli = std::getenv("ACV_SKIP_MENU");
        const char* pad_env_cli  = std::getenv("PAD_FILE");
        const char* reexec_cli   = std::getenv("ACV_INTERNAL_REEXEC");
        const bool preserve_cli_paths =
            !(reexec_cli && std::strcmp(reexec_cli, "1") == 0) &&
            ((skip_env_cli && std::strcmp(skip_env_cli, "1") == 0) || (pad_env_cli && pad_env_cli[0]));
        const std::string cli_savedata = preserve_cli_paths && std::getenv("PS3_SAVEDATA_ROOT")
                                       ? std::getenv("PS3_SAVEDATA_ROOT") : "";
        const std::string cli_hdd0     = preserve_cli_paths && std::getenv("PS3_HDD0_ROOT")
                                       ? std::getenv("PS3_HDD0_ROOT") : "";
        apply_resolved_game_env(skip_gf, is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv);
        apply_runtime_env_and_creds_locked(g_menu.cfg);
        if (!cli_savedata.empty()) ps3_setenv("PS3_SAVEDATA_ROOT", cli_savedata.c_str());
        if (!cli_hdd0.empty())     ps3_setenv("PS3_HDD0_ROOT", cli_hdd0.c_str());
        const bool launch_session_online = acv::is_online_session(g_menu.cfg);
        const bool launch_online_lock = acv::is_competitive_online(g_menu.cfg);
        acv::fps_set_online_locked(launch_session_online);
        acv::camera_set_online_locked(launch_online_lock);
        acv::visual_clarity_set_online_locked(launch_online_lock);
        acv::fps_set_target_vblank_mhz(acv::effective_vblank_mhz(g_menu.cfg));
    acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
        sync_welcome_skip_boot_nags(g_menu.cfg.skip_boot_nags);
        sync_perf_overlay_fast_locked();
        acv::camera_set_config(
            static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
            acv::effective_fov_offset(g_menu.cfg),
            g_menu.cfg.user_rsx_aspect_override);
        acv::visual_clarity_set_modes(
            static_cast<acv::ScanTintMode>(acv::effective_scan_tint(g_menu.cfg)),
            static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
        acv::camera_set_performance_mode(std::clamp(g_menu.cfg.performance_mode, 0, 2));
    acv::camera_set_detail_level(std::clamp(g_menu.cfg.detail_level, 0, 2));
        g_menu.reticle_style_fast.store(static_cast<int>(g_menu.cfg.reticle_style), std::memory_order_release);
        g_menu.reticle_opacity_fast.store(acv::effective_reticle_opacity(g_menu.cfg), std::memory_order_release);
        acv::input_apply_config(g_menu.cfg);
        g_menu.mode = Mode::InGameHidden;
        g_menu.visible_fast.store(0, std::memory_order_release);
        g_menu.mute_unfocused_fast.store(g_menu.cfg.mute_unfocused ? 1 : 0, std::memory_order_release);
        cellAudioSetHostMute(0);
        acv::input_set_overlay_visible(false, nullptr);
        if (g_menu.cfg.display_index >= 0) rsx_d3d12_set_display(g_menu.cfg.display_index);
        if (const int wm = acv::runtime_window_mode(g_menu.cfg); wm != 0) rsx_d3d12_set_window_mode(wm);
        g_menu.hub_boot_completed = true;
        return true;
    }();
    if (skip_hub) {
        const bool skip_is_acvd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (skip_is_acvd) {
            std::string prof_dir = acv::active_profile_savedata_dir(g_menu.cfg);
            if (prof_dir.empty()) {
                const char* sr = std::getenv("PS3_SAVEDATA_ROOT");
                if (sr && *sr) prof_dir = sr;
            }
            acvd_playtime_start(prof_dir);
        }
        rsx_d3d12_set_overlay(&ov);
        run_launch_shader_prework_ui(g_menu.selected_title, skip_gf.eboot);
        if (elf_out && elf_cap > 0) {
            std::snprintf(elf_out, elf_cap, "%s", skip_gf.eboot.c_str());
        }
        return 1;
    }

    acv::input_set_preboot_gamepad_active(true);
    const bool has_pad = acv::input_has_connected_gamepad(true);
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        g_menu.hub_deferred_mode = true;
        probe_game_files_locked(overed::TitleId::Acv);
        probe_game_files_locked(overed::TitleId::Acvd);
        acv::profiles_refresh(g_menu.cfg);
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        g_menu.mode = Mode::PrebootMenu;
        g_menu.launch_requested = false;
        g_menu.quit_requested = false;
        g_menu.nav.reset(has_pad);
        if (g_menu.preboot_screen == PrebootScreen::InlineSetup) {
            ensure_setup_app_initialized_locked();
            g_menu.nav.focus_target(ACT_SETUP_BROWSE_DISC, 0, acv::kNavZoneContent);
        } else if (g_menu.preboot_screen == PrebootScreen::PlaySelect &&
                   probe_game_files_locked(g_menu.selected_title).ready) {
            const auto indep_idxs = acv::filter_independent_profile_indices(g_menu.cfg);
            const int first_indep = indep_idxs.empty() ? 0 : indep_idxs.front();
            g_menu.nav.focus_target(g_menu.cfg.rpcn_verified ? ACT_PLAY_OVERED : ACT_PLAY_INDEP_SAVE,
                                    g_menu.cfg.rpcn_verified ? 0 : first_indep,
                                    acv::kNavZoneContent);
        } else if (const char* itab = std::getenv("ACV_MENU_INITIAL_TAB"); !(itab && itab[0])) {
            g_menu.preboot_screen = PrebootScreen::GameHub;
            g_menu.nav.focus_target(ACT_HUB_SELECT_GAME, 0, acv::kNavZoneContent);
        }
        g_menu.pad_repeater.arm_suppress_on_next_poll();
        g_menu.visible_fast.store(1, std::memory_order_release);
        g_menu.mute_unfocused_fast.store(g_menu.cfg.mute_unfocused ? 1 : 0, std::memory_order_release);
        sync_perf_overlay_fast_locked();
        cellAudioSetHostMute(0);
        acv::input_set_overlay_visible(true, nullptr);
        if (g_menu.cfg.display_index >= 0) rsx_d3d12_set_display(g_menu.cfg.display_index);
        if (const int wm = acv::runtime_window_mode(g_menu.cfg); wm != 0) rsx_d3d12_set_window_mode(wm);
    }
    rsx_d3d12_set_overlay(&ov);
    rsx_d3d12_overlay_repaint(1);
    rsx_d3d12_overlay_wake();

    bool quit = false;
    ResolvedGameFiles gf;
    {
        std::unique_lock<std::mutex> lk(g_menu.mtx);
        g_menu.cv.wait(lk, []() {
            return g_menu.launch_requested || g_menu.quit_requested;
        });
        quit = g_menu.quit_requested && !g_menu.launch_requested;
        if (!quit) {
            gf = probe_game_files_locked(g_menu.selected_title);
            if (!gf.ready) {
                quit = true;
            } else {
                const bool launch_is_acvd = (g_menu.selected_title == overed::TitleId::Acvd);
                apply_resolved_game_env(gf, launch_is_acvd ? overed::TitleId::Acvd : overed::TitleId::Acv);
                apply_runtime_env_and_creds_locked(g_menu.cfg);
                const bool launch_session_online = acv::is_online_session(g_menu.cfg);
                const bool launch_online_lock = acv::is_competitive_online(g_menu.cfg);
                acv::fps_set_online_locked(launch_session_online);
                acv::camera_set_online_locked(launch_online_lock);
                acv::visual_clarity_set_online_locked(launch_online_lock);
                acv::fps_set_target_vblank_mhz(acv::effective_vblank_mhz(g_menu.cfg));
    acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
                sync_welcome_skip_boot_nags(g_menu.cfg.skip_boot_nags);
                sync_perf_overlay_fast_locked();
                acv::camera_set_config(
                    static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
                    acv::effective_fov_offset(g_menu.cfg),
                    g_menu.cfg.user_rsx_aspect_override);
                acv::visual_clarity_set_modes(
                    static_cast<acv::ScanTintMode>(acv::effective_scan_tint(g_menu.cfg)),
                    static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
                acv::camera_set_performance_mode(std::clamp(g_menu.cfg.performance_mode, 0, 2));
                acv::camera_set_detail_level(std::clamp(g_menu.cfg.detail_level, 0, 2));
                g_menu.reticle_style_fast.store(static_cast<int>(g_menu.cfg.reticle_style),
                                                std::memory_order_release);
                g_menu.reticle_opacity_fast.store(acv::effective_reticle_opacity(g_menu.cfg),
                                                  std::memory_order_release);
                acv::input_apply_config(g_menu.cfg);
                g_menu.mode = Mode::InGameHidden;
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.visible_fast.store(0, std::memory_order_release);
                acv::input_set_overlay_visible(false, nullptr);
                g_menu.hub_boot_completed = true;
            }
        }
    }
    {
        acv::shader_prework_skip();
        std::thread join_auth, join_reset, join_preview, join_vd_preview, join_browse, join_net, join_srv, join_shader;
        std::unique_ptr<acv::setup::SetupApp> kill_setup;
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            join_auth       = std::move(g_menu.rpcn_auth_thread);
            join_reset      = std::move(g_menu.world_reset_thread);
            join_preview    = std::move(g_menu.ac_preview_thread);
            join_vd_preview = std::move(g_menu.acvd_preview_thread);
            join_browse     = std::move(g_menu.setup_browse_thread);
            join_net        = std::move(g_menu.net_test_thread);
            join_srv        = std::move(g_menu.server_probe_thread);
            join_shader     = std::move(g_menu.shader_rebuild_thread);
            kill_setup      = std::move(g_menu.setup_app);
        }
        if (kill_setup) kill_setup->shutdown();
        if (join_browse.joinable()) join_browse.join();
        if (join_auth.joinable()) join_auth.join();
        if (join_reset.joinable()) join_reset.join();
        if (join_preview.joinable()) join_preview.join();
        if (join_vd_preview.joinable()) join_vd_preview.join();
        if (join_net.joinable()) join_net.join();
        if (join_srv.joinable()) join_srv.join();
        if (join_shader.joinable()) join_shader.join();
        clear_ac_3d_preview_pending_state();
        clear_acvd_3d_preview_pending_state();
    }

    if (quit) {
        acv::input_set_preboot_gamepad_active(false);
        rsx_d3d12_overlay_repaint(0);
        std::printf("[ACV-Menu] Quit selected in deferred Hub -- exiting\n");
        std::fflush(stdout);
        std::fflush(stderr);
        rsx_d3d12_set_overlay(nullptr);
        acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
        std::_Exit(0);
    }
    acv::input_set_preboot_gamepad_active(false);
    run_launch_shader_prework_ui(g_menu.selected_title, gf.eboot);

    if (elf_out && elf_cap > 0) {
        std::snprintf(elf_out, elf_cap, "%s", gf.eboot.c_str());
    }
    if (g_menu.selected_title == overed::TitleId::Acvd) {
        std::string prof_dir = acv::active_profile_savedata_dir(g_menu.cfg);
        if (prof_dir.empty()) {
            const char* sr = std::getenv("PS3_SAVEDATA_ROOT");
            if (sr && *sr) prof_dir = sr;
        }
        acvd_playtime_start(prof_dir);
    }
    return 1;
}

extern "C" void acv_launcher_prework(void)
{
    bool hub_done = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.hub_boot_completed) {
            /* Deferred Overed Hub already handled setup + play-mode selection before ps3_game_load().
             * Re-apply live settings now that guest hooks are installed, and enable OSK host. */
            const bool launch_session_online = acv::is_online_session(g_menu.cfg);
            const bool launch_online_lock = acv::is_competitive_online(g_menu.cfg);
            acv::fps_set_online_locked(launch_session_online);
            acv::camera_set_online_locked(launch_online_lock);
            acv::visual_clarity_set_online_locked(launch_online_lock);
            acv::fps_set_target_vblank_mhz(acv::effective_vblank_mhz(g_menu.cfg));
    acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
            sync_welcome_skip_boot_nags(g_menu.cfg.skip_boot_nags);
            acv::camera_set_config(
                static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
                acv::effective_fov_offset(g_menu.cfg),
                g_menu.cfg.user_rsx_aspect_override);
            acv::visual_clarity_set_modes(
                static_cast<acv::ScanTintMode>(acv::effective_scan_tint(g_menu.cfg)),
                static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
            acv::camera_set_performance_mode(std::clamp(g_menu.cfg.performance_mode, 0, 2));
            acv::camera_set_detail_level(std::clamp(g_menu.cfg.detail_level, 0, 2));
            hub_done = true;
        }
    }
    if (hub_done) {
        install_osk_host_if_interactive();
        return;
    }
    acv_launcher_options_init();

    /* Wait for vblank_ticker to finish rsx_backend_init() (window + D3D12 device + swapchain).
     * Requiring back_buffer_count() > 0 prevents entering PrebootMenu on a half-initialized device. */
    const char* rsx_null_early = std::getenv("RSX_NULL");
    const bool want_rsx_null = (rsx_null_early && rsx_null_early[0] == '1');
    for (int i = 0; !want_rsx_null && i < 600; i++) {
        if (rsx_d3d12_device() && rsx_d3d12_queue() && rsx_d3d12_hwnd() &&
            rsx_d3d12_back_buffer_count() > 0) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (!rsx_d3d12_device() || !rsx_d3d12_queue() || rsx_d3d12_back_buffer_count() == 0) {
        const char* rsx_be = std::getenv("RSX_BACKEND");
        const char* rsx_null = std::getenv("RSX_NULL");
        const bool intentional_non_d3d12 =
            ps3_no_user_input() ||
            (rsx_null && rsx_null[0] == '1') ||
            (rsx_be && rsx_be[0] && std::strcmp(rsx_be, "d3d12") != 0 && std::strcmp(rsx_be, "legacy") != 0);
        if (!intentional_non_d3d12) {
            std::fprintf(stderr,
                "[OveredV] FATAL: Failed to initialize GPU display backend (Vulkan/vkd3d on Linux, D3D12 on Windows).\n"
                "[OveredV] Check your GPU drivers and overedv.log for details.\n");
            std::fflush(stderr);
#ifdef _WIN32
            MessageBoxW(NULL,
                L"OveredV failed to initialize DirectX 12 graphics.\n\n"
                L"Make sure your GPU drivers are up to date and check overedv.log for details.",
                L"OveredV - Graphics Initialization Failed", MB_OK | MB_ICONERROR);
#endif
            std::_Exit(1);
        }
        /* Headless / non-D3D12 fallback: just apply persisted env and boot. */
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        apply_runtime_env_and_creds_locked(g_menu.cfg);
        return;
    }

    /* On Linux (sdl2-compat/SDL3), route SDL gamepad init/enumeration/pumping
     * exclusively through window_thread so sdl2-compat's global JoystickList
     * is never mutated concurrently with SDL_WaitEvent(). */
#ifndef _WIN32
    cellPad_sdl_set_external_pump(rsx_d3d12_sdl_kick_pad_sync);
    rsx_d3d12_sdl_set_pad_sync(cellPad_sdl_event_thread_sync);
    if (!ps3_no_user_input()) {
        rsx_d3d12_sdl_kick_pad_sync();
    }
#endif

    const bool skip = [&]() {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (!acv::should_skip_boot_menu(g_menu.cfg)) return false;
        const bool skip_is_vd = (g_menu.selected_title == overed::TitleId::Acvd);
        if (g_menu.cfg.save_title_is_acvd != skip_is_vd) {
            acv::config_set_save_title(g_menu.cfg, skip_is_vd);
        }
        // Consume any one-shot World guard approval token written immediately before
        // a net-mode change restart (S7: prevents START BLANK restart bounce on both Linux & Win32).
        bool one_shot_world_ok = false;
        if (!g_menu.cfg.gamedata_root.empty()) {
            const std::filesystem::path tok_path =
                std::filesystem::path(reinterpret_cast<const char8_t*>(g_menu.cfg.gamedata_root.c_str())) /
                ".world_launch_once";
            std::error_code ec;
            if (std::filesystem::exists(tok_path, ec)) {
                std::string tok_prof;
                long long tok_sec = 0;
                {
                    std::ifstream in(tok_path);
                    if (std::getline(in, tok_prof)) {
                        in >> tok_sec;
                    }
                }
                std::filesystem::remove(tok_path, ec);
                const long long now_sec = static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
                if (!tok_prof.empty() && tok_prof == g_menu.cfg.active_profile &&
                    tok_sec > 0 && std::llabs(now_sec - tok_sec) <= 45) {
                    one_shot_world_ok = true;
                }
            }
        }
        // Route Skip-Launcher through the authoritative resolve_launch_plan() state machine
        // for BOTH ACV and ACVD so Independent / Free Battle never launch onto a [WORLD] slot
        // and World / Verdict War never wipe world_mode or bypass 1-save-per-account guards.
        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        acv::LaunchIntent skip_intent = acv::LaunchIntent::Independent;
        int skip_indep_choice = 0;
        if (ep.mode == acv::NetMode::Overed) {
            skip_intent = g_menu.cfg.world_mode ? acv::LaunchIntent::WorldMode
                                                : acv::LaunchIntent::FreeBattleOvered;
        } else if (ep.mode == acv::NetMode::Offline) {
            skip_indep_choice = 1;
        } else if (ep.mode == acv::NetMode::Custom) {
            skip_indep_choice = 2;
        }
        const auto plan = acv::resolve_launch_plan(
            skip_intent, g_menu.cfg, skip_indep_choice, g_menu.cfg.active_profile,
            false, false, false);
        if (!plan.ready || plan.needs_auth) {
            return false;
        }
        if (plan.needs_world_guard) {
            if (!(one_shot_world_ok && plan.world_guard.kind == acv::WorldSaveGuardKind::NewMachineServerOverwrite)) {
                return false;
            }
        }
        if (plan.world_mode) {
            // S6: Never silently bind the un-isolated "default" profile to World Mode when
            // skipping the launcher — isolate into a dedicated World slot first.
            const std::string acct = acv::active_world_account(g_menu.cfg);
            const std::string host = acv::active_world_host(g_menu.cfg);
            if (!acct.empty() && !host.empty()) {
                const int pidx = acv::active_profile_index(g_menu.cfg);
                const int bound_idx = acv::find_world_profile_for_account(g_menu.cfg, acct, host);
                const bool already_isolated =
                    pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size()) &&
                    !g_menu.cfg.profiles[static_cast<size_t>(pidx)].is_default &&
                    bound_idx == pidx;
                if (!already_isolated) {
                    std::string iso_id, err;
                    if (!acv::ensure_isolated_world_profile(g_menu.cfg, "", &iso_id, &err)) {
                        return false;
                    }
                    acv::config_save(g_menu.cfg);
                }
            }
        } else {
            // Non-World launch (Free Battle / Independent): refuse to boot onto a [WORLD] slot.
            if (plan.will_create_slot || plan.profile_id.empty()) {
                return false;
            }
            const auto* target_prof = acv::find_profile_by_id(g_menu.cfg, plan.profile_id);
            if (!target_prof || target_prof->world_synced) {
                return false;
            }
            if (g_menu.cfg.active_profile != plan.profile_id) {
                g_menu.cfg.active_profile = plan.profile_id;
                if (skip_is_vd) g_menu.cfg.acvd_active_profile = plan.profile_id;
                else g_menu.cfg.acv_active_profile = plan.profile_id;
                acv::config_save(g_menu.cfg);
            }
        }
        return true;
    }();

    /* Register overlay hooks in both cases so ESC / L3+R3 in-game overlay always works. */
    rsx_d3d12_overlay ov{};
    ov.wndproc = overlay_wndproc;
    ov.frame   = overlay_frame;
    ov.release = overlay_release;
    ov.user    = nullptr;

    if (skip) {
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            g_menu.mode = Mode::InGameHidden;
            g_menu.visible_fast.store(0, std::memory_order_release);
            g_menu.mute_unfocused_fast.store(g_menu.cfg.mute_unfocused ? 1 : 0, std::memory_order_release);
            sync_perf_overlay_fast_locked();
            cellAudioSetHostMute(0);
            const bool skip_session_online = acv::is_online_session(g_menu.cfg);
            const bool skip_online_lock = acv::is_competitive_online(g_menu.cfg);
            acv::fps_set_online_locked(skip_session_online);
            acv::camera_set_online_locked(skip_online_lock);
            acv::visual_clarity_set_online_locked(skip_online_lock);
            const char* skip_env_cli = std::getenv("ACV_SKIP_MENU");
            const char* pad_env_cli  = std::getenv("PAD_FILE");
            const char* reexec_cli   = std::getenv("ACV_INTERNAL_REEXEC");
            const bool preserve_cli_paths =
                !(reexec_cli && std::strcmp(reexec_cli, "1") == 0) &&
                ((skip_env_cli && std::strcmp(skip_env_cli, "1") == 0) || (pad_env_cli && pad_env_cli[0]));
            const std::string cli_savedata = preserve_cli_paths && std::getenv("PS3_SAVEDATA_ROOT")
                                           ? std::getenv("PS3_SAVEDATA_ROOT") : "";
            const std::string cli_hdd0     = preserve_cli_paths && std::getenv("PS3_HDD0_ROOT")
                                           ? std::getenv("PS3_HDD0_ROOT") : "";
            apply_runtime_env_and_creds_locked(g_menu.cfg);
            if (!cli_savedata.empty()) ps3_setenv("PS3_SAVEDATA_ROOT", cli_savedata.c_str());
            if (!cli_hdd0.empty())     ps3_setenv("PS3_HDD0_ROOT", cli_hdd0.c_str());
            acv::fps_set_target_vblank_mhz(acv::effective_vblank_mhz(g_menu.cfg));
            acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
            sync_welcome_skip_boot_nags(g_menu.cfg.skip_boot_nags);
            sync_perf_overlay_fast_locked();
            acv::camera_set_config(
                static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
                acv::effective_fov_offset(g_menu.cfg),
                g_menu.cfg.user_rsx_aspect_override);
            acv::visual_clarity_set_modes(
                static_cast<acv::ScanTintMode>(acv::effective_scan_tint(g_menu.cfg)),
                static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
            acv::camera_set_performance_mode(std::clamp(g_menu.cfg.performance_mode, 0, 2));
            acv::camera_set_detail_level(std::clamp(g_menu.cfg.detail_level, 0, 2));
            g_menu.reticle_style_fast.store(static_cast<int>(g_menu.cfg.reticle_style),
                                            std::memory_order_release);
            g_menu.reticle_opacity_fast.store(acv::effective_reticle_opacity(g_menu.cfg),
                                              std::memory_order_release);
            acv::input_apply_config(g_menu.cfg);
            acv::input_set_overlay_visible(false, nullptr);
            if (g_menu.cfg.display_index >= 0) rsx_d3d12_set_display(g_menu.cfg.display_index);
            if (const int wm = acv::runtime_window_mode(g_menu.cfg); wm != 0) rsx_d3d12_set_window_mode(wm);
        }
        rsx_d3d12_set_overlay(&ov);
        run_launch_shader_prework_ui(g_menu.loaded_title);
        install_osk_host_if_interactive();
        return;
    }

    acv::input_set_preboot_gamepad_active(true);
    const bool has_pad = acv::input_has_connected_gamepad(true);
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        acv::profiles_refresh(g_menu.cfg);
        g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
        g_menu.mode = Mode::PrebootMenu;
        g_menu.launch_requested = false;
        g_menu.quit_requested = false;
        g_menu.nav.reset(has_pad);
        if (g_menu.preboot_screen == PrebootScreen::GameHub) {
            g_menu.nav.focus_target(ACT_HUB_SELECT_GAME, 0, acv::kNavZoneContent);
        } else if (g_menu.preboot_screen == PrebootScreen::Options) {
            g_menu.nav.focus_target(ACT_SETTINGS_TAB, g_menu.settings_tab, acv::kNavZoneTopTabs);
        } else if (g_menu.preboot_screen == PrebootScreen::SaveManager) {
            g_menu.nav.focus_target(ACT_SELECT_PROFILE, std::max(0, g_menu.selected_profile_row), acv::kNavZoneContent);
        } else {
            g_menu.nav.focus_target(g_menu.cfg.rpcn_verified ? ACT_PLAY_OVERED : ACT_PLAY_INDEP_SAVE, 0, acv::kNavZoneContent);
        }
        g_menu.pad_repeater.arm_suppress_on_next_poll();
        g_menu.visible_fast.store(1, std::memory_order_release);
        g_menu.mute_unfocused_fast.store(g_menu.cfg.mute_unfocused ? 1 : 0, std::memory_order_release);
        sync_perf_overlay_fast_locked();
        cellAudioSetHostMute(0);
        acv::camera_set_config(
            static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
            acv::effective_fov_offset(g_menu.cfg),
            g_menu.cfg.user_rsx_aspect_override);
        acv::input_set_overlay_visible(true, nullptr);
        if (g_menu.cfg.display_index >= 0) rsx_d3d12_set_display(g_menu.cfg.display_index);
        if (const int wm = acv::runtime_window_mode(g_menu.cfg); wm != 0) rsx_d3d12_set_window_mode(wm);
    }
    rsx_d3d12_set_overlay(&ov);
    rsx_d3d12_overlay_repaint(1);
    rsx_d3d12_overlay_wake();

    /* Block until user clicks Launch Game or Quit (or closes window). */
    bool quit = false;
    bool net_mode_changed = false;
    bool title_switched = false;
    overed::TitleId launch_target_tid = g_menu.loaded_title;
    ResolvedGameFiles launch_target_gf;
    bool restart_clear_pad_keys = false;
    bool restart_write_world_token = false;
    std::string restart_savedata_dir;
    std::string restart_gamedata_root;
    std::string restart_active_profile;
    {
        std::unique_lock<std::mutex> lk(g_menu.mtx);
        g_menu.cv.wait(lk, []() {
            return g_menu.launch_requested || g_menu.quit_requested;
        });
        quit = g_menu.quit_requested && !g_menu.launch_requested;
        if (!quit) {
            launch_target_tid = g_menu.selected_title;
            title_switched = (launch_target_tid != g_menu.loaded_title);
            if (title_switched) {
                launch_target_gf = probe_game_files_locked(launch_target_tid);
                apply_resolved_game_env(launch_target_gf, launch_target_tid);
            }
            const auto ep_now = acv::active_server_endpoint(g_menu.cfg);
            const bool world_changed = !g_menu.cfg.user_world_override &&
                ((g_menu.cfg.world_mode != g_menu.boot_world_mode) ||
                 (g_menu.cfg.world_mode && ep_now.mode == acv::NetMode::Custom &&
                  (g_menu.cfg.world_server_host != g_menu.boot_world_host ||
                   g_menu.cfg.world_server_port != g_menu.boot_world_port ||
                   g_menu.cfg.world_pubkey_path != g_menu.boot_world_pubkey)));
            net_mode_changed = (g_menu.cfg.active_server_idx != g_menu.boot_server_idx) ||
                               (ep_now.protocol != g_menu.boot_server_proto) ||
                               world_changed || g_menu.setup_rebuilt_module;
            restart_savedata_dir = !g_menu.cfg.acv_default_savedata_dir.empty()
                                       ? g_menu.cfg.acv_default_savedata_dir
                                       : g_menu.cfg.default_savedata_dir;
            restart_gamedata_root = g_menu.cfg.gamedata_root;
            restart_active_profile = g_menu.cfg.active_profile;
            restart_write_world_token = g_menu.world_guard_confirmed;
            restart_clear_pad_keys = !g_menu.cfg.user_pad_keys_override;
            const bool launch_session_online = acv::is_online_session(g_menu.cfg);
            const bool launch_online_lock = acv::is_competitive_online(g_menu.cfg);
            acv::fps_set_online_locked(launch_session_online);
            acv::camera_set_online_locked(launch_online_lock);
            acv::visual_clarity_set_online_locked(launch_online_lock);
            apply_runtime_env_and_creds_locked(g_menu.cfg);
            acv::fps_set_target_vblank_mhz(acv::effective_vblank_mhz(g_menu.cfg));
            acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
            sync_welcome_skip_boot_nags(g_menu.cfg.skip_boot_nags);
            sync_perf_overlay_fast_locked();
            acv::camera_set_config(
                static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
                acv::effective_fov_offset(g_menu.cfg),
                g_menu.cfg.user_rsx_aspect_override);
            acv::visual_clarity_set_modes(
                static_cast<acv::ScanTintMode>(acv::effective_scan_tint(g_menu.cfg)),
                static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
            acv::camera_set_performance_mode(std::clamp(g_menu.cfg.performance_mode, 0, 2));
            acv::camera_set_detail_level(std::clamp(g_menu.cfg.detail_level, 0, 2));
            g_menu.reticle_style_fast.store(static_cast<int>(g_menu.cfg.reticle_style),
                                            std::memory_order_release);
            g_menu.reticle_opacity_fast.store(acv::effective_reticle_opacity(g_menu.cfg),
                                              std::memory_order_release);
            acv::input_apply_config(g_menu.cfg);
            g_menu.mode = Mode::InGameHidden;
            g_menu.hits.clear();
            g_menu.focus_items.clear();
            g_menu.visible_fast.store(0, std::memory_order_release);
            acv::input_set_overlay_visible(false, nullptr);
        }
    }
    {
        std::thread join_auth;
        std::thread join_reset;
        std::thread join_preview;
        std::thread join_vd_preview;
        std::thread join_browse;
        std::thread join_net;
        std::thread join_srv;
        std::thread join_shader;
        std::unique_ptr<acv::setup::SetupApp> kill_setup;
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            join_auth       = std::move(g_menu.rpcn_auth_thread);
            join_reset      = std::move(g_menu.world_reset_thread);
            join_preview    = std::move(g_menu.ac_preview_thread);
            join_vd_preview = std::move(g_menu.acvd_preview_thread);
            join_browse     = std::move(g_menu.setup_browse_thread);
            join_net        = std::move(g_menu.net_test_thread);
            join_srv        = std::move(g_menu.server_probe_thread);
            join_shader     = std::move(g_menu.shader_rebuild_thread);
            kill_setup      = std::move(g_menu.setup_app);
        }
        if (kill_setup) kill_setup->shutdown();
        if (join_browse.joinable()) join_browse.join();
        if (join_auth.joinable()) join_auth.join();
        if (join_reset.joinable()) join_reset.join();
        if (join_preview.joinable()) join_preview.join();
        if (join_vd_preview.joinable()) join_vd_preview.join();
        if (join_net.joinable()) join_net.join();
        if (join_srv.joinable()) join_srv.join();
        if (join_shader.joinable()) join_shader.join();
        clear_ac_3d_preview_pending_state();
        clear_acvd_3d_preview_pending_state();
    }
    acv::input_set_preboot_gamepad_active(false);
    rsx_d3d12_overlay_repaint(0);

    if (quit) {
        std::printf("[ACV-Menu] Quit selected -- exiting\n");
        std::fflush(stdout);
        std::fflush(stderr);
        acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
        std::_Exit(0);
    }
    auto write_world_once_tok = [&]() {
        if (restart_write_world_token && !restart_gamedata_root.empty() && !restart_active_profile.empty()) {
            const std::filesystem::path tok_path =
                std::filesystem::path(reinterpret_cast<const char8_t*>(restart_gamedata_root.c_str())) /
                ".world_launch_once";
            std::ofstream out(tok_path, std::ios::out | std::ios::trunc);
            if (out.is_open()) {
                const long long now_sec = static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::seconds>(
                        std::chrono::system_clock::now().time_since_epoch()).count());
                out << restart_active_profile << "\n" << now_sec << "\n";
            }
        }
    };
    if (title_switched) {
        write_world_once_tok();
        ps3_setenv("ACV_SKIP_MENU", "1");
        acv::diagnostics_end_session_clean(acv::resolve_active_paths(g_menu.cfg).data_dir);
        g_instance_guard.release();
        std::fflush(stdout);
        std::fflush(stderr);
        const char* title_env_keys[] = {
            "OVERED_TITLE", "PS3_GAME_MODULE", "ACV_EBOOT", "PS3_VFS_ROOT",
            "PS3_LIBSRE_IMAGE", "PS3_LIBSPURS_JQ_IMAGE", "PS3_DEV_FLASH",
            "PS3_HDD0_ROOT", "PS3_HDD1_ROOT", "PS3_SAVEDATA_ROOT",
            "PS3_SAVEDATA_IMPORT_ROOT", "PS3_SHADER_CACHE", "PS3_RIF_KEY",
            "PS3_NP_COMM_ID", "PS3_NP_SERVICE_ID", "PS3_NP_PRESENCE_TITLE",
            "PS3_TITLE", "SPURS_ROUND_NOTIFY_SKIP", "ACV_NET_MODE",
            "PS3_NET_ONLINE", "PSNR_SERVER", "RPCN_SERVER", "RPCN_USERNAME",
            "RPCN_PASSWORD", "RPCN_TOKEN", "RPCN_INSECURE_TLS",
            "ACV_WORLD_SERVER", "ACV_WORLD_PUBKEY", "ACV_WORLD_ACCOUNT", "ACV_LAUNCHER_WORLD",
            "ACV_WORLD_REGULATION_URL", "ACV_REGULATION_URL", "ACV_REGULATION_PUBKEY",
            "ACV_WORLD_TRACE", "ACV_SKIP_MENU", "OVEREDV_SETUP_ONLY",
        };
        const char* drop_on_title_switch[] = {
            "ACV_60FPS", "ACV_90FPS", "ACV_120FPS", "ACV_SP_60FPS",
            "VBLANK_MHZ", "ACV_GAMEPLAY_VBLANK_MHZ",
            "RSX_SCALE", "RSX_AA", "RSX_OUTFILTER", "RSX_ANISO",
        };
#ifdef _WIN32
        if (const char* app_dir = std::getenv("OVEREDV_APP_DIR"); app_dir && app_dir[0]) {
            trigger_restart(restart_savedata_dir, true, restart_clear_pad_keys);
        }
        wchar_t self_buf[32768]{};
        const DWORD self_n = GetModuleFileNameW(nullptr, self_buf, static_cast<DWORD>(std::size(self_buf) - 1));
        const std::wstring self_exe = (self_n > 0) ? std::wstring(self_buf, self_n)
                                                   : acv::setup::u8_path(current_app_binary_path_u8()).wstring();
        auto set_win_ev = [](const char* k, const char* v) {
            const std::wstring wk = acv::setup::u8_path(k).wstring();
            if (!v || !*v) SetEnvironmentVariableW(wk.c_str(), nullptr);
            else SetEnvironmentVariableW(wk.c_str(), acv::setup::u8_path(v).wstring().c_str());
        };
        for (const char* k : drop_on_title_switch) {
            set_win_ev(k, "");
        }
        for (const char* k : title_env_keys) {
            set_win_ev(k, std::getenv(k));
        }
        set_win_ev("ACV_EBOOT", launch_target_gf.eboot.c_str());
        set_win_ev("ACV_SKIP_MENU", "1");
        set_win_ev("ACV_INTERNAL_REEXEC", "1");
        set_win_ev("OVEREDV_SETUP_ONLY", "");
        std::wstring cmd = L"\"" + self_exe + L"\" \"" +
                           acv::setup::u8_path(launch_target_gf.eboot).wstring() + L"\"";
        std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
        cmd_mut.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(self_exe.c_str(), cmd_mut.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            std::_Exit(0);
        }
        std::fprintf(stderr, "[ACV-Menu] ERROR: CreateProcessW failed during title switch (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        std::_Exit(1);
#else
        std::error_code ec;
        const auto self_p = std::filesystem::read_symlink("/proc/self/exe", ec);
        const std::string bin_p = (!ec && !self_p.empty()) ? acv::setup::path_u8(self_p) : current_app_binary_path_u8();
        std::vector<std::string> env_store;
        auto is_override_key = [&](const std::string& k) {
            for (const char* ok : title_env_keys) {
                if (k == ok) return true;
            }
            for (const char* dk : drop_on_title_switch) {
                if (k == dk) return true;
            }
            return k == "ACV_INTERNAL_REEXEC";
        };
        if (environ) {
            for (char** ep = environ; *ep; ++ep) {
                std::string kv(*ep);
                const size_t eq = kv.find('=');
                const std::string k = (eq == std::string::npos) ? kv : kv.substr(0, eq);
                if (!is_override_key(k)) env_store.push_back(std::move(kv));
            }
        }
        for (const char* k : title_env_keys) {
            if (std::strcmp(k, "OVEREDV_SETUP_ONLY") == 0) continue;
            const char* v = (std::strcmp(k, "ACV_EBOOT") == 0) ? launch_target_gf.eboot.c_str()
                          : (std::strcmp(k, "ACV_SKIP_MENU") == 0) ? "1"
                          : std::getenv(k);
            if (v && *v) env_store.push_back(std::string(k) + "=" + v);
        }
        env_store.push_back("ACV_INTERNAL_REEXEC=1");
        std::vector<char*> envp_ptrs;
        envp_ptrs.reserve(env_store.size() + 1);
        for (auto& s : env_store) envp_ptrs.push_back(s.data());
        envp_ptrs.push_back(nullptr);
        std::vector<char*> argv_exec;
        std::string bin_mut = bin_p;
        std::string eboot_mut = launch_target_gf.eboot;
        argv_exec.push_back(bin_mut.data());
        argv_exec.push_back(eboot_mut.data());
        argv_exec.push_back(nullptr);
        execve(bin_p.c_str(), argv_exec.data(), envp_ptrs.data());
        std::_Exit(1);
#endif
    }
    if (net_mode_changed) {
        write_world_once_tok();
        /* Network mode (Offline <-> Custom Server) changed after ppu_sysprx_register()
         * already bound socket handlers; re-exec straight into gameplay so sysNet/sceNp
         * bind the newly selected mode cleanly. */
        std::printf("[ACV-Menu] Server mode changed -- restarting with updated network bindings\n");
        trigger_restart(restart_savedata_dir, true, restart_clear_pad_keys);
    }
    run_launch_shader_prework_ui(g_menu.loaded_title);
    if (g_menu.loaded_title == overed::TitleId::Acvd) {
        std::string prof_dir = acv::active_profile_savedata_dir(g_menu.cfg);
        if (prof_dir.empty()) {
            const char* sr = std::getenv("PS3_SAVEDATA_ROOT");
            if (sr && *sr) prof_dir = sr;
        }
        acvd_playtime_start(prof_dir);
    }
    install_osk_host_if_interactive();
}

extern "C" int acv_launcher_cli_prelaunch(int* argc, char*** argv)
{
    if (!argc || !argv || !*argv || *argc <= 0) return -1;

    bool want_help = false;
    bool want_version = false;
    bool want_setup = false;
    bool want_portable = false;
    bool want_safe_mode = false;
    bool want_rollback = false;
    bool want_uninstall = false;
    bool uninstall_keep_saves = true;
    bool uninstall_yes = false;
    std::string uninstall_backup_zip;
    std::string explicit_data_dir;
    std::string explicit_src_root;
    std::string explicit_ps3recomp;
    std::string explicit_title;

    int out_c = 1;
    char** av = *argv;
    for (int i = 1; i < *argc; ++i) {
        const char* a = av[i];
        if (!a) continue;
        if (std::strcmp(a, "-h") == 0 || std::strcmp(a, "--help") == 0) {
            want_help = true;
        } else if (std::strcmp(a, "-V") == 0 || std::strcmp(a, "--version") == 0) {
            want_version = true;
        } else if (std::strcmp(a, "--setup") == 0 ||
                   std::strcmp(a, "--reconfigure") == 0 ||
                   std::strcmp(a, "--legacy-setup") == 0) {
            want_setup = true;
        } else if (std::strcmp(a, "--portable") == 0) {
            want_portable = true;
        } else if (std::strcmp(a, "--safe-mode") == 0) {
            want_safe_mode = true;
        } else if (std::strcmp(a, "--rollback") == 0) {
            want_rollback = true;
        } else if (std::strcmp(a, "--uninstall") == 0) {
            want_uninstall = true;
        } else if (std::strcmp(a, "--keep-saves") == 0) {
            uninstall_keep_saves = true;
        } else if (std::strcmp(a, "--remove-saves") == 0) {
            uninstall_keep_saves = false;
        } else if ((std::strcmp(a, "--backup-saves") == 0) && i + 1 < *argc) {
            uninstall_backup_zip = av[++i];
        } else if (std::strncmp(a, "--backup-saves=", 15) == 0) {
            uninstall_backup_zip = a + 15;
        } else if (std::strcmp(a, "-y") == 0 || std::strcmp(a, "--yes") == 0) {
            uninstall_yes = true;
        } else if (std::strcmp(a, "--title") == 0 && i + 1 < *argc) {
            explicit_title = av[++i];
        } else if (std::strncmp(a, "--title=", 8) == 0) {
            explicit_title = a + 8;
        } else if (std::strcmp(a, "--data-dir") == 0 && i + 1 < *argc) {
            explicit_data_dir = av[++i];
        } else if (std::strncmp(a, "--data-dir=", 11) == 0) {
            explicit_data_dir = a + 11;
        } else if (std::strcmp(a, "--src-root") == 0 && i + 1 < *argc) {
            explicit_src_root = av[++i];
        } else if (std::strncmp(a, "--src-root=", 11) == 0) {
            explicit_src_root = a + 11;
        } else if (std::strcmp(a, "--ps3recomp") == 0 && i + 1 < *argc) {
            explicit_ps3recomp = av[++i];
        } else if (std::strncmp(a, "--ps3recomp=", 12) == 0) {
            explicit_ps3recomp = a + 12;
        } else {
            av[out_c++] = av[i];
        }
    }
    av[out_c] = nullptr;
    *argc = out_c;

    if (want_version) {
        std::printf("OveredV %s\n", OVEREDV_VERSION_STR);
        std::fflush(stdout);
        return 0;
    }
    if (want_help) {
        std::printf(
            "OveredV %s - Armored Core V & Verdict Day Native PC Port\n"
            "\n"
            "Usage: OveredV [options] [EBOOT.elf]\n"
            "\n"
            "Options:\n"
            "  --setup, --reconfigure  Open the built-in Game Setup & Install screen\n"
            "  --title <acv|acvd>      Select Armored Core V (acv) or Verdict Day (acvd)\n"
            "  --portable              Use portable data directory next to the executable\n"
            "  --safe-mode             Boot in 720p windowed safe mode without writing INI\n"
            "  --data-dir <DIR>        Override OveredV data/install directory\n"
            "  --src-root <DIR>        Override OveredV source/scripts directory\n"
            "  --ps3recomp <DIR>       Override ps3recomp directory\n"
            "  --rollback              Restore previous OveredV binary backup (.old)\n"
            "  --uninstall             Remove OveredV compiled data/caches (--keep-saves default)\n"
            "    --keep-saves          Preserve save profiles during --uninstall (default)\n"
            "    --remove-saves        Also delete local save profiles during --uninstall\n"
            "    --backup-saves <ZIP>  Export all save profiles to <ZIP> before --uninstall\n"
            "    -y, --yes             Run --uninstall non-interactively\n"
            "  -V, --version           Print OveredV version and exit\n"
            "  -h, --help              Show this help message and exit\n",
            OVEREDV_VERSION_STR);
        std::fflush(stdout);
        return 0;
    }

    if (!explicit_title.empty()) {
        const auto tid = overed::title_id_from_key(explicit_title.c_str());
        const char* tkey = overed::title_descriptor(tid).key;
        acv::setup::setup_export("OVERED_TITLE", tkey);
        ps3_setenv("OVERED_TITLE", tkey);
    }
    if (!explicit_src_root.empty()) {
        acv::setup::setup_export("OVEREDV_SRC_ROOT", explicit_src_root);
        ps3_setenv("OVEREDV_SRC_ROOT", explicit_src_root.c_str());
    }
    if (!explicit_ps3recomp.empty()) {
        acv::setup::setup_export("OVEREDV_PS3RECOMP_DIR", explicit_ps3recomp);
        ps3_setenv("OVEREDV_PS3RECOMP_DIR", explicit_ps3recomp.c_str());
    }
    if (want_safe_mode) {
        acv::setup::setup_export("OVEREDV_SAFE_MODE", "1");
        ps3_setenv("OVEREDV_SAFE_MODE", "1");
    }
    if (want_setup) {
        acv::setup::setup_export("OVEREDV_SETUP_ONLY", "1");
        acv::setup::setup_export("OVEREDV_OPEN_SETUP", "1");
        ps3_setenv("OVEREDV_SETUP_ONLY", "1");
        ps3_setenv("OVEREDV_OPEN_SETUP", "1");
    }

    const std::string self_bin = current_app_binary_path_u8();
    std::string app_dir;
    if (!self_bin.empty()) {
        app_dir = acv::setup::path_u8(acv::setup::u8_path(self_bin).parent_path());
    }
    if (!explicit_data_dir.empty()) {
        acv::setup::setup_export("OVEREDV_DATA_DIR", explicit_data_dir);
        ps3_setenv("OVEREDV_DATA_DIR", explicit_data_dir.c_str());
    } else if (want_portable && !app_dir.empty()) {
        acv::setup::setup_export("OVEREDV_DATA_DIR", app_dir);
        acv::setup::setup_export("OVEREDV_PORTABLE_MODE", "portable (--portable)");
        ps3_setenv("OVEREDV_DATA_DIR", app_dir.c_str());
        ps3_setenv("OVEREDV_PORTABLE_MODE", "portable (--portable)");
    }

    if (want_rollback || want_uninstall) {
        acv::LauncherConfig tmp_cfg;
        const auto ap = acv::resolve_active_paths(tmp_cfg);
        const std::string data_dir = ap.data_dir;

        if (want_rollback) {
            const char* appimg = std::getenv("APPIMAGE");
            const std::string rb_target = (appimg && *appimg) ? std::string(appimg) : self_bin;
            const auto rres = acv::maint::apply_rollback(data_dir, rb_target);
            std::fprintf(rres.ok ? stdout : stderr, "%s\n", rres.message.c_str());
            std::fflush(nullptr);
            return rres.ok ? 0 : 1;
        }
        if (!uninstall_yes) {
#ifndef _WIN32
            if (isatty(STDIN_FILENO)) {
                std::printf("Uninstall OveredV data from '%s' (%s)? [y/N]: ",
                            data_dir.c_str(),
                            uninstall_keep_saves ? "keeping saves" : "DELETING SAVES");
                std::fflush(stdout);
                char line[32] = {};
                if (!std::fgets(line, sizeof(line), stdin) || (line[0] != 'y' && line[0] != 'Y')) {
                    std::printf("Aborted.\n");
                    return 1;
                }
            } else
#endif
            {
                std::fprintf(stderr, "Refusing non-interactive --uninstall without --yes (-y).\n");
                return 1;
            }
        }
        acv::maint::UninstallOptions uopts;
        uopts.keep_saves = uninstall_keep_saves;
        uopts.export_saves_zip_path = uninstall_backup_zip;
        uopts.clear_custom_pointer = true;
        uopts.portable_app_dir = app_dir;
        uopts.remove_portable_txt = ap.portable_txt_present;
        const auto ures = acv::maint::uninstall_overedv_data(data_dir, uopts);
        std::fprintf(ures.ok ? stdout : stderr, "%s\n", ures.message.c_str());
        std::fflush(nullptr);
        return ures.ok ? 0 : 1;
    }

    return -1;
}
