/* acv_jq_native.c: run Armored Core V's Edge geometry JobQueue jobs on host threads.
 *
 * EXPERIMENT, off unless ACV_JQ_NATIVE=<threads> is set. Linux only so far.
 *
 * In a busy scene the HighGraphics ring consumer (SPU_0001) pushes ~90,000 geometry jobs a
 * second through cellSpursJobQueuePort2PushJob2, about 32 at a time, and then waits for them
 * in Port2TrySync. Each job is the same binary (0xAC20 bytes at guest 0x01A25580). Run the
 * usual way, a job costs a SPURS worker ~36 us, of which only about half is the job: the
 * rest is Sony's JobQueue policy module (lifted firmware code that re-runs its start-up on
 * every one of ~44,000 entries a second) and the emulated lock-line traffic of the queue.
 *
 * Here the push is taken before it reaches the queue. The 256-byte descriptor is copied,
 * and a host thread stages the job the way the policy module does (measured at its job
 * call, JQ_JOBDUMP probe, 2026-12-10) and runs the lifted job entry directly:
 *
 *     LS 0x068D0  CellSpursJobContext2       r3
 *     LS 0x07C00  job binary (image 103)     entry
 *     LS 0x12880  ioBuffer                   input DMA list lands here
 *     LS io+size  scratch, then 8 KB stack   r1 = top - 0x60
 *     LS 0x3F000  CellSpursJob256            r4
 *     LS 0x3FF00  SPU_JOB_RETURN_LS          r0; the runtime halts the run there
 *
 * The job does its own output DMA and its own atomics on the shared output buffer, exactly
 * as it does under the policy module, so nothing else changes for the game. Port2TrySync
 * (acv_hook_jq_trysync) reports EAGAIN while native jobs are outstanding.
 *
 * Not handled yet: any job other than that one binary (declined, takes the normal path),
 * eaJobDescriptor in the context (0: the queue's own copy does not exist), Windows.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spu_context.h"

extern uint8_t* vm_base;
extern int spu_run_with_halt(void (*)(spu_context*), spu_context*);
typedef void (*jqn_fn)(spu_context*);
extern jqn_fn spu_lookup(uint32_t addr, int image_id);

#define JQN_BIN_EA      0x01A25580u
#define JQN_BIN_SIZE    0xAC20u
#define JQN_BIN_LS      0x07C00u
#define JQN_CTX_LS      0x068D0u
#define JQN_IO_LS       0x12880u
#define JQN_DESC_LS     0x3F000u
#define JQN_RETURN_LS   0x3FF00u
#define JQN_LIMIT_LS    0x3EF00u      /* stack top may not pass this */
#define JQN_DESC_SIZE   256u
#define JQN_RING        4096u         /* descriptors queued at once (power of two) */
#define JQN_MAX_THREADS 12

