# FMOD mixer DMA assert (2026-11-08)

Static analysis; no build/game execution. Logs inspected with rg only.
Read docs/16 and the last three sections of docs/07 first.
Below, S = [mixer lift](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c),
P = [PPU lift](../work/recomp/ppu_recomp_055.cpp); line numbers are workspace lines.

## 1. The failing invariant

The containing routine starts at **0xAFF0**, not 0xB1B0. It restores a node's
PPU-facing state with 0xFBE0, optionally PUTs its working data, then GETs the
next node/control record into LS 0x39460 and its data into the working buffer.
See [S:9941–10165](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L9941).
At **0xB23C the instruction is `heqi r4, 0`**: halt if the preferred signed
word of r4 equals immediate zero. It does not test r3 against -1.

At [S:10074–10124](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L10074),
let N = word at *r81 (the current LS node), H = its address-valued field +0x50,
K = LS[0x39D50], and Z = LS[0x39CE0]. The code computes H-K using bg/shufb/sfx,
then requires all of:

- destination 0x39460 aligned to 16 bytes;
- size Z aligned to 16 bytes and unsigned Z <= 0x4000;
- low address word of H-K aligned to 16 bytes.

The intended DMA is GET, tag 1, size Z, EAH=r32, EAL=r31, LSA=0x39460.
Both dumps have Z=r30=0xC0, r7=1, r36=1, but r31=0xFFFFFFF8,
r38=8, r35=0, hence r4=0. **Only source alignment fails.**
r32=0xFFFFFFFF is the subtraction's upper word; this is an address underflow,
consistent with a zero address operand minus 8, not a negative work counter.
K=8 is configuration: header +0x0C -> LS 0x39D50; header +0x04 -> Z=0xC0
([S:17717–17746](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L17717),
[P:26700–26720](../work/recomp/ppu_recomp_055.cpp#L26700)).
The dump lacks full vectors, so it cannot independently reconstruct every input bit.

**r3=0xFFFFFFFF is incidental.** LR=0xB044 identifies the call to 0xFBE0.
With saved r80=1, that routine takes its nonzero-mode early return after
`r3=shufb(LS[0x39D90], node[+0x10], cwd(sp,4))`; B044 through B23C
never assigns r3. Thus it is a leftover merged quadword, not a lookup result
([S:16034–16046](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L16034)).
0x39D90 caches a prior node +0x14 word during 0x101A8's pointer relocation
([S:16495–16532](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L16495)).

## 2. What the stack is processing

The chain entries are **return addresses**, not command IDs:

- 0x1157C: main calls 0x10958 for A work; only after return does it signal A980
  ([S:18041–18063](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L18041)).
- 0x10958 GETs the ring-index word and an eight-byte timing value; 0x10A58
  calls 0x3370 with the mixer context and buffer, chunk limit 256
  ([S:17048–17135](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L17048)).
- 0x3370 GETs the root record from the task's argument-word-2 EA, then iterates
  audio chunks, using 32-byte-stride output records; it calls 0x87D0 with
  return 0x3518 ([S:316–406](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L316)).
- 0x87D0 works through the mixer node graph; the halt's *r81 is LS 0x14620.
  At 0x9668 it calls 0xAFF0 with stack slots holding node/data pointers and
  mode `r88 xor 1`, returning to 0x969C
  ([S:7811–7828](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L7811)).

This is the A audio-mix/node traversal, not evidence of a particular numeric
PPU command opcode. The offending input is the current node's **+0x50 address
field**, observed at LS 0x14670, together with header +0x0C=8.
Its exact originating dynamic main-memory node EA/PPU writer is not in the
halt dump; assigning it to B+0x2780 or a particular voice would be speculation.
The PPU supplies the root EA in task argument word 2 and the header in word 3
([P:26830–26846](../work/recomp/ppu_recomp_055.cpp#L26830)); the log prints
49308B00 / 01D7AC00. Root provenance alone does not identify every traversed node.

## 3. Premature completion is plausible, not proved

run-20261107-235838.log:17457–17461 and run-20261107-233017.log:928798–928803
show the identical failure and worker termination. A nearby forced wait is
not a memory-write trace and does not establish causation across host threads.
Nevertheless faking A980 violates the lifetime barrier protecting this work.

After wait return, func_000AE040 calls 0xAB98C on system +0x10AC/+0x10B0,
advances the system's 64-bit time at +0x9150 by +0x464, updates another time
accumulator, and calls 0xAB62C. It tests the shared ring index and may loop:
increment/wrap B+0x2300, call 0x57D1C, call 0xAB9CC on those two objects,
optionally call 0xB8E30, then publish another atomic counter increment and
work notification ([P:26387–26526](../work/recomp/ppu_recomp_055.cpp#L26387)).
This permits ring/time changes and subsequent FMOD state preparation while the
SPU still uses the prior round. These lines do **not** directly demonstrate a
store to the failing node +0x50 or overwrite of B+0x2780/+0x27A0/+0x3400.

## 4. Recommendation and boot boundary

Remove **01D7A980** from SPURS_EF_FORCE_EA; ensure global SPURS_EF_FORCE is unset.
Also exclude A980 from synthetic taskset round notification when checking real
completion (the older run logs round-notify/SetFromSPU immediately after halt).
Increasing the timeout merely reduces the race opportunity.
There is no demonstrated pre-task boot requirement for the A980 fake:
the mixer explicitly sets its startup acknowledgement at 0x11378/0x11380
([S:17826–17840](../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L17826)).
The failing run creates/dispatches image 4 at lines 1415/1421 and its first
A980 wake is waits=0 at 1442; the first forced pattern is only at 2804.
This does not establish that AA00's separate path is repaired.

If the assert survives real-only completion, the concrete remaining defect is
an invalid node +0x50 address (or incorrect node relocation/state restoration).
No supplied evidence identifies a wrong interpreted-plugin return or a missing
opcode as its cause. Do not suppress the assert or substitute an index for -1;
the next discriminating evidence is that field's DMA source and PPU writer.
