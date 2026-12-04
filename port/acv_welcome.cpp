#include "acv_welcome.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef ACV_WELCOME_UNIT_TEST
#  include "ps3emu/ppu_lift.h"
extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}
void func_00825E48(ppu_context* ctx); /* WelcomeTips::Init (loads welcometips.fmg) */
#endif

namespace acv {

namespace {

inline uint32_t read_be32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

inline uint16_t read_be16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline void write_be16(uint8_t* p, uint16_t v)
{
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

/* Decode UTF-8 BMP string into UTF-16 code units. Rejects invalid sequences
 * or non-BMP code points cleanly (returns false). */
bool decode_utf8_bmp(const char* s, std::vector<uint16_t>& out)
{
    out.clear();
    if (!s) return false;
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    while (*p) {
        uint32_t cp = 0;
        if (*p < 0x80u) {
            cp = *p++;
        } else if ((*p & 0xE0u) == 0xC0u) {
            if ((p[1] & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<uint32_t>(p[0] & 0x1Fu)) << 6) |
                  static_cast<uint32_t>(p[1] & 0x3Fu);
            if (cp < 0x80u) return false;
            p += 2;
        } else if ((*p & 0xF0u) == 0xE0u) {
            if ((p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u) return false;
            cp = ((static_cast<uint32_t>(p[0] & 0x0Fu)) << 12) |
                 ((static_cast<uint32_t>(p[1] & 0x3Fu)) << 6)  |
                  static_cast<uint32_t>(p[2] & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            p += 3;
        } else {
            return false;
        }
        out.push_back(static_cast<uint16_t>(cp));
    }
    return true;
}

}  // namespace

bool patch_fmg_utf16be_inplace(uint8_t* fmg_buf, size_t max_buf_bytes,
                               uint32_t target_id, const char* replacement_utf8)
{
    constexpr size_t kFmgHeaderSize = 0x1Cu;
    constexpr size_t kMaxFmgBytes   = 16u * 1024u * 1024u;

    if (!fmg_buf || !replacement_utf8 || max_buf_bytes < kFmgHeaderSize) {
        return false;
    }

    const uint32_t version      = read_be32(fmg_buf + 0x00);
    const uint32_t file_size    = read_be32(fmg_buf + 0x04);
    const uint8_t  format_ver   = fmg_buf[0x08];
    const uint8_t  big_endian   = fmg_buf[0x09];
    const uint32_t range_count  = read_be32(fmg_buf + 0x0C);
    const uint32_t string_count = read_be32(fmg_buf + 0x10);
    const uint32_t offsets_off  = read_be32(fmg_buf + 0x14);

    if (version != 0x00010000u || format_ver != 0x01u || big_endian == 0u) return false;
    if (file_size < kFmgHeaderSize || file_size > max_buf_bytes || file_size > kMaxFmgBytes) {
        return false;
    }
    if (range_count > (file_size - kFmgHeaderSize) / 12u) return false;
    const size_t ranges_end = kFmgHeaderSize + static_cast<size_t>(range_count) * 12u;
    if (offsets_off < ranges_end || offsets_off > file_size) return false;
    if (string_count > (file_size - offsets_off) / 4u) return false;
    const size_t min_str_off = static_cast<size_t>(offsets_off) +
                               static_cast<size_t>(string_count) * 4u;

    /* Find string index via range table (mirrors func_0026B520). */
    bool found = false;
    uint32_t str_index = 0;
    for (uint32_t i = 0; i < range_count; i++) {
        const uint8_t* r = fmg_buf + kFmgHeaderSize + static_cast<size_t>(i) * 12u;
        const uint32_t first_index = read_be32(r + 0);
        const uint32_t first_id    = read_be32(r + 4);
        const uint32_t last_id     = read_be32(r + 8);
        if (first_id <= last_id && target_id >= first_id && target_id <= last_id) {
            const uint32_t delta = target_id - first_id;
            if (delta > string_count || first_index > string_count - delta) {
                return false;
            }
            str_index = first_index + delta;
            found = true;
            break;
        }
    }
    if (!found || str_index >= string_count) return false;

    const uint32_t str_off = read_be32(fmg_buf + offsets_off + static_cast<size_t>(str_index) * 4u);
    if (str_off < min_str_off || (str_off & 1u) != 0u ||
        str_off >= file_size || file_size - str_off < 2u) {
        return false;
    }

    /* Measure existing UTF-16BE string capacity up to its NUL terminator. */
    size_t existing_units = 0;
    bool has_nul = false;
    for (size_t pos = str_off; pos + 2u <= file_size; pos += 2u) {
        if (read_be16(fmg_buf + pos) == 0u) {
            has_nul = true;
            break;
        }
        existing_units++;
    }
    if (!has_nul) return false;

    std::vector<uint16_t> units;
    if (!decode_utf8_bmp(replacement_utf8, units)) return false;
    if (units.size() > existing_units) return false;

    /* Overwrite in-place and zero-fill trailing unused code units up to the
     * original NUL terminator so no stale tail bytes remain in memory. */
    uint8_t* dst = fmg_buf + str_off;
    for (size_t i = 0; i < units.size(); i++) {
        write_be16(dst + i * 2u, units[i]);
    }
    for (size_t i = units.size(); i <= existing_units; i++) {
        write_be16(dst + i * 2u, 0u);
    }
    return true;
}

int patch_welcome_tips_fmg(uint8_t* fmg_buf, size_t max_buf_bytes)
{
    int patched = 0;
    if (patch_fmg_utf16be_inplace(fmg_buf, max_buf_bytes,
                                  kWelcomeNoticeHeaderId, kWelcomeNoticeHeaderText)) {
        patched++;
    }
    if (patch_fmg_utf16be_inplace(fmg_buf, max_buf_bytes,
                                  kWelcomeNoticeBodyId, kWelcomeNoticeBodyText)) {
        patched++;
    }
    return patched;
}

#ifndef ACV_WELCOME_UNIT_TEST

namespace {

constexpr uint32_t kAddrWelcomeTipsInit = 0x00825E48u;
constexpr uint32_t kGuestAddrLimit      = 0xF0000000u;
constexpr size_t   kMaxWelcomeFmgScan   = 1024u * 1024u;

void hook_welcome_tips_init(ppu_context* ctx)
{
    const uint32_t self_va = static_cast<uint32_t>(ctx->gpr[3]);
    func_00825E48(ctx);

    if (!vm_base || self_va < 0x00010000u || self_va >= kGuestAddrLimit - 0x2E8u) {
        return;
    }

    const uint32_t fmg_va     = vm_read32(self_va + 0x2D0u);
    const uint32_t res_ptr    = vm_read32(self_va + 0x2DCu);
    const uint32_t res_size   = vm_read32(self_va + 0x2E0u);
    if (fmg_va < 0x00010000u || fmg_va >= kGuestAddrLimit - 0x1Cu || fmg_va != res_ptr) {
        return;
    }
    if (res_size < 0x1Cu || res_size > kMaxWelcomeFmgScan || res_size > kGuestAddrLimit - fmg_va) {
        return;
    }

    const int n = patch_welcome_tips_fmg(vm_base + fmg_va, static_cast<size_t>(res_size));
    if (n > 0) {
        std::fprintf(stderr,
                     "[acv-welcome] patched %d Welcome Screen notice string(s) at fmg=0x%08x\n",
                     n, fmg_va);
    }
}

}  // namespace

void welcome_install_hooks()
{
    if (const char* stock = std::getenv("ACV_WELCOME_STOCK");
        stock && std::strcmp(stock, "1") == 0) {
        return;
    }
    ppu_register_function(kAddrWelcomeTipsInit, hook_welcome_tips_init);
}

#endif

}  // namespace acv
