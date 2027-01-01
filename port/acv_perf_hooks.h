#pragma once
/*
 * acv_perf_hooks.h — Host-side native fast-path detours for hot DrawThread
 * render-pass / HighGraphics matrix & layer-mask functions in Armored Core V
 * (BLUS30516 v01.03), preserving PS3_GAME_ABI=4 compatibility without requiring
 * a game-module rebuild (#76).
 *
 * Covered functions (verified bit-exact against lifted PowerPC/AltiVec code):
 *  - 0x006CED08: HighGraphics 5-matrix command-ring emitter (0.24% CPU on DrawThread)
 *                Instant early-out when [r3+4]==0 (skips 304B AltiVec+GPR stack spill),
 *                SSE4.1 in-register 4x4 matrix products M1=M0*A and M2=M0*B.
 *  - 0x010CD358: Dantelion2 1024-bit (16 x u64) render-layer bitmask filter + draw
 *                submitter (0.23% CPU on DrawThread). Tests all 128 bytes with
 *                endian-invariant 64-bit bitwise AND (0 byteswaps) and skips r23..r31
 *                stack spills on non-intersecting mesh/pass pairs.
 *  - 0x010CD218 / 0x010CD7E8 / 0x010CE0F8: Scene render-bucket dispatchers
 *                Instant early-out when [r3+4]==0 or [[r3+4]+0x10]==0 without stack
 *                spills, and direct C++ call into acv_fast_func_010CD358.
 *
 * Live env knob:
 *   ACV_PERF_HOOKS=0|1 (default 1)
 */

#include "acv_particle_sort_fix.h"
#include "overed_sku.h"
#include "ps3emu/ppu_lift.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
void ps3_indirect_call(ppu_context* ctx);
void (*ppu_lookup_function(uint64_t addr))(ppu_context*);
int spu_coh_is_reserved(uint32_t addr);
#ifndef g_vm_inl_rd_lim
extern unsigned g_vm_inl_rd_lim;
#endif
#ifndef g_vm_inl_rd_hole
extern unsigned g_vm_inl_rd_hole;
#endif
#ifndef g_vm_inl_wr_lim
extern unsigned g_vm_inl_wr_lim;
#endif
}
#ifndef g_trampoline_fn
extern PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif

#if defined(__x86_64__) || defined(_M_X64)
#  include <emmintrin.h>
#endif
#if defined(__SSE4_1__) || (defined(_M_X64) && !defined(__clang__))
#  include <smmintrin.h>
#  define ACV_PERF_SSE41 1
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#  define ACV_FORCE_INLINE __forceinline
#  define ACV_LIKELY(x)    (x)
#  define ACV_UNLIKELY(x)  (x)
#else
#  define ACV_FORCE_INLINE __attribute__((always_inline)) inline
#  define ACV_LIKELY(x)    __builtin_expect(!!(x), 1)
#  define ACV_UNLIKELY(x)  __builtin_expect(!!(x), 0)
#endif

namespace acv::perf_hooks {

using particle_sort_fix::LiftEntryView;
using particle_sort_fix::lookup_fn;
using particle_sort_fix::patch_x64_entry;

inline bool enabled()
{
    static int s_on = -1;
    if (s_on < 0) {
        const char* e = std::getenv("ACV_PERF_HOOKS");
        s_on = (!e || !e[0] || std::atoi(e) != 0) ? 1 : 0;
    }
    return s_on != 0;
}

inline bool direct_vtable_ok()
{
    static int s_ok = -1;
    if (s_ok < 0) {
        s_ok = (!std::getenv("PPU_CSCHECK") && !std::getenv("PS3_ICALL_GATE") &&
                !std::getenv("PS3_CALLTRACE") && !std::getenv("BCTRL_RING")) ? 1 : 0;
    }
    return s_ok != 0;
}

ACV_FORCE_INLINE void drain_trampoline(ppu_context* ctx)
{
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
}

ACV_FORCE_INLINE uint32_t fast_read32(uint32_t ea)
{
    if (ACV_LIKELY(ea - 0x10000u < g_vm_inl_rd_lim &&
                   ea != g_vm_inl_rd_hole)) {
        uint32_t v;
        std::memcpy(&v, vm_base + ea, 4u);
#if defined(_MSC_VER) && !defined(__clang__)
        return _byteswap_ulong(v);
#else
        return __builtin_bswap32(v);
#endif
    }
    return vm_read32(ea);
}

ACV_FORCE_INLINE uint64_t fast_read64(uint32_t ea)
{
    if (ACV_LIKELY(ea <= 0xFFFFFFFFu - 7u &&
                   ea - 0x10000u < g_vm_inl_rd_lim &&
                   (ea + 7u) - 0x10000u < g_vm_inl_rd_lim &&
                   (ea + 7u < g_vm_inl_rd_hole || ea > g_vm_inl_rd_hole + 3u))) {
        uint64_t v;
        std::memcpy(&v, vm_base + ea, 8u);
#if defined(_MSC_VER) && !defined(__clang__)
        return _byteswap_uint64(v);
#else
        return __builtin_bswap64(v);
#endif
    }
    return vm_read64(ea);
}

ACV_FORCE_INLINE uint8_t fast_read8(uint32_t ea)
{
    if (ACV_LIKELY(ea - 0x10000u < g_vm_inl_rd_lim &&
                   (ea & ~3u) != g_vm_inl_rd_hole)) {
        return vm_base[ea];
    }
    return vm_read8(ea);
}

ACV_FORCE_INLINE bool coh_reserved_fast(uint32_t addr)
{
#ifdef PS3_GAME_SPLIT
#  if defined(_MSC_VER) && !defined(__clang__)
    if (!*reinterpret_cast<volatile int*>(ps3_split_coh_armed)) return false;
#  else
    if (!__atomic_load_n(reinterpret_cast<const int*>(ps3_split_coh_armed), __ATOMIC_RELAXED)) return false;
#  endif
    const uint32_t line = addr >> 7;
    return ((ps3_split_coh_bitmap[line >> 3] >> (line & 7u)) & 1u) != 0u;
#else
    return spu_coh_is_reserved(addr) != 0;
#endif
}

ACV_FORCE_INLINE void put_be32_raw(uint8_t* dst, uint32_t val)
{
#if defined(_MSC_VER) && !defined(__clang__)
    const uint32_t be = _byteswap_ulong(val);
#else
    const uint32_t be = __builtin_bswap32(val);
#endif
    std::memcpy(dst, &be, 4u);
}

ACV_FORCE_INLINE void put_be64_raw(uint8_t* dst, uint64_t val)
{
#if defined(_MSC_VER) && !defined(__clang__)
    const uint64_t be = _byteswap_uint64(val);
#else
    const uint64_t be = __builtin_bswap64(val);
#endif
    std::memcpy(dst, &be, 8u);
}

ACV_FORCE_INLINE void fast_write32(uint32_t ea, uint32_t val)
{
    if (__builtin_expect(ea - 0x10000u < g_vm_inl_wr_lim &&
                         (ea & 127u) <= 124u &&
                         !coh_reserved_fast(ea), 1)) {
        put_be32_raw(vm_base + ea, val);
        return;
    }
    vm_write32(ea, val);
}

ACV_FORCE_INLINE void fast_write64(uint32_t ea, uint64_t val)
{
    if (__builtin_expect(ea - 0x10000u < g_vm_inl_wr_lim &&
                         (ea & 127u) <= 120u &&
                         !coh_reserved_fast(ea), 1)) {
        put_be64_raw(vm_base + ea, val);
        return;
    }
    vm_write64(ea, val);
}

inline bool range_unreserved_wr(uint32_t ea, uint32_t len)
{
    if (len == 0u) return true;
    const uint32_t last = ea + len - 1u;
    if (last < ea) return false;
    if (!(ea - 0x10000u < g_vm_inl_wr_lim && last - 0x10000u < g_vm_inl_wr_lim))
        return false;
    for (uint32_t l = ea & ~127u, lend = last & ~127u; l <= lend; l += 128u) {
        if (coh_reserved_fast(l)) return false;
        if (l == lend) break;
    }
    return true;
}

inline bool range_valid_rd(uint32_t ea, uint32_t len)
{
    if (len == 0u) return true;
    const uint32_t last = ea + len - 1u;
    if (last < ea) return false;
    if (!(ea - 0x10000u < g_vm_inl_rd_lim && last - 0x10000u < g_vm_inl_rd_lim))
        return false;
    return (last < g_vm_inl_rd_hole || ea > g_vm_inl_rd_hole + 3u);
}

ACV_FORCE_INLINE void fast_copy_guest16(uint32_t dst_ea, uint32_t src_ea)
{
    if (ACV_LIKELY(range_valid_rd(src_ea, 16u) && range_unreserved_wr(dst_ea, 16u))) {
        std::memcpy(vm_base + dst_ea, vm_base + src_ea, 16u);
    } else {
        fast_write64(dst_ea + 0u, fast_read64(src_ea + 0u));
        fast_write64(dst_ea + 8u, fast_read64(src_ea + 8u));
    }
}

ACV_FORCE_INLINE void fast_zero_guest16(uint32_t dst_ea)
{
    if (ACV_LIKELY(range_unreserved_wr(dst_ea, 16u))) {
        std::memset(vm_base + dst_ea, 0, 16u);
    } else {
        fast_write64(dst_ea + 0u, 0ULL);
        fast_write64(dst_ea + 8u, 0ULL);
    }
}

ACV_FORCE_INLINE void fast_vstf4_guest(uint32_t dst_ea, const float v[4])
{
    if (ACV_LIKELY(range_unreserved_wr(dst_ea, 16u))) {
        particle_sort_fix::psf_vstf4(vm_base + dst_ea, v);
    } else {
        alignas(16) uint8_t tmp[16];
        particle_sort_fix::psf_vstf4(tmp, v);
        uint64_t hi, lo;
        std::memcpy(&hi, tmp + 0u, 8u);
        std::memcpy(&lo, tmp + 8u, 8u);
#if defined(_MSC_VER) && !defined(__clang__)
        fast_write64(dst_ea + 0u, _byteswap_uint64(hi));
        fast_write64(dst_ea + 8u, _byteswap_uint64(lo));
#else
        fast_write64(dst_ea + 0u, __builtin_bswap64(hi));
        fast_write64(dst_ea + 8u, __builtin_bswap64(lo));
#endif
    }
}

ACV_FORCE_INLINE uint16_t fast_read16(uint32_t ea)
{
    if (__builtin_expect(ea - 0x10000u < g_vm_inl_rd_lim &&
                         (ea + 1u) != g_vm_inl_rd_hole &&
                         ea != g_vm_inl_rd_hole, 1)) {
        uint16_t v;
        std::memcpy(&v, vm_base + ea, 2u);
#if defined(_MSC_VER) && !defined(__clang__)
        return _byteswap_ushort(v);
#else
        return __builtin_bswap16(v);
#endif
    }
    return static_cast<uint16_t>((static_cast<uint16_t>(vm_read8(ea)) << 8) | vm_read8(ea + 1u));
}

inline void (*s_acv_sleep_0127DF34)(ppu_context*) = nullptr;
inline void (*s_acv_0127DF78)(ppu_context*)       = nullptr;
inline void (*s_acv_010CB890)(ppu_context*)       = nullptr;
inline void (*s_acv_010CC288)(ppu_context*)       = nullptr;
inline void (*s_acv_010CCD80)(ppu_context*)       = nullptr;
inline void (*s_acv_010CD908)(ppu_context*)       = nullptr;
inline void (*s_acv_0067CCA0)(ppu_context*)       = nullptr;
inline void (*s_acv_00D371A4)(ppu_context*)       = nullptr;
inline void (*s_acv_01076600)(ppu_context*)       = nullptr;
inline void (*s_acv_002122D8)(ppu_context*)       = nullptr;
inline void (*s_acv_0107C80C)(ppu_context*)       = nullptr;
inline void (*s_acv_0107CAB0)(ppu_context*)       = nullptr;
inline void (*s_acv_0107E9F8)(ppu_context*)       = nullptr;
inline void (*s_acv_0019ADA8)(ppu_context*)       = nullptr;
inline void (*s_acv_00287AC0)(ppu_context*)       = nullptr;
inline void (*s_acv_00CAF15C)(ppu_context*)       = nullptr;
inline void (*s_acv_00D83BF8)(ppu_context*)       = nullptr;
inline void (*s_acv_006D27B8)(ppu_context*)       = nullptr;
inline void (*s_orig_00DA6C18)(ppu_context*)      = nullptr;
inline void (*s_orig_00D383AC)(ppu_context*)      = nullptr;
inline void (*s_orig_009FDFC8)(ppu_context*)      = nullptr;
inline bool s_acv_render_tasks_ready              = false;

inline void (*s_acvd_sleep_012CA184)(ppu_context*) = nullptr;
inline void (*s_acvd_01122FB8)(ppu_context*)       = nullptr;
inline void (*s_acvd_01126320)(ppu_context*)       = nullptr;
inline void (*s_acvd_0112416C)(ppu_context*)       = nullptr;
inline void (*s_acvd_01123A20)(ppu_context*)       = nullptr;
inline void (*s_acvd_011236D0)(ppu_context*)       = nullptr;
inline void (*s_acvd_011DD0E8)(ppu_context*)       = nullptr;
inline void (*s_acvd_011DD268)(ppu_context*)       = nullptr;
inline void (*s_acvd_011DD6F8)(ppu_context*)       = nullptr;
inline void (*s_acvd_011DDD7C)(ppu_context*)       = nullptr;
inline void (*s_acvd_01056FB8)(ppu_context*)       = nullptr;
inline void (*s_acvd_01054F08)(ppu_context*)       = nullptr;
inline void (*s_acvd_01134520)(ppu_context*)       = nullptr;
inline void (*s_acvd_0117FBBC)(ppu_context*)       = nullptr;
inline void (*s_acvd_01010038)(ppu_context*)       = nullptr;
inline void (*s_acvd_01A6A2B4)(ppu_context*)       = nullptr;
inline void (*s_acvd_01A65324)(ppu_context*)       = nullptr;
inline void (*s_acvd_00CB5884)(ppu_context*)       = nullptr;
inline void (*s_acvd_0112440C)(ppu_context*)       = nullptr;
inline void (*s_orig_01122FB8)(ppu_context*)       = nullptr;
inline void (*s_orig_011DD0E8)(ppu_context*)       = nullptr;

/* 0x0127DF34: HighGraphics / Dantelion2 microsecond backoff helper.
 * When DrawThread polls a momentarily-full HighGraphics command ring (r3 == 0x1E = 30 us),
 * spu_0001 typically drains a 32-80B slot in < 0.5 us; spinning 24 pauses (~0.2 us)
 * before falling back to a 5 us lv2_syscall eliminates ~0.45 ms/frame of blind 30 us
 * __vdso_clock_gettime waits on DrawThread without unbounded busy-spinning. */
inline void acv_fast_func_0127DF34(ppu_context* ctx)
{
    const int32_t usec = static_cast<int32_t>(ctx->gpr[3]);
    if (__builtin_expect(usec > 0, 1)) {
        static thread_local uint64_t t_last_sig = 0ULL;
        static thread_local uint32_t t_spins    = 0u;
        if (usec == 0x1E) {
            const uint64_t sig = ctx->lr ^ ctx->gpr[1] ^
                                 (ctx->gpr[28] << 1) ^ (ctx->gpr[29] << 2) ^ (ctx->gpr[31] << 3);
            if (sig != t_last_sig) {
                t_last_sig = sig;
                t_spins    = 0u;
            }
            if (t_spins < 96u) {
                ++t_spins;
#if defined(__x86_64__) || defined(_M_X64)
                for (int k = 0; k < 32; ++k) _mm_pause();
#endif
                ctx->gpr[3] = 0ULL;
                return;
            }
            t_spins      = 0u;
            ctx->gpr[3]  = 1ULL;
            ctx->gpr[11] = 0x8DULL;
            lv2_syscall(ctx);
            return;
        }
        t_last_sig   = 0ULL;
        t_spins      = 0u;
        ctx->gpr[3]  = static_cast<uint64_t>(static_cast<int64_t>(usec));
        ctx->gpr[11] = 0x8DULL;
        lv2_syscall(ctx);
        return;
    }

    const uint64_t saved_r30 = ctx->gpr[30];
    const uint64_t saved_lr  = ctx->lr;
    const uint64_t sp0       = ctx->gpr[1];
    const uint32_t sp1       = static_cast<uint32_t>(sp0 - 0x80ULL);
    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0x70u, saved_r30);
    fast_write64(sp1 + 0x90u, saved_lr);
    ctx->gpr[1]  = sp0 - 0x80ULL;
    const uint32_t r30 = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x5A44u);
    ctx->gpr[30] = r30;
    ctx->gpr[5]  = fast_read32(r30 - 0x7FFCu);
    ctx->gpr[4]  = 0x5Bu;
    if (s_acv_0127DF78) {
        s_acv_0127DF78(ctx);
        drain_trampoline(ctx);
    }
    ctx->gpr[30] = saved_r30;
    ctx->gpr[1]  = sp0;
    ctx->lr      = saved_lr;
}

inline void call_guest_usleep_30(ppu_context* ctx)
{
    const uint64_t saved_r3 = ctx->gpr[3];
    const uint64_t saved_lr = ctx->lr;
    ctx->gpr[3] = 0x1Eu;
    ctx->lr     = 0x006CF040u;
    if (s_acv_sleep_0127DF34) {
        s_acv_sleep_0127DF34(ctx);
        drain_trampoline(ctx);
    } else {
        acv_fast_func_0127DF34(ctx);
    }
    ctx->lr     = saved_lr;
    ctx->gpr[3] = saved_r3;
}

inline void mul_mat4_be(uint8_t out_be[64], const uint8_t m0_be[64], const uint8_t rhs_be[64])
{
#ifdef ACV_PERF_SSE41
    const __m128i bswap = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    const __m128 r0 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rhs_be +  0)), bswap));
    const __m128 r1 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rhs_be + 16)), bswap));
    const __m128 r2 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rhs_be + 32)), bswap));
    const __m128 r3 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rhs_be + 48)), bswap));
    const __m128 neg0 = _mm_set1_ps(-0.0f);

    for (int i = 0; i < 4; ++i) {
        const __m128 m = _mm_castsi128_ps(_mm_shuffle_epi8(
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(m0_be + i * 16)), bswap));
        const __m128 s0 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(0, 0, 0, 0));
        const __m128 s1 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(1, 1, 1, 1));
        const __m128 s2 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(2, 2, 2, 2));
        const __m128 s3 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(3, 3, 3, 3));
        __m128 acc = _mm_add_ps(_mm_mul_ps(s0, r0), neg0);
        acc = _mm_add_ps(_mm_mul_ps(s1, r1), acc);
        acc = _mm_add_ps(_mm_mul_ps(s2, r2), acc);
        acc = _mm_add_ps(_mm_mul_ps(s3, r3), acc);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out_be + i * 16),
                         _mm_shuffle_epi8(_mm_castps_si128(acc), bswap));
    }
#else
    float m0[4][4], r[4][4], out[4][4];
    for (int i = 0; i < 4; ++i) {
        particle_sort_fix::psf_vldf4(m0_be + i * 16, m0[i]);
        particle_sort_fix::psf_vldf4(rhs_be + i * 16, r[i]);
    }
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            float acc = (m0[i][0] * r[0][j]) + (-0.0f);
            acc = (m0[i][1] * r[1][j]) + acc;
            acc = (m0[i][2] * r[2][j]) + acc;
            acc = (m0[i][3] * r[3][j]) + acc;
            out[i][j] = acc;
        }
        particle_sort_fix::psf_vstf4(out_be + i * 16, out[i]);
    }
#endif
}

inline uint32_t hg_push_matrix_packet(ppu_context* ctx, uint32_t r27, uint32_t r25,
                                      uint32_t put, uint32_t sub_cmd, const uint8_t mat_be[64])
{
    const uint32_t end_ea = fast_read32(r27 + 0x14u);
    uint32_t next_put = put + 0x50u;
    if (!(end_ea > next_put)) {
        for (;;) {
            const uint32_t get_ea   = fast_read32(r27 + 0x00u);
            const uint32_t start_ea = fast_read32(r27 + 0x10u);
            if (!(get_ea > put) && static_cast<int32_t>(start_ea) != static_cast<int32_t>(get_ea)) {
                break;
            }
            call_guest_usleep_30(ctx);
        }
        fast_write32(put, 1u);
        put = fast_read32(r27 + 0x10u);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        next_put = put + 0x50u;
        fast_write32(r27 + 0x80u, put);
    }

    for (;;) {
        const uint32_t get_ea = fast_read32(r27 + 0x00u);
        if (!(put < get_ea && get_ea <= next_put)) {
            break;
        }
        call_guest_usleep_30(ctx);
    }

    fast_write32(r25, next_put);
    fast_write32(put + 0x04u, sub_cmd);
    fast_write32(put + 0x00u, 0x4013u);
    const uint32_t dst_ea = (put + 0x10u) & ~0xFu;
    std::memcpy(vm_base + dst_ea, mat_be, 64u);
    std::atomic_thread_fence(std::memory_order_acq_rel);
    put = fast_read32(r25);
    fast_write32(r27 + 0x80u, put);
    return put;
}

