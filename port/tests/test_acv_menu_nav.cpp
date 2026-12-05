/*
 * test_acv_menu_nav.cpp - Standalone unit tests for acv_menu_nav.h
 *
 * Covers:
 *   - Analog stick deadzone & dominant-axis conversion (int16 SDL/XInput & uint8 HID)
 *   - Edge detection, directional auto-repeat timing, non-repeating buttons,
 *     and opening-hold suppression (preventing gameplay buttons leaking into overlay)
 *   - Focus wrapping across vertical lists, horizontal button bar groups,
 *     Left/Right stepping on setting rows vs horizontal group traversal
 *   - Focus persistence when list items shift or disable across frames
 *   - Tab switching (L1/R1), Cancel (B), Start, and mouse <-> controller focus handoff
 */

#include "acv_menu_nav.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

int g_failures = 0;

#define EXPECT_EQ(a, b)                                                          \
    do {                                                                         \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (_a != _b) {                                                          \
            std::fprintf(stderr, "FAIL %s:%d: %s != %s (%lld vs %lld)\n",        \
                         __FILE__, __LINE__, #a, #b,                             \
                         static_cast<long long>(_a), static_cast<long long>(_b));\
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

#define EXPECT_TRUE(cond)                                                        \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

void test_stick_conversion()
{
    EXPECT_EQ(acv::menu_stick_to_dir_bits(0, 0), acv::kMenuPadNone);
    EXPECT_EQ(acv::menu_stick_to_dir_bits(14000, -14000), acv::kMenuPadNone);
    EXPECT_EQ(acv::menu_stick_to_dir_bits(-20000, 3000), acv::kMenuPadLeft);
    EXPECT_EQ(acv::menu_stick_to_dir_bits(20000, -5000), acv::kMenuPadRight);
    EXPECT_EQ(acv::menu_stick_to_dir_bits(4000, -25000), acv::kMenuPadUp);
    EXPECT_EQ(acv::menu_stick_to_dir_bits(-4000, 25000), acv::kMenuPadDown);

    /* u8 HID (center 128, 0=UP/LEFT, 255=DOWN/RIGHT) */
    EXPECT_EQ(acv::menu_stick_u8_to_dir_bits(128, 128), acv::kMenuPadNone);
    EXPECT_EQ(acv::menu_stick_u8_to_dir_bits(128, 20), acv::kMenuPadUp);
    EXPECT_EQ(acv::menu_stick_u8_to_dir_bits(128, 240), acv::kMenuPadDown);
    EXPECT_EQ(acv::menu_stick_u8_to_dir_bits(10, 130), acv::kMenuPadLeft);
    EXPECT_EQ(acv::menu_stick_u8_to_dir_bits(250, 125), acv::kMenuPadRight);
}

void test_repeater_edges_and_auto_repeat()
{
    acv::MenuPadRepeater rep;
    uint64_t t = 1000000ull;

    /* Initial rising edge triggers immediately */
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadDown);

    /* Holding before initial delay produces nothing */
    t += 200000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadNone);

    /* At initial delay (340 ms), repeat fires */
    t += 150000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadDown);

    /* Next repeat fires after 95 ms */
    t += 50000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadNone);
    t += 50000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadDown);

    /* Non-directional Accept NEVER auto-repeats while held */
    t += 10000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept, t), acv::kMenuPadAccept);
    t += 500000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept, t), acv::kMenuPadNone);

    /* Release and press again triggers fresh edge */
    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadNone, t), acv::kMenuPadNone);
    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept, t), acv::kMenuPadAccept);
}

void test_repeater_opening_hold_suppression()
{
    acv::MenuPadRepeater rep;
    uint64_t t = 5000000ull;

    /* Overlay opened while player is holding Accept + Up in gameplay */
    rep.arm_suppress_on_next_poll();
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp, t), acv::kMenuPadNone);

    /* Still held 500 ms later -> still suppressed */
    t += 500000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp, t), acv::kMenuPadNone);

    /* Pressing a NEW button (Down) while Accept is still held works immediately */
    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp | acv::kMenuPadDown, t), acv::kMenuPadDown);

    /* Releasing Accept clears its suppression; next press triggers cleanly */
    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadUp, t), acv::kMenuPadNone);
    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp, t), acv::kMenuPadAccept);
}

