#include "acv_discord.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace acv {
namespace {
constexpr size_t max_payload = 64 * 1024;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

std::string quote(const std::string& s) {
    const char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
        else if (c < 0x20) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else out += static_cast<char>(c);
    }
    return out + '"';
}

bool safe_secret(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (unsigned char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == ':' || c == '_' || c == '-')) return false;
    return true;
}

// Small bounded JSON reader. Reject duplicate keys, bad UTF-8, malformed escapes,
// unpaired surrogates, excessive nesting/nodes, and trailing input.
struct Json {
    enum Kind { scalar, string, object, array } kind = scalar;
    std::string text;
    std::map<std::string, Json> fields;
    const Json* get(const char* key) const {
        const auto it = fields.find(key);
        return kind == object && it != fields.end() ? &it->second : nullptr;
    }
    bool is(const char* s) const { return kind == string && text == s; }
};

bool valid_utf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i++]);
        if (c < 0x80) continue;
        unsigned n = 0, cp = 0, min = 0;
        if (c >= 0xc2 && c <= 0xdf) { n = 1; cp = c & 31; min = 0x80; }
        else if (c >= 0xe0 && c <= 0xef) { n = 2; cp = c & 15; min = 0x800; }
        else if (c >= 0xf0 && c <= 0xf4) { n = 3; cp = c & 7; min = 0x10000; }
        else return false;
        if (s.size() - i < n) return false;
        while (n--) {
            const auto b = static_cast<unsigned char>(s[i++]);
            if ((b & 0xc0) != 0x80) return false;
            cp = (cp << 6) | (b & 63);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
    }
    return true;
}

struct Reader {
    const std::string& s;
    size_t p = 0, nodes = 0;
    void ws() { while (p < s.size() && (s[p] == ' ' || s[p] == '\n' || s[p] == '\r' || s[p] == '\t')) ++p; }
    bool take(char c) { if (p < s.size() && s[p] == c) { ++p; return true; } return false; }
    bool hex4(unsigned& cp) {
        cp = 0;
        for (int i = 0; i < 4; ++i) {
            if (p == s.size()) return false;
            const char c = s[p++];
            const int v = c >= '0' && c <= '9' ? c - '0' :
                          c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                          c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (v < 0) return false;
            cp = cp * 16 + static_cast<unsigned>(v);
        }
        return true;
    }
    bool str(std::string& out) {
        if (!take('"')) return false;
        while (p < s.size()) {
            const auto c = static_cast<unsigned char>(s[p++]);
            if (c == '"') return true;
            if (c < 32) return false;
            if (c != '\\') { out += static_cast<char>(c); continue; }
            if (p == s.size()) return false;
            switch (s[p++]) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                unsigned cp = 0;
                if (!hex4(cp)) return false;
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    unsigned low = 0;
                    if (!take('\\') || !take('u') || !hex4(low) || low < 0xdc00 || low > 0xdfff) return false;
                    cp = 0x10000 + ((cp - 0xd800) << 10) + low - 0xdc00;
                } else if (cp >= 0xdc00 && cp <= 0xdfff) return false;
                if (cp < 0x80) out += static_cast<char>(cp);
                else {
                    if (cp >= 0x10000) out += static_cast<char>(0xf0 | (cp >> 18));
                    if (cp >= 0x800) out += static_cast<char>((cp >= 0x10000 ? 0x80 : 0xe0) | ((cp >> 12) & 63));
                    out += static_cast<char>((cp >= 0x800 ? 0x80 : 0xc0) | ((cp >> 6) & 63));
                    out += static_cast<char>(0x80 | (cp & 63));
                }
                break;
            }
            default: return false;
            }
        }
        return false;
    }
    bool value(Json& v, unsigned depth = 0) {
        if (depth > 32 || ++nodes > 4096) return false;
        ws();
        if (p == s.size()) return false;
        if (s[p] == '"') { v.kind = Json::string; return str(v.text); }
        if (take('{')) {
            v.kind = Json::object;
            ws();
            if (take('}')) return true;
            do {
                ws();
                std::string key;
                if (!str(key)) return false;
                ws();
                if (!take(':')) return false;
                Json child;
                if (!value(child, depth + 1) || !v.fields.emplace(key, std::move(child)).second) return false;
                ws();
                if (take('}')) return true;
            } while (take(','));
            return false;
        }
        if (take('[')) {
            v.kind = Json::array;
            ws();
            if (take(']')) return true;
            do {
                Json child;
                if (!value(child, depth + 1)) return false;
                ws();
                if (take(']')) return true;
            } while (take(','));
            return false;
        }
        for (const char* literal : {"null", "true", "false"}) {
            const size_t n = std::strlen(literal);
            if (s.compare(p, n, literal) == 0) { p += n; return true; }
        }
        take('-');
        if (!take('0')) {
            if (p == s.size() || s[p] < '1' || s[p] > '9') return false;
            while (p < s.size() && s[p] >= '0' && s[p] <= '9') ++p;
        }
        if (take('.')) {
            const size_t start = p;
            while (p < s.size() && s[p] >= '0' && s[p] <= '9') ++p;
            if (p == start) return false;
        }
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            const size_t start = p;
            while (p < s.size() && s[p] >= '0' && s[p] <= '9') ++p;
            if (p == start) return false;
        }
        return true;
    }
    bool parse(Json& v) {
        if (s.size() > max_payload || !valid_utf8(s) || !value(v)) return false;
        ws();
        return p == s.size();
    }
};

