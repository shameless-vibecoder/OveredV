#include "acv_menu.h"
#include "acv_camera.h"
#include "acv_config.h"
#include "acv_discord.h"
#include "acv_fps.h"
#include "acv_input.h"
#include "acv_menu_nav.h"
#include "acv_osk_logic.h"
#include "acv_overlay_d3d12.h"
#include "acv_save_pvp.h"
#include "acv_social.h"
#include "acv_tactical_map.h"
#include "acv_ui_mouse.h"
#include "acv_updater.h"
#include "acv_visual_clarity.h"
#include "acv_welcome.h"
#include "acv_world.h"
#include "cellOskDialog.h"
extern "C" void cellAudioSetHostMute(int mute);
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
};

/* Authentic Armored Core V industrial HUD palette (0xRRGGBBAA), matched to
 * ACV's in-game Workshop / Options / Assembly monitor bezel & cyan-gloss UI. */
constexpr uint32_t kColBezelTop      = 0x101318FFu;
constexpr uint32_t kColBezelBot      = 0x07090CFFu;
constexpr uint32_t kColScreenTop     = 0x18212AFFu;
constexpr uint32_t kColScreenBot     = 0x0C1117FFu;
constexpr uint32_t kColBackdrop      = 0x040609D0u;
constexpr uint32_t kColInsetBg       = 0x070A0EFFu;
constexpr uint32_t kColBracketCyan   = 0x3EC8B4D8u; /* ACV Options cyan section rule */
constexpr uint32_t kColTitleOrange   = 0xF05A28FFu; /* ACV Workshop/Options header red-orange */
constexpr uint32_t kColAccent        = 0xF26E26FFu; /* ACV fiery orange values & gauges */
constexpr uint32_t kColCyan          = 0x5CE0FFFFu; /* ACV glowing ice-cyan selection */
constexpr uint32_t kColCyanSoft      = 0x4AD4C0FFu;
constexpr uint32_t kColDangerHover   = 0xE65252FFu;
constexpr uint32_t kColText          = 0xE8F0F8FFu;
constexpr uint32_t kColTextDim       = 0x8E9EAEFFu;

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

enum class ModalKind {
    None = 0,
    NewProfile,
    CloneProfile,
    PvpProfile,
    DeleteConfirm,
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
};

struct HitRect {
    float x = 0, y = 0, w = 0, h = 0;
    int   action = 0;
    int   param  = 0;
};

enum ActionId {
    ACT_NONE = 0,
    ACT_TAB,
    ACT_LAUNCH,
    ACT_QUIT,
    ACT_SELECT_PROFILE,
    ACT_USE_PROFILE,
    ACT_NEW_PROFILE,
    ACT_CLONE_PROFILE,
    ACT_NEW_PVP_PROFILE,
    ACT_DELETE_PROFILE,
    ACT_SELECT_SERVER,
    ACT_EDIT_ONLINE_ID,
    ACT_EDIT_HOST,
    ACT_EDIT_PORT,
    ACT_EDIT_P2P_PORT,
    ACT_EDIT_RPCN_USER,
    ACT_EDIT_RPCN_PASS,
    ACT_EDIT_RPCN_NEW_PASS,
    ACT_EDIT_RPCN_EMAIL,
    ACT_EDIT_RPCN_TOKEN,
    ACT_RPCN_VIEW,
    ACT_RPCN_SWITCH_ACCOUNT,
    ACT_TOGGLE_SERVER_PROTO,
    ACT_TOGGLE_INSECURE_TLS,
    ACT_TOGGLE_WORLD_MODE,
    ACT_EDIT_WORLD_HOST,
    ACT_EDIT_WORLD_PORT,
    ACT_EDIT_WORLD_PUBKEY,
    ACT_RPCN_CREATE_ACCOUNT,
    ACT_RPCN_TEST_LOGIN,
    ACT_RPCN_SEND_RESET,
    ACT_RPCN_RESET_PASS,
    ACT_CYCLE_SCALE,
    ACT_CYCLE_ASPECT_MODE,
    ACT_CYCLE_FOV_OFFSET,
    ACT_CYCLE_AA,
    ACT_CYCLE_OUTFILTER,
    ACT_CYCLE_ANISO,
    ACT_TOGGLE_60FPS,
    ACT_TOGGLE_BORDERLESS,
    ACT_CYCLE_AUDIO_LAG,
    ACT_TOGGLE_MUTE_UNFOCUSED,
    ACT_TOGGLE_SPURS,
    ACT_TOGGLE_SKIP_MENU,
    ACT_TOGGLE_SKIP_BOOT_NAGS,
    ACT_TOGGLE_CHECK_UPDATES,
    ACT_CYCLE_SCAN_TINT,
    ACT_CYCLE_DISTORTION,
    ACT_TOGGLE_DISCORD_RPC,
    ACT_COPY_BUG_REPORT,
    ACT_OPEN_GITHUB_ISSUES,
    ACT_OPEN_UPDATE_URL,
    ACT_TOGGLE_KBM,
    ACT_TOGGLE_MOUSE_LOOK,
    ACT_TOGGLE_MOUSE_AIM_MODE,
    ACT_CYCLE_RETICLE_COLOR,
    ACT_CYCLE_RETICLE_OPACITY,
    ACT_CYCLE_CHASE_ELASTICITY,
    ACT_CYCLE_MOUSE_DEADZONE,
    ACT_CYCLE_MOUSE_GAMMA,
    ACT_RESET_AIM_DEFAULTS,
    ACT_CYCLE_BUTTON_GLYPHS,
    ACT_CYCLE_VIRTUAL_KEYBOARD,
    ACT_TOGGLE_MOUSE_MENUS,
    ACT_CYCLE_MOUSE_SENS,
    ACT_CYCLE_ZOOM_SENS,
    ACT_CYCLE_MOUSE_Y_SCALE,
    ACT_TOGGLE_MOUSE_INVERT_Y,
    ACT_CYCLE_GYRO_MODE,
    ACT_CYCLE_GYRO_SENS,
    ACT_TOGGLE_GYRO_INVERT_Y,
    ACT_REBIND_KEY,
    ACT_RESET_KEYBINDS,
    ACT_OVERLAY_PAGE,
    ACT_MODAL_OK,
    ACT_MODAL_WORLD_CLONE_LAUNCH,
    ACT_MODAL_PASTE,
    ACT_MODAL_CLEAR,
    ACT_MODAL_CANCEL,
    ACT_MODAL_TOGGLE_MASK,
    ACT_MODAL_TOGGLE_VKB,
    ACT_MODAL_KEY,
    ACT_MODAL_BACKSPACE,
    ACT_MODAL_SHIFT,
    ACT_INGAME_RESUME,
    ACT_INGAME_RESTART_MENU,
    ACT_OSK_OK,
    ACT_OSK_PASTE,
    ACT_OSK_CLEAR,
    ACT_OSK_CANCEL,
    ACT_OSK_TOGGLE_VKB,
    ACT_OSK_KEY,
    ACT_OSK_BACKSPACE,
    ACT_OSK_SHIFT,
    ACT_SOCIAL_SUBTAB,
    ACT_SOCIAL_ADD_FRIEND,
    ACT_SOCIAL_SELECT_PILOT,
    ACT_SOCIAL_INVITE_ROW,
    ACT_SOCIAL_SCROLL,
    ACT_SOCIAL_CARD_TOGGLE_FRIEND,
    ACT_SOCIAL_CARD_INVITE,
    ACT_SOCIAL_CARD_TOGGLE_BLOCK,
    ACT_SOCIAL_CARD_CLOSE,
    ACT_SOCIAL_ROOM_MEMBER,
    ACT_SOCIAL_COPY_ROOM,
    ACT_SOCIAL_JOIN_INVITE,
    ACT_SOCIAL_VIEW_INVITE,
    ACT_SOCIAL_DISMISS_INVITE,
    ACT_SOCIAL_ACCEPT_FRIEND_REQ,
    ACT_SOCIAL_DECLINE_FRIEND_REQ,
    ACT_SOCIAL_REFRESH,
};

struct MenuState {
    /* Lock hierarchy: osk_lifecycle_mtx -> mtx (never reversed).
     * osk_lifecycle_mtx serializes OSK open/close/finish transitions and their
     * host side effects (input hold, overlay repaint, cellOskDialog_host_finish). */
    std::mutex              osk_lifecycle_mtx;
    std::mutex              mtx;
    std::condition_variable cv;

    acv::LauncherConfig cfg;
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
    int                 rpcn_panel = 0;      /* 0 = Sign In, 1 = Create, 2 = Recover */
    bool                rpcn_need_code = false;
    bool                rpcn_switch_account = false;
    std::string         rpcn_reset_new_pass; /* transient until ResetPassword succeeds */

    Mode                mode = Mode::InGameHidden;
    Mode                osk_prev_mode = Mode::InGameHidden;
    std::atomic<int>      visible_fast{0};
    std::atomic<uint64_t> pad_release_guard_gen{0};
    uint64_t              pad_release_guard_seq = 0;
    std::atomic<int>      reticle_color_fast{0};
    std::atomic<int>    reticle_opacity_fast{65};
    std::atomic<int>    window_focused{1};
    std::atomic<int>    mute_unfocused_fast{0};
    bool                launch_requested = false;
    bool                quit_requested = false;
    bool                restart_requested = false;
    std::string         pending_open_url;

    Tab                 tab = Tab::Profiles;
    int                 overlay_page = 0; /* 0 = Display/Controls, 1 = Aim & Reticle, 2 = Online & Friends */
    int                 selected_profile_row = 0;
    int                 profile_scroll = 0;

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
    std::string         modal_input;
    std::string         modal_target_id;
    std::string         modal_err;
    bool                modal_untouched = false;
    bool                modal_show_pass = false;
    bool                modal_vkb_open = false;
    bool                osk_vkb_open = false;
    int                 vkb_layer = 0; /* 0 = lower, 1 = UPPER, 2 = 123/symbols */
    uint64_t            confirm_quit_until_ms = 0;
    uint64_t            confirm_restart_until_ms = 0;

    acv::OskState       osk;
    bool                osk_host_registered = false;

    std::string         status_msg;
    bool                status_is_err = false;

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
};

MenuState g_menu;

void set_status_locked(const std::string& msg, bool is_err = false)
{
    g_menu.status_msg = msg;
    g_menu.status_is_err = is_err;
}

void save_config_locked()
{
    std::string err;
    if (!acv::config_save(g_menu.cfg, &err)) {
        set_status_locked(err.empty() ? "Failed saving acv_launcher.ini" : err, true);
    }
}

