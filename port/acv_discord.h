#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace acv {

struct DiscordActivity {
    std::string details;
    std::string state;
    std::string party_id;
    int party_size = 0;
    int party_max = 0;
    std::string join_secret;
    std::string large_image;
    std::string large_text;
    int64_t start_timestamp = 0;
};

using DiscordJoinCallback = void (*)(const char* join_secret, void* user);

// No SDK, network requests, OAuth, logging, or connection attempts while disabled.
// Callbacks run on the IPC worker; the secret pointer is valid only during the
// callback. Keep callbacks short. shutdown() can also be called from a callback
// (it requests stop; a thread cannot join itself).
void discord_init(const char* app_id, bool enabled,
                  DiscordJoinCallback on_join = nullptr, void* user = nullptr);
void discord_set_enabled(bool enabled);
// Thread safe, latest value wins; duplicates are suppressed and activity writes
// are spaced at least four seconds apart, including across reconnects.
void discord_set_activity(const DiscordActivity& act);
void discord_shutdown();

std::string discord_build_handshake_json(const char* app_id);
std::string discord_build_set_activity_json(uint64_t pid, const DiscordActivity& act,
                                          const char* nonce);
bool discord_parse_activity_join_secret(const std::string& json, std::string& out_secret);
// Helpers accept opcodes 0..4 and payloads up to 64 KiB. Decode consumes one
// complete frame; false means incomplete/invalid, with out_consumed set to zero.
bool discord_frame_encode(uint32_t opcode, const std::string& payload, std::string& out_bytes);
bool discord_frame_decode(const uint8_t* data, size_t len, uint32_t& out_op,
                          std::string& out_payload, size_t& out_consumed);

} // namespace acv
