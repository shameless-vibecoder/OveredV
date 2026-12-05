#include "acv_updater.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "shell32.lib")
#endif
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace acv {
namespace {
constexpr std::size_t max_response = 128U * 1024U;
constexpr std::string_view release_prefix =
    "https://github.com/shameless-vibecoder/OveredV/";
#ifndef _WIN32
constexpr const char* api_url =
    "https://api.github.com/repos/shameless-vibecoder/OveredV/releases/latest";
#endif
using Clock = std::chrono::steady_clock;

bool digit(char c) { return c >= '0' && c <= '9'; }
bool alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
int lexical(std::string_view a, std::string_view b) {
    return a < b ? -1 : (a > b ? 1 : 0);
}
bool numeric(std::string_view s) {
    if (s.empty()) return false;
    for (char c : s) if (!digit(c)) return false;
    return true;
}
int number_compare(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return lexical(a, b);
}
struct Version {
    std::array<std::string_view, 3> core;
    std::vector<std::string_view> pre;
};
bool identifiers(std::string_view s, bool prerelease,
                 std::vector<std::string_view>& out) {
    for (;;) {
        const auto dot = s.find('.');
        const auto part = s.substr(0, dot);
        if (part.empty()) return false;
        for (char c : part) if (!alpha(c) && !digit(c) && c != '-') return false;
        if (prerelease && numeric(part) && part.size() > 1 && part.front() == '0')
            return false;
        out.push_back(part);
        if (dot == std::string_view::npos) return true;
        s.remove_prefix(dot + 1);
    }
}
bool parse_version(std::string_view s, Version& v) {
    if (s.starts_with('v')) s.remove_prefix(1);
    const auto plus = s.find('+');
    if (plus != std::string_view::npos) {
        std::vector<std::string_view> build;
        if (!identifiers(s.substr(plus + 1), false, build)) return false;
        s = s.substr(0, plus);
    }
    const auto dash = s.find('-');
    if (dash != std::string_view::npos) {
        if (!identifiers(s.substr(dash + 1), true, v.pre)) return false;
        s = s.substr(0, dash);
    }
    for (std::size_t i = 0; i < v.core.size(); ++i) {
        const auto dot = s.find('.');
        if ((i < 2) == (dot == std::string_view::npos)) return false;
        const auto part = s.substr(0, dot);
        if (!numeric(part) || (part.size() > 1 && part.front() == '0')) return false;
        v.core[i] = part;
        if (i < 2) s.remove_prefix(dot + 1);
    }
    return true;
}

bool safe_url(std::string_view url) {
    const std::size_t scheme = url.starts_with("https://") ? 8U :
                               (url.starts_with("http://") ? 7U : 0U);
    if (scheme == 0 || url.size() <= scheme || url.size() > 8192) return false;
    const auto host_end = url.find_first_of("/?#", scheme);
    const auto authority = url.substr(scheme, host_end == std::string_view::npos
                                              ? host_end : host_end - scheme);
    if (authority.empty() || authority.front() == ':' || authority.find('@') !=
        std::string_view::npos) return false;
    for (char character : url) {
        const auto c = static_cast<unsigned char>(character);
        if (c <= 0x20 || c >= 0x7f) return false;
        // Conservative URL alphabet: rejects shell metacharacters even though
        // both launch paths pass the URL as a single argument without a shell.
        if (!alpha(static_cast<char>(c)) && !digit(static_cast<char>(c)) &&
            std::string_view("-._~:/?#%=+,").find(static_cast<char>(c)) ==
                std::string_view::npos) return false;
    }
    return true;
}

// Small, bounded recursive-descent JSON reader. Unknown fields are still fully
// validated; matching text inside nested objects or strings is never a field.
class Json {
public:
    explicit Json(std::string_view input) : text_(input) {}
    bool release(std::string& tag, std::string& url) {
        if (!take('{')) return false;
        bool got_tag = false, got_url = false;
        if (!take('}')) {
            do {
                std::string key;
                if (!string(key) || !take(':')) return false;
                if (key == "tag_name" || key == "html_url") {
                    bool& seen = key == "tag_name" ? got_tag : got_url;
                    if (seen || !string(key == "tag_name" ? tag : url)) return false;
                    seen = true;
                } else if (!value(1)) return false;
                if (take('}')) break;
                if (!take(',')) return false;
            } while (true);
        }
        whitespace();
        return pos_ == text_.size() && got_tag && got_url && !tag.empty() &&
               url.starts_with(release_prefix) && safe_url(url);
    }
private:
    std::string_view text_;
    std::size_t pos_ = 0;
    void whitespace() {
        while (pos_ < text_.size() &&
               std::string_view(" \t\r\n").find(text_[pos_]) != std::string_view::npos)
            ++pos_;
    }
    bool take(char c) {
        whitespace();
        if (pos_ == text_.size() || text_[pos_] != c) return false;
        ++pos_;
        return true;
    }
    bool hex4(std::uint32_t& result) {
        result = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos_ == text_.size()) return false;
            const char c = text_[pos_++];
            unsigned int n = 0;
            if (digit(c)) n = static_cast<unsigned int>(c - '0');
            else if (c >= 'a' && c <= 'f') n = static_cast<unsigned int>(c - 'a') + 10U;
            else if (c >= 'A' && c <= 'F') n = static_cast<unsigned int>(c - 'A') + 10U;
            else return false;
            result = result * 16U + n;
        }
        return true;
    }
    static void utf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7f) out += static_cast<char>(cp);
        else {
            if (cp > 0xffff) out += static_cast<char>(0xf0U | (cp >> 18U));
            else if (cp > 0x7ff) out += static_cast<char>(0xe0U | (cp >> 12U));
            else out += static_cast<char>(0xc0U | (cp >> 6U));
            if (cp > 0xffff) out += static_cast<char>(0x80U | ((cp >> 12U) & 0x3fU));
            if (cp > 0x7ff) out += static_cast<char>(0x80U | ((cp >> 6U) & 0x3fU));
            out += static_cast<char>(0x80U | (cp & 0x3fU));
        }
    }
    bool string(std::string& out) {
        if (!take('"')) return false;
        out.clear();
        while (pos_ < text_.size()) {
            const auto c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\') {
                if (pos_ == text_.size()) return false;
                const char escape = text_[pos_++];
                switch (escape) {
                case '"': case '\\': case '/': out += escape; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    std::uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xd800 && cp <= 0xdbff) {
                        if (text_.substr(pos_, 2) != "\\u") return false;
                        pos_ += 2;
                        std::uint32_t low = 0;
                        if (!hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
                        cp = 0x10000U + ((cp - 0xd800U) << 10U) + low - 0xdc00U;
                    } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
                    utf8(out, cp);
                    break;
                }
                default: return false;
                }
            } else if (c < 0x80) out += static_cast<char>(c);
            else {
                unsigned int remaining = 0;
                std::uint32_t cp = 0, minimum = 0;
                if (c >= 0xc2 && c <= 0xdf) { remaining = 1; cp = c & 0x1fU; minimum = 0x80; }
                else if (c >= 0xe0 && c <= 0xef) { remaining = 2; cp = c & 0x0fU; minimum = 0x800; }
                else if (c >= 0xf0 && c <= 0xf4) { remaining = 3; cp = c & 0x07U; minimum = 0x10000; }
                else return false;
                for (unsigned int i = 0; i < remaining; ++i) {
                    if (pos_ == text_.size()) return false;
                    const auto next = static_cast<unsigned char>(text_[pos_++]);
                    if ((next & 0xc0U) != 0x80U) return false;
                    cp = (cp << 6U) | (next & 0x3fU);
                }
                if (cp < minimum || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
                    return false;
                utf8(out, cp);
            }
        }
        return false;
    }
    bool value(unsigned int depth) {
        if (depth > 64) return false;
        whitespace();
        if (pos_ == text_.size()) return false;
        if (text_[pos_] == '"') { std::string ignored; return string(ignored); }
        if (take('{')) {
            if (take('}')) return true;
            do {
                std::string key;
                if (!string(key) || !take(':') || !value(depth + 1)) return false;
                if (take('}')) return true;
            } while (take(','));
            return false;
        }
        if (take('[')) {
            if (take(']')) return true;
            do {
                if (!value(depth + 1)) return false;
                if (take(']')) return true;
            } while (take(','));
            return false;
        }
        for (std::string_view literal : {"true", "false", "null"}) {
            if (text_.substr(pos_, literal.size()) == literal) {
                pos_ += literal.size();
                return true;
            }
        }
        if (text_[pos_] == '-') ++pos_;
        if (pos_ == text_.size() || !digit(text_[pos_])) return false;
        if (text_[pos_] == '0') ++pos_;
        else while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            const auto start = pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (start == pos_) return false;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            const auto start = pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (start == pos_) return false;
        }
        return true;
    }
};

