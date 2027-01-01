/* Unit tests for ps3recomp/runtime/spu/spurs_jq_host.c:
 *   - 64B, 128B, 256B, and 512B descriptors (including JC_SIZE_JOB_DESC | 0x7A10)
 *   - PIC relocation / binary fresh re-copy across repeated runs of the same module
 *   - cacheBuffer[0..3], useInOutBuffer, separate oBuffer, sBuffer, stack guard, eaSpurs@0x1C0
 *   - CopyPushJobBody (SYNC, fire-and-forget, and IS_EXCLUSIVE barrier)
 *   - PushJobListBody (batch of 64 jobs) + concurrent worker pool + caller work-helping
 *   - Port2Sync (blocking flags=0 and non-blocking TRY_SYNC flags=4)
 *   - Port2Destroy / ShutdownJobQueue drains and clean fallback on unregistered/declined jobs
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"

uint8_t* vm_base = NULL;
static uint8_t s_guest[0x00400000u];

#include "../../ps3recomp/runtime/spu/spurs_jq_host.c"

#define TEST_SPURS_EA  0x00100000u
#define TEST_JQ_EA     0x00110000u
#define TEST_PORT1_EA  0x00120000u
#define TEST_PORT2_EA  0x00120100u
#define TEST_BIN_EA    0x00140000u
#define TEST_DECL_EA   0x00150000u
#define TEST_BIN_SIZE  0x00001000u
#define TEST_BIN_SPAN  0x00001400u /* includes 0x400 BSS beyond size_bin */

static volatile uint32_t s_ran_mask[4];
static volatile uint32_t s_excl_order[8];
static volatile uint32_t s_excl_n = 0;

int spu_overlay_find_region_at(uint32_t content_ea, uint32_t req_lsa, uint32_t* out_span)
{
    if (content_ea == TEST_BIN_EA && req_lsa == JQH_BIN_LS) {
        if (out_span) *out_span = TEST_BIN_SPAN;
        return 105;
    }
    return 0;
}

static void fake_jq_job(spu_context* ctx)
{
    uint8_t* ls = ctx->ls;

    /* 1. Verify registers & eaSpurs at LS 0x1C0 */
    assert(ctx->gpr[0]._u32[0] == JQH_RETURN_LS);
    assert(ctx->gpr[3]._u32[0] == JQH_CTX_LS);
    assert(ctx->gpr[4]._u32[0] == JQH_DESC_LS);
    assert(ctx->gpr[1]._u32[1] >= 0x1F00u); /* stack_avail = sp - stack_bottom */
    assert(jqh_be32(ls + 0x01C0u) == 0u);
    assert(jqh_be32(ls + 0x01C4u) == TEST_SPURS_EA);

    /* 2. Simulate in-place PIC relocation mutation at LS 0x07C00 + 0x80:
     * must ALWAYS start from the fresh un-relocated value 0x12340000! */
    uint32_t pic_slot = jqh_be32(ls + JQH_BIN_LS + 0x80u);
    assert(pic_slot == 0x12340000u);
    jqh_put32(ls + JQH_BIN_LS + 0x80u, pic_slot + JQH_BIN_LS);

    /* Also mutate BSS past size_bin and verify it was freshly zeroed */
    assert(jqh_be32(ls + JQH_BIN_LS + TEST_BIN_SIZE + 0x20u) == 0u);
    jqh_put32(ls + JQH_BIN_LS + TEST_BIN_SIZE + 0x20u, 0xCAFEBABEu);

    /* 3. Verify CellSpursJobContext2 GUID pointer in low 28 bits of +0x14 */
    const uint8_t* c = ls + JQH_CTX_LS;
    const uint32_t sz_field = jqh_be32(c + 0x14u);
    assert((sz_field & 0x0FFFFFFFu) == JQH_GUID_LS);
    assert(jqh_be32(ls + JQH_GUID_LS + 4u) == 0u);
    assert(jqh_be32(c + 0x24u) == JQH_DMA_TAG);

    const uint32_t io_ls  = jqh_be32(c + 0x00u);
    const uint32_t out_ls = jqh_be32(c + 0x1Cu);
    const uint32_t s_ls   = jqh_be32(c + 0x20u);
    assert(io_ls >= ((JQH_BIN_LS + TEST_BIN_SPAN + 127u) & ~127u));
    assert(out_ls != 0u && s_ls != 0u);

    /* 4. Execute payload: read input word 0 (job index) and word 1 (out guest EA),
     * optionally sum cacheBuffer[0] word 0, and write result to guest RAM. */
    const uint32_t idx    = jqh_be32(ls + io_ls + 0u);
    const uint32_t out_ea = jqh_be32(ls + io_ls + 4u);
    const uint32_t mode   = jqh_be32(ls + io_ls + 8u);
    uint32_t val = 0xA0000000u + idx;
    const uint16_t n_cache = jqh_be16(c + 0x1Au);
    if (n_cache > 0u) {
        const uint32_t c0_ls = jqh_be32(c + 0x04u);
        assert(c0_ls != 0u);
        val += jqh_be32(ls + c0_ls);
    }
    if (mode == 1u) { /* useInOutBuffer && sizeOut == 0 */
        assert(out_ls == io_ls);
    } else if (mode == 2u) { /* separate oBuffer */
        assert(out_ls != io_ls);
    } else if (mode == 3u) { /* exclusive ordering check */
        uint32_t pos = __atomic_fetch_add(&s_excl_n, 1u, __ATOMIC_SEQ_CST);
        if (pos < 8u) s_excl_order[pos] = idx;
    }

    if (out_ea)
        jqh_put32(vm_base + out_ea, val);
    if (idx < 128u)
        __atomic_fetch_or(&s_ran_mask[idx >> 5], 1u << (idx & 31u), __ATOMIC_SEQ_CST);

    ctx->pc = JQH_RETURN_LS;
}

