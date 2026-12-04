/*
 * OveredV — Native ACV-themed Graphical First-Run Setup Wizard.
 *
 * Bundled inside OveredV-x86_64.AppImage (and Windows release zip) alongside the
 * clean-room OveredV host binary and scripts/overedv_builder.py.
 *
 * Uses only SDL2 + port/acv_font.h (zero GTK/Qt/WebView dependencies) with automatic
 * software-renderer fallback so setup runs reliably on any Linux desktop, Wayland,
 * X11, Steam Deck, or Windows machine.
 *
 * Exit codes:
 *   42  Setup complete / user clicked "LAUNCH OVEREDV" (AppRun execs OveredV)
 *    0  User closed the setup window normally
 *    1  Fatal initialization error
 */
#ifdef _WIN32
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#define SDL_MAIN_HANDLED
#if __has_include(<SDL2/SDL.h>)
#  include <SDL2/SDL.h>
#else
#  include <SDL.h>
#endif

#include "acv_font.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr int kWinW = 1020;
constexpr int kWinH = 696;
constexpr int kExitLaunch = 42;

/* ACV-aligned palette (RGBA8888) */
constexpr uint32_t kColBg          = 0x0B0E12FFu;
constexpr uint32_t kColBezel       = 0x141A22FFu;
constexpr uint32_t kColPanel       = 0x10161EFFu;
constexpr uint32_t kColCard        = 0x151D27FFu;
constexpr uint32_t kColCardHover   = 0x1B2634FFu;
constexpr uint32_t kColBorder      = 0x2F3F52FFu;
constexpr uint32_t kColCyan        = 0x52D8ECFFu;
constexpr uint32_t kColCyanDim     = 0x2B7385FFu;
constexpr uint32_t kColOrange      = 0xF07822FFu;
constexpr uint32_t kColOrangeHot   = 0xFF8E3BFFu;
constexpr uint32_t kColGreen       = 0x4ED888FFu;
constexpr uint32_t kColRed         = 0xEF5C58FFu;
constexpr uint32_t kColAmber       = 0xF2B84BFFu;
constexpr uint32_t kColText        = 0xE8EEF4FFu;
constexpr uint32_t kColTextDim     = 0x90A4B8FFu;
constexpr uint32_t kColDisabled    = 0x252D38FFu;

inline void set_col(SDL_Renderer* r, uint32_t rgba)
{
    SDL_SetRenderDrawColor(
        r,
        static_cast<Uint8>((rgba >> 24) & 0xFFu),
        static_cast<Uint8>((rgba >> 16) & 0xFFu),
        static_cast<Uint8>((rgba >> 8) & 0xFFu),
        static_cast<Uint8>(rgba & 0xFFu));
}

void fill_rect(SDL_Renderer* r, int x, int y, int w, int h, uint32_t rgba)
{
    if (w <= 0 || h <= 0) return;
    set_col(r, rgba);
    SDL_Rect rc{x, y, w, h};
    SDL_RenderFillRect(r, &rc);
}

void draw_border(SDL_Renderer* r, int x, int y, int w, int h, uint32_t rgba)
{
    if (w <= 0 || h <= 0) return;
    set_col(r, rgba);
    SDL_Rect rc{x, y, w, h};
    SDL_RenderDrawRect(r, &rc);
}

void draw_brackets(SDL_Renderer* r, int x, int y, int w, int h, int arm, uint32_t rgba)
{
    fill_rect(r, x, y, arm, 2, rgba);
    fill_rect(r, x, y, 2, arm, rgba);
    fill_rect(r, x + w - arm, y, arm, 2, rgba);
    fill_rect(r, x + w - 2, y, 2, arm, rgba);
    fill_rect(r, x, y + h - 2, arm, 2, rgba);
    fill_rect(r, x, y + h - arm, 2, arm, rgba);
    fill_rect(r, x + w - arm, y + h - 2, arm, 2, rgba);
    fill_rect(r, x + w - 2, y + h - arm, 2, arm, rgba);
}

/* Crisp minimalist Armored Core V "V" emblem rendered directly as filled scanlines */
void draw_acv_v_mark(SDL_Renderer* r, int x, int y, int sz, uint32_t col)
{
    fill_rect(r, x, y, sz, sz, 0x050608FFu);
    draw_border(r, x, y, sz, sz, 0x2E3844FFu);
    set_col(r, col);
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fs = static_cast<float>(sz);
    const float top_y = fy + fs * 0.14f;
    const float bot_y = fy + fs * 0.87f;
    const float cx = fx + fs * 0.50f;
    const float outer_half = fs * 0.37f;
    const float stroke_w = fs * 0.135f;

    for (int py = static_cast<int>(top_y); py <= static_cast<int>(bot_y); ++py) {
        const float t = (static_cast<float>(py) - top_y) / std::max(1.0f, bot_y - top_y);
        const float ox = outer_half * (1.0f - t);
        const float lx0 = cx - ox;
        const float lx1 = lx0 + stroke_w;
        const float rx1 = cx + ox;
        const float rx0 = rx1 - stroke_w;
        if (lx1 >= rx0) {
            SDL_RenderDrawLine(r, static_cast<int>(std::round(lx0)), py,
                               static_cast<int>(std::round(rx1)), py);
        } else {
            SDL_RenderDrawLine(r, static_cast<int>(std::round(lx0)), py,
                               static_cast<int>(std::round(lx1)), py);
            SDL_RenderDrawLine(r, static_cast<int>(std::round(rx0)), py,
                               static_cast<int>(std::round(rx1)), py);
        }
    }
}

/* Decode precomputed Fira Sans SDF atlas (port/acv_font.h) into an SDL_Texture
 * for crisp, anti-aliased text rendering with zero external font files. */
