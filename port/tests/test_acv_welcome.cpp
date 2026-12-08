#define ACV_WELCOME_UNIT_TEST
#include "../acv_welcome.cpp"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace {

void push_be32(std::vector<uint8_t>& b, uint32_t v)
{
    b.push_back(static_cast<uint8_t>(v >> 24));
    b.push_back(static_cast<uint8_t>(v >> 16));
    b.push_back(static_cast<uint8_t>(v >> 8));
    b.push_back(static_cast<uint8_t>(v));
}

void push_utf16be(std::vector<uint8_t>& b, const std::string& ascii)
{
    for (unsigned char c : ascii) {
        b.push_back(0);
        b.push_back(c);
    }
    b.push_back(0);
    b.push_back(0);
}

std::string read_utf16be_ascii(const std::vector<uint8_t>& b, size_t off)
{
    std::string s;
    for (size_t p = off; p + 2 <= b.size(); p += 2) {
        uint16_t u = static_cast<uint16_t>((static_cast<uint16_t>(b[p]) << 8) | b[p + 1]);
        if (u == 0) break;
        s.push_back(static_cast<char>(u & 0x7Fu));
    }
    return s;
}

struct TestFmg {
    std::vector<uint8_t> buf;
    uint32_t off_1 = 0;
    uint32_t off_8 = 0;
    uint32_t off_1001 = 0;
    uint32_t off_1008 = 0;
};

TestFmg build_sample_welcome_fmg(bool big_endian = true)
{
    TestFmg t;
    auto& b = t.buf;

    /* Header (0x1C bytes): 2 ranges ([7..8], [1007..1008]), 4 strings */
    push_be32(b, 0x00010000u);  /* version */
    push_be32(b, 0u);           /* file_size placeholder */
    b.push_back(0x01u);         /* unk08 */
    b.push_back(big_endian ? 0xFFu : 0x00u);
    b.push_back(0x00u);
    b.push_back(0x00u);
    push_be32(b, 2u);           /* range_count */
    push_be32(b, 4u);           /* string_count */
    const uint32_t offsets_off = 0x1Cu + 2u * 12u;
    push_be32(b, offsets_off);
    push_be32(b, 0u);

    /* Range 0: indices [0..1] -> IDs [7..8] */
    push_be32(b, 0u); push_be32(b, 7u); push_be32(b, 8u);
    /* Range 1: indices [2..3] -> IDs [1007..1008] */
    push_be32(b, 2u); push_be32(b, 1007u); push_be32(b, 1008u);

    assert(b.size() == offsets_off);
    const size_t off_table_pos = b.size();
    for (int i = 0; i < 4; i++) push_be32(b, 0u);

    t.off_1 = static_cast<uint32_t>(b.size());
    push_utf16be(b, "Armored Core V - Basic Guide");

    t.off_8 = static_cast<uint32_t>(b.size());
    push_utf16be(b, "Notice of Online Service Termination");

    t.off_1001 = static_cast<uint32_t>(b.size());
    push_utf16be(b, "Basic Guide 7");

    t.off_1008 = static_cast<uint32_t>(b.size());
    push_utf16be(b,
        "Server-based online services for Armored Core V have been terminated.\n"
        "Territory and Conquest Missions using the game server are no longer available.\n"
        "However, Free Battles are still available.");

    /* Patch file_size and offset table */
    const uint32_t fsz = static_cast<uint32_t>(b.size());
    b[4] = static_cast<uint8_t>(fsz >> 24);
    b[5] = static_cast<uint8_t>(fsz >> 16);
    b[6] = static_cast<uint8_t>(fsz >> 8);
    b[7] = static_cast<uint8_t>(fsz);

    uint32_t offs[4] = { t.off_1, t.off_8, t.off_1001, t.off_1008 };
    for (int i = 0; i < 4; i++) {
        size_t p = off_table_pos + static_cast<size_t>(i) * 4u;
        b[p + 0] = static_cast<uint8_t>(offs[i] >> 24);
        b[p + 1] = static_cast<uint8_t>(offs[i] >> 16);
        b[p + 2] = static_cast<uint8_t>(offs[i] >> 8);
        b[p + 3] = static_cast<uint8_t>(offs[i]);
    }
    return t;
}

}  // namespace

