/*
 * Standalone unit tests for port/acv_config.cpp (profiles, validation, INI round-trip,
 * and psnr/PS3_NET_ONLINE/PS3_NP_ONLINE_ID environment handling).
 */
#include "acv_config.h"
#include "acv_input.h"

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#ifndef _WIN32
#  include <unistd.h>
#else
#  include <process.h>
static inline int getpid()
{
    return _getpid();
}
static inline int setenv(const char* name, const char* value, int overwrite)
{
    if (!overwrite && std::getenv(name)) return 0;
    return _putenv_s(name, value ? value : "");
}
static inline int unsetenv(const char* name)
{
    return _putenv_s(name, "");
}
#endif

namespace fs = std::filesystem;

static std::map<std::string, std::string> g_set_env;

extern "C" void ps3_setenv(const char* name, const char* value)
{
    if (!name) return;
    g_set_env[name] = value ? value : "";
    if (value) setenv(name, value, 1);
}

static void clear_net_env()
{
    unsetenv("PS3_NET_ONLINE");
    unsetenv("PSNR_SERVER");
    unsetenv("PS3_NP_ONLINE_ID");
    unsetenv("PS3_NET_P2P_PORT");
    unsetenv("ACV_DEFAULT_SAVEDATA_ROOT");
    unsetenv("RSX_SCALE");
    unsetenv("AUDIO_LAG_BLOCKS");
    unsetenv("SPURS_BOOST_MULTI_SPUS");
    unsetenv("SPURS_ROUND_NOTIFY_SKIP");
    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    g_set_env.clear();
}

static void test_validators()
{
    std::string err;
    assert(acv::validate_profile_name("Raven_01", &err));
    assert(acv::validate_profile_name("A-Z-9", &err));
    assert(!acv::validate_profile_name("", &err));
    assert(!acv::validate_profile_name("default", &err));
    assert(!acv::validate_profile_name("Default", &err));
    assert(!acv::validate_profile_name("../evil", &err));
    assert(!acv::validate_profile_name("-bad", &err));
    assert(!acv::validate_profile_name("COM1", &err));

    assert(acv::validate_online_id("Raven01", &err));
    assert(!acv::validate_online_id("ab", &err));
    assert(!acv::validate_online_id("1BadStart", &err));
    assert(!acv::validate_online_id("Bad Space", &err));

    assert(acv::validate_server_host("127.0.0.1", &err));
    assert(acv::validate_server_host("psnr.example.org", &err));
    assert(!acv::validate_server_host("", &err));
    assert(!acv::validate_server_host("bad host", &err));
    assert(!acv::validate_server_host("bad/path", &err));

    int port = 0;
    assert(acv::parse_port_strict("1024", 1024, 65535, port) && port == 1024);
    assert(acv::parse_port_strict("65535", 1024, 65535, port) && port == 65535);
    assert(!acv::parse_port_strict("1023", 1024, 65535, port));
    assert(!acv::parse_port_strict("65536", 1024, 65535, port));
    assert(!acv::parse_port_strict("3658junk", 1024, 65535, port));
    assert(!acv::parse_port_strict("4294970954", 1024, 65535, port));
    assert(!acv::parse_port_strict("+3658", 1024, 65535, port));
    assert(!acv::parse_port_strict("-3658", 1024, 65535, port));
    assert(!acv::parse_port_strict(" 3658", 1024, 65535, port));
    assert(!acv::parse_port_strict("", 1024, 65535, port));
    std::printf("  [PASS] test_validators\n");
}

