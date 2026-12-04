# Helper scripts

## Rebuild (task A)

Run `./scripts/rebuild.sh --dry-run` to print the pipeline without changing any files.
Run `./scripts/rebuild.sh --jobs 14` to execute it when no other agent is building.
Requires the decrypted `work/game/EBOOT.elf`, `work/firmware/libsre.prx`, and
`work/firmware/libspurs_jq.prx`, dependencies in docs/02-build.md, and the patched runtime.

The driver records successful output inventories under `work/.rebuild/`. Missing outputs,
newer inputs, or a rebuilt prerequisite invalidate a step. The first run with no inventory
reruns all steps. The SPU lift and FMOD relift form one step because they share outputs.
Ninja is invoked to perform its own source/header dependency checks. Firmware TOCs are
read from the generated export metadata. All generated data stays in ignored directories.

Validation: shell syntax and the complete `--dry-run` passed. The real pipeline and
clean-work build were deliberately not executed while another agent uses the checkout.

## Runtime patches (task B)

`./scripts/apply_patches.sh [checkout]` checks out the pinned runtime revision and
applies `patches/*.patch` in filename order, stopping on failure. The optional checkout
path defaults to `ps3recomp`. It refuses dirty checkouts, including an already patched
one; it never resets local work. A partial failure leaves earlier patches applied for
inspection.

Validation: all ten patches applied to a fresh local shared clone under `/tmp` at the
pinned revision; `git diff --stat` reported 11 files, 208 insertions, 60 deletions.
The active `ps3recomp/` checkout was not changed.

## Import names (task C)

`python3 -B scripts/nid_gap.py --name-report docs/01-import-gap.txt` prints a report
with remaining numeric NIDs named. Redirect to a temporary file before replacing the input.
The original four positional arguments (host binary, ACV imports, DeS imports, tools directory)
still work. `--sources PATH ...` scans additional source trees. Implementation evidence comes
only from the host binary or shared DeS imports; the larger naming dictionary does not remove
gaps. The scanner includes cell/sce/sys identifiers, `REG_FUNC` names and string aliases in
`REG_FNID` (needed for `getpeername`).

`scripts/nid_candidates.txt` is a sorted identifier snapshot from 241 public RPCS3 module
source/header files retrieved at revision `b94078bed10ccdb86c5e4b9f73bff8f479089fa4`:
https://github.com/RPCS3/rpcs3/tree/b94078bed10ccdb86c5e4b9f73bff8f479089fa4/rpcs3/Emu/Cell/Modules
The script also scans the local ps3recomp `libs/` source/headers on every invocation.
The snapshot contains public source names only, with no game or firmware data.

Validation: all 62 original report NIDs now have names; each reverse-hashes to the original
NID using `nid_database.compute_nid`. Library order, import order and counts are preserved.
A synthetic legacy-mode check confirms that candidate names do not count as implementations.
The original DeS import JSON was not available locally, so the historical coverage totals
were retained from the report rather than recalculated against today's changing runtime.

Handoff discrepancies for the boot-debugging agent:
- The historical JobQueue gap includes `_cellSpursJobQueuePort2PushJobListBody` and
  `_cellSpursJobQueuePort2CopyPushJobBody`; docs/03's assertion that no push function is
  imported needs reconciling with these imports (and the remaining inlined queue protocol).
- The historical `sys_net` gap is `getpeername` (0xf9ec2db6), whereas task D names
  `sys_net_free_thread_context` (0xfdb8f926). They are different imports.

## Run log digest

`python3 -B scripts/run_digest.py work/runs/run-20261107-153401.log` streams a
stderr log with UTF-8 replacement decoding and prints a compact digest. Redirect
stdout to `<logname>.digest.txt` to retain it. No game process is started.
`--top N` selects the number of normalized line families (default 40),
`--family-examples N` selects examples per family (default 1, each at most 160
characters), and `--json` emits the same information as structured JSON.

The report includes line/byte totals, first and last three distinct families,
family counts and line ranges, selected diagnostic tags (first 50 distinct exact
lines per tag, with repeat counts and omitted occurrence totals), SPURSTRACE calls
and returns by NID, `[fs] open` paths and `.dcx` detection, and WAIT counts/ranges
by call and object id. Objectless waits such as `timer_usleep` share a null object
id. Trace register values come from calls, excluding return values. Families
replace hex/decimal numbers and thread ids; retained first/last lines use those
families to suppress repetitive polling. Memory grows with distinct families,
paths and objects rather than the number of log lines.

