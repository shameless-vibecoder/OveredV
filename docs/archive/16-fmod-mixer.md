# FMOD mixer: overlay rejoin loop (2026-11-07)

Static analysis only; no build or execution. Log L below is
`work/runs/run-20261107-222911.log`, inspected with grep/rg only.
Sources and line numbers refer to the current workspace, including generated files.

## 1. Image numbering changes the diagnosis

Extracted image **0003**, `spu_0003_at_01AA1200`, is runtime **image=4**.
Runtime image=3 is extracted 0002, the copy task: see
[registry](../work/spu-lifted/spu_workloads.c#L71) (lines 71–76).
Thus grepping `image=3` alone diagnoses the wrong worker.
The separate `work/spu0003.dis` is not an address oracle for this lift:
its 0x3758 is `rotqbyi`, whereas the image=3 log reports a syscall link there;
use the registered generated C and live LS bytes for this run.

Exact first records and whole-log counts:

```text
L3421 (209): [spu_workload] dispatch HIT (async) fp=0x20077316E9A855D4 args=0x00000000 image=3 -> spawning thread
L3433 (209): [taskset] built SpursTasksetContext image=3 taskset=0x47911000 task=0
L3445 (21): [spu] SPURS taskset syscall num=0 (raw=0x0 args=0x000027C4) image=3 link/r0=0x03758 wobj@2FDC=0x00000000
L3446 (209): [spu_workload] async image=3 RETURNED rc=0 (job ran to completion, did not loop)
```

The context count covers five tasksets: 47911000:85, 47C85180:1,
47C8CA00:38, 47C8E380:49, 47C98F00:36; all task=0.
L3420 gives the first copy-task ELF entry EA=0x1A43B80.
There are **zero** `[spu] img=3` records. The 21 syscall diagnostics are capped;
209 matched dispatches/returns do not establish 209 uncapped syscall traces.
EXIT num=0 calls `spu_halt()` (a runtime longjmp, not a guest HALT instruction),
so rc=0 does not prove an ordinary C return: [channels](../ps3recomp/runtime/spu/spu_channels.c#L2710).
These are one-shot create/exit jobs, not periodic mixer dispatches.

The actual mixer has **one dispatch, zero RETURNED records**, three logged
WAIT_SIGNAL calls, and remains present in the all-thread samples:

```text
L1402: [cellSpurs] CreateTaskset() ea=0x49320600 spurs=0x02032100 (real BE layout)
L1435: [cellSpurs] CreateTask(id=1, entry=0x1ab1200, arg=58000000 49308C34 49308B00 01D7AC00 ctx=0x49353080 lsp=03FFFFFF FFFFFFFF FFFFFFFF FFFFFFFF)
L1437: [spu_workload] dispatch HIT (async) fp=0x282AFCE5EA4F7FA9 args=0x49353080 image=4 -> spawning thread
L1452: [taskset] built SpursTasksetContext image=4 taskset=0x49320600 task=0
L1458: [spu] SPURS taskset syscall num=2 (raw=0x2 args=0x00000000) image=4 link/r0=0x11B04 wobj@2FDC=0x01D7AA83
```

`id=1` is the printed HLE handle; guest task bit/index is 0.
CreateTask publishes TaskInfo, captures taskset/index and starts an async host
thread ([cellSpurs.c](../ps3recomp/libs/spurs/cellSpurs.c#L1178), lines 1178–1268).
The worker builds LS context at 0x2700 and supplies the task ABI
([workload](../ps3recomp/runtime/spu/spu_workload.c#L1021)).
Its registered LS entry is 0x3070, then 0x30D4 calls main 0x110C8.
PPU flag signals resume this same thread; they do not dispatch a new mixer job.

## 2. Main-memory protocol

In [mixer C](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L17635),
0x110C8 extracts task arg word 3 and first GETs **128 bytes from EA 0x01D7AC00
to LS 0x39E00**, tag 1 (MFC command 64). This is the configuration/control
header, not the context-save allocation 0x49353080.
The PPU initializer `func_000AE3B8` writes that header at global B+0x2700,
where B=0x01D78500, before creating the task
([PPU](../work/recomp/ppu_recomp_055.cpp#L26685), lines 26685–26795).
It supplies block sizes 0xC0/0x160, channel count 8, data pointers,
two atomic work counters at B+0x2380/+0x2400, and three event flags:

| Header offset | EA | Role |
|---|---|---|
| +0x38 | 0x01D7A980 | SPU→PPU completion A |
| +0x3C | 0x01D7AA00 | SPU→PPU completion B |
| +0x50 | 0x01D7AA80 | PPU→SPU work notification |

L1430/1432/1444 initialize these as directions 1/2/1 respectively;
this agrees with `work/gdb-flags.gdb:2–7`.
The mixer consumes the two counters with GETLLAR/decrement/PUTLLC in
0x124C8/0x12520 ([mixer](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L19265)).
Main 0x1154C processes A/B work, then sets A bit 1 at 0x1157C;
B gets its returned mask, or 0xFFFF when the result is zero, at 0x1159C.
When idle, 0x114D0 calls event wait 0x11708 on header +0x50, mask 1;
the logged syscall parks on AA80 (low bits in AA83 are argument flags).

Concrete PPU publication: `func_000AE040` writes the audio ring index at
B+0x2300, increments counter B+0x2380 atomically after sync/isync,
optionally sets B+0x2580 bit 1, then waits on B+0x2480 bit 1
([PPU](../work/recomp/ppu_recomp_055.cpp#L26367), lines 26367–26443, 26520–26526).
The header also points to command/data areas B+0x2780, +0x27A0, +0x3400;
their complete record formats are not established here.
Taskset HLE **already handles** park/resume and event-slot signalling:
L2538 satisfies slot 0, L2542/2543 observes signal and resumes.
It cannot replace FMOD command execution, DSP output or result masks with a
round-complete notification. Synthetic completion is not the missing scheduler service.

## 3. First demonstrated failure: stale/empty overlay lift, not a dead task

```text
L2545 (1): [spu-smc] microstep img=4 pc=0x148C8 word 0x3EC10085 not in the microstep set -- handing to the interpreter (steps=4)
L2546 (1): [spu] img=4 branched into unlifted LS 0x15AE0 (lr=0x090A4) -- ending the job
L2550 (1): [spu] img=4 interpreting unlifted LS 0x15AE0 (runtime-loaded code)
L2551 (8): [spu] drain-resume return_pc=0x090A4 at lifted entry 0x14994 img=4 depth=5 ovl=0
```

The latter diagnostic is capped at eight globally. “ending the job” is misleading:
the enabled interpreter branch follows that message ([channels](../ps3recomp/runtime/spu/spu_channels.c#L3319)).
No null-DMA (`[nulldma]`), unsupported-interpreter, guest halt or stop termination
is recorded for this mixer. The microstep miss is a supported handoff, not fatal.
The first demonstrated loss of forward progress is rejoin at **0x14994**:
its [lifted function is empty](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L21505)
and nevertheless registered (line 22940). Interpreter rejoin accepts lookup
success ([interp](../ps3recomp/runtime/spu/spu_interp.c#L408)); drain repeatedly
redispatches that unchanged PC ([drain](../ps3recomp/runtime/spu/spu_drain.c#L533)).
Main's DSP indirect call loads node+0x94 and calls it with LR=0x90A4
([mixer](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L7333)).
After `SAMPLE all threads` L10350546, L10350915–10350929 still places the mixer
inside that call/drain chain. PPU waits appear at L10350754–10350764 and
L10350904–10350910; main's FMOD poll chain is L10350980–10350986.
This supports an overlay rejoin livelock; it does not prove every live plugin byte correct.

No null descriptor owner can be identified from this log. Runtime comments about
`a1[140]/[141]` and `sub_48420C` are older title-specific probes
([cellSpurs.c](../ps3recomp/libs/spurs/cellSpurs.c#L1222)), not ACV provenance.
`LBP_SKIP_NULL_DMA` zeroes near-null GETs; `SPU_DSP_IMAGE_EA` substitutes an imported
image source ([DMA](../ps3recomp/runtime/spu/spu_dma.h#L573), lines 573–678).
Neither knob demonstrates that ACV's PPU omitted a DSP/codec descriptor.

## 4. Ranked next experiments (proposals only)

1. Extend live-code eligibility beyond policy image 100 to this mixer's loaded
   plugin region; reject empty lift entries and validate resident bytes before
   both interpreter rejoin and indirect/drain dispatch. Preserve genuine main
   return 0x90A4. Add `[fmod-overlay] reject-lift pc=14994` and
   `[fmod-overlay] returned pc=090A4`; both, followed by another WAIT_SIGNAL,
   confirm escape from this loop. Lookup-only changes are insufficient because drain uses raw lookup too.
2. Add a bounded no-progress diagnostic to drain, recording PC, live opcode,
   selected function, r0/r1 and status. `[fmod-drain] unchanged pc=14994`
   confirms the mechanism; do not silently skip the instruction or invent a return.
3. Suppress synthetic round notification for A980/AA00 while validating the real
   path; retain ordinary slot wakeups. Add `[fmod-complete] flag=01D7A980 bits=0001 source=spu`
   (and AA00 with result mask). Require these before declaring the protocol repaired.
4. Only if null GETs then appear: instrument DMA source provenance and PPU stores
   to the actual descriptor field. `[fmod-null] ea=0 node=... field=... writer=...`
   must identify the owner before repairing its PPU producer; never guess it from older comments.