static void test_profiles_and_ini_roundtrip(const fs::path& tmp)
{
    clear_net_env();
    fs::path save_dir = tmp / "gamedata" / "savedata";
    fs::create_directories(save_dir / "BLUS30516GAMEDAT0C8");
    {
        std::ofstream f(save_dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
        f << "ACV_TEST_SAVE_BYTES";
    }

    acv::LauncherConfig cfg;
    acv::config_init(cfg, save_dir.string().c_str());
    assert(cfg.custom_server_port == 36100);
    assert(cfg.active_profile == "default");
    assert(cfg.profiles.size() == 1);
    assert(cfg.profiles[0].has_save);

    std::string err;
    assert(acv::profile_create(cfg, "FreshRun", &err));
    assert(cfg.active_profile == "FreshRun");
    assert(acv::profile_clone(cfg, "default", "Backup01", &err));
    assert(cfg.active_profile == "Backup01");
    assert(fs::is_regular_file(tmp / "gamedata" / "profiles" / "Backup01" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT"));

    cfg.rsx_scale = 150;
    cfg.active_server_idx = 1;
    cfg.custom_server_host = "198.51.100.50";
    cfg.custom_server_port = 36100;
    cfg.p2p_port = 36581;
    cfg.online_id = "Nineball";
    cfg.kbm_enabled = true;
    cfg.mouse_look = false;
    cfg.mouse_sensitivity = 175;
    cfg.mouse_y_scale = 150;
    cfg.mouse_invert_y = true;
    cfg.mouse_aim_mode = acv::MouseAimMode::DirectStick;
    assert(cfg.skip_boot_nags == true);
    assert(cfg.check_updates == true);
    assert(cfg.scan_tint == 0);
    assert(cfg.screen_distortion == 0);
    assert(cfg.discord_rpc == true);
    assert(cfg.share_map_region == true);
    cfg.mouse_menus = false;
    cfg.skip_boot_nags = false;
    cfg.check_updates = false;
    cfg.scan_tint = 2;
    cfg.screen_distortion = 1;
    cfg.discord_rpc = false;
    cfg.share_map_region = false;
    cfg.button_glyphs = acv::ButtonGlyphMode::Xbox360;
    assert(acv::config_save(cfg, &err));

    acv::LauncherConfig cfg2;
    acv::config_init(cfg2, save_dir.string().c_str());
    assert(cfg2.active_profile == "Backup01");
    assert(cfg2.rsx_scale == 150);
    assert(cfg2.active_server_idx == 1);
    assert(cfg2.custom_server_host == "198.51.100.50");
    assert(cfg2.custom_server_port == 36100);
    assert(cfg2.p2p_port == 36581);
    assert(cfg2.online_id == "Nineball");
    assert(cfg2.kbm_enabled == true);
    assert(cfg2.mouse_look == false);
    assert(cfg2.mouse_sensitivity == 175);
    assert(cfg2.mouse_y_scale == 150);
    assert(cfg2.mouse_invert_y == true);
    assert(cfg2.mouse_aim_mode == acv::MouseAimMode::DirectStick);
    assert(cfg2.mouse_menus == false);
    assert(cfg2.skip_boot_nags == false);
    assert(cfg2.check_updates == false);
    assert(cfg2.scan_tint == 2);
    assert(cfg2.screen_distortion == 1);
    assert(cfg2.discord_rpc == false);
    assert(cfg2.share_map_region == false);
    assert(cfg2.button_glyphs == acv::ButtonGlyphMode::Xbox360);

    /* Switch back to ChaseReticle + mouse_menus=true + SteamDeck + mouse_y_scale=75 and verify round-trip */
    cfg2.mouse_aim_mode = acv::MouseAimMode::ChaseReticle;
    cfg2.mouse_menus = true;
    cfg2.skip_boot_nags = true;
    cfg2.check_updates = true;
    cfg2.scan_tint = 1;
    cfg2.screen_distortion = 2;
    cfg2.discord_rpc = true;
    cfg2.share_map_region = true;
    cfg2.mouse_y_scale = 75;
    cfg2.button_glyphs = acv::ButtonGlyphMode::SteamDeck;
    assert(acv::config_save(cfg2, &err));
    acv::LauncherConfig cfg3;
    acv::config_init(cfg3, save_dir.string().c_str());
    assert(cfg3.mouse_aim_mode == acv::MouseAimMode::ChaseReticle);
    assert(cfg3.mouse_menus == true);
    assert(cfg3.skip_boot_nags == true);
    assert(cfg3.check_updates == true);
    assert(cfg3.scan_tint == 1);
    assert(cfg3.screen_distortion == 2);
    assert(cfg3.discord_rpc == true);
    assert(cfg3.share_map_region == true);
    assert(cfg3.mouse_y_scale == 75);
    assert(cfg3.button_glyphs == acv::ButtonGlyphMode::SteamDeck);

    assert(!acv::profile_delete(cfg2, "default", &err));
    assert(acv::profile_delete(cfg2, "Backup01", &err));
    assert(cfg2.active_profile == "default");
    std::printf("  [PASS] test_profiles_and_ini_roundtrip\n");
}

static void test_network_env_preservation(const fs::path& tmp)
{
    fs::path save_dir = tmp / "nettest" / "savedata";
    fs::create_directories(save_dir);

    /* Case 1: Offline default -> PS3_NET_ONLINE=0, PS3_NP_ONLINE_ID="" (keeps open_psid zero) */
    clear_net_env();
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "0");
        assert(g_set_env["PSNR_SERVER"] == "");
        assert(g_set_env["PS3_NP_ONLINE_ID"] == "");
        assert(g_set_env["SPURS_ROUND_NOTIFY_SKIP"] == "40459180,01D7A980,01D7AA00");
        assert(g_set_env["PAD_KEYS"].find("r2=mouse1|3") != std::string::npos);
    }

    /* Case 1b: Explicit user PAD_KEYS and SPURS_ROUND_NOTIFY_SKIP are preserved */
    clear_net_env();
    setenv("PAD_KEYS", "cross=z", 1);
    setenv("SPURS_ROUND_NOTIFY_SKIP", "40459180", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.user_pad_keys_override);
        acv::config_apply_env(cfg);
        assert(g_set_env.find("PAD_KEYS") == g_set_env.end());
        assert(g_set_env.find("SPURS_ROUND_NOTIFY_SKIP") == g_set_env.end());
    }

    /* Case 2: --psnr / PSNR_SERVER=203.0.113.5:36123 preserved over default Offline */
    clear_net_env();
    setenv("PS3_NET_ONLINE", "1", 1);
    setenv("PSNR_SERVER", "203.0.113.5:36123", 1);
    setenv("PS3_NP_ONLINE_ID", "RavenTest", 1);
    setenv("PS3_NET_P2P_PORT", "36599", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == 1);
        assert(cfg.custom_server_host == "203.0.113.5");
        assert(cfg.custom_server_port == 36123);
        assert(cfg.p2p_port == 36599);
        assert(cfg.online_id == "RavenTest");
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env["PSNR_SERVER"] == "203.0.113.5:36123");
        assert(g_set_env["PS3_NET_P2P_PORT"] == "36599");
        assert(g_set_env["PS3_NP_ONLINE_ID"] == "RavenTest");
    }

    /* Case 3: PSNR_SERVER without port defaults to 36100 */
    clear_net_env();
    setenv("PSNR_SERVER", "psnr.local", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == 1);
        assert(cfg.custom_server_host == "psnr.local");
        assert(cfg.custom_server_port == 36100);
        acv::config_apply_env(cfg);
        assert(g_set_env["PSNR_SERVER"] == "psnr.local:36100");
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
    }

    /* Case 4: PS3_NET_ONLINE=1 without PSNR_SERVER stays online without empty PSNR_SERVER,
     * and explicit selection of Custom -> Offline clears online_without_psnr cleanly (P2 #2). */
    clear_net_env();
    setenv("PS3_NET_ONLINE", "1", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.online_without_psnr);
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env.find("PSNR_SERVER") == g_set_env.end());
        /* Simulate explicit menu switch Custom -> Offline */
        cfg.active_server_idx = 1;
        cfg.online_without_psnr = false;
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "1");
        assert(g_set_env["PSNR_SERVER"] == "v.overed.link:36100");
        cfg.active_server_idx = 0;
        cfg.online_without_psnr = false;
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "0");
        assert(g_set_env["PSNR_SERVER"] == "");
    }

    /* Case 5: Explicit PS3_NET_ONLINE=0 overrides PSNR_SERVER */
    clear_net_env();
    setenv("PS3_NET_ONLINE", "0", 1);
    setenv("PSNR_SERVER", "127.0.0.1:36100", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.active_server_idx == 0);
        acv::config_apply_env(cfg);
        assert(g_set_env["PS3_NET_ONLINE"] == "0");
    }

    /* Case 6: Explicitly empty SPURS_ROUND_NOTIFY_SKIP="" and PAD_KEYS="" are preserved;
     * unset SPURS_ROUND_NOTIFY_SKIP gets the built-in default (incl. 01D7AA00). */
    clear_net_env();
    unsetenv("SPURS_ROUND_NOTIFY_SKIP");
    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(!cfg.user_pad_keys_override);
        acv::config_apply_env(cfg);
        assert(g_set_env["SPURS_ROUND_NOTIFY_SKIP"] == "40459180,01D7A980,01D7AA00");
        assert(g_set_env["PAD_KEYS"] == acv::kDefaultPadKeys);
        assert(g_set_env["ACV_LAUNCHER_PAD_KEYS"] == "1");
    }
