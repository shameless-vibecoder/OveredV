#include "acv_config.h"
#include "acv_input.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <locale>
#include <sstream>
#include <system_error>
#include <filesystem>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#else
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

extern "C" void ps3_setenv(const char* name, const char* value);

namespace fs = std::filesystem;

namespace acv {

namespace {

#ifdef _WIN32
std::wstring utf8_to_wide_cfg(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8_cfg(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}
#endif

std::string path_to_u8(const fs::path& p)
{
#ifdef _WIN32
    return wide_to_utf8_cfg(p.native());
#else
    return p.native();
#endif
}

fs::path u8_to_path(const std::string& s)
{
#ifdef _WIN32
    return fs::path(utf8_to_wide_cfg(s));
#else
    return fs::path(s);
#endif
}

bool is_ascii_alpha(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool is_ascii_alnum(unsigned char c)
{
    return is_ascii_alpha(c) || (c >= '0' && c <= '9');
}

std::string to_lower_ascii(const std::string& s)
{
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string trim_ascii(const std::string& s)
{
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}

bool is_reserved_name(const std::string& lower)
{
    if (lower == "default" || lower == "con" || lower == "prn" || lower == "aux" || lower == "nul")
        return true;
    if (lower.size() == 4 && (lower.rfind("com", 0) == 0 || lower.rfind("lpt", 0) == 0) &&
        lower[3] >= '1' && lower[3] <= '9')
        return true;
    return false;
}

std::string format_time(std::time_t t)
{
    if (t <= 0) return "Empty";
    std::tm tm_buf{};
#ifdef _WIN32
    if (localtime_s(&tm_buf, &t) != 0) return "Unknown";
#else
    if (!localtime_r(&t, &tm_buf)) return "Unknown";
#endif
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d",
                  tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                  tm_buf.tm_hour, tm_buf.tm_min);
    return buf;
}

std::time_t file_time_to_time_t(fs::file_time_type ft)
{
    using namespace std::chrono;
    auto sctp = time_point_cast<system_clock::duration>(
        ft - fs::file_time_type::clock::now() + system_clock::now());
    return system_clock::to_time_t(sctp);
}

void inspect_profile_dir(SaveProfileInfo& info)
{
    info.has_save = false;
    info.file_count = 0;
    info.total_bytes = 0;
    info.mtime = 0;
    info.mtime_str = "Empty";

    std::error_code ec;
    const fs::path info_path = u8_to_path(info.path);
    if (!fs::exists(info_path, ec) || !fs::is_directory(info_path, ec)) return;

    fs::recursive_directory_iterator it(
        info_path, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;
    while (!ec && it != end) {
        std::error_code st_ec;
        auto st = it->symlink_status(st_ec);
        if (!st_ec && fs::is_regular_file(st)) {
            info.file_count++;
            auto sz = it->file_size(st_ec);
            if (!st_ec) info.total_bytes += sz;
            auto wt = it->last_write_time(st_ec);
            if (!st_ec) {
                std::time_t mt = file_time_to_time_t(wt);
                if (mt > info.mtime) info.mtime = mt;
            }
            std::string fn = to_lower_ascii(path_to_u8(it->path().filename()));
            if (fn == "gprog.dat" || fn == "param.sfo" || fn.find(".dat") != std::string::npos || sz > 0) {
                info.has_save = true;
            }
        }
        it.increment(ec);
    }
    if (info.has_save) {
        info.mtime_str = format_time(info.mtime);
    }
}

bool is_path_strictly_inside(const fs::path& child, const fs::path& parent)
{
    std::error_code ec;
    fs::path cp = fs::weakly_canonical(child, ec);
    if (ec) return false;
    fs::path pp = fs::weakly_canonical(parent, ec);
    if (ec) return false;
    auto ci = cp.begin();
    auto pi = pp.begin();
    for (; pi != pp.end(); ++pi, ++ci) {
        if (ci == cp.end() || *ci != *pi) return false;
    }
    // Must be strictly inside (at least one component below parent)
    return ci != cp.end();
}

void init_default_servers(LauncherConfig& cfg)
{
    cfg.servers.clear();
    cfg.servers.push_back({
        "Offline (Local Only)",
        NetMode::Offline,
        "",
        0,
        "Single-player, local saves only",
        true
    });
    cfg.servers.push_back({
        "OveredV Online (v.overed.link / Self-Hosted)",
        NetMode::Custom,
        cfg.custom_server_host,
        cfg.custom_server_port,
        "Forced-relay IP-private psnr server (default v.overed.link:36100; edit host below to self-host)",
        true
    });
}

void sync_custom_server_preset(LauncherConfig& cfg)
{
    if (cfg.servers.size() >= 2) {
        cfg.servers[1].host = cfg.custom_server_host;
        cfg.servers[1].port = cfg.custom_server_port;
    }
}

} // namespace

bool validate_profile_name(const std::string& name, std::string* err)
{
    if (name.empty() || name.size() > 32) {
        if (err) *err = "Name must be 1-32 characters";
        return false;
    }
    if (!is_ascii_alnum(static_cast<unsigned char>(name[0]))) {
        if (err) *err = "Name must start with a letter or digit";
        return false;
    }
    for (char c : name) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (!(is_ascii_alnum(uc) || c == '_' || c == '-')) {
            if (err) *err = "Use only letters, digits, '_' or '-'";
            return false;
        }
    }
    if (is_reserved_name(to_lower_ascii(name))) {
        if (err) *err = "Reserved profile name";
        return false;
    }
    return true;
}

bool validate_online_id(const std::string& id, std::string* err)
{
    if (id.size() < 3 || id.size() > 16) {
        if (err) *err = "Online ID must be 3-16 characters";
        return false;
    }
    if (!is_ascii_alpha(static_cast<unsigned char>(id[0]))) {
        if (err) *err = "Online ID must start with a letter";
        return false;
    }
    for (char c : id) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (!(is_ascii_alnum(uc) || c == '_' || c == '-')) {
            if (err) *err = "Online ID allows letters, digits, '_' or '-'";
            return false;
        }
    }
    return true;
}

bool validate_server_host(const std::string& host, std::string* err)
{
    if (host.empty() || host.size() > 128) {
        if (err) *err = "Host must be 1-128 characters";
        return false;
    }
    for (char c : host) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (uc <= 0x20 || uc >= 0x7F || c == '/' || c == '\\' || c == ';' || c == '"' || c == '\'') {
            if (err) *err = "Invalid character in server host";
            return false;
        }
    }
    return true;
}

bool parse_port_strict(const std::string& s, int min_port, int max_port, int& out)
{
    if (s.empty() || s.size() > 5) return false;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    errno = 0;
    char* endp = nullptr;
    long v = std::strtol(s.c_str(), &endp, 10);
    if (errno != 0 || !endp || *endp != '\0') return false;
    if (v < min_port || v > max_port) return false;
    out = static_cast<int>(v);
    return true;
}

const char* rsx_scale_label(int scale)
{
    switch (scale) {
    case 150: return "1080p";
    case 200: return "1440p";
    case 300: return "4K";
    case 100:
    default:  return "720p";
    }
}

const char* rsx_aa_label(int aa)
{
    switch (aa) {
    case 1:  return "FXAA";
    case 2:  return "SMAA";
    default: return "OFF";
    }
}

const char* rsx_outfilter_label(int filter)
{
    switch (filter) {
    case 1:  return "Sharp (Bicubic)";
    case 2:  return "FSR 1.0";
    case 3:  return "CAS Sharpen";
    default: return "Bilinear";
    }
}

const char* rsx_aniso_label(int aniso)
{
    switch (aniso) {
    case 4:  return "4x";
    case 8:  return "8x";
    case 16: return "16x";
    default: return "Auto";
    }
}

const char* reticle_color_label(ReticleColor c)
{
    switch (c) {
    case ReticleColor::Blue:   return "Blue";
    case ReticleColor::Green:  return "Green";
    case ReticleColor::Orange: return "Orange";
    case ReticleColor::White:  return "White";
    case ReticleColor::Cyan:
    default:                   return "Cyan";
    }
}

const char* chase_elasticity_desc(int pct)
{
    if (pct <= 65)  return "Tight";
    if (pct <= 125) return "Balanced";
    return "Elastic";
}

const char* mouse_gamma_desc(int gamma_100)
{
    if (gamma_100 <= 55) return "Snappy";
    if (gamma_100 <= 78) return "Balanced";
    return "Linear";
}

int step_preset_int(int cur, const int* steps, int count, int dir)
{
    if (!steps || count <= 0) return cur;
    if (dir < 0) {
        for (int i = count - 1; i >= 0; --i) {
            if (steps[i] < cur) return steps[i];
        }
        return steps[count - 1];
    }
    for (int i = 0; i < count; ++i) {
        if (steps[i] > cur) return steps[i];
    }
    return steps[0];
}

bool effective_sp_60fps(const LauncherConfig& cfg)
{
    if (!cfg.sp_60fps_test || cfg.online_without_psnr) return false;
    int sidx = cfg.active_server_idx;
    if (sidx < 0 || sidx >= static_cast<int>(cfg.servers.size())) return false;
    return cfg.servers[static_cast<size_t>(sidx)].mode == NetMode::Offline;
}

void config_init(LauncherConfig& cfg, const char* base_savedata_dir)
{
    const char* canonical_base = std::getenv("ACV_DEFAULT_SAVEDATA_ROOT");
    std::string base = (canonical_base && canonical_base[0]) ? canonical_base
                     : (base_savedata_dir && base_savedata_dir[0]) ? base_savedata_dir
                     : "./gamedata/savedata";
    fs::path save_p = u8_to_path(base);
    std::error_code ec;
    save_p = save_p.lexically_normal();
    if (save_p.filename().empty() && save_p.has_parent_path()) {
        save_p = save_p.parent_path();
    }
    fs::path gd_root = save_p.has_parent_path() ? save_p.parent_path() : fs::path("./gamedata");

    cfg.default_savedata_dir = path_to_u8(save_p);
    cfg.gamedata_root = path_to_u8(gd_root);
    cfg.profiles_root = path_to_u8(gd_root / "profiles");
    cfg.ini_path = path_to_u8(gd_root / "acv_launcher.ini");

    // Seed defaults from current env vars so run.sh defaults are respected on first launch.
    if (const char* e = std::getenv("AUDIO_LAG_BLOCKS"); e && *e) {
        int al = std::atoi(e);
        if (al >= 1 && al <= 4) cfg.audio_lag_blocks = al;
    }
    if (const char* e = std::getenv("SPURS_BOOST_MULTI_SPUS"); e && *e) {
        cfg.spurs_boost = std::atoi(e) > 0 ? 4 : 0;
    }

    // Preserve explicit user PAD_KEYS env override (including explicit empty PAD_KEYS=""),
    // while ignoring a launcher-generated PAD_KEYS inherited across in-process re-exec.
    const char* pk = std::getenv("PAD_KEYS");
    const char* pk_owned = std::getenv("ACV_LAUNCHER_PAD_KEYS");
    const bool launcher_owned_pk =
        (pk_owned && std::strcmp(pk_owned, "1") == 0 && pk != nullptr &&
         (std::strcmp(pk, kDefaultPadKeys) == 0 || pk[0] == '\0'));
    if (pk != nullptr && !launcher_owned_pk) {
        cfg.user_pad_keys_override = true;
    }

    init_default_servers(cfg);
    config_load(cfg);

    // Explicit CLI overrides not defaulted by run.sh win over saved INI values.
    if (const char* e = std::getenv("RSX_SCALE"); e && *e) {
        int sc = std::atoi(e);
        if (sc == 100 || sc == 150 || sc == 200 || sc == 300) cfg.rsx_scale = sc;
    }
    if (const char* e = std::getenv("RSX_AA"); e && *e) {
        int aa = std::atoi(e);
        if (aa >= 0 && aa <= 2) cfg.rsx_aa = aa;
    }
    if (const char* e = std::getenv("RSX_OUTFILTER"); e && *e) {
        int f = std::atoi(e);
        if (f >= 0 && f <= 3) cfg.rsx_outfilter = f;
    }
    if (const char* e = std::getenv("RSX_ANISO"); e && *e) {
        int an = std::atoi(e);
        if (an == 0 || an == 4 || an == 8 || an == 16) cfg.rsx_aniso = an;
    }
    if (const char* e = std::getenv("ACV_SP_60FPS"); e && *e) {
        cfg.sp_60fps_test = (std::strcmp(e, "1") == 0 || to_lower_ascii(e) == "true");
    }
    if (const char* e = std::getenv("PS3_NP_ONLINE_ID"); e && *e) {
        if (validate_online_id(e)) cfg.online_id = e;
    }
    if (const char* e = std::getenv("PS3_NET_P2P_PORT"); e && *e) {
        int pv = 0;
        if (parse_port_strict(e, 1024, 65535, pv)) {
            cfg.p2p_port = pv;
        }
    }
    // Preserve --psnr host[:port] or explicit PSNR_SERVER / PS3_NET_ONLINE env overrides.
    const char* env_online = std::getenv("PS3_NET_ONLINE");
    const bool explicit_offline = (env_online && std::strcmp(env_online, "0") == 0);
    const bool explicit_online  = (env_online && *env_online && std::strcmp(env_online, "0") != 0);
    cfg.online_without_psnr = false;
    if (explicit_offline) {
        cfg.active_server_idx = 0;
    } else if (const char* psnr = std::getenv("PSNR_SERVER"); psnr && *psnr) {
        std::string spec(psnr);
        std::string host = spec;
        int port = 36100;
        auto colon = spec.rfind(':');
        if (colon != std::string::npos && spec.find(':') == colon) {
            host = spec.substr(0, colon);
            int pv = 0;
            if (parse_port_strict(spec.substr(colon + 1), 1, 65535, pv)) {
                port = pv;
            }
        }
        if (validate_server_host(host)) {
            cfg.custom_server_host = host;
            cfg.custom_server_port = port;
            cfg.active_server_idx = 1;
        }
    } else if (explicit_online) {
        cfg.online_without_psnr = true;
    }

    sync_custom_server_preset(cfg);
    profiles_refresh(cfg);
}

void profiles_refresh(LauncherConfig& cfg)
{
    cfg.profiles.clear();

    SaveProfileInfo def;
    def.id = "default";
    def.display_name = "Default";
    def.path = cfg.default_savedata_dir;
    def.is_default = true;
    inspect_profile_dir(def);
    cfg.profiles.push_back(std::move(def));

    std::error_code ec;
    const fs::path prof_root = u8_to_path(cfg.profiles_root);
    if (fs::exists(prof_root, ec) && fs::is_directory(prof_root, ec)) {
        std::vector<SaveProfileInfo> custom;
        for (const auto& entry : fs::directory_iterator(prof_root, ec)) {
            if (ec) break;
            std::error_code st_ec;
            auto st = entry.symlink_status(st_ec);
            if (st_ec || !fs::is_directory(st) || fs::is_symlink(st)) continue;
            std::string name = path_to_u8(entry.path().filename());
            if (!validate_profile_name(name)) continue;

            SaveProfileInfo p;
            p.id = name;
            p.display_name = name;
            p.path = path_to_u8(entry.path());
            p.is_default = false;
            inspect_profile_dir(p);
            custom.push_back(std::move(p));
        }
        std::sort(custom.begin(), custom.end(), [](const SaveProfileInfo& a, const SaveProfileInfo& b) {
            return to_lower_ascii(a.id) < to_lower_ascii(b.id);
        });
        for (auto& p : custom) cfg.profiles.push_back(std::move(p));
    }

    // Ensure active_profile exists; fall back to default.
    bool found = false;
    for (const auto& p : cfg.profiles) {
        if (p.id == cfg.active_profile) { found = true; break; }
    }
    if (!found) cfg.active_profile = "default";
}

int active_profile_index(const LauncherConfig& cfg)
{
    for (size_t i = 0; i < cfg.profiles.size(); i++) {
        if (cfg.profiles[i].id == cfg.active_profile) return static_cast<int>(i);
    }
    return cfg.profiles.empty() ? -1 : 0;
}

bool profile_create(LauncherConfig& cfg, const std::string& name, std::string* err)
{
    if (!validate_profile_name(name, err)) return false;

    std::error_code ec;
    fs::create_directories(cfg.profiles_root, ec);
    if (ec) {
        if (err) *err = "Failed to create profiles directory";
        return false;
    }

    fs::path dst = fs::path(cfg.profiles_root) / name;
    if (!is_path_strictly_inside(dst, cfg.profiles_root)) {
        if (err) *err = "Invalid profile path";
        return false;
    }
    if (fs::exists(dst, ec)) {
        if (err) *err = "Profile already exists";
        return false;
    }
    if (!fs::create_directory(dst, ec) || ec) {
        if (err) *err = "Could not create profile directory";
        return false;
    }
    cfg.active_profile = name;
    profiles_refresh(cfg);
    return true;
}

bool profile_clone(LauncherConfig& cfg, const std::string& src_id, const std::string& dst_name,
                   std::string* err)
{
    if (!validate_profile_name(dst_name, err)) return false;

    std::string src_path;
    for (const auto& p : cfg.profiles) {
        if (p.id == src_id) { src_path = p.path; break; }
    }
    if (src_path.empty()) {
        if (err) *err = "Source profile not found";
        return false;
    }

    std::error_code ec;
    fs::create_directories(cfg.profiles_root, ec);
    if (ec) {
        if (err) *err = "Failed to create profiles directory";
        return false;
    }
    fs::path dst = fs::path(cfg.profiles_root) / dst_name;
    if (!is_path_strictly_inside(dst, cfg.profiles_root)) {
        if (err) *err = "Invalid destination path";
        return false;
    }
    if (fs::exists(dst, ec)) {
        if (err) *err = "Target profile already exists";
        return false;
    }
    if (!fs::create_directory(dst, ec) || ec) {
        if (err) *err = "Could not create target directory";
        return false;
    }

    // Safely copy regular files & directories without following symlinks.
    // Any I/O, permission, or directory error rolls back the entire clone so
    // an incomplete profile is never activated.
    auto rollback = [&](const char* msg) -> bool {
        std::error_code rm_ec;
        fs::remove_all(dst, rm_ec);
        if (err) *err = msg;
        return false;
    };

    auto src_st = fs::symlink_status(src_path, ec);
    if (ec) {
        return rollback("Cannot inspect source profile directory");
    }
    if (!fs::exists(src_st)) {
        if (src_id != "default") {
            return rollback("Source profile directory does not exist");
        }
    } else {
        if (fs::is_symlink(src_st) || !fs::is_directory(src_st)) {
            return rollback("Source profile is not a regular directory");
        }
        fs::path src_root(src_path);
        fs::recursive_directory_iterator it(src_root, fs::directory_options::none, ec);
        if (ec) {
            return rollback("Failed reading source profile directory");
        }
        fs::recursive_directory_iterator end;
        while (it != end) {
            std::error_code st_ec;
            auto st = it->symlink_status(st_ec);
            if (st_ec) {
                return rollback("Failed inspecting source profile entry");
            }
            if (!fs::is_symlink(st)) {
                fs::path rel = fs::relative(it->path(), src_root, st_ec);
                if (st_ec || rel.empty()) {
                    return rollback("Failed resolving relative save path");
                }
                fs::path out_p = dst / rel;
                if (!is_path_strictly_inside(out_p, dst)) {
                    return rollback("Refusing to write outside target profile");
                }
                if (fs::is_directory(st)) {
                    fs::create_directories(out_p, st_ec);
                    if (st_ec) return rollback("Failed creating cloned subdirectory");
                } else if (fs::is_regular_file(st)) {
                    fs::create_directories(out_p.parent_path(), st_ec);
                    if (st_ec) return rollback("Failed creating cloned parent directory");
                    fs::copy_file(it->path(), out_p, fs::copy_options::overwrite_existing, st_ec);
                    if (st_ec) return rollback("Failed copying save files");
                }
            }
            it.increment(ec);
            if (ec) {
                return rollback("Failed traversing source profile directory");
            }
        }
    }

    cfg.active_profile = dst_name;
    profiles_refresh(cfg);
    return true;
}

bool profile_delete(LauncherConfig& cfg, const std::string& id, std::string* err)
{
    if (id == "default") {
        if (err) *err = "Default profile cannot be deleted";
        return false;
    }
    if (!validate_profile_name(id, err)) return false;

    fs::path target = fs::path(cfg.profiles_root) / id;
    std::error_code ec;
    auto st = fs::symlink_status(target, ec);
    if (ec || !fs::exists(st)) {
        if (err) *err = "Profile does not exist";
        return false;
    }
    if (fs::is_symlink(st) || !fs::is_directory(st)) {
        if (err) *err = "Refusing to delete non-directory or symlink";
        return false;
    }
    if (!is_path_strictly_inside(target, cfg.profiles_root)) {
        if (err) *err = "Refusing to delete path outside profiles root";
        return false;
    }

    // fs::remove_all does not follow symlinks (removes symlink entries themselves, never targets).
    fs::remove_all(target, ec);
    if (ec) {
        if (err) *err = "Failed to remove profile directory";
        return false;
    }
    if (cfg.active_profile == id) cfg.active_profile = "default";
    profiles_refresh(cfg);
    return true;
}

bool config_load(LauncherConfig& cfg)
{
    std::ifstream in(u8_to_path(cfg.ini_path));
    if (!in.is_open()) return false;

    bool saw_v019_schema = false;
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim_ascii(line);
        if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') continue;
        auto eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim_ascii(t.substr(0, eq));
        std::string val = trim_ascii(t.substr(eq + 1));

        if (key == "active_profile") {
            if (val == "default" || validate_profile_name(val)) cfg.active_profile = val;
        } else if (key == "active_server_idx") {
            int v = std::atoi(val.c_str());
            if (v >= 0 && v < static_cast<int>(cfg.servers.size())) cfg.active_server_idx = v;
        } else if (key == "custom_server_host") {
            if (validate_server_host(val)) cfg.custom_server_host = val;
        } else if (key == "custom_server_port") {
            int p = 0;
            if (parse_port_strict(val, 1, 65535, p)) cfg.custom_server_port = p;
        } else if (key == "p2p_port") {
            int p = 0;
            if (parse_port_strict(val, 1024, 65535, p)) cfg.p2p_port = p;
        } else if (key == "online_id") {
            if (validate_online_id(val)) cfg.online_id = val;
        } else if (key == "rsx_scale") {
            int s = std::atoi(val.c_str());
            if (s == 100 || s == 150 || s == 200 || s == 300) cfg.rsx_scale = s;
        } else if (key == "rsx_aa") {
            int aa = std::atoi(val.c_str());
            if (aa >= 0 && aa <= 2) cfg.rsx_aa = aa;
        } else if (key == "rsx_outfilter") {
            int f = std::atoi(val.c_str());
            if (f >= 0 && f <= 3) cfg.rsx_outfilter = f;
        } else if (key == "rsx_aniso") {
            int an = std::atoi(val.c_str());
            if (an == 0 || an == 4 || an == 8 || an == 16) cfg.rsx_aniso = an;
        } else if (key == "borderless") {
            cfg.borderless = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "sp_60fps_test") {
            cfg.sp_60fps_test = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "audio_lag_blocks") {
            int a = std::atoi(val.c_str());
            if (a >= 1 && a <= 4) cfg.audio_lag_blocks = a;
        } else if (key == "spurs_boost") {
            int b = std::atoi(val.c_str());
            cfg.spurs_boost = (b > 0) ? 4 : 0;
        } else if (key == "skip_menu_on_boot") {
            cfg.skip_menu_on_boot = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "skip_boot_nags") {
            saw_v019_schema = true;
            cfg.skip_boot_nags = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "check_updates") {
            saw_v019_schema = true;
            cfg.check_updates = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "scan_tint") {
            std::string lv = to_lower_ascii(val);
            if (lv == "subtle" || lv == "1") cfg.scan_tint = 1;
            else if (lv == "clean" || lv == "2") cfg.scan_tint = 2;
            else cfg.scan_tint = 0;
        } else if (key == "screen_distortion") {
            std::string lv = to_lower_ascii(val);
            if (lv == "reduced" || lv == "1") cfg.screen_distortion = 1;
            else if (lv == "off" || lv == "2") cfg.screen_distortion = 2;
            else cfg.screen_distortion = 0;
        } else if (key == "discord_rpc") {
            saw_v019_schema = true;
            cfg.discord_rpc = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "share_map_region") {
            saw_v019_schema = true;
            cfg.share_map_region = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "kbm_enabled") {
            cfg.kbm_enabled = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "mouse_look") {
            cfg.mouse_look = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "mouse_aim_mode") {
            std::string lv = to_lower_ascii(val);
            if (lv == "direct" || lv == "1") cfg.mouse_aim_mode = MouseAimMode::DirectStick;
            else cfg.mouse_aim_mode = MouseAimMode::ChaseReticle;
        } else if (key == "reticle_color") {
            std::string lv = to_lower_ascii(val);
            if (lv == "blue" || lv == "1") cfg.reticle_color = ReticleColor::Blue;
            else if (lv == "green" || lv == "2") cfg.reticle_color = ReticleColor::Green;
            else if (lv == "orange" || lv == "3") cfg.reticle_color = ReticleColor::Orange;
            else if (lv == "white" || lv == "4") cfg.reticle_color = ReticleColor::White;
            else cfg.reticle_color = ReticleColor::Cyan;
        } else if (key == "reticle_opacity") {
            int ro = std::atoi(val.c_str());
            if (ro >= 25 && ro <= 100) cfg.reticle_opacity = ro;
        } else if (key == "chase_elasticity") {
            int ce = std::atoi(val.c_str());
            if (ce >= 25 && ce <= 200) cfg.chase_elasticity = ce;
        } else if (key == "mouse_deadzone") {
            int dz = std::atoi(val.c_str());
            if (dz >= 15 && dz <= 45) cfg.mouse_deadzone = dz;
        } else if (key == "mouse_gamma") {
            int mg = std::atoi(val.c_str());
            if (mg >= 40 && mg <= 100) cfg.mouse_gamma = mg;
        } else if (key == "button_glyphs") {
            std::string lv = to_lower_ascii(val);
            if (lv == "kbm" || lv == "kb" || lv == "1") cfg.button_glyphs = ButtonGlyphMode::Kbm;
            else if (lv == "ps3" || lv == "ps" || lv == "playstation" || lv == "pad" || lv == "2") cfg.button_glyphs = ButtonGlyphMode::PlayStation;
            else if (lv == "xbox360" || lv == "xbox" || lv == "360" || lv == "3") cfg.button_glyphs = ButtonGlyphMode::Xbox360;
            else if (lv == "steamdeck" || lv == "deck" || lv == "steam" || lv == "4") cfg.button_glyphs = ButtonGlyphMode::SteamDeck;
            else cfg.button_glyphs = ButtonGlyphMode::Auto;
        } else if (key == "mouse_menus") {
            cfg.mouse_menus = (val == "1" || to_lower_ascii(val) == "true");
        } else if (key == "mouse_sensitivity") {
            int ms = std::atoi(val.c_str());
            if (ms >= 25 && ms <= 300) cfg.mouse_sensitivity = ms;
        } else if (key == "mouse_y_scale") {
            int mys = std::atoi(val.c_str());
            if (mys >= 50 && mys <= 200) cfg.mouse_y_scale = mys;
        } else if (key == "mouse_invert_y") {
            cfg.mouse_invert_y = (val == "1" || to_lower_ascii(val) == "true");
        }
    }
    // Migrate untouched v0.1.8 default (127.0.0.1 while Offline) to v.overed.link.
    if (!saw_v019_schema && cfg.active_server_idx == 0 && cfg.custom_server_host == "127.0.0.1") {
        cfg.custom_server_host = "v.overed.link";
    }
    sync_custom_server_preset(cfg);
    return true;
}

