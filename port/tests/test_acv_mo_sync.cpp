#include "acv_mo_sync.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr uint32_t kMoMgrPtrEa       = 0x02157EA0u;
constexpr uint32_t kMoMgrAddr        = 0x02200000u;
constexpr uint32_t kRingBufAddr      = 0x02210000u;
constexpr uint32_t kRingBufPtrOff    = 0xCCu;
constexpr uint32_t kRingCapOff       = 0xD0u;
constexpr uint32_t kRingReadPosOff   = 0xD4u;
constexpr uint32_t kRingWritePosOff  = 0xD8u;
constexpr uint32_t kRingUnreadOff    = 0xDCu;
constexpr uint32_t kRingPeekMagicOff = 0xE0u;
constexpr size_t   kVmSize           = 0x02300000u;

void write_be32(std::vector<uint8_t>& vm, uint32_t ea, uint32_t v)
{
    vm[ea + 0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    vm[ea + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    vm[ea + 2] = static_cast<uint8_t>((v >> 8)  & 0xFFu);
    vm[ea + 3] = static_cast<uint8_t>(v & 0xFFu);
}

struct FakeClock {
    std::vector<uint8_t>* vm = nullptr;
    uint32_t total_ms        = 0;
    uint32_t drain_at_ms     = 0;
    uint32_t clear_peek_ms   = 0;
    uint32_t new_read_pos    = 0;
    uint32_t second_msg_ms   = 0;
    uint32_t second_drain_ms = 0;
    bool     drained         = false;
    bool     peek_cleared    = false;
    bool     second_injected = false;
    bool     second_drained  = false;
};

FakeClock* g_clock = nullptr;

void fake_sleep_ms(uint32_t ms)
{
    assert(g_clock != nullptr);
    g_clock->total_ms += ms;
    if (g_clock->drain_at_ms > 0u && !g_clock->drained && g_clock->total_ms >= g_clock->drain_at_ms) {
        g_clock->drained = true;
        write_be32(*g_clock->vm, kMoMgrAddr + kRingUnreadOff, 0u);
        write_be32(*g_clock->vm, kMoMgrAddr + kRingReadPosOff, g_clock->new_read_pos);
    }
    if (g_clock->clear_peek_ms > 0u && !g_clock->peek_cleared && g_clock->total_ms >= g_clock->clear_peek_ms) {
        g_clock->peek_cleared = true;
        write_be32(*g_clock->vm, kMoMgrAddr + kRingPeekMagicOff, 0u);
    }
    if (g_clock->second_msg_ms > 0u && !g_clock->second_injected && g_clock->total_ms >= g_clock->second_msg_ms) {
        g_clock->second_injected = true;
        write_be32(*g_clock->vm, kMoMgrAddr + kRingUnreadOff, 12u);
        write_be32(*g_clock->vm, kMoMgrAddr + kRingWritePosOff, g_clock->new_read_pos + 12u);
    }
    if (g_clock->second_drain_ms > 0u && !g_clock->second_drained && g_clock->total_ms >= g_clock->second_drain_ms) {
        g_clock->second_drained = true;
        write_be32(*g_clock->vm, kMoMgrAddr + kRingUnreadOff, 0u);
        write_be32(*g_clock->vm, kMoMgrAddr + kRingReadPosOff, g_clock->new_read_pos + 12u);
    }
}

void init_valid_mo(std::vector<uint8_t>& vm, uint32_t cap, uint32_t rd, uint32_t wr, uint32_t unread, uint32_t peek)
{
    std::memset(vm.data(), 0, vm.size());
    write_be32(vm, kMoMgrPtrEa, kMoMgrAddr);
    write_be32(vm, kMoMgrAddr + kRingBufPtrOff, kRingBufAddr);
    write_be32(vm, kMoMgrAddr + kRingCapOff, cap);
    write_be32(vm, kMoMgrAddr + kRingReadPosOff, rd);
    write_be32(vm, kMoMgrAddr + kRingWritePosOff, wr);
    write_be32(vm, kMoMgrAddr + kRingUnreadOff, unread);
    write_be32(vm, kMoMgrAddr + kRingPeekMagicOff, peek);
}

void test_path_matching()
{
    assert(acv::mo_path_is_fev("/app_home/dlc_sound:/acv_bgm_bgm.fev"));
    assert(acv::mo_path_is_fev("/dev_bdvd/PS3_GAME/USRDIR/sound/SE_AC.FEV"));
    assert(acv::mo_path_is_fev(".Fev"));
    assert(!acv::mo_path_is_fev(nullptr));
    assert(!acv::mo_path_is_fev(""));
    assert(!acv::mo_path_is_fev("fev"));
    assert(!acv::mo_path_is_fev("/dev_bdvd/PS3_GAME/USRDIR/sound/bgm.fsb"));
    assert(!acv::mo_path_is_fev("/app_home/dlc_sound:/acv_bgm_bgm.fev.bak"));
}

void test_invalid_or_uninitialized_vm()
{
    std::vector<uint8_t> vm(kVmSize, 0u);

    /* Null/short VM and null g_MO_Mgr pointer */
    assert(!acv::mo_read_queue_state(nullptr, kVmSize).valid);
    assert(!acv::mo_read_queue_state(vm.data(), 0x1000u).valid);
    assert(!acv::mo_read_queue_state(vm.data(), vm.size()).valid);

    /* Misaligned / out-of-range pointer */
    write_be32(vm, kMoMgrPtrEa, 0x02200001u);
    assert(!acv::mo_read_queue_state(vm.data(), vm.size()).valid);
    write_be32(vm, kMoMgrPtrEa, 0x00000100u);
    assert(!acv::mo_read_queue_state(vm.data(), vm.size()).valid);

    /* Corrupt ring buffer metadata (unread > cap, cap == 0, read_pos >= cap) */
    init_valid_mo(vm, 0u, 0u, 0u, 0u, 0u);
    assert(!acv::mo_read_queue_state(vm.data(), vm.size()).valid);

    init_valid_mo(vm, 1024u, 0u, 0u, 2048u, 0u);
    assert(!acv::mo_read_queue_state(vm.data(), vm.size()).valid);

    init_valid_mo(vm, 1024u, 1024u, 0u, 0u, 0u);
    assert(!acv::mo_read_queue_state(vm.data(), vm.size()).valid);

    /* Wait returns immediately without sleeping when invalid */
    FakeClock clk{&vm};
    g_clock = &clk;
    acv::MoSyncTracker tr{};
    auto res = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms);
    assert(!res.checked);
    assert(res.waited_ms == 0u);
    assert(clk.total_ms == 0u);
}

void test_idle_boot_has_zero_overhead()
{
    std::vector<uint8_t> vm(kVmSize, 0u);
    init_valid_mo(vm, 1024u, 0u, 0u, 0u, 0u);
    FakeClock clk{&vm};
    g_clock = &clk;
    acv::MoSyncTracker tr{};

    auto r1 = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(r1.checked && !r1.saw_pending && !r1.settled && !r1.timed_out);
    assert(r1.waited_ms == 0u && clk.total_ms == 0u);

    /* Repeated .fev loads with no intervening MOMS unload also take 0 ms */
    auto r2 = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(r2.checked && !r2.saw_pending && !r2.settled && !r2.timed_out);
    assert(r2.waited_ms == 0u && clk.total_ms == 0u);
}

void test_drains_pending_moms_and_settles()
{
    std::vector<uint8_t> vm(kVmSize, 0u);
    init_valid_mo(vm, 1024u, 0u, 24u, 24u, 0x4D4F4D53u);
    FakeClock clk{};
    clk.vm            = &vm;
    clk.drain_at_ms   = 5u;   /* unread_bytes -> 0 at 5 ms */
    clk.clear_peek_ms = 7u;   /* peek_magic -> 0 at 7 ms */
    clk.new_read_pos  = 24u;
    g_clock = &clk;
    acv::MoSyncTracker tr{};

    auto res = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(res.checked);
    assert(res.saw_pending);
    assert(res.settled);
    assert(!res.timed_out);
    assert(res.initial_unread == 24u);
    assert(res.final_unread == 0u);
    assert(res.waited_ms == 15u); /* 7 ms until unread==0 && peek==0 + 8 ms settle */
    assert(tr.last_read_pos == 24u && tr.last_write_pos == 24u);

    /* Next bank in same batch sees queue already idle -> 0 ms */
    auto res2 = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(res2.checked && !res2.saw_pending && !res2.settled && res2.waited_ms == 0u);
}

void test_just_drained_before_hook_still_settles_once()
{
    std::vector<uint8_t> vm(kVmSize, 0u);
    init_valid_mo(vm, 1024u, 24u, 24u, 0u, 0u);
    FakeClock clk{&vm};
    g_clock = &clk;
    acv::MoSyncTracker tr{};
    tr.initialized    = true;
    tr.last_mo_mgr    = kMoMgrAddr;
    tr.last_read_pos  = 12u;
    tr.last_write_pos = 12u;

    /* MOMainThread popped a 12-byte message 0.1 ms before our hook ran and may
     * still be inside func_013EBF10 deleting the bank -> must settle once! */
    auto res = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(res.checked && !res.saw_pending && res.settled && !res.timed_out);
    assert(res.waited_ms == 8u);
    assert(tr.last_read_pos == 24u);

    /* Subsequent bank in batch: 0 ms */
    auto res2 = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(res2.waited_ms == 0u);
}

void test_timeout_never_deadlocks()
{
    std::vector<uint8_t> vm(kVmSize, 0u);
    init_valid_mo(vm, 1024u, 0u, 12u, 12u, 0u);
    FakeClock clk{&vm}; /* never drains */
    g_clock = &clk;
    acv::MoSyncTracker tr{};

    auto res = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 25u, 8u);
    assert(res.checked);
    assert(res.saw_pending);
    assert(res.timed_out);
    assert(!res.settled);
    assert(res.waited_ms == 25u);
    assert(res.final_unread == 12u);
}