## Offline import stubs (task D)

`patches/0011-stubs.patch` adds logged no-op handlers for `cellFiberPpuSelf`,
`cellFiberPpuWaitSignal`, `sceNpBasicGetMatchingInvitationEntryCount` (writes a
big-endian zero to the guest count), and `sys_net_free_thread_context`. The
network source is `libs/network/sysNet.c` in this runtime, rather than `sys_net.c`.

Regenerate registration with `python3 ps3recomp/tools/gen_hle_nids.py --out
build/ppu_hle_nids.cpp --all`, then run `ninja -C build`. This rebuilds the changed
runtime objects and registration table and relinks the executable.

Validation: patch application check passed on a fresh worktree at the pinned
revision after patches 0001–0010; the incremental build passed. Live validation
was blocked by denied display access; see `docs/08-codex-verify.md` for logs and
limits of the unresolved-import check.

Validation: generated text digests for `run-20261107-153915.log` (369 MB,
7,672,676 lines) and `run-20261107-153401.log` (128 MB, 2,656,609 lines),
and checked JSON output on the latter. Synthetic checks covered replacement
characters, repeated lines, the diagnostic cap, call/return registers, WAIT
objects, empty input and zero top-family selection. The earlier log contains
five distinct `.dcx` open paths despite the historical boot-status note.


## Taskset bitsets for lifted LFQueue signals (0012)

`patches/0012-taskset-bitsets.patch` fixes the guest taskset scheduling state
used by libsre `_cellSpursSendSignal` (0x300125D8). Creation already atomically
claims enabled (`T+0x30`) and publishes enabled/ready; that policy is retained.
The task thread clears ready/pending and sets running (`+0x00`) at entry.
WAIT_SIGNAL clears running and sets waiting (`+0x50`); resume consumes signalled
(`+0x40`), clears waiting and restores running. Exit clears all six task bits,
releasing enabled last, including an ELF-load/allocation failure. Stale-generation
exits retain the existing guard against clearing a replacement taskset.

Header transitions take the PPU reservation locks before the SPU line stripe,
notify SPU reservations and break PPU reservations: a lifted signal that read
across a park/resume must retry its store-conditional. Parked-list writers are
serialized and publish atomic keys/filter counts before the predicate check.
WAIT_SIGNAL reads the signal word coherently and uses the same signal mutex as
the broadcast, avoiding a lost wake between check and condition-variable sleep.
The PPU CAS wake hook remains active on successful 32/64-bit commits, including
the `PPU_RESV_OFF` path. `SPU_PPU_SIGNAL_WAKE=0` still explicitly disables it.
`SPURS_TRACE=1` prints `[spurs-bitsets]` lines for enabled set, park, signal
observed and resume, with taskset EA and task id.

SPURS kernel-write audit: `cellSpurs.c` initializes a real BE 0x1000-byte instance
and keeps its host bookkeeping in `s_inst`, rather than overlaying the small
native `CellSpurs` struct (`cellSpurs.c:465–531`). For K=0x02134900, writes to
K+0x70 (0x02134970) match HLE workload-signal storage; K+0x78 (0x02134978) is
inside the instance, outside HLE's first 16 workload lanes. K+0xD64
(0x02135664) is the real handler-dirty byte (`cellspurs_layout.h:30`), beyond
the HLE workload-info range 0xB00..0xCFF. These writes do not overlap host state.
HLE initialization leaves K+0xD65 and K+0xD6C zero; therefore lifted wakeup
normally bypasses K+0xDB0/K+0xDC8 synchronization objects, which this initializer
does not construct. If mixed LLE later sets +0xD65, that branch can operate on
uninitialized objects: safety of that mixed mode is unverified. The smallest
proposed mitigation is to keep +0xD65 zero for HLE-owned instances (and audit
all writers), or route their kernel wake to a scoped HLE wake shim before
supporting an LLE handler. No such protocol change is implemented in 0012.
The HLE poller's existing non-atomic clear of workload signals remains outside
this patch; task-thread wake uses the signalled-bit/CAS hook directly.