#ifndef _WIN32
    /* On POSIX, setenv(k, "", 1) keeps k present with an empty value, which must still
     * suppress launcher defaults. (On Windows CRT, _putenv_s(k, "") removes k.) */
    setenv("SPURS_ROUND_NOTIFY_SKIP", "", 1);
    setenv("PAD_KEYS", "", 1);
    unsetenv("ACV_LAUNCHER_PAD_KEYS");
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.user_pad_keys_override);
        acv::config_apply_env(cfg);
        assert(g_set_env.find("SPURS_ROUND_NOTIFY_SKIP") == g_set_env.end());
        assert(g_set_env.find("PAD_KEYS") == g_set_env.end());
    }
#endif

    /* Case 7: Launcher-owned PAD_KEYS inherited across re-exec restart is NOT misidentified
     * as a user override, so toggling kbm_enabled=false clears PAD_KEYS cleanly. */
    setenv("PAD_KEYS", acv::kDefaultPadKeys, 1);
    setenv("ACV_LAUNCHER_PAD_KEYS", "1", 1);
    unsetenv("SPURS_ROUND_NOTIFY_SKIP");
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(!cfg.user_pad_keys_override);
        cfg.kbm_enabled = false;
        acv::config_apply_env(cfg);
        assert(g_set_env["PAD_KEYS"] == "");
    }
    unsetenv("PAD_KEYS");
    unsetenv("ACV_LAUNCHER_PAD_KEYS");

    /* Case 8: Malformed/overflowing INI & env P2P ports are rejected; valid env overrides valid INI */
    clear_net_env();
    {
        fs::path bad_ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(bad_ini);
        f << "[launcher]\np2p_port=3658junk\ncustom_server_port=4294970954\n";
    }
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.p2p_port == 3658);
        assert(cfg.custom_server_port == 36100);
    }
    {
        fs::path good_ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(good_ini);
        f << "[launcher]\np2p_port=40000\n";
    }
    setenv("PS3_NET_P2P_PORT", "4294970954", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.p2p_port == 40000); /* invalid env ignored, valid INI kept */
    }
    setenv("PS3_NET_P2P_PORT", "41234", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.p2p_port == 41234); /* valid env overrides valid INI */
    }
    clear_net_env();

    /* Case 9: Pre-v0.1.9 INI with untouched 127.0.0.1 default migrates to v.overed.link,
     * while explicit v0.1.9+ 127.0.0.1 self-host config is preserved. */
    {
        fs::path ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(ini);
        f << "[launcher]\nactive_server_idx=0\ncustom_server_host=127.0.0.1\ncustom_server_port=36100\n";
    }
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.custom_server_host == "v.overed.link");
        assert(cfg.servers[1].host == "v.overed.link");
    }
    {
        fs::path ini = tmp / "nettest" / "acv_launcher.ini";
        std::ofstream f(ini);
        f << "[launcher]\nactive_server_idx=0\ncustom_server_host=127.0.0.1\ncheck_updates=1\n";
    }
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.custom_server_host == "127.0.0.1");
        assert(cfg.servers[1].host == "127.0.0.1");
    }
    clear_net_env();

    std::printf("  [PASS] test_network_env_preservation\n");
}

