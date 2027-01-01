/*
 * OveredV — Zero-SDL2 Top-Level Bootstrapper, Transactional Self-Updater & CLI Maintenance Entry.
 *
 * All graphical first-run setup & local recompilation lives inside the unified D3D12
 * Overed Hub (port/acv_menu.cpp InlineSetup, supporting both Armored Core V and Verdict Day).
 *
 * Roles of this lightweight executable:
 *   - Windows (`OveredV.exe` beside `bin\OveredV-Host.exe`): applies pending transactional
 *     self-updates / rollbacks while `OveredV-Host.exe` and its DLLs are unmapped, handles
 *     `--uninstall` / `--rollback`, and launches `bin\OveredV-Host.exe` into the Overed Hub.
 *   - Linux (`overedv-setup` developer/CLI forwarder): handles `--uninstall` / `--rollback`
 *     or `execv`s sibling `OveredV` into the unified Overed Hub (`InlineSetup` on `--setup`).
 *     (Packaged `OveredV-x86_64.AppImage` ships `usr/bin/OveredV` as a single executable.)
 */
#ifdef _WIN32
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#endif

#include "acv_config.h"
#include "acv_maintenance.h"
#include "acv_setup_engine.h"
#include "acv_update_archive.h"
#include "overedv_version.h"

#include <algorithm>
#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace acv::setup;

#ifdef _WIN32
std::string win_exe_dir()
{
    std::vector<wchar_t> buf(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    if (n == 0) return ".";
    std::filesystem::path p(std::wstring(buf.data(), n));
    return wide_to_utf8(p.parent_path().wstring());
}

std::map<std::string, std::string> parse_acv_env_win(const std::filesystem::path& env_path)
{
    std::map<std::string, std::string> out;
    std::ifstream f(env_path);
    if (!f) return out;
    std::string raw;
    while (std::getline(f, raw)) {
        while (!raw.empty() && (raw.back() == '\r' || raw.back() == '\n')) raw.pop_back();
        size_t s = raw.find_first_not_of(" \t");
        if (s == std::string::npos || raw[s] == '#') continue;
        std::string line = raw.substr(s);
        if (line.rfind("export ", 0) == 0) line = line.substr(7);
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq);
        std::string v = line.substr(eq + 1);
        while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
        size_t vs = v.find_first_not_of(" \t");
        if (vs != std::string::npos) v = v.substr(vs);
        if (v.size() >= 2 && v.front() == '\'' && v.back() == '\'') {
            v = v.substr(1, v.size() - 2);
            size_t pos = 0;
            while ((pos = v.find("'\"'\"'", pos)) != std::string::npos) {
                v.replace(pos, 5, "'");
                pos += 1;
            }
        } else if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
            v = v.substr(1, v.size() - 2);
        }
        if (!k.empty()) out[k] = v;
    }
    return out;
}

bool win_game_ready(const std::filesystem::path& data_dir,
                    std::map<std::string, std::string>& env_out,
                    bool is_acvd = false)
{
    namespace fs = std::filesystem;
    const fs::path title_dir = is_acvd ? (data_dir / "acvd") : data_dir;
    const fs::path gd = title_dir / "gamedata";
    const char* env_name = is_acvd ? "acvd_paths.env" : "acv_paths.env";
    const char* mod_name = is_acvd ? "overedvd_game.dll" : "overedv_game.dll";
    const char* exp_tid  = is_acvd ? "BLUS31194" : "BLUS30516";
    env_out = parse_acv_env_win(gd / env_name);
    std::error_code ec;
    auto pick = [&](const char* key, const fs::path& fallback) -> std::string {
        auto it = env_out.find(key);
        if (it != env_out.end() && !it->second.empty() &&
            fs::is_regular_file(utf8_to_wide(it->second), ec)) {
            return it->second;
        }
        return wide_to_utf8(fallback.wstring());
    };
    std::string mod   = pick("PS3_GAME_MODULE", title_dir / mod_name);
    std::string eboot = pick("ACV_EBOOT", title_dir / "work" / "game" / "EBOOT.elf");
    std::string sre   = pick("PS3_LIBSRE_IMAGE", title_dir / "work" / "libsre" / "libsre_image.bin");
    std::string jq    = pick("PS3_LIBSPURS_JQ_IMAGE", title_dir / "work" / "libspurs_jq" / "libspurs_jq_image.bin");
    std::string vfs   = env_out.count("PS3_VFS_ROOT") ? env_out["PS3_VFS_ROOT"] : "";
    if ((vfs.empty() || !fs::is_directory(fs::path(utf8_to_wide(vfs)) / "PS3_GAME", ec)) &&
        fs::is_directory(gd / "PS3_GAME", ec)) {
        vfs = wide_to_utf8(gd.wstring());
    }
    if (!fs::is_regular_file(utf8_to_wide(mod), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(eboot), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(sre), ec)) return false;
    if (!fs::is_regular_file(utf8_to_wide(jq), ec)) return false;
    if (vfs.empty() || !fs::is_directory(fs::path(utf8_to_wide(vfs)) / "PS3_GAME", ec)) return false;
    const fs::path mf_path = fs::path(utf8_to_wide(mod)).parent_path() / "build_manifest.json";
    if (fs::is_regular_file(mf_path, ec)) {
        std::ifstream mf_in(mf_path, std::ios::binary);
        if (!mf_in) return false;
        std::string mf_txt((std::istreambuf_iterator<char>(mf_in)), std::istreambuf_iterator<char>());
        constexpr int kExpectedSplitAbi  = 4;
        constexpr int kExpectedSpuSchema = 6;
        if (static_cast<int>(json_get_number(mf_txt, "abi", 0.0)) != kExpectedSplitAbi ||
            static_cast<int>(json_get_number(mf_txt, "spu_schema", 0.0)) != kExpectedSpuSchema) {
            return false;
        }
        const std::string mf_tid = json_get_string(mf_txt, "title_id");
        if (!mf_tid.empty() && mf_tid != exp_tid) {
            return false;
        }
    }
    env_out["PS3_GAME_MODULE"] = mod;
    env_out["ACV_EBOOT"] = eboot;
    env_out["PS3_LIBSRE_IMAGE"] = sre;
    env_out["PS3_LIBSPURS_JQ_IMAGE"] = jq;
    env_out["PS3_VFS_ROOT"] = vfs;
    if (is_acvd) {
        env_out["OVERED_TITLE"] = "acvd";
        env_out["PS3_HDD0_ROOT"] = wide_to_utf8((gd / "dev_hdd0").wstring());
        env_out["PS3_HDD1_ROOT"] = wide_to_utf8((gd / "dev_hdd1").wstring());
        env_out["PS3_SAVEDATA_ROOT"] = wide_to_utf8((gd / "savedata").wstring());
        env_out["PS3_SHADER_CACHE"] = wide_to_utf8((title_dir / "shader_cache").wstring());
        env_out["SPURS_ROUND_NOTIFY_SKIP"] = "48859180,01E28F80,01E29000,01E29080";
        env_out["PS3_TITLE"] = "OveredV - Armored Core: Verdict Day [ALPHA]";
    }
    return true;
}

enum class WinUpdateResult { NoOp, Applied, FailedPreserved, FailedCorrupt };

static bool is_name_surrogate_reparse(const std::filesystem::path &p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_REPARSE_POINT))
        return false;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(p.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE)
        return true;
    FindClose(h);
    return (fd.dwReserved0 & 0x20000000u) != 0 ||
           fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK ||
           fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;
}

