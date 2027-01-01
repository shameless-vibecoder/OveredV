/*
 * Armored Core V (BLUS30516 01.03) - native PPU leaf & early-out hooks.
 *
 * Wired via ppu_lifter.py --native-hook:
 *   0x0016BE94=acv_hook_ppu_memcpy
 *   0x0020FEF8=acv_hook_aabb_empty_0020fef8
 *   0x006CED08=acv_hook_hg_matrix5_006ced08
 *   0x010CCC60=acv_hook_bucket_empty
 *   0x010CD218=acv_hook_bucket_empty
 *   0x010CD7E8=acv_hook_bucket_empty
 *   0x010CE0F8=acv_hook_bucket_empty
 *   0x0105B188=acv_hook_null_r4_0105b188
 *   0x01057A10=acv_hook_zero_r6_01057a10
 *
 * Game-specific addresses live here in port/ so ps3recomp/ stays game-agnostic.
 * Compiled in freestanding mode inside overedv_game.{so,dll} (zero host STL
 * dependencies and zero external lifted-function symbols).
 *
 * Live knobs:
 *   ACV_PPU_MEMCPY=0|1      (default 1) native memcpy fast path for 0x0016BE94
 *   ACV_PPU_FAST_HOOKS=0|1  (default 1) DrawThread/MainThread cull & ring fast paths
 */

#define PPU_VM_INLINE 1
#include <stdint.h>
#include <string.h>
#if defined(__SSE4_1__)
#include <immintrin.h>
#endif
#include "ps3emu/ppu_lift.h"
#include "ps3emu/ps3_knob.h"

#if defined(_MSC_VER) && !defined(__clang__)
#ifndef __builtin_expect
#define __builtin_expect(x, v) (x)
#endif
#endif

#if !defined(__SSE4_1__)
static inline uint32_t acv_bswap32(uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_bswap32(v);
#else
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
#endif
}
#endif

static int acv_ppu_memcpy_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_PPU_MEMCPY", 1));
    return on;
}

static int acv_ppu_fast_hooks_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_PPU_FAST_HOOKS", 1));
    return on;
}

#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
static inline int acv_inl_rd_range(uint32_t ea, uint32_t len)
{
    if (len == 0u) return 1;
    const uint32_t last = ea + len - 1u;
    if (last < ea) return 0;
    if (!(ea - 0x10000u < g_vm_inl_rd_lim && last - 0x10000u < g_vm_inl_rd_lim))
        return 0;
    if (g_vm_inl_rd_hole >= ea && g_vm_inl_rd_hole <= last)
        return 0;
    return 1;
}
#endif

/* 0x0016BE94: Cell SDK memcpy(r3=dst, r4=src, r5=len) -> r3=(uint32_t)dst. */
int acv_hook_ppu_memcpy(ppu_context* ctx)
{
    if (!acv_ppu_memcpy_on()) return 0;

    const uint32_t dst = (uint32_t)ctx->gpr[3];
    const uint32_t src = (uint32_t)ctx->gpr[4];
    const uint64_t len64 = ctx->gpr[5];

    if (len64 == 0u) {
        ctx->gpr[3] = (uint64_t)dst;
        return 1;
    }
    if (__builtin_expect(len64 > 0x04000000ULL, 0))
        return 0;

    const uint32_t len = (uint32_t)len64;
    if (__builtin_expect(dst + len < dst || src + len < src, 0))
        return 0;
    if (dst == src) {
        ctx->gpr[3] = (uint64_t)dst;
        return 1;
    }
    if (__builtin_expect(dst < src + len && src < dst + len, 0))
        return 0;

#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    if (__builtin_expect(!acv_inl_rd_range(src, len), 0))
        return 0;

    uint8_t* const dp = vm_st_run((uint64_t)dst, len);
    if (__builtin_expect(!dp, 0))
        return 0;

    memcpy(dp, vm_base + src, len);
    ctx->gpr[3] = (uint64_t)dst;
    return 1;
#else
    (void)dst; (void)src; (void)len;
    return 0;
#endif
}

