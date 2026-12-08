#pragma once

#include <cstdint>

namespace acv {

/* Pure mapping from ACV Decal Parts Select focused widget ID (BLUS30516 v01.03,
 * func_0092CE50 @ 0x0092CE50) to the part index passed to func_0092CBF4:
 *   11001 -> 1
 *   11002 -> 2
 *   11003 -> 3
 *   11004 -> 4
 *   11005 -> -1 (no-op return, loc_0092CF18)
 *   other -> 0  (default arm, 0x0092CEC0)
 */
int32_t decal_part_for_widget_id(uint32_t widget_id);

/* Install runtime PPU override for func_0092CE50 so existing user-built
 * overedv_game.so/.dll modules do not hit the unlifted inline jump table
 * at 0x0092CF00 when selecting/applying decals. */
void decal_fix_install_hooks();

} // namespace acv
