/*
 * The taskset line filter of ps3recomp runtime/spu/spu_workload.c never loses
 * a taskset (patches/0079).
 *
 * spu_taskset_line_written() runs for every lock line an SPU commits. It may
 * skip the table of tracked tasksets only when the line cannot be one of
 * them. The filter says so per hash bucket: the bucket is unset, or it names
 * one taskset line and the committed line is a different one and no second
 * taskset ever landed in that bucket. A taskset the filter does not admit
 * would never have its SPU-created tasks started.
 *
 * spu_workload.c is compiled in so the test can read the file-static filter.
 *
 * Build (from the repository root, patched ps3recomp/ checkout):
 *   clang -std=gnu17 -w -Ips3recomp/include -Ips3recomp/runtime/spu -Ips3recomp/runtime/platform \
 *         port/tests/test_spu_taskset_line_filter.c \
 *         ps3recomp/runtime/spu/spu_drain.c ps3recomp/runtime/spu/spu_lockstep.c \
 *         ps3recomp/runtime/spu/spu_coherency.c ps3recomp/runtime/spu/spu_channels.c \
 *         ps3recomp/runtime/spu/spurs_policy.c ps3recomp/runtime/spu/spurs_job.c \
 *         ps3recomp/runtime/spu/spu_tsp_weak.c ps3recomp/runtime/spu/spu_vm_pagemap.c \
 *         ps3recomp/runtime/spu/spurs_policy_blob_weak.c ps3recomp/runtime/spu/spu_interp.c \
 *         ps3recomp/runtime/spu/spu_async_pool.c ps3recomp/runtime/platform/plat_posix.c \
 *         ps3recomp/runtime/platform/win32_compat.c -lpthread -lm -o /tmp/test_spu_taskset_line_filter
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t g_guest_mem[0x02000000];
uint8_t* vm_base = g_guest_mem;

#include "../../ps3recomp/runtime/spu/spu_workload.c"

/* The runtime beyond the SPU layer, stubbed as in ps3recomp's
 * runtime/spu/tests/test_spu_taskset_wake.c. None of it is on this path. */
#include <time.h>
void ppu_resv_break_store(uint64_t ea)                 { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
unsigned long long ps3_ms_now(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)ts.tv_nsec / 1000000ull;
}
uint32_t ppu_vm_size = 0;
uint32_t g_ww_lo = 0xFFFFFFFFu, g_ww_hi = 0;
int      g_resv_store_active = 0;
uint32_t g_barrier_sync_watch = 0;
void (*g_spurs_kernel_hook)(uint32_t) = 0;
uint32_t g_ydkj_spurs_ctx_ea = 0;
uint32_t g_ydkj_real_spurs_ea = 0;
uint32_t g_ydkj_real_taskset_ea = 0;
uint32_t g_ydkj_real_taskid = 0;
void spurs_ef_set_from_spu(uint32_t ea, uint16_t bits) { (void)ea; (void)bits; }
void ydkj_wake_all_event_flags(void)                   { }
uint32_t g_spurs_exitcode_ea = 0;
int  spu_spurs_task_write_exit_code(spu_context* c, uint32_t ea) { (void)c; (void)ea; return 0; }
void spurs_notify_task_completion(void)                { }
void spurs_ef_notify_taskset_round(uint32_t ea)        { (void)ea; }
int  sys_event_queue_receive_host(uint32_t q, void* ev, unsigned ms) { (void)q; (void)ev; (void)ms; return -1; }
void ppu_guard_page_rearm(uint32_t ea, int noaccess)   { (void)ea; (void)noaccess; }
uint32_t spu_thread_bound_queue(uint32_t tid, uint32_t n) { (void)tid; (void)n; return 0; }
uint64_t spurs_pm_build_context(uint8_t* ls, uint32_t taskset_ea, uint32_t taskId,
                                uint32_t spuNum, uint32_t dmaTagId)
{
    (void)ls; (void)taskset_ea; (void)taskId; (void)spuNum; (void)dmaTagId; return 0;
}
uint32_t g_spu_image_src_ea, g_spu_image_ls_start, g_spu_image_span;
void spu_thread_publish_ctx(uint32_t tid, void* ctx)   { (void)tid; (void)ctx; }

static int g_pass, g_fail;
#define CHECK(c, ...) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int admitted(uint32_t line)
{
    const uint32_t b = ts_line_bucket(line);
    return s_ts_lines[b] && (s_ts_line_ea[b] == line || s_ts_line_multi[b]);
}

int main(void)
{
    /* A line in an untouched bucket is rejected. */
    CHECK(!admitted(0x00100000u), "empty filter admitted a line");

    /* One taskset: its own line is admitted, a different line in the same
     * bucket is not (the case that used to scan the table on every commit). */
    const uint32_t a = 0x00030000u;
    uint32_t same_bucket = 0;
    for (uint32_t ea = 0x00040000u; ea < 0x02000000u; ea += 128u)
        if (ea != a && ts_line_bucket(ea) == ts_line_bucket(a)) { same_bucket = ea; break; }
    CHECK(same_bucket != 0, "no colliding line found");
    spu_taskset_created(a);
    CHECK(admitted(a), "taskset line not admitted");
    CHECK(!admitted(same_bucket), "non-taskset line 0x%08X sharing a bucket was admitted", same_bucket);
    CHECK(!s_ts_line_multi[ts_line_bucket(a)], "multi set with one taskset in the bucket");

    /* Creating the same taskset again changes nothing. */
    spu_taskset_created(a);
    CHECK(!s_ts_line_multi[ts_line_bucket(a)], "re-creating a taskset set multi");

    /* A second taskset in the same bucket: both stay admitted. */
    spu_taskset_created(same_bucket);
    CHECK(admitted(a) && admitted(same_bucket), "a taskset was lost after a bucket collision");
    CHECK(s_ts_line_multi[ts_line_bucket(a)] == 1, "collision not recorded");

    /* Fill the rest of the table: every tracked taskset is admitted. */
    uint32_t made[TS_TRACK]; int n = 0;
    uint32_t x = 0x12345u;
    while (n < TS_TRACK - 2) {
        x = x * 1664525u + 1013904223u;
        const uint32_t ea = 0x00100000u + ((x >> 8) % 0x00F00000u & ~127u);
        int dup = (ea == a || ea == same_bucket);
        for (int i = 0; i < n && !dup; i++) dup = made[i] == ea;
        if (dup) continue;
        made[n++] = ea;
        spu_taskset_created(ea);
    }
    int lost = 0, tracked = 0;
    for (int i = 0; i < TS_TRACK && s_ts_run[i].ea; i++) { tracked++; lost += !admitted(s_ts_run[i].ea); }
    CHECK(tracked == TS_TRACK, "expected a full table, have %d", tracked);
    CHECK(lost == 0, "%d tracked tasksets are not admitted by the filter", lost);

    /* The commit hook itself accepts any line without faulting. */
    spu_taskset_line_committed(a);
    spu_taskset_line_committed(same_bucket);
    spu_taskset_line_committed(0x01FFFF80u);
    g_pass++;

    printf("SPU taskset line filter: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