/* 0x0020FEF8: Dantelion2 6-plane frustum-vs-OBB/AABB test (#1 hottest PPU function).
 * Evaluates in SSE4.1 registers without allocating the 1,904-byte (0x770) stack frame,
 * saving r23..r31, spilling vr[20..31], or calling func_0020FD74 four times:
 *   1) Entry empty/sentinel AABB check (vperm(vr[2], perm) > vperm(vr[3], perm) on XYZ)
 *   2) View-Z OBB near/far plane test against [r3+0x44] and [r3+0x48]
 *   3) All 4 side frustum planes at [r3+0x60], [r3+0x70], [r3+0x80], [r3+0x90]
 * Returns 1 with r3=0 (culled), r3=2 (all_in), or r3=1 (ctr_in || single-axis cross),
 * falling back to lifted corner-refinement tail (return 0) only on the <0.5% exterior
 * multi-axis straddle edge case. */
int acv_hook_aabb_empty_0020fef8(ppu_context* ctx)
{
    if (__builtin_expect(!acv_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    if (__builtin_expect(!acv_inl_rd_range(toc - 0x7EE8u, 4u), 0)) return 0;
    const uint32_t r30 = vm_read32(toc - 0x7EE8u);
    if (__builtin_expect(!acv_inl_rd_range(r30 - 0x7F94u, 0x24u), 0)) return 0;
    const uint32_t perm_ea = vm_read32(r30 - 0x7F84u) & ~0xFu;
    if (__builtin_expect(!acv_inl_rd_range(perm_ea, 16u), 0)) return 0;

#if defined(__SSE4_1__)
    const __m128i bswap = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    const __m128i p_raw = _mm_and_si128(
        _mm_loadu_si128((const __m128i*)(vm_base + perm_ea)),
        _mm_set1_epi8(0x0F));
    const __m128i ctrl_le = _mm_shuffle_epi8(p_raw, bswap);
    const __m128i raw_v2  = _mm_loadu_si128((const __m128i*)&ctx->vr[2]);
    const __m128i raw_v3  = _mm_loadu_si128((const __m128i*)&ctx->vr[3]);
    const __m128 f_min = _mm_castsi128_ps(_mm_shuffle_epi8(raw_v2, ctrl_le));
    const __m128 f_max = _mm_castsi128_ps(_mm_shuffle_epi8(raw_v3, ctrl_le));
    if ((_mm_movemask_ps(_mm_cmpgt_ps(f_min, f_max)) & 0x7) != 0) {
        ctx->gpr[3] = 0;
        return 1;
    }

    const uint32_t frustum_ea = (uint32_t)ctx->gpr[3];
    const uint32_t mat_base   = (uint32_t)ctx->gpr[4] & ~0xFu;
    const uint32_t ea_half    = vm_read32(r30 - 0x7F74u) & ~0xFu;
    const uint32_t ea_zero    = vm_read32(r30 - 0x7F88u) & ~0xFu;
    const uint32_t ea_mask    = vm_read32(r30 - 0x7F8Cu) & ~0xFu;
    const uint32_t ea_sel     = vm_read32(r30 - 0x7F90u) & ~0xFu;
    const uint32_t ea_one     = vm_read32(r30 - 0x7F94u) & ~0xFu;
    if (__builtin_expect((frustum_ea & 3u) == 0u &&
                         acv_inl_rd_range(frustum_ea + 0x44u, 0x5Cu) &&
                         acv_inl_rd_range(mat_base, 0x40u) &&
                         acv_inl_rd_range(ea_half, 16u) &&
                         acv_inl_rd_range(ea_zero, 16u) &&
                         acv_inl_rd_range(ea_mask, 16u) &&
                         acv_inl_rd_range(ea_sel, 16u) &&
                         acv_inl_rd_range(ea_one, 16u), 1)) {
        const __m128 neg0  = _mm_set1_ps(-0.0f);
        const __m128 v2    = _mm_castsi128_ps(_mm_shuffle_epi8(raw_v2, bswap));
        const __m128 v3    = _mm_castsi128_ps(_mm_shuffle_epi8(raw_v3, bswap));
        const __m128 vhalf = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + ea_half)), bswap));
        const __m128 vzero = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + ea_zero)), bswap));
        const __m128 vmask = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + ea_mask)), bswap));
        const __m128 vsel  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + ea_sel)),  bswap));
        const __m128 vone  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + ea_one)),  bswap));
        const __m128 row0  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + mat_base + 0x00u)), bswap));
        const __m128 row1  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + mat_base + 0x10u)), bswap));
        const __m128 row2  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + mat_base + 0x20u)), bswap));
        const __m128 row3  = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + mat_base + 0x30u)), bswap));

        const __m128 hext  = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(v3, v2), vhalf), neg0);
        const __m128 ctr0  = _mm_add_ps(_mm_mul_ps(_mm_add_ps(v2, v3), vhalf), neg0);
        const __m128 ctr   = _mm_or_ps(_mm_and_ps(vsel, ctr0), _mm_andnot_ps(vsel, vone));

        const __m128 e0    = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(hext, hext, _MM_SHUFFLE(0, 0, 0, 0)), row0), neg0);
        const __m128 e1    = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(hext, hext, _MM_SHUFFLE(1, 1, 1, 1)), row1), neg0);
        const __m128 e2    = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(hext, hext, _MM_SHUFFLE(2, 2, 2, 2)), row2), neg0);
        const __m128 t02_l = _mm_unpacklo_ps(e0, e2);
        const __m128 t1z_l = _mm_unpacklo_ps(e1, vzero);
        const __m128 t02_h = _mm_unpackhi_ps(e0, e2);
        const __m128 t1z_h = _mm_unpackhi_ps(e1, vzero);
        const __m128 ex    = _mm_unpacklo_ps(t02_l, t1z_l);
        const __m128 ey    = _mm_unpackhi_ps(t02_l, t1z_l);
        const __m128 ez    = _mm_unpacklo_ps(t02_h, t1z_h);
        const __m128 ew    = _mm_unpackhi_ps(t02_h, t1z_h);

        const __m128 rvec  = _mm_add_ps(_mm_mul_ps(vmask, _mm_andnot_ps(neg0, ez)), neg0);
        const __m128 rsum0 = _mm_add_ps(rvec, _mm_shuffle_ps(rvec, rvec, _MM_SHUFFLE(1, 0, 3, 2)));
        const float  rad_z = _mm_cvtss_f32(_mm_add_ss(rsum0, _mm_shuffle_ps(rsum0, rsum0, _MM_SHUFFLE(1, 1, 1, 1))));

        const __m128 tx     = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(ctr, ctr, _MM_SHUFFLE(0, 0, 0, 0)), row0), neg0);
        const __m128 ty     = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(ctr, ctr, _MM_SHUFFLE(1, 1, 1, 1)), row1), neg0);
        const __m128 txz    = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(ctr, ctr, _MM_SHUFFLE(2, 2, 2, 2)), row2), tx);
        const __m128 tyw    = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(ctr, ctr, _MM_SHUFFLE(3, 3, 3, 3)), row3), ty);
        const __m128 cview  = _mm_add_ps(txz, tyw);
        const __m128 cview1 = _mm_or_ps(_mm_and_ps(vsel, cview), _mm_andnot_ps(vsel, vone));
        const float  ctr_z  = _mm_cvtss_f32(_mm_shuffle_ps(cview, cview, _MM_SHUFFLE(2, 2, 2, 2)));

        const uint32_t near_u = vm_read32(frustum_ea + 0x44u);
        const uint32_t far_u  = vm_read32(frustum_ea + 0x48u);
        float near_z, far_z;
        memcpy(&near_z, &near_u, 4);
        memcpy(&far_z,  &far_u,  4);

        if ((near_z - rad_z) > ctr_z || ctr_z > (far_z + rad_z)) {
            ctx->gpr[3] = 0;
            return 1;
        }

        uint32_t ctr_in  = 1u;
        uint32_t all_in  = 1u;
        uint32_t z_cross = 0u;
        uint32_t x_cross = 0u;
        uint32_t y_cross = 0u;

        if ((near_z + rad_z) > ctr_z) {
            all_in  = 0u;
            z_cross = 1u;
            if (near_z > ctr_z) ctr_in = 0u;
        }
        if (ctr_z > (far_z - rad_z)) {
            all_in  = 0u;
            z_cross = 1u;
            if (ctr_z > far_z) ctr_in = 0u;
        }

        const float zero_f = _mm_cvtss_f32(vzero);
        for (uint32_t p = 0u; p < 4u; ++p) {
            const __m128 pl = _mm_castsi128_ps(
                _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(vm_base + frustum_ea + 0x60u + (p << 4))), bswap));
            const __m128 dp   = _mm_add_ps(_mm_mul_ps(pl, cview1), neg0);
            const __m128 ds0  = _mm_add_ps(dp, _mm_shuffle_ps(dp, dp, _MM_SHUFFLE(1, 0, 3, 2)));
            const float  dist = _mm_cvtss_f32(_mm_add_ss(ds0, _mm_shuffle_ps(ds0, ds0, _MM_SHUFFLE(1, 1, 1, 1))));

            const __m128 px0  = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(pl, pl, _MM_SHUFFLE(0, 0, 0, 0)), ex), neg0);
            const __m128 py0  = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(pl, pl, _MM_SHUFFLE(1, 1, 1, 1)), ey), neg0);
            const __m128 pxz  = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(pl, pl, _MM_SHUFFLE(2, 2, 2, 2)), ez), px0);
            const __m128 pyw  = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(pl, pl, _MM_SHUFFLE(3, 3, 3, 3)), ew), py0);
            const __m128 pdot = _mm_andnot_ps(neg0, _mm_add_ps(pxz, pyw));
            const __m128 prm  = _mm_add_ps(_mm_mul_ps(vmask, pdot), neg0);
            const __m128 prs0 = _mm_add_ps(prm, _mm_shuffle_ps(prm, prm, _MM_SHUFFLE(1, 0, 3, 2)));
            const float  rad  = _mm_cvtss_f32(_mm_add_ss(prs0, _mm_shuffle_ps(prs0, prs0, _MM_SHUFFLE(1, 1, 1, 1))));

            if (dist > rad) {
                ctx->gpr[3] = 0;
                return 1;
            }
            if (dist >= (zero_f - rad)) {
                all_in = 0u;
                if (p < 2u) x_cross = 1u;
                else        y_cross = 1u;
                if (dist > zero_f) ctr_in = 0u;
            }
        }

        if (all_in != 0u) {
            ctx->gpr[3] = 2;
            return 1;
        }
        if (ctr_in != 0u || (z_cross + x_cross + y_cross) == 1u) {
            ctx->gpr[3] = 1;
            return 1;
        }
    }
