#include "acv_tactical_map.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <utility>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#ifdef _MSC_VER
#pragma comment(lib, "winhttp.lib")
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
using Clock = std::chrono::steady_clock;
constexpr size_t max_response = 128U * 1024U;
bool digit(char c) { return c >= '0' && c <= '9'; }
class Json {
    std::string_view text_;
    size_t pos_ = 0;
    void whitespace() {
        while (pos_ < text_.size() && std::string_view(" \t\r\n").find(text_[pos_]) != std::string_view::npos) ++pos_;
    }
    bool take(char c) {
        whitespace();
        if (pos_ == text_.size() || text_[pos_] != c) return false;
        ++pos_; return true;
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

    bool number(std::string_view& token, bool integer) {
        whitespace();
        const size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
        if (pos_ == text_.size() || !digit(text_[pos_])) return false;
        if (text_[pos_] == '0') ++pos_;
        else while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
        if (!integer && pos_ < text_.size() && text_[pos_] == '.') {
            const size_t first = ++pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (first == pos_) return false;
        }
        if (!integer && pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            const size_t first = pos_;
            while (pos_ < text_.size() && digit(text_[pos_])) ++pos_;
            if (first == pos_) return false;
        }
        token = text_.substr(start, pos_ - start); return true;
    }
    template<class T> bool count(T& out) {
        std::string_view token;
        if (!number(token, true)) return false;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), out);
        return result.ec == std::errc{} && result.ptr == token.data() + token.size() && out >= 0;
    }
    bool coordinate(float& out, double limit) {
        std::string_view token;
        if (!number(token, false)) return false;
        double value = 0;
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
        if (result.ec != std::errc{} || result.ptr != token.data() + token.size() ||
            !std::isfinite(value) || value < -limit || value > limit) return false;
        out = static_cast<float>(value); return true;
    }
    bool region(MapRegionDot& dot) {
        if (!take('{')) return false;
        unsigned seen = 0;
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            unsigned bit = key == "region" ? 1 : key == "lat" ? 2 : key == "lon" ? 4 :
                key == "pilots" ? 8 : key == "open_rooms" ? 16 : key == "in_match" ? 32 : 0;
            if (!bit || (seen & bit)) return false;
            seen |= bit;
            bool ok = false;
            switch (bit) {
            case 1: ok = string(dot.region) && dot.region.size() <= 64; break;
            case 2: ok = coordinate(dot.lat, 90); break;
            case 4: ok = coordinate(dot.lon, 180); break;
            case 8: ok = count(dot.pilots); break;
            case 16: ok = count(dot.open_rooms); break;
            case 32: ok = count(dot.in_match); break;
            }
            if (!ok) return false;
            if (take('}')) return seen == 63;
        } while (take(','));
        return false;
    }
    bool regions(std::vector<MapRegionDot>& dots) {
        if (!take('[')) return false;
        if (take(']')) return true;
        do {
            if (dots.size() == 128) return false;
            MapRegionDot dot;
            if (!region(dot)) return false;
            dots.push_back(std::move(dot));
            if (take(']')) return true;
        } while (take(','));
        return false;
    }