bool event_is(const Json& root, const char* event) {
    const auto cmd = root.get("cmd"), evt = root.get("evt");
    return cmd && evt && cmd->is("DISPATCH") && evt->is(event);
}
bool join_secret(const Json& root, std::string& out) {
    const auto data = root.get("data");
    const auto secret = data ? data->get("secret") : nullptr;
    if (!event_is(root, "ACTIVITY_JOIN") || !secret || secret->kind != Json::string || !safe_secret(secret->text)) return false;
    out = secret->text;
    return true;
}
uint32_t le32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint64_t process_id() {
#ifdef _WIN32
    return GetCurrentProcessId();
#else
    return static_cast<uint64_t>(getpid());
#endif
}

struct Transport {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    bool open() {
        for (int i = 0; i < 10; ++i) {
            const std::string path = "\\\\.\\pipe\\discord-ipc-" + std::to_string(i);
            handle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                 OPEN_EXISTING, 0, nullptr);
            if (handle == INVALID_HANDLE_VALUE) continue;
            DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
            if (SetNamedPipeHandleState(handle, &mode, nullptr, nullptr)) return true;
            close();
        }
        return false;
    }
    bool connected() const { return handle != INVALID_HANDLE_VALUE; }
    int finish_connect() const { return 1; }
    int read(char* bytes, size_t n) {
        DWORD available = 0, got = 0;
        if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr)) return -1;
        if (!available) return 0;
        if (!ReadFile(handle, bytes, static_cast<DWORD>(std::min(n, size_t(available))), &got, nullptr)) return -1;
        return got ? static_cast<int>(got) : -1;
    }
    int write(const char* bytes, size_t n) {
        DWORD sent = 0;
        if (!WriteFile(handle, bytes, static_cast<DWORD>(n), &sent, nullptr)) {
            if (GetLastError() == ERROR_NO_DATA) return 0;
            return -1;
        }
        return static_cast<int>(sent);
    }
    void close() { if (connected()) CloseHandle(handle); handle = INVALID_HANDLE_VALUE; }