bool config_save(const LauncherConfig& cfg, std::string* err)
{
    std::error_code ec;
    fs::path p = u8_to_path(cfg.ini_path);
    if (p.has_parent_path()) {
        fs::create_directories(p.parent_path(), ec);
    }

    std::ostringstream oss;
    oss.imbue(std::locale::classic());
    oss << "# Armored Core V (ps3recomp) launcher configuration\n";
    oss << "[launcher]\n";
    oss << "active_profile=" << cfg.active_profile << "\n";
    oss << "active_server_idx=" << cfg.active_server_idx << "\n";
    oss << "custom_server_host=" << cfg.custom_server_host << "\n";
    oss << "custom_server_port=" << cfg.custom_server_port << "\n";
    oss << "p2p_port=" << cfg.p2p_port << "\n";
    oss << "online_id=" << cfg.online_id << "\n";
    oss << "rsx_scale=" << cfg.rsx_scale << "\n";
    oss << "rsx_aa=" << cfg.rsx_aa << "\n";
    oss << "rsx_outfilter=" << cfg.rsx_outfilter << "\n";
    oss << "rsx_aniso=" << cfg.rsx_aniso << "\n";
    oss << "borderless=" << (cfg.borderless ? 1 : 0) << "\n";
    oss << "sp_60fps_test=" << (cfg.sp_60fps_test ? 1 : 0) << "\n";
    oss << "audio_lag_blocks=" << cfg.audio_lag_blocks << "\n";
    oss << "spurs_boost=" << cfg.spurs_boost << "\n";
    oss << "skip_menu_on_boot=" << (cfg.skip_menu_on_boot ? 1 : 0) << "\n";
    oss << "skip_boot_nags=" << (cfg.skip_boot_nags ? 1 : 0) << "\n";
    oss << "check_updates=" << (cfg.check_updates ? 1 : 0) << "\n";
    const char* st_str = cfg.scan_tint == 1 ? "subtle" : (cfg.scan_tint == 2 ? "clean" : "vanilla");
    const char* sd_str = cfg.screen_distortion == 1 ? "reduced" : (cfg.screen_distortion == 2 ? "off" : "vanilla");
    oss << "scan_tint=" << st_str << "\n";
    oss << "screen_distortion=" << sd_str << "\n";
    oss << "discord_rpc=" << (cfg.discord_rpc ? 1 : 0) << "\n";
    oss << "share_map_region=" << (cfg.share_map_region ? 1 : 0) << "\n";
    oss << "kbm_enabled=" << (cfg.kbm_enabled ? 1 : 0) << "\n";
    oss << "mouse_look=" << (cfg.mouse_look ? 1 : 0) << "\n";
    oss << "mouse_aim_mode=" << (cfg.mouse_aim_mode == MouseAimMode::DirectStick ? "direct" : "chase") << "\n";
    const char* rcol_str = "cyan";
    if (cfg.reticle_color == ReticleColor::Blue) rcol_str = "blue";
    else if (cfg.reticle_color == ReticleColor::Green) rcol_str = "green";
    else if (cfg.reticle_color == ReticleColor::Orange) rcol_str = "orange";
    else if (cfg.reticle_color == ReticleColor::White) rcol_str = "white";
    oss << "reticle_color=" << rcol_str << "\n";
    oss << "reticle_opacity=" << cfg.reticle_opacity << "\n";
    oss << "chase_elasticity=" << cfg.chase_elasticity << "\n";
    oss << "mouse_deadzone=" << cfg.mouse_deadzone << "\n";
    oss << "mouse_gamma=" << cfg.mouse_gamma << "\n";
    const char* glyph_str = "auto";
    if (cfg.button_glyphs == ButtonGlyphMode::Kbm) glyph_str = "kbm";
    else if (cfg.button_glyphs == ButtonGlyphMode::PlayStation) glyph_str = "ps3";
    else if (cfg.button_glyphs == ButtonGlyphMode::Xbox360) glyph_str = "xbox360";
    else if (cfg.button_glyphs == ButtonGlyphMode::SteamDeck) glyph_str = "steamdeck";
    oss << "button_glyphs=" << glyph_str << "\n";
    oss << "mouse_menus=" << (cfg.mouse_menus ? 1 : 0) << "\n";
    oss << "mouse_sensitivity=" << cfg.mouse_sensitivity << "\n";
    oss << "mouse_y_scale=" << cfg.mouse_y_scale << "\n";
    oss << "mouse_invert_y=" << (cfg.mouse_invert_y ? 1 : 0) << "\n";
    const std::string data = oss.str();

    static std::atomic<uint64_t> s_tmp_seq{0};
    std::string tmp_path;

#ifndef _WIN32
    const unsigned long pid = static_cast<unsigned long>(getpid());
    int fd = -1;
    for (int attempt = 0; attempt < 32; attempt++) {
        uint64_t seq = s_tmp_seq.fetch_add(1, std::memory_order_relaxed);
        tmp_path = cfg.ini_path + "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
        fd = open(tmp_path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) break;
    }
    if (fd < 0) {
        if (err) *err = "Cannot create temporary launcher config";
        return false;
    }
    size_t written = 0;
    while (written < data.size()) {
        ssize_t n = write(fd, data.data() + written, data.size() - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp_path.c_str());
            if (err) *err = "Failed writing launcher config";
            return false;
        }
        written += static_cast<size_t>(n);
    }
    if (fsync(fd) != 0 || close(fd) != 0) {
        unlink(tmp_path.c_str());
        if (err) *err = "Failed syncing launcher config";
        return false;
    }
    if (rename(tmp_path.c_str(), cfg.ini_path.c_str()) != 0) {
        unlink(tmp_path.c_str());
        if (err) *err = "Failed committing launcher config";
        return false;
    }