public:
    explicit Json(std::string_view text) : text_(text) {}
    bool parse(TacticalMapSnapshot& out) {
        if (!take('{')) return false;
        unsigned seen = 0;
        do {
            std::string key;
            if (!string(key) || !take(':')) return false;
            unsigned bit = key == "updated_unix" ? 1 : key == "total_pilots" ? 2 :
                key == "open_rooms" ? 4 : key == "in_match" ? 8 : key == "regions" ? 16 : 0;
            if (!bit || (seen & bit)) return false;
            seen |= bit;
            bool ok = false;
            switch (bit) {
            case 1: ok = count(out.updated_unix); break;
            case 2: ok = count(out.total_pilots); break;
            case 4: ok = count(out.open_rooms); break;
            case 8: ok = count(out.in_match); break;
            case 16: ok = regions(out.regions); break;
            }
            if (!ok) return false;
            if (take('}')) { whitespace(); return seen == 31 && pos_ == text_.size(); }
        } while (take(','));
        return false;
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
// Async WinHTTP lets the worker enforce one total deadline and safely cancel
// outstanding I/O. Callback state survives cancellation until HANDLE_CLOSING.
struct HttpCompletion {
    std::array<char, 4096> buffer{};
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic<DWORD> status{0}, bytes{0};
    ~HttpCompletion() { if (event) CloseHandle(event); }
};
void CALLBACK http_complete(HINTERNET, DWORD_PTR context, DWORD status, void*, DWORD bytes) {
    if (!context) return;
    auto* owner = reinterpret_cast<std::shared_ptr<HttpCompletion>*>(context);
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) { delete owner; return; }
    if (status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE ||
        status == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE ||
        status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE ||
        status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
        const auto completion = *owner;
        completion->bytes.store(bytes);
        completion->status.store(status);
        SetEvent(completion->event);
    }
}
bool fetch(const std::string& url, std::string& body, const std::atomic<bool>& stop) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    const std::wstring wide(url.begin(), url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts)) return false;
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    HINTERNET raw = WinHttpOpen(L"OveredV-TacticalMap", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    if (!raw) raw = WinHttpOpen(L"OveredV-TacticalMap", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC);
    InternetHandle session(raw);
    if (!session.handle || !WinHttpSetTimeouts(session.handle, 5000, 5000, 5000, 5000)) return false;
    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
    if (!WinHttpSetOption(session.handle, WINHTTP_OPTION_SECURE_PROTOCOLS,
                         &protocols, sizeof(protocols))) return false;
    InternetHandle connection(WinHttpConnect(session.handle, host.c_str(), parts.nPort, 0));
    if (!connection.handle) return false;
    const auto completion = std::make_shared<HttpCompletion>();
    if (!completion->event) return false;
    // Declared after completion, so it closes before the worker's state reference.
    InternetHandle request(WinHttpOpenRequest(connection.handle, L"GET", L"/api/map", nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0));
    if (!request.handle) return false;
    DWORD disabled = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) return false;
    DWORD autologon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_AUTOLOGON_POLICY,
                         &autologon, sizeof(autologon))) return false;
    auto callback_owner = std::make_unique<std::shared_ptr<HttpCompletion>>(completion);
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(callback_owner.get());
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_CONTEXT_VALUE,
                         &context, sizeof(context))) return false;
    if (WinHttpSetStatusCallback(request.handle, http_complete,
        WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
        0) == WINHTTP_INVALID_STATUS_CALLBACK) return false;
    callback_owner.release(); // HANDLE_CLOSING releases the callback's reference.
    const auto wait = [&](DWORD expected) {
        while (!stop.load() && Clock::now() < deadline) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
            const DWORD timeout = static_cast<DWORD>(std::clamp<int64_t>(left, 1, 25));
            const DWORD result = WaitForSingleObject(completion->event, timeout);
            if (result == WAIT_OBJECT_0) return completion->status.load() == expected;
            if (result != WAIT_TIMEOUT) return false;
        }
        return false;
    };
    const auto started = [](BOOL result) { return result || GetLastError() == ERROR_IO_PENDING; };
    if (stop.load() || !started(WinHttpSendRequest(request.handle,
        L"Accept: application/json\r\nCache-Control: no-store\r\n", static_cast<DWORD>(-1L),
        WINHTTP_NO_REQUEST_DATA, 0, 0, context)) || !wait(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) ||
        !started(WinHttpReceiveResponse(request.handle, nullptr)) ||
        !wait(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE)) return false;
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) || status != 200) return false;
    // Async reads may still own their buffer after a deadline. Keep it in the
    // callback state rather than in the returning worker's stack frame.
    for (;;) {
        if (!started(WinHttpReadData(request.handle, completion->buffer.data(),
                static_cast<DWORD>(completion->buffer.size()), nullptr)) ||
            !wait(WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return false;
        const DWORD bytes = completion->bytes.load();
        if (!bytes) return true;
        if (bytes > max_response - body.size()) return false;
        body.append(completion->buffer.data(), bytes);
    }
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
            if (marker && std::string_view(*e).starts_with("LD_LIBRARY_PATH=")) continue;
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
bool fetch(const std::string& url, std::string& body, const std::atomic<bool>& stop) {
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
        const char* args[] = {"curl", "-q", "-fsS", "--proto", "=http,https", "--connect-timeout", "5",
            "--max-time", "5", "--max-filesize", "131072", "-A", "OveredV-TacticalMap",
            "-H", "Accept: application/json", "-H", "Cache-Control: no-store", "--", url.c_str(), nullptr};
        execvp(args[0], const_cast<char* const*>(args));
        _exit(127);
    }
    close(fds[1]); close(null_fd);
    if (pid < 0) { close(fds[0]); return false; }
    bool ok = fcntl(fds[0], F_SETFL, O_NONBLOCK) != -1;
    bool eof = false, reaped = false, owned = true;
    int status = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(5);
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

struct Client {
    std::mutex mutex;
    std::condition_variable cv;
    TacticalMapSnapshot snapshot;
    std::map<std::string, Clock::time_point> attempts;
    std::string selected, pending;
    uint64_t generation = 0;
    std::atomic<bool> stop{false};
    std::thread worker;
    void run() {
        std::unique_lock lock(mutex);
        while (!stop.load()) {
            cv.wait(lock, [&] { return stop.load() || !pending.empty(); });
            if (stop.load()) break;
            const auto url = std::exchange(pending, {});
            const auto ticket = generation;
            attempts[url] = Clock::now();
            lock.unlock();
            TacticalMapSnapshot result;
            try {
                std::string body;
                if (!fetch(url, body, stop)) result.error = "Map request failed";
                else if (!tactical_map_parse_json(body, result)) result.error = "Invalid map response";
            } catch (...) { result = {}; result.error = "Map request failed"; }
            lock.lock();
            if (generation == ticket) snapshot = std::move(result);
        }
    }
    ~Client() {
        stop.store(true); cv.notify_one();
        if (worker.joinable()) worker.join();
    }
};
Client& client() { static Client value; return value; }
} // namespace

bool tactical_map_parse_json(const std::string& text, TacticalMapSnapshot& out) {
    TacticalMapSnapshot parsed;
    const bool ok = text.size() <= max_response && Json(text).parse(parsed);
    out = ok ? std::move(parsed) : TacticalMapSnapshot{};
    out.valid = ok;
    return ok;
}

bool tactical_map_build_url(const std::string& host, int port, bool https, std::string& out) {
    // Copy first so callers may use the same string for input and output.
    const std::string name = host;
    out.clear();
    if (name.empty() || name.size() > 253 || (!https && (port < 1 || port > 65535))) return false;
    if (name.front() == '[') {
        if (name.back() != ']' || name.size() < 4) return false;
        // IPv6 only: eight hex groups, optionally one compressed run. No zone IDs.
        auto address = std::string_view(name).substr(1, name.size() - 2);
        const auto compression = address.find("::");
        if (compression != std::string_view::npos && address.find("::", compression + 2) != std::string_view::npos) return false;
        unsigned groups = 0;
        size_t pos = 0;
        while (pos < address.size()) {
            if (address[pos] == ':') { ++pos; continue; }
            const size_t start = pos;
            while (pos < address.size() && address[pos] != ':') {
                const char c = address[pos++];
                if (!digit(c) && !(c >= 'a' && c <= 'f') && !(c >= 'A' && c <= 'F')) return false;
            }
            if (pos - start > 4) return false;
            ++groups;
        }
        if (compression == std::string_view::npos) {
            if (groups != 8 || address.front() == ':' || address.back() == ':') return false;
        } else if (groups >= 8 || address.find(":::") != std::string_view::npos ||
                   (address.front() == ':' && !address.starts_with("::")) ||
                   (address.back() == ':' && !address.ends_with("::"))) return false;
    } else {
        size_t length = 0;
        char previous = 0;
        for (char c : name) {
            if (c == '.') {
                if (!length || previous == '-') return false;
                length = 0;
            } else {
                if (!digit(c) && !(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && c != '-') return false;
                if ((!length && c == '-') || ++length > 63) return false;
            }
            previous = c;
        }
        if (previous == '-') return false;
    }
    out = (https ? "https://" : "http://") + name + (https ? "" : ":" + std::to_string(port)) + "/api/map";
    return true;
}

void tactical_map_project(float lon, float lat, float x, float y, float w, float h,
                          float& out_x, float& out_y) {
    const auto axis = [](float origin, float extent, double t) {
        if (!std::isfinite(origin)) origin = 0;
        if (!std::isfinite(extent) || extent < 0) extent = 0;
        const double end = std::min(double(origin) + extent, double(std::numeric_limits<float>::max()));
        return static_cast<float>(std::clamp(double(origin) + (end - origin) * t, double(origin), end));
    };
    if (!std::isfinite(lon)) lon = 0;
    if (!std::isfinite(lat)) lat = 0;
    out_x = axis(x, w, (std::clamp(double(lon), -180.0, 180.0) + 180.0) / 360.0);
    out_y = axis(y, h, (90.0 - std::clamp(double(lat), -90.0, 90.0)) / 180.0);
}

void tactical_map_start_fetch(const std::string& host, int port, bool https) {
    std::string url;
    const bool valid = tactical_map_build_url(host, port, https, url);
    auto& state = client();
    std::lock_guard lock(state.mutex);
    if (!valid) {
        if (state.snapshot.error != "Invalid map host or port") {
            ++state.generation; state.selected.clear(); state.pending.clear();
            state.snapshot = {}; state.snapshot.error = "Invalid map host or port";
        }
        return;
    }
    if (state.selected != url) {
        ++state.generation; state.selected = url; state.pending.clear(); state.snapshot = {};
    }
    const auto now = Clock::now();
    for (auto it = state.attempts.begin(); it != state.attempts.end();) {
        if (now - it->second >= std::chrono::seconds(15)) it = state.attempts.erase(it);
        else ++it;
    }
    if (state.attempts.contains(url)) return;
    // Bound retained host history even if a caller supplies arbitrary hosts per frame.
    if (state.attempts.size() >= 128) return;
    state.attempts[url] = now;
    ++state.generation;
    state.pending = url;
    state.snapshot.loading = true; state.snapshot.error.clear();
    try {
        if (!state.worker.joinable()) state.worker = std::thread([&state] { state.run(); });
        state.cv.notify_one();
    } catch (...) {
        state.pending.clear(); state.snapshot.loading = false; state.snapshot.error = "Cannot start map worker";
    }
}
void tactical_map_clear() {
    auto& state = client();
    std::lock_guard lock(state.mutex);
    ++state.generation; state.selected.clear(); state.pending.clear(); state.snapshot = {};
}
TacticalMapSnapshot tactical_map_snapshot() {
    auto& state = client();
    std::lock_guard lock(state.mutex);
    return state.snapshot;
}

namespace {
// Schematic coastlines in lon/lat degrees, closed per continent/island.
// Original hand-authored geometry; no map service, tiles, or geolocation lookup.
static constexpr MapPolyPoint north_america[] = {
    {-168, 72}, {-150, 71}, {-140, 69}, {-130, 70}, {-118, 75},
    {-100, 78}, {-82, 73}, {-64, 60}, {-56, 52}, {-65, 45},
    {-74, 41}, {-81, 25}, {-87, 30}, {-97, 26}, {-87, 16},
    {-78, 9}, {-83, 8}, {-94, 16}, {-105, 21}, {-114, 28},
    {-117, 33}, {-124, 42}, {-129, 52}, {-140, 60}, {-151, 60},
    {-163, 55}, {-168, 60}, {-160, 65}, {-168, 72}
};
static constexpr MapPolyPoint south_america[] = {
    {-81, 12}, {-71, 12}, {-60, 8}, {-50, 2}, {-35, -5},
    {-39, -16}, {-44, -23}, {-50, -29}, {-54, -36}, {-66, -55},
    {-73, -50}, {-75, -39}, {-71, -29}, {-75, -15}, {-81, -5},
    {-78, 2}, {-81, 12}
};
static constexpr MapPolyPoint europe[] = {
    {-10, 36}, {-9, 43}, {-2, 44}, {-5, 49}, {2, 51},
    {8, 55}, {5, 59}, {14, 70}, {28, 71}, {32, 65},
    {25, 60}, {30, 55}, {40, 47}, {29, 41}, {24, 35},
    {20, 40}, {18, 45}, {15, 41}, {12, 45}, {7, 44},
    {3, 42}, {-1, 37}, {-10, 36}
};
static constexpr MapPolyPoint africa[] = {
    {-17, 15}, {-17, 23}, {-10, 30}, {-5, 36}, {10, 37},
    {20, 33}, {32, 31}, {35, 23}, {43, 12}, {51, 12},
    {43, 0}, {40, -12}, {34, -25}, {20, -35}, {16, -28},
    {12, -17}, {9, 0}, {1, 5}, {-10, 5}, {-17, 15}
};
static constexpr MapPolyPoint asia[] = {
    {32, 65}, {40, 70}, {60, 70}, {90, 77}, {113, 73},
    {140, 72}, {170, 65}, {179, 62}, {170, 55}, {157, 51},
    {163, 58}, {148, 59}, {140, 48}, {132, 43}, {129, 35},
    {121, 40}, {122, 30}, {114, 22}, {109, 19}, {107, 10},
    {103, 1}, {100, 8}, {98, 16}, {91, 22}, {81, 6},
    {75, 15}, {68, 24}, {57, 25}, {51, 15}, {43, 12},
    {35, 30}, {29, 41}, {40, 47}, {30, 55}, {32, 65}
};
static constexpr MapPolyPoint japan[] = {
    {130, 31}, {132, 34}, {135, 35}, {140, 40}, {141, 45}, {145, 44}, {144, 41}, {141, 39}, {140, 36}, {136, 34}, {133, 33}, {130, 31}
};
static constexpr MapPolyPoint uk[] = {
    {-6, 50}, {-5, 54}, {-6, 58}, {-3, 59}, {0, 53}, {1, 51}, {-6, 50}
};
static constexpr MapPolyPoint australia[] = {
    {113, -22}, {114, -34}, {125, -34}, {132, -32}, {139, -38}, {149, -38}, {153, -28}, {146, -18}, {142, -11}, {136, -15}, {130, -12}, {123, -16}, {113, -22}
};
static constexpr MapPolyPoint greenland[] = {
    {-53, 60}, {-44, 60}, {-21, 70}, {-18, 78}, {-32, 83}, {-50, 82}, {-62, 76}, {-58, 67}, {-53, 60}
};
static constexpr MapPolyline outlines[] = {
    {north_america, sizeof(north_america) / sizeof(north_america[0])},
    {south_america, sizeof(south_america) / sizeof(south_america[0])},
    {europe, sizeof(europe) / sizeof(europe[0])},
    {africa, sizeof(africa) / sizeof(africa[0])},
    {asia, sizeof(asia) / sizeof(asia[0])},
    {japan, sizeof(japan) / sizeof(japan[0])},
    {uk, sizeof(uk) / sizeof(uk[0])},
    {australia, sizeof(australia) / sizeof(australia[0])},
    {greenland, sizeof(greenland) / sizeof(greenland[0])},
};
} // namespace
const MapPolyline* tactical_map_world_outlines(size_t& out_count) {
    out_count = sizeof(outlines) / sizeof(outlines[0]);
    return outlines;
}
} // namespace acv
