# Lobby main-thread poll: source analysis

Read first: docs/07-resume.md:367 and docs/21-lobby-black-screen.md:1.
Only source reads and log greps were used; no build, execution, or runtime changes.
Abbreviations: P = work/recomp/ppu_recomp_003.cpp;
G = ps3recomp/libs/video/cellGcmSys.c;
R = ps3recomp/libs/video/rsx_commands.c;
D = ps3recomp/libs/video/rsx_d3d12_backend.c;
L = work/runs/run-20261108-032906.log;
S = work/spu-lifted/spu_0001_at_01A20380/spu_recomp.c.

## 1. Exact polls and the limit of the samples

The completion poll is **GPU label 255**, not a report, FIFO GET, or flip status.
However, func_001CB790 contains FIVE usleep call sites: the supplied backtraces
without guest LR/registers or host instruction mapping do not identify which one
is executing. All six have the same host return PC 0x5555567f0557
(L:7611850,7665743,7720014,7774703,7830114,7886184).
Thus “6/6 in this function” does not alone prove “6/6 polling label 255.”

Define R32(a)=vm_read32(a), T=R32(r2-0x7F78),
Q=R32(T-0x7E90), A=R32(R32(T-0x7FB8)+0x77C).
These expressions follow P:105473,105499–105506.
The function snapshots n=R32(A+0xAD0), enqueues a 16-byte game command
{0x18,0xFF,n,...}, advances Q's producer pointer at Q+0x80,
and increments A+0xAD0 (P:105522–105545).
It calls func_01908F00(0xFF), which is HLE NID 0xF80196C1
(work/recomp/ppu_recomp_054.cpp:89593), cellGcmGetLabelAddress (G:3688).
The returned address is B+0xFF*0x10 = **B+0xFF0**, B=VM_HLE_INJECT_BASE;
B defaults to 0x20000000 (G:238,444–445,3440–3446).
The loop at guest 0x001CB928 sleeps 30 us and reloads R32(B+0xFF0),
continuing while **unsigned n > label**; success is **label >= n**, not equality
(P:105610–105619). The sleep wrapper issues syscall 0x8D
(work/recomp/ppu_recomp_040.cpp:33673–33685).

Other sleeps poll the game's queue consumer pointer R32(Q), not RSX GET:
- 0x1CB820: wait while R32(Q)==old_producer+0x10 (P:105510–105520).
- 0x1CB8A8: same condition for the second slot (P:105556–105566).
- 0x1CB970 / 0x1CB9B4: wrap-space wait; success requires consumer >= old
  producer AND consumer != R32(Q+0x10) (P:105634–105650,105657–105673).
These slots use game opcodes 1 (wrap), 2, and 0x18; Q+0x80 is a producer
pointer, Q+0x10/+0x14 are ring bounds. This is a game queue, with SPU
consumption the likely dependency, not a GCM control-register layout.

## 2. Who satisfies the completion

The PPU queues a label request to the dispatcher; RSX execution of the resulting
semaphore release must ultimately publish n to label 255. An SPU creating FIFO
words is not itself evidence that those words were consumed.
The dispatcher demonstrably builds **0x00041D6C / 0x00041D70** packets and
pre-swaps bytes 0 and 2 of their value (S:309–337,1792–1825).
Those particular examples use offset 2064=0x810; they prove the emission mechanism,
not that the outstanding label-255 request reached that emitter.
Boot confirms actual label-255 releases: offset FF0, raw 00010000 stored 1,
then 2 through 7 (L:429–435,461–462,2275,2366,2479).
Neither a flip nor an SPU queue acknowledgement directly satisfies this label poll.

Method numbering correction: this runtime uses NV406E OFFSET **0x64**,
ACQUIRE **0x68**, RELEASE **0x6C** (G:2134–2175), not offset/release 0x6C/0x70.
NV4097 offset is **0x1D6C**, back-end release **0x1D70**; texture release is
0x1D74 (R:490–521). There is no 0x1D80 back-end label handler in R.

