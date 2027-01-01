#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "../acv_perf_hooks.h"

static std::vector<uint8_t> g_vm_mem(16u * 1024u * 1024u, 0u);
uint8_t* vm_base = nullptr;
unsigned g_vm_inl_rd_lim = 0x00FF0000u;
unsigned g_vm_inl_rd_hole = 0xFFFFFFFFu;
unsigned g_vm_inl_wr_lim = 0x00FF0000u;
PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*) = nullptr;
static uint32_t g_reserved_line = 0xFFFFFFFFu;
static uint32_t g_watch_ea = 0xFFFFFFFFu;
static int g_watch_writes = 0;

extern "C" {
static int g_syscall_calls = 0;
void lv2_syscall(ppu_context* ctx) { ++g_syscall_calls; ctx->gpr[3] = 0u; }
int spu_coh_is_reserved(uint32_t addr) { return (addr & ~127u) == g_reserved_line ? 1 : 0; }
void ppu_register_function(uint64_t, void (*)(ppu_context*)) {}
void (*ppu_lookup_function(uint64_t))(ppu_context*) { return nullptr; }
uint8_t vm_read8(uint64_t a) { return vm_base[static_cast<uint32_t>(a)]; }
uint32_t vm_read32(uint64_t a)
{
    uint32_t v;
    std::memcpy(&v, vm_base + static_cast<uint32_t>(a), 4u);
    return __builtin_bswap32(v);
}
uint64_t vm_read64(uint64_t a)
{
    uint64_t v;
    std::memcpy(&v, vm_base + static_cast<uint32_t>(a), 8u);
    return __builtin_bswap64(v);
}
void vm_write32(uint64_t a, uint32_t v)
{
    if (static_cast<uint32_t>(a) == g_watch_ea) ++g_watch_writes;
    const uint32_t be = __builtin_bswap32(v);
    std::memcpy(vm_base + static_cast<uint32_t>(a), &be, 4u);
}
void vm_write64(uint64_t a, uint64_t v)
{
    const uint64_t be = __builtin_bswap64(v);
    std::memcpy(vm_base + static_cast<uint32_t>(a), &be, 8u);
}

static uint32_t g_vtable_mask_ret = 0u;
static int g_vtable_calls = 0;
void ps3_indirect_call(ppu_context* ctx)
{
    ++g_vtable_calls;
    if (ctx->ctr == 0x1000u) {
        ctx->gpr[3] = g_vtable_mask_ret;
    } else if (ctx->ctr == 0x1008u) {
        ctx->gpr[3] = 1u;
    } else if (ctx->ctr == 0x102Cu) {
        ctx->gpr[3] = 1u;
    } else if (ctx->ctr == 0x1030u) {
        ctx->gpr[3] = 0u;
    } else {
        ctx->gpr[3] = 0u;
    }
}
} // extern "C"

static int g_sleep_calls = 0;
static void mock_sleep(ppu_context*) { ++g_sleep_calls; }
static int g_cb890_calls = 0;
static void mock_cb890(ppu_context*) { ++g_cb890_calls; }
static int g_cc288_calls = 0;
static void mock_cc288(ppu_context*) { ++g_cc288_calls; }

static void write_f32_be(uint32_t ea, float f)
{
    uint32_t bits;
    std::memcpy(&bits, &f, 4u);
    vm_write32(ea, bits);
}

static float read_f32_be(uint32_t ea)
{
    const uint32_t bits = vm_read32(ea);
    float f;
    std::memcpy(&f, &bits, 4u);
    return f;
}

static void test_006ced08()
{
    acv::perf_hooks::s_acv_sleep_0127DF34 = &mock_sleep;
    ppu_context ctx{};
    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[2] = 0x00100000u;
    ctx.lr     = 0x00445566u;

    /* 1. Early-out when [r3 + 4] == 0: zero stack movement, zero ring writes. */
    const uint32_t obj = 0x00200000u;
    vm_write32(obj + 4u, 0u);
    ctx.gpr[3] = obj;
    acv::perf_hooks::acv_fast_func_006CED08(&ctx);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(ctx.lr == 0x00445566u);

    /* 2. Full 5-packet matrix push + wrap test. */
    const uint32_t r30  = 0x00180000u;
    const uint32_t r27  = 0x00300000u;
    const uint32_t r25  = 0x00300200u;
    const uint32_t ring = 0x00400000u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x7380u, r30);
    vm_write32(r30 - 0x7FA0u, r27);
    vm_write32(r30 - 0x7F9Cu, r25);
    vm_write32(r27 + 0x00u, ring);          /* get */
    vm_write32(r27 + 0x10u, ring);          /* start */
    vm_write32(r27 + 0x14u, ring + 0x1D0u); /* end (wraps at ring+0x190 when next_put=0x1E0 >= 0x1D0) */
    vm_write32(r27 + 0x80u, ring + 0x50u);  /* put (will wrap on packet 4!) */
    vm_write32(r27 + 0x00u, ring + 0x40u);  /* get behind put and != start */

    vm_write32(obj + 4u, 1u);
    /* M0 = scale(2, 3, 4, 1), A = translate(10, 20, 30), B = identity */
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const float m0v = (r == c) ? static_cast<float>(r + 2) : 0.0f;
            float av = (r == c) ? 1.0f : 0.0f;
            if (r == 3 && c < 3) av = static_cast<float>((c + 1) * 10);
            const float bv = (r == c) ? 5.0f : 0.0f;
            const float cv = static_cast<float>(r * 4 + c + 1);
            write_f32_be(obj + 0x10u + (r * 4 + c) * 4u, m0v);
            write_f32_be(obj + 0x50u + (r * 4 + c) * 4u, av);
            write_f32_be(obj + 0x90u + (r * 4 + c) * 4u, bv);
            write_f32_be(obj + 0xD0u + (r * 4 + c) * 4u, cv);
        }
    }

    /* Advance get to ring+0x60 so wrap to [ring+0x00, ring+0x50) has free space ahead of get */
    vm_write32(r27 + 0x00u, ring + 0x60u);
    vm_write32(r27 + 0x80u, ring + 0x60u);
    vm_write32(r27 + 0x14u, ring + 0x1E0u);
    ctx.gpr[3] = obj;
    acv::perf_hooks::acv_fast_func_006CED08(&ctx);
    assert(g_sleep_calls == 0);
    /* Packet 1 at ring+0x60: cmd=0x4013, sub=0x3C, M1 = M0 * A */
    assert(vm_read32(ring + 0x60u) == 0x4013u);
    assert(vm_read32(ring + 0x64u) == 0x3Cu);
    assert(std::fabs(read_f32_be(ring + 0x70u) - 2.0f) < 1e-6f);
    assert(std::fabs(read_f32_be(ring + 0x70u + 12u * 4u) - 50.0f) < 1e-6f); /* row3: 5 * (10,20,30,1) -> 50 */
    /* Packet 2 at ring+0xB0: sub=0x40, M2 = M0 * B -> diag(10, 15, 20, 25) */
    assert(vm_read32(ring + 0xB0u) == 0x4013u);
    assert(vm_read32(ring + 0xB4u) == 0x40u);
    assert(std::fabs(read_f32_be(ring + 0xC0u) - 10.0f) < 1e-6f);
    assert(std::fabs(read_f32_be(ring + 0xC0u + 5u * 4u) - 15.0f) < 1e-6f);
    /* Packet 3 at ring+0x100 (sub=0x44), Packet 4 at ring+0x150 (sub=0x4C), wrap cmd=1 at ring+0x1A0, Packet 5 at ring+0x00 (sub=0x50)! */
    assert(vm_read32(ring + 0x104u) == 0x44u);
    assert(vm_read32(ring + 0x154u) == 0x4Cu);
    assert(vm_read32(ring + 0x1A0u) == 1u);
    assert(vm_read32(ring + 0x00u) == 0x4013u);
    assert(vm_read32(ring + 0x04u) == 0x50u);
    assert(vm_read32(r27 + 0x80u) == ring + 0x50u);

    /* 3. Contiguous 5-packet coalesced burst with r27+0x80 SPU-reserved:
     *    verifies all 5 packets write cleanly and vm_write32(r27+0x80) fires ONCE! */
    g_reserved_line = (r27 + 0x80u) & ~127u;
    g_watch_ea      = r27 + 0x80u;
    g_watch_writes  = 0;
    vm_write32(r27 + 0x00u, ring);
    vm_write32(r27 + 0x80u, ring + 0x100u);
    vm_write32(r27 + 0x14u, ring + 0x400u);
    g_watch_writes = 0;
    ctx.gpr[3] = obj;
    acv::perf_hooks::acv_fast_func_006CED08(&ctx);
    assert(g_watch_writes == 5);
    assert(vm_read32(r27 + 0x80u) == ring + 0x290u);
    assert(vm_read32(r25) == ring + 0x290u);
    assert(vm_read32(ring + 0x100u) == 0x4013u && vm_read32(ring + 0x104u) == 0x3Cu);
    assert(vm_read32(ring + 0x240u) == 0x4013u && vm_read32(ring + 0x244u) == 0x50u);
    g_reserved_line = 0xFFFFFFFFu;
    g_watch_ea      = 0xFFFFFFFFu;
}