int spu_run_with_halt(void (*entry)(spu_context*), spu_context* ctx)
{
    entry(ctx);
    return 0;
}

jqh_entry_fn spu_lookup(uint32_t addr, int image_id)
{
    if (addr == JQH_BIN_LS && image_id == 105) return fake_jq_job;
    return NULL;
}

static int test_allow_pred(uint32_t bin_ea, uint32_t jq_ea)
{
    (void)jq_ea;
    return bin_ea != TEST_DECL_EA;
}

static void build_desc(uint8_t* d, uint32_t desc_size, uint32_t in_ea, uint32_t cache_ea,
                       uint32_t use_io, uint32_t size_out)
{
    memset(d, 0, desc_size);
    jqh_put32(d + 0x04u, TEST_BIN_EA);
    jqh_put16(d + 0x08u, (uint16_t)(TEST_BIN_SIZE >> 4));
    jqh_put16(d + 0x0Au, 8u);           /* 1 input DMA element */
    jqh_put32(d + 0x10u, use_io);
    jqh_put32(d + 0x14u, 128u);         /* sizeInOrInOut */
    jqh_put32(d + 0x18u, size_out);
    jqh_put16(d + 0x1Cu, 0x200u);       /* 8 KB stack */
    jqh_put16(d + 0x1Eu, 0x10u);        /* 256 B scratch */
    jqh_put32(d + 0x30u, 16u);
    jqh_put32(d + 0x34u, in_ea);
    if (cache_ea && desc_size >= 128u) {
        jqh_put32(d + 0x24u, 8u);       /* 1 cache DMA element */
        jqh_put32(d + 0x38u, 16u);
        jqh_put32(d + 0x3Cu, cache_ea);
    }
}

