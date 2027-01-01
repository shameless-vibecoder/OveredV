/*
 * acv_menu_nav.h - Pure, platform-independent 2D spatial controller & keyboard
 *                  navigation for OveredV's Pre-Boot Menu, In-Game Overlay,
 *                  Modals, and In-Game OSK.
 *
 * Designed as header-only C++20 so it compiles cleanly under both Linux/Clang
 * (with ASan/UBSan) and Windows/MSVC without pulling in SDL2 or Win32 headers.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace acv {

enum MenuPadBits : uint32_t {
    kMenuPadNone     = 0u,
    kMenuPadUp       = 1u << 0,
    kMenuPadDown     = 1u << 1,
    kMenuPadLeft     = 1u << 2,
    kMenuPadRight    = 1u << 3,
    kMenuPadAccept   = 1u << 4,   /* A (Xbox/Deck) / Cross (PS) */
    kMenuPadCancel   = 1u << 5,   /* B (Xbox/Deck) / Circle (PS) */
    kMenuPadPrevTab  = 1u << 6,   /* LB / L1 */
    kMenuPadNextTab  = 1u << 7,   /* RB / R1 */
    kMenuPadStart    = 1u << 8,   /* Start / Menu / Options */
    kMenuPadStepBack = 1u << 9,   /* X (Xbox/Deck) / Square (PS): step < Value > backward */
};

constexpr uint32_t kMenuPadDirMask =
    kMenuPadUp | kMenuPadDown | kMenuPadLeft | kMenuPadRight;

/* Convert a signed 16-bit stick pair (screen-Y convention: negative Y = UP,
 * matching SDL_CONTROLLER_AXIS_LEFTY; negate XInput sThumbLY before calling)
 * into a single dominant digital direction bit. */
inline uint32_t menu_stick_to_dir_bits(int32_t lx, int32_t ly, int32_t deadzone = 14745)
{
    const int32_t ax = (lx < 0) ? -lx : lx;
    const int32_t ay = (ly < 0) ? -ly : ly;
    if (ax < deadzone && ay < deadzone) {
        return kMenuPadNone;
    }
    /* Prefer the dominant axis so slight diagonals do not double-trigger. */
    if (ax >= ay) {
        return (lx < 0) ? kMenuPadLeft : kMenuPadRight;
    }
    return (ly < 0) ? kMenuPadUp : kMenuPadDown;
}

/* Convert an unsigned 8-bit stick pair (center = 128, 0 = UP/LEFT, matching
 * PS3 / Sony HID reports) into a single dominant digital direction bit. */
inline uint32_t menu_stick_u8_to_dir_bits(uint8_t lx, uint8_t ly, int32_t deadzone = 58)
{
    const int32_t dx = static_cast<int32_t>(lx) - 128;
    const int32_t dy = static_cast<int32_t>(ly) - 128;
    return menu_stick_to_dir_bits(dx, dy, deadzone);
}

/* Edge detector + smooth directional auto-repeater with opening-hold guard.
 * Non-directional buttons (Accept, Cancel, StepBack, PrevTab, NextTab, Start)
 * trigger on rising edge only. Directions repeat after kRepeatInitialUs at
 * kRepeatIntervalUs. */
class MenuPadRepeater {
public:
    static constexpr uint64_t kRepeatInitialUs  = 340000ull; /* 340 ms */
    static constexpr uint64_t kRepeatIntervalUs =  95000ull; /*  95 ms */

    /* Suppress any buttons currently held until they are released. Call when
     * opening an overlay/modal so buttons held in gameplay never leak through. */
    void reset_suppress(uint32_t currently_held)
    {
        held_           = 0u;
        suppress_       = currently_held;
        repeat_dir_     = 0u;
        next_repeat_us_ = 0u;
        arm_suppress_   = false;
    }

    /* Suppress ALL buttons until seen released (when opening from a thread
     * that has not polled raw_mask yet). First poll() captures held bits. */
    void arm_suppress_on_next_poll()
    {
        held_           = 0u;
        suppress_       = 0u;
        repeat_dir_     = 0u;
        next_repeat_us_ = 0u;
        arm_suppress_   = true;
    }

