/* acv_game_host.cpp: host-side forwarders for lifted PPU functions in OveredV split builds. */
#ifdef PS3_GAME_SPLIT
#include "ps3emu/ppu_lift.h"
#include "acv_game_calls.h"

#include <cstdint>
#include <cstdio>

namespace acv_game_calls {
#define ACV_GAME_CALL_DEF_(HEX)                                                  \
    static void (*p_##HEX)(ppu_context*) = nullptr;                              \
    void f_##HEX(ppu_context* ctx) { p_##HEX(ctx); }
ACV_ALL_GAME_CALLS(ACV_GAME_CALL_DEF_)
#undef ACV_GAME_CALL_DEF_
} // namespace acv_game_calls

namespace {
struct LiftEntry {
    uint64_t addr;
    void (*func)(ppu_context*);
    const char* name;
};

void (*find_lifted(const LiftEntry* t, uint64_t n, uint64_t addr))(ppu_context*)
{
    /* Function table is sorted by guest address; use binary search with linear fallback. */
    uint64_t lo = 0, hi = n;
    while (lo < hi) {
        uint64_t mid = lo + (hi - lo) / 2;
        if (t[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < n && t[lo].addr == addr) return t[lo].func;
    for (uint64_t i = 0; i < n; i++) {
        if (t[i].addr == addr) return t[i].func;
    }
    return nullptr;
}
} // namespace

extern "C" int ps3_game_title_loaded(const void* func_table, uint64_t count)
{
    if (!func_table && count > 0) {
        std::fprintf(stderr, "[overedv-host] invalid null function table from game module; re-run Setup (--setup).\n");
        return 1;
    }
    const auto* t = static_cast<const LiftEntry*>(func_table);
    int missing = 0;
#define ACV_GAME_CALL_RESOLVE_(HEX)                                              \
    if (!(acv_game_calls::p_##HEX = find_lifted(t, count, 0x##HEX##ull))) {      \
        if (missing < 8) {                                                       \
            std::fprintf(stderr, "[overedv-host] func_%s missing from game module\n", #HEX); \
        }                                                                        \
        missing++;                                                               \
    }
    ACV_ALL_GAME_CALLS(ACV_GAME_CALL_RESOLVE_)
#undef ACV_GAME_CALL_RESOLVE_
    if (missing > 0) {
        std::fprintf(stderr,
            "[overedv-host] game module is missing %d required BLUS30516 v01.03 function(s).\n"
            "[overedv-host] Ensure you used US Armored Core V (BLUS30516) with Update 01.03 and re-run OveredV with --setup.\n",
            missing);
    }
    return missing;
}
#endif /* PS3_GAME_SPLIT */
