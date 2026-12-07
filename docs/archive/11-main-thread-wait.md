# Main-thread wait: graphics frame completion, not a DLC-bank completion

The sampled main-thread wait is a draw-worker completion event in the ordinary
frame loop. The dump does **not** establish that this event is never satisfied:
DrawThread is still inside its callback, in a timed graphics-pacing wait, rather
than idle awaiting its next job. Sources: work/recomp/ppu_recomp_004.cpp:75381,
work/recomp/ppu_recomp_004.cpp:76978,
work/runs/run-20261107-190449.log:3296734,
work/recomp/ppu_recomp_038.cpp:144613.

## 1. Exact object and predicate

- `010EEEBC(E)` is just `01171360(E, timeout=0)`, an indefinite software-event
  wait; it contains no counter loop. `010EEEB8(W)` supplies `E=W+0xA0`.
  Sources: work/recomp/ppu_recomp_036.cpp:116874,
  work/recomp/ppu_recomp_067.cpp:142805.
- `01171360` reads `E+8` (cond ID; -1 means invalid), locks the mutex ID at
  `E+4`, and tests the signed state word `E+0xC`. A negative state means set:
  skip sleeping. Otherwise set waiter bit `0x40000000` and call syscall 107
  (`sys_cond_wait`) on `E+8`, then unlock. This is one predicate check and
  one wait, not a loop until a job counter reaches zero.
  Sources: work/recomp/ppu_recomp_037.cpp:135819,
  work/recomp/ppu_recomp_037.cpp:135836,
  ps3recomp/runtime/syscalls/lv2_syscall_table.h:69.
- `001C9C30(M)` reads worker pointer `W=*(M+0x20)`; if non-null and busy,
  waits on its event. `010BBDE0` tests the same event via `01170D1C` and
  returns true when its sign bit is clear. Thus the completion predicate is
  `(*(u32*)(W+0xAC) & 0x80000000) != 0`, not `M+0x20 == 0`.
  Sources: work/recomp/ppu_recomp_055.cpp:116399,
  work/recomp/ppu_recomp_036.cpp:53281,
  work/recomp/ppu_recomp_037.cpp:135267.
- At this call site M is the singleton loaded through TOC[-0x7EAC], then
  table[-0x7F94]; initialization passes that same singleton to `001CAA08`,
  which constructs W with `010BBE20` and stores W at M+0x20. The created
  DrawThread is guest tid 19: thread subobject W+8=0x40C808F8, hence
  W=0x40C808F0, E=0x40C80990, state=0x40C8099C. Its semaphore ID 15 is
  written at W+0xB4=0x40C809A4, agreeing with the creation log.
  Sources: work/recomp/ppu_recomp_004.cpp:76972,
  work/recomp/ppu_recomp_004.cpp:83888,
  work/recomp/ppu_recomp_055.cpp:119457,
  work/recomp/ppu_recomp_036.cpp:53319,
  work/runs/run-20261107-190449.log:2209240.

## 2. Producer and completion

- `001C9C98(M)` swaps double-buffer indices M+0x10/M+0x14, builds a callable
  at W+0xC0 with M as its target, stores its pointer in W+0xBC, resets
  E with `011711A0(E,0)`, and wakes W+0xB0 via `01239DF0`.
  Sources: work/recomp/ppu_recomp_003.cpp:103269,
  work/recomp/ppu_recomp_003.cpp:103284,
  work/recomp/ppu_recomp_003.cpp:103306.
- The worker loop `010BBD30` waits on W+0xB0, invokes W+0xBC's virtual
  method +8, clears W+0xBC, then calls `011711A0(W+0xA0,1)`.
  That setter sets state bit 31 and, when waiter bit 30 is present, broadcasts
  syscall 109 on E+8 and clears the waiter bit. Completion runs on the PPU
  draw worker after its callable returns; it is not an FMOD/SPU/save/NP callback.
  Sources: work/recomp/ppu_recomp_036.cpp:53239,
  work/recomp/ppu_recomp_036.cpp:53260,
  work/recomp/ppu_recomp_068.cpp:80200,
  work/recomp/ppu_recomp_068.cpp:80244.
- The graphics callable `001CA8F8` traverses the selected buffer's 0x50-byte
  work records, executes `001C9A38` for eligible records, and finishes with
  `00237370` and `00235948`. Its completion event is set only after this
  entire callable returns. Sources: work/recomp/ppu_recomp_003.cpp:104184,
  work/recomp/ppu_recomp_003.cpp:104212,
  work/recomp/ppu_recomp_003.cpp:104217.

## 3. What stage these functions represent

- `002281A0`: application/frame loop, repeatedly calls `0022A414` and measures
  frame time. `0022A414`: per-frame orchestration, invokes `00229744`, two
  further update phases, and increments its frame counter. `00229744`: joins
  the previous graphics batch, updates graphics state under a lock, then
  submits the next double-buffered draw batch. These names describe recurring
  frame work, not a distinct “load DLC sound bank” boot stage.
  Sources: work/recomp/ppu_recomp_004.cpp:75377,
  work/recomp/ppu_recomp_004.cpp:78058,
  work/recomp/ppu_recomp_004.cpp:76978,
  work/recomp/ppu_recomp_004.cpp:76995.

## 4. Runtime hypothesis and decisive confirmation

The strongest finding is a correction to the stall premise: guest tid 19 maps
to host LWP 315529, whose stack is `00237370 -> 0117D520 -> 0120BD0C ->
011EBE10 -> ... -> sys_semaphore_wait`. `011EBE10` passes timeout 100000 us;
the pacing callback `011EBD40` increments +0x1C and posts the pacing semaphore
when it reaches +0x18. This is graphics frame pacing, not an idle draw worker.
Sources: work/runs/run-20261107-190449.log:2209242,
work/runs/run-20261107-190449.log:3296734,
work/recomp/ppu_recomp_038.cpp:144613,
work/recomp/ppu_recomp_038.cpp:144547.

The current runtime commits a cond waiter before releasing its guest mutex;
there is no demonstrated lost-cond-wakeup bug in this evidence.
Source: ps3recomp/runtime/syscalls/sys_cond.c:194.

If this **same batch** really never completes, the best local runtime suspect
is missing graphics callback/pacing progress, preventing the draw callable from
returning and therefore preventing the event Set. This is a conditional
hypothesis, not an established cause; one timed-wait snapshot cannot rank it
above a normal frame wait. The callback pump has explicit pending-event gates
and invokes registered flip/vblank handlers. Sources:
work/recomp/ppu_recomp_036.cpp:53260,
ps3recomp/libs/video/cellGcmSys.c:826,
ps3recomp/libs/video/cellGcmSys.c:837.

For confirmation, log repeated entry/return of `001C9C30` and `001CA8F8`, M's
buffer indices, W+0xBC, W+0xAC, and the IDs at W+0xA4/+0xA8/+0xB4. Use
`COND_TRACE=all`, `SEM_LR=1`, and `GCM_PUMP_DBG=1` for existing instrumentation;
repeated completed batches falsify this wait as the loading blocker. For an
isolated A/B test, force `011711A0(E,1)` once after inspecting the batch; a bare
cond broadcast does not set its predicate. No force was performed here.
Sources: ps3recomp/runtime/syscalls/sys_cond.c:279,
ps3recomp/runtime/syscalls/sys_semaphore.c:337,
ps3recomp/libs/video/cellGcmSys.c:830,
work/recomp/ppu_recomp_068.cpp:80200.