void test_nav_vertical_stepper_and_groups()
{
    /* Simulates In-Game Overlay Page 0:
     *   0: Resolution (stepper)
     *   1: AA (stepper)
     *   2: Open Aim Page (standalone button)
     *   3..5: Bottom bar group=30 [RESUME, MAIN MENU, QUIT] */
    std::vector<acv::MenuFocusItem> items = {
        { 100, 140, 500, 36, 10, +1,  0, true  },
        { 100, 182, 500, 36, 11, +1,  0, true  },
        { 650, 380, 500, 42, 12,  1,  0, false },
        {  98, 586, 396, 48, 20,  0, 30, false },
        { 510, 586, 420, 48, 21,  0, 30, false },
        { 946, 586, 236, 48, 22,  0, 30, false },
    };

    acv::MenuNavState nav;
    nav.sync_items(items);
    EXPECT_EQ(nav.focus_index(), 0);
    EXPECT_TRUE(!nav.pad_focus_active());

    /* Left/Right on focused stepper emits Activate with param -1 / +1 without moving focus */
    auto c = nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_TRUE(nav.pad_focus_active());
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::Activate));
    EXPECT_EQ(c.action, 10);
    EXPECT_EQ(c.param, +1);
    EXPECT_EQ(nav.focus_index(), 0);

    c = nav.handle_input(acv::kMenuPadLeft, items);
    EXPECT_EQ(c.action, 10);
    EXPECT_EQ(c.param, -1);
    EXPECT_EQ(nav.focus_index(), 0);

    /* Down walks 0 -> 1 -> 2 -> 3 (first item of bottom bar group=30) */
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 1);
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 2);
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 3);

    /* Inside horizontal group=30, Right/Left cycles 3 -> 4 -> 5 -> 3 */
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 4);
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 5);
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 3);
    nav.handle_input(acv::kMenuPadLeft, items);
    EXPECT_EQ(nav.focus_index(), 5);

    /* Accept on QUIT (idx 5) returns Activate(22, 0) */
    c = nav.handle_input(acv::kMenuPadAccept, items);
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::Activate));
    EXPECT_EQ(c.action, 22);
    EXPECT_EQ(c.param, 0);

    /* Down from ANY item in bottom group skips rest of group and wraps to 0 */
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 0);

    /* Up from 0 wraps to FIRST item of bottom group (idx 3 = RESUME), not QUIT */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 3);

    /* Up from middle of bottom group (idx 4) jumps cleanly to item above group (idx 2) */
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 4);
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 2);

    /* L1/R1/Cancel/Start return high-level commands */
    EXPECT_EQ(static_cast<int>(nav.handle_input(acv::kMenuPadPrevTab, items).kind),
              static_cast<int>(acv::MenuNavCmdKind::PrevTab));
    EXPECT_EQ(static_cast<int>(nav.handle_input(acv::kMenuPadNextTab, items).kind),
              static_cast<int>(acv::MenuNavCmdKind::NextTab));
    EXPECT_EQ(static_cast<int>(nav.handle_input(acv::kMenuPadCancel, items).kind),
              static_cast<int>(acv::MenuNavCmdKind::Cancel));
    EXPECT_EQ(static_cast<int>(nav.handle_input(acv::kMenuPadStart, items).kind),
              static_cast<int>(acv::MenuNavCmdKind::Start));
}

void test_nav_persistence_on_list_change()
{
    std::vector<acv::MenuFocusItem> items = {
        { 338, 148, 866, 46, 5, 0,  0, false }, /* Profile 0 */
        { 338, 204, 866, 46, 5, 1,  0, false }, /* Profile 1 */
        { 324, 570, 210, 48, 6, 0, 10, false }, /* New */
        { 550, 570, 210, 48, 7, 0, 10, false }, /* Clone */
        { 776, 570, 210, 48, 8, 0, 10, false }, /* Delete (enabled) */
    };
    acv::MenuNavState nav;
    nav.focus_target(8, 0);
    nav.set_pad_focus_active(true);
    nav.sync_items(items);
    EXPECT_EQ(nav.focus_index(), 4);
    EXPECT_TRUE(nav.is_focused(8, 0));

    /* Next frame: Delete button is disabled (removed from focusable list).
     * Focus must clamp safely without out-of-bounds access. */
    items.pop_back();
    nav.sync_items(items);
    EXPECT_EQ(nav.focus_index(), 3);
    EXPECT_TRUE(nav.is_focused(7, 0));

    /* Empty item list must not crash */
    std::vector<acv::MenuFocusItem> empty;
    nav.sync_items(empty);
    EXPECT_EQ(nav.focus_index(), -1);
    EXPECT_EQ(static_cast<int>(nav.handle_input(acv::kMenuPadDown, empty).kind),
              static_cast<int>(acv::MenuNavCmdKind::None));
}

} // namespace

int main()
{
    test_stick_conversion();
    test_repeater_edges_and_auto_repeat();
    test_repeater_opening_hold_suppression();
    test_nav_vertical_stepper_and_groups();
    test_nav_persistence_on_list_change();

    if (g_failures == 0) {
        std::printf("PASS: test_acv_menu_nav (all checks passed)\n");
        return 0;
    }
    std::fprintf(stderr, "FAIL: test_acv_menu_nav (%d failures)\n", g_failures);
    return 1;
}
