#include "acv_discord.h"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

static void framing_tests() {
    for (uint32_t opcode = 0; opcode <= 4; ++opcode) {
        for (const auto& payload : {std::string(), std::string("hello"),
                                   std::string("a\0b", 3), std::string(65536, 'x')}) {
            std::string frame;
            assert(acv::discord_frame_encode(opcode, payload, frame));
            assert(frame.size() == payload.size() + 8);
            assert(static_cast<unsigned char>(frame[0]) == opcode);
            const size_t size = payload.size();
            for (unsigned i = 0; i < 4; ++i)
                assert(static_cast<unsigned char>(frame[4 + i]) == ((size >> (8 * i)) & 255));
            uint32_t op = 99;
            std::string decoded = "unchanged";
            size_t used = 99;
            for (size_t n : {size_t(0), size_t(1), size_t(7), frame.size() - 1}) {
                assert(!acv::discord_frame_decode(reinterpret_cast<const uint8_t*>(frame.data()), n, op, decoded, used));
                assert(used == 0 && op == 99 && decoded == "unchanged");
            }
            const auto doubled = frame + frame;
            assert(acv::discord_frame_decode(reinterpret_cast<const uint8_t*>(doubled.data()), doubled.size(), op, decoded, used));
            assert(op == opcode && decoded == payload && used == frame.size());
        }
    }
    std::string out = "unchanged";
    assert(!acv::discord_frame_encode(5, "", out) && out == "unchanged");
    assert(!acv::discord_frame_encode(1, std::string(65537, 'x'), out) && out == "unchanged");
    uint32_t op = 99;
    size_t used = 99;
    assert(!acv::discord_frame_decode(nullptr, 100, op, out, used) && used == 0);
    for (const auto& header : {std::string("\x05\0\0\0\0\0\0\0", 8),
                               std::string("\x01\0\0\0\xff\xff\xff\xff", 8)})
        assert(!acv::discord_frame_decode(reinterpret_cast<const uint8_t*>(header.data()), header.size(), op, out, used));
    // Encoding may safely alias its input/output.
    out = "data";
    assert(acv::discord_frame_encode(1, out, out) && out.size() == 12);
}

static std::string join_event(const std::string& encoded_secret) {
    return "{\"cmd\":\"DISPATCH\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":" + encoded_secret + "}}";
}

