#include "acv_glyphs.h"
#include "acv_glyphs_data.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#ifndef ACV_GLYPHS_UNIT_TEST
#  ifdef _WIN32
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
#  else
#    include "win32_compat.h"
#  endif
extern "C" {
extern uint8_t* vm_base;
}
#endif

namespace acv {

uint64_t glyph_fnv1a64(const uint8_t* data, size_t len)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < len; i++) {
        h ^= static_cast<uint64_t>(data[i]);
        h *= 0x100000001B3ull;
    }
    return h;
}

uint32_t glyph_fnv1a32_u32(uint32_t w)
{
    return (2166136261u ^ w) * 16777619u;
}

bool glyph_is_known_ps3_hash(uint64_t h64)
{
    /* Full 32,768-byte FNV-1a64 hashes of all 6 shipped s1_ps3*_0000 256x128 DXT5 sheets
     * (en/intl, jp, fr, ge, it, sp). Zero copyrighted texture bytes stored. */
    switch (h64) {
    case 0xDF5A28136934FF8Dull: /* font_international/s1_ps3 */
    case 0xF9102B2ED257D8EAull: /* font/s1_ps3 */
    case 0x1307A5EF765B876Bull: /* font_international/s1_ps3_fr */
    case 0x4D2603686F1EC3C0ull: /* font_international/s1_ps3_ge */
    case 0x59527377EEBAE77Dull: /* font_international/s1_ps3_it */
    case 0xE5F4C49E03F2CCDDull: /* font_international/s1_ps3_sp */
        return true;
    default:
        return false;
    }
}

GlyphScheme glyph_scheme_from_controller_name(const char* name)
{
    if (!name || !name[0]) return GlyphScheme::PlayStation;
    std::string lo;
    lo.reserve(64);
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p) {
        lo.push_back(static_cast<char>(std::tolower(*p)));
    }
    if (lo.find("steam") != std::string::npos ||
        lo.find("valve") != std::string::npos ||
        lo.find("deck") != std::string::npos) {
        return GlyphScheme::SteamDeck;
    }
    if (lo.find("dualshock") != std::string::npos ||
        lo.find("dualsense") != std::string::npos ||
        lo.find("playstation") != std::string::npos ||
        lo.find("sony") != std::string::npos ||
        lo.find("ps3") != std::string::npos ||
        lo.find("ps4") != std::string::npos ||
        lo.find("ps5") != std::string::npos) {
        return GlyphScheme::PlayStation;
    }
    if (lo.find("xbox") != std::string::npos ||
        lo.find("x-box") != std::string::npos ||
        lo.find("xinput") != std::string::npos ||
        lo.find("microsoft") != std::string::npos ||
        lo.find("360") != std::string::npos ||
        lo.find("8bitdo") != std::string::npos) {
        return GlyphScheme::Xbox360;
    }
    return GlyphScheme::PlayStation;
}

void GlyphSchemeTracker::set_mode(GlyphMode mode)
{
    mode_ = mode;
}

void GlyphSchemeTracker::set_kbm_enabled(bool enabled)
{
    const bool was_enabled = kbm_enabled_;
    kbm_enabled_ = enabled;
    if (enabled && !was_enabled) {
        /* Explicit toggle ON in launcher/F1 switches back to KB+M immediately. */
        last_was_gamepad_ = false;
    }
}

void GlyphSchemeTracker::set_keys_out(bool keys_out)
{
    keys_out_ = keys_out;
}

void GlyphSchemeTracker::on_kbm_activity()
{
    if (kbm_enabled_ && !keys_out_) {
        last_was_gamepad_ = false;
    }
}

void GlyphSchemeTracker::on_gamepad_activity(GlyphScheme pad_scheme)
{
    if (pad_scheme != GlyphScheme::Kbm) {
        last_pad_scheme_ = pad_scheme;
    }
    last_was_gamepad_ = true;
}

GlyphScheme GlyphSchemeTracker::active_scheme() const
{
    if (mode_ == GlyphMode::Kbm) return GlyphScheme::Kbm;
    if (mode_ == GlyphMode::PlayStation) return GlyphScheme::PlayStation;
    if (mode_ == GlyphMode::Xbox360) return GlyphScheme::Xbox360;
    if (mode_ == GlyphMode::SteamDeck) return GlyphScheme::SteamDeck;
    if (!kbm_enabled_ || keys_out_) return last_pad_scheme_;
    return last_was_gamepad_ ? last_pad_scheme_ : GlyphScheme::Kbm;
}