WinUpdateResult win_apply_pending_update(const std::filesystem::path &data_dir, const std::filesystem::path &exe_dir)
{
    namespace fs = std::filesystem;
    const fs::path stage = data_dir / L"update_stage", pending = stage / L"update.pending";
    const fs::path backup = exe_dir / L"OveredV.update.rollback";
    const fs::path old_exe = exe_dir / L"OveredV.exe.old";
    auto safe_ancestors = [&](fs::path p)
    {
        while (!p.empty() && p != p.root_path())
        {
            if (is_name_surrogate_reparse(p))
                return false;
            const auto parent = p.parent_path();
            if (parent == p)
                break;
            p = parent;
        }
        return true;
    };
    std::error_code ec;
    auto cleanup_committed_backup = [&]() {
        std::error_code cleanup_ec;
        if (!fs::is_regular_file(backup / L"update.applied", cleanup_ec) ||
            is_name_surrogate_reparse(backup / L"update.applied"))
            return;
        bool complete = true;
        for (fs::directory_iterator it(backup, cleanup_ec), end; !cleanup_ec && it != end; it.increment(cleanup_ec)) {
            if (it->path().filename() == L"update.applied") continue;
            std::error_code remove_ec;
            fs::remove_all(it->path(), remove_ec);
            if (remove_ec) complete = false;
        }
        if (complete && !cleanup_ec) {
            fs::remove(backup / L"update.applied", cleanup_ec);
            if (!cleanup_ec) fs::remove(backup, cleanup_ec);
        }
    };
    if (!is_name_surrogate_reparse(backup) && fs::is_directory(backup, ec) &&
        !fs::exists(backup / L"update.applied", ec))
    {
        bool heal_ok = true;
        std::error_code rec_ec;
        for (fs::recursive_directory_iterator it(backup, rec_ec), end; !rec_ec && it != end; it.increment(rec_ec)) {
            std::error_code item_ec;
            if (it->is_regular_file(item_ec) && !item_ec) {
                const fs::path rel = it->path().lexically_relative(backup);
                const fs::path dst = exe_dir / rel;
                fs::create_directories(dst.parent_path(), item_ec);
                item_ec.clear();
                if (fs::exists(dst, item_ec)) {
                    item_ec.clear();
                    fs::remove(dst, item_ec);
                }
                item_ec.clear();
                fs::rename(it->path(), dst, item_ec);
                if (item_ec) heal_ok = false;
            }
        }
        if (rec_ec) heal_ok = false;
        std::error_code exe_ec;
        if (!is_name_surrogate_reparse(old_exe) && fs::is_regular_file(old_exe, exe_ec) &&
            !fs::exists(exe_dir / L"OveredV.exe", exe_ec))
        {
            exe_ec.clear();
            fs::rename(old_exe, exe_dir / L"OveredV.exe", exe_ec);
            if (exe_ec) heal_ok = false;
        }
        if (heal_ok) {
            std::error_code rm_ec;
            fs::remove_all(backup, rm_ec);
        }
    }
    cleanup_committed_backup();
    if (!is_name_surrogate_reparse(old_exe) &&
        (!fs::exists(backup, ec) || fs::exists(backup / L"update.applied", ec)))
        fs::remove(old_exe, ec);
    const fs::path old_sdl = exe_dir / L"SDL2.dll.old";
    if (!is_name_surrogate_reparse(old_sdl) &&
        (!fs::exists(backup, ec) || fs::exists(backup / L"update.applied", ec)))
        fs::remove(old_sdl, ec);

    ec.clear();
    if (!fs::exists(pending, ec))
        return WinUpdateResult::NoOp;

    if (!safe_ancestors(stage) || !safe_ancestors(exe_dir) || !safe_ancestors(backup))
    {
        fs::remove(pending, ec);
        MessageBoxW(nullptr,
                    L"Update skipped: a directory in the install or data path is a symlink or junction. Existing binaries were preserved.",
                    L"OveredV Update", MB_OK | MB_ICONWARNING);
        return WinUpdateResult::FailedPreserved;
    }
    bool rollback_ok = true, own_backup = false;
    std::vector<fs::path> installed, backed;
    const fs::path unpacked = stage / L"unpacked";
    auto fail = [&](const wchar_t *why) -> WinUpdateResult
    {
        for (auto it = installed.rbegin(); it != installed.rend(); ++it)
        {
            ec.clear();
            fs::remove(exe_dir / *it, ec);
            if (ec) rollback_ok = false;
        }
        for (auto it = backed.rbegin(); it != backed.rend(); ++it)
        {
            ec.clear();
            const fs::path from = _wcsicmp(it->c_str(), L"OveredV.exe") == 0 ? old_exe : backup / *it;
            fs::rename(from, exe_dir / *it, ec);
            if (ec) rollback_ok = false;
        }
        ec.clear();
        fs::remove(pending, ec);
        if (rollback_ok)
        {
            ec.clear();
            fs::remove_all(stage, ec);
            if (own_backup) { ec.clear(); fs::remove_all(backup, ec); }
        }
        std::wstring msg = why;
        msg += rollback_ok ? L"\n\nExisting binaries were preserved. Download the release again."
                           : L"\n\nRollback was incomplete. Recovery files remain beside the installation in "
                             L"OveredV.update.rollback and OveredV.exe.old.";
        MessageBoxW(nullptr, msg.c_str(), L"OveredV Update Failed", MB_OK | MB_ICONERROR);
        return rollback_ok ? WinUpdateResult::FailedPreserved : WinUpdateResult::FailedCorrupt;
    };
    try
    {
        if (is_name_surrogate_reparse(pending) || !fs::is_regular_file(fs::symlink_status(pending)) ||
            fs::file_size(pending) > 1024)
            return fail(L"Invalid update.pending metadata.");
        std::map<std::string, std::string> fields;
        bool reached_eof = false;
        {
            std::ifstream f(pending, std::ios::binary);
            std::string line;
            while (std::getline(f, line))
            {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                const size_t eq = line.find('=');
                if (eq == std::string::npos || !fields.emplace(line.substr(0, eq), line.substr(eq + 1)).second)
                {
                    f.close();
                    return fail(L"Malformed update metadata.");
                }
            }
            reached_eof = f.eof();
        }
        const std::string sha = fields["sha256"];
        if (!reached_eof || fields.size() != 3 || fields["tag"].empty() || fields["zip"] != "OveredV-win64.zip" ||
            sha.size() != 64 ||
            !std::all_of(sha.begin(), sha.end(),
                         [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
            return fail(L"Invalid update tag, checksum, or ZIP name.");
        const fs::path zip = stage / L"OveredV-win64.zip";
        if (is_name_surrogate_reparse(zip) || !fs::is_regular_file(fs::symlink_status(zip)))
            return fail(L"Update ZIP is not a regular file.");
        uint64_t size = 0;
        std::string actual;
        if (!SetupApp::sha256_file_info(zip, size, actual) || actual != sha)
            return fail(L"Update ZIP SHA-256 verification failed.");
        if (!acv::update_archive_preflight(path_u8(zip)))
            return fail(L"Update ZIP contains unsafe or unsupported archive entries.");
        if (fs::exists(unpacked, ec)) {
            if (is_name_surrogate_reparse(unpacked))
                return fail(L"Update extraction directory is a reparse point.");
            fs::remove_all(unpacked, ec);
        }
        if (fs::exists(backup, ec))
            return fail(L"Stale rollback directory could not be cleared.");
        fs::create_directory(unpacked);
        auto win_sys32_tool = [](const wchar_t *name)
        {
            wchar_t system[MAX_PATH];
            const UINT n = GetSystemDirectoryW(system, MAX_PATH);
            return n && n < MAX_PATH ? fs::path(system) / name : fs::path();
        };
        auto run_extract_tool = [&](const fs::path &exe, const std::wstring &cmdline) -> DWORD
        {
            std::vector<wchar_t> args(cmdline.begin(), cmdline.end());
            args.push_back(0);
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                                nullptr, nullptr, &si, &pi))
                return static_cast<DWORD>(-1);
            const DWORD waited = WaitForSingleObject(pi.hProcess, 60000);
            DWORD rc = 1;
            if (waited == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &rc);
            else { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 5000); }
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return rc;
        };
        auto ps_single_quote = [](const std::wstring &s) -> std::wstring
        {
            std::wstring out = L"'";
            for (wchar_t c : s) {
                if (c == L'\'' || c == 0x2018 || c == 0x2019 || c == 0x201A || c == 0x201B) {
                    out.push_back(c); out.push_back(c);
                } else { out.push_back(c); }
            }
            out.push_back(L'\'');
            return out;
        };
        std::string inproc_err;
        DWORD result = acv::update_archive_extract_verified(zip, unpacked, &inproc_err)
                           ? 0u : static_cast<DWORD>(-1);
        if (result == static_cast<DWORD>(-1)) {
            fs::remove_all(unpacked, ec); ec.clear(); fs::create_directory(unpacked);
            const fs::path tar = win_sys32_tool(L"tar.exe");
            if (!tar.empty() && fs::is_regular_file(tar, ec)) {
                const std::wstring cmd = quote_win_arg_w(tar.wstring()) + L" -xf " +
                                         quote_win_arg_w(zip.wstring()) + L" -C " +
                                         quote_win_arg_w(unpacked.wstring());
                result = run_extract_tool(tar, cmd);
            }
        }
        if (result == static_cast<DWORD>(-1)) {
            const fs::path ps = win_sys32_tool(L"WindowsPowerShell\\v1.0\\powershell.exe");
            if (ps.empty() || !fs::is_regular_file(ps, ec))
                return fail(L"Neither Windows tar.exe nor PowerShell was found.");
            const std::wstring ps_script =
                L"Expand-Archive -LiteralPath " + ps_single_quote(zip.wstring()) +
                L" -DestinationPath " + ps_single_quote(unpacked.wstring()) + L" -Force";
            const std::wstring ps_cmd = quote_win_arg_w(ps.wstring()) +
                                        L" -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command " +
                                        quote_win_arg_w(ps_script);
            result = run_extract_tool(ps, ps_cmd);
            if (result == static_cast<DWORD>(-1))
                return fail(L"Could not start Windows PowerShell for ZIP extraction.");
        }
        if (result) return fail(L"ZIP extraction failed or timed out.");
        std::vector<fs::path> files;
        for (const auto &item : fs::recursive_directory_iterator(unpacked)) {
            const fs::path rel = item.path().lexically_relative(unpacked);
            const auto u = rel.generic_u8string();
            std::string name(u.begin(), u.end());
            const bool dir = item.is_directory();
            if (dir) name += '/';
            if (is_name_surrogate_reparse(item.path()) || !acv::update_archive_path_allowed(name) ||
                (!dir && !item.is_regular_file()))
                return fail(L"Unsafe path in extracted update.");
            if (!dir) {
                const fs::path target = exe_dir / rel;
                if (!safe_ancestors(target))
                    return fail(L"An installation destination is a reparse point.");
                if (fs::exists(target) && !fs::is_regular_file(target))
                    return fail(L"Installation destination is not a regular file.");
                files.push_back(rel);
            }
        }
        if (files.empty() || !fs::is_regular_file(unpacked / L"OveredV.exe"))
            return fail(L"Update is missing OveredV.exe.");
        own_backup = fs::create_directory(backup);
        if (!own_backup) return fail(L"Could not reserve rollback directory.");
        for (const auto &rel : files) {
            const fs::path target = exe_dir / rel;
            fs::create_directories(target.parent_path());
            if (fs::exists(target)) {
                if (_wcsicmp(rel.c_str(), L"OveredV.exe") == 0)
                    fs::rename(target, old_exe);
                else {
                    fs::create_directories((backup / rel).parent_path());
                    fs::rename(target, backup / rel);
                }
                backed.push_back(rel);
            }
            installed.push_back(rel);
            fs::copy_file(unpacked / rel, target);
        }
        {
            std::ofstream applied(backup / L"update.applied", std::ios::binary | std::ios::trunc);
            applied << "applied\n";
            applied.flush();
            if (!applied) return fail(L"Could not write update commit marker.");
        }
        installed.clear();
        backed.clear();
        ec.clear();
        fs::remove(pending, ec);
        {
            const fs::path prev_rb = exe_dir / L"OveredV.rollback";
            std::error_code rbec;
            if (!is_name_surrogate_reparse(prev_rb)) {
                fs::remove_all(prev_rb, rbec); rbec.clear();
                fs::create_directories(prev_rb, rbec);
                if (!rbec) {
                    for (fs::recursive_directory_iterator it(backup, rbec), end; !rbec && it != end; it.increment(rbec)) {
                        std::error_code iec;
                        if (is_name_surrogate_reparse(it->path())) {
                            it.disable_recursion_pending();
                            continue;
                        }
                        if (it->is_regular_file(iec) && !iec) {
                            const fs::path rel = it->path().lexically_relative(backup);
                            if (rel.filename() == L"update.applied") continue;
                            const fs::path dst = prev_rb / rel;
                            fs::create_directories(dst.parent_path(), iec); iec.clear();
                            fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, iec);
                        }
                    }
                    if (!is_name_surrogate_reparse(old_exe) && fs::is_regular_file(old_exe, rbec)) {
                        fs::copy_file(old_exe, prev_rb / L"OveredV.exe", fs::copy_options::overwrite_existing, rbec);
                    }
                    {
                        std::ofstream meta(prev_rb / L"rollback_meta.txt", std::ios::binary | std::ios::trunc);
                        if (meta) {
                            const auto tag_it = fields.find("tag");
                            meta << "replaced_by=" << (tag_it != fields.end() ? tag_it->second : "unknown") << "\n";
                        }
                    }
                }
            }
        }
        cleanup_committed_backup();
        ec.clear(); fs::remove_all(stage, ec);
        return WinUpdateResult::Applied;
    }
    catch (const std::exception &) {
        return fail(L"Update could not be applied (file access or disk error).");
    }
}

