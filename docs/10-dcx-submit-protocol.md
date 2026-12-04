# DCX submit/completion protocol (read-only analysis, 2026-11-07)

The streaming submitter contains a batch event-flag wait before its next refill.
The descriptor's `0x40459201` is a tagged **32-bit counter address**, not evidence
of a byte counter. The submit helper itself does not wait for decompression.

## Checkout qualifications and complete direct-call inventory

Read `docs/07-resume.md` first. This checkout has neither an “Update 16:35”
section nor later Grok sections; its heading says 17:45 (line 1).
Its earlier counter interpretation (lines 24–26) should not override the code below.
Searching all `work/recomp/*.cpp` for `func_013642C8(ctx)` finds **zero callers**.
`func_013642C8` immediately trampolines to `func_01112C7C`; the subsequent
descriptor-building text is unreachable through that entry
(`work/recomp/ppu_recomp_042.cpp:31249–31258`).
The separately lifted `func_013642D8` starts at that descriptor body
(`work/recomp/ppu_recomp_070.cpp:68736–68749`). Its complete direct-call list is:

- `func_012C6570`: `work/recomp/ppu_recomp_040.cpp:128753`, guest LR `012C6850`.
- `func_012C7F60`: `work/recomp/ppu_recomp_040.cpp:130900`, guest LR `012C8398`.

That helper fences, locks, pushes via `func_01909260`, unlocks, and returns;
it performs no completion wait (work/recomp/ppu_recomp_070.cpp:68776–68798).

Below, `P40` means `work/recomp/ppu_recomp_040.cpp`; `P70` means
`work/recomp/ppu_recomp_070.cpp`. Address associations with the observed run
are conditional on these static paths; the queue record alone does not give caller LR.

## Streaming path: func_012C6570, object S = incoming r3

Let `B = u32[S+0x14]`. The event EA is `B+0x1900`, counter EA `B+0x1980`;
the observed pair gives B=`0x40447880`, counter=`0x40459200`.
The event mask is a halfword `1 << u32[B+0x1984]` at stack+0x80;
observed `0x0004` corresponds to index 2 (P40:128590–128605, 128741–128753).
Initialization obtains that index via `func_0123FF5C` and zeroes the counter
using **vm_write32**, not stb (P40:129531–129552).
Before each batch, it counts eligible blocks into r24 (the block-count loop
increments it), then does `vm_write32(B+0x1980, r24)`
(P40:128628–128655; alternative format loop P40:129014–129040).

Before submit, r8=`B+0x1980`, r9=`B+0x1900`, r10=the halfword mask.
The block metadata word's low bit is extracted by `ppc_rldicl(r11,0,63)`
and stored as a **u64** at caller stack+0x70 (P40:128741–128753).
The helper reads its low u32 at new-stack+0x124 (old-stack+0x74), ORs it
into r8, and stores that combined word at descriptor+16
(P70:68741–68759). Thus `0x40459201 = 0x40459200 | 1`.
The PPU initializes the aligned u32, never the byte at the tagged address.

Input r4 is `u32[S+0x24] + blockCompressedOffset - u32[S+0x3C]`;
output r6 is `u32[S+0x28] + u32[S+0x38]` (P40:128728–128751).
The refill helper `func_012C6348` reads through the stream object's virtual
slot +0x10 with r3=`u32[S+0xC]`, r4=`u32[S+0x1C]+preservedBytes`,
r5=`u32[S+0x20]-preservedBytes`; it publishes S+0x1C as S+0x24
and updates available bytes (P40:128409–128438;
separate entry `work/recomp/ppu_recomp_069.cpp:134180`).
This is the lifted stream-read operation that fills the staging allocation;
its concrete virtual target is not resolved here, so calling it a DMA or
direct memcpy would be unsupported. There is also an explicit compaction
copy `func_0016C458(dst=S->buffer, src=buffer+consumed, n=remaining)`
before that read (P40:128451–128477).

After submit it advances output bytes, compressed consumption, block index,
and submitted count, then loops to submit more blocks from the current input
window (P40:128755–128782). It does **not** poll the counter between pushes.
At batch end it checks eligible count == submitted count, then tests the
“submitted work” value r3 and branches to `loc_012C6B14` when nonzero
(P40:128784–128791; r3=1 after push at 128771). There it calls:
`func_01909140(B+0x1900, &stack_halfword_mask, 1)` and checks return == 0;
then `func_01909160(B+0x1900, u16(1 << index))`, again checking zero
(P40:128950–128972). These are EventFlagWait and EventFlagClear,
NIDs **0x373523D4** and **0x4AC7BAE4**, respectively
(`work/recomp/ppu_recomp_054.cpp:89683–89690`).
Success resumes `loc_012C68DC`, updates consumption, and, if blocks remain,
goes through `loc_012C65DC` to `loc_012C6A94`, which calls the refill helper
and returns to `loc_012C65F0` (P40:128795–128821, 128915–128943).
There is no semaphore/condition wait or counter spin in this completion path.
The wait is already in the immediate caller; no higher caller is needed to find it.

## Other submitter: func_012C7F60

This path accepts compressed input in incoming r6 (saved r27), output in r4
(saved r21), and gets a flag index with `func_0123FF5C`
(P40:130635–130640, 130688–130693, 130706–130707).
It writes block count using **vm_write32** through `u32[object+0x10]`,
builds halfword mask `1 << index`, and submits each block with
r8=`u32[object+0x10]`, r9=`u32[object+0xC]`, compressed r4=input+offset,
output r6=current output; the same metadata low bit supplies the tag
(P40:130825–130837, 130883–130900).
After advancing output and looping over blocks, it calls the same wait with
mode 1, then clears the original mask, before taskset cleanup and return
(P40:130902–130908, 130930–130945, 130946–130998).
It neither refills the streaming buffer nor spins on the counter in that loop.

## Exact runtime condition to check

For the observed streaming addresses, the wait needs event bits satisfying
`(u16_events(0x40459180) & 0x0004) == 0x0004`, and a successful return (0).
Mode 1 is AND (`ps3recomp/libs/spurs/cellSpurs.h:62–63`); the runtime reads
the mask with vm_read16 and checks that predicate
(`ps3recomp/libs/spurs/cellSpurs.c:2235–2247, 2279–2284`).
The aligned counter initially contains the batch's eligible-block count;
the PPU code shown does not require a direct counter read of zero to proceed.
Check counter completion at **0x40459200**, tag handling, flag bit 0x0004,
and whether Wait really blocks until completion before the next stream read.
Multiple pushes alone are permitted within a batch; they do not prove a missing wait.
The run contains shared-source records at lines 1195457, 1195582, 1195598
(`work/runs/run-20261107-181134.log`, inspected by grep only).
This static trace establishes the intended gate, not why this run crossed it early.
