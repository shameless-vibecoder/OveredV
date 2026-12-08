#include "acv_decal_fix.h"

#include <cassert>
#include <cstdint>
#include <cstdio>

int main()
{
    /* Verify exact jump-table mapping for BLUS30516 v01.03 func_0092CE50
     * (Decal Parts Select focused widget ID -> part index for func_0092CBF4):
     *   11001 -> 1 (0x0092CF38)
     *   11002 -> 2 (0x0092CF44)
     *   11003 -> 3 (0x0092CF50 -- previously hit unresolved indirect call!)
     *   11004 -> 4 (0x0092CF5C)
     *   11005 -> -1 (0x0092CF18 -- early return without tail-calling func_0092CBF4)
     *   other -> 0 (0x0092CEC0 -- default arm)
     */
    assert(acv::decal_part_for_widget_id(11001u) == 1);
    assert(acv::decal_part_for_widget_id(11002u) == 2);
    assert(acv::decal_part_for_widget_id(11003u) == 3);
    assert(acv::decal_part_for_widget_id(11004u) == 4);
    assert(acv::decal_part_for_widget_id(11005u) == -1);

    /* Boundary and out-of-range IDs must take default arm (0), including unsigned underflow. */
    assert(acv::decal_part_for_widget_id(0u) == 0);
    assert(acv::decal_part_for_widget_id(11000u) == 0);
    assert(acv::decal_part_for_widget_id(11006u) == 0);
    assert(acv::decal_part_for_widget_id(0xFFFFFFFFu) == 0);

    std::printf("test_acv_decal_fix: ALL PASS\n");
    return 0;
}