#else
    int fd = -1;
    bool pending = false;
    std::vector<std::string> paths;
    Transport() {
        // An override is exclusive: tests never probe a user's real Discord.
        if (const char* path = std::getenv("ACV_DISCORD_IPC_PATH")) {
            paths.emplace_back(path);
            return;
        }
        std::vector<std::string> dirs;
        for (const char* env : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"})
            if (const char* dir = std::getenv(env); dir && *dir) dirs.emplace_back(dir);
        dirs.push_back("/run/user/" + std::to_string(getuid()));
        dirs.emplace_back("/run/user/1000");
        dirs.emplace_back("/tmp");
        const auto bases = dirs;
        for (const auto& dir : bases) {
            dirs.push_back(dir + "/app/com.discordapp.Discord");
            dirs.push_back(dir + "/snap.discord");
        }
        for (const auto& dir : dirs)
            for (int i = 0; i < 10; ++i) {
                const auto path = dir + "/discord-ipc-" + std::to_string(i);
                if (std::find(paths.begin(), paths.end(), path) == paths.end()) paths.push_back(path);
            }
    }
    bool open() {
        for (const auto& path : paths) {
            sockaddr_un addr{};
            if (path.empty() || path.size() >= sizeof(addr.sun_path)) continue;
            addr.sun_family = AF_UNIX;
            std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
            fd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0) continue;
            if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) { close(); continue; }
#ifdef SO_NOSIGPIPE
            int one = 1;
            if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0) { close(); continue; }
#endif
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) return true;
            if (errno == EINPROGRESS) { pending = true; return true; }
            close();
        }
        return false;
    }
    bool connected() const { return fd >= 0; }
    int finish_connect() {
        if (!pending) return 1;
        pollfd pfd{fd, POLLOUT, 0};
        const int result = poll(&pfd, 1, 0);
        if (result < 0) return errno == EINTR ? 0 : -1;
        if (!result) return 0;
        int error = 0;
        socklen_t len = sizeof(error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len) < 0 || error) return -1;
        pending = false;
        return 1;
    }
    int read(char* bytes, size_t n) {
        const auto got = recv(fd, bytes, n, 0);
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
        return got > 0 ? static_cast<int>(got) : -1;
    }
    int write(const char* bytes, size_t n) {
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0; // SO_NOSIGPIPE is set on platforms without MSG_NOSIGNAL.
#endif
        const auto sent = send(fd, bytes, n, flags);
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
        return sent >= 0 ? static_cast<int>(sent) : -1;
    }
    void close() { if (fd >= 0) ::close(fd); fd = -1; pending = false; }
#endif
    ~Transport() { close(); }
};

struct Session {
    std::mutex mutex;
    std::condition_variable cv;
    std::thread worker;
    bool stop = false, enabled = false, have_activity = false;
    // Incremented on toggles so even a quick disable/enable invalidates the link.
    uint64_t generation = 0;
    DiscordActivity activity;
    std::string desired;
    std::string app_id;
    DiscordJoinCallback callback = nullptr;
    void* user = nullptr;