static inline uint32_t jqn_be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint16_t jqn_be16(const uint8_t* p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static inline void jqn_put32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

#ifndef _WIN32
#include <pthread.h>
#include <time.h>

static int             s_mode = -1;             /* -1 unread, 0 off, n threads */
static int             s_image = 103;
static int             s_sync;                  /* ACV_JQ_NATIVE_SYNC=1: push waits for its job */
static int             s_depth = 40;            /* ACV_JQ_NATIVE_DEPTH: jobs in flight before a push is "full" */
static jqn_fn          s_entry;
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_cv = PTHREAD_COND_INITIALIZER;
static uint8_t       (*s_ring)[JQN_DESC_SIZE];
static unsigned        s_head, s_tail;          /* under s_mu */
static int             s_sleepers;              /* under s_mu */
static volatile int    s_outstanding;
static unsigned long long s_done, s_declined, s_failed;

static int jqn_desc_ok(const uint8_t* d, uint32_t* top_out)
{
    if (jqn_be32(d + 0x00) != 0u || (jqn_be32(d + 0x04) & ~1u) != JQN_BIN_EA) return 0;
    if (((uint32_t)jqn_be16(d + 0x08) << 4) != JQN_BIN_SIZE) return 0;
    const uint32_t list = jqn_be16(d + 0x0A);
    if (list > 0x40u || (list & 7u)) return 0;                  /* at most 8 elements, in the 256 B */
    if (jqn_be32(d + 0x0C) != 0u) return 0;                     /* eaHighInput */
    const uint32_t io = jqn_be32(d + 0x14), out = jqn_be32(d + 0x18);
    const uint32_t stack = (uint32_t)jqn_be16(d + 0x1C) << 4, scratch = (uint32_t)jqn_be16(d + 0x1E) << 4;
    if (out != 0u || jqn_be32(d + 0x24) != 0u) return 0;        /* no oBuffer, no cache list */
    if ((io & 127u) || io > 0x20000u || scratch > 0x30000u) return 0;
    const uint32_t top = JQN_IO_LS + io + scratch + (stack ? stack : 0x2000u);
    if (top > JQN_LIMIT_LS) return 0;
    /* The list has to fit the ioBuffer the header asks for. */
    uint32_t used = 0;
    for (uint32_t i = 0; i < list; i += 8u) {
        const uint32_t sz = jqn_be32(d + 0x30 + i) & 0x7FFFu, ea = jqn_be32(d + 0x34 + i);
        if (!sz) continue;
        if (ea < 0x10000u || ea > 0xE0000000u) return 0;
        used = ((used + 15u) & ~15u) + (ea & 15u) + sz;
        used = (used + 15u) & ~15u;
    }
    if (used > io) return 0;
    *top_out = top;
    return 1;
}

static void jqn_run(spu_context* ctx, const uint8_t* d)
{
    uint8_t* ls = ctx->ls;
    uint32_t top = 0;
    if (!jqn_desc_ok(d, &top)) { __atomic_fetch_add(&s_failed, 1, __ATOMIC_RELAXED); return; }
    const uint32_t list = jqn_be16(d + 0x0A);
    const uint32_t io = jqn_be32(d + 0x14);
    const uint32_t s_ls = JQN_IO_LS + io;

    memcpy(ls + JQN_DESC_LS, d, JQN_DESC_SIZE);

    /* Input list, as an MFC GETL does it: each element lands at the running LSA with the low
     * four bits of its EA, and the LSA then moves on by the size rounded up to 16. */
    uint32_t lsa = JQN_IO_LS;
    for (uint32_t i = 0; i < list; i += 8u) {
        const uint32_t sz = jqn_be32(d + 0x30 + i) & 0x7FFFu, ea = jqn_be32(d + 0x34 + i);
        if (!sz) continue;
        memcpy(ls + (lsa | (ea & 15u)), vm_base + ea, sz);
        lsa += (sz + 15u) & ~15u;
    }

    uint8_t* c = ls + JQN_CTX_LS;
    memset(c, 0, 0x30);
    jqn_put32(c + 0x00, JQN_IO_LS);                 /* ioBuffer */
    jqn_put32(c + 0x14, 0x20007A10u);               /* sizeJobDescriptor = 2 (256 B), as the PM leaves it */
    jqn_put32(c + 0x18, (list / 8u) << 16);         /* numIoBuffer, numCacheBuffer = 0 */
    jqn_put32(c + 0x1C, s_ls);                      /* oBuffer */
    jqn_put32(c + 0x20, s_ls);                      /* sBuffer */
    /* dmaTag 0, eaJobDescriptor 0 */

    const uint32_t sp = top - 0x60u;
    memset(ls + sp, 0, 0x60);
    memset(ctx->gpr, 0, sizeof ctx->gpr);
    ctx->gpr[0]._u32[0] = JQN_RETURN_LS;
    ctx->gpr[1]._u32[0] = sp;
    ctx->gpr[1]._u32[1] = sp - (s_ls + ((uint32_t)jqn_be16(d + 0x1E) << 4));
    ctx->gpr[3]._u32[0] = JQN_CTX_LS;
    ctx->gpr[4]._u32[0] = JQN_DESC_LS;
    ctx->pc = JQN_BIN_LS;
    ctx->status = 0;
    ctx->stop_code = 0;
    spu_run_with_halt(s_entry, ctx);
    if ((ctx->pc & 0x3FFFFu) != JQN_RETURN_LS) {
        const unsigned long long n = __atomic_add_fetch(&s_failed, 1, __ATOMIC_RELAXED);
        if (n <= 8)
            fprintf(stderr, "[acv-jqn] job did not return: pc=0x%05X status=0x%X stop=0x%X\n",
                    ctx->pc & 0x3FFFFu, (unsigned)ctx->status, (unsigned)ctx->stop_code);
    }
}

static void* jqn_worker(void* arg)
{
    const unsigned idx = (unsigned)(uintptr_t)arg;
    spu_context* ctx = (spu_context*)malloc(sizeof(spu_context));
    if (!ctx) return 0;
    memset(ctx, 0, sizeof *ctx);
    spu_context_init(ctx, 0);
    ctx->image_id = s_image;
    ctx->spu_id = 0x4A510000u + idx;
    memcpy(ctx->ls + JQN_BIN_LS, vm_base + JQN_BIN_EA, JQN_BIN_SIZE);
    ctx->resident_code[0].image_id = s_image;
    ctx->resident_code[0].lsa = JQN_BIN_LS;
    ctx->resident_code[0].size = JQN_BIN_SIZE;

    uint8_t d[JQN_DESC_SIZE];
    for (;;) {
        pthread_mutex_lock(&s_mu);
        while (s_head == s_tail) {
            s_sleepers++;
            pthread_cond_wait(&s_cv, &s_mu);
            s_sleepers--;
        }
        memcpy(d, s_ring[s_tail & (JQN_RING - 1u)], JQN_DESC_SIZE);
        s_tail++;
        pthread_mutex_unlock(&s_mu);
        jqn_run(ctx, d);
        __atomic_fetch_add(&s_done, 1, __ATOMIC_RELAXED);
        __atomic_fetch_sub(&s_outstanding, 1, __ATOMIC_RELEASE);
    }
    return 0;
}

static int jqn_start(void)
{
    const char* e = getenv("ACV_JQ_NATIVE");
    int n = e ? atoi(e) : 0;
    if (n <= 0 || !vm_base) return 0;
    if (n > JQN_MAX_THREADS) n = JQN_MAX_THREADS;
    if ((e = getenv("ACV_JQ_NATIVE_IMG")) != 0) s_image = atoi(e);
    s_sync = getenv("ACV_JQ_NATIVE_SYNC") ? 1 : 0;
    if ((e = getenv("ACV_JQ_NATIVE_DEPTH")) != 0 && atoi(e) > 0) s_depth = atoi(e);
    if (s_depth > (int)JQN_RING / 2) s_depth = (int)JQN_RING / 2;
    s_entry = spu_lookup(JQN_BIN_LS, s_image);
    if (!s_entry) {
        fprintf(stderr, "[acv-jqn] no lifted entry at 0x%05X in image %d: staying off\n", JQN_BIN_LS, s_image);
        return 0;
    }
    s_ring = malloc((size_t)JQN_RING * JQN_DESC_SIZE);
    if (!s_ring) return 0;
    for (int i = 0; i < n; i++) {
        pthread_t t;
        if (pthread_create(&t, 0, jqn_worker, (void*)(uintptr_t)i) != 0) { n = i; break; }
        pthread_detach(t);
    }
    fprintf(stderr, "[acv-jqn] native geometry job runner: %d threads, image %d%s\n", n, s_image,
            s_sync ? ", synchronous" : "");
    return n;
}

/* The push hook's question: 1 = taken (the push is done), 0 = not ours, push it normally,
 * 2 = ours but the queue is full (EAGAIN).
 *
 * The depth limit is not a tuning detail. The game flushes what it has drawn to the RSX only
 * when a push reports the queue full (or it reaches a sync), and a job that finds the shared
 * Edge output buffer full waits for the RSX to free it (job 0x82B8). With no limit the ring
 * consumer runs a frame ahead of the flush, the buffer fills, and jobs, consumer and RSX all
 * wait on each other: a frozen picture 10-20 s into Story 00's intro. The real queue reaches
 * about 43 jobs in flight there. */
int acv_jqn_submit(const uint8_t* desc, uint32_t size)
{
    if (s_mode < 0) {
        pthread_mutex_lock(&s_mu);
        if (s_mode < 0) s_mode = jqn_start();
        pthread_mutex_unlock(&s_mu);
    }
    if (!s_mode) return 0;
    uint32_t top;
    if (size != JQN_DESC_SIZE || !jqn_desc_ok(desc, &top)) {
        const unsigned long long n = __atomic_add_fetch(&s_declined, 1, __ATOMIC_RELAXED);
        if (n <= 8)
            fprintf(stderr, "[acv-jqn] declined a push: size=%u bin=0x%08X binsize=0x%X list=%u io=0x%X out=0x%X\n",
                    size, jqn_be32(desc + 4), (unsigned)jqn_be16(desc + 8) << 4, (unsigned)jqn_be16(desc + 10),
                    jqn_be32(desc + 0x14), jqn_be32(desc + 0x18));
        return 0;
    }
    if (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) >= s_depth) return 2;
    pthread_mutex_lock(&s_mu);
    if (s_head - s_tail >= JQN_RING) { pthread_mutex_unlock(&s_mu); return 2; }
    memcpy(s_ring[s_head & (JQN_RING - 1u)], desc, JQN_DESC_SIZE);
    s_head++;
    __atomic_fetch_add(&s_outstanding, 1, __ATOMIC_RELEASE);
    if (s_sleepers) pthread_cond_signal(&s_cv);
    pthread_mutex_unlock(&s_mu);
    if (s_sync)
        while (__atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) != 0) sched_yield();

    { static unsigned long long s_t0, s_last;
      if ((s_head & 0xFFFu) == 0) {
          struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
          const unsigned long long now = (unsigned long long)ts.tv_sec * 1000u + (unsigned long long)ts.tv_nsec / 1000000u;
          if (now - s_t0 >= 2000u) {
              const unsigned long long done = __atomic_load_n(&s_done, __ATOMIC_RELAXED);
              if (s_t0 && getenv("ACV_JQ_NATIVE_STATS"))
                  fprintf(stderr, "[acv-jqn] %.0f jobs/s, declined %llu, failed %llu\n",
                          (double)(done - s_last) * 1000.0 / (double)(now - s_t0),
                          __atomic_load_n(&s_declined, __ATOMIC_RELAXED), __atomic_load_n(&s_failed, __ATOMIC_RELAXED));
              s_t0 = now; s_last = done;
          }
      } }
    return 1;
}

/* How many native jobs have been pushed and not finished. */
int acv_jqn_outstanding(void)
{
    return s_mode > 0 ? __atomic_load_n(&s_outstanding, __ATOMIC_ACQUIRE) : 0;
}

#else  /* _WIN32: not ported yet */
int acv_jqn_submit(const uint8_t* desc, uint32_t size) { (void)desc; (void)size; return 0; }
int acv_jqn_outstanding(void) { return 0; }
#endif