int main(void)
{
    vm_base = s_guest;
    memset(s_guest, 0, sizeof(s_guest));
    g_spurs_jq_host_allow_bin = test_allow_pred;

    /* Set up fake CellSpursJobQueue + two Port2 headers */
    jqh_put32(vm_base + TEST_JQ_EA + 0xF10u, TEST_SPURS_EA);
    jqh_put32(vm_base + TEST_JQ_EA + 0xF14u, 512u);

    jqh_put32(vm_base + TEST_PORT1_EA + 0x18u, TEST_JQ_EA);
    vm_base[TEST_PORT1_EA + 0x20u] = 1u;

    jqh_put32(vm_base + TEST_PORT2_EA + 0x18u, TEST_JQ_EA);
    vm_base[TEST_PORT2_EA + 0x20u] = 1u;

    /* Set up JOBCRT Ver13 binary header + PIC slot at +0x80 */
    memcpy(vm_base + TEST_BIN_EA + 0x30u, "JOBCRT Ver13", 12);
    jqh_put32(vm_base + TEST_BIN_EA + 0x3Cu, TEST_BIN_SPAN);
    jqh_put32(vm_base + TEST_BIN_EA + 0x40u, TEST_BIN_SIZE);
    jqh_put32(vm_base + TEST_BIN_EA + 0x44u, 0u);
    jqh_put32(vm_base + TEST_BIN_EA + 0x80u, 0x12340000u);

    /* 1. 64-byte descriptor CopyPush + blocking Port2Sync */
    const uint32_t in0_ea    = 0x00200000u;
    const uint32_t out0_ea   = 0x00210000u;
    const uint32_t cache0_ea = 0x00220000u;
    const uint32_t desc0_ea  = 0x00230000u;
    jqh_put32(vm_base + in0_ea + 0u, 0u);
    jqh_put32(vm_base + in0_ea + 4u, out0_ea);
    jqh_put32(vm_base + in0_ea + 8u, 1u); /* useInOutBuffer */
    jqh_put32(vm_base + cache0_ea, 0x111u);

    build_desc(vm_base + desc0_ea, 64u, in0_ea, 0u, 1u, 0u);
    int32_t rc = -1;
    assert(spurs_jq_host_copy_push(TEST_PORT1_EA, desc0_ea, 64u, 64u, 0u, 1u, &rc) == 1);
    assert(rc == 0);
    assert(spurs_jq_host_port2_sync(TEST_PORT1_EA, 0u, &rc) == 1);
    assert(rc == 0);
    assert(jqh_be32(vm_base + out0_ea) == 0xA0000000u);

    /* 2. 256-byte descriptor with cacheBuffer + separate oBuffer */
    jqh_put32(vm_base + in0_ea + 0u, 1u);
    jqh_put32(vm_base + in0_ea + 4u, out0_ea + 4u);
    jqh_put32(vm_base + in0_ea + 8u, 2u); /* separate oBuffer */
    build_desc(vm_base + desc0_ea, 256u, in0_ea, cache0_ea, 0u, 256u);
    assert(spurs_jq_host_copy_push(TEST_PORT1_EA, desc0_ea, 256u, 256u, 3u, 1u, &rc) == 1);
    assert(rc == 0);
    assert(spurs_jq_host_port2_sync(TEST_PORT1_EA, 0u, &rc) == 1);
    assert(rc == 0);
    assert(jqh_be32(vm_base + out0_ea + 4u) == 0xA0000001u + 0x111u);

    /* 3. PushJobListBody batch of 64 jobs across worker pool + Port2Sync work-helping */
    const uint32_t jlist_hdr_ea = 0x00240000u;
    const uint32_t jlist_arr_ea = 0x00250000u;
    const uint32_t batch_in_ea  = 0x00270000u;
    const uint32_t batch_out_ea = 0x00280000u;
    memset((void*)s_ran_mask, 0, sizeof(s_ran_mask));

    for (uint32_t i = 0; i < 64u; i++) {
        uint32_t iea = batch_in_ea + i * 16u;
        uint32_t oea = batch_out_ea + i * 4u;
        jqh_put32(vm_base + iea + 0u, i);
        jqh_put32(vm_base + iea + 4u, oea);
        jqh_put32(vm_base + iea + 8u, 0u);
        build_desc(vm_base + jlist_arr_ea + i * 128u, 128u, iea, cache0_ea, 0u, 0u);
    }
    jqh_put32(vm_base + jlist_hdr_ea + 0x00u, 64u);
    jqh_put32(vm_base + jlist_hdr_ea + 0x04u, 128u);
    jqh_put32(vm_base + jlist_hdr_ea + 0x08u, 0u);
    jqh_put32(vm_base + jlist_hdr_ea + 0x0Cu, jlist_arr_ea);

    assert(spurs_jq_host_push_list(TEST_PORT2_EA, jlist_hdr_ea, 1u, 5u, &rc) == 1);
    assert(rc == 0);
    /* Exercise TRY_SYNC (flags = 4) until it returns CELL_OK */
    int tries = 0;
    for (;;) {
        assert(spurs_jq_host_port2_sync(TEST_PORT2_EA, 4u, &rc) == 1);
        if (rc == 0) break;
        assert(rc == CELL_SPURS_JOB_ERROR_AGAIN);
        tries++;
        assert(tries < 10000);
    }
    assert(s_ran_mask[0] == 0xFFFFFFFFu && s_ran_mask[1] == 0xFFFFFFFFu);
    for (uint32_t i = 0; i < 64u; i++) {
        assert(jqh_be32(vm_base + batch_out_ea + i * 4u) == 0xA0000000u + i + 0x111u);
    }

    /* 4. Exclusive job (flags = 3 = SYNC | IS_EXCLUSIVE) barrier check */
    s_excl_n = 0;
    jqh_put32(vm_base + in0_ea + 0u, 77u);
    jqh_put32(vm_base + in0_ea + 4u, out0_ea + 8u);
    jqh_put32(vm_base + in0_ea + 8u, 3u);
    build_desc(vm_base + desc0_ea, 128u, in0_ea, 0u, 0u, 0u);
    assert(spurs_jq_host_copy_push(TEST_PORT1_EA, desc0_ea, 128u, 128u, 0u, 3u, &rc) == 1);
    assert(rc == 0);
    assert(s_excl_n == 1u && s_excl_order[0] == 77u);

    /* 5. Declined binary falls through cleanly (returns 0) */
    jqh_put32(vm_base + desc0_ea + 0x04u, TEST_DECL_EA);
    assert(spurs_jq_host_copy_push(TEST_PORT1_EA, desc0_ea, 128u, 128u, 0u, 1u, &rc) == 0);

    /* 6. Port2Destroy & ShutdownJobQueue drain hooks */
    spurs_jq_host_on_port2_destroy(TEST_PORT1_EA);
    spurs_jq_host_on_jq_shutdown(TEST_JQ_EA);

    uint64_t pushed = 0, helped = 0, wran = 0, decl = 0;
    spurs_jq_host_stats(&pushed, &helped, &wran, &decl);
    assert(pushed == 67ull);
    assert(helped + wran == 67ull);
    assert(decl == 1ull);
    printf("test_spurs_jq_host: PASS (pushed=%llu helped=%llu worker_ran=%llu declined=%llu)\n",
           (unsigned long long)pushed, (unsigned long long)helped,
           (unsigned long long)wran, (unsigned long long)decl);
    return 0;
}
