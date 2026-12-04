# Dispatcher wakeup: source analysis and bounded diagnostic

Read docs/22-lobby-main-poll.md first. No game runs or commits were made.
Aliases (all citations are repository-relative file:line):
S = work/spu-lifted/spu_0001_at_01A20380/spu_recomp.c;
P = work/recomp/ppu_recomp_003.cpp;
C = ps3recomp/runtime/spu/spu_channels.c;
H = ps3recomp/runtime/spu/spu_helpers.h;
K = ps3recomp/runtime/spu/spu_coherency.c;
M = ps3recomp/runtime/ppu/ppu_memory.h;
I = ps3recomp/include/ps3emu/ppu_lift.h;
V = ps3recomp/runtime/ppu/ppu_loader.cpp;
W = ps3recomp/runtime/platform/win32_compat.h;
L = work/runs/run-20261108-034342.log.

## Address and protocol

func_6008 is the empty command-ring wait, not the label-release emitter.
Its exact EAL is preferred_word(shlqbyi(rotqbyi(r5,8),4)), i.e. r5.word3;
the runtime aligns this to 128 bytes (S:3546–3558; H:302–306; C:1403).
r5 is the quadword loaded from LS 0x16880 by func_5454 (S:2648–2653),
not a constant address and not necessarily the PUTLLC warning address.
Thus the exact line is BE32(LS[0x1688C]) & ~127u.
The initialization copies a 256-byte queue header into LS 0x16800
(S:2577–2589); 0x16880 is its producer half. In queue terms the expression
is (the cached R32(Q+0x8C)) & ~127u: a header backlink naming the producer
line, expected to be Q+0x80. A concrete Q/LS dump is still needed to verify
that backlink at the stall; the supplied PUTLLC warning does not establish it.

The guest compares producer word0 at LS 0x16880 with its consumer word0
at LS 0x16800. Equality branches to 6008; inequality performs PUTLLUC 0xB4,
fetches the command at the consumer pointer, advances consumer by 16,
and DMA PUTs its 16-byte header through the consumer header's word3 backlink
(S:2648–2705). It waits for producer != consumer, not an incrementing kick
counter. It sets event mask 0x400 (reservation lost), does GETLLAR 0xD0
into LS 0x16880, reads atomic status, and compares (S:2631–2653).
6008 first reads event channel 0, acknowledges r6, then GETLLARs again
(S:3546–3558). This event read and the runtime-inserted GETLLAR nap are
separate waits. The emitter examples remain S:309–337,1792–1825.

PPU func_001CB790 writes {0x18,0xFF,n}, executes lwsync, then publishes
Q+0x80 using vm_write32, a plain scalar store (P:105522–105545).
If the label is outstanding, it also queues opcode 2 and publishes Q+0x80
again (P:105568–105579). The subsequent syscall 0x82 is
sys_event_queue_receive, a receive, not an SPU notification
(P:105573–105580; ps3recomp/docs/SYSCALLS.md:321).
There is no stwcx/stdcx, stvx, cellSpursSendSignal, or outbound signal/event
call between these publications and the label sleep (P:105522–105619).
The reservation-lost notification is supposed to follow from the store itself.

## Why a missed wakeup is not yet established

vm_write32 uses VM_WRITE_COH (V:2241–2253; M:144–156): for a reserved
line it locks, writes, notifies, unlocks. The lifted inline scalar fast path
rejects reserved lines and falls back to that writer (I:180–187,235–243).
The notifier clears resv_valid, ORs SPU_EVENT_LR, and wakes the CV
(K:672–713). A missing coherent vector store is a real general limitation:
stvx/stvxl and dcbz emit raw memcpy/memset (ps3recomp/tools/ppu_lifter.py:
2443–2450,2543–2548). M supplies scalar helpers, not those lifted vector
stores. This does not implicate the scalar Q+0x80 publication.

spu_llar_nap_check compares successive reservation snapshots after GETLLAR;
20001 identical reads without DMA work trigger a nap (C:713–737).
Both lean and full GETLLAR paths refresh the snapshot before checking
(C:647–710,1004,1408–1413). idle_wait compares LIVE memory against the
snapshot and makes ONE 2 ms CV wait on EACH invocation (C:1804–1852).
The Linux shim computes a new deadline on every call (W:559–578).
There is no one-shot timeout that must be re-armed. A write after GETLLAR
may leave that one LS read old, but the next GETLLAR refreshes it.
Channel-0 waits separately compare live memory to raise LR and re-poll every
10 ms (C:1767–1785,1856–1888). Raw stores can miss A-B-A events, but a
persistently advanced producer should be detected by either polling path.

The held-reservation warning means live memory differs from the GETLLAR
snapshot during a no-op PUTLLC attempt (C:1422–1446). The lean path clears
the reservation and falls back; the full path returns atomic failure rather
than overwriting changed data (C:1117–1160). The next guest GETLLAR can
retry with fresh data. Counts are cumulative across runtime attempts, not
proof that one operation never succeeds. Warnings already reach 8192 before
MainLobbyScene, then 16384 afterward (L:2001301,2850262,2881072).
They do not identify func_6008's EA or prove an endless failure loop there.

## Implementation and validation

The supplied drained FIFO and label=6001 establish an upstream dependency;
they do not yet identify which runtime wake mechanism failed. Implemented
ONLY the requested diagnostic in C:1806–1852, patch 0022. The first 16 image-2
nap calls globally log EA, snapshot/live-before/live-after first 16 raw bytes,
elapsed microseconds, CV notification vs timeout/error vs predicate already
changed, reservation validity and full-line difference after the wait.
A CV notification can be unrelated/spurious: it is not attributed to a writer.
The elapsed time includes lockstep/lock overhead. Logs can exhaust during boot;
absence of later messages says nothing about lobby progress. No env is needed.

ninja -C build passed (existing unused-variable warnings); pgrep -x ACVRecomp
was empty immediately before it, with a 15 s / 15 minute polling gate installed.
Fresh detached worktree at 9ff4bd239f6c22ec03efc3fc0de52993ded21fbc plus indexed
0001–0021 generated only the new C hunks. 0022 apply-check and application
reconstructed all 1,156 runtime files byte for byte. Worktree removed.
Live diagnosis remains unverified; no speculative runtime repair was applied.