static void json_tests() {
    assert(acv::discord_build_handshake_json("123") == "{\"v\":1,\"client_id\":\"123\"}");
    assert(acv::discord_build_handshake_json(nullptr) == "{\"v\":1,\"client_id\":\"\"}");
    assert(acv::discord_build_handshake_json("a\"\\\n") == "{\"v\":1,\"client_id\":\"a\\\"\\\\\\u000a\"}");
    acv::DiscordActivity act;
    assert(acv::discord_build_set_activity_json(42, act, nullptr) ==
           "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":42,\"activity\":{}},\"nonce\":\"\"}");
    act.details = std::string("A\"\\\n\r\t\b\f\0", 10) + "日本語";
    act.state = "Mission"; act.party_id = "room\""; act.party_size = 2; act.party_max = 4;
    act.join_secret = "acv:ROOM_1-2"; act.large_image = "acv"; act.large_text = "Armored Core V";
    act.start_timestamp = 1700000000;
    const auto json = acv::discord_build_set_activity_json(UINT64_MAX, act, "n\"\\");
    assert(json == "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":18446744073709551615,\"activity\":{"
                   "\"details\":\"A\\\"\\\\\\u000a\\u000d\\u0009\\u0008\\u000c\\u0000\\u0000日本語\","
                   "\"state\":\"Mission\",\"timestamps\":{\"start\":1700000000},"
                   "\"assets\":{\"large_image\":\"acv\",\"large_text\":\"Armored Core V\"},"
                   "\"party\":{\"id\":\"room\\\"\",\"size\":[2,4]},\"secrets\":{\"join\":\"acv:ROOM_1-2\"}}},"
                   "\"nonce\":\"n\\\"\\\\\"}");
    for (int c = 0; c < 32; ++c) {
        act.details.assign(1, static_cast<char>(c));
        const auto escaped = acv::discord_build_set_activity_json(1, act, "");
        assert(escaped.find(static_cast<char>(c)) == std::string::npos);
    }
    act.party_size = -1; act.party_max = 0; act.start_timestamp = -1; act.join_secret = "bad/secret";
    const auto omitted = acv::discord_build_set_activity_json(1, act, "");
    assert(omitted.find("\"size\"") == std::string::npos);
    assert(omitted.find("timestamps") == std::string::npos);
    assert(omitted.find("secrets") == std::string::npos);

    std::string secret;
    for (const auto& token : {std::string("A"), std::string("acv:ABC_09-xyz"), std::string(128, 'a')}) {
        assert(acv::discord_parse_activity_join_secret(join_event('"' + token + '"'), secret));
        assert(secret == token);
    }
    assert(acv::discord_parse_activity_join_secret(join_event("\"\\u0041\\u003aB\""), secret) && secret == "A:B");
    assert(acv::discord_parse_activity_join_secret(
        " {\"data\":{\"secret\":\"safe\",\"other\":[null,true,false,-12.5e+2,{\"x\":\"\\ud83d\\ude00\"}]},"
        "\"evt\":\"ACTIVITY_JOIN\",\"cmd\":\"DISPATCH\"} \n", secret));
    std::vector<std::string> invalid = {
        "", "null", "[]", "{}", "{", join_event("null"), join_event("42"), join_event("[]"),
        join_event("\"\""), join_event('"' + std::string(129, 'a') + '"'),
        join_event("\"a/b\""), join_event("\"../bad\""), join_event("\"a b\""),
        join_event("\"a\\n\""), join_event("\"a\\u0000b\""), join_event("\"\\ud800\""),
        join_event("\"\\udc00\""), join_event("\"\\uZZZZ\""), join_event("\"\\x41\""),
        join_event("\"日本語\""), join_event(std::string("\"\xc0\xaf\"", 4)),
        join_event(std::string("\"a\nb\"")), join_event("{\"secret\":\"nested\"}"),
        "{\"cmd\":\"DISPATCH\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":\"ok\",\"secret\":\"bad\"}}",
        "{\"cmd\":\"WRONG\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":\"safe\"}}",
        "{\"cmd\":\"DISPATCH\",\"evt\":\"OTHER\",\"data\":{\"secret\":\"safe\"}}",
        join_event("\"safe\"") + "garbage", join_event("\"safe\"") + "{}",
        "{\"cmd\":\"DISPATCH\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":\"safe\",}}",
        "{\"cmd\":\"DISPATCH\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":\"safe\"},\"n\":01}",
        "{\"cmd\":\"DISPATCH\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":\"safe\"},\"n\":1.}",
        "{\"cmd\":\"DISPATCH\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":\"safe\"},\"n\":1e}",
        std::string(65537, ' ')
    };
    std::string deep = "0";
    for (int i = 0; i < 40; ++i) deep = '[' + deep + ']';
    invalid.push_back("{\"extra\":" + deep + ",\"cmd\":\"DISPATCH\",\"evt\":\"ACTIVITY_JOIN\",\"data\":{\"secret\":\"safe\"}}");
    for (const auto& bad : invalid) {
        secret = "must clear";
        assert(!acv::discord_parse_activity_join_secret(bad, secret));
        assert(secret.empty());
    }
}

#ifndef _WIN32
struct Socket {
    int fd = -1;
    explicit Socket(int value = -1) : fd(value) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { reset(); }
    void reset(int value = -1) { if (fd >= 0) close(fd); fd = value; }
};

