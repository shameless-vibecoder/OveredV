#include "acv_fps.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>

#ifndef ACV_FPS_UNIT_TEST
#  include "ps3emu/ppu_lift.h"
extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}
void func_0117ABE0(ppu_context* ctx); /* DLDefaultFlipController_Ps3Gcm::Flip */
void func_0117AE68(ppu_context* ctx); /* DLDefaultFlipController_Ps3Gcm::SetFlipMode */
void func_011ABD60(ppu_context* ctx); /* DLFrameSkipFlipController_Ps3Gcm::Flip */
void func_011AC518(ppu_context* ctx); /* DLFrameSkipFlipController_Ps3Gcm::SetFlipMode */
#endif

namespace acv {

int32_t fps_remap_flip_mode(int32_t requested_mode, bool sp_60fps_active)
{
    if (sp_60fps_active && requested_mode == 2) {
        return 1;
    }
    return requested_mode;
}

uint32_t fps_effective_vblank_interval(int32_t native_mode, bool sp_60fps_active)
{
    if (native_mode != 2) {
        return 0u;
    }
    return sp_60fps_active ? 1u : 2u;
}

FpsControllerTracker::Entry* FpsControllerTracker::find_or_alloc(uint32_t obj_va)
{
    if (obj_va == 0u) return nullptr;
    for (int i = 0; i < kMaxControllers; i++) {
        if (entries[i].used && entries[i].obj_va == obj_va) {
            return &entries[i];
        }
    }
    for (int i = 0; i < kMaxControllers; i++) {
        if (!entries[i].used) {
            entries[i] = Entry{};
            entries[i].used   = true;
            entries[i].obj_va = obj_va;
            return &entries[i];
        }
    }
    /* Table full: never evict a currently overridden controller if a non-overridden slot exists. */
    for (int i = 0; i < kMaxControllers; i++) {
        if (!entries[i].overridden) {
            entries[i] = Entry{};
            entries[i].used   = true;
            entries[i].obj_va = obj_va;
            return &entries[i];
        }
    }
    return nullptr;
}

int32_t FpsControllerTracker::on_set_flip_mode(uint32_t obj_va, int32_t requested_mode,
                                               bool sp_60fps_active)
{
    const int32_t eff = fps_remap_flip_mode(requested_mode, sp_60fps_active);
    if (Entry* e = find_or_alloc(obj_va)) {
        e->native_mode = requested_mode;
        e->overridden  = (eff != requested_mode);
    }
    return eff;
}

uint32_t FpsControllerTracker::on_flip(uint32_t obj_va, uint32_t current_interval,
                                       bool sp_60fps_active, int32_t* out_native_mode)
{
    Entry* e = find_or_alloc(obj_va);
    if (!e) {
        if (out_native_mode) *out_native_mode = static_cast<int32_t>(current_interval);
        return 0u;
    }
    if (e->native_mode == 0 && !e->overridden) {
        e->native_mode = static_cast<int32_t>(current_interval);
    }
    if (out_native_mode) *out_native_mode = e->native_mode;
    const uint32_t want = fps_effective_vblank_interval(e->native_mode, sp_60fps_active);
    if (want != 0u) {
        e->overridden = (want != static_cast<uint32_t>(e->native_mode));
    }
    return want;
}

#ifndef ACV_FPS_UNIT_TEST

namespace {

constexpr uint32_t kAddrDefaultFlip        = 0x0117ABE0u;
constexpr uint32_t kAddrDefaultSetFlipMode = 0x0117AE68u;
constexpr uint32_t kAddrSkipFlip           = 0x011ABD60u;
constexpr uint32_t kAddrSkipSetFlipMode    = 0x011AC518u;

std::atomic<bool>    g_sp_60fps_active{false};
std::atomic<bool>    g_online_locked{false};
std::atomic<float>   g_measured_fps{0.0f};
std::atomic<int32_t> g_last_native_mode{0};

/* Flip controllers are mutated strictly on ACV's render/flip PPU thread. */
FpsControllerTracker g_default_tracker{};
FpsControllerTracker g_skip_tracker{};

uint64_t g_fps_window_start_us = 0;
uint32_t g_fps_window_frames   = 0;

bool fps_trace_enabled()
{
    static int s_trace = -1;
    if (s_trace < 0) {
        const char* e = std::getenv("ACV_FPS_TRACE");
        s_trace = (e && e[0] && e[0] != '0') ? 1 : 0;
    }
    return s_trace != 0;
}

inline bool valid_guest_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xD0000000u && (ea & 3u) == 0u;
}

uint64_t now_us()
{
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

void record_flip_sample(const char* kind, int32_t native_mode, uint32_t eff_interval)
{
    const uint64_t t = now_us();
    if (g_fps_window_start_us == 0 || t < g_fps_window_start_us) {
        g_fps_window_start_us = t;
        g_fps_window_frames   = 1;
        return;
    }
    g_fps_window_frames++;
    const uint64_t elapsed = t - g_fps_window_start_us;
    if (elapsed >= 1000000ull) {
        const float fps = static_cast<float>(g_fps_window_frames) * 1000000.0f /
                          static_cast<float>(elapsed);
        g_measured_fps.store(fps, std::memory_order_release);
        if (fps_trace_enabled()) {
            std::printf("[ACV-FPS] %s measured=%.1f fps (native_mode=%d eff_vblanks=%u sp_60fps=%d)\n",
                        kind, fps, native_mode, eff_interval,
                        g_sp_60fps_active.load(std::memory_order_acquire) ? 1 : 0);
            std::fflush(stdout);
        }
        g_fps_window_start_us = t;
        g_fps_window_frames   = 0;
    }
}

void handle_set_flip_mode(ppu_context* ctx, FpsControllerTracker& tracker, const char* kind,
                          void (*orig)(ppu_context*))
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    const int32_t  req    = static_cast<int32_t>(ctx->gpr[4]);
    const bool     en60   = g_sp_60fps_active.load(std::memory_order_acquire);
    const int32_t  eff    = tracker.on_set_flip_mode(obj_va, req, en60);

    g_last_native_mode.store(req, std::memory_order_release);

    if (fps_trace_enabled()) {
        std::printf("[ACV-FPS] %s::SetFlipMode(obj=0x%08X) req=%d -> eff=%d (sp_60fps=%d online_lock=%d)\n",
                    kind, obj_va, req, eff, en60 ? 1 : 0,
                    g_online_locked.load(std::memory_order_acquire) ? 1 : 0);
        std::fflush(stdout);
    }
    ctx->gpr[4] = static_cast<int64_t>(eff);
    orig(ctx);
}

void handle_flip(ppu_context* ctx, FpsControllerTracker& tracker, uint32_t interval_off,
                 const char* kind, void (*orig)(ppu_context*))
{
    const uint32_t obj_va = static_cast<uint32_t>(ctx->gpr[3]);
    uint32_t cur_iv = 0u;
    int32_t  native_mode = 0;
    if (valid_guest_ptr(obj_va)) {
        cur_iv = vm_read32(obj_va + interval_off);
        const bool en60 = g_sp_60fps_active.load(std::memory_order_acquire);
        const uint32_t want_iv = tracker.on_flip(obj_va, cur_iv, en60, &native_mode);
        g_last_native_mode.store(native_mode, std::memory_order_release);
        if (want_iv != 0u && cur_iv != want_iv) {
            vm_write32(obj_va + interval_off, want_iv);
            cur_iv = want_iv;
            if (fps_trace_enabled()) {
                std::printf("[ACV-FPS] %s::Flip live-switched vblanks -> %u (obj=0x%08X native_mode=%d sp_60fps=%d)\n",
                            kind, want_iv, obj_va, native_mode, en60 ? 1 : 0);
                std::fflush(stdout);
            }
        }
    }
    record_flip_sample(kind, native_mode, cur_iv);
    orig(ctx);
}

void hook_default_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_default_tracker, "DefaultFlip", func_0117AE68);
}

