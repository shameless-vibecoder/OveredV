#include "acv_glyphs.h"
#include "acv_glyphs_data.h"

#include <cassert>
#include <cstdio>

using namespace acv;

int main()
{
    /* 1. FNV-1a64 matches all 3 generated replacement sheets (distinct & not PS3). */
    const uint64_t kbm_h   = glyph_fnv1a64(g_acv_kbm_glyphs_dxt5, sizeof(g_acv_kbm_glyphs_dxt5));
    const uint64_t x360_h  = glyph_fnv1a64(g_acv_xbox360_glyphs_dxt5, sizeof(g_acv_xbox360_glyphs_dxt5));
    const uint64_t deck_h  = glyph_fnv1a64(g_acv_steamdeck_glyphs_dxt5, sizeof(g_acv_steamdeck_glyphs_dxt5));
    assert(sizeof(g_acv_kbm_glyphs_dxt5) == 32768u);
    assert(sizeof(g_acv_xbox360_glyphs_dxt5) == 32768u);
    assert(sizeof(g_acv_steamdeck_glyphs_dxt5) == 32768u);
    assert(kbm_h != 0u && x360_h != 0u && deck_h != 0u);
    assert(kbm_h != x360_h && kbm_h != deck_h && x360_h != deck_h);
    assert(!glyph_is_known_ps3_hash(kbm_h));
    assert(!glyph_is_known_ps3_hash(x360_h));
    assert(!glyph_is_known_ps3_hash(deck_h));

    /* 1b. Controller-name auto-detection maps Steam Deck / Xbox / PlayStation accurately. */
    assert(glyph_scheme_from_controller_name("Steam Virtual Gamepad") == GlyphScheme::SteamDeck);
    assert(glyph_scheme_from_controller_name("Valve Steam Deck Controller") == GlyphScheme::SteamDeck);
    assert(glyph_scheme_from_controller_name("Xbox 360 Controller") == GlyphScheme::Xbox360);
    assert(glyph_scheme_from_controller_name("Microsoft X-Box One Pad") == GlyphScheme::Xbox360);
    assert(glyph_scheme_from_controller_name("8BitDo Ultimate Wireless") == GlyphScheme::Xbox360);
    assert(glyph_scheme_from_controller_name("Sony DualSense Wireless Controller") == GlyphScheme::PlayStation);
    assert(glyph_scheme_from_controller_name("PS3 DualShock 3") == GlyphScheme::PlayStation);
    assert(glyph_scheme_from_controller_name(nullptr) == GlyphScheme::PlayStation);

    /* 2. All 6 shipped PS3 regional s1_ps3 hashes recognized. */
    assert(glyph_is_known_ps3_hash(0xDF5A28136934FF8Dull));
    assert(glyph_is_known_ps3_hash(0xF9102B2ED257D8EAull));
    assert(glyph_is_known_ps3_hash(0x1307A5EF765B876Bull));
    assert(glyph_is_known_ps3_hash(0x4D2603686F1EC3C0ull));
    assert(glyph_is_known_ps3_hash(0x59527377EEBAE77Dull));
    assert(glyph_is_known_ps3_hash(0xE5F4C49E03f2ccddULL));
    assert(!glyph_is_known_ps3_hash(0x123456789ABCDEF0ull));

    /* 3. Auto scheme arbitration: KB+M <-> Controller switching. */
    GlyphSchemeTracker tr;
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    /* Disabling KB+M switches immediately to PlayStation glyphs. */
    tr.set_kbm_enabled(false);
    assert(tr.active_scheme() == GlyphScheme::PlayStation);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::PlayStation);

    /* Re-enabling KB+M switches back to KB+M glyphs. */
    tr.set_kbm_enabled(true);
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    /* Physical gamepad activity switches to detected controller glyph set; KB/mouse switches back! */
    tr.on_gamepad_activity(GlyphScheme::Xbox360);
    assert(tr.active_scheme() == GlyphScheme::Xbox360);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::Kbm);
    tr.on_gamepad_activity(GlyphScheme::SteamDeck);
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    /* keys_out (controller owns port 0) forces last controller glyph set in Auto mode. */
    tr.set_keys_out(true);
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);
    tr.set_keys_out(false);
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    /* Explicit modes override Auto cleanly. */
    tr.set_mode(GlyphMode::PlayStation);
    assert(tr.active_scheme() == GlyphScheme::PlayStation);
    tr.on_kbm_activity();
    assert(tr.active_scheme() == GlyphScheme::PlayStation);

    tr.set_mode(GlyphMode::Xbox360);
    assert(tr.active_scheme() == GlyphScheme::Xbox360);

    tr.set_mode(GlyphMode::SteamDeck);
    assert(tr.active_scheme() == GlyphScheme::SteamDeck);

    tr.set_mode(GlyphMode::Kbm);
    tr.set_kbm_enabled(false);
    tr.on_gamepad_activity(GlyphScheme::PlayStation);
    assert(tr.active_scheme() == GlyphScheme::Kbm);

    tr.set_mode(GlyphMode::Auto);
    assert(tr.active_scheme() == GlyphScheme::PlayStation);

    std::printf("[test_acv_glyphs] ALL PASSED (kbm=0x%016llX x360=0x%016llX deck=0x%016llX)\n",
                static_cast<unsigned long long>(kbm_h),
                static_cast<unsigned long long>(x360_h),
                static_cast<unsigned long long>(deck_h));
    return 0;
}