static bool readable(int fd, std::chrono::milliseconds timeout) {
    pollfd p{fd, POLLIN, 0};
    int result;
    do { result = poll(&p, 1, static_cast<int>(timeout.count())); } while (result < 0 && errno == EINTR);
    assert(result >= 0);
    return result > 0;
}

struct Peer {
    Socket socket;
    std::string input;
    explicit Peer(int listener) {
        assert(readable(listener, 3500ms));
        socket.reset(accept(listener, nullptr, nullptr));
        assert(socket.fd >= 0);
    }
    void bytes(const std::string& data) {
        size_t offset = 0;
        while (offset < data.size()) {
            const auto n = send(socket.fd, data.data() + offset, data.size() - offset, MSG_NOSIGNAL);
            assert(n > 0); offset += static_cast<size_t>(n);
        }
    }
    void send_frame(uint32_t op, const std::string& payload, bool fragmented = false) {
        std::string frame;
        assert(acv::discord_frame_encode(op, payload, frame));
        if (fragmented) {
            bytes(frame.substr(0, 3));
            std::this_thread::sleep_for(40ms);
            bytes(frame.substr(3, 6));
            std::this_thread::sleep_for(40ms);
            bytes(frame.substr(9));
        } else bytes(frame);
    }
    bool frame(uint32_t& op, std::string& payload, std::chrono::milliseconds timeout = 2000ms) {
        const auto deadline = Clock::now() + timeout;
        do {
            size_t used = 0;
            if (acv::discord_frame_decode(reinterpret_cast<const uint8_t*>(input.data()), input.size(), op, payload, used)) {
                input.erase(0, used); return true;
            }
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
            if (remaining <= 0ms || !readable(socket.fd, remaining)) return false;
            char buf[4096];
            const auto n = recv(socket.fd, buf, sizeof(buf), 0);
            if (n <= 0) return false;
            input.append(buf, static_cast<size_t>(n));
        } while (Clock::now() < deadline);
        return false;
    }
    void handshake() {
        uint32_t op = 99; std::string payload;
        assert(frame(op, payload) && op == 0);
        assert(payload == acv::discord_build_handshake_json("123456789"));
        // Spoofed joins before READY must not dispatch.
        send_frame(1, join_event("\"premature\""));
        send_frame(1, "{\"cmd\":\"DISPATCH\",\"evt\":\"READY\",\"data\":{}}", true);
        assert(frame(op, payload) && op == 1);
        assert(payload.find("\"cmd\":\"SUBSCRIBE\"") != std::string::npos);
        assert(payload.find("\"evt\":\"ACTIVITY_JOIN\"") != std::string::npos);
    }
};

struct CallbackState {
    std::mutex mutex;
    std::string secret;
    std::atomic<int> count{0};
};
static void on_join(const char* secret, void* user) {
    auto& state = *static_cast<CallbackState*>(user);
    { std::lock_guard lock(state.mutex); state.secret = secret; }
    // Application callbacks may update activity; no internal mutex is held.
    acv::DiscordActivity activity; activity.details = "callback";
    acv::discord_set_activity(activity);
    ++state.count;
}
static void wait_count(const CallbackState& state, int count) {
    const auto end = Clock::now() + 1500ms;
    while (state.count.load() < count && Clock::now() < end) std::this_thread::sleep_for(5ms);
    assert(state.count.load() == count);
}

