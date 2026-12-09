#include "acv_camera.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#ifndef ACV_CAMERA_UNIT_TEST
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include "ps3emu/ppu_lift.h"
#  include "vm.h"
#  include "acv_game_calls.h"
extern "C" {
void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
void ps3_setenv(const char* name, const char* value);
void rsx_d3d12_set_ui_letterbox(int full_frame_16x9);
int  rsx_d3d12_ui_letterbox_active(void);
}
#endif

namespace acv {

namespace {

constexpr float kNativeAspect = 16.0f / 9.0f;
constexpr float kPi           = 3.14159265358979323846f;
constexpr float kDegToRad     = kPi / 180.0f;
constexpr float kRadToDeg     = 180.0f / kPi;

inline bool ieq(const char* a, const char* b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

} // namespace

float CameraFloatCache::resolve_original(uint32_t addr, uint32_t cur_bits, float cur_val)
{
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].addr == addr) {
            if (entries[i].written_bits == cur_bits) {
                return entries[i].orig_val;
            }
            entries[i].orig_val = cur_val;
            entries[i].written_bits = cur_bits;
            return cur_val;
        }
    }
    return cur_val;
}

void CameraFloatCache::record_write(uint32_t addr, uint32_t written_bits, float orig_val)
{
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].addr == addr) {
            entries[i].written_bits = written_bits;
            entries[i].orig_val = orig_val;
            return;
        }
    }
    for (int i = 0; i < kCapacity; ++i) {
        if (!entries[i].used) {
            entries[i] = Entry{ addr, written_bits, orig_val, true };
            return;
        }
    }
    const int slot = next_evict % kCapacity;
    next_evict = (slot + 1) % kCapacity;
    entries[slot] = Entry{ addr, written_bits, orig_val, true };
}

void CameraFloatCache::clear()
{
    for (int i = 0; i < kCapacity; ++i) entries[i] = Entry{};
    next_evict = 0;
}

float RenderCtxFovCache::resolve_from_render_ctx(uint32_t render_ctx, float cur_fov_deg) const
{
    if (!std::isfinite(cur_fov_deg)) return cur_fov_deg;
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].render_ctx == render_ctx) {
            /* func_0019A738 writes fov_deg * (pi/180) into [render_ctx + 0x440], and
             * func_00196E40 converts it back via *(180/pi). Allow 0.05 deg tolerance for
             * IEEE-754 round-trip error (typically < 1e-4 deg). */
            if (std::fabs(cur_fov_deg - entries[i].written_fov_deg) <= 0.05f) {
                return entries[i].orig_fov_deg;
            }
            return cur_fov_deg;
        }
    }
    return cur_fov_deg;
}

void RenderCtxFovCache::record(uint32_t render_ctx, float written_fov_deg, float orig_fov_deg)
{
    for (int i = 0; i < kCapacity; ++i) {
        if (entries[i].used && entries[i].render_ctx == render_ctx) {
            entries[i].written_fov_deg = written_fov_deg;
            entries[i].orig_fov_deg    = orig_fov_deg;
            return;
        }
    }
    for (int i = 0; i < kCapacity; ++i) {
        if (!entries[i].used) {
            entries[i] = Entry{ render_ctx, written_fov_deg, orig_fov_deg, true };
            return;
        }
    }
    const int slot = next_evict % kCapacity;
    next_evict = (slot + 1) % kCapacity;
    entries[slot] = Entry{ render_ctx, written_fov_deg, orig_fov_deg, true };
}

void RenderCtxFovCache::clear()
{
    for (int i = 0; i < kCapacity; ++i) entries[i] = Entry{};
    next_evict = 0;
}

const char* aspect_mode_label(AspectMode mode)
{
    switch (mode) {
    case AspectMode::Native16x9: return "16:9 (Native)";
    case AspectMode::Deck16x10:  return "16:10 (Steam Deck)";
    case AspectMode::Ultra21x9:  return "21:9 (Ultrawide)";
    case AspectMode::Super32x9:  return "32:9 (Superwide)";
    case AspectMode::Auto:
    default:                     return "Auto (Window)";
    }
}

