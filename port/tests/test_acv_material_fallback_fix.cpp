/*
 * Unit test for port/acv_material_fallback_fix.h (GitHub Issue #75: FLVER
 * Workshop submaterial dummy-fallback preservation across pre-sortie `.tpf`
 * unload & post-sortie reload in ACV [func_00D1E8F0 / func_00DA2824] and
 * ACVD [func_010B27E8]).
 */
#include "acv_material_fallback_fix.h"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

static uint8_t g_test_vm[1024 * 1024];

namespace {

constexpr uint32_t kDummyTexEa   = 0x030000u;
constexpr uint32_t kTpfDiffuseEa = 0x031000u;
constexpr uint32_t kTpfBumpEa    = 0x032000u;
constexpr uint32_t kCamoTexEa    = 0x033000u;
constexpr uint32_t kEmblemTexEa  = 0x034000u;
constexpr uint32_t kNewDiffuseEa = 0x035000u;
constexpr uint32_t kNewBumpEa    = 0x036000u;

constexpr uint32_t kMatSetFnEa   = 0x040100u;
constexpr uint32_t kTexDtorFnEa  = 0x040200u;

uint32_t g_destroyed_count = 0u;
uint32_t g_inner_bind_calls = 0u;
uint32_t g_last_bind_wrap   = 0u;
int32_t  g_last_bind_slot   = -1;
uint32_t g_last_bind_item   = 0xFFFFFFFFu;

void mock_dummy_getter(ppu_context* ctx)
{
    assert(ctx->gpr[3] == 1ULL);
    ctx->gpr[3] = kDummyTexEa;
}

void mock_ref_retain(ppu_context* ctx)
{
    const uint32_t ref_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t old_v  = vm_read32(ref_ea);
    vm_write32(ref_ea, old_v + 1u);
    ctx->gpr[3] = old_v;
}

void mock_ref_release(ppu_context* ctx)
{
    const uint32_t ref_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t old_v  = vm_read32(ref_ea);
    assert(old_v > 0u);
    vm_write32(ref_ea, old_v - 1u);
    ctx->gpr[3] = old_v;
}

void mock_pass_bind_inner(ppu_context* ctx)
{
    ++g_inner_bind_calls;
    g_last_bind_wrap = static_cast<uint32_t>(ctx->gpr[3]);
    g_last_bind_slot = static_cast<int32_t>(static_cast<uint32_t>(ctx->gpr[4]));
    g_last_bind_item = static_cast<uint32_t>(ctx->gpr[5]);
}

int32_t resolve_param_slot(uint32_t name_ea)
{
    const char* s = reinterpret_cast<const char*>(g_test_vm + (name_ea & 0xFFFFFu));
    if (std::strcmp(s, "g_Diffuse") == 0)      return 0;
    if (std::strcmp(s, "g_Specular") == 0)     return 1;
    if (std::strcmp(s, "g_Bumpmap") == 0)      return 2;
    if (std::strcmp(s, "g_Color") == 0)        return 8;
    if (std::strcmp(s, "g_ColorTexture") == 0) return 8;
    if (std::strcmp(s, "g_Decal") == 0)        return 12;
    if (std::strcmp(s, "g_Emblem") == 0)       return 13;
    return -1;
}

/* Faithful model of func_00DA0448 (ACV) / func_01120BB8 (ACVD):
 * updates existing slot in-place, or erases the slot if *ptr_ea == 0. */
void mock_mat_vtable_set(ppu_context* ctx)
{
    const uint32_t mat_ea  = static_cast<uint32_t>(ctx->gpr[3]);
    const uint32_t name_ea = static_cast<uint32_t>(ctx->gpr[4]);
    const uint32_t ptr_ea  = static_cast<uint32_t>(ctx->gpr[5]);
    const int32_t  slot    = resolve_param_slot(name_ea);
    const uint32_t beg     = vm_read32(mat_ea + 0x10u);
    const uint32_t end     = vm_read32(mat_ea + 0x14u);

    for (uint32_t p = beg; p < end; p += 8u) {
        if (static_cast<int32_t>(vm_read32(p)) != slot) continue;
        const uint32_t old_item = vm_read32(p + 4u);
        const uint32_t new_item = vm_read32(ptr_ea);
        if (old_item != new_item) {
            if (old_item != 0u) {
                const uint32_t rc = vm_read32(old_item + 4u);
                assert(rc > 0u);
                vm_write32(old_item + 4u, rc - 1u);
                if (rc == 1u) {
                    ++g_destroyed_count;
                }
            }
            vm_write32(p + 4u, new_item);
            if (new_item != 0u) {
                vm_write32(new_item + 4u, vm_read32(new_item + 4u) + 1u);
            }
        }
        if (new_item == 0u) {
            for (uint32_t q = p + 8u; q < end; q += 8u) {
                vm_write32(q - 8u, vm_read32(q));
                vm_write32(q - 4u, vm_read32(q + 4u));
            }
            vm_write32(mat_ea + 0x14u, end - 8u);
        }
        ctx->gpr[3] = 1ULL;
        return;
    }
    ctx->gpr[3] = 0ULL;
}

void write_cstr(uint32_t ea, const char* s)
{
    std::memcpy(g_test_vm + (ea & 0xFFFFFu), s, std::strlen(s) + 1u);
}

void init_tex_item(uint32_t ea, uint32_t vt_ea, uint32_t refcount, uint32_t hg_ea)
{
    vm_write32(ea + 0x00u, vt_ea);
    vm_write32(ea + 0x04u, refcount);
    vm_write32(ea + 0x08u, hg_ea);
}

} // namespace

