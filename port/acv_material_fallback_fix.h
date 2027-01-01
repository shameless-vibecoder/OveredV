#pragma once
/*
 * acv_material_fallback_fix.h — Host-side runtime fix for Dantelion2's Workshop
 * High-Detail (`_h.tpf`) FLVER submaterial unload/reload lifecycle in Armored
 * Core V (BLUS30516 v01.03, func_00D1E8F0 + func_00DA2824) and Armored Core:
 * Verdict Day (BLUS31194 v01.02, func_010B27E8).
 *
 * Root cause (GitHub Issue #75 — Workshop AC texture flicker / foreign specular
 * & stencil projection on KT-3N4 heavy biped legs after quitting AC Test):
 *   1. On initial FLVER submaterial construction (`func_00D237A8` in ACV,
 *      `func_010B6308` in ACVD), any FLVER texture descriptor missing from the
 *      part's `.tpf` (such as KT-3N4 `lg0410.flv` referencing missing
 *      `"lg0610_s"` on `g_Specular` slot 1, and parts without a `*_c` texture
 *      on `g_Color` slot 8) binds the engine's permanent 1x1 black dummy
 *      fallback `TextureResource` (`func_0105A10C(1)` in ACV /
 *      `func_01182100(1)` in ACVD) into `[submat + 0x10]`'s `{slot, item_ea}`
 *      vector (`mat + 0x0C`).
 *   2. Before entering AC Test or a mission, Workshop unloads `_h.tpf` via
 *      `func_00D28924 -> func_00D1E590 -> submat->vtable[+0x48]`
 *      (`func_00D1E8F0` in ACV / `func_010B27E8` in ACVD). Unlike Subclass A
 *      (`func_00D20504` / `func_010B4698`), which keeps the 1x1 dummy fallback
 *      in unloaded slots, `vtable[+0x48]` passed `&NULL` (`0`) to
 *      `mat->vtable[+0x1C/+0x20]` (`func_00DA0448` / `func_01120BB8`), which
 *      erased every `{slot, item_ea}` entry from `mat + 0x0C` — destroying the
 *      1x1 dummy fallback entries as well.
 *   3. On returning to Workshop, `submat->vtable[+0x44]` (`func_00D1FC58` in
 *      ACV / `func_010B4A38` in ACVD) only re-binds textures found in the
 *      reloaded `_h.tpf`, skipping missing slots without restoring the 1x1
 *      dummy fallback. During `func_006D0E48`, missing slots (`s1`, `s8`) are
 *      never rebound, leaving RSX `t1` (`g_Specular`) latched on the preceding
 *      AC part's specular map (e.g. `hd0111_s` head specular + stencil digits
 *      projected across KT-3N4's legs).
 *   4. Additionally, ACV's `func_00DA2824` (`pass->vtable[+0x4C]`) skipped
 *      clearing its per-slot shadow cache `[r10 + (slot << 2) + 0x40]` when
 *      `item_ea == 0`.
 *
 * Fix:
 *   During `submat->vtable[+0x48]` (`func_00D1E8F0` / `func_010B27E8`), pass
 *   the engine's 1x1 dummy fallback texture (`dummy_tex_getter(1)`) instead of
 *   `NULL` when releasing `.tpf` slots on `[submat + 0x10]`. This frees 100%
 *   of `.tpf` `TextureResource` VRAM while preserving existing slots in-place
 *   with the 1x1 dummy fallback (without inserting slots on materials that
 *   never had them), so post-sortie reload (`vtable[+0x44]`) restores real
 *   `.tpf` textures in-place and leaves missing slots bound to the 1x1 dummy
 *   fallback identically to initial Workshop load. Also clears ACV's
 *   `func_00DA2824` shadow cache slot on explicit `NULL` unbinds.
 *
 *   Installed at module load time via `patch_x64_entry` + `ppu_register_function`,
 *   repairing existing user `overedv_game.{so,dll}` and `overedvd_game.{so,dll}`
 *   builds on boot without requiring `--setup`.
 */

#include "acv_particle_sort_fix.h"
#include "overed_sku.h"
#include "ps3emu/ppu_lift.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" {
void ps3_indirect_call(ppu_context* ctx);
}

