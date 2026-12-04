#pragma once

#include <cstddef>
#include <cstdint>

namespace acv {

/* Welcome Screen ("Notice of Online Service Termination") FMG IDs in
 * BLUS30516 v01.03 patch.bnd:\lang\<lang>\text\menu\welcometips.fmg. */
inline constexpr uint32_t kWelcomeNoticeHeaderId = 8u;
inline constexpr uint32_t kWelcomeNoticeBodyId   = 1008u;

inline constexpr const char* kWelcomeNoticeHeaderText =
    "OveredV - ACV Recompilation v0.1";

inline constexpr const char* kWelcomeNoticeBodyText =
    "OveredV v0.1...\n"
    "Vibe coded sorcery, I make no guarantees.\n"
    "Mind the dust.";

/* In-place patch of a big-endian UTF-16 FromSoftware FMG buffer.
 * Strictly bounds-checked against max_buf_bytes and the FMG's own file_size,
 * and refuses to overwrite if the replacement exceeds the original entry's
 * UTF-16 code-unit length (so no byte past the original NUL terminator is
 * ever touched). Returns true on success. */
bool patch_fmg_utf16be_inplace(uint8_t* fmg_buf, size_t max_buf_bytes,
                               uint32_t target_id, const char* replacement_utf8);

/* Patch both the Welcome Screen server-termination header (ID 8) and body
 * (ID 1008) inside a loaded welcometips.fmg buffer. Returns count patched
 * (0, 1, or 2). */
int patch_welcome_tips_fmg(uint8_t* fmg_buf, size_t max_buf_bytes);

#ifndef ACV_WELCOME_UNIT_TEST
/* Install PPU hook on WelcomeTips loader (0x00825E48) to replace the v01.03
 * online service termination notice in guest RAM at runtime. Disabled if
 * ACV_WELCOME_STOCK=1 is set in the environment. */
void welcome_install_hooks();
#endif

}  // namespace acv
