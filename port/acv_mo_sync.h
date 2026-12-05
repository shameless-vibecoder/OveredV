#pragma once

#include <cstddef>
#include <cstdint>

namespace acv {

/* BLUS30516 v01.03 MagicOrchestra (MO_Mgr) async bank-unload synchronization.
 *
 * ACV's UnloadBank (func_00E0F3A8) synchronously removes a bank from FMOD and
 * enqueues an asynchronous 12-byte "MOMS" (type=5, sub=2, bank_id) message into
 * MO_Mgr + 0xA0 (BankSetMessageBuff), which MOMainThread consumes on a 5 ms
 * sleep tick. On fast SSDs, InstallDiskMount (bgm, se_stream) and scene sound
 * loaders (se_ac, se_weapon, se_booster, se_bombs, se_enemy, se_fe, garage)
 * reload the same bank IDs in < 1 ms before MOMainThread wakes up; MOMainThread
 * then processes the stale unload message and wipes the newly-reloaded banks,
 * leaving missions with no music and no combat SFX.
 *
 * Hooking .fev stat/open probes before MO_Mgr::LoadBank and waiting for the
 * "MOMS" queue to drain + settle eliminates the race with zero hot-path cost. */

struct MoQueueState {
    uint32_t mo_mgr       = 0;
    uint32_t buf_ptr      = 0;
    uint32_t cap          = 0;
    uint32_t read_pos     = 0;
    uint32_t write_pos    = 0;
    uint32_t unread_bytes = 0;
    uint32_t peek_magic   = 0;
    bool     valid        = false;
};

struct MoSyncTracker {
    bool     initialized    = false;
    uint32_t last_mo_mgr    = 0;
    uint32_t last_read_pos  = 0;
    uint32_t last_write_pos = 0;
};

struct MoSyncResult {
    bool     checked     = false;
    bool     saw_pending = false;
    bool     settled     = false;
    bool     timed_out   = false;
    uint32_t waited_ms   = 0;
    uint32_t initial_unread = 0;
    uint32_t final_unread   = 0;
};

bool mo_path_is_fev(const char* guest_path);

MoQueueState mo_read_queue_state(const uint8_t* vm, size_t vm_size);

MoSyncResult mo_wait_queue_drained(const uint8_t* vm,
                                   size_t vm_size,
                                   MoSyncTracker& tracker,
                                   void (*sleep_ms_fn)(uint32_t),
                                   uint32_t max_wait_ms = 500u,
                                   uint32_t settle_ms   = 8u);

#ifndef ACV_MO_SYNC_UNIT_TEST
void mo_sync_install_hooks();
#endif

} // namespace acv