void test_message_arriving_during_settle_drains_and_settles_again()
{
    std::vector<uint8_t> vm(kVmSize, 0u);
    init_valid_mo(vm, 1024u, 0u, 12u, 12u, 0u);
    FakeClock clk{};
    clk.vm              = &vm;
    clk.drain_at_ms     = 3u;
    clk.new_read_pos    = 12u;
    clk.second_msg_ms   = 6u;  /* arrives during the first 8 ms settle */
    clk.second_drain_ms = 14u; /* drains 3 ms into the second drain loop */
    g_clock = &clk;
    acv::MoSyncTracker tr{};

    auto res = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(res.checked && res.saw_pending && res.settled && !res.timed_out);
    /* 3 ms first drain + 8 ms first settle (total 11) + 3 ms second drain (14) + 8 ms second settle = 22 ms */
    assert(res.waited_ms == 22u);
    assert(tr.last_read_pos == 24u && tr.last_write_pos == 24u);
}

void test_message_arriving_and_draining_during_settle_restarts_settle()
{
    std::vector<uint8_t> vm(kVmSize, 0u);
    init_valid_mo(vm, 1024u, 0u, 12u, 12u, 0u);
    FakeClock clk{};
    clk.vm              = &vm;
    clk.drain_at_ms     = 3u;
    clk.new_read_pos    = 12u;
    clk.second_msg_ms   = 5u; /* arrives during the first 8 ms settle */
    clk.second_drain_ms = 6u; /* AND drains before the first 8 ms settle returns at t=11! */
    g_clock = &clk;
    acv::MoSyncTracker tr{};

    auto res = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(res.checked && res.saw_pending && res.settled && !res.timed_out);
    /* 3 ms first drain + 8 ms first settle (t=11, sees read/write moved 12->24) + 8 ms fresh settle = 19 ms */
    assert(res.waited_ms == 19u);
    assert(tr.last_read_pos == 24u && tr.last_write_pos == 24u);
}