bool win_apply_pending_rollback(const std::filesystem::path &data_dir,
                                const std::filesystem::path &exe_dir,
                                bool cli_requested)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path req = data_dir / L"update_stage" / L"rollback.requested";
    const bool has_req = fs::is_regular_file(req, ec) && !is_name_surrogate_reparse(req);
    if (!cli_requested && !has_req) return false;
    fs::remove(req, ec);

    const fs::path rb = exe_dir / L"OveredV.rollback";
    if (!fs::is_directory(rb, ec) || is_name_surrogate_reparse(rb)) {
        MessageBoxW(nullptr, L"No previous version backup (OveredV.rollback) was found.",
                    L"OveredV Rollback", MB_OK | MB_ICONWARNING);
        return false;
    }
    std::vector<fs::path> rel_files;
    for (fs::recursive_directory_iterator it(rb, ec), end; !ec && it != end; it.increment(ec)) {
        if (is_name_surrogate_reparse(it->path())) {
            MessageBoxW(nullptr, L"Refusing rollback: symbolic link or reparse point inside OveredV.rollback.",
                        L"OveredV Rollback Failed", MB_OK | MB_ICONERROR);
            return false;
        }
        std::error_code iec;
        if (!it->is_regular_file(iec) || iec) continue;
        const fs::path rel = it->path().lexically_relative(rb);
        if (rel.empty() || rel.is_absolute() || rel.filename() == L"rollback_meta.txt") continue;
        bool bad = false;
        for (const auto &part : rel) {
            if (part == L".." || part == L".") { bad = true; break; }
        }
        if (bad) return false;
        rel_files.push_back(rel);
    }
    if (ec || rel_files.empty()) {
        MessageBoxW(nullptr, L"OveredV.rollback backup is empty or unreadable.",
                    L"OveredV Rollback Failed", MB_OK | MB_ICONERROR);
        return false;
    }

    std::vector<std::pair<fs::path, fs::path>> moved_aside;
    std::vector<fs::path> newly_created;
    auto undo_all = [&]() {
        std::error_code uec;
        for (auto it = newly_created.rbegin(); it != newly_created.rend(); ++it) {
            fs::remove(*it, uec); uec.clear();
        }
        for (auto it = moved_aside.rbegin(); it != moved_aside.rend(); ++it) {
            fs::remove(it->first, uec); uec.clear();
            fs::rename(it->second, it->first, uec); uec.clear();
        }
    };

    bool all_ok = true;
    for (const auto &rel : rel_files) {
        const fs::path src = rb / rel;
        const fs::path dst = exe_dir / rel;
        std::error_code iec;
        if (is_name_surrogate_reparse(dst)) { all_ok = false; break; }
        fs::create_directories(dst.parent_path(), iec);
        if (iec) { all_ok = false; break; }
        if (fs::exists(dst, iec) && !iec) {
            fs::path old_dst = dst;
            old_dst += L".old";
            fs::remove(old_dst, iec); iec.clear();
            fs::rename(dst, old_dst, iec);
            if (iec) { all_ok = false; break; }
            moved_aside.emplace_back(dst, old_dst);
        } else {
            newly_created.push_back(dst);
        }
        iec.clear();
        fs::copy_file(src, dst, fs::copy_options::overwrite_existing, iec);
        if (iec) { all_ok = false; break; }
    }
    if (all_ok) {
        for (const auto &mv : moved_aside) {
            std::error_code rm_ec;
            fs::remove(mv.second, rm_ec);
        }
        fs::remove_all(rb, ec);
        return true;
    }
    undo_all();
    MessageBoxW(nullptr, L"Could not restore all previous binaries from OveredV.rollback. Existing install was kept intact.",
                L"OveredV Rollback Failed", MB_OK | MB_ICONERROR);
    return false;
}