#ifdef _WIN32
struct InternetHandle {
    HINTERNET handle;
    explicit InternetHandle(HINTERNET h) : handle(h) {}
    ~InternetHandle() { if (handle) WinHttpCloseHandle(handle); }
    InternetHandle(const InternetHandle&) = delete;
    InternetHandle& operator=(const InternetHandle&) = delete;
};
bool fetch(std::string& body, const std::atomic<bool>& stop) {
    HINTERNET raw = WinHttpOpen(L"OveredV-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!raw) raw = WinHttpOpen(L"OveredV-Updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    InternetHandle session(raw);
    if (!session.handle || !WinHttpSetTimeouts(session.handle, 3000, 3000, 3000, 3000))
        return false;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS,
                          &protocols, sizeof(protocols))) return false;
    InternetHandle connection(WinHttpConnect(session.handle, L"api.github.com",
                                              INTERNET_DEFAULT_HTTPS_PORT, 0));
    if (!connection.handle || stop.load()) return false;
    InternetHandle request(WinHttpOpenRequest(connection.handle, L"GET",
        L"/repos/shameless-vibecoder/OveredV/releases/latest", nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!request.handle) return false;
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY,
                          &redirect, sizeof(redirect))) return false;
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    if (stop.load() || !WinHttpSendRequest(request.handle,
            L"Accept: application/vnd.github+json\r\n", static_cast<DWORD>(-1L),
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || stop.load() ||
        !WinHttpReceiveResponse(request.handle, nullptr)) return false;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE |
                            WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &size, WINHTTP_NO_HEADER_INDEX) || status != 200)
        return false;
    std::array<char, 4096> buffer{};
    while (!stop.load() && Clock::now() < deadline) {
        DWORD read = 0;
        if (!WinHttpReadData(request.handle, buffer.data(),
                             static_cast<DWORD>(buffer.size()), &read)) return false;
        if (read == 0) return true;
        if (read > max_response - body.size()) return false;
        body.append(buffer.data(), read);
    }
    return false;
}
#else
// Prepare the environment before fork: no allocator or setenv calls in children
// of this multithreaded process. Match overedv_setup_gui.cpp's AppImage contract.
struct HostEnvironment {
    std::vector<std::string> entries;
    std::vector<char*> pointers;
    HostEnvironment() {
        const char* marker = std::getenv("OVEREDV_HAS_ORIG_LD_LIBRARY_PATH");
        const char* original = std::getenv("OVEREDV_ORIG_LD_LIBRARY_PATH");
        for (char** e = environ; *e; ++e) {
            std::string_view sv(*e);
            if (marker && sv.starts_with("LD_LIBRARY_PATH=")) continue;
            if (sv.starts_with("RPCN_PASSWORD=") || sv.starts_with("RPCN_TOKEN=")) continue;
            entries.emplace_back(*e);
        }
        if (marker && std::strcmp(marker, "1") == 0 && original && *original)
            entries.emplace_back(std::string("LD_LIBRARY_PATH=") + original);
        for (auto& entry : entries) pointers.push_back(entry.data());
        pointers.push_back(nullptr);
    }
};
// Keep bookkeeping descriptors out of stdin/stdout/stderr, even when the host
// application started with one or more standard descriptors closed.
int private_fd(int fd) {
    if (fd < 0 || fd > STDERR_FILENO) return fd;
    const int moved = fcntl(fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    close(fd);
    return moved;
}
bool make_pipe(int (&fds)[2]) {
    if (pipe(fds) != 0) return false;
    fds[0] = private_fd(fds[0]);
    fds[1] = private_fd(fds[1]);
    if (fds[0] < 0 || fds[1] < 0) {
        if (fds[0] >= 0) close(fds[0]);
        if (fds[1] >= 0) close(fds[1]);
        return false;
    }
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) == -1 ||
        fcntl(fds[1], F_SETFD, FD_CLOEXEC) == -1) {
        close(fds[0]); close(fds[1]); return false;
    }
    return true;
}
bool redirect_fd(int from, int to) {
    if (from == to) return fcntl(to, F_SETFD, 0) != -1;
    return dup2(from, to) != -1;
}
pid_t wait_child(pid_t pid, int* status, int options) {
    pid_t result;
    do { result = waitpid(pid, status, options); } while (result < 0 && errno == EINTR);
    return result;
}
bool fetch(std::string& body, const std::atomic<bool>& stop) {
    HostEnvironment environment;
    int fds[2];
    if (!make_pipe(fds)) return false;
    const int null_fd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
    if (null_fd < 0) { close(fds[0]); close(fds[1]); return false; }
    const pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        if (!redirect_fd(fds[1], STDOUT_FILENO) ||
            !redirect_fd(null_fd, STDIN_FILENO) || !redirect_fd(null_fd, STDERR_FILENO))
            _exit(127);
        if (fds[1] > STDERR_FILENO) close(fds[1]);
        if (null_fd > STDERR_FILENO) close(null_fd);
        environ = environment.pointers.data();
        const char* args[] = {"curl", "-fsSL", "--connect-timeout", "3", "--max-time", "4",
            "-A", "OveredV-Updater", "-H", "Accept: application/vnd.github+json", api_url, nullptr};
        execvp(args[0], const_cast<char* const*>(args));
        _exit(127);
    }
    close(fds[1]); close(null_fd);
    if (pid < 0) { close(fds[0]); return false; }
    bool ok = fcntl(fds[0], F_SETFL, O_NONBLOCK) != -1;
    bool eof = false, reaped = false, owned = true;
    int status = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(4);
    std::array<char, 4096> buffer{};
    while (ok && !stop.load() && Clock::now() < deadline) {
        if (!eof) {
            pollfd descriptor{fds[0], POLLIN, 0};
            const int ready = poll(&descriptor, 1, 25);
            if (ready < 0 && errno != EINTR) { ok = false; break; }
            if (ready > 0) {
                const ssize_t count = read(fds[0], buffer.data(), buffer.size());
                if (count > 0) {
                    const auto bytes = static_cast<std::size_t>(count);
                    if (bytes > max_response - body.size()) { ok = false; break; }
                    body.append(buffer.data(), bytes);
                } else if (count == 0) eof = true;
                else if (errno != EINTR && errno != EAGAIN) { ok = false; break; }
            }
        } else std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!reaped) {
            const pid_t result = wait_child(pid, &status, WNOHANG);
            if (result == pid) reaped = true;
            else if (result < 0) {
                // A host SIGCHLD handler may have reaped the child. Never signal
                // that PID after ownership has been lost; it could be reused.
                owned = false;
                ok = false;
                break;
            }
        }
        if (eof && reaped) break;
    }
    close(fds[0]);
    if (!reaped && owned) {
        kill(pid, SIGKILL);
        reaped = wait_child(pid, &status, 0) == pid;
    }
    return ok && !stop.load() && eof && reaped && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