// Exercise public lifecycle and concurrent setters even in CI that forbids bind().
static void offline_lifecycle_tests() {
    const char* previous = std::getenv("ACV_DISCORD_IPC_PATH");
    const bool had_previous = previous != nullptr;
    const std::string previous_value = previous ? previous : "";
    char directory[] = "/tmp/acv-discord-offline-XXXXXX";
    assert(mkdtemp(directory));
    const std::string missing_path = std::string(directory) + "/missing";
    assert(setenv("ACV_DISCORD_IPC_PATH", missing_path.c_str(), 1) == 0);
    acv::DiscordActivity act; act.details = "offline";
    acv::discord_shutdown(); acv::discord_set_activity(act);
    acv::discord_set_enabled(true);
    acv::discord_init("123456789", false);
    acv::discord_set_activity(act);
    acv::discord_set_enabled(true);
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) threads.emplace_back([act] {
        for (int j = 0; j < 50; ++j) acv::discord_set_activity(act);
    });
    for (auto& t : threads) t.join();
    std::this_thread::sleep_for(50ms);
    const auto start = Clock::now();
    acv::discord_shutdown(); acv::discord_shutdown();
    assert(Clock::now() - start < 500ms);
    // Reinitializing and racing initializers must retire every previous worker.
    for (int i = 0; i < 4; ++i) threads[i] = std::thread([] {
        for (int j = 0; j < 5; ++j) acv::discord_init("123456789", false);
    });
    for (auto& t : threads) t.join();
    acv::discord_shutdown();
    acv::discord_init(nullptr, true); acv::discord_init("", true);
    acv::discord_shutdown();
    assert(rmdir(directory) == 0);
    if (had_previous) assert(setenv("ACV_DISCORD_IPC_PATH", previous_value.c_str(), 1) == 0);
    else assert(unsetenv("ACV_DISCORD_IPC_PATH") == 0);
}

