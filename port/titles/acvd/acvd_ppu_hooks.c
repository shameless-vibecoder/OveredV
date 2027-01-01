/*
 * Armored Core: Verdict Day (BLUS31194 v01.02) - native PPU leaf & early-out hooks.
 *
 * Wired via ppu_lifter.py --native-hook:
 *   0x0018225C=acv_hook_ppu_memcpy
 *   0x01A64B14=acvd_hook_scene_cull_frustum
 *   0x01A5AD34=acvd_hook_world_frustum_rebuild
 *   0x01A55C34=acvd_hook_garage_frustum
 *   0x00F8EAF8=acvd_hook_aabb_empty_00f8eaf8
 *   0x00F805C0=acvd_hook_hg_push_matrix_00f805c0
 *   0x011DD6F8=acvd_hook_layer_filter_common
 *   0x011DDA30=acvd_hook_layer_filter_common
 *   0x011DDD7C=acvd_hook_layer_filter_common
 *   0x011DE290=acvd_hook_bucket_empty
 *   0x011DE390=acvd_hook_bucket_empty
 *   0x011DE490=acvd_hook_bucket_empty
 *   0x011DE590=acvd_hook_bucket_empty
 *
 * Game-specific addresses live here in port/titles/acvd/ so ps3recomp/ stays
 * game-agnostic. Compiled in freestanding mode inside overedvd_game.{so,dll}
 * (no host libc <math.h> / <stdio.h> dependencies).
 */

#define PPU_VM_INLINE 1
#include <stdint.h>
#include <string.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#ifndef __builtin_expect
#define __builtin_expect(x, v) (x)
#endif
#endif
#if defined(__SSE4_1__)
#include <immintrin.h>
#endif
#include "ps3emu/ppu_lift.h"
#include "ps3emu/ps3_knob.h"

#define ACVD_ASPECT_MAILBOX_MAGIC   0x41435644u
#define ACVD_ASPECT_MAILBOX_OFF     0x70FC0u
#define ACVD_RD_HOLE_OFF            0x2008u
#ifndef OVERED_SKU_GARAGE_FRUSTUM_LR
#define OVERED_SKU_GARAGE_FRUSTUM_LR 0x0065E068u
#endif
#define ACVD_GARAGE_FRUSTUM_LR      OVERED_SKU_GARAGE_FRUSTUM_LR

static inline uint32_t acvd_bswap32(uint32_t v)
{
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}

static inline uint64_t acvd_atomic_load_u64(const void* ptr)
{
#if defined(_MSC_VER) && !defined(__clang__)
    return (uint64_t)_InterlockedCompareExchange64((volatile long long*)ptr, 0, 0);
#else
    return __atomic_load_n((const uint64_t*)ptr, __ATOMIC_ACQUIRE);
#endif
}

static int acvd_read_target_aspect(float* out_ar)
{
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t hole = g_vm_inl_rd_hole;
    if (!vm_base || hole < 0x10000u || hole > 0xCFF00000u || (hole & 0xFFFFu) != ACVD_RD_HOLE_OFF)
        return 0;
    const uint32_t mbox = (hole - ACVD_RD_HOLE_OFF) + ACVD_ASPECT_MAILBOX_OFF;
    /* Single 8-byte aligned atomic acquire load prevents torn magic/aspect reads. */
    const uint64_t packed = acvd_atomic_load_u64(vm_base + mbox);
    const uint32_t magic = acvd_bswap32((uint32_t)(packed & 0xFFFFFFFFull));
    if (magic != ACVD_ASPECT_MAILBOX_MAGIC)
        return 0;
    const uint32_t bits = acvd_bswap32((uint32_t)(packed >> 32));
    float ar = 0.0f;
    memcpy(&ar, &bits, sizeof(ar));
    if (!(ar >= 1.15f && ar <= 3.70f))
        return 0;
    *out_ar = ar;
    return 1;
#else
    (void)out_ar;
    return 0;
#endif
}

/* Idempotent widescreen cull-width computation: derives target pixel width
 * directly from height * target_ar whenever the incoming buffer has a
 * widescreen-class aspect (1.15..3.70), leaving 1:1 shadow/cubemap passes
 * completely untouched. */