extern "C" {
uint8_t* vm_base = g_test_vm;

static uint16_t bswap16_u(uint16_t v) { return static_cast<uint16_t>((v >> 8) | (v << 8)); }
static uint32_t bswap32_u(uint32_t v)
{
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8)  |
           ((v & 0x00FF0000u) >> 8)  |
           ((v & 0xFF000000u) >> 24);
}
static uint64_t bswap64_u(uint64_t v)
{
    return (static_cast<uint64_t>(bswap32_u(static_cast<uint32_t>(v))) << 32) |
           static_cast<uint64_t>(bswap32_u(static_cast<uint32_t>(v >> 32)));
}

uint8_t  vm_read8 (uint64_t a) { return g_test_vm[a & 0xFFFFFu]; }
uint16_t vm_read16(uint64_t a) { uint16_t v; std::memcpy(&v, g_test_vm + (a & 0xFFFFFu), 2); return bswap16_u(v); }
uint32_t vm_read32(uint64_t a) { uint32_t v; std::memcpy(&v, g_test_vm + (a & 0xFFFFFu), 4); return bswap32_u(v); }
uint64_t vm_read64(uint64_t a) { uint64_t v; std::memcpy(&v, g_test_vm + (a & 0xFFFFFu), 8); return bswap64_u(v); }
void     vm_write8 (uint64_t a, uint8_t v)  { g_test_vm[a & 0xFFFFFu] = v; }
void     vm_write16(uint64_t a, uint16_t v) { v = bswap16_u(v); std::memcpy(g_test_vm + (a & 0xFFFFFu), &v, 2); }
void     vm_write32(uint64_t a, uint32_t v) { v = bswap32_u(v); std::memcpy(g_test_vm + (a & 0xFFFFFu), &v, 4); }
void     vm_write64(uint64_t a, uint64_t v) { v = bswap64_u(v); std::memcpy(g_test_vm + (a & 0xFFFFFu), &v, 8); }
int      ppu_stwcx32(uint64_t, uint32_t, uint32_t) { return 0; }
int      ppu_stdcx64(uint64_t, uint64_t, uint64_t) { return 0; }
void     lv2_syscall(ppu_context*) {}
void     ppu_register_function(uint64_t, void (*)(ppu_context*)) {}