struct Updater {
    std::mutex lifecycle;
    std::mutex status_mutex;
    UpdateStatus status;
    std::atomic<bool> stop{false};
    bool started = false;
    std::thread worker;
    void shutdown() {
        std::lock_guard lock(lifecycle);
        stop.store(true);
        if (worker.joinable()) worker.join();
    }
    ~Updater() { shutdown(); }
};
Updater& updater() { static Updater instance; return instance; }
} // namespace

int updater_compare_versions(const std::string& a, const std::string& b) {
    Version av, bv;
    const bool a_valid = parse_version(a, av), b_valid = parse_version(b, bv);
    if (!a_valid || !b_valid) {
        if (a_valid != b_valid) return a_valid ? 1 : -1;
        return lexical(a, b);
    }
    for (std::size_t i = 0; i < av.core.size(); ++i) {
        const int comparison = number_compare(av.core[i], bv.core[i]);
        if (comparison != 0) return comparison;
    }
    if (av.pre.empty() != bv.pre.empty()) return av.pre.empty() ? 1 : -1;
    for (std::size_t i = 0; i < av.pre.size() && i < bv.pre.size(); ++i) {
        const bool an = numeric(av.pre[i]), bn = numeric(bv.pre[i]);
        const int comparison = an != bn ? (an ? -1 : 1) :
            (an ? number_compare(av.pre[i], bv.pre[i]) : lexical(av.pre[i], bv.pre[i]));
        if (comparison != 0) return comparison;
    }
    return av.pre.size() < bv.pre.size() ? -1 : (av.pre.size() > bv.pre.size() ? 1 : 0);
}