void test_budget_exhausted_during_settle_reports_timeout_not_settled()
{
    std::vector<uint8_t> vm(kVmSize, 0u);
    init_valid_mo(vm, 1024u, 0u, 12u, 12u, 0u);
    FakeClock clk{};
    clk.vm           = &vm;
    clk.drain_at_ms  = 24u; /* drains with only 1 ms left in 25 ms budget (< 8 ms settle) */
    clk.new_read_pos = 12u;
    g_clock = &clk;
    acv::MoSyncTracker tr{};

    auto res = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 25u, 8u);
    assert(res.checked && res.saw_pending);
    assert(res.timed_out);
    assert(!res.settled);
    assert(res.waited_ms == 25u);
    assert(res.final_unread == 0u);
    /* Tracker was NOT marked settled, so a subsequent call with fresh budget still settles once */
    assert(!tr.initialized);

    auto res2 = acv::mo_wait_queue_drained(vm.data(), vm.size(), tr, fake_sleep_ms, 200u, 8u);
    assert(res2.checked && res2.settled && !res2.timed_out && res2.waited_ms == 8u);
    assert(tr.initialized && tr.last_read_pos == 12u);
}

} // namespace

int main()
{
    test_path_matching();
    test_invalid_or_uninitialized_vm();
    test_idle_boot_has_zero_overhead();
    test_drains_pending_moms_and_settles();
    test_just_drained_before_hook_still_settles_once();
    test_timeout_never_deadlocks();
    test_message_arriving_during_settle_drains_and_settles_again();
    test_message_arriving_and_draining_during_settle_restarts_settle();
    test_budget_exhausted_during_settle_reports_timeout_not_settled();
    std::puts("test_acv_mo_sync: all tests passed");
    return 0;
}