Build: `ninja -C build` passed; no new HLE function was added, so registration
was not regenerated. Standalone `test_spu_taskset_wake.c` covers SPU PUTLLC /
PUTLLUC, PPU CAS-to-wake-hook delivery, latched signals before registration,
all four BE bitset words and concurrent registration of four tasks. It checks
the lifted whole-lane validation predicate and running/waiting/signal state;
it simulates the PPU CAS, rather than executing Sony's lifted function.
Both normal and `SPURS_TRACE=1` test runs passed 95 assertions (zero failures).
The test's header contains its standalone clang build command. Test binaries
and logs are under `/tmp`; no game was launched and work/gamedata were not written.
0012 contains only diffs against the touched files' pre-edit contents; apply
checks and byte-for-byte reconstruction passed on a fresh pinned worktree after
0001–0011; that worktree was removed. Live LFQueue waiter
registration and the full decompressor pipeline remain unverified.


## Diagnostics and selective round notification (0013)

`patches/0013-acv-diagnostics-and-round-notify-skip.patch` contains the changes
beyond 0001–0012; it does not repeat 0012's taskset or test changes.
Addresses below are hexadecimal guest EAs.

- `SPURS_EF_TRACE=<flag EA>` logs Set/Wait/Clear and round notification for one flag.
- `SPURS_ROUND_NOTIFY_SKIP=<flag EA>[,...]` suppresses synthetic round notification for listed flags; `run.sh` sets `40459180` for SPU-owned DCX completion.
- `SPU_ATOMIC_WATCH=<line EA>[,...]` watches up to four 128-byte atomic lines, dumping memory and LS bytes in `spu_atomic_lean`.
- `SPURS_LFQ_DUMP=<taskset EA>:<queue EA>` dumps the queue header and first 64 buffer bytes on that taskset's transitions; requires `SPURS_TRACE=1`.
- `SPURS_TRACE=1` also enables the new `[LFQPUSH]` record/source/counter dump at `_cellSpursLFQueuePushBody`.

The `[fs] read` diagnostic now includes `buf=0x%08X`; the capped
`[spu-evt-ls]` dump and richer missing-thread `write_spu_mb` warning have no new knob.
Validation: 0013 passed `git apply --check` on a fresh pinned worktree with
0001–0012 applied. Applying it reconstructed all six touched files byte for byte;
all 17 modified tracked runtime files, including the existing test, also matched.
The temporary worktree was removed. `ninja -C build` passed (no work to do).

## Offline NP tickets and entitlements (0014)

`patches/0014-scenp-offline-ticket.patch` adds four offline ticket/entitlement
stubs in `sceNp.c`: RequestTicket2 and the entitlement queries return
`SCE_NP_ERROR_OFFLINE`, while GetTicket returns `SCE_NP_ERROR_INVALID_STATE`.
This lets ACV's DLCCheck thread continue instead of waiting for a ticket callback.
After applying it, regenerate the NID table with
`python3 ps3recomp/tools/gen_hle_nids.py --out build/ppu_hle_nids.cpp --all`.
Validation: apply check passed on a fresh pinned worktree after 0001–0013;
applying 0014 reconstructed `sceNp.c` byte for byte. The worktree was removed.

## Sail notification log and event-flag force delay (0015)

`patches/0015-sail-notify-log-and-ef-force-after.patch` contains only the delta
beyond 0001–0014: `sail_notify2` logs the first 200 callback notifications with
major/minor, arguments, callback EA and host thread id; `SPURS_EF_FORCE_AFTER=<polls>`
controls the number of 2 ms polls before an enabled event-flag fake (default 1000,
minimum 1). This diagnostic knob does not supply the FMOD mixer's real response.
Validation: generated against a fresh worktree at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` with 0001–0014 applied.
`git apply --check` passed; applying 0015 reconstructed all 1,152 tracked runtime
files byte for byte against the active checkout. The worktree was removed.
No build or game run was performed; the existing build is current.

## Hide selected guest paths (0016)

`patches/0016-fs-hide.patch` adds `fs_hidden()` and
`PS3_FS_HIDE=<substring>[,...]`: matching guest paths return `CELL_FS_ENOENT`
from `cellFsOpen` and `cellFsStat`. `run.sh` sets
`PS3_FS_HIDE=acv_dlc_stationary.fev` to skip the DLC sound bank that otherwise
waits on FMOD's dead SPU mixer.
Validation: generated against a fresh worktree at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` with 0001–0015 applied;
the only remaining delta was `runtime/ppu/ppu_fs.cpp`.
`git apply --check` passed, and applying 0016 reconstructed that file byte for
byte. The temporary worktree was removed. No build or game run was performed.

