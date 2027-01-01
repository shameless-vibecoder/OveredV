/* Unit tests for port/titles/acvd/acvd_ppu_hooks.c (BLUS31194 frustum native hooks). */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ps3emu/ppu_lift.h"

/* Host runtime symbols expected by PPU_VM_INLINE in acvd_ppu_hooks.c */
uint8_t* vm_base = NULL;
unsigned g_vm_inl_rd_lim = 0;
unsigned g_vm_inl_wr_lim = 0;
unsigned g_vm_inl_rd_hole = 0;
uint8_t* g_spu_resv_lines = NULL;
struct { int v; unsigned stk_lim; unsigned stk_run; unsigned st_run; } g_spu_coh_armed_line = {0, 0, 0, 1};
unsigned char g_spu_coh_bitmap[4096];

uint8_t  vm_read8(uint64_t a)  { return vm_base[(uint32_t)a]; }
uint16_t vm_read16(uint64_t a) { uint16_t v; memcpy(&v, vm_base + (uint32_t)a, 2); return __builtin_bswap16(v); }
uint32_t vm_read32(uint64_t a) { uint32_t v; memcpy(&v, vm_base + (uint32_t)a, 4); return __builtin_bswap32(v); }
uint64_t vm_read64(uint64_t a) { uint64_t v; memcpy(&v, vm_base + (uint32_t)a, 8); return __builtin_bswap64(v); }
void vm_write8(uint64_t a, uint8_t v)   { vm_base[(uint32_t)a] = v; }
void vm_write16(uint64_t a, uint16_t v) { v = __builtin_bswap16(v); memcpy(vm_base + (uint32_t)a, &v, 2); }
void vm_write32(uint64_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + (uint32_t)a, &v, 4); }
void vm_write64(uint64_t a, uint64_t v) { v = __builtin_bswap64(v); memcpy(vm_base + (uint32_t)a, &v, 8); }
int  g_vm_st_run_off = 0;

int acvd_hook_scene_cull_frustum(ppu_context* ctx);
int acvd_hook_world_frustum_rebuild(ppu_context* ctx);
int acvd_hook_garage_frustum(ppu_context* ctx);
int acvd_hook_aabb_empty_00f8eaf8(ppu_context* ctx);
int acvd_hook_hg_push_matrix_00f805c0(ppu_context* ctx);
int acvd_hook_layer_filter_common(ppu_context* ctx);
int acvd_hook_bucket_empty(ppu_context* ctx);
int acv_hook_aabb_empty_0020fef8(ppu_context* ctx);
int acv_hook_null_r4_0105b188(ppu_context* ctx);

static uint32_t f2u(float f)
{
    uint32_t u = 0;
    memcpy(&u, &f, 4);
    return u;
}

static void write_mbox(uint32_t hle_base, uint32_t magic, float ar)
{
    vm_write32(hle_base + 0x70FC0u, magic);
    vm_write32(hle_base + 0x70FC4u, f2u(ar));
}

