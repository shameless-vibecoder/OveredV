#include "acv_fps.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <mutex>

#ifndef ACV_FPS_UNIT_TEST
#  include "ps3emu/ppu_lift.h"
#  include "acv_game_calls.h"
extern "C" {
extern uint8_t* vm_base;
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
}
#endif

namespace acv {

int32_t fps_remap_flip_mode(int32_t requested_mode, bool fps60_active)
{
    if (fps60_active && requested_mode == 2) {
        return 1;
    }
    return requested_mode;
}

uint32_t fps_effective_vblank_interval(int32_t native_mode, bool fps60_active)
{
    if (native_mode != 2) {
        return 0u;
    }
    return fps60_active ? 1u : 2u;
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
                                               bool fps60_active)
{
    const int32_t eff = fps_remap_flip_mode(requested_mode, fps60_active);
    if (Entry* e = find_or_alloc(obj_va)) {
        e->native_mode = requested_mode;
        e->overridden  = (eff != requested_mode);
    }
    return eff;
}

uint32_t FpsControllerTracker::on_flip(uint32_t obj_va, uint32_t current_interval,
                                       bool fps60_active, int32_t* out_native_mode)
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
    const uint32_t want = fps_effective_vblank_interval(e->native_mode, fps60_active);
    if (want != 0u) {
        e->overridden = (want != static_cast<uint32_t>(e->native_mode));
    }
    return want;
}

void FpsTelemetryTracker::reset()
{
    head    = 0;
    count   = 0;
    last_us = 0;
}

void FpsTelemetryTracker::record(uint64_t now_us)
{
    if (last_us == 0 || now_us <= last_us) {
        last_us = now_us;
        return;
    }
    const uint64_t dt_us = now_us - last_us;
    last_us = now_us;
    /* Ignore multi-second pauses (sleep/minimized/modal pause) so 1% low stays meaningful. */
    if (dt_us > 2000000ull) {
        return;
    }
    const float dt_ms = std::clamp(static_cast<float>(dt_us) * 0.001f, 0.25f, 1000.0f);
    samples_ms[head] = dt_ms;
    head = (head + 1) % kWindowSamples;
    if (count < kWindowSamples) ++count;
}

FpsTelemetry FpsTelemetryTracker::snapshot() const
{
    FpsTelemetry out{};
    if (count <= 0) return out;

    /* Copy recent samples newest-first for rolling ~500ms FPS and 1% low, plus oldest-first graph. */
    float sorted_desc[kWindowSamples];
    double roll_sum_ms = 0.0;
    int    roll_n      = 0;
    for (int i = 0; i < count; ++i) {
        const int idx = (head - 1 - i + kWindowSamples) % kWindowSamples;
        const float ms = samples_ms[idx];
        sorted_desc[i] = ms;
        if (i == 0) out.frametime_last_ms = ms;
        if (roll_n < 2 || roll_sum_ms < 500.0) {
            roll_sum_ms += static_cast<double>(ms);
            ++roll_n;
        }
    }

    if (roll_n > 0 && roll_sum_ms > 0.0) {
        out.frametime_ms = static_cast<float>(roll_sum_ms / static_cast<double>(roll_n));
        out.fps          = (out.frametime_ms > 0.0f) ? (1000.0f / out.frametime_ms) : 0.0f;
        out.valid        = true;
    }

    /* 1% low FPS: average frame time of the slowest max(1, count / 100) frames in the window. */
    const int slow_n = std::max(1, count / 100);
    std::nth_element(sorted_desc, sorted_desc + slow_n, sorted_desc + count,
                     [](float a, float b) { return a > b; });
    double slow_sum_ms = 0.0;
    for (int i = 0; i < slow_n; ++i) slow_sum_ms += static_cast<double>(sorted_desc[i]);
    const float slow_avg_ms = static_cast<float>(slow_sum_ms / static_cast<double>(slow_n));
    out.fps_1pct_low = (slow_avg_ms > 0.0f) ? (1000.0f / slow_avg_ms) : 0.0f;

    /* Chronological graph history (oldest..newest, up to kGraphSamples). */
    const int hist_n = std::min(count, FpsTelemetry::kGraphSamples);
    out.history_count = hist_n;
    float peak_ms = 0.0f;
    for (int i = 0; i < hist_n; ++i) {
        const int age = hist_n - 1 - i;
        const int idx = (head - 1 - age + kWindowSamples) % kWindowSamples;
        const float ms = samples_ms[idx];
        out.history_ms[i] = ms;
        if (ms > peak_ms) peak_ms = ms;
    }
    out.frametime_max_ms = peak_ms;
    return out;
}