inline void acv_fast_func_006CED08(ppu_context* ctx)
{
    const uint32_t obj = static_cast<uint32_t>(ctx->gpr[3]);
    if (fast_read32(obj + 0x04u) == 0u) {
        return;
    }

    alignas(16) uint8_t m0_be[64];
    alignas(16) uint8_t a_be[64];
    alignas(16) uint8_t b_be[64];
    alignas(16) uint8_t c_be[64];
    alignas(16) uint8_t m1_be[64];
    alignas(16) uint8_t m2_be[64];

    std::memcpy(m0_be, vm_base + ((obj + 0x10u) & ~0xFu), 64u);
    std::memcpy(a_be,  vm_base + ((obj + 0x50u) & ~0xFu), 64u);
    std::memcpy(b_be,  vm_base + ((obj + 0x90u) & ~0xFu), 64u);
    std::memcpy(c_be,  vm_base + ((obj + 0xD0u) & ~0xFu), 64u);

    mul_mat4_be(m1_be, m0_be, a_be);
    mul_mat4_be(m2_be, m0_be, b_be);

    const uint32_t r30 = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x7380u);
    const uint32_t r27 = fast_read32(r30 - 0x7FA0u);
    const uint32_t r25 = fast_read32(r30 - 0x7F9Cu);
    uint32_t put = fast_read32(r27 + 0x80u);

    /* Stream each 0x50-byte packet commit immediately when contiguous ring space
     * is available so SPU_0001's acv_ring_loop stays in its hot C batch loop
     * without exiting to GETLLAR idle-wait between packet 0 and packet 4. */
    const uint32_t end_ea = fast_read32(r27 + 0x14u);
    const uint32_t get_ea = fast_read32(r27 + 0x00u);
    if (__builtin_expect((put & 0xFu) == 0u && put <= 0xFFFFFFFFu - 0x190u, 1)) {
        const uint32_t final_put = put + 0x190u;
        if (__builtin_expect(end_ea > final_put && !(put < get_ea && get_ea <= final_put), 1)) {
            if (__builtin_expect(range_unreserved_wr(put, 0x190u), 1)) {
                uint8_t* ring_dst = vm_base + put;
                const bool fast_r25 = range_unreserved_wr(r25, 4u);
                const uint32_t cmds[5] = { 0x3Cu, 0x40u, 0x44u, 0x4Cu, 0x50u };
                const uint8_t* const mats[5] = { m1_be, m2_be, m0_be, c_be, a_be };
                for (int k = 0; k < 5; ++k) {
                    const uint32_t next_put = put + 0x50u;
                    if (__builtin_expect(fast_r25, 1)) {
                        put_be32_raw(vm_base + r25, next_put);
                    } else {
                        fast_write32(r25, next_put);
                    }
                    put_be32_raw(ring_dst + 0x04u, cmds[k]);
                    put_be32_raw(ring_dst + 0x00u, 0x4013u);
                    std::memcpy(ring_dst + 0x10u, mats[k], 64u);
                    std::atomic_thread_fence(std::memory_order_acq_rel);
                    fast_write32(r27 + 0x80u, next_put);
                    put = next_put;
                    ring_dst += 0x50u;
                }
                return;
            }
        }
    }

    put = hg_push_matrix_packet(ctx, r27, r25, put, 0x3Cu, m1_be);
    put = hg_push_matrix_packet(ctx, r27, r25, put, 0x40u, m2_be);
    put = hg_push_matrix_packet(ctx, r27, r25, put, 0x44u, m0_be);
    put = hg_push_matrix_packet(ctx, r27, r25, put, 0x4Cu, c_be);
    (void)hg_push_matrix_packet(ctx, r27, r25, put, 0x50u, a_be);
}

struct OpdCacheEntry {
    uint32_t opd_ea;
    uint32_t fn_ea;
    uint32_t toc;
    void (*fn)(ppu_context*);
};

inline void call_vtable_method(ppu_context* ctx, uint32_t sp1, uint64_t caller_toc,
                               uint32_t vtbl_ea, uint32_t slot_off)
{
    const uint32_t opd_ea = fast_read32(vtbl_ea + slot_off);
    fast_write64(sp1 + 0x28u, caller_toc);
    if (__builtin_expect(direct_vtable_ok(), 1)) {
        static thread_local OpdCacheEntry t_opd_cache[1024] = {};
        OpdCacheEntry& e = t_opd_cache[((opd_ea >> 3) ^ (opd_ea >> 13)) & 1023u];
        if (__builtin_expect(e.opd_ea == opd_ea && e.fn != nullptr, 1)) {
            ctx->ctr    = e.fn_ea;
            ctx->gpr[2] = e.toc;
            e.fn(ctx);
            drain_trampoline(ctx);
            ctx->gpr[2] = caller_toc;
            return;
        }
        const uint32_t fn_ea = fast_read32(opd_ea + 0u);
        const uint32_t toc   = fast_read32(opd_ea + 4u);
        ctx->ctr    = fn_ea;
        ctx->gpr[2] = toc;
        if (void (*fn)(ppu_context*) = ppu_lookup_function(fn_ea)) {
            e.opd_ea = opd_ea;
            e.fn_ea  = fn_ea;
            e.toc    = toc;
            e.fn     = fn;
            fn(ctx);
            drain_trampoline(ctx);
            ctx->gpr[2] = caller_toc;
            return;
        }
    } else {
        ctx->ctr    = fast_read32(opd_ea + 0u);
        ctx->gpr[2] = fast_read32(opd_ea + 4u);
    }
    ps3_indirect_call(ctx);
    drain_trampoline(ctx);
    ctx->gpr[2] = caller_toc;
}

/* Shared helper for 0x20-byte HighGraphics command-ring packet allocation (0x0C / 0x2B). */
inline uint32_t hg_alloc_ring_0x20(ppu_context* ctx, uint32_t r27)
{
    uint32_t put          = fast_read32(r27 + 0x80u);
    const uint32_t end_ea = fast_read32(r27 + 0x14u);
    uint32_t next_put     = put + 0x20u;
    if (!(end_ea > next_put)) {
        for (;;) {
            const uint32_t get_ea   = fast_read32(r27 + 0x00u);
            const uint32_t start_ea = fast_read32(r27 + 0x10u);
            if (!(put < get_ea) && static_cast<int32_t>(start_ea) != static_cast<int32_t>(get_ea)) {
                break;
            }
            call_guest_usleep_30(ctx);
        }
        fast_write32(put, 1u);
        put = fast_read32(r27 + 0x10u);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        next_put = put + 0x20u;
        fast_write32(r27 + 0x80u, put);
    }
    const int32_t mid_put = static_cast<int32_t>(put + 0x10u);
    const int32_t end_put = static_cast<int32_t>(next_put);
    for (;;) {
        const int32_t get_s = static_cast<int32_t>(fast_read32(r27 + 0x00u));
        if (get_s != mid_put && end_put != get_s) {
            break;
        }
        call_guest_usleep_30(ctx);
    }
    return put;
}

/* 0x00197B78: HighGraphics 32-byte texture/sampler state-packet emitter (0.20% CPU on DrawThread).
 * Instant zero-frame return when 64-bit shadow at [[[r3+0x370]+0x77C] + (slot<<3) + 0x9E8] matches. */
inline void acv_fast_func_00197B78(ppu_context* ctx)
{
    const uint32_t outer_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t slot     = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t tex_ea   = static_cast<uint32_t>(ctx->gpr[5]);
    const uint64_t arg6     = ctx->gpr[6];
    const uint64_t arg7     = ctx->gpr[7];

    const uint32_t r20    = (slot << 3) & 0xFFFFFFF8u;
    const uint32_t sh_off = static_cast<uint32_t>(static_cast<int32_t>(r20 + 0x9E0u));
    const uint32_t r21    = fast_read32(fast_read32(outer_ea + 0x370u) + 0x77Cu);
    const uint64_t key    = ((arg6 & 0xFFFFULL) << 48) | ((arg7 & 0xFFFFULL) << 32) | static_cast<uint64_t>(tex_ea);
    if (__builtin_expect(fast_read64(r21 + sh_off + 0x08u) == key, 1)) {
        return;
    }

    const uint32_t w2  = (tex_ea != 0u) ? static_cast<uint32_t>(arg6) : 0u;
    const uint32_t w3  = (tex_ea != 0u) ? static_cast<uint32_t>(arg7) : 0u;
    const uint32_t r30 = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x7FA0u);
    const uint32_t r27 = fast_read32(r30 - 0x7FFCu);
    const uint32_t put = hg_alloc_ring_0x20(ctx, r27);

    fast_write32(put + 0x0Cu, w3);
    fast_write32(put + 0x00u, 0x0Cu);
    fast_write32(put + 0x04u, slot);
    fast_write32(put + 0x08u, w2);
    const uint32_t pay_ea = (put + 0x10u) & ~0xFu;
    if (tex_ea == 0u) {
        fast_zero_guest16(pay_ea);
    } else {
        fast_copy_guest16(pay_ea, (tex_ea + 0x10u) & ~0xFu);
    }
    std::atomic_thread_fence(std::memory_order_acq_rel);
    fast_write32(r27 + 0x80u, fast_read32(r27 + 0x80u) + 0x20u);
    fast_write64(r21 + sh_off + 0x08u, key);
}

/* 0x010CA318: Per-submesh pass state & draw submitter (0.18% CPU on DrawThread). */
inline void acv_fast_func_010CA318(ppu_context* ctx)
{
    const uint32_t node_ea    = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg4       = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t arg5       = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t pass_ea    = static_cast<uint32_t>(ctx->gpr[6]);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xE0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xF0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xE0ULL;

    const uint32_t r29_idx = (((arg4 << 2) & 0xFFFFFFFCu) + arg5) << 2;
    const uint32_t r11_ea  = node_ea + static_cast<uint32_t>(static_cast<int32_t>(r29_idx + 0x10u));
    const uint32_t r28_ea  = node_ea + static_cast<uint32_t>(static_cast<int32_t>(r29_idx + 0x40u));
    const uint32_t r9_sub  = fast_read32(r11_ea + 0x08u);
    const uint32_t r21     = fast_read32(r9_sub + 0x08u);
    const uint32_t r22     = fast_read32(r9_sub + 0x14u);

    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = fast_read8(r9_sub + 0x05u);
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x54u);

    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = fast_read32(r28_ea + 0x04u);
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x60u);

    fast_write32(sp1 + 0x70u, 0u);
    uint32_t cnt_obj = fast_read32(node_ea + 0x08u);
    uint32_t n       = fast_read32(cnt_obj + 0x28u);
    if (n != 0u) {
        uint32_t i   = 0u;
        uint32_t off = 0u;
        do {
            const int32_t  eb      = static_cast<int8_t>(fast_read8(node_ea + 0xEBu));
            const uint32_t cur_i   = i;
            const uint32_t elem_ea = node_ea + off;
            ++i;
            off += 4u;
            if (eb != static_cast<int32_t>(cur_i)) {
                const uint32_t e_sub   = fast_read32(elem_ea + 0x0Cu);
                const uint32_t cur_max = fast_read32(sp1 + 0x70u);
                const int32_t  cand    = static_cast<int32_t>(fast_read32(e_sub + 0x0Cu));
                const uint32_t arg6    = fast_read32(e_sub + 0x08u);
                fast_write32(sp1 + 0x74u, static_cast<uint32_t>(cand));
                const uint32_t chosen  = (cand < static_cast<int32_t>(cur_max)) ? cur_max : static_cast<uint32_t>(cand);
                fast_write32(sp1 + 0x70u, chosen);
                ctx->gpr[3] = pass_ea;
                ctx->gpr[4] = static_cast<int64_t>(static_cast<int32_t>(cur_i));
                ctx->gpr[5] = fast_read32(elem_ea + 0x38u);
                ctx->gpr[6] = arg6;
                call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x5Cu);
                cnt_obj = fast_read32(node_ea + 0x08u);
            }
            n = fast_read32(cnt_obj + 0x28u);
        } while (n > i);
    }

    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = 4;
    ctx->gpr[5] = static_cast<int64_t>(static_cast<int32_t>(r22));
    ctx->gpr[6] = static_cast<int64_t>(static_cast<int32_t>(r21));
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x64u);

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x010CC288: Mesh vertex-format / sampler shadow state emitter + 0x010CA318 tail-call (0.25% CPU on DrawThread). */
inline void acv_fast_func_010CC288(ppu_context* ctx)
{
    const uint32_t node_ea    = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg4       = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t arg5       = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t pass_ea    = static_cast<uint32_t>(ctx->gpr[7]);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xF0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0x100u, saved_lr);
    ctx->gpr[1] = sp0 - 0xF0ULL;

    const uint32_t r30  = fast_read32(static_cast<uint32_t>(caller_toc) - 0x5F94u);
    const uint32_t r23  = fast_read32(fast_read32(r30 - 0x7FE4u) + 0x77Cu);
    const int32_t  eb0  = static_cast<int8_t>(fast_read8(node_ea + 0xEBu));

    ctx->gpr[3] = pass_ea;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x38u);
    const int32_t  ret3 = static_cast<int32_t>(ctx->gpr[3]);
    const uint32_t nz   = ((static_cast<uint32_t>(ret3 >> 31) - static_cast<uint32_t>((ret3 >> 31) ^ ret3)) >> 31) & 1u;

    const uint64_t key27 = 0x3C44005800000000ULL |
                           ((eb0 > 0 ? 0x08ULL : 0x00ULL) << 24) |
                           (static_cast<uint64_t>(nz) << 16);
    if (__builtin_expect(fast_read64(r23 + 0xA88u) != key27, 0)) {
        const uint32_t r25  = fast_read32(r30 - 0x7FE0u);
        const uint32_t put  = hg_alloc_ring_0x20(ctx, r25);
        const uint32_t src8 = fast_read32(r30 - 0x7FD8u);
        fast_write32(put + 0x00u, 0x2Bu);
        fast_write64(put + 0x08u, key27);
        fast_write32(put + 0x04u, fast_read32(fast_read32(r30 - 0x7FDCu)));
        fast_write64(put + 0x10u, fast_read64(src8 + 0x00u));
        fast_write64(put + 0x18u, fast_read64(src8 + 0x08u));
        std::atomic_thread_fence(std::memory_order_acq_rel);
        fast_write32(r25 + 0x80u, fast_read32(r25 + 0x80u) + 0x20u);
        fast_write64(r23 + 0xA88u, key27);
    }

    if (eb0 > 0) {
        const int32_t  eb      = static_cast<int8_t>(fast_read8(node_ea + 0xEBu));
        const uint32_t off1    = (static_cast<uint32_t>(eb) << 2) & 0xFFFFFFFCu;
        const uint32_t r11_p   = node_ea + static_cast<uint32_t>(static_cast<int32_t>(off1));
        const uint32_t r9_p    = node_ea + static_cast<uint32_t>(static_cast<int32_t>(off1 + 0x30u));
        const uint32_t r10_obj = fast_read32(r11_p + 0x0Cu);
        const uint32_t r26_tex = fast_read32(r9_p + 0x08u);
        const uint32_t r27_smp = fast_read32(r10_obj + 0x08u);
        const uint64_t key22   = ((static_cast<uint64_t>(r27_smp) & 0xFFFFULL) << 32) | static_cast<uint64_t>(r26_tex);
        if (__builtin_expect(fast_read64(r23 + 0xA28u) != key22, 0)) {
            const uint32_t r25        = fast_read32(r30 - 0x7FE0u);
            const uint32_t put        = hg_alloc_ring_0x20(ctx, r25);
            const uint32_t r27_masked = (r26_tex != 0u) ? r27_smp : 0u;
            fast_write32(put + 0x00u, 0x0Cu);
            fast_write32(put + 0x0Cu, r27_masked);
            fast_write32(put + 0x04u, 8u);
            fast_write32(put + 0x08u, 0u);
            const uint32_t pay_ea = (put + 0x10u) & ~0xFu;
            if (r26_tex == 0u) {
                std::memset(vm_base + pay_ea, 0, 16u);
            } else {
                std::memcpy(vm_base + pay_ea, vm_base + ((r26_tex + 0x10u) & ~0xFu), 16u);
            }
            std::atomic_thread_fence(std::memory_order_acq_rel);
            fast_write32(r25 + 0x80u, fast_read32(r25 + 0x80u) + 0x20u);
            fast_write64(r23 + 0xA28u, key22);
        }
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
    ctx->gpr[3] = node_ea;
    ctx->gpr[4] = arg4;
    ctx->gpr[5] = arg5;
    ctx->gpr[6] = pass_ea;
    acv_fast_func_010CA318(ctx);
}

/* 0x0066CA30: HighGraphics 32-byte state-packet emitter (0.24% CPU on DrawThread).
 * Instant zero-frame return when shadow at [[r4+0x77C] + (r5<<2) + 0x998] == [r3+8];
 * bulk 32B memcpy instead of 64 byte-by-byte loads/stores when dirty. */
inline void acv_fast_func_0066CA30(ppu_context* ctx)
{
    const uint32_t item_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t dctx_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t slot    = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t r24     = fast_read32(dctx_ea + 0x77Cu);
    const uint32_t sh_off  = static_cast<uint32_t>(static_cast<int32_t>((slot << 2) + 0x990u));
    const uint32_t sh_ea   = r24 + sh_off;
    const uint32_t val_ea  = fast_read32(item_ea + 0x08u);
    if (__builtin_expect(fast_read32(sh_ea + 0x08u) == val_ea, 1)) {
        return;
    }

    const uint32_t r30    = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x7444u);
    const uint32_t r28    = fast_read32(r30 - 0x7FDCu);
    uint32_t put          = fast_read32(r28 + 0x80u);
    const uint32_t end_ea = fast_read32(r28 + 0x14u);
    uint32_t next_put     = put + 0x30u;

    if (!(end_ea > next_put)) {
        for (;;) {
            const uint32_t get_ea   = fast_read32(r28 + 0x00u);
            const uint32_t start_ea = fast_read32(r28 + 0x10u);
            if (!(put < get_ea) && static_cast<int32_t>(start_ea) != static_cast<int32_t>(get_ea)) {
                break;
            }
            call_guest_usleep_30(ctx);
        }
        fast_write32(put, 1u);
        put = fast_read32(r28 + 0x10u);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        next_put = put + 0x30u;
        fast_write32(r28 + 0x80u, put);
    }

    for (;;) {
        const uint32_t get_ea = fast_read32(r28 + 0x00u);
        if (!(put < get_ea && get_ea <= next_put)) {
            break;
        }
        call_guest_usleep_30(ctx);
    }

    const uint32_t r6_ptr = fast_read32(r30 - 0x7FD8u);
    const uint32_t src_ea = (val_ea != 0u) ? (val_ea + 0x10u) : fast_read32(r30 - 0x7FD4u);
    fast_write32(r6_ptr, next_put);
    fast_write32(put + 0x04u, slot);
    fast_write32(put + 0x00u, 0x200Au);
    if (__builtin_expect(src_ea - 0x10000u < g_vm_inl_rd_lim &&
                         (src_ea + 31u) - 0x10000u < g_vm_inl_rd_lim &&
                         range_unreserved_wr(put + 0x10u, 32u), 1)) {
        std::memcpy(vm_base + put + 0x10u, vm_base + src_ea, 32u);
    } else {
        for (uint32_t o = 0u; o < 32u; o += 4u) {
            fast_write32(put + 0x10u + o, fast_read32(src_ea + o));
        }
    }
    std::atomic_thread_fence(std::memory_order_acq_rel);
    fast_write32(r28 + 0x80u, fast_read32(r6_ptr));
    fast_write32(sh_ea + 0x08u, val_ea);
}

/* 0x01057A10: Skinned bone-matrix palette scatter loop (0.21% CPU on DrawThread).
 * Hoists vtable target lookup outside the bone loop and copies 48B 3x4 matrices
 * directly without 6 dead 16B guest stack stores per bone. */
