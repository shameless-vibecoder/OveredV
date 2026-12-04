/* acv_game_module.cpp: entry point for the player-compiled freestanding game module
 * (overedv_game.so on Linux, overedv_game.dll on Windows).
 *
 * Exports a single symbol: overedv_game_init(const ps3_host_api*, ps3_game_api*).
 * Compiled with PS3_GAME_MODULE=1 and PS3_GAME_FREESTANDING=1 (no libc/SDK headers). */
#ifndef PS3_GAME_MODULE
#define PS3_GAME_MODULE 1
#endif

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "ps3emu/game_module.h"
#include "acv_game_calls.h"

#ifdef PS3_GAME_FREESTANDING
/* Clang -O2 lowers `memcmp(a, b, n) != 0` to `bcmp` on ELF targets. */
extern "C" int bcmp(const void* a, const void* b, size_t n)
{
    return memcmp(a, b, n);
}
#endif

extern "C" {
#define ACV_GM_SLOT_(n) void* ps3_gt_##n;
ACV_GAME_TITLE_FUNCS(ACV_GM_SLOT_)
#undef ACV_GM_SLOT_
}
#define ACV_GM_THUNK_(n) PS3_GAME_THUNK(n)
ACV_GAME_TITLE_FUNCS(ACV_GM_THUNK_)
#undef ACV_GM_THUNK_

extern "C" void acv_spu_register_all(void);
extern "C" void acv_spu_jobs_register_all(void);
extern "C" void ps3_load_prx_modules(void);

static void acv_register_all_spu_and_jobs(void)
{
    acv_spu_register_all();
    acv_spu_jobs_register_all();
}

#ifdef _WIN32
#define ACV_GAME_EXPORT __declspec(dllexport)
#else
#define ACV_GAME_EXPORT __attribute__((visibility("default")))
#endif

extern "C" ACV_GAME_EXPORT int overedv_game_init(const ps3_host_api* host, ps3_game_api* game)
{
    const int rc = ps3_game_module_init(host, game);
    if (rc != 0) return rc;

    int missing = 0;
#define ACV_GM_FILL_(n)                                                          \
    if (!(ps3_gt_##n = host->title_fn(#n))) {                                    \
        fprintf(stderr, "[overedv_game] host missing %s%c", #n, 10);             \
        missing++;                                                               \
    }
    ACV_GAME_TITLE_FUNCS(ACV_GM_FILL_)
#undef ACV_GM_FILL_
    if (missing) return 4;

    game->register_spu     = acv_register_all_spu_and_jobs;
    game->load_prx_modules = ps3_load_prx_modules;
    return 0;
}