#else
    const unsigned long pid = static_cast<unsigned long>(GetCurrentProcessId());
    const std::wstring ini_w = utf8_to_wide_cfg(cfg.ini_path);
    std::wstring tmp_w;
    HANDLE h = INVALID_HANDLE_VALUE;
    for (int attempt = 0; attempt < 32; attempt++) {
        uint64_t seq = s_tmp_seq.fetch_add(1, std::memory_order_relaxed);
        tmp_path = cfg.ini_path + "." + std::to_string(pid) + "." + std::to_string(seq) + ".tmp";
        tmp_w = utf8_to_wide_cfg(tmp_path);
        h = CreateFileW(tmp_w.c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_FILE_EXISTS) break;
    }
    if (h == INVALID_HANDLE_VALUE) {
        if (err) *err = "Cannot create temporary launcher config";
        return false;
    }
    DWORD written = 0;
    BOOL ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, NULL) &&
              written == static_cast<DWORD>(data.size()) &&
              FlushFileBuffers(h);
    CloseHandle(h);
    BOOL moved = FALSE;
    if (ok) {
        for (int r = 0; r < 10; ++r) {
            if (MoveFileExW(tmp_w.c_str(), ini_w.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                moved = TRUE;
                break;
            }
            const DWORD le = GetLastError();
            if (le != ERROR_ACCESS_DENIED && le != ERROR_SHARING_VIOLATION) break;
            Sleep(30u * static_cast<DWORD>(r + 1));
        }
    }
    if (!ok || !moved) {
        DeleteFileW(tmp_w.c_str());
        if (err) *err = ok ? "Failed committing launcher config" : "Failed writing launcher config";
        return false;
    }
#endif
    return true;
}