#else
    const uint8_t* const p = vm_base + perm_ea;
    const uint8_t* const b_min = ctx->vr[2].b;
    const uint8_t* const b_max = ctx->vr[3].b;
    for (int lane = 0; lane < 3; ++lane) {
        uint8_t t0[4], t1[4];
        for (int k = 0; k < 4; ++k) {
            const uint8_t idx = p[lane * 4 + k] & 0x0Fu;
            t0[k] = b_min[idx];
            t1[k] = b_max[idx];
        }
        uint32_t u0, u1;
        float f0, f1;
        memcpy(&u0, t0, 4); u0 = acv_bswap32(u0); memcpy(&f0, &u0, 4);
        memcpy(&u1, t1, 4); u1 = acv_bswap32(u1); memcpy(&f1, &u1, 4);
        if (f0 > f1) {
            ctx->gpr[3] = 0;
            return 1;
        }
    }
#endif
#else
    (void)ctx;
#endif
    return 0;
}

static void acv_mul_mat4_be(uint8_t out_be[64], const uint8_t m0_be[64], const uint8_t rhs_be[64])
{
#if defined(__SSE4_1__)
    const __m128i bswap = _mm_set_epi8(12, 13, 14, 15, 8, 9, 10, 11, 4, 5, 6, 7, 0, 1, 2, 3);
    const __m128 r0 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(rhs_be +  0)), bswap));
    const __m128 r1 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(rhs_be + 16)), bswap));
    const __m128 r2 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(rhs_be + 32)), bswap));
    const __m128 r3 = _mm_castsi128_ps(_mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(rhs_be + 48)), bswap));
    const __m128 neg0 = _mm_set1_ps(-0.0f);

    for (int i = 0; i < 4; ++i) {
        const __m128 m = _mm_castsi128_ps(
            _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(m0_be + i * 16)), bswap));
        const __m128 s0 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(0, 0, 0, 0));
        const __m128 s1 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(1, 1, 1, 1));
        const __m128 s2 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(2, 2, 2, 2));
        const __m128 s3 = _mm_shuffle_ps(m, m, _MM_SHUFFLE(3, 3, 3, 3));
        __m128 acc = _mm_add_ps(_mm_mul_ps(s0, r0), neg0);
        acc = _mm_add_ps(_mm_mul_ps(s1, r1), acc);
        acc = _mm_add_ps(_mm_mul_ps(s2, r2), acc);
        acc = _mm_add_ps(_mm_mul_ps(s3, r3), acc);
        _mm_storeu_si128((__m128i*)(out_be + i * 16),
                         _mm_shuffle_epi8(_mm_castps_si128(acc), bswap));
    }