bool updater_parse_github_release_json(const std::string& json,
                                       std::string& out_tag, std::string& out_html_url) {
    std::string tag, url;
    const bool ok = json.size() <= max_response && Json(json).release(tag, url);
    out_tag.clear(); out_html_url.clear();
    if (!ok || &out_tag == &out_html_url) return false;
    out_tag = std::move(tag); out_html_url = std::move(url);
    return true;
}

void updater_start_check(const char* current_version, bool enabled) {
    if (!enabled) return;
    auto& state = updater();
    std::lock_guard lifecycle_lock(state.lifecycle);
    if (state.started || state.stop.load()) return;
    state.started = true;
    {
        std::lock_guard status_lock(state.status_mutex);
        state.status.current_version = current_version ? current_version : "";
        state.status.state = UpdateStatus::Checking;
    }
    try {
        state.worker = std::thread([&state] {
            UpdateStatus result;
            {
                std::lock_guard lock(state.status_mutex);
                result.current_version = state.status.current_version;
            }
            result.state = UpdateStatus::Failed;
            try {
                std::string body, tag, url;
                Version current, latest;
                if (fetch(body, state.stop) &&
                    updater_parse_github_release_json(body, tag, url) &&
                    parse_version(result.current_version, current) && parse_version(tag, latest)) {
                    result.latest_version = std::move(tag);
                    result.release_url = std::move(url);
                    result.state = updater_compare_versions(result.current_version,
                        result.latest_version) < 0 ? UpdateStatus::UpdateAvailable : UpdateStatus::UpToDate;
                }
            } catch (...) { /* A failed check must never terminate the application. */ }
            std::lock_guard lock(state.status_mutex);
            state.status = std::move(result);
        });
    } catch (...) {
        std::lock_guard lock(state.status_mutex);
        state.status.state = UpdateStatus::Failed;
    }
}
UpdateStatus updater_get_status() {
    auto& state = updater();
    std::lock_guard lock(state.status_mutex);
    return state.status;
}
void updater_shutdown() { updater().shutdown(); }