static uint32_t acvd_compute_cull_width(uint32_t orig_w, uint32_t orig_h, float target_ar)
{
    if (orig_w < 160u || orig_w > 16384u || orig_h < 120u || orig_h > 4320u)
        return orig_w;
    const float buf_ar = (float)orig_w / (float)orig_h;
    if (!(buf_ar >= 1.15f && buf_ar <= 3.70f))
        return orig_w;
    double scaled = (double)orig_h * (double)target_ar + 0.5;
    if (scaled < 16.0) scaled = 16.0;
    if (scaled > 16384.0) scaled = 16384.0;
    return (uint32_t)scaled;
}

/* 0x01A64B14: TOC stub -> func_00F91088 (DLFrustum::BuildPerspective). */
int acvd_hook_scene_cull_frustum(ppu_context* ctx)
{
    float target_ar = 0.0f;
    if (!acvd_read_target_aspect(&target_ar))
        return 0;
    const uint32_t orig_w = (uint32_t)ctx->gpr[8];
    const uint32_t orig_h = (uint32_t)ctx->gpr[9];
    const uint32_t new_w = acvd_compute_cull_width(orig_w, orig_h, target_ar);
    if (new_w != orig_w) {
        ctx->gpr[8] = (uint64_t)new_w;
    }
    return 0;
}

/* 0x01A5AD34: TOC stub -> func_00F91934 (DLFrustum::RebuildFromSelf). */
int acvd_hook_world_frustum_rebuild(ppu_context* ctx)
{
    float target_ar = 0.0f;
    if (!acvd_read_target_aspect(&target_ar))
        return 0;
    const uint32_t frustum = (uint32_t)ctx->gpr[3];
    if (frustum < 0x00010000u || frustum > 0xDFFFFFA8u || (frustum & 3u) != 0u)
        return 0;
    const uint32_t orig_w = vm_read32(frustum + 0x4Cu);
    const uint32_t orig_h = vm_read32(frustum + 0x50u);
    const uint32_t new_w = acvd_compute_cull_width(orig_w, orig_h, target_ar);
    if (new_w != orig_w) {
        vm_write32(frustum + 0x4Cu, new_w);
    }
    return 0;
}

/* 0x01A55C34: TOC stub -> func_00F91088 (DLFrustum::BuildPerspective). */
int acvd_hook_garage_frustum(ppu_context* ctx)
{
    if ((uint32_t)ctx->lr != ACVD_GARAGE_FRUSTUM_LR)
        return 0;
    float target_ar = 0.0f;
    if (!acvd_read_target_aspect(&target_ar))
        return 0;
    const uint32_t orig_w = (uint32_t)ctx->gpr[8];
    const uint32_t orig_h = (uint32_t)ctx->gpr[9];
    const uint32_t new_w = acvd_compute_cull_width(orig_w, orig_h, target_ar);
    if (new_w != orig_w) {
        ctx->gpr[8] = (uint64_t)new_w;
    }
    return 0;
}

static int acvd_ppu_memcpy_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_PPU_MEMCPY", 1));
    return on;
}

static int acvd_ppu_fast_hooks_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("ACV_PPU_FAST_HOOKS", 1));
    return on;
}

#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
static inline int acvd_inl_rd_range(uint32_t ea, uint32_t len)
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

