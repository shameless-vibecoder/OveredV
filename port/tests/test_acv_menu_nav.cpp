/*
 * test_acv_menu_nav.cpp - Standalone unit tests for acv_menu_nav.h
 *
 * Covers:
 *   - Analog stick deadzone & dominant-axis conversion (int16 SDL/XInput & uint8 HID)
 *   - Edge detection, directional auto-repeat timing, non-repeating buttons,
 *     and opening-hold suppression (preventing gameplay buttons leaking into overlay)
 *   - Pre-boot 2D spatial navigation: 5 top-left sidebar tabs + LAUNCH + QUIT
 *     <-> right content pane (Profiles + button bar, 2x2 Controls grid, steppers)
 *   - In-Game Overlay 2D spatial navigation: Top Page Tabs <-> 2-column settings
 *     <-> Bottom Action Bar, plus Page 1 side-by-side Reset button isolation
 *   - Hidden-focus safety (A/X reveals focus without firing unseen buttons)
 *   - Focus persistence when list items shift or disable across frames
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

    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadDown);

    t += 200000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadNone);

    t += 150000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadDown);

    t += 50000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadNone);
    t += 50000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadDown, t), acv::kMenuPadDown);

    /* Non-directional Accept and StepBack NEVER auto-repeat while held */
    t += 10000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept, t), acv::kMenuPadAccept);
    t += 500000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept, t), acv::kMenuPadNone);

    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadStepBack, t), acv::kMenuPadStepBack);
    t += 500000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadStepBack, t), acv::kMenuPadNone);

    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadNone, t), acv::kMenuPadNone);
    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept, t), acv::kMenuPadAccept);
}

void test_repeater_opening_hold_suppression()
{
    acv::MenuPadRepeater rep;
    uint64_t t = 5000000ull;

    rep.arm_suppress_on_next_poll();
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp, t), acv::kMenuPadNone);

    t += 500000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp, t), acv::kMenuPadNone);

    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp | acv::kMenuPadDown, t), acv::kMenuPadDown);

    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadUp, t), acv::kMenuPadNone);
    t += 20000ull;
    EXPECT_EQ(rep.poll(acv::kMenuPadAccept | acv::kMenuPadUp, t), acv::kMenuPadAccept);
}