## Interpret runtime-loaded JobQueue code (0017)

`patches/0017-jq-interpret-job-code.patch` enables in-place interpretation for
image-100 policy contexts before indirect dispatch can select a stale lift.
`SPURS_JQ_INTERP_JOBS=0` restores the previous dispatch/rejoin behavior (default
on). Each context retains an immutable copy of the supplied PM, capped at the
31,488-byte cut at LS 0xA00; no runtime file read is required.

There is no guessed numeric job-span end: dispatch and interpreter rejoin both
compare 16 live bytes at the candidate PC with the original PM. Changed windows,
unknown addresses outside the supplied reference, and original zero-word stops
stay interpreted, including zero holes in a loaded job. A matching nonzero PM
window with a lifted entry permits rejoin, including 0x5838 when that part of
the PM was supplied. A partial PM reference conservatively keeps its unknown
suffix interpreted. The entry diagnostic counts differing bytes out of 16;
unknown windows use 16 as the conservative sentinel. Registers and LS remain
in the same context throughout.

Validation: `ninja -C build` passed after `pgrep -x ACVRecomp` returned no process.
An offline assertion harness using the cut checked 0x5838/0x8000 rejoin eligibility,
0x7C00 replacement, zero holes, the sixteenth comparison byte, unknown/partial
reference bounds, opt-out and image/policy scoping. Patch application on a fresh
pinned worktree after 0001–0016 reconstructed every tracked runtime file byte
for byte; the temporary worktree was removed. No commits or game runs were made,
and gamedata/ and work/ were not written. Actual job DMA contents, interpreter
opcode coverage, live return to 0x5838 and garage progress remain unverified.

## JobQueue kernel services and interpreter operations (0018)