class SdfFont {
public:
    bool init(SDL_Renderer* renderer)
    {
        renderer_ = renderer;
        constexpr int kCols = 16;
        constexpr int kRows = 6;
        constexpr int kTexW = kCols * ACV_FONT_CELL_W;
        constexpr int kTexH = kRows * ACV_FONT_CELL_H;
        std::vector<uint32_t> pixels(static_cast<size_t>(kTexW) * kTexH, 0u);

        for (int g = 0; g < ACV_FONT_COUNT; ++g) {
            const int gx = (g % kCols) * ACV_FONT_CELL_W;
            const int gy = (g / kCols) * ACV_FONT_CELL_H;
            for (int cy = 0; cy < ACV_FONT_CELL_H; ++cy) {
                for (int cx = 0; cx < ACV_FONT_CELL_W; ++cx) {
                    const uint8_t sdf = g_acv_font_sdf[g][cy * ACV_FONT_CELL_W + cx];
                    /* Crisp smoothstep around edge=128 */
                    float t = (static_cast<float>(sdf) - 121.0f) / 14.0f;
                    t = std::clamp(t, 0.0f, 1.0f);
                    float a = t * t * (3.0f - 2.0f * t);
                    const uint8_t alpha = static_cast<uint8_t>(std::round(a * 255.0f));
                    pixels[static_cast<size_t>(gy + cy) * kTexW + static_cast<size_t>(gx + cx)] =
                        (static_cast<uint32_t>(alpha) << 24) | 0x00FFFFFFu;
                }
            }
        }
        tex_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ABGR8888,
                                 SDL_TEXTUREACCESS_STATIC, kTexW, kTexH);
        if (!tex_) return false;
        SDL_SetTextureBlendMode(tex_, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex_, SDL_ScaleModeLinear);
        SDL_UpdateTexture(tex_, nullptr, pixels.data(), kTexW * 4);
        return true;
    }

    ~SdfFont()
    {
        if (tex_) SDL_DestroyTexture(tex_);
    }

    float measure(const char* text, float scale) const
    {
        if (!text) return 0.0f;
        float w = 0.0f;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
            int idx = static_cast<int>(*p) - ACV_FONT_FIRST;
            if (idx < 0 || idx >= ACV_FONT_COUNT) idx = 0;
            w += (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * scale;
        }
        return w;
    }

    void draw(float x, float y, float scale, uint32_t rgba, const char* text, float max_w = 0.0f) const
    {
        if (!tex_ || !text || !*text) return;
        float eff_scale = scale;
        if (max_w > 0.0f) {
            const float mw = measure(text, scale);
            if (mw > max_w && mw > 1.0f) {
                eff_scale = scale * (max_w / mw);
            }
        }
        SDL_SetTextureColorMod(
            tex_,
            static_cast<Uint8>((rgba >> 24) & 0xFFu),
            static_cast<Uint8>((rgba >> 16) & 0xFFu),
            static_cast<Uint8>((rgba >> 8) & 0xFFu));
        SDL_SetTextureAlphaMod(tex_, static_cast<Uint8>(rgba & 0xFFu));

        /* Nominal 16px height maps 24px inner cell -> cell draws at (32/16)*16 = 2*16*scale?
         * In acv_overlay_d3d12, ACV_FONT_CELL=32 with ACV_FONT_INNER=24 corresponds to
         * glyph height 16px at scale=1.0 -> cell_draw_px = 21.333f * scale, pad = 2.667f. */
        const float cell_px = (static_cast<float>(ACV_FONT_CELL_W) / 24.0f) * 16.0f * eff_scale;
        const float pad_px  = (static_cast<float>(ACV_FONT_PAD) / 24.0f) * 16.0f * eff_scale;
        float pen_x = x;
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
            int idx = static_cast<int>(*p) - ACV_FONT_FIRST;
            if (idx < 0 || idx >= ACV_FONT_COUNT) idx = 0;
            const float adv = (static_cast<float>(g_acv_font_adv16[idx]) / 16.0f) * eff_scale;
            if (idx != 0) {
                const float xoff = (static_cast<float>(g_acv_font_xoff16[idx]) / 16.0f) * eff_scale;
                SDL_Rect src{
                    (idx % 16) * ACV_FONT_CELL_W,
                    (idx / 16) * ACV_FONT_CELL_H,
                    ACV_FONT_CELL_W,
                    ACV_FONT_CELL_H
                };
                SDL_Rect dst{
                    static_cast<int>(std::round(pen_x - xoff)),
                    static_cast<int>(std::round(y - pad_px)),
                    static_cast<int>(std::round(cell_px)),
                    static_cast<int>(std::round(cell_px))
                };
                SDL_RenderCopy(renderer_, tex_, &src, &dst);
            }
            pen_x += adv;
        }
    }

private:
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* tex_ = nullptr;
};

/* Minimal strict JSON value extractor for our own overedv_builder.py --json lines */
std::string json_unescape(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\\' && i + 1 < raw.size()) {
            char n = raw[++i];
            if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else if (n == 't') out.push_back('\t');
            else if (n == '"' || n == '\\' || n == '/') out.push_back(n);
            else if (n == 'u' && i + 4 < raw.size()) {
                unsigned code = 0;
                if (std::sscanf(raw.c_str() + i + 1, "%4x", &code) == 1 && code < 128) {
                    out.push_back(static_cast<char>(code));
                }
                i += 4;
            } else {
                out.push_back(n);
            }
        } else {
            out.push_back(raw[i]);
        }
    }
    return out;
}

bool json_find_key_value_span(const std::string& obj, const std::string& key, size_t& val_pos)
{
    const std::string needle = "\"" + key + "\"";
    int depth = 0;
    bool in_str = false;
    for (size_t i = 0; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') {
            if (depth == 1 && obj.compare(i, needle.size(), needle) == 0) {
                size_t p = i + needle.size();
                while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t')) ++p;
                if (p < obj.size() && obj[p] == ':') {
                    ++p;
                    while (p < obj.size() && (obj[p] == ' ' || obj[p] == '\t')) ++p;
                    val_pos = p;
                    return true;
                }
            }
            in_str = true;
        } else if (c == '{' || c == '[') {
            ++depth;
        } else if (c == '}' || c == ']') {
            --depth;
        }
    }
    return false;
}

std::string json_get_object(const std::string& obj, const std::string& key)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size() || obj[p] != '{') return "";
    int depth = 0;
    bool in_str = false;
    for (size_t i = p; i < obj.size(); ++i) {
        char c = obj[i];
        if (in_str) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '{') ++depth;
        else if (c == '}') {
            if (--depth == 0) return obj.substr(p, i - p + 1);
        }
    }
    return "";
}

std::string json_get_string(const std::string& obj, const std::string& key, const std::string& def = "")
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size() || obj[p] != '"') return def;
    size_t i = p + 1;
    for (; i < obj.size(); ++i) {
        if (obj[i] == '\\') { ++i; continue; }
        if (obj[i] == '"') return json_unescape(obj.substr(p + 1, i - (p + 1)));
    }
    return def;
}

bool json_get_bool(const std::string& obj, const std::string& key, bool def = false)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size()) return def;
    if (obj.compare(p, 4, "true") == 0) return true;
    if (obj.compare(p, 5, "false") == 0) return false;
    return def;
}

double json_get_number(const std::string& obj, const std::string& key, double def = 0.0)
{
    size_t p = 0;
    if (!json_find_key_value_span(obj, key, p) || p >= obj.size()) return def;
    if (obj.compare(p, 4, "null") == 0) return def;
    char* endp = nullptr;
    double v = std::strtod(obj.c_str() + p, &endp);
    return (endp && endp != obj.c_str() + p) ? v : def;
}

