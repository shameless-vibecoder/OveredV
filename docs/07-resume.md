# 07. Where the live debugging stands (2026-11-07, 17:45)

Written so a fresh session can continue without rereading the run logs.
Patch 0012 is verified. The black screen is a later failure.

## Verified

`patches/0012-taskset-bitsets.patch` (parent `f8dfddc`) is in the running binary.
Runs `work/runs/run-20261107-163932.log`, `run-20261107-165106.log`, and
`run-20261107-165531.log`.

- `_cellSpursLFQueueInitialize` (0x011EE38B) and attach (0x1656D49F) return 0.
  Queue 0x40459280: size 0x20, depth 0x10, buffer 0x40459300. The buffer pointer
  is the low half of the big-endian u64 at Q+0x18 (read Q+0x1C). Q+0x70's low
  half is taskset 0x40457880.
- Four image-1 tasks, ids 60–63, entry 0x1a16c00, arg `40459280 40447008 00000000
  00004C80`. They enable, park in WAIT_SIGNAL, observe the signal, and resume.
  Early taskset 0x49320600 does the same, so the bitset patch is live generally.
- Five `_cellSpursLFQueuePushBody` (0x8A85674D) calls return 0. The halfword
  counters meet at 5 (pop catches push). The queue is empty. Slot 0 is not
  cleared on pop and stays `40447800 42C10D80 00003F23 00008200`.
- r3 at the lifted entry is the queue EA 0x40459280, not null.
- `0x3F23` is the DCX compressed-size field at file offset 120 of
  `hgr0001.tpf.dcx` (the file is 16304 bytes, 0x3FB0). The jobs are the hangar
  DCX decompress requests. `0x40459201` is the queue EA tagged with the
  direction-3 bit. `0x40459180` is the event flag named in every record.

The push caller `func_013642C8` only locks, builds a 32-byte descriptor at
r1+0x70, calls the push, and unlocks. It does not wait on the event flag.
Push r4 is that stack slot. Push r5=3 is the wait mode, not the queue direction.

## What still fails

No `.dcx` opens after the five pops. The window stays black (`draws: 2`). The
PPU then creates and joins taskset 0x47C83480 every frame. Event flag
0x40459180 is initialized once (`EventFlagInitialize`, clearMode=1, direction=1,
taskset 0x40457880) and never set or waited. The second slice of each task is
1–3 ms (`ran=` is time since the previous wait exit; the first enter is always
`ran=0`).

## The blocker: Edge zlib inflate returns the wrong size

Image 1 is EDGE zlib 1.2.3 (`work/spu/spu_0000_at_01A06C00.elf`, rodata
`1.2.3.0-PS3-SPU-EDGE` at LS 0xD110). The task pops the job, runs
`edgeZlibInflateRawData` (`spu_func_00008768`), and that call's inner inflate
returns 1. `spu_func_00008988` treats 1 as "stream ended" and then compares the
produced length with the expected length. They differ, so it prints and
returns -3. The caller `spu_func_00008DC8` sees the -3 and prints
`edgeZlibInflateRawData failed (%d)`. The output is not published, the event
flag 0x40459180 is never set, and the task goes back to WAIT_SIGNAL. The queue
is empty because the job was popped, not because it was decompressed.

The format strings, in call order for this failure:

    0xD320  EDGE ZLIB ERROR: Stream decompressed to size different from expected (%d != %d)
    0xD3F0  EDGE ZLIB ERROR: edgeZlibInflateRawData failed (%d)
    0xD160  ==== banner ====
    0xD1A0  Dump CompBuffer Size[%d] ExpectedUncompSize[%d]
    0xD2D0  %02X    (hex dump of the compressed bytes)

Those addresses are `ila` immediates in `spu_func_00008814` / `00008988` /
`00008DC8`. Run `work/runs/run-20261107-171002.log` captured the spills
(lines 821141–821175; the byte dump is spliced across other threads, but the
bytes reassemble). One call, the `hgr0001_m.bnd.dcx` job:

- `0xD320` at LS `0x3FCE0`, r5 = `00005810 00000000 00000000 00007E80`.
  `spu_ceq` is per word and the branch tests word 0, so the produced length
  it rejected is `0x5810`. `rotqbyi` by 4 moves byte 4 to byte 0
  (`spu_helpers.h` test: `{1..16}` becomes `{5..16,1..4}`), so the qword at
  SP+0x30 before that rotate was `00007E80 00005810 00000000 00000000`.
  `0x7E80 + 0x5810 = 0xD690`.
- `0xD3F0` at `0x3FD90`, r5 = `0xFFFFFFFD` (`il(-3)`), the return the caller prints.
- `0xD1A0` r5 = `000052E5 0000D690 40447800 42C0B900`, which is `rotqbyi` by 8
  of the job `40447800 42C0B900 000052E5 0000D690`. r5 was still `-3` on the
  `0xD160` banner in between, and that call does not write r5, so this is the
  same invocation. r6 of the `0xD320` call (the expected-length register, r84)
  sits at spill +0x20 and was past the 32-byte dump.

Host `zlib.decompress(file[0x80:], wbits=-15)` matches the DCS size at file+0x1C
on every hangar file checked: `hgr0001.tpf.dcx` → `0x8200`, `_m.bnd.dcx` →
`0xD690`, `_a.bnd.dcx` → `0x5810`. So `0x8200` in the tpf job is the real
uncompressed size. File+0x20 (`0x3F30` on the tpf) is the compressed-size field;
the deflate payload length is the u32 at file+0x78 (`0x3F23`, `0x52E5`, `0x2B91`).
The payload is raw deflate (`EC BD...` at file+0x80, no `78 9C` header). The
missing zlib header is not the bug, and the job's fourth word is the right
expected length.

The `%02X` dump of the local-store compressed buffer on that same call starts
`D4 54 67 88 9C C7 D8 14 07 FA 95 11`. That sequence is not in `hgr0001*.dcx`
or `hgl0001*.dcx`. The m.bnd payload starts `EC BD 07 40 54 C7 F7 3F`. The
stream ended at `0x5810` because those were the bytes inflate actually saw.
`spu_ls_read128` aligns and the `addr+13` / `rotqby` / `andi 255` sequence is
the usual preferred-slot byte extract, so this is the buffer contents, not a
printf formatting glitch.