const char* aspect_mode_short_label(AspectMode mode)
{
    switch (mode) {
    case AspectMode::Native16x9: return "16:9";
    case AspectMode::Deck16x10:  return "16:10";
    case AspectMode::Ultra21x9:  return "21:9";
    case AspectMode::Super32x9:  return "32:9";
    case AspectMode::Auto:
    default:                     return "Auto";
    }
}

const char* aspect_mode_to_ini(AspectMode mode)
{
    switch (mode) {
    case AspectMode::Native16x9: return "16:9";
    case AspectMode::Deck16x10:  return "16:10";
    case AspectMode::Ultra21x9:  return "21:9";
    case AspectMode::Super32x9:  return "32:9";
    case AspectMode::Auto:
    default:                     return "auto";
    }
}

AspectMode aspect_mode_from_ini(const char* s)
{
    if (!s || !*s) return AspectMode::Auto;
    if (ieq(s, "16:9")  || ieq(s, "16x9")  || ieq(s, "native") || ieq(s, "1")) return AspectMode::Native16x9;
    if (ieq(s, "16:10") || ieq(s, "16x10") || ieq(s, "deck")   || ieq(s, "2")) return AspectMode::Deck16x10;
    if (ieq(s, "21:9")  || ieq(s, "21x9")  || ieq(s, "ultra")  || ieq(s, "3")) return AspectMode::Ultra21x9;
    if (ieq(s, "32:9")  || ieq(s, "32x9")  || ieq(s, "super")  || ieq(s, "4")) return AspectMode::Super32x9;
    return AspectMode::Auto;
}

int clamp_fov_offset(int fov_offset_deg)
{
    return std::clamp(fov_offset_deg, -10, 25);
}

std::string fov_offset_label(int fov_offset_deg)
{
    const int v = clamp_fov_offset(fov_offset_deg);
    if (v == 0) return "0 deg";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%+d deg", v);
    return buf;
}

float camera_resolve_target_aspect(AspectMode mode, unsigned win_w, unsigned win_h,
                                   std::string* out_rsx_aspect_spec)
{
    auto set_spec = [&](const std::string& s) {
        if (out_rsx_aspect_spec) *out_rsx_aspect_spec = s;
    };

    switch (mode) {
    case AspectMode::Native16x9:
        set_spec("");
        return kNativeAspect;
    case AspectMode::Deck16x10:
        set_spec("16:10");
        return 1.6f;
    case AspectMode::Ultra21x9:
        set_spec("21:9");
        return 21.0f / 9.0f;
    case AspectMode::Super32x9:
        set_spec("32:9");
        return 32.0f / 9.0f;
    case AspectMode::Auto:
    default: {
        if (win_w == 0u || win_h == 0u) {
            set_spec("");
            return kNativeAspect;
        }
        const float raw = static_cast<float>(win_w) / static_cast<float>(win_h);
        const float clamped = std::clamp(raw, 4.0f / 3.0f, 3.60f);
        if (std::fabs(clamped - kNativeAspect) <= 0.015f) {
            set_spec("");
            return kNativeAspect;
        }
        if (std::fabs(clamped - 1.6f) <= 0.005f) {
            set_spec("16:10");
            return 1.6f;
        }
        char spec[40];
        if (std::fabs(raw - clamped) <= 0.001f) {
            std::snprintf(spec, sizeof(spec), "%u:%u", win_w, win_h);
        } else {
            std::snprintf(spec, sizeof(spec), "%.4f", static_cast<double>(clamped));
        }
        set_spec(spec);
        return clamped;
    }
    }
}

float camera_effective_target_aspect(float target_aspect, bool ui_letterbox_16x9)
{
    /* Only taller-than-16:9 targets (16:10) letterbox their full-frame 2D screens to 16:9;
     * 16:9, 21:9 and 32:9 are never affected. */
    if (ui_letterbox_16x9 && std::isfinite(target_aspect) && target_aspect < kNativeAspect - 0.01f) {
        return kNativeAspect;
    }
    return target_aspect;
}