void test_preboot_left_rail_and_profiles_2d()
{
    /* Mirrors draw_preboot_menu_locked on Tab::Profiles (tab 0 active):
     *   0..4: 5 top-left sidebar tabs (LeftRail)
     *   5..6: Profile 0, Profile 1 (Content)
     *   7..9: [+ NEW] [CLONE] [DELETE] (Content, group=10)
     *   10..11: LAUNCH GAME, QUIT (LeftRail) */
    std::vector<acv::MenuFocusItem> items = {
        {  60,  92, 244, 33,  1, 0,  0, false, acv::kNavZoneLeftRail, true  }, /* Tab 0 */
        {  60, 131, 244, 33,  1, 1,  0, false, acv::kNavZoneLeftRail, false }, /* Tab 1 */
        {  60, 170, 244, 33,  1, 2,  0, false, acv::kNavZoneLeftRail, false }, /* Tab 2 */
        {  60, 209, 244, 33,  1, 3,  0, false, acv::kNavZoneLeftRail, false }, /* Tab 3 */
        {  60, 248, 244, 33,  1, 4,  0, false, acv::kNavZoneLeftRail, false }, /* Tab 4 */
        { 338, 148, 866, 46, 10, 0,  0, false, acv::kNavZoneContent,  false }, /* Profile 0 */
        { 338, 204, 866, 46, 10, 1,  0, false, acv::kNavZoneContent,  false }, /* Profile 1 */
        { 324, 570, 210, 48, 11, 0, 10, false, acv::kNavZoneContent,  false }, /* + NEW */
        { 550, 570, 210, 48, 12, 0, 10, false, acv::kNavZoneContent,  false }, /* CLONE */
        { 776, 570, 210, 48, 13, 0, 10, false, acv::kNavZoneContent,  false }, /* DELETE */
        {  60, 508, 244, 58,  2, 0,  0, false, acv::kNavZoneLeftRail, false }, /* LAUNCH */
        {  60, 578, 244, 44,  3, 0,  0, false, acv::kNavZoneLeftRail, false }, /* QUIT */
    };

    acv::MenuNavState nav;
    nav.reset(true);
    nav.focus_target(1, 0); /* Start on Save Profiles (top-left tab 0) */
    nav.sync_items(items);
    EXPECT_EQ(nav.focus_index(), 0);

    /* Walk down all 5 top-left buttons -> LAUNCH -> QUIT -> wrap to Tab 0 */
    auto c = nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::FocusChanged));
    EXPECT_EQ(c.action, 1);
    EXPECT_EQ(c.param, 1);
    EXPECT_EQ(nav.focus_index(), 1);

    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 2);
    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 3);
    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 4);
    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 10); /* LAUNCH */
    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 11); /* QUIT */
    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 0);  /* Wrap -> Tab 0 */

    /* Up from Tab 0 wraps straight to QUIT */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 11);
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 0);

    /* Right from Tab 0 jumps straight into Profile 0 in Content */
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 5);
    EXPECT_EQ(nav.focused_zone(), acv::kNavZoneContent);

    /* Down from Profile 0 -> Profile 1 -> snaps to leftmost + NEW (NOT DELETE!) */
    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 6);
    nav.handle_input(acv::kMenuPadDown, items); EXPECT_EQ(nav.focus_index(), 7); /* + NEW */

    /* Right/Left across [+ NEW] [CLONE] [DELETE] */
    nav.handle_input(acv::kMenuPadRight, items); EXPECT_EQ(nav.focus_index(), 8); /* CLONE */
    nav.handle_input(acv::kMenuPadRight, items); EXPECT_EQ(nav.focus_index(), 9); /* DELETE */
    nav.handle_input(acv::kMenuPadLeft, items);  EXPECT_EQ(nav.focus_index(), 8); /* CLONE */
    nav.handle_input(acv::kMenuPadLeft, items);  EXPECT_EQ(nav.focus_index(), 7); /* + NEW */

    /* Left from + NEW (y=570) crosses cleanly to QUIT on LeftRail */
    nav.handle_input(acv::kMenuPadLeft, items);
    EXPECT_EQ(nav.focus_index(), 11); /* QUIT */

    /* Right from LAUNCH (y=508) crosses cleanly to + NEW (y=570) */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 10); /* LAUNCH */
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 7); /* + NEW */

    /* Up from + NEW -> Profile 1 -> Left snaps cleanly back to active Tab 0! */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 6);
    nav.handle_input(acv::kMenuPadLeft, items);
    EXPECT_EQ(nav.focus_index(), 0); /* Active Tab 0 */
}

void test_preboot_controls_2x2_grid_and_steppers()
{
    /* Mirrors Tab::Controls (tab 3 active) with 2x2 setting rows + wide button */
    std::vector<acv::MenuFocusItem> items = {
        {  60,  92, 244, 33,  1, 0, 0, false, acv::kNavZoneLeftRail, false },
        {  60, 131, 244, 33,  1, 1, 0, false, acv::kNavZoneLeftRail, false },
        {  60, 170, 244, 33,  1, 2, 0, false, acv::kNavZoneLeftRail, false },
        {  60, 209, 244, 33,  1, 3, 0, false, acv::kNavZoneLeftRail, true  }, /* Active Tab 3 */
        {  60, 248, 244, 33,  1, 4, 0, false, acv::kNavZoneLeftRail, false },
        { 338, 148, 426, 38, 20, +1, 0, true,  acv::kNavZoneContent,  false }, /* KB+M Preset */
        { 778, 148, 426, 38, 21, +1, 0, true,  acv::kNavZoneContent,  false }, /* Mouse-Look */
        { 338, 194, 426, 38, 22, +1, 0, true,  acv::kNavZoneContent,  false }, /* Mouse Menus */
        { 778, 194, 426, 38, 23, +1, 0, true,  acv::kNavZoneContent,  false }, /* Button Glyphs */
        { 338, 240, 866, 36,  1,  4, 0, false, acv::kNavZoneContent,  false }, /* OPEN AIM */
        {  60, 508, 244, 58,  2,  0, 0, false, acv::kNavZoneLeftRail, false }, /* LAUNCH */
        {  60, 578, 244, 44,  3,  0, 0, false, acv::kNavZoneLeftRail, false }, /* QUIT */
    };

    acv::MenuNavState nav;
    nav.reset(true);
    nav.focus_target(1, 3);
    nav.sync_items(items);
    EXPECT_EQ(nav.focus_index(), 3);

    /* Right from Tab 3 -> KB+M Preset (top-left of content) */
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 5);

    /* Right moves horizontally to Mouse-Look (NOT toggling KB+M!) */
    auto c = nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::FocusChanged));
    EXPECT_EQ(nav.focus_index(), 6);

    /* Down from Mouse-Look stays in right column -> Button Glyphs */
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 8);

    /* A steps Button Glyphs forward (+1); X (StepBack) steps backward (-1) */
    c = nav.handle_input(acv::kMenuPadAccept, items);
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::Activate));
    EXPECT_EQ(c.action, 23);
    EXPECT_EQ(c.param, +1);

    c = nav.handle_input(acv::kMenuPadStepBack, items);
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::Activate));
    EXPECT_EQ(c.action, 23);
    EXPECT_EQ(c.param, -1);

    /* Down from Button Glyphs -> OPEN AIM (Content, action=1, param=4):
     * must NOT alias Tab 4 (LeftRail, action=1, param=4)! */
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 9);
    EXPECT_EQ(nav.focused_zone(), acv::kNavZoneContent);
    EXPECT_TRUE(nav.is_focused(1, 4, acv::kNavZoneContent));
    EXPECT_TRUE(!nav.is_focused(1, 4, acv::kNavZoneLeftRail));

    /* Up from OPEN AIM -> Mouse Menus -> Left returns to active Tab 3 (no tab switch!) */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 7);
    nav.handle_input(acv::kMenuPadLeft, items);
    EXPECT_EQ(nav.focus_index(), 3);
}

