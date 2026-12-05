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

/* port/acv_edge_hooks.c calls fmaf() unconditionally; when compiled without -mfma
 * (e.g. older CPUs or fallback builds) Clang emits calls to fmaf, which is not in
 * PS3_GAME_HOST_CRT_FUNCS. Exact IEEE-754 single-precision FMA via binary64 2Sum +
 * round-to-odd (Boldo & Melquiond 2005): for finite float inputs, a*b is exact in
 * double (48 <= 53 bits) and exponents stay within [-298, 257], avoiding double
 * rounding across normal, subnormal, and overflow boundaries. */
extern "C" __attribute__((no_builtin)) float fmaf(float a, float b, float c)
{
    const double xy = static_cast<double>(a) * static_cast<double>(b);
    const double z  = static_cast<double>(c);
    const double s  = xy + z;
    if (!(s - s == 0.0)) return static_cast<float>(s); /* Inf or NaN */
    const double v  = s - xy;
    const double e  = (xy - (s - v)) + (z - v);
    if (e != 0.0) {
        uint64_t bits = 0;
        memcpy(&bits, &s, sizeof(bits));
        if ((bits & 1ull) == 0ull) {
            if ((e > 0.0) == (s > 0.0)) ++bits;
            else                        --bits;
            double adjusted = 0.0;
            memcpy(&adjusted, &bits, sizeof(adjusted));
            return static_cast<float>(adjusted);
        }
    }
    return static_cast<float>(s);
}

#ifdef _WIN64
/* Windows x64 ABI requires __chkstk for stack frames >= 4 KB (e.g. edge_skin_impl
 * and edge_cull_impl in port/acv_edge_hooks.c). Input: RAX = bytes to allocate.
 * Probes every 4096-byte page from caller's RSP down to (RSP - RAX) in descending
 * order so Windows commits guard pages safely, preserving RAX and all GPRs. */
__asm__(
    ".att_syntax prefix\n\t"
    ".text\n\t"
    ".globl __chkstk\n\t"
    ".def __chkstk; .scl 2; .type 32; .endef\n\t"
    ".p2align 4\n"
    "__chkstk:\n\t"
    "pushq %rcx\n\t"
    "pushq %rax\n\t"
    "cmpq $0x1000, %rax\n\t"
    "leaq 24(%rsp), %rcx\n\t"
    "jb 1f\n"
    "2:\n\t"
    "subq $0x1000, %rcx\n\t"
    "testb $0, (%rcx)\n\t"
    "subq $0x1000, %rax\n\t"
    "cmpq $0x1000, %rax\n\t"
    "ja 2b\n"
    "1:\n\t"
    "subq %rax, %rcx\n\t"
    "testb $0, (%rcx)\n\t"
    "popq %rax\n\t"
    "popq %rcx\n\t"
    "retq\n"
);
#endif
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
    if (!host || !game || !host->title_fn) return 3;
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
