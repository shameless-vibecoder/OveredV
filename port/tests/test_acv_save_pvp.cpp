/*
 * Standalone unit tests for port/acv_save_pvp.cpp (one-click PvP-Ready profile cloning,
 * GPROG.DAT verification, param .bin parsing, rollback safety, and source-save immutability).
 */
#include "acv_save_pvp.h"
#include "acv_config.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef _WIN32
#  include <unistd.h>
#else
#  include <process.h>
static inline int getpid() { return _getpid(); }
#endif

namespace fs = std::filesystem;

extern "C" void ps3_setenv(const char*, const char*) {}

static void wr_be16(std::vector<uint8_t>& b, size_t off, uint16_t v)
{
    b[off]     = static_cast<uint8_t>((v >> 8) & 0xFFu);
    b[off + 1] = static_cast<uint8_t>(v & 0xFFu);
}

static void wr_be32(std::vector<uint8_t>& b, size_t off, uint32_t v)
{
    b[off]     = static_cast<uint8_t>((v >> 24) & 0xFFu);
    b[off + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    b[off + 2] = static_cast<uint8_t>((v >> 8)  & 0xFFu);
    b[off + 3] = static_cast<uint8_t>(v & 0xFFu);
}

static uint32_t rd_be32(const std::vector<uint8_t>& b, size_t off)
{
    return (static_cast<uint32_t>(b[off]) << 24) |
           (static_cast<uint32_t>(b[off + 1]) << 16) |
           (static_cast<uint32_t>(b[off + 2]) << 8) |
            static_cast<uint32_t>(b[off + 3]);
}

static std::vector<uint8_t> make_valid_gprog(const std::string& pilot_name)
{
    std::vector<uint8_t> buf(0x38510u, 0u);
    /* Mission slots empty = 0xFFFF */
    for (size_t i = 0; i < 160u; ++i) {
        wr_be16(buf, 0x01710u + i * 0x28u, 0xFFFFu);
    }
    /* 3 locked emblem pieces (state=2) */
    wr_be32(buf, 0x03410u, 3u);
    for (size_t i = 0; i < 3u; ++i) {
        wr_be16(buf, 0x03414u + i * 4u, static_cast<uint16_t>(100 + i));
        buf[0x03414u + i * 4u + 2u] = 2u;
    }
    /* 2 locked workshop themes + 2 locked props */
    wr_be32(buf, 0x05414u, 2u);
    wr_be32(buf, 0x05418u, 2u);
    for (size_t i = 0; i < 2u; ++i) {
        buf[0x0541Cu + i * 4u + 2u] = 2u;
        buf[0x0549Cu + i * 4u + 2u] = 2u;
    }
    /* WORG header */
    std::memcpy(buf.data() + 0x07500u, "WORG", 4);
    wr_be32(buf, 0x07504u, 0x00009000u);
    wr_be32(buf, 0x07508u, 0u);
    /* Pilot name UTF-16BE */
    for (size_t i = 0; i < pilot_name.size() && i < 31u; ++i) {
        wr_be16(buf, 0x27728u + i * 2u, static_cast<uint8_t>(pilot_name[i]));
    }
    /* Money 5000 Au, capacity 800, Team Lv 1 */
    wr_be32(buf, 0x27768u, 5000u);
    wr_be32(buf, 0x2D54Cu, 800u);
    wr_be32(buf, 0x383ACu, 1u);
    return buf;
}

static void write_synthetic_param_dir(const fs::path& pdir)
{
    fs::create_directories(pdir);
    /* Minimal offlineshoplineup.bin: 3 rows (Head 100, Double-shoulder Arms 115 -> 5110, Recon 200) */
    {
        constexpr uint16_t kRows = 3u;
        const size_t data_off = 0x30u + kRows * 12u;
        std::vector<uint8_t> d(data_off + kRows * 8u, 0u);
        wr_be16(d, 10u, kRows);
        struct Row { uint8_t cat; uint16_t pid; };
        const Row rows[3] = { { 0u, 100u }, { 2u, 115u }, { 13u, 200u } };
        for (uint16_t i = 0; i < kRows; ++i) {
            const uint32_t roff = static_cast<uint32_t>(data_off + i * 8u);
            wr_be32(d, 0x30u + i * 12u, i);
            wr_be32(d, 0x30u + i * 12u + 4u, roff);
            d[roff + 2u] = rows[i].cat;
            wr_be16(d, roff + 4u, rows[i].pid);
        }
        std::ofstream f(pdir / "offlineshoplineup.bin", std::ios::binary);
        f.write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
    }
    /* Minimal missionmenudataparam.bin: Story 0, Order 2001, Excluded 4006 */
    {
        constexpr uint16_t kRows = 3u;
        const size_t data_off = 0x30u + kRows * 12u;
        std::vector<uint8_t> d(data_off + kRows * 8u, 0u);
        wr_be16(d, 10u, kRows);
        const uint32_t ids[3]   = { 0u, 2001u, 4006u };
        const uint8_t  types[3] = { 0u, 2u, 2u };
        for (uint16_t i = 0; i < kRows; ++i) {
            const uint32_t roff = static_cast<uint32_t>(data_off + i * 8u);
            wr_be32(d, 0x30u + i * 12u, ids[i]);
            wr_be32(d, 0x30u + i * 12u + 4u, roff);
            d[roff + 0u] = types[i];
            d[roff + 3u] = 0u;
        }
        std::ofstream f(pdir / "missionmenudataparam.bin", std::ios::binary);
        f.write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
    }
}

int main()
{
    fs::path tmp = fs::temp_directory_path() / ("acv_pvp_test_" + std::to_string(getpid()));
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    std::printf("Running ACV PvP-Ready save unit tests...\n");

    /* 1. Verification catches corrupt size & bad WORG magic */
    {
        std::vector<uint8_t> bad(1024u, 0u);
        assert(!acv::verify_gprog_bytes(bad).empty());
        auto g = make_valid_gprog("Raven");
        assert(acv::verify_gprog_bytes(g).empty());
        g[0x07500u] = 'X';
        assert(!acv::verify_gprog_bytes(g).empty());
    }

    /* 2. Full PvP-Ready profile clone + unlocks (source default save NEVER mutated; [WORLD] marker stripped!) */
    {
        const fs::path save_dir = tmp / "gamedata" / "savedata";
        const fs::path pdir = tmp / "param";
        fs::create_directories(save_dir / "BLUS30516GAMEDAT0C8");
        write_synthetic_param_dir(pdir);

        const auto orig_bytes = make_valid_gprog("Gilgamesh");
        {
            std::ofstream out(save_dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
            out.write(reinterpret_cast<const char*>(orig_bytes.data()), static_cast<std::streamsize>(orig_bytes.size()));
        }
        /* Mark default profile [WORLD] to confirm PvP clone strips world marker & stays [INDEP] */
        {
            std::ofstream mk(save_dir / "world_synced.marker");
            mk << "world_synced=1\n";
        }

        acv::LauncherConfig cfg;
        acv::config_init(cfg, save_dir.string().c_str());
        assert(cfg.profiles.size() == 1);
        assert(cfg.profiles[0].world_synced);

        acv::PvpUnlockSummary sum{};
        std::string err;
        assert(acv::profile_create_pvp_ready(cfg, "default", "Gilgamesh_pvp", pdir.string(), &sum, &err));
        assert(cfg.active_profile == "Gilgamesh_pvp");
        assert(cfg.profiles.size() == 2);
        assert(!cfg.profiles[1].world_synced);
        assert(cfg.profiles[1].money_au == 99999999u);
        assert(sum.used_param_dir);
        assert(sum.parts_added == 3);
        assert(sum.missions_cleared == 2); /* 0 and 2001 cleared; 4006 excluded */
        assert(sum.emblems_unlocked == 3);
        assert(sum.workshop_unlocked == 4);

        /* Verify cloned GPROG.DAT contents */
        std::ifstream in(tmp / "gamedata" / "profiles" / "Gilgamesh_pvp" / "BLUS30516GAMEDAT0C8" / "GPROG.DAT",
                         std::ios::binary);
        std::vector<uint8_t> edited((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        assert(acv::verify_gprog_bytes(edited).empty());
        assert(rd_be32(edited, 0x27768u) == 99999999u);
        assert(rd_be32(edited, 0x383ACu) == 50u);
        assert(rd_be32(edited, 0x27778u) == 3u);

        /* CRITICAL: Source default GPROG.DAT MUST remain bit-for-bit identical! */
        std::ifstream src_in(save_dir / "BLUS30516GAMEDAT0C8" / "GPROG.DAT", std::ios::binary);
        std::vector<uint8_t> after_src((std::istreambuf_iterator<char>(src_in)), std::istreambuf_iterator<char>());
        assert(after_src == orig_bytes);

        /* 3. Empty profile without GPROG.DAT rolls back cleanly (no orphan directory left behind) */
        assert(acv::profile_create(cfg, "EmptySlot", &err));
        assert(!acv::profile_create_pvp_ready(cfg, "EmptySlot", "Empty_pvp", pdir.string(), &sum, &err));
        assert(!fs::exists(tmp / "gamedata" / "profiles" / "Empty_pvp"));
        assert(cfg.active_profile == "EmptySlot");
    }

    fs::remove_all(tmp);
    std::printf("ALL ACV PVP SAVE TESTS PASSED!\n");
    return 0;
}