inline void acv_fast_func_01057A10(ppu_context* ctx)
{
    const uint32_t r23_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t r25_ea = fast_read32(r23_ea + 0x08u);
    const int32_t  count  = static_cast<int32_t>(ctx->gpr[6]);
    if (count == 0) {
        ctx->gpr[3] = r25_ea;
        return;
    }
    if (__builtin_expect(count < 0, 0)) {
        /* Defensive: count is unsigned/positive in practice; match crf[7] != eq loop entry. */
        return;
    }

    const uint32_t r30        = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x6100u);
    const uint32_t ident_ea   = fast_read32(r30 - 0x7FE8u) & ~0xFu;
    uint32_t       dst_ea     = static_cast<uint32_t>(ctx->gpr[4]);
    uint32_t       idx_ea     = static_cast<uint32_t>(ctx->gpr[5]);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0x1C0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0x1D0u, saved_lr);
    ctx->gpr[1] = sp0 - 0x1C0ULL;

    uint32_t cached_vtbl = 0u;
    uint32_t cached_fn   = 0u;
    uint32_t cached_toc  = 0u;
    void (*cached_host_fn)(ppu_context*) = nullptr;
    const bool use_direct = direct_vtable_ok();

    for (int32_t i = 0; i < count; ++i, idx_ea += 4u, dst_ea += 0x30u) {
        const uint32_t bitmask_ea = fast_read32(r23_ea + 0x04u);
        const uint32_t bone_idx   = fast_read32(idx_ea);
        uint32_t src_mat_ea       = ident_ea;

        bool active = (bone_idx > 0x3FFu);
        if (!active) {
            const uint64_t word = fast_read64(bitmask_ea + ((bone_idx >> 3) & 0x1FFFFFF8u));
            active = (((word >> (bone_idx & 63u)) & 1ULL) != 0ULL);
        }

        if (active) {
            const uint32_t vtbl = fast_read32(r25_ea);
            if (vtbl != cached_vtbl) {
                cached_vtbl    = vtbl;
                const uint32_t opd = fast_read32(vtbl + 0x0Cu);
                cached_fn      = fast_read32(opd + 0u);
                cached_toc     = fast_read32(opd + 4u);
                cached_host_fn = use_direct ? ppu_lookup_function(cached_fn) : nullptr;
            }
            fast_write64(sp1 + 0x28u, caller_toc);
            ctx->gpr[3] = r25_ea;
            ctx->gpr[4] = static_cast<int64_t>(static_cast<int32_t>(bone_idx));
            ctx->ctr    = cached_fn;
            ctx->gpr[2] = cached_toc;
            if (__builtin_expect(cached_host_fn != nullptr, 1)) {
                cached_host_fn(ctx);
                drain_trampoline(ctx);
            } else {
                ps3_indirect_call(ctx);
                drain_trampoline(ctx);
            }
            ctx->gpr[2] = caller_toc;
            src_mat_ea  = static_cast<uint32_t>(ctx->gpr[3]) & ~0xFu;
        } else {
            ctx->gpr[3] = r25_ea;
        }

        const uint32_t d0 = dst_ea & ~0xFu;
        const uint32_t d1 = (dst_ea + 0x10u) & ~0xFu;
        const uint32_t d2 = (dst_ea + 0x20u) & ~0xFu;
        fast_copy_guest16(d0, src_mat_ea + 0x00u);
        fast_copy_guest16(d1, src_mat_ea + 0x10u);
        fast_copy_guest16(d2, src_mat_ea + 0x20u);
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x00D42734: Sorted render-queue task handler (~83 calls/frame on DrawThread). */
inline void acv_fast_func_00D42734(ppu_context* ctx)
{
    const uint32_t draw_ctx   = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t item_ea    = static_cast<uint32_t>(ctx->gpr[6]);
    const uint32_t r28        = item_ea + 0x50u;
    const uint32_t r10        = item_ea + 0xE0u;
    const uint32_t r30        = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x6768u);
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];

    if (fast_read32(r28 + 0x88u) == 0u) {
        const uint32_t sp1 = static_cast<uint32_t>(sp0 - 0xC0ULL);
        fast_write64(sp1, sp0);
        fast_write64(sp1 + 0xD0u, saved_lr);
        ctx->gpr[1] = sp0 - 0xC0ULL;
        ctx->gpr[3] = fast_read32(item_ea + 0xE8u);
        ctx->gpr[4] = draw_ctx;
        ctx->gpr[5] = r10;
        ctx->gpr[6] = r28;
        ctx->lr     = 0x00D42878u;
        s_acv_01076600(ctx);
        drain_trampoline(ctx);
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    const uint32_t cam_mgr = fast_read32(fast_read32(r30 - 0x7F80u));
    const uint32_t r31_cam = fast_read32(cam_mgr + 0x2BCu);
    if (r31_cam == 0u) {
        ctx->gpr[3] = 0x610u;
        return;
    }

    const uint32_t sp1 = static_cast<uint32_t>(sp0 - 0xC0ULL);
    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xD0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xC0ULL;

    const uint32_t e8_ea = fast_read32(item_ea + 0xE8u);
    const uint32_t w_val = fast_read32(r30 - 0x8000u);
    fast_write32(sp1 + 0x80u, fast_read32(e8_ea + 0x04u));
    fast_write32(sp1 + 0x84u, fast_read32(e8_ea + 0x08u));
    fast_write32(sp1 + 0x88u, fast_read32(e8_ea + 0x0Cu));
    fast_write32(sp1 + 0x8Cu, w_val);
    fast_write32(sp1 + 0x70u, fast_read32(e8_ea + 0x14u));
    fast_write32(sp1 + 0x74u, fast_read32(e8_ea + 0x18u));
    fast_write32(sp1 + 0x78u, fast_read32(e8_ea + 0x1Cu));
    fast_write32(sp1 + 0x7Cu, w_val);

    ctx->gpr[3] = r31_cam + 0x610u;
    ctx->gpr[4] = fast_read32(r10 + 0x04u);
    ctx->gpr[5] = sp1 + 0x80u;
    ctx->gpr[6] = sp1 + 0x70u;
    ctx->lr     = 0x00D42804u;
    s_acv_002122D8(ctx);
    drain_trampoline(ctx);

    if (static_cast<int32_t>(ctx->gpr[3]) != 0) {
        ctx->gpr[3] = r31_cam;
        ctx->gpr[4] = fast_read32(item_ea + 0xE8u);
        ctx->gpr[5] = r10;
        ctx->gpr[6] = r28;
        ctx->lr     = 0x00D42848u;
        s_acv_0107C80C(ctx);
        drain_trampoline(ctx);
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x00D37C68: Primary sorted render-queue mesh task handler (~545 calls/frame on DrawThread). */
inline void acv_fast_func_00D37C68(ppu_context* ctx)
{
    static constexpr uint64_t kBit8  = 1ULL << 55; /* PPC bit 8  */
    static constexpr uint64_t kBit9  = 1ULL << 54; /* PPC bit 9  */
    static constexpr uint64_t kBit15 = 1ULL << 48; /* PPC bit 15 */
    static constexpr uint64_t kBit31 = 1ULL << 32; /* PPC bit 31 */

    const uint32_t obj_ea     = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t draw_ctx   = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t item_ea    = static_cast<uint32_t>(ctx->gpr[6]);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xE0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xF0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xE0ULL;

    const uint32_t r26   = fast_read32(item_ea + 0x190u);
    const int32_t  phase = static_cast<int32_t>(fast_read32(draw_ctx + 0x920u));
    const uint32_t r30   = fast_read32(static_cast<uint32_t>(caller_toc) - 0x679Cu);
    const uint32_t r24   = item_ea + 0x10u;
    const uint32_t r22   = sp1 + 0x80u;
    fast_write32(r22 + 0u, fast_read32(item_ea + 0x194u));
    fast_write32(r22 + 4u, fast_read32(item_ea + 0x198u));

    uint64_t r29 = 1ULL;
    if (phase != 0x1F) {
        const int32_t  d       = phase ^ 0x1C;
        const int32_t  m       = d >> 31;
        const uint32_t abs_m1  = static_cast<uint32_t>((d ^ m) - m) - 1u;
        r29 = (abs_m1 >> 31) & 1u;
    }

    uint64_t r10 = fast_read64(r24);
    if (fast_read16(r24 + 4u) != 0u && (r10 & kBit8) != 0ULL) {
        ctx->gpr[3] = fast_read32(fast_read32(r30 - 0x7F94u));
        ctx->gpr[4] = r24;
        ctx->gpr[5] = r26;
        ctx->gpr[6] = r22;
        ctx->lr     = 0x00D38068u;
        s_acv_0067CCA0(ctx);
        drain_trampoline(ctx);
        r10 = fast_read64(r24);
    }

    if ((r10 & kBit9) != 0ULL) {
        const uint32_t cam_mgr = fast_read32(fast_read32(r30 - 0x7F90u));
        const uint32_t r28_cam = fast_read32(cam_mgr + 0x2BCu);
        if (r28_cam != 0u) {
            if ((r29 & 0xFFULL) != 0ULL) {
                const uint64_t saved_b8 = (r10 >> 55) & 1ULL;
                r10 &= ~(kBit8 | kBit15);
                fast_write64(r24, r10);

                ctx->gpr[3] = r28_cam;
                ctx->gpr[4] = draw_ctx;
                ctx->lr     = 0x00D37D74u;
                s_acv_0107E9F8(ctx);
                drain_trampoline(ctx);

                const uint32_t sub_obj = fast_read32(r26 + 0x08u);
                ctx->gpr[3] = sub_obj;
                ctx->gpr[4] = draw_ctx;
                ctx->gpr[5] = r22;
                ctx->gpr[6] = r24;
                call_vtable_method(ctx, sp1, caller_toc, fast_read32(sub_obj), 0x50u);

                ctx->gpr[3] = r28_cam;
                ctx->lr     = 0x00D37DB4u;
                s_acv_0107CAB0(ctx);
                drain_trampoline(ctx);

                uint64_t cur_flags = fast_read64(r24);
                cur_flags = ((cur_flags & ~kBit8) | (saved_b8 << 55)) & ~kBit9;
                fast_write64(r24, cur_flags);
            } else {
                r10 &= ~kBit15;
                fast_write64(r24, r10);

                ctx->gpr[3] = r28_cam;
                ctx->gpr[4] = draw_ctx;
                ctx->lr     = 0x00D37FC8u;
                s_acv_0107E9F8(ctx);
                drain_trampoline(ctx);

                const uint32_t sub_obj = fast_read32(r26 + 0x08u);
                ctx->gpr[3] = sub_obj;
                ctx->gpr[4] = draw_ctx;
                ctx->gpr[5] = r22;
                ctx->gpr[6] = r24;
                call_vtable_method(ctx, sp1, caller_toc, fast_read32(sub_obj), 0x50u);

                ctx->gpr[3] = r28_cam;
                ctx->lr     = 0x00D38008u;
                s_acv_0107CAB0(ctx);
                drain_trampoline(ctx);

                const uint32_t sub_obj2 = fast_read32(r26 + 0x08u);
                ctx->gpr[3] = sub_obj2;
                call_vtable_method(ctx, sp1, caller_toc, fast_read32(sub_obj2), 0x2Cu);
                if (static_cast<int32_t>(ctx->gpr[3]) <= 0) {
                    fast_write64(r24, fast_read64(r24) & ~kBit9);
                }
            }
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
    }

    /* loc_00D37E04 */
    const uint32_t r28_flag = static_cast<uint32_t>(r29 & 0xFFULL);
    if ((r10 & kBit31) != 0ULL) {
        r29 = (r10 >> 55) & 1ULL;
        r10 &= ~kBit8;
        fast_write64(r24, r10);
        if (r28_flag != 0u) {
            r29 = (r10 >> 55) & 1ULL; /* 0 after kBit8 clear (matches loc_00D37F3C) */
            fast_write64(r24, r10);
        }
    } else if (r28_flag != 0u) {
        r10 &= ~kBit8;
        fast_write64(r24, r10);
        r29 = 0ULL;
        fast_write64(r24, r10);
    }

    /* loc_00D37E34 */
    const uint32_t b15      = static_cast<uint32_t>((r10 >> 48) & 1ULL);
    const uint32_t tbl_base = fast_read32(fast_read32(r30 - 0x7FA4u));
    const uint32_t mask_val = fast_read32(tbl_base + 0x10000u - 0x2F60u);
    bool do_cull_71a4 = false;
    if ((b15 & mask_val) != 0u) {
        if (fast_read32(fast_read32(r30 - 0x7F8Cu)) != 0u) {
            do_cull_71a4 = true;
        }
    }

    if (do_cull_71a4) {
        ctx->gpr[3] = obj_ea;
        ctx->gpr[4] = draw_ctx;
        ctx->gpr[5] = r26;
        ctx->gpr[6] = r22;
        ctx->gpr[7] = r24;
        std::memcpy(&ctx->vr[3], vm_base + ((item_ea + 0x180u) & ~0xFu), 16u);
        std::memcpy(&ctx->vr[2], vm_base + ((item_ea + 0x170u) & ~0xFu), 16u);
        ctx->lr = 0x00D380A0u;
        s_acv_00D371A4(ctx);
        drain_trampoline(ctx);
    } else {
        const uint32_t sub_obj = fast_read32(r26 + 0x08u);
        ctx->gpr[3] = sub_obj;
        ctx->gpr[4] = draw_ctx;
        ctx->gpr[5] = r22;
        ctx->gpr[6] = r24;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(sub_obj), 0x50u);
    }

    /* loc_00D37E98 */
    const uint64_t r9_post = fast_read64(r24);
    const int32_t  s29     = static_cast<int32_t>(r29);
    const uint32_t neg_abs = static_cast<uint32_t>(s29 >> 31) - static_cast<uint32_t>((s29 >> 31) ^ s29);
    const uint64_t r11_b8  = (neg_abs >> 31) & 1u;

    if ((r9_post & kBit31) != 0ULL) {
        fast_write64(r24, (r9_post & ~kBit8) | (r11_b8 << 55));
        if (r28_flag != 0u) {
            fast_write64(r24, (fast_read64(r24) & ~kBit8) | (r11_b8 << 55));
        }
    } else if (r28_flag != 0u) {
        fast_write64(r24, (r9_post & ~kBit8) | (r11_b8 << 55));
        fast_write64(r24, (fast_read64(r24) & ~kBit8) | (r11_b8 << 55));
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

inline bool try_direct_render_task(ppu_context* ctx, uint32_t fn_ea)
{
    if (__builtin_expect(!s_acv_render_tasks_ready, 0))
        return false;
    if (fn_ea == 0x00D37C68u) {
        acv_fast_func_00D37C68(ctx);
        return true;
    }
    if (fn_ea == 0x00D42734u) {
        acv_fast_func_00D42734(ctx);
        return true;
    }
    return false;
}

inline void dispatch_render_task_fast(ppu_context* ctx, uint32_t fn_ea)
{
    if (try_direct_render_task(ctx, fn_ea)) {
        return;
    }
    ps3_indirect_call(ctx);
    drain_trampoline(ctx);
}

inline void acv_fast_func_010CD358(ppu_context* ctx)
{
    const uint64_t r29_orig   = ctx->gpr[3];
    const uint64_t r27_orig   = ctx->gpr[4];
    const uint64_t r23_orig   = ctx->gpr[5];
    const uint32_t node_ea    = static_cast<uint32_t>(r29_orig);
    const uint32_t pass_ea    = static_cast<uint32_t>(r27_orig);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xD0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xE0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xD0ULL;

    const uint32_t r28_init = fast_read32(node_ea + 0x08u);
    ctx->gpr[3] = r27_orig;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x20u);

    const uint32_t mask_a = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t mask_b = node_ea + 0x68u;
    bool hit = false;
    if (__builtin_expect(mask_a - 0x10000u < g_vm_inl_rd_lim &&
                         (mask_a + 0x80u) - 0x10000u < g_vm_inl_rd_lim &&
                         mask_b - 0x10000u < g_vm_inl_rd_lim &&
                         (mask_b + 0x80u) - 0x10000u < g_vm_inl_rd_lim, 1)) {
        /* Bitwise AND != 0 is endian-invariant across all 16 uint64_t words. */
        const uint8_t* pa = vm_base + mask_a;
        const uint8_t* pb = vm_base + mask_b;
        for (unsigned k = 0; k < 16u; ++k) {
            uint64_t a, b;
            std::memcpy(&a, pa + k * 8u, 8u);
            std::memcpy(&b, pb + k * 8u, 8u);
            if ((a & b) != 0ULL) {
                hit = true;
                break;
            }
        }
    } else {
        for (unsigned k = 0; k < 16u; ++k) {
            if ((fast_read64(mask_a + k * 8u) & fast_read64(mask_b + k * 8u)) != 0ULL) {
                hit = true;
                break;
            }
        }
    }

    if (!hit) {
        ctx->gpr[3] = 0;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    /* Slow path (layer mask hit): matches loc_010CD53C..loc_010CD7E0 exactly. */
    ctx->gpr[3] = r27_orig;
    ctx->gpr[4] = fast_read32(node_ea + 0xECu);
    ctx->gpr[5] = fast_read32(node_ea + 0xF0u);
    ctx->gpr[6] = fast_read8(r28_init);
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x08u);
    if (static_cast<int32_t>(ctx->gpr[3]) == 0) {
        ctx->gpr[3] = 0;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    ctx->gpr[3] = r27_orig;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x2Cu);
    fast_write32(sp1 + 0x78u, 1u);
    fast_write32(sp1 + 0x7Cu, static_cast<uint32_t>(ctx->gpr[3]));
    const uint32_t slot10_ea = (static_cast<int64_t>(ctx->gpr[3]) == 0) ? (sp1 + 0x7Cu) : (sp1 + 0x78u);

    const uint32_t r24_val = fast_read32(slot10_ea);
    ctx->gpr[3] = r27_orig;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x30u);
    const uint32_t r3_u = static_cast<uint32_t>(ctx->gpr[3]);
    fast_write32(sp1 + 0x70u, 3u);
    fast_write32(sp1 + 0x74u, r3_u);
    const uint32_t slot9_ea = (r3_u > 2u) ? (sp1 + 0x70u) : (sp1 + 0x74u);
    const uint8_t  flag_ea  = fast_read8(node_ea + 0xEAu);
    const uint32_t r28_val  = fast_read32(slot9_ea);

    if (flag_ea == 0u) {
        const uint32_t idx_off = (((r24_val << 2) & 0xFFFFFFFCu) + r28_val) << 2;
        const uint32_t r3_c    = fast_read32(node_ea + 0x0Cu);
        const uint32_t r9_38   = fast_read32(node_ea + 0x38u);
        const uint32_t r11_ptr = fast_read32(static_cast<uint32_t>(
            node_ea + static_cast<int32_t>(idx_off + 0x10u) + 0x08u));
        if (r9_38 == 0u) {
            ctx->gpr[3] = 0;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
        const uint32_t r25_ptr = static_cast<uint32_t>(node_ea + static_cast<int32_t>(idx_off + 0x40u));
        const uint32_t r9_4    = fast_read32(r25_ptr + 0x04u);
        if (r9_4 == 0u || r3_c == 0u || r11_ptr == 0u) {
            ctx->gpr[3] = 0;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }

        const uint32_t r29_arg = fast_read32(r3_c + 0x08u);
        const uint32_t r28_arg = fast_read32(r11_ptr + 0x08u);
        ctx->gpr[3] = r27_orig;
        ctx->gpr[4] = fast_read8(r11_ptr + 0x05u);
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x54u);

        ctx->gpr[3] = node_ea;
        ctx->gpr[4] = r27_orig;
        ctx->gpr[5] = static_cast<uint32_t>(r23_orig);
        ctx->lr     = 0x010CD6B0u;
        s_acv_010CB890(ctx);
        drain_trampoline(ctx);

        ctx->gpr[3] = r27_orig;
        ctx->gpr[4] = fast_read32(node_ea + 0x38u);
        ctx->gpr[5] = r29_arg;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x58u);

        ctx->gpr[3] = r27_orig;
        ctx->gpr[4] = fast_read32(r25_ptr + 0x04u);
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x60u);

        ctx->gpr[3] = r27_orig;
        ctx->gpr[4] = 4;
        ctx->gpr[5] = 0;
        ctx->gpr[6] = static_cast<int64_t>(static_cast<int32_t>(r28_arg));
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x64u);
    } else {
        ctx->gpr[3] = node_ea;
        ctx->gpr[4] = r27_orig;
        ctx->gpr[5] = static_cast<uint32_t>(r23_orig);
        ctx->lr     = 0x010CD7C8u;
        s_acv_010CB890(ctx);
        drain_trampoline(ctx);

        ctx->gpr[3] = node_ea;
        ctx->gpr[4] = r24_val;
        ctx->gpr[5] = r28_val;
        ctx->gpr[6] = 0;
        ctx->gpr[7] = r27_orig;
        ctx->lr     = 0x010CD7E0u;
        s_acv_010CC288(ctx);
        drain_trampoline(ctx);
    }

    ctx->gpr[3] = r27_orig;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x0Cu);

    ctx->gpr[3] = 1;
    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

template <bool FiveArg, void (**SubFn)(ppu_context*), uint32_t RetLr>
inline void acv_fast_bucket_dispatch(ppu_context* ctx)
{
    const uint32_t bucket_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t hdr_ea    = fast_read32(bucket_ea + 0x04u);
    if (hdr_ea == 0u || fast_read32(hdr_ea + 0x10u) == 0u) {
        return;
    }

    const uint32_t arg4       = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t arg5       = static_cast<uint32_t>(ctx->gpr[5]);
    const int64_t  arg6_s     = static_cast<int32_t>(ctx->gpr[6]);
    const uint32_t pass_ea    = FiveArg ? static_cast<uint32_t>(ctx->gpr[7]) : arg5;
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t frame_sz   = FiveArg ? 0xD0u : 0xC0u;
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - frame_sz);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + frame_sz + 0x10u, saved_lr);
    ctx->gpr[1] = sp0 - frame_sz;

    ctx->gpr[3] = pass_ea;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x18u);
    const uint32_t mask = static_cast<uint32_t>(ctx->gpr[3]);

    uint32_t slot_ea = bucket_ea + 0x40u;
    uint32_t bit = 1u;
    for (int pass = 0; pass < 2; ++pass, slot_ea += 4u, bit = (bit << 1) & 0xFFFFFFFEu) {
        if ((mask & bit) != 0u) {
            const int32_t count = static_cast<int32_t>(fast_read32(slot_ea + 0x08u));
            uint32_t item_ea    = fast_read32(slot_ea + 0x00u);
            if (count > 0) {
                for (int32_t i = 0; i < count; ++i, item_ea += 0xF8u) {
                    ctx->gpr[3] = item_ea;
                    ctx->gpr[4] = pass_ea;
                    ctx->gpr[5] = arg4;
                    if constexpr (FiveArg) {
                        ctx->gpr[6] = arg5;
                        ctx->gpr[7] = static_cast<uint64_t>(arg6_s);
                    }
                    ctx->lr = RetLr;
                    (*SubFn)(ctx);
                    drain_trampoline(ctx);
                }
            }
        }
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

static void (*s_self_010CD358)(ppu_context*) = &acv_fast_func_010CD358;

inline void acv_fast_func_010CD218(ppu_context* ctx)
{
    acv_fast_bucket_dispatch<true, &s_acv_010CCD80, 0x010CD338u>(ctx);
}

inline void acv_fast_func_010CD7E8(ppu_context* ctx)
{
    acv_fast_bucket_dispatch<false, &s_self_010CD358, 0x010CD8E8u>(ctx);
}

inline void acv_fast_func_010CE0F8(ppu_context* ctx)
{
    acv_fast_bucket_dispatch<false, &s_acv_010CD908, 0x010CE1F8u>(ctx);
}

inline float fast_read_f32(uint32_t ea)
{
    const uint32_t u = fast_read32(ea);
    float f;
    std::memcpy(&f, &u, 4u);
    return f;
}

/* 0x01631218: VFX particle 4-channel 1D keyframe curve evaluator (#3 on DrawThread
 * during Story 00 tank missile/explosion bursts). Evaluates all 4 channels in
 * host registers/SSE without spilling 11 GPRs or 20 temporary floats to the guest stack. */
inline void acv_fast_func_01631218(ppu_context* ctx)
{
    const uint32_t out_ea  = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t t4_ea   = static_cast<uint32_t>(ctx->gpr[4]) & ~0xFu;
    const uint32_t wrap_ea = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t tbl_ea  = fast_read32(wrap_ea + 0x04u);
    const int32_t  n       = static_cast<int32_t>(fast_read32(tbl_ea));
    const uint32_t kt_ea   = tbl_ea + 4u;
    const uint32_t kv_ea   = kt_ea + (static_cast<uint32_t>(n) << 2);
    const int32_t  nm1     = n - 1;

    alignas(16) float qt[4];
    alignas(16) float t0[4];
    alignas(16) float t1[4];
    alignas(16) float v0[4];
    alignas(16) float v1[4];

    for (uint32_t c = 0u; c < 4u; ++c) {
        const float tc = fast_read_f32(t4_ea + (c << 2));
        qt[c] = tc;

        int32_t idx0 = nm1;
        if (nm1 > 0) {
            const float last_t = fast_read_f32(kt_ea + (static_cast<uint32_t>(nm1) << 2));
            if (!(last_t <= tc)) {
                idx0 = 0;
                for (int32_t k = nm1 - 1; k >= 1; --k) {
                    const float kt = fast_read_f32(kt_ea + (static_cast<uint32_t>(k) << 2));
                    if (kt <= tc) {
                        idx0 = k;
                        break;
                    }
                }
            }
        }

        const uint32_t off0 = static_cast<uint32_t>(idx0) << 2;
        v0[c] = fast_read_f32(kv_ea + off0);
        t0[c] = fast_read_f32(kt_ea + off0);
        const int32_t idx1 = idx0 + 1;
        if (n > idx1) {
            const uint32_t off1 = static_cast<uint32_t>(idx1) << 2;
            v1[c] = fast_read_f32(kv_ea + off1);
            t1[c] = fast_read_f32(kt_ea + off1);
        } else {
            v1[c] = v0[c];
            t1[c] = tc;
        }
    }

    const uint32_t dst_ea = out_ea & ~0xFu;
#if defined(__x86_64__) || defined(_M_X64)
    const __m128 vt   = _mm_load_ps(qt);
    const __m128 vt0  = _mm_load_ps(t0);
    const __m128 vt1  = _mm_load_ps(t1);
    const __m128 vv0  = _mm_load_ps(v0);
    const __m128 vv1  = _mm_load_ps(v1);
    const __m128 neg0 = _mm_set1_ps(-0.0f);

    __m128 inv_dt       = _mm_div_ps(_mm_set1_ps(1.0f), _mm_sub_ps(vt1, vt0));
    const __m128i sh1   = _mm_slli_epi32(_mm_castps_si128(inv_dt), 1);
    const __m128i inf_m = _mm_cmpeq_epi32(sh1, _mm_set1_epi32(static_cast<int>(0xFF000000u)));
    inv_dt              = _mm_andnot_ps(_mm_castsi128_ps(inf_m), inv_dt);
    const __m128 alpha  = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(vt, vt0), inv_dt), neg0);
    const __m128 res    = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(vv1, vv0), alpha), vv0);