static void test_010cd358()
{
    acv::perf_hooks::s_acv_010CB890 = &mock_cb890;
    acv::perf_hooks::s_acv_010CC288 = &mock_cc288;

    const uint32_t node = 0x00500000u;
    const uint32_t pass = 0x00510000u;
    const uint32_t vtbl = 0x00511000u;
    const uint32_t m_a  = 0x00520000u;

    /* Populate vtable OPDs */
    auto set_opd = [&](uint32_t slot, uint32_t fn_ea) {
        const uint32_t opd = 0x00512000u + slot * 2u;
        vm_write32(vtbl + slot, opd);
        vm_write32(opd + 0u, fn_ea);
        vm_write32(opd + 4u, 0x00990000u);
    };
    vm_write32(pass, vtbl);
    set_opd(0x20u, 0x1000u);
    set_opd(0x08u, 0x1008u);
    set_opd(0x2Cu, 0x102Cu);
    set_opd(0x30u, 0x1030u);
    set_opd(0x0Cu, 0x100Cu);

    g_vtable_mask_ret = m_a;
    vm_write32(node + 0x08u, 0x00530000u);

    /* 1. Disjoint 1024-bit layer masks -> early-out returns r3=0 after 1 vtable call */
    for (unsigned k = 0; k < 16u; ++k) {
        vm_write64(m_a + k * 8u, 0xAAAAAAAAAAAAAAAAULL);
        vm_write64(node + 0x68u + k * 8u, 0x5555555555555555ULL);
    }
    ppu_context ctx{};
    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[2] = 0x00100000u;
    ctx.gpr[3] = node;
    ctx.gpr[4] = pass;
    ctx.gpr[5] = 0x1234u;
    ctx.lr     = 0x00778899u;
    g_vtable_calls = 0;
    acv::perf_hooks::acv_fast_func_010CD358(&ctx);
    assert(ctx.gpr[3] == 0u);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(ctx.gpr[2] == 0x00100000u);
    assert(ctx.lr == 0x00778899u);
    assert(g_vtable_calls == 1);

    /* 2. Single overlapping bit in word 15 -> slow path executes and returns r3=1 */
    vm_write64(node + 0x68u + 15u * 8u, 0x5555555555555557ULL);
    vm_base[node + 0xEAu] = 1u; /* flag != 0 -> cb890 + cc288 branch */
    ctx.gpr[3] = node;
    ctx.gpr[4] = pass;
    ctx.gpr[5] = 0x1234u;
    acv::perf_hooks::acv_fast_func_010CD358(&ctx);
    assert(ctx.gpr[3] == 1u);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(g_cb890_calls == 1);
    assert(g_cc288_calls == 1);
}

static int g_mock_76600_calls = 0;
static void mock_76600(ppu_context*) { ++g_mock_76600_calls; }
static int g_mock_2122d8_calls = 0;
static void mock_2122d8(ppu_context* ctx) { ++g_mock_2122d8_calls; ctx->gpr[3] = 1u; }
static int g_mock_7c80c_calls = 0;
static void mock_7c80c(ppu_context*) { ++g_mock_7c80c_calls; }
static int g_mock_67cca0_calls = 0;
static void mock_67cca0(ppu_context*) { ++g_mock_67cca0_calls; }
static int g_mock_d371a4_calls = 0;
static void mock_d371a4(ppu_context*) { ++g_mock_d371a4_calls; }
static int g_mock_7cab0_calls = 0;
static void mock_7cab0(ppu_context*) { ++g_mock_7cab0_calls; }
static int g_mock_7e9f8_calls = 0;
static void mock_7e9f8(ppu_context*) { ++g_mock_7e9f8_calls; }