void test_4k_filters_and_reticle_config(const fs::path& tmp)
{
    fs::path save_dir = tmp / "filtertest" / "savedata";
    fs::create_directories(save_dir);
    unsetenv("RSX_SCALE");
    unsetenv("RSX_AA");
    unsetenv("RSX_OUTFILTER");
    unsetenv("RSX_ANISO");
    unsetenv("ACV_SP_60FPS");

    /* Labels */
    assert(std::string(acv::rsx_scale_label(100)) == "720p");
    assert(std::string(acv::rsx_scale_label(150)) == "1080p");
    assert(std::string(acv::rsx_scale_label(200)) == "1440p");
    assert(std::string(acv::rsx_scale_label(300)) == "4K");
    assert(std::string(acv::rsx_aa_label(0)) == "OFF");
    assert(std::string(acv::rsx_aa_label(1)) == "FXAA");
    assert(std::string(acv::rsx_aa_label(2)) == "SMAA");
    assert(std::string(acv::rsx_outfilter_label(2)) == "FSR 1.0");
    assert(std::string(acv::rsx_outfilter_label(3)) == "CAS Sharpen");
    assert(std::string(acv::rsx_aniso_label(16)) == "16x");
    assert(std::string(acv::reticle_color_label(acv::ReticleColor::Green)) == "Green");
    assert(std::string(acv::chase_elasticity_desc(50)) == "Tight");
    assert(std::string(acv::chase_elasticity_desc(100)) == "Balanced");
    assert(std::string(acv::chase_elasticity_desc(160)) == "Elastic");
    assert(std::string(acv::mouse_gamma_desc(48)) == "Snappy");
    assert(std::string(acv::mouse_gamma_desc(62)) == "Balanced");
    assert(std::string(acv::mouse_gamma_desc(90)) == "Linear");

    /* Codex Round 5 P2 regression: non-preset persisted INI values MUST step monotonically
     * strictly below/above current value instead of jumping backward via a fallback index. */
    {
        static constexpr int kEl[8] = { 25, 50, 75, 100, 125, 150, 175, 200 };
        assert(acv::step_preset_int(60, kEl, 8, -1) == 50);
        assert(acv::step_preset_int(60, kEl, 8, +1) == 75);
        assert(acv::step_preset_int(25, kEl, 8, -1) == 200);
        assert(acv::step_preset_int(200, kEl, 8, +1) == 25);
        static constexpr int kDz[9] = { 15, 20, 24, 27, 30, 33, 36, 40, 45 };
        assert(acv::step_preset_int(34, kDz, 9, +1) == 36);
        assert(acv::step_preset_int(34, kDz, 9, -1) == 33);
        static constexpr int kGm[6] = { 45, 52, 62, 72, 85, 100 };
        assert(acv::step_preset_int(50, kGm, 6, -1) == 45);
        assert(acv::step_preset_int(50, kGm, 6, +1) == 52);
    }

    /* Save 4K + SMAA + FSR 1.0 + 16x AF + Aim/Reticle knobs + SP 60 FPS -> reload + export env */
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(!cfg.sp_60fps_test);
        assert(!acv::effective_sp_60fps(cfg));
        cfg.rsx_scale        = 300;
        cfg.rsx_aa           = 2;
        cfg.rsx_outfilter    = 2;
        cfg.rsx_aniso        = 16;
        cfg.reticle_color    = acv::ReticleColor::Green;
        cfg.reticle_opacity  = 85;
        cfg.chase_elasticity = 60;
        cfg.mouse_deadzone   = 34;
        cfg.mouse_gamma      = 50;
        cfg.sp_60fps_test    = true;
        assert(acv::effective_sp_60fps(cfg));
        assert(acv::config_save(cfg));
    }
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.rsx_scale == 300);
        assert(cfg.rsx_aa == 2);
        assert(cfg.rsx_outfilter == 2);
        assert(cfg.rsx_aniso == 16);
        assert(cfg.reticle_color == acv::ReticleColor::Green);
        assert(cfg.reticle_opacity == 85);
        assert(cfg.chase_elasticity == 60);
        assert(cfg.mouse_deadzone == 34);
        assert(cfg.mouse_gamma == 50);
        assert(cfg.sp_60fps_test);
        assert(acv::effective_sp_60fps(cfg));
        acv::config_apply_env(cfg);
        assert(g_set_env["RSX_SCALE"] == "300");
        assert(g_set_env["RSX_AA"] == "2");
        assert(g_set_env["RSX_OUTFILTER"] == "2");
        assert(g_set_env["RSX_ANISO"] == "16");
        assert(g_set_env["ACV_SP_60FPS"] == "1");

        /* Hard multiplayer safety lock: switching to Custom Server OR online_without_psnr
         * MUST force effective_sp_60fps == false and export ACV_SP_60FPS=0! */
        cfg.active_server_idx = 1;
        assert(!acv::effective_sp_60fps(cfg));
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_SP_60FPS"] == "0");

        cfg.active_server_idx = 0;
        cfg.online_without_psnr = true;
        assert(!acv::effective_sp_60fps(cfg));
        acv::config_apply_env(cfg);
        assert(g_set_env["ACV_SP_60FPS"] == "0");
    }
    /* Explicit CLI env overrides win over saved INI */
    setenv("RSX_SCALE", "150", 1);
    setenv("RSX_AA", "1", 1);
    setenv("RSX_OUTFILTER", "3", 1);
    setenv("RSX_ANISO", "8", 1);
    {
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.rsx_scale == 150);
        assert(cfg.rsx_aa == 1);
        assert(cfg.rsx_outfilter == 3);
        assert(cfg.rsx_aniso == 8);
    }
    unsetenv("RSX_SCALE");
    unsetenv("RSX_AA");
    unsetenv("RSX_OUTFILTER");
    unsetenv("RSX_ANISO");

    std::printf("  [PASS] test_4k_filters_and_reticle_config\n");
}