    uint32_t poll(uint32_t raw_mask, uint64_t now_us)
    {
        fresh_directions_ = 0;
        if (arm_suppress_) {
            arm_suppress_   = false;
            suppress_       = raw_mask;
            held_           = 0u;
            repeat_dir_     = 0u;
            next_repeat_us_ = 0u;
            return kMenuPadNone;
        }

        /* Release suppression for any button that has returned to 0. */
        suppress_ &= raw_mask;
        const uint32_t eff = raw_mask & ~suppress_;
        const uint32_t edges = eff & ~held_;
        held_ = eff;

        fresh_directions_ = edges & kMenuPadDirMask;
        uint32_t out = edges;
        const uint32_t dir_edges = edges & kMenuPadDirMask;
        if (dir_edges != 0u) {
            /* Pick one canonical direction bit for repeat if two appeared at once. */
            if (dir_edges & kMenuPadUp)         repeat_dir_ = kMenuPadUp;
            else if (dir_edges & kMenuPadDown)  repeat_dir_ = kMenuPadDown;
            else if (dir_edges & kMenuPadLeft)  repeat_dir_ = kMenuPadLeft;
            else                                repeat_dir_ = kMenuPadRight;
            next_repeat_us_ = now_us + kRepeatInitialUs;
        } else if (repeat_dir_ != 0u) {
            if ((eff & repeat_dir_) == repeat_dir_) {
                if (now_us >= next_repeat_us_) {
                    out |= repeat_dir_;
                    next_repeat_us_ = now_us + kRepeatIntervalUs;
                }
            } else {
                /* Active repeat direction was released; switch if another dir is still held. */
                const uint32_t rem_dir = eff & kMenuPadDirMask;
                if (rem_dir == 0u) {
                    repeat_dir_ = 0u;
                } else {
                    if (rem_dir & kMenuPadUp)         repeat_dir_ = kMenuPadUp;
                    else if (rem_dir & kMenuPadDown)  repeat_dir_ = kMenuPadDown;
                    else if (rem_dir & kMenuPadLeft)  repeat_dir_ = kMenuPadLeft;
                    else                              repeat_dir_ = kMenuPadRight;
                    next_repeat_us_ = now_us + kRepeatInitialUs;
                }
            }
        }
        return out;
    }

    uint32_t fresh_directions() const { return fresh_directions_; }
    uint32_t held() const { return held_; }

private:
  uint32_t fresh_directions_ = 0u;
  uint32_t held_ = 0u;
  uint32_t suppress_ = 0u;
  uint32_t repeat_dir_ = 0u;
  uint64_t next_repeat_us_ = 0u;
  bool arm_suppress_ = false;
};

/* Spatial layout zone for zone-aware 2D D-pad navigation. */
enum MenuNavZone : uint8_t {
    kNavZoneDefault   = 0, /* Single-zone dialogs (Modals, In-Game OSK) */
    kNavZoneLeftRail  = 1, /* Pre-boot left rail (5 section tabs + LAUNCH + QUIT) */
    kNavZoneContent   = 2, /* Main content area (Pre-boot right pane, Overlay body) */
    kNavZoneTopTabs   = 3, /* In-Game Overlay top page tabs */
    kNavZoneBlades = 5,
    kNavZoneTopBar = 6,
    kNavZoneBottomBar = 4, /* In-Game Overlay bottom action buttons */
};

/* Focusable widget registered during a frame's draw pass (virtual 1280x720 coords). */
struct MenuFocusItem {
    float   x             = 0.0f;
    float   y             = 0.0f;
    float   w             = 0.0f;
    float   h             = 0.0f;
    int     action        = 0;
    int     param         = 0;
    int     group         = 0;     /* >0 = horizontal button bar (wide-row entry snaps to leftmost) */
    bool    is_stepper    = false; /* true = supports A (+1) and X (-1) stepping */
    uint8_t zone          = kNavZoneDefault;
    bool    is_active_tab = false; /* true = currently active tab in its tab bar */
};

enum class MenuNavCmdKind {
    None,
    FocusChanged, /* Directional movement landed on (action, param) */
    Activate,     /* Execute (action, param) */
    PrevTab,      /* L1 / LB */
    NextTab,      /* R1 / RB */
    Cancel,       /* B / Circle */
    Start,        /* Start / Menu */
};