CameraProjectionResult camera_compute_projection(float orig_aspect, float orig_fov_deg,
                                                 float target_aspect, int fov_offset_deg)
{
    CameraProjectionResult out;
    out.aspect    = orig_aspect;
    out.fov_y_deg = orig_fov_deg;
    out.modified  = false;

    if (!std::isfinite(orig_aspect) || !std::isfinite(orig_fov_deg)) return out;
    /* Touch every non-square 3D scene camera: the main 16:9 view and wide sub-viewports
     * such as Workshop's 1280x542 (2.3616) AC preview. 1:1 shadow/env/cube maps stay untouched. */
    if (orig_aspect < 1.15f || orig_aspect > 3.50f) return out;
    if (orig_fov_deg < 3.0f || orig_fov_deg > 140.0f) return out;

    const float clamped_target =
        (std::isfinite(target_aspect) && target_aspect >= 1.25f && target_aspect <= 3.65f)
            ? target_aspect
            : kNativeAspect;
    const int clamped_off = clamp_fov_offset(fov_offset_deg);
    /* Main full-screen widescreen gameplay cameras (the only ones the custom FOV offset applies to). */
    const bool main_camera = (orig_aspect >= 1.55f && orig_aspect <= 1.95f);

    float eff_aspect = orig_aspect;
    float eff_fov    = orig_fov_deg;

    /* The whole 1280x720 frame is presented at clamped_target instead of 16:9, so every
     * camera's aspect scales by the same factor (reduces to clamped_target for a 16:9 camera). */
    if (std::fabs(clamped_target - kNativeAspect) > 0.01f) {
        eff_aspect = orig_aspect * (clamped_target / kNativeAspect);
        if (clamped_target < kNativeAspect) {
            /* Vert+ for taller-than-16:9 displays (e.g. Steam Deck 16:10):
             * preserve the full authored horizontal FOV so nothing is cropped on left/right. */
            const float half_orig = 0.5f * orig_fov_deg * kDegToRad;
            const float tan_new   = std::tan(half_orig) * (kNativeAspect / clamped_target);
            eff_fov = 2.0f * std::atan(tan_new) * kRadToDeg;
        }
        /* For wider-than-16:9 (21:9, 32:9): Hor+ keeps eff_fov unchanged and widens horizontal FOV. */
    }

    if (clamped_off != 0 && main_camera) {
        /* Taper custom FOV offset smoothly below 35 deg so Sniper/Scope zooms preserve magnification. */
        const float zoom_t = std::clamp((orig_fov_deg - 20.0f) / 15.0f, 0.0f, 1.0f);
        eff_fov += static_cast<float>(clamped_off) * zoom_t;
    }

    /* Guard against degenerate projection matrices; preserve narrow vanilla zooms if unmodified. */
    const float min_fov = std::min(orig_fov_deg, 20.0f);
    eff_fov = std::clamp(eff_fov, min_fov, 110.0f);

    const bool changed = (std::fabs(eff_aspect - orig_aspect) > 1e-4f) ||
                         (std::fabs(eff_fov - orig_fov_deg) > 1e-3f);
    out.aspect    = eff_aspect;
    out.fov_y_deg = eff_fov;
    out.modified  = changed;
    return out;
}

#ifndef ACV_CAMERA_UNIT_TEST