#  ifdef ACV_PERF_SSE41
    if (__builtin_expect(range_unreserved_wr(dst_ea, 16u), 1)) {
        const __m128i bswap = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(vm_base + dst_ea),
                         _mm_shuffle_epi8(_mm_castps_si128(res), bswap));
        ctx->gpr[3] = out_ea;
        return;
    }
#  endif
    alignas(16) float out_f[4];
    _mm_store_ps(out_f, res);
#else
    float out_f[4];
    for (int c = 0; c < 4; ++c) {
        float inv = 1.0f / (t1[c] - t0[c]);
        uint32_t ib;
        std::memcpy(&ib, &inv, 4u);
        if ((ib << 1) == 0xFF000000u) inv = 0.0f;
        const float alpha = ((qt[c] - t0[c]) * inv) + (-0.0f);
        out_f[c] = ((v1[c] - v0[c]) * alpha) + v0[c];
    }
#endif
    for (uint32_t c = 0u; c < 4u; ++c) {
        uint32_t bits;
        std::memcpy(&bits, &out_f[c], 4u);
        fast_write32(dst_ea + (c << 2), bits);
    }
    ctx->gpr[3] = out_ea;
}

/* 0x00CA59C0: ACV MainThread #1 entity render-layer filter & visibility dispatcher.
 * Instant 2-load zero-frame early-out when [r3+0x0C]==0 and ([r3+0x50] & [r5+0x04])==0. */
inline void acv_fast_func_00CA59C0(ppu_context* ctx)
{
    const uint32_t ent_ea  = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t dctx_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[5]);

    const uint32_t sub_0c   = fast_read32(ent_ea + 0x0Cu);
    const uint32_t ent_mask = fast_read32(ent_ea + 0x50u);
    const uint32_t pas_mask = fast_read32(pass_ea + 0x04u);
    if (__builtin_expect(sub_0c == 0u && (ent_mask & pas_mask) == 0u, 1)) {
        ctx->gpr[3] = 0ULL;
        return;
    }

    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xF0ULL);
    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0x100u, saved_lr);
    ctx->gpr[1] = sp0 - 0xF0ULL;

    ctx->gpr[3] = dctx_ea;
    ctx->lr     = 0x00CA5A00u;
    s_acv_0019ADA8(ctx);
    drain_trampoline(ctx);
    const int32_t mode = static_cast<int32_t>(ctx->gpr[3]);

    const uint32_t cur_0c = fast_read32(ent_ea + 0x0Cu);
    if (cur_0c != 0u) {
        ctx->gpr[3] = cur_0c;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(cur_0c), 0x00u);
        if (static_cast<int32_t>(ctx->gpr[3]) == 0) {
            ctx->gpr[3] = 0ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
    }

    if ((fast_read32(ent_ea + 0x50u) & fast_read32(pass_ea + 0x04u)) == 0u) {
        ctx->gpr[3] = 0ULL;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    if (mode == 2) {
        const uint32_t f4C = fast_read32(ent_ea + 0x4Cu);
        if ((f4C & (1u << 11)) == 0u || (f4C & (1u << 21)) != 0u) {
            ctx->gpr[3] = 0ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
        if ((f4C & (1u << 23)) != 0u || (f4C & (1u << 22)) != 0u) {
            ctx->gpr[3] = 1ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
    } else if (mode > 2) {
        if (mode == 3) {
            if ((fast_read32(ent_ea + 0x4Cu) & (1u << 14)) == 0u) {
                ctx->gpr[3] = 0ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
        } else if (mode == 4) {
            if ((fast_read32(ent_ea + 0x88u) & (1u << 22)) == 0u) {
                ctx->gpr[3] = 0ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
        }
    } else if (mode == 1) {
        const uint32_t f4C = fast_read32(ent_ea + 0x4Cu);
        if ((f4C & (1u << 12)) == 0u) {
            ctx->gpr[3] = 0ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
        if ((f4C & (1u << 23)) != 0u || (f4C & (1u << 22)) != 0u) {
            ctx->gpr[3] = 1ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
    }

    const uint32_t r27 = fast_read32(ent_ea + 0x44u);
    if (r27 == 0u) {
        ctx->gpr[3] = 0ULL;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    const uint32_t scratch_ea = sp1 + 0x70u;
    const uint32_t vtbl27     = fast_read32(r27);
    ctx->gpr[3] = scratch_ea;
    ctx->gpr[4] = ent_ea + 0x10u;
    ctx->lr     = 0x00CA5AD8u;
    s_acv_00287AC0(ctx);
    drain_trampoline(ctx);

    ctx->gpr[3] = r27;
    ctx->gpr[4] = dctx_ea;
    ctx->gpr[5] = scratch_ea;
    call_vtable_method(ctx, sp1, caller_toc, vtbl27, 0x08u);
    const int32_t vis_ret = static_cast<int32_t>(ctx->gpr[3]);

    ctx->gpr[3] = dctx_ea;
    ctx->lr     = 0x00CA5B0Cu;
    s_acv_0019ADA8(ctx);
    drain_trampoline(ctx);

    if (static_cast<int32_t>(ctx->gpr[3]) == 1 && fast_read32(dctx_ea + 0x9D0u) == 0u) {
        const uint32_t r94 = fast_read32(ent_ea + 0x94u);
        if (r94 != 0u) {
            const uint32_t s_m     = static_cast<uint32_t>(vis_ret >> 31);
            const uint32_t neg_abs = s_m - (s_m ^ static_cast<uint32_t>(vis_ret));
            ctx->gpr[3] = r94;
            ctx->gpr[4] = dctx_ea + 0x400u;
            ctx->gpr[5] = (neg_abs >> 31) & 1u;
            ctx->lr     = 0x00CA5B50u;
            s_acv_00CAF15C(ctx);
            drain_trampoline(ctx);
        }
    }

    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(vis_ret));
    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x0105B188: ACV MainThread #2 light/volume visibility & membership updater (0.28% CPU).
 * Zero-frame early-out when r4 == 0, [r4 + 0] == 0, or (mode not in {1,2,3} && ([r5+4] & [r4+4]) == 0). */
inline void acv_fast_func_0105B188(ppu_context* ctx)
{
    const uint32_t r4_ea = static_cast<uint32_t>(ctx->gpr[4]);
    if (__builtin_expect(r4_ea < 0x10000u, 0)) {
        return;
    }
    if (fast_read32(r4_ea + 0x00u) == 0u) {
        return;
    }

    const uint32_t r5_ea = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t r26   = fast_read32(r5_ea + 0x08u);
    const uint32_t r24   = fast_read32(r5_ea + 0x04u);

    const auto remove_from_list = [&]() {
        const uint32_t list_ea = r5_ea + 0x0Cu;
        const int32_t  cnt     = static_cast<int32_t>(fast_read32(list_ea + 0x40u));
        if (cnt <= 0) return;
        for (int32_t idx = 0; idx < cnt; ++idx) {
            if (fast_read32(list_ea + static_cast<uint32_t>(idx) * 4u) == r4_ea) {
                const int32_t new_cnt = cnt - 1;
                fast_write32(list_ea + 0x40u, static_cast<uint32_t>(new_cnt));
                for (int32_t k = idx; k < new_cnt; ++k) {
                    fast_write32(list_ea + static_cast<uint32_t>(k) * 4u,
                                 fast_read32(list_ea + static_cast<uint32_t>(k + 1) * 4u));
                }
                return;
            }
        }
    };

    if (r26 != 1u && r26 != 2u && r26 != 3u && (r24 & fast_read32(r4_ea + 0x04u)) == 0u) {
        remove_from_list();
        return;
    }

    const uint32_t r30        = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x60F4u);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0x1A0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0x1B0u, saved_lr);
    ctx->gpr[1] = sp0 - 0x1A0ULL;

    if (r26 == 2u) {
        ctx->gpr[3] = r5_ea;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(r5_ea), 0x10u);
        const uint32_t p = static_cast<uint32_t>(ctx->gpr[3]);
        fast_write32(sp1 + 0x100u, fast_read32(p + 0x00u));
        fast_write32(sp1 + 0x104u, fast_read32(p + 0x04u));
        fast_write32(sp1 + 0x108u, fast_read32(p + 0x08u));

        ctx->gpr[3] = r5_ea;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(r5_ea), 0x14u);
        const float f1 = static_cast<float>(ctx->fpr[1]);
        uint32_t f1_bits;
        std::memcpy(&f1_bits, &f1, 4u);
        fast_write32(sp1 + 0x10Cu, f1_bits);
    } else if (r26 == 3u) {
        ctx->gpr[3] = r5_ea;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(r5_ea), 0x18u);
        const uint32_t p0 = static_cast<uint32_t>(ctx->gpr[3]);
        fast_write32(sp1 + 0x100u, fast_read32(p0 + 0x00u));
        fast_write32(sp1 + 0x104u, fast_read32(p0 + 0x04u));
        fast_write32(sp1 + 0x108u, fast_read32(p0 + 0x08u));

        ctx->gpr[3] = r5_ea;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(r5_ea), 0x1Cu);
        const uint32_t p1 = static_cast<uint32_t>(ctx->gpr[3]);
        fast_write32(sp1 + 0x10Cu, fast_read32(p1 + 0x00u));
        fast_write32(sp1 + 0x110u, fast_read32(p1 + 0x04u));
        fast_write32(sp1 + 0x114u, fast_read32(p1 + 0x08u));

        ctx->gpr[3] = r5_ea;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(r5_ea), 0x20u);
        const uint32_t m_ea = static_cast<uint32_t>(ctx->gpr[3]) & ~0xFu;
        std::memcpy(vm_base + ((sp1 + 0x120u) & ~0xFu), vm_base + m_ea, 64u);
    } else if (r26 == 1u) {
        ctx->gpr[3] = r5_ea;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(r5_ea), 0x10u);
        const uint32_t p = static_cast<uint32_t>(ctx->gpr[3]);
        fast_write32(sp1 + 0x100u, fast_read32(p + 0x00u));
        fast_write32(sp1 + 0x104u, fast_read32(p + 0x04u));
        fast_write32(sp1 + 0x108u, fast_read32(p + 0x08u));
    }

    if ((r24 & fast_read32(r4_ea + 0x04u)) == 0u) {
        remove_from_list();
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    const uint32_t tbl_ea  = fast_read32(r30 - 0x7FE0u);
    const float    val_f13 = fast_read_f32(r4_ea + 0x20u);
    const float    thr_f0  = fast_read_f32(r30 - 0x7FF8u);
    const float    chosen  = (val_f13 > thr_f0) ? val_f13 : thr_f0;
    uint32_t chosen_bits;
    std::memcpy(&chosen_bits, &chosen, 4u);
    fast_write32(sp1 + 0x78u, chosen_bits);

    const uint32_t opd_ea = fast_read32(tbl_ea + ((r26 << 2) & 0xFFFFFFFCu));
    fast_write64(sp1 + 0x28u, caller_toc);
    ctx->gpr[3] = sp1 + 0x100u;
    ctx->gpr[4] = r4_ea + 0x10u;
    ctx->gpr[5] = sp1 + 0x78u;
    const uint32_t fn_ea = fast_read32(opd_ea + 0u);
    ctx->ctr    = fn_ea;
    ctx->gpr[2] = fast_read32(opd_ea + 4u);
    dispatch_render_task_fast(ctx, fn_ea);
    ctx->gpr[2] = caller_toc;

    const float min_thr = fast_read_f32(r30 - 0x7FF8u);
    if (ctx->fpr[1] < static_cast<double>(min_thr)) {
        remove_from_list();
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    const uint32_t list_ea = r5_ea + 0x0Cu;
    const uint32_t cnt     = fast_read32(list_ea + 0x40u);
    for (uint32_t i = 0u; i < cnt; ++i) {
        if (fast_read32(list_ea + i * 4u) == r4_ea) {
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
    }
    if (static_cast<int32_t>(fast_read32(r5_ea + 0x4Cu)) <= 0xF) {
        fast_write32(list_ea + 0x40u, cnt + 1u);
        fast_write32(list_ea + ((cnt << 2) & 0xFFFFFFFCu), r4_ea);
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* Strict whitelist x86-64 prologue relocator for fast early-out detours that
 * delegate rare slow paths back to the lifted function. Relocates position-
 * independent register/stack prologue instructions (push r64, sub rsp, mov r64)
 * plus RIP-relative 64-bit loads (mov disp32(%rip), %reg — e.g. vm_base load in
 * Clang/GCC PIC prologues) across the first >= 14 bytes; refuses safely if any
 * branch or unknown opcode appears in the patch window. */
inline bool relocate_x64_prologue(const uint8_t* src,
                                  uint8_t* dst,
                                  size_t dst_cap,
                                  size_t* out_src_len,
                                  size_t* out_dst_len)
{
    size_t s_off = 0u;
    size_t d_off = 0u;
    while (s_off < 14u) {
        const uint8_t b0 = src[s_off];
        size_t ins_len = 0u;
        if (b0 >= 0x50u && b0 <= 0x57u) {
            ins_len = 1u; /* push r64 */
        } else if (b0 == 0x41u && src[s_off + 1u] >= 0x50u && src[s_off + 1u] <= 0x57u) {
            ins_len = 2u; /* push r8..r15 */
        } else if (b0 == 0x48u && src[s_off + 1u] == 0x83u && src[s_off + 2u] == 0xECu) {
            ins_len = 4u; /* sub $imm8, %rsp */
        } else if (b0 == 0x48u && src[s_off + 1u] == 0x81u && src[s_off + 2u] == 0xECu) {
            ins_len = 7u; /* sub $imm32, %rsp */
        } else if ((b0 == 0x48u || b0 == 0x49u || b0 == 0x4Cu || b0 == 0x4Du) &&
                   src[s_off + 1u] == 0x89u && (src[s_off + 2u] & 0xC0u) == 0xC0u) {
            ins_len = 3u; /* mov r64, r64 */
        } else if ((b0 == 0x48u || b0 == 0x4Cu) && src[s_off + 1u] == 0x89u &&
                   ((src[s_off + 2u] & 0xC7u) == 0x44u || (src[s_off + 2u] & 0xC7u) == 0x84u) &&
                   src[s_off + 3u] == 0x24u) {
            /* Win64 prologue GPR spill: mov %reg, disp8/32(%rsp) */
            ins_len = ((src[s_off + 2u] & 0xC0u) == 0x40u) ? 5u : 8u;
        } else if (((b0 == 0x0Fu && (src[s_off + 1u] == 0x29u || src[s_off + 1u] == 0x11u)) ||
                    (b0 == 0x44u && src[s_off + 1u] == 0x0Fu &&
                     (src[s_off + 2u] == 0x29u || src[s_off + 2u] == 0x11u)) ||
                    (b0 == 0x66u && src[s_off + 1u] == 0x0Fu &&
                     (src[s_off + 2u] == 0x7Fu || src[s_off + 2u] == 0xD6u)) ||
                    (b0 == 0x66u && src[s_off + 1u] == 0x44u && src[s_off + 2u] == 0x0Fu &&
                     (src[s_off + 3u] == 0x7Fu || src[s_off + 3u] == 0xD6u)) ||
                    ((b0 == 0xF3u || b0 == 0xF2u) && src[s_off + 1u] == 0x0Fu && src[s_off + 2u] == 0x7Fu) ||
                    ((b0 == 0xF3u || b0 == 0xF2u) && src[s_off + 1u] == 0x44u &&
                     src[s_off + 2u] == 0x0Fu && src[s_off + 3u] == 0x7Fu))) {
            /* Win64 legacy SSE/SSE2 callee-saved XMM6..XMM15 spill:
             * movaps/movups/movdqa/movdqu %xmmN, disp8/32(%rsp) */
            const size_t modrm_idx =
                (b0 == 0x0Fu) ? 2u :
                ((b0 == 0x44u || (b0 == 0x66u && src[s_off + 1u] == 0x0Fu) ||
                  ((b0 == 0xF3u || b0 == 0xF2u) && src[s_off + 1u] == 0x0Fu)) ? 3u : 4u);
            const uint8_t modrm = src[s_off + modrm_idx];
            if (((modrm & 0xC7u) != 0x44u && (modrm & 0xC7u) != 0x84u) ||
                src[s_off + modrm_idx + 1u] != 0x24u) {
                return false;
            }
            ins_len = modrm_idx + 2u + (((modrm & 0xC0u) == 0x40u) ? 1u : 4u);
        } else if (b0 == 0xC5u && (src[s_off + 1u] & 0x04u) == 0u &&
                   (((src[s_off + 1u] & 0x03u) == 0x00u &&
                     (src[s_off + 2u] == 0x29u || src[s_off + 2u] == 0x11u)) ||
                    ((src[s_off + 1u] & 0x03u) == 0x01u && src[s_off + 2u] == 0x7Fu) ||
                    ((src[s_off + 1u] & 0x03u) == 0x02u && src[s_off + 2u] == 0x7Fu))) {
            /* Win64 2-byte VEX (0xC5, L=0 128-bit) callee-saved XMM6..XMM15 spill:
             * vmovaps/vmovups/vmovdqa/vmovdqu %xmmN, disp8/32(%rsp) */
            const uint8_t modrm = src[s_off + 3u];
            if (((modrm & 0xC7u) != 0x44u && (modrm & 0xC7u) != 0x84u) ||
                src[s_off + 4u] != 0x24u) {
                return false;
            }
            ins_len = 5u + (((modrm & 0xC0u) == 0x40u) ? 1u : 4u);
        } else if ((b0 == 0x48u || b0 == 0x4Cu) &&
                   src[s_off + 1u] == 0x8Bu && (src[s_off + 2u] & 0xC7u) == 0x05u) {
            /* mov disp32(%rip), %reg -> movabs $abs_ea, %rax ; mov (%rax), %reg
             * (%rax is caller-saved volatile and never carries an entry argument
             * on SysV x86-64 or Win64). */
            int32_t disp = 0;
            std::memcpy(&disp, src + s_off + 3u, 4u);
            const uint64_t abs_ea = static_cast<uint64_t>(
                reinterpret_cast<uintptr_t>(src + s_off + 7u) + static_cast<intptr_t>(disp));
            const uint8_t reg3  = static_cast<uint8_t>((src[s_off + 2u] >> 3) & 7u);
            const bool    rex_r = (b0 == 0x4Cu);
            if (!rex_r && reg3 == 0u) {
                if (d_off + 10u > dst_cap) return false;
                if (dst) {
                    dst[d_off + 0u] = 0x48u;
                    dst[d_off + 1u] = 0xA1u; /* movabs (moffs64), %rax */
                    std::memcpy(dst + d_off + 2u, &abs_ea, 8u);
                }
                d_off += 10u;
            } else {
                if (d_off + 13u > dst_cap) return false;
                if (dst) {
                    dst[d_off + 0u]  = 0x48u;
                    dst[d_off + 1u]  = 0xB8u; /* movabs $imm64, %rax */
                    std::memcpy(dst + d_off + 2u, &abs_ea, 8u);
                    dst[d_off + 10u] = rex_r ? 0x4Cu : 0x48u;
                    dst[d_off + 11u] = 0x8Bu;
                    dst[d_off + 12u] = static_cast<uint8_t>(reg3 << 3); /* mov (%rax), %reg */
                }
                d_off += 13u;
            }
            s_off += 7u;
            continue;
        } else {
            return false;
        }
        if (d_off + ins_len > dst_cap) return false;
        if (dst) std::memcpy(dst + d_off, src + s_off, ins_len);
        s_off += ins_len;
        d_off += ins_len;
    }
    if (s_off > 32u || d_off + 14u > dst_cap) return false;
    *out_src_len = s_off;
    *out_dst_len = d_off;
    return true;
}

inline bool patch_x64_entry_with_orig(void (*target_fn)(ppu_context*),
                                      void (*replacement_fn)(ppu_context*),
                                      void (**out_orig)(ppu_context*))
{
#if defined(__x86_64__) || defined(_M_X64)
    if (!target_fn || !replacement_fn || !out_orig || target_fn == replacement_fn)
        return false;
    const auto* src = reinterpret_cast<const uint8_t*>(target_fn);
    constexpr size_t kPageBytes = 4096u;
    constexpr size_t kSlotBytes = 64u;
    size_t plen = 0u, dlen = 0u;
    if (!relocate_x64_prologue(src, nullptr, kSlotBytes, &plen, &dlen) || plen < 14u)
        return false;

    static uint8_t* s_tramp_page = nullptr;
    static size_t   s_tramp_used = 0u;
    if (!s_tramp_page) {
#  if defined(_WIN32)
        s_tramp_page = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, kPageBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#  else
        void* mp = mmap(nullptr, kPageBytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mp != MAP_FAILED) s_tramp_page = static_cast<uint8_t*>(mp);
#  endif
        if (!s_tramp_page) return false;
    }
    if (s_tramp_used + kSlotBytes > kPageBytes)
        return false;

#  if defined(_WIN32)
    DWORD old_prot = 0;
    if (!VirtualProtect(s_tramp_page, kPageBytes, PAGE_EXECUTE_READWRITE, &old_prot))
        return false;
#  else
    if (mprotect(s_tramp_page, kPageBytes, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;
#  endif

    uint8_t* slot = s_tramp_page + s_tramp_used;
    if (!relocate_x64_prologue(src, slot, kSlotBytes, &plen, &dlen))
        return false;
    uint8_t jmp[14];
    jmp[0] = 0xFFu;
    jmp[1] = 0x25u;
    jmp[2] = 0x00u;
    jmp[3] = 0x00u;
    jmp[4] = 0x00u;
    jmp[5] = 0x00u;
    const uint64_t resume_addr = reinterpret_cast<uint64_t>(src + plen);
    std::memcpy(jmp + 6, &resume_addr, 8u);
    std::memcpy(slot + dlen, jmp, sizeof(jmp));

#  if defined(_WIN32)
    DWORD dummy = 0;
    (void)VirtualProtect(s_tramp_page, kPageBytes, PAGE_EXECUTE_READ, &dummy);
    FlushInstructionCache(GetCurrentProcess(), slot, kSlotBytes);
#  else
    (void)mprotect(s_tramp_page, kPageBytes, PROT_READ | PROT_EXEC);
    __builtin___clear_cache(reinterpret_cast<char*>(slot), reinterpret_cast<char*>(slot + kSlotBytes));
#  endif

    auto* tramp_fn = reinterpret_cast<void (*)(ppu_context*)>(slot);
    if (!patch_x64_entry(target_fn, replacement_fn))
        return false;
    s_tramp_used += kSlotBytes;
    *out_orig = tramp_fn;
    return true;
#else
    (void)target_fn;
    (void)replacement_fn;
    (void)out_orig;
    return false;
#endif
}

/* 0x010CB890: Mesh bone-palette & inverse-bind-pose transform builder (0.17% CPU on DrawThread).
 * Eliminates 24 AltiVec VR save/restore memcpys + 18 GPR spills on every call (including
 * rigid/static Night City meshes where mode==0 runs zero AltiVec ops), and eliminates
 * 34 dead 16-byte guest stack spills (544 B) per skinned bone in modes 1 & 2. */
inline void acv_fast_func_010CB890(ppu_context* ctx)
{
    const uint32_t node_ea    = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t pass_ea    = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t dctx_ea    = static_cast<uint32_t>(ctx->gpr[5]);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xBE0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xBF0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xBE0ULL;

    const uint32_t r8      = fast_read32(node_ea + 0x08u);
    const uint32_t r30     = fast_read32(static_cast<uint32_t>(caller_toc) - 0x5F94u);
    const uint8_t  mode    = fast_read8(r8);
    const uint32_t mat_buf = sp1 + 0x520u;
    const uint32_t idx_buf = sp1 + 0x4B0u;
    fast_write64(sp1 + 0xA70u, mat_buf);

    uint32_t bone_cnt = 0u;
    if (mode == 0u) {
        const uint32_t n = fast_read32(r8 + 0x14u);
        if (n == 0u) {
            fast_write32(idx_buf, fast_read32(r8 + 0x10u));
            bone_cnt = 1u;
        } else {
            for (;;) {
                const uint32_t arr_ea = fast_read32(r8 + 0x1Cu);
                const uint32_t bidx   = fast_read32(arr_ea + ((bone_cnt << 2) & 0xFFFFFFFCu));
                if (bidx > 0xFFFEu) break;
                fast_write32(idx_buf + ((bone_cnt << 2) & 0xFFFFFFFCu), bidx);
                ++bone_cnt;
                if (!(fast_read32(r8 + 0x14u) > bone_cnt)) break;
            }
        }
        ctx->gpr[3] = dctx_ea;
        ctx->gpr[4] = mat_buf;
        ctx->gpr[5] = idx_buf;
        ctx->gpr[6] = bone_cnt;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(dctx_ea), 0x0Cu);
    } else if (mode == 1u || mode == 2u) {
        const int32_t n_s = static_cast<int32_t>(fast_read32(r8 + 0x14u));
        if (n_s != 0) {
            for (;;) {
                const uint32_t arr_ea = fast_read32(r8 + 0x1Cu);
                const uint32_t bidx   = fast_read32(arr_ea + ((bone_cnt << 2) & 0xFFFFFFFCu));
                if (static_cast<int32_t>(bidx) > 0xFFFE) break;
                fast_write32(idx_buf + ((bone_cnt << 2) & 0xFFFFFFFCu), bidx);
                ++bone_cnt;
                if (!(fast_read32(r8 + 0x14u) > bone_cnt)) break;
            }
        }
        ctx->gpr[3] = dctx_ea;
        ctx->gpr[4] = mat_buf;
        ctx->gpr[5] = idx_buf;
        ctx->gpr[6] = bone_cnt;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(dctx_ea), 0x0Cu);

        if (static_cast<int32_t>(bone_cnt) > 0) {
            const uint32_t v21_ea = fast_read32(r30 - 0x7FE8u) & ~0xFu;
#ifdef ACV_PERF_SSE41
            const __m128i bswap = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
            const __m128  neg0  = _mm_set1_ps(-0.0f);
            const __m128  v21   = _mm_castsi128_ps(_mm_shuffle_epi8(
                _mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + v21_ea)), bswap));
            for (uint32_t bi = 0u; bi < bone_cnt; ++bi) {
                const uint32_t b_ea   = (mat_buf + bi * 0x30u) & ~0xFu;
                const uint32_t bidx   = fast_read32(idx_buf + bi * 4u);
                const uint32_t r10_ea = fast_read32(node_ea + 0x04u);
                const uint32_t ibp_ea = (fast_read32(r10_ea + 0x30u) + ((bidx << 6) & 0xFFFFFFC0u)) & ~0xFu;

                const __m128 w0 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + b_ea + 0x00u)), bswap));
                const __m128 w1 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + b_ea + 0x10u)), bswap));
                const __m128 w2 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + b_ea + 0x20u)), bswap));

                const __m128 c0 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + ibp_ea + 0x00u)), bswap));
                const __m128 c1 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + ibp_ea + 0x10u)), bswap));
                const __m128 c2 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + ibp_ea + 0x20u)), bswap));
                const __m128 c3 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(vm_base + ibp_ea + 0x30u)), bswap));

                const __m128 t0 = _mm_unpacklo_ps(c0, c2);
                const __m128 t1 = _mm_unpacklo_ps(c1, c3);
                const __m128 t2 = _mm_unpackhi_ps(c0, c2);
                const __m128 t3 = _mm_unpackhi_ps(c1, c3);
                const __m128 v10 = _mm_unpacklo_ps(t0, t1);
                const __m128 v13 = _mm_unpackhi_ps(t0, t1);
                const __m128 v6  = _mm_unpacklo_ps(t2, t3);

                auto xform_row = [&](__m128 w) -> __m128 {
                    __m128 acc = _mm_add_ps(_mm_mul_ps(v10, _mm_shuffle_ps(w, w, _MM_SHUFFLE(0, 0, 0, 0))), neg0);
                    acc = _mm_add_ps(_mm_mul_ps(v13, _mm_shuffle_ps(w, w, _MM_SHUFFLE(1, 1, 1, 1))), acc);
                    acc = _mm_add_ps(_mm_mul_ps(v6,  _mm_shuffle_ps(w, w, _MM_SHUFFLE(2, 2, 2, 2))), acc);
                    acc = _mm_add_ps(_mm_mul_ps(v21, _mm_shuffle_ps(w, w, _MM_SHUFFLE(3, 3, 3, 3))), acc);
                    return acc;
                };

                _mm_storeu_si128(reinterpret_cast<__m128i*>(vm_base + b_ea + 0x00u), _mm_shuffle_epi8(_mm_castps_si128(xform_row(w0)), bswap));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(vm_base + b_ea + 0x10u), _mm_shuffle_epi8(_mm_castps_si128(xform_row(w1)), bswap));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(vm_base + b_ea + 0x20u), _mm_shuffle_epi8(_mm_castps_si128(xform_row(w2)), bswap));
            }