## 3. Runtime execution and missing writes

NV406E release immediately vm_write32s B+(offset&0xFFFF), after GCM_RSX_SYNC;
acquire only blocks with GCM_SEMA_ACQUIRE=1 (default 0) (G:2146–2175).
NV4097 release immediately writes B+(offset&0xFFFFFF), swapping value bytes
0 and 2; texture release stores the raw value (R:490–521).
It first calls g_rsx_sync_hook (R:468–469). D installs vpj_sync_hook, which
publishes/finishes CPU vertex-fetch and span-copy jobs (D:14035–14075).
These writes **do not wait for render_frame, draws, a GPU fence, or Present**.
Consequently “no rendered batch, therefore no label release” is not this implementation.

FIFO decoding dispatches ordinary 3D methods on subchannel 0 and, by default, 1;
other subchannels go to 2D handling (G:2317–2344). Wrong routing can lose a release.
After draining and synchronizing fetch jobs, GET is written to guest
B+0x2000+4 as s_fifo_getoff (G:454,2578–2588).
GCM_GET_EQ_PUT=1 instead publishes put; it is explicitly a probe, not a fix.
GET progress alone does not prove a skipped semaphore executed.

JUMP/CALL targets are followed if mapped; only one CALL return slot is retained.
Unmapped branches resync; self-JUMP with put elsewhere also resyncs (“jump-park”)
(G:2074–2109). Resync lands on a detected SPU block or directly on put;
its rescue sweep preserves only SET_REFERENCE 0x50, **not semaphore releases**
(G:1618–1656). Thus it can publish GET beyond an unexecuted label write.
SPU block detection retains 16 candidates, accepts mapped PUTs <=0x40000 bytes,
coalesces only the previous contiguous block, and requires its end within 0x40
before put (G:1485–1553). Missed/fragmented/stale candidates can make resync skip work.

## 4. Diagnosis, confirmation, smallest repair

Leading label-wait hypothesis: the release for n was omitted from the consumed
stream, especially by skip-to-put recovery. The code contains that concrete
deadlock path. Existing jump-park messages (L:1449817–1449840) precede lobby
creation (L:2577688); they do NOT establish the lobby's final cause.
Reservation failures at 0x020F0D00 (L:2582360) likewise do not prove a lost wakeup.
If the active sleep is a Q wait, dispatcher progress/notification is the first
dependency instead. No unconditional smallest bug fix is established by these stacks.

For a separately authorized diagnostic run, set **GCM_LABEL_LOG=FF0** at launch:
grep `[labellog]` for offset FF0, raw and stored values (R:508–512; cap 400 writes).
Set **GCM_VAL_WATCH=<hex n>** and separately its byte-0/2-swapped value to see
`[valwatch] subch=... method=... get=...` (G:2257–2264; cap 64 matches).
Zero disables that watch; its path also misses the special NV406E branch.
Use GCM_DRAINDBG=2 and GCM_RECDBG=1 for `[DRAINEND]`, `[JMP]`, `[SEMA]`,
`FIFO resync`, and `resync landing on SPU pushbuffer` (G:1924,2075,2155,2456).
Grep these together with `first back-end label`, `MainLobbyScene`, and present stats.
Logs capped during boot cannot establish absence at the stall.
Capture guest LR plus n, label, Q consumer/producer: LR 0x1CB930 identifies
the label sleep; 0x1CB828/8B0/974/9B8 identify queue sleeps (P:105516–105673).
If submitted release words exist but are skipped, the smallest sound repair is
to resume at the actual pending SPU stream and decode through the release,
preserving semaphore-offset state and ordering; do not force label=n or GET=put.
If release words were never produced, repair dispatcher queue notification/
reservation progress instead. A semaphore rescue sweep alone can release early
and cannot safely replace following the command stream (G:1618–1656).
