/*
 * Standalone unit tests for port/acv_camera.cpp (16:10 Vert+, 21:9/32:9 Hor+,
 * Auto window aspect snapping, custom FOV + sniper zoom taper, and persistent cache).
 */
#include "acv_camera.h"

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

static bool nearf(float a, float b, float eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

static uint32_t fbits(float v)
{
    uint32_t b = 0;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}

static void test_labels_and_ini()
{
    assert(acv::aspect_mode_from_ini("auto") == acv::AspectMode::Auto);
    assert(acv::aspect_mode_from_ini("16:9") == acv::AspectMode::Native16x9);
    assert(acv::aspect_mode_from_ini("16:10") == acv::AspectMode::Deck16x10);
    assert(acv::aspect_mode_from_ini("21:9") == acv::AspectMode::Ultra21x9);
    assert(acv::aspect_mode_from_ini("32:9") == acv::AspectMode::Super32x9);
    assert(acv::aspect_mode_from_ini("bogus") == acv::AspectMode::Auto);

    for (int i = 0; i <= 4; ++i) {
        const auto m = static_cast<acv::AspectMode>(i);
        assert(acv::aspect_mode_from_ini(acv::aspect_mode_to_ini(m)) == m);
        const std::string lbl = acv::aspect_mode_label(m);
        for (unsigned char c : lbl) assert(c >= 0x20u && c <= 0x7Eu);
    }

    assert(acv::fov_offset_label(0) == "0 deg");
    assert(acv::fov_offset_label(15) == "+15 deg");
    assert(acv::fov_offset_label(-10) == "-10 deg");
    assert(acv::fov_offset_label(99) == "+25 deg");
    assert(acv::fov_offset_label(-99) == "-10 deg");
    std::printf("  [PASS] test_labels_and_ini\n");
}

static void test_resolve_target_aspect()
{
    std::string spec;
    /* Auto on 16:9 windows snaps cleanly to vanilla ("") */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 1280, 720, &spec), 16.0f / 9.0f));
    assert(spec.empty());
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 1920, 1080, &spec), 16.0f / 9.0f));
    assert(spec.empty());

    /* Auto on Steam Deck 1280x800 picks native 16:10 */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 1280, 800, &spec), 1.6f));
    assert(spec == "16:10");

    /* Auto on 21:9 (2560x1080 & 3440x1440) and 32:9 (5120x1440) */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 2560, 1080, &spec), 2560.0f / 1080.0f));
    assert(spec == "2560:1080");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 3440, 1440, &spec), 3440.0f / 1440.0f));
    assert(spec == "3440:1440");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 5120, 1440, &spec), 5120.0f / 1440.0f));
    assert(spec == "5120:1440");

    /* Extreme window aspect ratios are safely clamped to [4:3, 3.60] */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 400, 1000, &spec), 4.0f / 3.0f));
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Auto, 8000, 1000, &spec), 3.60f));

    /* Explicit presets */
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Native16x9, 1280, 800, &spec), 16.0f / 9.0f));
    assert(spec.empty());
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Deck16x10, 1920, 1080, &spec), 1.6f));
    assert(spec == "16:10");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Ultra21x9, 1280, 720, &spec), 21.0f / 9.0f));
    assert(spec == "21:9");
    assert(nearf(acv::camera_resolve_target_aspect(acv::AspectMode::Super32x9, 1280, 720, &spec), 32.0f / 9.0f));
    assert(spec == "32:9");
    std::printf("  [PASS] test_resolve_target_aspect\n");
}

