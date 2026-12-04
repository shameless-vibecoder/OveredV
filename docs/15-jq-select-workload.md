# JobQueue select-workload call (2026-11-07)

Read-only analysis after reading docs/14 and docs/05's patch-0017 section.
No build, execution, runtime edit, or commit. Log inspected with grep only.
RPCS3 references below are inspected local sources in
`/tmp/acv-rpcs3-modules/`, not recollection or a verified current upstream revision.

## 1. Target field and the apparent +4

At 0x5F30 the PM loads the quadword at **LS 0x1E0** into r4, saves its
incoming r3 pointer in r80, sets r3=1, rotates the loaded quadword by four
bytes into r2, then executes `bisl r0,r2` at **0x5F50**, linking to 0x5F54.
Thus the target is the big-endian word at **LS 0x1E4**, context offset
**0xE4** relative to the kernel context at LS 0x100. There is no target +4
addition in this sequence. [PM](../work/spu-lifted/jq_pm/spu_recomp.c#L6346)

That field is **selectWorkloadAddr**. Offset 0xE0 is exitToKernelAddr;
offset 0xE8 starts moduleId, not another selection pointer. RPCS3's
`cellSpurs.h:1197–1218` confirms this layout; it has no selectWorkload2Addr
there. The runtime writes 0x9C0 and 0x9D0 at LS 0x1E0/0x1E4 respectively.
[Context construction](../ps3recomp/runtime/spu/spurs_policy.c#L130),
[constants](../ps3recomp/runtime/spu/spu_context.h#L449).
Entry r3 is the context pointer; r4 is workload data, not a second context
pointer. `cellSpurs.c` passes PM/data/wid/lane to this constructor.
[Worker handoff](../ps3recomp/libs/spurs/cellSpurs.c#L1834),
[Sony ABI setup](../ps3recomp/runtime/spu/spurs_policy.c#L150).

**The halt does not prove the PM branched directly to 0x9D4.** The interpreter
rejoins only at a stop_lsa or a lifted lookup hit, even when the live-code
predicate is false. These synthetic service addresses have no lifted body.
It can therefore interpret the zero at 0x9D0 as `stop 0`, setting PC to
**next = 0x9D4** and status STOPPED_BY_STOP. Subsequent dispatch sees another
zero at 0x9D4 and prints “synthesised stop”. This explains the observed +4
without a second Sony entry or a differently populated field.
[Rejoin test](../ps3recomp/runtime/spu/spu_interp.c#L402),
[STOP advances PC](../ps3recomp/runtime/spu/spu_interp.c#L318),
[synthetic-stop detection](../ps3recomp/runtime/spu/spu_channels.c#L3283).
The log records PC=0x9D4, LR=0x5F54, r3=1, status=2, not the original target
or LS field value: [log](../work/runs/run-20261107-212725.log#L914243).
This is a source-supported explanation, not an instruction trace proving it.

## 2. Sony selection/poll return ABI versus HLE

RPCS3 `cellSpursSpu.cpp:261–268,437–442,445–452,610–615` implements both
kernel selectors: input preferred-word r3 is **isPoll** (1 for polling,
0 for kernel selection). Return is a packed preferred doubleword in **r3**:
high word = selected workload ID, next word = poll-status bits. In this
runtime's indexing that is r3._u32[0]=wid, r3._u32[1]=status; **not r4**.
Polling evaluates scheduling/preemption conditions; it is not module exit.
RPCS3 `cellSpursModulePollStatus` (`:97–121`) sets isPoll=1, extracts status,
and returns whether the selected ID differs from wklCurrentId.

The PM independently proves that convention: after 0x5F54 it preserves r3
in r5, rotates r3 by four bytes and stores that word through the saved
optional pointer, then compares r5's preferred word against LS 0x1DC
(wklCurrentId), returning 0 if equal, 1 otherwise.
[PM result decoding](../work/spu-lifted/jq_pm/spu_recomp.c#L6356).
The observed r3=1 is the **input isPoll**, not evidence of selected wid=1.

The HLE instead counts polls, computes status=0 (or 1 at YIELD_AFTER), puts
**status alone in r3's first word**, clears the other words, and returns to
r0. That confuses workload ID with status and loses the actual status word.
[Interceptor](../ps3recomp/runtime/spu/spu_channels.c#L3085),
[register helper](../ps3recomp/runtime/spu/spu_context.h#L825).

## 3. Smallest justified runtime repair

Hand policy-mode kernel service PCs back from the interpreter **before
stepping** them, dispatching 0x9D0 and 0x9C0 through their existing intercepts.
Merely excluding <0xA00 from live-code detection does not create this handoff.
Return RUNNING state, not the STOP state left by executing the empty stub.
For Sony polling, return current wid in r3 word 0 and poll status in word 1,
then resume r0=0x5F54. To force the wrapper to report a switch at the yield
threshold, also return a different selected ID; status alone cannot make
its ID comparison true. Full scheduler selection remains beyond this shim.

An alias at 0x9D4 alone masks an already executed STOP and retains the wrong
return ABI. No inspected evidence justifies distinct Sony stub addresses.
During inspection, an external edit added a +4 alias to the interceptor and
image-2 guard; the return packing remained unchanged. This analysis made
neither edit. The logged run and initial source read used exact 0x9D0 matching.