#ifdef _WIN32
std::wstring utf8_to_wide(const std::string& s)
{
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8(const std::wstring& w)
{
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

/* Exact Windows CommandLineToArgvW quoting (handles spaces, quotes, and trailing backslashes) */
std::wstring quote_win_arg_w(const std::wstring& a)
{
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') {
            bs++;
        } else if (c == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
            bs = 0;
        } else {
            if (bs) { out.append(bs, L'\\'); bs = 0; }
            out.push_back(c);
        }
    }
    if (bs) out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

/* Native OS folder/file dialog (no shell interpolation!) */
std::string pick_os_path(bool pick_file, const std::string& title)
{
#ifdef _WIN32
    std::wstring wtitle = utf8_to_wide(title);
    if (pick_file) {
        std::vector<wchar_t> buf(32768, L'\0');
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.lpstrFile = buf.data();
        ofn.nMaxFile = static_cast<DWORD>(buf.size());
        ofn.lpstrTitle = wtitle.c_str();
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) return wide_to_utf8(buf.data());
        return "";
    } else {
        BROWSEINFOW bi{};
        bi.lpszTitle = wtitle.c_str();
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
        if (!pidl) return "";
        wchar_t buf[32768] = {};
        bool ok = SHGetPathFromIDListW(pidl, buf) != FALSE;
        CoTaskMemFree(pidl);
        return ok ? wide_to_utf8(buf) : "";
    }
#else
    struct DialogResult {
        bool launched = false;
        std::string path;
    };
    auto run_dialog = [](const std::vector<std::string>& argv) -> DialogResult {
        int pipefd[2];
        if (pipe(pipefd) != 0) return {false, ""};
        pid_t pid = fork();
        if (pid == 0) {
            close(pipefd[0]);
            dup2(pipefd[1], STDOUT_FILENO);
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
            close(pipefd[1]);
            std::vector<char*> cargv;
            cargv.reserve(argv.size() + 1);
            for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
            cargv.push_back(nullptr);
            execvp(cargv[0], cargv.data());
            _exit(127);
        }
        close(pipefd[1]);
        if (pid < 0) {
            close(pipefd[0]);
            return {false, ""};
        }
        std::string out;
        char buf[512];
        ssize_t n;
        while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
            out.append(buf, static_cast<size_t>(n));
        }
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        const int code = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        /* Exit 127 means execvp could not find the dialog binary; allow fallback.
         * Any other non-zero exit (e.g. 1 on Cancel) means the dialog ran and the user cancelled. */
        if (code == 127) return {false, ""};
        if (code != 0) return {true, ""};
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        return {true, out};
    };

    if (pick_file) {
        auto r = run_dialog({"kdialog", "--title", title, "--getopenfilename", "."});
        if (r.launched) return r.path;
        return run_dialog({"zenity", "--file-selection", "--title=" + title}).path;
    } else {
        auto r = run_dialog({"kdialog", "--title", title, "--getexistingdirectory", "."});
        if (r.launched) return r.path;
        return run_dialog({"zenity", "--file-selection", "--directory", "--title=" + title}).path;
    }
#endif
}

struct ScanState {
    bool loaded = false;
    bool disc_ok = false;
    std::string disc_path;
    std::string disc_msg = "Scanning...";

    bool eboot_ok = false;
    std::string eboot_status;
    std::string eboot_path;
    std::string eboot_msg = "Scanning...";

    bool fw_ok = false;
    std::string fw_status;
    std::string fw_path;
    std::string fw_msg = "Scanning...";

    bool rpcs3_needed = false;
    bool rpcs3_ok = true;
    std::string rpcs3_bin;
    std::string rpcs3_msg = "Scanning...";

    bool compiler_ok = false;
    std::string compiler_msg = "Scanning...";

    std::string rpcs3_save;
    std::string dlc_rap;
    bool already_built = false;
    bool can_build = false;
};

enum class ViewMode { Configure, Building, Done, Error };

struct SetupApp {
    /* CLI options */
    std::string python_bin =
#ifdef _WIN32
        "python";
#else
        "python3";
#endif
    std::string builder_script;
    std::string src_root;
    std::string ps3recomp_dir;
    std::string data_dir;

    /* User overrides */
    std::string override_disc;
    std::string override_eboot;
    std::string override_fw;
    std::string override_rpcs3;
    bool import_save = true;

    /* Live shared state */
    std::mutex mtx;
    ViewMode mode = ViewMode::Configure;
    ScanState scan;
    int step_index = 0;
    int step_total = 7;
    std::string step_name = "Preparing Game Files";
    std::string step_detail;
    double progress_frac = 0.0;
    double eta_s = -1.0;
    std::string progress_label;
    std::deque<std::string> logs;
    std::string error_msg;
    std::string error_detail;
    std::string done_module;
    std::atomic<bool> worker_running{false};
    std::atomic<bool> cancel_requested{false};
    std::thread worker_thread;
    std::mutex proc_mtx;
#ifndef _WIN32
    pid_t child_pgid = 0;
#else
    HANDLE child_job = nullptr;
    HANDLE child_proc = nullptr;
#endif

    void join_worker()
    {
        if (worker_thread.joinable()) {
            worker_thread.join();
        }
    }

    void shutdown()
    {
        kill_child();
        join_worker();
    }

    ~SetupApp()
    {
        shutdown();
    }

    void push_log_locked(const std::string& line)
    {
        if (line.empty()) return;
        logs.push_back(line);
        while (logs.size() > 200) logs.pop_front();
    }

    void kill_child()
    {
        std::lock_guard<std::mutex> plk(proc_mtx);
        cancel_requested.store(true);
#ifndef _WIN32
        if (child_pgid > 0) {
            kill(-child_pgid, SIGTERM);
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            kill(-child_pgid, SIGKILL);
        }
#else
        if (child_job) {
            TerminateJobObject(child_job, 1);
        } else if (child_proc) {
            TerminateProcess(child_proc, 1);
        }
#endif
    }

    std::vector<std::string> base_builder_argv(const char* mode_flag)
    {
        std::vector<std::string> argv = {
            python_bin, "-B", builder_script, mode_flag, "--json",
            "--data-dir", data_dir,
            "--src-root", src_root,
        };
        if (!ps3recomp_dir.empty()) {
            argv.push_back("--ps3recomp");
            argv.push_back(ps3recomp_dir);
        }
        if (!override_disc.empty()) {
            argv.push_back("--vfs-root");
            argv.push_back(override_disc);
        }
        if (!override_eboot.empty()) {
            argv.push_back("--eboot");
            argv.push_back(override_eboot);
        }
        if (!override_fw.empty()) {
            argv.push_back("--firmware");
            argv.push_back(override_fw);
        }
        if (!override_rpcs3.empty()) {
            argv.push_back("--rpcs3");
            argv.push_back(override_rpcs3);
        }
        if (std::strcmp(mode_flag, "--build") == 0 && import_save) {
            argv.push_back("--import-save");
        }
        return argv;
    }