`patches/0018-jq-kernel-service-and-interp-ops.patch` adds the five missing
interpreter operations and hands policy-mode PCs 0x9C0/0x9D0 to the extracted
`spu_pm_kernel_service()` before stepping. Select-workload returns the current
workload ID from LS 0x1DC (wid+1 when yielding) in r3 word 0 and poll status in
word 1; `spu_jq_live_code()` excludes the kernel stub area below 0xA00.
The experimental select-workload +4 slow-path guard was removed from
`spu_dispatch_mt.c` and is not included in this patch.
Validation: generated against a fresh worktree at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` with 0001–0017 applied.
`git apply --check` passed; applying 0018 reconstructed all tracked runtime
files byte for byte, including the three changed files.
The temporary worktree was removed. No commits, builds or game runs were made;
gamedata/ and work/ were not touched. Reported live results are in docs/07.

## Interpret runtime-loaded code in all lifted images (0019)

`patches/0019-spu-live-code-all-images.patch` adds `spu_live_code(ctx, pc)`
to indirect dispatch, interpreter lookup/rejoin and drain redispatch. A changed
16-byte window or a registered empty/stop-only lift stays interpreted. Matching
non-empty lifted entries permit rejoin, including the mixer's 0x90A4 return.
`SPU_LIVE_CODE=0` disables the general mechanism. Image 100 exclusively uses
the unchanged 0017/0018 `spu_jq_live_code()` predicate, controlled by
`SPURS_JQ_INTERP_JOBS`; generic snapshots, stub metadata and `SPU_LIVE_CODE`
cannot override it. The kernel service addresses below 0xA00 remain excluded
for those contexts.

Original bytes come from an immutable per-image copy of the ELF loader's LS
output, captured on the first synchronous/asynchronous load before task ABI
writes and DMA. This respects each ELF segment's LS address, file bytes and
zero-fill instead of assuming a flat EA-to-LS mapping. A lock protects snapshot
publication/comparison and the diagnostic address sets; snapshots live until
process exit (up to 128 images). Persistent task LS reuse never replaces the
reference. Image 100 uses its supplied `jq_pm_original` reference, conservative
handling of a partial PM cut, and the original matching-zero-word fallback.
The first 0019 version preserved the byte comparison but dropped that fallback:
matching zero-filled staging words could incorrectly rejoin registered lifts
inside the PM cut. The original predicate is restored independently of
generalized lift metadata.

`runtime/spu/spu_live_stubs.h` records 227 empty/stop-only entries from the
current generated lifts, without guest code bytes. When replacing lifts,
refresh it from the project root with:

```sh
python3 ps3recomp/runtime/spu/gen_live_stubs.py work/spu-lifted ps3recomp/runtime/spu/spu_live_stubs.h
```

This command only reads the lift directory. The live-code predicate is silent:
its interpreter-loop probes no longer emit one entry line per PC. Entry logging
occurs once when entering the interpreter on live code; entry and rejoin
diagnostics each retain their process-wide 64-line cap and image/address
deduplication. Image 100 again logs "interpreting runtime-loaded job code".
The interpreter keeps stepping while the predicate is true, and rejoins only
at an exact matching non-empty lifted entry (`spu_lookup` compares the entry
address for equality, without a containing-function search); explicit stop_lsa
returns and existing kernel service / 0xA70 handling remain available. Rejoin diagnostics include
"after %llu steps" using the invocation's interpreted instruction count.

The in-game log `work/runs/run-20261107-231355.log` exposed a separate
handoff bug: interpretation rejoined at 0x30C0/0x19B8 and the PM immediately
returned with `halted=0 status=0x1`. Both addresses are exact, non-empty,
registered `jq_pm` entries, so the mid-function hypothesis did not hold.
`SPU_STATUS_RUNNING` is 0x1 (`spu_context.h`); interpreter entry sets it.
`spurs_policy.c` reports it after `spu_run_with_halt` returns; it is not an
error status set by the drain. The live-code branch in `spu_indirect_branch`
returned without queuing a transfer after interpretation. Top-level `SPU_DRAIN`
consumes only queued transfers, unlike the nested `spu_drain_call` redispatch,
so the run ended with the interpreter's PC and RUNNING status unchanged.

The live-code branch now queues `spu_lifted_lookup(ctx, ctx->pc)` after a
RUNNING interpreter return. This still requires an exact entry and the existing
byte-match/non-empty checks. It also supplies `drain_ret_pc` as the interpreter
stop address and leaves that explicit caller return unqueued. The mixer's
0x090A4, 0x0BB88, 0x0BDC8, 0x0E070, 0x105D8 and 0x10900 are all exact,
non-empty registered entries in `spu_0003_at_01AA1200/spu_recomp.c`; their
rejoin eligibility is unchanged.

Validation: `pgrep -x ACVRecomp` printed nothing before `ninja -C build`,
which passed (four unused-variable warnings in `spu_dma.h`). An offline C
harness compiled the actual changed handoff block and checked queued PM/mixer
entries, consumption by a top-level trampoline drain, an unqueued nested return,
a stopped interpreter and an exact-entry miss. On a fresh worktree at pinned
revision `9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` with 0001–0018 applied,
0019 was regenerated as the full remaining delta. Fresh application of all
patches passed `git apply --check` and reconstructed all 1,154 tracked runtime
files and new files byte for byte. The worktree was removed.
Runtime patch: seven files, 361 insertions and seven deletions.

No commits or game runs were made; gamedata/ and work/ were not modified.
In-game validation of this handoff fix remains outstanding. Stub metadata
must be refreshed when the generated lifts change; the first-load reference
assumes the source ELF still contains original bytes.

## Own lifted returns before entering callees (0020)

`patches/0020-spu-interp-rejoin-depth.patch` now contains the full delta beyond
0001–0019, including the original interpreter handoff fix and the general
lifted-call ownership fix. The first 0020 did not bound mixer depth: grep-only
inspection of `work/runs/run-20261108-005749.log` shows growth from 84 to 1973
and the image-4 depth-2000 halt at line 121350. This is lifted execution, not
an interpreter-only leak.

Source findings in `spu_0003_at_01AA1200/spu_recomp.c`:

- 0xB044 follows a linked call to 0xFBE0; 0x9170 and 0x8A60 follow linked
  calls to 0xFFA8; 0x89D0 follows a linked call to 0x10000. All four return
  PCs are registered function entries. The leaf helpers use `SPU_RET`
  (`bi r0`); 0xFBE0 also has a computed r3 tail transfer through the trampoline.
- 0x3F60 is the registered epilogue after 0x3F50 calls 0x3F40. It reloads LR,
  restores r1 by 32, and returns. 0x4648 calls 0x3F50 with link 0x4658.
- There is no 0x5F70 entry or linked call in this lift. In the adjacent
  `spu_0004_at_01AB3B80` lift it is the inline return after a linked call to
  0x82C0. The diagnostic ring records drain PCs across contexts, not just
  the context that eventually trips the guard. Its repeated 05F70 entries
  therefore do not establish a mixer loop at 0x5F70.

The ownership gap was temporal: old drain records were created **after** a
callee returned its first tail transfer, using r1 at that point. That can
still be the callee's stack pointer, before the queued epilogue restores r1.
The real caller then has no matching PC/r1 record. `drain-resume ... at lifted
entry` dispatches its registered continuation inside a still-pending call,
retaining the host bracket and allowing later rounds to nest. The log even
contains equal return_pc/entry pairs (0x35D0, 0x30D4) that failed ownership.
This establishes the return/continuation handling defect; the log does not
identify every individual transfer in the leaking traversal.

The lifter now emits `spu_call_invoke` for direct and indirect linked calls.
It captures return PC, caller r1, image and host bookkeeping **before** entering
the callee, and keeps that record through tail-chain draining. Matching PC/r1
and image selects the nearest pending owner in the same context. An unwind
restores host depth, pending drain and interrupt bookkeeping while preserving
guest registers and LS. The existing call bracket then decrements depth and
restores its saved image normally. `spu_indirect_branch` checks ownership
before selecting any exact lifted entry. Drain ownership applies to all
images; unowned lifted entries still dispatch, preserving WWS-style entry
continuations that have no pending host owner.

Computed non-link `bi` already emits a queued trampoline transfer followed by
host return; the resolver already uses Clang `musttail`. Neither introduces a
new linked call bracket, so no additional tail-call lowering was needed.
The stack-reset/restack mechanism discards the entire host stack and is not
needed for a return to a known pending owner. Image-100 live-code comparison,
kernel services and explicit interpreter stops retain their existing behavior;
the general call ownership also covers image 1. Interpreter-specific entry
handling retains the original image-4 path.

The depth trace remains sampled every 256 image-4 calls, logging increases of
at least eight, with its per-context cap raised to **128**. The depth guard's
default limit is unchanged. All 960 existing generated linked-call brackets
under `work/spu-lifted` were mechanically refreshed to the new emitter form;
future lifts use the updated `tools/spu_lifter.py`.

Validation: `pgrep -x ACVRecomp` was empty before `ninja -C build`, which passed
with existing warnings. The build gate polls every 15 seconds for at most
15 minutes if a process exists. The offline regression links the real drain:
one million lifted returns across images 1–100 retain zero depth, including
queued epilogues restoring r1 before returning to registered entries. It also
checks ancestor unwinds, same-PC/different-r1 rejection, interpreter rejoins,
unowned entries, image-100 queued/explicit returns and the 128-line trace cap.
Clang `-O2` and ASan/UBSan passed (`ASAN_OPTIONS=detect_leaks=0` for this
ptrace-restricted environment). These synthetic callbacks do not execute
FMOD, JobQueue jobs or DCX data; in-game confirmation remains outstanding.

A fresh detached worktree at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` received 0001–0019 as an indexed
baseline without a commit. Regenerated 0020 passed `git apply --check`, and
application reconstructed all 1,155 tracked/new runtime repository files
byte for byte. The worktree was removed. The patch changes six files,
including the lifter and regression. No commits or game runs were made.