#ifndef ACV_GLYPHS_UNIT_TEST

namespace {

constexpr size_t   kGlyphTexBytes   = 32768u;
constexpr uint32_t kPreFilterH40    = 0xF9C6824Eu; /* glyph_fnv1a32_u32(u32_le @ +0x40) */
constexpr uint32_t kPreFilterH44    = 0xD0974933u; /* glyph_fnv1a32_u32(u32_le @ +0x44) */
constexpr int      kMaxTrackedAddrs = 4;

struct GlyphSlot {
    uint32_t ea        = 0;
    uint64_t orig_hash = 0;
    bool     has_orig  = false;
    uint8_t  orig_dxt5[kGlyphTexBytes]{};
};

struct GlyphRuntimeState {
    std::mutex         mtx;
    GlyphSchemeTracker tracker;
    GlyphSlot          slots[kMaxTrackedAddrs];
    int                slot_count     = 0;
    GlyphScheme        applied_scheme = GlyphScheme::PlayStation;
    bool               applied_valid  = false;
    uint64_t           kbm_hash       = 0;
    uint64_t           xbox360_hash   = 0;
    uint64_t           steamdeck_hash = 0;
    uint64_t           last_scan_us   = 0;
    uint64_t           last_verify_us = 0;
    int                scan_attempts  = 0;
};

GlyphRuntimeState g_glyphs;

uint64_t now_us()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

bool glyph_trace_enabled()
{
    static int s_tr = -1;
    if (s_tr < 0) {
        const char* e = std::getenv("ACV_GLYPH_TRACE");
        const char* u = std::getenv("ACV_UI_MOUSE_TRACE");
        s_tr = ((e && e[0] && e[0] != '0') || (u && u[0] && u[0] != '0')) ? 1 : 0;
    }
    return s_tr != 0;
}

inline uint32_t read_le32(const uint8_t* p)
{
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

bool is_writable_commit(uint32_t ea, uint32_t* out_region_end)
{
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(vm_base + ea, &mbi, sizeof(mbi))) {
        if (out_region_end) *out_region_end = ea + 0x10000u;
        return false;
    }
    const uintptr_t reg_base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    const uintptr_t vm_u     = reinterpret_cast<uintptr_t>(vm_base);
    const uintptr_t reg_end  = reg_base + mbi.RegionSize;
    if (out_region_end) {
        const uintptr_t off_end = (reg_end > vm_u) ? (reg_end - vm_u) : (ea + 0x1000u);
        *out_region_end = (off_end > 0xFFFFFFFFull) ? 0xFFFFFFFFu : static_cast<uint32_t>(off_end);
    }
    if (mbi.State != MEM_COMMIT) return false;
#ifdef PAGE_GUARD
    if (mbi.Protect & PAGE_GUARD) return false;
#endif
#ifdef PAGE_NOACCESS
    if (mbi.Protect & PAGE_NOACCESS) return false;
#endif
    const DWORD p = mbi.Protect & 0xFFu;
    return (p == PAGE_READWRITE || p == PAGE_EXECUTE_READWRITE);
}

void scan_range_locked(uint32_t start_ea, uint32_t end_ea)
{
    if (!vm_base || g_glyphs.slot_count >= kMaxTrackedAddrs) return;
    if (end_ea <= start_ea + kGlyphTexBytes) return;

    uint32_t cur = start_ea;
    while (cur + kGlyphTexBytes <= end_ea && g_glyphs.slot_count < kMaxTrackedAddrs) {
        uint32_t reg_end = 0;
        if (!is_writable_commit(cur, &reg_end)) {
            cur = (reg_end > cur) ? ((reg_end + 127u) & ~127u) : (cur + 0x1000u);
            continue;
        }
        const uint32_t scan_end = std::min(reg_end, end_ea);
        if (scan_end < cur + kGlyphTexBytes) {
            cur = (scan_end > cur) ? ((scan_end + 127u) & ~127u) : (cur + 0x1000u);
            continue;
        }
        const uint32_t limit = scan_end - static_cast<uint32_t>(kGlyphTexBytes);
        for (uint32_t ea = cur; ea <= limit; ea += 128u) {
            const uint8_t* p = vm_base + ea;
            if (glyph_fnv1a32_u32(read_le32(p + 0x40u)) != kPreFilterH40) continue;
            if (glyph_fnv1a32_u32(read_le32(p + 0x44u)) != kPreFilterH44) continue;

            const uint64_t h = glyph_fnv1a64(p, kGlyphTexBytes);
            if (!glyph_is_known_ps3_hash(h)) continue;

            bool dup = false;
            for (int i = 0; i < g_glyphs.slot_count; i++) {
                if (g_glyphs.slots[i].ea == ea) { dup = true; break; }
            }
            if (dup) continue;

            if (g_glyphs.slot_count < kMaxTrackedAddrs) {
                GlyphSlot& s = g_glyphs.slots[g_glyphs.slot_count++];
                s.ea        = ea;
                s.orig_hash = h;
                s.has_orig  = true;
                std::memcpy(s.orig_dxt5, p, kGlyphTexBytes);
                if (glyph_trace_enabled()) {
                    std::printf("[ACV-Glyphs] discovered s1_ps3_0000 at guest EA 0x%08X (hash=0x%016llX)\n",
                                ea, static_cast<unsigned long long>(h));
                    std::fflush(stdout);
                }
                if (g_glyphs.slot_count >= kMaxTrackedAddrs) break;
            }
        }
        cur = (scan_end > cur) ? ((scan_end + 127u) & ~127u) : (cur + 0x1000u);
    }
}

const char* scheme_name(GlyphScheme s)
{
    switch (s) {
    case GlyphScheme::Kbm:         return "KB+M";
    case GlyphScheme::Xbox360:     return "Xbox 360";
    case GlyphScheme::SteamDeck:   return "Steam Deck";
    case GlyphScheme::PlayStation:
    default:                       return "PlayStation";
    }
}

void apply_scheme_locked(GlyphScheme desired)
{
    if (!vm_base || g_glyphs.slot_count == 0) return;
    if (g_glyphs.kbm_hash == 0) {
        g_glyphs.kbm_hash       = glyph_fnv1a64(g_acv_kbm_glyphs_dxt5, kGlyphTexBytes);
        g_glyphs.xbox360_hash   = glyph_fnv1a64(g_acv_xbox360_glyphs_dxt5, kGlyphTexBytes);
        g_glyphs.steamdeck_hash = glyph_fnv1a64(g_acv_steamdeck_glyphs_dxt5, kGlyphTexBytes);
    }

    int applied_slots = 0;
    for (int i = 0; i < g_glyphs.slot_count; i++) {
        GlyphSlot& s = g_glyphs.slots[i];
        if (!s.has_orig || s.ea == 0u) continue;
        uint32_t reg_end = 0;
        if (!is_writable_commit(s.ea, &reg_end) || reg_end < s.ea + kGlyphTexBytes) {
            s.has_orig = false;
            continue;
        }
        uint8_t* dst = vm_base + s.ea;
        const uint64_t cur_h = glyph_fnv1a64(dst, kGlyphTexBytes);
        /* Safety guard: only overwrite memory that STILL holds either the original PS3
         * glyph sheet or one of our known replacement sheets (never clobber freed/reused memory). */
        const bool known_live = (cur_h == s.orig_hash ||
                                 cur_h == g_glyphs.kbm_hash ||
                                 cur_h == g_glyphs.xbox360_hash ||
                                 cur_h == g_glyphs.steamdeck_hash);
        if (!known_live) {
            if (glyph_trace_enabled()) {
                std::printf("[ACV-Glyphs] slot 0x%08X repurposed by guest (cur=0x%016llX); detaching\n",
                            s.ea, static_cast<unsigned long long>(cur_h));
                std::fflush(stdout);
            }
            s.has_orig = false;
            continue;
        }
        const uint8_t* target_src  = s.orig_dxt5;
        uint64_t       target_hash = s.orig_hash;
        if (desired == GlyphScheme::Kbm) {
            target_src  = g_acv_kbm_glyphs_dxt5;
            target_hash = g_glyphs.kbm_hash;
        } else if (desired == GlyphScheme::Xbox360) {
            target_src  = g_acv_xbox360_glyphs_dxt5;
            target_hash = g_glyphs.xbox360_hash;
        } else if (desired == GlyphScheme::SteamDeck) {
            target_src  = g_acv_steamdeck_glyphs_dxt5;
            target_hash = g_glyphs.steamdeck_hash;
        }
        if (cur_h != target_hash) {
            std::memcpy(dst, target_src, kGlyphTexBytes);
        }
        applied_slots++;
    }

    if (applied_slots > 0) {
        const bool changed = !g_glyphs.applied_valid || g_glyphs.applied_scheme != desired;
        g_glyphs.applied_scheme = desired;
        g_glyphs.applied_valid  = true;
        if (changed && glyph_trace_enabled()) {
            std::printf("[ACV-Glyphs] active glyphs -> %s (%d guest slot%s)\n",
                        scheme_name(desired),
                        applied_slots, applied_slots == 1 ? "" : "s");
            std::fflush(stdout);
        }
    }
}

void ensure_discovered_locked(uint64_t t_now)
{
    if (!vm_base) return;
    /* Check if any slot is still alive. */
    int alive = 0;
    for (int i = 0; i < g_glyphs.slot_count; i++) {
        if (g_glyphs.slots[i].has_orig) alive++;
    }
    if (alive > 0) return;
    if (g_glyphs.slot_count > 0) {
        /* All previously tracked slots were freed/repurposed by the guest; clear and allow re-scan. */
        g_glyphs.slot_count    = 0;
        g_glyphs.applied_valid = false;
        g_glyphs.scan_attempts = 0;
    }

    /* Rate-limit scans: every 1.5s for the first 20 attempts (~30s), then every 5.0s
     * indefinitely so late-loaded or reloaded font atlases are always discovered. */
    const uint64_t interval_us = (g_glyphs.scan_attempts < 20) ? 1500000ull : 5000000ull;
    if (g_glyphs.last_scan_us != 0 && t_now >= g_glyphs.last_scan_us &&
        (t_now - g_glyphs.last_scan_us) < interval_us) {
        return;
    }
    g_glyphs.last_scan_us = t_now;
    if (g_glyphs.scan_attempts < 1000) g_glyphs.scan_attempts++;

    /* RSX local VRAM (0xC0000000..0xCE000000) first: ACV keeps font textures resident
     * in local VRAM; fall back to main heap (0x40000000..0x4E000000) if needed. */
    scan_range_locked(0xC0000000u, 0xCE000000u);
    if (g_glyphs.slot_count == 0) {
        scan_range_locked(0x40000000u, 0x4E000000u);
    }
}

} // namespace