bool open_url_external(const char* url) {
    if (!url || !safe_url(url)) return false;
#ifdef _WIN32
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, nullptr, 0);
    if (length <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, url, -1, wide.data(), length))
        return false;
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", wide.c_str(),
                                                 nullptr, nullptr, SW_SHOWNORMAL)) > 32;
#else
    HostEnvironment environment;
    int error_pipe[2];
    if (!make_pipe(error_pipe)) return false;
    const int null_fd = private_fd(open("/dev/null", O_RDWR | O_CLOEXEC));
    if (null_fd < 0) { close(error_pipe[0]); close(error_pipe[1]); return false; }
    const pid_t pid = fork();
    if (pid == 0) {
        close(error_pipe[0]);
        if (setsid() >= 0) {
            const pid_t grandchild = fork();
            if (grandchild > 0) _exit(0);
            if (grandchild == 0) {
                if (redirect_fd(null_fd, STDIN_FILENO) && redirect_fd(null_fd, STDOUT_FILENO) &&
                    redirect_fd(null_fd, STDERR_FILENO)) {
                    if (null_fd > STDERR_FILENO) close(null_fd);
                    environ = environment.pointers.data();
                    const char* args[] = {"xdg-open", url, nullptr};
                    execvp(args[0], const_cast<char* const*>(args));
                }
            }
        }
        const char error = 1;
        const auto ignored = write(error_pipe[1], &error, 1);
        (void)ignored;
        _exit(127);
    }
    close(error_pipe[1]); close(null_fd);
    if (pid < 0) { close(error_pipe[0]); return false; }
    int status = 0;
    const bool reaped = wait_child(pid, &status, 0) == pid;
    char error = 0;
    ssize_t count;
    do { count = read(error_pipe[0], &error, 1); } while (count < 0 && errno == EINTR);
    close(error_pipe[0]);
    return reaped && WIFEXITED(status) && WEXITSTATUS(status) == 0 && count == 0;
#endif
}
} // namespace acv