bool win_relaunch_updated_setup(const std::filesystem::path &exe_dir, bool skip_menu,
                                const std::vector<std::string> &extra_args,
                                const wchar_t *restart_title = nullptr)
{
    const auto exe = exe_dir / L"OveredV.exe";
    std::wstring cmd = quote_win_arg_w(exe.wstring());
    for (const auto &arg : extra_args)
        cmd += L" " + quote_win_arg_w(utf8_to_wide(arg));
    std::vector<wchar_t> args(cmd.begin(), cmd.end());
    args.push_back(0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    auto clear_if_launcher_owned = [](const wchar_t *val_key, const wchar_t *own_key) {
        wchar_t buf[8]{};
        if (GetEnvironmentVariableW(own_key, buf, 8) == 1 && buf[0] == L'1')
            SetEnvironmentVariableW(val_key, nullptr);
    };
    clear_if_launcher_owned(L"PAD_KEYS", L"ACV_LAUNCHER_PAD_KEYS");
    clear_if_launcher_owned(L"PAD_MAP",  L"ACV_LAUNCHER_PAD_MAP");
    clear_if_launcher_owned(L"ACV_JQ_NATIVE", L"ACV_LAUNCHER_JQ_NATIVE");
    for (const wchar_t *key : {L"ACV_SKIP_MENU",    L"PAD_FILE",
                               L"ACV_AUTOPAD",      L"RPCN_PASSWORD",
                               L"RPCN_TOKEN",       L"RPCN_SERVER",
                               L"RPCN_USERNAME",    L"RPCN_INSECURE_TLS",
                               L"PSNR_SERVER",      L"PS3_NET_ONLINE",
                               L"PS3_NP_ONLINE_ID", L"ACV_NET_MODE",
                               L"ACV_SERVER_PROTO", L"ACV_SERVER_HOST",
                               L"ACV_SERVER_PORT",  L"RSX_SCALE",
                               L"RSX_AA",           L"RSX_OUTFILTER",
                               L"RSX_ANISO",        L"ACV_60FPS",
                               L"ACV_90FPS",        L"ACV_120FPS",
                               L"ACV_SP_60FPS",     L"VBLANK_MHZ",
                               L"ACV_GAMEPLAY_VBLANK_MHZ",
                               L"ACV_REGULATION_URL", L"ACV_REGULATION_PUBKEY",
                               L"ACV_LAUNCHER_PAD_KEYS",
                               L"ACV_LAUNCHER_PAD_MAP", L"ACV_LAUNCHER_JQ_NATIVE",
                               L"PS3_GAME_MODULE",  L"ACV_EBOOT",
                               L"PS3_VFS_ROOT",     L"PS3_LIBSRE_IMAGE",
                               L"PS3_LIBSPURS_JQ_IMAGE", L"OVEREDV_SETUP_ONLY",
                               L"OVEREDV_OPEN_SETUP"})
        SetEnvironmentVariableW(key, nullptr);
    if (!skip_menu) {
        for (const wchar_t *key : {L"OVERED_TITLE",     L"PS3_HDD0_ROOT",
                                   L"PS3_HDD1_ROOT",    L"PS3_SAVEDATA_ROOT",
                                   L"PS3_SAVEDATA_IMPORT_ROOT", L"ACV_DEFAULT_SAVEDATA_ROOT",
                                   L"PS3_SHADER_CACHE", L"PS3_NP_COMM_ID",
                                   L"PS3_NP_SERVICE_ID", L"PS3_NP_PRESENCE_TITLE",
                                   L"PS3_NP_PRESENCE_COMMENT", L"SPURS_ROUND_NOTIFY_SKIP",
                                   L"PS3_RIF_KEY",      L"PS3_TITLE"})
            SetEnvironmentVariableW(key, nullptr);
    }
    if (restart_title && *restart_title) {
        SetEnvironmentVariableW(L"OVERED_TITLE", restart_title);
    }
    const std::string pm = env_u8("OVEREDV_PORTABLE_MODE");
    if (pm.empty() || pm == "standard" || pm == "custom") {
        SetEnvironmentVariableW(L"OVEREDV_DATA_DIR", nullptr);
    }
    SetEnvironmentVariableW(L"ACV_SKIP_MENU", skip_menu ? L"1" : L"0");
    SetEnvironmentVariableW(L"ACV_INTERNAL_REEXEC", L"1");
    if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr, exe_dir.c_str(), &si, &pi)) {
        MessageBoxW(nullptr, L"Could not restart OveredV. Please start OveredV.exe manually.",
                    L"OveredV Update", MB_OK | MB_ICONERROR);
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

int win_launch_host(const std::filesystem::path& host_exe,
                    const std::filesystem::path& data_dir,
                    const std::filesystem::path& src_root,
                    const std::string& python_bin,
                    const std::map<std::string, std::string>& env_map,
                    const std::vector<std::string>& extra_args)
{
    namespace fs = std::filesystem;
    auto set_ev = [](const char* k, const std::string& v) {
        if (!v.empty()) SetEnvironmentVariableW(utf8_to_wide(k).c_str(), utf8_to_wide(v).c_str());
    };
    auto set_ev_default = [](const char* k, const std::string& v) {
        std::wstring wk = utf8_to_wide(k);
        if (GetEnvironmentVariableW(wk.c_str(), nullptr, 0) == 0 && !v.empty()) {
            SetEnvironmentVariableW(wk.c_str(), utf8_to_wide(v).c_str());
        }
    };

    set_ev("OVEREDV_DATA_DIR", path_u8(data_dir));
    set_ev("OVEREDV_APP_DIR", win_exe_dir());
    set_ev("OVEREDV_PORTABLE_MODE", env_u8("OVEREDV_PORTABLE_MODE").empty() ? "standard" : env_u8("OVEREDV_PORTABLE_MODE"));
    const fs::path gd = data_dir / "gamedata";
    std::error_code ec;
    fs::create_directories(gd / "dev_hdd0", ec);
    fs::create_directories(gd / "dev_hdd1" / "cache", ec);
    fs::create_directories(gd / "savedata", ec);
    fs::create_directories(data_dir / "shader_cache", ec);

    const bool deferred_hub = (env_u8("OVEREDV_SETUP_ONLY") == "1");
    const std::string env_title = env_u8("OVERED_TITLE");
    const std::string map_title = env_map.count("OVERED_TITLE") ? env_map.at("OVERED_TITLE") : "";
    const bool is_acvd_launch =
        (overed::title_id_from_key(env_title.c_str()) == overed::TitleId::Acvd) ||
        (overed::title_id_from_key(map_title.c_str()) == overed::TitleId::Acvd);
    const fs::path title_root = is_acvd_launch ? (data_dir / "acvd") : data_dir;
    const fs::path title_gd   = title_root / "gamedata";
    fs::create_directories(title_gd / "dev_hdd0", ec);
    fs::create_directories(title_gd / "dev_hdd1" / "cache", ec);
    fs::create_directories(title_gd / "savedata", ec);
    fs::create_directories(title_root / "shader_cache", ec);
    for (const auto& kv : env_map) set_ev(kv.first.c_str(), kv.second);
    set_ev("LC_NUMERIC", "C");
    if (!deferred_hub) {
        const auto& tdesc = overed::title_descriptor(
            is_acvd_launch ? overed::TitleId::Acvd : overed::TitleId::Acv);
        set_ev_default("PS3_HDD0_ROOT", wide_to_utf8((title_gd / "dev_hdd0").wstring()));
        set_ev_default("PS3_HDD1_ROOT", wide_to_utf8((title_gd / "dev_hdd1").wstring()));
        set_ev_default("PS3_SAVEDATA_ROOT", wide_to_utf8((title_gd / "savedata").wstring()));
        set_ev_default("PS3_NP_COMM_ID", tdesc.np_comm_id);
        set_ev_default("PS3_NP_SERVICE_ID", tdesc.np_service_id);
        set_ev_default("PS3_NP_PRESENCE_TITLE", tdesc.presence_title);
        set_ev_default("PS3_TITLE", is_acvd_launch ? "OveredV - Armored Core: Verdict Day [ALPHA]"
                                                   : "OveredV - Armored Core V");
        set_ev_default("SPURS_ROUND_NOTIFY_SKIP",
                       is_acvd_launch ? "48859180,01E28F80,01E29000,01E29080"
                                      : "40459180,01D7A980,01D7AA00");
        set_ev_default("PS3_SHADER_CACHE", wide_to_utf8((title_root / "shader_cache").wstring()));
    } else {
        for (const wchar_t* key : {L"PS3_GAME_MODULE", L"ACV_EBOOT", L"PS3_VFS_ROOT",
                                   L"PS3_LIBSRE_IMAGE", L"PS3_LIBSPURS_JQ_IMAGE",
                                   L"PS3_HDD0_ROOT", L"PS3_HDD1_ROOT", L"PS3_SAVEDATA_ROOT",
                                   L"SPURS_ROUND_NOTIFY_SKIP"}) {
            SetEnvironmentVariableW(key, nullptr);
        }
        set_ev_default("PS3_TITLE", "OveredV");
        set_ev_default("PS3_SHADER_CACHE", wide_to_utf8((data_dir / "shader_cache").wstring()));
    }
    {
        const fs::path dst_mp3 = gd / "dev_flash" / "sys" / "external" / "flashMP3.pic";
        if (!fs::is_regular_file(dst_mp3, ec) || ec) {
            const fs::path mp3_cands[] = {
                title_root / "work" / "firmware" / "flashMP3.pic",
                data_dir / "work" / "firmware" / "flashMP3.pic",
                data_dir / "gamedata" / "dev_flash" / "sys" / "external" / "flashMP3.pic",
                data_dir / "acvd" / "work" / "firmware" / "flashMP3.pic",
            };
            for (const auto& cand : mp3_cands) {
                std::error_code cec;
                if (fs::is_regular_file(cand, cec) && !cec && fs::file_size(cand, cec) >= 256u && !cec) {
                    fs::create_directories(dst_mp3.parent_path(), cec);
                    if (!cec) fs::copy_file(cand, dst_mp3, fs::copy_options::overwrite_existing, cec);
                    break;
                }
            }
        }
    }
    if (fs::is_directory(gd / "dev_flash", ec)) {
        set_ev_default("PS3_DEV_FLASH", wide_to_utf8((gd / "dev_flash").wstring()));
    }

    set_ev_default("PS3_VERBOSE", "0");
    set_ev("SPU_INTERP_UNLIFTED", "1");
    set_ev_default("AUDIO_LAG_BLOCKS", "2");
    set_ev("YDKJ_NO_REENTRY_ISO", "1");
    set_ev("SPURS_PM_SONY_ABI", "1");
    set_ev("SPURS_PM_YIELD_AFTER", "64");
    set_ev_default("SPURS_BOOST_MULTI_SPUS", "4");
    set_ev_default("GCM_JUMP_PARK_WAIT_MS", "3000");
    set_ev_default("RSX_WRITE_COLOR_MAX_LOCAL_PX", "65536");
    set_ev("LIBSRE_LLE", "1");
    set_ev("LIBSRE_LLE_ONLY",
           "0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,"
           "C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F");

    const std::string rap_name = "UP0700-BLUS30516_00-ACVDLC0000010000.rap";
    std::vector<fs::path> rap_cands = {
        gd / "exdata" / rap_name,
        gd / "dev_hdd0" / "home" / "00000001" / "exdata" / rap_name,
    };
    std::string rpcs3_dir_env = env_u8("RPCS3_DIR");
    if (rpcs3_dir_env.empty() && env_map.count("RPCS3_DIR")) rpcs3_dir_env = env_map.at("RPCS3_DIR");
    if (!rpcs3_dir_env.empty()) {
        rap_cands.push_back(fs::path(utf8_to_wide(rpcs3_dir_env)) / "dev_hdd0" / "home" / "00000001" / "exdata" / rap_name);
    }
    fs::path rap;
    for (const auto& c : rap_cands) {
        if (fs::is_regular_file(c, ec)) { rap = c; break; }
    }
    const fs::path rap_py = src_root / "scripts" / "rap2rifkey.py";
    if (!is_acvd_launch && GetEnvironmentVariableW(L"PS3_RIF_KEY", nullptr, 0) == 0 &&
        !rap.empty() && fs::is_regular_file(rap_py, ec)) {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (CreatePipe(&rd, &wr, &sa, 0)) {
            SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
            std::wstring cmd = quote_win_arg_w(utf8_to_wide(python_bin)) + L" -E -B -X utf8 " +
                               quote_win_arg_w(rap_py.wstring()) + L" " +
                               quote_win_arg_w(rap.wstring()) + L" --hex";
            HANDLE h_nul_rap = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE,
                                           FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
            si.hStdInput = (h_nul_rap != INVALID_HANDLE_VALUE) ? h_nul_rap : nullptr;
            si.hStdOutput = wr;
            si.hStdError = (h_nul_rap != INVALID_HANDLE_VALUE) ? h_nul_rap : nullptr;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            std::vector<wchar_t> mcmd(cmd.begin(), cmd.end());
            mcmd.push_back(L'\0');
            BOOL ok = CreateProcessW(nullptr, mcmd.data(), nullptr, nullptr, TRUE,
                                     CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
            if (h_nul_rap != INVALID_HANDLE_VALUE) CloseHandle(h_nul_rap);
            CloseHandle(wr);
            if (ok) {
                std::string hex;
                char buf[128];
                DWORD nr = 0;
                while (ReadFile(rd, buf, sizeof(buf), &nr, nullptr) && nr > 0) hex.append(buf, nr);
                WaitForSingleObject(pi.hProcess, 5000);
                DWORD ec2 = 1;
                GetExitCodeProcess(pi.hProcess, &ec2);
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                while (!hex.empty() && (hex.back() == '\r' || hex.back() == '\n' || hex.back() == ' ')) hex.pop_back();
                if (ec2 == 0 && hex.size() == 32) set_ev("PS3_RIF_KEY", hex);
            }
            CloseHandle(rd);
        }
    }

    set_ev("OVEREDV_SRC_ROOT", path_u8(src_root));
    const fs::path pr_dir = src_root / "ps3recomp";
    if (fs::is_directory(pr_dir, ec)) set_ev("OVEREDV_PS3RECOMP_DIR", path_u8(pr_dir));
    std::wstring cmd = quote_win_arg_w(host_exe.wstring());
    if (!deferred_hub && env_map.count("ACV_EBOOT") && !env_map.at("ACV_EBOOT").empty()) {
        cmd += L" " + quote_win_arg_w(utf8_to_wide(env_map.at("ACV_EBOOT")));
    }
    for (const auto& a : extra_args) cmd += L" " + quote_win_arg_w(utf8_to_wide(a));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    HANDLE h_log = INVALID_HANDLE_VALUE;
    HANDLE h_nul_in = INVALID_HANDLE_VALUE;
    DWORD flags = 0;
    BOOL inherit = FALSE;
    const fs::path log_path = data_dir / "overedv.log";
    const fs::path prev_log = data_dir / "overedv.prev.log";
    set_ev("OVEREDV_LOG_PATH", path_u8(log_path));
    set_ev("OVEREDV_PREV_LOG_PATH", path_u8(prev_log));
    const bool reexec = env_u8("ACV_INTERNAL_REEXEC") == "1";
    const DWORD log_attributes = GetFileAttributesW(log_path.c_str());
    const bool log_safe = log_attributes == INVALID_FILE_ATTRIBUTES ||
        !(log_attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
    bool append_log = reexec;
    if (GetConsoleWindow() == nullptr && log_safe) {
        if (!reexec && log_attributes != INVALID_FILE_ATTRIBUTES &&
            !MoveFileExW(log_path.c_str(), prev_log.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            append_log = true;
        } else if (!reexec && log_attributes != INVALID_FILE_ATTRIBUTES) {
            std::ifstream input(prev_log, std::ios::binary | std::ios::ate);
            constexpr std::streamoff cap = 8388608;
            if (input && input.tellg() > cap) {
                input.seekg(-cap, std::ios::end);
                std::string tail(static_cast<size_t>(cap), '\0');
                input.read(tail.data(), static_cast<size_t>(cap));
                const bool read_ok = input.gcount() == cap;
                input.close();
                if (read_ok) {
                    std::ofstream output(prev_log, std::ios::binary | std::ios::trunc);
                    output.write(tail.data(), static_cast<size_t>(cap));
                }
            }
        }
        SECURITY_ATTRIBUTES sa_log{sizeof(sa_log), nullptr, TRUE};
        h_log = CreateFileW(log_path.wstring().c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa_log,
                            append_log ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (append_log && h_log != INVALID_HANDLE_VALUE) SetFilePointer(h_log, 0, nullptr, FILE_END);
        if (h_log != INVALID_HANDLE_VALUE) {
            h_nul_in = CreateFileW(L"NUL", GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, &sa_log,
                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = (h_nul_in != INVALID_HANDLE_VALUE) ? h_nul_in : nullptr;
            si.hStdOutput = h_log;
            si.hStdError = h_log;
            inherit = TRUE;
        }
        flags = CREATE_NO_WINDOW;
    }
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> mcmd(cmd.begin(), cmd.end());
    mcmd.push_back(L'\0');
    std::wstring wcwd = data_dir.wstring();
    BOOL launched = CreateProcessW(host_exe.wstring().c_str(), mcmd.data(), nullptr, nullptr, inherit,
                                   flags, nullptr, wcwd.c_str(), &si, &pi);
    if (h_nul_in != INVALID_HANDLE_VALUE) CloseHandle(h_nul_in);
    if (h_log != INVALID_HANDLE_VALUE) CloseHandle(h_log);
    if (!launched) {
        const DWORD le = GetLastError();
        std::wstring msg = L"Failed to launch OveredV-Host.exe (Windows error " + std::to_wstring(le) +
                           L").\n\nPath: " + host_exe.wstring() +
                           L"\nMake sure the full zip was extracted and antivirus did not quarantine bin\\OveredV-Host.exe.";
        MessageBoxW(nullptr, msg.c_str(), L"OveredV - Launch Failed", MB_OK | MB_ICONERROR);
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD ec_host = 0;
    GetExitCodeProcess(pi.hProcess, &ec_host);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (ec_host == 46) {
        std::vector<std::string> setup_args = extra_args;
        setup_args.push_back("--setup");
        return win_relaunch_updated_setup(host_exe.parent_path().parent_path(), false, setup_args) ? 0 : 1;
    }
    if (ec_host == 44 || ec_host == 45 || ec_host == 47) {
        const bool skip_menu_relaunch = (ec_host == 45 || ec_host == 47);
        const wchar_t* title_key = (ec_host == 47) ? L"acvd" : (ec_host == 45 ? L"acv" : nullptr);
        std::vector<std::string> relaunch_args;
        relaunch_args.reserve(extra_args.size());
        for (const auto& a : extra_args) {
            if (!a.empty() && a[0] == '-') relaunch_args.push_back(a);
        }
        return win_relaunch_updated_setup(host_exe.parent_path().parent_path(), skip_menu_relaunch,
                                          relaunch_args, title_key) ? 0 : 1;
    }
    if (ec_host == 43) {
        const auto exe_dir = host_exe.parent_path().parent_path();
        const auto res = win_apply_pending_update(data_dir, exe_dir);
        if (res == WinUpdateResult::FailedCorrupt) return 1;
        return win_relaunch_updated_setup(exe_dir, false, extra_args) ? 0 : 1;
    }
    if (ec_host != 0 && GetConsoleWindow() == nullptr) {
        std::string tail;
        std::ifstream lf(log_path, std::ios::binary);
        if (lf) {
            lf.seekg(0, std::ios::end);
            const std::streamoff sz = lf.tellg();
            const std::streamoff take = std::min<std::streamoff>(sz, 1200);
            if (take > 0) {
                lf.seekg(sz - take, std::ios::beg);
                tail.resize(static_cast<size_t>(take));
                lf.read(tail.data(), take);
            }
        }
        std::wstring msg = L"OveredV exited unexpectedly (code " + std::to_wstring(ec_host) +
                           L").\n\nFull log: " + log_path.wstring() +
                           L"\nTip: Run OveredV.exe --setup to verify or rebuild game files.";
        if (!tail.empty()) msg += L"\n\nLast log output:\n" + utf8_to_wide(tail);
        MessageBoxW(nullptr, msg.c_str(), L"OveredV - Runtime Error", MB_OK | MB_ICONERROR);
    }
    return static_cast<int>(ec_host);
}
#endif

} // namespace

int main(int argc, char** argv)
{
    std::setlocale(LC_NUMERIC, "C");
#ifdef _WIN32
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiFn = BOOL(WINAPI*)(HANDLE);
        auto fn = reinterpret_cast<SetDpiFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"));
        if (fn) fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4)));
    }
#endif
    std::string python_bin =
#ifdef _WIN32
        "python";
#else
        "python3";
#endif
    std::string src_root;
    std::string ps3recomp_dir;
    std::string data_dir;
    std::string title_arg;
    bool force_setup = false;
    bool portable_cli = false;
    bool safe_mode_cli = false;
    bool rollback_cli = false;
    bool uninstall_cli = false;
    bool uninstall_keep_saves = true;
    bool uninstall_yes = false;
    std::string uninstall_backup_zip;
    std::vector<std::string> game_args;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](std::string& dst) {
            if (i + 1 < argc) dst = argv[++i];
        };
        if (a == "-h" || a == "--help") {
            std::printf("OveredV %s — Armored Core V & Verdict Day Hub\n"
                        "Usage: OveredV [--setup] [--title acv|acvd] [--portable] [--safe-mode] "
                        "[--rollback] [--uninstall [--keep-saves|--remove-saves] [--backup-saves ZIP] [--yes]] "
                        "[--data-dir DIR] [--src-root DIR]\n",
                        OVEREDV_VERSION_STR);
            return 0;
        } else if (a == "--version" || a == "-V") {
            std::printf("OveredV %s\n", OVEREDV_VERSION_STR);
            return 0;
        } else if (a == "--setup" || a == "--reconfigure" || a == "--legacy-setup") {
            force_setup = true;
        } else if (a == "--portable") {
            portable_cli = true;
        } else if (a == "--safe-mode") {
            safe_mode_cli = true;
        } else if (a == "--rollback") {
            rollback_cli = true;
        } else if (a == "--uninstall") {
            uninstall_cli = true;
        } else if (a == "--keep-saves") {
            uninstall_keep_saves = true;
        } else if (a == "--remove-saves") {
            uninstall_keep_saves = false;
        } else if (a == "--backup-saves") {
            need(uninstall_backup_zip);
        } else if (a == "--yes" || a == "-y") {
            uninstall_yes = true;
        } else if (a == "--python") {
            need(python_bin);
        } else if (a == "--src-root") {
            need(src_root);
        } else if (a == "--ps3recomp") {
            need(ps3recomp_dir);
        } else if (a == "--data-dir") {
            need(data_dir);
        } else if (a == "--title") {
            need(title_arg);
        } else {
            game_args.push_back(a);
        }
    }

    namespace fs = std::filesystem;
    std::error_code path_ec;
#ifdef _WIN32
    const std::string exe_dir = win_exe_dir();
#else
    const std::string image = env_u8("APPIMAGE");
    const fs::path executable = image.empty()
        ? fs::read_symlink("/proc/self/exe", path_ec)
        : fs::canonical(u8_path(image), path_ec);
    const std::string exe_dir = path_u8(executable.parent_path());
#endif
    src_root = find_overedv_src_root(src_root, exe_dir);
    if (!title_arg.empty()) {
        setup_export("OVERED_TITLE", title_arg);
    }

    acv::DataDirInputs paths;
    paths.env_override = env_u8("OVEREDV_DATA_DIR");
    if (paths.env_override.empty()) paths.env_override = data_dir;
    paths.app_dir = exe_dir;
#ifdef _WIN32
    paths.standard_dir = path_u8(u8_path(env_u8("LOCALAPPDATA")) / "OveredV");
    paths.legacy_sibling = fs::is_regular_file(u8_path(exe_dir) / "overedv_game.dll", path_ec) ||
                           fs::is_regular_file(u8_path(exe_dir) / "acvd" / "overedvd_game.dll", path_ec);
#else
    const auto appdir = u8_path(paths.app_dir);
    paths.legacy_sibling = fs::is_regular_file(appdir / "overedv_game.so", path_ec) ||
                           fs::is_regular_file(appdir / "gamedata/acv_paths.env", path_ec) ||
                           fs::is_regular_file(appdir / "acvd/overedvd_game.so", path_ec) ||
                           fs::is_regular_file(appdir / "acvd/gamedata/acvd_paths.env", path_ec);
    const std::string xdg = env_u8("XDG_DATA_HOME");
    std::string home = env_u8("APPIMAGE_ORIGINAL_HOME");
    if (home.empty()) home = env_u8("HOME");
    paths.standard_dir = path_u8((xdg.empty() ? u8_path(home) / ".local/share" : u8_path(xdg)) / "OveredV");
    fs::path image_home = executable; image_home += ".home";
    if (!image.empty() && fs::is_directory(image_home, path_ec)) {
        if (!fs::is_regular_file(image_home / "overedv_game.so", path_ec) &&
            !fs::is_directory(image_home / "gamedata", path_ec)) {
            image_home /= "OveredV";
        }
        paths.appimage_home_dir = path_u8(image_home);
    }
#endif
    paths.portable_cli = portable_cli;
    paths.portable_txt = fs::is_regular_file(u8_path(paths.app_dir) / "portable.txt", path_ec);
    paths.custom_override_dir = acv::maint::read_custom_data_dir_override();
    paths.custom_target_writable = !paths.custom_override_dir.empty() &&
                                   acv::maint::detail::probe_dir_writable(u8_path(paths.custom_override_dir));
    paths.portable_target_writable = setup_writable_probe(paths.app_dir);
    if (!paths.portable_cli && !paths.portable_txt && !paths.appimage_home_dir.empty()) {
        fs::path home_dir = u8_path(paths.appimage_home_dir);
        if (!fs::is_directory(home_dir, path_ec)) home_dir = home_dir.parent_path();
        paths.portable_target_writable = setup_writable_probe(path_u8(home_dir));
    }
    auto resolved = acv::resolve_data_dir_precedence(paths);
    if (!paths.env_override.empty() && !env_u8("OVEREDV_PORTABLE_MODE").empty()) {
        resolved.portable_mode = env_u8("OVEREDV_PORTABLE_MODE");
    }
    resolved.portable_fallback = resolved.portable_fallback || env_u8("OVEREDV_PORTABLE_FALLBACK") == "1";
    data_dir = resolved.data_dir;

    if (uninstall_cli) {
        acv::maint::SingleInstanceGuard uninstall_guard;
        {
            std::string gerr;
            if (!uninstall_guard.acquire(data_dir, &gerr)) {
                std::fprintf(stderr, "OveredV Uninstall: Close running OveredV before uninstalling (%s)\n", gerr.c_str());
#ifdef _WIN32
                if (GetConsoleWindow() == nullptr) {
                    MessageBoxW(nullptr, utf8_to_wide("Please close OveredV before uninstalling.\n\n" + gerr).c_str(),
                                L"OveredV - Uninstall Blocked", MB_OK | MB_ICONWARNING);
                }
#endif
                return 1;
            }
        }
        std::string why;
        if (!acv::maint::is_safe_uninstall_target(data_dir, &why)) {
            std::fprintf(stderr, "OveredV Uninstall: %s (%s)\n", why.c_str(), data_dir.c_str());
#ifdef _WIN32
            if (GetConsoleWindow() == nullptr) {
                MessageBoxW(nullptr, utf8_to_wide("Cannot uninstall:\n" + why + "\n\nFolder: " + data_dir).c_str(),
                            L"OveredV - Uninstall", MB_OK | MB_ICONWARNING);
            }
#endif
            return 1;
        }
        bool confirmed = uninstall_yes;
        if (!confirmed) {
            const std::string prompt =
                "Remove OveredV build files, tools, caches, and config from:\n" + data_dir + "\n\n" +
                (uninstall_keep_saves
                     ? "Your save data (gamedata/savedata & gamedata/profiles) will be KEPT."
                     : "WARNING: Your save data WILL BE DELETED (--remove-saves).") +
                "\nUnrelated files in the folder will not be touched.";
#ifdef _WIN32
            if (GetConsoleWindow() == nullptr) {
                confirmed = (MessageBoxW(nullptr, utf8_to_wide(prompt + "\n\nContinue with uninstall?").c_str(),
                                         L"OveredV - Confirm Uninstall",
                                         MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES);
            } else
#endif
            {
                std::printf("%s\nContinue? [y/N]: ", prompt.c_str());
                std::fflush(stdout);
                char ans[16]{};
                if (std::fgets(ans, sizeof(ans), stdin)) {
                    confirmed = (ans[0] == 'y' || ans[0] == 'Y');
                }
            }
        }
        if (!confirmed) {
            std::printf("Uninstall cancelled.\n");
            return 0;
        }
        acv::maint::UninstallOptions uopts;
        uopts.keep_saves = uninstall_keep_saves;
        uopts.export_saves_zip_path = uninstall_backup_zip;
        uopts.clear_custom_pointer = true;
        uopts.portable_app_dir = paths.app_dir;
        uopts.remove_portable_txt = resolved.portable_txt_present;
        const auto ures = acv::maint::uninstall_overedv_data(data_dir, uopts);
        std::printf("%s\n", ures.message.c_str());
#ifdef _WIN32
        if (GetConsoleWindow() == nullptr) {
            MessageBoxW(nullptr, utf8_to_wide(ures.message).c_str(),
                        ures.ok ? L"OveredV - Uninstall Complete" : L"OveredV - Uninstall Failed",
                        MB_OK | (ures.ok ? MB_ICONINFORMATION : MB_ICONERROR));
        }
#endif
        return ures.ok ? 0 : 1;
    }

    fs::create_directories(u8_path(data_dir), path_ec);
    auto absolute_data = fs::weakly_canonical(u8_path(data_dir), path_ec);
    if (!path_ec) data_dir = path_u8(absolute_data);
    setup_export("OVEREDV_DATA_DIR", data_dir);
    setup_export("OVEREDV_APP_DIR", paths.app_dir);
    setup_export("OVEREDV_PORTABLE_MODE", resolved.portable_mode);
    setup_export("OVEREDV_PORTABLE_FALLBACK", resolved.portable_fallback ? "1" : "0");
    setup_export("OVEREDV_SRC_ROOT", src_root);
    if (!ps3recomp_dir.empty()) {
        setup_export("OVEREDV_PS3RECOMP_DIR", ps3recomp_dir);
    } else if (fs::is_directory(u8_path(src_root) / "ps3recomp", path_ec)) {
        setup_export("OVEREDV_PS3RECOMP_DIR", path_u8(u8_path(src_root) / "ps3recomp"));
    }
    if (safe_mode_cli) {
        setup_export("OVEREDV_SAFE_MODE", "1");
    }

#ifdef _WIN32
    if (win_apply_pending_rollback(u8_path(data_dir), u8_path(exe_dir), rollback_cli)) {
        return win_relaunch_updated_setup(u8_path(exe_dir), false, game_args) ? 0 : 1;
    }
    if (rollback_cli) {
        return 1;
    }
    {
        const auto upd_res = win_apply_pending_update(u8_path(data_dir), u8_path(exe_dir));
        if (upd_res == WinUpdateResult::FailedCorrupt) return 1;
        if (upd_res == WinUpdateResult::Applied)
            return win_relaunch_updated_setup(u8_path(exe_dir), false, game_args) ? 0 : 1;
    }
    std::error_code win_ec;
    const std::filesystem::path win_host_exe = std::filesystem::path(utf8_to_wide(exe_dir)) / "bin" / "OveredV-Host.exe";
    if (!std::filesystem::is_regular_file(win_host_exe, win_ec)) {
        MessageBoxW(nullptr,
            (L"Could not find bin\\OveredV-Host.exe beside OveredV.exe.\n\n"
             L"Make sure you extracted the entire OveredV-win64.zip folder and antivirus did not quarantine bin\\OveredV-Host.exe."),
            L"OveredV - Missing Host Binary", MB_OK | MB_ICONERROR);
        return 1;
    }
    std::map<std::string, std::string> env_map;
    const std::filesystem::path dd(utf8_to_wide(data_dir));
    const bool is_acvd_req = (overed::title_id_from_key(env_u8("OVERED_TITLE").c_str()) == overed::TitleId::Acvd);
    const bool no_ui_req = !env_u8("PS3_NO_USER_INPUT").empty() && env_u8("PS3_NO_USER_INPUT") != "0";
    bool explicit_elf_arg = false;
    for (size_t i = 0; i < game_args.size(); ++i) {
        const auto& a = game_args[i];
        if (a.empty()) continue;
        if (a == "--psnr" || a == "--rpcn" || a == "--username" || a == "--world" ||
            a == "--world-pubkey" || a == "--profile" || a == "--title" || a == "--data-dir") {
            ++i;
            continue;
        }
        if (a[0] != '-') {
            explicit_elf_arg = true;
            break;
        }
    }
    const bool direct_boot = !force_setup && (no_ui_req || explicit_elf_arg);
    const bool ready = direct_boot ? win_game_ready(dd, env_map, is_acvd_req) : false;
    if (!direct_boot || !ready) {
        setup_export("OVEREDV_SETUP_ONLY", "1");
        if (force_setup) setup_export("OVEREDV_OPEN_SETUP", "1");
        env_map.clear();
    } else if (explicit_elf_arg) {
        env_map.erase("ACV_EBOOT");
    }
    const std::filesystem::path cached_py = dd / "tools" / "python" / "python.exe";
    std::string py_use = std::filesystem::is_regular_file(cached_py, win_ec)
        ? wide_to_utf8(cached_py.wstring()) : python_bin;
    return win_launch_host(win_host_exe, dd, std::filesystem::path(utf8_to_wide(src_root)),
                           py_use, env_map, game_args);
#else
    if (rollback_cli) {
        const auto rres = acv::maint::apply_rollback(data_dir, image);
        std::printf("%s\n", rres.message.c_str());
        return rres.ok ? 0 : 1;
    }
    /* Forward directly into the unified OveredV Hub executable (InlineSetup on --setup). */
    setup_export("OVEREDV_SETUP_ONLY", "1");
    if (force_setup) {
        setup_export("OVEREDV_OPEN_SETUP", "1");
    }
    std::vector<fs::path> host_cands;
    if (const char* ad = std::getenv("APPDIR"); ad && *ad) {
        host_cands.push_back(u8_path(ad) / "usr" / "bin" / "OveredV");
    }
    const fs::path self_bin = fs::read_symlink("/proc/self/exe", path_ec);
    if (!self_bin.empty()) {
        host_cands.push_back(self_bin.parent_path() / "OveredV");
    }
    host_cands.push_back(u8_path(exe_dir) / "OveredV");
    for (const auto& hc : host_cands) {
        std::error_code hec;
        if (fs::is_regular_file(hc, hec) && !hec) {
            std::string hpath = path_u8(hc);
            std::vector<char*> cargs;
            cargs.push_back(const_cast<char*>(hpath.c_str()));
            for (auto& ga : game_args) cargs.push_back(const_cast<char*>(ga.c_str()));
            cargs.push_back(nullptr);
            execv(hpath.c_str(), cargs.data());
        }
    }
    std::fprintf(stderr, "OveredV: could not locate sibling OveredV host binary from %s\n", exe_dir.c_str());
    return 1;
#endif
}