namespace {

constexpr uint32_t kAddrCamDescGetView  = 0x00DC3BF8u;
constexpr uint32_t kLrSetNearFarCaller  = 0x0019AD90u; /* func_0019AD40 -> func_00196E40 -> func_0019A738 */
constexpr uint32_t kCamScratchOffset    = 0x70000u;    /* unused 4 KB page under VM_HLE_INJECT_BASE */
constexpr uint32_t kCamScratchSlotCount = 32u;
constexpr uint32_t kCamScratchSlotBytes = 128u;        /* 32 * 128 = 4096 bytes */

std::mutex g_cam_cfg_mtx;
AspectMode g_mode                = AspectMode::Auto;
bool       g_user_rsx_override   = false;
unsigned   g_win_w               = 1280u;
unsigned   g_win_h               = 720u;
std::string g_applied_rsx_spec;
bool        g_rsx_spec_initialized = false;

std::atomic<float> g_target_aspect{kNativeAspect};
std::atomic<bool>  g_menu_letterbox{false};
std::atomic<int>   g_fov_offset{0};
std::atomic<float> g_last_orig_fov_deg{45.0f};

/* Accessed on ACV's main and render PPU threads (protected by mutex). */
std::mutex        g_cache_mtx;
CameraFloatCache  g_aspect_cache{};
RenderCtxFovCache g_rctx_fov_cache{};

std::once_flag        g_scratch_once;
uint32_t              g_scratch_base = 0u;
std::atomic<uint32_t> g_scratch_slot{0u};

uint32_t ensure_cam_scratch_base()
{
    std::call_once(g_scratch_once, []() {
        const uint32_t ea = VM_HLE_INJECT_BASE + kCamScratchOffset;
        const uint32_t sz = kCamScratchSlotCount * kCamScratchSlotBytes;
        if (vm_commit(ea, sz) == CELL_OK) {
            std::memset(vm_base + ea, 0, sz);
            g_scratch_base = ea;
        }
    });
    return g_scratch_base;
}

inline bool valid_guest_ptr(uint32_t ea)
{
    return ea >= 0x00010000u && ea < 0xE0000000u && (ea & 3u) == 0u;
}

inline uint32_t float_to_bits(float v)
{
    uint32_t b = 0u;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

inline float bits_to_float(uint32_t b)
{
    float v = 0.0f;
    std::memcpy(&v, &b, sizeof(v));
    return v;
}

bool camera_trace_enabled()
{
    static int s_trace = -1;
    if (s_trace < 0) {
        const char* e = std::getenv("ACV_CAMERA_TRACE");
        s_trace = (e && e[0] && e[0] != '0') ? 1 : 0;
    }
    return s_trace != 0;
}

float parse_env_aspect_fallback(const char* s)
{
    if (!s || !*s) return kNativeAspect;
    char* end = nullptr;
    double a = std::strtod(s, &end);
    if (end && (*end == ':' || *end == 'x' || *end == 'X' || *end == '/')) {
        const double b = std::strtod(end + 1, nullptr);
        a = (b > 0.0) ? (a / b) : 0.0;
    }
    if (a >= 0.5 && a <= 8.0) return static_cast<float>(a);
    return kNativeAspect;
}

void sync_aspect_locked()
{
    if (g_user_rsx_override) {
        const float env_ar = parse_env_aspect_fallback(std::getenv("RSX_ASPECT"));
        g_target_aspect.store(env_ar, std::memory_order_release);
        return;
    }
    std::string spec;
    const float ar = camera_resolve_target_aspect(g_mode, g_win_w, g_win_h, &spec);
    g_target_aspect.store(ar, std::memory_order_release);
    if (!g_rsx_spec_initialized || spec != g_applied_rsx_spec) {
        g_applied_rsx_spec = spec;
        g_rsx_spec_initialized = true;
        ps3_setenv("RSX_ASPECT", spec.c_str());
        ps3_setenv("ACV_LAUNCHER_ASPECT", "1");
    }
}

void hook_cam_desc_get_view(ppu_context* ctx)
{
    /* Verify we were invoked via func_0019A738's exact bctrl call site:
     *   r31 == r4 (cam_desc)
     *   r20 == render_ctx, r21 == (r20 + 0x400) & 0xFFFFFFFF
     *   r3  == (r1 + 0x130) & 0xFFFFFFFF
     * Works identically in monolithic and OVEREDV_SPLIT (DS_NO_SHADOW_STACK) builds. */
    const uint32_t cam_desc    = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t r31         = static_cast<uint32_t>(ctx->gpr[31]);
    const uint32_t render_ctx  = static_cast<uint32_t>(ctx->gpr[20]);
    const uint32_t r21         = static_cast<uint32_t>(ctx->gpr[21]);
    const uint32_t r3          = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t expected_r3 = static_cast<uint32_t>(ctx->gpr[1] + 0x130u);
    const bool from_set_camera =
        (cam_desc == r31 &&
         r3 == expected_r3 &&
         valid_guest_ptr(cam_desc) &&
         valid_guest_ptr(render_ctx) &&
         r21 == static_cast<uint32_t>(render_ctx + 0x400u));
    const uint32_t caller_lr = from_set_camera
        ? static_cast<uint32_t>(vm_read64(ctx->gpr[1] + 0x540u))
        : 0u;

    /* Run the real view-matrix builder on the untouched guest CamDesc first. */
    func_00DC3BF8(ctx);

    if (!from_set_camera) return;

    const uint32_t is_ortho    = vm_read32(cam_desc + 0x48u);
    const uint32_t cur_fv_bits = vm_read32(cam_desc + 0x40u);
    const float    cur_fv      = bits_to_float(cur_fv_bits);

    if (is_ortho != 0u) {
        /* func_0019A738 still writes [cam_desc + 0x40] * deg2rad into [render_ctx + 0x440]
         * on the ortho path; refresh render_ctx state so stale perspective data never lingers. */
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        g_rctx_fov_cache.record(render_ctx, cur_fv, cur_fv);
        return;
    }

    const uint32_t aspect_ea   = render_ctx + 0x4C0u;
    const uint32_t cur_ar_bits = vm_read32(aspect_ea);
    const float    cur_ar      = bits_to_float(cur_ar_bits);

    float orig_ar = cur_ar;
    float orig_fv = cur_fv;
    {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        orig_ar = g_aspect_cache.resolve_original(aspect_ea, cur_ar_bits, cur_ar);
        if (caller_lr == kLrSetNearFarCaller) {
            /* func_0019AD40 (SetNearFar) populated stack cam_desc + 0x40 via func_00196E40
             * from [render_ctx + 0x440], which already carries our previous effective FOV. */
            orig_fv = g_rctx_fov_cache.resolve_from_render_ctx(render_ctx, cur_fv);
        }
    }

    if (orig_ar >= 1.55f && orig_ar <= 1.95f && orig_fv >= 3.0f && orig_fv <= 140.0f) {
        g_last_orig_fov_deg.store(orig_fv, std::memory_order_release);
    }

    const float target_ar = camera_effective_target_aspect(
        g_target_aspect.load(std::memory_order_acquire),
        rsx_d3d12_ui_letterbox_active() != 0);
    const int   fov_off   = g_fov_offset.load(std::memory_order_acquire);
    const auto  res       = camera_compute_projection(orig_ar, orig_fv, target_ar, fov_off);

    const uint32_t new_ar_bits = float_to_bits(res.aspect);
    const uint32_t new_fv_bits = float_to_bits(res.fov_y_deg);
    if (new_ar_bits != cur_ar_bits) {
        vm_write32(aspect_ea, new_ar_bits);
    }

    /* Never mutate the caller's guest CamDesc in place: other render passes (Workshop,
     * post-FX, UI 3D) copy persistent heap CamDescs via func_00DC3FA8/func_00DC3B08.
     * Instead, redirect func_0019A738's callee-saved r31 (used only for +0x48 and +0x40
     * before func_0019A738 restores caller r31) to a scratch copy in HLE inject space. */
    float recorded_written_fv = cur_fv;
    if (new_fv_bits != cur_fv_bits) {
        const uint32_t scratch_base = ensure_cam_scratch_base();
        if (scratch_base != 0u) {
            const uint32_t slot = g_scratch_slot.fetch_add(1u, std::memory_order_relaxed) &
                                  (kCamScratchSlotCount - 1u);
            const uint32_t scratch_ea = scratch_base + slot * kCamScratchSlotBytes;
            vm_write32(scratch_ea + 0x40u, new_fv_bits);
            vm_write32(scratch_ea + 0x48u, 0u);
            ctx->gpr[31] = scratch_ea;
            recorded_written_fv = res.fov_y_deg;
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_cache_mtx);
        g_rctx_fov_cache.record(render_ctx, recorded_written_fv, orig_fv);
        if (res.modified || new_ar_bits != cur_ar_bits) {
            g_aspect_cache.record_write(aspect_ea, new_ar_bits, orig_ar);
        }
    }

    if (camera_trace_enabled()) {
        static std::mutex s_trace_mtx;
        static int s_log_count = 0;
        static uint32_t s_seen_lrs[32]{};
        static int s_seen_cnt[32]{};
        static int s_num_lrs = 0;
        std::lock_guard<std::mutex> tlk(s_trace_mtx);
        int slot = -1;
        for (int i = 0; i < s_num_lrs; ++i) {
            if (s_seen_lrs[i] == caller_lr) { slot = i; break; }
        }
        if (slot < 0 && s_num_lrs < 32) {
            slot = s_num_lrs++;
            s_seen_lrs[slot] = caller_lr;
            s_seen_cnt[slot] = 0;
        }
        const bool print_it = (slot >= 0 && s_seen_cnt[slot] < 6) || (s_log_count % 1000 == 0);
        if (slot >= 0) s_seen_cnt[slot]++;
        if (print_it) {
            const float near_z = bits_to_float(vm_read32(render_ctx + 0x444u));
            const float far_z  = bits_to_float(vm_read32(render_ctx + 0x448u));
            std::printf("[ACV-Camera] #%06d lr=0x%08X rctx=0x%08X ar=%.4f->%.4f cur_fv=%.2f orig_fv=%.2f->%.2f z=[%.2f,%.1f] off=%+d\n",
                        s_log_count, caller_lr, render_ctx,
                        static_cast<double>(orig_ar), static_cast<double>(res.aspect),
                        static_cast<double>(cur_fv), static_cast<double>(orig_fv),
                        static_cast<double>(recorded_written_fv),
                        static_cast<double>(near_z), static_cast<double>(far_z), fov_off);
            std::fflush(stdout);
        }
        s_log_count++;
    }
}

} // namespace

void camera_install_hooks()
{
    ppu_register_function(kAddrCamDescGetView, hook_cam_desc_get_view);
}

void camera_set_config(AspectMode mode, int fov_offset_deg, bool user_rsx_aspect_override)
{
    g_fov_offset.store(clamp_fov_offset(fov_offset_deg), std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_cam_cfg_mtx);
    g_mode = mode;
    g_user_rsx_override = user_rsx_aspect_override;
    /* Force re-sync of RSX_ASPECT even if config_apply_env just reset it on launch. */
    g_rsx_spec_initialized = false;
    sync_aspect_locked();
}

void camera_update_window_size(unsigned win_w, unsigned win_h)
{
    if (win_w == 0u || win_h == 0u) return;
    std::lock_guard<std::mutex> lk(g_cam_cfg_mtx);
    if (win_w == g_win_w && win_h == g_win_h && g_rsx_spec_initialized) return;
    g_win_w = win_w;
    g_win_h = win_h;
    sync_aspect_locked();
}

float camera_get_last_orig_fov_deg()
{
    return g_last_orig_fov_deg.load(std::memory_order_acquire);
}

void camera_set_menu_letterbox(bool active)
{
    if (g_menu_letterbox.exchange(active, std::memory_order_acq_rel) == active) return;
    rsx_d3d12_set_ui_letterbox(active ? 1 : 0);
}

bool camera_get_menu_letterbox()
{
    return g_menu_letterbox.load(std::memory_order_acquire);
}

#else

void  camera_install_hooks() {}
void  camera_set_config(AspectMode, int, bool) {}
void  camera_update_window_size(unsigned, unsigned) {}
float camera_get_last_orig_fov_deg() { return 45.0f; }
void  camera_set_menu_letterbox(bool) {}
bool  camera_get_menu_letterbox() { return false; }

#endif /* ACV_CAMERA_UNIT_TEST */

} // namespace acv