void config_apply_env(const LauncherConfig& cfg)
{
    if (!cfg.default_savedata_dir.empty()) {
        ps3_setenv("ACV_DEFAULT_SAVEDATA_ROOT", cfg.default_savedata_dir.c_str());
    }
    int pidx = active_profile_index(cfg);
    if (pidx >= 0 && pidx < static_cast<int>(cfg.profiles.size())) {
        const auto& prof = cfg.profiles[static_cast<size_t>(pidx)];
        std::error_code ec;
        fs::create_directories(prof.path, ec);
        ps3_setenv("PS3_SAVEDATA_ROOT", prof.path.c_str());
        ps3_setenv("ACV_PROFILE", prof.id.c_str());
    }

    int sidx = cfg.active_server_idx;
    if (sidx < 0 || sidx >= static_cast<int>(cfg.servers.size())) sidx = 0;
    const auto& srv = cfg.servers[static_cast<size_t>(sidx)];
    if (srv.mode == NetMode::Offline) {
        if (cfg.online_without_psnr) {
            ps3_setenv("ACV_NET_MODE", "online");
            ps3_setenv("ACV_SERVER_HOST", "");
            ps3_setenv("ACV_SERVER_PORT", "0");
            ps3_setenv("PS3_NET_ONLINE", "1");
        } else {
            ps3_setenv("ACV_NET_MODE", "offline");
            ps3_setenv("ACV_SERVER_HOST", "");
            ps3_setenv("ACV_SERVER_PORT", "0");
            ps3_setenv("PS3_NET_ONLINE", "0");
            ps3_setenv("PSNR_SERVER", "");
        }
    } else {
        ps3_setenv("ACV_NET_MODE", "custom");
        ps3_setenv("ACV_SERVER_HOST", cfg.custom_server_host.c_str());
        char pbuf[16];
        std::snprintf(pbuf, sizeof(pbuf), "%d", cfg.custom_server_port);
        ps3_setenv("ACV_SERVER_PORT", pbuf);
        std::string endpoint = cfg.custom_server_host + ":" + std::string(pbuf);
        ps3_setenv("PSNR_SERVER", endpoint.c_str());
        ps3_setenv("PS3_NET_ONLINE", "1");
    }
    if (srv.mode != NetMode::Offline || cfg.online_without_psnr) {
        int p2p = (cfg.p2p_port >= 1024 && cfg.p2p_port <= 65535) ? cfg.p2p_port : 3658;
        char p2p_buf[16];
        std::snprintf(p2p_buf, sizeof(p2p_buf), "%d", p2p);
        ps3_setenv("PS3_NET_P2P_PORT", p2p_buf);
    }
    if (validate_online_id(cfg.online_id)) {
        // Offline with default "PS3Player": keep PS3_NP_ONLINE_ID unset so open_psid stays fixed zero
        // (matching ps3recomp/docs/ONLINE.md while sceNp still reports "PS3Player").
        if (srv.mode != NetMode::Offline || cfg.online_without_psnr || cfg.online_id != "PS3Player") {
            ps3_setenv("PS3_NP_ONLINE_ID", cfg.online_id.c_str());
        } else {
            ps3_setenv("PS3_NP_ONLINE_ID", "");
        }
    }

    char num[16];
    std::snprintf(num, sizeof(num), "%d", cfg.rsx_scale);
    ps3_setenv("RSX_SCALE", num);

    std::snprintf(num, sizeof(num), "%d", cfg.rsx_aa);
    ps3_setenv("RSX_AA", num);

    std::snprintf(num, sizeof(num), "%d", cfg.rsx_outfilter);
    ps3_setenv("RSX_OUTFILTER", num);

    std::snprintf(num, sizeof(num), "%d", cfg.rsx_aniso);
    ps3_setenv("RSX_ANISO", num);

    ps3_setenv("ACV_SP_60FPS", effective_sp_60fps(cfg) ? "1" : "0");

    std::snprintf(num, sizeof(num), "%d", cfg.audio_lag_blocks);
    ps3_setenv("AUDIO_LAG_BLOCKS", num);

    std::snprintf(num, sizeof(num), "%d", cfg.spurs_boost);
    ps3_setenv("SPURS_BOOST_MULTI_SPUS", num);

    // Ensure SPU-owned completion flags are never synthetically poked by SPURS round-notify
    // even when OveredV is launched directly without run.sh (01D7AA00 is FMOD's SPU->PPU
    // MP3 stream-decode flag; synthetic round-notify at 187.5 Hz causes choppy ~3-4x BGM).
    // Only apply default when unset so an explicit SPURS_ROUND_NOTIFY_SKIP="" override is respected.
    if (std::getenv("SPURS_ROUND_NOTIFY_SKIP") == nullptr) {
        ps3_setenv("SPURS_ROUND_NOTIFY_SKIP", "40459180,01D7A980,01D7AA00");
    }

    if (!cfg.user_pad_keys_override) {
        ps3_setenv("PAD_KEYS", cfg.kbm_enabled ? kDefaultPadKeys : "");
        ps3_setenv("ACV_LAUNCHER_PAD_KEYS", "1");
    }

    // In Steam Deck Gaming Mode (Gamescope / SteamGamepadUI), Steam's Desktop Layout
    // lizard-mode (which double-fires gamepad buttons as Esc/LMB/RMB) is inactive, so
    // enable PAD_KEYBOARD_WITH_PAD=1 by default when KB+M is enabled unless overridden.
    if (cfg.kbm_enabled && std::getenv("PAD_KEYBOARD_WITH_PAD") == nullptr) {
        const char* gs = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
        const char* sgui = std::getenv("SteamGamepadUI");
        if ((gs && *gs) || (sgui && std::strcmp(sgui, "1") == 0)) {
            ps3_setenv("PAD_KEYBOARD_WITH_PAD", "1");
        }
    }
}

bool should_skip_boot_menu(const LauncherConfig& cfg)
{
    if (const char* e = std::getenv("ACV_SKIP_MENU"); e && *e) {
        if (std::strcmp(e, "0") == 0) return false;
        return true;
    }
    if (const char* pad = std::getenv("PAD_FILE"); pad && *pad) {
        return true;
    }
    if (const char* ap = std::getenv("ACV_AUTOPAD"); ap && std::strcmp(ap, "1") == 0) {
        return true;
    }
    return cfg.skip_menu_on_boot;
}

} // namespace acv