## Offline asset unpacker

`scripts/fs_unpack.py` (stdlib Python, written by Codex): `info`, `dcx`, `bnd3`, `fmg` commands for
the game's DCX (DFLT and PS3 EDGE), big-endian BND3 binders and FMG text. Verified on the hangar
part binders (`hgr0001_m.bnd.dcx` -> .mlb/.flv/.smd, `hgr0001.tpf.dcx` -> 3 textures) and
`lang/en/text/menu/dlc.fmg` (309 strings). Write outputs outside the game and project data folders.

## Present-path and capture diagnostics (0021)

`patches/0021-rsx-present-stats.patch` contains the delta beyond 0001–0020,
including the existing user-supplied `RSX_CAP_TRIGGER` block. The trigger logs
`[RSXCAP] trigger armed: <path>` once when its environment variable is seen,
checks `access(F_OK)` at most once per 250 ms of monotonic wall time at capture
points, logs every file hit and any `fopen` failure with errno, and captures even
an empty batch. Capture logs include the record count and lifetime render serial.
The trigger's first line still selects the output directory and a successfully
opened trigger is removed. `RSX_CAP=start[:count[:stride]]` now uses lifetime
`s_rf_serial`, independent of the FPS counter's resets; its nonempty-batch gate
is retained.

Set `RSX_PRESENT_STATS=1` before launch for one `[present-stats]` line per
elapsed wall-clock second while present-entry hooks run, capped at 2,000 lines.
Counters reset after each report: callback, FIFO flip, display-clear boundary,
ticker and overlay tick entries (including suppressed early returns), actual
offscreen overflow submissions, render calls, swap calls, and renders with
`s_present_this_frame=0`. The line also includes cumulative `s_clear_presents`,
current presentation flag, composite source and guest-FB configuration.
Recorded records are counted at enqueue time, including batches not submitted;
clears, VP draws and non-VP draws are disjoint categories. Merged commands do
not add another record. The raw selected colour-target top six show
`offset:draws/rt0`, where `rt0` counts records normalized to `rt_off==0`.
The interval histogram holds 4,096 distinct offsets and reports overflow
explicitly. `display-draws` counts each recorded non-clear draw once if any
active colour attachment, including MRT B/C/D, exactly matches a registered
display offset via `cellGcmOffsetIsDisplay`.