The 32-byte record built at `func_013642C8` (`ppu_recomp_042.cpp`, stack slot
r1+0x70) is r4, r6, r5, r7, then the queue-or-1 and the event flag. Both jobs
in the queue at once share r4 = `0x40447800`. r6 is the per-file word
(`0x42C10D80` for the tpf, `0x42C0B900` for the m.bnd). The SPU reloads that
qword after the setup calls (`spu_func_00008A58`). The GET (`spu_func_0000A988`,
command `il(64)` from `00008B38`, LSA `0x17D00`) takes its EAL from r13 word 0,
so it reads the shared `0x40447800`, not r6. The later PUT (`00008D10`, command
`il(32)`) uses r85, which is `rotqbyi` of that qword by 4, so its EAL is r6.
Next step is what the PPU has stored at `0x40447800` when that GET runs. Two
jobs alias that address and the push does not wait. The `[fs]` log makes a
stale buffer the likely case: `hgr0001.tpf.dcx` is opened at line 820895 and
pushed at 820937 (`r6=0x42C10D80`, the job's per-file word) with no `[fs] read`
in between. The m.bnd push at 821056 (`r6=0x42C0B900`) likewise has no read on
its fd. The only DCX reads in the burst are 44-byte header reads (`magic=44435800`)
on the other fds, and no later `[fs] read` transfers a payload
(`0x3F23`, `0x52E5`, or the file sizes). The compressed bytes are not in guest
memory when the task runs.
Run `run-20261107-171429.log` never reached the hangar (320s timeout, no
`hgr0001`, no `[spu-evt-ls]`); do not mine it.

## How the error text is supposed to reach the PPU

`spu_func_0000C270` is the printf bridge. It spills r4–r19 to SP-256, writes
that address to the outbound mailbox, writes r3 to the interrupt mailbox, then
reads the inbound mailbox twice. The callers pass r3 = `ilhu(0x100)` =
0x01000000, which is port 1 in the top byte. r4 is the format-string address
(`ila` splats it, which is why the spill starts with the same word four
times). Run 165531 received 64 events, every one port 1:

    src=0xFFFFFFFF53505501  data1=0  data2=0x100000000  data3=0x3FD90

One has data3=0x3FCE0 (the deeper `0xD320` call). `data3` is SP-256, not a
pointer to the format string. A 32-byte sample of the 0x3FD90 spill:

    0000D1A0 0000D1A0 0000D1A0 0000D1A0
    000052E5 0000D690 40447800 42C0B900

`func_01323864` is the PPU side. Port 1 calls `func_00185444`, a printf. It
`read_ls`es 4 bytes at data3. The first byte of the spill is 0x00, so a
successful read takes the empty-string return at `loc_001858D8` and never
follows r4. The read does not succeed: data1 is `spu_id`, and
`spu_workload.c` calls `spu_run_lifted_job_abi(..., opts=NULL)`, so `spu_id`
is 0 and no LV2 thread owns the local store. `read_ls` returns `CELL_ESRCH`,
the printf returns -1, and the game does `sys_spu_thread_write_spu_mb(0,
0xFFFFFFFF)`. Run 165531 logged that drop eight times:
`val=0xFFFFFFFF lr=0x01323978 cia=0x01CE4DC8`. Port 2 (`func_01322BB4`) never
runs.

`SPU_CH_BLOCK` is off and no raw SPU is created, so the second inbound read
does not park. `spu_channel_read` of an empty mailbox returns 0, and the SPU
treats the printf as having returned 0. The lost ack does not change the
branch. The size check already failed. Fixing `read_ls` would print the
message; it would not make the sizes match.

`hgr0001.tpf.dcx` header (16304 bytes): `DCX` at 0, uncompressed 0x3F30 at
+0x24, `DCS`/`DCP EDGE` chunks, compressed 0x3F23 at +0x78, payload at +0x80.

## Uncommitted diagnostics (ps3recomp clone only)

The parent repo ignores `ps3recomp/`. Do not commit inside that clone. Its
dirty tree is patches 0001–0012 already applied, plus these three edits, which
are not a parent patch yet:

- `runtime/spu/spu_workload.c`: `SPURS_LFQ_DUMP=<tasksetEA>:<queueEA>` dumps
  the Sony header and the first 0x40 of the buffer on each traced transition.
  Needs `SPURS_TRACE=1`. This file's diff also contains the applied 0012
  bitset work. A new patch must not reship that.
- `runtime/syscalls/lv2_register.c`: the `write_spu_mb` "thread not found"
  warning now includes `val`, `lr`, and `cia` (cap still 8).
- Same file: the `[spu-evt-ls]` dump described above.

`git -C ps3recomp diff` against upstream will mix 0012 with these. Diff
against the 0012-applied tree, or edit by hand.

## How to run

```
SPURS_TRACE=1 PAD_FILE=$PWD/work/pad.txt ./run.sh
```

From t=60s to t=140s, write `0x0020` (RIGHT) and `0x4000` (CROSS) alternately
to `work/pad.txt` every 4s. The "You are not signed in" dialog needs RIGHT then
CROSS. Hangar opens follow the save-data check by about 100s; a 330s run
reaches them. Display is Wayland. `spectacle -f` captures the Konsole on top
of the game. Raise class `ACVRecomp` with a KWin script, then
`spectacle -b -n -a`. `qdbus org.kde.KWin /KWin queryWindowInfo` waits for a
click; don't use it.

`SPURS_TRACE=1` also logs every libsre call. A few minutes is 90–140MB.
Stderr lines interleave; parse by prefix.

## Do not

- Commit `work/`, `gamedata/`, or `patches/*.bin`.
- `git commit` or `git stash` inside `ps3recomp/`.
- Treat `ran=0` on the first WAIT_SIGNAL as "the task did no work".
- Read the queue buffer pointer from Q+0x18. That is the high half of the u64.
- Use `work/runs/run-20261107-171429.log` for the inflate path. Its 320s
  timeout fired before the hangar. The spills are in `run-20261107-171002.log`.

## Update 18:30 (Claude): why the staging buffer is refilled early

- Per-push dump (`[LFQPUSH]`, diag in ppu_hle.cpp) shows the source bytes at 0x40447800 are
  correct at pushes 1 and 2, but push 3 (hgr0001_a) lands while the SPU is still inflating
  push 2 (hgr0001_m): the buffer already holds the third file's payload. Grok's "garbage" bytes
  were that payload, column-shuffled by its dump.
- `docs/10-dcx-submit-protocol.md` (Codex): the streaming loader writes the block count to the
  work-to-do counter 0x40459200, pushes, then `cellSpursEventFlagWait(0x40459180, bit 0x0004,
  AND)` and `cellSpursEventFlagClear` before refilling the buffer. So the HLE wait returns early.
- `[atomwatch]` (diag in spu_channels.c, `SPU_ATOMIC_WATCH=<line>[,..]`): the SPU decrements the
  counter 1->0 per job; by job 4/5 two tasks race and one writes -1 ("already at zero").
- Suspect: `spurs_ef_notify_taskset_round` (libs/spurs/cellSpurs.c) fakes a Set of the PPU
  waiter's mask on any SPU->PPU flag of the taskset whenever any task of taskset 0x40457880
  finishes a round, including the three idle poppers. New knobs: `SPURS_EF_TRACE=<flag ea>`
  logs Set/Wait/Clear/round-notify on one flag; `SPURS_ROUND_NOTIFY_SKIP=<flag ea,...>` leaves
  those flags to the SPU code. Test run: `SPURS_EF_TRACE=40459180 SPURS_ROUND_NOTIFY_SKIP=40459180`.
- These diagnostics live only in the ps3recomp working tree (not yet a patch).

## Update 19:45 (Claude): past the black screen; the loading-screen spinner

- With `SPURS_ROUND_NOTIFY_SKIP=40459180` (run.sh) the DCX jobs complete; the game loads its
  menu assets and reaches the "MAIN SYSTEM ENGAGED" screen with audio. Then: patch 0014 (offline
  NP ticket) lets the DLCCheck thread finish; run.sh derives `PS3_RIF_KEY` from the player's RAP so
  the 45 DLC `param/*.bin.edat` decrypt. After `sound/acv_dlc_stationary.fev` the game shows a
  spinner forever.
- Not the main thread blocking: its cond wait is the per-frame draw sync (docs/11). Not the
  cellSail menu movie: FFmpeg decodes it, the title fetched frames, and `PS3_SAIL_SKIP=inisettings.pam`
  gives the same spinner on black (docs/12 has the title's event handler and completion predicate).
- Steady-state HLE calls (HLE_TRACE_AFTER=8297F1EC,60000): main thread polls the pad and creates/destroys
  one lwmutex per frame; mixer thread pulls cellSail sound frames; DrawThread flips. Nothing else.
- One gdb run (`work/gdb-sample.gdb`: dump the movie object then sample the main thread 24x) instead
  hung much earlier, right after `sound/acv_se_menu.fev`, with the main thread recursing without end in
  `func_0009DB0C` (ppu_recomp_001.cpp, a tree walk near FMOD's code). Flaky; earlier runs pass it.
  Likely the FMOD instability already noted (dead mixer task, SPURS_EF_FORCE_EA).
- Diagnostics added to the ps3recomp tree today (not yet a patch): `[cellSail] notify#` log of every
  event handed to the title's callback.

## Update 20:10 (Claude): the spinner is FMOD behind the dead SPU mixer

All-thread stack samples at the spinner (`work/gdb-sample-all.gdb`, run-20261107-200343.log):
- `DLCCheck` (tid 25) is still alive, blocked in `sys_lwmutex_lock` inside FMOD
  (`func_0190BBC0 < func_000AB9CC < func_00035F30 < func_0002D5F4 < func_013C6AA0`).
- `FMOD thread for FMOD_NONBLOCKING` (tid 23) sits in `cellSpursEventFlagWait` on the mixer flag
  0x01D7A980 (`func_000788D4 < func_000B68DC < func_00063500 ...`), holding FMOD's lock; the runtime
  fakes that flag only after 1000 x 2 ms polls (`SPURS_EF_FORCE_EA`), i.e. one FMOD command per 2 s.
  174 fakes in a 7-minute run.
- `MOMainThread` (tid 14) waits on a lwmutex via `func_011C6BC4 < func_013B5348`, behind DLCCheck.
- Everything else idles. Button presses (CROSS/START) do nothing. The movie wrapper's predicate is met.
New knob (cellSpurs.c, not yet a patch): `SPURS_EF_FORCE_AFTER=<polls>` (default 1000); test with 1.
Proper fix remains the FMOD mixer SPU task itself (docs/03 "Also open").

## Update 21:05 (Claude): Start Game -> garage freeze = JobQueue job code not executed

- `run.sh` now sets `SPURS_EF_FORCE_AFTER=5`: the ~90 s pause between the sign-in dialogs and the
  FROM logo was ~46 FMOD waits on the dead mixer's flag, each faked only after 2 s.
- After "Start Game" the title loads the garage (worldtop, ingamegarage, menu models, AC parts,
  motion/tae) and runs ~160 one-shot copy tasks (image 2 entry 0x1A43B80) fine. Then the JobQueue
  policy module (image 100) halts: `[spu] img=100 stopped (stop 0x0) in lifted code at 0x07C00`,
  `[pm-end] lane 0 ... pc=0x07C00 lr=0x05838`. docs/14-jobqueue-job-exec.md: the PM DMAs each job's
  binary into the zero-filled region of its own cut and calls it; the runtime's dispatch takes the
  lifted stop-stub registered for 0x7C00 instead of interpreting the live bytes. Patch 0017 (Codex,
  in progress) interprets runtime-loaded code in that span for policy-mode image 100.
- At the freeze (run-20261107-204645.log, all-thread samples): DrawThread idle on its worker
  semaphore, TexCreateThread polling (`func_001988F0`), KeepPresentScreenThread on a lwmutex,
  AcModelResource polling, FIFO "resync (jump-park)" repeating. Image 2 also issues zero-size PUTs
  (`[mfc] REJECTED malformed transfer`), possibly a separate graphics issue.
- Automated runs: `ACV_AUTOPAD=1 ./run.sh` dismisses the dialogs; to reach the garage, keep appending
  `0x4000` to `work/pad.txt` every ~6 s from t=150 s (pages the guide, then Start Game).

## 2026-11-07 — Update 21:55 (Codex packaging)

- Interpreter adds rothmi, rotmahi, rotmah, mpyui and mpyhhau; policy-mode 0x9C0/0x9D0 calls the kernel service before stepping.
- Extracted `spu_pm_kernel_service()` is shared with indirect dispatch; select-workload packs r3 words 0/1 as LS 0x1DC wid (wid+1 on yield) / poll status.
- `spu_jq_live_code()` excludes PCs below 0xA00; patch 0018 also preserves the existing MT dispatch select-workload +4 guard.
- Packaged the exact delta beyond 0001–0017; fresh pinned-worktree apply check and byte-for-byte reconstruction passed, then the worktree was removed.
- Reported in-game result: 39 interpreted job entries, no lane halts; garage loading passes the previous freeze and reaches AC part `_gt` textures.
- A 460 s run still showed the guide overlay with the spinner; a 900 s run is in progress. Packaging made no commit, build or game run and did not touch gamedata/ or work/.

## Update 22:35 (Claude): garage loads, then waits again

- Patch 0018 verified: JobQueue jobs execute (39 interpreted entries, no lane halts); the menu
  marquee renders under the guide overlay; the loader goes on to the AC part textures (`*_gt.tpf.dcx`).
- Then `FMOD thread for FMOD_NONBLOCKING` blocked on the mixer's second flag 0x01D7AA00 (pattern
  0xFFFF OR, never set). run.sh now forces both: `SPURS_EF_FORCE_EA=01D7A980,01D7AA00`.
- With both forced the game still idles after `hl0811.tpf.dcx` (run-20261107-221334.log, 15 min):
  no new file opens; FMOD's stream thread reads `sound/bgm.fsb` continuously (64 MB in 2 KB reads).
  An all-thread gdb sample at t=700 s is in progress (`scripts/run_to_garage.sh` with ACV_GDB=1).
- RPCS3 reference run (work/rpcs3/): at Notice level RPCS3 logs nothing about SPURS/FMOD and the
  game's TTY printed one libaudio dropout line; not useful without Trace.

## Update 23:10 (Claude): the FMOD mixer runs its plugins; patch 0019 needs two fixes

- docs/16 (Codex): the mixer (runtime image 4 = extracted spu_0003) was not dead but livelocked:
  FMOD's DSP plugin code is DMA'd into LS at run time and the lifter had registered an empty
  function there; dispatch/drain kept rejoining that stub. Same bug class as the JobQueue PM.
- Patch 0019 generalises the live-code interpretation to every image. In game
  (run-20261107-225349.log): the mixer interprets the plugin at 0x15AE0/0x14A08 and returns into
  its main loop at 0x090A4, later 0x0E070, 0x105D8. Two defects: (a) image 100 regressed (0 job
  entries interpreted, lane ends status 0x1 after "rejoin lifted code at 0x030C0") so Start Game
  froze again; (b) the interpreter exits to the dispatcher after every instruction. Codex is
  fixing both (patch 0019 regenerated).
- Still unknown: whether the mixer, once it runs continuously, sets 0x01D7A980 / 0x01D7AA00
  itself (no SetFromSPU on them yet; the PPU's waits were satisfied by the forced fake only).

## Update 23:40 (Claude): the FMOD mixer signals for real

- run-20261107-233017.log with `SPU_ATOMIC_WATCH=01D7A980,01D7AA00,01D7AA80 SPURS_EF_TRACE=01D7A980`:
  the mixer (img=4) does GETLLAR/PUTLLC on 0x01D7A980 1313 times, writing events=0x0001 (bit 1,
  "completion A"), and on 0x01D7AA80 (PPU->SPU work flag) 1626 times. The PPU's waits on A980 now
  exit on the real bit (clearmode AUTO clears it) or, when the mixer is slower than 5 x 2 ms, on
  the SPURS_EF_FORCE fake. 0x01D7AA00 is never written (result-mask path unused so far).
- Next: raise `SPURS_EF_FORCE_AFTER` (e.g. 500 = 1 s) so real completions win, then drop the
  forced flags entirely if boot still passes; listen for audio in the garage.
- Patch 0019 third revision (continuation handoff after an interpreted span) is being verified
  on the Start Game path now.

## Update 00:20 2026-11-08 (Claude): mixer assertions, two sites

- `SPURS_EF_FORCE_AFTER=5` (10 ms) run-20261107-235838.log: mixer HALT-ASSERT `heqi` at 0x0B23C
  (r3=0xFFFFFFFF, chain 0x0969C 0x03518 0x10A78 0x1157C 0x030E0) right after a forced fake of
  0x01D7A980; the task then "RETURNED rc=0" and is gone; the garage never finishes.
  run-20261107-233017.log (the 1313-completion run) had the same assert once.
- `SPURS_EF_FORCE_AFTER=500` (1 s) run-20261108-001416.log: at boot, `[dsp-image] img4 GET ea=0
  size=352 dest=0x14620 -> <last imported image> descriptor@0x49308B00` (the DSP plugin
  descriptor the PPU wrote has a NULL image EA; SPU_DSP_IMAGE_EA=1 substitutes), then
  HALT-ASSERT `heqi` at 0x08B68 (r3=1, chain 0x03518 0x10A78 0x1157C 0x030E0), task gone, and the
  PPU main thread SIGSEGVs in vm_write32 <- sys_lwmutex_unlock <- func_0190BBE0 <- func_000AB98C
  <- func_00057D1C (FMOD): the game crashed at boot (log 2,638 lines).
- So: the mixer now executes, but (1) the PPU-side DSP descriptor image EA is null (an FMOD init
  step that does not produce the plugin image address here), and (2) rounds processed under a
  premature fake assert. docs/17 (Codex) analyses the 0x0B23C assert; 0x08B68 needs the same.
- run.sh defaults stay: SPURS_EF_FORCE_EA=01D7A980,01D7AA00 and SPURS_EF_FORCE_AFTER=5
  (overridable), which boots to the garage reliably even though the mixer eventually asserts.

## Update 01:15 2026-11-08 (Claude): research + mixer depth leak

- docs/19 (Grok, web research): ACV-capable tools exist (WarpZephyr's ACVLooseLoader,
  FsUnboundMapper, DVDUnbinder, YabberExtended with DCX EDGE, AcParamEditor with ACV paramdefs;
  Smithbox >= 1.0.23 basic ACV). Our disc dump is loose-loaded ("Unbound"), which is why
  `bind/dvdbnd5.bhd` fails to open (expected). ACVLooseLoader pads `sound/se_weapon.fsb` with
  20,000,000 zero bytes because FMOD otherwise DL2Panics on PS3 after a weapon sound; check
  ours before combat. RPCS3 issue 8951: `MOFmodCallback` panic (FMOD heap). Prior AC4/ACFA PS3
  ports (SulphurS16) use LLE libsre too.
- docs/20 (Codex): the mixer stops because the runtime's host recursion guard (2000) halts it;
  each round leaks host frames (recent drain sites repeat 0x0B044 / 0x101E0). Patch 0020 (Codex,
  in progress) makes interpreted-to-lifted returns unwind to the owning host frame.

## Update 01:40 2026-11-08 (Claude): mixer fixed, the game reaches the main lobby scene

- Patch 0020 (second revision, Codex): lifted SPU calls now record their return ownership before
  entering the callee, so returns unwind instead of nesting. In run-20261108-011943.log the mixer's
  host depth stays at 9 (was +85 per round to the 2000 guard), no assertions, 17,927 real
  completions of 0x01D7A980, no blocked waits.
- The title then leaves the Basic Guide by itself: `mainlobby/MainLobbyScene` thread,
  `scene/mainlobby/mainlobbyscene.lc`, `sound/bgm.fsb`. The window runs at 59.94 fps with 377
  draws per frame but shows black (screens at 500 s and 800 s). Next: is it a fade-in that waits
  on loading, or a rendering failure?
- run.sh defaults now: only 0x01D7AA00 is faked; 0x01D7A980 is left to the mixer
  (`SPURS_ROUND_NOTIFY_SKIP=40459180,01D7A980`).
- `cellFiberPpuSelf() -> 0` appears ~590 times in the lobby; 0 is the correct "not on a fiber" answer.

## Update 02:00 2026-11-08 (Claude): black screen in the lobby is a rendering problem

- run-20261108-013643.log (22 min, defaults): after the lobby the title creates the `WorldTop`
  thread (the World Menu: in RPCS3 this is the map screen with Start Mission / Workshop etc.),
  i.e. game logic progresses with the CROSS presses, but the window stays black at 60 fps with
  ~200-380 draws per frame. No RSX errors are logged.
- Next: frame captures with the runtime's `RSX_CAP=start:count:stride` + `RSX_CAP_DIR` (backbuffer,
  every offscreen RT, draw manifest; rsxcore/rsxc_frame.inc ~1630) to see whether the scene renders
  into offscreen targets and only the final composite/present is black.

## Update 03:35 2026-11-08 (Claude): the lobby renders for ~4 s, then the RSX command stream stops

- Patch 0021 (`RSX_PRESENT_STATS=1`, one line per second; `RSX_CAP_TRIGGER=<file>` captures the
  next frame into the folder named in the file). run-20261108-031439.log: before and into the
  lobby, 30-60 FIFO flips/s, up to 17,500 recorded draws/s, presents happen. About 4 s after
  `MainLobbyScene` starts, flips, records and renders drop to 0 for the rest of the run; only the
  overlay repaints the held image (the window title's "draws: 377" is stale). So the black lobby is
  a stalled command producer, not a shading/composite bug (docs/21 maps the present paths).
- Suspect: ACV builds RSX command buffers on the Dantelion2 graphics dispatcher SPU (runtime image 2
  = extracted spu_0001); in every all-thread sample its host thread sits in
  `spu_llar_nap_check < spu_atomic_lean < spu_wrch < spu_0001_..._func_00006008`, i.e. a
  GETLLAR reservation wait; and `[putllc] line 0x020F0D00 img=2 changed under a held reservation
  (a store that clears none)` repeats. A gdb sample at the stall is being taken next.

## Update 04:00 2026-11-08 (Claude): the black lobby is a missed graphics-dispatcher wakeup

- docs/22 (Codex): the lobby's main thread waits in func_001CB790 for GPU label 255
  (guest 0x20000FF0) to reach n after queueing {0x18,0xFF,n} to the Dantelion2 graphics dispatcher
  SPU (runtime image 2 = spu_0001), which should emit the matching semaphore release.
- run-20261108-034342.log + gdb (`work/gdb-label.gdb`): at the stall label 255 = 6001 and
  GET == PUT (0x00092E58): the FIFO is drained, the release was never emitted. The dispatcher sits in
  a GETLLAR reservation loop (spu_0001 func_00006008). Codex is analysing/fixing the wakeup
  (docs/23, patch 0022).
- Useful knobs: `GCM_LABEL_LOG=FF0` (cap 400 writes, so boot only), `GCM_RECDBG=1` ([JMP] lines),
  `RSX_PRESENT_STATS=1`.
- 04:10: patch 0022's nap diagnostic: the dispatcher always naps on line 0x020F0D00 and the line
  never changes after the lobby starts (stall value {479AA5D0, 0, 0, 020F0D00}); naps time out
  every 2 ms with no notification. So no lost wakeup: whatever should update that line (or the
  queue the dispatcher reads) stops. Codex is tracing the writer (docs/24, maybe patch 0023).

## Update 04:45 2026-11-08 (Claude): lobby renders; the game reaches Select Mission

- Root cause of the black lobby: the RSX FIFO "jump-park" handling in cellGcmSys.c. ACV's graphics
  dispatcher SPU appends each command segment behind a self-JUMP while `put` already points further
  on, and patches the park 2-6 ms later. The runtime treated "park with put elsewhere" as an
  abandoned segment and resynced GET to put at once, skipping the segment and the label-255
  semaphore release in it; the main thread then waited on the label forever (docs/22-24).
- Fix (patch 0023): `GCM_JUMP_PARK_WAIT_MS=<ms>` polls the park word inside the drain pass for up
  to that long before resyncing (no new pass comes while put stays put). run.sh sets 3000. In
  run-20261108-042957.log every park was patched within 2-6 ms (65,536+ times), none timed out.
- Result: the lobby renders at 30-40 fps; the automated CROSS presses go World Menu -> Start Mission
  -> the "Select Mission" map screen (work/shots/20261108-042957-500.png / -704.png).
- Visible next issues: the world-map satellite texture is missing (dark blue grid instead) and the
  mission markers render as noise squares: texture format/decoding (likely swizzled/compressed
  formats or a texture uploaded by the SPU/2D path).

## Update 05:15 2026-11-08 (Claude): Select Mission textures

- Frame capture (work/rsxcap-selectmission-keep, docs/26) + patch 0024 `TEX_DUMP_EA` dumps
  (work/texdump; decode with scripts/dxt_to_png.py): the 1024x1024 DXT5 background (C3A3A300) and the
  512x512 DXT5 HUD atlas (C581A000) decode correctly, so texture decode/layout is fine. The 256x256
  DXT1 marker atlas candidate (C33C5000) is noise in the raw guest bytes. It is written by an SPU copy
  task `arg=C33C5000 42BF9D90 00008000 00000002` (mode 2; the working AC part textures use mode 8).
  Codex is analysing what mode 2 does and who should fill the source (docs/27).
- The "missing satellite map" may not be a bug on this screen: the dark grid panel is the real
  background texture; the satellite map was seen in RPCS3 on the World Menu, not verified here.

## Update 05:55 2026-11-08 (Claude): driving the Select Mission map

- docs/27 (Codex): the "noise" squares are TV-static filter content (loaded right after
  `model/filter/tvfilter/tvfilter_t.bnd`), copied unchanged by the SPU copy task (word 3 is only the
  completion event mask); they flicker around the map like RPCS3's static squares. Not a bug.
- docs/28 (Grok, web): menu flow (Start Mission -> mission map -> confirm with CROSS -> summary ->
  Compose Corps -> Start Briefing -> Deploy); a new save normally does pilot setup + a forced tutorial
  sortie (Story Mission 00), not seen here.
- With no input after the Basic Guide the game opens Select Mission by itself. The D-pad does not
  move the crosshair; the left stick does. `PAD_FILE` lines now accept a left-stick hold:
  `MASK HOLD LX LY` (e.g. `0x0 20 255 0` = up-right for 20 polls; cellPad.c, uncommitted runtime
  change, to package). `scripts/run_explore.sh [secs] [start_at] < steps` plays such steps with a
  screenshot each (step line: `MASK HOLD WAIT LABEL [LX LY]`). One `255 0` push of 20 polls from the
  centre lands next to the mission card (white card, red emblem, upper right).

## Update 06:15 2026-11-08 (Claude): Order Mission 01 briefing and sortie

- With the left stick (patch 0025) the crosshair reaches the mission card: "Play Order Mission 01,
  Difficulty 1", CROSS opens the confirm panel (Destroy all enemies within the territory; enemy:
  Former City Police, tank + aerial unit), then the Briefing screen (artwork, enemy info, Start /
  Assembly / AC Data), "Go on sortie?" OK, then NOW LOADING with artwork and rotating tips.
  Screens: work/shots/explore-20261108-063516 (tiled copy: work/milestones/2026-11-08-order-mission-01.jpg, kept out of git: game imagery).
- Step list that does it (scripts/run_explore.sh 800 330):
  0x0 1 15 base / 0x0 20 3 ur1 255 0 / 0x0 6 3 nudge 255 128 (x2) / 0x4000 10 6 (x2) / 0x0 6 3 nudge
  255 128 / 0x4000 ... (CROSS confirms each step).

## Stopping point 07:00 2026-11-08 (user packing up)

- Furthest verified: Order Mission 01 -> Briefing -> "Go on sortie?" OK -> NOW LOADING screen (still
  loading after ~110 s in run explore-<latest>). Whether the mission itself loads is NOT known yet: the
  long run to check it (8 min of screenshots after sortie) was stopped early.
- Next: rerun `scripts/run_explore.sh 1500 330` with the step list in the 06:15 section plus
  `0x0 1 60 loadN` waits; if the load stalls, take all-thread gdb samples (work/gdb-sample-all.gdb)
  and RSX_PRESENT_STATS, as was done for the lobby.
- All runtime changes are packaged as patches 0001-0025; ps3recomp/ working tree = those applied.

## Update 2026-11-30 11:00 (Gemini 4 Neon): audit, SPU fixes, EventFlag reclaim, Order Mission 01 stage-2 load

- **Patch 0026 (`0026-spu-interp-mpyhha-and-live-code-perf.patch`)**:
  - Fixed silent SPU register corruption in `ps3recomp/runtime/spu/spu_interp.c`: `SPU_mpyhha`
    (0x346) and `SPU_mpyhhau` (0x34E) are RR-format instructions accumulating into `RT`, not
    RRR-format; writing `DSTC` (`d.rc`) clobbered `r70`/`r78` and left `RT` untouched. Switched
    both to `DST = spu_mpyhha/spu_mpyhhau(A,B,T)`, reused `spu_rothma`/`spu_mpyui`, and wired
    `SPU_bgx`/`SPU_dftsv`. Verified with an offline ISA test checking `r70`/`r78` preservation.
  - Eliminated a hot-path bottleneck in Patch 0019 (`spu_live_code` / `spu_interp_run_until`):
    cached `SPU_LIVE_CODE` env once, switched snapshot lookups to lock-free `live_by_id[]`
    (release/acquire) + `memcmp` + binary search on `spu_live_stubs[]`, and checked O(1)
    `spu_lookup()` before `spu_live_code()` in `spu_lifted_lookup()` (removing the duplicate
    check in `spu_interp_run_until`). Boot-to-WorldTop dropped from ~330 s to **90–101 s**.
- **Patch 0027 (`0027-spurs-eventflag-sync-reclaim.patch`)**:
  - Live Test 1 (`run-20261130-102619.log`) exposed `cellSpurs.c` exhausting its 64-entry
    `s_ef_sync[]` table (`[cellSpurs] EventFlagInitialize: no free sync slots!`, **3,365
    `CELL_SPURS_TASK_ERROR_NOMEM` failures**!) because transient per-frame tasksets never
    freed their event-flag slots on `cellSpursJoinTaskset`.
  - Bumped `MAX_EVENT_FLAGS` to 512, tracked owning `taskset_ea`, kept host mutex/condvar
    initialized-once (eliminating a UAF race with `ef_line_committed`), added table lock +
    reclaim in `cellSpursJoinTaskset` + idle-slot LRU fallback. Live Test 2 logged **0** sync
    slot errors.
- **Removed 3 stale/harmful `run.sh` hacks**: `SPU_DSP_IMAGE_EA=1` (0 hits; `docs/18` proved it
  corrupts FMOD DSP objects), `LBP_SKIP_NULL_DMA=1` (0 hits), and
  `PS3_FS_HIDE=acv_dlc_stationary.fev` (`acv_dlc_stationary.fev` opens and loads cleanly now).
  Only `SPURS_EF_FORCE_EA=01D7AA00` remains (fired 144 times).
- **Live Test 2 (`run-20261130-105343-clean.log`, `work/shots/sortie-20261130-105343/`)**:
  - Note: "Go on sortie?" defaults to `Cancel`; press LEFT (`0x0080`) then CROSS (`0x4000`) to
    confirm `OK`.
  - Passed the desert artwork `NOW LOADING` screen, completed `MapBackLoad` and `ResourceBuild`,
    spawned `Ac4SortieScene`, `ActivateGraphics`, `RAYCAST`, `CollisionSystem`, `AI_Lua_GC`, and
    `AI and PATH`, loaded all mission sound banks (`se_weapon.fsb`, `se_enemy.fsb`,
    `acv_voice_order.fev`, `bgm.fsb`), and reached the **second-stage `ARMORED CORE V — NOW
    LOADING` splash** (`draws: 1` @ 30 fps) with 0 halts/crashes/asserts/sync errors.
  - Idled at that stage-2 splash after line 1,339,016 (`sound/bgm.fsb`) with `q=2` (vblank) and
    `q=3` (audio) still ticking.
- **Next step**: run the same sortie under `ACV_GDB=1` (interrupt ~60 s after `Ac4SortieScene`
  spawns) to capture all-thread backtraces of `Ac4SortieScene`, `ActivateGraphics`, `RAYCAST`,
  `CollisionSystem`, `AI and PATH`, and main thread at the stage-2 splash, then fix the exact
  wait blocking mission start. Also consider rebasing runtime patches onto local `ps3recomp`
  `origin/master` (`0ee71255`, gaining `PS3_SYS_LANG`, `RSX_CORE`, `LIBSRE_OWN`, `cellAudio`)
  and adding a remote git backup.
- All runtime changes are packaged as patches 0001–0027; `ps3recomp/` working tree = base + 0001–0027.

## Update 2026-11-30 12:00 (Gemini 4 Neon): choppy voice audio fixed + stage-2 GDB thread capture

- **Root causes of choppy voice audio ("Main system, activating normal mode", etc.) — 3 compounding bugs:**
  1. **PipeWire/SDL2 256-frame (5.3 ms) node latency + unspread clock gains + unprioritized mixer threads**:
     `cellAudio.c` opened SDL2 with 256 frames (5.3 ms PipeWire latency) and did whole-block clock
     gains (back-to-back mixes starving single-notify producers). Upstream `ps3recomp` commits
     `2c118517`, `a59f1889`, `aafc5cf4`, `bc5540f8`, and `de782655` fixed this for PipeWire.
  2. **FMOD SPU mixer (`img=4`, `spu_0003_at_01AA1200`) burning 6–10 ms per 5.33 ms audio block** in
     `spu_interp_run_until()` while interpreting FMOD's runtime-loaded PIC DSP/codec plugins
     (`0x147E8..0x20F10`). Every interpreted step paid 9 cascading `spu_dec_*` switches, two
     cross-TU calls (`spu_rejoin_return` + `spu_lifted_lookup`), and a shared global write to
     `g_spu_interp_last_pc` (causing cross-core cache-line ping-pong with `img=100` JQ PM).
  3. **FMOD double-buffered write timing vs `AUDIO_LAG_BLOCKS=1`**: `AUDIO_WAKE=1` proved FMOD
     writes Port-0 slots at **9.5–10.5 ms** (median 9.5–9.6 ms, 99% 10.5 ms) after publish
     (1-block double buffer + ~4.0 ms SPU mix), sitting right on the 10.67 ms edge of
     `AUDIO_LAG_BLOCKS=1` (clipping any slightly late voice block as a silence gap).
- **Patch 0028 (`0028-audio-pipewire-priorities-and-spu-interp-perf.patch`) + `run.sh`:**
  - Backported upstream `ps3recomp` audio commits (`2c118517`..`de782655`) into `libs/audio/cellAudio.c`
    and `runtime/syscalls/sys_ppu_thread.c` (1024-frame / 21.3 ms SDL buffer, 2560-frame queue cap,
    2-take starving detection, quarter-block spread gains, `AUDIO_WAKE=1` / `AUDIO_RATE=1`
    diagnostics, host thread priority raising + level-2 raise extended to ACV's prio-0
    `"FMOD libAudio event receive thread"`).
  - Optimized `runtime/spu/spu_interp.c` (+ 8 KB `g_spu_lifted_pc_mask[1024]` populated by
    `spu_register_function()` in `spu_channels.c`): replaced `spu_decode1()`'s 9 cascading switches
    with a flat 2048-entry L1-resident `op11` LUT (`s_op11_tbl[2048]`) + lazy per-opcode operand
    decoding (also fixing `SPU_dftsv`'s 7-bit mask immediate), gated `spu_rejoin_return()` on
    taken control-flow transfers (`branched && ctx->rejoin_frame`), gated `spu_lifted_lookup()` on
    the 8 KB PC bitmap, gated `0xA70`/`0x9C0`/`0x9D0` checks on `pc <= 0xA70u`, cached
    `SPU_CALLTRACE`, and removed per-step writes to global `g_spu_interp_last_pc`.
  - Set `AUDIO_LAG_BLOCKS=${AUDIO_LAG_BLOCKS-2}` in `run.sh` (giving FMOD 16.0 ms headroom).
- **Live Audio Verification (`work/runs/run-audio-voice-verify.log`, `AUDIO_RATE=1 AUDIO_GAPS=1 AUDIO_WAKE=1 SPURS_EF_STATS=1`):**
  - `SDL audio: pipewire, 48000 Hz, 2 channels, 1024 frames at a time`
  - `0x01D7A980` wait latency cut nearly **2×**: from `waits=3..5` (6–10 ms) → **`mean=3.92–4.19 ms`**
  - Across **1,644 continuous Port-0 voice/BGM blocks** (`609` + `385` + `650` blocks during boot
    voice + WorldTop COM voice/BGM): **0 gaps**, **`187.5 blocks/s`** exact real-time, **`0 dropped
    frames/s`**, steady PipeWire queue `768–1280` frames. (Small 1–2 gap bursts remain only on
    `bgm.fsb` bank opens when `SPURS_EF_FORCE_EA=01D7AA00` fires its 10 ms fake.)
  - Verified byte-for-byte patch parity (`9ff4bd23 + patches/0001..0028 == ps3recomp/`),
    `test_spu_taskset_wake` (95/95 pass), `test_spu_rejoin_depth` (PASS), `test_rap2rifkey.py` (3/3 OK).
- **Stage-2 `NOW LOADING` GDB capture (`work/runs/run-20261130-111625.log`, Sample 1):**
  - Captured after `Ac4SortieScene`, `ActivateGraphics`, `RAYCAST`, `CollisionSystem`, `AI and PATH`,
    and `sound/bgm.fsb` (line 1,294,030). Active threads at stall:
    - **Main thread (Thread 1):** `sys_cond_wait <- func_01171360 <- func_010EEEBC <- func_001C9C30 <- func_00229744`
    - **Thread 40:** `sys_semaphore_wait (timed) <- func_01239D1C <- func_01239BE0 <- func_011EBE10 <- func_0120BD0C <- func_0117D520 <- func_00237370 <- func_001CA8F8 <- func_00231310`
    - **Thread 41:** `sys_cond_wait <- func_0118151C <- func_0060A388 <- func_00475828 <- func_00231310 <- func_010BB8A0 <- func_01308E30`
    - **Thread 9 (SPURS JQ PM `img=100`):** running `jq_pm_spu_func_000019E4`
    - **Thread 23 (Dantelion2 graphics `img=2`):** `spu_llar_nap_check <- spu_0001_at_01A20380_spu_func_00006008`
  - **Next step**: trace `func_00475828` (Thread 41) and `func_001CA8F8` / `func_00237370` (Thread 40)
    plus a 2-sample `ACV_GDB=1` capture strictly targeting the `ACVRecomp` PID (`pgrep -x ACVRecomp | tail -1`)
    20 s after the second `sound/bgm.fsb` open to see which mission thread (`Ac4SortieScene` /
    `ActivateGraphics` / `RAYCAST` / `CollisionSystem` / `AI and PATH`) owns that wait and unblock
    Order Mission 01 3D gameplay.

## Update 15:00 2026-11-30 (Gemini 4 Neon): main-menu BGM, Order Mission 01 live 3D gameplay, & 3D rendering fix

- **Fixed missing main-menu BGM (`patches/0029-bgm-status-spurs-event-flag-and-log-throttle.patch`, `cellSysutil.h`/`.c`):**
  - Root cause proven via ACV `func_000AD28C` (`work/recomp/ppu_recomp_055.cpp:25878-25915`): Sony PS3 SDK
    `sysutil_bgmplayback.h` defines `CELL_SYSUTIL_BGMPLAYBACK_STATUS_PLAY = 0`, `STOP = 1`, `ENABLE = 0`,
    `DISABLE = 1`. `ps3recomp`'s `cellSysutil.h` had `STOP = 0, PLAY = 1` inverted and left `enableState`
    zeroed in `cellSysutilGetBgmPlaybackStatus()`, telling FMOD that XMB custom music was playing so FMOD
    muted all in-game `bgm.fsb` playback.
  - Verified live: main-menu BGM (`bgm.fsb`, standard MP3 FSB4) now plays continuously (`silent 0.0%`,
    `187.5 blocks/s`, `0 dropped frames/s`) on WorldTop and Select Mission.
  - **Zero remaining hacks in `run.sh`:** `0x01D7AA00` (FMOD flag B) was confirmed to be FMOD's real SPU
    MP3 stream-decode completion flag (`38.4/s`, `mean=6.4 ms`, `max=10.0 ms`). Removed `SPURS_EF_FORCE_EA`
    and `SPURS_EF_FORCE_AFTER` from `run.sh`; full boot → Order Mission 01 combat runs with zero synthetic
    fakes.
- **Unblocked Stage-2 `NOW LOADING` into live Order Mission 01 3D cutscenes & combat (Patch 0029, `lv2_register.c`, `cellSpurs.c`):**
  - Root cause: After `Ac4SortieScene` exited (`status=0`), `JobQueue/smalljob` (`wid=6`, `jq_pm`) signalled
    completion via `jq_pm_spu_func_00006348` (`SPU_WrOutMbox = 13`, `SPU_WrOutIntrMbox = 0xC0000001` →
    `code = 192`, `bit = 1` → `sys_event_flag_set(flag=13, 0x2)`). In `lv2_register.c:1657`,
    `spu_deliver_user_event()` rejected `code >= 128` whenever `!spu->spu_group_id` **before** reaching the
    `code == 128 || code == 192` `sys_event_flag_set` handler, dropping every SPURS JobQueue LV2 event-flag
    signal and hanging mission start on `flag=13 awaiting bits=0x2`.
  - Moved the `code == 128 || code == 192` check above the `!spu->spu_group_id` guard in `lv2_register.c`,
    guarded `cellSpursWakeUp()` in `cellSpurs.c` to skip non-`\x7fELF` raw policy modules (eliminating 7
    `ELF LOAD FAILED` error threads on mission start), logged `cellFiberPpuSelf`/`WaitSignal` once instead
    of ~60k/s in `cellFiber.c` (cutting mission run logs from 237.5 MB → 13 MB), and gated `[spurs-pm] poll`
    behind `SPURS_PM_TRACE` in `spu_channels.c`.
  - Verified live (`run-20261130-132853-mission01.log`, `run-20261130-135245-m01cap.log`): Order Mission 01
    breaks through Stage-2 `NOW LOADING` into the full opening cutscene (Rosary/Fran dialogue) and playable
    3D combat (`SYSTEM START UP`, AC HUD `28896 AP`, lock-on reticle, `Route 254.05m`, `draws: 1089–1271`).
- **Fixed in-mission 3D rendering corruption (`patches/0030-rsx-multisize-offscreen-rt-and-zeta.patch`, `rsx_d3d12_backend.c`):**
  - `RSX_CAP_TRIGGER` captures (`work/rsxcap-20261130-135245/frame_00..02/`) proved ACV renders its 3D
    world at `1024x720` into `0x00A30000` / `0x01170000` (with `0x00DD0000` `1024x720` ZETA) before
    upscaling to `1280x720` at the end of the frame, AND reuses `0x015F1000` (`352x182` RGBA8, `160x90`
    RGBA8, `640x360` FP16) and `0x01510000` (`320x180` FP16, `640x360` RGBA8) at multiple sizes/formats in
    a single frame while exhausting all 16 `MAX_OFF_RTS` slots. Because `off_rt_get()`/`off_rt_find()` keyed
    only on `off` (and `zeta_get()` kept `0x00DD0000` at menu `1280x720`), every `1024x720` ping-pong
    squished the image by `0.8×` horizontally (`0.8^N` → left 22–64% strip + right garbage stripes), bloom
    rendered into a top-left sub-box, and FP16/RGBA8 aliasing turned the scene neon green.
  - Raised `MAX_OFF_RTS` `16 → 64` (shifting `AA_SRV_SLOT`/`SMAA_SRV_SLOT`/`DRAW_SRV_BASE` cleanly) and
    `MAX_ZETA` `8 → 16`, keyed `OffRT` by `(off, w, h, want_fmt)` and `ZetaRT` by `(off, w, h)`, stored
    pre-pass slots on `D3D12DrawRecord`, and added `off_rt_find_for_tex()` / `zeta_find_for_tex()`.
  - Verified live (`work/shots/m01cap-20261130-145217/07-m01-042s.png`, `-074s.png`, `-116s.png`): full-screen,
    clean 3D volumetric clouds, sunlight, transport craft, and transport bay — zero green tint, zero top-left
    box, zero right-side stripes, zero horizontal squishing.
- **Known next items (for next sprint):**
  1. **In-mission FPS (~2–3.6 FPS, causing 10–17% audio gaps during heavy combat):** investigate
     `[RT] 0xA30000/0x1170000 (1280x720) rewritten by the title: dropped` on every frame (shared guest
     checksum across same-offset multi-size RTs in `off_rt_drop_rewritten()`), ~20/s `CreateTaskset`/`JoinTaskset`
     SPU churn, and 128-table sampler heap reuse.
  2. **World Menu / Select Mission background map:** user noted the World Menu and Select Mission should show
     a terrain/world map instead of a blue void (investigate `0x03A3A300` 1024×1024 DXT5 and WorldTop draw
     list vs RPCS3).
  3. **Automated test harness cursor:** `run_mission01_cap.sh` missed the Order Mission 01 card slightly at
     60.00 FPS (`01-oncard.png` landed ~0.3 square left of the card because stick travel scales with real frame
     count); fix by calibrating to 60 FPS or adding an adaptive nudge loop that checks for card highlight/dialog.
- All runtime changes are packaged as patches 0001–0030; verified `9ff4bd23 + patches/0001..0030 == ps3recomp/`
  byte-for-byte (`PARITY_OK`). Tests: `test_rap2rifkey.py` 3/3 OK, `test_spu_rejoin_depth` PASS.

## Update 20:00 2026-11-30 (Gemini 4 Neon): GPU NV3089 map overlays, native JQ SPU lift, pitch-aliased RT fix, & closed-loop cursor aimer

- **Closed-loop Select Mission cursor aimer (`scripts/aim_mission01.py`):**
  - Replaced open-loop hardcoded stick holds (which missed the Order Mission 01 card when menu FPS reached
    60 FPS) with a fast image-based closed-loop controller (`<50 ms`/step) that detects the 1-px red
    crosshair intersection `(rx, ry)` and bright white Order Mission 01 card centroid `(cx, cy)` and emits
    calibrated `PAD_FILE` left-stick nudges (`~6 px/frame`). Verified 100% hit rate across 5/5 consecutive
    live runs (3 steps -> card popup).
- **World Menu / Select Mission procedural map overlays restored (`patches/0032-rsx-gpu-nv3089-blit-and-pitch-aliased-rt.patch`, `cellGcmSys.c`, `rsx_d3d12_backend.c`):**
  - Root cause proven via `TEX_DUMP_EA` + `NV3089_DBG`: `0xC3A3A300` (`op001..002`, `1024x1024 DXT5`) is the
    dark blue-grey radar backdrop (rendering accurately), while `0xC3922300` (`op003`, `256x256 A8R8G8B8`)
    and dozens of `64x64`/`256x256` territory/emblem textures (`0xC388E300`, `0xC3902300..0xC391E300`,
    `0xC462A900`, `0xCEEE2D80`) were 100% zeros because ACV draws them into GPU `OffRT 0x01B00000` and
    immediately copies `0xC1B00000 -> dst` via `NV3089` in the same frame before `render_frame()` executes.
  - Added `g_gcm_nv3089_gpu_blit_hook` in `cellGcmSys.c` bound to `d3d12_record_nv3089_blit()` in
    `rsx_d3d12_backend.c`, recording 1:1 32-bit local-to-local `NV3089` blits whose source is a live or
    queued `OffRT` as ordered `is_clear == 2` GPU `CopyTextureRegion` ops in `s_d3d.draws[]` (skipping the
    stale CPU zero-copy) and bumped `MAX_OFF_RTS` `64 -> 128`.
  - Verified live (`work/shots/m01fast-20261130-192851/00a-worldtop.png`, `01-aim-1.png`): the giant team
    crest shield banner (`0xC3922300`) and territory overlay tiles now render live on both WorldTop and
    Select Mission at 60 FPS (zero scaled-blit skips).
  - Note: check if any additional 3D globe/terrain layer is drawn behind WorldTop on real PS3 / RPCS3
    (compare RPCS3 WorldTop draw list vs `0xC3A3A300` + `0xC3922300` in the next sprint).
- **Pitch-aliased `OffRT`/`ZetaRT` unification & overlapping write-back checksum fix (`patches/0032`, `rsx_d3d12_backend.c`):**
  - `rt_writeback_store()` now refreshes `gsum` on all active `OffRT`s whose guest memory overlaps any
    written-back target — verified **0** `[RT] 0xA30000 / 0x1170000 rewritten by the title: dropped` lines.
  - Decompiled `op374` (`fp=0x01AFE001`, `rt=0x01170000 1280x720`, `t0=0x00A30000 1280x720`) and dumped its
    inline constants (`k0 = (0.8, 1.0, 0, 0)`): `op189` (`1024x720`, `pitch=5120`) renders into the left
    `1024x720` sub-rect of the same `1280x720` (`pitch=5120`) buffer `op374` reads with `uv.x *= 0.8`.
    Updated `render_frame` pre-pass to allocate linear `OffRT`/`ZetaRT` at pitch-implied width (`rt_pitch / bpp`),
    added containing-width matching in `off_rt_find_for_tex`/`zeta_find_for_tex`, and patched `rsx_texscale`
    in `vp_fpcb_mapped` when a draw samples a sub-rect (`tex.w < r->w || tex.h < r->h`).
  - Live combat frame verification past cutscene `t=90s` is next (current 200 s run reached cutscene
    `t=64s` / `t=81s` because `w0` still spends ~1.95 s / 2 s in late cutscene).
- **Native `--regions` SPU lift for all 10 streamed SPURS JobQueue binaries (`patches/0031-spu-jq-resident-code-smc-rejoin-and-prof.patch`, `scripts/build_spu_jobs.py`):**
  - Added env-gated `SPURS_PROF=1` profiler (`cellSpurs.c`, `spu_interp.c`; zero overhead when unset) and
    proved `w0` (`EdgeGeometry_JobQueue`) consumed `1,911 ms / 2,072 ms` (`95.5%` of SPURS time, `258.75M`
    interpreted SPU steps / 2 s).
  - Extracted & lifted all 10 `JOBCRT Ver13` binaries from `EBOOT.elf` (`EdgeGeometry` `0x01A25580` + 9
    others; 17 `(ea, lsa)` double-buffer variants at Slot A `0x07C00` and Slot B `(0x3F000 - size) & ~0x7F`,
    plus `jq_pm` with `--extra-funcs 0x5000,0x5838`) using `spu_lifter.py --regions`.
  - Runtime (`spurs_policy.c`, `spu_channels.c`, `spu_drain.c`, `spu_dispatch_mt.c`): snapshot full
    `wkl_data >> 32` (`31,488` bytes) for `SPURS_PM_SONY_ABI` `jq_pm`; added `spu_overlay_register_region_at()`
    with `req_lsa` matching; prioritized `resident_code[0..3]` before `spu_live_code`; fixed `spu_smc_microstep()`
    to queue `g_spu_trampoline_fn = spu_lifted_lookup(ctx, ctx->pc)` after `spu_interp_run_until()` rejoins
    lifted code (fixing premature depth-0 `SPU_DRAIN` exit at `jq_pm` `0x05F98`).
  - Verified live (`run-20261130-193849-fast.log`): `SPU-INTERP-PROF` dropped **300×** (`258.75M` steps /
    `1,911 ms` -> `0.08M` steps / `4.1 ms` per 2 s); early Order Mission 01 cutscene FPS jumped from ~2.1 FPS
    to **`11.7–13.2 FPS`** (`07-m01-034s.png`), and late cutscene audio gaps fell from `10–17%` to `3.3–8.8%`.
- **Top next-sprint target (exact smoking gun isolated!):**
  - Even with `jq_edgegeom_a/b` executing 100% natively under `--regions` (`SPU-INTERP-PROF = 4.1 ms / 2 s`),
    `w0` (`EdgeGeometry_JobQueue`) STILL spends `~1,950 ms / 2 s` (`~79 ms` per dispatch, `25` dispatches / 2 s)
    during the dense transport-bay cutscene (`2.1–2.6 FPS`), whereas `w1..w6` take only `6–20 ms`. Because the
    wall time of `w0` stayed identical across interpreted vs basic-block vs `--regions` lifts, `w0` is almost
    certainly waiting/spinning on an MFC/atomic/sync path (`GETLLAR`/RSX ring/DMA/tag wait) OR hitting
    `drain-resume` (`0x05000`/`0x0586C`, ~17k calls / 2 s) inside `jq_pm`. Profile inside `w0` (`mfc` /
    `GETLLAR` / `spu_drain_call_sp` / `longjmp` counts) next to unlock 30–60 FPS combat AND verify the
    `pitch_w` + `rsx_texscale` combat frame (`op374`) visually + live AC controls.
- **Verification & parity:** `9ff4bd23 + patches/0001..0032 == ps3recomp/` verified byte-for-byte
  (`PARITY_OK`); `test_rap2rifkey.py` 3/3 OK; `test_spu_rejoin_depth` PASS (`1,000,000` returns).

## Update 05:00 2026-12-01 (Gemini 4 Neon): Cell SPU `xfloat` + 4-lane SSE4.1/FMA SIMD, World Map & 3D Garage/Assembly, RSX label yield, & submission-order OffRT aliasing

- **Root cause & fix for missing World Menu terrain map AND missing 3D Workshop/Assembly/combat geometry (`patches/0033-spu-xfloat-extended-range-simd.patch`, `spu_helpers.h`):**
  - Sony `EdgeGeometry`'s triangle culling loop uses `fnms(a, 0xFFFFFFFF, c)` on `{0, 0xFFFFFFFF}`
    masks to compute `a | c` on the even pipe. On Cell SPU single precision (`xfloat`), `exp == 255`
    is finite extended range (`±2^128..±Smax = 0x7FFFFFFF / 0xFFFFFFFF`), NOT IEEE-754 Inf/NaN.
    On host IEEE-754 x86, `0xFFFFFFFF` is a quiet NaN whose payload propagated through `fnms(0, NaN, 0)`
    with LSB=1, making `gb` report 100% of `EdgeGeometry` triangles culled in every scene (hiding the
    entire World Menu / Select Mission satellite terrain map, the Workshop/Assembly 3D Armored Core, and
    opaque world geometry in Order Mission 01).
  - Implemented full Cell SPU `xfloat` semantics in `spu_helpers.h` with **4-lane SSE4.1 + FMA SIMD
    fast paths** (`spu_fa`, `spu_fs`, `spu_fm`, `spu_fma`, `spu_fms`, `spu_fnms`, `spu_fceq`,
    `spu_fcgt`, `spu_fcmeq`, `spu_fcmgt`), branchless denormal + `exp == 255` detection (`spu_xf_bad_v`),
    out-of-line `SPU_NOINLINE` slow paths, and exact Knuth TwoSum round-toward-zero (`spu_f64_add_to_xfloat`)
    so no sticky bits are lost before truncation (e.g. `4 - 2^-60 -> 0x407FFFFF`, `2 - 2^128 -> 0xFF7FFFFF`).
  - Added host-capability-gated `ACV_ENABLE_FMA` CMake option in `port/CMakeLists.txt` (`-O2 -msse4.1`
    always on x86_64, `-mfma` default `ON` when `/proc/cpuinfo` advertises `fma`).
  - **Live visual & performance impact:**
    - **World Menu & Select Mission:** Full satellite terrain map restored pixel-for-pixel vs RPCS3 at **60 FPS** (`work/shots/xfloat-20261201-034656/00-worldmenu.png`).
    - **Workshop & Assembly:** Full 3D Armored Core in garage (**30.1 FPS**, zero white strip) and Assembly (**37.8 FPS**, glowing golden hologram + rotating 3D parts; `01-workshop.png`, `02-assembly.png`).
    - **Order Mission 01:** Helicopter drop cutscene (**30 FPS**, full 3D AC + industrial refinery + subtitles) and live combat jumped **2×** from `10–12 FPS` to **`21–23 FPS`** (`w0` throughput `15.5k -> 24.8k–27.1k jobs / 2 s`; audio `187.5 blocks/s`, `silent 0.0%–0.2%`, `0 dropped frames/s`).
- **SPU DMA RSX-label yield, SPURS perf, & adaptive GCM jump-park (`patches/0034-spu-dma-rsx-label-yield-and-spurs-perf.patch`):**
  - `spu_dma.h`: Exempted RSX label MMIO polling (`0x20000000..0x2000FFFF`) from the 256-repeat stall
    detector with `SwitchToThread()` yield (fixed Workshop `[spu-dma] 256 identical transfers to
    ea=0x20000860 -- halting the SPU`; verified **0 `[spu-dma]` halts/warnings** across all 5 scenes)
    and extended `mfc_fast_xfer` to `image_id == 100`.
  - `cellSpurs.c` / `spu_channels.c` / `spurs_policy.c` / `spu_drain.c`: Added smart idle yield
    (`SPURS_PM_IDLE_YIELD=2`), `SPURS_BUSY_NOSLEEP`, thread-local per-lane PM counters (`t_spurs_pm_*`
    aggregated after lane join via `spu_pm_last_counts`), 256-bit monotonic bloom filter (`s_ef_line_bloom`
    + high-water mark `s_ef_hi` with acquire/release ordering) in `ef_line_committed` (eliminated the
    512-slot scan on every `PUTLLC`, previously 6.1% of `w0` CPU time), and `s_ovl_ea_min/max` fast
    reject.
  - `cellGcmSys.c`: Adaptive spin (`YieldProcessor` × 500) → `SwitchToThread` → `50 us nanosleep` →
    `1 ms Sleep` in `GCM_JUMP_PARK_WAIT_MS` (`[gcm-park]` avg dropped `120 us -> 63–65 us`, `timeouts=0`).
- **Live combat `1.25×` striped feedback loop fixed (`patches/0035-rsx-submission-order-offrt-aliasing.patch`, `rsx_d3d12_backend.c`):**
  - `RSX_CAP` proved `op670` writes live 3D combat (`1024x720`, `rtp=4096`) into `offrt[31]` (`0x00A30000`),
    `op927` (`fp=0x01AFE001`, `1280x720`) samples `0x00A30000` with `u ∈ [0, 0.8]`, and `op1180` later
    writes `1280x720` (`rtp=5120`) into `offrt[0]` (`0x00A30000`). Because the pre-pass marked both RTs
    `used=1`, `off_rt_find_for_tex` bound the previous frame's `offrt[0]` at `op927`, causing an infinite
    `1.25×` horizontal stretch feedback loop.
  - Added submission-order last-written `OffRT` tracking (`_lw_off`/`_lw_slot`, guarded by `dr->ctgt`
    for color clears/draws and `is_clear == 2` GPU blits) plus bidirectional same-height `rsx_texscale`
    (`1280/1024 = 1.25` for `op927`). Verified live (`06-m01-043s..095s.png`): crisp HUD (`28896`,
    `100.00`, reticle), zero stripes/feedback, and AC forward/strafe movement via `PAD_FILE` confirmed.
- **Closed-loop Select Mission aimer updated for real satellite map (`scripts/aim_mission01.py`):**
  - Replaced global white-pixel average (which got pulled down by bright coastal snow speckles on the
    real satellite terrain) with an 8-px grid `3×4` dense-cluster peak + local centroid (`cx=3141.2,
    cy=426.2`); locks onto Mission 01 in 2 steps reliably.
- **Codex read-only review + verification:**
  - Ran `codex exec -s read-only` on the full incremental diff; resolved all 5 findings (gated `-mfma`,
    thread-local PM counters, fast-path denormal flush, Knuth TwoSum sticky-bit RTZ, `dr->ctgt` guard).
  - Parity verified byte-for-byte: `9ff4bd23 + patches/0001..0035 == ps3recomp/` (`PARITY_OK`, 0 diffs).
  - All 7 unit test suites pass (`test_rap2rifkey.py` 3/3, `test_spu_helpers` 76/76 FMA+scalar,
    `test_spu_numeric_semantics` 35/35 FMA+SSE+scalar+C++, `test_spu_simd_paths` 27/27 FMA+SSE,
    `test_spu_shufb` 200k, `test_spu_rejoin_depth` 1M, `test_spu_taskset_wake` 95/95).
- **Open next-sprint targets:**
  1. **Order Mission 01 live-combat lower-horizon translucent/terrain overlap (`rt_01170000_1024x720`):**
     In live combat (`06-m01-043s..095s.png`), the AC's lower legs and railroad tracks render crisply,
     while a translucent horizon/terrain/cloud sheet (`op553..555`, `vs=20/21`, `depth=0xD`) partially
     overlaps the AC's upper torso (the cutscene `06-m01-017s.png` and Workshop/Assembly are unaffected).
     Inspect Z-prepass `op108..326` (`ct=0`, `fp=0x00000001`, `vs=6`, `depth=0xF`) vs `op330..555`
     depth-buffer/viewport/clip handling in `rsx_d3d12_backend.c`.
  2. **Push live combat from 21–23 FPS to 30+ FPS:** `w0` (`EdgeGeometry_JobQueue`) is now ~1,670 ms / 2 s
     across ~24.8k jobs; next hot wins are vectorizing remaining `spu_helpers.h` int/shuffle ops or
     allowing multi-lane (`maxcont > 1`) SPU `EdgeGeometry` execution.
  3. **Rebase onto `ps3recomp` `origin/master` + configure remote git backup** (repo is still local-only).

## Update 2026-12-01 13:30 (Gemini 4 Neon): Steady 30 FPS combat, clean mission Start/Retire cycles, full buildings/environment, combat audio, & painted AC textures (Patches 0036–0038)

All primary sprint targets are achieved and verified end-to-end across live multi-mode and back-to-back mission cycle runs on the clean rebuilt binary (`9ff4bd23 + patches/0001..0038`, 0 diffs):

- **RSX skybox clip/viewport Z, ZPASS overflow, & host-DMA baked AC texture sync (`patches/0036-rsx-clip-range-zq-overflow-and-host-rt-label-flush.patch`):**
  - **Missing buildings/environment & overlaid skybox sheet fixed (`rsx_commands.h/.c`, `rsx_d3d12_backend.c`):** Added `viewport_z_set` tracking + `NV4097_SET_CLIP_MIN/MAX` (`0x0394`/`0x0398`) handling so ACV's far-plane skybox pass (`viewport_scale[2] == 0.0f`, `viewport_offset[2] == 1.0f`) is passed through verbatim instead of being overwritten to `(1.0, 0.0)`, which previously forced the skybox to `z = 0.0` in front of buildings and the AC. Also raised `ZQ_MAX=2048` / `ZQ_EV_MAX=8192` with overflow flush, binary-search `zq_counted()`, and `static u64 cnt[ZQ_MAX]` in `zq_finish()` to stop occlusion-query drops in dense scenes.
  - **Pitch-black AC Core / Right Arm / Head textures fixed (`rsx_commands.c`, `rsx_d3d12_backend.c`):** At boot ACV composites custom-painted AC textures into a Main-RAM offscreen RT (`off=0x100000 -> 0x49100000`, `dma=0xFEED0001` = `CELL_GCM_CONTEXT_DMA_MEMORY_HOST_BUFFER`), emits `NV4097_BACK_END_WRITE_SEMAPHORE_RELEASE` (`0x1D70`) on label `0xFF0`/`0x810`, waits on label 255, and immediately DXT5-compresses `0x49100000` into VRAM (`HEAD`/`ARMS`/`CORE`/`LEGS`). Because `ps3recomp` deferred execution to Flip and writeback by 1 frame (`RSX_WRITE_COLOR_DEFER=1`), the CPU read stale/black pixels. Added `g_rsx_backend_label_hook` -> `d3d12_backend_label_sync()` (`RSX_LABEL_FLUSH=1` default) flushing queued host-DMA draws + pending host writeback before label visibility, with continuation display-attachment preservation (`s_display_cont`/`s_display_cont_rt`) across mid-frame non-presented flushes and `if (s_present_this_frame) s_tframes++`. Result: baked `HEAD`/`ARMS`/`CORE2` black blocks fell `100%/57.5%/98.8% -> 0.0%` with zero gameplay perf overhead (0 host-DMA draws during gameplay).
- **Multi-SPU SPURS worker pool, race-free teardown, & one-shot EventFlag exit latch (`patches/0037-spurs-multi-spu-pool-contention-lifecycle-and-backoff.patch`):**
  - `ppu_hle.cpp`: Pass 9th stack arg (`sp+0x70`, `maxContention`) for NID `0xEFEB2679` (`_cellSpursWorkloadAttributeInitialize`).
  - `cellSpurs.c` / `spurs_policy.c`: Fixed `_cellSpursAttributeInitialize` 7-arg SDK form (`nSpus=4`), BE mirror in `cellSpursSetMaxContention`, persistent multi-SPU `spurs_spu_thread` pool (4 workers for `DLSpursManager`, dynamic pool resize on slot reuse), serialized host+guest `wkl_curcont` / `SPURS_WKL_CURCONT` claim/release under `curcont_lock[16]`, 3-state `in_use` (`0=free`, `1=active`, `2=draining`) with drain-before-reset in `cellSpursRemoveWorkload` / `cellSpursFinalize` (returning `BUSY` instead of wiping active state on timeout), value-copied PM resolution, 3-tier idle backoff + `any_contended` backoff, and atomic `s_runs` in `spurs_policy.c`.
  - **Eliminated rare `SpursTaskDmaCopy` (`image=3`) lost-wakeup hang (`cellSpurs.c`, `spu_workload.c`):** Fast one-shot DMA tasks occasionally finished in microseconds before the PPU entered `cellSpursEventFlagWait`, causing `spurs_ef_notify_taskset_round` to see `ppu_wait_mask == 0` and drop the wakeup forever. Tagged one-shot task exit notifications (`j->taskset_ea | 1u`), serialized `spurs_ef_notify_taskset_round` under `ef_lock(sync)`, and latched `pending_exit_notify` for `EventFlagWait` / `EventFlagTryWait` (cleared on `EventFlagClear` / `EventFlagInitialize`).
- **Combat audio FMOD PIC overlays (`patches/0038-spu-overlay-sig-region-at.patch`, `scripts/build_spu_jobs.py`):**
  - Added overflow-safe `spu_overlay_register_sig_region_at()` in `spu_channels.c` and lifted 8 EBOOT FMOD PIC overlays (`fmod_codec_raw`, `compressor`, `distortion`, `echo`, `flange`, `highpass`, `lowpass_s`, `parameq`) plus `fmod_msmp3` (`work/spu-jobs/fmod_msmp3.bin`, extracted from firmware `libmsmp3dec.sprx`). Cut combat audio gaps from `71.6%` to `0.0%–0.1%` (`187.5 blocks/s`).
  - Note on abandoned experiment: lifting all 24 SPU ELFs (`spu_0000..0023`) with `--regions` gave 0 FPS gain (hot `w0` `jq_pm`/`jq_edgegeom` already use `--regions`) and froze AC Test frame 6; reverted cleanly to standard per-function ELF lifts.
- **Select Mission aimer hardening (`scripts/aim_mission01.py`):**
  - Added cyan locked-on crosshair (`ON_CARD`) detection and `>= 700x350` map-viewport guard so automated mission loops never mistake non-map screens for Select Mission.
- **Codex review, unit tests, parity, & live end-to-end verification:**
  - `codex exec -s read-only` audited the incremental diff; all 4 findings (continuation display preservation across label flush, teardown drain-before-reset + fallback scheduler refcounting, serialized `CURCONT` mirror, dynamic pool resize on slot reuse) were fixed and verified.
  - **11/11 unit test suites pass:** 8 existing (`test_rap2rifkey.py` 3/3, `test_spu_helpers` 76/76, `test_spu_numeric_semantics` 35/35, `test_spu_simd_paths` 27/27, `test_spu_shufb` 200k/200k, `test_spu_rejoin_depth` 1M, `test_spu_taskset_wake` 95/95, `test_fp_decompiler` 46/46) + 3 new targeted suites (`test_rsx_cmd` 5/5, `test_spu_ovl` 4/4, `test_spurs_mt` 6/6 including pool resize, drain-before-reset, and one-shot EventFlag latch).
  - **Byte-for-byte parity verified:** `9ff4bd23 + patches/0001..0038 == ps3recomp/` (`PARITY_OK`, 0 diffs; `ps3recomp/` HEAD remains untouched at `9ff4bd23`).
  - **Live verification on final clean binary:**
    - `run-20261201-125607-modes.log` (`work/shots/modes-20261201-125607/`): Workshop **30.00 FPS** (`424` draws), AC Test Arena **16.27 / 15.86 FPS** (`2,619 / 2,281` draws, weapon fire + booster, 100% painted AC), clean Quit → World Menu **60.00 FPS** (`388` draws) → Order Mission 01 cutscene **29.94 FPS** (`862` draws) + live combat **29.94–29.97 FPS** (`1,146–1,202` draws, full environment & painted AC); **0 `EventFlagWait BLOCKED`, 0 `FENCE STUCK`, 0 `gcm-park` timeouts**.
    - `run-20261201-130108-cycle2.log` (`work/shots/cycle2-20261201-130108/`): 2 full consecutive Order Mission 01 Start → Combat (`29.94–30.00 FPS`, `1,249–1,264` draws, firing/boosting, painted AC) → Retire → Mission Report (`59.94–60.00 FPS`) → World Menu (`59.88–60.00 FPS`) → Restart cycles; **0 crashes, 0 hangs, 0 `EventFlagWait BLOCKED`, 0 `gcm-park` timeouts**.
- **Repository policy & next targets:**
  - `acv-ps3-recomp` stays strictly local-only until Soulbrandt-style end-user recomp tooling is built (never push to upstream `ps3recomp`). Xbox 360 (`Armored Core ReXGlue`) remains pinned until PS3 results are fully consistent across broader gameplay.
  - Next targets: (1) profile & optimize 2,600-draw dense scenes (AC Test Arena `16–22 FPS` -> `30 FPS`, likely CPU draw-submission / D3D12 pre-pass); (2) broader campaign/story mission + Paint/Garage/Shop soak testing; (3) Soulbrandt-style end-user recomp pipeline packaging.

## Update 2026-12-01 19:45 (Gemini 4 Neon): Dense-scene optimization (+41% AC Test FPS), Workshop/Paint/Shop & 45s combat soak, & Codex-hardened runtime (Patches 0039–0041)

Profiled the 2,600-draw AC Test Arena (`perf record` + `SPURS_PROF`), shipped three clean optimization batches (`patches/0039`–`0041`), soaked Workshop Assembly/Paint/Shop and active Order Mission 01 combat, and passed full Codex review, 14/14 unit tests, 0-diff parity (`9ff4bd23 + patches/0001..0041`), and end-to-end live verification:

- **RSX GPU vertex fetch for indexed triangles + FIFO draw-index coalescing (`patches/0039-rsx-gpu-vertex-fetch-triangles-and-draw-index-coalesce.patch`):**
  - `rsx_d3d12_backend.c`: Generalized `upload_strip_vp_fetch()` -> `upload_vp_fetch()` to support `RSX_PRIMITIVE_TRIANGLES` (`VP_GPU_FETCH_TRIS=1` live knob) with SSE2 8-at-a-time 16-bit byte-swap + `[lo,hi]` tracking (`vf_tris_list_w()`), shared `s_tri_carry` across GPU-fetch, CPU-fallback, and non-contiguous ranges within one `BEGIN/END` (locking a `BEGIN/END` to CPU via `s_tri_cpu_epoch` once fallback occurs), and 64-bit index-span + 1 MiB RSX IO-map continuity validation before linear/SIMD reads.
  - `cellGcmSys.c` / `rsx_commands.h` / `rsx_commands.c`: Added `rsx_process_draw_index_run()` (`RSX_DRAW_COALESCE=1` live knob) coalescing consecutive non-incrementing (`type == 2`) `NV4097_DRAW_INDEX_ARRAY` (`0x1824`) slices up to 262,144 indices into one `draw_indexed()` call. Fixed split EdgeGeometry multi-stream draw inflation (`3,885 -> 2,492–2,530` draws) and cut vertex upload time **7×** (`0.21s -> 0.03s` in AC Test Arena, `0.01–0.02s` in combat).
- **SPU runtime overhead, SPURS multi-SPU boost, & PPU reservation lifecycle (`patches/0040-spu-drain-ts-filter-spurs-boost-and-ppu-resv-lifecycle.patch`, `run.sh`, `scripts/relift_fmod_master.sh`):**
  - `spu_drain.c`: Made `spu_depth_guard` ring buffer thread-local with power-of-2 size (`32`, eliminating cache-line ping-pong `0.62% -> <0.05%`); added `owns_return` parameter to `spu_drain_call_sp()` to avoid duplicate `setjmp` + `spu_rejoin_frame` push when `spu_call_invoke`/`spu_interp_call` already own return.
  - `spu_workload.c`: Expanded `s_ts_lines` filter `256 -> 4096` (`((ea >> 7) ^ (ea >> 19)) & 4095u`), eliminating a 256-way hash collision with `spu_0001`'s `cellSyncLFQueue` (`spu_taskset_line_committed` `2.42% -> 0.00%`).
  - `ppu_loader.cpp` / `sys_ppu_thread.c` / `host_stubs.c`: Added lock-protected deduplicating `ppu_resv_register()` + exit-time `ppu_resv_unregister()` with acquire/release loads and atomic `reserve_addr` access, plus `reserve_addr`-preserving zeroing on thread slot reuse (eliminates reader-vs-`memset` data race; cuts `ppu_resv_line_break` `2.61% -> 1.39%` and prevents `PPU_RESV_MAX=128` overflow across thread churn).
  - `cellSpurs.c` / `run.sh`: Added `SPURS_BOOST_MULTI_SPUS=4` knob promoting only guest-declared multi-SPU workloads (`maxContention >= 2`) up to `nSpus=4` while strictly preserving single-SPU (`maxContention == 1`) exclusivity. Allows `EdgeGeometry_JobQueue` (`w0`, guest `maxC=3`) to use all 4 allocated SPUs of `DLSpursManager`.
  - `scripts/relift_fmod_master.sh`: Added reproducible `--regions` re-lift of `spu_0001_at_01A20380.elf` (Dantelion2 GCM command dispatcher).
- **SPU xfloat SIMD/DAZ+FTZ, pure-integer IEEE `frds`/`fesd`, `cntb`/float-int fast paths, & storing-`PUTLLC` (`patches/0041-spu-xfloat-simd-daz-ftz-ieee-conv-and-atomic-putllc-fastpath.patch`, `port/CMakeLists.txt`):**
  - `spu_helpers.h` / `spu_channels.c` / `port/CMakeLists.txt`: Upgraded `${SPU_SOURCES}` to `-O3 -DSPU_MXCSR_DAZ_FTZ` (+ Clang `-fdenormal-fp-math=positive-zero`); enabled nest-safe `MXCSR` `DAZ|FTZ` (`0x8040`) save/set/restore across `spu_run_with_halt()`; simplified `spu_fa`/`fs`/`fm`/`fma`/`fms`/`fnms` overflow/extended check to `er == em` (cutting `fma/fms/fnms` from 22 -> 6 instructions); replaced 16-byte loop `spu_cntb` (`2.75% -> 0.00%`) with 5-instruction SSSE3 `pshufb` nibble LUT; added SIMD fast paths for `spu_cflts`/`spu_csflt`/`spu_cuflt` with exact bit-constructed `spu_pow2_f64`; replaced `spu_frds`/`spu_fesd` with pure integer bit-level IEEE-754 conversions so `frds`/`fesd` denormals (`SPU ISA §9.2.1`) remain exact under DAZ/FTZ; added inline storing-`PUTLLC` fast path inside `spu_atomic_lean()` (`spu_wrch_full` `1.09% -> 0.00%`).
- **Select Mission aimer hardening (`scripts/aim_mission01.py`):**
  - Check red crosshair before cyan and require thin 1-px off-axis drop + viewport span (`700..1320 x 350..760`) on cyan `ON_CARD` so unrelated cyan content on secondary monitors can never falsely trigger `ON_CARD`.
- **Codex review, unit tests, parity, & live soak/verification:**
  - `codex exec -s read-only` audited the full diff: 0 P0, 1 P1 (`s_tri_carry` across GPU->CPU fallback), 5 P2 (`frds` FTZ denormals, non-contiguous `s_tri_carry`, `ppu_resv` slot-reuse race, `SPURS_FORCE_SPUS` vs `maxC=1`, index-span/IO-page validation) — **all 6 fixed and regression-tested**.
  - **14/14 unit test suites pass:** `test_spu_helpers` (76/76), `test_spu_numeric_semantics` (35/35 std + 35/35 DAZ/FTZ), `test_spu_shufb` (200k), `test_spu_simd_paths` (27/27 std + 27/27 DAZ/FTZ), `test_spu_simd_extra` (`cntb` + `cflts`/`csflt`/`cuflt` + `frds`/`fesd` IEEE denormals under DAZ/FTZ), `test_spu_rejoin_depth` (1M), `test_spu_taskset_wake` (95/95), `test_spu_ovl` (4/4), `test_spurs_mt` (7/7 incl. `SPURS_BOOST_MULTI_SPUS=4`), `test_fp_decompiler` (46/46), `test_rsx_cmd` (5/5), `test_rsx_coalesce` (8/8).
  - **Byte-for-byte parity verified:** `9ff4bd23 + patches/0001..0041 == ps3recomp/` (**0 diffs**; `ps3recomp/` HEAD untouched at `9ff4bd23`).
  - **Live verification on final binary & soaks:**
    - Workshop soak (`run-20261201-182552-garage.log`): Assembly live 3D weapon equip/remove + Paint live repaint (grey/orange -> tan/white via `d3d12_backend_label_sync`, 0 black pixels) at **59.94–60.46 FPS**, 0 stalls, audio `187.5 blocks/s`, `silent 0.0%`, `0 dropped`.
    - Shop + Extra + 45–75s active Order Mission 01 combat soak (`run-20261201-183722-combat.log`): Buy Parts 3D hologram preview (`59.94 FPS`), Extra menu (`59.88 FPS`), and sustained Order Mission 01 combat (Scan Mode, tanks, boosting, 3 airborne missile drones, stagger HUD alert, explosions) locked at **29.87–30.07 FPS**, `0` stalls, `0 dropped` audio.
    - Final `run_modes_verify.sh` (`run-20261201-192333-modes.log`): AC Test Arena **20.55–23.81 FPS** (`2,112–2,530` draws, +41% vs baseline `16.7 FPS`) → clean Quit → World Menu → Order Mission 01 combat **29.91–30.01 FPS**; `0` stalls/timeouts/halts.
    - Final `run_2mission_cycle.sh` (`run-20261201-193748-cycle2.log`): 2 full consecutive Start → Combat (**29.90–31.75 FPS**, firing/explosions/boosting) → Retire → Mission Report (**59.94 FPS**) → World Menu (**59.94 FPS**) → Restart cycles; `0` stalls/timeouts/halts, audio `187.5 blocks/s`, `silent 0.0%`, `0 dropped`.
- **Next targets:** (1) Push AC Test Arena (`2,500+` draws) the final stretch from `23.5 -> 30 FPS` (`w0` EdgeGeometry micro-hotspots / D3D12 prepass SRV caching); (2) test explicit `cellSaveDataAutoSave2` round-trip (Paint save + Assembly exit) and deeper Story/Order missions; (3) Soulbrandt-style end-user recomp tooling (repo stays local-only until then; never push to `ps3recomp`; X360 ReXGlue remains pinned for after PS3 consistency).

## Update 2026-12-01 23:35 (Gemini 4 Neon): Fixed level/building/helicopter occlusion-culling flicker (Patch 0042)

Diagnosed and fixed the 8-frame periodic building/tower/helicopter popping in Order Mission 01 cutscenes and live combat while keeping real GPU occlusion culling (`RSX_ZPASS=1`) and locked 30 FPS intact:

- **Root cause (`ppu_recomp_022.cpp` `0x00A6F888` / `0x00A70BF4`, `spu_0001_at_01A20380`):**
  - Every ~8 frames (staggered per object), Dantelion2 allocates a report slot, emits `CLEAR_REPORT_VALUE(ZPASS)` -> `SET_ZPASS_PIXEL_COUNT_ENABLE(1)` -> bounding-box draw -> `GET_REPORT(ZPASS, idx)` -> `SET_ZPASS_PIXEL_COUNT_ENABLE(0)` -> RSX command label `0x52` (`off=0x520`) release via `NV406E_SEMAPHORE_RELEASE` (`0x006C`) with a monotonically increasing fence value.
  - The PPU visibility pass polls `label[0x52] >= query->fence` and then calls `cellGcmGetReport(1, idx)`. Because `ps3recomp` batches draws until `render_frame()` while publishing `0x006C`/`0x1D70`/`0x1D74` label writes immediately during FIFO drain, the PPU saw `label[0x52] >= fence` before `render_frame()` + `ResolveQueryData` + `zq_finish()` ran, read stale `0` counts, and culled visible buildings/towers/helicopters for 1 frame every 8 frames (while the player AC is never occlusion-culled and stayed stable).
  - Baseline consecutive-frame capture (`RSX_ZPASS=1`, `RSX_ZPASS_DEFER=1` and `=0`) reproduced the steel transmission tower disappearing on `f04` and `f12` (exact 8-frame period, `1,563–2,160` spike px per 64x64 tile) and a second mesh disappearing on `f02`/`f10` (`1,309` px); `RSX_ZPASS=0` confirmed 0% popping.
- **Fix (`patches/0042-rsx-zpass-ordered-label-deferral.patch`):**
  - `rsx_commands.h` / `rsx_commands.c` / `cellGcmSys.c`: Added `g_rsx_label_defer_hook(sem_off, val)` gating `NV4097_BACK_END_WRITE_SEMAPHORE_RELEASE` (`0x1D70`, after byte-0<->2 swap and `g_rsx_backend_label_hook`), `NV4097_TEXTURE_READ_SEMAPHORE_RELEASE` (`0x1D74`), and `NV406E_SEMAPHORE_RELEASE` (`0x006C`); added `g_rsx_zq_poll_hook(fifo_mode)` (`0=active, 1=idle/long-park, 2=blocked-on-NV406E-acquire`) polled from `cellGcm_rsx_process_fifo()` and `GCM_JUMP_PARK_WAIT_MS`; upgraded `cellGcm_report_store()` / `cellGcmGetReport()` / `cellGcmGetReportDataLocation()` (and the non-hook `NV4097_GET_REPORT` fallback) to atomic release/acquire stores/loads with `timestamp` written before the release store.
  - `rsx_d3d12_backend.c`: Added live knob `RSX_ZPASS_LABEL_SYNC=1` (default `1`), a dedicated monotonic `ID3D12Fence* s_zq_fence` + `s_zq_fence_ev` signaled directly after `ExecuteCommandLists` whenever `s_zq_n > 0` (independent of `s_d3d.fence_values[fi]` / `wait_for_gpu()`), strict FIFO label deferral queues (`ZQ_LBL_MAX=1024`, preserving exact cross-label causal ordering and intermediate values without coalescing), verified completion/abort helpers (`zq_fence_poll`, `zq_fence_wait`, `zq_drain_pending`, `zq_abort_pending` handling `UINT64_MAX` device loss without publishing bogus labels), immediate non-presented submit on `fifo_mode == 2` (`GCM_SEMA_ACQUIRE=1`) and 150 ms idle deadlock fallback on `fifo_mode == 1`, and complete hook/state/resource reset (`zq_reset_state()`) across `rsx_d3d12_backend_init()` and `rsx_d3d12_backend_shutdown()` (never publishing unsubmitted `s_zq_lbl_cur` on shutdown).
- **Codex review, unit tests, parity, & live end-to-end verification:**
  - `codex exec -s read-only` audited the incremental Patch 0042 diff (0 P0, 3 P1, 3 P2): stale `s_d3d.fence_values[fi]` fence after `wait_for_gpu()`, `GCM_SEMA_ACQUIRE=1` deadlock behind deferred release, cross-label coalescing reordering, `UINT64_MAX`/unchecked wait completion semantics, non-atomic fallback report writer, and shutdown publishing unsubmitted labels / retaining stale ZPASS globals — **all 6 fixed and regression-tested**.
  - **12/12 unit test suites pass:** new `test_zpass_label_defer` (11/11: `0x1D70` byte-swap & hook order, `0x1D74`, strict FIFO `A=1 -> B=1 -> A=2`, dedicated fence isolation, `fifo_mode=2` acquire unblock, `UINT64_MAX` abort, overflow drain, 200k-iter MT atomic report ordering), `test_rsx_transform_constants` (8/8), `test_fp_decompiler` (46/46), `test_spu_helpers` (76/76), `test_spu_numeric_semantics` (35/35 std + 35/35 DAZ/FTZ), `test_spu_simd_paths` (27/27 std + 27/27 DAZ/FTZ), `test_spu_shufb` (200k), `test_spu_rejoin_depth` (1M), `test_spu_taskset_wake` (95/95), `test_rap2rifkey.py` (3/3).
  - **Byte-for-byte parity verified:** `9ff4bd23 + patches/0001..0042 == ps3recomp/` (**0 diffs**, `ps3recomp/` HEAD untouched at `9ff4bd23`).
  - **Live verification on final hardened binary:**
    - Consecutive-frame zero-flicker captures: Order Mission 01 refinery panorama (24 frames, 0 pops), AC-dangling helicopter cutscene (`zpass_final`, 16 frames, `29.93–30.14 FPS`, steel transmission tower & buildings 100% solid across all frames), static-camera live combat (24 frames, `max_64tile = 21..37` px outside moving Recon Scan wave, `29.88–30.24 FPS`), and 3,112-draw AC Test Arena (24 frames, `max_64tile = 26..37` px outside Recon Scan wave).
    - `run_modes_verify.sh` (`run-20261201-232034-modes.log`, `work/shots/modes-20261201-232034/`): Workshop **29.97 FPS** (`392` draws) → AC Test Arena **22.55–25.84 FPS** (`1,924–2,530` draws) → Quit → World Menu → Order Mission 01 cutscene **30.00 FPS** (`814` draws) + live combat **29.91–30.10 FPS** (`1,092` draws); audio `187.5 blocks/s`, `silent 0.0%`, `0 dropped`; `0` stalls/timeouts/halts.
    - `run_2mission_cycle.sh` (`run-20261201-232610-cycle2.log`, `work/shots/cycle2-20261201-232610/`): 2 consecutive Order Mission 01 Start → Cutscene (**29.94 FPS**) → Combat (**29.82–30.13 FPS**, `1,063–1,147` draws) → Retire → Mission Report → World Menu (**59.88 FPS**) → Restart cycles; audio `187.5 blocks/s`, `silent 0.0%`, `0 dropped`; `0` stalls/timeouts/halts.
- **Next targets:** (1) Push 2,500–3,100-draw AC Test Arena (`22.5–25.8 FPS`) to 30 FPS (`w0` EdgeGeometry micro-hotspots / prepass SRV caching); (2) explicit `cellSaveDataAutoSave2` save/reload round-trip + broader Story/Order missions; (3) Soulbrandt-style end-user recomp tooling (repo remains strictly local-only until ready; never push to `ps3recomp`; X360 ReXGlue remains pinned for after PS3 consistency).

## Update 2026-12-02 04:50 (Gemini 4 Neon): Fixed streetlamp light bleed, eliminated 1–2s shader/pipeline hangs, and added in-window Main Menu + F1 Overlay (Patch 0043 + `port/` UI)

Delivered all three overnight sprint targets cleanly, verified live across Story Mission 01, Order Mission 01, Workshop/Coloring, and the interactive UI, audited by `codex exec -s read-only`, unit-tested, and parity-checked:

- **Fixed streetlamp volumetric light bleed through buildings (`patches/0043-rsx-c2d-sync-parallel-prebake-and-vp-fetch-mask.patch`, `rsx_d3d12_backend.c`):**
  - **Root cause:** ACV downsamples its 24-bit depth buffer into half/quarter-res `A8R8G8B8` `OffRT` targets (e.g. `0x01BF0000` `640x360`, `0x01D20000` `320x180`) using the PS3 `rsx_d2c` encoding (`A=Z[23:16], R=Z[15:8], G=Z[7:0]`), then rebinds the same RSX VRAM offset as a hardware `ZetaRT` depth target for half-res streetlamp volumetric light-shaft draws (`dr->depth & 1u`). Without synchronizing the GPU `OffRT` writes into the aliased `ZetaRT`, streetlamp light volumes tested against stale/empty depth and bled straight through solid building facades.
  - **Fix (`RSX_COLOR_TO_DEPTH=1` live knob, default `1`):** Added `color_write_gen` on `OffRT` and `c2d_synced_gen` on `ZetaRT` with monotonic `s_c2d_seq`, plus a lazy fullscreen-triangle `s_c2d` pass (`SV_Depth` bit-exact inverse of `rsx_d2c` with POINT/CLAMP sampler and sub-rect `uv_step`). Tracks all GPU color writes/clears/blits and depth clears/writes (only advancing `c2d_synced_gen` on draws with `(dr->depth & 3u) == 3u`), picks the newest qualifying `A8R8G8B8` `OffRT` alias (breaking ties by exact dimensions), syncs into `ZetaRT` before depth-tested draws, restores root signature / `vf_buf` / topology / OM bindings, and cleans up on `RSX_SCALE` resize and shutdown.
  - **Verification:** Side-by-side Story Mission 01 capture (`RSX_COLOR_TO_DEPTH=0` vs `1`) proved complete elimination of diagonal streetlamp light beams bleeding through building facades (`~0.2–0.4 ms/frame` overhead).
- **Eliminated intermittent 1–2 second mid-combat hangs (`patches/0043-rsx-c2d-sync-parallel-prebake-and-vp-fetch-mask.patch`, `rsx_d3d12_backend.c` + `rsx_vp_decompiler.c`):**
  - **Three root causes isolated via `RF_SLOW_MS` sub-phase & `[RF-GAP]` instrumentation:**
    1. Serial single-threaded `D3DCompile` on disk-cache miss during `draw-prepass` (`~1.2 s` for 36 cold FPs).
    2. Lazy single-threaded Vulkan `vkCreateGraphicsPipelines` inside `DrawIndexedInstanced` (`libvkd3d 2.1` returns `E_NOTIMPL` on `CreatePipelineLibrary` and defers `VkPipeline` compilation to first draw: `431 ms` in `vp-pass` tail for 60 new PSOs).
    3. `251 KB` DXBC vertex shader explosion in `rsx_vp_decompiler.c` (`compact_inputs == 2` fetch mode unconditionally unrolled `16` calls to `vf_fetch`, each with a `4×` unrolled 6-way format decoder = 64 inlined copies, causing a **`910 ms` `D3DCompile` + `846 ms` `vkCreateGraphicsPipelines` = `1.76 s` hang** on a single mid-combat vertex shader!).
  - **Fixes:**
    - `PSJ_COMPILE_PARALLEL=1` (default `1`): thread-safe `shader_compile_cached_ex` (PID+TID temp file, render-thread-refreshed `s_keep_hlsl`) deferring cold HLSL `D3DCompile` onto all `PSO_THREADS` workers (8 threads).
    - `PS3_VKD3D_PREBAKE=1` (default `1`, Linux/vkd3d): per-worker dummy 4×4 RT/DSV + unsubmitted `ID3D12GraphicsCommandList` issuing a dummy `DrawInstanced(3, 1, 0, 0)` matching `(nrt, rtfmt, topo_mask, zro_mask)` inside `psj_take()` to pre-compile `libvkd3d` `VkPipeline`s in parallel across all 8 threads.
    - `rsx_vp_decompiler.c`: tracked exact `used_inputs` bitmask directly across VEC (incl. `ARL`), SCA (`src2`), and flow-control (`BRA`/`CAL`) blocks; emitted `vf_fetch` calls ONLY for read attributes; replaced `[unroll]` 4-component loop with `[loop] for (uint c = 0u; c < n; c++)` and explicit `.x/.y/.z/.w` writes; simplified `vf_be32` from 5 loads to 2 aligned loads.
  - **Measured impact:**
    - Largest cold fetch `vs_5_0_*.dxbc` shrank **6× (`251 KB -> 42 KB`)**; 15 cold VS compiled in `0.76 s` total (~50 ms avg vs `910 ms` for 1 VS before).
    - Cold Story Mission 01 first-frame load dropped **`2,297 ms -> 545 ms`**; `vp-pass` `tail [Draw*]` dropped **`431 ms -> 2.4–3.8 ms`** (**115× faster**); cold mid-combat single-PSO hit dropped **`1,830 ms -> 153–175 ms`** (**10× faster**, 0 hangs `>= 500 ms` even on 100% cold cache!).
    - Warm-cache Story Mission 01 combat soak (155 s): **`0` slow frames `>= 200 ms`** (`15` mid-combat new PSOs compiled in `20 ms` total!).
    - Order Mission 01 verified locked **`30.00 FPS`** (`0` mid-mission slow frames `>= 200 ms`, `21` mid-mission PSOs in `30 ms`).
- **Built native in-window Main Menu + `F1` In-Game Overlay (`port/acv_config.{h,cpp}`, `port/acv_overlay_d3d12.{h,c}`, `port/acv_menu.{h,cpp}`, `port/acv_font.h`, `port/stubs.cpp`, `port/CMakeLists.txt`):**
  - Uses `ps3recomp`'s existing weak hooks (`ps3_title_options_init` / `ps3_title_prework`) and public `rsx_d3d12_set_overlay` API with a self-contained batched D3D12 2D renderer (RGBA8 SDR + FP16 HDR, original 8×16 bitmap font, ~60 Hz pre-boot pacing, lock-free `visible_fast` fast path during gameplay, zero runtime overhead when hidden).
  - **Pre-Boot Main Menu:** `SAVE PROFILES` (Default `gamedata/savedata` preserved untouched + isolated `gamedata/profiles/<name>/` New/Clone/Delete with strict validation, symlink refusal, rollback-on-error cloning, and atomic `O_EXCL`/`O_NOFOLLOW` `gamedata/acv_launcher.ini` persistence), `SERVER & ONLINE ID` (Offline vs Custom Server exporting `PSNR_SERVER` + `PS3_NET_ONLINE` + `PS3_NP_ONLINE_ID`, applied before `ppu_sysprx_register()` with automatic re-exec if toggled in pre-boot menu), and `VIDEO & AUDIO` (`RSX_SCALE`, Borderless, `AUDIO_LAG_BLOCKS`, `SPURS_BOOST_MULTI_SPUS`, `Skip Boot Menu`). Auto-skips on `PAD_FILE` / `ACV_SKIP_MENU=1` / `ACV_AUTOPAD=1`.
  - **`F1` In-Game Overlay:** Shows active profile/pilot/server, live Borderless / Scale / Audio Lag / Skip Menu toggles, Resume (`F1`/`Esc`), Return to Main Menu (re-exec restoring canonical `ACV_DEFAULT_SAVEDATA_ROOT` + `ACV_SKIP_MENU=0`), and Quit.
  - Also invokes `s_overlay.release(s_overlay.user)` on `rsx_d3d12_backend_shutdown()` for clean teardown.
- **Codex audit, unit tests, & 0-diff parity:**
  - `codex exec -s read-only` audited the entire delta (`rsx_d3d12_backend.c`, `rsx_vp_decompiler.c`, and all `port/` files): **0 P0**, 2 P1 (overlay fence timeout/Signal handling; network mode applied before `ppu_sysprx_register()`), 6 P2 (exclusive unique temp INI save; strict clone rollback; C2D newest-gen source priority; C2D `(dr->depth & 3u) == 3u`; render-thread `s_keep_hlsl` refresh; `s_overlay.release` on backend shutdown) — **all 8 fixed and re-verified live**.
  - Unit tests pass with `-Wall -Wextra -Werror`: `ut_acv_config` (validation, symlink refusal, clone rollback, exclusive atomic INI save, restart env preservation, skip precedence), `ut_rsx_c2d_vp` (24-bit `rsx_d2c`<->`c2d` roundtrip + `rsx_vp_decompile_fetch` `used_inputs` across VEC/`ARL`/SCA/flow-control), and `scripts/test_rap2rifkey.py` (3/3).
  - Byte-for-byte parity verified via `scripts/apply_patches.sh`: `9ff4bd23 + patches/0001..0043 == ps3recomp/` (**0 diffs**; `ps3recomp/` HEAD untouched at `9ff4bd23`).
- **Next targets:** (1) Push high-draw night city / AC Test scenes (`15–25.8 FPS`) closer to locked 30 FPS (`w0` EdgeGeometry + D3D12 SRV prepass); (2) test real `psnr` / RPCN community server connectivity via the new Server menu; (3) Soulbrandt-style end-user recomp tooling (repo stays strictly local-only until ready; never push to `ps3recomp`; X360 ReXGlue remains pinned).

## Update 2026-12-02 07:45 (Gemini 4 Neon): Dense-scene RSX & SPU MFC/atomic optimization (Patch 0044)

Profiled Story Mission 01 night-city combat (`2,850+` draws, `~15.7 FPS` baseline) with live `perf record -e cpu-clock:u -F 999`, `SPURS_PROF=1`, and `RF_SLOW_MS` sub-phase timing, then eliminated the measured RSX `render_frame()` and `SPU_0001` runtime bottlenecks in `patches/0044-rsx-srv-window-cache-state-dedup-and-spu-mfc-fastpath.patch`:

- **Measured Story Mission 01 baseline bottlenecks:**
  - `RSX render_frame()` (`33–41 ms` spikes, `18.7 ms/f` avg): `draw-prepass` `srv` (`9.1–14.9 ms/f`, draw-index-keyed `s_srv_memo` thrashing whenever frustum culling shifted draw indices) + `vp-pass` `tail` (`13.8–17.7 ms/f`, NVIDIA/vkd3d flushing redundant per-draw PSO/viewport/scissor/root-descriptor bindings across `~2,900` draws).
  - `SPU_0001` (Dantelion2 single-threaded GCM command dispatcher, pegged at `96.4%` of 1 core): `38.2%` host runtime overhead across `mfc_fast_xfer`, `spu_wrch`, `spu_atomic_lean`, `ppu_resv_line_break`, `spu_coh_reserve`, `spu_overlay_note_get`, `mfc_ea_range_committed`, `mfc_repeat_check`, and `spu_llar_nap_check`.
- **RSX optimizations (`libs/video/rsx_d3d12_backend.c`):**
  - **Content-addressed SRV Window Cache (`RSX_SRV_WIN_CACHE=1`, default `1`):** Partitioned `DRAW_SRV_BASE`'s `16,384` descriptor windows into `8,192` persistent content-addressed windows (`SRV_WIN_HT_SIZE=16384`, zero-padding `SrvWinKey`) + `8,192` per-frame scratch/overflow windows (`draw_count <= 8192` guarantees scratch can never overflow; huge frames / disabled knob cleanly fall back to 1:1 layout and reset the cache). Mid-frame `s_res_gen` bumps clear only the hash table (preserving earlier draws' assigned windows in the current frame); rare `vp-pass` unreadable-depth / bound-RT snapshot overrides detach to a draw-private scratch window via `srv_win_detach_scratch()` before overwriting. Reset on `RSX_SCALE` resize and shutdown.
  - **`vp-pass` State-Change Deduplication (`RSX_STATE_DEDUP=1`, default `1`):** Hoisted `vp_cb`/`vp_fpcb` GPU virtual addresses and skipped redundant `SetPipelineState`, `RSSetViewports`, `RSSetScissorRects`, `SetGraphicsRootDescriptorTable(1 & 3)`, `SetGraphicsRootConstantBufferView(0 & 2)`, and `SetGraphicsRoot32BitConstant(5)`, with full state invalidation after `aa_run_rt()` and `c2d_sync_if_needed()` and viewport/scissor tracking across RT switches.
  - **64-bit `OffRT` Bloom Mask (`s_off_rt_bloom`):** Conservative superset updated on `off_rt_get()` and rebuilt on `off_rt_drop_rewritten()`, `rsx_scale_apply()`, and shutdown, fast-rejecting non-RT texture lookups in `off_rt_find()`, `off_rt_find_exact()`, and `off_rt_find_for_tex()`.
- **SPU/PPU runtime fast paths (`runtime/spu/spu_dma.h`, `spu_channels.c`, `spu_coherency.c`, `runtime/ppu/ppu_loader.cpp`):**
  - `spu_dma.h` / `spu_channels.c`: `SPU_LS_INLINE mfc_ea_range_committed`, inline `mfc_note_get()` data-DMA fast-skip gate (using exported `g_spu_ovl_ea_min/max`, `g_spu_ovl_has_sig_any`, `g_spu_ovl_dump_on`), split `mfc_repeat_check()` fast path + `MFC_NOINLINE` match path, and byte-granularity `SPU_LS_INLINE mfc_span_coh_reserved()` (single-line fast path, multi-line bitmask scan, both standard and `PS3_GAME_SPLIT` builds, wraparound-safe).
  - `spu_coherency.c`: Thread-local 1-entry `t_coh_ctx`/`t_coh_slot` cache in `spu_coh_reserve()` (acquire-verified against `s_coh_ctxs[slot] == ctx`, invalidated in `spu_coh_unregister()` and `spu_coh_forget_range()`).
  - `spu_channels.c` / `ppu_loader.cpp`: Early-fail in `spu_atomic_lean()` when `!ctx->resv_valid || ctx->resv_ea != ea` before taking PPU/SPU stripe locks; moved `SPU_ATOMIC_WATCH` to `spu_mfc_atomic` and cached `SPU_PUTLLC_*` knobs in `spu_atom_diag_load()`; used `spu_coh_notify_write_except(ea, ctx)`; removed unused cross-core `g_spu_putllc_count++` RFO contention from `spu_atomic_lean()`; lazy-snapshotted `n_line` in `spu_llar_nap_check()` (eliminating 128-byte `memcpy` on every active working `GETLLAR`); changed `resv_unlock()` from `_InterlockedExchange` to `__atomic_store_n(..., __ATOMIC_RELEASE)` and 64-byte aligned `g_resv_locks[]` to eliminate false sharing.
- **Measured A/B benchmarks & visual verification:**
  - **Story Mission 01 night city (`2,850+` draws):** `render_frame` avg **`18.7 -> 10.3 ms/f` (-45%)**, `prepass` `0.121s -> 0.031s` (-74%), `srv` **`0.108s -> 0.021s` (-81%, 5.1× faster)**, `vp-pass` **`17.3–21.1 ms -> 4.5–5.6 ms` (-74%)**, `tail` **`13.8–17.7 ms -> 2.4–2.8 ms` (-83%)**, RSX thread NVIDIA driver CPU halved (`28.4% -> 14.4%`), zero steady-state frames `>= 20 ms`; `SPU_0001` eliminated `spu_overlay_note_get` / `mfc_ea_range_committed` / `mfc_repeat_check` / `spu_llar_nap_check` and cut `spu_atomic_lean` `-39%` (`5.78% -> 3.51%`); Story 01 combat FPS improved **`15.74 -> 17.37–17.62 avg` (`min 10.77 -> 14.31`, `+33%` floor; `max 17.87 -> 20.70`)** with spotless visuals (zero missing textures, zero streetlamp bleed).
  - **AC Test Arena (`2,325` draws):** **`25.2–26.3 FPS`** (`render_frame` `8.2 ms/f`, `srv` `0.5 ms/f`, `vp-pass` `2.6 ms`, zero steady-state frames `>= 20 ms`).
  - **Order Mission 01 (`1,462` draws):** Locked **`29.88–30.03 FPS`** (`render_frame` `7.2 ms/f`, `srv` `0.5 ms/f`, zero combat slow frames `>= 20 ms`, crisp visuals).
- **Codex audit, unit tests, & 0-diff parity:**
  - `codex exec -s read-only` audited the full Patch 0044 diff and surrounding paths: **0 P0 / 0 P1 / 0 P2 findings** (also verified 99,328 span-mask cases and exact 264-byte zero-padding `SrvWinKey` layout).
  - Unit tests pass (`-Wall -Wextra -Werror`): `ut_patch0044` (`mfc_span_coh_reserved`, `off_rt_bloom`, `SrvWinCache` mid-frame gen invalidation & scratch detach) + `scripts/test_rap2rifkey.py` (3/3).
  - Byte-for-byte parity verified via `scripts/apply_patches.sh`: `9ff4bd23 + patches/0001..0044 == ps3recomp/` (**0 diffs**; `ps3recomp/` HEAD untouched at `9ff4bd23`).
- **Next targets:** (1) Remaining Story 01 night-city bottleneck is now ~85% lifted guest code + Dekker `ppu_resv_line_break` on single-threaded `SPU_0001` (`95.9%` core — further gains require `spu_0001` lifted codegen / native-block hooks or PPU-side reservation tracking); (2) test real `psnr`/RPCN server connectivity via the in-window Server menu; (3) Soulbrandt-style end-user recomp tooling (repo stays strictly local-only until ready; never push to `ps3recomp`; X360 ReXGlue remains pinned).

## Update 2026-12-02 21:50 (Gemini 4 Neon): Native `SPU_0001` + `EdgeGeometry` SSE Hooks (Locked 30 FPS AC Test / +20% Story 01), `psnr` Online Verification, & End-User Setup Pipeline

Delivered full game-specific SPU & EdgeGeometry acceleration in `port/` (**zero edits to `ps3recomp/`**, keeping `9ff4bd23 + patches/0001..0044` untouched), fixed & verified the `psnr` Custom Server online path, and built a Soulbrandt-style zero-game-asset end-user setup manifest & CLI:

- **Native `SPU_0001` & Edge zlib hooks (`port/acv_spu_hooks.c`, `scripts/relift_fmod_master.sh`):**
  - Re-lifted `spu_0000_at_01A06C00.elf` (Edge zlib 1.2.3) with `--native-hook 0x8768=spu_hook_inflate_ls`.
  - Re-lifted `spu_0001_at_01A20380.elf` (Dantelion2 HighGraphics GCM ring dispatcher) with `--regions`, 4 jump-table `--bi-switch` tables (`0x5548=0x554C:43`, `0x9230=0x9234:16`, `0x11958=0x1195C:4`, `0x12500=0x12504:4`), 4 `--native-hook`s (`0xA580=spu_hook_put_wait`, `0xA6F0=acv_hook_get_wait`, `0x12F90=acv_hook_jq_push`, `0x131E0=acv_hook_jq_trysync`), and 2 `--native-block`s (`0x5420-0x5524=acv_hook_ring_fetch`, `0x56E8-0x56F8=acv_hook_ring_post`).
  - `acv_hook_ring_fetch` + `acv_ring_loop` executes **14 simple ring commands (`7..19, 21` = 90.5% of ACV's `625k cmds/sec`)** natively with redundant 128B block GET skipping and deferred tag-9 state PUTs (`ACV_RING_PUT_EVERY=16`), dropping `acv_ring_loop` to `0.23%` CPU; `acv_hook_jq_trysync`/`acv_hook_jq_push` perform read-only atomic EAGAIN peek + pause/yield backoff so `SPU_0001`'s `0xB6C0..0xB718` spin stops firing modifying `PUTLLC`s that broke the 4 `EdgeGeometry` workers' reservations (`ppu_resv_line_break` + `spu_coh_notify_write_except`).
  - Self-checked live against lifted execution: `ACV_NATIVE_POST=2` (`8,388,608` compared, `0` mismatches) and `ACV_NATIVE_LOOP=2` (`524,288` compared, `0` mismatches, `0` skipped).
- **Native SSE4.1 `EdgeGeometry` hooks + `-mprefer-vector-width=128` (`port/acv_edge_hooks.c`, `port/CMakeLists.txt`, `scripts/build_spu_jobs.py`):**
  - Added `native_hooks` support to `scripts/build_spu_jobs.py` and wired `jq_edgegeom_a`/`jq_edgegeom_b` (`+0x0B60` = `edgeGeomNormalizeUniformTable`, `+0x45E0` = `edgeGeomTransformVertexesForCull`) to 4-wide SoA SSE4.1 hooks (`acv_hook_edge_norm_{a,b}`, `acv_hook_edge_xform_{a,b}`) with thread-local knob caches (`ACV_EDGE_NORM`, `ACV_EDGE_XFORM`), NaN-free finite masking on padding elements, FMA `VP * L` matrix product, Edge `/|w|` sign convention + 7-bit frustum clip flags, and full in-place near-zero `W` preflight fallback.
  - Added `-mprefer-vector-width=128` to `SPU_SOURCES` (eliminating `%ymm` unaligned 32B->16B store-forwarding stalls in `edgeGeomSkinVertexes` `0x0FC80`/`0x3C400`, dropping `%ymm` insns `117 -> 6`).
  - Self-checked live against lifted execution: `ACV_EDGE_NORM=2` (`32,768` batches across all 4 SPUs, `0` mismatches) and `ACV_EDGE_XFORM=2` (`16,384` batches, `0` mismatches).
  - Gated `acv_spu_hooks.c` / `acv_edge_hooks.c` cleanly in `port/CMakeLists.txt` so `PORT_ENABLE_SPU=OFF` still compiles cleanly.
- **Measured live performance & visual/audio verification:**
  - **AC Test Arena (`3,017` draws, 1280×720):** Baseline `22.88 FPS` -> Stage 1 `24.12` -> Stage 2a `27.12` -> **Final verified `29.82–29.92 FPS`** (`+30.8%`, locked at the 30 FPS cap; `edge_norm` `-69%`, `edge_xform` `-74%`; audio `187.5 blocks/s`, `0.0%` silent, `0` dropped).
  - **Story Mission 01 Night City (`2,850+` draws):** **`21.00 FPS` avg (`19–23` FPS, steady `21–23`)**, up from `17.4` avg / `14.3` min in Patch 0044 (`+20%` avg, `+33%` min floor), spotless direct GPU framebuffer rendering (`0.0%` audio silence, `0` dropped).
  - **Order Mission 01 Combat:** Locked **`30.00 FPS`** (`16/16` s at `30` FPS), crisp direct GPU framebuffer rendering, `0.0%` audio silence, `0` dropped.
- **Network / `psnr` online fix & loopback verification (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Fixed default `custom_server_port` from `3658` (P2P UDP) to `36100` (`psnr` default), preserved `--psnr` / `PSNR_SERVER` / `PS3_NET_ONLINE` overrides in `config_init()` (previously clobbered back to Offline), cleared runtime `online_without_psnr` on explicit menu server selection, and left `PS3_NP_ONLINE_ID` unset in Offline default mode so `sys_ss_get_open_psid` stays zero.
  - Verified live against a Python loopback TCP server (`127.0.0.1:36171`, `PS3_NP_ONLINE_ID=RavenTest`): `cellNetCtl` reported `IPObtained` + `NAT Type 2`, `sceNp` reported `ONLINE` / `"RavenTest"`, and `sceNpMatching2CreateContext` connected over TCP and transmitted a valid 37-byte `psnr` `HELLO` packet (`NPWR03050_00`, `RavenTest`) with graceful offline fallback when the probe closed.
- **Soulbrandt-style end-user setup pipeline (`scripts/spu_table.json`, `scripts/acv_setup.py`, `scripts/test_acv_setup.py`, `docs/setup-guide.md`):**
  - Created zero-game-asset manifest `scripts/spu_table.json` (hashes/sizes/FNVs/hook specs for 5 inputs, 24 SPU ELFs, 2 raw jobs, 18 streamed overlays) and `scripts/acv_setup.py` (`--check`, `--verify-spu`, `--dry-run`, `--run`, `--json`) + user guide `docs/setup-guide.md`. Verified `--check --verify-spu` reports `READY` (`24/24` images, `2/2` jobs, `18/18` overlays).
- **Codex audit & unit tests:**
  - `codex exec -s read-only` audited the full diff: **0 P0, 0 P1, 6 P2** (in-place near-zero `W` preflight fallback, `online_without_psnr` clear on Offline switch, removal of 16B `sig16` from `spu_table.json`, `PORT_ENABLE_SPU=OFF` CMake gating, `--run` gated on `overall_ok`, thread-local `acv_edge_hooks.c` knob caches) — **all 6 fixed and regression-tested**.
  - All unit tests pass (`-Wall -Wextra -Werror`): `port/tests/test_acv_hooks.c`, `port/tests/test_acv_config.cpp`, `scripts/test_acv_setup.py` (`7/7`), `scripts/test_rap2rifkey.py` (`3/3`). `ps3recomp/` untouched (`9ff4bd23 + patches/0001..0044`).
- **Next targets:** (1) Push Story Mission 01 night city (`21.0 FPS`) to locked 30 FPS by hooking `edgeGeomSkinVertexes` (`0x0FC80`/`0x3C400`, `13.4%` of 6-core CPU) and `edgeGeomDecompressIndexes` (`0x0C5D0`/`0x38D50`, `5.0%`); (2) full live multiplayer test against a running `psnr` server instance; (3) Windows/cross-platform setup testing in `acv_setup.py` (repo stays strictly local-only; never push to `ps3recomp`; X360 ReXGlue remains pinned).

## Update 2026-12-03 01:05 (Gemini 4 Neon): Fixed Choppy/Fast BGM (`01D7AA00`), Added Keyboard + Mouse Controls & Mouse-Look, Verified Save Round-Trip, & Locked Story Mission 01 Night City at 30 FPS

Focused strictly on **Basic Launcher + Vanilla Game** (zero edits to `ps3recomp/`, preserving `9ff4bd23 + patches/0001..0044` byte-for-byte; future mod research deferred separately):

- **Fixed choppy and ~3–4× too-fast music (`run.sh`, `port/acv_config.cpp`):**
  - **Root cause:** `AUDIO_WAV` PCM cross-correlation against the raw `bgm.fsb` MP3 track decoded by `ffmpeg` proved that `SPURS_ROUND_NOTIFY_SKIP=40459180,01D7A980` omitted `01D7AA00` (FMOD's SPU->PPU MP3 stream-decode completion flag). Every time the FMOD SPURS task parked at `187.5 Hz`, SPURS round-notify synthetically woke the PPU MP3 stream feeder early, feeding ~3–4× too many MP3 frames and corrupting/chopping the stream buffer.
  - **Fix:** Added `01D7AA00` to `SPURS_ROUND_NOTIFY_SKIP` (`40459180,01D7A980,01D7AA00`) in both `run.sh` (`${SPURS_ROUND_NOTIFY_SKIP-...}`) and `port/acv_config.cpp` (only when unset, preserving explicit `SPURS_ROUND_NOTIFY_SKIP=""` overrides).
  - **Verification:** Default-env `AUDIO_WAV` capture (with `SPURS_ROUND_NOTIFY_SKIP` unset) verified **10 s continuous `NCC = +1.000000`**, exact **`1.000000×` playback speed (`0` samples drift over 9.000 s)**, `0` silent blocks, `187.5 blocks/s`, `0` dropped frames/s.
- **Implemented workable Keyboard + Mouse controls & right-stick mouse-look (`port/acv_input.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/CMakeLists.txt`, `port/tests/test_acv_input.cpp`):**
  - **Bindings (`acv::kDefaultPadKeys`):** ACV Type-A KB+M layout (`WASD` move, `LAlt` walk, mouse-look right stick + `I/J/K/L` fallback, `LMB`/`RMB` R2/L2 weapons, `Q`/`E`/`Mouse3-5` L1/R1 shoulders, `Space`/`Enter` Cross/Jump, `LShift`/`F` Square/Boost, `C`/`Backspace` Circle/Overed-Cancel, `R`/`1` Triangle/Scan-Weapon, `LCtrl`/`X` L3, `V`/`G` R3, `P`/`F4` Start, `Tab` Select, arrows D-pad) with zero collisions against `F1` (overlay), `F2` (mouse-look capture toggle), or `Esc` (release capture / back).
  - **Mouse-look & input state machine (`acv::InputController`):** Hooks `g_pad_title_hook` (`cellPad_host_stick`) and window messages (`kMsgRsxMouseMotion`, mouse buttons/wheel, `WM_KILLFOCUS`, `SIZE_MINIMIZED`) with ACV deadzone compensation (`0.22`), sub-linear gamma curve (`0.72`), configurable sensitivity (`25..300%`) & Invert Y, click-to-capture / `F2` toggle / `Esc` release, explicit neutral `(128,128)` clear on the first idle sample so flicks stop cleanly, mouse-button forwarding preserved even when mouse-look is disabled, automatic capture release + `cellPad_set_host_hold(1)` when the launcher/overlay is open, full `PS3_NO_USER_INPUT` / `PAD_FILE` / `keys_out` safety, and `ACV_LAUNCHER_PAD_KEYS=1` provenance so re-exec restarts never misclassify the preset as a user override.
  - **Launcher UI (`port/acv_menu.cpp`):** Added `CONTROLS (KB+M)` pre-boot tab (full key reference + live KB+M / Mouse-Look / Sensitivity / Invert-Y toggles persisted in `gamedata/acv_launcher.ini`) and quick KB+M / Mouse-Look / Sensitivity / Invert-Y rows in the `F1` in-game overlay.
  - **CMake portability (`port/CMakeLists.txt`):** Scoped SDL2 include directories directly onto `acv_input.cpp` (with `<SDL.h>` / `<SDL2/SDL.h>` `__has_include` detection) without changing compile flags on the 77 lifted PPU translation units.
- **Verified real `cellSaveDataAutoSave2` / `AutoLoad2` round-trip:**
  - Cloned `gamedata/savedata/` to scratch (original untouched), booted to Workshop -> Paint -> exit triggering `cellSaveDataAutoSave2`, confirmed all 4 files written (`GPROG.DAT` sha256 updated `c2c53170 -> f817578a`, `ICON0.PNG`, `PARAM.SFO`, `PIC1.PNG`), then rebooted and confirmed `cellSaveDataAutoLoad2` cleanly reloaded the updated save back into World Menu (60 FPS) and Workshop.
- **Locked dense Story Mission 01 Night City at 30 FPS (`port/acv_edge_hooks.c`, `scripts/build_spu_jobs.py`, `scripts/spu_table.json`):**
  - Added 3 new SSE4.1/FMA Sony EdgeGeometry hooks on `jq_edgegeom_a`/`jq_edgegeom_b` (bringing total to 5 EdgeGeometry hooks):
    1. **`acv_hook_edge_skin_{a,b}` (`0x0FC60`/`0x3C3E0`, `+0x8060`, was 23.7% of all 4 EdgeGeometry SPUs):** All 6 skinning flavors (1-bone & 4-bone; `NO_SCALING`, `UNIFORM_SCALING`, `NON_UNIFORM_SCALING` cofactor) and all 4 matrix formats (`0..3`), fused per-vertex loop supporting aliased `[eg+0x60]`/`[eg+0x64]`, pre-packed Edge diagonal matrices (`3 FMAs/vec`), `freePtr` update, and shared `eg_normalize_table_raw` (also fixed a pre-existing FTZ underflow bug in `eg_normalize_table_raw` by grouping `(safe_d2 * inv) * inv`).
    2. **`acv_hook_edge_cull_{a,b}` (`0x0C5C0`/`0x38D40`, `+0x49C0`, was 10.0%):** Runs `edge_xform_core` directly into an L1-resident host-endian `EgScreenVtx[2048]` cache (zero bswaps in the triangle cull loop), supporting `cullingMode = 0..3`, exact `indexesFlavor` sign flip, `sampleFlavor` scale, and saturated `eg_cflts_sat` subpixel culling, updating `numIndexes` and `freePtr`.
    3. **`acv_hook_edge_decomp_v_{a,b}` (`0x0EF88`/`0x3B708`, `+0x7388`, covers `0x0EFA8` + `0x0E368` + eliminated unlifted `0xF290` `spu_restart_dispatch` churn):** ACV `0xFE` compressed 16-bit XYZ + packed N-bit bone indices + 1/2/3-byte quantized skin weights; shadow verification uses raw SPU interpretation (`spu_interp_run_until` with `image_id = -1`) to avoid unlifted switch-table `spu_restart_dispatch` `longjmp`s.
  - Hardened all 5 hooks with exact `fmaf` fallback for non-FMA builds (`-DACV_ENABLE_FMA=OFF`) and cold-path Cell SPU `spu_fm`/`spu_fma`/`spu_fms`/`spu_frsqest`/`spu_fi` handling for SPU extended-exponent (`exp == 255`) lanes and finite-input overflow.
  - **Live triple shadow verification on final post-Codex binary (`ACV_EDGE_SKIN=2 ACV_EDGE_CULL=2 ACV_EDGE_DECOMP=2 ACV_EDGE_EVERY=256`):** **`0` mismatches across all 3 hooks** (`4,096+` checks each across all 4 SPUs; `edge_skin` `max_rel_err=1.71e-4`, `edge_cull` byte-exact `memcmp == 0`, `edge_decomp_v` vs raw SPU interpreter).
- **Final verified multi-mode benchmarks & soaks (all muted, `0` dropped audio frames/s, spotless direct GPU captures):**
  - **Story Mission 01 Night City (`2,850+` draws):** `21.00 FPS` -> **`29.53–29.75 FPS` avg (`min=28, max=30`, steady-state locked `30.00 FPS` for 11–12 consecutive seconds!)**, `+41%` FPS, `0.0%` audio silence, combat `AUDIO_WAV` `0/2812` silent blocks, `peak=0.4217`.
  - **AC Test Arena (`3,017` draws):** Locked **`30.00 FPS`** (`21/21` s at `30`, `min=30, max=30`).
  - **Order Mission 01 / 02 2-Cycle Combat -> Retire -> World Menu -> Restart Soak:** Cycle 1 locked **`30.00 FPS`** (`12/12` s) -> clean Retire -> World Menu `60 FPS` -> Cycle 2 locked **`30.00 FPS`** (`12/12` s), both GPU captures crisp.
  - **Online / `psnr` Loopback Probe:** PASS (`tcp_conns=1`, 37-byte `NPWR03050_00` / `RavenTest` handshake, 60 FPS World Menu).
  - **Default-env BGM PCM & `PAD_KEYS` smoke:** `10 s NCC = +1.000000`, `1.000000×` speed (`0` drift), `0` `PAD_KEYS` warnings.
- **Codex audit, unit tests, & 0-diff parity:**
  - `codex exec -s read-only` audited all 12 changed/added files: **0 P0, 5 P1, 3 P2** (mouse-stop neutral reset, mouse buttons when mouse-look off, `ACV_LAUNCHER_PAD_KEYS` restart provenance, non-FMA exact `fmaf`, SPU `exp == 255`/overflow handling, preserving explicit empty `SPURS_ROUND_NOTIFY_SKIP=""`/`PAD_KEYS=""`, SDL2 include propagation to `acv_input.cpp`, and DAZ/FTZ + boundary/alias/start_idx unit tests) — **all 8 fixed, regression-tested, and re-verified live**.
  - All unit tests pass with `-Wall -Wextra -Werror`: `test_acv_hooks.c` (both `-mfma` and `-mno-fma` builds, incl. real hardware MXCSR `0x8040` DAZ/FTZ tests), `test_acv_config.cpp`, `test_acv_input.cpp`, `scripts/test_acv_setup.py` (`7/7`), `scripts/test_rap2rifkey.py` (`3/3`), and `scripts/acv_setup.py --check --verify-spu` (`READY`).
  - Byte-for-byte `ps3recomp/` parity verified: `9ff4bd23 + patches/0001..0044 == ps3recomp/` (**0 diffs**; `ps3recomp/` HEAD untouched at `9ff4bd23`).
- **Next targets:** (1) Human playtest of KB+M + mouse-look feel in Garage/Story/Order missions once back at desktop; (2) full live multiplayer session against a running `psnr` server; (3) Windows/cross-platform verification of `acv_setup.py` and `port/acv_input.cpp`; (4) future community/QoL mod exploration (deferred out of vanilla scope).

## Update 2026-12-03 10:10 (Gemini 4 Neon): Eliminated Projectile-Hit Combat Frame Drops (Patch 0045) & Built `GPROG.DAT` Save Editor / Multiplayer-Ready Profile Cloner (`scripts/acv_save_edit.py`)

Resolved the severe combat/projectile-hit frame drop reported during Order Mission 01 playtesting and built a verified zero-dependency `GPROG.DAT` save editor & isolated multiplayer-prep CLI:

- **Eliminated projectile-hit / particle-surge 150 ms combat stalls (`patches/0045-rsx-zpass-scoped-label-deferral-and-spu-poll-backoff.patch`):**
  - **Root cause:** Patch 0042's `d3d12_label_defer()` deferred **all** RSX label releases (`0x1D70`, `0x1D74`, `0x006C`) behind pending `NV4097_GET_REPORT(ZPASS)` occlusion queries. Under combat hit / explosion particle bursts, EdgeGeometry's SPU job-sync label (`0x810` via `0x1D70`) and output ring-buffer consumer tail pointers (`0x860..0x890` via `0x1D74` `NV4097_TEXTURE_READ_SEMAPHORE_RELEASE`) got trapped behind ZPASS fence `0x520` (`0x006C`), forcing all 4 SPUs to spin-wait at ~98% CPU while the RSX FIFO jump-parked (`117 ms` parks) waiting for SPU output — creating cyclic ~150 ms deadlocks (`324` `200k polls` warnings in Order 01; `279` stalls / `24–28 FPS` in Night City) until `d3d12_zq_poll(1)` timed out.
  - **Fix (3 files in `ps3recomp/`):**
    1. `libs/video/rsx_commands.c`: Stopped deferring `0x1D74` (`NV4097_TEXTURE_READ_SEMAPHORE_RELEASE`), which is a front-end texture/vertex consumption fence for EdgeGeometry ring tail pointers, never a back-end ROP/ZPASS fence.
    2. `libs/video/rsx_d3d12_backend.c`: Made `RSX_ZPASS_LABEL_SYNC=1` (default) ZPASS-scoped (`0`=off, `1`=auto-learn ZPASS labels released via `0x1D70`/`0x006C` immediately after `NV4097_GET_REPORT(ZPASS)` with zero intervening draws, tracked in 256-bit `s_zq_lbl_seen[4]` plus `s_zq_lbl_nonstd_seen` for nonstandard offsets so FIFO ordering is never lost; `2`=legacy defer-all; full reset in `zq_reset_state()`). In ACV, `[ZPASS-LBL]` learns and defers **only `off=0x520`**, preserving 100% flicker-free occlusion culling while letting `0x810` and `0xFF0` publish immediately.
    3. `runtime/spu/spu_dma.h`: Added `50 us` `nanosleep` backoff every 64 polls once `n >= 512` on `0x2000xxxx` RSX label polls (`#ifndef _WIN32`, retaining `SwitchToThread()` for `n < 512` and Windows) so polling SPUs yield host CPU cleanly.
  - **Measured live results:**
    - **Order Mission 01 combat (`m2500_mission4000.msb`):** **44/44 s locked at `30.00 FPS`** (`min=30, max=30`), `dma200k` stalls **`324 -> 0`**, `rf_slow=0`, `[gcm-park]` **`117 ms -> 0.0–0.4 ms` (`max 77 us`)**, SPU load `~98% -> ~26%`, `[ZPASS-LBL]` defers only `off=0x520`.
    - **Night City (`m0050_mission4001.msb`, `VP=81k+`):** **48 s locked at `30.00 FPS`** (`min=29, max=31`, 46/48 s exact `30`, up from `24–28 FPS`), `dma200k` stalls **`279 -> 0`**, `[gcm-park]` `117 ms -> 38–49 ms` (`-62%`).
    - **AC Test Arena 3D (post-Codex rebuilt binary):** Locked **`30.00 FPS`**, `dma200k=0`, crisp direct GPU framebuffer capture with zero occlusion popping.
- **Reverse-engineered `GPROG.DAT` & built save data editor / MP-ready profile CLI (`scripts/acv_save_edit.py`, `scripts/test_acv_save_edit.py`, `docs/setup-guide.md`):**
  - **Verified binary layout (`0x38510` = `230,672` B, big-endian, no inner checksum; verified against `EBOOT.elf` `func_00400378` / `func_00442C6C` @ `0x01D134A0`, `param/*.bin`, and live Shop/Assembly `AutoSave2` diffs):**
    - `0x01710` Missions (`160 × 0x28` B), `0x03410` Emblems (`u32 count <= 2048`), `0x05414` Workshop themes/props (`c1 <= 32`, `c2 <= 2048`), `0x07500` `WORG` tuned weapons (`ver 0x9000`, `count <= 999`, stride `0x58`), `0x1D04C` Greeting (UTF-16BE), `0x1D170` Equipped AC (`12 × u16`), `0x27728` Pilot Name (UTF-16BE), `0x27768` Money (`u32 Au`), `0x27770` Playtime (`f32` s), `0x27778` Garage Inventory (`u32 count <= 1500`; entries @ `0x27780` stride `0x10`: `u8 gprog_cat, u8 flags [0x80=seen|0x40=owned], u16 part_id, u32 0, u64 uid`; `u32 cap @ 0x2D54C = 800`), `0x38398` Offline Team EXP/Level block (closed-form formula matches `offlineexp2teamlv.bin` 100% for Lv `1..121`; reads table for `122..999`; Lv `50` = `35,200 EXP` unlocks all 338 shop parts), `0x38508` packed timestamp.
    - **Exact category & double-shoulder Arm mapping (`EBOOT.elf @ 0x01D134A0`):** `offlineshoplineup.bin` / `acvparts.bin` categories `11` (Overed), `12` (Shoulder), `13` (Recon) map to `GPROG.DAT` categories `12`, `14`, `9` (`0..6` and `10` unchanged); the 9 double-shoulder Arms (`shop_cat=2, pid % 10 == 5, pid < 5000`) map to `5000 + (pid - 5)` (`5110..5520`); the 5 playable Overed Weapons (`110, 310, 610, 810, 1010`) are parsed dynamically from user's `acvparts.bin` (`cat 11`, `pid % 10 == 0 and pid < 9000`). Zero game assets or names stored in repo.
  - **CLI features:** `inspect [--json]`, `verify`, `edit (--out | --in-place)` with atomic `.bak.<ts>` backups (`os.link` / `O_EXCL` race-free), and `clone-profile --name <name> --mp-ready` (stages & validates into temp sibling with rollback-safe swap, symlink refusal, and source/target overlap rejection; keeps `gamedata/savedata/` completely untouched).
  - **Live end-to-end verification in `ACVRecomp`:**
    - GPU screenshots visually confirmed `Team Level 50`, all 8 mission areas + crowned cleared missions on the Select Mission satellite map, `99,999,999 Au` + custom Pilot Name in Workshop, owned parts populated in Assembly, and live 3D AC Test after `AutoSave2` -> `AutoLoad2` reload.
    - Live Assembly equip + `AutoSave2` test on the 343-part `--mp-ready` save confirmed ACV genuinely re-serialized `GPROG.DAT` (`sha256` updated) and preserved **all `343/343` parts across all 11 GPROG categories** (`338` shop + `5` Overed Weapons, `0` dropped, `0` added, `verify` exit `0`).
    - Verified user's real `gamedata/savedata/BLUS30516GAMEDAT0C8/GPROG.DAT` SHA-256 untouched throughout.
- **Codex audit, full test suite, & 0-diff parity:**
  - `codex exec -s read-only` audited Patch `0045` + `scripts/acv_save_edit.py` + `scripts/test_acv_save_edit.py`: **0 P0, 1 P1, 5 P2** (rollback-safe `clone-profile --force` staging & overlap/symlink rejection; `s_zq_lbl_nonstd_seen` in `rsx_d3d12_backend.c`; atomic non-overwriting `atomic_write_backup()`; `_parse_param_rows()` bounds checks; strict UTF-16BE surrogate rejection; finite non-negative playtime validation & top-level `OSError` handling) — **all 6 fixed, regression-tested, rebuilt, and re-verified live**.
  - All unit tests pass (`-Wall -Wextra -Werror`): `scripts/test_acv_save_edit.py` (`10/10`, incl. `test_codex_audit_regressions`), `scripts/test_acv_setup.py` (`7/7`), `scripts/test_rap2rifkey.py` (`3/3`), `scripts/acv_setup.py --check --verify-spu` (`READY`, `patches=45`), `port/tests/test_acv_hooks.c` (`-mfma` & `-mno-fma`), `port/tests/test_acv_config.cpp`, `port/tests/test_acv_input.cpp`.
  - Byte-for-byte parity verified via `scripts/apply_patches.sh`: `9ff4bd23 + patches/0001..0045 == ps3recomp/` (**0 diffs**; `ps3recomp/` HEAD untouched at `9ff4bd23`).
- **Next targets:** (1) Human playtest of combat hit stability + KB+M controls + `--mp-ready` cloned profile; (2) full live multiplayer session against a running `psnr` server; (3) Windows/cross-platform verification of `acv_setup.py` and `port/acv_input.cpp`. (Repo remains strictly local-only; never push; X360 ReXGlue remains pinned.)

## Update 2026-12-03 11:50 (Gemini 4 Neon): 7-Biome Campaign Compatibility Soak, Overed Weapon Verification, & `CellSpursJobChain` Load-Hang Fix (Patch 0046 + `jc_01A21F00`)

Used the new `--mp-ready` save profile (isolated in scratch; `gamedata/savedata/` untouched) to verify Overed Weapons in Assembly/AC Test and soak diverse Story & Order campaign biomes across the map, uncovering and fixing a deep-campaign `CellSpursJobChain` infinite `NOW LOADING` hang:

- **Overed Weapons verified live (`--mp-ready` save):**
  - Visually verified all 5 playable Ultimate Weapons (`Grind Blade`, `Mass Blade`, `Huge Cannon`, `Multiple Pulse`, `Huge Missile`) in Workshop -> Assembly's `ULTIMATE WEAPON` slot (slot 3 right of `R ARM UNIT`) and mounted in full 3D on the AC, plus live AC Test Arena sortie (`20/20 s` exact `30.00 FPS`, `dma200k=0`, Recon deployment verified).
- **Fixed deep-campaign `CellSpursJobChain` infinite `NOW LOADING` hang (`patches/0046-spurs-jobchain-sdk-jobs-and-clean-shutdown.patch`, `scripts/build_spu_jobs.py`, `scripts/spu_table.json`, `scripts/acv_setup.py`, `scripts/test_acv_setup.py`):**
  - **Root cause:** Loading Desert Canyon (`m2100_mission4031`) hung indefinitely on `NOW LOADING` (`EventFlagWait BLOCKED` on `0x42C03680`, mask `0x0020`). Its `CellSpursJobChain` (`0x42C03400`) queued two raw EBOOT binaries (`0x01A21F00` `JOBCRT Ver13` `13,920` B and Sony SDK's built-in `cellSpursJobSetEventFlag` at `0x01A44D80`, `2,192` B, `fp=0xF84E88CD8759A4CC`). Both missed dispatch (`[spurs-job] dispatch MISS`); furthermore, Sony's built-in `cellSpursJobSetEventFlag` and `cellSpursJobShutdown` (`0x01A45680`, `912` B, `fp=0xD3A6F3259D493223`) read Sony's SPURS kernel resident area at `LS 0x080..0x200` (colliding with `spurs_job.c`'s `LS 0` binary base) and must wake host `EventFlagSync`/`s_jobchains` condvars. Separately, `cellSpursShutdownJobChain` cleared `running = 0` while `jg_wait()` kept sleeping up to 20 s, leaking zombie `jc_thread` walkers across mission transitions and killing healthy idle service chains after 20 s.
  - **Fix:**
    1. `patches/0046-spurs-jobchain-sdk-jobs-and-clean-shutdown.patch` (`libs/spurs/cellSpurs.c`): Added HLE handling in `jc_run_one_job()` for Sony SDK built-in `cellSpursJobSetEventFlag` (`fp=0xF84E88CD8759A4CC`, `size=2192`, bounds-checked + `ef_sync_get` validated) and `cellSpursJobShutdown` (`fp=0xD3A6F3259D493223`, `size=912`, bounds-checked); replaced `jg_wait()`'s 20 s busy-sleep with a mutex+condvar (`s_jg_lock`/`s_jg_cv`) wait woken immediately on `JobGuardNotify` and `ShutdownJobChain`; added monotonic slot generation (`gen`), full `JG_LOCK()` synchronization across all `s_jobchains[]` accesses, drain-before-reuse in `jc_register()`, slot+guard cleanup on shut-down `JoinJobChain()`, and `jc_signal_done()` ordering strictly before clearing `running = 0`.
    2. `scripts/build_spu_jobs.py`, `scripts/spu_table.json`, `scripts/acv_setup.py`, `scripts/test_acv_setup.py`: Added validated `_jc_jobs` extraction (`foff >= 0`, `sz > 0`, 16B aligned, `<= 256 KiB`, in-bounds) for raw JobChain worker `jc_01A21F00` (`ea=0x01A21F00`, `size=13920`, `base=0x0`, `fp=0x255C47805001274E`, `sha256=289bfa78...`), lifted & registered via `spu_workload_register_img`. Zero game bytes added to repo.
- **7-Biome Campaign Compatibility Matrix (ALL visually verified via direct GPU PNGs; `dma200k=0`, `EventFlagWait BLOCKED=0`, `dispatch MISS=0`):**
  1. **Order 01 — Abandoned Facility (`m2500_mission4000`):** Locked **`30.00 FPS`** (`44/44 s`).
  2. **Order 02 / Story 01 — Night City (`m0050_mission4001`):** Locked **`30.00 FPS`** (`46/48 s`, `VP=81k+`).
  3. **Story 06 — Underground Highway Tunnel (`m0600` / `m0500_ch06`):** Locked **`30.00 FPS`** steady, clean Retire.
  4. **Story 09 — Coastal Sector (`m0900`):** **`29.87–29.93 FPS`** (`14/15 s` at `30`), crisp flaming debris/fans, clean Retire.
  5. **Desert Canyon (`m2100_mission4031` / `m2100_env`):** **`29.93–30.00 FPS`** (`38/39 s` standalone, **`14/14 s` exact `30`** back-to-back after `m0900`, and **`13/14 s` at `30` / 30+ continuous seconds locked `30`** post-audit; `jc_01A21F00` `rc=0`, `8/8` `SDK cellSpursJobSetEventFlag` + `ShutdownJobChain`/`JoinJobChain` cycles clean).
  6. **Alpine Snow Mountains (`m2300`):** Locked **`30.00 FPS`** (`14/14 s`), crisp snowy pass/armored trucks, clean Retire.
  7. **Urban Waterway (`m2200`):** Locked **`30.00 FPS`** (`15/15 s`), crisp bridge/signs/waterway, clean Retire.
- **Codex audit, full test suite, & 0-diff parity:**
  - `codex exec -s read-only` audited Patch `0046` + `build_spu_jobs.py` + `spu_table.json` + `acv_setup.py`: **0 P0, 1 P1, 5 P2** (unlocked `s_jobchains[slot].shutdown` read race in `jc_execute()`, `jc_signal_done()` ordering after `running=0`, missing slot `gen` validation across waits + unlocked `jc_start()` metadata read, descriptor/wraparound bounds checks in `jc_run_one_job()`, `ef_sync_get` mapping validation before `cellSpursEventFlagSet`, and `_jc_jobs` slice bounds/alignment validation in `build_spu_jobs.py`) — **all 6 fixed, rebuilt (0 new warnings), verified byte-for-byte parity, and re-verified live on `m2100`**.
  - All unit tests pass (`-Wall -Wextra -Werror`): `test_acv_save_edit.py` (`10/10`), `test_acv_setup.py` (`7/7`), `test_rap2rifkey.py` (`3/3`), `acv_setup.py --check --verify-spu` (`READY`, `images=24/24 jobs=2/2 overlays=18/18 jc_jobs=1/1`, `patches=46`), `test_acv_hooks.c` (`-mfma` & `-mno-fma`), `test_acv_config.cpp`, `test_acv_input.cpp`.
  - Byte-for-byte parity verified: `9ff4bd23 + patches/0001..0046 == ps3recomp/` (**0 diffs**; `ps3recomp/` HEAD untouched at `9ff4bd23`). Real `gamedata/savedata/` untouched (`GPROG.DAT` sha256 unchanged).
- **Next targets:** (1) Human playtest of combat hit stability + KB+M controls + `--mp-ready` cloned profile; (2) full live multiplayer session against a running `psnr` server; (3) Windows/cross-platform verification of `acv_setup.py` and `port/acv_input.cpp`. (Repo remains strictly local-only; never push; X360 ReXGlue remains pinned.)

## Update 2026-12-03 18:25 (Gemini 4 Neon): Live 2-Player Online 1v1 PvP & Leaderboards Fix (Patch 0047), 100% `JOBCRT` SPU Coverage (28/28), Live Overed Weapon Firing, & Launcher P2P Port

Completed end-to-end live online multiplayer & Leaderboard bring-up against a full local `psnr` TCP+UDP server, lifted all remaining `JOBCRT Ver13` SPU binaries in `EBOOT.elf` to 100% (28/28) coverage, verified live Overed Weapon activation/firing and 3 additional biomes (10 biomes total), and added a configurable `P2P UDP Port` in the launcher UI:

- **Live 2-Player Online 1v1 PvP & Leaderboard/Voice Fixes (`patches/0047-np-score-empty-ranking-online-and-voice-queues.patch`, `port/CMakeLists.txt`, `port/tests/test_np_online_patch47.c`):**
  - **Root-caused & fixed TWO upstream `ps3recomp` `sceNpScore.c` bugs:**
    1. *Infinite `Leaderboards` hang:* `on_ranking()` returned `0` on empty/end-of-board replies, causing ACV's `got += ret; while (got < 100)` pagination loop to spam ~4,800 `PSNR_GET_RANKING` packets forever on any board with `< 100` entries. Returning `SCE_NP_COMMUNITY_SERVER_ERROR_GAME_RANKING_NOT_FOUND` (`0x8002A412`) when `filled == 0` fixed both empty and partially populated Leaderboards immediately.
    2. *`Points: 0` on all Leaderboard rows:* `put_rank()` wrote `scoreValue` at `0x68` (`104`) and shifted `serialRank`/`rank`/`highestRank` 4 bytes early because `SceNpOnlineName` is **52 bytes** (`48 + term + pad[3]`). Fixed exact PS3 SDK `SceNpScoreRankData` (128 B) offsets (`pcId=0x58`, `serialRank=0x5C`, `rank=0x60`, `highestRank=0x64`, `hasGameData=0x68`, `scoreValue=0x70`, `recordDate=0x78`), added full pre-validation of advertised payload lengths (`SCE_NP_COMMUNITY_ERROR_BAD_RESPONSE` `0x8002A10B`), timestamp overflow clamping, and complete guest buffer-size/32-bit-wrap/capacity validation before setting `T_PENDING`.
  - **Resolved all remaining online/score/matching2/voice/DRM NIDs (0 unresolved NIDs across full 2P PvP + Leaderboards + Voice + DLC):**
    - `sceNpScore.c`: Added `sceNpScoreGetRankingByNpIdPcId[Async]` (verified 44-byte `0x2C` `SceNpScoreNpIdPcId` stride; explicit rejection of unsupported nonzero `pcId`), `sceNpScoreCensorComment` (3-arg) & `sceNpScoreCensorCommentAsync` (4-arg with `prio`, bounded NUL-terminated comment check, busy-transaction protection), and official `0x8002A1xx`/`0x8002A4xx` SDK error codes.
    - `sceNpMatching2.{h,c}`: Added 1-arg `sceNpMatching2GetMemoryInfo`, `sceNpMatching2ClearEventData`, `sceNpMatching2GrantRoomOwner` (synchronous `SERVER_NOT_AVAILABLE`), full `LOCK()` lifecycle synchronization (`Init`/`Term` clearing `s_ctx` + `s_events`, post-term `NOT_INITIALIZED`), and official `0x800223xx` SDK error codes.
    - `sceNp.{h,c}`: Added `sceNpManagerGetAvatarUrl` (zeroes 128-byte guest `SceNpAvatarUrl`) and `sceNpDrmIsAvailable`.
    - `cellVoice.{h,c}`: Added `cellVoiceCreateNotifyEventQueue` (real LV2 event queue via `sys_event_queue_create_direct` with monotonic `'VO'` key namespace `0x8000564F...`), `cellVoiceSetNotifyEventQueue` (validating keys against `sys_event_find_queue_by_key`, preserving FIFO `(key, source)` entries), `cellVoiceRemoveNotifyEventQueue`, full mutex synchronization across lifecycle/port/queue APIs, and official `0x803108xx` SDK error codes.
    - `port/CMakeLists.txt`: Added `CONFIGURE_DEPENDS` glob of `${PS3RECOMP_DIR}/libs/*/*.c` to the `ppu_hle_nids.cpp` custom command so HLE export additions always regenerate automatically.
  - **Live Online Verification:**
    - **2-Player 1v1 Free Battle PvP (`RavenHost` P2P `36581` vs `RavenGuest` P2P `36582`):** End-to-end `HELLO` -> `CREATE_ROOM` -> `SEARCH_ROOMS` -> `JOIN_ROOM` -> `MemberJoined` + `Signaling Established` + 5 `SOCK_DGRAM_P2P` virtual ports (`7003, 7013, 6001, 6004, 6003`) -> synchronized Lobby, Briefing, and 3D PvP combat on `m2000.msb` & `m2500.msb` at **`30.00` / `30.07 FPS` simultaneously** (`15/15 s` each), `RECORD_SCORE` for both players, **`0` unresolved NIDs, `0` `SPU-INTERP`, `0` `dispatch MISS`, `0` `dma200k`**.
    - **Leaderboards & Room Lifecycle (`online-edge-182243`):** Empty & populated `Free Leaderboards` render exact ranks/points (`Rank 1: 98,500 ChiefMerc`, `Rank 2 / Personal Rank 2: 42,000 RavenEdge`), stop cleanly on end-of-board (`0x8002A412`), and **`Create Room #1 -> Leave Room -> Create Room #2`** rebinds all 5 P2P sockets & `cellVoice` notify queues (`key=0x8000564F00000001 -> ...0002`) with `0` errors.
- **100% `JOBCRT Ver13` SPU Binary Coverage (`scripts/build_spu_jobs.py`, `scripts/spu_table.json`, `scripts/test_acv_setup.py`):**
  - Audited `work/game/EBOOT.elf` and verified all **28/28** `JOBCRT Ver13` binaries unambiguously against the EBOOT TOC (`1` `jc_jobs` + `27` `jq_*` overlays).
  - Lifted all 17 remaining `jq_01A*` JobQueue overlays (Slot A `0x07C00` + Slot B `(0x3F000 - size) & ~0x7F`) plus the 3 previously single-slot Slot Bs (`jq_01A4B180`, `jq_01A51380`, `jq_01AA9E00`), bringing total lifted SPU units to **89** (`24` ELFs + `2` jobs + `1` `jc_job` + `62` streamed overlays; `63 / 128` overlay slots used; `0` `ps3recomp/` edits).
  - Added fail-fast pre-flight validation in `scripts/build_spu_jobs.py` (bounds, 16 B / 128 B alignment, canonical Slot A/B check, 4-byte aligned in-bounds `entry_off`/`extra_offs`/`native_hooks` before creating any output directories) and rejection unit tests in `scripts/test_acv_setup.py`.
- **Live Overed Weapon Firing & 10-Biome Coverage:**
  - Visually verified live `Grind Blade` Overed Weapon activation (`Hold TRIANGLE` -> purge -> `"Unknown unit has connected."` -> `"System in jeopardy"` chromatic-glitch HUD -> `R2` 6-blade spinning charge) in AC Test Arena at **locked `30.00 FPS` (`24/24 s`)**, `dma200k=0`, `dispatch MISS=0`.
  - Soaked 3 additional campaign biomes: **Mining Area (`m2000_mission4005`)** `30.07 FPS` (`15/15 s`), **Night City Arena Boss (`m0050_arena2702` / `m2700_env`)** `29.64 FPS`, and **Story 00 City Underground (`m0300_env`)** `30.00 FPS` (`14/14 s`, `SPURS_PROF=1` confirming `0` `JOBCRT` interpreter fallbacks, `spu_dump_miss_files=[]`).
- **Launcher `P2P UDP Port` & Strict Port Parser (`port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/tests/test_acv_config.cpp`):**
  - Added `P2P UDP Port` (`p2p_port`, default `3658`, `1024..65535`) to the `Server & Online ID` tab and `acv_launcher.ini`, honoring `PS3_NET_P2P_PORT` overrides and exporting `PS3_NET_P2P_PORT` in online/custom server modes.
  - Added shared `acv::parse_port_strict()` across INI load, env override, and UI modals (rejecting trailing junk, signs, whitespace, and 32-bit overflow).
- **Codex Audit, Full Test Suite, & 0-Diff Parity:**
  - `codex exec -s read-only` audited all changes + Patch `0047`: **0 P0, 1 P1, 10 P2** (ranking buffer bounds/wrap validation, exact 52-byte `SceNpOnlineName` / `SceNpScoreRankData` offsets, explicit nonzero `pcId` rejection, truncated reply `BAD_RESPONSE` & timestamp clamp, 4-arg `CensorCommentAsync` & busy guard, official SDK `0x8002A1xx`/`0x800223xx`/`0x803108xx` error codes, `cellVoice` & `sceNpMatching2` lifecycle mutexes + LV2 key validation + FIFO source tracking, strict `parse_port_strict`, and pre-flight `build_spu_jobs.py` alignment/offset checks) — **all 11 fixed, regression-tested, rebuilt, verified byte-for-byte parity, and re-verified live**.
  - All tests pass: `test_np_online_patch47.c`, upstream `test_np_matching2.c` & `test_score_init.c`, `test_acv_config.cpp` (`-Wall -Wextra -Werror`), `test_acv_input.cpp`, `test_acv_hooks.c` (`-mfma` & `-mno-fma`), `test_acv_save_edit.py` (`10/10`), `test_acv_setup.py` (`8/8`), `test_rap2rifkey.py` (`3/3`), `acv_setup.py --check --verify-spu` (`READY`, `images=24/24 jobs=2/2 overlays=35/35 jc_jobs=1/1`, `patches=47`).
  - Byte-for-byte parity verified: `9ff4bd23 + patches/0001..0047 == ps3recomp/` (**0 diffs**; `ps3recomp/` HEAD untouched at `9ff4bd23`). Real `gamedata/savedata/` SHA-256 verified untouched.
- **Next targets:** (1) Human playtest of KB+M, Overed Weapons, `--mp-ready` profile, and 2P `psnr` PvP/Leaderboards; (2) Windows/cross-platform verification of `acv_setup.py` and `port/acv_input.cpp`; (3) optional future QoL mods (kept out of vanilla scope).

## Update 2026-12-03 19:30 (Gemini 4 Neon): Native In-Window D3D12 `cellOskDialog` Overlay, Full 2P Ranked/Custom PvP Lifecycle, 720p FMV Cinematics, & Final Boss Soak

Completed deep end-to-end verification across online multiplayer lifecycles, Garage customization & saves, `cellSail` FMV playback, and Story 00 / Final Boss chapters, and added a native in-window D3D12 On-Screen Keyboard (`cellOskDialog`) overlay with zero `ps3recomp/` patches:

- **Native In-Window D3D12 `cellOskDialog` Host Overlay (`port/acv_osk_logic.h`, `port/acv_menu.cpp`, `port/CMakeLists.txt`, `port/tests/test_acv_osk.cpp`):**
  - Previously on Linux, `ps3recomp/libs/misc/cellOskDialog.c` auto-accepted initial text with no interactive dialog, preventing Linux players from typing in `Name AC`, `Pilot Name`, `Save AC Data`, etc.
  - Integrated `cellOskDialog_set_host()` directly into the port's D3D12 overlay (`port/acv_menu.cpp`), rendering a centered ACV-styled text input modal (`Enter` confirm, `Backspace` with UTF-16 surrogate-pair awareness, `Del`/`CLEAR` button, `Esc` cancel, sliding tail window for long text, live `N / limit` counter) while consuming all keyboard/mouse input and releasing mouse capture cleanly.
  - Strictly serialized all OSK / `F1` / `Resume` overlay transitions and side effects (`input_set_overlay_visible`, `rsx_d3d12_overlay_repaint`, `cellOskDialog_host_finish`) under a dedicated `osk_lifecycle_mtx -> mtx` lock hierarchy with monotonic `osk.generation` validation (`finish_if_generation`), hit-rect clearing + mode-restricted action dispatch, and a non-null empty buffer on `Clear -> Confirm` (so `cellOskDialog.c` clears `s_text` rather than preserving `init_text`).
  - Auto-disabled when `PS3_NO_USER_INPUT=1`, `PAD_FILE` is set, `ACV_AUTOPAD=1`, or `ACV_OSK_OVERLAY=0` (and `PS3_OSK_TEXT` continues to take precedence). Also added explicit `max_w` clipping on the launcher `P2P UDP Port` hint and `(P2P <port>)` display in the `F1` overlay.
- **Full 2P Online Lifecycle & Custom Match Verification (`pvp-life-182934`, `pvp-rematch-183922`, `pvp-full-185116`):**
  - **Ranked Match Duel (`rid=1000`) -> Mid-Match Guest Disconnect:** Host received `PSNR_MEMBER_LEFT` (`ROOM_EV_MemberLeft` + `SIG_EV_Dead`), displayed `ALL ENEMIES DESTROYED` -> `Versus Result` (`YOU WIN`, `Free Points +25 -> 1525`, `RECORD_SCORE` `rank=1`), exited cleanly via `CIRCLE` -> `"RavenGuest was disconnected from the room."` -> `LEAVE_ROOM` with `0` errors.
  - **Match 2 (`Player Match`, `rid=1001`) via `Custom Match` Room Browser:** Host created Room `1001`; `RavenGuest2` browsed & joined via `Custom Match` (`SearchRoom: 1 of 1 rooms match`) and entered live 3D PvP combat simultaneously at **`30.00` / `30.17 FPS`** (`dma200k=0`, `0` unresolved NIDs across all 3 clients).
- **Workshop Customization, 720p FMV Cinematics, & Story 00 / Final Boss Soak (`garage-fmv-190012`, `story-bosses-190820`, `fmv-a4-191737`, `final-smoke-192659`):**
  - Visually verified **Workshop `Paint`** color change + `Apply settings to your AC? [Yes]` + `AutoSave2` (`GPROG.DAT` `verify` OK), **128-layer Emblem Editor**, **`Name AC`** (`cellOskDialog` -> `VALKYRIE` / `WHITEGLINT`), and **`Extra -> Cinematics -> acv_opening.pam`** (`cellSail` `1280×720 @ 24 fps`, LPCM 6→2 ch, `301` frames decoded, crisp color 720p video frames visually inspected, clean `START` skip).
  - Soaked **Story 00 Opening Invasion (`m0001_env.msb` real-time 3D cutscene, locked `30 FPS`)**, **Story 09 Final Boss Exusia (`m1000_env.msb` giant energy beam + chromatic-glitch HUD, steady `30 FPS`, `dma200k=0`, clean Retire)**, **Story 06 Marine Facility Tunnel (`m0600_env.msb`, `12/12 s` exact `30.00 FPS`)**, **Story 01/02 Urban Highway (`m0100_env.msb`, `29.90 FPS`)**, **Story 05 Underground Service Tunnel (`m0500_env.msb`, `13/13 s` exact `30.00 FPS`)**, and **Basic Movement tutorial with live picture-in-picture `cellSail` `.pam` video inside 3D (`m2000_env.msb`, `13/13 s` exact `30.00 FPS`)**, plus **`Team Menu` (`R1`)** and **`Extra -> Credits`** — bringing live-verified coverage to **14 distinct Story, Order, Boss, Training, & PvP biomes** (`0` unresolved NIDs, `0` `dispatch MISS`, `0` `EventFlagWait BLOCKED`, `0` `dma200k`).
- **Resolution Scaling (`RSX_SCALE=150` / `200`) & Empty-Profile First-Time Boot (`rsx-scale-193025`, `fresh-save-194413`):**
  - Visually and performance-verified launcher resolution scaling at **`150%` (`1920×1080`)** and **`200%` (`2560×1440`)** across World Menu, Workshop 3D AC, and AC Test Arena 3D combat — both hold locked **`30.00 FPS` avg (`13/13 s`)** with `dma200k=0` and spotless HUD/bloom/lighting/shadow alignment.
  - Verified brand-new empty save profile (`+ NEW PROFILE`) first-time flow: `Setup` -> `Emblem` selection -> `Pilot Name` (`cellOskDialog`) -> `Finish` -> Story 00 Prologue burning-city 3D gameplay at exact **`30.00 FPS` (`25/25 s`)** with `0` unresolved NIDs.
- **Codex Audit, Full Test Suite, & 0-Diff Parity:**
  - Two read-only `codex exec` audit rounds on `port/acv_osk_logic.h`, `port/acv_menu.cpp`, `port/CMakeLists.txt`, and `port/tests/test_acv_osk.cpp` caught 5 + 3 findings (all 8 fixed) and converged to **0 P0, 0 P1, 0 P2 issues**.
  - Rebuilt `build/ACVRecomp` (zero warnings), re-verified live (`final-smoke-192659`: `ws=True osk_ok=True 3d=True FPS=30.00 dma200k=0 unres=0`), passed full test suite (`test_acv_osk.cpp`, `test_np_online_patch47.c`, `test_acv_config.cpp`, `test_acv_input.cpp`, `test_acv_hooks.c` fma+nofma, `test_acv_save_edit.py` `10/10`, `test_acv_setup.py` `8/8`, `test_rap2rifkey.py` `3/3`, `acv_setup.py --check --verify-spu` `READY`), verified `scripts/apply_patches.sh` byte-for-byte parity across all 47 patches (`0` diffs; `ps3recomp/` untouched at `9ff4bd23`), refreshed `README.md` / `docs/03-boot-status.md` / `docs/setup-guide.md`, and confirmed real `gamedata/savedata/` SHA-256 unchanged.
- **Next targets:** (1) Human playtest of KB+M, native in-window OSK, Overed Weapons, `--mp-ready` profile, and 2P `psnr` PvP/Leaderboards; (2) Windows/cross-platform verification of `acv_setup.py` and `port/acv_input.cpp`; (3) optional future QoL mods (kept out of vanilla scope).

## Update 2026-12-03 22:05 (Gemini 4 Neon): Proportional SDF Overlay Font, Chase-Reticle + Fixed Direct-Stick Mouse Aim, Tier-1 In-Game Mouse Menus Prototype, & 60 FPS Research

Addressed user playtest feedback on launcher text compression, sluggish/unresponsive mouse camera feel, Tier-1 in-game DRB mouse menu navigation, and 60 FPS mod research — all strictly inside `port/` with **zero `ps3recomp/` edits** and **zero `work/` changes**:

- **Proportional SDF Font Rendering & Button Auto-Fit (`port/acv_font.h`, `port/acv_overlay_d3d12.c`, `port/acv_menu.cpp`):**
  - Replaced the narrow `8×16` 1-bit bitmap font with **Fira Sans Medium** `32×32` 1-bit glyphs (`ACV_FONT_CELL=32`, `ACV_FONT_PAD=4`, `ACV_FONT_INNER=24`, SIL OFL 1.1) plus proportional advance (`g_acv_font_adv16`) and x-offset (`g_acv_font_xoff16`) tables.
  - Added startup O(n) Felzenszwalb-Huttenlocher 2D Euclidean Distance Transform expanding the atlas into a `512×256` `R8_UNORM` signed-distance-field texture (`ACV_UI_SDF_SPREAD=4.0f`, `16×16` solid white block at bottom-right), bilinear filtering (`D3D12_FILTER_MIN_MAG_MIP_LINEAR`), `fwidth(d)` SDF anti-aliasing in `s_ui_ps`, proportional `"..."` ellipsis clipping in `acv_ui_text_clipped()`, button label auto-fit in `DrawCtx::button()`, and HiDPI logical-to-drawable pointer scaling in `overlay_msg`.
- **Mouse Aim Responsiveness Overhaul (`port/acv_input.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/tests/test_acv_input.cpp`, `port/tests/test_acv_config.cpp`):**
  - Root-caused the prior "odd unresponsiveness": sub-frame mouse polling gaps snapped right-stick output back to `128`, duplicate `cellPadGetData(0)` reads exhausted `reads=1` packets mid-frame, and slow strokes fell inside ACV's inner right-stick deadzone (`~34/127.5`).
  - Added two live-switchable modes persisted via `mouse_aim_mode=chase|direct` in `gamedata/acv_launcher.ini` and exposed in both the pre-boot `CONTROLS (KB+M)` tab and the `F1` in-game overlay:
    - **`Chase Reticle` (default):** Persistent virtual-screen turn-target offset `(aim_x_, aim_y_)` (`±260 × ±165` elliptical clamp in `1280×720` space), instant 1:1 mouse response with `1.35×` reversal braking, immediate deadzone clearance (`dz=0.27f`, `chase_full_px=48`, `reads=4`), self-centering catch-up drain (`340/420 vpx/s`), and a subtle ACV-teal hollow reticle + 3 tether dots + amber pip drawn only while captured and offset (`r >= 3 vpx`).
    - **`Direct Stick`:** Fixed leaky velocity integrator (`kDirectDecayTauSec=0.036f`, `kDirectStopCps=14.0f`), instant deadzone lift, and `reads=4`.
- **Tier-1 In-Game Mouse Menus Prototype (`port/acv_ui_mouse.{h,cpp}`, `port/stubs.cpp`, `port/acv_input.*`, `port/acv_menu.cpp`, `port/CMakeLists.txt`, `port/tests/test_acv_ui_mouse.cpp`):**
  - Hooks `CMenuManager::Update` (`0x011C6BC4`), base `CMenuDialog::Update` (`0x00651200`), and all **32/32** `CMenuDlgObj::Update` virtuals across all 71 widget subclasses (`ACV_CMENUDLGOBJ_UPDATES`) with full PPC64 + VMX (`vr[0..19]`, `fpscr`) volatile register save/restore, red-zone-safe synthetic stack frame (`-0x140`), re-entrancy guard, and menu-thread affinity.
  - Evaluates live `CanFocus` (`vt[+0x40]`), `GetRect` (`vt[+0x3C]`), dialog affine + `CMessageBoxDialog` (`vt=0x01B1C8C0`) translation, Z-order arbitration (modal override `[mgr+0x22C]` > popup stack `[mgr+0x1C]` > top scene dialog), 180 ms wall-clock inactivity debounce (zero flicker across 30 Hz/60 Hz & `RSX_SCALE=200`), `SetFocus` (`vt[+0x30]`) only on pointer move/click, click-confirm focus locking, `MenuPulseQueue` (`Cross`/`Circle`/`Up`/`Down`) flushed cleanly on menu/dialog exit, HiDPI logical viewport sizing, `RSX_ASPECT` presentation mapping, automatic cursor ↔ mouse-look handoff, `mouse_menus=1|0` live toggle, and optional `ACV_UI_MOUSE_DEBUG=1` hitbox outline.
  - Live-verified accurate `1280×720` hit rects and zero flicker across Sign-In Yes/No, Offline Info/Features, DLC/Save OK popups, World Menu (`id=15100..15123`), System `CMenuListCtrl`, Extra submenu, and clean `inactive` handoff on non-menu screens.
- **60 FPS Research (Research Only — Not Implemented):**
  - Recorded community RPCS3/Xenia findings + `BLUS30516` v01.03 binary analysis (`DLDefaultFlipController_Ps3Gcm::SetFlipMode` `func_0117AE68`, `DLFrameSkipFlipController_Ps3Gcm::SetFlipMode` `func_011AC518`, 6 `1/30` vs 61 `1/60` float literals, integer frame-counted timer & netcode desync caveats).
- **Codex Audit & Full Verification:**
  - `codex exec -s read-only` audited the full diff + new files: **0 P0, 0 P1, 4 P2** (pulse cleanup on menu/dialog closure, click-confirm focus locking against queued wheel/hover drift, HiDPI logical-vs-drawable coordinate mismatch, and `RSX_ASPECT` presentation mapping) — all 4 fixed plus regression-tested, along with VMX/red-zone register save, thread/re-entrancy guards, wall-clock debounce, and full 32-virtual widget coverage.
  - Built `ACVRecomp` with **0 warnings / 0 errors**; all C/C++ tests (`test_acv_ui_mouse`, `test_acv_input`, `test_acv_config`, `test_acv_osk`, `test_acv_hooks`, `test_np_online_patch47`) and Python tests (`21/21`) + `acv_setup.py --check --verify-spu` (`READY`) pass; `ps3recomp/` untouched at `9ff4bd23`; real `gamedata/savedata/BLUS30516GAMEDAT0C8/GPROG.DAT` SHA-256 unchanged.
- **Next targets:** (1) Human playtest of SDF typography, Chase Reticle vs Direct Stick feel, and Tier-1 in-game mouse menus (including Workshop / Pause Menu feedback for Tier-1.5 row-level `CMenuListCtrl` hover); (2) Windows/cross-platform verification; (3) post-vanilla optional offline 60 FPS / QoL mods. (Repo remains strictly local-only; never push; X360 ReXGlue remains pinned.)

## Update 2026-12-03 23:55 (Gemini 4 Neon): Supersampled 8-Bit SDF Font, World/Workshop/Pause Mouse Menu Fix, Targeting-Reticle-Coupled Chase Aim, & Dynamic KB+M↔PlayStation In-Game Glyphs

Resolved all playtest findings from commit `b2da3db` strictly inside `port/` with **zero `ps3recomp/` edits** and **zero `work/` changes**:

- **Supersampled 8-Bit SDF Overlay Font (`port/acv_font.h`, `port/acv_overlay_d3d12.c`):**
  - Replaced the 1-bit runtime-EDT glyph tables with an `8×`-supersampled (`256×256` -> exact Felzenszwalb-Huttenlocher 2D EDT -> downsampled `32×32` `uint8_t`, spread `±6.0` texels, edge at `128`) Fira Sans Medium SDF atlas (`g_acv_font_sdf[95][1024]`), removing startup EDT overhead and snapping glyph draw origins to integer pixels (`floorf`) with tuned `fwidth(d)` anti-aliasing (`clamp(fwidth(d)*0.65, 0.014, 0.24)`). Live launcher capture verified crisp, artifact-free text at every size.
- **World Menu, Workshop, Shop, & In-Game Pause Menu Mouse Activation (`port/acv_ui_mouse.{h,cpp}`):**
  - **Root Causes Fixed:**
    1. `CMenuManager::Update` (`0x011C6BC4`) and scene `CMenuDialog::Update` run on alternating PPU threads (`tid=1` vs `tid=2`), so the prior single-thread `menu_tid` rejection silently dropped World Menu, Workshop, and Pause Menu dialogs (causing clicks to capture into Chase Reticle). Replaced with lock-safe atomic timestamps (`last_widget_us`, `last_modal_us`), per-thread `t_sweep` tracking, and global single-owner dialog arbitration (`owner_dlg`, `owner_last_us`, `owner_is_modal`) with post-`SetFocus` ownership revalidation.
    2. `CMenuDialog::Update` (`0x00651200`) has 140 direct call sites bypassing `ps3_indirect_call`; installed all **112/112** `CMenuDialog::Update` virtuals alongside all **32/32** `CMenuDlgObj::Update` virtuals.
    3. Removed the incorrect `0x01B1D418` blacklist that had dropped Workshop's main dialog (`widgets=8`), instead filtering only pure scroll-text widgets (`ovt == 0x01B17918`).
  - **Live-Verified:** Boot Popups, World Menu (`widgets=3`), Workshop (`0x40F9AB00`, `widgets=8`), Shop (`widgets=4`), Shop -> Buy Parts (`widgets=2`), AC Test Submenu (`widgets=2`), In-Game `SELECT`/`Tab` Pause Menu (`0x433ED460`, `widgets=2`: `Resume`/`Quit`), and clean `inactive` handoff in 3D AC Test combat.
- **Targeting-Reticle & Camera-Coupled Chase Reticle (`port/acv_ui_mouse.{h,cpp}`, `port/acv_input.{h,cpp}`, `port/acv_menu.cpp`, `port/tests/test_acv_input.cpp`):**
  - Hooked `CLockSightManager::Update` (`0x00CF16D0`) to read ACV's live `4×4` targeting-reticle projection matrix (`[mgr + 0xA0..0xDF]`: exact `1280×720` screen center `(rx, ry)` from `M3`, live `px_per_deg = 640 * |M00| * pi/180 ≈ 12.66`) and live camera/AC orientation (`[r5 + 0x20]` pitch deg, `[r5 + 0x24]` yaw deg; both decrease on right/down stick deflection).
  - Coupled `InputController`'s Chase Reticle to real camera rotation (`1:1` angular drain across `0°/360°` yaw wrap + `115 vpx/s` safety floor at `±70°` pitch clamps or freeze-pause stalls + fallback timer when telemetry is inactive), snapping the anchor directly to ACV's green reticle at rest across shoulder switches, strafing, and pitch changes, resisting ACV's dynamic `+107 px` turn-lead jump while actively turning, and originating tether dots from ACV's live green targeting reticle in `draw_hud_cursors()`. Preserved `Direct Stick` as a live-switchable option.
  - Updated launcher & `F1` Quick Reference to distinguish `Tab` (`Mission Pause Menu (SELECT)`) from `P / F4` (`Freeze Pause / Guide (START)`).
- **Dynamic In-Game Button Glyphs (`port/acv_glyphs.{h,cpp}`, `port/acv_glyphs_data.h`, `port/acv_config.{h,cpp}`, `port/acv_input.cpp`, `port/acv_menu.cpp`, `port/CMakeLists.txt`, `port/tests/test_acv_glyphs.cpp`):**
  - Added a 100% original procedurally generated `256×128` DXT5 KB+M button prompt atlas (`port/acv_glyphs_data.h`, 32,768 bytes, matching Type-A bindings; zero copyrighted game data in git).
  - `acv_glyphs.cpp` safely discovers ACV's resident `s1_ps3*_0000` sheet in committed RW non-guard guest VRAM (`VirtualQuery` rejecting `PAGE_GUARD`/`PAGE_NOACCESS`, matching all 6 regional FNV-1a64 hashes; discovered live at `0xC2F48000`), snapshots the original PS3 sheet in host memory, verifies slot hash integrity every 2 s and before every swap, and performs all VRAM swaps strictly on the PPU thread inside `glyphs_tick()`.
  - Added `Button Glyphs` setting (`Auto / KB+M / PlayStation`, `button_glyphs=auto|kbm|ps3`) in both the pre-boot `CONTROLS (KB+M)` tab and the live `F1` overlay; `Auto` switches dynamically between KB+M and PlayStation icons on keyboard/mouse vs SDL2 (under `SDL_LockJoysticks()`) or Windows XInput controller activity.
  - Live-verified crisp native KB+M glyphs across World Menu, Workshop, Shop, and Button Guide (`[Q]`, `[E]`, `[P]`, `[SPC]`, `[C]`, `[TAB]`, `[V]`, `[R]`, `[▲][▼]`, `[Mouse]`) and clean original PlayStation glyphs (`[L1]`, `[R1]`, `[▶]`) under `button_glyphs=ps3`.
- **Codex Audit, Zero-Orphan Discipline, & Full Verification:**
  - `codex exec -s read-only` audited the full diff + new files: **0 P0, 2 P1, 5 P2** (deferring all VRAM swaps strictly to `glyphs_tick()` on the PPU thread, `SDL_LockJoysticks()` + atomic throttle + Windows XInput activity detection, global single-owner cross-thread dialog arbitration + post-`SetFocus` revalidation, continuous 5 s retry backoff + 2 s periodic slot validation, and explicit `PAGE_GUARD`/`PAGE_NOACCESS` rejection) — **all 6 fixes applied, rebuilt with `-Wall -Wextra -Werror` (0 warnings), and re-verified live (`wm=True ws=True ls=True kbm=True ws8=True pause2=True`, `pgrep ACVRecomp` empty)**.
  - All 7 C/C++ unit test suites (`test_acv_input`, `test_acv_ui_mouse`, `test_acv_glyphs`, `test_acv_config`, `test_acv_osk`, `test_acv_hooks` fma+nofma, `test_np_online_patch47`), all 21 Python tests (`scripts/test_*.py`), and `scripts/acv_setup.py --check --verify-spu` (`READY`) pass; `ps3recomp/` untouched at `9ff4bd23`; user's `gamedata/savedata/BLUS30516GAMEDAT0C8/GPROG.DAT` untouched.
- **Next targets:** (1) Human playtest of supersampled SDF text, World/Workshop/Pause mouse navigation, targeting-reticle-coupled Chase Reticle, and dynamic KB+M↔PlayStation glyphs; (2) Windows/cross-platform verification; (3) post-vanilla optional offline 60 FPS / QoL mods. (Repo remains strictly local-only; never push; X360 ReXGlue remains pinned.)

## Update 2026-12-04 08:20 (Gemini 4 Neon): Xbox 360 & Steam Deck Glyphs, 3D-Only Capture & Workshop Drag-Orbit Camera, Translucent Orange `+` Chase Crosshair + `Mouse Y Scale`, & `CMenuListCtrl` Row/Carousel Mouse Support

Resolved all follow-up playtest feedback from commit `2ffb043` plus added Tier-1.5 `CMenuListCtrl` row/grid & companion carousel mouse support — strictly inside `port/` with **zero `ps3recomp/` edits** and **zero `work/` changes**:

- **Xbox 360 & Steam Deck In-Game Button Glyphs + Refined KB+M Camera Icon (`port/acv_glyphs_data.h`, `port/acv_glyphs.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_input.cpp`, `port/acv_menu.cpp`, `port/tests/test_acv_{glyphs,config}.cpp`):**
  - Procedurally generated 3 original `256×128` BC3/DXT5 button prompt sheets in `port/acv_glyphs_data.h` (`kbm`, `xbox360`, `steamdeck`; zero copyrighted game or vendor assets in git):
    - **KB+M:** Replaced the ambiguous right-stick scroll-wheel icon with a crisp `◄ [Mouse] ►` mouse-move glyph matching drag-to-rotate / mouse-look.
    - **Xbox 360:** Glossy colored `(A)/(B)/(X)/(Y)`, `(LB)/(RB)/(LT)/(RT)`, `(◀)/(▶)`, `(L)/(R)/(LS)/(RS)`, and D-pad icons.
    - **Steam Deck:** Matte charcoal `(A)/(B)/(X)/(Y)`, `(L1)/(R1)/(L2)/(R2)`, `(❐)/(☰)`, `(L)/(R)/(L3)/(R3)`, and D-pad icons.
  - Extended `button_glyphs` to `auto|kbm|ps3|xbox360|steamdeck` (live-switchable in `CONTROLS (KB+M)` and `F1`). In `Auto` mode, SDL2 controller detection classifies connected controllers by name (`Steam` / `Deck` / `Valve` -> Steam Deck, `Xbox` / `XInput` / `360` -> Xbox 360, `DualSense` / `DualShock` / `Sony` / `PlayStation` -> PlayStation) and hot-swaps seamlessly on gamepad vs KB+M input.
  - Live screenshots verified across Button Guide and Workshop View Mode for KB+M, Xbox 360, and Steam Deck.
- **3D-Only Mouse Capture & Workshop/Garage Click-and-Drag Camera Orbit (`port/acv_input.{h,cpp}`, `port/acv_ui_mouse.cpp`, `port/tests/test_acv_input.cpp`):**
  - Strictly gated relative mouse capture and `F2` toggle on active 3D AC piloting (`CLockSightManager::Update`), preventing clicks on the FromSoft Logo, Welcome Tips, Loading screens, or Garage/View Mode from locking the cursor or showing the Chase Reticle.
  - Added smooth click-and-drag right-stick orbit camera in Workshop / Assembly / Shop / Paint / View Mode: **LMB-drag on empty space** (3D AC viewport) or **MMB-drag anywhere** rotates the AC camera while keeping the cursor unlocked and Scroll Wheel dedicated to scrolling menu lists. Wired OS drag capture (`SDL_CaptureMouse` on Linux / `SetCapture`+`ReleaseCapture` on Win32) with `WM_CAPTURECHANGED` and `WM_MOUSELEAVE` guards so releasing outside the window never sticks orbit drag.
- **Translucent Orange `+` Chase Reticle Crosshair & Independent `Mouse Y Scale` (`port/acv_menu.cpp`, `port/acv_config.{h,cpp}`, `port/acv_input.{h,cpp}`):**
  - Redesigned the Chase Reticle overlay as a clean translucent orange `+` crosshair (`0xF0822872`, `alpha=114`, `gap=6.5 vpx`, `len=10.5 vpx`, `th=1.5 px`) matching ACV's targeting crosshair geometry and translucency (`~45%`) so they stack seamlessly without visual clutter.
  - Added independent **`Mouse Y Scale`** (`50%..200%`, persisted as `mouse_y_scale=100` in `gamedata/acv_launcher.ini`) scaling vertical mouse aim cleanly in both Chase Reticle and Direct Stick modes, exposed in both `CONTROLS (KB+M)` (balanced 4×2 grid) and the `F1` in-game overlay.
- **Tier-1.5 `CMenuListCtrl` Row/Grid & Companion Horizontal Carousel Mouse Support (`port/acv_ui_mouse.{h,cpp}`, `port/tests/test_acv_ui_mouse.cpp`):**
  - Reverse-engineered both ACV list control families across all 57 subclasses: 2D `CMenuListCtrl` (40 subclasses, `vt[+0x44] == 0x0049F978`, move via `vt[+0x5C]`) and 1D `CMenuListCtrl` (17 subclasses, `vt[+0x44] == 0x0049FC78`, move via `func_004A0CD0`), handling partial last rows, `vis > total` 1-item lists, circular lists, and `shifts_view` scrolling strips.
  - Native C++ dialogs (`vt != 0x01B1D418`, e.g., `Mission Select`) jump rows instantly via guest cursor move + notify (`func_00659664`); Lua-scripted Workshop dialogs (`vt == 0x01B1D418`: `Assembly`, `Shop`, `Paint`) use a closed-loop per-frame `LuaListNav` D-Pad stepper (with `expected_focus_obj` validation and stall protection) so Lua weapon/part stats and 3D AC model previews update accurately on hover/click, and unfocused companion horizontal icon strips (`R ARM | L ARM | SHOULDER | ...`) step cleanly via D-Pad Right/Left without stealing focus or breaking `Circle` back navigation.
  - Live end-to-end pure-mouse verified across Mission Select (`Area 4 Abandoned City`), Workshop -> `Assembly` (hover part slots updating Lua text + 3D weapon model, clicking top bar `L ARM UNIT` and `L BAY UNIT`), and `Shop` (`shifts_view` category walk & parts list).
- **Codex Adversarial Audit & Full Verification:**
  - `codex exec -s read-only` audited the full diff: **0 P0, 0 P1, 3 P2** (clearing held `mouse_mask_` across 3D -> non-3D/menu transitions when Mouse-Look is OFF, validating `expected_focus_obj` and cancelling hover `LuaListNav` pulses on focus change, and OS drag capture + `WM_CAPTURECHANGED`/`WM_MOUSELEAVE` handling for Workshop orbit drag) — **all 3 fixed and regression-tested**.
  - Rebuilt `build/ACVRecomp` with **0 warnings / 0 errors**; all 7 C/C++ suites (`test_acv_config`, `test_acv_glyphs`, `test_acv_input`, `test_acv_ui_mouse`, `test_acv_osk`, `test_acv_hooks` FMA + NO-FMA, `test_np_online_patch47`), all 21 Python unit tests, and `scripts/acv_setup.py --check --verify-spu` (`READY`) pass; `ps3recomp/` untouched at `9ff4bd23`; real `gamedata/savedata/BLUS30516GAMEDAT0C8/GPROG.DAT` SHA-256 unchanged; zero orphaned `ACVRecomp` processes.
- **Next targets:** (1) Human playtest of Xbox 360 / Steam Deck glyphs, non-3D click safety, Workshop drag-orbit camera, `CMenuListCtrl` list/carousel mouse control, translucent orange `+` Chase Reticle, and `Mouse Y Scale`; (2) Windows/cross-platform verification; (3) post-vanilla optional offline 60 FPS / QoL mods. (Repo remains strictly local-only; never push; X360 ReXGlue remains pinned.)

## Update 2026-12-04 09:15 (Gemini 4 Neon): Paint RGB/Material Live-Drag Sliders, Options & Screen Settings `◄ ►` Mouse Controls, Sub-Dialog/Orphan Fixes, & Clang ASan+UBSan Hardening

Completed a full screen-by-screen audit across remaining ACV menus (`Team Menu`, `AC Data`, `AC Test`, `Workshop Cust.`, `Options`, `Screen Settings`, `Controls`, `Paint Coloring`, `Paint Preset/Pattern/RGB/Material`) and extended native mouse control strictly inside `port/` with **zero `ps3recomp/` edits** and **zero `work/` changes**:

- **Real-Time Paint RGB / Material Sliders (`CMenuSliderCtrl` `vt=0x01B17918` + `0x01B179E0` Active Tab Descent; `port/acv_ui_mouse.{h,cpp}`, `port/acv_input.{h,cpp}`):**
  - Replaced the prior global `0x01B17918` skip with orientation-aware filtering: vertical scrollbars (`ori != 0`) and `CMessageBoxDialog` popup scrollbars stay ignored, while horizontal interactive sliders (`ori == 0`, `id != 0 || focused`) are exposed using their full track bounds (`[obj+0x44..0x53]`).
  - Added active-tab descent through `0x01B179E0` composite panels (`is_focused || focused_obj == 0`) so Paint exposes only the currently active tab (`RGB` `0..255`, `Material/Luster` `0..100`, or `12×3` Color Palette) without leaking inactive tabs.
  - Added `call_guest_slider_set_pos()` (`func_004987A0`, which updates the thumb and notifies ACV's Lua script via event `0x103`) plus `ui_mouse_on_lbutton_up()` (`lbutton_held` + `lbutton_up_seq` generation guard) for smooth real-time click, drag, and scroll-wheel adjustment. Live E2E pure-mouse test verified dragging `RED/GREEN/BLUE` to `255 / 10 / 10` repaints the 3D AC crimson red in real time.
- **`Options` & `Screen Settings` `◄ ►` Stepper Mouse Support (`port/acv_ui_mouse.{h,cpp}`):**
  - Added structural `detect_lr_stepper_arrows()` detection on `0x01B17A48` sub-dialogs (`Music/Effects/Voice Volume`, `Vibration`, `Auto Purge/Boost/Sighting`, `Subtitles`, `CPU Voice`) plus `kVtOptionDialog` (`0x01B23B18`) `Screen Settings` (`Screen Brightness`, `Gauge Shading`, `HUD Coloring`), leaving plain action buttons (`Screen Settings`, `Controls`, `Default`) as normal `Cross` buttons.
  - Clicking left/right of the bar (or label on compact ON/OFF toggles) or scrolling the mouse wheel adjusts values cleanly via focus-pinned `Left`/`Right` pulses. Live E2E pure-mouse test verified `Music Volume` `80 -> 75`, `Auto Purge` `ON -> OFF`, and `Screen Settings -> Coloring` switching the live HUD preview from Cyan to Orange.
- **Companion-Strip Ownership & Two-Pass Orphan Label Filtering (`port/acv_ui_mouse.{h,cpp}`):**
  - Added `is_companion_strip_dialog()` (`< 600×60`) so tiny decorative/swatch strips (e.g. Paint button label sub-dialogs `228×41` and Screen Settings' 6 HUD swatches `462×27`) never steal sweep ownership when nested inside or alongside a parent dialog, while preserving reachable larger child dialogs.
  - Added pure two-pass `filter_contained_orphan_widgets()` so unlinked decorative labels strictly inside a real `sub_dlg`-backed button (e.g. Paint Coloring's orphan `id=1008` sitting over `Pattern` `id=8121`) cannot hijack hover/clicks.
- **Codex Adversarial Audit (Round 3), Clang ASan+UBSan, & Full Verification:**
  - `codex exec -s read-only` audited the entire Phase 2 diff: **0 P0, 0 P1, 5 P2** (`lbutton_held` + `lbutton_up_seq` race guard against down+up within a single frame, narrowing sub-dialog suppression to companion strips instead of all nested updates, pinning `confirm_active` focus for queued `LR` wheel pulses, two-pass immutable orphan-filter compaction, and updating slider drag only on fresh `did_move` / cancelling drag on wheel) — **all 5 fixed and regression-tested**.
  - Rebuilt `build/ACVRecomp` with **0 warnings / 0 errors**; compiled and passed ALL C/C++ unit tests under `clang++ -Wall -Wextra -Werror -fsanitize=address,undefined` (`test_acv_config`, `test_acv_glyphs`, `test_acv_input`, `test_acv_ui_mouse`, `test_acv_osk`, `test_acv_hooks` FMA + NO-FMA) plus `test_np_online_patch47`, all 21 Python tests, `acv_setup.py --check --verify-spu` (`READY`), and final production live smoke (`probe_subdlg_sliders.py`); `ps3recomp/` untouched at `9ff4bd23`; real `GPROG.DAT` SHA-256 unchanged; zero orphaned `ACVRecomp` processes.
- **Next targets:** (1) Human playtest of Xbox 360 / Steam Deck glyphs, non-3D click safety, Workshop drag-orbit camera, `CMenuListCtrl` list/carousel + Paint RGB slider drag + Options/Screen Settings mouse control, translucent orange `+` Chase Reticle, and `Mouse Y Scale`; (2) Windows/cross-platform verification; (3) post-vanilla optional offline 60 FPS / QoL mods. (Repo remains strictly local-only; never push; X360 ReXGlue remains pinned.)

## Update 2026-12-04 13:20 (Gemini 4 Neon): 4K + Live FSR 1.0/CAS/SMAA/FXAA/16× AF, ACV-Native HUD Launcher & `F1` Redesign, Hardware Orange Chevron Cursor, Customizable/Scan-Mode Reticle, & Workshop Hover/Continuous-Orbit Fixes

Implemented the complete visual/rendering/UX overhaul across `port/` plus one clean runtime filter patch (`patches/0048-rsx-fsr1-easu-rcas.patch`, 0-diff verified on pinned `ps3recomp` `9ff4bd23`), with **zero `work/` edits** and **zero changes to real `GPROG.DAT`**:

- **Native 4K (`3840×2160`) + Live `FSR 1.0 (EASU+RCAS)`, `CAS Sharpen`, `Sharp (Bicubic)`, `FXAA`, `SMAA`, & `16× AF` (`patches/0048-rsx-fsr1-easu-rcas.patch`, `ps3recomp/libs/video/{rsx_fsr1.h,rsx_d3d12_backend.c}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Replaced percentage scale labels (`100%`/`150%`/`200%`) with clear resolution labels **`720p` / `1080p` / `1440p` / `4K`** (`RSX_SCALE=100|150|200|300`), fixing `acv_config.cpp`'s prior `{100,150,200}` whitelist that had silently clamped `RSX_SCALE=300` back to `100`. All 4 RSX knobs (`RSX_SCALE`, `RSX_AA`, `RSX_OUTFILTER`, `RSX_ANISO`) export live via `ps3_setenv()` (`ps3_env_gen` bump), applying immediately on the next frame without restart (`rsx_scale_apply()`, `aa_apply()`, `outfilter`, sampler aniso).
  - Wrote an original MIT-licensed 2-pass HLSL shader pair (`rsx_fsr1.h`): 12-tap edge-adaptive directional Lanczos2 EASU with 2×2 anti-ringing clamp (plus Catmull-Rom/area fallback when downscaling or in CAS mode) followed by 5-tap RCAS contrast-adaptive sharpening, wired into `rsx_d3d12_backend.c` (`RSX_OUTFILTER=2` `FSR 1.0`, `RSX_OUTFILTER=3` `CAS Sharpen`) with dedicated per-frame `s_fsr1.tmp[FRAME_COUNT]` + RTV/SRV heaps, HDR-safe fallback, and clean failure/shutdown resource cleanup.
  - **Live GPU verified** across World Menu, Workshop, and AC Test Arena at native **`3840×2160` (`RSX_SCALE=300`) + `RSX_AA=2` (`SMAA`, auto-hooking ACV's 3D scene target before HUD `after fp 0x33CFB01, before fp 0xA28901`) + `RSX_OUTFILTER=2` (`FSR 1.0 EASU+RCAS`) + `RSX_ANISO=16`**.
- **Authentic Armored Core V HUD Redesign + Hardware Orange Chevron Cursor (`port/acv_overlay_d3d12.{h,c}`, `port/acv_menu.cpp`, `port/acv_input.{h,cpp}`):**
  - Added horizontal gradient rect, triangle, and line primitives (`acv_ui_rect_grad_h`, `acv_ui_tri`, `acv_ui_line`) to `acv_overlay_d3d12`.
  - Redesigned the Pre-Boot Launcher, `F1` Live Overlay, Modals, and OSK to match ACV's actual Workshop/Options/Basic Guide HUD: matte-black bolted steel monitor bezel with `3R`/`5A` markings, recessed header/footer strips with ACV orange-red titles & keycap badges, smoky slate blueprint grid viewport, cyan-teal `┌──┐`/`└──┘` Options bracket frames, Workshop blue-steel sidebar tabs glowing electric ice-cyan on select/hover, glossy 2-band metallic rows with fiery-orange gauge bars & directional `◄ ►` steppers (left clicks step backward, right clicks advance forward), and a compact 2-column translucent chamfered cyan `F1` HUD overlay.
  - Added a procedural 4×4-supersampled `32×32` faceted ACV **orange chevron/caret hardware cursor** (`generate_chevron_cursor_rgba`, hotspot `(2,2)`, dark gunmetal rim + amber-to-orange gradient + specular centerline) applied on Linux (`SDL_CreateColorCursor` with safe `SDL_WasInit` `atexit`) and Windows (`CreateDIBSection` + `CreateIconIndirect` + `WM_SETCURSOR` `HTCLIENT`). Visually verified live in launcher & at 8× zoom.
- **Workshop Customization Hover Fix, Continuous Orbit Drag, Customizable Reticle Color, & Scan Mode Reticle (`port/acv_ui_mouse.{h,cpp}`, `port/acv_input.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`):**
  - Diagnosed Workshop customization (`Workshop Cust.`, `Assembly`, `Shop`) hover failure: center-anchored scrolling lists (`anc=1, scr=0`) set `shifts_view == true` on scrolled/bottom rows, which the old `!target.shifts_view` check blocked. Replaced with `should_hover_select_list_cell()` visual-slot hover latch (`hover_list_obj`, `hover_vis_col`, `hover_vis_row`) so every visible row reacts immediately on entering a new visual slot without post-scroll jitter.
  - Converted Workshop/View Mode camera orbit drag from decaying velocity impulses to a continuous displacement-from-click-origin virtual joystick (`5px` deadband) that keeps rotating steadily until the mouse button is released.
  - Added `Reticle Color` (`Cyan` / `Blue` / `Green` / `Orange` / `White`, default `Cyan`, `reticle_color=...`) and live ACV **Scan Mode** detection (`CLockSightManager::Update` screen projection `sy < 305.0f`, live-verified `y=241.0` Scan Mode vs `y=362.5` Combat Mode), keeping the crosshair + center pip visible even at rest in Scan Mode in both Chase and Direct modes, and raising Sniper high-zoom `abs_m00` (`<= 30.0f`) & `px_per_deg` (`<= 350.0f`) clamps.
- **Codex Adversarial Audit (Round 4) & Full Verification:**
  - `codex exec -s read-only` audited the full diff (`port/` + `patches/0048`): **1 P0, 3 P1, 2 P2** (`fsr1_ready()` partial-init null-heap guard & cleanup, removing stray hover-latch clear in `ui_mouse_on_lbutton_up()`, clearing `scan_mode_` on menu/`!in_3d` exits in `poll_pad_hook()`, aligning Sniper `ppd` clamp `350.0f` across `acv_ui_mouse.cpp` & `acv_input.cpp`, preserving unfocused Lua-list hover latch across `clear_pulses_locked()`, and directional `◄ ►` stepper hits in `acv_menu.cpp`) — **all 6 fixed, patch `0048` regenerated and 0-diff verified across `0001..0048`, rebuilt with 0 warnings in `port/`**.
  - Compiled & passed ALL 6 C/C++ suites under `clang`/`clang++ -Wall -Wextra -Werror -fsanitize=address,undefined` (`test_acv_config`, `test_acv_glyphs`, `test_acv_input`, `test_acv_ui_mouse`, `test_acv_osk`, `test_acv_hooks` FMA + NO-FMA), all 21 Python tests, `acv_setup.py --check --verify-spu` (`READY`, `patches=48`), and final live 4K + FSR 1.0 + SMAA + 16× AF smoke; real `GPROG.DAT` SHA-256 unchanged; zero orphaned `ACVRecomp` processes.
- **Next targets:** (1) Human playtest of ACV-themed launcher & `F1` HUD, hardware orange chevron cursor, live `720p/1080p/1440p/4K` + `FXAA/SMAA` + `Bilinear/Sharp/FSR 1.0/CAS` + `16× AF`, Workshop customization hover, continuous hold-drag orbit, and customizable/Scan-Mode reticle; (2) Windows/cross-platform verification; (3) optional offline 60 FPS mod if desired after testing. (Repo remains strictly local-only; never push; X360 ReXGlue remains pinned.)

## Update 2026-12-04 15:00 (Gemini 4 Neon): Unified Workshop Cust./Paint/Emblem Mouse Menus, Dedicated `Aim & Reticle` Calibration Page + Soft-Axial Micro-Aim Fix, & Preliminary Offline-Only `60 FPS (SP Test)` Mode

Addressed every playtest finding and added the preliminary offline singleplayer 60 FPS test mode strictly inside `port/` (zero `ps3recomp/` changes, zero `work/` edits, zero real `GPROG.DAT` edits):

- **Unified Closed-Loop Mouse Navigation for `Workshop Cust.`, `Paint`, & `Emblem` (`port/acv_ui_mouse.{h,cpp}`, `port/tests/test_acv_ui_mouse.cpp`):**
  - Diagnosed three root causes behind Workshop Cust. / Paint / Emblem mouse jank: (1) `WorkshopCustDialog` (`vt=0x01B20F58`) and `EmblemSettingsDialog` (`vt=0x01B44F88`) are C++ `CMenuDialog` subclasses (not `kVtLuaMenuDialog`), so direct `call_guest_list_move_cursor()` bypassed `CMenuListCtrl::OnInput`, leaving `WorkshopCustDialog`'s animated highlight frame (`[dlg+0x1140]`) frozen and `Cross` confirming row 0; (2) `List2D::Draw` (`func_004A3178`) lays out cells from `axis.disp_cur` (`+0x08`) rather than `axis.cur` (`+0x04`); (3) enabling hover selection on `shifts_view == true` rows in center-anchored/circular scrolling lists caused infinite runaway scrolling, and `ListNav` compared `expected_focus_obj` against `active_dlg + 0x74` even for `kVtSubDialogContainer` child lists (Paint Palette).
  - Removed the fragile direct `call_guest_list_move_cursor()` bypass and routed **all** `CMenuListCtrl` lists/grids through unified closed-loop `ListNav` D-Pad stepping (`steps_left=24`, `stall_count` up to `5` resetting on `cur` or `disp_cur` change, `circular_x` + `circular_y` shortest-path wrapping, `disp_cur`-aligned hitboxes, and per-subdialog `focus_dlg_va` verification).
  - Restricted hover list stepping strictly to `should_hover_select_list_cell(shifts_view, list_scrolling)` (`!shifts_view && !list_scrolling`), cancelling in-flight hover nav cleanly whenever the cursor returns to the selected cell, enters a view-shifting cell, or leaves the list — fixed grids (Emblem 5×2, Paint swatches, non-shifting rows) highlight immediately on hover, while scrolling lists (`Workshop Cust.`, `Paint`, `Assembly`, `Shop`) stay steady on hover, scroll via mouse wheel, and clicking any visible row walks native `OnInput` + highlight bar straight to that row before confirming `Cross`.
- **Micro-Aim Precision Fix & Dedicated `Aim & Reticle` Calibration Page (`port/acv_input.{h,cpp}`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/tests/test_acv_input.cpp`, `port/tests/test_acv_config.cpp`):**
  - Fixed four compounding micro-aim delay causes: (1) per-poll zeroing of `aim_x_/aim_y_` below `chase_stop_px` had been erasing slow 1-count-per-frame precision nudges every 16 ms -> added `140 ms` `last_chase_input_us_` accumulation hold and tightened `chase_stop_px` `2.0 -> 1.25 vpx`; (2) radial-only deadzone mapping dropped diagonal minor axes inside ACV's axial deadzone -> upgraded `map_vector_to_stick()` to convex monotonic soft-axial deadzone compensation (strictly non-decreasing on both axes for every direction, guaranteed circular `r <= 1.0` without post-normalization); (3) scaled `chase_floor_drain` proportionally (`0.22×..1.0×`) at tiny offsets so micro-nudges persist until ACV's rotational inertia turns the camera; (4) wired live-tunable `chase_elasticity` (`25%..200%`), `mouse_deadzone` (`15%..45%`), `mouse_gamma` (`0.40..1.00`), and `reticle_opacity` (`25%..100%`) into `LauncherConfig` + `MouseLookConfig` + `draw_hud_cursors()`.
  - Built a dedicated **`Aim & Reticle`** 5th sidebar tab in the Pre-Boot Launcher AND a 2-page switcher (`[ DISPLAY, FPS & CONTROLS ]` | `[ AIM & RETICLE CALIBRATION ]`, clickable or `Tab`) in the `F1` Live Overlay, complete with a **live FCS optics reticle preview** (ACV lock bracket, elasticity pull-band ring scaling live with `chase_elasticity`, customizable colored `+` crosshair at live `reticle_opacity`, tether dots, calibration readout, and `Reset Aim & Reticle Defaults`). Visually captured and verified both redesigned launcher tabs (`display_audio.png`, `aim_reticle.png`).
- **Preliminary Offline-Only `60 FPS (SP Test)` Mode (`port/acv_fps.{h,cpp}`, `port/stubs.cpp`, `port/CMakeLists.txt`, `port/acv_config.{h,cpp}`, `port/acv_menu.cpp`, `port/tests/test_acv_fps.cpp`):**
  - Hooked both `DLDefaultFlipController_Ps3Gcm` (`0x0117ABE0` `Flip`, `0x0117AE68` `SetFlipMode`) and `DLFrameSkipFlipController_Ps3Gcm` (`0x011ABD60` `Flip`, `0x011AC518` `SetFlipMode`) via `ppu_register_function()`, with a per-instance `FpsControllerTracker` (16 slots) preserving every controller's native requested mode so live `F1` toggling (`30 FPS (Native)` <-> `60 FPS (SP Test)`) applies on the very next frame and restores cleanly.
  - Default OFF (`sp_60fps_test=0`), explicitly labeled **`Frame Rate (Offline SP Test)`**, and **hard-locked OFF** whenever Online / Custom `psnr` Server (`active_server_idx != 0 || online_without_psnr`) is active (verified live: `ACV_SP_60FPS=1` + `PSNR_SERVER=127.0.0.1:36100` forced `sp_60fps=0 online_lock=1`, `req=2 -> eff=2`, `30.6 FPS`).
  - **Live AC Test Arena benchmark (`bench_60fps_vs_30fps.py`, `verify_60fps_sim_rate.py`):**
    - Native 30 FPS (`ACV_SP_60FPS=0`): **`30.00 FPS`** locked, yaw rate `-37.3 deg/s` (`PAD_STICK RX=228`).
    - Preliminary 60 FPS (`ACV_SP_60FPS=1`): **`59.9 FPS`** locked (`DefaultFlip`), **`59.0 Hz`** `CLockSightManager::Update` (`248` ticks in `4.20 s`), yaw rate **`-34.6 deg/s`** (`-0.586 deg/tick`, **`~1.0×` real-time wall-clock speed** — ACV's main loop is `AppTimer` `dt`-scaled!).
- **Codex Adversarial Audit (Round 5) & Full Test Suite:**
  - `codex exec -s read-only` audited the entire diff + `port/acv_fps.{h,cpp}`: **0 P0, 1 P1, 3 P2** (multi-instance flip controller tracker preventing native-mode loss on instance switch, cancelling hover `ListNav` on returning to selected cell / view-shifting cell / leaving list, convex monotonic soft-axial stick mapping eliminating post-norm minor-axis dip on `(27,15)->(36,20)`, and `step_preset_int()` monotonic stepping for arbitrary persisted INI calibration values) — **all 4 fixed and regression-tested**.
  - Built `build/ACVRecomp` with **0 warnings / 0 errors**; compiled & passed ALL 7 C/C++ suites under `clang`/`clang++ -Wall -Wextra -Werror -fsanitize=address,undefined` (`test_acv_config`, `test_acv_fps`, `test_acv_input`, `test_acv_ui_mouse`, `test_acv_glyphs`, `test_acv_osk`, `test_acv_hooks` FMA + NO-FMA), all 21 Python tests (`scripts/test_*.py`), and `scripts/acv_setup.py --check --verify-spu` (`READY`, `patches=48`); `ps3recomp/` untouched at `9ff4bd23`; real `GPROG.DAT` untouched; zero orphaned `ACVRecomp` processes.
- **Next targets:** (1) Human playtest of fixed Workshop Cust. / Paint / Emblem mouse navigation, dedicated `Aim & Reticle` page + micro-aim precision feel, and preliminary offline `60 FPS (SP Test)` mode across AC Test Arena & missions (noting any physics/animation/weapon cadence quirks from the 6 remaining `1/30` constants); (2) Windows/cross-platform verification.

## Update 2026-12-04 17:20 (Gemini 4 Neon): v0.1 Release Hygiene, Custom Welcome Screen Notice, Portable Launchers, Windows Portability Fixes, CI, & Clean-Room Build Verification

Prepared the repository for public v0.1 release with zero game assets, zero personal workstation paths, end-to-end clean-room build verification, and a runtime-patched Welcome Screen notice:

- **Runtime Welcome Screen Notice Hook (`port/acv_welcome.{h,cpp}`, `port/stubs.cpp`, `port/CMakeLists.txt`, `port/tests/test_acv_welcome.cpp`):**
  - Hooked `WelcomeTips::Init` (`0x00825E48`) via `ppu_register_function()` to patch `patch.bnd`'s in-memory UTF-16BE `welcometips.fmg` IDs `8` (cyan header bar: `"ACV Recompilation Project v0.1"`) and `1008` (orange body: `"ACV Recompilation Project v0.1...\nVibe coded sorcery, I make no guarantees.\nMind the dust."`) strictly in place with full header/version/table-overlap/2-byte-alignment/loaded-resource-length (`[this+0x2E0]`) bounds checks — zero disc files modified, optional `ACV_WELCOME_STOCK=1` opt-out.
  - Visually verified live on Page `1 / 2` of ACV's Welcome Screen via silent direct-GPU framebuffer capture.
- **Repository Hygiene, Licensing, Portable Launchers, & CI (`LICENSE`, `THIRD_PARTY_NOTICES.md`, `README.md`, `run.sh`, `run.bat`, `.github/workflows/ci.yml`, `patches/0028`, `patches/0046`, `docs/setup-guide.md`, `docs/07-resume.md`):**
  - Added MIT `LICENSE` and `THIRD_PARTY_NOTICES.md` (Fira Sans SIL OFL 1.1 in `port/acv_font.h`, `ps3recomp` MIT attribution, Soulbrandt reference).
  - Scrubbed all personal workstation paths & author emails from `run.sh`, `patches/0028`, `patches/0046`, `README.md`, and `docs/07-resume.md`; removed stray untracked `'$RPCS3'` directory; verified 0-diff parity across all 48 patches against `ps3recomp` `9ff4bd23`.
  - Made `run.sh` 100% portable (`PS3_VFS_ROOT`/`RPCS3_DIR` auto-discovery + gitignored `gamedata/acv_paths.env` override + preserved caller `PS3_SAVEDATA_ROOT` and game exit status via `PIPESTATUS[0]`), added matching Windows `run.bat`, updated `scripts/acv_save_edit.py` discovery, and refreshed `README.md` with prominent **`BLUS30516` (US) v01.03 ONLY** requirements.
  - Added `.github/workflows/ci.yml` running repo-hygiene checks, all C/C++ ASan/UBSan unit tests, all 22 Python tests, and patch-series + SPU/online-hook tests on `ubuntu-latest`, plus MSVC C++ & Python unit tests on `windows-latest`.
- **Windows MSVC / `clang-cl` Portability Audit & Fixes (`port/CMakeLists.txt`, `port/stubs.cpp`, `port/acv_{config,input,menu}.cpp`, `port/tests/test_acv_config.cpp`, `scripts/{acv_setup,rebuild}.py`):**
  - Fixed `NOMINMAX` before `<windows.h>` in `acv_config.cpp`, `acv_input.cpp`, `acv_menu.cpp`, and `port/CMakeLists.txt` (preventing `std::min`/`std::max` macro collisions on MSVC), replaced GCC-only `__thread` with `__declspec(thread)` under `_MSC_VER` in `port/stubs.cpp`, reordered `if(MSVC)` before `elseif(Clang|GNU)` and added `/clang:`-prefixed SPU/recomp flags for Windows `clang-cl` in `port/CMakeLists.txt`, and made `scripts/rebuild.py` & `scripts/acv_setup.py` OS-aware (`sys.executable`, native Windows D3D12 without Linux-only `VKD3D`/`VULKAN`, pure-Python `--apply-patches-only`, `--clone-ps3recomp`, and Windows Python SPU relift).
- **Clean-Room End-to-End Build Verification:**
  - Copied ONLY tracked repo files into a clean `/tmp/acv_cleanroom_test/acv` directory, ran `acv_setup.py --clone-ps3recomp ... --eboot-elf ... --libsre-prx ... --libspurs-jq-prx ... --apply-patches --run --jobs 14`, built `build/ACVRecomp` from scratch in `599 s` (`[497/498]`, `acv_setup.py --check --verify-spu` -> `READY`), verified silent headless boot (`16,000+` draws, `[acv-welcome] patched 2`), and removed `/tmp/acv_cleanroom_test`.
- **Codex Adversarial Audit (Round 6) & Full Verification:**
  - `codex exec -s read-only` audited all uncommitted & untracked files: **0 P0, 1 P1, 8 P2** (workflow `defaults.run.shell`, Windows `_putenv_s` empty-env test guard, PowerShell `$LASTEXITCODE` checks, bash `if git grep` hygiene enforcement, generic personal-path regex in `ci.yml`, FMG string-region/alignment & loaded resource-size bounds in `acv_welcome.cpp`, `run.sh` `PS3_RIF_KEY` export & `PIPESTATUS[0]`, and removing global `enabledelayedexpansion` from `run.bat`) — **all 9 fixed and regression-tested**.

## Update 2026-12-04 17:55 (Gemini 4 Neon): Rename to `OveredV`, Self-Contained Linux AppImage Packager, & Public v0.1 Release

- **Project Rename (`OveredV`):**
  - Renamed CMake target `ACVRecomp` -> `OveredV` (`build/OveredV` / `build/OveredV.exe`), updated launcher headers/titles (`port/acv_menu.cpp`, `run.sh`, `run.bat`), Welcome Screen notice (`port/acv_welcome.h`: `"OveredV - ACV Recompilation v0.1"` / `"OveredV v0.1...\nVibe coded sorcery, I make no guarantees.\nMind the dust."`), `LICENSE`, `README.md`, `docs/setup-guide.md`, and `.gitignore` (`*.AppImage`, `AppDir/`).
- **Single-File Linux AppImage Packager (`scripts/build_appimage.sh`, `.github/workflows/ci.yml`):**
  - Added clean-room `./scripts/build_appimage.sh` that stages `build/OveredV`, `scripts/rap2rifkey.py`, bundled non-base shared libraries (`libvkd3d*`, `libglslang*`, `libSPIRV*`, `libSDL2-2.0.so.0`, and `libSDL3.so.0` when `sdl2-compat` references it), an original procedural 256×256 PNG icon, validated `OveredV.desktop`, and a portable `AppRun` supporting sibling `gamedata/` + `.AppImage.home` + `gamedata/acv_paths.env` + `kdialog`/`zenity` error dialogs, then builds `OveredV-x86_64.AppImage` (`96 MB` zstd SquashFS; gitignored) via `appimagetool`.
  - Addressed all 5 read-only Codex audit findings (2 P1, 3 P2): staging-marker + path-ancestor guards before removing `--appdir`, accurate host glibc ABI floor reporting (`readelf -V`), strict `ldd` error/unresolved-lib & mandatory `libSDL3` checks without `set -e`/process-substitution swallowing, space-safe `ldd` path parsing, and in-repo destination guards + ELF/PE/SquashFS binary tracking guard in `.github/workflows/ci.yml`.
  - Verified live by launching `./OveredV-x86_64.AppImage` from `/tmp` (`RSX_PRESENT=0 SDL_AUDIODRIVER=dummy`): confirmed bundled `libSDL2`/`libvkd3d` loaded from `/tmp/.mount_Overed*/usr/lib/`, `30 FPS` render loop, and `[acv-welcome] patched 2 Welcome Screen notice string(s)`. All 10 C/C++ suites (ASan/UBSan + FMA/NO-FMA + Patch 0047), all 22 Python tests, and `acv_setup.py --check --verify-spu` (`READY`) passed.

## Update 2026-12-04 19:05 (Gemini 4 Neon): Soulbrandt-Style All-in-One Clean-Room AppImage, Native Graphical Setup Wizard, Stark ACV `"V"` Icon, Simplified README, & Experimental Online Labels

- **Clean-Room Host / Freestanding Game Module Split (`port/acv_game_{calls.h,host.cpp,title.c,module.cpp}`, `port/acv_{fps,ui_mouse,welcome}.cpp`, `port/acv_{spu,edge}_hooks.c`, `port/CMakeLists.txt`):**
  - Added `OVEREDV_SPLIT=ON` using `ps3recomp`'s built-in `PS3_GAME_SPLIT` + `PS3_GAME_FREESTANDING` (`PS3_GAME_ABI=4`, zero new `ps3recomp` patches needed): produces a `4.5 MB` clean-room `OveredV` host (zero game code) that dynamically loads a player-compiled freestanding `overedv_game.so` / `overedv_game.dll` (`0` `NEEDED` shared libs, tiny `PT_TLS` via 8-byte lazy per-thread pointers in `acv_spu_hooks.c`, single export `overedv_game_init`).
  - Resolves all 152 lifted PPU hook targets at module load (`ps3_game_title_loaded`) and bridges 13 host/SPU runtime helpers via `ps3_game_title_fn`.
- **Native ACV-Themed Graphical Setup & Recompiler Wizard (`port/overedv_setup_gui.cpp`, `scripts/overedv_builder.py`, `scripts/test_overedv_builder.py`):**
  - Built a zero-GTK/Qt/WebView native C++20 SDL2 wizard (`203 KB`, `port/acv_font.h`) with auto-detection of RPCS3, `BLUS30516` disc (`PARAM.SFO` region check), v01.03 EBOOT + `patch.bnd`, PS3 firmware (`libsre` / `libspurs_jq` SHA-256 verified), optional DLC `.rap`, optional RPCS3 save import, isolated `rpcs3 --decrypt`, live 7-step progress bar + ETA + log tail + process-group/Windows Job Object cancel, and seamless `LAUNCH OVEREDV` handoff (exit code `42`).
- **All-in-One Clean-Room AppImage & Stark White ACV `"V"` Icon (`scripts/build_appimage.sh`):**
  - Replaced the previous icon with a stark, sharp minimalist silver-white polygonal **Armored Core V `"V"`** on pure matte black (`256×256` 4×4 supersampled PNG; optional `--icon` override).
  - Updated `scripts/build_appimage.sh` to package the split `OveredV` host, `overedv-setup`, bundled runtime libraries, and clean-room Python lifters + freestanding headers into a **`9.9 MB` clean-room `OveredV-x86_64.AppImage`** (strict CMakeCache + `nm`/`readelf` clean-room check guarantees zero lifted game code inside). First launch opens the graphical Setup Wizard; subsequent launches boot straight into Armored Core V (`--setup` re-opens anytime).
- **Simplified `README.md`, Experimental Online Labels, & Codex Round 8 Audit:**
  - Simplified `README.md` into a concise player-first guide and labeled Online multiplayer `(Experimental)` across `port/acv_config.cpp`, `port/acv_menu.cpp`, `README.md`, `docs/setup-guide.md`, and `docs/03-boot-status.md`.
  - Addressed all 16 read-only Codex audit findings (0 P0, 3 P1, 13 P2): split-host `CMakeCache` + symbol verification in `build_appimage.sh`, thread-isolated lazy TLS pointers in `acv_spu_hooks.c`, Windows `game_libc_kernel32.def` import lib generation, C-string escaping in `gen_prx_glue.py`, `SDL_MAIN_HANDLED` + `SDL_SetMainReady`, Windows Job Object + wide-char APIs + exact `CommandLineToArgvW` quoting + joined worker threads + `proc_mtx` sync in `overedv_setup_gui.cpp`, cross-process `DataDirLock` + unique temp dirs/files + toolkit/header/compiler cache fingerprinting + firmware SHA-256 checks + `shlex` apostrophe env parsing + `patch.bnd` discovery in `overedv_builder.py`, canonicalized `DATA_BASE` in `AppRun`, `OVEREDV_SPLIT=OFF` cache sync in `port/CMakeLists.txt`, and explicit build-tool prerequisites in `README.md`.
