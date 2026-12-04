# FMOD round loop: the recorded stop is the host depth guard

Read-only source/log analysis, 2026-11-08; no build, game execution, or commit.
Read docs/16, 17, 18 and docs/03's 00:45 section first. Citations use current workspace lines.
L = [001836 log](../work/runs/run-20261108-001836.log),
S = [002626 log](../work/runs/run-20261108-002626.log).

**The supplied negative facts do not match these files.** L has three mixer
WAIT_SIGNAL entries (1282, 1514, 1576), but S has six (1125, 1355, 1436,
3429, 14779, 16523). L explicitly terminates image 4:

```text
L77862: [spu-depth] img=4 pc=0x11670 lr=0x10874 host_depth=2000 -- lifted call recursion, halting the SPU
L77869: [spu_workload] async image=4 RETURNED rc=0 (job ran to completion, did not loop)
```

[L77858–77873](../work/runs/run-20261108-001836.log#L77858) also shows the last
A980 PUTLLC, a real Wait EXIT, then a synthetic round-notify/SetFromSPU after
termination, another Wait EXIT, and a new Wait ENTER. Thus this log does not
demonstrate that the stated synthetic-notify exclusion was effective on that exit path.
The subsequent [L93253 BLOCKED](../work/runs/run-20261108-001836.log#L93253)
is downstream of a stopped producer, not evidence of an SPU asleep on AA80.

## 1. Work wait: immediate atomic receive or taskset WAIT_SIGNAL

[Main 0x114D0](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L17982)
calls 0x11708 with header+0x50, mask 1, mode 1 and blocking enabled.
[0x11818](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L18280)
GETLLARs the flag to LS 0x80, then 0x118C0 evaluates events/slot masks.
When bit 1 is already available, it consumes it in AUTO mode and commits via
[0x11A9C](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L18456),
with r7=0: success branches straight to 0x11C10 and returns the received mask.
No scheduler syscall is needed. If unavailable, 0x119B4/0x11A10 register a slot;
successful PUTLLC with r7=1 checks 0x12388, then
[0x11AC8](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L18471)
issues syscall 2 through the task ABI, link 0x11B04, work object AA83.
After wake, 0x11B30/0x11B9C atomically collects the pending receive and releases the slot.

This path reads MFC_RdAtomicStat, **not channel 0/SPU_RdEventStat**; it does not
implement an architectural MFC_LLR_LOST_EVENT sleep. After L's third park,
available work can take the immediate path repeatedly; there is no permanent
“after round three” mode switch. S's later parks directly disprove that rule.
Main also has a counter-only retry at
[0x11524–0x11540](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L18020).

[Taskset syscall 2](../ps3recomp/runtime/spu/spu_channels.c#L2795) calls the
runtime signal machinery; [WAIT_SIGNAL](../ps3recomp/runtime/spu/spu_workload.c#L1705)
consumes a latched task signal or parks the same host thread.
[“satisfies SPU task slot”](../ps3recomp/libs/spurs/cellSpurs.c#L294) records
pending receive bits, AUTO-clears the delivered events and signals the registered task.
Absence of another WAIT_SIGNAL therefore does not establish reservation-event waiting.

## 2. Reservation notifications and runtime naps

[spu_llar_nap_check](../ps3recomp/runtime/spu/spu_channels.c#L709) is a host
optimization after >20,000 unchanged same-line GETLLARs without intervening DMA.
It is distinct from guest rdch; [idle_wait](../ps3recomp/runtime/spu/spu_channels.c#L1793)
checks resv_valid and the snapshot, then sleeps on the channel CV for **2 ms**.
A store between predicate check and sleep can lose the CV wake because the
notifier does not hold ch_wait_lock; the timeout bounds that race, so it cannot
alone explain permanent sleep. A store between GETLLAR and the nap either
invalidates the reservation or changes the compared bytes, preventing that nap.

[ef_w16](../ps3recomp/libs/spurs/cellSpurs.c#L275) deliberately uses raw bytes
inside the reservation stripe. EventFlagSet calls ef_line_begin/end;
**ef_line_end does notify** the reserved line before releasing the stripe.
[spu_coh_notify_write](../ps3recomp/runtime/spu/spu_coherency.c#L672)
latches SPU_EVENT_LR, clears resv_valid and wakes the CV. The event remains
latched even if the SPU has not yet entered its wait. PPU
[VM_WRITE_COH](../ps3recomp/runtime/ppu/ppu_memory.h#L144) similarly locks,
stores and notifies reserved addresses. Missing notification in ef_w16 alone
is not a defect: its enclosing transaction supplies it.

For an actual guest channel-0 wait,
[spu_resv_lost_poll/ch_wait](../ps3recomp/runtime/spu/spu_channels.c#L1747)
also compares memory while resv_valid and mask 0x400 hold, with 10 ms retries.
That fallback can miss an unnotified A→B→A write; notified stores latch LR
regardless of final bytes. These are conditional limitations, not the recorded mixer stop.

## 3. Completion and PPU consumption

[Main 0x1157C](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L18057)
sets A980 bit 1 through 0x11C80: GETLLAR, OR events/handle slots, PUTLLC retry.
[0x11F4C](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L18818)
commits the line; subsequent code handles satisfied SPU slots.
The normal atomic [commit](../ps3recomp/runtime/spu/spu_channels.c#L1112)
copies LS to guest memory and notifies peer reservations. An atomwatch B4
line is printed **before** success/failure is known
([watch](../ps3recomp/runtime/spu/spu_channels.c#L1374)); count it as an attempt,
not independently as a completed round. GETLLAR's printed LS bytes are likewise pre-copy.

[spurs_ef_set_from_spu](../ps3recomp/libs/spurs/cellSpurs.c#L407) is a separate
HLE setter with a PPU CV broadcast; guest PUTLLC need not call it.
[EventFlagWait](../ps3recomp/libs/spurs/cellSpurs.c#L2275) polls the guest word
on ef_wait_timed's 2 ms ticks, so direct SPU stores need no PPU broadcast.
AUTO clear occurs only after a matching read, under the line stripe, using
the current word. The SPU setter preserves existing events except for defined
AUTO delivery to registered slots; another set is an OR, not an unconditional clear.
A same-bit second set before AUTO clear can coalesce, but the serialized
publish→wait→next-publication protocol does not require counting such edges.
An unrelated clearer/consumer could steal a bit; neither log establishes one.
Here the producer terminates, so there is no next round to observe.

## 4. Smallest justified fix and confirmation

The demonstrated stop is [spu_depth_guard](../ps3recomp/runtime/spu/spu_drain.c#L406),
which halts at default depth 2000. It is a runtime halt, not guest HALT-ASSERT.
[spu_call_done](../ps3recomp/runtime/spu/spu_context.h#L973) drains to the guest
return PC before decrementing depth: mis-rejoined returns can retain host frames.
The log proves the threshold kill, not which earlier return first retained a frame.
Smallest runtime repair: unwind/restart the host dispatcher at its saved guest PC
before this limit, preserving guest registers, LS and return links, instead of
treating host depth as task completion. Existing
[restack machinery](../ps3recomp/runtime/spu/spu_channels.c#L2498) demonstrates
the longjmp/re-dispatch mechanism; arbitrary restacking needs return-path validation.
Raising the limit merely delays the stop; changing EF wakeups does not fix it.
Confirm with image-4 per-round host-depth/guest-r1 records and a restack record
at the threshold followed by another successful A980 commit and PPU Wait EXIT,
with no image-4 RETURNED. The exact existing confirming failure lines are
L77862 and L77869 above, followed by L93253; no new run is needed to identify this kill.