`display-blits` counts NV3089 transfers to a registered destination buffer.
The first eight also emit `[present-blit]` source offset, output dimensions,
destination offset and destination position. Diagnostics do not change the
presentation gates or supply a missing GPU composition operation.

Validation: `ninja -C build` passed with existing warnings after an empty
`pgrep -x ACVRecomp` check (the gate polls every 15 seconds for up to 15 minutes
when occupied). Offline C harnesses exercised the actual stats implementation's
one-second interval, reset, histogram, counters and 2,000-line cap, and the actual
trigger block's 250 ms polling, one-time arming, file-hit/error logging and
zero-record captures. Fresh application of 0001–0020 at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc`, followed by 0021 apply-check and
application, reconstructed all 1,156 tracked/new runtime files byte for byte.
The temporary worktree was removed. No commits or game runs were made; live
lobby diagnosis remains outstanding.

## Dispatcher nap diagnostic (0022)

`patches/0022-dispatcher-nap-diagnostic.patch` adds only bounded image-2 nap
logging. The first 16 calls report the reservation EA, first 16 snapshot and
live bytes before/after, elapsed microseconds, CV notification, timeout/error,
or an already-changed predicate. See `docs/23-dispatcher-wakeup.md` for the
queue/EAL trace and why the current evidence does not establish a lost wakeup.
The PPU producer publication is a coherent scalar store; both nap and event
wait paths already re-poll live memory with bounded timeouts. No speculative
fix was made. The log cap may exhaust during boot.

Build passed after an empty `pgrep -x ACVRecomp` check using the required
15-second / 15-minute gate. Fresh pinned worktree plus 0001–0021 and 0022
apply-check/application reconstructed all 1,156 runtime files byte for byte;
the worktree was removed. No commits or game runs were made.

## FIFO jump-park grace period (0023)

`patches/0023-gcm-jump-park-wait.patch` contains exactly the user-supplied
`libs/video/cellGcmSys.c` delta beyond 0001–0022. In the self-JUMP branch,
when PUT differs from GET, `GCM_JUMP_PARK_WAIT_MS=<ms>` polls the park word
with 1 ms sleeps within the current drain pass. A changed word continues at
that GET; expiry retains the previous dump/resync to PUT. Default 0 keeps
immediate resync; `run.sh` selects 3000. Successful patches log the first eight
and power-of-two counts; timeouts log the first sixteen. See docs/03 and docs/24.

Validation: a fresh detached worktree at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` received 0001–0022 as an indexed
baseline without a commit. Only cellGcmSys.c differed from the active runtime.
0023 passed apply-check; application reconstructed all 1,156 repository files
byte for byte (ignored Python bytecode excluded). The worktree was removed.
No build, commit or game run was performed; live results quoted in docs/03
come from the existing resume report.

## Selected texture evidence (0024)