static void test_projection_math()
{
    constexpr float k16x9 = 16.0f / 9.0f;
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;

    /* 1. Vanilla 16:9 + 0 deg offset -> unmodified */
    {
        auto r = acv::camera_compute_projection(k16x9, 45.0f, k16x9, 0);
        assert(!r.modified);
        assert(nearf(r.aspect, k16x9));
        assert(nearf(r.fov_y_deg, 45.0f));
    }

    /* 2. Square 1:1 shadow/env/cube map -> ALWAYS untouched even with 21:9 + +20 deg FOV */
    {
        auto r = acv::camera_compute_projection(1.0f, 90.0f, 21.0f / 9.0f, 20);
        assert(!r.modified);
        assert(nearf(r.aspect, 1.0f));
        assert(nearf(r.fov_y_deg, 90.0f));
    }

    /* 3. 21:9 Hor+ -> keeps vertical FOV constant (45 deg) and widens horizontal FOV */
    {
        auto r = acv::camera_compute_projection(k16x9, 45.0f, 21.0f / 9.0f, 0);
        assert(r.modified);
        assert(nearf(r.aspect, 21.0f / 9.0f));
        assert(nearf(r.fov_y_deg, 45.0f));
        const float orig_tan_x = k16x9 * std::tan(0.5f * 45.0f * kDegToRad);
        const float new_tan_x  = r.aspect * std::tan(0.5f * r.fov_y_deg * kDegToRad);
        assert(new_tan_x > orig_tan_x * 1.30f);
    }

    /* 4. 16:10 Steam Deck Vert+ -> preserves EXACT 16:9 horizontal FOV (zero left/right crop) */
    {
        auto r = acv::camera_compute_projection(k16x9, 45.0f, 1.6f, 0);
        assert(r.modified);
        assert(nearf(r.aspect, 1.6f));
        assert(r.fov_y_deg > 49.0f && r.fov_y_deg < 51.0f);
        const float orig_tan_x = k16x9 * std::tan(0.5f * 45.0f * kDegToRad);
        const float new_tan_x  = r.aspect * std::tan(0.5f * r.fov_y_deg * kDegToRad);
        assert(nearf(new_tan_x, orig_tan_x, 1e-4f));
    }

    /* 5. Custom FOV offset (+15 deg) in combat vs Sniper Scope zoom preservation */
    {
        auto combat = acv::camera_compute_projection(k16x9, 45.0f, k16x9, 15);
        assert(combat.modified);
        assert(nearf(combat.fov_y_deg, 60.0f));

        auto sniper = acv::camera_compute_projection(k16x9, 12.0f, k16x9, 15);
        assert(!sniper.modified);
        assert(nearf(sniper.fov_y_deg, 12.0f));

        auto mid_zoom = acv::camera_compute_projection(k16x9, 27.5f, k16x9, 20);
        assert(mid_zoom.modified);
        assert(nearf(mid_zoom.fov_y_deg, 37.5f)); /* halfway taper: +10 deg */
    }

    std::printf("  [PASS] test_projection_math\n");
}

static void test_persistent_cache_stability()
{
    acv::CameraFloatCache cache;
    const uint32_t cam_va = 0x30123440u;

    /* Simulate a persistent heap camera that ACV does NOT rewrite every frame */
    float guest_fov = 45.0f;
    for (int frame = 0; frame < 100; ++frame) {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        assert(nearf(orig, 45.0f));
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 15);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 60.0f)); /* NEVER drifts to 75, 90, ... */
    }

    /* Game zooms in (rewrites guest_fov to 12.0f) -> cache picks up new base 12.0f */
    guest_fov = 12.0f;
    {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        assert(nearf(orig, 12.0f));
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 15);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 12.0f));
    }

    /* Game exits zoom back to 45.0f, then user sets FOV back to Vanilla (0 deg) -> restores exact 45.0f */
    guest_fov = 45.0f;
    {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 20);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 65.0f));
    }
    {
        const float orig = cache.resolve_original(cam_va, fbits(guest_fov), guest_fov);
        assert(nearf(orig, 45.0f));
        auto r = acv::camera_compute_projection(16.0f / 9.0f, orig, 16.0f / 9.0f, 0);
        guest_fov = r.fov_y_deg;
        cache.record_write(cam_va, fbits(guest_fov), orig);
        assert(nearf(guest_fov, 45.0f));
    }

    std::printf("  [PASS] test_persistent_cache_stability\n");
}

int main()
{
    std::printf("Running ACV camera aspect & FOV unit tests...\n");
    test_labels_and_ini();
    test_resolve_target_aspect();
    test_projection_math();
    test_persistent_cache_stability();
    std::printf("ALL ACV CAMERA TESTS PASSED!\n");
    return 0;
}