    void run() {
        Transport io;
        std::string rx, tx, sent_activity;
        size_t tx_offset = 0;
        bool ready = false, handshake = false, failed = false, sent_once = false;
        bool activity_in_flight = false;
        uint64_t nonce = 0, seen_generation = 0;
        auto retry = Clock::now(), deadline = retry, last_activity = retry;
        auto drop = [&] {
            io.close(); rx.clear(); tx.clear(); tx_offset = 0;
            sent_activity.clear(); ready = false; handshake = false; failed = false;
            activity_in_flight = false;
            retry = Clock::now() + 1s;
        };
        auto queue = [&](uint32_t op, const std::string& payload) {
            std::string bytes;
            if (!discord_frame_encode(op, payload, bytes) || tx.size() + bytes.size() > 4 * max_payload) { failed = true; return; }
            tx += bytes;
        };
        for (;;) {
            std::unique_lock lock(mutex);
            if (stop) break;
            if (!enabled || generation != seen_generation) {
                drop(); seen_generation = generation;
                retry = Clock::now();
            }
            if (!enabled) {
                cv.wait(lock, [&] { return stop || enabled; });
                continue;
            }
            lock.unlock();
            const auto now = Clock::now();
            if (!io.connected() && now >= retry) {
                if (io.open()) deadline = now + 5s;
                else retry = now + 1s;
            }
            if (io.connected()) {
                const int status = io.finish_connect();
                if (status < 0 || (!ready && now >= deadline)) failed = true;
                if (status > 0 && !handshake && !failed) {
                    queue(0, discord_build_handshake_json(app_id.c_str()));
                    handshake = true;
                }
                if (handshake && !failed) {
                    char buf[4096];
                    // Bound each tick, even with a malicious continuously-writing peer.
                    for (int i = 0; i < 32 && !failed; ++i) {
                        const int n = io.read(buf, sizeof(buf));
                        if (n < 0) { failed = true; break; }
                        if (!n) break;
                        rx.append(buf, static_cast<size_t>(n));
                        if (rx.size() > 2 * (max_payload + 8)) { failed = true; break; }
                        while (rx.size() >= 8 && !failed) {
                            const auto* data = reinterpret_cast<const uint8_t*>(rx.data());
                            if (le32(data) > 4 || le32(data + 4) > max_payload) { failed = true; break; }
                            uint32_t op = 0;
                            size_t consumed = 0;
                            std::string payload;
                            if (!discord_frame_decode(data, rx.size(), op, payload, consumed)) break;
                            rx.erase(0, consumed);
                            if (op == 2 || op == 0) { failed = true; break; }
                            if (op == 3) queue(4, payload);
                            if (op != 1) continue;
                            Json root;
                            if (!Reader{payload}.parse(root)) continue;
                            if (!ready && event_is(root, "READY")) {
                                ready = true;
                                queue(1, "{\"cmd\":\"SUBSCRIBE\",\"evt\":\"ACTIVITY_JOIN\",\"nonce\":" + quote(std::to_string(++nonce)) + "}");
                            }
                            std::string secret;
                            if (ready && callback && join_secret(root, secret)) {
                                // Never hold the state mutex while invoking application code.
                                bool deliver = false;
                                { std::lock_guard guard(mutex); deliver = !stop && enabled && generation == seen_generation; }
                                if (deliver) { try { callback(secret.c_str(), user); } catch (...) {} }
                            }
                        }
                    }
                    lock.lock();
                    if (!stop && enabled && generation == seen_generation && ready && !failed &&
                        have_activity && desired != sent_activity && tx.empty() &&
                        (!sent_once || now - last_activity >= 4s)) {
                        queue(1, discord_build_set_activity_json(process_id(), activity, std::to_string(++nonce).c_str()));
                        sent_activity = desired;
                        sent_once = true;
                        activity_in_flight = true;
                        last_activity = now;
                    }
                    const bool active = !stop && enabled && generation == seen_generation;
                    lock.unlock();
                    if (active && !failed && tx_offset < tx.size()) {
                        const int n = io.write(tx.data() + tx_offset, tx.size() - tx_offset);
                        if (n < 0) failed = true;
                        else tx_offset += static_cast<size_t>(n);
                        if (tx_offset == tx.size()) {
                            tx.clear(); tx_offset = 0;
                            if (activity_in_flight) last_activity = Clock::now();
                            activity_in_flight = false;
                        }
                    }
                }
                if (failed) drop();
            }
            lock.lock();
            cv.wait_for(lock, 20ms, [&] { return stop || !enabled || generation != seen_generation; });
        }
    }
};

struct Client {
    std::mutex mutex;
    std::shared_ptr<Session> session;
    std::shared_ptr<Session> get() { std::lock_guard lock(mutex); return session; }
    static void stop_session(const std::shared_ptr<Session>& old) {
        if (!old) return;
        { std::lock_guard lock(old->mutex); old->stop = true; old->cv.notify_all(); }
        if (old->worker.joinable()) {
            if (old->worker.get_id() == std::this_thread::get_id()) old->worker.detach();
            else old->worker.join();
        }
    }
    void shutdown() {
        std::shared_ptr<Session> old;
        { std::lock_guard lock(mutex); old = std::move(session); }
        stop_session(old);
    }
    ~Client() { shutdown(); }
};
Client& client() { static Client instance; return instance; }
} // namespace

std::string discord_build_handshake_json(const char* app_id) {
    return "{\"v\":1,\"client_id\":" + quote(app_id ? app_id : "") + "}";
}