/* All guest VRAM reads/writes are deferred to glyphs_tick() on the PPU thread so
 * window/overlay threads never race guest memory allocation or RSX texture binds. */
void glyphs_set_mode(GlyphMode mode)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.set_mode(mode);
}

void glyphs_set_kbm_enabled(bool enabled)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.set_kbm_enabled(enabled);
}

void glyphs_notify_kbm_activity()
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.on_kbm_activity();
}

void glyphs_notify_gamepad_activity(GlyphScheme pad_scheme)
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.on_gamepad_activity(pad_scheme);
}

GlyphScheme glyphs_active_scheme()
{
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    return g_glyphs.tracker.active_scheme();
}

void glyphs_tick(bool keys_out)
{
    const uint64_t t_now = now_us();
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.tracker.set_keys_out(keys_out);
    ensure_discovered_locked(t_now);
    const GlyphScheme desired = g_glyphs.tracker.active_scheme();
    constexpr uint64_t kVerifyIntervalUs = 2000000ull; /* periodic slot integrity check every 2s */
    const bool due_verify = (g_glyphs.last_verify_us == 0u || t_now < g_glyphs.last_verify_us ||
                             (t_now - g_glyphs.last_verify_us) >= kVerifyIntervalUs);
    if (g_glyphs.slot_count > 0 && (!g_glyphs.applied_valid || desired != g_glyphs.applied_scheme || due_verify)) {
        g_glyphs.last_verify_us = t_now;
        apply_scheme_locked(desired);
    }
}

void glyphs_sync_now()
{
    const uint64_t t_now = now_us();
    std::lock_guard<std::mutex> lk(g_glyphs.mtx);
    g_glyphs.scan_attempts = 0;
    g_glyphs.last_scan_us  = 0;
    ensure_discovered_locked(t_now);
    g_glyphs.last_verify_us = t_now;
    apply_scheme_locked(g_glyphs.tracker.active_scheme());
}

#else /* ACV_GLYPHS_UNIT_TEST */

void        glyphs_set_mode(GlyphMode) {}
void        glyphs_set_kbm_enabled(bool) {}
void        glyphs_notify_kbm_activity() {}
void        glyphs_notify_gamepad_activity(GlyphScheme) {}
GlyphScheme glyphs_active_scheme() { return GlyphScheme::PlayStation; }
void        glyphs_tick(bool) {}
void        glyphs_sync_now() {}

#endif /* ACV_GLYPHS_UNIT_TEST */

} // namespace acv