int main(void)
{
    const uint32_t kVmSize = 0x200000u;
    const uint32_t kHleBase = 0x100000u;
    vm_base = (uint8_t*)calloc(1, kVmSize);
    assert(vm_base != NULL);
    g_vm_inl_rd_lim = kVmSize - 0x10000u;
    g_vm_inl_wr_lim = kVmSize - 0x10000u;
    g_vm_inl_rd_hole = kHleBase + 0x2008u;

    ppu_context ctx;
    memset(&ctx, 0, sizeof(ctx));

    /* 1. Uninitialized mailbox (magic != 0x41435644): must be a safe no-op */
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1280u);

    /* 2. 32:9 scene cull frustum (0x01A64B14): scales 1280x720 -> 2560x720 */
    write_mbox(kHleBase, 0x41435644u, 32.0f / 9.0f);
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 2560u);

    /* 3. 16:10 scene cull frustum: scales 1280x720 -> 1152x720 */
    write_mbox(kHleBase, 0x41435644u, 1.6f);
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1152u);

    /* 4. 1:1 shadow buffer passes through untouched */
    ctx.gpr[8] = 1024u;
    ctx.gpr[9] = 1024u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1024u);

    /* 5. World frustum rebuild (0x01A5AD34) is idempotent and tracks live F10 aspect switches */
    const uint32_t frustum_ea = 0x050000u;
    vm_write32(frustum_ea + 0x4Cu, 1280u);
    vm_write32(frustum_ea + 0x50u, 720u);
    ctx.gpr[3] = frustum_ea;

    write_mbox(kHleBase, 0x41435644u, 32.0f / 9.0f);
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);
    assert(vm_read32(frustum_ea + 0x4Cu) == 2560u);
    /* Second call on reused frustum (loc_00A0FB2C path) stays 2560, never compounds to 5120! */
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);
    assert(vm_read32(frustum_ea + 0x4Cu) == 2560u);
    /* Live switch back to 16:9 resets 2560 -> 1280 */
    write_mbox(kHleBase, 0x41435644u, 16.0f / 9.0f);
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);
    assert(vm_read32(frustum_ea + 0x4Cu) == 1280u);

    /* 6. Garage frustum (0x01A55C34): ONLY scales when lr == 0x0065E068 */
    write_mbox(kHleBase, 0x41435644u, 1.6f);
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    ctx.lr = 0x00A32050u; /* deferred render-thread caller: MUST NOT shrink hardware viewport! */
    assert(acvd_hook_garage_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1280u);

    ctx.lr = 0x0065E068u; /* Garage caller: scales cleanly */
    assert(acvd_hook_garage_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1152u);

    /* 7. Bounds hardening: wrap-around hole and near-0xE0000000 frustum must safely no-op */
    g_vm_inl_rd_hole = 0xFFFF2008u;
    ctx.gpr[8] = 1280u;
    ctx.gpr[9] = 720u;
    assert(acvd_hook_scene_cull_frustum(&ctx) == 0);
    assert(ctx.gpr[8] == 1280u);
    g_vm_inl_rd_hole = kHleBase + 0x2008u;

    ctx.gpr[3] = 0xDFFFFFB0u; /* +0x50 would overflow 0xE0000000 */
    assert(acvd_hook_world_frustum_rebuild(&ctx) == 0);

    /* 8. Empty/inverted AABB early-out (0x00F8EAF8) */
    const uint32_t toc_ea  = 0x060000u;
    const uint32_t perm_ea = 0x061000u;
    vm_write32(toc_ea - 0x664Cu, perm_ea);
    for (uint32_t i = 0; i < 16u; ++i) vm_base[perm_ea + i] = (uint8_t)i;
    ctx.gpr[2] = toc_ea;
    /* min = (10, -5, 0), max = (5, 5, 5) -> lane 0 min > max -> culled (r3=0, returns 1) */
    uint32_t min0 = __builtin_bswap32(f2u(10.0f)), min1 = __builtin_bswap32(f2u(-5.0f)), min2 = __builtin_bswap32(f2u(0.0f));
    uint32_t max0 = __builtin_bswap32(f2u(5.0f)),  max1 = __builtin_bswap32(f2u(5.0f)),  max2 = __builtin_bswap32(f2u(5.0f));
    memcpy(&ctx.vr[2].w[0], &min0, 4); memcpy(&ctx.vr[2].w[1], &min1, 4); memcpy(&ctx.vr[2].w[2], &min2, 4);
    memcpy(&ctx.vr[3].w[0], &max0, 4); memcpy(&ctx.vr[3].w[1], &max1, 4); memcpy(&ctx.vr[3].w[2], &max2, 4);
    ctx.gpr[3] = 99u;
    assert(acvd_hook_aabb_empty_00f8eaf8(&ctx) == 1);
    assert(ctx.gpr[3] == 0u);
    /* min = (1, -5, 0), max = (5, 5, 5) -> valid AABB -> returns 0 to run lifted frustum body */
    min0 = __builtin_bswap32(f2u(1.0f));
    memcpy(&ctx.vr[2].w[0], &min0, 4);
    ctx.gpr[3] = 99u;
    assert(acvd_hook_aabb_empty_00f8eaf8(&ctx) == 0);
    assert(ctx.gpr[3] == 99u);

    /* 9. 1024-bit layer filter (0x011DD6F8 / 0x011DDA30 / 0x011DDD7C) & bucket_empty */
    const uint32_t node_ea = 0x070000u;
    const uint32_t pass_ea = 0x071000u;
    const uint32_t mask_a  = 0x072000u;
    vm_write32(pass_ea + 0x6Cu, 1u);
    vm_write32(pass_ea + 0x58u, mask_a);
    vm_write32(node_ea + 0x1Cu, 0x073000u); /* slot 1 non-null */
    memset(vm_base + mask_a, 0, 128);
    memset(vm_base + node_ea + 0x68u, 0, 128);
    vm_base[mask_a + 120] = 0x04u;
    vm_base[node_ea + 0x68u + 120] = 0x08u; /* disjoint */
    ctx.gpr[3] = node_ea;
    ctx.gpr[4] = pass_ea;
    assert(acvd_hook_layer_filter_common(&ctx) == 1);
    assert(ctx.gpr[3] == 0u);
    vm_base[node_ea + 0x68u + 120] = 0x0Cu; /* intersecting */
    ctx.gpr[3] = node_ea;
    assert(acvd_hook_layer_filter_common(&ctx) == 0);

    const uint32_t bkt_ea = 0x074000u;
    vm_write32(bkt_ea + 0x04u, 0u);
    ctx.gpr[3] = bkt_ea;
    assert(acvd_hook_bucket_empty(&ctx) == 1);

    /* 10. HighGraphics 64-byte matrix packet push (0x00F805C0) */
    const uint32_t hg_ring_ctl = 0x080000u;
    const uint32_t hg_r4_ptr   = 0x080200u;
    const uint32_t hg_buf      = 0x081000u;
    const uint32_t hg_src_mat  = 0x082000u;
    vm_write32(toc_ea - 0x6A48u, hg_ring_ctl);
    vm_write32(toc_ea - 0x6A44u, hg_r4_ptr);
    vm_write32(hg_ring_ctl + 0x00u, hg_buf);
    vm_write32(hg_ring_ctl + 0x14u, hg_buf + 0x200u);
    vm_write32(hg_ring_ctl + 0x80u, hg_buf);
    for (uint32_t i = 0; i < 16u; ++i) vm_write32(hg_src_mat + i * 4u, 0x11223300u + i);
    ctx.gpr[2] = toc_ea;
    ctx.gpr[5] = hg_src_mat;
    assert(acvd_hook_hg_push_matrix_00f805c0(&ctx) == 1);
    assert(vm_read32(hg_ring_ctl + 0x80u) == hg_buf + 0x50u);
    assert(vm_read32(hg_r4_ptr) == hg_buf + 0x50u);
    assert(vm_read32(hg_buf + 0x00u) == 0x4013u);
    assert(vm_read32(hg_buf + 0x04u) == 0u);
    assert(vm_read32(hg_buf + 0x10u) == 0x11223300u);

    /* Also succeeds when SPU_0001 holds a GETLLAR reservation bit on hg_ring_ctl+0x80 */
    {
        const uint32_t resv_line = (hg_ring_ctl + 0x80u) >> 7;
        g_spu_coh_armed_line.v = 1;
        g_spu_coh_bitmap[resv_line >> 3] |= (unsigned char)(1u << (resv_line & 7u));
        assert(acvd_hook_hg_push_matrix_00f805c0(&ctx) == 1);
        assert(vm_read32(hg_ring_ctl + 0x80u) == hg_buf + 0xA0u);
        assert(vm_read32(hg_buf + 0x50u) == 0x4013u);
        g_spu_coh_bitmap[resv_line >> 3] = 0;
        g_spu_coh_armed_line.v = 0;
    }

    /* 11. ACV 0x0020FEF8 & ACVD 0x00F8EAF8 full 6-plane OBB frustum evaluation */
    {
        const uint32_t acv_toc  = 0x090000u;
        const uint32_t acv_r30  = 0x0A0000u;
        const uint32_t acvd_toc = 0x098000u;
        const uint32_t c_perm   = 0x0A1000u;
        const uint32_t c_half   = 0x0A1010u;
        const uint32_t c_zero   = 0x0A1020u;
        const uint32_t c_mask   = 0x0A1030u;
        const uint32_t c_sel    = 0x0A1040u;
        const uint32_t c_one    = 0x0A1050u;
        const uint32_t acv_frus = 0x0A2000u;
        const uint32_t acv_mat  = 0x0A3000u;

        vm_write32(acv_toc - 0x7EE8u, acv_r30);
        vm_write32(acv_r30 - 0x7F84u, c_perm);
        vm_write32(acv_r30 - 0x7F74u, c_half);
        vm_write32(acv_r30 - 0x7F88u, c_zero);
        vm_write32(acv_r30 - 0x7F8Cu, c_mask);
        vm_write32(acv_r30 - 0x7F90u, c_sel);
        vm_write32(acv_r30 - 0x7F94u, c_one);

        vm_write32(acvd_toc - 0x664Cu, c_perm);
        vm_write32(acvd_toc - 0x6638u, c_half);
        vm_write32(acvd_toc - 0x6650u, c_zero);
        vm_write32(acvd_toc - 0x6654u, c_mask);
        vm_write32(acvd_toc - 0x6658u, c_sel);
        vm_write32(acvd_toc - 0x665Cu, c_one);

        for (uint32_t i = 0; i < 16u; ++i) vm_base[c_perm + i] = (uint8_t)i;
        for (uint32_t i = 0; i < 4u; ++i) {
            vm_write32(c_half + i * 4u, f2u(0.5f));
            vm_write32(c_zero + i * 4u, f2u(0.0f));
            vm_write32(c_mask + i * 4u, i < 3u ? f2u(1.0f) : f2u(0.0f));
            vm_write32(c_sel  + i * 4u, i < 3u ? 0xFFFFFFFFu : 0u);
            vm_write32(c_one  + i * 4u, f2u(1.0f));
        }

        /* Identity view matrix with translation (0, 0, 50) */
        memset(vm_base + acv_mat, 0, 0x40u);
        vm_write32(acv_mat + 0x00u, f2u(1.0f));
        vm_write32(acv_mat + 0x14u, f2u(1.0f));
        vm_write32(acv_mat + 0x28u, f2u(1.0f));
        vm_write32(acv_mat + 0x38u, f2u(50.0f));
        vm_write32(acv_mat + 0x3Cu, f2u(1.0f));

        /* Frustum near_z = 1.0f, far_z = 100.0f, and 4 side planes x <= 40, x >= -40, y <= 40, y >= -40:
         * P0 = (+1, 0, 0, -40), P1 = (-1, 0, 0, -40), P2 = (0, +1, 0, -40), P3 = (0, -1, 0, -40) */
        memset(vm_base + acv_frus, 0, 0xB0u);
        vm_write32(acv_frus + 0x44u, f2u(1.0f));
        vm_write32(acv_frus + 0x48u, f2u(100.0f));
        vm_write32(acv_frus + 0x60u, f2u( 1.0f)); vm_write32(acv_frus + 0x6Cu, f2u(-40.0f));
        vm_write32(acv_frus + 0x70u, f2u(-1.0f)); vm_write32(acv_frus + 0x7Cu, f2u(-40.0f));
        vm_write32(acv_frus + 0x84u, f2u( 1.0f)); vm_write32(acv_frus + 0x8Cu, f2u(-40.0f));
        vm_write32(acv_frus + 0x94u, f2u(-1.0f)); vm_write32(acv_frus + 0x9Cu, f2u(-40.0f));

        /* Local AABB [-10, +10]^3 -> ctr=(0,0,50), hext=(10,10,10) -> COMPLETELY INSIDE (returns 1, r3=2) */
        for (int k = 0; k < 3; ++k) {
            uint32_t mn = __builtin_bswap32(f2u(-10.0f));
            uint32_t mx = __builtin_bswap32(f2u( 10.0f));
            memcpy(&ctx.vr[2].w[k], &mn, 4);
            memcpy(&ctx.vr[3].w[k], &mx, 4);
        }
        ctx.gpr[4] = acv_mat;

        ctx.gpr[2] = acv_toc;  ctx.gpr[3] = acv_frus;
        assert(acv_hook_aabb_empty_0020fef8(&ctx) == 1 && ctx.gpr[3] == 2u);
        ctx.gpr[2] = acvd_toc; ctx.gpr[3] = acv_frus;
        assert(acvd_hook_aabb_empty_00f8eaf8(&ctx) == 1 && ctx.gpr[3] == 2u);

        /* ctr_z = -15.0f -> ctr_z + rad_z = -5.0f < near_z (1.0f) -> CULLED (returns 1, r3=0) */
        vm_write32(acv_mat + 0x38u, f2u(-15.0f));
        ctx.gpr[2] = acv_toc;  ctx.gpr[3] = acv_frus;
        assert(acv_hook_aabb_empty_0020fef8(&ctx) == 1 && ctx.gpr[3] == 0u);
        ctx.gpr[2] = acvd_toc; ctx.gpr[3] = acv_frus;
        assert(acvd_hook_aabb_empty_00f8eaf8(&ctx) == 1 && ctx.gpr[3] == 0u);

        /* ctr_z = -5.0f -> straddles ONLY near plane (z_cross=1, x_cross=0, y_cross=0) -> INTERSECTING (returns 1, r3=1) */
        vm_write32(acv_mat + 0x38u, f2u(-5.0f));
        ctx.gpr[2] = acv_toc;  ctx.gpr[3] = acv_frus;
        assert(acv_hook_aabb_empty_0020fef8(&ctx) == 1 && ctx.gpr[3] == 1u);
        ctx.gpr[2] = acvd_toc; ctx.gpr[3] = acv_frus;
        assert(acvd_hook_aabb_empty_00f8eaf8(&ctx) == 1 && ctx.gpr[3] == 1u);

        /* ctr = (55, 0, 50) -> dist_x = 15 > rad_x (10) -> SIDE PLANE CULLED (returns 1, r3=0) */
        vm_write32(acv_mat + 0x38u, f2u(50.0f));
        vm_write32(acv_mat + 0x30u, f2u(55.0f));
        ctx.gpr[2] = acv_toc;  ctx.gpr[3] = acv_frus;
        assert(acv_hook_aabb_empty_0020fef8(&ctx) == 1 && ctx.gpr[3] == 0u);
        ctx.gpr[2] = acvd_toc; ctx.gpr[3] = acv_frus;
        assert(acvd_hook_aabb_empty_00f8eaf8(&ctx) == 1 && ctx.gpr[3] == 0u);

        /* ctr = (45, 45, 50) -> ctr_in=0 AND straddles BOTH X and Y planes (x_cross=1, y_cross=1, sum=2)
         * -> MUST return 0 to defer to lifted corner-refinement tail! */
        vm_write32(acv_mat + 0x30u, f2u(45.0f));
        vm_write32(acv_mat + 0x34u, f2u(45.0f));
        ctx.gpr[2] = acv_toc;  ctx.gpr[3] = acv_frus;
        assert(acv_hook_aabb_empty_0020fef8(&ctx) == 0 && ctx.gpr[3] == acv_frus);
        ctx.gpr[2] = acvd_toc; ctx.gpr[3] = acv_frus;
        assert(acvd_hook_aabb_empty_00f8eaf8(&ctx) == 0 && ctx.gpr[3] == acv_frus);
    }

    /* 12. ACV 0x0105B188 fast layer-mask & active-list early-out */
    {
        const uint32_t slot_ea = 0x0B0000u;
        const uint32_t list_ea = 0x0B1000u;
        vm_write32(slot_ea + 0x00u, 1u);
        vm_write32(slot_ea + 0x04u, 0x02u);
        vm_write32(list_ea + 0x04u, 0x04u); /* disjoint layer mask */
        vm_write32(list_ea + 0x08u, 0u);    /* mode = 0 (not in {1,2,3}) */
        vm_write32(list_ea + 0x4Cu, 0u);    /* n = 0 */
        ctx.gpr[4] = slot_ea;
        ctx.gpr[5] = list_ea;
        assert(acv_hook_null_r4_0105b188(&ctx) == 1);

        /* Tracked in active list -> must return 0 so lifted body removes it */
        vm_write32(list_ea + 0x4Cu, 1u);
        vm_write32(list_ea + 0x0Cu, slot_ea);
        assert(acv_hook_null_r4_0105b188(&ctx) == 0);
    }

    free(vm_base);
    printf("ALL ACVD PPU HOOKS TESTS PASSED!\n");
    return 0;
}