struct MenuNavCommand {
    MenuNavCmdKind kind   = MenuNavCmdKind::None;
    int            action = 0;
    int            param  = 0;
};

/* Tracks 2D spatial controller/keyboard focus over the current frame's MenuFocusItem list. */
class MenuNavState {
public:
    void reset(bool activate_pad_focus = false)
    {
        focus_idx_       = 0;
        has_target_      = false;
        has_zone_target_ = false;
        focused_action_  = 0;
        focused_param_   = 0;
        focused_zone_    = kNavZoneDefault;
        if (activate_pad_focus) {
            pad_focus_active_ = true;
        }
    }

    void set_pad_focus_active(bool active) { pad_focus_active_ = active; }
    bool pad_focus_active() const { return pad_focus_active_; }
    uint8_t focused_zone() const { return focused_zone_; }
    int focused_action() const { return focused_action_; }
    int focused_param() const { return focused_param_; }

    /* Remember focus on a specific (action, param[, zone]) target. */
    void focus_target(int action, int param, int zone = -1)
    {
        has_target_      = true;
        focused_action_  = action;
        focused_param_   = param;
        has_zone_target_ = (zone >= 0);
        if (zone >= 0) {
            focused_zone_ = static_cast<uint8_t>(zone);
        }
    }

    /* Synchronize focus index against the newly built frame's focusable items. */
    void sync_items(const std::vector<MenuFocusItem>& items)
    {
        if (items.empty()) {
            focus_idx_ = -1;
            return;
        }
        if (has_target_) {
            for (size_t i = 0; i < items.size(); ++i) {
                if (items[i].action == focused_action_ && items[i].param == focused_param_ &&
                    (!has_zone_target_ || items[i].zone == focused_zone_)) {
                    focus_idx_       = static_cast<int>(i);
                    focused_zone_    = items[i].zone;
                    has_zone_target_ = true;
                    return;
                }
            }
            /* Fallback 1: match by action in the same zone (for steppers whose param may vary). */
            for (size_t i = 0; i < items.size(); ++i) {
                if (items[i].action == focused_action_ &&
                    (!has_zone_target_ || items[i].zone == focused_zone_)) {
                    focus_idx_       = static_cast<int>(i);
                    focused_param_   = items[i].param;
                    focused_zone_    = items[i].zone;
                    has_zone_target_ = true;
                    return;
                }
            }
            /* Fallback 2: match by (action, param) across zones if zone changed. */
            if (has_zone_target_) {
                for (size_t i = 0; i < items.size(); ++i) {
                    if (items[i].action == focused_action_ && items[i].param == focused_param_) {
                        focus_idx_       = static_cast<int>(i);
                        focused_zone_    = items[i].zone;
                        has_zone_target_ = true;
                        return;
                    }
                }
            }
        }
        // A newly expanded blade registers its content only after the fade
        // threshold. Preserve its requested focus during that short gap.
        if (has_target_ && has_zone_target_ && has_zone(kNavZoneBlades, items) &&
            (focused_zone_ == kNavZoneContent || focused_zone_ == kNavZoneTopTabs) &&
            !has_zone(focused_zone_, items))
        {
            focus_idx_ = -1;
            return;
        }
        if (focus_idx_ < 0) {
            focus_idx_ = 0;
        } else if (focus_idx_ >= static_cast<int>(items.size())) {
            focus_idx_ = static_cast<int>(items.size()) - 1;
        }
        const auto& cur  = items[static_cast<size_t>(focus_idx_)];
        has_target_      = true;
        has_zone_target_ = true;
        focused_action_  = cur.action;
        focused_param_   = cur.param;
        focused_zone_    = cur.zone;
    }

    int focus_index() const { return focus_idx_; }

    bool is_focused(int action, int param, int zone = -1) const
    {
        return pad_focus_active_ && has_target_ &&
               focused_action_ == action && focused_param_ == param &&
               (zone < 0 || !has_zone_target_ || focused_zone_ == static_cast<uint8_t>(zone));
    }