#else
    float m0[4][4], r[4][4];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            uint32_t u0, ur;
            memcpy(&u0, m0_be + i * 16 + j * 4, 4); u0 = acv_bswap32(u0); memcpy(&m0[i][j], &u0, 4);
            memcpy(&ur, rhs_be + i * 16 + j * 4, 4); ur = acv_bswap32(ur); memcpy(&r[i][j], &ur, 4);
        }
    }
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            float acc = (m0[i][0] * r[0][j]) + (-0.0f);
            acc = (m0[i][1] * r[1][j]) + acc;
            acc = (m0[i][2] * r[2][j]) + acc;
            acc = (m0[i][3] * r[3][j]) + acc;
            uint32_t uo;
            memcpy(&uo, &acc, 4);
            uo = acv_bswap32(uo);
            memcpy(out_be + i * 16 + j * 4, &uo, 4);
        }
    }
#endif
}

/* 0x006CED08: HighGraphics 5-matrix command-ring emitter (DrawThread).
 * Instant early-out when [r3+4]==0; SSE4.1 5-packet push when the ring has
 * contiguous space for 5 * 0x50 = 0x190 bytes; zero-mutation fallback (return 0)
 * when the ring wraps or requires guest sleep (0x0127DF34). */
int acv_hook_hg_matrix5_006ced08(ppu_context* ctx)
{
    if (__builtin_expect(!acv_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t obj = (uint32_t)ctx->gpr[3];
    if (__builtin_expect(!acv_inl_rd_range(obj + 4u, 4u), 0)) return 0;
    if (vm_read32(obj + 0x04u) == 0u)
        return 1;

    const uint32_t m_base = (obj + 0x10u) & ~0xFu;
    if (__builtin_expect(!acv_inl_rd_range(m_base, 0x100u), 0)) return 0;

    const uint32_t toc = (uint32_t)ctx->gpr[2];
    if (__builtin_expect(!acv_inl_rd_range(toc - 0x7380u, 4u), 0)) return 0;
    const uint32_t r30 = vm_read32(toc - 0x7380u);
    if (__builtin_expect(!acv_inl_rd_range(r30 - 0x7FA0u, 8u), 0)) return 0;
    const uint32_t r27 = vm_read32(r30 - 0x7FA0u);
    const uint32_t r25 = vm_read32(r30 - 0x7F9Cu);
    if (__builtin_expect(!acv_inl_rd_range(r27, 0x84u), 0)) return 0;

    uint32_t put          = vm_read32(r27 + 0x80u);
    const uint32_t end_ea = vm_read32(r27 + 0x14u);
    const uint32_t get_ea = vm_read32(r27 + 0x00u);
    if (__builtin_expect((put & 0xFu) != 0u || put > 0xFFFFFFFFu - 0x190u, 0))
        return 0;
    const uint32_t final_put = put + 0x190u;
    if (__builtin_expect(!(end_ea > final_put) || (put < get_ea && get_ea <= final_put), 0))
        return 0;
    if (__builtin_expect(!vm_inl_wr(r25), 0))
        return 0;
    uint8_t* ring_dst = vm_st_run((uint64_t)put, 0x190u);
    if (__builtin_expect(!ring_dst, 0))
        return 0;

    const uint8_t* const m0_be = vm_base + ((obj + 0x10u) & ~0xFu);
    const uint8_t* const a_be  = vm_base + ((obj + 0x50u) & ~0xFu);
    const uint8_t* const b_be  = vm_base + ((obj + 0x90u) & ~0xFu);
    const uint8_t* const c_be  = vm_base + ((obj + 0xD0u) & ~0xFu);

    uint8_t m1_be[64];
    uint8_t m2_be[64];
    acv_mul_mat4_be(m1_be, m0_be, a_be);
    acv_mul_mat4_be(m2_be, m0_be, b_be);

    const uint32_t cmds[5] = { 0x3Cu, 0x40u, 0x44u, 0x4Cu, 0x50u };
    const uint8_t* const mats[5] = { m1_be, m2_be, m0_be, c_be, a_be };
    for (int k = 0; k < 5; ++k) {
        const uint32_t next_put = put + 0x50u;
        vm_run_put32(vm_base + r25, next_put);
        vm_run_put32(ring_dst + 0x04u, cmds[k]);
        vm_run_put32(ring_dst + 0x00u, 0x4013u);
        memcpy(ring_dst + 0x10u, mats[k], 64u);
        PPU_FENCE(acq_rel);
        vm_write32((uint64_t)(r27 + 0x80u), next_put);
        put = next_put;
        ring_dst += 0x50u;
    }
    return 1;
#else
    (void)ctx;
    return 0;
#endif
}

/* 0x010CCC60 / 0x010CD218 / 0x010CD7E8 / 0x010CE0F8: Scene render-bucket dispatchers.
 * Skips allocating the 0xC0/0xD0 stack frame and saving 10-12 GPRs when the bucket
 * header is NULL or empty ([hdr + 0x10] == 0). */
int acv_hook_bucket_empty(ppu_context* ctx)
{
    if (__builtin_expect(!acv_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t bucket_ea = (uint32_t)ctx->gpr[3];
    if (__builtin_expect(!acv_inl_rd_range(bucket_ea + 4u, 4u), 0)) return 0;
    const uint32_t hdr_ea = vm_read32(bucket_ea + 0x04u);
    if (hdr_ea == 0u)
        return 1;
    if (__builtin_expect(!acv_inl_rd_range(hdr_ea + 0x10u, 4u), 0)) return 0;
    if (vm_read32(hdr_ea + 0x10u) == 0u)
        return 1;
#else
    (void)ctx;
#endif
    return 0;
}

/* 0x0105B188: Tight per-slot render item check (void return).
 * Skips saving r24..r31 + lr (88 B) and allocating 0x1A0 stack frame when [r4] == 0
 * or when mode not in {1,2,3}, layer masks [r5+4] & [r4+4] == 0, and r4 is not tracked
 * in the active list at [r5+0x0C .. +4*n). */
int acv_hook_null_r4_0105b188(ppu_context* ctx)
{
    if (__builtin_expect(!acv_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t r4 = (uint32_t)ctx->gpr[4];
    if (__builtin_expect(!acv_inl_rd_range(r4, 8u), 0)) return 0;
    if (vm_read32(r4) == 0u)
        return 1;
    const uint32_t r5 = (uint32_t)ctx->gpr[5];
    if (__builtin_expect(acv_inl_rd_range(r5, 0x50u), 1)) {
        const uint32_t mode = vm_read32(r5 + 0x08u);
        if (mode != 1u && mode != 2u && mode != 3u &&
            (vm_read32(r5 + 0x04u) & vm_read32(r4 + 0x04u)) == 0u) {
            const uint32_t n = vm_read32(r5 + 0x4Cu);
            if (n == 0u)
                return 1;
            if (n <= 16u) {
                uint32_t found = 0u;
                for (uint32_t k = 0u; k < n; ++k) {
                    if (vm_read32(r5 + 0x0Cu + k * 4u) == r4) { found = 1u; break; }
                }
                if (!found)
                    return 1;
            }
        }
    }
#else
    (void)ctx;
#endif
    return 0;
}

/* 0x01057A10: Per-batch transform scatter loop.
 * Skips saving r14..r31 + lr (168 B) and allocating 0x1C0 stack frame when count (r6) == 0. */
int acv_hook_zero_r6_01057a10(ppu_context* ctx)
{
    if (__builtin_expect(!acv_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    if ((int32_t)ctx->gpr[6] == 0) {
        const uint32_t r3 = (uint32_t)ctx->gpr[3];
        if (__builtin_expect(!acv_inl_rd_range(r3 + 8u, 4u), 0)) return 0;
        ctx->gpr[3] = (uint64_t)vm_read32(r3 + 0x08u);
        return 1;
    }
#else
    (void)ctx;
#endif
    return 0;
}