#ifndef ACV_FPS_UNIT_TEST

namespace {

constexpr uint32_t kAddrDefaultFlip        = 0x0117ABE0u;
constexpr uint32_t kAddrDefaultSetFlipMode = 0x0117AE68u;
constexpr uint32_t kAddrSkipFlip           = 0x011ABD60u;
constexpr uint32_t kAddrSkipSetFlipMode    = 0x011AC518u;

std::atomic<bool>    g_60fps_active{false};
std::atomic<float>   g_measured_fps{0.0f};
std::atomic<int32_t> g_last_native_mode{0};

/* Flip controllers are mutated strictly on ACV's render/flip PPU thread. */
FpsControllerTracker g_default_tracker{};
FpsControllerTracker g_skip_tracker{};

std::mutex          g_telemetry_mtx;
FpsTelemetryTracker g_present_telemetry{};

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
            std::printf("[ACV-FPS] %s measured=%.1f fps (native_mode=%d eff_vblanks=%u fps60=%d)\n",
                        kind, fps, native_mode, eff_interval,
                        g_60fps_active.load(std::memory_order_acquire) ? 1 : 0);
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
    const bool     en60   = g_60fps_active.load(std::memory_order_acquire);
    const int32_t  eff    = tracker.on_set_flip_mode(obj_va, req, en60);

    g_last_native_mode.store(req, std::memory_order_release);

