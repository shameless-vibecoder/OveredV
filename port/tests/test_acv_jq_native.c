/* Unit tests for port/acv_jq_native.c: descriptor validation, multi-threaded
 * execution, ring-transaction push-order gate, and queue drain waits. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"

/* Host runtime symbols expected by acv_jq_native.c */
uint8_t* vm_base = NULL;
uint32_t g_gcm_park_ea = 0;

static uint8_t s_guest_mem[0x01A40000u];

typedef void (*mock_fn)(spu_context*);

#include "../acv_jq_native.c"

static unsigned s_order_log[512];
static unsigned s_order_count = 0;

static void fake_edge_job(spu_context* ctx)
{
    /* Read job seq tag stored in descriptor +0x70 (big-endian) */
    const uint32_t tag = jqn_be32(ctx->ls + JQN_DESC_LS + 0x70u);
    /* Simulate staggered work before the ring transaction so threads race */
    if ((tag & 3u) == 0u) sched_yield();
    assert(acv_jqn_alloc_gate(ctx) == 1);
    const unsigned pos = s_order_count++;
    assert(pos < 512u);
    s_order_log[pos] = tag;
    acv_jqn_alloc_done(ctx);
    ctx->pc = JQN_RETURN_LS;
}

int spu_run_with_halt(void (*entry)(spu_context*), spu_context* ctx)
{
    entry(ctx);
    return 0;
}

jqn_fn spu_lookup(uint32_t addr, int image_id)
{
    if (addr == JQN_BIN_LS && image_id == 103) return fake_edge_job;
    return NULL;
}

static void make_valid_desc(uint8_t d[JQN_DESC_SIZE], uint32_t tag)
{
    memset(d, 0, JQN_DESC_SIZE);
    jqn_put32(d + 0x04, JQN_BIN_EA);
    /* sizeBinary >> 4 */
    d[0x08] = (uint8_t)((JQN_BIN_SIZE >> 4) >> 8);
    d[0x09] = (uint8_t)((JQN_BIN_SIZE >> 4) & 0xFFu);
    /* 1 DMA input list entry (8 bytes) */
    d[0x0A] = 0;
    d[0x0B] = 8;
    /* ioBuffer = 256 bytes */
    jqn_put32(d + 0x14, 256u);
    /* stack = 0x2000 (>> 4 = 0x200), scratch = 0x100 (>> 4 = 0x10) */
    d[0x1C] = 0x02; d[0x1D] = 0x00;
    d[0x1E] = 0x00; d[0x1F] = 0x10;
    /* Input DMA list entry 0: 64 bytes at 16-byte aligned EA 0x20000 */
    jqn_put32(d + 0x30, 64u);
    jqn_put32(d + 0x34, 0x20000u);
    /* Tag for test verification */
    jqn_put32(d + 0x70, tag);
}

static void test_desc_validation(void)
{
    uint8_t d[JQN_DESC_SIZE];
    uint32_t top = 0;
    make_valid_desc(d, 0);
    assert(jqn_desc_ok(d, &top) == 1);
    assert(top > JQN_IO_LS && top <= JQN_LIMIT_LS);

    /* Unaligned EA for sz >= 16 must be rejected (prevents lsa overlap in jqn_run) */
    jqn_put32(d + 0x34, 0x20004u);
    assert(jqn_desc_ok(d, &top) == 0);

    /* Sub-16-byte transfer with natural alignment is allowed */
    jqn_put32(d + 0x30, 4u);
    jqn_put32(d + 0x34, 0x20004u);
    assert(jqn_desc_ok(d, &top) == 1);

    /* Out-of-bounds EA rejected */
    jqn_put32(d + 0x34, 0x00001000u);
    assert(jqn_desc_ok(d, &top) == 0);

    /* Wrong binary EA rejected */
    make_valid_desc(d, 0);
    jqn_put32(d + 0x04, JQN_BIN_EA + 0x100u);
    assert(jqn_desc_ok(d, &top) == 0);

    printf("  [PASS] test_desc_validation\n");
}

static void test_multithread_push_order(void)
{
    vm_base = s_guest_mem;
    setenv("ACV_JQ_NATIVE", "4", 1);
    setenv("ACV_JQ_NATIVE_SLEEP", "1", 1);
    setenv("ACV_JQ_NATIVE_DEPTH", "16", 1);

    const unsigned N = 200;
    for (unsigned i = 0; i < N; i++) {
        uint8_t d[JQN_DESC_SIZE];
        make_valid_desc(d, i + 1u);
        int r;
        while ((r = acv_jqn_submit(d, JQN_DESC_SIZE)) == 2) {
            acv_jqn_wait_space(2000u);
        }
        assert(r == 1);
    }

    int spins = 0;
    while (acv_jqn_outstanding() > 0 && ++spins < 2000) {
        acv_jqn_wait_drained(5000u);
    }
    assert(acv_jqn_outstanding() == 0);
    assert(s_order_count == N);
    for (unsigned i = 0; i < N; i++) {
        assert(s_order_log[i] == i + 1u);
    }

    /* Unrelated context is ignored by alloc gate & rsx_parked */
    spu_context other;
    spu_context_init(&other, 99);
    assert(acv_jqn_alloc_gate(&other) == 0);
    assert(acv_jqn_rsx_parked(&other) == 0);

    printf("  [PASS] test_multithread_push_order (%u jobs strictly ordered across 4 threads)\n", N);
}

int main(void)
{
    printf("Running acv_jq_native unit tests...\n");
    test_desc_validation();
    test_multithread_push_order();
    printf("ALL ACV_JQ_NATIVE TESTS PASSED!\n");
    return 0;
}