    /* Move focus to the first item in a given zone (e.g., entering content from a tab). */
    bool focus_first_in_zone(uint8_t zone, const std::vector<MenuFocusItem>& items)
    {
        const int idx = find_first_in_zone(zone, items);
        if (idx < 0) return false;
        select_index(idx, items);
        return true;
    }

    /* Process one frame's triggered MenuPadBits and return the resulting command. */
    MenuNavCommand handle_input(uint32_t triggered_bits, const std::vector<MenuFocusItem> &items,
                                bool allow_blade_transition = true)
    {
        if (triggered_bits == kMenuPadNone) {
            return {};
        }

        const bool was_active = pad_focus_active_;
        const bool had_target = has_target_;
        pad_focus_active_ = true;

        /* High-level navigation shortcuts take precedence cleanly. */
        if (triggered_bits & kMenuPadCancel) {
            return { MenuNavCmdKind::Cancel, 0, 0 };
        }
        if (triggered_bits & kMenuPadStart) {
            return { MenuNavCmdKind::Start, 0, 0 };
        }
        if (triggered_bits & kMenuPadPrevTab) {
            return { MenuNavCmdKind::PrevTab, 0, 0 };
        }
        if (triggered_bits & kMenuPadNextTab) {
            return { MenuNavCmdKind::NextTab, 0, 0 };
        }

        if (items.empty()) {
            focus_idx_ = -1;
            return {};
        }

        sync_items(items);
        if (focus_idx_ < 0)
            return {};
        if (focus_idx_ >= static_cast<int>(items.size()))
            focus_idx_ = 0;
        const MenuFocusItem& cur = items[static_cast<size_t>(focus_idx_)];

        /* When focus was hidden, pressing A/X or a direction with no known target
         * reveals the focus frame first rather than firing an unseen button. */
        if (!was_active && !had_target) {
            return { MenuNavCmdKind::FocusChanged, cur.action, cur.param };
        }

        if (triggered_bits & kMenuPadAccept) {
            if (!was_active) {
                return { MenuNavCmdKind::FocusChanged, cur.action, cur.param };
            }
            return { MenuNavCmdKind::Activate, cur.action, cur.param };
        }

        if (triggered_bits & kMenuPadStepBack) {
            if (!was_active) {
                return { MenuNavCmdKind::FocusChanged, cur.action, cur.param };
            }
            if (cur.is_stepper) {
                return { MenuNavCmdKind::Activate, cur.action, -1 };
            }
            return {};
        }

        /* Pick one canonical direction bit if multiple arrived on the same frame. */
        uint32_t dir = kMenuPadNone;
        if (triggered_bits & kMenuPadUp)         dir = kMenuPadUp;
        else if (triggered_bits & kMenuPadDown)  dir = kMenuPadDown;
        else if (triggered_bits & kMenuPadLeft)  dir = kMenuPadLeft;
        else if (triggered_bits & kMenuPadRight) dir = kMenuPadRight;
        if (dir == kMenuPadNone) {
            return {};
        }

        const int next = find_next_index(focus_idx_, dir, items);
        if (next >= 0 && !allow_blade_transition && items[static_cast<size_t>(next)].zone == kNavZoneBlades)
            return {};
        if (next >= 0 && next != focus_idx_) {
            select_index(next, items);
            const auto& dst = items[static_cast<size_t>(focus_idx_)];
            return { MenuNavCmdKind::FocusChanged, dst.action, dst.param };
        }
        return {};
    }

private:
    static int find_first_in_zone(uint8_t zone, const std::vector<MenuFocusItem>& items)
    {
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].zone == zone) return static_cast<int>(i);
        }
        return -1;
    }

    static int find_active_tab(uint8_t zone, const std::vector<MenuFocusItem>& items)
    {
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].zone == zone && items[i].is_active_tab) {
                return static_cast<int>(i);
            }
        }
        return find_first_in_zone(zone, items);
    }

    static bool has_zone(uint8_t zone, const std::vector<MenuFocusItem>& items)
    {
        return find_first_in_zone(zone, items) >= 0;
    }

    static float interval_gap(float a0, float a1, float b0, float b1)
    {
        const float lo = std::max(a0, b0);
        const float hi = std::min(a1, b1);
        return (hi >= lo) ? 0.0f : (lo - hi);
    }

    /* Spatial nearest-neighbor search in a given direction and zone.
     * require_perp_overlap=true restricts Up/Down to horizontally overlapping items
     * (keeping multi-column panels strictly inside their column). */
    static int find_best_in_dir(int cur_idx, uint32_t dir,
                                const std::vector<MenuFocusItem>& items,
                                int zone_filter, bool require_perp_overlap)
    {
        const MenuFocusItem& cur = items[static_cast<size_t>(cur_idx)];
        const float cx = cur.x + cur.w * 0.5f;
        const float cy = cur.y + cur.h * 0.5f;

        int   best_idx   = -1;
        float best_score = std::numeric_limits<float>::infinity();

        for (size_t i = 0; i < items.size(); ++i) {
            if (static_cast<int>(i) == cur_idx) continue;
            const MenuFocusItem& c = items[i];
            if (zone_filter >= 0 && c.zone != static_cast<uint8_t>(zone_filter)) continue;

            const float nx = c.x + c.w * 0.5f;
            const float ny = c.y + c.h * 0.5f;

            float primary     = 0.0f;
            float perp_gap    = 0.0f;
            float perp_center = 0.0f;

            if (dir == kMenuPadUp) {
                if (c.y + c.h > cur.y + 1.0f || ny >= cy - 0.25f) continue;
                primary     = std::max(0.0f, cur.y - (c.y + c.h)) + (cy - ny) * 0.01f;
                perp_gap    = interval_gap(cur.x, cur.x + cur.w, c.x, c.x + c.w);
                perp_center = std::fabs(nx - cx);
            } else if (dir == kMenuPadDown) {
                if (c.y < cur.y + cur.h - 1.0f || ny <= cy + 0.25f) continue;
                primary     = std::max(0.0f, c.y - (cur.y + cur.h)) + (ny - cy) * 0.01f;
                perp_gap    = interval_gap(cur.x, cur.x + cur.w, c.x, c.x + c.w);
                perp_center = std::fabs(nx - cx);
            } else if (dir == kMenuPadLeft) {
                if (c.x + c.w > cur.x + 1.0f || nx >= cx - 0.25f) continue;
                primary     = std::max(0.0f, cur.x - (c.x + c.w)) + (cx - nx) * 0.01f;
                perp_gap    = interval_gap(cur.y, cur.y + cur.h, c.y, c.y + c.h);
                perp_center = std::fabs(ny - cy);
            } else { /* kMenuPadRight */
                if (c.x < cur.x + cur.w - 1.0f || nx <= cx + 0.25f) continue;
                primary     = std::max(0.0f, c.x - (cur.x + cur.w)) + (nx - cx) * 0.01f;
                perp_gap    = interval_gap(cur.y, cur.y + cur.h, c.y, c.y + c.h);
                perp_center = std::fabs(ny - cy);
            }

            if (require_perp_overlap && perp_gap > 0.0f) continue;

            const float score = primary + perp_gap * 4.0f + perp_center * 0.35f;
            if (score < best_score) {
                best_score = score;
                best_idx   = static_cast<int>(i);
            }
        }
        return best_idx;
    }

    /* Extreme item along an axis within a zone for clean wrap-around. */
    static int find_extreme_in_zone(int cur_idx, uint32_t dir, uint8_t zone,
                                    const std::vector<MenuFocusItem>& items,
                                    bool require_perp_overlap)
    {
        const MenuFocusItem& cur = items[static_cast<size_t>(cur_idx)];
        const float cx = cur.x + cur.w * 0.5f;
        const float cy = cur.y + cur.h * 0.5f;
        int   best_idx = -1;
        float best_key = std::numeric_limits<float>::infinity();

        for (size_t i = 0; i < items.size(); ++i) {
            const MenuFocusItem& c = items[i];
            if (c.zone != zone) continue;
            const float nx = c.x + c.w * 0.5f;
            const float ny = c.y + c.h * 0.5f;
            if (require_perp_overlap) {
                const float pg = (dir == kMenuPadUp || dir == kMenuPadDown)
                    ? interval_gap(cur.x, cur.x + cur.w, c.x, c.x + c.w)
                    : interval_gap(cur.y, cur.y + cur.h, c.y, c.y + c.h);
                if (pg > 0.0f) continue;
            }
            float key = 0.0f;
            if (dir == kMenuPadDown)       key = ny + std::fabs(nx - cx) * 0.001f;  /* topmost */
            else if (dir == kMenuPadUp)    key = -ny + std::fabs(nx - cx) * 0.001f; /* bottommost */
            else if (dir == kMenuPadRight) key = nx + std::fabs(ny - cy) * 0.001f;  /* leftmost */
            else                           key = -nx + std::fabs(ny - cy) * 0.001f; /* rightmost */
            if (key < best_key) {
                best_key = key;
                best_idx = static_cast<int>(i);
            }
        }
        return best_idx;
    }

    /* When moving vertically from a wide row into a horizontal button bar (e.g.
     * Profiles list -> [+ NEW] [CLONE] [DELETE]), snap to the leftmost button. */
    static int snap_wide_to_group_left(int cur_idx, int dst_idx,
                                       const std::vector<MenuFocusItem>& items)
    {
        if (dst_idx < 0) return dst_idx;
        const MenuFocusItem& cur = items[static_cast<size_t>(cur_idx)];
        const MenuFocusItem& dst = items[static_cast<size_t>(dst_idx)];
        if (dst.group <= 0 || cur.group == dst.group || cur.w <= dst.w * 1.5f) {
            return dst_idx;
        }
        int best = dst_idx;
        float best_x = dst.x;
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i].zone == dst.zone && items[i].group == dst.group && items[i].x < best_x) {
                best_x = items[i].x;
                best   = static_cast<int>(i);
            }
        }
        return best;
    }

    static int find_next_index(int cur_idx, uint32_t dir, const std::vector<MenuFocusItem>& items)
    {
        const MenuFocusItem& cur = items[static_cast<size_t>(cur_idx)];

        const bool blades = has_zone(kNavZoneBlades, items);
        if (cur.zone == kNavZoneBlades || cur.zone == kNavZoneTopBar)
        {
            if (cur.zone == kNavZoneBlades && (dir == kMenuPadLeft || dir == kMenuPadRight))
                return find_best_in_dir(cur_idx, dir, items, -1, true);
            int n = find_best_in_dir(cur_idx, dir, items, cur.zone, false);
            if (n >= 0)
                return n;
            if (cur.zone == kNavZoneBlades)
            {
                n = find_best_in_dir(cur_idx, dir, items, kNavZoneContent, false);
                if (n < 0)
                    n = find_best_in_dir(cur_idx, dir, items, kNavZoneTopTabs, false);
                if (n >= 0)
                    return n;
            }
            if (dir == kMenuPadUp) {
                if (cur.zone == kNavZoneTopBar && has_zone(kNavZoneBottomBar, items)) {
                    int b = find_best_in_dir(cur_idx, kMenuPadDown, items, kNavZoneBottomBar, false);
                    return (b >= 0) ? b : find_first_in_zone(kNavZoneBottomBar, items);
                }
                return find_best_in_dir(cur_idx, dir, items, kNavZoneTopBar, false);
            }
            if (dir == kMenuPadDown)
            {
                if (has_zone(kNavZoneTopTabs, items))
                    return find_active_tab(kNavZoneTopTabs, items);
                n = find_best_in_dir(cur_idx, dir, items, kNavZoneContent, false);
                if (n < 0)
                    n = find_first_in_zone(kNavZoneContent, items);
                if (n < 0)
                    n = find_best_in_dir(cur_idx, dir, items, kNavZoneBottomBar, false);
                return n;
            }
            return -1;
        }
        if (blades && (cur.zone == kNavZoneContent || cur.zone == kNavZoneTopTabs))
        {
            int n = find_best_in_dir(cur_idx, dir, items, cur.zone, true);
            if (n < 0)
            {
                if (dir == kMenuPadLeft || dir == kMenuPadRight)
                {
                    n = find_best_in_dir(cur_idx, dir, items, kNavZoneBlades, false);
                    if (n >= 0)
                        return n;
                }
                else if (dir == kMenuPadUp)
                {
                    if (cur.zone == kNavZoneContent && has_zone(kNavZoneTopTabs, items))
                        return find_active_tab(kNavZoneTopTabs, items);
                    n = find_best_in_dir(cur_idx, dir, items, kNavZoneBlades, true);
                    if (n < 0)
                        n = find_best_in_dir(cur_idx, dir, items, kNavZoneTopBar, false);
                    return n;
                }
                else
                {
                    if (cur.zone == kNavZoneTopTabs && has_zone(kNavZoneContent, items))
                    {
                        n = find_best_in_dir(cur_idx, dir, items, kNavZoneContent, true);
                        if (n < 0)
                            n = find_best_in_dir(cur_idx, dir, items, kNavZoneContent, false);
                        if (n >= 0)
                            return n;
                    }
                    n = find_best_in_dir(cur_idx, dir, items, kNavZoneBlades, true);
                    if (n < 0)
                        n = find_best_in_dir(cur_idx, dir, items, kNavZoneBottomBar, false);
                    return n;
                }
            }
        }
        if (cur.zone == kNavZoneLeftRail) {
            if (dir == kMenuPadUp || dir == kMenuPadDown) {
                int n = find_best_in_dir(cur_idx, dir, items, kNavZoneLeftRail, false);
                if (n < 0) n = find_extreme_in_zone(cur_idx, dir, kNavZoneLeftRail, items, false);
                return n;
            }
            if (dir == kMenuPadRight) {
                if (cur.is_active_tab) {
                    return find_first_in_zone(kNavZoneContent, items);
                }
                int n = find_best_in_dir(cur_idx, kMenuPadRight, items, kNavZoneContent, false);
                if (n < 0) n = find_first_in_zone(kNavZoneContent, items);
                return n;
            }
            return -1; /* Left on leftmost rail */
        }

        if (cur.zone == kNavZoneTopTabs) {
            if (dir == kMenuPadLeft || dir == kMenuPadRight) {
                int n = find_best_in_dir(cur_idx, dir, items, kNavZoneTopTabs, false);
                if (n < 0) n = find_extreme_in_zone(cur_idx, dir, kNavZoneTopTabs, items, false);
                return n;
            }
            if (dir == kMenuPadDown) {
                int n = find_best_in_dir(cur_idx, kMenuPadDown, items, kNavZoneContent, true);
                if (n < 0) n = find_best_in_dir(cur_idx, kMenuPadDown, items, kNavZoneContent, false);
                if (n < 0) n = find_first_in_zone(kNavZoneContent, items);
                return n;
            }
            if (dir == kMenuPadUp) {
                if (has_zone(kNavZoneTopBar, items)) {
                    int n = find_best_in_dir(cur_idx, kMenuPadUp, items, kNavZoneTopBar, false);
                    return (n >= 0) ? n : find_first_in_zone(kNavZoneTopBar, items);
                }
                if (has_zone(kNavZoneBottomBar, items)) {
                    int n = find_best_in_dir(cur_idx, kMenuPadDown, items, kNavZoneBottomBar, false);
                    return (n >= 0) ? n : find_first_in_zone(kNavZoneBottomBar, items);
                }
            }
            return -1;
        }

        if (cur.zone == kNavZoneBottomBar) {
            if (dir == kMenuPadLeft || dir == kMenuPadRight) {
                int n = find_best_in_dir(cur_idx, dir, items, kNavZoneBottomBar, false);
                if (n < 0) n = find_extreme_in_zone(cur_idx, dir, kNavZoneBottomBar, items, false);
                return n;
            }
            if (dir == kMenuPadUp) {
                int n = find_best_in_dir(cur_idx, kMenuPadUp, items, kNavZoneContent, true);
                if (n < 0) n = find_best_in_dir(cur_idx, kMenuPadUp, items, kNavZoneContent, false);
                return n;
            }
            if (dir == kMenuPadDown) {
                if (has_zone(kNavZoneTopBar, items)) {
                    int n = find_best_in_dir(cur_idx, kMenuPadUp, items, kNavZoneTopBar, false);
                    return (n >= 0) ? n : find_first_in_zone(kNavZoneTopBar, items);
                }
                if (has_zone(kNavZoneTopTabs, items)) {
                    return find_active_tab(kNavZoneTopTabs, items);
                }
                return find_first_in_zone(kNavZoneContent, items);
            }
            return -1;
        }

        if (cur.zone == kNavZoneContent) {
            if (dir == kMenuPadUp || dir == kMenuPadDown) {
                int n = find_best_in_dir(cur_idx, dir, items, kNavZoneContent, true);
                if (n >= 0) {
                    return snap_wide_to_group_left(cur_idx, n, items);
                }
                if (dir == kMenuPadUp && has_zone(kNavZoneTopTabs, items)) {
                    return find_active_tab(kNavZoneTopTabs, items);
                }
                if (dir == kMenuPadUp && has_zone(kNavZoneTopBar, items)) {
                    int t = find_best_in_dir(cur_idx, kMenuPadUp, items, kNavZoneTopBar, true);
                    if (t < 0) t = find_best_in_dir(cur_idx, kMenuPadUp, items, kNavZoneTopBar, false);
                    if (t >= 0) return t;
                }
                if (dir == kMenuPadDown && has_zone(kNavZoneBottomBar, items)) {
                    int b = find_best_in_dir(cur_idx, kMenuPadDown, items, kNavZoneBottomBar, true);
                    if (b < 0) b = find_best_in_dir(cur_idx, kMenuPadDown, items, kNavZoneBottomBar, false);
                    return b;
                }
                /* Pre-boot content wraps smoothly within the same column. */
                int wrap = find_extreme_in_zone(cur_idx, dir, kNavZoneContent, items, true);
                return snap_wide_to_group_left(cur_idx, wrap, items);
            }
            if (dir == kMenuPadLeft || dir == kMenuPadRight) {
                int n = find_best_in_dir(cur_idx, dir, items, kNavZoneContent, false);
                if (n >= 0) return n;
                if (dir == kMenuPadLeft && has_zone(kNavZoneLeftRail, items)) {
                    /* Crossing back to Pre-boot left rail: bottom items align with LAUNCH/QUIT,
                     * upper/middle items snap cleanly to the currently active section tab so
                     * leaving a section never accidentally switches tabs. */
                    const float cy = cur.y + cur.h * 0.5f;
                    if (cy >= 496.0f) {
                        int best_non_tab = -1;
                        float best_dy = std::numeric_limits<float>::infinity();
                        for (size_t i = 0; i < items.size(); ++i) {
                            const auto& c = items[i];
                            if (c.zone == kNavZoneLeftRail && !c.is_active_tab && c.y >= 496.0f) {
                                const float dy = std::fabs((c.y + c.h * 0.5f) - cy);
                                if (dy < best_dy) {
                                    best_dy = dy;
                                    best_non_tab = static_cast<int>(i);
                                }
                            }
                        }
                        if (best_non_tab >= 0) return best_non_tab;
                    }
                    return find_active_tab(kNavZoneLeftRail, items);
                }
                return -1;
            }
        }

        /* Default zone (Modals, In-Game OSK): pure spatial with horizontal/vertical wrap. */
        int n = find_best_in_dir(cur_idx, dir, items, kNavZoneDefault, false);
        if (n < 0 && (dir == kMenuPadLeft || dir == kMenuPadRight)) {
            n = find_extreme_in_zone(cur_idx, dir, kNavZoneDefault, items, false);
        }
        return n;
    }

    void select_index(int idx, const std::vector<MenuFocusItem>& items)
    {
        if (items.empty()) {
            focus_idx_ = -1;
            has_target_ = false;
            has_zone_target_ = false;
            return;
        }
        focus_idx_       = std::clamp(idx, 0, static_cast<int>(items.size()) - 1);
        has_target_      = true;
        has_zone_target_ = true;
        focused_action_  = items[static_cast<size_t>(focus_idx_)].action;
        focused_param_   = items[static_cast<size_t>(focus_idx_)].param;
        focused_zone_    = items[static_cast<size_t>(focus_idx_)].zone;
    }

    int     focus_idx_        = 0;
    bool    has_target_       = false;
    bool    has_zone_target_  = false;
    int     focused_action_   = 0;
    int     focused_param_    = 0;
    uint8_t focused_zone_     = kNavZoneDefault;
    bool    pad_focus_active_ = false;
};

} // namespace acv