    void handle_json_line(const std::string& line)
    {
        if (line.empty() || line[0] != '{') {
            std::lock_guard<std::mutex> lk(mtx);
            push_log_locked(line);
            return;
        }
        const std::string kind = json_get_string(line, "type");
        std::lock_guard<std::mutex> lk(mtx);
        if (kind == "scan") {
            ScanState s;
            s.loaded = true;
            const std::string d = json_get_object(line, "disc");
            s.disc_ok = json_get_bool(d, "ok");
            s.disc_path = json_get_string(d, "path");
            s.disc_msg = json_get_string(d, "message");

            const std::string eb = json_get_object(line, "eboot");
            s.eboot_ok = json_get_bool(eb, "ok");
            s.eboot_status = json_get_string(eb, "status");
            s.eboot_path = json_get_string(eb, "elf_path");
            if (s.eboot_path.empty()) s.eboot_path = json_get_string(eb, "bin_path");
            s.eboot_msg = json_get_string(eb, "message");

            const std::string fw = json_get_object(line, "firmware");
            s.fw_ok = json_get_bool(fw, "ok");
            s.fw_status = json_get_string(fw, "status");
            s.fw_path = json_get_string(fw, "dev_flash");
            s.fw_msg = json_get_string(fw, "message");

            const std::string rp = json_get_object(line, "rpcs3");
            s.rpcs3_needed = json_get_bool(rp, "needed");
            s.rpcs3_ok = json_get_bool(rp, "ok");
            s.rpcs3_bin = json_get_string(rp, "binary");
            s.rpcs3_msg = json_get_string(rp, "message");

            const std::string cp = json_get_object(line, "compiler");
            s.compiler_ok = json_get_bool(cp, "ok");
            s.compiler_msg = json_get_string(cp, "message");

            const std::string ex = json_get_object(line, "extras");
            s.rpcs3_save = json_get_string(ex, "rpcs3_save");
            s.dlc_rap = json_get_string(ex, "dlc_rap");

            s.already_built = json_get_bool(line, "already_built");
            s.can_build = json_get_bool(line, "can_build");
            scan = std::move(s);
        } else if (kind == "step") {
            step_index = static_cast<int>(json_get_number(line, "index", 0));
            step_total = std::max(1, static_cast<int>(json_get_number(line, "total", 7)));
            step_name = json_get_string(line, "name");
            step_detail = json_get_string(line, "detail");
            progress_frac = 0.0;
            eta_s = -1.0;
            push_log_locked("==> " + step_name + ": " + step_detail);
        } else if (kind == "progress") {
            progress_frac = std::clamp(json_get_number(line, "fraction", 0.0), 0.0, 1.0);
            eta_s = json_get_number(line, "eta_s", -1.0);
            progress_label = json_get_string(line, "label");
        } else if (kind == "log") {
            push_log_locked(json_get_string(line, "line"));
        } else if (kind == "done") {
            done_module = json_get_string(line, "game_module");
            progress_frac = 1.0;
            mode = ViewMode::Done;
        } else if (kind == "error") {
            error_msg = json_get_string(line, "message", "Setup failed");
            error_detail = json_get_string(line, "detail");
            if (!cancel_requested.load()) {
                mode = ViewMode::Error;
            }
        }
    }

    int run_builder_sync(const std::vector<std::string>& argv)
    {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE rd = nullptr, wr = nullptr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) return 1;
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

        std::wstring cmdline;
        for (size_t i = 0; i < argv.size(); ++i) {
            if (i) cmdline.push_back(L' ');
            cmdline += quote_win_arg_w(utf8_to_wide(argv[i]));
        }
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.hStdOutput = wr;
        si.hStdError = wr;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> mutable_cmd(cmdline.begin(), cmdline.end());
        mutable_cmd.push_back(L'\0');

        HANDLE job = CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        }

        BOOL ok = FALSE;
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                CloseHandle(wr);
                CloseHandle(rd);
                if (job) CloseHandle(job);
                return 1;
            }
            ok = CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                                CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi);
            if (ok) {
                if (job && !AssignProcessToJobObject(job, pi.hProcess)) {
                    CloseHandle(job);
                    job = nullptr;
                }
                child_job = job;
                child_proc = pi.hProcess;
                ResumeThread(pi.hThread);
            }
        }
        CloseHandle(wr);
        if (!ok) {
            CloseHandle(rd);
            if (job) CloseHandle(job);
            return 1;
        }
        std::string buf_line;
        char tmp[1024];
        DWORD nread = 0;
        while (ReadFile(rd, tmp, sizeof(tmp), &nread, nullptr) && nread > 0) {
            for (DWORD i = 0; i < nread; ++i) {
                if (tmp[i] == '\n') {
                    if (!buf_line.empty() && buf_line.back() == '\r') buf_line.pop_back();
                    handle_json_line(buf_line);
                    buf_line.clear();
                } else {
                    buf_line.push_back(tmp[i]);
                }
            }
        }
        if (!buf_line.empty()) handle_json_line(buf_line);
        CloseHandle(rd);
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD ec = 1;
        GetExitCodeProcess(pi.hProcess, &ec);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_proc = nullptr;
            child_job = nullptr;
        }
        if (job) CloseHandle(job);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return static_cast<int>(ec);
#else
        int pipefd[2];
        if (pipe(pipefd) != 0) return 1;
        pid_t pid = -1;
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            if (cancel_requested.load()) {
                close(pipefd[0]);
                close(pipefd[1]);
                return 1;
            }
            pid = fork();
            if (pid == 0) {
                setsid();
                close(pipefd[0]);
                dup2(pipefd[1], STDOUT_FILENO);
                dup2(pipefd[1], STDERR_FILENO);
                close(pipefd[1]);
                std::vector<char*> cargv;
                cargv.reserve(argv.size() + 1);
                for (const auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
                cargv.push_back(nullptr);
                execvp(cargv[0], cargv.data());
                _exit(127);
            }
            if (pid > 0) {
                child_pgid = pid;
            }
        }
        close(pipefd[1]);
        if (pid < 0) {
            close(pipefd[0]);
            return 1;
        }
        std::string buf_line;
        char tmp[1024];
        ssize_t nread = 0;
        while ((nread = read(pipefd[0], tmp, sizeof(tmp))) > 0) {
            for (ssize_t i = 0; i < nread; ++i) {
                if (tmp[i] == '\n') {
                    if (!buf_line.empty() && buf_line.back() == '\r') buf_line.pop_back();
                    handle_json_line(buf_line);
                    buf_line.clear();
                } else {
                    buf_line.push_back(tmp[i]);
                }
            }
        }
        if (!buf_line.empty()) handle_json_line(buf_line);
        close(pipefd[0]);
        int st = 0;
        waitpid(pid, &st, 0);
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            child_pgid = 0;
        }
        return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