static bool integration_tests() {
    char directory[] = "/tmp/acv-discord-test-XXXXXX";
    assert(mkdtemp(directory));
    const std::string path = std::string(directory) + "/ipc";
    const char* previous = std::getenv("ACV_DISCORD_IPC_PATH");
    const bool had_previous = previous != nullptr;
    const std::string previous_value = previous ? previous : "";
    assert(setenv("ACV_DISCORD_IPC_PATH", path.c_str(), 1) == 0);
    Socket listener(socket(AF_UNIX, SOCK_STREAM, 0));
    assert(listener.fd >= 0);
    sockaddr_un addr{}; addr.sun_family = AF_UNIX;
    assert(path.size() < sizeof(addr.sun_path));
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    if (bind(listener.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        const int error = errno;
        assert(rmdir(directory) == 0);
        if (had_previous) assert(setenv("ACV_DISCORD_IPC_PATH", previous_value.c_str(), 1) == 0);
        else assert(unsetenv("ACV_DISCORD_IPC_PATH") == 0);
        // Some CI sandboxes prohibit bind() even on private AF_UNIX paths.
        // Make the unexecuted coverage explicit; all other bind errors fail.
        if (error == EPERM || error == EACCES) {
            std::puts("SKIP Unix IPC integration: sandbox denies AF_UNIX bind()");
            return false;
        }
        assert(false && "AF_UNIX bind failed");
    }
    assert(listen(listener.fd, 8) == 0);

    acv::discord_shutdown(); acv::discord_shutdown();
    acv::DiscordActivity act; act.details = "initial";
    acv::discord_set_activity(act); acv::discord_set_enabled(true); // Before init: no-op.
    assert(!readable(listener.fd, 100ms));
    CallbackState state;
    acv::discord_init("123456789", false, on_join, &state);
    acv::discord_set_activity(act);
    assert(!readable(listener.fd, 250ms));
    acv::discord_set_enabled(true);
    Peer first(listener.fd);
    first.handshake();
    uint32_t op = 0; std::string payload;
    assert(first.frame(op, payload) && op == 1 && payload.find("SET_ACTIVITY") != std::string::npos);
    assert(payload.find("initial") != std::string::npos);
    const auto initial_time = Clock::now();
    // PING bytes are opaque, including NUL; PONG must preserve them exactly.
    const std::string ping("ping\0payload", 12);
    first.send_frame(3, ping, true);
    assert(first.frame(op, payload) && op == 4 && payload == ping);
    for (const auto& bad : {"\"../bad\"", "\"bad secret\"", "null", "\"\""})
        first.send_frame(1, join_event(bad));
    first.send_frame(1, join_event("\"acv:join_123-ABC\""), true);
    wait_count(state, 1);
    { std::lock_guard lock(state.mutex); assert(state.secret == "acv:join_123-ABC"); }
    std::vector<std::thread> writers;
    for (int i = 0; i < 4; ++i) writers.emplace_back([i] {
        for (int j = 0; j < 100; ++j) {
            acv::DiscordActivity update; update.details = "rapid-" + std::to_string(i * 100 + j);
            acv::discord_set_activity(update);
        }
    });
    for (auto& t : writers) t.join();
    act.details = "latest"; acv::discord_set_activity(act);
    assert(!first.frame(op, payload, 500ms));
    assert(first.frame(op, payload, 4500ms) && op == 1);
    assert(payload.find("latest") != std::string::npos);
    assert(Clock::now() - initial_time >= 3900ms);
    acv::discord_set_activity(act);
    assert(!first.frame(op, payload, 4200ms)); // Deduplication beyond rate window.
    assert(state.count == 1);

    // Malformed oversized header drops the connection, then reconnects cleanly.
    first.bytes(std::string("\x01\0\0\0\xff\xff\xff\xff", 8));
    Peer second(listener.fd);
    first.socket.reset();
    second.handshake();
    assert(second.frame(op, payload, 4500ms) && payload.find("latest") != std::string::npos);
    second.send_frame(2, "{}"); // Protocol CLOSE triggers the same quiet reconnect.
    Peer third(listener.fd);
    second.socket.reset();
    third.handshake();
    assert(third.frame(op, payload, 4500ms) && payload.find("latest") != std::string::npos);
    third.socket.reset(); // Abrupt EOF, not a protocol CLOSE.
    Peer fourth(listener.fd);
    fourth.handshake();
    assert(fourth.frame(op, payload, 4500ms) && payload.find("latest") != std::string::npos);

    acv::discord_set_enabled(false);
    assert(readable(fourth.socket.fd, 1000ms));
    char byte = 0; assert(recv(fourth.socket.fd, &byte, 1, 0) == 0);
    fourth.socket.reset();
    assert(!readable(listener.fd, 1200ms));
    acv::discord_set_enabled(true);
    Peer fifth(listener.fd);
    fifth.handshake();
    const auto stop_time = Clock::now();
    acv::discord_shutdown();
    assert(Clock::now() - stop_time < 500ms);
    fifth.socket.reset();
    acv::discord_shutdown();

    // Missing Discord, unavailable parent directory, and invalid init stay silent.
    listener.reset(); assert(unlink(path.c_str()) == 0);
    acv::discord_init("123456789", true, on_join, &state);
    acv::discord_set_activity(act);
    std::this_thread::sleep_for(100ms);
    acv::discord_shutdown();
    assert(setenv("ACV_DISCORD_IPC_PATH", "/no/such/acv-discord/socket", 1) == 0);
    acv::discord_init("123456789", true);
    std::this_thread::sleep_for(50ms);
    acv::discord_shutdown();
    acv::discord_init(nullptr, true); acv::discord_init("", true);
    acv::discord_shutdown();
    assert(rmdir(directory) == 0);
    if (had_previous) assert(setenv("ACV_DISCORD_IPC_PATH", previous_value.c_str(), 1) == 0);
    else assert(unsetenv("ACV_DISCORD_IPC_PATH") == 0);
    return true;
}
#endif

int main() {
#ifndef _WIN32
    alarm(55); // A broken client/server must never hang the test process.
#endif
    framing_tests();
    json_tests();
#ifndef _WIN32
    offline_lifecycle_tests();
    const bool integrated = integration_tests();
    alarm(0);
    if (!integrated) {
        std::puts("acv_discord unit tests passed; integration tests SKIPPED");
        return 0;
    }
#endif
    std::puts("All acv_discord tests passed");
}