static void test_steam_deck_gaming_mode_env(const fs::path& base)
{
    fs::path save_dir = base / "deck_gaming";
    fs::create_directories(save_dir);
    unsetenv("PAD_KEYBOARD_WITH_PAD");
    unsetenv("GAMESCOPE_WAYLAND_DISPLAY");
    unsetenv("SteamGamepadUI");

    /* Desktop / normal session: never forces PAD_KEYBOARD_WITH_PAD */
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env.find("PAD_KEYBOARD_WITH_PAD") == g_set_env.end());
    }

    /* Gaming Mode (Gamescope): enables PAD_KEYBOARD_WITH_PAD=1 when kbm_enabled=true */
    setenv("GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0", 1);
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env["PAD_KEYBOARD_WITH_PAD"] == "1");
    }

    /* Explicit user override PAD_KEYBOARD_WITH_PAD=0 is respected even in Gaming Mode */
    setenv("PAD_KEYBOARD_WITH_PAD", "0", 1);
    {
        g_set_env.clear();
        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        acv::config_apply_env(cfg);
        assert(g_set_env.find("PAD_KEYBOARD_WITH_PAD") == g_set_env.end());
    }

    unsetenv("PAD_KEYBOARD_WITH_PAD");
    unsetenv("GAMESCOPE_WAYLAND_DISPLAY");
    unsetenv("SteamGamepadUI");
    std::printf("  [PASS] test_steam_deck_gaming_mode_env\n");
}

int main()
{
    fs::path tmp = fs::temp_directory_path() / ("acv_cfg_test_" + std::to_string(getpid()));
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    std::printf("Running ACV launcher config unit tests...\n");
    test_validators();
    test_profiles_and_ini_roundtrip(tmp);
    test_steam_deck_gaming_mode_env(tmp);
    test_network_env_preservation(tmp);
    test_4k_filters_and_reticle_config(tmp);
    fs::remove_all(tmp);
    std::printf("ALL ACV CONFIG TESTS PASSED!\n");
    return 0;
}