#endif
    }

    void start_scan()
    {
        if (worker_running.exchange(true)) return;
        join_worker();
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            cancel_requested.store(false);
        }
        auto argv = base_builder_argv("--scan");
        worker_thread = std::thread([this, argv]() {
            int rc = run_builder_sync(argv);
            if (rc != 0) {
                std::lock_guard<std::mutex> lk(mtx);
                if (!scan.loaded) {
                    scan.loaded = true;
                    scan.disc_msg = "Auto-scan failed - install python3 (and clang + lld) and click Re-Scan";
                }
            }
            worker_running.store(false);
        });
    }

    void start_build()
    {
        if (worker_running.exchange(true)) return;
        join_worker();
        {
            std::lock_guard<std::mutex> plk(proc_mtx);
            cancel_requested.store(false);
        }
        {
            std::lock_guard<std::mutex> lk(mtx);
            mode = ViewMode::Building;
            step_index = 0;
            step_total = 7;
            step_name = "Preparing Game Files";
            step_detail = "Starting automated OveredV build...";
            progress_frac = 0.0;
            eta_s = -1.0;
            progress_label.clear();
            logs.clear();
            error_msg.clear();
            error_detail.clear();
        }
        auto argv = base_builder_argv("--build");
        worker_thread = std::thread([this, argv]() {
            int rc = run_builder_sync(argv);
            {
                std::lock_guard<std::mutex> lk(mtx);
                if (cancel_requested.load()) {
                    mode = ViewMode::Configure;
                } else if (rc != 0 && mode != ViewMode::Error) {
                    mode = ViewMode::Error;
                    if (error_msg.empty()) error_msg = "Build stopped with exit code " + std::to_string(rc);
                }
            }
            worker_running.store(false);
        });
    }
};

struct HitBox {
    int x, y, w, h;
    int action;
};

enum ActionId {
    ACT_NONE = 0,
    ACT_BROWSE_DISC,
    ACT_BROWSE_EBOOT,
    ACT_BROWSE_FW,
    ACT_BROWSE_RPCS3,
    ACT_TOGGLE_IMPORT_SAVE,
    ACT_RESCAN,
    ACT_START_BUILD,
    ACT_LAUNCH,
    ACT_CANCEL_BUILD,
    ACT_BACK_TO_SETUP,
    ACT_QUIT,
};