static void test_0066ca30_and_01057a10_and_tasks()
{
    acv::perf_hooks::s_acv_sleep_0127DF34 = &mock_sleep;
    ppu_context ctx{};
    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[2] = 0x00100000u;
    ctx.lr     = 0x00AABBCCu;

    /* 1. 0x0066CA30 shadow match -> zero stack frame, zero ring write */
    const uint32_t item = 0x00600000u;
    const uint32_t dctx = 0x00601000u;
    const uint32_t r24  = 0x00602000u;
    const uint32_t r30  = 0x00604000u;
    const uint32_t r28  = 0x00605000u;
    const uint32_t r6p  = 0x00605200u;
    const uint32_t ring = 0x00610000u;
    const uint32_t val  = 0x00620000u;

    vm_write32(dctx + 0x77Cu, r24);
    vm_write32(item + 0x08u, val);
    vm_write32(r24 + 0x990u + 8u + 8u, val); /* slot = 2 */
    ctx.gpr[3] = item;
    ctx.gpr[4] = dctx;
    ctx.gpr[5] = 2u;
    acv::perf_hooks::acv_fast_func_0066CA30(&ctx);
    assert(ctx.gpr[1] == 0x00800000u);

    /* Dirty shadow -> emits 0x30-byte 0x200A packet & updates shadow */
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x7444u, r30);
    vm_write32(r30 - 0x7FDCu, r28);
    vm_write32(r30 - 0x7FD8u, r6p);
    vm_write32(r28 + 0x00u, ring);
    vm_write32(r28 + 0x10u, ring);
    vm_write32(r28 + 0x14u, ring + 0x200u);
    vm_write32(r28 + 0x80u, ring);
    for (uint32_t w = 0; w < 8u; ++w) vm_write32(val + 0x10u + w * 4u, 0xCAFE0000u + w);
    vm_write32(r24 + 0x990u + 8u + 8u, 0u);
    acv::perf_hooks::acv_fast_func_0066CA30(&ctx);
    assert(vm_read32(ring + 0x00u) == 0x200Au);
    assert(vm_read32(ring + 0x04u) == 2u);
    assert(vm_read32(ring + 0x10u) == 0xCAFE0000u);
    assert(vm_read32(ring + 0x2Cu) == 0xCAFE0007u);
    assert(vm_read32(r28 + 0x80u) == ring + 0x30u);
    assert(vm_read32(r24 + 0x990u + 8u + 8u) == val);

    /* 2. 0x01057A10: count=0 early-out + inactive bone identity scatter */
    const uint32_t skel = 0x00630000u;
    const uint32_t bmsk = 0x00631000u;
    const uint32_t idnt = 0x00632000u;
    const uint32_t bdst = 0x00633000u;
    const uint32_t bidx = 0x00634000u;
    vm_write32(skel + 0x04u, bmsk);
    vm_write32(skel + 0x08u, 0x00635000u);
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x6100u, r30);
    vm_write32(r30 - 0x7FE8u, idnt);
    for (uint32_t w = 0; w < 12u; ++w) vm_write32(idnt + w * 4u, 0x3F800000u + w);
    ctx.gpr[3] = skel;
    ctx.gpr[4] = bdst;
    ctx.gpr[5] = bidx;
    ctx.gpr[6] = 0u;
    acv::perf_hooks::acv_fast_func_01057A10(&ctx);
    assert(ctx.gpr[3] == 0x00635000u);

    vm_write32(bidx + 0u, 5u);
    vm_write64(bmsk + 0u, 0ULL); /* bone 5 inactive -> copies ident */
    ctx.gpr[3] = skel;
    ctx.gpr[6] = 1u;
    acv::perf_hooks::acv_fast_func_01057A10(&ctx);
    assert(vm_read32(bdst + 0u) == 0x3F800000u);
    assert(vm_read32(bdst + 44u) == 0x3F80000Bu);

    /* 3. 0x00D42734 & 0x00D37C68 direct render-task handlers */
    acv::perf_hooks::s_acv_01076600 = &mock_76600;
    acv::perf_hooks::s_acv_002122D8 = &mock_2122d8;
    acv::perf_hooks::s_acv_0107C80C = &mock_7c80c;
    acv::perf_hooks::s_acv_0067CCA0 = &mock_67cca0;
    acv::perf_hooks::s_acv_00D371A4 = &mock_d371a4;
    acv::perf_hooks::s_acv_0107CAB0 = &mock_7cab0;
    acv::perf_hooks::s_acv_0107E9F8 = &mock_7e9f8;
    acv::perf_hooks::s_acv_render_tasks_ready = true;

    const uint32_t t_item = 0x00640000u;
    const uint32_t cam_ptr = 0x00642000u;
    const uint32_t cam_mgr = 0x00642100u;
    const uint32_t cam_obj = 0x00643000u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x6768u, r30);
    vm_write32(t_item + 0x50u + 0x88u, 0u);
    vm_write32(t_item + 0xE8u, 0x00641000u);
    ctx.gpr[5] = dctx;
    ctx.gpr[6] = t_item;
    assert(acv::perf_hooks::try_direct_render_task(&ctx, 0x00D42734u));
    assert(g_mock_76600_calls == 1);
    assert(ctx.gpr[1] == 0x00800000u);

    /* Non-zero +0x88 branch in 0x00D42734 -> calls 0x002122D8 + 0x0107C80C */
    vm_write32(t_item + 0x50u + 0x88u, 1u);
    vm_write32(r30 - 0x7F80u, cam_ptr);
    vm_write32(cam_ptr, cam_mgr);
    vm_write32(cam_mgr + 0x2BCu, cam_obj);
    ctx.gpr[5] = dctx;
    ctx.gpr[6] = t_item;
    assert(acv::perf_hooks::try_direct_render_task(&ctx, 0x00D42734u));
    assert(g_mock_2122d8_calls == 1);
    assert(g_mock_7c80c_calls == 1);
    assert(ctx.gpr[1] == 0x00800000u);

    /* 0x00D37C68: bit 8 restore on phase 0x1F when bit 31 is set + 0x67CCA0 + 0xD371A4 + kBit9 paths */
    const uint32_t m_item  = 0x00650000u;
    const uint32_t sub_holder = 0x00651000u;
    const uint32_t sub_obj = 0x00652000u;
    const uint32_t sub_vtb = 0x00652100u;
    const uint32_t sub_opd = 0x00652200u;
    const uint32_t tbl_ptr = 0x00653000u;
    const uint32_t tbl_obj = 0x00654000u;
    const uint32_t p94_ptr = 0x00655000u;
    const uint32_t p8c_ptr = 0x00655100u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x679Cu, r30);
    vm_write32(r30 - 0x7FA4u, tbl_ptr);
    vm_write32(r30 - 0x7F94u, p94_ptr);
    vm_write32(r30 - 0x7F90u, cam_ptr);
    vm_write32(r30 - 0x7F8Cu, p8c_ptr);
    vm_write32(p8c_ptr, 1u);
    vm_write32(tbl_ptr, tbl_obj);
    vm_write32(tbl_obj + 0x10000u - 0x2F60u, 1u);
    vm_write32(dctx + 0x920u, 0x1Fu);
    vm_write32(m_item + 0x190u, sub_holder);
    vm_write32(sub_holder + 0x08u, sub_obj);
    vm_write32(sub_obj, sub_vtb);
    vm_write32(sub_vtb + 0x50u, sub_opd);
    vm_write32(sub_vtb + 0x2Cu, sub_opd);
    vm_write32(sub_opd + 0u, 0x1050u);
    vm_write32(sub_opd + 4u, 0x00100000u);
    /* Trigger 0x67CCA0 (halfword +4 != 0 && bit 8) and 0xD371A4 (bit 15 && mask_val) */
    vm_write64(m_item + 0x10u, (1ULL << 55) | (1ULL << 48) | (1ULL << 32) | 0x00010000ULL);
    ctx.gpr[3] = 0x00659000u;
    ctx.gpr[5] = dctx;
    ctx.gpr[6] = m_item;
    assert(acv::perf_hooks::try_direct_render_task(&ctx, 0x00D37C68u));
    assert(g_mock_67cca0_calls == 1);
    assert(g_mock_d371a4_calls == 1);
    assert((vm_read64(m_item + 0x10u) & (1ULL << 55)) == 0ULL); /* phase 0x1F clears bit 8 via loc_00D37F3C */
    assert(ctx.gpr[1] == 0x00800000u);

    /* Phase 0x00 (r28_flag == 0) with bit 31 + bit 8 set -> restores bit 8 at loc_00D37F50! */
    vm_write32(dctx + 0x920u, 0x00u);
    vm_write64(m_item + 0x10u, (1ULL << 55) | (1ULL << 32));
    ctx.gpr[3] = 0x00659000u;
    ctx.gpr[5] = dctx;
    ctx.gpr[6] = m_item;
    assert(acv::perf_hooks::try_direct_render_task(&ctx, 0x00D37C68u));
    assert((vm_read64(m_item + 0x10u) & (1ULL << 55)) != 0ULL);
    assert(ctx.gpr[1] == 0x00800000u);

    /* Trigger kBit9 path (0x0107E9F8 + vtable 0x50 + 0x0107CAB0) */
    vm_write64(m_item + 0x10u, (1ULL << 54));
    ctx.gpr[3] = 0x00659000u;
    ctx.gpr[5] = dctx;
    ctx.gpr[6] = m_item;
    assert(acv::perf_hooks::try_direct_render_task(&ctx, 0x00D37C68u));
    assert(g_mock_7e9f8_calls == 1);
    assert(g_mock_7cab0_calls == 1);
    assert((vm_read64(m_item + 0x10u) & (1ULL << 54)) == 0ULL);
    assert(ctx.gpr[1] == 0x00800000u);

    /* 4. 0x0127DF34 adaptive 96-spin backoff + fallback to 1 us lv2_syscall + sig reset */
    g_syscall_calls = 0;
    ctx.lr      = 0x0066CAC4u;
    ctx.gpr[28] = 0x00610040u;
    for (int i = 0; i < 96; ++i) {
        ctx.gpr[3] = 0x1Eu;
        acv::perf_hooks::acv_fast_func_0127DF34(&ctx);
        assert(ctx.gpr[3] == 0u);
    }
    assert(g_syscall_calls == 0);
    ctx.gpr[3] = 0x1Eu;
    acv::perf_hooks::acv_fast_func_0127DF34(&ctx);
    assert(g_syscall_calls == 1); /* 97th consecutive poll falls back to 1 us syscall */
    /* Advancing caller ring pointer (gpr[28]) resets spin budget cleanly */
    g_syscall_calls = 0;
    for (int i = 0; i < 40; ++i) {
        ctx.gpr[3] = 0x1Eu;
        acv::perf_hooks::acv_fast_func_0127DF34(&ctx);
    }
    ctx.gpr[28] += 0x30u;
    for (int i = 0; i < 96; ++i) {
        ctx.gpr[3] = 0x1Eu;
        acv::perf_hooks::acv_fast_func_0127DF34(&ctx);
    }
    assert(g_syscall_calls == 0);

    /* 5. 0x00197B78 64-bit texture shadow check & 0x000C 32B packet emit */
    const uint32_t outer = 0x00660000u;
    const uint32_t mid   = 0x00660800u;
    const uint32_t tex   = 0x00661000u;
    vm_write32(outer + 0x370u, mid);
    vm_write32(mid + 0x77Cu, r24);
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x7FA0u, r30);
    vm_write32(r30 - 0x7FFCu, r28);
    vm_write32(r28 + 0x80u, ring);
    for (uint32_t w = 0; w < 4u; ++w) vm_write32(tex + 0x10u + w * 4u, 0xBEEF0000u + w);
    const uint64_t expected_key = (0x1234ULL << 48) | (0x5678ULL << 32) | tex;
    vm_write64(r24 + 0x9E0u + (3u << 3) + 8u, 0ULL);
    ctx.gpr[3] = outer;
    ctx.gpr[4] = 3u;
    ctx.gpr[5] = tex;
    ctx.gpr[6] = 0x1234u;
    ctx.gpr[7] = 0x5678u;
    acv::perf_hooks::acv_fast_func_00197B78(&ctx);
    assert(vm_read32(ring + 0x00u) == 0x0Cu);
    assert(vm_read32(ring + 0x04u) == 3u);
    assert(vm_read32(ring + 0x08u) == 0x1234u);
    assert(vm_read32(ring + 0x0Cu) == 0x5678u);
    assert(vm_read32(ring + 0x10u) == 0xBEEF0000u);
    assert(vm_read32(r28 + 0x80u) == ring + 0x20u);
    assert(vm_read64(r24 + 0x9E0u + (3u << 3) + 8u) == expected_key);
    /* Second identical call hits 64-bit shadow and does not advance ring */
    acv::perf_hooks::acv_fast_func_00197B78(&ctx);
    assert(vm_read32(r28 + 0x80u) == ring + 0x20u);

    /* 6. 0x010CC288 + 0x010CA318 shadow state + submesh submitter */
    const uint32_t cc_node = 0x00670000u;
    const uint32_t cc_pass = 0x00671000u;
    const uint32_t cc_vtbl = 0x00671100u;
    const uint32_t cc_opd  = 0x00671200u;
    const uint32_t cc_sub  = 0x00672000u;
    const uint32_t cc_cnt  = 0x00672100u;
    const uint32_t cc_esub = 0x00672200u;
    const uint32_t cc_obj1 = 0x00672300u;
    const uint32_t cc_ptr4 = 0x00672400u;
    const uint32_t cc_src8 = 0x00672500u;
    const uint32_t cc_pdc  = 0x00672600u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x5F94u, r30);
    vm_write32(r30 - 0x7FE4u, cc_ptr4);
    vm_write32(cc_ptr4 + 0x77Cu, r24);
    vm_write32(r30 - 0x7FE0u, r28);
    vm_write32(r30 - 0x7FDCu, cc_pdc);
    vm_write32(cc_pdc, 0x77u);
    vm_write32(r30 - 0x7FD8u, cc_src8);
    vm_write64(cc_src8 + 0u, 0x1122334455667788ULL);
    vm_write64(cc_src8 + 8u, 0x99AABBCCDDEEFF00ULL);
    vm_write32(r28 + 0x80u, ring);
    vm_write32(cc_pass, cc_vtbl);
    for (uint32_t s : {0x38u, 0x54u, 0x5Cu, 0x60u, 0x64u}) {
        vm_write32(cc_vtbl + s, cc_opd);
    }
    vm_write32(cc_opd + 0u, 0x1008u); /* mock ps3_indirect_call returns r3=1 */
    vm_write32(cc_opd + 4u, 0x00100000u);
    vm_base[cc_node + 0xEBu] = 1u; /* eb0 = 1 > 0 */
    vm_write32(cc_node + 4u + 0x0Cu, cc_obj1); /* off1=4 -> r11_p+0x0C */
    vm_write32(cc_obj1 + 0x08u, 0xABCDu);
    vm_write32(cc_node + 0x34u + 0x08u, tex);  /* off1+0x30+0x08 */
    vm_write32(cc_node + 0x18u, cc_sub);       /* r29_idx=0 -> r11_ea+0x08 */
    vm_base[cc_sub + 0x05u] = 2u;
    vm_write32(cc_sub + 0x08u, 12u);
    vm_write32(cc_sub + 0x14u, 34u);
    vm_write32(cc_node + 0x08u, cc_cnt);
    vm_write32(cc_cnt + 0x28u, 2u); /* 2 elements: cur_i=0 runs 0x5C, cur_i=1==eb skips */
    vm_write32(cc_node + 0x0Cu, cc_esub);
    vm_write32(cc_esub + 0x08u, 0x99u);
    vm_write32(cc_esub + 0x0Cu, 5u);
    vm_write64(r24 + 0xA88u, 0ULL);
    vm_write64(r24 + 0xA28u, 0ULL);

    ctx.gpr[3] = cc_node;
    ctx.gpr[4] = 0u;
    ctx.gpr[5] = 0u;
    ctx.gpr[7] = cc_pass;
    acv::perf_hooks::acv_fast_func_010CC288(&ctx);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(vm_read64(r24 + 0xA88u) == 0x3C44005808010000ULL);
    assert(vm_read64(r24 + 0xA28u) == ((0xABCDULL << 32) | tex));
    assert(vm_read32(ring + 0x00u) == 0x2Bu);
    assert(vm_read32(ring + 0x20u) == 0x0Cu);
    assert(vm_read32(r28 + 0x80u) == ring + 0x40u);
}