#else
            float v21[4];
            particle_sort_fix::psf_vldf4(vm_base + v21_ea, v21);
            for (uint32_t bi = 0u; bi < bone_cnt; ++bi) {
                const uint32_t b_ea   = (mat_buf + bi * 0x30u) & ~0xFu;
                const uint32_t bidx   = fast_read32(idx_buf + bi * 4u);
                const uint32_t r10_ea = fast_read32(node_ea + 0x04u);
                const uint32_t ibp_ea = (fast_read32(r10_ea + 0x30u) + ((bidx << 6) & 0xFFFFFFC0u)) & ~0xFu;
                float w[3][4], c[4][4];
                for (int r = 0; r < 3; ++r) particle_sort_fix::psf_vldf4(vm_base + b_ea + r * 16u, w[r]);
                for (int k = 0; k < 4; ++k) particle_sort_fix::psf_vldf4(vm_base + ibp_ea + k * 16u, c[k]);
                for (int r = 0; r < 3; ++r) {
                    float out[4];
                    for (int j = 0; j < 4; ++j) {
                        float acc = (c[j][0] * w[r][0]) + (-0.0f);
                        acc = (c[j][1] * w[r][1]) + acc;
                        acc = (c[j][2] * w[r][2]) + acc;
                        acc = (v21[j]  * w[r][3]) + acc;
                        out[j] = acc;
                    }
                    particle_sort_fix::psf_vstf4(vm_base + b_ea + r * 16u, out);
                }
            }
#endif
        }
    }

    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = mat_buf;
    ctx->gpr[5] = static_cast<int64_t>(static_cast<int32_t>(bone_cnt));
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(pass_ea), 0x6Cu);

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x00287AC0: Pure leaf QuatScalePos -> Matrix3x4 builder (0.17% CPU on MainThread).
 * Caches the 13 constant TOC vectors once per thread and runs without allocating a
 * 464B guest stack frame or emitting 7 dead 16B guest stack spills per call. */
ACV_FORCE_INLINE void acv_vperm_raw(uint8_t dst[16], const uint8_t a[16], const uint8_t b[16], const uint8_t m[16])
{
#ifdef ACV_PERF_SSE41
    const __m128i vm  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(m));
    const __m128i idx = _mm_and_si128(vm, _mm_set1_epi8(0x0F));
    const __m128i va  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a));
    const __m128i vb  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst),
                     _mm_blendv_epi8(_mm_shuffle_epi8(va, idx),
                                     _mm_shuffle_epi8(vb, idx),
                                     _mm_slli_epi16(vm, 3)));
#else
    uint8_t tmp[16];
    for (int i = 0; i < 16; ++i) {
        const uint8_t k = m[i] & 0x1Fu;
        tmp[i] = (k < 16u) ? a[k] : b[k & 0x0Fu];
    }
    std::memcpy(dst, tmp, 16u);
#endif
}

inline void acv_fast_func_00287AC0(ppu_context* ctx)
{
    struct TocConsts287AC0 {
        uint32_t r30_key;
        alignas(16) uint8_t m70[16], m6c[16], m68[16], m64[16], m60[16];
        alignas(16) uint8_t m5c[16], m58[16], m54[16], m50[16], m4c[16];
        alignas(16) uint8_t c48[16], cf4[16], c44[16];
    };
    static thread_local TocConsts287AC0 tc{};

    const uint32_t dst_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t src_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t r30    = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x7BA8u);
    if (__builtin_expect(tc.r30_key != r30 || r30 == 0u, 0)) {
        tc.r30_key = r30;
        auto ld16 = [&](int32_t off, uint8_t out[16]) {
            const uint32_t p = fast_read32(static_cast<uint32_t>(static_cast<int32_t>(r30) + off)) & ~0xFu;
            std::memcpy(out, vm_base + p, 16u);
        };
        ld16(-0x7F70, tc.m70); ld16(-0x7F6C, tc.m6c); ld16(-0x7F68, tc.m68);
        ld16(-0x7F64, tc.m64); ld16(-0x7F60, tc.m60); ld16(-0x7F5C, tc.m5c);
        ld16(-0x7F58, tc.m58); ld16(-0x7F54, tc.m54); ld16(-0x7F50, tc.m50);
        ld16(-0x7F4C, tc.m4c); ld16(-0x7F48, tc.c48); ld16(-0x7FF4, tc.cf4);
        ld16(-0x7F44, tc.c44);
    }

    alignas(16) uint8_t b_v0[16], b_v1[16], b_v7[16], b_v8[16], b_v11[16], b_v12[16], b_v13[16];
    float f_v0[4], f_v1[4], f_v5[4], f_v6[4], f_v7[4], f_v8[4], f_v9[4], f_v11[4], f_v12[4], f_v13[4];

    std::memcpy(b_v1, vm_base + ((src_ea + 0x10u) & ~0xFu), 16u);
    particle_sort_fix::psf_vldf4(b_v1, f_v1);
    for (int i = 0; i < 4; ++i) {
        f_v0[i] = f_v1[i] + f_v1[i];
        f_v9[i] = f_v1[3];
    }
    acv_vperm_raw(b_v12, b_v1, b_v1, tc.m70);
    for (int i = 0; i < 4; ++i) f_v1[i] = (f_v1[i] * f_v0[i]) + (-0.0f);
    particle_sort_fix::psf_vstf4(b_v0, f_v0);
    acv_vperm_raw(b_v11, b_v0, b_v0, tc.m68);
    acv_vperm_raw(b_v0,  b_v0, b_v0, tc.m6c);

    particle_sort_fix::psf_vldf4(b_v11, f_v11);
    particle_sort_fix::psf_vldf4(b_v12, f_v12);
    particle_sort_fix::psf_vldf4(b_v0,  f_v0);
    for (int i = 0; i < 4; ++i) {
        f_v9[i]  = (f_v9[i]  * f_v11[i]) + (-0.0f);
        f_v12[i] = (f_v12[i] * f_v0[i])  + (-0.0f);
    }

    particle_sort_fix::psf_vstf4(b_v1, f_v1);
    acv_vperm_raw(b_v8, b_v1, tc.c48, tc.m64);
    acv_vperm_raw(b_v1, b_v1, tc.c48, tc.m60);

    float f_scale[4];
    particle_sort_fix::psf_vldf4(vm_base + ((src_ea + 0x20u) & ~0xFu), f_scale);
    particle_sort_fix::psf_vldf4(tc.c48, f_v13);
    particle_sort_fix::psf_vldf4(b_v8,   f_v8);
    particle_sort_fix::psf_vldf4(b_v1,   f_v1);
    for (int i = 0; i < 4; ++i) {
        f_v13[i] = (f_v13[i] - f_v8[i]) - f_v1[i];
        f_v7[i]  = f_v12[i] - f_v9[i];
        f_v12[i] = f_v12[i] + f_v9[i];
    }

    particle_sort_fix::psf_vstf4(b_v7,  f_v7);
    particle_sort_fix::psf_vstf4(b_v12, f_v12);
    particle_sort_fix::psf_vstf4(b_v13, f_v13);
    acv_vperm_raw(b_v0,  b_v12, b_v7, tc.m58);
    acv_vperm_raw(b_v12, b_v12, b_v7, tc.m5c);
    acv_vperm_raw(b_v0,  b_v13, b_v0, tc.m4c);
    acv_vperm_raw(b_v11, b_v13, b_v12, tc.m50);
    acv_vperm_raw(b_v13, b_v13, b_v12, tc.m54);

    particle_sort_fix::psf_vldf4(b_v0,  f_v0);
    particle_sort_fix::psf_vldf4(b_v11, f_v11);
    particle_sort_fix::psf_vldf4(b_v13, f_v13);
    for (int i = 0; i < 4; ++i) {
        f_v8[i] = (f_v0[i]  * f_scale[2]) + (-0.0f);
        f_v9[i] = (f_v11[i] * f_scale[1]) + (-0.0f);
        f_v5[i] = (f_v13[i] * f_scale[0]) + (-0.0f);
    }

    const uint8_t* pos_be = vm_base + (src_ea & ~0xFu);
    for (int i = 0; i < 16; ++i) b_v1[i] = static_cast<uint8_t>(pos_be[i] & tc.c44[i]);
    particle_sort_fix::psf_vldf4(b_v1,   f_v1);
    particle_sort_fix::psf_vldf4(tc.cf4, f_v6);
    for (int i = 0; i < 4; ++i) f_v6[i] = f_v6[i] + f_v1[i];

    fast_vstf4_guest(dst_ea & ~0xFu,          f_v5);
    fast_vstf4_guest((dst_ea + 0x10u) & ~0xFu, f_v9);
    fast_vstf4_guest((dst_ea + 0x20u) & ~0xFu, f_v8);
    fast_vstf4_guest((dst_ea + 0x30u) & ~0xFu, f_v6);

    particle_sort_fix::psf_vstf4(&ctx->vr[1], f_v1);
    particle_sort_fix::psf_vstf4(&ctx->vr[5], f_v5);
    particle_sort_fix::psf_vstf4(&ctx->vr[6], f_v6);
    particle_sort_fix::psf_vstf4(&ctx->vr[8], f_v8);
    particle_sort_fix::psf_vstf4(&ctx->vr[9], f_v9);
    ctx->gpr[3] = dst_ea;
}

/* 0x00D849A8: Entity cached world-AABB fetch (0.19% CPU on MainThread).
 * Zero-frame copy when [r4+0x10]==0; full recompute + cache update via 0x00D83BF8 when dirty. */
inline void acv_fast_func_00D849A8(ppu_context* ctx)
{
    const uint32_t dst_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t src_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t r30    = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x66DCu);

    auto f32_bits = [](float f) -> uint32_t {
        uint32_t u;
        std::memcpy(&u, &f, 4u);
        return u;
    };

    if (__builtin_expect(fast_read32(src_ea + 0x10u) != 0u, 0)) {
        const uint64_t saved_lr = ctx->lr;
        const uint64_t sp0      = ctx->gpr[1];
        const uint32_t sp1      = static_cast<uint32_t>(sp0 - 0xB0ULL);
        fast_write64(sp1, sp0);
        fast_write64(sp1 + 0xC0u, saved_lr);
        ctx->gpr[1] = sp0 - 0xB0ULL;
        ctx->gpr[3] = sp1 + 0x70u;
        ctx->gpr[4] = src_ea;
        ctx->lr     = 0x00D84A54u;
        s_acv_00D83BF8(ctx);
        drain_trampoline(ctx);

        const uint32_t w_bits = f32_bits(fast_read_f32(r30 - 0x7FF8u));
        fast_write32(src_ea + 0x14u, f32_bits(fast_read_f32(sp1 + 0x70u)));
        fast_write32(src_ea + 0x1Cu, f32_bits(fast_read_f32(sp1 + 0x78u)));
        fast_write32(src_ea + 0x18u, f32_bits(fast_read_f32(sp1 + 0x74u)));
        fast_write32(src_ea + 0x24u, f32_bits(fast_read_f32(sp1 + 0x80u)));
        fast_write32(src_ea + 0x20u, w_bits);
        fast_write32(src_ea + 0x28u, f32_bits(fast_read_f32(sp1 + 0x84u)));
        fast_write32(src_ea + 0x2Cu, f32_bits(fast_read_f32(sp1 + 0x88u)));
        fast_write32(src_ea + 0x30u, w_bits);
        fast_write32(src_ea + 0x10u, 0u);

        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
    }

    const uint32_t w_bits = f32_bits(fast_read_f32(r30 - 0x7FF8u));
    const uint32_t mn_z   = f32_bits(fast_read_f32(src_ea + 0x1Cu));
    const uint32_t mn_y   = f32_bits(fast_read_f32(src_ea + 0x18u));
    const uint32_t mn_x   = f32_bits(fast_read_f32(src_ea + 0x14u));
    fast_write32(dst_ea + 0x00u, mn_x);
    fast_write32(dst_ea + 0x04u, mn_y);
    fast_write32(dst_ea + 0x08u, mn_z);
    const uint32_t mx_x   = f32_bits(fast_read_f32(src_ea + 0x24u));
    fast_write32(dst_ea + 0x10u, mx_x);
    const uint32_t mx_z   = f32_bits(fast_read_f32(src_ea + 0x2Cu));
    const uint32_t mx_y   = f32_bits(fast_read_f32(src_ea + 0x28u));
    fast_write32(dst_ea + 0x0Cu, w_bits);
    fast_write32(dst_ea + 0x14u, mx_y);
    fast_write32(dst_ea + 0x18u, mx_z);
    fast_write32(dst_ea + 0x1Cu, w_bits);
    ctx->gpr[3] = dst_ea;
}

/* 0x00D804B8: Pure leaf 4-tier LOD distance selector (0.12% CPU on MainThread).
 * Instant zero-frame early-out when LOD0 threshold == 0.0f; zero-spill math otherwise. */
inline void acv_fast_func_00D804B8(ppu_context* ctx)
{
    const uint32_t r12   = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t out4  = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t r5_ea = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t r6_ea = static_cast<uint32_t>(ctx->gpr[6]);
    const uint32_t r31   = (static_cast<uint32_t>(ctx->gpr[7]) << 2) & 0xFFFFFFFCu;
    const uint32_t r30   = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x66E0u);
    const float    f5    = fast_read_f32(r30 - 0x8000u);
    const float    f6    = fast_read_f32(r12 + static_cast<uint32_t>(static_cast<int32_t>(r31 + 0x120u)) + 4u);

    if (__builtin_expect(f6 == f5, 1)) {
        fast_write32(out4, 0u);
        ctx->gpr[3] = 1ULL;
        return;
    }

    const uint32_t p_ea   = r12 + 0x174u;
    const uint32_t v12_ea = fast_read32(r30 - 0x7FA0u) & ~0xFu;
    const uint32_t v11_ea = fast_read32(r30 - 0x7F9Cu) & ~0xFu;
    uint8_t u_be[16], sel_be[16];
    const uint8_t* lo16 = vm_base + (p_ea & ~0xFu);
    const uint8_t* hi16 = vm_base + ((p_ea + 0xBu) & ~0xFu);
    const uint32_t sh   = p_ea & 0xFu;
    for (uint32_t i = 0u; i < 16u; ++i) {
        const uint32_t k = sh + i;
        u_be[i]   = (k < 16u) ? lo16[k] : hi16[k & 0xFu];
        const uint8_t m = vm_base[v11_ea + i];
        sel_be[i] = static_cast<uint8_t>((vm_base[v12_ea + i] & ~m) | (u_be[i] & m));
    }

    float sel[4], m[4][4], t1[4], t13[4], t12[4], t11[4], p[4];
    particle_sort_fix::psf_vldf4(sel_be, sel);
    for (int r = 0; r < 4; ++r) {
        particle_sort_fix::psf_vldf4(vm_base + ((r6_ea + static_cast<uint32_t>(r) * 0x10u) & ~0xFu), m[r]);
    }
    for (int j = 0; j < 4; ++j) {
        t1[j]  = (sel[0] * m[0][j]) + (-0.0f);
        t13[j] = (sel[1] * m[1][j]) + (-0.0f);
        t12[j] = (sel[2] * m[2][j]) + t1[j];
        t11[j] = (sel[3] * m[3][j]) + t13[j];
        p[j]   = t12[j] + t11[j];
    }

    std::memcpy(&ctx->vr[1], u_be, 16u);
    particle_sort_fix::psf_vstf4(&ctx->vr[11], t11);
    particle_sort_fix::psf_vstf4(&ctx->vr[12], p);
    particle_sort_fix::psf_vstf4(&ctx->vr[13], t13);

    const uint32_t r11  = r5_ea + 0x400u;
    const float    f12  = p[1] * fast_read_f32(r11 + 0x18u);
    const float    f13  = static_cast<float>(static_cast<double>(p[0]) * static_cast<double>(fast_read_f32(r11 + 0x08u)) + static_cast<double>(f12));
    const float    f0a  = static_cast<float>(static_cast<double>(p[2]) * static_cast<double>(fast_read_f32(r11 + 0x28u)) + static_cast<double>(f13));
    const float    f0b  = f0a + fast_read_f32(r11 + 0x38u);
    const float    dist = static_cast<float>(static_cast<double>(f0b) * static_cast<double>(fast_read_f32(r11 + 0x1D4u)) + static_cast<double>(fast_read_f32(r11 + 0x1D8u)));

    if (f6 >= dist) {
        fast_write32(out4, 0u);
        ctx->gpr[3] = 1ULL;
        return;
    }
    const float th1 = fast_read_f32(r12 + static_cast<uint32_t>(static_cast<int32_t>(r31 + 0x130u)) + 4u);
    if (th1 == f5 || dist <= th1) {
        fast_write32(out4, 1u);
        ctx->gpr[3] = 1ULL;
        return;
    }
    const float th2 = fast_read_f32(r12 + static_cast<uint32_t>(static_cast<int32_t>(r31 + 0x140u)) + 4u);
    if (th2 == f5 || dist <= th2) {
        fast_write32(out4, 2u);
        ctx->gpr[3] = 1ULL;
        return;
    }
    const float th3 = fast_read_f32(r12 + static_cast<uint32_t>(static_cast<int32_t>(r31 + 0x150u)) + 4u);
    if (th3 == f5 || dist <= th3) {
        fast_write32(out4, 3u);
        ctx->gpr[3] = 1ULL;
        return;
    }
    fast_write32(out4, 3u);
    ctx->gpr[3] = 0ULL;
}

