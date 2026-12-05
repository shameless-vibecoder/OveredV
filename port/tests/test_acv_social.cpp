#include "acv_social.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

extern "C" void ps3_setenv(const char*, const char*) {}

int main()
{
    const fs::path tmp = fs::temp_directory_path() / "overedv_test_social";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp, ec);

    // 1. Friends, block list, persistence & validation
    acv::social_init(tmp.string(), "Testificate");
    std::string err;
    assert(!acv::social_add_friend("Testificate", &err)); // self rejected
    assert(!acv::social_add_friend("ab", &err));          // too short
    assert(!acv::social_add_friend("1BadStart", &err));   // must start with letter
    assert(acv::social_add_friend("Enkidu", &err));
    assert(!acv::social_add_friend("enkidu", &err));      // case-insensitive dedupe
    assert(acv::social_add_friend("WhiteGlint", &err));
    assert(acv::social_is_friend("Enkidu"));
    assert(acv::social_is_friend("whiteglint"));

    // Blocking removes from friends cleanly
    assert(acv::social_block_pilot("WhiteGlint", &err));
    assert(!acv::social_is_friend("WhiteGlint"));
    assert(acv::social_is_blocked("WhiteGlint"));

    // Recent pilots skip self and move duplicates to front
    acv::social_record_recent("Testificate");
    acv::social_record_recent("PilotA");
    acv::social_record_recent("PilotB");
    acv::social_record_recent("PilotA");

    // Re-init from disk verifies atomic persistence round-trip
    acv::social_init(tmp.string(), "Testificate");
    auto snap = acv::social_get_snapshot();
    assert(snap.friends.size() == 1 && snap.friends[0].online_id == "Enkidu");
    assert(snap.blocked.size() == 1 && snap.blocked[0] == "WhiteGlint");
    assert(snap.recent.size() == 2 && snap.recent[0].online_id == "PilotA" && snap.recent[1].online_id == "PilotB");

    assert(acv::social_unblock_pilot("WhiteGlint"));
    assert(!acv::social_is_blocked("WhiteGlint"));
    assert(acv::social_remove_friend("Enkidu"));
    assert(!acv::social_is_friend("Enkidu"));

    // 2. Wire parser: PRESENCE_LIST (0x97)
    {
        std::vector<uint8_t> pkt(1 + 2 * 27, 0);
        pkt[0] = 2;
        std::memcpy(pkt.data() + 1, "Enkidu", 6);
        pkt[1 + 16] = 2; // InRoom
        pkt[1 + 24] = 42; // room_id = 42
        pkt[1 + 25] = 1;
        pkt[1 + 26] = 4;
        std::memcpy(pkt.data() + 1 + 27, "Raven", 5);
        pkt[1 + 27 + 16] = 3; // InMatch
        pkt[1 + 27 + 24] = 7;
        pkt[1 + 27 + 25] = 2;
        pkt[1 + 27 + 26] = 2;

        std::vector<acv::PilotPresenceInfo> out;
        assert(acv::social_parse_presence_reply(pkt.data(), pkt.size(), out));
        assert(out.size() == 2);
        assert(out[0].online_id == "Enkidu" && out[0].status == acv::PilotPresenceStatus::InRoom &&
               out[0].room_id == 42 && out[0].cur_players == 1 && out[0].max_players == 4);
        assert(out[1].online_id == "Raven" && out[1].status == acv::PilotPresenceStatus::InMatch &&
               out[1].room_id == 7 && out[1].cur_players == 2 && out[1].max_players == 2);

        // Truncated packet rejected
        assert(!acv::social_parse_presence_reply(pkt.data(), pkt.size() - 1, out));
    }

    // 3. Wire parser: INVITE_RECEIVED (0xA8)
    {
        std::vector<uint8_t> pkt(32 + 8, 0);
        pkt[3] = 9; // from_user = 9
        std::memcpy(pkt.data() + 4, "Enkidu", 6);
        pkt[27] = 5; // room_id = 5
        pkt[28] = 1; // cur
        pkt[29] = 2; // max
        pkt[31] = 8; // blob len = 8
        pkt[39] = 5;

        acv::SocialInvite inv;
        assert(acv::social_parse_invite_push(pkt.data(), pkt.size(), inv));
        assert(inv.from_user == 9 && inv.from_name == "Enkidu" && inv.room_id == 5 &&
               inv.cur_players == 1 && inv.max_players == 2);

        // Bad length rejected
        assert(!acv::social_parse_invite_push(pkt.data(), pkt.size() - 2, inv));
    }

    // 4. Room share string formatting
    {
        acv::SocialRoomSnapshot room;
        room.in_room = true;
        room.room_id = 12;
        room.max_members = 4;
        room.members = {"Testificate", "Enkidu"};
        std::string text = acv::social_format_room_share_text(room, "Testificate", "v.overed.link", 36100);
        assert(text.find("v.overed.link:36100") != std::string::npos);
        assert(text.find("Room #12 (2/4)") != std::string::npos);
        assert(text.find("Pilot: Testificate") != std::string::npos);
    }

    fs::remove_all(tmp, ec);
    std::printf("All acv_social tests passed\n");
    return 0;
}