void ps3_indirect_call(ppu_context* ctx)
{
    if (static_cast<uint32_t>(ctx->ctr) == kMatSetFnEa) {
        mock_mat_vtable_set(ctx);
        return;
    }
    if (static_cast<uint32_t>(ctx->ctr) == kTexDtorFnEa) {
        ++g_destroyed_count;
        return;
    }
    assert(false && "unexpected indirect call target");
}
}

static void test_kt3n4_unload_reload_cycle(bool is_acvd, bool include_color_slot)
{
    std::memset(g_test_vm, 0, sizeof(g_test_vm));
    g_destroyed_count = 0u;

    const uint32_t toc_ea    = 0x050000u;
    const uint32_t sp_ea     = 0x0E0000u;
    const uint32_t tex_vt_ea = 0x018000u;
    const uint32_t tex_opd   = 0x018100u;
    const uint32_t mat_vt_ea = 0x018200u;
    const uint32_t mat_opd   = 0x018300u;

    vm_write32(tex_vt_ea + 0u, tex_opd);
    vm_write32(tex_opd + 0u, kTexDtorFnEa);
    vm_write32(tex_opd + 4u, toc_ea);

    const uint32_t set_off = is_acvd ? 0x20u : 0x1Cu;
    vm_write32(mat_vt_ea + set_off, mat_opd);
    vm_write32(mat_opd + 0u, kMatSetFnEa);
    vm_write32(mat_opd + 4u, toc_ea);

    /* Initial refcounts: dummy has global ref=10 + 1 per dummy-bound slot;
     * each .tpf texture has ref=1 (solely owned by mat_vec) so unload MUST free it! */
    const uint32_t init_dummy_rc = 10u + 1u + (include_color_slot ? 1u : 0u);
    init_tex_item(kDummyTexEa,   tex_vt_ea, init_dummy_rc, 0x070000u);
    init_tex_item(kTpfDiffuseEa, tex_vt_ea, 1u,            0x071000u);
    init_tex_item(kTpfBumpEa,    tex_vt_ea, 1u,            0x072000u);
    init_tex_item(kCamoTexEa,    tex_vt_ea, 1u,            0x073000u);
    init_tex_item(kEmblemTexEa,  tex_vt_ea, 1u,            0x074000u);
    init_tex_item(kNewDiffuseEa, tex_vt_ea, 1u,            0x075000u);
    init_tex_item(kNewBumpEa,    tex_vt_ea, 1u,            0x076000u);

    /* Strings */
    const uint32_t s_lg0410_a = 0x020000u; write_cstr(s_lg0410_a, "lg0410_a.tif");
    const uint32_t s_lg0610_s = 0x020040u; write_cstr(s_lg0610_s, "lg0610_s.tif");
    const uint32_t s_lg0410_n = 0x020080u; write_cstr(s_lg0410_n, "lg0410_n.tif");
    const uint32_t s_emblem_u = 0x0200C0u; write_cstr(s_emblem_u, "EMBLEM");
    const uint32_t s_emblem_l = 0x020100u; write_cstr(s_emblem_l, "emblem");
    const uint32_t s_diffuse  = 0x020140u; write_cstr(s_diffuse,  "g_Diffuse");
    const uint32_t s_specular = 0x020180u; write_cstr(s_specular, "g_Specular");
    const uint32_t s_bumpmap  = 0x0201C0u; write_cstr(s_bumpmap,  "g_Bumpmap");
    const uint32_t s_color    = 0x020200u; write_cstr(s_color,    is_acvd ? "g_ColorTexture" : "g_Color");
    const uint32_t s_emblem_p = 0x020240u; write_cstr(s_emblem_p, "g_Emblem");

    /* FLVER texture descriptor table (32 bytes per entry) */
    const uint32_t desc_tbl = 0x022000u;
    const uint32_t n_desc   = is_acvd ? 4u : 3u;
    vm_write32(desc_tbl + 0u * 32u + 0u, s_lg0410_a);
    vm_write32(desc_tbl + 0u * 32u + 4u, s_diffuse);
    vm_write32(desc_tbl + 1u * 32u + 0u, s_lg0610_s); /* missing from 0410.bnd! */
    vm_write32(desc_tbl + 1u * 32u + 4u, s_specular);
    vm_write32(desc_tbl + 2u * 32u + 0u, s_lg0410_n);
    vm_write32(desc_tbl + 2u * 32u + 4u, s_bumpmap);
    if (is_acvd) {
        vm_write32(desc_tbl + 3u * 32u + 0u, s_emblem_u);
        vm_write32(desc_tbl + 3u * 32u + 4u, s_emblem_p);
    }

    /* mat + 0x0C vector (8 bytes per {slot, item_ea}) */
    const uint32_t mat_ea = 0x024000u;
    const uint32_t vec_ea = 0x024200u;
    uint32_t       cur    = vec_ea;
    auto push_slot = [&](uint32_t sl, uint32_t item) {
        vm_write32(cur + 0u, sl);
        vm_write32(cur + 4u, item);
        cur += 8u;
    };
    push_slot(0u,  kTpfDiffuseEa);
    push_slot(1u,  kDummyTexEa);   /* KT-3N4 missing lg0610_s -> 1x1 dummy */
    push_slot(2u,  kTpfBumpEa);
    if (include_color_slot) {
        push_slot(8u, kDummyTexEa); /* missing *_c -> 1x1 dummy */
    }
    push_slot(12u, kCamoTexEa);
    if (is_acvd) {
        push_slot(13u, kEmblemTexEa);
    }
    const uint32_t init_vec_end = cur;

    vm_write32(mat_ea + 0x00u, mat_vt_ea);
    vm_write32(mat_ea + 0x10u, vec_ea);
    vm_write32(mat_ea + 0x14u, init_vec_end);
    vm_write32(mat_ea + 0x18u, vec_ea + 0x80u);

    /* submat layout */
    const uint32_t submat_ea = 0x025000u;
    const uint32_t hdr_ea    = 0x025100u;
    const uint32_t sub38_ea  = 0x025200u;
    vm_write32(submat_ea + 0x10u, mat_ea);
    vm_write32(submat_ea + 0x34u, hdr_ea);
    vm_write32(submat_ea + 0x38u, sub38_ea);
    vm_write32(hdr_ea + 0x08u, n_desc);
    vm_write32(hdr_ea + 0x0Cu, 0u);
    vm_write32(sub38_ea + 0x24u, desc_tbl);

    acv::material_fallback_fix::TitleState st{};
    st.cfg.mat_vtable_set_off   = set_off;
    st.cfg.color_param_str_ea   = s_color;
    st.cfg.emblem_prefix_str_ea = is_acvd ? s_emblem_l : 0u;
    st.dummy_getter_fn          = mock_dummy_getter;
    st.ref_retain_fn            = mock_ref_retain;
    st.ref_release_fn           = mock_ref_release;

    ppu_context ctx{};
    ctx.gpr[1] = sp_ea;
    ctx.gpr[2] = toc_ea;
    ctx.gpr[3] = submat_ea;
    ctx.lr     = 0xCAFE1234ULL;

    /* 1. Run pre-sortie Workshop .tpf unload */
    acv::material_fallback_fix::run_submat_unload_with_fallback(&ctx, st);
    assert(ctx.gpr[1] == sp_ea);
    assert(ctx.gpr[2] == toc_ea);
    assert(ctx.lr == 0xCAFE1234ULL);

    /* Both .tpf textures (kTpfDiffuseEa, kTpfBumpEa) MUST be 100% released & freed */
    assert(vm_read32(kTpfDiffuseEa + 4u) == 0u);
    assert(vm_read32(kTpfBumpEa + 4u) == 0u);
    assert(g_destroyed_count == 2u);

    /* Vector length and slot ordering MUST remain intact (no slots erased, no extra slots added!) */
    assert(vm_read32(mat_ea + 0x14u) == init_vec_end);
    assert(vm_read32(vec_ea + 0u * 8u + 0u) == 0u && vm_read32(vec_ea + 0u * 8u + 4u) == kDummyTexEa);
    assert(vm_read32(vec_ea + 1u * 8u + 0u) == 1u && vm_read32(vec_ea + 1u * 8u + 4u) == kDummyTexEa);
    assert(vm_read32(vec_ea + 2u * 8u + 0u) == 2u && vm_read32(vec_ea + 2u * 8u + 4u) == kDummyTexEa);
    uint32_t next_idx = 3u;
    if (include_color_slot) {
        assert(vm_read32(vec_ea + next_idx * 8u + 0u) == 8u &&
               vm_read32(vec_ea + next_idx * 8u + 4u) == kDummyTexEa);
        ++next_idx;
    }
    assert(vm_read32(vec_ea + next_idx * 8u + 0u) == 12u &&
           vm_read32(vec_ea + next_idx * 8u + 4u) == kCamoTexEa);
    ++next_idx;
    if (is_acvd) {
        /* ACVD case-insensitive "EMBLEM" slot MUST NOT be unloaded! */
        assert(vm_read32(vec_ea + next_idx * 8u + 0u) == 13u &&
               vm_read32(vec_ea + next_idx * 8u + 4u) == kEmblemTexEa);
        assert(vm_read32(kEmblemTexEa + 4u) == 1u);
    }

    /* Dummy refcount increased by exactly +2 (for the 2 replaced .tpf slots s0 & s2) */
    assert(vm_read32(kDummyTexEa + 4u) == init_dummy_rc + 2u);

    /* 2. Simulate post-sortie reload (func_00D1FC58 / func_010B4A38):
     *    only s0 (lg0410_a) and s2 (lg0410_n) exist in .tpf; lg0610_s and *_c miss! */
    const uint32_t tmp_ptr = 0x0D0000u;
    auto reload_found_slot = [&](uint32_t param_ea, uint32_t new_tex_ea) {
        vm_write32(tmp_ptr, new_tex_ea);
        ctx.gpr[3] = mat_ea;
        ctx.gpr[4] = param_ea;
        ctx.gpr[5] = tmp_ptr;
        mock_mat_vtable_set(&ctx);
        assert(ctx.gpr[3] == 1ULL);
    };
    reload_found_slot(s_diffuse, kNewDiffuseEa);
    reload_found_slot(s_bumpmap, kNewBumpEa);

    /* Verify post-reload mat_vec matches initial Workshop state 1:1 and dummy refcount is exact! */
    assert(vm_read32(mat_ea + 0x14u) == init_vec_end);
    assert(vm_read32(vec_ea + 0u * 8u + 4u) == kNewDiffuseEa);
    assert(vm_read32(vec_ea + 1u * 8u + 4u) == kDummyTexEa); /* s1 g_Specular preserved! */
    assert(vm_read32(vec_ea + 2u * 8u + 4u) == kNewBumpEa);
    if (include_color_slot) {
        assert(vm_read32(vec_ea + 3u * 8u + 4u) == kDummyTexEa); /* s8 g_Color preserved! */
    }
    assert(vm_read32(kDummyTexEa + 4u) == init_dummy_rc);
    assert(vm_read32(kNewDiffuseEa + 4u) == 2u);
    assert(vm_read32(kNewBumpEa + 4u) == 2u);
}