void hook_default_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_default_tracker, 0x14u, "DefaultFlip", func_0117ABE0);
}

void hook_skip_set_flip_mode(ppu_context* ctx)
{
    handle_set_flip_mode(ctx, g_skip_tracker, "FrameSkipFlip", func_011AC518);
}

void hook_skip_flip(ppu_context* ctx)
{
    handle_flip(ctx, g_skip_tracker, 0x10u, "FrameSkipFlip", func_011ABD60);
}

} // namespace

void fps_install_hooks()
{
    ppu_register_function(kAddrDefaultFlip,        hook_default_flip);
    ppu_register_function(kAddrDefaultSetFlipMode, hook_default_set_flip_mode);
    ppu_register_function(kAddrSkipFlip,           hook_skip_flip);
    ppu_register_function(kAddrSkipSetFlipMode,    hook_skip_set_flip_mode);
}

void fps_set_sp_60fps(bool enabled, bool online_locked)
{
    g_online_locked.store(online_locked, std::memory_order_release);
    g_sp_60fps_active.store(enabled && !online_locked, std::memory_order_release);
}

bool fps_is_sp_60fps_active()
{
    return g_sp_60fps_active.load(std::memory_order_acquire);
}

bool fps_is_online_locked()
{
    return g_online_locked.load(std::memory_order_acquire);
}

float fps_get_measured_fps()
{
    return g_measured_fps.load(std::memory_order_acquire);
}

int32_t fps_get_native_mode()
{
    return g_last_native_mode.load(std::memory_order_acquire);
}

#else /* ACV_FPS_UNIT_TEST */

void fps_install_hooks() {}
void fps_set_sp_60fps(bool, bool) {}
bool fps_is_sp_60fps_active() { return false; }
bool fps_is_online_locked() { return false; }
float fps_get_measured_fps() { return 0.0f; }
int32_t fps_get_native_mode() { return 0; }

#endif /* ACV_FPS_UNIT_TEST */

} // namespace acv