void test_ingame_overlay_two_columns_and_tabs()
{
    /* Mirrors In-Game Overlay Page 0:
     *   0..1: Top Page Tabs (TopTabs)
     *   2..4: Left Column rows (Content)
     *   5..7: Right Column rows + OPEN AIM below summary box (Content)
     *   8..10: Bottom bar [RESUME, MAIN MENU, QUIT] (BottomBar) */
    std::vector<acv::MenuFocusItem> items = {
        {  98,  94, 276, 32,  1,  0,  0, false, acv::kNavZoneTopTabs,   true  }, /* Page 0 tab */
        { 384,  94, 276, 32,  1,  1,  0, false, acv::kNavZoneTopTabs,   false }, /* Page 1 tab */
        { 110, 166, 508, 36, 10, +1,  0, true,  acv::kNavZoneContent,   false }, /* L0: Resolution */
        { 110, 376, 508, 36, 11, +1,  0, true,  acv::kNavZoneContent,   false }, /* L5: Borderless */
        { 110, 460, 508, 36, 12, +1,  0, true,  acv::kNavZoneContent,   false }, /* L7: SPU Boost */
        { 662, 166, 508, 36, 13, +1,  0, true,  acv::kNavZoneContent,   false }, /* R0: Mouse-Look */
        { 662, 334, 508, 36, 14, +1,  0, true,  acv::kNavZoneContent,   false }, /* R4: Reticle Col */
        { 662, 458, 508, 42,  1,  1,  0, false, acv::kNavZoneContent,   false }, /* R5: OPEN AIM */
        {  98, 586, 396, 48, 20,  0, 30, false, acv::kNavZoneBottomBar, false }, /* RESUME */
        { 510, 586, 420, 48, 21,  0, 30, false, acv::kNavZoneBottomBar, false }, /* MAIN MENU */
        { 946, 586, 236, 48, 22,  0, 30, false, acv::kNavZoneBottomBar, false }, /* QUIT */
    };

    acv::MenuNavState nav;
    nav.reset(true);
    nav.focus_target(10, +1); /* Start on Resolution */
    nav.sync_items(items);
    EXPECT_EQ(nav.focus_index(), 2);

    /* Right crosses cleanly from Left Column (Resolution) to Right Column (Mouse-Look) */
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 5);

    /* Up from top of Right Column snaps to ACTIVE Top Tab (Page 0, not Page 1!) */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 0);

    /* Right on Top Tabs moves to Page 1 tab; Right again wraps to Page 0 */
    nav.handle_input(acv::kMenuPadRight, items); EXPECT_EQ(nav.focus_index(), 1);
    nav.handle_input(acv::kMenuPadRight, items); EXPECT_EQ(nav.focus_index(), 0);

    /* Down from Page 0 tab re-enters Resolution */
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 2);

    /* Down from Reticle Color (idx 6) jumps over summary box to OPEN AIM (idx 7), NOT Borderless (idx 3) */
    nav.focus_target(14, +1);
    nav.sync_items(items);
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 7); /* OPEN AIM */

    /* Down from OPEN AIM enters bottom bar on right side (QUIT or MAIN MENU, never RESUME) */
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_TRUE(nav.focus_index() == 9 || nav.focus_index() == 10);

    /* Bottom bar Left/Right wraps cleanly */
    nav.focus_target(20, 0); /* RESUME */
    nav.sync_items(items);
    nav.handle_input(acv::kMenuPadLeft, items);  EXPECT_EQ(nav.focus_index(), 10); /* QUIT */
    nav.handle_input(acv::kMenuPadRight, items); EXPECT_EQ(nav.focus_index(), 8);  /* RESUME */

    /* Up from RESUME returns to SPU Boost (bottom of left column) */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 4);
}