static void test_acv_pass_bind_shadow_cache_null_clear()
{
    std::memset(g_test_vm, 0, sizeof(g_test_vm));
    g_inner_bind_calls = 0u;
    g_last_bind_wrap   = 0u;
    g_last_bind_slot   = -1;
    g_last_bind_item   = 0xFFFFFFFFu;

    const uint32_t toc_ea   = 0x050000u;
    const uint32_t r30_ea   = 0x060000u;
    const uint32_t cache_ea = 0x061000u;
    const uint32_t pass_ea  = 0x062000u;
    const uint32_t wrap_ea  = 0x062500u;
    const uint32_t item_ea  = 0x063000u;
    const uint32_t hg_ea    = 0x064000u;
    const uint32_t sp_ea    = 0x0E0000u;

    vm_write32(toc_ea - 0x6658u, r30_ea);
    vm_write32(r30_ea - 0x7F40u, cache_ea);
    vm_write32(pass_ea + 0x0Cu, wrap_ea);
    vm_write32(item_ea + 0x08u, hg_ea);

    acv::material_fallback_fix::s_acv_state.pass_bind_inner_fn = mock_pass_bind_inner;

    ppu_context ctx{};
    ctx.gpr[1] = sp_ea;
    ctx.gpr[2] = toc_ea;
    ctx.lr     = 0x11223344ULL;

    /* 1. Bind item_ea on slot 13 -> populates shadow cache and calls inner binder */
    ctx.gpr[3] = pass_ea;
    ctx.gpr[4] = 13ULL;
    ctx.gpr[5] = item_ea;
    acv::material_fallback_fix::acv_fixed_func_00DA2824(&ctx);
    assert(g_inner_bind_calls == 1u);
    assert(g_last_bind_wrap == wrap_ea && g_last_bind_slot == 13 && g_last_bind_item == item_ea);
    assert(vm_read32(cache_ea + 13u * 4u + 0x40u) == hg_ea);

    /* 2. Duplicate bind of same item_ea hits shadow cache early-out */
    ctx.gpr[3] = pass_ea;
    ctx.gpr[4] = 13ULL;
    ctx.gpr[5] = item_ea;
    acv::material_fallback_fix::acv_fixed_func_00DA2824(&ctx);
    assert(g_inner_bind_calls == 1u);

    /* 3. Explicit NULL unbind (item_ea == 0) MUST clear shadow cache so re-binding
     *    item_ea afterwards is never skipped! */
    ctx.gpr[3] = pass_ea;
    ctx.gpr[4] = 13ULL;
    ctx.gpr[5] = 0ULL;
    acv::material_fallback_fix::acv_fixed_func_00DA2824(&ctx);
    assert(g_inner_bind_calls == 2u);
    assert(g_last_bind_item == 0u);
    assert(vm_read32(cache_ea + 13u * 4u + 0x40u) == 0u);

    /* 4. Re-binding item_ea after NULL unbind now dispatches inner binder instead of stale skip */
    ctx.gpr[3] = pass_ea;
    ctx.gpr[4] = 13ULL;
    ctx.gpr[5] = item_ea;
    acv::material_fallback_fix::acv_fixed_func_00DA2824(&ctx);
    assert(g_inner_bind_calls == 3u);
    assert(g_last_bind_item == item_ea);
    assert(ctx.gpr[1] == sp_ea && ctx.gpr[2] == toc_ea && ctx.lr == 0x11223344ULL);
}

int main()
{
    test_kt3n4_unload_reload_cycle(false, true);
    std::printf("  [PASS] ACV  func_00D1E8F0 KT-3N4 unload/reload preserves g_Specular & g_Color dummy fallbacks\n");
    test_kt3n4_unload_reload_cycle(false, false);
    std::printf("  [PASS] ACV  func_00D1E8F0 non-color material does not insert spurious g_Color slot\n");
    test_kt3n4_unload_reload_cycle(true, true);
    std::printf("  [PASS] ACVD func_010B27E8 unload/reload preserves dummy fallbacks & skips EMBLEM slot\n");
    test_acv_pass_bind_shadow_cache_null_clear();
    std::printf("  [PASS] ACV  func_00DA2824 clears per-slot shadow cache on NULL unbind\n");

    std::printf("ALL MATERIAL FALLBACK FIX TESTS PASSED!\n");
    return 0;
}