int main()
{
    using Gate = acv::BootNagGate;
    using Action = Gate::Action;
    {
        Gate gate;
        assert(gate.next(30000, 0) == Action::SkipOk);
        assert(gate.next(30023, 2) == Action::SkipCancel);
        assert(gate.next(30124, 0) == Action::SkipOk);
        assert(gate.next(30000, 0) == Action::PassThrough);
        assert(gate.next(30124, 0) == Action::PassThrough);
    }
    /* Fail closed at every stage, for both wrong IDs and wrong modes. */
    for (unsigned stage = 0; stage < 3; ++stage) {
        for (bool wrong_mode : {false, true}) {
            Gate gate;
            if (stage > 0) assert(gate.next(30000, 0) == Action::SkipOk);
            if (stage > 1) assert(gate.next(30023, 2) == Action::SkipCancel);
            const uint32_t ids[] = {30000, 30023, 30124};
            const auto id = wrong_mode ? ids[stage] : 12345;
            const auto mode = wrong_mode ? 99 : (stage == 1 ? 2 : 0);
            assert(gate.next(id, mode) == Action::PassThrough);
            for (unsigned i = 0; i < 3; ++i) {
                assert(gate.next(ids[i], i == 1 ? 2 : 0) == Action::PassThrough);
            }
        }
        Gate closed;
        closed.close();
        closed.close();
        assert(closed.next(30000, 0) == Action::PassThrough);
        assert(closed.next(30023, 2) == Action::PassThrough);
        assert(closed.next(30124, 0) == Action::PassThrough);

        Gate disabled;
        if (stage > 0) assert(disabled.next(30000, 0) == Action::SkipOk);
        if (stage > 1) assert(disabled.next(30023, 2) == Action::SkipCancel);
        const uint32_t ids[] = {30000, 30023, 30124};
        assert(disabled.next(ids[stage], stage == 1 ? 2 : 0, false) == Action::PassThrough);
        assert(disabled.next(ids[stage], stage == 1 ? 2 : 0) == Action::PassThrough);
    }
    /* Count actual UTF-16 units, rather than UTF-8 bytes. */
    std::vector<uint16_t> header_units, body_units;
    assert(acv::decode_utf8_bmp(acv::kWelcomeNoticeHeaderText, header_units));
    assert(acv::decode_utf8_bmp(acv::kWelcomeNoticeBodyText, body_units));
    assert(header_units.size() <= 36);
    assert(body_units.size() <= 191);
    assert(std::string(acv::kWelcomeNotesVersion) == OVEREDV_VERSION_STR);
    assert(std::string(acv::kWelcomeNoticeBodyText).find(OVEREDV_VERSION_STR) != std::string::npos);
    assert(std::string(acv::kWelcomeNoticeBodyText).find(
        "https://github.com/shameless-vibecoder/OveredV") != std::string::npos);

    /* 1. Happy path: patches ID 8 and ID 1008, leaves neighbors untouched. */
    {
        TestFmg t = build_sample_welcome_fmg(true);
        assert(read_utf16be_ascii(t.buf, t.off_8).size() == 36);
        assert(read_utf16be_ascii(t.buf, t.off_1008).size() == 191);
        const auto original = t.buf;
        const int n = acv::patch_welcome_tips_fmg(t.buf.data(), t.buf.size());
        assert(n == 2);
        assert(t.buf.size() == original.size());
        for (size_t i = 0; i < t.buf.size(); ++i) {
            const bool patched_slot = (i >= t.off_8 && i < t.off_8 + 74) ||
                                      (i >= t.off_1008 && i < t.off_1008 + 384);
            if (!patched_slot) assert(t.buf[i] == original[i]);
        }
        assert(acv::patch_welcome_tips_fmg(t.buf.data(), t.buf.size()) == 2);
        assert(read_utf16be_ascii(t.buf, t.off_1) == "Armored Core V - Basic Guide");
        assert(read_utf16be_ascii(t.buf, t.off_8) == acv::kWelcomeNoticeHeaderText);
        assert(read_utf16be_ascii(t.buf, t.off_1001) == "Basic Guide 7");
        assert(read_utf16be_ascii(t.buf, t.off_1008) == acv::kWelcomeNoticeBodyText);
    }

    /* 2. Refuses to overwrite if replacement exceeds slot capacity. */
    {
        TestFmg t = build_sample_welcome_fmg(true);
        const std::vector<uint8_t> orig = t.buf;
        assert(!acv::patch_fmg_utf16be_inplace(
            t.buf.data(), t.buf.size(), 8u,
            "This replacement string is way longer than 36 characters total!"));
        assert(t.buf == orig);
    }

    /* 3. Refuses little-endian, truncated, missing ID, or corrupted headers. */
    {
        TestFmg le = build_sample_welcome_fmg(false);
        assert(acv::patch_welcome_tips_fmg(le.buf.data(), le.buf.size()) == 0);

        TestFmg t = build_sample_welcome_fmg(true);
        assert(!acv::patch_fmg_utf16be_inplace(t.buf.data(), t.buf.size(), 9999u, "hi"));
        assert(!acv::patch_fmg_utf16be_inplace(t.buf.data(), 16u, 8u, "hi"));
        assert(!acv::patch_fmg_utf16be_inplace(nullptr, 1024u, 8u, "hi"));

        /* Truncated max_buf_bytes < file_size */
        assert(acv::patch_welcome_tips_fmg(t.buf.data(), t.buf.size() - 4u) == 0);

        /* Missing NUL terminator before EOF */
        TestFmg nonul = build_sample_welcome_fmg(true);
        nonul.buf[nonul.buf.size() - 1] = 'X';
        assert(!acv::patch_fmg_utf16be_inplace(nonul.buf.data(), nonul.buf.size(), 1008u, "ok"));

        /* Malformed FMG with string offset pointing inside header/tables (Codex P2 regression) */
        std::vector<uint8_t> mal(80, 0);
        mal[0] = 0x00; mal[1] = 0x01; mal[2] = 0x00; mal[3] = 0x00;
        mal[7] = 80;
        mal[8] = 0x01; mal[9] = 0xFF;
        mal[15] = 1; /* range_count = 1 */
        mal[19] = 1; /* string_count = 1 */
        mal[23] = 40; /* offsets_off = 40 */
        /* range 0: first_index=0, first_id=8, last_id=8 */
        mal[35] = 8; mal[39] = 8;
        /* str_off = 1 (inside header!) */
        mal[43] = 1;
        const std::vector<uint8_t> mal_orig = mal;
        assert(!acv::patch_fmg_utf16be_inplace(mal.data(), mal.size(), 8u, "X"));
        assert(mal == mal_orig);

        /* Also reject even offset pointing inside offset table, and overlapping offset table */
        mal[43] = 40;
        assert(!acv::patch_fmg_utf16be_inplace(mal.data(), mal.size(), 8u, "X"));
        mal[23] = 32; /* offsets_off overlaps range table [28..40) */
        mal[43] = 44;
        assert(!acv::patch_fmg_utf16be_inplace(mal.data(), mal.size(), 8u, "X"));
    }

    /* 4. UTF-8 BMP characters (bullet / accented chars) round-trip cleanly. */
    {
        TestFmg t = build_sample_welcome_fmg(true);
        assert(acv::patch_fmg_utf16be_inplace(t.buf.data(), t.buf.size(), 8u, "ACV \xE2\x80\xA2 v0.1"));
        const uint16_t u4 = static_cast<uint16_t>((t.buf[t.off_8 + 8] << 8) | t.buf[t.off_8 + 9]);
        assert(u4 == 0x2022u);
    }

    std::printf("test_acv_welcome: ALL PASS\n");
    return 0;
}