void test_overlay_page1_side_reset_isolation()
{
    /* Mirrors Overlay Page 1 where Invert Mouse Y (y=465..498) and RESET (y=474..512)
     * sit side-by-side: Down from Invert Mouse Y must go to RESUME, Right goes to RESET. */
    std::vector<acv::MenuFocusItem> items = {
        {  98,  94, 276, 32,  1,  0,  0, false, acv::kNavZoneTopTabs,   false },
        { 384,  94, 276, 32,  1,  1,  0, false, acv::kNavZoneTopTabs,   true  },
        { 110, 465, 616, 33, 30, +1,  0, true,  acv::kNavZoneContent,   false }, /* Invert Mouse Y */
        { 754, 474, 428, 38, 31,  0,  0, false, acv::kNavZoneContent,   false }, /* RESET DEFAULTS */
        {  98, 586, 396, 48, 20,  0, 30, false, acv::kNavZoneBottomBar, false }, /* RESUME */
        { 510, 586, 420, 48, 21,  0, 30, false, acv::kNavZoneBottomBar, false }, /* MAIN MENU */
        { 946, 586, 236, 48, 22,  0, 30, false, acv::kNavZoneBottomBar, false }, /* QUIT */
    };

    acv::MenuNavState nav;
    nav.reset(true);
    nav.focus_target(30, +1);
    nav.sync_items(items);

    /* Down goes straight to RESUME (BottomBar), not side-by-side RESET */
    nav.handle_input(acv::kMenuPadDown, items);
    EXPECT_EQ(nav.focus_index(), 4);

    /* Back to Invert Mouse Y -> Right reaches RESET, Left returns to Invert Mouse Y */
    nav.handle_input(acv::kMenuPadUp, items);
    EXPECT_EQ(nav.focus_index(), 2);
    nav.handle_input(acv::kMenuPadRight, items);
    EXPECT_EQ(nav.focus_index(), 3);
    nav.handle_input(acv::kMenuPadLeft, items);
    EXPECT_EQ(nav.focus_index(), 2);
}

void test_hidden_focus_and_list_shrink_safety()
{
    std::vector<acv::MenuFocusItem> items = {
        { 368, 418, 260, 48, 100, 0, 20, false, acv::kNavZoneDefault, false }, /* CONFIRM */
        { 652, 418, 260, 48, 101, 0, 20, false, acv::kNavZoneDefault, false }, /* CANCEL */
    };
    acv::MenuNavState nav;
    nav.sync_items(items);
    EXPECT_TRUE(!nav.pad_focus_active());

    /* First Accept when focus is hidden must reveal focus WITHOUT firing CONFIRM */
    auto c = nav.handle_input(acv::kMenuPadAccept, items);
    EXPECT_TRUE(nav.pad_focus_active());
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::FocusChanged));
    EXPECT_EQ(nav.focus_index(), 0);

    /* Second Accept fires CONFIRM */
    c = nav.handle_input(acv::kMenuPadAccept, items);
    EXPECT_EQ(static_cast<int>(c.kind), static_cast<int>(acv::MenuNavCmdKind::Activate));
    EXPECT_EQ(c.action, 100);

    /* Left/Right wraps across modal buttons */
    nav.handle_input(acv::kMenuPadRight, items); EXPECT_EQ(nav.focus_index(), 1);
    nav.handle_input(acv::kMenuPadRight, items); EXPECT_EQ(nav.focus_index(), 0);
    nav.handle_input(acv::kMenuPadLeft, items);  EXPECT_EQ(nav.focus_index(), 1);

    /* List shrink clamps safely */
    items.pop_back();
    nav.sync_items(items);
    EXPECT_EQ(nav.focus_index(), 0);

    /* Empty item list does not crash */
    std::vector<acv::MenuFocusItem> empty;
    nav.sync_items(empty);
    EXPECT_EQ(nav.focus_index(), -1);
    EXPECT_EQ(static_cast<int>(nav.handle_input(acv::kMenuPadDown, empty).kind),
              static_cast<int>(acv::MenuNavCmdKind::None));
}