void render_frame(SDL_Renderer* r, const SdfFont& font, SetupApp& app,
                  int mx, int my, std::vector<HitBox>& hits)
{
    hits.clear();
    auto add_button = [&](int x, int y, int w, int h, const char* label, int act,
                          int style, bool enabled = true) {
        const bool hov = enabled && (mx >= x && mx < x + w && my >= y && my < y + h);
        if (enabled && act != ACT_NONE) hits.push_back({x, y, w, h, act});
        uint32_t bg = kColCard;
        uint32_t bd = kColBorder;
        uint32_t tc = kColText;
        if (!enabled) {
            bg = kColDisabled;
            bd = 0x2F3946FFu;
            tc = 0x5E6E7EFFu;
        } else if (style == 1) {
            /* Primary fiery-orange action button */
            bg = hov ? kColOrangeHot : kColOrange;
            bd = 0xFFB675FFu;
            tc = 0x0B0E12FFu;
        } else if (style == 2) {
            /* Danger / cancel */
            bg = hov ? 0x622426FFu : 0x3E181AFFu;
            bd = kColRed;
            tc = 0xFFD8D6FFu;
        } else if (hov) {
            bg = kColCardHover;
            bd = kColCyan;
            tc = 0xFFFFFFFFu;
        }
        fill_rect(r, x, y, w, h, bg);
        draw_border(r, x, y, w, h, bd);
        const float sc = (style == 1 && h >= 44) ? 1.15f : 0.92f;
        const float tw = font.measure(label, sc);
        const float tx = static_cast<float>(x) + (static_cast<float>(w) - std::min(tw, static_cast<float>(w - 16))) * 0.5f;
        const float ty = static_cast<float>(y) + (static_cast<float>(h) - 16.0f * sc) * 0.5f;
        font.draw(tx, ty, sc, tc, label, static_cast<float>(w - 16));
    };

    /* Clear full window (including letterbox margins when maximized) + ACV monitor bezel */
    set_col(r, kColBg);
    SDL_RenderClear(r);
    fill_rect(r, 0, 0, kWinW, kWinH, kColBg);
    fill_rect(r, 16, 16, kWinW - 32, kWinH - 32, kColBezel);
    draw_border(r, 16, 16, kWinW - 32, kWinH - 32, kColBorder);
    draw_brackets(r, 20, 20, kWinW - 40, kWinH - 40, 18, kColCyanDim);

    /* Header strip with sharp minimalist ACV "V" emblem */
    fill_rect(r, 28, 28, kWinW - 56, 66, kColPanel);
    draw_border(r, 28, 28, kWinW - 56, 66, kColBorder);
    draw_acv_v_mark(r, 40, 38, 46, 0xEAEAEAFFu);
    font.draw(100, 38, 1.45f, kColText, "OVEREDV");
    font.draw(224, 43, 0.95f, kColOrange, "// SETUP & RECOMPILER");
    font.draw(100, 68, 0.85f, kColTextDim,
              "Armored Core V (US BLUS30516 v01.03)  |  Clean-room local build - no game files bundled");
    font.draw(kWinW - 92, 46, 0.95f, kColCyan, "v0.1");

    std::lock_guard<std::mutex> lk(app.mtx);
    const bool busy = app.worker_running.load();

    if (app.mode == ViewMode::Configure) {
        font.draw(36, 106, 1.0f, kColCyan, "1. VERIFY YOUR COPY OF ARMORED CORE V");
        font.draw(36, 126, 0.84f, kColTextDim,
                  "If you already have Armored Core V v01.03 installed in RPCS3, everything is auto-detected below.");

        struct RowCard {
            const char* title;
            const char* expected;
            bool ok;
            bool warn;
            const char* badge;
            std::string detail;
            const char* btn;
            int act;
        };
        RowCard rows[5] = {
            {
                "Armored Core V Game Folder (US BLUS30516)",
                "Expected: Folder containing PS3_GAME/ (US disc dump, BLUS30516)",
                app.scan.disc_ok, false,
                app.scan.disc_ok ? "READY" : "MISSING",
                app.scan.disc_msg,
                "BROWSE FOLDER", ACT_BROWSE_DISC
            },
            {
                "Update 01.03 Patch Executable",
                "Expected: EBOOT.BIN or decrypted EBOOT.elf (from BLUS30516 Update 01.03)",
                app.scan.eboot_ok, app.scan.eboot_status == "encrypted",
                app.scan.eboot_status == "decrypted" ? "VERIFIED"
                    : (app.scan.eboot_status == "encrypted" ? "AUTO-DECRYPT" : "MISSING"),
                app.scan.eboot_msg,
                "BROWSE FILE", ACT_BROWSE_EBOOT
            },
            {
                "PS3 System Firmware",
                "Expected: dev_flash/ folder with libsre.sprx & libspurs_jq.sprx (or .prx)",
                app.scan.fw_ok, app.scan.fw_status == "encrypted",
                app.scan.fw_status == "decrypted" ? "READY"
                    : (app.scan.fw_status == "encrypted" ? "AUTO-DECRYPT" : "MISSING"),
                app.scan.fw_msg,
                "BROWSE FOLDER", ACT_BROWSE_FW
            },
            {
                "RPCS3 Emulator (Only if your files are still encrypted)",
                "Expected: rpcs3.AppImage / rpcs3 (Linux) or rpcs3.exe (Windows)",
                app.scan.rpcs3_ok, false,
                !app.scan.rpcs3_needed ? "NOT NEEDED" : (app.scan.rpcs3_ok ? "READY" : "REQUIRED"),
                app.scan.rpcs3_msg,
                "BROWSE RPCS3", ACT_BROWSE_RPCS3
            },
            {
                "Local C/C++ Compiler (clang + lld)",
                "Expected: System clang & lld (pacman -S clang lld / apt install clang lld)",
                app.scan.compiler_ok, false,
                app.scan.compiler_ok ? "READY" : "MISSING",
                app.scan.compiler_msg,
                nullptr, ACT_NONE
            },
        };

        for (int i = 0; i < 5; ++i) {
            const int ry = 148 + i * 74;
            fill_rect(r, 36, ry, kWinW - 72, 68, kColCard);
            draw_border(r, 36, ry, kWinW - 72, 68, rows[i].ok ? 0x2B4954FFu : 0x5B3538FFu);
            /* Status pill */
            uint32_t pill_col = rows[i].ok ? (rows[i].warn ? kColCyan : kColGreen) : kColRed;
            fill_rect(r, 46, ry + 20, 114, 28, 0x0B1016FFu);
            draw_border(r, 46, ry + 20, 114, 28, pill_col);
            const float bw = font.measure(rows[i].badge, 0.80f);
            font.draw(46.0f + (114.0f - std::min(bw, 106.0f)) * 0.5f, static_cast<float>(ry + 27),
                      0.80f, pill_col, rows[i].badge, 106.0f);

            const float text_max = rows[i].btn ? static_cast<float>(kWinW - 390) : static_cast<float>(kWinW - 230);
            font.draw(176, static_cast<float>(ry + 8), 0.94f, kColText, rows[i].title, text_max);
            font.draw(176, static_cast<float>(ry + 28), 0.78f, 0x7EC2D4FFu, rows[i].expected, text_max);
            font.draw(176, static_cast<float>(ry + 47), 0.78f, kColTextDim, rows[i].detail.c_str(), text_max);

            if (rows[i].btn) {
                add_button(kWinW - 186, ry + 17, 138, 34, rows[i].btn, rows[i].act, 0, !busy);
            }
        }

        /* Options bar: RPCS3 save import + data dir */
        const int oy = 526;
        fill_rect(r, 36, oy, kWinW - 72, 42, kColPanel);
        draw_border(r, 36, oy, kWinW - 72, 42, kColBorder);
        if (!app.scan.rpcs3_save.empty()) {
            hits.push_back({48, oy + 8, 280, 26, ACT_TOGGLE_IMPORT_SAVE});
            fill_rect(r, 50, oy + 12, 18, 18, 0x0B1016FFu);
            draw_border(r, 50, oy + 12, 18, 18, kColCyan);
            if (app.import_save) fill_rect(r, 54, oy + 16, 10, 10, kColOrange);
            font.draw(76, static_cast<float>(oy + 13), 0.88f, kColText, "Import my RPCS3 save data");
        } else {
            font.draw(50, static_cast<float>(oy + 14), 0.84f, kColTextDim,
                      "Optional: DLC .rap & saves are detected automatically from RPCS3.");
        }
        std::string dd = "Data folder: " + app.data_dir;
        font.draw(380, static_cast<float>(oy + 14), 0.80f, kColTextDim, dd.c_str(), static_cast<float>(kWinW - 430));

        /* Bottom primary actions */
        const int by = 584;
        add_button(36, by, 136, 48, busy ? "SCANNING..." : "RE-SCAN", ACT_RESCAN, 0, !busy);
        add_button(184, by, 110, 48, "QUIT", ACT_QUIT, 0, true);
        if (app.scan.already_built) {
            add_button(kWinW - 442, by, 176, 48, "REBUILD GAME", ACT_START_BUILD, 0, app.scan.can_build && !busy);
            add_button(kWinW - 254, by, 218, 48, "LAUNCH OVEREDV", ACT_LAUNCH, 1, !busy);
        } else {
            add_button(kWinW - 274, by, 238, 48, "BUILD & PLAY", ACT_START_BUILD, 1, app.scan.can_build && !busy);
        }
    } else if (app.mode == ViewMode::Building) {
        font.draw(36, 108, 1.05f, kColCyan, "2. RECOMPILING ARMORED CORE V LOCALLY");
        font.draw(36, 129, 0.85f, kColTextDim,
                  "This runs once on your PC (typically 2-6 minutes). Progress is cached if you cancel.");

        /* Left column: 7-step checklist */
        static const char* kSteps[7] = {
            "Preparing Game Files",
            "Lifting PPU Code",
            "Lifting Firmware Modules",
            "Lifting SPU Programs",
            "Compiling Game Module",
            "Linking Game Module",
            "Finalizing Setup",
        };
        fill_rect(r, 36, 158, 300, 314, kColPanel);
        draw_border(r, 36, 158, 300, 314, kColBorder);
        for (int i = 0; i < 7; ++i) {
            const int sy = 172 + i * 42;
            const bool done = (i < app.step_index);
            const bool curr = (i == app.step_index);
            uint32_t col = done ? kColGreen : (curr ? kColOrange : kColTextDim);
            const char* tag = done ? "[OK]" : (curr ? "[>>]" : "[  ]");
            font.draw(50, static_cast<float>(sy), 0.88f, col, tag);
            font.draw(94, static_cast<float>(sy), 0.90f, curr ? kColText : col, kSteps[i], 232.0f);
        }

        /* Right column: progress bar + live console log */
        fill_rect(r, 352, 158, kWinW - 388, 108, kColCard);
        draw_border(r, 352, 158, kWinW - 388, 108, kColBorder);
        font.draw(368, 170, 1.0f, kColText, app.step_name.c_str(), 540.0f);
        font.draw(368, 193, 0.82f, kColTextDim,
                  app.progress_label.empty() ? app.step_detail.c_str() : app.progress_label.c_str(),
                  540.0f);

        const int bar_x = 368, bar_y = 224, bar_w = kWinW - 420, bar_h = 26;
        fill_rect(r, bar_x, bar_y, bar_w, bar_h, 0x070A0EFFu);
        draw_border(r, bar_x, bar_y, bar_w, bar_h, kColCyanDim);
        const double overall = (static_cast<double>(app.step_index) + app.progress_frac) /
                               static_cast<double>(std::max(1, app.step_total));
        const int fill_w = static_cast<int>(std::round(std::clamp(overall, 0.0, 1.0) * (bar_w - 4)));
        fill_rect(r, bar_x + 2, bar_y + 2, fill_w, bar_h - 4, kColOrange);

        char pct_buf[64];
        if (app.eta_s >= 1.0) {
            int m = static_cast<int>(app.eta_s) / 60;
            int s = static_cast<int>(app.eta_s) % 60;
            std::snprintf(pct_buf, sizeof(pct_buf), "%d%%  |  ETA %dm %02ds",
                          static_cast<int>(std::round(overall * 100.0)), m, s);
        } else {
            std::snprintf(pct_buf, sizeof(pct_buf), "%d%%",
                          static_cast<int>(std::round(overall * 100.0)));
        }
        const float pw = font.measure(pct_buf, 0.86f);
        font.draw(static_cast<float>(bar_x + bar_w) - pw - 6.0f, 170.0f, 0.86f, kColCyan, pct_buf);

        /* Log box */
        fill_rect(r, 352, 278, kWinW - 388, 194, 0x080B0FFFu);
        draw_border(r, 352, 278, kWinW - 388, 194, kColBorder);
        font.draw(364, 286, 0.80f, kColCyanDim, "BUILD LOG");
        const int max_lines = 8;
        int start = std::max(0, static_cast<int>(app.logs.size()) - max_lines);
        for (int i = start; i < static_cast<int>(app.logs.size()); ++i) {
            const int ly = 308 + (i - start) * 19;
            font.draw(364, static_cast<float>(ly), 0.76f, kColTextDim,
                      app.logs[static_cast<size_t>(i)].c_str(), static_cast<float>(kWinW - 414));
        }

        add_button(kWinW - 216, 584, 180, 48, "CANCEL BUILD", ACT_CANCEL_BUILD, 2, true);
    } else if (app.mode == ViewMode::Done) {
        fill_rect(r, 64, 150, kWinW - 128, 360, kColCard);
        draw_border(r, 64, 150, kWinW - 128, 360, kColGreen);
        draw_brackets(r, 70, 156, kWinW - 140, 348, 22, kColGreen);

        draw_acv_v_mark(r, (kWinW - 84) / 2, 178, 84, 0xF0F0F0FFu);
        const char* hdr = "OVEREDV IS READY TO PLAY";
        font.draw((kWinW - font.measure(hdr, 1.45f)) * 0.5f, 284, 1.45f, kColGreen, hdr);
        const char* sub = "Your local Armored Core V game module compiled and verified cleanly.";
        font.draw((kWinW - font.measure(sub, 0.95f)) * 0.5f, 324, 0.95f, kColText, sub);
        const char* sub2 = "Next time you double-click OveredV, it will skip setup and launch straight into the game.";
        font.draw((kWinW - font.measure(sub2, 0.85f)) * 0.5f, 352, 0.85f, kColTextDim, sub2);
        if (!app.done_module.empty()) {
            std::string m = "Game module: " + app.done_module;
            font.draw(96, 396, 0.80f, kColCyanDim, m.c_str(), static_cast<float>(kWinW - 192));
        }
        add_button((kWinW - 280) / 2, 432, 280, 50, "LAUNCH OVEREDV", ACT_LAUNCH, 1, true);
        add_button(64, 584, 180, 48, "BACK TO SETUP", ACT_BACK_TO_SETUP, 0, true);
        add_button(kWinW - 184, 584, 120, 48, "CLOSE", ACT_QUIT, 0, true);
    } else {
        /* ViewMode::Error */
        fill_rect(r, 48, 130, kWinW - 96, 424, kColCard);
        draw_border(r, 48, 130, kWinW - 96, 424, kColRed);
        font.draw(72, 152, 1.25f, kColRed, "SETUP DID NOT FINISH");
        font.draw(72, 190, 0.95f, kColText, app.error_msg.c_str(), static_cast<float>(kWinW - 144));
        if (!app.error_detail.empty()) {
            font.draw(72, 220, 0.84f, kColAmber, app.error_detail.c_str(), static_cast<float>(kWinW - 144));
        }
        fill_rect(r, 72, 256, kWinW - 144, 274, 0x080B0FFFu);
        draw_border(r, 72, 256, kWinW - 144, 274, kColBorder);
        const int max_lines = 12;
        int start = std::max(0, static_cast<int>(app.logs.size()) - max_lines);
        for (int i = start; i < static_cast<int>(app.logs.size()); ++i) {
            font.draw(84, static_cast<float>(268 + (i - start) * 21), 0.76f, kColTextDim,
                      app.logs[static_cast<size_t>(i)].c_str(), static_cast<float>(kWinW - 168));
        }
        add_button(48, 584, 180, 48, "BACK TO SETUP", ACT_BACK_TO_SETUP, 0, true);
        add_button(kWinW - 248, 584, 200, 48, "RETRY BUILD", ACT_START_BUILD, 1, true);
    }

    SDL_RenderPresent(r);
}

} // namespace

