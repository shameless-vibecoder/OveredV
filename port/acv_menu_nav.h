/*
 * acv_menu_nav.h - Pure, platform-independent controller & keyboard navigation
 *                  for OveredV's Pre-Boot Menu, In-Game Overlay, Modals, and OSK.
 *
 * Designed as header-only C++20 so it compiles cleanly under both Linux/Clang
 * (with ASan/UBSan) and Windows/MSVC without pulling in SDL2 or Win32 headers.
 */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace acv {

enum MenuPadBits : uint32_t {
    kMenuPadNone    = 0u,
    kMenuPadUp      = 1u << 0,
    kMenuPadDown    = 1u << 1,
    kMenuPadLeft    = 1u << 2,
    kMenuPadRight   = 1u << 3,
    kMenuPadAccept  = 1u << 4,   /* A (Xbox/Deck) / Cross (PS) */
    kMenuPadCancel  = 1u << 5,   /* B (Xbox/Deck) / Circle (PS) */
    kMenuPadPrevTab = 1u << 6,   /* LB / L1 */
    kMenuPadNextTab = 1u << 7,   /* RB / R1 */
    kMenuPadStart   = 1u << 8,   /* Start / Menu / Options */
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
 * Non-directional buttons (Accept, Cancel, PrevTab, NextTab, Start) trigger on
 * rising edge only. Directions repeat after kRepeatInitialUs at kRepeatIntervalUs. */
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

    uint32_t held() const { return held_; }

private:
    uint32_t held_           = 0u;
    uint32_t suppress_       = 0u;
    uint32_t repeat_dir_     = 0u;
    uint64_t next_repeat_us_ = 0u;
    bool     arm_suppress_   = false;
};

/* Focusable widget registered during a frame's draw pass (virtual 1280x720 coords). */
struct MenuFocusItem {
    float x          = 0.0f;
    float y          = 0.0f;
    float w          = 0.0f;
    float h          = 0.0f;
    int   action     = 0;
    int   param      = 0;
    int   group      = 0;     /* 0 = standalone vertical row; >0 = horizontal button bar */
    bool  is_stepper = false; /* true = Left/Right adjusts value (-1/+1) instead of moving focus */
};

enum class MenuNavCmdKind {
    None,
    Activate,  /* Execute (action, param) */
    PrevTab,   /* L1 / LB */
    NextTab,   /* R1 / RB */
    Cancel,    /* B / Circle */
    Start,     /* Start / Menu */
};

struct MenuNavCommand {
    MenuNavCmdKind kind   = MenuNavCmdKind::None;
    int            action = 0;
    int            param  = 0;
};

/* Tracks controller/keyboard focus over the current frame's MenuFocusItem list. */
class MenuNavState {
public:
    void reset(bool activate_pad_focus = false)
    {
        focus_idx_       = 0;
        has_target_      = false;
        focused_action_  = 0;
        focused_param_   = 0;
        if (activate_pad_focus) {
            pad_focus_active_ = true;
        }
    }

    void set_pad_focus_active(bool active) { pad_focus_active_ = active; }
    bool pad_focus_active() const { return pad_focus_active_; }

    /* Remember focus on a specific (action, param) pair (e.g. after mouse click). */
    void focus_target(int action, int param)
    {
        has_target_     = true;
        focused_action_ = action;
        focused_param_  = param;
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
                if (items[i].action == focused_action_ && items[i].param == focused_param_) {
                    focus_idx_ = static_cast<int>(i);
                    return;
                }
            }
            /* Fallback: match by action for steppers/rows whose param may vary. */
            for (size_t i = 0; i < items.size(); ++i) {
                if (items[i].action == focused_action_) {
                    focus_idx_     = static_cast<int>(i);
                    focused_param_ = items[i].param;
                    return;
                }
            }
        }
        if (focus_idx_ < 0) {
            focus_idx_ = 0;
        } else if (focus_idx_ >= static_cast<int>(items.size())) {
            focus_idx_ = static_cast<int>(items.size()) - 1;
        }
        const auto& cur = items[static_cast<size_t>(focus_idx_)];
        has_target_     = true;
        focused_action_ = cur.action;
        focused_param_  = cur.param;
    }

    int focus_index() const { return focus_idx_; }

    bool is_focused(int action, int param) const
    {
        return pad_focus_active_ && has_target_ &&
               focused_action_ == action && focused_param_ == param;
    }

    /* Process one frame's triggered MenuPadBits and return the resulting command. */
    MenuNavCommand handle_input(uint32_t triggered_bits, const std::vector<MenuFocusItem>& items)
    {
        if (triggered_bits == kMenuPadNone) {
            return {};
        }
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
        if (focus_idx_ < 0 || focus_idx_ >= static_cast<int>(items.size())) {
            focus_idx_ = 0;
        }
        const int n = static_cast<int>(items.size());
        const MenuFocusItem& cur = items[static_cast<size_t>(focus_idx_)];

        if (triggered_bits & kMenuPadAccept) {
            return { MenuNavCmdKind::Activate, cur.action, cur.param };
        }

        if (triggered_bits & (kMenuPadLeft | kMenuPadRight)) {
            const bool is_left = (triggered_bits & kMenuPadLeft) != 0u;
            if (cur.is_stepper) {
                return { MenuNavCmdKind::Activate, cur.action, is_left ? -1 : +1 };
            }
            if (cur.group > 0) {
                int lo = focus_idx_;
                int hi = focus_idx_;
                while (lo > 0 && items[static_cast<size_t>(lo - 1)].group == cur.group) --lo;
                while (hi + 1 < n && items[static_cast<size_t>(hi + 1)].group == cur.group) ++hi;
                const int span = hi - lo + 1;
                if (span > 1) {
                    const int rel = focus_idx_ - lo;
                    const int next_rel = is_left ? ((rel + span - 1) % span) : ((rel + 1) % span);
                    select_index(lo + next_rel, items);
                }
            }
            return {};
        }

        if (triggered_bits & kMenuPadDown) {
            int next = focus_idx_;
            if (cur.group > 0) {
                /* Skip past the entire horizontal button bar to the next row below. */
                while (next < n && items[static_cast<size_t>(next)].group == cur.group) {
                    ++next;
                }
                if (next >= n) next = 0;
            } else {
                next = (focus_idx_ + 1) % n;
            }
            select_index(next, items);
            return {};
        }

        if (triggered_bits & kMenuPadUp) {
            int prev = focus_idx_;
            if (cur.group > 0) {
                /* Jump to the item immediately before this horizontal button bar. */
                while (prev > 0 && items[static_cast<size_t>(prev - 1)].group == cur.group) {
                    --prev;
                }
                prev = (prev + n - 1) % n;
            } else {
                prev = (focus_idx_ + n - 1) % n;
            }
            /* When landing inside a horizontal button bar from below, snap to its first item. */
            const int dst_group = items[static_cast<size_t>(prev)].group;
            if (dst_group > 0) {
                while (prev > 0 && items[static_cast<size_t>(prev - 1)].group == dst_group) {
                    --prev;
                }
            }
            select_index(prev, items);
            return {};
        }

        return {};
    }

private:
    void select_index(int idx, const std::vector<MenuFocusItem>& items)
    {
        if (items.empty()) {
            focus_idx_ = -1;
            has_target_ = false;
            return;
        }
        focus_idx_      = std::clamp(idx, 0, static_cast<int>(items.size()) - 1);
        has_target_     = true;
        focused_action_ = items[static_cast<size_t>(focus_idx_)].action;
        focused_param_  = items[static_cast<size_t>(focus_idx_)].param;
    }

    int  focus_idx_        = 0;
    bool has_target_       = false;
    int  focused_action_   = 0;
    int  focused_param_    = 0;
    bool pad_focus_active_ = false;
};

} // namespace acv