namespace acv::material_fallback_fix {

using particle_sort_fix::LiftEntryView;
using particle_sort_fix::lookup_fn;
using particle_sort_fix::patch_x64_entry;

struct TitleState {
    OveredSkuMaterialFallbackTable cfg{};
    void (*dummy_getter_fn)(ppu_context*)    = nullptr;
    void (*ref_retain_fn)(ppu_context*)      = nullptr;
    void (*ref_release_fn)(ppu_context*)     = nullptr;
    void (*pass_bind_inner_fn)(ppu_context*) = nullptr;
};

inline TitleState s_acv_state{};
inline TitleState s_acvd_state{};

inline bool enabled()
{
    static int s_on = -1;
    if (s_on < 0) {
        const char* e = std::getenv("ACV_MAT_FALLBACK_FIX");
        s_on = (!e || !e[0] || std::atoi(e) != 0) ? 1 : 0;
    }
    return s_on != 0;
}

inline uint8_t ascii_lower_u8(uint8_t c)
{
    return (c >= static_cast<uint8_t>('A') && c <= static_cast<uint8_t>('Z'))
        ? static_cast<uint8_t>(c + 0x20u)
        : c;
}

/* Matches ACVD func_010B27E8's case-insensitive full-string equality check
 * against [toc - 0x29BC] ("emblem") before unloading [desc + 4]. */
inline bool guest_str_eq_ci(uint32_t a_ea, uint32_t b_ea)
{
    if (a_ea <= 0x10000u || b_ea <= 0x10000u) return false;
    for (uint32_t k = 0u; k < 256u; ++k) {
        const uint8_t ca = ascii_lower_u8(vm_read8(a_ea + k));
        const uint8_t cb = ascii_lower_u8(vm_read8(b_ea + k));
        if (ca == 0u) return cb == 0u;
        if (ca != cb) return false;
    }
    return false;
}

inline void invoke_guest_opd1(ppu_context* ctx, uint64_t saved_toc, uint32_t opd_ea, uint32_t arg_r3)
{
    if (opd_ea <= 0x10000u) return;
    const uint32_t fn_ea  = vm_read32(opd_ea + 0u);
    const uint32_t fn_toc = vm_read32(opd_ea + 4u);
    if (fn_ea <= 0x10000u) return;
    vm_write64(ctx->gpr[1] + 0x28u, saved_toc);
    ctx->gpr[3] = arg_r3;
    ctx->gpr[2] = fn_toc;
    ctx->ctr    = fn_ea;
    ps3_indirect_call(ctx);
    ctx->gpr[2] = saved_toc;
}

inline void set_mat_param_ref(ppu_context* ctx,
                              const TitleState& st,
                              uint64_t saved_toc,
                              uint32_t mat_ea,
                              uint32_t param_name_ea,
                              uint32_t dummy_ea)
{
    if (mat_ea <= 0x10000u || param_name_ea <= 0x10000u) return;
    const uint32_t vt_ea = vm_read32(mat_ea);
    if (vt_ea <= 0x10000u) return;
    const uint32_t opd_ea = vm_read32(vt_ea + st.cfg.mat_vtable_set_off);
    if (opd_ea <= 0x10000u) return;
    const uint32_t fn_ea  = vm_read32(opd_ea + 0u);
    const uint32_t fn_toc = vm_read32(opd_ea + 4u);
    if (fn_ea <= 0x10000u) return;

    const uint32_t slot_ea = static_cast<uint32_t>(ctx->gpr[1]) + 0x70u;
    vm_write32(slot_ea, dummy_ea);
    if (dummy_ea > 0x10000u) {
        ctx->gpr[2] = saved_toc;
        ctx->gpr[3] = dummy_ea + 4u;
        st.ref_retain_fn(ctx);
    }

    vm_write64(ctx->gpr[1] + 0x28u, saved_toc);
    ctx->gpr[3] = mat_ea;
    ctx->gpr[4] = param_name_ea;
    ctx->gpr[5] = slot_ea;
    ctx->gpr[2] = fn_toc;
    ctx->ctr    = fn_ea;
    ps3_indirect_call(ctx);
    ctx->gpr[2] = saved_toc;

    const uint32_t held_ea = vm_read32(slot_ea);
    if (held_ea > 0x10000u) {
        ctx->gpr[3] = held_ea + 4u;
        st.ref_release_fn(ctx);
        if (static_cast<int32_t>(ctx->gpr[3]) == 1) {
            const uint32_t h_vt  = vm_read32(held_ea);
            const uint32_t h_opd = (h_vt > 0x10000u) ? vm_read32(h_vt) : 0u;
            invoke_guest_opd1(ctx, saved_toc, h_opd, held_ea);
        }
        vm_write32(slot_ea, 0u);
    }
}

inline void run_submat_unload_with_fallback(ppu_context* ctx, const TitleState& st)
{
    const uint32_t submat_ea = static_cast<uint32_t>(ctx->gpr[3]);
    if (submat_ea <= 0x10000u) return;
    if (vm_read32(submat_ea + 0x10u) == 0u) return;
    const uint32_t init_hdr = vm_read32(submat_ea + 0x34u);
    if (init_hdr <= 0x10000u || vm_read32(init_hdr + 0x08u) == 0u) return;

    const uint64_t saved_sp  = ctx->gpr[1];
    const uint64_t saved_toc = ctx->gpr[2];
    const uint64_t saved_lr  = ctx->lr;

    vm_write64(saved_sp - 0x80u, saved_sp);
    ctx->gpr[1] = saved_sp - 0x80u;

    ctx->gpr[2] = saved_toc;
    ctx->gpr[3] = 1ULL;
    st.dummy_getter_fn(ctx);
    const uint32_t dummy_ea = static_cast<uint32_t>(ctx->gpr[3]);

    for (uint32_t i = 0u; i < 4096u; ++i) {
        const uint32_t hdr_ea = vm_read32(submat_ea + 0x34u);
        if (hdr_ea <= 0x10000u) break;
        const uint32_t count = vm_read32(hdr_ea + 0x08u);
        if (i >= count) break;

        const uint32_t sub38_ea = vm_read32(submat_ea + 0x38u);
        const uint32_t tbl_base = (sub38_ea > 0x10000u) ? vm_read32(sub38_ea + 0x24u) : 0u;
        if (tbl_base <= 0x10000u) break;
        const uint32_t base_idx = vm_read32(hdr_ea + 0x0Cu);
        const uint32_t desc_ea  = tbl_base + ((base_idx + i) << 5);

        const bool skip_param =
            (st.cfg.emblem_prefix_str_ea != 0u) &&
            guest_str_eq_ci(vm_read32(desc_ea + 0u), st.cfg.emblem_prefix_str_ea);

        if (!skip_param) {
            const uint32_t mat_ea = vm_read32(submat_ea + 0x10u);
            if (mat_ea != 0u) {
                set_mat_param_ref(ctx, st, saved_toc, mat_ea, vm_read32(desc_ea + 4u), dummy_ea);
            }
        }

        const uint32_t mat_ea2 = vm_read32(submat_ea + 0x10u);
        if (mat_ea2 != 0u && st.cfg.color_param_str_ea != 0u) {
            set_mat_param_ref(ctx, st, saved_toc, mat_ea2, st.cfg.color_param_str_ea, dummy_ea);
        }
    }

    ctx->gpr[1] = saved_sp;
    ctx->gpr[2] = saved_toc;
    ctx->lr     = saved_lr;
}

inline void acv_fixed_func_00D1E8F0(ppu_context* ctx)
{
    run_submat_unload_with_fallback(ctx, s_acv_state);
}

inline void acvd_fixed_func_010B27E8(ppu_context* ctx)
{
    run_submat_unload_with_fallback(ctx, s_acvd_state);
}

inline void acv_fixed_func_00DA2824(ppu_context* ctx)
{
    const uint32_t pass_ea = static_cast<uint32_t>(ctx->gpr[3]);
    const int32_t  slot    = static_cast<int32_t>(static_cast<uint32_t>(ctx->gpr[4]));
    const uint32_t item_ea = static_cast<uint32_t>(ctx->gpr[5]);
    const uint32_t toc_ea  = static_cast<uint32_t>(ctx->gpr[2]);
    const uint32_t r30     = (toc_ea > 0x10000u) ? vm_read32(toc_ea - 0x6658u) : 0u;
    const uint32_t r10     = (r30 > 0x10000u) ? vm_read32(r30 - 0x7F40u) : 0u;
    const uint32_t off     = ((static_cast<uint32_t>(slot) << 2) & 0xFFFFFFFCu) + 0x40u;

    if (item_ea == 0u) {
        if (r10 > 0x10000u && static_cast<uint32_t>(slot) < 16u) {
            vm_write32(r10 + off, 0u);
        }
    } else {
        const uint32_t hg_ea = (item_ea > 0x10000u) ? vm_read32(item_ea + 0x08u) : 0u;
        if (r10 > 0x10000u) {
            if (vm_read32(r10 + off) == hg_ea) {
                return;
            }
            vm_write32(r10 + off, hg_ea);
        }
    }

    if (pass_ea <= 0x10000u || !s_acv_state.pass_bind_inner_fn) return;
    const uint64_t saved_sp  = ctx->gpr[1];
    const uint64_t saved_toc = ctx->gpr[2];
    const uint64_t saved_lr  = ctx->lr;
    vm_write64(saved_sp - 0x80u, saved_sp);
    ctx->gpr[1] = saved_sp - 0x80u;
    ctx->gpr[3] = vm_read32(pass_ea + 0x0Cu);
    ctx->gpr[4] = static_cast<int64_t>(slot);
    ctx->gpr[5] = static_cast<uint64_t>(item_ea);
    ctx->lr     = 0x00DA2878ULL;
    s_acv_state.pass_bind_inner_fn(ctx);
    ctx->gpr[1] = saved_sp;
    ctx->gpr[2] = saved_toc;
    ctx->lr     = saved_lr;
}

inline void install_for_sku(const overed::SkuDescriptor& sku,
                            TitleState& st,
                            void (*unload_hook)(ppu_context*),
                            void (*pass_bind_hook)(ppu_context*),
                            const char* log_tag,
                            const void* func_table,
                            uint64_t count)
{
    if (!enabled() || !func_table || count == 0 || !sku.hooks_ready) return;
    const auto& mf = sku.material_fallback;
    if (mf.submat_unload_fn_ea == 0u || mf.dummy_tex_getter_ea == 0u ||
        mf.ref_retain_ea == 0u || mf.ref_release_ea == 0u) {
        return;
    }
    const auto* t = static_cast<const LiftEntryView*>(func_table);
    st.cfg                = mf;
    st.dummy_getter_fn    = lookup_fn(t, count, mf.dummy_tex_getter_ea);
    st.ref_retain_fn      = lookup_fn(t, count, mf.ref_retain_ea);
    st.ref_release_fn     = lookup_fn(t, count, mf.ref_release_ea);
    st.pass_bind_inner_fn = mf.pass_bind_inner_fn_ea ? lookup_fn(t, count, mf.pass_bind_inner_fn_ea) : nullptr;
    if (!st.dummy_getter_fn || !st.ref_retain_fn || !st.ref_release_fn) return;

    auto* fn_unload = lookup_fn(t, count, mf.submat_unload_fn_ea);
    auto* fn_thunk  = mf.submat_unload_thunk_ea ? lookup_fn(t, count, mf.submat_unload_thunk_ea) : nullptr;
    const bool p_fn = patch_x64_entry(fn_unload, unload_hook);
    const bool p_th = patch_x64_entry(fn_thunk, unload_hook);
    if (mf.submat_unload_thunk_ea) {
        ppu_register_function(mf.submat_unload_thunk_ea, unload_hook);
    }
    ppu_register_function(mf.submat_unload_fn_ea, unload_hook);

    if (pass_bind_hook && mf.pass_bind_tex_fn_ea != 0u && st.pass_bind_inner_fn) {
        auto* fn_bind = lookup_fn(t, count, mf.pass_bind_tex_fn_ea);
        (void)patch_x64_entry(fn_bind, pass_bind_hook);
        ppu_register_function(mf.pass_bind_tex_fn_ea, pass_bind_hook);
    }

    if (p_fn || p_th) {
        std::fprintf(stderr,
                     "[%s] installed FLVER Workshop dummy-fallback texture preservation fix (%s 0x%08X)\n",
                     log_tag, sku.serial, mf.submat_unload_fn_ea);
    }
}

inline void install_acv(const void* func_table, uint64_t count)
{
    install_for_sku(overed::sku_descriptor(overed::SkuId::AcvUs_BLUS30516),
                    s_acv_state,
                    acv_fixed_func_00D1E8F0,
                    acv_fixed_func_00DA2824,
                    "overedv-host",
                    func_table,
                    count);
}

inline void install_acvd(const void* func_table, uint64_t count)
{
    install_for_sku(overed::sku_descriptor(overed::SkuId::AcvdUs_BLUS31194),
                    s_acvd_state,
                    acvd_fixed_func_010B27E8,
                    nullptr,
                    "overedv-acvd",
                    func_table,
                    count);
}

} // namespace acv::material_fallback_fix