/* 0x0018225C: Cell SDK memcpy(r3=dst, r4=src, r5=len) -> r3=(uint32_t)dst. */
int acv_hook_ppu_memcpy(ppu_context* ctx)
{
    if (!acvd_ppu_memcpy_on()) return 0;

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
    if (__builtin_expect(!acvd_inl_rd_range(src, len), 0))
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

/* 0x00F8EAF8: ACVD Dantelion2 6-plane frustum-vs-OBB/AABB test (exact twin of ACV 0x0020FEF8).
 * Evaluates in SSE4.1 registers without allocating the 0x770 stack frame, saving r24..r31,
 * spilling vr[20..31], or calling func_00F8E98C four times:
 *   1) Entry empty/sentinel AABB check (vperm(vr[2], perm) > vperm(vr[3], perm) on XYZ)
 *   2) View-Z OBB near/far plane test against [r3+0x44] and [r3+0x48]
 *   3) All 4 side frustum planes at [r3+0x60], [r3+0x70], [r3+0x80], [r3+0x90]
 * Returns 1 with r3=0 (culled), r3=2 (all_in), or r3=1 (ctr_in || single-axis cross),
 * falling back to lifted corner-refinement tail (return 0) only on the <0.5% exterior
 * multi-axis straddle edge case. */
int acvd_hook_aabb_empty_00f8eaf8(ppu_context* ctx)
{
    if (__builtin_expect(!acvd_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    if (__builtin_expect(!acvd_inl_rd_range(toc - 0x664Cu, 4u), 0)) return 0;
    const uint32_t perm_ea = vm_read32(toc - 0x664Cu) & ~0xFu;
    if (__builtin_expect(!acvd_inl_rd_range(perm_ea, 16u), 0)) return 0;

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

    if (__builtin_expect(acvd_inl_rd_range(toc - 0x665Cu, 0x28u), 1)) {
        const uint32_t frustum_ea = (uint32_t)ctx->gpr[3];
        const uint32_t mat_base   = (uint32_t)ctx->gpr[4] & ~0xFu;
        const uint32_t ea_half    = vm_read32(toc - 0x6638u) & ~0xFu;
        const uint32_t ea_zero    = vm_read32(toc - 0x6650u) & ~0xFu;
        const uint32_t ea_mask    = vm_read32(toc - 0x6654u) & ~0xFu;
        const uint32_t ea_sel     = vm_read32(toc - 0x6658u) & ~0xFu;
        const uint32_t ea_one     = vm_read32(toc - 0x665Cu) & ~0xFu;
        if (__builtin_expect((frustum_ea & 3u) == 0u &&
                             acvd_inl_rd_range(frustum_ea + 0x44u, 0x5Cu) &&
                             acvd_inl_rd_range(mat_base, 0x40u) &&
                             acvd_inl_rd_range(ea_half, 16u) &&
                             acvd_inl_rd_range(ea_zero, 16u) &&
                             acvd_inl_rd_range(ea_mask, 16u) &&
                             acvd_inl_rd_range(ea_sel, 16u) &&
                             acvd_inl_rd_range(ea_one, 16u), 1)) {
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
        memcpy(&u0, t0, 4); u0 = acvd_bswap32(u0); memcpy(&f0, &u0, 4);
        memcpy(&u1, t1, 4); u1 = acvd_bswap32(u1); memcpy(&f1, &u1, 4);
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

/* 0x00F805C0: ACVD HighGraphics 64-byte matrix command-ring packet emitter.
 * Fast-paths contiguous ring insertion without allocating a 0x90 stack frame;
 * falls back cleanly (return 0) on ring wrap or sleep (0x012CA184). */
int acvd_hook_hg_push_matrix_00f805c0(ppu_context* ctx)
{
    if (__builtin_expect(!acvd_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t toc = (uint32_t)ctx->gpr[2];
    if (__builtin_expect(!acvd_inl_rd_range(toc - 0x6A48u, 8u), 0)) return 0;
    const uint32_t r29    = vm_read32(toc - 0x6A48u);
    const uint32_t r4_ptr = vm_read32(toc - 0x6A44u);
    const uint32_t src_ea = (uint32_t)ctx->gpr[5] & ~0xFu;
    if (__builtin_expect(!acvd_inl_rd_range(r29, 0x84u) || !acvd_inl_rd_range(src_ea, 64u), 0))
        return 0;

    const uint32_t put    = vm_read32(r29 + 0x80u);
    const uint32_t end_ea = vm_read32(r29 + 0x14u);
    const uint32_t get_ea = vm_read32(r29 + 0x00u);
    if (__builtin_expect((put & 0xFu) != 0u || put > 0xFFFFFFFFu - 0x50u, 0))
        return 0;
    const uint32_t next_put = put + 0x50u;
    if (__builtin_expect(!(end_ea > next_put) || (put < get_ea && get_ea <= next_put), 0))
        return 0;
    if (__builtin_expect(!vm_inl_wr(r4_ptr), 0))
        return 0;
    uint8_t* const ring_dst = vm_st_run((uint64_t)put, 0x50u);
    if (__builtin_expect(!ring_dst, 0))
        return 0;

    vm_run_put32(vm_base + r4_ptr, next_put);
    vm_run_put32(ring_dst + 0x04u, 0u);
    vm_run_put32(ring_dst + 0x00u, 0x4013u);
    memcpy(ring_dst + 0x10u, vm_base + src_ea, 64u);
    PPU_FENCE(acq_rel);
    /* Commit through vm_write32 so SPU_0001's GETLLAR reservation on r29 is
     * notified properly even when r29's 128-byte line bit is set in g_spu_coh_bitmap. */
    vm_write32((uint64_t)(r29 + 0x80u), next_put);
    return 1;
#else
    (void)ctx;
    return 0;
#endif
}

/* 0x011DD6F8 / 0x011DDA30 / 0x011DDD7C: ACVD Dantelion2 1024-bit (128-byte)
 * render-layer bitmask filter + draw submitters.
 * In ACVD, pass_ea+0x6C holds the pass slot and pass_ea+0x58 points directly to
 * the 128-byte pass layer bitmask (no virtual call required). When the mesh slot
 * pointer is NULL or the 1024-bit layer masks are disjoint, returns r3=0 immediately
 * without allocating the 0xC0 guest stack frame or saving r25..r31. */
int acvd_hook_layer_filter_common(ppu_context* ctx)
{
    if (__builtin_expect(!acvd_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t node_ea = (uint32_t)ctx->gpr[3];
    const uint32_t pass_ea = (uint32_t)ctx->gpr[4];
    if (__builtin_expect(!acvd_inl_rd_range(pass_ea + 0x58u, 0x18u), 0))
        return 0;
    uint32_t slot = vm_read32(pass_ea + 0x6Cu);
    if (slot > 2u) slot = 3u;
    const uint32_t slot_ptr_ea = node_ea + (slot << 2) + 0x18u;
    if (__builtin_expect(!acvd_inl_rd_range(slot_ptr_ea, 4u), 0))
        return 0;
    if (vm_read32(slot_ptr_ea) == 0u) {
        ctx->gpr[3] = 0;
        return 1;
    }

    const uint32_t mask_a = vm_read32(pass_ea + 0x58u);
    const uint32_t mask_b = node_ea + 0x68u;
    if (__builtin_expect(!acvd_inl_rd_range(mask_a, 128u) || !acvd_inl_rd_range(mask_b, 128u), 0))
        return 0;

    const uint8_t* const pa = vm_base + mask_a;
    const uint8_t* const pb = vm_base + mask_b;
#if defined(__SSE4_1__)
    __m128i acc = _mm_and_si128(_mm_loadu_si128((const __m128i*)(pa + 0)),
                                _mm_loadu_si128((const __m128i*)(pb + 0)));
    for (int k = 1; k < 8; ++k) {
        acc = _mm_or_si128(acc,
            _mm_and_si128(_mm_loadu_si128((const __m128i*)(pa + k * 16)),
                          _mm_loadu_si128((const __m128i*)(pb + k * 16))));
    }
    if (_mm_testz_si128(acc, acc)) {
        ctx->gpr[3] = 0;
        return 1;
    }
#else
    for (unsigned k = 0; k < 16u; ++k) {
        uint64_t a, b;
        memcpy(&a, pa + k * 8u, 8u);
        memcpy(&b, pb + k * 8u, 8u);
        if ((a & b) != 0ULL)
            return 0;
    }
    ctx->gpr[3] = 0;
    return 1;
#endif
#else
    (void)ctx;
#endif
    return 0;
}

/* 0x011DE290 / 0x011DE390 / 0x011DE490 / 0x011DE590: ACVD scene render-bucket dispatchers.
 * Instant early-out when [r3 + 4] == 0 or [[r3 + 4] + 0x10] == 0. */
int acvd_hook_bucket_empty(ppu_context* ctx)
{
    if (__builtin_expect(!acvd_ppu_fast_hooks_on(), 0)) return 0;
#if defined(PPU_VM_INLINE) && !defined(PPU_VM_NO_INLINE)
    const uint32_t bucket_ea = (uint32_t)ctx->gpr[3];
    if (__builtin_expect(!acvd_inl_rd_range(bucket_ea + 4u, 4u), 0)) return 0;
    const uint32_t hdr_ea = vm_read32(bucket_ea + 0x04u);
    if (hdr_ea == 0u)
        return 1;
    if (__builtin_expect(!acvd_inl_rd_range(hdr_ea + 0x10u, 4u), 0)) return 0;
    if (vm_read32(hdr_ea + 0x10u) == 0u)
        return 1;
#else
    (void)ctx;
#endif
    return 0;
}
