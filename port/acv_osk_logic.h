#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace acv {

/* Pure, testable state machine for the in-window D3D12 cellOskDialog host overlay.
 * Preserves host-order UTF-16 code units exactly for cellOskDialog_host_finish(),
 * while formatting printable ASCII views for the 8x16 bitmap overlay font. */
struct OskState {
    static constexpr uint32_t kMaxTitleLen = 64;
    static constexpr uint32_t kMaxTextLen  = 511; /* CELL_OSK_MAX_TEXT_LENGTH - 1 */

    bool                  active = false;
    uint64_t              generation = 0;
    uint32_t              limit = 0;
    std::vector<uint16_t> prompt;
    std::vector<uint16_t> text;

    void open(const uint16_t* prompt_u16, const uint16_t* init_u16, uint32_t max_chars)
    {
        active = true;
        generation++;
        limit = std::min<uint32_t>(max_chars, kMaxTextLen);
        prompt.clear();
        text.clear();

        if (prompt_u16) {
            for (uint32_t i = 0; i < kMaxTitleLen && prompt_u16[i] != 0; i++) {
                prompt.push_back(prompt_u16[i]);
            }
        }
        if (init_u16) {
            for (uint32_t i = 0; i < limit && init_u16[i] != 0; i++) {
                text.push_back(init_u16[i]);
            }
            /* Drop any unmatched trailing high surrogate (whether split here or
             * pre-truncated & NUL-terminated by cellOskDialogLoadAsync). */
            if (!text.empty() && text.back() >= 0xD800u && text.back() <= 0xDBFFu) {
                text.pop_back();
            }
        }
    }

    bool on_char(uint32_t codepoint)
    {
        if (!active) return false;
        if (text.size() >= limit) return false;
        /* Reject control chars, DEL, non-BMP, and UTF-16 surrogates. */
        if (codepoint < 0x20u || codepoint == 0x7Fu || codepoint > 0xFFFFu) return false;
        if (codepoint >= 0xD800u && codepoint <= 0xDFFFu) return false;
        text.push_back(static_cast<uint16_t>(codepoint));
        return true;
    }

    bool on_backspace()
    {
        if (!active || text.empty()) return false;
        uint16_t last = text.back();
        text.pop_back();
        if (last >= 0xDC00u && last <= 0xDFFFu && !text.empty()) {
            uint16_t prev = text.back();
            if (prev >= 0xD800u && prev <= 0xDBFFu) {
                text.pop_back();
            }
        }
        return true;
    }

    void on_clear()
    {
        if (!active) return;
        text.clear();
    }

    /* Atomically consume the active dialog for user Confirm/Cancel when the
     * generation still matches (returns false if aborted or replaced). */
    bool finish_if_generation(bool ok, uint64_t expected_gen, std::vector<uint16_t>& out_text)
    {
        out_text.clear();
        if (!active || generation != expected_gen) return false;
        return finish(ok, out_text);
    }

    /* Atomically consume the active dialog for user Confirm/Cancel.
     * Returns true iff a finish should be delivered to cellOskDialog_host_finish(). */
    bool finish(bool ok, std::vector<uint16_t>& out_text)
    {
        out_text.clear();
        if (!active) return false;
        active = false;
        if (ok) {
            out_text = text;
        }
        prompt.clear();
        text.clear();
        limit = 0;
        return true;
    }

    /* Called when the guest calls Abort / UnloadAsync before the user finishes.
     * Does NOT deliver cellOskDialog_host_finish(). */
    void abort_from_guest()
    {
        active = false;
        prompt.clear();
        text.clear();
        limit = 0;
    }

    static std::string to_ascii_view(const std::vector<uint16_t>& u16, const char* fallback = "")
    {
        if (u16.empty()) return fallback ? std::string(fallback) : std::string();
        std::string out;
        out.reserve(u16.size());
        for (uint16_t c : u16) {
            if (c >= 0x20u && c <= 0x7Eu) {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('?');
            }
        }
        return out;
    }

    std::string display_prompt_ascii() const
    {
        return to_ascii_view(prompt, "ENTER TEXT");
    }

    std::string display_text_ascii() const
    {
        return to_ascii_view(text, "");
    }
};

} // namespace acv