/* 0x00DA6C18: Pass material/shader binder (0.16% CPU on DrawThread, twin of ACVD 0x01124544).
 * Skips 15-GPR stack spill when [r3+4] == r4 (same material already bound). */
inline void acv_fast_func_00DA6C18(ppu_context* ctx)
{
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t mat_ea  = static_cast<uint32_t>(ctx->gpr[4]);
    if (__builtin_expect(fast_read32(pass_ea + 0x04u) == mat_ea, 1)) {
        const uint64_t saved_lr = ctx->lr;
        const uint64_t sp0      = ctx->gpr[1];
        const uint32_t sp1      = static_cast<uint32_t>(sp0 - 0x100ULL);
        fast_write64(sp1, sp0);
        fast_write64(sp1 + 0x110u, saved_lr);
        ctx->gpr[1] = sp0 - 0x100ULL;
        ctx->gpr[3] = fast_read32(pass_ea + 0x2Cu);
        ctx->gpr[4] = fast_read32(pass_ea + 0x0Cu);
        ctx->lr     = 0x00DA6C84u;
        s_acv_006D27B8(ctx);
        drain_trampoline(ctx);
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        ctx->gpr[3] = 1ULL;
        return;
    }
    s_orig_00DA6C18(ctx);
}

/* 0x00D383AC: MainThread 1024-bit render-layer filter (0.15% CPU on MainThread).
 * Instant zero-frame early-out when 128B layer masks are disjoint or [[r3+0x5C]] == 0. */
inline void acv_fast_func_00D383AC(ppu_context* ctx)
{
    const uint32_t obj_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t mask_a = fast_read32(obj_ea + 0xF8u);
    const uint32_t mask_b = obj_ea + 0x78u;
    bool hit = false;
    if (__builtin_expect(mask_a - 0x10000u < g_vm_inl_rd_lim &&
                         (mask_a + 0x80u) - 0x10000u < g_vm_inl_rd_lim &&
                         mask_b - 0x10000u < g_vm_inl_rd_lim &&
                         (mask_b + 0x80u) - 0x10000u < g_vm_inl_rd_lim, 1)) {
        const uint8_t* pa = vm_base + mask_a;
        const uint8_t* pb = vm_base + mask_b;
        for (unsigned k = 0; k < 16u; ++k) {
            uint64_t a, b;
            std::memcpy(&a, pa + k * 8u, 8u);
            std::memcpy(&b, pb + k * 8u, 8u);
            if ((a & b) != 0ULL) {
                hit = true;
                break;
            }
        }
    } else {
        for (unsigned k = 0; k < 16u; ++k) {
            if ((fast_read64(mask_a + k * 8u) & fast_read64(mask_b + k * 8u)) != 0ULL) {
                hit = true;
                break;
            }
        }
    }
    if (!hit || fast_read32(fast_read32(obj_ea + 0x5Cu)) == 0u) {
        return;
    }
    s_orig_00D383AC(ctx);
}

/* 0x009FDFC8: Recursive BVH/octree cull walker (0.15% CPU on MainThread).
 * Instant zero-frame early-out on null child (*r5 == 0) or empty leaf under mode 2. */
inline void acv_fast_func_009FDFC8(ppu_context* ctx)
{
    const uint32_t ptr_ea  = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t node_ea = fast_read32(ptr_ea);
    if (node_ea == 0u) {
        return;
    }
    if (static_cast<int32_t>(ctx->gpr[6]) == 2 &&
        fast_read32(node_ea + 0x34u) == 0u &&
        fast_read32(node_ea + 0x0Cu) == 0u &&
        fast_read32(node_ea + 0x2Cu) == 0u) {
        return;
    }
    s_orig_009FDFC8(ctx);
}

/* ============================================================================
 * Armored Core: Verdict Day (BLUS31194 v01.02) DrawThread & MainThread detours
 * ============================================================================ */

inline void acvd_fast_func_012CA184(ppu_context* ctx)
{
    const int32_t usec = static_cast<int32_t>(ctx->gpr[3]);
    if (__builtin_expect(usec > 0, 1)) {
        static thread_local uint64_t t_last_sig = 0ULL;
        static thread_local uint32_t t_spins    = 0u;
        if (usec == 0x1E) {
            const uint64_t sig = ctx->lr ^ ctx->gpr[1] ^
                                 (ctx->gpr[28] << 1) ^ (ctx->gpr[29] << 2) ^ (ctx->gpr[31] << 3);
            if (sig != t_last_sig) {
                t_last_sig = sig;
                t_spins    = 0u;
            }
            if (t_spins < 96u) {
                ++t_spins;
#if defined(__x86_64__) || defined(_M_X64)
                for (int k = 0; k < 32; ++k) _mm_pause();
#endif
                ctx->gpr[3] = 0ULL;
                return;
            }
            t_spins      = 0u;
            ctx->gpr[3]  = 1ULL;
            ctx->gpr[11] = 0x8DULL;
            lv2_syscall(ctx);
            return;
        }
        t_last_sig   = 0ULL;
        t_spins      = 0u;
        ctx->gpr[3]  = static_cast<uint64_t>(static_cast<int64_t>(usec));
        ctx->gpr[11] = 0x8DULL;
        lv2_syscall(ctx);
        return;
    }
    ctx->gpr[11] = 0x8DULL;
    ctx->gpr[3]  = static_cast<uint64_t>(static_cast<int64_t>(usec));
}

inline void call_acvd_usleep_30(ppu_context* ctx)
{
    const uint64_t saved_r3 = ctx->gpr[3];
    const uint64_t saved_lr = ctx->lr;
    ctx->gpr[3] = 0x1Eu;
    ctx->lr     = 0x01123ED0u;
    if (s_acvd_sleep_012CA184) {
        s_acvd_sleep_012CA184(ctx);
        drain_trampoline(ctx);
    } else {
        acvd_fast_func_012CA184(ctx);
    }
    ctx->lr     = saved_lr;
    ctx->gpr[3] = saved_r3;
}

inline uint32_t hg_alloc_ring_0x20_acvd(ppu_context* ctx, uint32_t r28)
{
    uint32_t put          = fast_read32(r28 + 0x80u);
    const uint32_t end_ea = fast_read32(r28 + 0x14u);
    uint32_t next_put     = put + 0x20u;
    if (!(end_ea > next_put)) {
        for (;;) {
            const uint32_t get_ea   = fast_read32(r28 + 0x00u);
            const uint32_t start_ea = fast_read32(r28 + 0x10u);
            if (!(put < get_ea) && static_cast<int32_t>(start_ea) != static_cast<int32_t>(get_ea)) {
                break;
            }
            call_acvd_usleep_30(ctx);
        }
        fast_write32(put, 1u);
        put = fast_read32(r28 + 0x10u);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        next_put = put + 0x20u;
        fast_write32(r28 + 0x80u, put);
    }
    const int32_t mid_put = static_cast<int32_t>(put + 0x10u);
    const int32_t end_put = static_cast<int32_t>(next_put);
    for (;;) {
        const int32_t get_s = static_cast<int32_t>(fast_read32(r28 + 0x00u));
        if (get_s != mid_put && end_put != get_s) {
            break;
        }
        call_acvd_usleep_30(ctx);
    }
    return put;
}

/* 0x01123DF4: ACVD #1 DrawThread function — HighGraphics 32-byte 0x0C texture/sampler emitter. */
inline void acvd_fast_func_01123DF4(ppu_context* ctx)
{
    const uint32_t obj_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t slot   = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t tex_ea = static_cast<uint32_t>(ctx->gpr[5]);
    const uint64_t arg6   = ctx->gpr[6];

    const uint32_t r20      = (slot << 2) & 0xFFFFFFFCu;
    const uint32_t local_ea = obj_ea + static_cast<uint32_t>(static_cast<int32_t>(r20 + 0x80u));
    if (__builtin_expect(fast_read32(local_ea) == tex_ea, 1)) {
        return;
    }

    const uint32_t r8    = fast_read32(obj_ea + 0x38u);
    const uint32_t r23   = (slot << 3) & 0xFFFFFFF8u;
    const uint32_t r10   = fast_read32(r8 + 0x380u);
    const uint32_t r24   = fast_read32(r10 + 0x780u);
    const uint32_t sh_ea = r24 + static_cast<uint32_t>(static_cast<int32_t>(r23 + 0x9E0u));
    const uint64_t key22 = ((arg6 & 0xFFFFULL) << 32) | static_cast<uint64_t>(tex_ea);
    if (__builtin_expect(fast_read64(sh_ea + 0x08u) == key22, 1)) {
        fast_write32(local_ea, tex_ea);
        return;
    }

    const uint32_t r28    = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) - 0x11F4u);
    const uint32_t put    = hg_alloc_ring_0x20_acvd(ctx, r28);
    const uint32_t w3     = (tex_ea != 0u) ? static_cast<uint32_t>(arg6) : 0u;
    fast_write32(put + 0x00u, 0x0Cu);
    fast_write32(put + 0x0Cu, w3);
    fast_write32(put + 0x04u, slot);
    fast_write32(put + 0x08u, 0u);
    const uint32_t pay_ea = (put + 0x10u) & ~0xFu;
    if (tex_ea == 0u) {
        fast_zero_guest16(pay_ea);
    } else {
        fast_copy_guest16(pay_ea, (tex_ea + 0x10u) & ~0xFu);
    }
    std::atomic_thread_fence(std::memory_order_acq_rel);
    fast_write32(r28 + 0x80u, fast_read32(r28 + 0x80u) + 0x20u);
    fast_write64(sh_ea + 0x08u, key22);
    fast_write32(local_ea, tex_ea);
}

/* 0x00FF49D4: ACVD HighGraphics 48-byte 0x200A constant-packet emitter (twin of ACV 0x0066CA30). */
inline void acvd_fast_func_00FF49D4(ppu_context* ctx)
{
    const uint32_t item_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t dctx_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t slot    = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t r25     = fast_read32(dctx_ea + 0x780u);
    const uint32_t sh_off  = static_cast<uint32_t>(static_cast<int32_t>(((slot << 2) & 0xFFFFFFFCu) + 0x990u));
    const uint32_t sh_ea   = r25 + sh_off;
    const uint32_t val_ea  = fast_read32(item_ea + 0x08u);
    if (__builtin_expect(fast_read32(sh_ea + 0x08u) == val_ea, 1)) {
        return;
    }

    const uint32_t toc    = static_cast<uint32_t>(ctx->gpr[2]);
    const uint32_t r29    = fast_read32(toc - 0x519Cu);
    uint32_t put          = fast_read32(r29 + 0x80u);
    const uint32_t end_ea = fast_read32(r29 + 0x14u);
    uint32_t next_put     = put + 0x30u;

    if (!(end_ea > next_put)) {
        for (;;) {
            const uint32_t get_ea   = fast_read32(r29 + 0x00u);
            const uint32_t start_ea = fast_read32(r29 + 0x10u);
            if (!(put < get_ea) && static_cast<int32_t>(start_ea) != static_cast<int32_t>(get_ea)) {
                break;
            }
            call_acvd_usleep_30(ctx);
        }
        fast_write32(put, 1u);
        put = fast_read32(r29 + 0x10u);
        std::atomic_thread_fence(std::memory_order_acq_rel);
        next_put = put + 0x30u;
        fast_write32(r29 + 0x80u, put);
    }

    for (;;) {
        const uint32_t get_ea = fast_read32(r29 + 0x00u);
        if (!(put < get_ea && get_ea <= next_put)) {
            break;
        }
        call_acvd_usleep_30(ctx);
    }

    const uint32_t r6_ptr = fast_read32(toc - 0x5198u);
    const uint32_t src_ea = (val_ea != 0u) ? (val_ea + 0x10u) : fast_read32(toc - 0x5194u);
    fast_write32(r6_ptr, next_put);
    fast_write32(put + 0x04u, slot);
    fast_write32(put + 0x00u, 0x200Au);
    if (__builtin_expect(src_ea - 0x10000u < g_vm_inl_rd_lim &&
                         (src_ea + 31u) - 0x10000u < g_vm_inl_rd_lim &&
                         range_unreserved_wr(put + 0x10u, 32u), 1)) {
        std::memcpy(vm_base + put + 0x10u, vm_base + src_ea, 32u);
    } else {
        for (uint32_t o = 0u; o < 32u; o += 4u) {
            fast_write32(put + 0x10u + o, fast_read32(src_ea + o));
        }
    }
    std::atomic_thread_fence(std::memory_order_acq_rel);
    fast_write32(r29 + 0x80u, fast_read32(r6_ptr));
    fast_write32(sh_ea + 0x08u, val_ea);
}