void test_blade_zone_transitions()
{
    using namespace acv;
    std::vector<MenuFocusItem> items{{16, 56, 272, 608, 100, 0, 0, false, kNavZoneBlades, false},
                                     {296, 160, 300, 32, 200, 0, 0, false, kNavZoneContent, false},
                                     {296, 210, 300, 32, 201, 0, 0, false, kNavZoneContent, false},
                                     {992, 56, 272, 300, 102, 0, 0, false, kNavZoneBlades, false},
                                     {992, 364, 272, 300, 103, 0, 0, false, kNavZoneBlades, false},
                                     {296, 100, 300, 34, 300, 0, 0, false, kNavZoneTopTabs, true},
                                     {724, 12, 96, 24, 400, 0, 0, false, kNavZoneTopBar, false},
                                     {756, 680, 216, 32, 500, 0, 30, false, kNavZoneBottomBar, false}};
    MenuNavState nav;
    nav.reset(true);
    nav.focus_target(200, 0, kNavZoneContent);
    nav.sync_items(items);
    EXPECT_EQ(nav.handle_input(kMenuPadLeft, items).action, 100);
    EXPECT_EQ(nav.handle_input(kMenuPadRight, items).action, 201);
    // Direction repeats remain inside the expanded blade.
    EXPECT_EQ(static_cast<int>(nav.handle_input(kMenuPadRight, items, false).kind),
              static_cast<int>(MenuNavCmdKind::None));
    EXPECT_EQ(nav.handle_input(kMenuPadRight, items, true).action, 102);
    EXPECT_EQ(nav.handle_input(kMenuPadDown, items).action, 103);
    EXPECT_EQ(nav.handle_input(kMenuPadUp, items).action, 102);
    nav.focus_target(300, 0, kNavZoneTopTabs);
    nav.sync_items(items);
    EXPECT_EQ(nav.handle_input(kMenuPadUp, items).action, 400);
    EXPECT_EQ(nav.handle_input(kMenuPadDown, items).action, 300);
    // Down from folder tabs must enter the blade's content, not jump straight to the bottom bar.
    EXPECT_EQ(nav.handle_input(kMenuPadDown, items).action, 200);
    nav.focus_target(201, 0, kNavZoneContent);
    nav.sync_items(items);
    EXPECT_EQ(nav.handle_input(kMenuPadDown, items).action, 500);
    EXPECT_EQ(nav.handle_input(kMenuPadUp, items).action, 201);
    MenuPadRepeater repeat;
    repeat.poll(kMenuPadRight, 1000000);
    EXPECT_EQ(repeat.fresh_directions(), static_cast<uint32_t>(kMenuPadRight));
    repeat.poll(kMenuPadRight, 1400000);
    EXPECT_EQ(repeat.fresh_directions(), 0u);
}

} // namespace

int main()
{
    test_blade_zone_transitions();
    test_stick_conversion();
    test_repeater_edges_and_auto_repeat();
    test_repeater_opening_hold_suppression();
    test_preboot_left_rail_and_profiles_2d();
    test_preboot_controls_2x2_grid_and_steppers();
    test_ingame_overlay_two_columns_and_tabs();
    test_overlay_page1_side_reset_isolation();
    test_hidden_focus_and_list_shrink_safety();

    if (g_failures == 0) {
        std::printf("PASS: test_acv_menu_nav (all checks passed)\n");
        return 0;
    }
    std::fprintf(stderr, "FAIL: test_acv_menu_nav (%d failures)\n", g_failures);
    return 1;
}