`patches/0024-tex-dump.patch` adds `TEX_DUMP_EA=<hex EA>[,<hex EA>...]`
to the D3D12 backend, matching the effective addresses printed by RSX_CAP.
For a future authorized run, select e.g. `TEX_DUMP_EA=C3A3A300,C33C5000`
and `TEX_DUMP_DIR=/existing/output/directory` (default process cwd). The
backend does not create the directory. No launch is required to configure it.
Each selected successful guest-texture bind can write
`tex_<EA>_<fmt>_<w>x<h>_<n>_{raw,up}.bin`, starting at n=0, at most four
successful dumps per EA and only when the full raw hash differs from that
EA's previous dump. `tex_dump.txt` appends EA, format, SZ/LN, dimensions,
source row pitch, remap, raw/upload sizes, full-buffer FNV-1a-64 hashes,
`s_rf_serial`, n and the actual source EA. SZ/LN reports the format's LN bit.

Raw bytes cover precisely the uploader's level-zero source span, using its
current unpitched layout calculation; the diagnostic does not change pitch
handling. Upload bytes contain the actual converted/copied level-zero rows,
tightly packed without D3D12's 256-byte row padding. Cubes report face zero.
Selected uploads retain a CPU copy of those rows; cache-hit binds pair current
guest bytes with this retained payload, so stale cached content remains visible.
Unselected textures allocate/copy/hash no diagnostic data; an unset knob costs
only initialized empty-list checks. Host render-target substitutions bypass the
guest uploader and are not dumped. The remap is SRV metadata, not a transform
of the uploaded bytes. See docs/26-select-mission-capture.md for candidates.

`scripts/dxt_to_png.py` decodes little-endian BC1/DXT1 and BC3/DXT5 blocks:

```sh
python scripts/dxt_to_png.py /tmp/dumps/tex_C3A3A300_88_1024x1024_0_raw.bin /tmp/map.png --width 1024 --height 1024 --format DXT5
```

Default block order is linear. `--swizzle-morton` tries compact Morton order
on power-of-two block dimensions, including rectangles. Pillow, if importable,
writes RGBA images; otherwise the script writes an RGB PPM with `.ppm` suffix
and prints the actual output path. PPM drops alpha. Input must contain at least
level zero; trailing bytes are ignored. Non-multiple-of-four images are cropped
to the requested dimensions.

Validation: `ninja -C build` passed with existing warnings after an empty
`pgrep -x ACVRecomp` check, using the required 15-second / 15-minute wait gate.
Offline fixtures checked BC1 colour/transparency, BC3 alpha, cropped edges,
short input, rectangular Morton indexing and the stdlib-only PPM CLI. A C
harness compiled the actual dump helpers with warnings as errors and verified
EA filtering, unchanged-hash suppression, the four-dump cap, raw/retained
payload bytes and frame serial. A fresh detached worktree at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` received 0001–0023 as an indexed
baseline, then 0024 passed apply-check and application; all 1,156 runtime files
matched the active tree byte for byte. The worktree was removed. The decoder
and this documentation live in the outer project, outside the runtime patch.
No commits or game runs were made.

## PAD_FILE left-stick holds (0025)

`patches/0025-pad-file-stick.patch` extends port-0 `PAD_FILE` commands from
`MASK [HOLD]` to `MASK HOLD LX LY`: optional left-stick axes are 0..255,
with 128 at centre. For example, `0 20 255 0` holds up-right for 20 polls
without pressing a button. The default button hold remains 40 polls.
Both axes must parse and be in range to enable a stick hold; an incomplete or
invalid pair is ignored (a valid nonzero button mask still works). Mask/hold
overflow is rejected. The press log reports the hold count and only reports
stick coordinates when active. Stick injection is restricted to port 0,
remains active through the final held poll, and clears on the next port-0
poll. Host axes are restored after filling the report so release cannot
leave the injected deflection in shared host state.

`scripts/run_explore.sh` accepts one `MASK HOLD WAIT LABEL [LX LY]` step per
stdin line: WAIT is seconds before the screenshot, LABEL names the screenshot,
and the optional axes are forwarded to PAD_FILE. The helper launches the game;
it was not executed for this packaging task.

Validation: an offline C harness extracted the actual PAD_FILE and stick-output
blocks and passed with warnings as errors and UBSan. Checks covered empty input,
legacy button commands/default holds, zero-mask stick holds, missing/out-of-range
axes, numeric overflow, exact hold duration, release and port isolation.
A fresh detached worktree at pinned revision
`9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` received 0001–0024 as an indexed
baseline without a commit. The only remaining delta was `libs/input/cellPad.c`.
0025 passed apply-check and reconstructed all 1,156 runtime files byte for byte;
the worktree was removed. Helper shell syntax passed. No commit, ninja/build,
or game run was performed; the running binary was not changed.
