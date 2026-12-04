# 04. Tasks suitable for a second agent (Codex)

Self-contained jobs that need no knowledge of the live boot debugging. Each names its inputs,
the expected output and how to check it. Read `README.md`, `docs/02-build.md` and
`docs/03-boot-status.md` first. Never commit anything under `work/`, `gamedata/` or
`patches/*.bin`: those are made from the game and the firmware.

## A. One-command rebuild script

`scripts/rebuild.sh` that reproduces the whole pipeline from `work/game/EBOOT.elf` and
`work/firmware/*.prx`:
1. `ppu_loader.py` + `ppu_lifter.py` (flags in docs/02-build.md) into `work/loader`, `work/recomp`.
2. `extract_spu_images.py` into `work/spu`; `build_spu_workloads.py` into `work/spu-lifted`;
   then `scripts/relift_fmod_master.sh`.
3. `lift_prx.py` + `ppu_lifter.py --raw` for libsre (base 0x30000000) and libspurs_jq
   (base 0x30200000) into `work/<name>/lifted` (see `scripts/gen_prx_glue.py` docstring), then
   `scripts/gen_prx_glue.py --out work/gen/prx_glue.c libsre=work/libsre:0x30040000 libspurs_jq=work/libspurs_jq:0x30220000`.
4. The JobQueue policy module: cut 31,488 bytes at offset 29184 of `work/libspurs_jq/libspurs_jq_image.bin`
   into `work/spu-jobs/jq_pm.bin`, write `work/spu-jobs/jobs.json` (`{"jq_pm": {"base": "0xA00", "entry": "0xA00", "fp_bytes": 16384}}`),
   run `scripts/build_spu_jobs.py`.
5. `cmake` + `ninja` as in docs/02-build.md.
Make each step skippable when its output is newer than its inputs. Check: `./scripts/rebuild.sh`
on a clean `work/` (keep only `work/game` and `work/firmware`) ends with `build/ACVRecomp`.

## B. Apply the runtime patches on a fresh ps3recomp checkout

`scripts/apply_patches.sh`: `git -C ps3recomp checkout 9ff4bd239f6c22ec03efc3fc0de52993ded21fbc`
then `git apply` each `patches/*.patch` in order, stopping on the first failure. Check: on a fresh
clone the script applies all of them and `git -C ps3recomp diff --stat` lists the touched files.

## C. Name the remaining unresolved imports

`docs/01-import-gap.txt` lists NIDs with no name. Extend `scripts/nid_gap.py` with a larger
candidate list (every cell*/sce*/sys_* name you can find in ps3recomp's `libs/` headers and in
RPCS3's module tables) so each NID gets a name where one exists. NID = first 4 bytes of
SHA-1(name + suffix), little-endian; `ps3recomp/tools/nid_database.py` has `compute_nid`.
Output: the same file with names filled in.

## D. Stubs for harmless unresolved imports

The runtime fakes unregistered imports as CELL_OK. Add real no-op HLE functions (with a log
line) for: `cellFiberPpuSelf`, `cellFiberPpuWaitSignal` (libs/spurs/cellFiber.c),
`sceNpBasicGetMatchingInvitationEntryCount` (libs/network/sceNp.c, write 0 to the out count),
`sys_net_free_thread_context` (libs/network/sys_net.c). Functions named cell*/sce*/sys_* are
registered automatically by `tools/gen_hle_nids.py`. Save the diff as `patches/0011-stubs.patch`.
Check: the run log no longer shows those NIDs as UNRESOLVED.

## E. RIF key from the player's RAP

The update's 45 `param/*.bin.edat` are RAP-bound DLC data. `libs/filesystem/edat.c` accepts a
RIF key via `PS3_RIF_KEY` or a `.rifkey` file. Write `scripts/rap2rifkey.py` that derives the
RIF key from a `.rap` (the standard RAP-to-RIF transform used by every EDAT tool) and documents
where the runtime expects the result. Input: the player's `exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap`
(never copy it into git). Check: `edat_decrypt_file` succeeds on one of the param files.