void trigger_restart(const std::string& default_savedata_dir, bool skip_menu, bool clear_launcher_pad_keys)
{
#ifndef _WIN32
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
        std::vector<std::string> env_store;
        auto should_drop = [&](const std::string& kv) -> bool {
            const size_t eq = kv.find('=');
            const std::string k = (eq == std::string::npos) ? kv : kv.substr(0, eq);
            if (k == "ACV_SKIP_MENU" || k == "PAD_FILE" || k == "ACV_AUTOPAD" ||
                k == "RPCN_PASSWORD" || k == "RPCN_TOKEN" ||
                k == "RPCN_SERVER" || k == "RPCN_USERNAME" || k == "RPCN_INSECURE_TLS" ||
                k == "PSNR_SERVER" || k == "PS3_NET_ONLINE" || k == "PS3_NP_ONLINE_ID" ||
                k == "ACV_NET_MODE" || k == "ACV_SERVER_PROTO" ||
                k == "ACV_SERVER_HOST" || k == "ACV_SERVER_PORT" ||
                k == "RSX_SCALE" || k == "RSX_AA" || k == "RSX_OUTFILTER" || k == "RSX_ANISO" ||
                k == "ACV_60FPS" || k == "ACV_SP_60FPS") return true;
            if (!default_savedata_dir.empty() &&
                (k == "PS3_SAVEDATA_ROOT" || k == "ACV_DEFAULT_SAVEDATA_ROOT")) return true;
            if (clear_launcher_pad_keys && (k == "PAD_KEYS" || k == "ACV_LAUNCHER_PAD_KEYS")) return true;
            return false;
        };
        if (environ) {
            for (char** ep = environ; *ep; ++ep) {
                std::string kv(*ep);
                if (!should_drop(kv)) env_store.push_back(std::move(kv));
            }
        }
        if (!default_savedata_dir.empty()) {
            env_store.push_back("PS3_SAVEDATA_ROOT=" + default_savedata_dir);
            env_store.push_back("ACV_DEFAULT_SAVEDATA_ROOT=" + default_savedata_dir);
        }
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
    auto u8_to_w = [](const std::string& s) -> std::wstring {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return {};
        std::wstring out(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
        return out;
    };
    if (!default_savedata_dir.empty()) {
        std::wstring wsave = u8_to_w(default_savedata_dir);
        SetEnvironmentVariableW(L"PS3_SAVEDATA_ROOT", wsave.c_str());
        SetEnvironmentVariableW(L"ACV_DEFAULT_SAVEDATA_ROOT", wsave.c_str());
    }
    SetEnvironmentVariableW(L"ACV_SKIP_MENU", skip_menu ? L"1" : L"0");
    SetEnvironmentVariableW(L"PAD_FILE", NULL);
    SetEnvironmentVariableW(L"ACV_AUTOPAD", NULL);
    SetEnvironmentVariableW(L"RPCN_PASSWORD", NULL);
    SetEnvironmentVariableW(L"RPCN_TOKEN", NULL);
    SetEnvironmentVariableW(L"RPCN_SERVER", NULL);
    SetEnvironmentVariableW(L"RPCN_USERNAME", NULL);
    SetEnvironmentVariableW(L"RPCN_INSECURE_TLS", NULL);
    SetEnvironmentVariableW(L"PSNR_SERVER", NULL);
    SetEnvironmentVariableW(L"PS3_NET_ONLINE", NULL);
    SetEnvironmentVariableW(L"PS3_NP_ONLINE_ID", NULL);
    SetEnvironmentVariableW(L"ACV_NET_MODE", NULL);
    SetEnvironmentVariableW(L"ACV_SERVER_PROTO", NULL);
    SetEnvironmentVariableW(L"ACV_SERVER_HOST", NULL);
    SetEnvironmentVariableW(L"ACV_SERVER_PORT", NULL);
    SetEnvironmentVariableW(L"RSX_SCALE", NULL);
    SetEnvironmentVariableW(L"RSX_AA", NULL);
    SetEnvironmentVariableW(L"RSX_OUTFILTER", NULL);
    SetEnvironmentVariableW(L"RSX_ANISO", NULL);
    SetEnvironmentVariableW(L"ACV_60FPS", NULL);
    SetEnvironmentVariableW(L"ACV_SP_60FPS", NULL);
    if (clear_launcher_pad_keys) {
        SetEnvironmentVariableW(L"PAD_KEYS", NULL);
        SetEnvironmentVariableW(L"ACV_LAUNCHER_PAD_KEYS", NULL);
    }
    std::wstring exe_path(32768, L'\0');
    DWORD exe_len = GetModuleFileNameW(NULL, exe_path.data(), static_cast<DWORD>(exe_path.size()));
    if (exe_len > 0 && exe_len < exe_path.size()) exe_path.resize(exe_len);
    else exe_path.clear();

    const wchar_t* raw_cmd = GetCommandLineW();
    std::wstring wcmd = raw_cmd ? raw_cmd : (L"\"" + exe_path + L"\"");
    std::vector<wchar_t> mutable_cmd(wcmd.begin(), wcmd.end());
    mutable_cmd.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const DWORD cflags = (GetConsoleWindow() == NULL) ? CREATE_NO_WINDOW : 0u;
    std::fflush(stdout);
    std::fflush(stderr);
    if (CreateProcessW(exe_path.empty() ? NULL : exe_path.c_str(),
                       mutable_cmd.data(), NULL, NULL, TRUE, cflags, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        std::fprintf(stderr, "[ACV-Menu] restart CreateProcessW failed (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        std::fflush(stderr);
    }
#endif
    std::_Exit(0);
}

bool is_online_mode(const acv::LauncherConfig& cfg)
{
    if (cfg.online_without_psnr) return true;
    int sidx = cfg.active_server_idx;
    if (sidx < 0 || sidx >= static_cast<int>(cfg.servers.size())) return false;
    return cfg.servers[static_cast<size_t>(sidx)].mode != acv::NetMode::Offline;
}

void apply_live_settings_locked()
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d", g_menu.cfg.rsx_scale);
    ps3_setenv("RSX_SCALE", buf);
    std::snprintf(buf, sizeof(buf), "%d", g_menu.cfg.rsx_aa);
    ps3_setenv("RSX_AA", buf);
    std::snprintf(buf, sizeof(buf), "%d", g_menu.cfg.rsx_outfilter);
    ps3_setenv("RSX_OUTFILTER", buf);
    std::snprintf(buf, sizeof(buf), "%d", g_menu.cfg.rsx_aniso);
    ps3_setenv("RSX_ANISO", buf);
    std::snprintf(buf, sizeof(buf), "%d", g_menu.cfg.audio_lag_blocks);
    ps3_setenv("AUDIO_LAG_BLOCKS", buf);
    std::snprintf(buf, sizeof(buf), "%d", g_menu.cfg.spurs_boost);
    ps3_setenv("SPURS_BOOST_MULTI_SPUS", buf);
    if (!g_menu.cfg.user_pad_keys_override) {
        const std::string eff_keys = g_menu.cfg.kbm_enabled
            ? acv::build_effective_pad_keys(
                  static_cast<acv::KbmPreset>(std::clamp(g_menu.cfg.kbm_preset, 0, 1)),
                  g_menu.cfg.pad_keys_custom)
            : std::string();
        ps3_setenv("PAD_KEYS", eff_keys.c_str());
        ps3_setenv("ACV_LAUNCHER_PAD_KEYS", "1");
    }
    const bool en60 = acv::effective_60fps(g_menu.cfg);
    ps3_setenv("ACV_60FPS", en60 ? "1" : "0");
    ps3_setenv("ACV_SP_60FPS", en60 ? "1" : "0");
    acv::fps_set_60fps(en60);
    acv::camera_set_config(
        static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
        g_menu.cfg.fov_offset,
        g_menu.cfg.user_rsx_aspect_override);
    acv::welcome_set_skip_boot_nags(g_menu.cfg.skip_boot_nags);
    acv::visual_clarity_set_modes(
        static_cast<acv::ScanTintMode>(std::clamp(g_menu.cfg.scan_tint, 0, 2)),
        static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
    acv::discord_set_enabled(g_menu.cfg.discord_rpc);
    g_menu.reticle_color_fast.store(static_cast<int>(g_menu.cfg.reticle_color),
                                    std::memory_order_release);
    g_menu.reticle_opacity_fast.store(std::clamp(g_menu.cfg.reticle_opacity, 25, 100),
                                      std::memory_order_release);
    g_menu.mute_unfocused_fast.store(g_menu.cfg.mute_unfocused ? 1 : 0, std::memory_order_release);
    cellAudioSetHostMute((g_menu.cfg.mute_unfocused &&
                          g_menu.window_focused.load(std::memory_order_acquire) == 0) ? 1 : 0);
    acv::input_apply_config(g_menu.cfg);
    rsx_d3d12_set_borderless(g_menu.cfg.borderless ? 1 : 0);
}

std::string map_host_for_cfg(const acv::LauncherConfig& cfg)
{
    const auto ep = acv::active_server_endpoint(cfg);
    if (ep.mode == acv::NetMode::Offline) {
        return {};
    }
    if (ep.mode == acv::NetMode::Custom) {
        return ep.host.empty() ? std::string("v.overed.link") : ep.host;
    }
    return "v.overed.link";
}

uint64_t now_steady_ms()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string mask_password_str(const std::string& p)
{
    if (p.empty()) return "(not set)";
    return std::string(std::min<size_t>(p.size(), 16), '*');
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

void start_rpcn_auth_action_locked(RpcnAuthOp op)
{
    if (g_menu.rpcn_auth_busy) {
        set_status_locked("RPCN request already in progress...", false);
        return;
    }
    const auto ep = acv::active_server_endpoint(g_menu.cfg);
    if (ep.mode == acv::NetMode::Offline || ep.protocol != acv::ServerProtocol::Rpcn) {
        set_status_locked("Select OVERED or an RPCN server first", true);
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
    if (mk == ModalKind::EditWorldPubkey) return 256;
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

void close_modal_locked()
{
    g_menu.modal = ModalKind::None;
    scrub_string(g_menu.modal_input);
    g_menu.modal_err.clear();
    g_menu.modal_untouched = false;
    g_menu.modal_show_pass = false;
    g_menu.modal_vkb_open = false;
}

void open_text_modal_locked(ModalKind mk, const std::string& initial)
{
    g_menu.modal = mk;
    g_menu.modal_input = initial;
    g_menu.modal_err.clear();
    g_menu.modal_untouched = !initial.empty();
    g_menu.modal_show_pass = false;
    g_menu.modal_vkb_open = initial_vkb_open_locked();
    g_menu.vkb_layer = (mk == ModalKind::EditServerPort || mk == ModalKind::EditP2PPort ||
                        mk == ModalKind::EditWorldPort) ? 2 : 0;
}

bool is_confirm_modal(ModalKind mk)
{
    return mk == ModalKind::DeleteConfirm || mk == ModalKind::WorldSyncWarn || mk == ModalKind::RebindKey;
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
    acv::config_apply_env(cfg);
    const auto ep = acv::active_server_endpoint(cfg);
    if (ep.mode != acv::NetMode::Offline && ep.protocol == acv::ServerProtocol::Rpcn) {
        /* Scope credentials to the host they were saved for so switching from OVERED
         * to an untrusted CUSTOM/LOCAL server never leaks the player's OVERED password. */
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
        if (eq_ci_str(ep.host, scope)) {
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

void commit_modal_locked()
{
    std::string err;
    switch (g_menu.modal) {
    case ModalKind::NewProfile:
        if (acv::profile_create(g_menu.cfg, g_menu.modal_input, &err)) {
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            set_status_locked("Created & selected profile '" + g_menu.cfg.active_profile + "'");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::CloneProfile:
        if (acv::profile_clone(g_menu.cfg, g_menu.modal_target_id, g_menu.modal_input, &err)) {
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            set_status_locked("Cloned '" + g_menu.modal_target_id + "' -> '" + g_menu.cfg.active_profile + "'");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
    case ModalKind::PvpProfile: {
        acv::PvpUnlockSummary sum{};
        if (acv::profile_create_pvp_ready(g_menu.cfg, g_menu.modal_target_id, g_menu.modal_input, {}, &sum, &err)) {
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            std::string msg = "Created PvP-Ready profile '" + g_menu.cfg.active_profile +
                              "' (99,999,999 Au, Team Lv 50";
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
    case ModalKind::DeleteConfirm:
        if (acv::profile_delete(g_menu.cfg, g_menu.modal_target_id, &err)) {
            g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
            save_config_locked();
            set_status_locked("Deleted profile '" + g_menu.modal_target_id + "'");
            g_menu.modal = ModalKind::None;
            g_menu.modal_err.clear();
        } else {
            g_menu.modal_err = err;
        }
        break;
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
        close_modal_locked();
        save_config_locked();
        g_menu.launch_requested = true;
        g_menu.cv.notify_all();
        break;
    case ModalKind::RebindKey:
        /* Clicking "BIND LMB (MOUSE1)" inside the RebindKey modal binds mouse1 cleanly. */
        if (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount) {
            const auto& desc = acv::kRemapActions[g_menu.rebind_action_idx];
            g_menu.cfg.pad_keys_custom = acv::set_custom_pad_key(
                g_menu.cfg.pad_keys_custom, desc.pad_target, "mouse1");
            g_menu.cfg.kbm_enabled = true;
            apply_live_settings_locked();
            save_config_locked();
            set_status_locked(std::string("Bound ") + desc.label + " -> MOUSE1 (applied live)");
        }
        g_menu.rebind_action_idx = -1;
        close_modal_locked();
        break;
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

    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode != Mode::InGameOsk) {
            g_menu.osk_prev_mode = (g_menu.mode == Mode::InGameOverlay)
                                 ? Mode::InGameOverlay : Mode::InGameHidden;
        }
        g_menu.osk.open(prompt, text, limit);
        g_menu.osk_vkb_open = initial_vkb_open_locked();
        g_menu.vkb_layer = 0;
        g_menu.mode = Mode::InGameOsk;
        clear_nav_targets_locked(g_menu.nav.pad_focus_active());
        g_menu.pad_repeater.arm_suppress_on_next_poll();
        g_menu.pad_release_guard_gen.store(0ull, std::memory_order_release);
        g_menu.visible_fast.store(1, std::memory_order_release);
    }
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
    if (ps3_no_user_input() || raw_host.empty()) {
        acv::tactical_map_clear();
        return;
    }
    const bool is_ip_or_local = (raw_host == "localhost") ||
                                std::isdigit(static_cast<unsigned char>(raw_host[0])) != 0;
    const bool use_https = !is_ip_or_local;
    acv::tactical_map_start_fetch(raw_host, use_https ? 443 : 36101, use_https, /*use_v2=*/true);
}

void execute_action_locked(int action, int param, int* osk_finish_req = nullptr,
                           uint64_t* osk_finish_gen = nullptr, bool* resume_req = nullptr)
{
    switch (action) {
    case ACT_TAB:
        g_menu.tab = static_cast<Tab>(std::clamp(param, 0, 4));
        break;
    case ACT_OVERLAY_PAGE:
        g_menu.overlay_page = std::clamp(param, 0, 2);
        if (g_menu.overlay_page == 2) {
            acv::social_request_presence_now();
            start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
        }
        break;
    case ACT_LAUNCH: {
        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        const bool world_active =
            !g_menu.cfg.user_world_override && g_menu.cfg.world_mode &&
            (ep.mode == acv::NetMode::Overed ||
             (ep.mode == acv::NetMode::Custom && !g_menu.cfg.world_pubkey_path.empty()));
        const int pidx = acv::active_profile_index(g_menu.cfg);
        if (world_active && pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& prof = g_menu.cfg.profiles[static_cast<size_t>(pidx)];
            if (prof.has_save && !prof.world_synced) {
                g_menu.modal = ModalKind::WorldSyncWarn;
                g_menu.modal_target_id = prof.id;
                g_menu.modal_err.clear();
                break;
            }
        }
        save_config_locked();
        g_menu.launch_requested = true;
        g_menu.cv.notify_all();
        break;
    }
    case ACT_QUIT:
        if (g_menu.mode != Mode::PrebootMenu) {
            const uint64_t now = now_steady_ms();
            if (now > g_menu.confirm_quit_until_ms) {
                g_menu.confirm_quit_until_ms = now + 4000ull;
                g_menu.confirm_restart_until_ms = 0;
                set_status_locked("Press QUIT GAME again within 4s to exit Armored Core V.", true);
                break;
            }
            save_config_locked();
            g_menu.quit_requested = true;
            g_menu.cv.notify_all();
            std::fflush(stdout);
            std::fflush(stderr);
            std::_Exit(0);
        }
        save_config_locked();
        g_menu.quit_requested = true;
        g_menu.cv.notify_all();
        break;
    case ACT_SELECT_PROFILE:
        if (param >= 0 && param < static_cast<int>(g_menu.cfg.profiles.size())) {
            g_menu.selected_profile_row = param;
            g_menu.cfg.active_profile = g_menu.cfg.profiles[static_cast<size_t>(param)].id;
            save_config_locked();
            set_status_locked("Active profile: " + g_menu.cfg.profiles[static_cast<size_t>(param)].display_name);
        }
        break;
    case ACT_USE_PROFILE:
        if (g_menu.selected_profile_row >= 0 &&
            g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& p = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
            g_menu.cfg.active_profile = p.id;
            save_config_locked();
            set_status_locked("Active profile: " + p.display_name);
        }
        break;
    case ACT_NEW_PROFILE:
        open_text_modal_locked(ModalKind::NewProfile, "");
        break;
    case ACT_CLONE_PROFILE:
        if (g_menu.selected_profile_row >= 0 &&
            g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& src = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
            g_menu.modal_target_id = src.id;
            const std::string base = !src.pilot_name.empty()
                ? src.pilot_name
                : (src.is_default ? std::string("Pilot") : src.id);
            std::string init = acv::make_unique_profile_name(g_menu.cfg, base, "_copy");
            open_text_modal_locked(ModalKind::CloneProfile, init);
        }
        break;
    case ACT_NEW_PVP_PROFILE:
        if (g_menu.selected_profile_row >= 0 &&
            g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& src = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
            if (!src.has_save) {
                set_status_locked("Selected profile has no GPROG.DAT yet - select a profile with a save first", true);
                break;
            }
            g_menu.modal_target_id = src.id;
            const std::string base = !src.pilot_name.empty()
                ? src.pilot_name
                : (src.is_default ? std::string("Pilot") : src.id);
            std::string init = acv::make_unique_profile_name(g_menu.cfg, base, "_pvp");
            open_text_modal_locked(ModalKind::PvpProfile, init);
        }
        break;
    case ACT_DELETE_PROFILE:
        if (g_menu.selected_profile_row >= 0 &&
            g_menu.selected_profile_row < static_cast<int>(g_menu.cfg.profiles.size())) {
            const auto& tgt = g_menu.cfg.profiles[static_cast<size_t>(g_menu.selected_profile_row)];
            if (tgt.is_default) {
                set_status_locked("Default profile cannot be deleted", true);
            } else {
                g_menu.modal = ModalKind::DeleteConfirm;
                g_menu.modal_target_id = tgt.id;
                g_menu.modal_err.clear();
            }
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
        g_menu.cfg.world_mode = !g_menu.cfg.world_mode;
        save_config_locked();
        set_status_locked(g_menu.cfg.world_mode
                              ? "Experimental World Mode ENABLED (GPROG.DAT auto-backs up before launch)"
                              : "Experimental World Mode disabled (standard Free Battle / Solo)");
        break;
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
        set_status_locked(std::string("Field of View (3D): ") + acv::fov_offset_label(g_menu.cfg.fov_offset) +
                          " (sniper zoom preserved, applied live)");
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
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Output Filter: ") + acv::rsx_outfilter_label(g_menu.cfg.rsx_outfilter) +
                          " (applied live)");
        break;
    }
    case ACT_CYCLE_ANISO: {
        static constexpr int kAniso[4] = { 0, 4, 8, 16 };
        g_menu.cfg.rsx_aniso = acv::step_preset_int(g_menu.cfg.rsx_aniso, kAniso, 4, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Anisotropic Filtering: ") + acv::rsx_aniso_label(g_menu.cfg.rsx_aniso) +
                          " (applied live)");
        break;
    }
    case ACT_TOGGLE_60FPS:
        g_menu.cfg.fps_60 = !g_menu.cfg.fps_60;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.fps_60
            ? "Frame Rate: 60 FPS (applied live)"
            : "Frame Rate: 30 FPS (Native PS3 cadence, applied live)");
        break;
    case ACT_TOGGLE_BORDERLESS:
        g_menu.cfg.borderless = (rsx_d3d12_borderless() == 0);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.borderless ? "Borderless Fullscreen: ON" : "Borderless Fullscreen: OFF");
        break;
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
    case ACT_TOGGLE_SKIP_MENU:
        g_menu.cfg.skip_menu_on_boot = !g_menu.cfg.skip_menu_on_boot;
        save_config_locked();
        set_status_locked(g_menu.cfg.skip_menu_on_boot
            ? "Boot menu will be skipped (ESC / L3+R3 opens overlay in-game)"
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
        if (g_menu.cfg.check_updates) {
            acv::updater_start_check(OVEREDV_VERSION_STR, true);
        }
        set_status_locked(g_menu.cfg.check_updates
            ? "Startup update check enabled (GitHub releases/latest)"
            : "Startup update check disabled");
        break;
    case ACT_CYCLE_SCAN_TINT: {
        const int dir = (param < 0) ? -1 : 1;
        g_menu.cfg.scan_tint = (g_menu.cfg.scan_tint + 3 + dir) % 3;
        apply_live_settings_locked();
        save_config_locked();
        const auto m = static_cast<acv::ScanTintMode>(g_menu.cfg.scan_tint);
        set_status_locked(std::string("Scan Mode Blue Tint -> ") + acv::scan_tint_mode_label(m) + " (live)");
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
    case ACT_TOGGLE_DISCORD_RPC:
        g_menu.cfg.discord_rpc = !g_menu.cfg.discord_rpc;
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(g_menu.cfg.discord_rpc
            ? "Discord Rich Presence enabled (optional; silently inactive if Discord is not running)"
            : "Discord Rich Presence disabled");
        break;
    case ACT_COPY_BUG_REPORT: {
        const std::string summary = acv::build_bug_report_summary(g_menu.cfg, OVEREDV_VERSION_STR);
        bool copied = false;
        {
            ScopedMutexUnlock unlock(g_menu.mtx);
            copied = acv::input_set_clipboard_text(summary.c_str());
        }
        if (copied) {
            set_status_locked("Copied privacy-safe bug report summary to clipboard (paste in GitHub / Discord)");
        } else {
            set_status_locked("Clipboard unavailable on this system (install wl-copy or xclip)", true);
        }
        break;
    }
    case ACT_OPEN_GITHUB_ISSUES:
        g_menu.pending_open_url = acv::kOveredvIssuesUrl;
        set_status_locked("Opened GitHub bug report page in your browser");
        break;
    case ACT_OPEN_UPDATE_URL: {
        const auto st = acv::updater_get_status();
        g_menu.pending_open_url = !st.release_url.empty()
            ? st.release_url
            : "https://github.com/shameless-vibecoder/OveredV/releases/latest";
        set_status_locked("Opened OveredV release page in your browser");
        break;
    }
    case ACT_TOGGLE_KBM: {
        /* Cycle cleanly: OFF -> Type-A (Classic) -> AC6 Modern -> OFF */
        const int dir = (param < 0) ? -1 : 1;
        int state = g_menu.cfg.kbm_enabled ? (g_menu.cfg.kbm_preset == 1 ? 2 : 1) : 0;
        state = (state + 3 + dir) % 3;
        g_menu.cfg.kbm_enabled = (state != 0);
        if (state == 1) g_menu.cfg.kbm_preset = 0;
        else if (state == 2) g_menu.cfg.kbm_preset = 1;
        apply_live_settings_locked();
        save_config_locked();
        if (!g_menu.cfg.kbm_enabled) {
            set_status_locked("KB+M Preset: OFF (gamepad-only / stock fallback)");
        } else {
            const auto pr = static_cast<acv::KbmPreset>(g_menu.cfg.kbm_preset);
            set_status_locked(std::string("KB+M Preset: ") + acv::kbm_preset_label(pr) + " (applied live)");
        }
        break;
    }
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
        static constexpr int kOpSteps[6] = { 25, 40, 55, 65, 80, 100 };
        g_menu.cfg.reticle_opacity = acv::step_preset_int(
            g_menu.cfg.reticle_opacity, kOpSteps, 6, (param < 0) ? -1 : 1);
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked("Reticle Opacity: " + std::to_string(g_menu.cfg.reticle_opacity) + "%");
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
            g_menu.rebind_action_idx = param;
            g_menu.modal = ModalKind::RebindKey;
            g_menu.modal_err.clear();
        }
        break;
    case ACT_RESET_KEYBINDS:
        g_menu.cfg.pad_keys_custom.clear();
        apply_live_settings_locked();
        save_config_locked();
        set_status_locked(std::string("Custom keybinds cleared - restored ") +
                          acv::kbm_preset_label(static_cast<acv::KbmPreset>(std::clamp(g_menu.cfg.kbm_preset, 0, 1))) +
                          " defaults");
        break;
    case ACT_MODAL_OK:
        commit_modal_locked();
        break;
    case ACT_MODAL_WORLD_CLONE_LAUNCH:
        if (g_menu.modal == ModalKind::WorldSyncWarn) {
            const int pidx = acv::active_profile_index(g_menu.cfg);
            if (pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size())) {
                const auto src = g_menu.cfg.profiles[static_cast<size_t>(pidx)];
                const std::string base = !src.pilot_name.empty()
                    ? src.pilot_name
                    : (src.is_default ? std::string("Pilot") : src.id);
                const std::string dst = acv::make_unique_profile_name(g_menu.cfg, base, "_world");
                std::string err;
                if (acv::profile_clone(g_menu.cfg, src.id, dst, &err)) {
                    g_menu.selected_profile_row = acv::active_profile_index(g_menu.cfg);
                    close_modal_locked();
                    save_config_locked();
                    set_status_locked("Cloned '" + src.display_name + "' -> '" + dst + "' for World Mode");
                    g_menu.launch_requested = true;
                    g_menu.cv.notify_all();
                } else {
                    g_menu.modal_err = err.empty() ? "Failed to clone save profile" : err;
                }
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
        if (!g_menu.modal_input.empty()) g_menu.modal_input.pop_back();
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

void apply_menu_nav_locked(uint32_t triggered, int* osk_finish_req = nullptr,
                           uint64_t* osk_finish_gen = nullptr, bool* resume_req = nullptr)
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

    const acv::MenuNavCommand cmd = g_menu.nav.handle_input(triggered, g_menu.focus_items);
    switch (cmd.kind) {
    case acv::MenuNavCmdKind::None:
        break;
    case acv::MenuNavCmdKind::FocusChanged:
        if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None &&
            cmd.action == ACT_TAB && g_menu.nav.focused_zone() == acv::kNavZoneLeftRail) {
            const Tab next_tab = static_cast<Tab>(std::clamp(cmd.param, 0, 4));
            if (next_tab != g_menu.tab) {
                g_menu.tab = next_tab;
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
            }
        } else if (g_menu.mode == Mode::InGameOverlay && g_menu.modal == ModalKind::None &&
                   cmd.action == ACT_OVERLAY_PAGE &&
                   g_menu.nav.focused_zone() == acv::kNavZoneTopTabs) {
            const int next_page = std::clamp(cmd.param, 0, 2);
            if (next_page != g_menu.overlay_page) {
                g_menu.overlay_page = next_page;
                if (g_menu.overlay_page == 2) {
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
        const bool is_modal_act = (cmd.action == ACT_MODAL_OK || cmd.action == ACT_MODAL_WORLD_CLONE_LAUNCH ||
                                   cmd.action == ACT_MODAL_PASTE ||
                                   cmd.action == ACT_MODAL_CLEAR || cmd.action == ACT_MODAL_CANCEL ||
                                   cmd.action == ACT_MODAL_TOGGLE_MASK || cmd.action == ACT_MODAL_TOGGLE_VKB ||
                                   cmd.action == ACT_MODAL_KEY || cmd.action == ACT_MODAL_BACKSPACE ||
                                   cmd.action == ACT_MODAL_SHIFT);
        if (g_menu.mode == Mode::InGameOsk) {
            if (is_osk_act) {
                execute_action_locked(cmd.action, cmd.param, osk_finish_req, osk_finish_gen, nullptr);
            }
        } else if (g_menu.modal != ModalKind::None) {
            if (is_modal_act) {
                const ModalKind prev_modal = g_menu.modal;
                execute_action_locked(cmd.action, cmd.param, nullptr, nullptr, resume_req);
                if (g_menu.modal != prev_modal) {
                    clear_nav_targets_locked(true);
                    if (g_menu.mode == Mode::PrebootMenu) {
                        g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                    } else {
                        g_menu.nav.focus_target(ACT_SOCIAL_SUBTAB, 0);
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
                    g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                }
                break;
            }
            if (g_menu.mode == Mode::InGameOverlay && cmd.action == ACT_OVERLAY_PAGE &&
                g_menu.nav.focused_zone() == acv::kNavZoneTopTabs) {
                const int target_page = std::clamp(cmd.param, 0, 2);
                if (target_page == g_menu.overlay_page) {
                    g_menu.nav.focus_first_in_zone(acv::kNavZoneContent, g_menu.focus_items);
                } else {
                    g_menu.overlay_page = target_page;
                    if (g_menu.overlay_page == 2) {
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
                    g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                }
            } else if (g_menu.overlay_page != prev_page) {
                clear_nav_targets_locked(true);
                const int act = (g_menu.overlay_page == 0) ? ACT_CYCLE_SCALE
                              : (g_menu.overlay_page == 1) ? ACT_TOGGLE_MOUSE_AIM_MODE
                                                           : ACT_SOCIAL_SUBTAB;
                g_menu.nav.focus_target(act, g_menu.overlay_page == 2 ? 0 : +1);
            }
        }
        break;
    }
    case acv::MenuNavCmdKind::PrevTab:
        if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None) {
            g_menu.tab = static_cast<Tab>((static_cast<int>(g_menu.tab) + 4) % 5);
            clear_nav_targets_locked(true);
            g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
        } else if (g_menu.mode == Mode::InGameOverlay && g_menu.modal == ModalKind::None) {
            g_menu.overlay_page = (g_menu.overlay_page + 2) % 3;
            if (g_menu.overlay_page == 2) {
                acv::social_request_presence_now();
                start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            }
            clear_nav_targets_locked(true);
            const int act = (g_menu.overlay_page == 0) ? ACT_CYCLE_SCALE
                          : (g_menu.overlay_page == 1) ? ACT_TOGGLE_MOUSE_AIM_MODE
                                                       : ACT_SOCIAL_SUBTAB;
            g_menu.nav.focus_target(act, g_menu.overlay_page == 2 ? 0 : +1);
        }
        break;
    case acv::MenuNavCmdKind::NextTab:
        if (g_menu.mode == Mode::PrebootMenu && g_menu.modal == ModalKind::None) {
            g_menu.tab = static_cast<Tab>((static_cast<int>(g_menu.tab) + 1) % 5);
            clear_nav_targets_locked(true);
            g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
        } else if (g_menu.mode == Mode::InGameOverlay && g_menu.modal == ModalKind::None) {
            g_menu.overlay_page = (g_menu.overlay_page + 1) % 3;
            if (g_menu.overlay_page == 2) {
                acv::social_request_presence_now();
                start_tactical_map_fetch_for_host(map_host_for_cfg(g_menu.cfg));
            }
            clear_nav_targets_locked(true);
            const int act = (g_menu.overlay_page == 0) ? ACT_CYCLE_SCALE
                          : (g_menu.overlay_page == 1) ? ACT_TOGGLE_MOUSE_AIM_MODE
                                                       : ACT_SOCIAL_SUBTAB;
            g_menu.nav.focus_target(act, g_menu.overlay_page == 2 ? 0 : +1);
        }
        break;
    case acv::MenuNavCmdKind::Cancel:
        if (g_menu.mode == Mode::InGameOsk) {
            execute_action_locked(ACT_OSK_CANCEL, 0, osk_finish_req, osk_finish_gen, nullptr);
        } else if (g_menu.modal != ModalKind::None) {
            execute_action_locked(ACT_MODAL_CANCEL, 0);
            clear_nav_targets_locked(true);
            if (g_menu.mode == Mode::PrebootMenu) {
                g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
            } else {
                g_menu.nav.focus_target(ACT_SOCIAL_ADD_FRIEND, 0);
            }
        } else if (g_menu.mode == Mode::InGameOverlay) {
            execute_action_locked(ACT_INGAME_RESUME, 0, nullptr, nullptr, resume_req);
        } else if (g_menu.mode == Mode::PrebootMenu) {
            /* From right content pane, B returns to the active left-rail section button;
             * from the left rail, B focuses QUIT rather than exiting immediately on one tap. */
            if (g_menu.nav.focused_zone() == acv::kNavZoneContent) {
                g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
            } else {
                g_menu.nav.focus_target(ACT_QUIT, 0);
            }
            g_menu.nav.set_pad_focus_active(true);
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
                clear_nav_targets_locked(true);
                if (g_menu.mode == Mode::PrebootMenu) {
                    g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                } else {
                    g_menu.nav.focus_target(ACT_SOCIAL_SUBTAB, 0);
                }
            }
        } else if (g_menu.mode == Mode::PrebootMenu) {
            const ModalKind prev_modal = g_menu.modal;
            execute_action_locked(ACT_LAUNCH, 0);
            if (g_menu.modal != prev_modal) {
                clear_nav_targets_locked(true);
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
                /* Close active in-game modal (e.g. Add Friend) before closing the overlay. */
                g_menu.modal = ModalKind::None;
                g_menu.modal_err.clear();
                clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                consume = true;
            } else if (g_menu.mode == Mode::InGameHidden) {
                g_menu.mode = Mode::InGameOverlay;
                g_menu.hits.clear();
                g_menu.focus_items.clear();
                g_menu.nav.reset(wp == kVkF1);
                const int act = (g_menu.overlay_page == 0) ? ACT_CYCLE_SCALE
                              : (g_menu.overlay_page == 1) ? ACT_TOGGLE_MOUSE_AIM_MODE
                                                           : ACT_SOCIAL_SUBTAB;
                g_menu.nav.focus_target(act, g_menu.overlay_page == 2 ? 0 : +1);
                if (g_menu.overlay_page == 2) {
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

    /* Fast path when hidden in-game: route mouse-look / capture / mouse buttons to ACV input */
    if (!g_menu.visible_fast.load(std::memory_order_acquire)) {
        return acv::input_handle_window_msg(hwnd, msg, wp, lp);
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
                    const bool is_modal_act = (h.action == ACT_MODAL_OK || h.action == ACT_MODAL_WORLD_CLONE_LAUNCH ||
                                               h.action == ACT_MODAL_PASTE ||
                                               h.action == ACT_MODAL_CLEAR || h.action == ACT_MODAL_CANCEL ||
                                               h.action == ACT_MODAL_TOGGLE_MASK || h.action == ACT_MODAL_TOGGLE_VKB ||
                                               h.action == ACT_MODAL_KEY || h.action == ACT_MODAL_BACKSPACE ||
                                               h.action == ACT_MODAL_SHIFT);
                    if (g_menu.mode == Mode::InGameOsk) {
                        if (is_osk_act) execute_action_locked(h.action, h.param, &osk_finish_req, &osk_finish_gen, nullptr);
                    } else if (g_menu.modal != ModalKind::None) {
                        if (is_modal_act) {
                            const ModalKind prev_modal = g_menu.modal;
                            execute_action_locked(h.action, h.param, nullptr, nullptr, &resume_overlay_req);
                            if (g_menu.modal != prev_modal) {
                                clear_nav_targets_locked(false);
                                if (g_menu.mode == Mode::PrebootMenu) {
                                    g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                                } else if (g_menu.mode == Mode::InGameOverlay) {
                                    g_menu.nav.focus_target(ACT_OVERLAY_PAGE, g_menu.overlay_page, acv::kNavZoneTopTabs);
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
                            g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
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
                    const auto& desc = acv::kRemapActions[g_menu.rebind_action_idx];
                    g_menu.cfg.pad_keys_custom = acv::set_custom_pad_key(
                        g_menu.cfg.pad_keys_custom, desc.pad_target, tok);
                    g_menu.cfg.kbm_enabled = true;
                    apply_live_settings_locked();
                    save_config_locked();
                    std::string up = tok;
                    for (char& c : up) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
                    set_status_locked(std::string("Bound ") + desc.label + " -> " + up + " (applied live)");
                    g_menu.rebind_action_idx = -1;
                    close_modal_locked();
                    clear_nav_targets_locked(false);
                }
            }
            return 1;
        } else if (msg == kMsgLButtonUp || msg == kMsgRButtonUp || msg == kMsgMButtonUp) {
            return 1;
        } else if (msg == kMsgMouseWheel) {
            int16_t delta = static_cast<int16_t>((wp >> 16) & 0xFFFF);
            if (g_menu.mode == Mode::PrebootMenu && g_menu.tab == Tab::Profiles && g_menu.modal == ModalKind::None) {
                int max_scroll = std::max(0, static_cast<int>(g_menu.cfg.profiles.size()) - 6);
                if (delta < 0) g_menu.profile_scroll = std::min(max_scroll, g_menu.profile_scroll + 1);
                else if (delta > 0) g_menu.profile_scroll = std::max(0, g_menu.profile_scroll - 1);
            } else if (g_menu.mode == Mode::InGameOverlay && g_menu.overlay_page == 2 && g_menu.modal == ModalKind::None) {
                int max_scroll = std::max(0, static_cast<int>(g_menu.social_visible_list.size()) - 4);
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
                    g_menu.rebind_action_idx = -1;
                    execute_action_locked(ACT_MODAL_CANCEL, 0);
                    clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                } else if (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount) {
                    const std::string tok = acv::vk_or_mouse_to_pad_key_name(msg, wp);
                    if (!tok.empty()) {
                        const auto& desc = acv::kRemapActions[g_menu.rebind_action_idx];
                        g_menu.cfg.pad_keys_custom = acv::set_custom_pad_key(
                            g_menu.cfg.pad_keys_custom, desc.pad_target, tok);
                        g_menu.cfg.kbm_enabled = true;
                        apply_live_settings_locked();
                        save_config_locked();
                        std::string up = tok;
                        for (char& c : up) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
                        set_status_locked(std::string("Bound ") + desc.label + " -> " + up + " (applied live)");
                        g_menu.rebind_action_idx = -1;
                        close_modal_locked();
                        clear_nav_targets_locked(false);
                    } else {
                        g_menu.modal_err = "Key reserved (Esc/F1/F2) or unsupported - try another key";
                    }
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
                    clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                    if (g_menu.mode == Mode::PrebootMenu) {
                        g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                    } else if (g_menu.mode == Mode::InGameOverlay) {
                        g_menu.nav.focus_target(ACT_OVERLAY_PAGE, g_menu.overlay_page, acv::kNavZoneTopTabs);
                    }
                } else if (is_confirm_modal(g_menu.modal) && (wp == kVkLeft || wp == kVkRight || wp == kVkUp || wp == kVkDown)) {
                    const uint32_t dir = (wp == kVkLeft) ? acv::kMenuPadLeft
                                       : (wp == kVkRight) ? acv::kMenuPadRight
                                       : (wp == kVkUp) ? acv::kMenuPadUp : acv::kMenuPadDown;
                    apply_menu_nav_locked(dir, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkReturn) {
                    if (is_confirm_modal(g_menu.modal) && g_menu.nav.pad_focus_active()) {
                        apply_menu_nav_locked(acv::kMenuPadAccept, nullptr, nullptr, &resume_overlay_req);
                    } else if (g_menu.modal == ModalKind::WorldSyncWarn) {
                        const ModalKind prev_modal = g_menu.modal;
                        execute_action_locked(ACT_MODAL_WORLD_CLONE_LAUNCH, 0);
                        if (g_menu.modal != prev_modal) clear_nav_targets_locked(false);
                    } else {
                        const ModalKind prev_modal = g_menu.modal;
                        execute_action_locked(ACT_MODAL_OK, 0);
                        if (g_menu.modal != prev_modal) {
                            clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                            if (g_menu.mode == Mode::PrebootMenu) {
                                g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                            } else if (g_menu.mode == Mode::InGameOverlay) {
                                g_menu.nav.focus_target(ACT_OVERLAY_PAGE, g_menu.overlay_page, acv::kNavZoneTopTabs);
                            }
                        }
                    }
                } else if (wp == kVkBack && !is_confirm_modal(g_menu.modal)) {
                    g_menu.modal_untouched = false;
                    if (ctrl) scrub_string(g_menu.modal_input);
                    else if (!g_menu.modal_input.empty()) g_menu.modal_input.pop_back();
                    g_menu.modal_err.clear();
                } else if (wp == kVkDelete && !is_confirm_modal(g_menu.modal)) {
                    g_menu.modal_input.clear();
                    g_menu.modal_err.clear();
                }
            } else if (g_menu.mode == Mode::PrebootMenu) {
                if (wp == kVkTab) {
                    int nt = (static_cast<int>(g_menu.tab) + 1) % 5;
                    g_menu.tab = static_cast<Tab>(nt);
                    clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                    g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
                } else if (wp == kVkReturn) {
                    if (g_menu.nav.pad_focus_active()) {
                        apply_menu_nav_locked(acv::kMenuPadAccept, nullptr, nullptr, &resume_overlay_req);
                    } else {
                        const ModalKind prev_modal = g_menu.modal;
                        execute_action_locked(ACT_LAUNCH, 0);
                        if (g_menu.modal != prev_modal) clear_nav_targets_locked(false);
                    }
                } else if (wp == kVkEscape) {
                    execute_action_locked(ACT_QUIT, 0);
                } else if (wp == kVkBack) {
                    if (g_menu.nav.pad_focus_active()) {
                        apply_menu_nav_locked(acv::kMenuPadStepBack, nullptr, nullptr, &resume_overlay_req);
                    }
                } else if (wp == kVkUp) {
                    apply_menu_nav_locked(acv::kMenuPadUp, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkDown) {
                    apply_menu_nav_locked(acv::kMenuPadDown, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkLeft) {
                    apply_menu_nav_locked(acv::kMenuPadLeft, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkRight) {
                    apply_menu_nav_locked(acv::kMenuPadRight, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkDelete && g_menu.tab == Tab::Profiles) {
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
                    g_menu.overlay_page = (g_menu.overlay_page + 1) % 2;
                    clear_nav_targets_locked(g_menu.nav.pad_focus_active());
                    g_menu.nav.focus_target(g_menu.overlay_page == 0 ? ACT_CYCLE_SCALE
                                                                     : ACT_TOGGLE_MOUSE_AIM_MODE, +1);
                } else if (wp == kVkBack) {
                    if (g_menu.nav.pad_focus_active()) {
                        apply_menu_nav_locked(acv::kMenuPadStepBack, nullptr, nullptr, &resume_overlay_req);
                    }
                } else if (wp == kVkUp) {
                    apply_menu_nav_locked(acv::kMenuPadUp, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkDown) {
                    apply_menu_nav_locked(acv::kMenuPadDown, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkLeft) {
                    apply_menu_nav_locked(acv::kMenuPadLeft, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkRight) {
                    apply_menu_nav_locked(acv::kMenuPadRight, nullptr, nullptr, &resume_overlay_req);
                } else if (wp == kVkReturn) {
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

    float px(float vx) const { return std::floor(ox + vx * s); }
    float py(float vy) const { return std::floor(oy + vy * s); }

    void rect(float x, float y, float w, float h, uint32_t col) const
    {
        acv_ui_rect(ui, px(x), py(y), w * s, h * s, col);
    }
    void grad(float x, float y, float w, float h, uint32_t top, uint32_t bot) const
    {
        acv_ui_rect_grad_v(ui, px(x), py(y), w * s, h * s, top, bot);
    }
    void grad_h(float x, float y, float w, float h, uint32_t left_c, uint32_t right_c) const
    {
        acv_ui_rect_grad_h(ui, px(x), py(y), w * s, h * s, left_c, right_c);
    }
    void tri(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t col) const
    {
        acv_ui_tri(ui, px(x0), py(y0), px(x1), py(y1), px(x2), py(y2), col);
    }
    void line(float x0, float y0, float x1, float y1, float th, uint32_t col) const
    {
        acv_ui_line(ui, px(x0), py(y0), px(x1), py(y1), std::max(1.0f, th * s), col);
    }
    void border(float x, float y, float w, float h, float th, uint32_t col) const
    {
        acv_ui_border(ui, px(x), py(y), w * s, h * s, std::max(1.0f, th * s), col);
    }
    void text(float x, float y, float sc, uint32_t col, const char* txt, float max_w = 0.0f) const
    {
        acv_ui_text_clipped(ui, px(x), py(y), sc * s, max_w * s, col, txt);
    }
    bool add_hit(float x, float y, float w, float h, int action, int param = 0) const
    {
        HitRect r{ px(x), py(y), w * s, h * s, action, param };
        hits->push_back(r);
        if (nav && nav->pad_focus_active()) return false;
        return mx >= x && mx <= (x + w) && my >= y && my <= (y + h);
    }
    bool add_focus_hit(float x, float y, float w, float h, int action, int param = 0,
                       int group = 0, bool is_stepper = false, bool* out_pad_focused = nullptr,
                       bool is_active_tab = false) const
    {
        const bool mouse_hov = add_hit(x, y, w, h, action, param);
        const bool pad_foc = (!suppress_focus && nav && nav->is_focused(action, param, focus_zone));
        if (!suppress_focus && focus_items) {
            focus_items->push_back(acv::MenuFocusItem{
                x, y, w, h, action, param, group, is_stepper, focus_zone, is_active_tab });
        }
        if (out_pad_focused) *out_pad_focused = pad_foc;
        return (nav && nav->pad_focus_active()) ? pad_foc : mouse_hov;
    }
    void draw_focus_frame(float x, float y, float w, float h) const
    {
        /* Crisp glowing ACV ice-cyan outer frame + left-edge orange chevron for controller focus. */
        border(x - 2.0f, y - 2.0f, w + 4.0f, h + 4.0f, 2.0f, 0x9CF8FFFFu);
        const float cy = y + h * 0.5f;
        tri(x + 3.0f, cy - 5.0f, x + 3.0f, cy + 5.0f, x + 8.5f, cy, kColTitleOrange);
    }

    /* ACV Options-style cyan top & bottom bracket rules with short vertical end-ticks. */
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

    /* ACV glossy 2-band metallic bar: bright cyan gloss = focus/hover; deep steel + left accent bar = selected. */
    void acv_gloss_bar(float x, float y, float w, float h, bool active, bool hovered,
                       bool steel_blue_idle = false) const
    {
        const float half = std::floor(h * 0.48f);
        if (hovered) {
            grad(x, y, w, half, 0x48D0F4FFu, 0x1D789CFFu);
            grad(x, y + half, w, h - half, 0x0F4260FFu, 0x081E30FFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0xFFFFFF58u);
            border(x, y, w, h, 1.2f, 0x8CF0FFFFu);
            if (active) rect(x + 1.0f, y + 1.0f, 4.0f, h - 2.0f, kColAccent);
        } else if (active) {
            grad(x, y, w, half, 0x26526BFFu, 0x153447FFu);
            grad(x, y + half, w, h - half, 0x0D2230FFu, 0x07141DFFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0x8CF0FF44u);
            border(x, y, w, h, 1.0f, 0x5CE0FFCCu);
            rect(x + 1.0f, y + 1.0f, 4.0f, h - 2.0f, kColCyan);
        } else if (steel_blue_idle) {
            grad(x, y, w, half, 0x2E5874FFu, 0x19364BFFu);
            grad(x, y + half, w, h - half, 0x0F2230FFu, 0x08131CFFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0x9CD8FF28u);
            border(x, y, w, h, 1.0f, 0x4A7A98FFu);
        } else {
            grad(x, y, w, half, 0x2F3741FFu, 0x1A2027FFu);
            grad(x, y + half, w, h - half, 0x0E1216FFu, 0x06080BFFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0xFFFFFF20u);
            border(x, y, w, h, 1.0f, 0x525F6EFFu);
        }
    }

    /* ACV Workshop-style left rail tab with clean top-right 45-deg bevel highlight. */
    void acv_sidebar_tab(float x, float y, float w, float h, const char* label,
                         bool active, int action, int param) const
    {
        bool pad_foc = false;
        const bool hov = add_focus_hit(x, y, w, h, action, param, 0, false, &pad_foc, active);
        acv_gloss_bar(x, y, w, h, active, hov, true);
        if (pad_foc) draw_focus_frame(x, y, w, h);
        /* Crisp inner top-right diagonal HUD accent matching ACV's Workshop rail */
        const float ch = 7.0f;
        line(x + w - ch - 1.0f, y + 1.0f, x + w - 1.0f, y + ch + 1.0f, 1.3f,
             active ? 0xB8F8FFFFu : (hov ? 0x7CE4FFFFu : 0x5688A8CCu));
        const float th = static_cast<float>(ACV_UI_FONT_H);
        const float tw = acv_ui_text_width(label, 1.0f);
        const float tx = x + std::max(14.0f, w - tw - 18.0f);
        text(tx, y + (h - th) * 0.5f, 1.0f, (active || hov) ? 0xF8FDFFFFu : 0xD2E2F0FFu, label, w - 28.0f);
    }

    /* ACV Options-style setting row: glossy metallic bar with directional < Value > or orange gauge bar. */
    void acv_setting_row(float x, float y, float w, float h, const char* label,
                         const char* value, int action, float gauge_frac = -1.0f,
                         uint32_t swatch_rgba = 0u) const
    {
        /* Full-row base hit advances (+1); left arrow / left half of value zone steps backward (-1)! */
        bool pad_foc = false;
        const bool hov = add_focus_hit(x, y, w, h, action, +1, 0, true, &pad_foc);
        acv_gloss_bar(x, y, w, h, false, hov, false);
        if (pad_foc) draw_focus_frame(x, y, w, h);

        const float th = static_cast<float>(ACV_UI_FONT_H);
        const float ty = y + (h - th) * 0.5f;
        const float cy = y + h * 0.5f;
        const uint32_t lbl_col = hov ? 0xF8FDFFFFu : kColText;
        const uint32_t v_col   = hov ? 0xFFF2E0FFu : kColAccent;
        const uint32_t arr_col = hov ? 0x9CF4FFFFu : kColAccent;

        if (gauge_frac >= 0.0f && w >= 460.0f) {
            /* Wide Options-style gauge bar row (exact Music Volume aesthetic in ACV Options!) */
            const float label_max = w * 0.40f;
            text(x + 14.0f, ty, 1.0f, lbl_col, label, label_max);

            const float gx = x + w * 0.43f;
            const float gw = w * 0.37f;
            const float gh = 6.0f;
            const float gy = cy - gh * 0.5f;
            /* Left arrow + left half of gauge steps backward (-1); right half advances (+1). */
            add_hit(gx - 22.0f, y, gw * 0.5f + 22.0f, h, action, -1);
            const uint32_t tri_c = hov ? 0xA8F6FFFFu : 0x7BA4B8FFu;
            tri(gx - 12.0f, cy, gx - 5.0f, cy - 4.5f, gx - 5.0f, cy + 4.5f, tri_c);
            tri(gx + gw + 12.0f, cy, gx + gw + 5.0f, cy - 4.5f, gx + gw + 5.0f, cy + 4.5f, tri_c);
            rect(gx, gy, gw, gh, 0x070A0EFFu);
            border(gx, gy, gw, gh, 1.0f, 0x4E5C6BFFu);
            const float frac = std::clamp(gauge_frac, 0.0f, 1.0f);
            if (frac > 0.01f) {
                grad_h(gx + 1.0f, gy + 1.0f, std::max(2.0f, (gw - 2.0f) * frac), gh - 2.0f,
                       0xDC4C18FFu, 0xFF9844FFu);
            }
            const float vw = acv_ui_text_width(value, 1.0f);
            const float vx = x + w - std::min(vw, w * 0.16f) - 14.0f;
            text(vx, ty, 1.0f, v_col, value, w * 0.17f);
        } else {
            /* Compact stepper row (Auto Purge / Screen Settings style: Label   <  Value  >) */
            const float right_zone = std::min(w * 0.48f, 224.0f);
            const float label_max  = std::max(40.0f, w - right_zone - 22.0f);
            text(x + 12.0f, ty, 1.0f, lbl_col, label, label_max);

            const float rx0 = x + w - right_zone;
            const float rx1 = x + w - 10.0f;
            /* Clicking left half of < Value > (including '<' arrow) steps backward (-1). */
            add_hit(rx0 - 6.0f, y, (rx1 - rx0) * 0.5f + 6.0f, h, action, -1);
            tri(rx0 + 2.0f, cy, rx0 + 9.0f, cy - 4.5f, rx0 + 9.0f, cy + 4.5f, arr_col);
            tri(rx1 - 2.0f, cy, rx1 - 9.0f, cy - 4.5f, rx1 - 9.0f, cy + 4.5f, arr_col);

            const float inner_l = rx0 + 13.0f;
            const float inner_w = std::max(24.0f, (rx1 - 13.0f) - inner_l);
            float use_sc = 1.0f;
            float vw = acv_ui_text_width(value, use_sc);
            const float sw_pad = (swatch_rgba != 0u) ? 16.0f : 0.0f;
            if (vw + sw_pad > inner_w && vw > 0.0f) {
                use_sc = std::max(0.76f, (inner_w - sw_pad) / vw);
                vw = acv_ui_text_width(value, use_sc);
            }
            const float total_w = vw + sw_pad;
            const float start_x = inner_l + std::max(0.0f, (inner_w - total_w) * 0.5f);
            if (swatch_rgba != 0u) {
                rect(start_x, cy - 5.0f, 10.0f, 10.0f, swatch_rgba);
                border(start_x, cy - 5.0f, 10.0f, 10.0f, 1.0f, 0xFFFFFF99u);
            }
            const float vth = static_cast<float>(ACV_UI_FONT_H) * use_sc;
            text(start_x + sw_pad, y + (h - vth) * 0.5f, use_sc, v_col, value, inner_w - sw_pad);
        }
    }

    /* ACV glossy metallic action button (Options Default / Screen Settings style). */
    void acv_button(float x, float y, float w, float h, const char* label,
                    int action, int param, int style = 0, float text_scale = 1.0f,
                    int focus_group = 0) const
    {
        /* style: 0=ACV dark steel w/ orange text, 1=Primary orange LAUNCH, 2=Danger red, 3=Disabled */
        bool pad_foc = false;
        const bool hov = (style != 3) &&
                         add_focus_hit(x, y, w, h, action, param, focus_group, false, &pad_foc);
        const float half = std::floor(h * 0.48f);
        uint32_t fg = kColAccent;
        if (style == 1) {
            grad(x, y, w, half, hov ? 0xFF9444FFu : 0xF06A22FFu, hov ? 0xD85616FFu : 0xBC4210FFu);
            grad(x, y + half, w, h - half, hov ? 0xA83A0CFFu : 0x862B08FFu, hov ? 0x6A2004FFu : 0x521704FFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0xFFD8B077u);
            border(x, y, w, h, hov ? 1.5f : 1.0f, hov ? 0xFFD0A0FFu : 0xFF984CFFu);
            fg = 0xFFFBF5FFu;
        } else if (style == 2) {
            grad(x, y, w, half, hov ? 0xE65252FFu : 0xA83232FFu, hov ? 0xB03030FFu : 0x7A2020FFu);
            grad(x, y + half, w, h - half, hov ? 0x7E1E1EFFu : 0x521212FFu, hov ? 0x480E0EFFu : 0x300A0AFFu);
            rect(x + 1.0f, y + 1.0f, w - 2.0f, 1.0f, 0xFFA8A844u);
            border(x, y, w, h, 1.0f, hov ? 0xFF9090FFu : 0xCC4A4AFFu);
            fg = 0xFFF2F2FFu;
        } else if (style == 3) {
            grad(x, y, w, h, 0x1A1E24FFu, 0x0E1116FFu);
            border(x, y, w, h, 1.0f, 0x2C333DFFu);
            fg = 0x56606DFFu;
        } else {
            acv_gloss_bar(x, y, w, h, false, hov, false);
            fg = hov ? 0xF8FDFFFFu : kColAccent;
        }
        if (pad_foc) draw_focus_frame(x, y, w, h);

        const float max_w = std::max(8.0f, w - 16.0f);
        float use_scale = text_scale;
        float tw = acv_ui_text_width(label, use_scale);
        if (tw > max_w && tw > 0.0f) {
            use_scale = std::max(0.72f, text_scale * (max_w / tw));
            tw = acv_ui_text_width(label, use_scale);
        }
        const float th = static_cast<float>(ACV_UI_FONT_H) * use_scale;
        const float tx = x + std::max(8.0f, (w - tw) * 0.5f);
        text(tx, y + (h - th) * 0.5f, use_scale, fg, label, max_w);
    }

    /* Keycap badge like ACV's [P] Button Guide / [TAB] View Mode header prompts. */
    float acv_keycap(float x, float y, const char* key, const char* desc) const
    {
        const float kw = std::max(26.0f, acv_ui_text_width(key, 0.85f) + 12.0f);
        const float kh = 20.0f;
        grad(x, y, kw, kh, 0x24303CFFu, 0x0D131AFFu);
        border(x, y, kw, kh, 1.0f, 0x8CA6BFFF);
        const float tw = acv_ui_text_width(key, 0.85f);
        text(x + (kw - tw) * 0.5f, y + 3.0f, 0.85f, 0xF4FAFFFFu, key);
        text(x + kw + 6.0f, y + 2.0f, 0.92f, 0xCBD8E6FFu, desc);
        return kw + 6.0f + acv_ui_text_width(desc, 0.92f) + 16.0f;
    }

    /* ACV monitor bezel framing (bolted matte steel chassis + recessed header/footer). */
    void draw_acv_monitor_bezel(unsigned win_w, unsigned win_h, const char* title,
                                const char* footer_msg, bool footer_err, bool footer_ok) const
    {
        acv_ui_rect_grad_v(ui, 0, 0, static_cast<float>(win_w), static_cast<float>(win_h),
                           kColBezelTop, kColBezelBot);
        /* Side bezel industrial ticks & rivets */
        for (float ry : { 120.0f, 360.0f, 580.0f }) {
            rect(14, ry - 4, 8, 8, 0x1D232BFFu);
            border(14, ry - 4, 8, 8, 1.0f, 0x36404CFFu);
            rect(1258, ry - 4, 8, 8, 0x1D232BFFu);
            border(1258, ry - 4, 8, 8, 1.0f, 0x36404CFFu);
        }
        /* Top/bottom chassis fasteners */
        for (float rx : { 340.0f, 940.0f }) {
            rect(rx - 7, 6, 14, 10, 0x20262EFFu);
            border(rx - 7, 6, 14, 10, 1.0f, 0x3A4552FFu);
            rect(rx - 7, 704, 14, 10, 0x20262EFFu);
            border(rx - 7, 704, 14, 10, 1.0f, 0x3A4552FFu);
        }
        text(1248, 376, 0.72f, 0x525E6CFFu, "3R");
        text(1248, 520, 0.72f, 0x525E6CFFu, "5A");

        /* Recessed Top Header Bar */
        rect(44, 22, 1192, 42, kColInsetBg);
        border(44, 22, 1192, 42, 1.0f, 0x323C48FFu);
        rect(45, 23, 1190, 1, 0x000000CCu);
        text(62, 31, 1.35f, kColTitleOrange, title);
        text(308, 36, 0.94f, 0x62B8CCFFu, "// OVEREDV " OVEREDV_VERSION_STR);
        const bool ps_glyphs = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation);
        const char* k_sel   = ps_glyphs ? "X" : "A";
        const char* k_tabs  = ps_glyphs ? "L1/R1" : "LB/RB";
        float kx = 838.0f;
        kx += acv_keycap(kx, 33, "D-PAD", "Move");
        kx += acv_keycap(kx, 33, k_sel, "Select");
        kx += acv_keycap(kx, 33, k_tabs, "Tab");
        acv_keycap(kx, 33, "START", "Play");

        /* Main Inner Screen Display Viewport */
        grad(44, 74, 1192, 570, kColScreenTop, kColScreenBot);
        /* Fine ACV Assembly-style technical blueprint grid */
        for (float gx = 76.0f; gx < 1234.0f; gx += 32.0f) {
            const bool major = (static_cast<int>(gx - 44.0f) % 128 == 0);
            rect(gx, 75, 1.0f, 568, major ? 0x70B8CC18u : 0x70B8CC0Au);
        }
        for (float gy = 106.0f; gy < 642.0f; gy += 32.0f) {
            const bool major = (static_cast<int>(gy - 74.0f) % 128 == 0);
            rect(45, gy, 1190, 1.0f, major ? 0x70B8CC18u : 0x70B8CC0Au);
        }
        /* Subtle inset metallic viewport rim */
        border(44, 74, 1192, 570, 2.0f, 0x26303BFFu);
        border(46, 76, 1188, 566, 1.0f, 0x586A7C55u);

        /* Recessed Bottom Help / Status Strip (leaves right side clear for Bug Info / GitHub / Update pills) */
        rect(44, 654, 1192, 40, kColInsetBg);
        border(44, 654, 1192, 40, 1.0f, 0x323C48FFu);
        const uint32_t fcol = footer_err ? kColDangerHover : (footer_ok ? kColCyan : kColTitleOrange);
        const auto upd_hdr = acv::updater_get_status();
        const bool has_upd_pill = (upd_hdr.state == acv::UpdateStatus::UpdateAvailable &&
                                   !upd_hdr.latest_version.empty());
        text(62, 666, 1.0f, fcol, footer_msg, has_upd_pill ? 600.0f : 792.0f);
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

std::string format_bytes(uint64_t bytes)
{
    char buf[32];
    if (bytes >= 1024ull * 1024ull)
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    else if (bytes >= 1024ull)
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    else
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    return buf;
}

std::string format_au_commas(uint32_t au)
{
    std::string raw = std::to_string(au);
    std::string out;
    const size_t n = raw.size();
    for (size_t i = 0; i < n; ++i) {
        if (i > 0 && ((n - i) % 3 == 0)) out.push_back(',');
        out.push_back(raw[i]);
    }
    return out;
}

std::string format_profile_meta(const acv::SaveProfileInfo& prof)
{
    if (!prof.has_save) return "Empty slot (new pilot)";
    std::string date_part = prof.mtime_str;
    if (date_part.size() > 10) date_part.resize(10); /* YYYY-MM-DD keeps row clean */
    if (prof.money_au > 0 || prof.playtime_sec >= 1.0f) {
        const unsigned total_min = static_cast<unsigned>(prof.playtime_sec / 60.0f);
        const unsigned hrs = total_min / 60u;
        const unsigned mins = total_min % 60u;
        char tbuf[32];
        std::snprintf(tbuf, sizeof(tbuf), "%uh %02um", hrs, mins);
        return format_au_commas(prof.money_au) + " Au  |  " + std::string(tbuf) + "  |  " + date_part;
    }
    return format_bytes(prof.total_bytes) + "  |  " + prof.mtime_str;
}

std::string format_input_summary(const acv::LauncherConfig& cfg, bool pad_focus_active)
{
    if (acv::is_steam_deck_env()) {
        if (!cfg.kbm_enabled || pad_focus_active) return "Steam Deck";
        return "Deck + KB+M";
    }
    if (!cfg.kbm_enabled) return "Gamepad";
    if (pad_focus_active) return "Gamepad";
    return cfg.mouse_look ? ("KB+M " + std::to_string(cfg.mouse_sensitivity) + "%") : "Keyboard";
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
    return cfg.fps_60 ? "60 FPS" : "30 FPS (Native)";
}

void draw_aim_reticle_preview(const DrawCtx& d, float x, float y, float w, float h,
                              const acv::LauncherConfig& cfg)
{
    d.acv_bracket_group(x, y, w, h);
    d.text(x + 12.0f, y + 8.0f, 0.90f, kColTitleOrange, "OPTICS // LIVE RETICLE PREVIEW");

    /* Dark FCS tactical viewport */
    const float vx = x + 12.0f;
    const float vy = y + 30.0f;
    const float vw = w - 24.0f;
    const float vh = std::min(220.0f, h - 186.0f);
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
    const uint32_t op_a     = static_cast<uint32_t>(std::lround(
        std::clamp(cfg.reticle_opacity, 25, 100) * 2.55f));
    const uint32_t arm_rgba = base_rgb | (op_a & 0xFFu);

    const bool is_chase = (cfg.mouse_aim_mode == acv::MouseAimMode::ChaseReticle);
    if (is_chase) {
        /* Live Elasticity pull-band ring (16-segment polygon) */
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
        /* Sample pulled Chase Reticle crosshair + tether dots */
        const float tx = cx + ring_r * 0.78f;
        const float ty = cy - ring_r * 0.36f;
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
    } else {
        /* Direct Stick mode: centered Scan Mode crosshair + center pip */
        d.rect(cx - 0.8f, cy - 17.0f, 1.6f, 10.5f, arm_rgba);
        d.rect(cx - 0.8f, cy + 6.5f,  1.6f, 10.5f, arm_rgba);
        d.rect(cx - 17.0f, cy - 0.8f, 10.5f, 1.6f, arm_rgba);
        d.rect(cx + 6.5f,  cy - 0.8f, 10.5f, 1.6f, arm_rgba);
        d.rect(cx - 1.5f, cy - 1.5f, 3.0f, 3.0f, arm_rgba);
        d.text(vx + 8.0f, vy + vh - 20.0f, 0.82f, kColTextDim, "Direct Stick: fixed velocity (Scan pip shown)");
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
    std::snprintf(b4, sizeof(b4), "Optics:     %s @ %d%% | Zoom %d%%",
                  acv::reticle_color_label(cfg.reticle_color), cfg.reticle_opacity,
                  std::clamp(cfg.zoom_sensitivity, 25, 200));

    const float ls = 22.0f;
    d.text(vx + 10.0f, ty0 + 30.0f + ls * 0, 0.86f, kColText,     b1, vw - 20.0f);
    d.text(vx + 10.0f, ty0 + 30.0f + ls * 1, 0.86f, kColText,     b2, vw - 20.0f);
    d.text(vx + 10.0f, ty0 + 30.0f + ls * 2, 0.86f, kColText,     b3, vw - 20.0f);
    d.text(vx + 10.0f, ty0 + 30.0f + ls * 3, 0.86f, kColCyanSoft, b4, vw - 20.0f);
    if (th_box >= 142.0f) {
        d.text(vx + 10.0f, ty0 + 122.0f, 0.80f, kColTextDim,
               "Lower Elasticity = tighter snap. Raise Deadzone", vw - 20.0f);
        d.text(vx + 10.0f, ty0 + 138.0f, 0.80f, kColTextDim,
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
    d.acv_setting_row(x, y + stride * 1, w, row_h, "Reticle Color",
                      acv::reticle_color_label(cfg.reticle_color), ACT_CYCLE_RETICLE_COLOR,
                      -1.0f, reticle_base_rgb(cfg.reticle_color) | 0xFFu);
    d.acv_setting_row(x, y + stride * 2, w, row_h, "Reticle Opacity",
                      (std::to_string(cfg.reticle_opacity) + "%").c_str(), ACT_CYCLE_RETICLE_OPACITY,
                      static_cast<float>(cfg.reticle_opacity - 25) / 75.0f);
    d.acv_setting_row(x, y + stride * 3, w, row_h, "Mouse Sensitivity",
                      (std::to_string(cfg.mouse_sensitivity) + "%").c_str(), ACT_CYCLE_MOUSE_SENS,
                      static_cast<float>(cfg.mouse_sensitivity - 50) / 250.0f);
    d.acv_setting_row(x, y + stride * 4, w, row_h, "Sniper / Zoom Sens.",
                      (std::to_string(std::clamp(cfg.zoom_sensitivity, 25, 200)) + "%").c_str(), ACT_CYCLE_ZOOM_SENS,
                      static_cast<float>(std::clamp(cfg.zoom_sensitivity, 25, 150) - 25) / 125.0f);
    d.acv_setting_row(x, y + stride * 5, w, row_h, "Mouse Vertical (Y) Scale",
                      (std::to_string(cfg.mouse_y_scale) + "%").c_str(), ACT_CYCLE_MOUSE_Y_SCALE,
                      static_cast<float>(cfg.mouse_y_scale - 50) / 150.0f);
    d.acv_setting_row(x, y + stride * 6, w, row_h, "Chase Elasticity",
                      (std::to_string(cfg.chase_elasticity) + "%").c_str(), ACT_CYCLE_CHASE_ELASTICITY,
                      static_cast<float>(cfg.chase_elasticity - 25) / 175.0f);
    d.acv_setting_row(x, y + stride * 7, w, row_h, "Stick Deadzone Comp.",
                      (std::to_string(cfg.mouse_deadzone) + "%").c_str(), ACT_CYCLE_MOUSE_DEADZONE,
                      static_cast<float>(cfg.mouse_deadzone - 15) / 30.0f);
    d.acv_setting_row(x, y + stride * 8, w, row_h, "Aim Response Curve",
                      gbuf, ACT_CYCLE_MOUSE_GAMMA,
                      static_cast<float>(cfg.mouse_gamma - 45) / 55.0f);
    d.acv_setting_row(x, y + stride * 9, w, row_h, "Invert Mouse Y",
                      cfg.mouse_invert_y ? "ON" : "OFF", ACT_TOGGLE_MOUSE_INVERT_Y);
}

void draw_modal_dialog_locked(const DrawCtx& d, unsigned win_w, unsigned win_h);

void draw_preboot_menu_locked(const DrawCtx& d, unsigned win_w, unsigned win_h)
{
    const char* default_help =
        (g_menu.tab == Tab::Profiles)   ? "Manage isolated save profiles. Default keeps gamedata/savedata untouched."
      : (g_menu.tab == Tab::Server)     ? "Select OFFLINE, OVERED (Own RPCN + World + RPCS3), INDEPENDENT (Relay), or CUSTOM / LAN."
      : (g_menu.tab == Tab::Settings)   ? "Display, AA, upscaler, 60 FPS, and audio (live via ESC / L3+R3)."
      : (g_menu.tab == Tab::Controls)   ? "Configure Keyboard & Mouse preset, menu mouse, and controller glyphs."
      : "Tune Chase Reticle, optics, deadzone & curve (live via ESC / L3+R3).";
    const char* footer_txt = g_menu.status_msg.empty() ? default_help : g_menu.status_msg.c_str();
    d.draw_acv_monitor_bezel(win_w, win_h, "ARMORED CORE V", footer_txt,
                             g_menu.status_is_err, !g_menu.status_msg.empty() && !g_menu.status_is_err);

    /* When a modal is open, suppress ALL background items (including left-rail tabs) from focus. */
    d.suppress_focus = (g_menu.modal != ModalKind::None);

    /* Left Workshop-style sidebar (5 sections) */
    d.focus_zone = acv::kNavZoneLeftRail;
    static const char* kTabLabels[5] = {
        "Save Profiles", "Online Modes", "Display & Audio", "Controls", "Aim & Reticle"
    };
    for (int i = 0; i < 5; i++) {
        const float ty = 92.0f + static_cast<float>(i) * 39.0f;
        d.acv_sidebar_tab(60, ty, 244, 33, kTabLabels[i],
                          static_cast<int>(g_menu.tab) == i, ACT_TAB, i);
    }

    /* Active configuration telemetry card (clean hairline readout - zero visual clutter) */
    d.rect(60, 294, 244, 200, 0x090E15D8u);
    d.acv_bracket_group(60, 294, 244, 200);
    d.rect(72, 306, 6, 6, kColCyanSoft);
    d.text(84, 302, 0.90f, kColCyan, "ACTIVE CONFIG");
    d.rect(70, 322, 224, 1, 0x324658AAu);

    int pidx = acv::active_profile_index(g_menu.cfg);
    std::string pname = (pidx >= 0) ? g_menu.cfg.profiles[static_cast<size_t>(pidx)].display_name : "Default";
    const auto active_ep = acv::active_server_endpoint(g_menu.cfg);
    std::string sstr = format_server_summary(g_menu.cfg);
    std::string dstr = std::string(acv::rsx_scale_label(g_menu.cfg.rsx_scale));
    if (g_menu.cfg.aspect_mode >= 2 && g_menu.cfg.aspect_mode <= 4) {
        dstr += std::string(" ") + acv::aspect_mode_short_label(static_cast<acv::AspectMode>(g_menu.cfg.aspect_mode));
    }
    if (g_menu.cfg.rsx_aa > 0) dstr += std::string(" ") + acv::rsx_aa_label(g_menu.cfg.rsx_aa);
    if (acv::effective_60fps(g_menu.cfg)) dstr += " 60FPS";
    std::string istr = format_input_summary(g_menu.cfg, g_menu.nav.pad_focus_active());

    struct InfoItem { const char* k; std::string v; uint32_t c; };
    InfoItem info[4] = {
        { "Pilot",   pname, kColText },
        { "Mode",    sstr,  active_ep.mode == acv::NetMode::Offline ? kColCyanSoft : kColAccent },
        { "Display", dstr,  kColAccent },
        { "Input",   istr,  kColCyanSoft },
    };
    for (int i = 0; i < 4; i++) {
        const float iy = 332.0f + static_cast<float>(i) * 39.0f;
        d.text(72, iy, 0.80f, kColTextDim, info[i].k);
        const float vw = acv_ui_text_width(info[i].v.c_str(), 0.92f);
        const float vx = 292.0f - std::min(vw, 218.0f);
        d.text(vx, iy + 15.0f, 0.92f, info[i].c, info[i].v.c_str(), 218.0f);
        if (i < 3) {
            d.rect(72, iy + 34.0f, 220, 1, 0x26344288u);
        }
    }

    /* Right Content Area */
    d.focus_zone = acv::kNavZoneContent;
    const float rx = 324.0f;
    const float rw = 894.0f;

    if (g_menu.tab == Tab::Profiles) {
        d.grad(rx, 94, rw, 30, 0x1B3850CCu, 0x0B1926CCu);
        d.border(rx, 94, rw, 30, 1.0f, 0x4E82A6AAu);
        d.text(rx + 14, 101, 1.05f, kColTitleOrange, "SAVE PROFILES");
        d.text(rx + 206, 102, 0.88f, kColTextDim, "Named by pilot in GPROG.DAT  |  Clone any pilot to separate World & Independent saves", rw - 220.0f);

        d.acv_bracket_group(rx, 134, rw, 418);
        const int visible_rows = 7;
        const int total = static_cast<int>(g_menu.cfg.profiles.size());
        int max_scroll = std::max(0, total - visible_rows);
        if (g_menu.nav.pad_focus_active()) {
            for (int idx = 0; idx < total; ++idx) {
                if (g_menu.nav.is_focused(ACT_SELECT_PROFILE, idx, acv::kNavZoneContent)) {
                    if (idx < g_menu.profile_scroll) g_menu.profile_scroll = idx;
                    else if (idx >= g_menu.profile_scroll + visible_rows)
                        g_menu.profile_scroll = idx - visible_rows + 1;
                    break;
                }
            }
        }
        g_menu.profile_scroll = std::clamp(g_menu.profile_scroll, 0, max_scroll);

        for (int idx = 0; idx < total; ++idx) {
            const bool visible = (idx >= g_menu.profile_scroll && idx < g_menu.profile_scroll + visible_rows);
            if (!visible) {
                if (!d.suppress_focus && d.focus_items) {
                    float off_y = 140.0f;
                    if (idx < g_menu.profile_scroll) {
                        const float frac = static_cast<float>(idx + 1) /
                                           static_cast<float>(g_menu.profile_scroll + 1);
                        off_y = 136.0f + frac * 10.0f;
                    } else {
                        const int below_idx = idx - (g_menu.profile_scroll + visible_rows);
                        const int below_cnt = total - (g_menu.profile_scroll + visible_rows);
                        const float frac = static_cast<float>(below_idx + 1) /
                                           static_cast<float>(below_cnt + 1);
                        off_y = 532.0f + frac * 28.0f;
                    }
                    d.focus_items->push_back(acv::MenuFocusItem{
                        rx + 14, off_y, rw - 28, 0.25f, ACT_SELECT_PROFILE, idx, 0, false,
                        d.focus_zone, false });
                }
                continue;
            }
            const int r = idx - g_menu.profile_scroll;
            const auto& prof = g_menu.cfg.profiles[static_cast<size_t>(idx)];
            const float ry = 148.0f + static_cast<float>(r) * 56.0f;
            const bool is_active = (prof.id == g_menu.cfg.active_profile);
            bool pad_foc = false;
            const bool hov = d.add_focus_hit(rx + 14, ry, rw - 28, 46, ACT_SELECT_PROFILE, idx, 0, false, &pad_foc);

            d.acv_gloss_bar(rx + 14, ry, rw - 28, 46, is_active, hov, false);
            if (pad_foc) d.draw_focus_frame(rx + 14, ry, rw - 28, 46);
            d.text(rx + 30, ry + 15.0f, 1.0f, (is_active || hov) ? 0xF8FDFFFFu : kColText,
                   prof.display_name.c_str(), 290.0f);

            float badge_x = rx + 332.0f;
            if (prof.has_save) {
                const uint32_t bcol = prof.world_synced ? kColAccent : kColCyanSoft;
                const char* blbl    = prof.world_synced ? "WORLD" : "INDEP";
                const float bw = 64.0f;
                const float tw = acv_ui_text_width(blbl, 0.84f);
                d.rect(badge_x, ry + 12.0f, bw, 22, 0x09131CEEu);
                d.border(badge_x, ry + 12.0f, bw, 22, 1.0f, bcol);
                d.text(badge_x + (bw - tw) * 0.5f, ry + 16.0f, 0.84f, bcol, blbl);
                badge_x += bw + 8.0f;
            }
            if (is_active) {
                const float aw = 68.0f;
                const float tw = acv_ui_text_width("ACTIVE", 0.84f);
                d.rect(badge_x, ry + 12.0f, aw, 22, 0x091A22EEu);
                d.border(badge_x, ry + 12.0f, aw, 22, 1.0f, kColCyan);
                d.text(badge_x + (aw - tw) * 0.5f, ry + 16.0f, 0.84f, kColCyan, "ACTIVE");
            }
            std::string meta = format_profile_meta(prof);
            const float mw_txt = acv_ui_text_width(meta.c_str(), 0.90f);
            const float mx_txt = rx + rw - 28.0f - std::min(mw_txt, 386.0f);
            d.text(mx_txt, ry + 15.0f, 0.90f,
                   (is_active || hov) ? 0xE6F6FFFFu : (prof.has_save ? kColAccent : kColTextDim),
                   meta.c_str(), 386.0f);
        }

        const bool has_src_save = (pidx >= 0 && g_menu.cfg.profiles[static_cast<size_t>(pidx)].has_save);
        d.acv_button(rx,       570, 212, 48, "+ NEW PROFILE",     ACT_NEW_PROFILE,     0, 0, 0.96f, 10);
        d.acv_button(rx + 227, 570, 212, 48, "CLONE SELECTED",    ACT_CLONE_PROFILE,   0, 0, 0.96f, 10);
        d.acv_button(rx + 454, 570, 214, 48, "+ PVP-READY CLONE", ACT_NEW_PVP_PROFILE, 0,
                     has_src_save ? 1 : 3, 0.94f, 10);
        bool can_del = (pidx >= 0 && !g_menu.cfg.profiles[static_cast<size_t>(pidx)].is_default);
        d.acv_button(rx + 683, 570, 211, 48, "DELETE PROFILE",    ACT_DELETE_PROFILE,  0,
                     can_del ? 2 : 3, 0.96f, 10);
    } else if (g_menu.tab == Tab::Server) {
        d.grad(rx, 94, rw, 30, 0x1B3850CCu, 0x0B1926CCu);
        d.border(rx, 94, rw, 30, 1.0f, 0x4E82A6AAu);
        d.text(rx + 14, 101, 1.05f, kColTitleOrange, "ONLINE MODES");
        d.text(rx + 186, 102, 0.88f, kColTextDim, "OVERED (Own RPCN, World & RPCS3)  |  INDEPENDENT (Relay)  |  OFFLINE", rw - 200.0f);

        /* Top-Left: 4 Clean Online Mode Cards */
        const float left_w = 418.0f;
        const float top_h = 212.0f;
        d.acv_bracket_group(rx, 132, left_w, top_h);
        for (size_t i = 0; i < g_menu.cfg.servers.size() && i < 4; i++) {
            const auto& srv = g_menu.cfg.servers[i];
            const float ry = 141.0f + static_cast<float>(i) * 49.0f;
            const bool sel = (g_menu.cfg.active_server_idx == static_cast<int>(i));
            bool pad_foc = false;
            const bool hov = d.add_focus_hit(rx + 10, ry, left_w - 20, 44, ACT_SELECT_SERVER, static_cast<int>(i), 0, false, &pad_foc);
            d.acv_gloss_bar(rx + 10, ry, left_w - 20, 44, sel, hov, false);
            if (pad_foc) d.draw_focus_frame(rx + 10, ry, left_w - 20, 44);
            d.text(rx + 22, ry + 6.0f, 0.96f, (sel || hov) ? 0xF8FDFFFFu : kColText, srv.name.c_str(), left_w - 114.0f);
            d.text(rx + 22, ry + 24.0f, 0.84f, (sel || hov) ? 0xD8F2FFFFu : kColTextDim, srv.note.c_str(), left_w - 114.0f);
            if (sel) {
                const float aw = 68.0f;
                const float ax = rx + left_w - aw - 18.0f;
                const float tw = acv_ui_text_width("ACTIVE", 0.82f);
                d.rect(ax, ry + 12.0f, aw, 20, 0x091A22EEu);
                d.border(ax, ry + 12.0f, aw, 20, 1.0f, kColCyan);
                d.text(ax + (aw - tw) * 0.5f, ry + 16.0f, 0.82f, kColCyan, "ACTIVE");
            }
        }

        /* Top-Right: Aspect-Preserved Unified Pilot Map (matches overed.link proportions, zero squishing) */
        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        const float mx = rx + left_w + 12.0f;
        const float mw = rw - left_w - 12.0f;
        const float my = 132.0f;
        const float mh = top_h;
        d.rect(mx, my, mw, mh, 0x060C14EEu);
        d.acv_bracket_group(mx, my, mw, mh, 0x4CA8CCBBu);
        const float box_x = mx + 10.0f;
        const float box_y = my + 24.0f;
        const float box_w = mw - 20.0f;
        const float box_h = mh - 48.0f;
        float map_x = box_x, map_y = box_y, map_w = box_w, map_h = box_h;
        acv::tactical_map_fit_viewport(box_x, box_y, box_w, box_h, map_x, map_y, map_w, map_h);

        for (int gx = 1; gx < 6; ++gx) {
            const float lx = map_x + map_w * (static_cast<float>(gx) / 6.0f);
            d.line(lx, map_y, lx, map_y + map_h, 0.8f, 0x1A344655u);
        }
        for (int gy = 1; gy < 4; ++gy) {
            const float ly = map_y + map_h * (static_cast<float>(gy) / 4.0f);
            d.line(map_x, ly, map_x + map_w, ly, 0.8f, 0x1A344655u);
        }
        size_t poly_count = 0;
        const acv::MapPolyline* polys = acv::tactical_map_world_outlines(poly_count);
        for (size_t pi = 0; pi < poly_count; ++pi) {
            const auto& pl = polys[pi];
            for (size_t k = 1; k < pl.count; ++k) {
                float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                acv::tactical_map_project_viewport(pl.pts[k - 1].lon, pl.pts[k - 1].lat, box_x, box_y, box_w, box_h, x0, y0);
                acv::tactical_map_project_viewport(pl.pts[k].lon, pl.pts[k].lat, box_x, box_y, box_w, box_h, x1, y1);
                d.line(x0, y0, x1, y1, 1.0f, 0x3D82A4CCu);
            }
        }
        const std::string map_host = map_host_for_cfg(g_menu.cfg);
        if (ep.mode == acv::NetMode::Offline || ps3_no_user_input() || map_host.empty()) {
            acv::tactical_map_clear();
        } else {
            start_tactical_map_fetch_for_host(map_host);
        }
        const acv::TacticalMapSnapshot msnap = acv::tactical_map_snapshot();
        d.text(mx + 12.0f, my + 5.0f, 0.82f, kColCyanSoft, "PILOT MAP", 104.0f);
        /* Clean right-aligned legend */
        d.rect(mx + 132.0f, my + 8.0f, 7.0f, 7.0f, 0xFF8A2AFFu);
        d.text(mx + 143.0f, my + 5.0f, 0.78f, kColTextDim, "OVERED", 64.0f);
        d.rect(mx + 216.0f, my + 8.0f, 7.0f, 7.0f, 0x54D4F7FFu);
        d.text(mx + 227.0f, my + 5.0f, 0.78f, kColTextDim, "INDEP", 56.0f);
        d.border(mx + 292.0f, my + 7.0f, 9.0f, 9.0f, 1.1f, 0x54D4F7FFu);
        d.text(mx + 305.0f, my + 5.0f, 0.78f, kColTextDim, "LOBBY", 54.0f);
        d.line(mx + 370.0f, my + 11.5f, mx + 378.0f, my + 11.5f, 1.6f, 0xFF554DFFu);
        d.line(mx + 374.0f, my + 7.5f, mx + 374.0f, my + 15.5f, 1.6f, 0xFF554DFFu);
        d.text(mx + 383.0f, my + 5.0f, 0.78f, kColTextDim, "SORTIE", 60.0f);

        if (ep.mode == acv::NetMode::Offline) {
            d.text(mx + 12.0f, my + mh - 19.0f, 0.80f, kColCyanSoft,
                   "OFFLINE SOLO MODE - ZERO NETWORK TRAFFIC", mw - 24.0f);
        } else if (msnap.valid) {
            if (msnap.regions.empty()) {
                const float tw = acv_ui_text_width("NO ACTIVE CONTACTS", 0.84f);
                d.text(map_x + (map_w - tw) * 0.5f, map_y + map_h * 0.5f - 6.0f, 0.84f, kColTextDim,
                       "NO ACTIVE CONTACTS");
            }
            for (const auto& rg : msnap.regions) {
                float px_r = 0.0f, py_r = 0.0f;
                acv::tactical_map_project_viewport(rg.lon, rg.lat, box_x, box_y, box_w, box_h, px_r, py_r);
                if (rg.open_rooms > 0) {
                    d.border(px_r - 7.0f, py_r - 7.0f, 14.0f, 14.0f, 1.3f, 0x54D4F7FFu);
                }
                if (rg.pilots > 0) {
                    const bool has_ov = (rg.overed_pilots > 0);
                    const bool has_in = (rg.independent_pilots > 0);
                    if (has_ov && has_in) {
                        d.rect(px_r - 4.0f, py_r - 4.0f, 4.0f, 8.0f, 0xFF8A2AFFu);
                        d.rect(px_r,        py_r - 4.0f, 4.0f, 8.0f, 0x54D4F7FFu);
                    } else if (has_ov || (!has_in && ep.mode == acv::NetMode::Overed)) {
                        d.rect(px_r - 4.0f, py_r - 4.0f, 8.0f, 8.0f, 0xFF8A2AFFu);
                        d.rect(px_r - 2.0f, py_r - 2.0f, 4.0f, 4.0f, 0xFFE29AFFu);
                    } else {
                        d.rect(px_r - 4.0f, py_r - 4.0f, 8.0f, 8.0f, 0x54D4F7FFu);
                        d.rect(px_r - 2.0f, py_r - 2.0f, 4.0f, 4.0f, 0xD6F8FFFFu);
                    }
                }
                if (rg.in_match > 0) {
                    d.line(px_r - 6.0f, py_r, px_r + 6.0f, py_r, 3.0f, 0xFFFFFFFFu);
                    d.line(px_r, py_r - 6.0f, px_r, py_r + 6.0f, 3.0f, 0xFFFFFFFFu);
                    d.line(px_r - 6.0f, py_r, px_r + 6.0f, py_r, 1.5f, 0xFF554DFFu);
                    d.line(px_r, py_r - 6.0f, px_r, py_r + 6.0f, 1.5f, 0xFF554DFFu);
                }
            }
            const std::string host_tag = (map_host == "v.overed.link") ? std::string("OVERED.LINK") : map_host;
            char mbuf[144];
            if (msnap.overed_pilots > 0 || msnap.independent_pilots > 0) {
                std::snprintf(mbuf, sizeof(mbuf), "PILOTS: %d (OV:%d IN:%d)  |  LOBBIES: %d  |  SORTIES: %d",
                              msnap.total_pilots, msnap.overed_pilots, msnap.independent_pilots,
                              msnap.open_rooms, msnap.in_match);
            } else {
                std::snprintf(mbuf, sizeof(mbuf), "PILOTS: %d  |  LOBBIES: %d  |  SORTIES: %d  [%s]",
                              msnap.total_pilots, msnap.open_rooms, msnap.in_match, host_tag.c_str());
            }
            d.text(mx + 12.0f, my + mh - 19.0f, 0.80f, kColAccent, mbuf, mw - 24.0f);
        } else {
            d.text(mx + 12.0f, my + mh - 19.0f, 0.80f, kColTextDim,
                   msnap.loading ? "SYNCING PILOT MAP..." : "PILOT MAP STANDBY", mw - 24.0f);
        }

        /* Bottom Dynamic Configuration Card (y=354..620, h=266) */
        d.acv_bracket_group(rx, 354, rw, 266);

        auto draw_field_row = [&](float fx, float fy, float fw, float fh,
                                  const char* lbl, const std::string& val, int act, const char* hint,
                                  float lbl_w = 196.0f, float box_w = 290.0f) {
            bool pf = false;
            const bool hv = d.add_focus_hit(fx, fy, fw, fh, act, 0, 0, false, &pf);
            d.acv_gloss_bar(fx, fy, fw, fh, false, hv, false);
            if (pf) d.draw_focus_frame(fx, fy, fw, fh);
            const float ty = fy + (fh - 14.0f) * 0.5f;
            d.text(fx + 14.0f, ty, 0.90f, hv ? 0xF8FDFFFFu : kColText, lbl, lbl_w - 18.0f);
            const float bx = fx + lbl_w;
            const float bw = std::min(box_w, fw - lbl_w - 12.0f);
            d.rect(bx, fy + 5.0f, bw, fh - 10.0f, 0x070B10DDu);
            d.border(bx, fy + 5.0f, bw, fh - 10.0f, 1.0f, hv ? kColCyan : 0x4E5C6BFFu);
            d.text(bx + 10.0f, ty, 0.90f, hv ? 0xFFF4E6FFu : kColAccent, val.c_str(), bw - 18.0f);
            if (hint && hint[0] && bx + bw + 14.0f < fx + fw - 20.0f) {
                d.text(bx + bw + 14.0f, ty + 1.0f, 0.84f, hv ? 0xD2EEFFFFu : kColTextDim,
                       hint, (fx + fw) - (bx + bw + 24.0f));
            }
        };

        if (ep.mode == acv::NetMode::Overed) {
            const bool is_verified = g_menu.cfg.rpcn_verified &&
                                     !g_menu.cfg.rpcn_username.empty() &&
                                     !g_menu.cfg.rpcn_password.empty() &&
                                     (g_menu.cfg.rpcn_cred_host.empty() || g_menu.cfg.rpcn_cred_host == "v.overed.link");
            const bool compact_signed_in = is_verified && !g_menu.rpcn_switch_account && g_menu.rpcn_panel == 0;

            if (compact_signed_in) {
                /* Calm, breathable Signed-In view: account strip + World Mode toggle + P2P port. */
                d.text(rx + 18, 366, 0.94f, kColTitleOrange, "OVERED NETWORK");
                {
                    const char* ep_lbl = "v.overed.link:31313 (TLS)";
                    const float tw = acv_ui_text_width(ep_lbl, 0.86f);
                    d.text(rx + rw - 18.0f - tw, 367, 0.86f, kColTextDim, ep_lbl);
                }
                d.rect(rx + 18, 386, rw - 36, 1, 0x2E3F4FAAu);

                /* Row 1: Account Summary Strip */
                d.rect(rx + 18, 398, rw - 36, 52, 0x09111AE6u);
                d.border(rx + 18, 398, rw - 36, 52, 1.0f, 0x355C4ECCu);
                d.rect(rx + 32, 419, 8, 8, 0x4CE88CFFu);
                std::string acct_lbl = "Signed in as " + g_menu.cfg.rpcn_username;
                d.text(rx + 50, 408, 1.0f, 0xF4FAFFFFu, acct_lbl.c_str(), 440.0f);
                const std::string sub_msg = !g_menu.rpcn_auth_msg.empty()
                    ? g_menu.rpcn_auth_msg
                    : "OveredLink RPCN account ready (OveredV + RPCS3 crossplay)";
                d.text(rx + 50, 428, 0.82f,
                       g_menu.rpcn_auth_err ? kColDangerHover : (g_menu.rpcn_auth_ok ? 0x4CE88CFFu : kColTextDim),
                       sub_msg.c_str(), 480.0f);
                d.acv_button(rx + rw - 318, 407, 114, 34,
                             g_menu.rpcn_auth_busy ? "TESTING..." : "TEST",
                             ACT_RPCN_TEST_LOGIN, 0, g_menu.rpcn_auth_busy ? 3 : 0, 0.86f, 10);
                d.acv_button(rx + rw - 196, 407, 166, 34, "SWITCH ACCOUNT",
                             ACT_RPCN_SWITCH_ACCOUNT, 1, 0, 0.84f, 10);

                /* Row 2: World Mode Toggle + Plain 1-line description (no nested boxes) */
                d.acv_button(rx + 18, 466, 286, 42,
                             g_menu.cfg.world_mode ? "WORLD MODE (BETA): ON" : "WORLD MODE (BETA): OFF",
                             ACT_TOGGLE_WORLD_MODE, 0, g_menu.cfg.world_mode ? 1 : 0, 0.88f, 10);
                d.text(rx + 320, 473, 0.88f, g_menu.cfg.world_mode ? kColAccent : kColText,
                       g_menu.cfg.world_mode
                           ? "Connected to v.overed.link:50017 (auto GPROG.DAT backup active)"
                           : "Teams, Conquest, Mercenaries & Seasons (opt-in beta)",
                       rw - 338.0f);
                d.text(rx + 320, 492, 0.80f, kColTextDim,
                       g_menu.cfg.world_mode
                           ? "Local Au, emblems & pilot name carry over. Non-World saves prompt to clone."
                           : "OFF launches standard OVERED Free Battle without touching World state.",
                       rw - 338.0f);

                /* Row 3: P2P Port + quiet RPCS3 note */
                draw_field_row(rx + 18, 524, 286, 38, "P2P UDP Port", std::to_string(g_menu.cfg.p2p_port),
                               ACT_EDIT_P2P_PORT, nullptr, 140.0f, 132.0f);
                d.text(rx + 320, 536, 0.82f, kColCyanSoft,
                       "RPCS3 crossplay: Config -> RPCN -> Host v.overed.link : 31313", rw - 338.0f);

                d.text(rx + 18, 582, 0.80f, kColTextDim,
                       "OveredLink runs its own dedicated RPCN server (separate from main RPCS3 RPCN).", rw - 36.0f);
            } else {
                /* Signed-out or Switch Account view: clean header + 3-tab switcher */
                d.text(rx + 18, 365, 0.92f, kColTitleOrange, "OVERED ACCOUNT", 240.0f);
                if (is_verified) {
                    d.acv_button(rx + 318, 360, 126, 28, "< BACK", ACT_RPCN_SWITCH_ACCOUNT, 0, 0, 0.84f, 11);
                }
                d.acv_button(rx + 460, 360, 134, 28, "SIGN IN", ACT_RPCN_VIEW, 0, g_menu.rpcn_panel == 0 ? 1 : 0, 0.86f, 11);
                d.acv_button(rx + 602, 360, 134, 28, "CREATE",  ACT_RPCN_VIEW, 1, g_menu.rpcn_panel == 1 ? 1 : 0, 0.86f, 11);
                d.acv_button(rx + 744, 360, 134, 28, "RECOVER", ACT_RPCN_VIEW, 2, g_menu.rpcn_panel == 2 ? 1 : 0, 0.86f, 11);

                const std::string udisp = g_menu.cfg.rpcn_username.empty() ? "(click or A to set)" : g_menu.cfg.rpcn_username;
                const std::string edisp = g_menu.cfg.rpcn_email.empty() ? "(required for signup/recovery)" : g_menu.cfg.rpcn_email;
                const std::string cdisp = g_menu.cfg.rpcn_token.empty() ? "(paste code from email)" : g_menu.cfg.rpcn_token;

                if (g_menu.rpcn_panel == 0) {
                    draw_field_row(rx + 16,  398, 426, 38, "Callsign", udisp, ACT_EDIT_RPCN_USER, nullptr, 114.0f, 298.0f);
                    draw_field_row(rx + 452, 398, rw - 468, 38, "Password", mask_password_str(g_menu.cfg.rpcn_password), ACT_EDIT_RPCN_PASS, nullptr, 114.0f, 298.0f);

                    float next_y = 446.0f;
                    if (g_menu.rpcn_need_code || !g_menu.cfg.rpcn_token.empty()) {
                        draw_field_row(rx + 16, next_y, 588, 36, "Verify Code", cdisp, ACT_EDIT_RPCN_TOKEN, nullptr, 130.0f, 444.0f);
                        draw_field_row(rx + 614, next_y, rw - 630, 36, "P2P Port", std::to_string(g_menu.cfg.p2p_port), ACT_EDIT_P2P_PORT, nullptr, 108.0f, 140.0f);
                        next_y += 46.0f;
                    }

                    d.acv_button(rx + 16, next_y, 196, 40,
                                 g_menu.rpcn_auth_busy ? "SIGNING IN..." : "SIGN IN",
                                 ACT_RPCN_TEST_LOGIN, 0, g_menu.rpcn_auth_busy ? 3 : 1, 0.90f, 10);
                    d.acv_button(rx + 220, next_y, 178, 40,
                                 g_menu.rpcn_need_code ? "HIDE CODE" : "VERIFY CODE?",
                                 ACT_RPCN_VIEW, 3, 0, 0.86f, 10);
                    const std::string st = !g_menu.rpcn_auth_msg.empty()
                        ? g_menu.rpcn_auth_msg
                        : "Returning pilots need Callsign + Password only. New? Click CREATE above.";
                    d.text(rx + 414, next_y + 13.0f, 0.84f,
                           g_menu.rpcn_auth_err ? kColDangerHover : (g_menu.rpcn_auth_ok ? 0x4CE88CFFu : kColTextDim),
                           st.c_str(), rw - 432.0f);

                    const float wm_y = std::min(next_y + 52.0f, 540.0f);
                    d.acv_button(rx + 16, wm_y, 286, 36,
                                 g_menu.cfg.world_mode ? "WORLD MODE (BETA): ON" : "WORLD MODE (BETA): OFF",
                                 ACT_TOGGLE_WORLD_MODE, 0, g_menu.cfg.world_mode ? 1 : 0, 0.86f, 10);
                    if (!(g_menu.rpcn_need_code || !g_menu.cfg.rpcn_token.empty())) {
                        draw_field_row(rx + 312, wm_y, 250, 36, "P2P Port", std::to_string(g_menu.cfg.p2p_port), ACT_EDIT_P2P_PORT, nullptr, 106.0f, 130.0f);
                        d.text(rx + 576, wm_y + 11.0f, 0.80f, kColCyanSoft, "Own RPCN (not main RPCS3 RPCN)", rw - 592.0f);
                    } else {
                        d.text(rx + 316, wm_y + 11.0f, 0.82f, g_menu.cfg.world_mode ? kColAccent : kColTextDim,
                               g_menu.cfg.world_mode ? "World Gate active (auto GPROG.DAT backup)" : "Opt-in Teams, Conquest & Seasons",
                               rw - 332.0f);
                    }
                    if (wm_y + 46.0f <= 596.0f) {
                        d.text(rx + 18, 586, 0.80f, kColTextDim,
                               "RPCS3 crossplay: Config -> RPCN -> Host v.overed.link : 31313 (separate from main RPCN)", rw - 36.0f);
                    }
                } else if (g_menu.rpcn_panel == 1) {
                    draw_field_row(rx + 16,  398, 426, 38, "Callsign", udisp, ACT_EDIT_RPCN_USER, nullptr, 114.0f, 298.0f);
                    draw_field_row(rx + 452, 398, rw - 468, 38, "Password", mask_password_str(g_menu.cfg.rpcn_password), ACT_EDIT_RPCN_PASS, nullptr, 114.0f, 298.0f);
                    draw_field_row(rx + 16,  446, rw - 32,  38, "Email", edisp, ACT_EDIT_RPCN_EMAIL,
                                   "Used for verification & recovery", 114.0f, 400.0f);

                    d.acv_button(rx + 16, 496, 224, 40,
                                 g_menu.rpcn_auth_busy ? "CREATING..." : "CREATE ACCOUNT",
                                 ACT_RPCN_CREATE_ACCOUNT, 0, g_menu.rpcn_auth_busy ? 3 : 1, 0.90f, 10);
                    const char* cst = g_menu.rpcn_auth_msg.empty()
                        ? "Callsign: 3-16 chars, starts with a letter [A-Z, 0-9, _, -]."
                        : g_menu.rpcn_auth_msg.c_str();
                    d.text(rx + 256, 509, 0.86f,
                           g_menu.rpcn_auth_err ? kColDangerHover : (g_menu.rpcn_auth_ok ? 0x4CE88CFFu : kColTextDim),
                           cst, rw - 274.0f);

                    d.text(rx + 18, 556, 0.84f, kColTextDim,
                           "After signup, check email for your one-time verification code and complete SIGN IN.", rw - 36.0f);
                    d.text(rx + 18, 582, 0.82f, kColCyanSoft,
                           "Creates an OveredLink account (not main RPCS3 RPCN) - works on overed.link, OveredV & RPCS3.", rw - 36.0f);
                } else {
                    draw_field_row(rx + 16,  398, 344, 38, "Callsign", udisp, ACT_EDIT_RPCN_USER, nullptr, 106.0f, 224.0f);
                    draw_field_row(rx + 368, 398, 312, 38, "Email", edisp, ACT_EDIT_RPCN_EMAIL, nullptr, 78.0f, 220.0f);
                    d.acv_button(rx + 688, 398, rw - 704, 38,
                                 g_menu.rpcn_auth_busy ? "SENDING..." : "1. SEND CODE",
                                 ACT_RPCN_SEND_RESET, 0, g_menu.rpcn_auth_busy ? 3 : 0, 0.86f, 10);

                    draw_field_row(rx + 16,  446, 344, 38, "Reset Code", cdisp, ACT_EDIT_RPCN_TOKEN, nullptr, 118.0f, 212.0f);
                    draw_field_row(rx + 368, 446, 312, 38, "New Pass", mask_password_str(g_menu.rpcn_reset_new_pass), ACT_EDIT_RPCN_NEW_PASS, nullptr, 102.0f, 196.0f);
                    d.acv_button(rx + 688, 446, rw - 704, 38,
                                 g_menu.rpcn_auth_busy ? "UPDATING..." : "2. UPDATE PASS",
                                 ACT_RPCN_RESET_PASS, 0, g_menu.rpcn_auth_busy ? 3 : 1, 0.86f, 10);

                    const char* rst = g_menu.rpcn_auth_msg.empty()
                        ? "Step 1: Enter Callsign & Email -> SEND CODE. Step 2: Paste emailed code & New Pass -> UPDATE PASS."
                        : g_menu.rpcn_auth_msg.c_str();
                    d.text(rx + 18, 506, 0.84f,
                           g_menu.rpcn_auth_err ? kColDangerHover : (g_menu.rpcn_auth_ok ? 0x4CE88CFFu : kColTextDim),
                           rst, rw - 36.0f);
                    d.text(rx + 18, 542, 0.84f, kColCyanSoft,
                           "Your existing saved password stays untouched until UPDATE PASS succeeds.", rw - 36.0f);
                }
            }
        } else if (ep.mode == acv::NetMode::Independent) {
            d.text(rx + 18, 366, 0.92f, kColTitleOrange,
                   "INDEPENDENT RELAY  //  v.overed.link:36100");
            draw_field_row(rx + 16, 396, rw - 32, 42, "Online ID / Callsign", g_menu.cfg.online_id, ACT_EDIT_ONLINE_ID,
                           "3-16 chars [A-Za-z0-9_-] (no account needed)");
            draw_field_row(rx + 16, 448, rw - 32, 42, "P2P UDP Port", std::to_string(g_menu.cfg.p2p_port), ACT_EDIT_P2P_PORT,
                           "Default 3658 (unique per LAN client)");

            d.rect(rx + 16, 504, rw - 32, 100, 0x070B10CCu);
            d.border(rx + 16, 504, rw - 32, 100, 1.0f, 0x364452FFu);
            d.text(rx + 28, 515, 0.88f, kColCyan, "NO-ACCOUNT FORCED-RELAY MODE");
            d.text(rx + 28, 539, 0.84f, kColText,
                   "- Zero account or email required - pick any callsign and jump straight into Free Battle.", rw - 56);
            d.text(rx + 28, 560, 0.84f, kColText,
                   "- All peer traffic relays through v.overed.link (peers never see your real IP).", rw - 56);
            d.text(rx + 28, 581, 0.82f, kColTextDim,
                   "- Friends, World Mode & RPCS3 crossplay require OVERED mode.", rw - 56);
        } else if (ep.mode == acv::NetMode::Offline) {
            d.text(rx + 18, 366, 0.92f, kColCyanSoft, "OFFLINE SOLO MODE  //  ZERO NETWORK TRAFFIC");
            draw_field_row(rx + 16, 398, rw - 32, 44, "Offline Callsign", g_menu.cfg.online_id, ACT_EDIT_ONLINE_ID,
                           "3-16 chars [A-Za-z0-9_-] (default: PS3Player)");
            d.rect(rx + 16, 458, rw - 32, 144, 0x070B10CCu);
            d.border(rx + 16, 458, rw - 32, 144, 1.0f, 0x364452FFu);
            d.text(rx + 28, 474, 0.90f, kColCyan, "SOLO CAMPAIGN & GARAGE");
            d.text(rx + 28, 502, 0.84f, kColText,
                   "- Completely offline - no matchmaking connections, no account needed, local saves untouched.", rw - 56);
            d.text(rx + 28, 526, 0.84f, kColText,
                   "- 60 FPS mode can be toggled live in Display & Audio (works in both Offline and Online modes).", rw - 56);
            d.text(rx + 28, 554, 0.84f, kColCyanSoft,
                   "- Select OVERED (Own RPCN, World & RPCS3) or INDEPENDENT (Relay) above to go online.", rw - 56);
        } else {
            /* CUSTOM / LAN self-hosted server mode */
            const bool is_lan  = acv::is_local_or_rfc1918_host(ep.host);
            const bool is_rpcn = (ep.protocol == acv::ServerProtocol::Rpcn);
            d.text(rx + 16, 362, 0.90f, kColTitleOrange,
                   "CUSTOM / LAN SELF-HOSTED SERVER PARAMETERS");

            /* Row 1: Host (left) | Port (mid) | Protocol toggle (right) */
            draw_field_row(rx + 14, 386, 434, 34, "Host", ep.host, ACT_EDIT_HOST, nullptr, 86.0f, 336.0f);
            draw_field_row(rx + 456, 386, 198, 34, "Port", std::to_string(ep.port), ACT_EDIT_PORT, nullptr, 72.0f, 114.0f);
            d.acv_button(rx + 662, 386, rw - 676, 34,
                         is_rpcn ? "PROTO: RPCN (TLS)" : "PROTO: PSNR (RELAY)",
                         ACT_TOGGLE_SERVER_PROTO, 0, 1, 0.84f, 8);

            if (is_rpcn) {
                const std::string udisp = g_menu.cfg.rpcn_username.empty() ? "(not set)" : g_menu.cfg.rpcn_username;
                draw_field_row(rx + 14,  426, 428, 34, "RPCN User", udisp, ACT_EDIT_RPCN_USER, nullptr, 128.0f, 288.0f);
                draw_field_row(rx + 450, 426, rw - 464, 34, "Password", mask_password_str(g_menu.cfg.rpcn_password), ACT_EDIT_RPCN_PASS, nullptr, 116.0f, 300.0f);

                const std::string tdisp = g_menu.cfg.rpcn_token.empty() ? "(first login only)" : g_menu.cfg.rpcn_token;
                draw_field_row(rx + 14,  466, 428, 34, "Verify Code", tdisp, ACT_EDIT_RPCN_TOKEN, nullptr, 128.0f, 288.0f);
                draw_field_row(rx + 450, 466, 204, 34, "P2P", std::to_string(g_menu.cfg.p2p_port), ACT_EDIT_P2P_PORT, nullptr, 64.0f, 128.0f);
                if (is_lan) {
                    d.rect(rx + 662, 466, rw - 676, 34, 0x070B10DDu);
                    d.border(rx + 662, 466, rw - 676, 34, 1.0f, 0x364452FFu);
                    d.text(rx + 672, 476, 0.78f, kColCyanSoft, "TLS: LAN Self-Signed OK", rw - 696);
                } else {
                    d.acv_button(rx + 662, 466, rw - 676, 34,
                                 g_menu.cfg.custom_insecure_tls ? "TLS: SELF-SIGNED" : "TLS: STRICT VERIFY",
                                 ACT_TOGGLE_INSECURE_TLS, 0, g_menu.cfg.custom_insecure_tls ? 2 : 0, 0.80f, 8);
                }

                d.acv_button(rx + 14,  508, 204, 38,
                             g_menu.rpcn_auth_busy ? "WORKING..." : "CREATE ACCOUNT",
                             ACT_RPCN_CREATE_ACCOUNT, 0, g_menu.rpcn_auth_busy ? 3 : 1, 0.88f, 10);
                d.acv_button(rx + 226, 508, 184, 38,
                             g_menu.rpcn_auth_busy ? "WORKING..." : "TEST SIGN-IN",
                             ACT_RPCN_TEST_LOGIN, 0, g_menu.rpcn_auth_busy ? 3 : 0, 0.88f, 10);
                const char* st = g_menu.rpcn_auth_msg.empty()
                    ? "Enter RPCN credentials above and test sign-in before launching."
                    : g_menu.rpcn_auth_msg.c_str();
                d.text(rx + 424, 520, 0.80f,
                       g_menu.rpcn_auth_err ? kColDangerHover : (g_menu.rpcn_auth_ok ? 0x4CE88CFFu : kColCyanSoft),
                       st, rw - 442);

                d.acv_button(rx + 14, 556, 224, 34,
                             g_menu.cfg.world_mode ? "WORLD MODE: ON" : "WORLD MODE: OFF",
                             ACT_TOGGLE_WORLD_MODE, 0, g_menu.cfg.world_mode ? 1 : 0, 0.82f, 8);
                if (g_menu.cfg.world_mode) {
                    draw_field_row(rx + 244, 556, 232, 34, "Gate", g_menu.cfg.world_server_host, ACT_EDIT_WORLD_HOST, nullptr, 56.0f, 166.0f);
                    draw_field_row(rx + 482, 556, 128, 34, "Port", std::to_string(g_menu.cfg.world_server_port), ACT_EDIT_WORLD_PORT, nullptr, 46.0f, 74.0f);
                    const std::string pdisp = g_menu.cfg.world_pubkey_path.empty() ? "(PublicKey.pem)" : g_menu.cfg.world_pubkey_path;
                    draw_field_row(rx + 616, 556, rw - 630, 34, "Key", pdisp, ACT_EDIT_WORLD_PUBKEY, nullptr, 44.0f, rw - 684);
                } else {
                    d.text(rx + 248, 566, 0.80f, kColTextDim,
                           "Self-hosted RPCN: 31313 TCP (TLS) + 3657 UDP | Toggle WORLD MODE for custom Gate", rw - 266);
                }
            } else {
                draw_field_row(rx + 14, 430, rw - 28, 38, "Online ID / Callsign", g_menu.cfg.online_id, ACT_EDIT_ONLINE_ID,
                               "3-16 chars [A-Za-z0-9_-]");
                draw_field_row(rx + 14, 476, rw - 28, 38, "P2P UDP Port", std::to_string(g_menu.cfg.p2p_port), ACT_EDIT_P2P_PORT,
                               "Default 3658 (unique per LAN client)");
                d.acv_button(rx + 14, 524, 224, 34,
                             g_menu.cfg.world_mode ? "WORLD MODE: ON" : "WORLD MODE: OFF",
                             ACT_TOGGLE_WORLD_MODE, 0, g_menu.cfg.world_mode ? 1 : 0, 0.82f, 8);
                if (g_menu.cfg.world_mode) {
                    draw_field_row(rx + 244, 524, 232, 34, "Gate", g_menu.cfg.world_server_host, ACT_EDIT_WORLD_HOST, nullptr, 56.0f, 166.0f);
                    draw_field_row(rx + 482, 524, 128, 34, "Port", std::to_string(g_menu.cfg.world_server_port), ACT_EDIT_WORLD_PORT, nullptr, 46.0f, 74.0f);
                    const std::string pdisp = g_menu.cfg.world_pubkey_path.empty() ? "(PublicKey.pem)" : g_menu.cfg.world_pubkey_path;
                    draw_field_row(rx + 616, 524, rw - 630, 34, "Key", pdisp, ACT_EDIT_WORLD_PUBKEY, nullptr, 44.0f, rw - 684);
                    d.text(rx + 18, 570, 0.80f, kColAccent,
                           "Custom World Mode auto-backs up GPROG.DAT before launch. Set Key to your OveredLink PublicKey.pem.", rw - 36);
                } else {
                    d.text(rx + 248, 534, 0.80f, kColTextDim,
                           "Enable for LAN / self-hosted ACVSV World Mode (auto GPROG.DAT backup)", rw - 266);
                    d.text(rx + 18, 570, 0.80f, kColTextDim,
                           "Connects to a self-hosted or LAN OveredLink server (default 127.0.0.1:36100). Click PROTO to switch to RPCN.",
                           rw - 36);
                }
            }
        }
    } else if (g_menu.tab == Tab::Settings) {
        d.grad(rx, 94, rw, 30, 0x1B3850CCu, 0x0B1926CCu);
        d.border(rx, 94, rw, 30, 1.0f, 0x4E82A6AAu);
        d.text(rx + 14, 101, 1.05f, kColTitleOrange, "DISPLAY, FILTERS & AUDIO");
        d.text(rx + 290, 102, 0.90f, kColTextDim, "All rendering & audio knobs apply live in-game via ESC / L3+R3 (no restart)");

        const float cw = 426.0f;
        const float c1 = rx + 14.0f;
        const float c2 = rx + 454.0f;
        const auto cur_aspect = static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4));
        const std::string fov_lbl = acv::fov_offset_label(g_menu.cfg.fov_offset);
        const float fov_frac = static_cast<float>(acv::clamp_fov_offset(g_menu.cfg.fov_offset) + 10) / 35.0f;

        /* Group 1: Display, Camera, Post-Processing & Visual Clarity (2-column grid, 5 rows) */
        d.acv_bracket_group(rx, 134, rw, 256);
        d.text(c1 + 2, 142, 0.88f, kColCyanSoft, "DISPLAY, CAMERA & FILTERS (LIVE)");
        d.acv_setting_row(c1, 166, cw, 36, "Internal Resolution",
                          acv::rsx_scale_label(g_menu.cfg.rsx_scale), ACT_CYCLE_SCALE,
                          scale_gauge_frac(g_menu.cfg.rsx_scale));
        d.acv_setting_row(c2, 166, cw, 36, "Aspect Ratio",
                          acv::aspect_mode_label(cur_aspect), ACT_CYCLE_ASPECT_MODE);
        d.acv_setting_row(c1, 210, cw, 36, "Anti-Aliasing (3D)",
                          acv::rsx_aa_label(g_menu.cfg.rsx_aa), ACT_CYCLE_AA);
        d.acv_setting_row(c2, 210, cw, 36, "Field of View (FOV)",
                          fov_lbl.c_str(), ACT_CYCLE_FOV_OFFSET, fov_frac);
        d.acv_setting_row(c1, 254, cw, 36, "Output Filter",
                          acv::rsx_outfilter_label(g_menu.cfg.rsx_outfilter), ACT_CYCLE_OUTFILTER);
        d.acv_setting_row(c2, 254, cw, 36, "Frame Rate",
                          fps_mode_label(g_menu.cfg), ACT_TOGGLE_60FPS);
        d.acv_setting_row(c1, 298, cw, 36, "Anisotropic Filter",
                          acv::rsx_aniso_label(g_menu.cfg.rsx_aniso), ACT_CYCLE_ANISO,
                          aniso_gauge_frac(g_menu.cfg.rsx_aniso));
        d.acv_setting_row(c2, 298, cw, 36, "Borderless (Alt+Enter)",
                          (rsx_d3d12_borderless() != 0) ? "ON" : "OFF", ACT_TOGGLE_BORDERLESS);
        d.acv_setting_row(c1, 342, cw, 36, "Scan Mode Tint",
                          acv::scan_tint_mode_label(static_cast<acv::ScanTintMode>(std::clamp(g_menu.cfg.scan_tint, 0, 2))),
                          ACT_CYCLE_SCAN_TINT);
        d.acv_setting_row(c2, 342, cw, 36, "Boost Distortion",
                          acv::distortion_mode_label(static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2))),
                          ACT_CYCLE_DISTORTION);

        /* Group 2: Audio & Runtime (2-column grid, 4 rows) */
        d.acv_bracket_group(rx, 400, rw, 226);
        d.text(c1 + 2, 408, 0.88f, kColCyanSoft, "AUDIO, RUNTIME & SYSTEM");
        d.acv_setting_row(c1, 432, cw, 36, "Audio Buffer Lag",
                          (std::to_string(g_menu.cfg.audio_lag_blocks) + " blocks").c_str(),
                          ACT_CYCLE_AUDIO_LAG, static_cast<float>(g_menu.cfg.audio_lag_blocks) / 4.0f);
        d.acv_setting_row(c2, 432, cw, 36, "Mute When Unfocused",
                          g_menu.cfg.mute_unfocused ? "ON" : "OFF", ACT_TOGGLE_MUTE_UNFOCUSED);
        d.acv_setting_row(c1, 476, cw, 36, "SPU Multi-Core Boost",
                          g_menu.cfg.spurs_boost > 0 ? "4 SPUs (ON)" : "1 SPU (OFF)", ACT_TOGGLE_SPURS);
        d.acv_setting_row(c2, 476, cw, 36, "Skip PSN Boot Pop-Ups",
                          g_menu.cfg.skip_boot_nags ? "ON (Fast)" : "OFF (Vanilla)", ACT_TOGGLE_SKIP_BOOT_NAGS);
        d.acv_setting_row(c1, 520, cw, 36, "Check Updates",
                          g_menu.cfg.check_updates ? "ON (GitHub)" : "OFF", ACT_TOGGLE_CHECK_UPDATES);
        d.acv_setting_row(c2, 520, cw, 36, "Discord Rich Presence",
                          g_menu.cfg.discord_rpc ? "ON (Auto)" : "OFF", ACT_TOGGLE_DISCORD_RPC);
        d.acv_setting_row(c1, 564, cw, 36, "Skip Boot Menu",
                          g_menu.cfg.skip_menu_on_boot ? "YES (ESC in-game)" : "NO", ACT_TOGGLE_SKIP_MENU);
        d.acv_button(c2, 564, cw, 36, "COPY BUG REPORT SUMMARY",
                     ACT_COPY_BUG_REPORT, 0, 0, 0.90f);
        d.text(c1 + 2, 606, 0.80f, kColTextDim,
               "Auto Aspect matches 16:9, Steam Deck 16:10 (Vert+), or 21:9/32:9 (Hor+) live.");
    } else if (g_menu.tab == Tab::Controls) {
        d.grad(rx, 94, rw, 30, 0x1B3850CCu, 0x0B1926CCu);
        d.border(rx, 94, rw, 30, 1.0f, 0x4E82A6AAu);
        d.text(rx + 14, 101, 1.05f, kColTitleOrange, "CONTROLS, GYRO & KEYBINDS");
        d.text(rx + 318, 102, 0.88f, kColTextDim, "Click in 3D or F2: Mouse-Look  |  Steam Deck / DualSense IMU Gyro  |  Click action to rebind");

        const auto cur_preset = static_cast<acv::KbmPreset>(std::clamp(g_menu.cfg.kbm_preset, 0, 1));
        std::string kbm_val = g_menu.cfg.user_pad_keys_override ? "ENV PAD_KEYS"
                            : (g_menu.cfg.kbm_enabled
                                   ? (std::string(acv::kbm_preset_label(cur_preset)) +
                                      (g_menu.cfg.pad_keys_custom.empty() ? "" : "*"))
                                   : "OFF");
        const auto cur_gyro = static_cast<acv::GyroAimMode>(std::clamp(g_menu.cfg.gyro_mode, 0, 3));

        d.acv_bracket_group(rx, 134, rw, 192);
        const float cw = 426.0f;
        const float c1 = rx + 14.0f;
        const float c2 = rx + 454.0f;
        d.acv_setting_row(c1, 146, cw, 36, "KB+M Preset",    kbm_val.c_str(), ACT_TOGGLE_KBM);
        d.acv_setting_row(c2, 146, cw, 36, "Mouse-Look",     g_menu.cfg.mouse_look ? "ON (Click/F2)" : "OFF", ACT_TOGGLE_MOUSE_LOOK);
        d.acv_setting_row(c1, 190, cw, 36, "Mouse Menus",    g_menu.cfg.mouse_menus ? "ON" : "OFF", ACT_TOGGLE_MOUSE_MENUS);
        d.acv_setting_row(c2, 190, cw, 36, "Button Glyphs",  glyph_mode_label(g_menu.cfg.button_glyphs), ACT_CYCLE_BUTTON_GLYPHS);
#ifdef _WIN32
        d.acv_setting_row(c1, 234, cw, 36, "Gyro Aim (Linux)", acv::gyro_aim_mode_label(cur_gyro), ACT_CYCLE_GYRO_MODE);
#else
        d.acv_setting_row(c1, 234, cw, 36, "Gyro Aim (Deck/DS)", acv::gyro_aim_mode_label(cur_gyro), ACT_CYCLE_GYRO_MODE);
#endif
        d.acv_setting_row(c2, 234, cw, 36, "Gyro Sensitivity",
                          (std::to_string(std::clamp(g_menu.cfg.gyro_sensitivity, 25, 300)) + "%").c_str(),
                          ACT_CYCLE_GYRO_SENS,
                          static_cast<float>(std::clamp(g_menu.cfg.gyro_sensitivity, 50, 300) - 50) / 250.0f);
        d.acv_setting_row(c1, 278, cw, 36, "On-Screen Keyboard",
                          acv::virtual_keyboard_mode_label(g_menu.cfg.virtual_keyboard), ACT_CYCLE_VIRTUAL_KEYBOARD);
        d.acv_setting_row(c2, 278, cw, 36, "Gyro Invert Y",
                          g_menu.cfg.gyro_invert_y ? "ON" : "OFF", ACT_TOGGLE_GYRO_INVERT_Y);

        /* Interactive combat keybind remapper (2 columns x 5 clickable rows) */
        d.rect(rx, 336, rw, 290, 0x090E14CCu);
        d.acv_bracket_group(rx, 336, rw, 290);
        d.text(rx + 16, 347, 0.90f, kColTitleOrange,
               "COMBAT KEYBINDS (CLICK ANY ACTION TO REBIND LIVE)  --  WASD: Move | Tab: Pause | ESC: Overlay",
               rw - 166.0f);
        d.acv_button(rx + rw - 140.0f, 342.0f, 126.0f, 24.0f, "RESET BINDS",
                     ACT_RESET_KEYBINDS, 0, g_menu.cfg.pad_keys_custom.empty() ? 3 : 0, 0.80f, 10);
        d.rect(rx + 16, 370, rw - 32, 1, 0x3A4858AAu);

        const std::string eff_pad_keys = acv::build_effective_pad_keys(cur_preset, g_menu.cfg.pad_keys_custom);
        for (int i = 0; i < acv::kRemapActionCount; ++i) {
            const int col = i / 5;
            const int row = i % 5;
            const float bx = (col == 0) ? c1 : c2;
            const float by = 380.0f + static_cast<float>(row) * 46.0f;
            std::string bind_tok = acv::extract_pad_key_binding(eff_pad_keys, acv::kRemapActions[i].pad_target);
            for (char& c : bind_tok) {
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
                else if (c == '|') c = '/';
            }
            if (bind_tok.empty()) bind_tok = "UNBOUND";
            const bool is_custom = !acv::extract_pad_key_binding(g_menu.cfg.pad_keys_custom,
                                                                 acv::kRemapActions[i].pad_target).empty();
            bool pad_foc = false;
            const bool hov = d.add_focus_hit(bx, by, cw, 38.0f, ACT_REBIND_KEY, i, 0, false, &pad_foc);
            d.acv_gloss_bar(bx, by, cw, 38.0f, is_custom, hov, false);
            if (pad_foc) d.draw_focus_frame(bx, by, cw, 38.0f);
            d.text(bx + 14.0f, by + 11.0f, 0.92f, (is_custom || hov) ? 0xF8FDFFFFu : kColText,
                   acv::kRemapActions[i].label, 236.0f);
            const float vw = acv_ui_text_width(bind_tok.c_str(), 0.92f);
            const float vx = bx + cw - 14.0f - std::min(vw, 154.0f);
            d.text(vx, by + 11.0f, 0.92f, is_custom ? kColAccent : kColCyanSoft, bind_tok.c_str(), 154.0f);
        }
    } else {
        /* Dedicated AIM & RETICLE CALIBRATION page */
        d.grad(rx, 94, rw, 30, 0x1B3850CCu, 0x0B1926CCu);
        d.border(rx, 94, rw, 30, 1.0f, 0x4E82A6AAu);
        d.text(rx + 14, 101, 1.05f, kColTitleOrange, "AIM & RETICLE CALIBRATION");
        d.text(rx + 312, 102, 0.90f, kColTextDim, "All optics, zoom, elasticity & micro-aim knobs apply live via ESC / L3+R3");

        const float lw = 562.0f;
        const float pv_x = rx + lw + 14.0f;
        const float pv_w = rw - lw - 14.0f;

        d.acv_bracket_group(rx, 134, lw, 486);
        draw_aim_reticle_rows(d, rx + 12.0f, 144.0f, lw - 24.0f, 35.0f, 42.0f, g_menu.cfg);
        d.acv_button(rx + 12.0f, 570.0f, lw - 24.0f, 38.0f, "RESET AIM & RETICLE DEFAULTS",
                     ACT_RESET_AIM_DEFAULTS, 0, 0, 0.95f);

        draw_aim_reticle_preview(d, pv_x, 134.0f, pv_w, 486.0f, g_menu.cfg);
    }

    /* Primary LAUNCH & QUIT buttons (left rail below ACTIVE CONFIG card) */
    d.focus_zone = acv::kNavZoneLeftRail;
    d.acv_button(60, 508, 244, 58, "LAUNCH GAME", ACT_LAUNCH, 0, 1, 1.45f);
    d.acv_button(60, 578, 244, 44, "QUIT", ACT_QUIT, 0, 0, 1.0f);

    /* Footer utility pills: Update Available notice + Copy Bug Info + clickable GitHub Bug Report link */
    d.focus_zone = acv::kNavZoneContent;
    {
        const auto upd = acv::updater_get_status();
        if (upd.state == acv::UpdateStatus::UpdateAvailable && !upd.latest_version.empty()) {
            std::string ulabel = "UPDATE: " + upd.latest_version;
            d.acv_button(676, 660, 190, 28, ulabel.c_str(), ACT_OPEN_UPDATE_URL, 0, 1, 0.84f, 30);
        }
        d.acv_button(874, 660, 160, 28, "COPY BUG INFO", ACT_COPY_BUG_REPORT, 0, 0, 0.84f, 30);
        d.acv_button(1042, 660, 184, 28, "REPORT BUG / GITHUB", ACT_OPEN_GITHUB_ISSUES, 0, 0, 0.84f, 30);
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

void draw_modal_dialog_locked(const DrawCtx& d, unsigned win_w, unsigned win_h)
{
    if (g_menu.modal == ModalKind::None) return;
    d.suppress_focus = false;
    d.focus_zone = acv::kNavZoneDefault;
    acv_ui_rect(d.ui, 0, 0, static_cast<float>(win_w), static_cast<float>(win_h), kColBackdrop);
    d.add_hit(0, 0, 1280, 720, ACT_NONE, 0);

    const bool is_del = (g_menu.modal == ModalKind::DeleteConfirm);
    const bool is_world_warn = (g_menu.modal == ModalKind::WorldSyncWarn);
    const bool is_rebind = (g_menu.modal == ModalKind::RebindKey);
    const bool is_pw  = (g_menu.modal == ModalKind::EditRpcnPass || g_menu.modal == ModalKind::EditRpcnNewPass);
    const bool digits_only = (g_menu.modal == ModalKind::EditServerPort || g_menu.modal == ModalKind::EditP2PPort ||
                              g_menu.modal == ModalKind::EditWorldPort);
    const bool show_vkb = (!is_del && !is_world_warn && !is_rebind && g_menu.modal_vkb_open);

    const float mw = (is_del || is_rebind) ? 600.0f : (is_world_warn ? 660.0f : 680.0f);
    const float mh = is_rebind ? 256.0f : (is_del ? 286.0f : (is_world_warn ? 296.0f : (show_vkb ? (digits_only ? 380.0f : 504.0f) : 238.0f)));
    const float mx = (1280.0f - mw) * 0.5f;
    const float my = (720.0f - mh) * 0.5f;
    d.grad(mx, my, mw, mh, 0x161E28F6u, 0x0A0E14F6u);
    d.acv_chamfer_frame(mx, my, mw, mh, 16.0f, is_world_warn ? kColAccent : kColCyan);

    const char* title = "INPUT";
    if (g_menu.modal == ModalKind::NewProfile)           title = "CREATE NEW SAVE PROFILE";
    else if (g_menu.modal == ModalKind::CloneProfile)    title = "CLONE SAVE PROFILE";
    else if (g_menu.modal == ModalKind::PvpProfile)      title = "CREATE PVP-READY CLONE (99M AU + ALL PARTS)";
    else if (g_menu.modal == ModalKind::DeleteConfirm)   title = "CONFIRM PROFILE DELETION";
    else if (g_menu.modal == ModalKind::WorldSyncWarn)   title = "WORLD MODE SAVE CHECK";
    else if (g_menu.modal == ModalKind::RebindKey)       title = "REBIND COMBAT ACTION";
    else if (g_menu.modal == ModalKind::EditOnlineId)    title = "EDIT CALLSIGN";
    else if (g_menu.modal == ModalKind::EditServerHost)  title = "EDIT SERVER HOSTNAME / IP";
    else if (g_menu.modal == ModalKind::EditServerPort)  title = "EDIT SERVER PORT";
    else if (g_menu.modal == ModalKind::EditP2PPort)     title = "EDIT P2P UDP PORT";
    else if (g_menu.modal == ModalKind::EditWorldHost)   title = "EDIT WORLD GATE HOSTNAME / IP";
    else if (g_menu.modal == ModalKind::EditWorldPort)   title = "EDIT WORLD GATE PORT";
    else if (g_menu.modal == ModalKind::EditWorldPubkey) title = "EDIT WORLD PUBLICKEY.PEM PATH";
    else if (g_menu.modal == ModalKind::EditRpcnUser)    title = "EDIT OVERED CALLSIGN";
    else if (g_menu.modal == ModalKind::EditRpcnPass)    title = "EDIT OVERED PASSWORD";
    else if (g_menu.modal == ModalKind::EditRpcnNewPass) title = "SET NEW RECOVERY PASSWORD";
    else if (g_menu.modal == ModalKind::EditRpcnEmail)   title = "EDIT ACCOUNT EMAIL";
    else if (g_menu.modal == ModalKind::EditRpcnToken)   title = "EDIT VERIFICATION / RESET CODE";
    else if (g_menu.modal == ModalKind::AddFriend)       title = "ADD FRIEND BY CALLSIGN";

    d.grad(mx + 22, my + 16, mw - 44, 34, 0x1E3D58EEu, 0x0D1E2EEEu);
    d.border(mx + 22, my + 16, mw - 44, 34, 1.0f, is_world_warn ? kColAccent : 0x62B8DCAAu);
    d.text(mx + 36, my + 24, 1.12f, kColTitleOrange, title, mw - 72.0f);

    if (is_rebind) {
        const char* act_lbl = (g_menu.rebind_action_idx >= 0 && g_menu.rebind_action_idx < acv::kRemapActionCount)
            ? acv::kRemapActions[g_menu.rebind_action_idx].label : "Action";
        std::string l1 = std::string("Press any keyboard key or RMB / MMB / Mouse4 / Mouse5 for: ") + act_lbl;
        d.text(mx + 28, my + 78, 0.94f, kColText, l1.c_str(), mw - 56.0f);
        d.text(mx + 28, my + 112, 0.88f, kColCyanSoft,
               "Esc, F1, and F2 stay reserved for Overlay and Mouse-Look capture.", mw - 56.0f);
        if (!g_menu.modal_err.empty()) {
            d.text(mx + 28, my + 144, 0.88f, kColDangerHover, g_menu.modal_err.c_str(), mw - 56.0f);
        }
        d.acv_button(mx + 28,  my + 186, 260, 46, "CANCEL (ESC)",     ACT_MODAL_CANCEL, 0, 0, 0.96f, 20);
        d.acv_button(mx + 312, my + 186, 260, 46, "BIND LMB (MOUSE1)", ACT_MODAL_OK,     0, 1, 0.94f, 20);
    } else if (is_del) {
        std::string q = "Permanently delete profile '" + g_menu.modal_target_id + "' and its saves?";
        d.text(mx + 28, my + 82, 1.0f, kColText, q.c_str(), mw - 56.0f);
        d.text(mx + 28, my + 114, 0.92f, kColTextDim, "This action cannot be undone. Default profile is untouched.");
        if (!g_menu.modal_err.empty()) {
            d.text(mx + 28, my + 160, 0.92f, kColDangerHover, g_menu.modal_err.c_str(), mw - 56.0f);
        }
        /* Register CANCEL first so default focus lands on the safe choice! */
        d.acv_button(mx + 28,  my + 210, 260, 48, "CANCEL", ACT_MODAL_CANCEL, 0, 0, 1.0f, 20);
        d.acv_button(mx + 312, my + 210, 260, 48, "DELETE", ACT_MODAL_OK, 0, 2, 1.0f, 20);
    } else if (is_world_warn) {
        const int pidx = acv::active_profile_index(g_menu.cfg);
        const std::string disp_name = (pidx >= 0 && pidx < static_cast<int>(g_menu.cfg.profiles.size()))
            ? g_menu.cfg.profiles[static_cast<size_t>(pidx)].display_name
            : g_menu.modal_target_id;
        std::string l1 = "Save profile '" + disp_name + "' has not joined World Mode yet.";
        d.text(mx + 28, my + 74, 0.96f, kColText, l1.c_str(), mw - 56.0f);
        d.text(mx + 28, my + 106, 0.88f, kColCyanSoft,
               "Your local Au, emblems & pilot name carry over, and GPROG.DAT is auto-backed up.", mw - 56.0f);
        d.text(mx + 28, my + 134, 0.86f, kColTextDim,
               "World Mode syncs team & territory state. Clone a copy to keep an untouched Independent save.", mw - 56.0f);
        if (!g_menu.modal_err.empty()) {
            d.text(mx + 28, my + 174, 0.88f, kColDangerHover, g_menu.modal_err.c_str(), mw - 56.0f);
        }
        /* Register CLONE FOR WORLD first so default focus lands on the safest choice! */
        d.acv_button(mx + 28,  my + 220, 226, 48, "CLONE FOR WORLD", ACT_MODAL_WORLD_CLONE_LAUNCH, 0, 1, 0.94f, 20);
        d.acv_button(mx + 266, my + 220, 204, 48, "USE THIS SAVE",   ACT_MODAL_OK,                 0, 0, 0.92f, 20);
        d.acv_button(mx + 482, my + 220, 150, 48, "CANCEL",          ACT_MODAL_CANCEL,             0, 0, 0.92f, 20);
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
        std::string disp = raw + "_";
        constexpr size_t kMaxModalVis = 58;
        if (disp.size() > kMaxModalVis) {
            disp = "..." + disp.substr(disp.size() - (kMaxModalVis - 3));
        }
        d.text(mx + 36, my + 96, 1.0f, kColText, disp.c_str(), box_w - 24.0f);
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

    const float col_w = 532.0f;
    const float lx = px + 22.0f;
    const float rx = px + 22.0f + col_w + 20.0f;

    /* ---- Left Column: FRIENDS, RECENT PILOTS & INCOMING INVITES ---- */
    d.acv_bracket_group(lx, top_y, col_w, grp_h);
    d.text(lx + 14, top_y + 8, 0.90f, kColTitleOrange,
           g_menu.social_invite_mode ? "INVITE FRIEND TO ACTIVE ROOM" : "FRIENDS, RECENT PILOTS & INVITES");

    char ftab[32], rtab[32];
    std::snprintf(ftab, sizeof(ftab), "FRIENDS (%zu)", snap.friends.size());
    std::snprintf(rtab, sizeof(rtab), "RECENT (%zu)", snap.recent.size());
    d.acv_button(lx + 12,  top_y + 30, 158, 28, ftab, ACT_SOCIAL_SUBTAB, 0, g_menu.social_subtab == 0 ? 1 : 0, 0.84f);
    d.acv_button(lx + 178, top_y + 30, 158, 28, rtab, ACT_SOCIAL_SUBTAB, 1, g_menu.social_subtab == 1 ? 1 : 0, 0.84f);
    d.acv_button(lx + 344, top_y + 30, 176, 28, "+ ADD FRIEND", ACT_SOCIAL_ADD_FRIEND, 0, 1, 0.84f);

    float list_y = top_y + 66.0f;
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
        d.text(lx + 20, list_y + 6, 0.88f, kColTitleOrange, iline, 286.0f);
        d.text(lx + 20, list_y + 24, 0.82f, kColTextDim,
               "Click JOIN to enter room directly", 286.0f);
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

    /* ---- Right Column Top: PILOT PROFILE CARD or ACTIVE ROOM HUB ---- */
    const float card_h = 248.0f;
    d.acv_bracket_group(rx, top_y, col_w, card_h);
    if (!g_menu.social_focus_pilot.empty()) {
        const std::string& pid = g_menu.social_focus_pilot;
        const auto pinfo = acv::social_lookup_pilot(pid);
        const bool is_fr = acv::social_is_friend(pid);
        const bool is_bl = acv::social_is_blocked(pid);

        d.text(rx + 14, top_y + 8, 0.92f, kColTitleOrange, "PILOT PROFILE");
        d.rect(rx + 14, top_y + 32, col_w - 28, 86, kColInsetBg);
        d.border(rx + 14, top_y + 32, col_w - 28, 86, 1.0f, kColCyan);

        d.text(rx + 28, top_y + 42, 1.24f, 0xFFFFFFFFu, pid.c_str(), 320.0f);
        if (is_fr) d.text(rx + col_w - 118, top_y + 46, 0.84f, 0x4CE88CFFu, "[FRIEND]", 96.0f);
        else if (is_bl) d.text(rx + col_w - 126, top_y + 46, 0.84f, kColDangerHover, "[BLOCKED]", 104.0f);

        uint32_t scol = kColTextDim;
        char sline[96] = "Status: Offline (or on another server)";
        if (pinfo.status == acv::PilotPresenceStatus::InMatch) {
            scol = kColTitleOrange;
            std::snprintf(sline, sizeof(sline), "Status: IN MATCH  (Room #%llu, %u/%u pilots)",
                          static_cast<unsigned long long>(pinfo.room_id),
                          static_cast<unsigned>(pinfo.cur_players), static_cast<unsigned>(pinfo.max_players));
        } else if (pinfo.status == acv::PilotPresenceStatus::InRoom) {
            scol = kColCyan;
            std::snprintf(sline, sizeof(sline), "Status: IN LOBBY  (Room #%llu, %u/%u pilots)",
                          static_cast<unsigned long long>(pinfo.room_id),
                          static_cast<unsigned>(pinfo.cur_players), static_cast<unsigned>(pinfo.max_players));
        } else if (pinfo.status == acv::PilotPresenceStatus::Online) {
            scol = 0x4CE88CFFu;
            const auto ep_p = acv::active_server_endpoint(g_menu.cfg);
            std::snprintf(sline, sizeof(sline), "Status: ONLINE on %s",
                          ep_p.host.empty() ? "v.overed.link" : ep_p.host.c_str());
        }
        d.text(rx + 28, top_y + 74, 0.88f, scol, sline, col_w - 56);
        const auto ep_card = acv::active_server_endpoint(g_menu.cfg);
        d.text(rx + 28, top_y + 96, 0.80f, kColTextDim,
               (ep_card.protocol == acv::ServerProtocol::Rpcn)
                   ? "Connected via OveredLink RPCN (own server | RPCS3 crossplay)"
                   : "Peer IP protected by forced relay (198.18.x.x virtual endpoint)",
               col_w - 56);

        d.acv_button(rx + 14,  top_y + 132, 246, 42, is_fr ? "REMOVE FRIEND" : "+ ADD FRIEND",
                     ACT_SOCIAL_CARD_TOGGLE_FRIEND, 0, is_fr ? 0 : 1, 0.90f);
        d.acv_button(rx + 272, top_y + 132, 246, 42, "INVITE TO LOBBY",
                     ACT_SOCIAL_CARD_INVITE, 0, can_invite_now ? 1 : 3, 0.90f);
        d.acv_button(rx + 14,  top_y + 186, 246, 42, is_bl ? "UNBLOCK PILOT" : "BLOCK PILOT",
                     ACT_SOCIAL_CARD_TOGGLE_BLOCK, 0, is_bl ? 0 : 2, 0.90f);
        d.acv_button(rx + 272, top_y + 186, 246, 42,
                     (acv::social_has_active_gui() && !g_menu.social_invite_mode) ? "CLOSE PROFILE -> GAME" : "BACK TO ROOM HUB",
                     ACT_SOCIAL_CARD_CLOSE, 0, 0, 0.88f);
    } else {
        d.text(rx + 14, top_y + 8, 0.90f, kColTitleOrange, "ACTIVE ONLINE SESSION & ROOM HUB");
        d.rect(rx + 14, top_y + 32, col_w - 28, 152, kColInsetBg);
        d.border(rx + 14, top_y + 32, col_w - 28, 152, 1.0f, 0x364452FFu);

        const auto ep = acv::active_server_endpoint(g_menu.cfg);
        const std::string self_id = snap.self_online_id.empty() ? effective_pilot_name(g_menu.cfg) : snap.self_online_id;
        char srv_line[160];
        char rpcn_err_buf[128] = {0};
        if (ep.protocol == acv::ServerProtocol::Rpcn) {
            np_rpcn_last_error(rpcn_err_buf, sizeof(rpcn_err_buf));
        }
        uint32_t srv_col = snap.psnr_connected ? 0x4CE88CFFu : kColTextDim;
        const bool world_on = acv::world_is_enabled();
        if (snap.psnr_connected) {
            std::snprintf(srv_line, sizeof(srv_line), "ONLINE [%s%s]: %s @ %s:%d (%s)",
                          ep.mode_tag.c_str(), world_on ? "+WORLD" : "",
                          self_id.c_str(), ep.host.c_str(), ep.port,
                          ep.protocol == acv::ServerProtocol::Rpcn ? "Own RPCN" : "Forced Relay");
        } else if (ep.mode == acv::NetMode::Offline) {
            std::snprintf(srv_line, sizeof(srv_line), "OFFLINE MODE  (Switch to OVERED or INDEPENDENT in Pre-Boot Menu)");
        } else if (rpcn_err_buf[0]) {
            srv_col = kColDangerHover;
            std::snprintf(srv_line, sizeof(srv_line), "RPCN ERROR [%s]: %s", ep.mode_tag.c_str(), rpcn_err_buf);
        } else {
            std::snprintf(srv_line, sizeof(srv_line), "STANDBY [%s%s]: %s:%d (%s)",
                          ep.mode_tag.c_str(), world_on ? "+WORLD" : "", ep.host.c_str(), ep.port,
                          ep.protocol == acv::ServerProtocol::Rpcn ? "Own RPCN" : "PSNR");
        }
        d.text(rx + 26, top_y + 42, 0.84f, srv_col, srv_line, col_w - 52);

        if (snap.room.in_room) {
            const bool in_match = ((snap.room.flags & 0x40000001u) != 0);
            char rline[128];
            std::snprintf(rline, sizeof(rline), "ACTIVE ROOM #%llu  |  %zu / %u Pilots  |  %s",
                          static_cast<unsigned long long>(snap.room.room_id),
                          snap.room.members.size(), static_cast<unsigned>(snap.room.max_members),
                          in_match ? "IN SORTIE" : "LOBBY");
            d.text(rx + 26, top_y + 68, 0.90f, in_match ? kColTitleOrange : kColCyan, rline, col_w - 52);
            d.text(rx + 26, top_y + 92, 0.80f, kColTextDim, "Room Pilots (click to view Pilot Card / Add Friend):", col_w - 52);
            float cx = rx + 26.0f;
            float cy = top_y + 114.0f;
            const size_t show_n = (snap.room.members.size() > 6) ? 5u : snap.room.members.size();
            for (size_t i = 0; i < show_n; i++) {
                const float chip_w = 152.0f;
                d.acv_button(cx, cy, chip_w, 28, snap.room.members[i].c_str(),
                             ACT_SOCIAL_ROOM_MEMBER, static_cast<int>(i), 0, 0.84f);
                cx += chip_w + 8.0f;
                if (cx + chip_w > rx + col_w - 20.0f) {
                    cx = rx + 26.0f;
                    cy += 34.0f;
                }
            }
            if (snap.room.members.size() > 6) {
                char more_buf[24];
                std::snprintf(more_buf, sizeof(more_buf), "+%zu MORE", snap.room.members.size() - 5u);
                d.rect(cx, cy, 152.0f, 28.0f, 0x091620DDu);
                d.border(cx, cy, 152.0f, 28.0f, 1.0f, 0x4E82A6AAu);
                d.text(cx + 38.0f, cy + 7.0f, 0.84f, kColCyanSoft, more_buf, 130.0f);
            }
        } else {
            if (world_on) {
                const auto& wc = acv::world_config();
                char wline[128];
                std::snprintf(wline, sizeof(wline), "WORLD MODE (BETA): ACTIVE @ %s:%u",
                              wc.gate_host.c_str(), static_cast<unsigned>(wc.gate_port));
                d.text(rx + 26, top_y + 68, 0.86f, kColAccent, wline, col_w - 52);
                d.text(rx + 26, top_y + 94, 0.84f, kColText, "Not currently in a Free Battle lobby.", col_w - 52);
                d.text(rx + 26, top_y + 118, 0.82f, kColTextDim,
                       "Create or join a Free Battle lobby to invite friends directly.", col_w - 52);
                d.text(rx + 26, top_y + 142, 0.82f, kColCyanSoft,
                       "Tip: Accept incoming RPCS3 friend requests on the left, or invite via lobby.", col_w - 52);
            } else {
                d.text(rx + 26, top_y + 74, 0.88f, kColText, "Not currently in a Free Battle lobby.", col_w - 52);
                d.text(rx + 26, top_y + 98, 0.84f, kColTextDim,
                       "Create or join a Free Battle lobby in ACV to invite friends directly.", col_w - 52);
                d.text(rx + 26, top_y + 122, 0.84f, kColCyanSoft,
                       "Tip: Accept incoming RPCS3 friend requests on the left, or invite via lobby.", col_w - 52);
            }
        }

        d.acv_button(rx + 14,  top_y + 196, 332, 38, "COPY ROOM DETAILS",
                     ACT_SOCIAL_COPY_ROOM, 0, snap.room.in_room ? 1 : 3, 0.88f);
        d.acv_button(rx + 356, top_y + 196, 162, 38, "REFRESH", ACT_SOCIAL_REFRESH, 0, 0, 0.88f);
    }

    /* ---- Right Column Bottom: ONLINE SETTINGS & LIVE PILOT SUMMARY ---- */
    const float bot_y = top_y + card_h + 12.0f;
    const float bot_h = grp_h - card_h - 12.0f;
    d.acv_bracket_group(rx, bot_y, col_w, bot_h);
    d.text(rx + 14, bot_y + 8, 0.90f, kColTitleOrange, "ONLINE SETTINGS");
    d.acv_setting_row(rx + 12, bot_y + 32, col_w - 24, 34, "Discord Rich Presence (Optional)",
                      g_menu.cfg.discord_rpc ? "ON (Auto)" : "OFF", ACT_TOGGLE_DISCORD_RPC);
    const auto msnap = acv::tactical_map_snapshot();
    char mline[128];
    if (acv::active_server_endpoint(g_menu.cfg).mode == acv::NetMode::Offline) {
        std::snprintf(mline, sizeof(mline), "Offline Solo Mode - Pilot Map standby");
    } else if (msnap.valid) {
        std::snprintf(mline, sizeof(mline), "Pilot Map (overed.link): %d online  |  %d lobbies  |  %d sorties",
                      msnap.total_pilots, msnap.open_rooms, msnap.in_match);
    } else {
        std::snprintf(mline, sizeof(mline), "Pilot Map: https://overed.link/  (press REFRESH to poll)");
    }
    d.text(rx + 18, bot_y + 78, 0.82f, kColCyanSoft, mline, col_w - 36);
    if (!snap.last_feedback.empty()) {
        d.text(rx + 18, bot_y + 96, 0.80f, snap.last_feedback_err ? kColDangerHover : 0x4CE88CFFu,
               snap.last_feedback.c_str(), col_w - 36);
    }
}

void draw_ingame_overlay_locked(const DrawCtx& d, unsigned win_w, unsigned win_h)
{
    /* Semi-transparent dark tactical backdrop over live game frame */
    acv_ui_rect(d.ui, 0, 0, static_cast<float>(win_w), static_cast<float>(win_h), 0x05080CB2u);
    d.suppress_focus = (g_menu.modal != ModalKind::None);

    const float px = 76.0f, py = 36.0f, pw = 1128.0f, ph = 648.0f;
    d.grad(px, py, pw, ph, 0x151D26ECu, 0x090D13EEu);
    /* Subtle fine blueprint grid inside live overlay */
    for (float gx = px + 32.0f; gx < px + pw - 8.0f; gx += 64.0f) d.rect(gx, py + 12, 1.0f, ph - 24, 0x70B8CC0Cu);
    for (float gy = py + 64.0f; gy < py + ph - 12.0f; gy += 64.0f) d.rect(px + 12, gy, pw - 24, 1.0f, 0x70B8CC0Cu);
    d.acv_chamfer_frame(px, py, pw, ph, 18.0f, kColCyan);

    /* Recessed header bar */
    d.rect(px + 22, py + 14, pw - 44, 38, kColInsetBg);
    d.border(px + 22, py + 14, pw - 44, 38, 1.0f, 0x364452FFu);
    d.text(px + 38, py + 23, 1.25f, kColTitleOrange, "ARMORED CORE V");
    d.text(px + 258, py + 27, 0.92f, kColCyanSoft, "// OVEREDV LIVE SETTINGS");
    const bool ps_ov = (g_menu.cfg.button_glyphs == acv::ButtonGlyphMode::PlayStation);
    float kx = px + pw - 588.0f;
    kx += d.acv_keycap(kx, py + 23, "D-PAD", "Move");
    kx += d.acv_keycap(kx, py + 23, ps_ov ? "X/SQ" : "A/X", "Step");
    kx += d.acv_keycap(kx, py + 23, ps_ov ? "L1/R1" : "LB/RB", "Page");
    d.acv_keycap(kx, py + 23, ps_ov ? "O / ESC / L3+R3" : "B / ESC / L3+R3", "Close");

    /* Top Page Switcher (3 Pages) + Live Telemetry Strip */
    d.focus_zone = acv::kNavZoneTopTabs;
    const auto ssnap_hdr = acv::social_get_snapshot();
    const size_t n_inv = ssnap_hdr.invites.size() + ssnap_hdr.friend_requests.size();

    bool pad_p0 = false;
    const bool hov_p0 = d.add_focus_hit(px + 22.0f, py + 58.0f, 206.0f, 32.0f, ACT_OVERLAY_PAGE, 0,
                                        0, false, &pad_p0, g_menu.overlay_page == 0);
    d.acv_gloss_bar(px + 22.0f, py + 58.0f, 206.0f, 32.0f, g_menu.overlay_page == 0, hov_p0, true);
    if (pad_p0) d.draw_focus_frame(px + 22.0f, py + 58.0f, 206.0f, 32.0f);
    d.text(px + 34.0f, py + 66.0f, 0.90f, (g_menu.overlay_page == 0 || hov_p0) ? 0xF8FDFFFFu : 0xD2E2F0FFu,
           "DISPLAY & CONTROLS");

    bool pad_p1 = false;
    const bool hov_p1 = d.add_focus_hit(px + 236.0f, py + 58.0f, 176.0f, 32.0f, ACT_OVERLAY_PAGE, 1,
                                        0, false, &pad_p1, g_menu.overlay_page == 1);
    d.acv_gloss_bar(px + 236.0f, py + 58.0f, 176.0f, 32.0f, g_menu.overlay_page == 1, hov_p1, true);
    if (pad_p1) d.draw_focus_frame(px + 236.0f, py + 58.0f, 176.0f, 32.0f);
    d.text(px + 252.0f, py + 66.0f, 0.90f, (g_menu.overlay_page == 1 || hov_p1) ? 0xF8FDFFFFu : 0xD2E2F0FFu,
           "AIM & RETICLE");

    char p2_lbl[40];
    if (n_inv > 0) std::snprintf(p2_lbl, sizeof(p2_lbl), "ONLINE & FRIENDS (%zu)", n_inv);
    else           std::snprintf(p2_lbl, sizeof(p2_lbl), "ONLINE & FRIENDS");
    bool pad_p2 = false;
    const bool hov_p2 = d.add_focus_hit(px + 420.0f, py + 58.0f, 224.0f, 32.0f, ACT_OVERLAY_PAGE, 2,
                                        0, false, &pad_p2, g_menu.overlay_page == 2);
    d.acv_gloss_bar(px + 420.0f, py + 58.0f, 224.0f, 32.0f, g_menu.overlay_page == 2, hov_p2, true);
    if (n_inv > 0 && g_menu.overlay_page != 2) {
        d.border(px + 420.0f, py + 58.0f, 224.0f, 32.0f, 1.4f, kColTitleOrange);
    }
    if (pad_p2) d.draw_focus_frame(px + 420.0f, py + 58.0f, 224.0f, 32.0f);
    d.text(px + 434.0f, py + 66.0f, 0.90f,
           (n_inv > 0 && g_menu.overlay_page != 2) ? kColTitleOrange
           : ((g_menu.overlay_page == 2 || hov_p2) ? 0xF8FDFFFFu : 0xD2E2F0FFu),
           p2_lbl, 204.0f);

    int pidx = acv::active_profile_index(g_menu.cfg);
    std::string pname = (pidx >= 0) ? g_menu.cfg.profiles[static_cast<size_t>(pidx)].display_name : "Default";
    const auto ov_ep = acv::active_server_endpoint(g_menu.cfg);
    std::string sstr = format_server_summary(g_menu.cfg);
    const float live_fps = acv::fps_get_measured_fps();
    char fps_chip[32];
    if (live_fps >= 1.0f) std::snprintf(fps_chip, sizeof(fps_chip), "%.1f FPS", live_fps);
    else std::snprintf(fps_chip, sizeof(fps_chip), "%s", acv::effective_60fps(g_menu.cfg) ? "60 FPS" : "30 FPS");
    const float tx_bar = px + 654.0f;
    const float tw_bar = (px + pw - 22.0f) - tx_bar;
    d.rect(tx_bar, py + 58.0f, tw_bar, 32.0f, 0x090D13D8u);
    d.border(tx_bar, py + 58.0f, tw_bar, 32.0f, 1.0f, 0x2F3B48FFu);
    d.text(tx_bar + 10.0f, py + 66.0f, 0.84f, kColCyan, pname.c_str(), 104.0f);
    d.text(tx_bar + 120.0f, py + 66.0f, 0.84f, ov_ep.mode == acv::NetMode::Offline ? kColCyanSoft : kColAccent, sstr.c_str(), 240.0f);
    d.text(tx_bar + tw_bar - 82.0f, py + 66.0f, 0.86f,
           acv::effective_60fps(g_menu.cfg) ? kColAccent : kColCyanSoft, fps_chip, 76.0f);

    d.focus_zone = acv::kNavZoneContent;
    const float top_y = py + 100.0f;
    const float grp_h = 376.0f;

    if (g_menu.overlay_page == 0) {
        /* Page 0: DISPLAY, FPS & CONTROLS */
        const float col_w = 532.0f;
        const float lx = px + 22.0f;
        const float rx = px + 22.0f + col_w + 20.0f;

        /* Left Column: DISPLAY, CAMERA, FILTERS, FPS & AUDIO (10 compact rows) */
        d.acv_bracket_group(lx, top_y, col_w, grp_h);
        d.text(lx + 14, top_y + 7, 0.88f, kColTitleOrange, "DISPLAY, CAMERA, FILTERS & AUDIO (LIVE)");
        const float r0 = top_y + 26.0f;
        const float rs = 34.0f;
        const auto ov_aspect = static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4));
        const std::string ov_fov = acv::fov_offset_label(g_menu.cfg.fov_offset);
        const float ov_fov_frac = static_cast<float>(acv::clamp_fov_offset(g_menu.cfg.fov_offset) + 10) / 35.0f;
        d.acv_setting_row(lx + 12, r0 + rs * 0, col_w - 24, 30, "Internal Resolution",
                          acv::rsx_scale_label(g_menu.cfg.rsx_scale), ACT_CYCLE_SCALE,
                          scale_gauge_frac(g_menu.cfg.rsx_scale));
        d.acv_setting_row(lx + 12, r0 + rs * 1, col_w - 24, 30, "Aspect Ratio",
                          acv::aspect_mode_label(ov_aspect), ACT_CYCLE_ASPECT_MODE);
        d.acv_setting_row(lx + 12, r0 + rs * 2, col_w - 24, 30, "Field of View (FOV)",
                          ov_fov.c_str(), ACT_CYCLE_FOV_OFFSET, ov_fov_frac);
        d.acv_setting_row(lx + 12, r0 + rs * 3, col_w - 24, 30, "Anti-Aliasing",
                          acv::rsx_aa_label(g_menu.cfg.rsx_aa), ACT_CYCLE_AA);
        d.acv_setting_row(lx + 12, r0 + rs * 4, col_w - 24, 30, "Output Filter / Upscaler",
                          acv::rsx_outfilter_label(g_menu.cfg.rsx_outfilter), ACT_CYCLE_OUTFILTER);
        d.acv_setting_row(lx + 12, r0 + rs * 5, col_w - 24, 30, "Anisotropic Filtering",
                          acv::rsx_aniso_label(g_menu.cfg.rsx_aniso), ACT_CYCLE_ANISO,
                          aniso_gauge_frac(g_menu.cfg.rsx_aniso));
        d.acv_setting_row(lx + 12, r0 + rs * 6, col_w - 24, 30, "Frame Rate",
                          fps_mode_label(g_menu.cfg), ACT_TOGGLE_60FPS);
        d.acv_setting_row(lx + 12, r0 + rs * 7, col_w - 24, 30, "Borderless Fullscreen",
                          (rsx_d3d12_borderless() != 0) ? "ON" : "OFF", ACT_TOGGLE_BORDERLESS);
        d.acv_setting_row(lx + 12, r0 + rs * 8, col_w - 24, 30, "Audio Buffer Lag",
                          (std::to_string(g_menu.cfg.audio_lag_blocks) + " blocks").c_str(),
                          ACT_CYCLE_AUDIO_LAG, static_cast<float>(g_menu.cfg.audio_lag_blocks) / 4.0f);
        d.acv_setting_row(lx + 12, r0 + rs * 9, col_w - 24, 30, "Mute When Unfocused",
                          g_menu.cfg.mute_unfocused ? "ON" : "OFF", ACT_TOGGLE_MUTE_UNFOCUSED);

        /* Right Column: CONTROLS, GYRO & CLARITY (10 compact rows matching left column) */
        d.acv_bracket_group(rx, top_y, col_w, grp_h);
        d.text(rx + 14, top_y + 7, 0.88f, kColTitleOrange, "CONTROLS, GYRO, CLARITY & AIM (LIVE)");
        std::string aim_val = (g_menu.cfg.mouse_aim_mode == acv::MouseAimMode::ChaseReticle)
                            ? "Chase Reticle" : "Direct Stick";
        const auto ov_gyro = static_cast<acv::GyroAimMode>(std::clamp(g_menu.cfg.gyro_mode, 0, 3));
        const float rr0 = top_y + 26.0f;
        const float rrs = 34.0f;
        d.acv_setting_row(rx + 12, rr0 + rrs * 0, col_w - 24, 30, "Mouse-Look Camera",
                          g_menu.cfg.mouse_look ? "ON (Click/F2)" : "OFF", ACT_TOGGLE_MOUSE_LOOK);
        d.acv_setting_row(rx + 12, rr0 + rrs * 1, col_w - 24, 30, "Mouse Aim Mode",
                          aim_val.c_str(), ACT_TOGGLE_MOUSE_AIM_MODE);
        d.acv_setting_row(rx + 12, rr0 + rrs * 2, col_w - 24, 30, "Mouse In-Game Menus",
                          g_menu.cfg.mouse_menus ? "ON" : "OFF", ACT_TOGGLE_MOUSE_MENUS);
#ifdef _WIN32
        d.acv_setting_row(rx + 12, rr0 + rrs * 3, col_w - 24, 30, "Gyro Aim (Linux)",
                          acv::gyro_aim_mode_label(ov_gyro), ACT_CYCLE_GYRO_MODE);
#else
        d.acv_setting_row(rx + 12, rr0 + rrs * 3, col_w - 24, 30, "Gyro Aim (Deck/DS)",
                          acv::gyro_aim_mode_label(ov_gyro), ACT_CYCLE_GYRO_MODE);
#endif
        d.acv_setting_row(rx + 12, rr0 + rrs * 4, col_w - 24, 30, "Gyro Sensitivity",
                          (std::to_string(std::clamp(g_menu.cfg.gyro_sensitivity, 25, 300)) + "%").c_str(),
                          ACT_CYCLE_GYRO_SENS,
                          static_cast<float>(std::clamp(g_menu.cfg.gyro_sensitivity, 50, 300) - 50) / 250.0f);
        d.acv_setting_row(rx + 12, rr0 + rrs * 5, col_w - 24, 30, "Button Glyphs",
                          glyph_mode_label(g_menu.cfg.button_glyphs), ACT_CYCLE_BUTTON_GLYPHS);
        d.acv_setting_row(rx + 12, rr0 + rrs * 6, col_w - 24, 30, "On-Screen Keyboard",
                          acv::virtual_keyboard_mode_label(g_menu.cfg.virtual_keyboard), ACT_CYCLE_VIRTUAL_KEYBOARD);
        d.acv_setting_row(rx + 12, rr0 + rrs * 7, col_w - 24, 30, "Scan Mode Blue Tint",
                          acv::scan_tint_mode_label(static_cast<acv::ScanTintMode>(std::clamp(g_menu.cfg.scan_tint, 0, 2))),
                          ACT_CYCLE_SCAN_TINT);
        d.acv_setting_row(rx + 12, rr0 + rrs * 8, col_w - 24, 30, "Boost Screen Distortion",
                          acv::distortion_mode_label(static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2))),
                          ACT_CYCLE_DISTORTION);

        /* Direct jump to Aim & Reticle Calibration page */
        d.acv_button(rx + 12, rr0 + rrs * 9, col_w - 24, 30.0f, "OPEN AIM & RETICLE CALIBRATION ->",
                     ACT_OVERLAY_PAGE, 1, 0, 0.90f);
    } else if (g_menu.overlay_page == 1) {
        /* Page 1: DEDICATED AIM & RETICLE CALIBRATION (LIVE) */
        const float lw = 640.0f;
        const float lx = px + 22.0f;
        const float pv_x = lx + lw + 16.0f;
        const float pv_w = (px + pw - 22.0f) - pv_x;

        d.acv_bracket_group(lx, top_y, lw, grp_h);
        d.text(lx + 14, top_y + 7, 0.88f, kColTitleOrange, "AIM, ZOOM, ELASTICITY & RETICLE OPTICS (LIVE)");
        draw_aim_reticle_rows(d, lx + 12.0f, top_y + 26.0f, lw - 24.0f, 30.0f, 34.0f, g_menu.cfg);

        draw_aim_reticle_preview(d, pv_x, top_y, pv_w, grp_h - 46.0f, g_menu.cfg);
        d.acv_button(pv_x, top_y + grp_h - 38.0f, pv_w, 38.0f, "RESET AIM & RETICLE DEFAULTS",
                     ACT_RESET_AIM_DEFAULTS, 0, 0, 0.94f);
    } else {
        /* Page 2: ONLINE & FRIENDS (OVEREDV MINI-XMB) */
        draw_ingame_online_page_locked(d, px, top_y, grp_h);
    }

    /* Compact quick-reference / live status strip (adapts to Gamepad vs KB+M) */
    d.rect(px + 22, py + 484, pw - 44, 52, kColInsetBg);
    d.border(px + 22, py + 484, pw - 44, 52, 1.0f, 0x323E4BFFu);
    if (!g_menu.status_msg.empty()) {
        d.text(px + 36, py + 492, 0.92f, g_menu.status_is_err ? kColDangerHover : kColCyan,
               g_menu.status_msg.c_str(), pw - 72.0f);
    } else if (g_menu.overlay_page == 2) {
        d.text(px + 36, py + 492, 0.90f, kColCyanSoft,
               "Invites and friend requests never pause gameplay - manage or JOIN rooms here anytime.", pw - 72.0f);
    } else if (g_menu.cfg.kbm_enabled) {
        d.text(px + 36, py + 492, 0.90f, kColCyanSoft,
               "WASD:Move  Mouse(Click/F2):Aim  LMB/RMB:Arms/Menu  Hold-Drag(Garage):Orbit  Q/E:Boost/Shldr  Space:Jump/OK", pw - 72.0f);
    } else {
        d.text(px + 36, py + 492, 0.90f, kColCyanSoft,
               "Gamepad Mode active - press L3+R3 anytime to toggle Live Settings, Aim & Reticle, or Online & Friends.", pw - 72.0f);
    }
    if (g_menu.overlay_page == 2) {
        d.text(px + 36, py + 513, 0.88f, kColTextDim,
               "B / ESC / L3+R3 closes overlay  |  LB/RB switches Live Settings pages", pw - 72.0f);
    } else if (g_menu.cfg.kbm_enabled) {
        d.text(px + 36, py + 513, 0.88f, kColTextDim,
               "LShift:HiBoost  C/Bksp:Scan/Back  R:Bay  Ctrl:Glide  V:Recon  Tab:Pause/View  P:Guide  Alt+Enter:Borderless", pw - 72.0f);
    } else {
        d.text(px + 36, py + 513, 0.88f, kColTextDim,
               "Press ESC or L3+R3 to close overlay  |  Toggle KB+M controls in Launcher -> Controls", pw - 72.0f);
    }

    /* Bottom Action Buttons (two-tap confirmation guard on Restart & Quit!) */
    const uint64_t now_ov = now_steady_ms();
    const bool arm_restart = (now_ov <= g_menu.confirm_restart_until_ms);
    const bool arm_quit    = (now_ov <= g_menu.confirm_quit_until_ms);
    d.focus_zone = acv::kNavZoneBottomBar;
    d.acv_button(px + 22,  py + 550, 332, 48, "RESUME GAME  (B / ESC / L3+R3)", ACT_INGAME_RESUME, 0, 1, 0.96f, 30);
    d.acv_button(px + 366, py + 550, 340, 48,
                 arm_restart ? "CONFIRM RESTART TO LAUNCHER?" : "LAUNCHER MENU / SWITCH PROFILE",
                 ACT_INGAME_RESTART_MENU, 0, arm_restart ? 2 : 0, 0.90f, 30);
    d.acv_button(px + 718, py + 550, 196, 48, "COPY BUG INFO",
                 ACT_COPY_BUG_REPORT, 0, 0, 0.92f, 30);
    d.acv_button(px + 926, py + 550, 180, 48,
                 arm_quit ? "CONFIRM QUIT?" : "QUIT GAME",
                 ACT_QUIT, 0, 2, 0.98f, 30);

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
    std::string disp = g_menu.osk.display_text_ascii() + "_";
    constexpr size_t kMaxVis = 64;
    if (disp.size() > kMaxVis) {
        disp = "..." + disp.substr(disp.size() - (kMaxVis - 3));
    }
    d.text(px + 38, py + 102, 1.0f, kColText, disp.c_str(), pw - 76.0f);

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
    if (!acv::compute_presentation_rect(width, height, ar, &pr)) return;
    const float sx = pr.vw / 1280.0f;
    const float sy = pr.vh / 720.0f;
    const float s  = std::min(sx, sy);
    auto px = [&](float vx) { return pr.ox + vx * sx; };
    auto py = [&](float vy) { return pr.oy + vy * sy; };

    if (ret.visible) {
        const float tx = std::clamp(ret.anchor_x + ret.x, 16.0f, 1264.0f);
        const float ty = std::clamp(ret.anchor_y + ret.y, 16.0f, 704.0f);
        const float r_off = std::hypot(ret.x, ret.y);
        const float pull_fade = std::clamp((r_off - 2.0f) / 10.0f, 0.0f, 1.0f);
        const float op_scale = std::clamp(
            g_menu.reticle_opacity_fast.load(std::memory_order_acquire), 25, 100) / 100.0f;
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
         * (shown only on wider pulls >= 22 vpx and never backward if ACV turn-lead overtook tx/ty). */
        const float vx = tx - ret.reticle_x;
        const float vy = ty - ret.reticle_y;
        const float dist = std::hypot(vx, vy);
        const float forward_dot = vx * ret.x + vy * ret.y;
        if (dot_a > 0u && dist >= 22.0f && forward_dot > 0.0f) {
            for (int k = 1; k <= 3; k++) {
                float f = static_cast<float>(k) * 0.25f;
                float dx = ret.reticle_x + vx * f;
                float dy = ret.reticle_y + vy * f;
                const float dot = std::max(1.6f, 2.2f * s);
                acv_ui_rect(ui, px(dx) - dot * 0.5f, py(dy) - dot * 0.5f, dot, dot, dot_rgba);
            }
        }
        /* Translucent customizable '+' crosshair matching ACV's targeting reticle geometry. */
        if (arm_a > 0u) {
            const float cx  = px(tx);
            const float cy  = py(ty);
            const float gap = 6.5f * s;
            const float len = 10.5f * s;
            const float th  = std::max(1.3f, 1.5f * s);
            const float half_th = th * 0.5f;
            acv_ui_rect(ui, cx - half_th, cy - gap - len, th, len, arm_rgba); /* Top */
            acv_ui_rect(ui, cx - half_th, cy + gap,       th, len, arm_rgba); /* Bottom */
            acv_ui_rect(ui, cx - gap - len, cy - half_th, len, th, arm_rgba); /* Left */
            acv_ui_rect(ui, cx + gap,       cy - half_th, len, th, arm_rgba); /* Right */
            if (ret.scan_mode) {
                /* Subtle center pip in Scan Mode so exact scan aim center reads effortlessly. */
                const float pip = std::max(2.0f, 2.4f * s);
                acv_ui_rect(ui, cx - pip * 0.5f, cy - pip * 0.5f, pip, pip, arm_rgba);
            }
        }
    }

    if (hov.active && hov.has_hit) {
        acv_ui_border(ui, px(hov.left), py(hov.top),
                      (hov.right - hov.left) * sx, (hov.bottom - hov.top) * sy,
                      std::max(1.5f, 2.0f * s), 0x45BFA8B0u);
    }
}

void overlay_frame(void* /*user*/, void* back_buffer, unsigned index,
                   unsigned width, unsigned height)
{
    if (!back_buffer || !width || !height) return;
    acv::camera_update_window_size(width, height);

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
                g_menu.overlay_page = 2;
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
        const auto ssnap = acv::social_get_snapshot();
        const bool show_toast = ssnap.toast.active;
        const size_t unread_total = ssnap.unread_invites + ssnap.unread_friend_requests;
        const bool show_pip = (!show_toast && unread_total > 0);
        if (!ret.visible && !(hov.active && hov.has_hit) && !show_welcome_bar && !show_toast && !show_pip) return;
        if (!g_menu.ui) {
            g_menu.ui = acv_ui_create(rsx_d3d12_device(), rsx_d3d12_queue(), rsx_d3d12_back_buffer_count());
            if (!g_menu.ui) return;
        }
        acv_ui_begin(g_menu.ui, width, height);
        if (ret.visible || (hov.active && hov.has_hit)) {
            draw_hud_cursors(g_menu.ui, width, height, ret, hov);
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
            const char* hint_key = use_pad_hint ? "L3+R3" : "ESC";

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
        if (show_welcome_bar) {
            /* Interactive Welcome Screen footer bar: matches acv::kWelcomeGithubBtnRect in virtual 1280x720. */
            const float sx = static_cast<float>(width) / 1280.0f;
            const float sy = static_cast<float>(height) / 720.0f;
            const float s  = std::min(sx, sy);
            const float ox = (static_cast<float>(width)  - 1280.0f * s) * 0.5f;
            const float oy = (static_cast<float>(height) -  720.0f * s) * 0.5f;
            auto px = [&](float x) { return ox + x * s; };
            auto py = [&](float y) { return oy + y * s; };
            float mvx = -1.0f, mvy = -1.0f;
            const bool has_m = acv::ui_mouse_get_virtual_pos(&mvx, &mvy);
            const auto& br = acv::kWelcomeGithubBtnRect;
            const bool gh_hov = has_m && mvx >= br.left && mvx <= br.right && mvy >= br.top && mvy <= br.bottom;
            acv_ui_rect(g_menu.ui, px(136.0f), py(674.0f), 1020.0f * s, 36.0f * s, 0x090D14E6u);
            acv_ui_border(g_menu.ui, px(136.0f), py(674.0f), 1020.0f * s, 36.0f * s, std::max(1.0f, 1.2f * s), 0x4698B8CCu);
            acv_ui_text_clipped(g_menu.ui, px(156.0f), py(685.0f), 0.92f * s, 715.0f * s,
                                0xD2E4F2FFu, "CLICK ANYWHERE OR PRESS A / ENTER TO CONTINUE");
            const float bw = br.right - br.left;
            const float bh = br.bottom - br.top;
            acv_ui_rect_grad_v(g_menu.ui, px(br.left), py(br.top), bw * s, bh * s,
                               gh_hov ? 0x38B8E2FFu : 0x1D445EFFu,
                               gh_hov ? 0x104A6BFFu : 0x0C2233FFu);
            acv_ui_border(g_menu.ui, px(br.left), py(br.top), bw * s, bh * s, std::max(1.0f, 1.2f * s),
                          gh_hov ? 0x9CF8FFFFu : 0x56B8D8FFu);
            const char* glbl = "REPORT BUG / GITHUB ->";
            const float gw = acv_ui_text_width(glbl, 0.88f);
            acv_ui_text_clipped(g_menu.ui, px(br.left + (bw - gw) * 0.5f), py(br.top + 7.0f),
                                0.88f * s, (bw - 12.0f) * s, gh_hov ? 0xFFFFFFFFu : 0x9CF0FFFFu, glbl);
        }
        acv_ui_end_and_submit(g_menu.ui, back_buffer, index, width, height);
        return;
    }

    if (!g_menu.ui) {
        g_menu.ui = acv_ui_create(rsx_d3d12_device(), rsx_d3d12_queue(), rsx_d3d12_back_buffer_count());
        if (!g_menu.ui) return;
    }

    bool is_preboot = false;
    {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        if (g_menu.mode == Mode::InGameHidden) return;
        is_preboot = (g_menu.mode == Mode::PrebootMenu);
    }

    /* Poll physical gamepads outside g_menu.mtx so SDL/XInput never nests inside UI locks. */
    const uint32_t raw_pad = acv::input_poll_menu_gamepad_raw(is_preboot);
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

        const uint32_t triggered = g_menu.pad_repeater.poll(raw_pad, now_us);
        if (triggered != acv::kMenuPadNone) {
            apply_menu_nav_locked(triggered, &osk_finish_req, &osk_finish_gen, &resume_overlay_req);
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

        g_menu.last_win_w = width;
        g_menu.last_win_h = height;
        g_menu.hits.clear();
        g_menu.focus_items.clear();

        const float sx = static_cast<float>(width) / 1280.0f;
        const float sy = static_cast<float>(height) / 720.0f;
        const float s = std::min(sx, sy);
        const float ox = (static_cast<float>(width) - 1280.0f * s) * 0.5f;
        const float oy = (static_cast<float>(height) - 720.0f * s) * 0.5f;

        DrawCtx d;
        d.ui = g_menu.ui;
        d.sx = sx;
        d.sy = sy;
        d.s  = s;
        d.ox = ox;
        d.oy = oy;
        d.mx = (g_menu.mouse_x - ox) / s;
        d.my = (g_menu.mouse_y - oy) / s;
        d.hits = &g_menu.hits;
        d.focus_items = &g_menu.focus_items;
        d.nav = &g_menu.nav;

        acv_ui_begin(g_menu.ui, width, height);
        if (g_menu.mode == Mode::PrebootMenu) {
            draw_preboot_menu_locked(d, width, height);
        } else if (g_menu.mode == Mode::InGameOverlay) {
            draw_ingame_overlay_locked(d, width, height);
        } else if (g_menu.mode == Mode::InGameOsk) {
            draw_ingame_osk_locked(d, width, height);
        }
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
    acv::config_init(g_menu.cfg, std::getenv("PS3_SAVEDATA_ROOT"));
    {
        std::string gamedata_dir;
        const size_t sep = g_menu.cfg.ini_path.find_last_of("/\\");
        if (sep != std::string::npos) gamedata_dir = g_menu.cfg.ini_path.substr(0, sep);
        acv::social_init(gamedata_dir, g_menu.cfg.online_id);
    }
    /* Apply persisted env BEFORE ppu_sysprx_register() selects host/offline socket handlers. */
    apply_runtime_env_and_creds_locked(g_menu.cfg);
    acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
    acv::welcome_set_skip_boot_nags(g_menu.cfg.skip_boot_nags);
    acv::visual_clarity_set_modes(
        static_cast<acv::ScanTintMode>(std::clamp(g_menu.cfg.scan_tint, 0, 2)),
        static_cast<acv::ScreenDistortionMode>(std::clamp(g_menu.cfg.screen_distortion, 0, 2)));
    if (const char* app_id = std::getenv("ACV_DISCORD_APP_ID"); app_id && app_id[0] && !ps3_no_user_input()) {
        acv::discord_init(app_id, g_menu.cfg.discord_rpc);
        acv::DiscordActivity act;
        act.details = "Armored Core V";
        act.state   = is_online_mode(g_menu.cfg) ? "Online - OveredV" : "Offline - Workshop / Sortie";
        acv::discord_set_activity(act);
    }
    acv::updater_start_check(OVEREDV_VERSION_STR, g_menu.cfg.check_updates && !ps3_no_user_input());
    g_menu.reticle_color_fast.store(static_cast<int>(g_menu.cfg.reticle_color),
                                    std::memory_order_release);
    g_menu.reticle_opacity_fast.store(std::clamp(g_menu.cfg.reticle_opacity, 25, 100),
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
        g_menu.tab = static_cast<Tab>(std::clamp(std::atoi(itab), 0, 4));
    }
    g_menu.cfg_ready = true;
}

extern "C" void acv_launcher_prework(void)
{
    acv_launcher_options_init();

    /* Wait for vblank_ticker to finish rsx_backend_init() (window + D3D12 device + swapchain).
     * Requiring back_buffer_count() > 0 prevents entering PrebootMenu on a half-initialized device. */
    for (int i = 0; i < 600; i++) {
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

    const bool skip = [&]() {
        std::lock_guard<std::mutex> lk(g_menu.mtx);
        return acv::should_skip_boot_menu(g_menu.cfg);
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
            cellAudioSetHostMute(0);
            apply_runtime_env_and_creds_locked(g_menu.cfg);
            acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
            acv::camera_set_config(
                static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
                g_menu.cfg.fov_offset,
                g_menu.cfg.user_rsx_aspect_override);
            acv::input_apply_config(g_menu.cfg);
            acv::input_set_overlay_visible(false, nullptr);
            if (g_menu.cfg.borderless) rsx_d3d12_set_borderless(1);
        }
        rsx_d3d12_set_overlay(&ov);
        rsx_d3d12_overlay_repaint(0);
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
        g_menu.nav.focus_target(ACT_TAB, static_cast<int>(g_menu.tab), acv::kNavZoneLeftRail);
        g_menu.pad_repeater.arm_suppress_on_next_poll();
        g_menu.visible_fast.store(1, std::memory_order_release);
        g_menu.mute_unfocused_fast.store(g_menu.cfg.mute_unfocused ? 1 : 0, std::memory_order_release);
        cellAudioSetHostMute(0);
        acv::camera_set_config(
            static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
            g_menu.cfg.fov_offset,
            g_menu.cfg.user_rsx_aspect_override);
        acv::input_set_overlay_visible(true, nullptr);
        if (g_menu.cfg.borderless) rsx_d3d12_set_borderless(1);
    }
    rsx_d3d12_set_overlay(&ov);
    rsx_d3d12_overlay_repaint(1);
    rsx_d3d12_overlay_wake();

    /* Block until user clicks Launch Game or Quit (or closes window). */
    bool quit = false;
    bool net_mode_changed = false;
    bool restart_clear_pad_keys = false;
    std::string restart_savedata_dir;
    {
        std::unique_lock<std::mutex> lk(g_menu.mtx);
        g_menu.cv.wait(lk, []() {
            return g_menu.launch_requested || g_menu.quit_requested;
        });
        quit = g_menu.quit_requested && !g_menu.launch_requested;
        if (!quit) {
            const auto ep_now = acv::active_server_endpoint(g_menu.cfg);
            const bool world_changed = !g_menu.cfg.user_world_override &&
                ((g_menu.cfg.world_mode != g_menu.boot_world_mode) ||
                 (g_menu.cfg.world_mode && ep_now.mode == acv::NetMode::Custom &&
                  (g_menu.cfg.world_server_host != g_menu.boot_world_host ||
                   g_menu.cfg.world_server_port != g_menu.boot_world_port ||
                   g_menu.cfg.world_pubkey_path != g_menu.boot_world_pubkey)));
            net_mode_changed = (g_menu.cfg.active_server_idx != g_menu.boot_server_idx) ||
                               (ep_now.protocol != g_menu.boot_server_proto) ||
                               world_changed;
            restart_savedata_dir = g_menu.cfg.default_savedata_dir;
            restart_clear_pad_keys = !g_menu.cfg.user_pad_keys_override;
            apply_runtime_env_and_creds_locked(g_menu.cfg);
            acv::fps_set_60fps(acv::effective_60fps(g_menu.cfg));
            acv::camera_set_config(
                static_cast<acv::AspectMode>(std::clamp(g_menu.cfg.aspect_mode, 0, 4)),
                g_menu.cfg.fov_offset,
                g_menu.cfg.user_rsx_aspect_override);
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
        {
            std::lock_guard<std::mutex> lk(g_menu.mtx);
            join_auth = std::move(g_menu.rpcn_auth_thread);
        }
        if (join_auth.joinable()) join_auth.join();
    }
    acv::input_set_preboot_gamepad_active(false);
    rsx_d3d12_overlay_repaint(0);

    if (quit) {
        std::printf("[ACV-Menu] Quit selected -- exiting\n");
        std::fflush(stdout);
        std::fflush(stderr);
        std::_Exit(0);
    }
    if (net_mode_changed) {
        /* Network mode (Offline <-> Custom Server) changed after ppu_sysprx_register()
         * already bound socket handlers; re-exec straight into gameplay so sysNet/sceNp
         * bind the newly selected mode cleanly. */
        std::printf("[ACV-Menu] Server mode changed -- restarting with updated network bindings\n");
        trigger_restart(restart_savedata_dir, true, restart_clear_pad_keys);
    }
    install_osk_host_if_interactive();
}