/* 0x011DB998: ACVD #3 DrawThread per-submesh pass state & draw submitter. */
inline void acvd_fast_func_011DB998(ppu_context* ctx)
{
    const uint32_t node_ea  = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t arg4     = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t arg5     = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t pass_ea  = static_cast<uint32_t>(ctx->gpr[7]);
    const uint64_t saved_lr = ctx->lr;
    const uint64_t sp0      = ctx->gpr[1];
    const uint32_t sp1      = static_cast<uint32_t>(sp0 - 0xB0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xC0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xB0ULL;

    const int32_t eb0 = static_cast<int8_t>(fast_read8(node_ea + 0xEBu));
    if (eb0 > 0) {
        const uint32_t off0 = (static_cast<uint32_t>(eb0) << 2) & 0xFFFFFFFCu;
        const uint32_t r29  = fast_read32(node_ea + static_cast<uint32_t>(static_cast<int32_t>(off0)) + 0x0Cu);
        ctx->gpr[3] = pass_ea;
        ctx->gpr[4] = 8;
        ctx->lr     = 0x011DBA04u;
        s_acvd_01122FB8(ctx);
        drain_trampoline(ctx);

        const int32_t  eb1  = static_cast<int8_t>(fast_read8(node_ea + 0xEBu));
        const uint32_t off1 = (static_cast<uint32_t>(eb1) << 2) & 0xFFFFFFFCu;
        ctx->gpr[3] = pass_ea;
        ctx->gpr[4] = 8;
        ctx->gpr[5] = fast_read32(node_ea + static_cast<uint32_t>(static_cast<int32_t>(off1 + 0x30u)) + 0x08u);
        ctx->gpr[6] = fast_read32(r29 + 0x08u);
        acvd_fast_func_01123DF4(ctx);
    } else {
        ctx->gpr[3] = pass_ea;
        ctx->gpr[4] = 0;
        ctx->lr     = 0x011DBB4Cu;
        s_acvd_01122FB8(ctx);
        drain_trampoline(ctx);
    }

    const uint32_t idx_off = (((arg4 << 2) & 0xFFFFFFFCu) + arg5) << 2;
    const uint32_t r9_ea   = node_ea + static_cast<uint32_t>(static_cast<int32_t>(idx_off + 0x10u));
    const uint32_t r29_ea  = node_ea + static_cast<uint32_t>(static_cast<int32_t>(idx_off + 0x40u));
    const uint32_t r11_sub = fast_read32(r9_ea + 0x08u);
    const uint32_t r25     = fast_read32(r11_sub + 0x08u);
    const uint32_t r26     = fast_read32(r11_sub + 0x14u);

    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = fast_read8(r11_sub + 0x05u);
    ctx->lr     = 0x011DBA74u;
    s_acvd_01126320(ctx);
    drain_trampoline(ctx);

    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = fast_read32(r29_ea + 0x04u);
    ctx->lr     = 0x011DBA84u;
    s_acvd_01123A20(ctx);
    drain_trampoline(ctx);

    uint32_t cnt_obj = fast_read32(node_ea + 0x08u);
    uint32_t n       = fast_read32(cnt_obj + 0x28u);
    if (n != 0u) {
        uint32_t i   = 0u;
        uint32_t off = 0u;
        do {
            const int32_t  eb      = static_cast<int8_t>(fast_read8(node_ea + 0xEBu));
            const uint32_t cur_i   = i;
            const uint32_t elem_ea = node_ea + off;
            ++i;
            off += 4u;
            if (eb != static_cast<int32_t>(cur_i)) {
                const uint32_t e_sub = fast_read32(elem_ea + 0x0Cu);
                ctx->gpr[3] = pass_ea;
                ctx->gpr[4] = static_cast<int64_t>(static_cast<int32_t>(cur_i));
                ctx->gpr[5] = fast_read32(elem_ea + 0x38u);
                ctx->gpr[6] = fast_read32(e_sub + 0x08u);
                acvd_fast_func_01123DF4(ctx);
                cnt_obj = fast_read32(node_ea + 0x08u);
            }
            n = fast_read32(cnt_obj + 0x28u);
        } while (n > i);
    }

    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = 4;
    ctx->gpr[5] = static_cast<int64_t>(static_cast<int32_t>(r26));
    ctx->gpr[6] = static_cast<int64_t>(static_cast<int32_t>(r25));
    ctx->lr     = 0x011DBB0Cu;
    s_acvd_011236D0(ctx);
    drain_trampoline(ctx);

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x00CAC598: ACVD MainThread #1 entity render-layer filter & visibility dispatcher. */
inline void acvd_fast_func_00CAC598(ppu_context* ctx)
{
    const uint32_t ent_ea  = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t dctx_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[5]);

    const uint32_t sub_0c   = fast_read32(ent_ea + 0x0Cu);
    const uint32_t ent_mask = fast_read32(ent_ea + 0x50u);
    const uint32_t pas_mask = fast_read32(pass_ea + 0x04u);
    if (__builtin_expect(sub_0c == 0u && (ent_mask & pas_mask) == 0u, 1)) {
        ctx->gpr[3] = 0ULL;
        return;
    }

    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xF0ULL);
    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0x100u, saved_lr);
    ctx->gpr[1] = sp0 - 0xF0ULL;

    ctx->gpr[3] = dctx_ea;
    ctx->lr     = 0x00CAC5D8u;
    s_acvd_01A6A2B4(ctx);
    drain_trampoline(ctx);
    ctx->gpr[2] = caller_toc;
    const uint32_t mode = static_cast<uint32_t>(ctx->gpr[3]);

    const uint32_t cur_0c = fast_read32(ent_ea + 0x0Cu);
    if (cur_0c != 0u) {
        ctx->gpr[3] = cur_0c;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(cur_0c), 0x00u);
        if (static_cast<int32_t>(ctx->gpr[3]) == 0) {
            ctx->gpr[3] = 0ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
    }

    if ((fast_read32(ent_ea + 0x50u) & fast_read32(pass_ea + 0x04u)) == 0u) {
        ctx->gpr[3] = 0ULL;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    if (mode <= 0xAu) {
        const uint32_t tbl_base = fast_read32(static_cast<uint32_t>(caller_toc) + 0x1DF0u);
        const int32_t  rel      = static_cast<int32_t>(fast_read32(tbl_base + (mode << 2)));
        const uint32_t target   = tbl_base + static_cast<uint32_t>(rel);
        if (target == 0x00CAC76Cu) {
            const uint32_t f4C = fast_read32(ent_ea + 0x4Cu);
            if ((f4C & (1u << 11)) == 0u || (f4C & (1u << 21)) != 0u) {
                ctx->gpr[3] = 0ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
            if ((f4C & (1u << 23)) != 0u || (f4C & (1u << 22)) != 0u) {
                ctx->gpr[3] = 1ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
        } else if (target == 0x00CAC7A8u) {
            if ((fast_read32(ent_ea + 0x4Cu) & (1u << 14)) == 0u) {
                ctx->gpr[3] = 0ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
        } else if (target == 0x00CAC7BCu) {
            if ((fast_read32(ent_ea + 0x88u) & (1u << 22)) == 0u) {
                ctx->gpr[3] = 0ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
        } else if (target == 0x00CAC7D0u) {
            const uint32_t f4C = fast_read32(ent_ea + 0x4Cu);
            if ((f4C & (1u << 12)) == 0u) {
                ctx->gpr[3] = 0ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
            if ((f4C & (1u << 23)) != 0u || (f4C & (1u << 22)) != 0u) {
                ctx->gpr[3] = 1ULL;
                ctx->gpr[1] = sp0;
                ctx->lr     = saved_lr;
                return;
            }
        }
    }

    const uint32_t r27 = fast_read32(ent_ea + 0x44u);
    if (r27 == 0u) {
        ctx->gpr[3] = 0ULL;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    const uint32_t scratch_ea = sp1 + 0x70u;
    const uint32_t vtbl27     = fast_read32(r27);
    ctx->gpr[3] = scratch_ea;
    ctx->gpr[4] = ent_ea + 0x10u;
    ctx->lr     = 0x00CAC6A4u;
    s_acvd_01A65324(ctx);
    drain_trampoline(ctx);
    ctx->gpr[2] = caller_toc;

    ctx->gpr[3] = r27;
    ctx->gpr[4] = dctx_ea;
    ctx->gpr[5] = scratch_ea;
    call_vtable_method(ctx, sp1, caller_toc, vtbl27, 0x08u);
    const int32_t vis_ret = static_cast<int32_t>(ctx->gpr[3]);

    ctx->gpr[3] = dctx_ea;
    ctx->lr     = 0x00CAC6D8u;
    s_acvd_01A6A2B4(ctx);
    drain_trampoline(ctx);
    ctx->gpr[2] = caller_toc;

    if (static_cast<int32_t>(ctx->gpr[3]) == 1 && fast_read32(dctx_ea + 0x99Cu) == 0u) {
        const uint32_t r94 = fast_read32(ent_ea + 0x94u);
        if (r94 != 0u) {
            const uint32_t s_m     = static_cast<uint32_t>(vis_ret >> 31);
            const uint32_t neg_abs = s_m - (s_m ^ static_cast<uint32_t>(vis_ret));
            ctx->gpr[3] = r94;
            ctx->gpr[4] = dctx_ea + 0x3D0u;
            ctx->gpr[5] = (neg_abs >> 31) & 1u;
            ctx->lr     = 0x00CAC71Cu;
            s_acvd_00CB5884(ctx);
            drain_trampoline(ctx);
        }
    }

    ctx->gpr[3] = static_cast<uint64_t>(static_cast<int64_t>(vis_ret));
    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x01181860: ACVD skinned bone-matrix palette scatter loop (twin of ACV 0x01057A10). */
inline void acvd_fast_func_01181860(ppu_context* ctx)
{
    const uint32_t r24_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t r27_ea = fast_read32(r24_ea + 0x08u);
    const int32_t  count  = static_cast<int32_t>(ctx->gpr[6]);
    if (count == 0) {
        ctx->gpr[3] = r27_ea;
        return;
    }
    if (__builtin_expect(count < 0, 0)) {
        return;
    }

    const uint32_t ident_ea   = fast_read32(static_cast<uint32_t>(ctx->gpr[2]) + 0x46Cu) & ~0xFu;
    uint32_t       dst_ea     = static_cast<uint32_t>(ctx->gpr[4]);
    uint32_t       idx_ea     = static_cast<uint32_t>(ctx->gpr[5]);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0x1C0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0x1D0u, saved_lr);
    ctx->gpr[1] = sp0 - 0x1C0ULL;

    uint32_t cached_vtbl = 0u;
    uint32_t cached_fn   = 0u;
    uint32_t cached_toc  = 0u;
    void (*cached_host_fn)(ppu_context*) = nullptr;
    const bool use_direct = direct_vtable_ok();

    for (int32_t i = 0; i < count; ++i, idx_ea += 4u, dst_ea += 0x30u) {
        const uint32_t bitmask_ea = fast_read32(r24_ea + 0x04u);
        const uint32_t bone_idx   = fast_read32(idx_ea);
        uint32_t src_mat_ea       = ident_ea;

        bool active = (bone_idx > 0x3FFu);
        if (!active) {
            const uint64_t word = fast_read64(bitmask_ea + ((bone_idx >> 3) & 0x1FFFFFF8u));
            active = (((word >> (bone_idx & 63u)) & 1ULL) != 0ULL);
        }

        if (active) {
            const uint32_t vtbl = fast_read32(r27_ea);
            if (vtbl != cached_vtbl) {
                cached_vtbl    = vtbl;
                const uint32_t opd = fast_read32(vtbl + 0x0Cu);
                cached_fn      = fast_read32(opd + 0u);
                cached_toc     = fast_read32(opd + 4u);
                cached_host_fn = use_direct ? ppu_lookup_function(cached_fn) : nullptr;
            }
            fast_write64(sp1 + 0x28u, caller_toc);
            ctx->gpr[3] = r27_ea;
            ctx->gpr[4] = static_cast<int64_t>(static_cast<int32_t>(bone_idx));
            ctx->ctr    = cached_fn;
            ctx->gpr[2] = cached_toc;
            if (__builtin_expect(cached_host_fn != nullptr, 1)) {
                cached_host_fn(ctx);
                drain_trampoline(ctx);
            } else {
                ps3_indirect_call(ctx);
                drain_trampoline(ctx);
            }
            ctx->gpr[2] = caller_toc;
            src_mat_ea  = static_cast<uint32_t>(ctx->gpr[3]) & ~0xFu;
        } else {
            ctx->gpr[3] = r27_ea;
        }

        const uint32_t d0 = dst_ea & ~0xFu;
        const uint32_t d1 = (dst_ea + 0x10u) & ~0xFu;
        const uint32_t d2 = (dst_ea + 0x20u) & ~0xFu;
        fast_copy_guest16(d0, src_mat_ea + 0x00u);
        fast_copy_guest16(d1, src_mat_ea + 0x10u);
        fast_copy_guest16(d2, src_mat_ea + 0x20u);
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x01124544: ACVD pass shader/material state binder (0.16% CPU on DrawThread). */
inline void acvd_fast_func_01124544(ppu_context* ctx)
{
    const uint32_t pass_ea    = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t mat_ea     = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t arg6       = static_cast<uint32_t>(ctx->gpr[6]);
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xC0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xD0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xC0ULL;

    ctx->gpr[3] = fast_read32(pass_ea + 0x54u);
    ctx->gpr[4] = fast_read32(pass_ea + 0x38u);
    ctx->lr     = 0x0112458Cu;
    s_acvd_01056FB8(ctx);
    drain_trampoline(ctx);

    const uint32_t prev_mat = fast_read32(pass_ea + 0x30u);
    if (__builtin_expect(prev_mat == mat_ea, 1)) {
        ctx->gpr[3] = 1ULL;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    if (prev_mat != 0u) {
        ctx->gpr[3] = prev_mat;
        ctx->gpr[4] = pass_ea;
        call_vtable_method(ctx, sp1, caller_toc, fast_read32(prev_mat), 0x0Cu);
    }

    fast_write32(pass_ea + 0x30u, mat_ea);
    ctx->gpr[3] = mat_ea;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(mat_ea), 0x24u);
    const uint32_t v24_ret = static_cast<uint32_t>(ctx->gpr[3]);

    const int32_t mode = static_cast<int32_t>(
        fast_read32(fast_read32(static_cast<uint32_t>(caller_toc) - 0x11D4u)));
    const uint32_t r6_mode = (mode == 1 || mode == 3) ? 4u : fast_read32(pass_ea + 0x4Cu);

    ctx->gpr[3] = sp1 + 0x70u;
    ctx->gpr[4] = v24_ret;
    ctx->gpr[5] = arg6;
    ctx->gpr[6] = r6_mode;
    ctx->lr     = 0x01124634u;
    s_acvd_01134520(ctx);
    drain_trampoline(ctx);

    const uint32_t p5c = pass_ea + 0x5Cu;
    fast_write32(p5c + 0x04u, fast_read32(sp1 + 0x74u));
    fast_write32(p5c + 0x00u, fast_read32(sp1 + 0x70u));

    ctx->gpr[3] = fast_read32(pass_ea + 0x54u);
    ctx->gpr[4] = fast_read32(pass_ea + 0x38u);
    ctx->gpr[5] = p5c;
    ctx->lr     = 0x01124658u;
    s_acvd_01054F08(ctx);
    drain_trampoline(ctx);

    ctx->gpr[3] = mat_ea;
    ctx->gpr[4] = static_cast<int64_t>(static_cast<int32_t>(arg6));
    ctx->gpr[5] = pass_ea;
    call_vtable_method(ctx, sp1, caller_toc, fast_read32(mat_ea), 0x08u);

    if (static_cast<int32_t>(ctx->gpr[3]) != 0) {
        ctx->gpr[3] = 1ULL;
    } else {
        fast_write32(pass_ea + 0x30u, 0u);
        ctx->gpr[3] = 0ULL;
    }
    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x010CCEA8: ACVD DrawThread render-task wrapper (0.14% CPU). */
inline void acvd_fast_func_010CCEA8(ppu_context* ctx)
{
    const uint32_t r27_ea     = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t r26_ea     = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t r6_ea      = static_cast<uint32_t>(ctx->gpr[6]);
    const uint32_t r31_ea     = r6_ea + 0x10u;
    const uint64_t caller_toc = ctx->gpr[2];
    const uint64_t saved_lr   = ctx->lr;
    const uint64_t sp0        = ctx->gpr[1];
    const uint32_t sp1        = static_cast<uint32_t>(sp0 - 0xC0ULL);

    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xD0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xC0ULL;

    const uint16_t h4  = fast_read16(r31_ea + 0x04u);
    fast_write32(sp1 + 0x74u, fast_read32(r6_ea + 0x188u));
    fast_write32(sp1 + 0x70u, fast_read32(r6_ea + 0x184u));
    const uint32_t r30_ea = fast_read32(r6_ea + 0x180u);
    const uint32_t r25_ea = sp1 + 0x70u;

    uint64_t r29 = fast_read64(r31_ea);
    if (h4 != 0u && ((r29 >> 55) & 1ULL) != 0ULL) {
        ctx->gpr[3] = fast_read32(fast_read32(static_cast<uint32_t>(caller_toc) - 0x244Cu));
        ctx->gpr[4] = r31_ea;
        ctx->gpr[5] = r30_ea;
        ctx->gpr[6] = r25_ea;
        ctx->lr     = 0x010CCFA8u;
        s_acvd_01010038(ctx);
        drain_trampoline(ctx);
        r29 = fast_read64(r31_ea);
    }

    const int32_t  s11     = static_cast<int32_t>(fast_read32(r27_ea + 0x04u));
    const uint32_t neg_abs = static_cast<uint32_t>(s11 >> 31) - static_cast<uint32_t>((s11 >> 31) ^ s11);
    const uint64_t new_bit = (neg_abs >> 31) & 1ULL;
    const uint64_t old_bit = (r29 >> 55) & 1ULL;
    constexpr uint64_t kBit8 = (1ULL << 55);

    fast_write64(r31_ea, (r29 & ~kBit8) | (new_bit << 55));

    ctx->gpr[3] = fast_read32(r30_ea + 0x08u);
    ctx->gpr[4] = r26_ea;
    ctx->gpr[5] = r25_ea;
    ctx->gpr[6] = r31_ea;
    ctx->lr     = 0x010CCF58u;
    s_acvd_0117FBBC(ctx);
    drain_trampoline(ctx);

    fast_write64(r31_ea, (fast_read64(r31_ea) & ~kBit8) | (old_bit << 55));

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x011DDA30: ACVD 1024-bit (16 x u64) render-layer bitmask filter + draw submitter. */
inline void acvd_fast_func_011DDA30(ppu_context* ctx)
{
    const uint32_t node_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t arg5    = static_cast<uint32_t>(ctx->gpr[5]);

    const uint32_t p6c      = fast_read32(pass_ea + 0x6Cu);
    const uint32_t r26_slot = (p6c > 2u) ? 3u : p6c;
    const uint32_t r28_off  = (r26_slot << 2) & 0xFFFFFFFCu;
    const uint32_t sub_info = fast_read32(
        node_ea + static_cast<uint32_t>(static_cast<int32_t>(r28_off + 0x10u)) + 0x08u);
    if (sub_info == 0u) {
        ctx->gpr[3] = 0ULL;
        return;
    }

    const uint32_t mask_a = fast_read32(pass_ea + 0x58u);
    const uint32_t mask_b = node_ea + 0x68u;
    bool hit = false;
    if (__builtin_expect(mask_a - 0x10000u < g_vm_inl_rd_lim &&
                         (mask_a + 0x80u) - 0x10000u < g_vm_inl_rd_lim &&
                         mask_b - 0x10000u < g_vm_inl_rd_lim &&
                         (mask_b + 0x80u) - 0x10000u < g_vm_inl_rd_lim, 1)) {
        const uint8_t* pa = vm_base + mask_a;
        const uint8_t* pb = vm_base + mask_b;
        for (unsigned k = 0; k < 16u; ++k) {
            uint64_t a, b;
            std::memcpy(&a, pa + k * 8u, 8u);
            std::memcpy(&b, pb + k * 8u, 8u);
            if ((a & b) != 0ULL) {
                hit = true;
                break;
            }
        }
    } else {
        for (unsigned k = 0; k < 16u; ++k) {
            if ((fast_read64(mask_a + k * 8u) & fast_read64(mask_b + k * 8u)) != 0ULL) {
                hit = true;
                break;
            }
        }
    }

    if (!hit) {
        ctx->gpr[3] = 0ULL;
        return;
    }

    const uint64_t saved_lr = ctx->lr;
    const uint64_t sp0      = ctx->gpr[1];
    const uint32_t sp1      = static_cast<uint32_t>(sp0 - 0xC0ULL);
    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xD0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xC0ULL;

    const uint32_t r11_hdr = fast_read32(node_ea + 0x08u);
    ctx->gpr[3] = pass_ea;
    ctx->gpr[4] = fast_read32(node_ea + 0xECu);
    ctx->gpr[5] = fast_read32(node_ea + 0xF0u);
    ctx->gpr[6] = fast_read8(r11_hdr);
    ctx->lr     = 0x011DDC48u;
    acvd_fast_func_01124544(ctx);
    if (static_cast<int32_t>(ctx->gpr[3]) == 0) {
        ctx->gpr[3] = 0ULL;
        ctx->gpr[1] = sp0;
        ctx->lr     = saved_lr;
        return;
    }

    if (fast_read8(node_ea + 0xEAu) == 0u) {
        const uint32_t r3_c   = fast_read32(node_ea + 0x0Cu);
        const uint32_t r0_38  = fast_read32(node_ea + 0x38u);
        const uint32_t r11_si = fast_read32(
            node_ea + static_cast<uint32_t>(static_cast<int32_t>(r28_off + 0x10u)) + 0x08u);
        if (r0_38 == 0u) {
            ctx->gpr[3] = 0ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }
        const uint32_t r30_ptr = node_ea + static_cast<uint32_t>(static_cast<int32_t>(r28_off + 0x40u));
        const uint32_t r9_4    = fast_read32(r30_ptr + 0x04u);
        if (r9_4 == 0u || r3_c == 0u || r11_si == 0u) {
            ctx->gpr[3] = 0ULL;
            ctx->gpr[1] = sp0;
            ctx->lr     = saved_lr;
            return;
        }

        const uint32_t r29_arg = fast_read32(r3_c + 0x08u);
        const uint32_t r28_arg = fast_read32(r11_si + 0x08u);

        ctx->gpr[3] = pass_ea;
        ctx->gpr[4] = fast_read8(r11_si + 0x05u);
        ctx->lr     = 0x011DDCC8u;
        s_acvd_01126320(ctx);
        drain_trampoline(ctx);

        ctx->gpr[3] = node_ea;
        ctx->gpr[4] = pass_ea;
        ctx->gpr[5] = arg5;
        ctx->lr     = 0x011DDCDCu;
        s_acvd_011DD0E8(ctx);
        drain_trampoline(ctx);

        ctx->gpr[3] = pass_ea;
        ctx->gpr[4] = fast_read32(node_ea + 0x38u);
        ctx->gpr[5] = r29_arg;
        ctx->lr     = 0x011DDCECu;
        s_acvd_0112416C(ctx);
        drain_trampoline(ctx);

        ctx->gpr[3] = pass_ea;
        ctx->gpr[4] = fast_read32(r30_ptr + 0x04u);
        ctx->lr     = 0x011DDCFCu;
        s_acvd_01123A20(ctx);
        drain_trampoline(ctx);

        ctx->gpr[3] = pass_ea;
        ctx->gpr[4] = 4;
        ctx->gpr[5] = 0;
        ctx->gpr[6] = static_cast<int64_t>(static_cast<int32_t>(r28_arg));
        ctx->lr     = 0x011DDD14u;
        s_acvd_011236D0(ctx);
        drain_trampoline(ctx);
    } else {
        ctx->gpr[3] = node_ea;
        ctx->gpr[4] = pass_ea;
        ctx->gpr[5] = arg5;
        ctx->lr     = 0x011DDD30u;
        s_acvd_011DD0E8(ctx);
        drain_trampoline(ctx);

        ctx->gpr[3] = node_ea;
        ctx->gpr[4] = 0;
        ctx->gpr[5] = r26_slot;
        ctx->gpr[6] = 0;
        ctx->gpr[7] = pass_ea;
        ctx->lr     = 0x011DDD48u;
        acvd_fast_func_011DB998(ctx);
    }

    ctx->gpr[3] = 1ULL;
    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

template <uint32_t MaskOff, void (**SubFn)(ppu_context*), uint32_t RetLr>
inline void acvd_fast_bucket_dispatch(ppu_context* ctx)
{
    const uint32_t bucket_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t hdr_ea    = fast_read32(bucket_ea + 0x04u);
    if (hdr_ea == 0u || fast_read32(hdr_ea + 0x10u) == 0u) {
        return;
    }

    const uint32_t arg4     = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t pass_ea  = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t mask     = fast_read32(pass_ea + MaskOff);
    if ((mask & 0xFu) == 0u) {
        return;
    }

    const uint64_t saved_lr = ctx->lr;
    const uint64_t sp0      = ctx->gpr[1];
    const uint32_t sp1      = static_cast<uint32_t>(sp0 - 0xC0ULL);
    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xD0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xC0ULL;

    uint32_t slot_ea = bucket_ea + 0x40u;
    uint32_t bit     = 1u;
    for (int pass = 0; pass < 4; ++pass, slot_ea += 4u, bit = (bit << 1) & 0xFFFFFFFEu) {
        if ((mask & bit) != 0u) {
            const int32_t count = static_cast<int32_t>(fast_read32(slot_ea + 0x10u));
            uint32_t item_ea    = fast_read32(slot_ea + 0x00u);
            if (count > 0) {
                for (int32_t i = 0; i < count; ++i, item_ea += 0xF8u) {
                    ctx->gpr[3] = item_ea;
                    ctx->gpr[4] = pass_ea;
                    ctx->gpr[5] = arg4;
                    ctx->lr     = RetLr;
                    (*SubFn)(ctx);
                    drain_trampoline(ctx);
                }
            }
        }
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

static void (*s_self_acvd_011DDA30)(ppu_context*) = &acvd_fast_func_011DDA30;

inline void acvd_fast_func_011DE290(ppu_context* ctx)
{
    acvd_fast_bucket_dispatch<0x44u, &s_self_acvd_011DDA30, 0x011DE338u>(ctx);
}

inline void acvd_fast_func_011DE390(ppu_context* ctx)
{
    acvd_fast_bucket_dispatch<0x08u, &s_acvd_011DD268, 0x011DE438u>(ctx);
}

inline void acvd_fast_func_011DE490(ppu_context* ctx)
{
    acvd_fast_bucket_dispatch<0x44u, &s_acvd_011DDD7C, 0x011DE538u>(ctx);
}

/* 0x011DE590: ACVD 4th scene render-bucket dispatcher (5-arg variant calling 0x011DD6F8). */
inline void acvd_fast_func_011DE590(ppu_context* ctx)
{
    const uint32_t bucket_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t hdr_ea    = fast_read32(bucket_ea + 0x04u);
    if (hdr_ea == 0u || fast_read32(hdr_ea + 0x10u) == 0u) {
        return;
    }

    const uint32_t arg4    = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t arg5    = static_cast<uint32_t>(ctx->gpr[5]);
    const int64_t  arg6_s  = static_cast<int32_t>(ctx->gpr[6]);
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[7]);
    const uint32_t mask    = fast_read32(pass_ea + 0x44u);
    if ((mask & 0xFu) == 0u) {
        return;
    }

    const uint64_t saved_lr = ctx->lr;
    const uint64_t sp0      = ctx->gpr[1];
    const uint32_t sp1      = static_cast<uint32_t>(sp0 - 0xD0ULL);
    fast_write64(sp1, sp0);
    fast_write64(sp1 + 0xE0u, saved_lr);
    ctx->gpr[1] = sp0 - 0xD0ULL;

    uint32_t slot_ea = bucket_ea + 0x40u;
    uint32_t bit     = 1u;
    for (int pass = 0; pass < 4; ++pass, slot_ea += 4u, bit = (bit << 1) & 0xFFFFFFFEu) {
        if ((mask & bit) != 0u) {
            const int32_t count = static_cast<int32_t>(fast_read32(slot_ea + 0x10u));
            uint32_t item_ea    = fast_read32(slot_ea + 0x00u);
            if (count > 0) {
                for (int32_t i = 0; i < count; ++i, item_ea += 0xF8u) {
                    ctx->gpr[3] = item_ea;
                    ctx->gpr[4] = pass_ea;
                    ctx->gpr[5] = arg4;
                    ctx->gpr[6] = arg5;
                    ctx->gpr[7] = static_cast<uint64_t>(arg6_s);
                    ctx->lr     = 0x011DE650u;
                    s_acvd_011DD6F8(ctx);
                    drain_trampoline(ctx);
                }
            }
        }
    }

    ctx->gpr[1] = sp0;
    ctx->lr     = saved_lr;
}

/* 0x002334CC + PLT stub 0x01A65324: ACVD pure leaf QuatScalePos -> Matrix3x4 builder
 * (twin of ACV 0x00287AC0, called on MainThread inside 0x00CAC598 and ~30 animation/entity sites).
 * Caches the 13 constant TOC vectors once per thread and eliminates the PLT trampoline bounce,
 * 0x1D0 guest stack frame, and 7 dead 16B guest stack spills per call. */
inline void acvd_fast_func_002334CC(ppu_context* ctx)
{
    struct TocConsts2334CC {
        uint32_t toc_key;
        alignas(16) uint8_t m70[16], m6c[16], m68[16], m64[16], m60[16];
        alignas(16) uint8_t m5c[16], m58[16], m54[16], m50[16], m4c[16];
        alignas(16) uint8_t c48[16], cf4[16], c44[16];
    };
    static thread_local TocConsts2334CC tc{};

    const uint32_t dst_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t src_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t toc    = static_cast<uint32_t>(ctx->gpr[2]);
    if (__builtin_expect(tc.toc_key != toc || toc == 0u, 0)) {
        tc.toc_key = toc;
        auto ld16 = [&](int32_t off, uint8_t out[16]) {
            const uint32_t p = fast_read32(static_cast<uint32_t>(static_cast<int32_t>(toc) + off)) & ~0xFu;
            std::memcpy(out, vm_base + p, 16u);
        };
        ld16(-0x6070, tc.m70); ld16(-0x606C, tc.m6c); ld16(-0x6068, tc.m68);
        ld16(-0x6064, tc.m64); ld16(-0x6060, tc.m60); ld16(-0x605C, tc.m5c);
        ld16(-0x6058, tc.m58); ld16(-0x6054, tc.m54); ld16(-0x6050, tc.m50);
        ld16(-0x604C, tc.m4c); ld16(-0x6048, tc.c48); ld16(-0x6044, tc.cf4);
        ld16(-0x6040, tc.c44);
    }

    alignas(16) uint8_t b_v0[16], b_v1[16], b_v7[16], b_v8[16], b_v11[16], b_v12[16], b_v13[16];
    float f_v0[4], f_v1[4], f_v5[4], f_v6[4], f_v7[4], f_v8[4], f_v9[4], f_v11[4], f_v12[4], f_v13[4];

    std::memcpy(b_v1, vm_base + ((src_ea + 0x10u) & ~0xFu), 16u);
    particle_sort_fix::psf_vldf4(b_v1, f_v1);
    for (int i = 0; i < 4; ++i) {
        f_v0[i] = f_v1[i] + f_v1[i];
        f_v9[i] = f_v1[3];
    }
    acv_vperm_raw(b_v12, b_v1, b_v1, tc.m70);
    for (int i = 0; i < 4; ++i) f_v1[i] = (f_v1[i] * f_v0[i]) + (-0.0f);
    particle_sort_fix::psf_vstf4(b_v0, f_v0);
    acv_vperm_raw(b_v11, b_v0, b_v0, tc.m68);
    acv_vperm_raw(b_v0,  b_v0, b_v0, tc.m6c);

    particle_sort_fix::psf_vldf4(b_v11, f_v11);
    particle_sort_fix::psf_vldf4(b_v12, f_v12);
    particle_sort_fix::psf_vldf4(b_v0,  f_v0);
    for (int i = 0; i < 4; ++i) {
        f_v9[i]  = (f_v9[i]  * f_v11[i]) + (-0.0f);
        f_v12[i] = (f_v12[i] * f_v0[i])  + (-0.0f);
    }

    particle_sort_fix::psf_vstf4(b_v1, f_v1);
    acv_vperm_raw(b_v8, b_v1, tc.c48, tc.m64);
    acv_vperm_raw(b_v1, b_v1, tc.c48, tc.m60);

    float f_scale[4];
    particle_sort_fix::psf_vldf4(vm_base + ((src_ea + 0x20u) & ~0xFu), f_scale);
    particle_sort_fix::psf_vldf4(tc.c48, f_v13);
    particle_sort_fix::psf_vldf4(b_v8,   f_v8);
    particle_sort_fix::psf_vldf4(b_v1,   f_v1);
    for (int i = 0; i < 4; ++i) {
        f_v13[i] = (f_v13[i] - f_v8[i]) - f_v1[i];
        f_v7[i]  = f_v12[i] - f_v9[i];
        f_v12[i] = f_v12[i] + f_v9[i];
    }

    particle_sort_fix::psf_vstf4(b_v7,  f_v7);
    particle_sort_fix::psf_vstf4(b_v12, f_v12);
    particle_sort_fix::psf_vstf4(b_v13, f_v13);
    acv_vperm_raw(b_v0,  b_v12, b_v7, tc.m58);
    acv_vperm_raw(b_v12, b_v12, b_v7, tc.m5c);
    acv_vperm_raw(b_v0,  b_v13, b_v0, tc.m4c);
    acv_vperm_raw(b_v11, b_v13, b_v12, tc.m50);
    acv_vperm_raw(b_v13, b_v13, b_v12, tc.m54);

    particle_sort_fix::psf_vldf4(b_v0,  f_v0);
    particle_sort_fix::psf_vldf4(b_v11, f_v11);
    particle_sort_fix::psf_vldf4(b_v13, f_v13);
    for (int i = 0; i < 4; ++i) {
        f_v8[i] = (f_v0[i]  * f_scale[2]) + (-0.0f);
        f_v9[i] = (f_v11[i] * f_scale[1]) + (-0.0f);
        f_v5[i] = (f_v13[i] * f_scale[0]) + (-0.0f);
    }

    const uint8_t* pos_be = vm_base + (src_ea & ~0xFu);
    for (int i = 0; i < 16; ++i) b_v1[i] = static_cast<uint8_t>(pos_be[i] & tc.c44[i]);
    particle_sort_fix::psf_vldf4(b_v1,   f_v1);
    particle_sort_fix::psf_vldf4(tc.cf4, f_v6);
    for (int i = 0; i < 4; ++i) f_v6[i] = f_v6[i] + f_v1[i];

    fast_vstf4_guest(dst_ea & ~0xFu,          f_v5);
    fast_vstf4_guest((dst_ea + 0x10u) & ~0xFu, f_v9);
    fast_vstf4_guest((dst_ea + 0x20u) & ~0xFu, f_v8);
    fast_vstf4_guest((dst_ea + 0x30u) & ~0xFu, f_v6);

    particle_sort_fix::psf_vstf4(&ctx->vr[1], f_v1);
    particle_sort_fix::psf_vstf4(&ctx->vr[5], f_v5);
    particle_sort_fix::psf_vstf4(&ctx->vr[6], f_v6);
    particle_sort_fix::psf_vstf4(&ctx->vr[8], f_v8);
    particle_sort_fix::psf_vstf4(&ctx->vr[9], f_v9);
    ctx->gpr[3] = dst_ea;
}

inline void acvd_fast_func_01A65324(ppu_context* ctx)
{
    fast_write64(static_cast<uint32_t>(ctx->gpr[1]) + 0x28u, ctx->gpr[2]);
    ctx->gpr[2] = ctx->gpr[2] - 0x20000ULL + 0x80ULL;
    acvd_fast_func_002334CC(ctx);
}

/* 0x011229A0: ACVD per-pass bone-palette cache table lookup (pure zero-frame leaf). */
inline void acvd_fast_func_011229A0(ppu_context* ctx)
{
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t node_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t tbl_obj = fast_read32(pass_ea + 0x50u);
    if (tbl_obj != 0u) {
        const int32_t cnt = static_cast<int32_t>(fast_read32(tbl_obj + 0xB4u));
        if (cnt > 0) {
            uint32_t entry_ea = fast_read32(tbl_obj + 0xB0u);
            for (int32_t i = 0; i < cnt; ++i, entry_ea += 0x0Cu) {
                if (fast_read32(entry_ea + 0x04u) == node_ea) {
                    ctx->gpr[3] = entry_ea;
                    return;
                }
            }
        }
    }
    ctx->gpr[3] = 0ULL;
}

/* 0x01122FB8: ACVD pass submesh state emitter (called on every submesh in 0x011DB998).
 * Instant zero-frame return when [r3 + 0x7C] == r4 (skips 0xC0 stack frame + 9-GPR spill). */
inline void acvd_fast_func_01122FB8(ppu_context* ctx)
{
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[3]);
    if (__builtin_expect(fast_read32(pass_ea + 0x7Cu) == static_cast<uint32_t>(ctx->gpr[4]), 1)) {
        return;
    }
    s_orig_01122FB8(ctx);
}

/* 0x011DD0E8: ACVD mesh bone-palette binder (called on every drawn mesh in 0x011DDA30).
 * Skips the 0x640 (1,600 B) guest stack frame + 7-GPR spill on bone-palette cache hits. */
inline void acvd_fast_func_011DD0E8(ppu_context* ctx)
{
    const uint32_t node_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t tbl_obj = fast_read32(pass_ea + 0x50u);
    if (__builtin_expect(tbl_obj != 0u, 1)) {
        const int32_t cnt = static_cast<int32_t>(fast_read32(tbl_obj + 0xB4u));
        if (cnt > 0) {
            uint32_t entry_ea = fast_read32(tbl_obj + 0xB0u);
            for (int32_t i = 0; i < cnt; ++i, entry_ea += 0x0Cu) {
                if (fast_read32(entry_ea + 0x04u) == node_ea) {
                    const uint16_t bone_cnt = fast_read16(entry_ea + 0x00u);
                    if (__builtin_expect(bone_cnt != 0u, 1)) {
                        const uint32_t mat_ea   = fast_read32(entry_ea + 0x08u);
                        const uint64_t saved_lr = ctx->lr;
                        const uint64_t sp0      = ctx->gpr[1];
                        const uint32_t sp1      = static_cast<uint32_t>(sp0 - 0x70ULL);
                        fast_write64(sp1, sp0);
                        fast_write64(sp1 + 0x80u, saved_lr);
                        ctx->gpr[1] = sp0 - 0x70ULL;
                        ctx->gpr[3] = pass_ea;
                        ctx->gpr[4] = mat_ea;
                        ctx->gpr[5] = bone_cnt;
                        ctx->lr     = 0x011DD184u;
                        s_acvd_0112440C(ctx);
                        drain_trampoline(ctx);
                        ctx->gpr[1] = sp0;
                        ctx->lr     = saved_lr;
                        return;
                    }
                    break;
                }
            }
        }
    }
    s_orig_011DD0E8(ctx);
}

inline void dispatch_render_task_fast_acvd(ppu_context* ctx, uint32_t fn_ea)
{
    if (fn_ea == 0x010CCEA8u && __builtin_expect(s_acvd_0117FBBC != nullptr && s_acvd_01010038 != nullptr, 1)) {
        acvd_fast_func_010CCEA8(ctx);
        return;
    }
    ps3_indirect_call(ctx);
    drain_trampoline(ctx);
}

inline void install_acv(const void* func_table, uint64_t count)
{
    if (!enabled() || !func_table || count == 0) return;
    const auto& sku = overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516);
    if (!sku.hooks_ready) return;
    const auto* t = static_cast<const LiftEntryView*>(func_table);

    s_acv_sleep_0127DF34 = lookup_fn(t, count, 0x0127DF34ull);
    s_acv_0127DF78       = lookup_fn(t, count, 0x0127DF78ull);
    s_acv_010CB890       = &acv_fast_func_010CB890;
    s_acv_010CC288       = &acv_fast_func_010CC288;
    s_acv_010CCD80       = lookup_fn(t, count, 0x010CCD80ull);
    s_acv_010CD908       = lookup_fn(t, count, 0x010CD908ull);
    s_acv_0067CCA0       = lookup_fn(t, count, 0x0067CCA0ull);
    s_acv_00D371A4       = lookup_fn(t, count, 0x00D371A4ull);
    s_acv_01076600       = lookup_fn(t, count, 0x01076600ull);
    s_acv_002122D8       = lookup_fn(t, count, 0x002122D8ull);
    s_acv_0107C80C       = lookup_fn(t, count, 0x0107C80Cull);
    s_acv_0107CAB0       = lookup_fn(t, count, 0x0107CAB0ull);
    s_acv_0107E9F8       = lookup_fn(t, count, 0x0107E9F8ull);
    s_acv_0019ADA8       = lookup_fn(t, count, 0x0019ADA8ull);
    s_acv_00287AC0       = &acv_fast_func_00287AC0;
    s_acv_00CAF15C       = lookup_fn(t, count, 0x00CAF15Cull);
    s_acv_00D83BF8       = lookup_fn(t, count, 0x00D83BF8ull);
    s_acv_006D27B8       = lookup_fn(t, count, 0x006D27B8ull);

    int installed = 0;
    if (s_acv_sleep_0127DF34 && s_acv_0127DF78) {
        if (patch_x64_entry(s_acv_sleep_0127DF34, acv_fast_func_0127DF34)) {
            s_acv_sleep_0127DF34 = &acv_fast_func_0127DF34;
            ++installed;
        }
        ppu_register_function(0x0127DF34ull, acv_fast_func_0127DF34);
    }
    if (s_acv_sleep_0127DF34) {
        if (patch_x64_entry(lookup_fn(t, count, 0x006CED08ull), acv_fast_func_006CED08)) ++installed;
        ppu_register_function(0x006CED08ull, acv_fast_func_006CED08);
        if (patch_x64_entry(lookup_fn(t, count, 0x0066CA30ull), acv_fast_func_0066CA30)) ++installed;
        ppu_register_function(0x0066CA30ull, acv_fast_func_0066CA30);
        if (patch_x64_entry(lookup_fn(t, count, 0x00197B78ull), acv_fast_func_00197B78)) ++installed;
        ppu_register_function(0x00197B78ull, acv_fast_func_00197B78);
    }
    if (patch_x64_entry(lookup_fn(t, count, 0x01057A10ull), acv_fast_func_01057A10)) ++installed;
    ppu_register_function(0x01057A10ull, acv_fast_func_01057A10);
    if (patch_x64_entry(lookup_fn(t, count, 0x010CA318ull), acv_fast_func_010CA318)) ++installed;
    ppu_register_function(0x010CA318ull, acv_fast_func_010CA318);
    if (patch_x64_entry(lookup_fn(t, count, 0x010CC288ull), acv_fast_func_010CC288)) ++installed;
    ppu_register_function(0x010CC288ull, acv_fast_func_010CC288);
    if (s_acv_0067CCA0 && s_acv_00D371A4 && s_acv_01076600 &&
        s_acv_002122D8 && s_acv_0107C80C && s_acv_0107CAB0 && s_acv_0107E9F8) {
        if (patch_x64_entry(lookup_fn(t, count, 0x00D37C68ull), acv_fast_func_00D37C68)) ++installed;
        ppu_register_function(0x00D37C68ull, acv_fast_func_00D37C68);
        if (patch_x64_entry(lookup_fn(t, count, 0x00D42734ull), acv_fast_func_00D42734)) ++installed;
        ppu_register_function(0x00D42734ull, acv_fast_func_00D42734);
        s_acv_render_tasks_ready = true;
    }
    if (s_acv_010CB890 && s_acv_010CC288) {
        if (patch_x64_entry(lookup_fn(t, count, 0x010CD358ull), acv_fast_func_010CD358)) ++installed;
        ppu_register_function(0x010CD358ull, acv_fast_func_010CD358);
        if (patch_x64_entry(lookup_fn(t, count, 0x010CD7E4ull), acv_fast_func_010CD7E8)) ++installed;
        if (patch_x64_entry(lookup_fn(t, count, 0x010CD7E8ull), acv_fast_func_010CD7E8)) ++installed;
        ppu_register_function(0x010CD7E4ull, acv_fast_func_010CD7E8);
        ppu_register_function(0x010CD7E8ull, acv_fast_func_010CD7E8);
    }
    if (s_acv_010CCD80) {
        if (patch_x64_entry(lookup_fn(t, count, 0x010CD218ull), acv_fast_func_010CD218)) ++installed;
        ppu_register_function(0x010CD218ull, acv_fast_func_010CD218);
    }
    if (s_acv_010CD908) {
        if (patch_x64_entry(lookup_fn(t, count, 0x010CE0F8ull), acv_fast_func_010CE0F8)) ++installed;
        ppu_register_function(0x010CE0F8ull, acv_fast_func_010CE0F8);
    }
    if (patch_x64_entry(lookup_fn(t, count, 0x01631218ull), acv_fast_func_01631218)) ++installed;
    ppu_register_function(0x01631218ull, acv_fast_func_01631218);
    if (s_acv_0019ADA8 && s_acv_00287AC0 && s_acv_00CAF15C) {
        if (patch_x64_entry(lookup_fn(t, count, 0x00CA59C0ull), acv_fast_func_00CA59C0)) ++installed;
        ppu_register_function(0x00CA59C0ull, acv_fast_func_00CA59C0);
    }
    if (patch_x64_entry(lookup_fn(t, count, 0x0105B188ull), acv_fast_func_0105B188)) ++installed;
    ppu_register_function(0x0105B188ull, acv_fast_func_0105B188);
    if (patch_x64_entry(lookup_fn(t, count, 0x010CB890ull), acv_fast_func_010CB890)) ++installed;
    ppu_register_function(0x010CB890ull, acv_fast_func_010CB890);
    if (patch_x64_entry(lookup_fn(t, count, 0x00287AC0ull), acv_fast_func_00287AC0)) ++installed;
    ppu_register_function(0x00287AC0ull, acv_fast_func_00287AC0);
    if (s_acv_00D83BF8) {
        if (patch_x64_entry(lookup_fn(t, count, 0x00D849A8ull), acv_fast_func_00D849A8)) ++installed;
        ppu_register_function(0x00D849A8ull, acv_fast_func_00D849A8);
    }
    if (patch_x64_entry(lookup_fn(t, count, 0x00D804B8ull), acv_fast_func_00D804B8)) ++installed;
    ppu_register_function(0x00D804B8ull, acv_fast_func_00D804B8);
    if (s_acv_006D27B8 &&
        patch_x64_entry_with_orig(lookup_fn(t, count, 0x00DA6C18ull), acv_fast_func_00DA6C18, &s_orig_00DA6C18)) {
        ppu_register_function(0x00DA6C18ull, acv_fast_func_00DA6C18);
        ++installed;
    }
    if (patch_x64_entry_with_orig(lookup_fn(t, count, 0x00D383ACull), acv_fast_func_00D383AC, &s_orig_00D383AC)) {
        ppu_register_function(0x00D383ACull, acv_fast_func_00D383AC);
        ++installed;
    }
    if (patch_x64_entry_with_orig(lookup_fn(t, count, 0x009FDFC8ull), acv_fast_func_009FDFC8, &s_orig_009FDFC8)) {
        ppu_register_function(0x009FDFC8ull, acv_fast_func_009FDFC8);
        ++installed;
    }
    if (installed > 0) {
        std::fprintf(stderr, "[overedv-host] installed %d DrawThread/MainThread native fast-path detour(s) (%s)\n",
                     installed, sku.serial);
    }
}

inline void install_acvd(const void* func_table, uint64_t count)
{
    if (!enabled() || !func_table || count == 0) return;
    const auto& sku = overed::sku_descriptor(overed::SkuId::AcvdUs_BLUS31194);
    if (!sku.hooks_ready) return;
    const auto* t = static_cast<const LiftEntryView*>(func_table);

    s_acvd_sleep_012CA184 = lookup_fn(t, count, 0x012CA184ull);
    s_acvd_01122FB8       = lookup_fn(t, count, 0x01122FB8ull);
    s_acvd_01126320       = lookup_fn(t, count, 0x01126320ull);
    s_acvd_0112416C       = lookup_fn(t, count, 0x0112416Cull);
    s_acvd_01123A20       = lookup_fn(t, count, 0x01123A20ull);
    s_acvd_011236D0       = lookup_fn(t, count, 0x011236D0ull);
    s_acvd_011DD0E8       = lookup_fn(t, count, 0x011DD0E8ull);
    s_acvd_011DD268       = lookup_fn(t, count, 0x011DD268ull);
    s_acvd_011DD6F8       = lookup_fn(t, count, 0x011DD6F8ull);
    s_acvd_011DDD7C       = lookup_fn(t, count, 0x011DDD7Cull);
    s_acvd_01056FB8       = lookup_fn(t, count, 0x01056FB8ull);
    s_acvd_01054F08       = lookup_fn(t, count, 0x01054F08ull);
    s_acvd_01134520       = lookup_fn(t, count, 0x01134520ull);
    s_acvd_0117FBBC       = lookup_fn(t, count, 0x0117FBBCull);
    s_acvd_01010038       = lookup_fn(t, count, 0x01010038ull);
    s_acvd_01A6A2B4       = lookup_fn(t, count, 0x01A6A2B4ull);
    s_acvd_01A65324       = lookup_fn(t, count, 0x01A65324ull);
    s_acvd_00CB5884       = lookup_fn(t, count, 0x00CB5884ull);
    s_acvd_0112440C       = lookup_fn(t, count, 0x0112440Cull);

    int installed = 0;
    if (patch_x64_entry(lookup_fn(t, count, 0x002334CCull), acvd_fast_func_002334CC)) ++installed;
    ppu_register_function(0x002334CCull, acvd_fast_func_002334CC);
    if (s_acvd_01A65324) {
        if (patch_x64_entry(s_acvd_01A65324, acvd_fast_func_01A65324)) ++installed;
        ppu_register_function(0x01A65324ull, acvd_fast_func_01A65324);
        s_acvd_01A65324 = &acvd_fast_func_01A65324;
    }
    if (patch_x64_entry(lookup_fn(t, count, 0x011229A0ull), acvd_fast_func_011229A0)) ++installed;
    ppu_register_function(0x011229A0ull, acvd_fast_func_011229A0);
    if (patch_x64_entry_with_orig(lookup_fn(t, count, 0x01122FB8ull), acvd_fast_func_01122FB8, &s_orig_01122FB8)) {
        ppu_register_function(0x01122FB8ull, acvd_fast_func_01122FB8);
        s_acvd_01122FB8 = &acvd_fast_func_01122FB8;
        ++installed;
    }
    if (s_acvd_0112440C &&
        patch_x64_entry_with_orig(lookup_fn(t, count, 0x011DD0E8ull), acvd_fast_func_011DD0E8, &s_orig_011DD0E8)) {
        ppu_register_function(0x011DD0E8ull, acvd_fast_func_011DD0E8);
        s_acvd_011DD0E8 = &acvd_fast_func_011DD0E8;
        ++installed;
    }
    if (s_acvd_sleep_012CA184) {
        if (patch_x64_entry(s_acvd_sleep_012CA184, acvd_fast_func_012CA184)) {
            s_acvd_sleep_012CA184 = &acvd_fast_func_012CA184;
            ++installed;
        }
        ppu_register_function(0x012CA184ull, acvd_fast_func_012CA184);

        if (patch_x64_entry(lookup_fn(t, count, 0x01123DF4ull), acvd_fast_func_01123DF4)) ++installed;
        ppu_register_function(0x01123DF4ull, acvd_fast_func_01123DF4);

        if (patch_x64_entry(lookup_fn(t, count, 0x00FF49D4ull), acvd_fast_func_00FF49D4)) ++installed;
        ppu_register_function(0x00FF49D4ull, acvd_fast_func_00FF49D4);
    }
    if (patch_x64_entry(lookup_fn(t, count, 0x01181860ull), acvd_fast_func_01181860)) ++installed;
    ppu_register_function(0x01181860ull, acvd_fast_func_01181860);
    if (s_acvd_01056FB8 && s_acvd_01054F08 && s_acvd_01134520) {
        if (patch_x64_entry(lookup_fn(t, count, 0x01124544ull), acvd_fast_func_01124544)) ++installed;
        ppu_register_function(0x01124544ull, acvd_fast_func_01124544);
    }
    if (s_acvd_0117FBBC && s_acvd_01010038) {
        if (patch_x64_entry(lookup_fn(t, count, 0x010CCEA8ull), acvd_fast_func_010CCEA8)) ++installed;
        ppu_register_function(0x010CCEA8ull, acvd_fast_func_010CCEA8);
    }
    if (s_acvd_sleep_012CA184 && s_acvd_01122FB8 && s_acvd_01126320 &&
        s_acvd_01123A20 && s_acvd_011236D0) {
        if (patch_x64_entry(lookup_fn(t, count, 0x011DB998ull), acvd_fast_func_011DB998)) ++installed;
        ppu_register_function(0x011DB998ull, acvd_fast_func_011DB998);
        if (s_acvd_01056FB8 && s_acvd_01054F08 && s_acvd_01134520 &&
            s_acvd_0112416C && s_acvd_011DD0E8) {
            if (patch_x64_entry(lookup_fn(t, count, 0x011DDA30ull), acvd_fast_func_011DDA30)) ++installed;
            ppu_register_function(0x011DDA30ull, acvd_fast_func_011DDA30);
            if (patch_x64_entry(lookup_fn(t, count, 0x011DE290ull), acvd_fast_func_011DE290)) ++installed;
            ppu_register_function(0x011DE290ull, acvd_fast_func_011DE290);
        }
    }
    if (s_acvd_011DD268) {
        if (patch_x64_entry(lookup_fn(t, count, 0x011DE390ull), acvd_fast_func_011DE390)) ++installed;
        ppu_register_function(0x011DE390ull, acvd_fast_func_011DE390);
    }
    if (s_acvd_011DDD7C) {
        if (patch_x64_entry(lookup_fn(t, count, 0x011DE490ull), acvd_fast_func_011DE490)) ++installed;
        ppu_register_function(0x011DE490ull, acvd_fast_func_011DE490);
    }
    if (s_acvd_011DD6F8) {
        if (patch_x64_entry(lookup_fn(t, count, 0x011DE590ull), acvd_fast_func_011DE590)) ++installed;
        ppu_register_function(0x011DE590ull, acvd_fast_func_011DE590);
    }
    if (s_acvd_01A6A2B4 && s_acvd_01A65324 && s_acvd_00CB5884) {
        if (patch_x64_entry(lookup_fn(t, count, 0x00CAC598ull), acvd_fast_func_00CAC598)) ++installed;
        ppu_register_function(0x00CAC598ull, acvd_fast_func_00CAC598);
    }
    if (installed > 0) {
        std::fprintf(stderr, "[overedv-acvd] installed %d DrawThread/MainThread native fast-path detour(s) (%s)\n",
                     installed, sku.serial);
    }
}

} // namespace acv::perf_hooks