static int g_mock_19ada8_calls = 0;
static void mock_19ada8(ppu_context* ctx) { ++g_mock_19ada8_calls; ctx->gpr[3] = 2u; }
static void mock_287ac0(ppu_context*) {}
static void mock_caf15c(ppu_context*) {}

static void test_01631218_and_ca59c0_and_acvd()
{
    ppu_context ctx{};
    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[2] = 0x00100000u;
    ctx.lr     = 0x00CAFE00u;

    /* 1. 0x01631218: 4-channel 1D keyframe curve interpolation + zero-dt Inf clamp */
    const uint32_t out_ea  = 0x00700000u;
    const uint32_t t4_ea   = 0x00700020u;
    const uint32_t wrap_ea = 0x00700040u;
    const uint32_t tbl_ea  = 0x00700100u;
    vm_write32(wrap_ea + 4u, tbl_ea);
    /* 4 keyframes: t = [0.0, 1.0, 1.0 (zero-dt step!), 3.0], v = [10.0, 20.0, 50.0, 90.0] */
    vm_write32(tbl_ea + 0u, 4u);
    write_f32_be(tbl_ea + 4u  +  0u, 0.0f);
    write_f32_be(tbl_ea + 4u  +  4u, 1.0f);
    write_f32_be(tbl_ea + 4u  +  8u, 1.0f);
    write_f32_be(tbl_ea + 4u  + 12u, 3.0f);
    write_f32_be(tbl_ea + 20u +  0u, 10.0f);
    write_f32_be(tbl_ea + 20u +  4u, 20.0f);
    write_f32_be(tbl_ea + 20u +  8u, 50.0f);
    write_f32_be(tbl_ea + 20u + 12u, 90.0f);

    /* Query times: [-0.5 (extrapolates [0..1] -> 5.0), 0.25 (-> 12.5), 1.0 (hits idx 2 -> [1.0, 3.0] -> 50.0), 5.0 (>= last -> dt=2? No: idx0=3, t1=qt=5.0, v1=v0=90.0 -> 90.0)] */
    write_f32_be(t4_ea +  0u, -0.5f);
    write_f32_be(t4_ea +  4u,  0.25f);
    write_f32_be(t4_ea +  8u,  1.0f);
    write_f32_be(t4_ea + 12u,  5.0f);
    ctx.gpr[3] = out_ea;
    ctx.gpr[4] = t4_ea;
    ctx.gpr[5] = wrap_ea;
    acv::perf_hooks::acv_fast_func_01631218(&ctx);
    assert(ctx.gpr[3] == out_ea);
    assert(std::fabs(read_f32_be(out_ea +  0u) -  5.0f) < 1e-5f);
    assert(std::fabs(read_f32_be(out_ea +  4u) - 12.5f) < 1e-5f);
    assert(std::fabs(read_f32_be(out_ea +  8u) - 50.0f) < 1e-5f);
    assert(std::fabs(read_f32_be(out_ea + 12u) - 90.0f) < 1e-5f);

    /* Also verify zero-dt segment (t = [0.0, 0.0], v = [10.0, 30.0]) at qt = -1.0 -> inv_dt=0 -> v0=10.0 (no NaN!) */
    vm_write32(tbl_ea + 0u, 2u);
    write_f32_be(tbl_ea + 4u  + 0u, 0.0f);
    write_f32_be(tbl_ea + 4u  + 4u, 0.0f);
    write_f32_be(tbl_ea + 12u + 0u, 10.0f);
    write_f32_be(tbl_ea + 12u + 4u, 30.0f);
    write_f32_be(t4_ea + 0u, -1.0f);
    acv::perf_hooks::acv_fast_func_01631218(&ctx);
    assert(std::fabs(read_f32_be(out_ea + 0u) - 10.0f) < 1e-5f);

    /* 2. 0x00CA59C0 / 0x00CAC598 disjoint layer early-out: zero stack frame, zero helper call */
    acv::perf_hooks::s_acv_0019ADA8 = &mock_19ada8;
    acv::perf_hooks::s_acv_00287AC0 = &mock_287ac0;
    acv::perf_hooks::s_acv_00CAF15C = &mock_caf15c;
    const uint32_t ent_ea  = 0x00710000u;
    const uint32_t dctx_ea = 0x00711000u;
    const uint32_t pass_ea = 0x00712000u;
    vm_write32(ent_ea  + 0x0Cu, 0u);
    vm_write32(ent_ea  + 0x50u, 0x00F0u);
    vm_write32(pass_ea + 0x04u, 0x0F00u);
    g_mock_19ada8_calls = 0;
    ctx.gpr[3] = ent_ea;
    ctx.gpr[4] = dctx_ea;
    ctx.gpr[5] = pass_ea;
    acv::perf_hooks::acv_fast_func_00CA59C0(&ctx);
    assert(ctx.gpr[3] == 0u);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(g_mock_19ada8_calls == 0);

    ctx.gpr[3] = ent_ea;
    acv::perf_hooks::acvd_fast_func_00CAC598(&ctx);
    assert(ctx.gpr[3] == 0u);
    assert(ctx.gpr[1] == 0x00800000u);

    /* Intersecting layer mask + mode 2 fast return 1 bits */
    vm_write32(pass_ea + 0x04u, 0x0010u);
    vm_write32(ent_ea  + 0x4Cu, (1u << 11) | (1u << 23));
    ctx.gpr[3] = ent_ea;
    acv::perf_hooks::acv_fast_func_00CA59C0(&ctx);
    assert(ctx.gpr[3] == 1u);
    assert(g_mock_19ada8_calls == 1);

    /* 3. ACVD 0x01123DF4 two-level shadow cache + 0x0C ring emit */
    acv::perf_hooks::s_acvd_sleep_012CA184 = &mock_sleep;
    const uint32_t vd_obj  = 0x00720000u;
    const uint32_t vd_r8   = 0x00721000u;
    const uint32_t vd_r10  = 0x00722000u;
    const uint32_t vd_r24  = 0x00723000u;
    const uint32_t vd_ring = 0x00730000u;
    const uint32_t vd_r28  = 0x00725000u;
    const uint32_t vd_tex  = 0x00726000u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x11F4u, vd_r28);
    vm_write32(vd_obj + 0x38u, vd_r8);
    vm_write32(vd_r8  + 0x380u, vd_r10);
    vm_write32(vd_r10 + 0x780u, vd_r24);
    vm_write32(vd_r28 + 0x00u, vd_ring);
    vm_write32(vd_r28 + 0x10u, vd_ring);
    vm_write32(vd_r28 + 0x14u, vd_ring + 0x100u);
    vm_write32(vd_r28 + 0x80u, vd_ring);
    vm_write32(vd_tex + 0x10u, 0xDEADBEEFu);
    ctx.gpr[3] = vd_obj;
    ctx.gpr[4] = 3u;
    ctx.gpr[5] = vd_tex;
    ctx.gpr[6] = 0x1234u;
    acv::perf_hooks::acvd_fast_func_01123DF4(&ctx);
    assert(vm_read32(vd_ring + 0x00u) == 0x0Cu);
    assert(vm_read32(vd_ring + 0x04u) == 3u);
    assert(vm_read32(vd_ring + 0x0Cu) == 0x1234u);
    assert(vm_read32(vd_ring + 0x10u) == 0xDEADBEEFu);
    assert(vm_read32(vd_r28 + 0x80u) == vd_ring + 0x20u);
    assert(vm_read32(vd_obj + 0x80u + 12u) == vd_tex);
    /* Second call hits level-1 local cache without advancing ring */
    acv::perf_hooks::acvd_fast_func_01123DF4(&ctx);
    assert(vm_read32(vd_r28 + 0x80u) == vd_ring + 0x20u);

    /* 4. ACV 0x0105B188 zero-frame early-outs + list removal on bitmask miss */
    const uint32_t lgt_ea = 0x00740000u;
    const uint32_t mgr_ea = 0x00741000u;
    vm_write32(lgt_ea + 0x00u, 1u);
    vm_write32(lgt_ea + 0x04u, 0x0002u);
    vm_write32(mgr_ea + 0x04u, 0x0001u); /* disjoint mask */
    vm_write32(mgr_ea + 0x08u, 0u);      /* mode 0 */
    vm_write32(mgr_ea + 0x0Cu + 0u, 0x11111111u);
    vm_write32(mgr_ea + 0x0Cu + 4u, lgt_ea);
    vm_write32(mgr_ea + 0x0Cu + 8u, 0x22222222u);
    vm_write32(mgr_ea + 0x4Cu, 3u);
    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[4] = lgt_ea;
    ctx.gpr[5] = mgr_ea;
    acv::perf_hooks::acv_fast_func_0105B188(&ctx);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(vm_read32(mgr_ea + 0x4Cu) == 2u);
    assert(vm_read32(mgr_ea + 0x0Cu + 0u) == 0x11111111u);
    assert(vm_read32(mgr_ea + 0x0Cu + 4u) == 0x22222222u);

    /* 5. ACVD 0x011DDA30 disjoint 1024-bit layer mask early-out & 0x01181860 bone scatter */
    const uint32_t vd_node = 0x00750000u;
    const uint32_t vd_pass = 0x00751000u;
    const uint32_t vd_ma   = 0x00752000u;
    vm_write32(vd_pass + 0x6Cu, 1u);
    vm_write32(vd_pass + 0x58u, vd_ma);
    vm_write32(vd_node + 0x14u + 0x08u, 0x00753000u);
    for (unsigned k = 0; k < 16u; ++k) {
        vm_write64(vd_ma + k * 8u, 0xF0F0F0F0F0F0F0F0ULL);
        vm_write64(vd_node + 0x68u + k * 8u, 0x0F0F0F0F0F0F0F0FULL);
    }
    ctx.gpr[3] = vd_node;
    ctx.gpr[4] = vd_pass;
    ctx.gpr[5] = 0u;
    acv::perf_hooks::acvd_fast_func_011DDA30(&ctx);
    assert(ctx.gpr[3] == 0u);
    assert(ctx.gpr[1] == 0x00800000u);

    const uint32_t vd_skel = 0x00760000u;
    const uint32_t vd_bmsk = 0x00761000u;
    const uint32_t vd_idnt = 0x00762000u;
    const uint32_t vd_bdst = 0x00763000u;
    const uint32_t vd_bidx = 0x00764000u;
    vm_write32(vd_skel + 0x04u, vd_bmsk);
    vm_write32(vd_skel + 0x08u, 0x00765000u);
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) + 0x46Cu, vd_idnt);
    for (uint32_t w = 0; w < 12u; ++w) vm_write32(vd_idnt + w * 4u, 0x3F800000u + w);
    vm_write32(vd_bidx, 5u);
    vm_write64(vd_bmsk, 0ULL); /* inactive bone -> copies identity matrix */
    ctx.gpr[3] = vd_skel;
    ctx.gpr[4] = vd_bdst;
    ctx.gpr[5] = vd_bidx;
    ctx.gpr[6] = 1u;
    acv::perf_hooks::acvd_fast_func_01181860(&ctx);
    assert(vm_read32(vd_bdst + 0x00u) == 0x3F800000u);
    assert(vm_read32(vd_bdst + 0x2Cu) == 0x3F80000Bu);
}

