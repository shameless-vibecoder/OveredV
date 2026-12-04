#include "../acv_osk_logic.h"

#include <cassert>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

static std::vector<uint16_t> u16_from_ascii(const char* s)
{
    std::vector<uint16_t> out;
    while (*s) out.push_back(static_cast<uint8_t>(*s++));
    out.push_back(0);
    return out;
}

static void test_basic_open_edit_confirm()
{
    acv::OskState st;
    auto pr = u16_from_ascii("Enter AC name.");
    auto init = u16_from_ascii("RAV");
    st.open(pr.data(), init.data(), 8);

    assert(st.active);
    assert(st.generation == 1);
    assert(st.limit == 8);
    assert(st.display_prompt_ascii() == "Enter AC name.");
    assert(st.display_text_ascii() == "RAV");

    assert(st.on_char('E'));
    assert(st.on_char('N'));
    assert(st.on_char('-'));
    assert(st.on_char('0'));
    assert(st.on_char('1'));
    /* At limit (8): next char rejected */
    assert(!st.on_char('X'));
    assert(st.display_text_ascii() == "RAVEN-01");

    /* Backspace + retype */
    assert(st.on_backspace());
    assert(st.on_char('9'));
    assert(st.display_text_ascii() == "RAVEN-09");

    std::vector<uint16_t> out;
    assert(st.finish(true, out));
    assert(!st.active);
    assert(out.size() == 8);
    assert(acv::OskState::to_ascii_view(out) == "RAVEN-09");

    /* Double-finish must return false and not produce stale text */
    assert(!st.finish(true, out));
    assert(out.empty());
}

static void test_cancel_clear_and_guest_abort()
{
    acv::OskState st;
    auto init = u16_from_ascii("AC-TEST");
    st.open(nullptr, init.data(), 18);
    assert(st.display_prompt_ascii() == "ENTER TEXT");
    assert(st.display_text_ascii() == "AC-TEST");

    st.on_clear();
    assert(st.display_text_ascii().empty());
    assert(!st.on_backspace());

    /* Clear -> Confirm yields empty output vector (caller passes non-null empty buffer to HLE) */
    std::vector<uint16_t> out;
    assert(st.finish(true, out));
    assert(!st.active);
    assert(out.empty());

    /* Cancel yields empty output and marks inactive */
    st.open(nullptr, init.data(), 18);
    assert(st.on_char('A'));
    assert(st.finish(false, out));
    assert(!st.active);
    assert(out.empty());
    assert(!st.on_char('B'));

    /* Guest abort prevents subsequent user finish from firing */
    st.open(nullptr, init.data(), 18);
    assert(st.active);
    st.abort_from_guest();
    assert(!st.active);
    assert(!st.finish(true, out));
}

static void test_unicode_bounds_and_invalid_codepoints()
{
    acv::OskState st;

    /* Limit clamp at kMaxTextLen (511) */
    std::vector<uint16_t> huge(700, static_cast<uint16_t>('A'));
    huge.push_back(0);
    std::vector<uint16_t> long_prompt(100, static_cast<uint16_t>('P'));
    long_prompt.push_back(0);
    st.open(long_prompt.data(), huge.data(), 9999);
    assert(st.limit == acv::OskState::kMaxTextLen);
    assert(st.text.size() == acv::OskState::kMaxTextLen);
    assert(st.prompt.size() == acv::OskState::kMaxTitleLen);

    /* Limit == 0 rejects all input cleanly */
    st.open(nullptr, huge.data(), 0);
    assert(st.limit == 0);
    assert(st.text.empty());
    assert(!st.on_char('Z'));

    /* Non-ASCII BMP preserved in UTF-16 while rendered safely as '?' in ASCII view */
    const uint16_t jp_init[] = { 0x30A2, 0x0043, 0x30F4, 0x0000 }; /* アCヴ */
    st.open(nullptr, jp_init, 10);
    assert(st.text.size() == 3);
    assert(st.text[0] == 0x30A2 && st.text[1] == 0x0043 && st.text[2] == 0x30F4);
    assert(st.display_text_ascii() == "?C?");

    /* Control chars, DEL, surrogates, and non-BMP rejected */
    assert(!st.on_char(0x00));
    assert(!st.on_char(0x08));
    assert(!st.on_char(0x0D));
    assert(!st.on_char(0x1F));
    assert(!st.on_char(0x7F));
    assert(!st.on_char(0xD800));
    assert(!st.on_char(0xDFFF));
    assert(!st.on_char(0x10000));
    assert(!st.on_char(0x1F600));

    /* Valid BMP accepted */
    assert(st.on_char(0x00E9)); /* é */
    assert(st.text.size() == 4);
    assert(st.text[3] == 0x00E9);
    assert(st.display_text_ascii() == "?C??");

    std::vector<uint16_t> out;
    assert(st.finish(true, out));
    assert(out.size() == 4);
    assert(out[0] == 0x30A2 && out[1] == 0x0043 && out[2] == 0x30F4 && out[3] == 0x00E9);
}

static void test_surrogate_pair_backspace_and_truncation()
{
    acv::OskState st;

    /* Initial text containing 'A' + U+1F600 (D83D DE00) + 'B' */
    const uint16_t with_pair[] = { 0x0041, 0xD83D, 0xDE00, 0x0042, 0x0000 };
    st.open(nullptr, with_pair, 10);
    assert(st.text.size() == 4);

    /* First backspace pops 'B' */
    assert(st.on_backspace());
    assert(st.text.size() == 3);
    assert(st.text[1] == 0xD83D && st.text[2] == 0xDE00);

    /* Second backspace pops BOTH halves of the surrogate pair together (no unpaired high surrogate) */
    assert(st.on_backspace());
    assert(st.text.size() == 1);
    assert(st.text[0] == 0x0041);

    /* Truncation right between high & low surrogate drops the split high surrogate */
    st.open(nullptr, with_pair, 2);
    assert(st.text.size() == 1);
    assert(st.text[0] == 0x0041);

    /* Exact limit=3 keeps the complete surrogate pair intact */
    st.open(nullptr, with_pair, 3);
    assert(st.text.size() == 3);
    assert(st.text[1] == 0xD83D && st.text[2] == 0xDE00);

    /* Already-truncated & NUL-terminated dangling high surrogate from cellOskDialogLoadAsync */
    const uint16_t pre_trunc[] = { 0x0041, 0xD83D, 0x0000 };
    st.open(nullptr, pre_trunc, 2);
    assert(st.text.size() == 1);
    assert(st.text[0] == 0x0041);

    /* Generation-guarded finish rejects stale completion after abort + replacement dialog */
    auto a_init = u16_from_ascii("FIRST");
    auto b_init = u16_from_ascii("SECOND");
    st.open(nullptr, a_init.data(), 16);
    uint64_t gen_a = st.generation;
    st.abort_from_guest();
    st.open(nullptr, b_init.data(), 16);
    uint64_t gen_b = st.generation;
    assert(gen_b > gen_a);

    std::vector<uint16_t> out;
    assert(!st.finish_if_generation(true, gen_a, out));
    assert(st.active); /* Dialog B untouched! */
    assert(st.display_text_ascii() == "SECOND");
    assert(st.finish_if_generation(true, gen_b, out));
    assert(!st.active);
    assert(acv::OskState::to_ascii_view(out) == "SECOND");
}

int main()
{
    test_basic_open_edit_confirm();
    test_cancel_clear_and_guest_abort();
    test_unicode_bounds_and_invalid_codepoints();
    test_surrogate_pair_backspace_and_truncation();
    std::printf("test_acv_osk: ALL PASS\n");
    return 0;
}
