# Dispatcher producer line: no separate kick established

Read docs/22 and docs/23 first. Source/log analysis only; no game run, build,
commit, or runtime change. The cause remains unresolved, so no 0023 patch is
justified. Citations below use repository-relative file:line. Aliases:
P = work/recomp/ppu_recomp_003.cpp;
S = work/spu-lifted/spu_0001_at_01A20380/spu_recomp.c;
G = ps3recomp/libs/video/cellGcmSys.c;
F = work/recomp/ppu_recomp_037.cpp;
L = work/runs/run-20261108-035848.log.

## Concrete address and comparison

The enclosing OPD gives r2=0x01D0E298
(work/loader/EBOOT.functions.json:11451, work/loader/EBOOT.loader.json:5).
Offline BE32 reads of work/game/EBOOT.elf yield this complete chain:

```
r2 - 0x7F78 = 0x01D06320; R32(0x01D06320) = T = 0x01BAC68C
T  - 0x7E90 = 0x01BA47FC; R32(0x01BA47FC) = Q = 0x020F0C80
Q  + 0x80  = 0x020F0D00
```

Reproduction: both addresses are in the second LOAD segment; read four bytes
big-endian at ELF offset EA-0x10000 (work/loader/EBOOT.image.json:10).
These are initialized address-table entries, not a guess from the nap EA;
the run also passes Q as the dispatcher task's first argument (L:304).
The PPU uses exactly these two dereferences (P:105473,105504).

0x020F0D00 is the producer half of the 256-byte game ring header.
Word0 is the next command insertion pointer; word3 is its own EA/backlink.
The observed 0x479xxxxx values are ring positions, not callback pointers.
The consumer pointer lives at Q+0, bounds at Q+0x10/+0x14, producer at
Q+0x80 (P:105505–105520). Words1/2 of the producer quadword are NOT the
producer/consumer pair used by this wait.

The initialization copies Q's 256 bytes to LS 0x16800 (S:2577–2589).
GETLLAR refreshes LS 0x16880 using producer word3 (S:2631–2644).
func_5454 loads producer quadword r5 from LS 0x16880 and consumer r61 from
LS 0x16800; ceq is lane-wise, but the branch tests ONLY result word0
(S:2648–2653). Thus empty means producer.word0 == consumer.word0.
func_6008 waits/acks events, repeats GETLLAR, then returns to that comparison
(S:3546–3558). No words1/2 comparison controls the branch.
On work, it fetches the command, advances LS consumer word0 by 16, and PUTs
the consumer header through its backlink (S:2669–2699).

## Writers and callbacks

One definite ordinary writer is the waiting PPU function itself:
func_001CB790 writes {0x18,0xFF,n}, lwsyncs, then stores producer+16 to
0x020F0D00 (P:105522–105545). If completion is outstanding, it publishes
another 16-byte command, opcode2, BEFORE syscall0x82/event receive
(P:105568–105580). Wrap paths publish the ring start (P:105634–105673).
The later label sleep cannot prevent these preceding publications. There
is no required frame-end SPURS signal or extra kick on this path.
Other game functions also publish this shared queue; for example
func_0047052C emits opcode7 and advances Q+0x80
(work/recomp/ppu_recomp_009.cpp:83842–83886).
No supplied writer trace attributes the three observed pointer values to
particular calls or identifies the last writer's thread. Static store sites
cannot establish that dynamic history or why it ceased.

The registered callbacks are vblank OPD0x01CD9110 and flip OPD0x01CD90E8;
second-V is NULL (L:337–340); no SetUserHandler registration appears in L.
Their ELF OPDs resolve to func_0117AB5C and func_0117AAE4 respectively.
Flip only increments object+0x20 (F:148279–148291). Vblank increments
object+0x1C and conditionally calls func_01239DF0 (F:148324–148366), whose
normal path gets/posts a semaphore via syscalls0x72/0x5E
(work/recomp/ppu_recomp_069.cpp:60023–60055). Neither callback enqueues Q.
The runtime delivers pending vblank/flip/user callbacks in G:893–923;
vblank ticking marks bit1 and outstanding flips mark bit2 (G:928–947).
This establishes delivery code, not proof of delivery at the stall; no
missing callback or semaphore release is established by these samples.

## Evidence limit and next diagnostic

Small correction to the supplied summary: nap4 DID see a change, to
0x47912B00, valid=0/changed=1 (L:433–435). The remaining sampled naps and
the lobby producer dump (L:7666677–7666685) are consistent with an idle
producer. The first16 nap logs exhaust during boot: they do not continuously
observe the lobby. A single unchanged producer line alone cannot distinguish
an empty queue, stale LS consumer, or a previously consumed completion request.
Even an empty queue plus GET==PUT does not prove that its label release ran.

For the next separately authorized run, capture the following together:
1. At the stalled func_0127DF34 call, save ctx->lr, r2, r26–r31, all256
   bytes at Q, and label B+0xFF0. LR0x1CB930 identifies the label poll;
   r27 is its requested n. Other sleep LRs identify queue-space waits
   (P:105516–105619,105634–105673). Verify the live address-table chain too.
2. Stop image2 at func_5454 entry: dump LS[0x16800:0x16900], the current
   command LS[0x16970:0x16980], pc, and reservation EA. Compare BOTH live
   header pointers with BOTH LS pointers; do not infer consumer from producer.
3. On a reproduction from before the stall, hardware-watch four host bytes
   at vm_base+0x020F0D00. Record each writer's host backtrace/thread and
   old/new BE producer, plus its newly published 16-byte command (handle
   wrap using Q's bounds). This catches scalar, vector and DMA writes.
   Correlate the last opcode0x18/label255/n with SPU consumption and FIFO
   offset0xFF0 release logging from docs/22. Preserve a rolling tail so boot
   does not exhaust the trace. Capture callback entry counters concurrently.

If live/LS consumer equals producer after that request was consumed, trace
its emitted RSX release and decoder path. If it remains pending, inspect SPU
execution/LS coherence. If no request was published, the writer backtrace
and active PPU sleep identify the earlier dependency. These outcomes select
a repair without inventing work, forcing labels, or fabricating callbacks.