    if (fps_trace_enabled()) {
        std::printf("[ACV-FPS] %s::SetFlipMode(obj=0x%08X) req=%d -> eff=%d (fps60=%d)\n",
                    kind, obj_va, req, eff, en60 ? 1 : 0);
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
        const bool en60 = g_60fps_active.load(std::memory_order_acquire);
        const uint32_t want_iv = tracker.on_flip(obj_va, cur_iv, en60, &native_mode);
        g_last_native_mode.store(native_mode, std::memory_order_release);
        if (want_iv != 0u && cur_iv != want_iv) {
            vm_write32(obj_va + interval_off, want_iv);
            cur_iv = want_iv;
            if (fps_trace_enabled()) {
                std::printf("[ACV-FPS] %s::Flip live-switched vblanks -> %u (obj=0x%08X native_mode=%d fps60=%d)\n",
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

/* ACV_BENCH_PROF=<delay_s>,<seconds>,<file prefix>: one unattended profile session
 * (render phases per present + what each guest thread waited on). Benchmark aid. */
extern "C" {
void rsx_prof_begin(const char* prefix);
int  rsx_prof_end(char* digest, size_t cap);
struct acv_waits_ent { uint32_t tid; int32_t hle; uint32_t key; uint32_t obj; const char* name; uint64_t ticks; uint32_t n; };
extern volatile int g_waits_armed;
extern acv_waits_ent g_waits[65536];
uint64_t ppu_waits_now(void);
}
static void bench_prof_start_once()
{
    static std::atomic<bool> started{false};
    if (started.exchange(true)) return;
    const char* e = std::getenv("ACV_BENCH_PROF");
    if (!e || !*e) return;
    int delay = 0, secs = 0; char prefix[512] = "";
    if (std::sscanf(e, "%d,%d,%511s", &delay, &secs, prefix) != 3 || delay < 0 || secs <= 0) return;
    std::string pfx = prefix;
    std::thread([delay, secs, pfx]() {
        std::this_thread::sleep_for(std::chrono::seconds(delay));
        std::memset(static_cast<void*>(g_waits), 0, sizeof(g_waits));
        const uint64_t w0 = ppu_waits_now();
        const auto c0 = std::chrono::steady_clock::now();
        g_waits_armed = 1;
        rsx_prof_begin(pfx.c_str());
        std::this_thread::sleep_for(std::chrono::seconds(secs));
        g_waits_armed = 0;
        const double win_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - c0).count();
        const uint64_t dw = ppu_waits_now() - w0;
        const double tms = (dw > 0 && win_ms > 0.0) ? (win_ms / static_cast<double>(dw)) : 0.0;
        char digest[256] = "";
        const int n = rsx_prof_end(digest, sizeof digest);
        std::FILE* f = std::fopen((pfx + "_waits.txt").c_str(), "w");
        if (!f) return;
        std::fprintf(f, "window %.0f ms, %d presents, %s\n", win_ms, n, digest);
        struct G { uint32_t tid; int32_t hle; uint32_t key; const char* name; double ms; uint64_t n; };
        std::vector<G> g;
        for (unsigned i = 0; i < 65536; i++) {
            const acv_waits_ent& w = g_waits[i];
            if (!w.n) continue;
            size_t k = 0;
            while (k < g.size() && (g[k].tid != w.tid || g[k].hle != w.hle || g[k].key != w.key)) k++;
            if (k == g.size()) g.push_back({w.tid, w.hle, w.key, w.name, 0.0, 0});
            g[k].ms += static_cast<double>(w.ticks) * tms; g[k].n += w.n;
        }
        std::sort(g.begin(), g.end(), [](const G& a, const G& b) { return a.ms > b.ms; });
        for (size_t i = 0; i < g.size() && i < 60; i++)
            std::fprintf(f, "tid %3u %s %08X %-34s %6.1f%%  %8.3f ms/present  %llu calls\n", g[i].tid,
                         g[i].hle ? "hle" : "sys", g[i].key, g[i].name ? g[i].name : "", 100.0 * g[i].ms / win_ms,
                         n > 0 ? g[i].ms / n : 0.0, static_cast<unsigned long long>(g[i].n));
        std::fclose(f);
    }).detach();
}

/* ACV_FRAME_LOG=<file>: one present interval (ms) per line. Benchmark aid. */
static void bench_frame_log(uint64_t t_us)
{
    static std::FILE* s_log = nullptr;
    static int s_state = 0;
    static uint64_t s_last = 0;
    static unsigned s_n = 0;
    if (s_state == 0) {
        const char* e = std::getenv("ACV_FRAME_LOG");
        s_log = (e && *e) ? std::fopen(e, "w") : nullptr;
        s_state = s_log ? 1 : -1;
    }
    if (s_state > 0) {
        if (s_last && t_us > s_last) {
            std::fprintf(s_log, "%.3f\n", static_cast<double>(t_us - s_last) * 0.001);
            if ((++s_n & 63u) == 0) std::fflush(s_log);
        }
        s_last = t_us;
    }
}

void fps_record_present_frame()
{
    const uint64_t t = now_us();
    bench_prof_start_once();
    bench_frame_log(t);
    std::lock_guard<std::mutex> lk(g_telemetry_mtx);
    g_present_telemetry.record(t);
}

FpsTelemetry fps_get_telemetry()
{
    std::lock_guard<std::mutex> lk(g_telemetry_mtx);
    return g_present_telemetry.snapshot();
}

void fps_set_60fps(bool enabled)
{
    g_60fps_active.store(enabled, std::memory_order_release);
}

bool fps_is_60fps_active()
{
    return g_60fps_active.load(std::memory_order_acquire);
}

float fps_get_measured_fps()
{
    const float flip_fps = g_measured_fps.load(std::memory_order_acquire);
    if (flip_fps > 0.1f) return flip_fps;
    std::lock_guard<std::mutex> lk(g_telemetry_mtx);
    const FpsTelemetry snap = g_present_telemetry.snapshot();
    return snap.valid ? snap.fps : 0.0f;
}

int32_t fps_get_native_mode()
{
    return g_last_native_mode.load(std::memory_order_acquire);
}

#else /* ACV_FPS_UNIT_TEST */

void fps_install_hooks() {}
void fps_record_present_frame() {}
FpsTelemetry fps_get_telemetry() { return FpsTelemetry{}; }
void fps_set_60fps(bool) {}
bool fps_is_60fps_active() { return false; }
float fps_get_measured_fps() { return 0.0f; }
int32_t fps_get_native_mode() { return 0; }

#endif /* ACV_FPS_UNIT_TEST */

} // namespace acv
