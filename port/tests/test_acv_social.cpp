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
        assert(inv.payload.size() == 8 && inv.payload[7] == 5);

        // Bad length rejected
        assert(!acv::social_parse_invite_push(pkt.data(), pkt.size() - 2, inv));

        // Non-intrusive receive pipeline: toast queue + unread counter + join consume
        acv::social_init(tmp.string(), "Testificate");
        assert(acv::social_receive_invite_wire(pkt.data(), pkt.size()));
        auto s1 = acv::social_get_snapshot();
        assert(s1.invites.size() == 1 && s1.unread_invites == 1);
        assert(s1.toast.active && s1.toast.kind == acv::SocialToastKind::RoomInvite);
        assert(s1.toast.title == "ROOM INVITE FROM Enkidu" && s1.toast.queued_more == 0);

        // Second simultaneous invite queues cleanly without overwriting active toast
        std::vector<uint8_t> pkt2(32 + 8, 0);
        pkt2[3] = 10;
        std::memcpy(pkt2.data() + 4, "Raven", 5);
        pkt2[27] = 9;
        pkt2[28] = 2;
        pkt2[29] = 4;
        pkt2[31] = 8;
        pkt2[39] = 9;
        assert(acv::social_receive_invite_wire(pkt2.data(), pkt2.size()));
        auto s2 = acv::social_get_snapshot();
        assert(s2.invites.size() == 2 && s2.unread_invites == 2);
        assert(s2.toast.title == "ROOM INVITE FROM Enkidu" && s2.toast.queued_more == 1);

        // Opening overlay clears unread pip
        acv::social_mark_notifications_read();
        assert(acv::social_get_snapshot().unread_invites == 0);

        // Explicit JOIN consumes invite & reports feedback
        std::string jerr;
        assert(acv::social_join_invite(0, &jerr));
        auto s3 = acv::social_get_snapshot();
        assert(s3.invites.size() == 1);
        assert(s3.last_feedback.find("Joining Raven's Room #9") != std::string::npos);

        // Blocked pilot's invite is silently dropped
        assert(acv::social_block_pilot("Spammer", &err));
        std::vector<uint8_t> pkt3(32 + 8, 0);
        std::memcpy(pkt3.data() + 4, "Spammer", 7);
        pkt3[27] = 77; pkt3[31] = 8; pkt3[39] = 77;
        assert(!acv::social_receive_invite_wire(pkt3.data(), pkt3.size()));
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

    // 5. Invite wire builder: default 8B room_id fallback + preserved raw ACV attachment bytes
    {
        auto def_wire = acv::social_build_invite_wire("Enkidu", 0x1122334455667788ull, nullptr, 0);
        assert(def_wire.size() == 16 + 8 + 2 + 8);
        assert(std::memcmp(def_wire.data(), "Enkidu", 6) == 0);
        assert(def_wire[24] == 0 && def_wire[25] == 8);
        assert(def_wire[26] == 0x11 && def_wire[33] == 0x88);

        const uint8_t acv_blob[20] = {
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2A,
            0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03, 0x04,
            0xAA, 0xBB, 0xCC, 0xDD
        };
        auto raw_wire = acv::social_build_invite_wire("Raven", 0x2A, acv_blob, sizeof(acv_blob));
        assert(raw_wire.size() == 16 + 8 + 2 + sizeof(acv_blob));
        assert(raw_wire[24] == 0 && raw_wire[25] == sizeof(acv_blob));
        assert(std::memcmp(raw_wire.data() + 26, acv_blob, sizeof(acv_blob)) == 0);

        // Oversized payload is clamped to 256 bytes (PSNR & sceNpBasic limit)
        std::vector<uint8_t> big(400, 0x5A);
        auto clamp_wire = acv::social_build_invite_wire("Raven", 9, big.data(), big.size());
        assert(clamp_wire.size() == 16 + 8 + 2 + 256);
        assert(clamp_wire[24] == 0x01 && clamp_wire[25] == 0x00);
    }

    // 6. Accepting a friend request succeeds even if already present in local social.ini (mutually accepts on RPCN)
    {
        acv::social_init(tmp.string(), "Testificate");
        assert(acv::social_add_friend("CrossplayPal", &err));
        assert(acv::social_accept_friend_request("CrossplayPal", &err));
        assert(acv::social_is_friend("CrossplayPal"));
        assert(acv::social_accept_friend_request("RPCS3Buddy", &err));
        assert(acv::social_is_friend("RPCS3Buddy"));
        assert(!acv::social_accept_friend_request("Testificate", &err)); // self rejected
    }

    fs::remove_all(tmp, ec);
    std::printf("All acv_social tests passed\n");
    return 0;
}