std::string discord_build_set_activity_json(uint64_t pid, const DiscordActivity& act, const char* nonce) {
    std::string a = "{";
    auto field = [&](const char* key, const std::string& value) {
        if (a.size() > 1) a += ',';
        a += quote(key) + ':' + value;
    };
    if (!act.details.empty()) field("details", quote(act.details));
    if (!act.state.empty()) field("state", quote(act.state));
    if (act.start_timestamp > 0) field("timestamps", "{\"start\":" + std::to_string(act.start_timestamp) + "}");
    if (!act.large_image.empty() || !act.large_text.empty()) {
        std::string assets = "{";
        if (!act.large_image.empty()) assets += "\"large_image\":" + quote(act.large_image);
        if (!act.large_text.empty()) {
            if (assets.size() > 1) assets += ',';
            assets += "\"large_text\":" + quote(act.large_text);
        }
        field("assets", assets + '}');
    }
    const bool sized = act.party_size > 0 && act.party_max >= act.party_size;
    if (!act.party_id.empty() || sized) {
        std::string party = "{";
        if (!act.party_id.empty()) party += "\"id\":" + quote(act.party_id);
        if (sized) {
            if (party.size() > 1) party += ',';
            party += "\"size\":[" + std::to_string(act.party_size) + ',' + std::to_string(act.party_max) + ']';
        }
        field("party", party + '}');
    }
    if (safe_secret(act.join_secret)) field("secrets", "{\"join\":" + quote(act.join_secret) + "}");
    return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(pid) +
           ",\"activity\":" + a + "}},\"nonce\":" + quote(nonce ? nonce : "") + "}";
}

bool discord_parse_activity_join_secret(const std::string& json, std::string& out_secret) {
    out_secret.clear();
    Json root;
    return Reader{json}.parse(root) && join_secret(root, out_secret);
}
bool discord_frame_encode(uint32_t opcode, const std::string& payload, std::string& out_bytes) {
    if (opcode > 4 || payload.size() > max_payload) return false;
    std::string frame;
    frame.reserve(8 + payload.size());
    for (uint32_t v : {opcode, static_cast<uint32_t>(payload.size())})
        for (unsigned shift = 0; shift < 32; shift += 8) frame += static_cast<char>((v >> shift) & 255);
    frame += payload;
    out_bytes = std::move(frame);
    return true;
}
bool discord_frame_decode(const uint8_t* data, size_t len, uint32_t& out_op,
                          std::string& out_payload, size_t& out_consumed) {
    out_consumed = 0;
    if (!data || len < 8) return false;
    const uint32_t op = le32(data), n = le32(data + 4);
    if (op > 4 || n > max_payload || len - 8 < n) return false;
    std::string payload(reinterpret_cast<const char*>(data + 8), n);
    out_op = op; out_payload = std::move(payload); out_consumed = size_t(n) + 8;
    return true;
}

void discord_init(const char* app_id, bool enabled, DiscordJoinCallback on_join, void* user) {
    auto& c = client();
    if (!app_id || !*app_id) { c.shutdown(); return; }
    try {
        auto s = std::make_shared<Session>();
        s->app_id = app_id; s->enabled = enabled; s->callback = on_join; s->user = user;
        if (s->app_id.size() > 128) { c.shutdown(); return; }
        std::shared_ptr<Session> old;
        {
            std::lock_guard lock(c.mutex);
            s->worker = std::thread([s] { try { s->run(); } catch (...) {} });
            old = std::exchange(c.session, std::move(s));
        }
        Client::stop_session(old);
    } catch (...) { /* An unavailable optional feature must never break startup. */ }
}
void discord_set_enabled(bool enabled) {
    if (auto s = client().get()) {
        std::lock_guard lock(s->mutex);
        if (s->enabled != enabled) { s->enabled = enabled; ++s->generation; }
        s->cv.notify_all();
    }
}
void discord_set_activity(const DiscordActivity& act) {
    if (auto s = client().get()) {
        auto desired = discord_build_set_activity_json(process_id(), act, "");
        if (desired.size() > max_payload) return;
        std::lock_guard lock(s->mutex);
        s->activity = act; s->desired = std::move(desired); s->have_activity = true;
        s->cv.notify_all();
    }
}
void discord_shutdown() { client().shutdown(); }
} // namespace acv