int main(int argc, char** argv)
{
    SetupApp app;
    std::string screenshot_path;
    std::string mock_state;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](std::string& dst) {
            if (i + 1 < argc) dst = argv[++i];
        };
        if (a == "-h" || a == "--help") {
            std::printf("Usage: overedv-setup [--src-root DIR] [--ps3recomp DIR] [--data-dir DIR] [--python BIN]\n");
            return 0;
        } else if (a == "--python") need(app.python_bin);
        else if (a == "--builder") need(app.builder_script);
        else if (a == "--src-root") need(app.src_root);
        else if (a == "--ps3recomp") need(app.ps3recomp_dir);
        else if (a == "--data-dir") need(app.data_dir);
        else if (a == "--screenshot") need(screenshot_path);
        else if (a == "--mock-state") need(mock_state);
    }

    if (app.src_root.empty()) app.src_root = ".";
    if (app.builder_script.empty()) app.builder_script = app.src_root + "/scripts/overedv_builder.py";
    if (app.data_dir.empty()) {
        const char* e = std::getenv("OVEREDV_DATA_DIR");
        if (e && *e) app.data_dir = e;
        else {
#ifdef _WIN32
            const char* la = std::getenv("LOCALAPPDATA");
            app.data_dir = (la && *la) ? (std::string(la) + "\\OveredV") : ".\\OveredV";
#else
            const char* xdg = std::getenv("XDG_DATA_HOME");
            const char* home = std::getenv("HOME");
            if (xdg && *xdg) app.data_dir = std::string(xdg) + "/OveredV";
            else if (home && *home) app.data_dir = std::string(home) + "/.local/share/OveredV";
            else app.data_dir = "./OveredV";
#endif
        }
    }

    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        std::fprintf(stderr, "overedv-setup: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    int init_w = kWinW;
    int init_h = kWinH;
    if (screenshot_path.empty()) {
        SDL_Rect usable{};
        if (SDL_GetDisplayUsableBounds(0, &usable) == 0 && usable.w > 0 && usable.h > 0) {
            const int max_w = (usable.w * 85) / 100;
            const int max_h = (usable.h * 85) / 100;
            /* Open at a comfortable size on high-res Wayland/multi-monitor setups,
             * while staying cleanly within smaller displays like Steam Deck. */
            const double scale = std::min(
                std::min(static_cast<double>(max_w) / kWinW, static_cast<double>(max_h) / kWinH),
                1.25);
            if (scale > 0.5) {
                init_w = static_cast<int>(std::round(kWinW * scale));
                init_h = static_cast<int>(std::round(kWinH * scale));
            }
        }
    }

    const Uint32 win_flags = screenshot_path.empty()
        ? (SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI)
        : SDL_WINDOW_HIDDEN;
    SDL_Window* win = SDL_CreateWindow(
        "OveredV - Armored Core V Setup",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        init_w, init_h, win_flags);
    if (!win) {
        std::fprintf(stderr, "overedv-setup: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    if (screenshot_path.empty()) {
        SDL_SetWindowMinimumSize(win, 760, 520);
    }

    SDL_Renderer* renderer = SDL_CreateRenderer(
        win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) {
        renderer = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!renderer) {
        std::fprintf(stderr, "overedv-setup: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }
    SDL_RenderSetLogicalSize(renderer, kWinW, kWinH);

    SdfFont font;
    if (!font.init(renderer)) {
        std::fprintf(stderr, "overedv-setup: SDF font init failed\n");
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 1;
    }

    /* Headless visual verification mode (--screenshot <out.bmp> [--mock-state ...]) */
    if (!screenshot_path.empty()) {
        if (mock_state == "building") {
            app.mode = ViewMode::Building;
            app.step_index = 4;
            app.step_total = 7;
            app.step_name = "Compiling Game Module";
            app.step_detail = "176 translation units (14 parallel workers, FMA=ON)";
            app.progress_frac = 0.62;
            app.eta_s = 74.0;
            app.progress_label = "Compiled 109/176 (ppu_recomp_042.cpp)";
            app.logs.push_back("==> Preparing Game Files: BLUS30516 v01.03 verified");
            app.logs.push_back("==> Lifting PPU Code: 89,904 functions lifted");
            app.logs.push_back("==> Lifting SPU Programs: 24 images + 35 overlays + 1 JobChain");
            app.logs.push_back("==> Compiling Game Module: freestanding clang (-nostdlibinc)");
        } else if (mock_state == "done") {
            app.mode = ViewMode::Done;
            app.done_module = "~/.local/share/OveredV/overedv_game.so";
        } else {
            auto argv_scan = app.base_builder_argv("--scan");
            app.run_builder_sync(argv_scan);
        }
        std::vector<HitBox> hits;
        render_frame(renderer, font, app, -1, -1, hits);
        SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, kWinW, kWinH, 32, SDL_PIXELFORMAT_ARGB8888);
        if (surf) {
            SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
            SDL_SaveBMP(surf, screenshot_path.c_str());
            SDL_FreeSurface(surf);
        }
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return 0;
    }

    app.start_scan();

    int exit_code = 0;
    bool running = true;
    int mx = -1, my = -1;
    std::vector<HitBox> hits;

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) {
                app.kill_child();
                running = false;
            } else if (ev.type == SDL_MOUSEMOTION) {
                mx = ev.motion.x;
                my = ev.motion.y;
            } else if (ev.type == SDL_KEYDOWN &&
                       (ev.key.keysym.sym == SDLK_F11 ||
                        (ev.key.keysym.sym == SDLK_RETURN && (ev.key.keysym.mod & KMOD_ALT)))) {
                const Uint32 fl = SDL_GetWindowFlags(win);
                if (fl & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(win);
                else SDL_MaximizeWindow(win);
            } else if (ev.type == SDL_KEYDOWN && ev.key.keysym.sym == SDLK_ESCAPE) {
                std::lock_guard<std::mutex> lk(app.mtx);
                if (app.mode != ViewMode::Building) {
                    running = false;
                }
            } else if (ev.type == SDL_MOUSEBUTTONDOWN && ev.button.button == SDL_BUTTON_LEFT) {
                mx = ev.button.x;
                my = ev.button.y;
                int act = ACT_NONE;
                for (const auto& hb : hits) {
                    if (mx >= hb.x && mx < hb.x + hb.w && my >= hb.y && my < hb.y + hb.h) {
                        act = hb.action;
                        break;
                    }
                }
                if (act == ACT_BROWSE_DISC) {
                    std::string p = pick_os_path(false, "Select Armored Core V Folder (contains PS3_GAME/)");
                    if (!p.empty()) { app.override_disc = p; app.start_scan(); }
                } else if (act == ACT_BROWSE_EBOOT) {
                    std::string p = pick_os_path(true, "Select Update 01.03 EBOOT.BIN or decrypted EBOOT.elf");
                    if (!p.empty()) { app.override_eboot = p; app.start_scan(); }
                } else if (act == ACT_BROWSE_FW) {
                    std::string p = pick_os_path(false, "Select PS3 dev_flash Folder (contains libsre.sprx & libspurs_jq.sprx)");
                    if (!p.empty()) { app.override_fw = p; app.start_scan(); }
                } else if (act == ACT_BROWSE_RPCS3) {
                    std::string p = pick_os_path(true, "Select RPCS3 Emulator (rpcs3.AppImage / rpcs3 / rpcs3.exe)");
                    if (!p.empty()) { app.override_rpcs3 = p; app.start_scan(); }
                } else if (act == ACT_TOGGLE_IMPORT_SAVE) {
                    std::lock_guard<std::mutex> lk(app.mtx);
                    app.import_save = !app.import_save;
                } else if (act == ACT_RESCAN) {
                    app.start_scan();
                } else if (act == ACT_START_BUILD) {
                    app.start_build();
                } else if (act == ACT_CANCEL_BUILD) {
                    app.kill_child();
                } else if (act == ACT_BACK_TO_SETUP) {
                    {
                        std::lock_guard<std::mutex> lk(app.mtx);
                        app.mode = ViewMode::Configure;
                    }
                    app.start_scan();
                } else if (act == ACT_LAUNCH) {
                    exit_code = kExitLaunch;
                    running = false;
                } else if (act == ACT_QUIT) {
                    app.kill_child();
                    running = false;
                }
            }
        }

        render_frame(renderer, font, app, mx, my, hits);
        SDL_Delay(16);
    }

    app.shutdown();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return exit_code;
}