static int g_mock_d83bf8_calls = 0;
static void mock_d83bf8(ppu_context* ctx)
{
    ++g_mock_d83bf8_calls;
    const uint32_t out = static_cast<uint32_t>(ctx->gpr[3]);
    write_f32_be(out + 0x00u, -1.0f);
    write_f32_be(out + 0x04u, -2.0f);
    write_f32_be(out + 0x08u, -3.0f);
    write_f32_be(out + 0x10u,  4.0f);
    write_f32_be(out + 0x14u,  5.0f);
    write_f32_be(out + 0x18u,  6.0f);
}

static int g_mock_6d27b8_calls = 0;
static void mock_6d27b8(ppu_context*) { ++g_mock_6d27b8_calls; }
static int g_mock_orig_calls = 0;
static void mock_orig_fallback(ppu_context* ctx) { ++g_mock_orig_calls; ctx->gpr[3] = 0x77u; }

static void test_wave4_acv_detours()
{
    ppu_context ctx{};
    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[2] = 0x00100000u;
    ctx.lr     = 0x00556677u;

    /* 1. 0x00D849A8 cached AABB copy ([r4+0x10]==0) & dirty recompute ([r4+0x10]!=0) */
    acv::perf_hooks::s_acv_00D83BF8 = &mock_d83bf8;
    const uint32_t r30_aabb = 0x00770000u;
    const uint32_t aabb_src = 0x00771000u;
    const uint32_t aabb_dst = 0x00771200u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x66DCu, r30_aabb);
    write_f32_be(r30_aabb - 0x7FF8u, 1.0f);
    vm_write32(aabb_src + 0x10u, 1u); /* dirty -> calls mock_d83bf8 once and clears dirty */
    g_mock_d83bf8_calls = 0;
    ctx.gpr[3] = aabb_dst;
    ctx.gpr[4] = aabb_src;
    acv::perf_hooks::acv_fast_func_00D849A8(&ctx);
    assert(g_mock_d83bf8_calls == 1);
    assert(vm_read32(aabb_src + 0x10u) == 0u);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(read_f32_be(aabb_dst + 0x00u) == -1.0f);
    assert(read_f32_be(aabb_dst + 0x0Cu) ==  1.0f);
    assert(read_f32_be(aabb_dst + 0x18u) ==  6.0f);
    assert(read_f32_be(aabb_dst + 0x1Cu) ==  1.0f);
    /* Cached hit -> zero helper call */
    std::memset(vm_base + aabb_dst, 0, 32u);
    ctx.gpr[3] = aabb_dst;
    ctx.gpr[4] = aabb_src;
    acv::perf_hooks::acv_fast_func_00D849A8(&ctx);
    assert(g_mock_d83bf8_calls == 1);
    assert(read_f32_be(aabb_dst + 0x04u) == -2.0f);
    assert(read_f32_be(aabb_dst + 0x14u) ==  5.0f);

    /* 2. 0x00287AC0 QuatScalePosToMatrix3x4 parity vs AltiVec reference */
    const uint32_t r30_q   = 0x00780000u;
    const uint32_t q_consts = 0x00781000u;
    const uint32_t q_src   = 0x00782000u;
    const uint32_t q_dst   = 0x00782100u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x7BA8u, r30_q);
    const int32_t q_offs[13] = {
        -0x7F70, -0x7F6C, -0x7F68, -0x7F64, -0x7F60,
        -0x7F5C, -0x7F58, -0x7F54, -0x7F50, -0x7F4C,
        -0x7F48, -0x7FF4, -0x7F44
    };
    for (int k = 0; k < 13; ++k) {
        const uint32_t c_ea = q_consts + static_cast<uint32_t>(k) * 0x10u;
        vm_write32(static_cast<uint32_t>(static_cast<int32_t>(r30_q) + q_offs[k]), c_ea);
        if (k < 10) {
            for (int b = 0; b < 16; ++b) vm_base[c_ea + b] = static_cast<uint8_t>((k * 3 + b) & 0x1Fu);
        } else if (k == 10) { /* c48 = [1, 1, 1, 1] */
            for (int c = 0; c < 4; ++c) write_f32_be(c_ea + c * 4u, 1.0f);
        } else if (k == 11) { /* cf4 = [0, 0, 0, 1] */
            write_f32_be(c_ea + 0u, 0.0f); write_f32_be(c_ea + 4u, 0.0f);
            write_f32_be(c_ea + 8u, 0.0f); write_f32_be(c_ea + 12u, 1.0f);
        } else { /* c44 = [~0, ~0, ~0, 0] */
            vm_write32(c_ea + 0u, 0xFFFFFFFFu); vm_write32(c_ea + 4u, 0xFFFFFFFFu);
            vm_write32(c_ea + 8u, 0xFFFFFFFFu); vm_write32(c_ea + 12u, 0u);
        }
    }
    write_f32_be(q_src + 0x00u, 12.5f);
    write_f32_be(q_src + 0x04u, -3.0f);
    write_f32_be(q_src + 0x08u,  7.25f);
    write_f32_be(q_src + 0x0Cu, 99.0f); /* masked out by c44 */
    write_f32_be(q_src + 0x10u,  0.0f);
    write_f32_be(q_src + 0x14u,  0.70710678f);
    write_f32_be(q_src + 0x18u,  0.0f);
    write_f32_be(q_src + 0x1Cu,  0.70710678f);
    write_f32_be(q_src + 0x20u,  2.0f);
    write_f32_be(q_src + 0x24u,  3.0f);
    write_f32_be(q_src + 0x28u,  4.0f);
    write_f32_be(q_src + 0x2Cu,  1.0f);
    ctx.gpr[3] = q_dst;
    ctx.gpr[4] = q_src;
    acv::perf_hooks::acv_fast_func_00287AC0(&ctx);
    assert(ctx.gpr[3] == q_dst);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(read_f32_be(q_dst + 0x30u) == 12.5f);
    assert(read_f32_be(q_dst + 0x34u) == -3.0f);
    assert(read_f32_be(q_dst + 0x38u) ==  7.25f);
    assert(read_f32_be(q_dst + 0x3Cu) ==  1.0f);

    /* 3. 0x00D804B8 zero-threshold early-out & multi-tier LOD selection */
    const uint32_t r30_lod = 0x00790000u;
    const uint32_t lod_obj = 0x00791000u;
    const uint32_t lod_out = 0x00791400u;
    const uint32_t lod_r5  = 0x00792000u;
    const uint32_t lod_mat = 0x00793000u;
    const uint32_t lod_v12 = 0x00793100u;
    const uint32_t lod_v11 = 0x00793110u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x66E0u, r30_lod);
    write_f32_be(r30_lod - 0x8000u, 0.0f);
    vm_write32(r30_lod - 0x7FA0u, lod_v12);
    vm_write32(r30_lod - 0x7F9Cu, lod_v11);
    write_f32_be(lod_v12 + 12u, 1.0f);
    vm_write32(lod_v11 + 0u, 0xFFFFFFFFu);
    vm_write32(lod_v11 + 4u, 0xFFFFFFFFu);
    vm_write32(lod_v11 + 8u, 0xFFFFFFFFu);
    vm_write32(lod_v11 + 12u, 0u);
    write_f32_be(lod_obj + 0x124u, 0.0f);
    vm_write32(lod_out, 0x99u);
    ctx.gpr[3] = lod_obj;
    ctx.gpr[4] = lod_out;
    ctx.gpr[5] = lod_r5;
    ctx.gpr[6] = lod_mat;
    ctx.gpr[7] = 0u;
    acv::perf_hooks::acv_fast_func_00D804B8(&ctx);
    assert(ctx.gpr[3] == 1u && vm_read32(lod_out) == 0u);
    /* Non-zero thresholds: identity matrix, pos=(0,0,50), z-plane dot -> dist=50 -> selects LOD 2 */
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            write_f32_be(lod_mat + (r * 4 + c) * 4u, (r == c) ? 1.0f : 0.0f);
    write_f32_be(lod_obj + 0x174u, 0.0f);
    write_f32_be(lod_obj + 0x178u, 0.0f);
    write_f32_be(lod_obj + 0x17Cu, 50.0f);
    write_f32_be(lod_r5 + 0x428u, 1.0f);
    write_f32_be(lod_r5 + 0x5D4u, 1.0f);
    write_f32_be(lod_obj + 0x124u, 20.0f);
    write_f32_be(lod_obj + 0x134u, 40.0f);
    write_f32_be(lod_obj + 0x144u, 80.0f);
    write_f32_be(lod_obj + 0x154u, 160.0f);
    ctx.gpr[3] = lod_obj;
    acv::perf_hooks::acv_fast_func_00D804B8(&ctx);
    assert(ctx.gpr[3] == 1u && vm_read32(lod_out) == 2u);
    write_f32_be(lod_obj + 0x17Cu, 200.0f); /* beyond th3=160 -> culled (r3=0, out=3) */
    ctx.gpr[3] = lod_obj;
    acv::perf_hooks::acv_fast_func_00D804B8(&ctx);
    assert(ctx.gpr[3] == 0u && vm_read32(lod_out) == 3u);

    /* 4. 0x010CB890 mode 0 rigid & mode 1 skinned 3x4*4x4(T) bone transform */
    const uint32_t cb_node = 0x007A0000u;
    const uint32_t cb_r8   = 0x007A0100u;
    const uint32_t cb_r10  = 0x007A0200u;
    const uint32_t cb_ibp  = 0x007A0300u;
    const uint32_t cb_idxa = 0x007A0400u;
    const uint32_t cb_pass = 0x007A1000u;
    const uint32_t cb_dctx = 0x007A1100u;
    const uint32_t cb_vtbl = 0x007A1200u;
    const uint32_t cb_opd  = 0x007A1300u;
    const uint32_t cb_r30  = 0x007A2000u;
    const uint32_t cb_v21  = 0x007A2100u;
    vm_write32(static_cast<uint32_t>(ctx.gpr[2]) - 0x5F94u, cb_r30);
    vm_write32(cb_r30 - 0x7FE8u, cb_v21);
    write_f32_be(cb_v21 + 12u, 1.0f);
    vm_write32(cb_node + 0x04u, cb_r10);
    vm_write32(cb_node + 0x08u, cb_r8);
    vm_write32(cb_r10  + 0x30u, cb_ibp);
    vm_write32(cb_pass, cb_vtbl);
    vm_write32(cb_dctx, cb_vtbl);
    vm_write32(cb_vtbl + 0x0Cu, cb_opd);
    vm_write32(cb_vtbl + 0x6Cu, cb_opd);
    vm_write32(cb_opd + 0u, 0x106Cu);
    vm_write32(cb_opd + 4u, 0x00100000u);
    vm_base[cb_r8] = 1u; /* mode 1 */
    vm_write32(cb_r8 + 0x14u, 1u);
    vm_write32(cb_r8 + 0x1Cu, cb_idxa);
    vm_write32(cb_idxa, 0u);
    /* Pre-populate mat_buf (sp0 - 0xBE0 + 0x520) with 2x scale 3x4 and ibp with translation (10,20,30) */
    const uint32_t mat_buf = 0x00800000u - 0xBE0u + 0x520u;
    write_f32_be(mat_buf + 0x00u, 2.0f); write_f32_be(mat_buf + 0x0Cu, 1.0f);
    write_f32_be(mat_buf + 0x14u, 3.0f); write_f32_be(mat_buf + 0x1Cu, 2.0f);
    write_f32_be(mat_buf + 0x28u, 4.0f); write_f32_be(mat_buf + 0x2Cu, 3.0f);
    /* Column-major 4x4 at cb_ibp: c0=(1,0,0,0), c1=(0,1,0,0), c2=(0,0,1,0), c3=(10,20,30,1) */
    write_f32_be(cb_ibp + 0x00u, 1.0f);
    write_f32_be(cb_ibp + 0x14u, 1.0f);
    write_f32_be(cb_ibp + 0x28u, 1.0f);
    write_f32_be(cb_ibp + 0x30u, 10.0f);
    write_f32_be(cb_ibp + 0x34u, 20.0f);
    write_f32_be(cb_ibp + 0x38u, 30.0f);
    write_f32_be(cb_ibp + 0x3Cu,  1.0f);
    ctx.gpr[3] = cb_node;
    ctx.gpr[4] = cb_pass;
    ctx.gpr[5] = cb_dctx;
    acv::perf_hooks::acv_fast_func_010CB890(&ctx);
    assert(ctx.gpr[1] == 0x00800000u);
    assert(read_f32_be(mat_buf + 0x00u) == 2.0f && read_f32_be(mat_buf + 0x0Cu) == 21.0f); /* 2*10 + 1*1 */
    assert(read_f32_be(mat_buf + 0x14u) == 3.0f && read_f32_be(mat_buf + 0x1Cu) == 62.0f); /* 3*20 + 2*1 */
    assert(read_f32_be(mat_buf + 0x28u) == 4.0f && read_f32_be(mat_buf + 0x2Cu) == 123.0f); /* 4*30 + 3*1 */

    /* 5. 0x00DA6C18, 0x00D383AC, 0x009FDFC8 fast early-outs & fallback */
    acv::perf_hooks::s_acv_006D27B8  = &mock_6d27b8;
    acv::perf_hooks::s_orig_00DA6C18 = &mock_orig_fallback;
    acv::perf_hooks::s_orig_00D383AC = &mock_orig_fallback;
    acv::perf_hooks::s_orig_009FDFC8 = &mock_orig_fallback;

    const uint32_t da_pass = 0x007B0000u;
    vm_write32(da_pass + 0x04u, 0x007B1000u);
    g_mock_6d27b8_calls = 0;
    g_mock_orig_calls   = 0;
    ctx.gpr[3] = da_pass;
    ctx.gpr[4] = 0x007B1000u;
    acv::perf_hooks::acv_fast_func_00DA6C18(&ctx);
    assert(ctx.gpr[3] == 1u && g_mock_6d27b8_calls == 1 && g_mock_orig_calls == 0);
    ctx.gpr[3] = da_pass;
    ctx.gpr[4] = 0x007B2000u;
    acv::perf_hooks::acv_fast_func_00DA6C18(&ctx);
    assert(g_mock_orig_calls == 1);

    const uint32_t d3_obj = 0x007B3000u;
    const uint32_t d3_ma  = 0x007B3200u;
    vm_write32(d3_obj + 0xF8u, d3_ma);
    for (unsigned k = 0; k < 16u; ++k) {
        vm_write64(d3_ma + k * 8u, 0xAAAAAAAAAAAAAAAAULL);
        vm_write64(d3_obj + 0x78u + k * 8u, 0x5555555555555555ULL);
    }
    ctx.gpr[3] = d3_obj;
    acv::perf_hooks::acv_fast_func_00D383AC(&ctx);
    assert(g_mock_orig_calls == 1); /* early-out! */

    const uint32_t bvh_ptr  = 0x007B4000u;
    const uint32_t bvh_node = 0x007B4100u;
    vm_write32(bvh_ptr, 0u);
    ctx.gpr[5] = bvh_ptr;
    ctx.gpr[6] = 1u;
    acv::perf_hooks::acv_fast_func_009FDFC8(&ctx);
    assert(g_mock_orig_calls == 1);
    vm_write32(bvh_ptr, bvh_node);
    ctx.gpr[6] = 2u;
    acv::perf_hooks::acv_fast_func_009FDFC8(&ctx);
    assert(g_mock_orig_calls == 1);

    /* 6. Wave 5 ACVD detours: 0x011229A0, 0x01122FB8, 0x011DD0E8, 0x002334CC + 0x01A65324 */
    static uint32_t s_last_440c_pass = 0u, s_last_440c_mat = 0u, s_last_440c_cnt = 0u;
    auto mock_112440c = +[](ppu_context* c) {
        s_last_440c_pass = static_cast<uint32_t>(c->gpr[3]);
        s_last_440c_mat  = static_cast<uint32_t>(c->gpr[4]);
        s_last_440c_cnt  = static_cast<uint32_t>(c->gpr[5]);
    };
    acv::perf_hooks::s_acvd_0112440C = mock_112440c;
    acv::perf_hooks::s_orig_01122FB8 = &mock_orig_fallback;
    acv::perf_hooks::s_orig_011DD0E8 = &mock_orig_fallback;

    const uint32_t vd_pass = 0x007C0000u;
    const uint32_t vd_tbl  = 0x007C0200u;
    const uint32_t vd_arr  = 0x007C0400u;
    const uint32_t vd_node = 0x007C0800u;
    vm_write32(vd_pass + 0x7Cu, 8u);
    g_mock_orig_calls = 0;
    ctx.gpr[3] = vd_pass;
    ctx.gpr[4] = 8u;
    acv::perf_hooks::acvd_fast_func_01122FB8(&ctx);
    assert(g_mock_orig_calls == 0); /* fast early-out */
    ctx.gpr[4] = 0u;
    acv::perf_hooks::acvd_fast_func_01122FB8(&ctx);
    assert(g_mock_orig_calls == 1); /* state change delegates to orig */

    vm_write32(vd_pass + 0x50u, vd_tbl);
    vm_write32(vd_tbl + 0xB0u, vd_arr);
    vm_write32(vd_tbl + 0xB4u, 2u);
    vm_write32(vd_arr + 0x04u, 0x11111111u);
    /* Second entry matches vd_node with bone_cnt=12, mat_ea=0x007C0900 */
    vm_base[vd_arr + 0x0Cu + 0u] = 0u;
    vm_base[vd_arr + 0x0Cu + 1u] = 12u;
    vm_write32(vd_arr + 0x0Cu + 0x04u, vd_node);
    vm_write32(vd_arr + 0x0Cu + 0x08u, 0x007C0900u);

    ctx.gpr[3] = vd_pass;
    ctx.gpr[4] = vd_node;
    acv::perf_hooks::acvd_fast_func_011229A0(&ctx);
    assert(ctx.gpr[3] == vd_arr + 0x0Cu);

    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[3] = vd_node;
    ctx.gpr[4] = vd_pass;
    ctx.lr     = 0x011DDCDCu;
    acv::perf_hooks::acvd_fast_func_011DD0E8(&ctx);
    assert(g_mock_orig_calls == 1); /* did NOT fall back to 0x640-frame orig */
    assert(ctx.gpr[1] == 0x00800000u && ctx.lr == 0x011DDCDCu);
    assert(s_last_440c_pass == vd_pass && s_last_440c_mat == 0x007C0900u && s_last_440c_cnt == 12u);

    /* Cache miss (bone_cnt == 0) delegates cleanly to s_orig_011DD0E8 */
    vm_base[vd_arr + 0x0Cu + 1u] = 0u;
    ctx.gpr[3] = vd_node;
    ctx.gpr[4] = vd_pass;
    acv::perf_hooks::acvd_fast_func_011DD0E8(&ctx);
    assert(g_mock_orig_calls == 2);

    /* 0x01A65324 PLT stub -> 0x002334CC QuatScalePosToMatrix3x4: verify bit-exact 64B matrix
     * parity against 0x00287AC0 using the same 13 constant vectors + non-trivial quaternion q_src */
    const uint32_t vd_caller_toc = 0x00130000u;
    const uint32_t vd_target_toc = vd_caller_toc - 0x20000u + 0x80u;
    const int32_t vd_q_offs[13] = {
        -0x6070, -0x606C, -0x6068, -0x6064, -0x6060,
        -0x605C, -0x6058, -0x6054, -0x6050, -0x604C,
        -0x6048, -0x6044, -0x6040
    };
    for (int k = 0; k < 13; ++k) {
        const uint32_t c_ea = q_consts + static_cast<uint32_t>(k) * 0x10u;
        vm_write32(static_cast<uint32_t>(static_cast<int32_t>(vd_target_toc) + vd_q_offs[k]), c_ea);
    }
    const uint32_t vd_q_dst = 0x007C2100u;
    std::memset(vm_base + vd_q_dst, 0, 64u);
    ctx.gpr[1] = 0x00800000u;
    ctx.gpr[2] = vd_caller_toc;
    ctx.gpr[3] = vd_q_dst;
    ctx.gpr[4] = q_src;
    acv::perf_hooks::acvd_fast_func_01A65324(&ctx);
    assert(vm_read64(0x00800000u + 0x28u) == vd_caller_toc);
    assert(ctx.gpr[2] == vd_target_toc && ctx.gpr[3] == vd_q_dst);
    assert(std::memcmp(vm_base + vd_q_dst, vm_base + q_dst, 64u) == 0);
    ctx.gpr[2] = 0x00100000u;

    /* 7. relocate_x64_prologue handles PIC RIP-relative mov disp32(%rip), %r14 prologues
     * (matching func_01122FB8 / func_011DD0E8 / func_00D383AC in game .so modules) */
    {
        /* 41 57 (push r15), 41 56 (push r14), 53 (push rbx), 48 83 EC 30 (sub $0x30, rsp),
         * 48 89 FB (mov rdi, rbx), 4C 8B 35 78 56 34 12 (mov 0x12345678(%rip), %r14) */
        const uint8_t fake_pro[19] = {
            0x41, 0x57, 0x41, 0x56, 0x53, 0x48, 0x83, 0xEC, 0x30,
            0x48, 0x89, 0xFB, 0x4C, 0x8B, 0x35, 0x78, 0x56, 0x34, 0x12
        };
        uint8_t reloc[64] = {0};
        size_t slen = 0u, dlen = 0u;
        assert(acv::perf_hooks::relocate_x64_prologue(fake_pro, reloc, sizeof(reloc), &slen, &dlen));
        assert(slen == 19u && dlen == 25u);
        assert(reloc[12] == 0x48u && reloc[13] == 0xB8u);
        uint64_t got_ea = 0ULL;
        std::memcpy(&got_ea, reloc + 14u, 8u);
        const uint64_t exp_ea = reinterpret_cast<uintptr_t>(fake_pro + 19u) + 0x12345678ULL;
        assert(got_ea == exp_ea);
        assert(reloc[22] == 0x4Cu && reloc[23] == 0x8Bu && reloc[24] == 0x30u); /* mov (%rax), %r14 */
    }

    /* 8. relocate_x64_prologue handles Win64 clang-cl RSP-relative GPR & SSE/VEX-128 XMM spills */
    {
        /* 48 89 5C 24 08 (mov %rbx, 8(%rsp)), 48 89 74 24 10 (mov %rsi, 16(%rsp)),
         * 57 (push %rdi), 48 83 EC 30 (sub $0x30, %rsp), 0F 29 74 24 20 (movaps %xmm6, 0x20(%rsp)) */
        const uint8_t win_pro[20] = {
            0x48, 0x89, 0x5C, 0x24, 0x08,
            0x48, 0x89, 0x74, 0x24, 0x10,
            0x57,
            0x48, 0x83, 0xEC, 0x30,
            0x0F, 0x29, 0x74, 0x24, 0x20
        };
        uint8_t reloc[64] = {0};
        size_t slen = 0u, dlen = 0u;
        assert(acv::perf_hooks::relocate_x64_prologue(win_pro, reloc, sizeof(reloc), &slen, &dlen));
        assert(slen == 15u && dlen == 15u);

        /* VEX-128 vmovaps %xmm6, 0x20(%rsp) across 14B threshold */
        const uint8_t vex_pro[16] = {
            0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, /* sub $0x80, %rsp (7B) */
            0x48, 0x89, 0xCE,                         /* mov %rcx, %rsi (3B -> 10B) */
            0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20        /* vmovaps %xmm6, 0x20(%rsp) (6B -> 16B) */
        };
        assert(acv::perf_hooks::relocate_x64_prologue(vex_pro, reloc, sizeof(reloc), &slen, &dlen));
        assert(slen == 16u && dlen == 16u);
    }

    /* 9. fast_read64 hole-overlap & low-hole underflow safety */
    {
        const uint32_t saved_hole = g_vm_inl_rd_hole;
        g_vm_inl_rd_hole = 0u; /* low hole must never underflow g_vm_inl_rd_hole - 4u */
        vm_write64(0x00500000u, 0x1122334455667788ULL);
        assert(acv::perf_hooks::fast_read64(0x00500000u) == 0x1122334455667788ULL);
        g_vm_inl_rd_hole = saved_hole;
    }
}

int main()
{
    vm_base = g_vm_mem.data();
    test_006ced08();
    test_010cd358();
    test_0066ca30_and_01057a10_and_tasks();
    test_01631218_and_ca59c0_and_acvd();
    test_wave4_acv_detours();
    std::printf("test_acv_perf_hooks: ALL PASSED\n");
    return 0;
}
