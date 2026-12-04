#pragma once

#include <cstddef>
#include <cstdint>

namespace acv {

enum class GlyphScheme : int {
    PlayStation = 0,
    Kbm         = 1,
    Xbox360     = 2,
    SteamDeck   = 3,
};

enum class GlyphMode : int {
    Auto        = 0,
    Kbm         = 1,
    PlayStation = 2,
    Xbox360     = 3,
    SteamDeck   = 4,
};

/* Pure unit-testable 64-bit FNV-1a, fast 32-bit pre-filter, and controller-name classifier. */
uint64_t    glyph_fnv1a64(const uint8_t* data, size_t len);
uint32_t    glyph_fnv1a32_u32(uint32_t w);
bool        glyph_is_known_ps3_hash(uint64_t h64);
GlyphScheme glyph_scheme_from_controller_name(const char* name);

/* Pure unit-testable scheme arbitration (Auto vs explicit KB+M/PS3/Xbox360/SteamDeck). */
class GlyphSchemeTracker {
public:
    void set_mode(GlyphMode mode);
    void set_kbm_enabled(bool enabled);
    void set_keys_out(bool keys_out);
    void on_kbm_activity();
    void on_gamepad_activity(GlyphScheme pad_scheme = GlyphScheme::PlayStation);

    GlyphScheme active_scheme() const;
    GlyphMode   mode() const { return mode_; }
    bool        kbm_enabled() const { return kbm_enabled_; }

private:
    GlyphMode   mode_             = GlyphMode::Auto;
    bool        kbm_enabled_      = true;
    bool        keys_out_         = false;
    bool        last_was_gamepad_ = false;
    GlyphScheme last_pad_scheme_  = GlyphScheme::PlayStation;
};

/* Live runtime API (safe no-ops in standalone unit tests). */
void        glyphs_set_mode(GlyphMode mode);
void        glyphs_set_kbm_enabled(bool enabled);
void        glyphs_notify_kbm_activity();
void        glyphs_notify_gamepad_activity(GlyphScheme pad_scheme = GlyphScheme::PlayStation);
GlyphScheme glyphs_active_scheme();

/* Called periodically from the frame / UI hook on any thread (rate-limited internally).
 * Discovers ACV's loaded s1_ps3_0000 256x128 DXT5 sheet in guest memory, snapshots the
 * original PS3 bytes once, and hot-swaps between original PS3 and original KB+M DXT5
 * whenever active_scheme() changes. */
void glyphs_tick(bool keys_out);

/* Force immediate re-application (e.g. after toggling KB+M in F1 overlay). */
void glyphs_sync_now();

} // namespace acv
