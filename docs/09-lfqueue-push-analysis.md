# LFQueue push / task signal analysis

Read-only source analysis, 2026-11-07; no build, launch, or commit.

Patch 0012 implemented the bitset half of this note and it is verified in game
(see `docs/07-resume.md`). Push signals, the four image-1 tasks wake, and they
pop all five jobs. The live blocker is past this document: Edge zlib inflate
returns stream-ended, the produced length does not match, and the task returns
-3 without setting the event flag.
Citation shorthand: `L:n` = `work/libsre/lifted/ppu_recomp_000.cpp:n`;
`W:n` = `ps3recomp/runtime/spu/spu_workload.c:n`; `H:n` = `ps3recomp/libs/spurs/cellSpurs.c:n`.
All offsets/words below are guest big-endian. Q=0x40459280, T=0x40457880,
B=0x40459300, D=0x10, S=0x20; U32/U16/U64 mean guest reads of that width.

The key distinction: queue waiter records select a task; the signal callback then
validates the taskset bitsets and atomically ORs its signalled bit at T+0x40.
WAIT_SIGNAL currently consumes that bit but does not maintain T+0x50 waiting state
(`L:3671–3730,23812–23853`; `W:1589–1728`). Zero taskset bitsets cannot satisfy
the lifted signal function's enabled-task check (`L:23820–23837`).

## Initialization and attachment

0x30017134 rearranges original r3..r8 into (Q,B,S,D,direction,T), then calls
0x3000209C, which calls initializer 0x30001F6C (`L:29863–29900,3124–3133`).
Thus direction is original r8, NOT PushBody's r5=3. The supplied trace prints only
r3..r6; it does not establish the actual direction value. Both push paths are below.
Original T must be 16-byte aligned; aligned T's U32(T+0x74) must be <=31 (`L:29869–29900`).

| Q offset | Width / initialized value / purpose | Evidence |
|---|---|---|
| 0x00,0x02,0x06 | u16 each =0; pop committed position, completion bits, reserved position | `L:2873–2893,3389,3590–3608` |
| 0x08,0x0A,0x0E | u16 each =0; push committed position, completion bits, reserved position | `L:2879–2893,3389–3399,3462–3470,3589–3619` |
| 0x04,0x0C | u16 =0 ONLY for direction=3; packed waiter control words | `L:2953–2957,4375–4419,4772–4773,4984` |
| 0x10 | u32=S=0x20 | `L:2874,2885` |
| 0x14 | u32=D=0x10 | `L:2876,2887` |
| 0x18 | u64=B; direction=3 tags it B\|1=0x40459301 | `L:2878,2889,2932–2954` |
| 0x20 | direction!=3: u32=0xffffffff; direction=3: u8=0xff | `L:2927–2929,2958` |
| 0x21 | direction=3: u8=0xff (second SPU port) | `L:2955` |
| 0x24 | u32=direction (accepted range 0..3) | `L:2880,2891,3062–3063` |
| 0x28 | u32=0 for direction!=3; 0xffffffff for direction=3 (event port) | `L:2925,2959` |
| 0x2C | u32 init state: reservation-loop 0->1, then ordinary store 2 | `L:3091–3133` |
| 0x30..0x4F | 16 u16=0; direction=3 overwrites first with 0xffff; waiter control + 15 records | `L:2895–2902,2960,4902–4909` |
| 0x50..0x6F | 16 u16=0; direction=3 overwrites first with 0xffff; other waiter control + 15 records | `L:2903–2915,2956,4938–4945` |
| 0x70 | u64=T (therefore low u32/taskset argument at Q+0x74) | `L:2918–2919,3724,5883` |
| 0x78..0x7F | u64=0; attached queue IDs (direction=3 uses two u32 IDs) | `L:2928,2961–2962,30440–30443` |

This is not a blanket memset: for direction!=3, +0x04/+0x0C are untouched;
for direction=3, +0x22/+0x23 are untouched by this initializer (`L:2871–2963`).
Attach 0x300174F8 resolves SPURS via Q+0x74 (untagged T -> U32(T+0x64)),
obtains SPU event ports/queues and connects event ports for direction=3
(`L:30228–30246,30316–30362`). On success, direction!=3 writes u64(Q+0x78)=queue ID
and u32(Q+0x20)=SPU port; direction=3 writes queue IDs at +0x78/+0x7C,
SPU port bytes at +0x20/+0x21 and event-port ID at +0x28 (`L:30415–30450`).
It does not initialize taskset waiting bits or publish a queue entry.

## Push sequence and wake selection

1. 0x300171B8 validates nonnull Q/entry and 128-byte Q alignment, saves entry,
   and branches on U32(Q+0x24)==3 (`L:29903–29957`). Incoming r6 is replaced;
   the reservation helper receives r5=original r5 (3 here), r6=1 (`L:29958–29963,29997–30002`).
2. For direction!=3, 0x300024F4 requires direction=2. It reserves u64(Q+8)
   with reserve_addr/reserve_value and ppu_stdcx64; its low halfword Q+0x0E
   is the next push reservation position p (`L:3351–3353,3371–3379,3456`).
   Full iff (p-U16(Q)) modulo 2D >=D. Otherwise output p to caller stack+0x70,
   increment p modulo 2D in the reserved word (`L:3389–3403,3462–3472`).
   r5=0 returns 0x80410101 on full; nonzero retries/waits, with mode 3 setting
   the +0x0C halfword to 3 and using event-queue receive syscall 0x82
   when needed (`L:3377,3401–3430,3473–3480`).
3. Copy S bytes from entry to (U64(Q+0x18)&~1)+S*(p%D), using 0x3001D8F8
   (`L:29973–29981`). Then complete via 0x30002708 (direction=2) or
   0x300035C8 (direction=3), passing callback OPD from TOC-0x7BC8 (`L:29982–30012`).
4. Direction=2 completion reserves u32(Q+0x30), updates its packed waiter indices,
   and reserves u32(Q+8) to publish consecutive completed pushes: high halfword
   committed position, low halfword completion mask (`L:3556–3557,3581–3689,3697–3717`).
   It reads a selected u16 waiter from Q+0x32+2*(index%15); this is a task ID
   record, NOT a 128-task waiting bitmask (`L:3625–3645,3666–3677`).
   With no eligible waiter it returns 0 without signalling; otherwise it calls
   the callback with r3=U32(Q+0x74), r4=waiter (`L:3719–3730,3733–3747`).
5. Direction=3 uses 0x300030B8: reserves u64(Q+8), checks occupancy against D
   and outstanding completions against 15; under contention it also reserves
   aligned u32((Q+0x52+2*slot)&~3) (`L:4373–4435,4450–4489,4547–4550,4607–4614`).
   Completion 0x300035C8 atomically updates u64(Q+8), sometimes u64(Q),
   gathers waiter records from +0x32/+0x52 into stack records, and calls
   0x3000439C (`L:4772–4783,4867–4910,4930–4997,5023–5036`).
   That dispatches ordinary task records to the same callback; special 0xffxx
   records use sys_event_port_send (0x8A), with port from Q+0x28 or the
   +0x30/+0x50 halfwords (`L:5879–5920`). These are scalar reservations,
   not explicit 128-byte copy operations in this PPU lift.

Callback resolution: TOC=0x30039AB0, TOC-0x7BC8=0x30031EE8 contains
0x3003163C; that OPD contains code=0x300127CC, TOC=0x30039AB0
(`work/libsre/libsre_image.bin:byte offsets 0x31EE8,0x3163C`, inspected with xxd).
0x300127CC decodes tagged taskset/workload arguments and calls 0x300125D8
with task ID=waiter&0xff; normal untagged T goes directly there (`L:23880–23905`).
The latter is exported NID 0xE0A6DBE4, `_cellSpursSendSignal` (export address
mapping: `work/libsre/libsre_exports.json:211,485`; JSON supplies NID, not name).

## Writes outside Q and B; taskset contract

For signal task t, let j=4*(t>>5), m=0x80000000>>(t&31).
0x300125D8's only persistent taskset write is ppu_stwcx32 at
r29+0 = T+0x40+j, storing old_signalled|m on valid state; validation failure
commits the unchanged word and returns 0x80410905 (`L:23793–23841`).
It reads R=U32(T+j), A=U32(T+0x10+j), P=U32(T+0x20+j),
E=U32(T+0x30+j), G=U32(T+0x40+j), W=U32(T+0x50+j).
Validation requires (R&W)==0, (A&P)==0, ((R|A|P|W|G)&~E)==0,
and E's target bit set. It requests kernel wake only if (W&~G)&m was set
(`L:23814–23847`). This validates whole u32 lanes, not merely the target bit.

Conditional kernel writes, with K=U32(T+0x64), w=U32(T+0x74):
0x3000A750 ORs 0x80000000>>(w&15) into K+0x70 (w<16) or K+0x78
(w>=16), using r10+0 in ppu_stwcx32; 0x300085D0 writes u8(r3+0xD64)=1
where r3=K (`L:23848–23853,13757–13787,11139–11153`).
If U8(K+0xD65)!=0, 0x30009124 locks object K+0xDB0, repeats
u8(r29+0xD64)=1, signals object K+0xDC8, then unlocks K+0xDB0
(`L:11993–12023`). These imported synchronization operations may also mutate
their objects; they are not direct sys_spu_thread_* calls or direct
sys_event_port_send on the ordinary task-signal path.

Other writes are PPU stack bookkeeping/output, not shared wake state:
PushBody r1+{-0xA0,0xB0,0x88,0x90,0x98}; helper output r27+0=
caller's r1+0x70; direction=3 helper output r16+0=caller's r1+0x70;
completion record writes r8+0=local stack+0x70+4*i, including 0xff01/0xff02
markers (`L:29910–29927,3464,4532,4873–4910,4946,5023,5033`).
Each helper also spills registers/LR/TOC to its own r1-relative frame
(`L:3327–3350,3509–3548,4305–4353,4717–4763,23729–23754,23876–23888`).

Recommendation: maintain enabled at T+0x30 for created tasks and coherent
running/ready/pending states. On an actual unsignalled WAIT_SIGNAL park, clear
running and set waiting T+0x50+j with m; on resume clear waiting, consume
signalled T+0x40+j and restore scheduling state, synchronized against producers.
Tasks 0..3 use masks 0x80000000,0x40000000,0x20000000,0x10000000 at
0x404578D0 (waiting), and 0x404578C0 (signalled).
Offsets agree with `ps3recomp/libs/spurs/spurs_taskset.h:43–48`.
HLE CreateTaskset builds BE state (`H:944–952`); HLE SendSignal variants
directly set signalled/broadcast through spu_taskset_signal_task and omit the
lifted validation/kernel wake (`H:1462–1475,2427–2433`; `W:1477–1485`).
WAIT_SIGNAL checks/clears signalled and waits on a host condition variable,
but has no corresponding waiting-bit writes (`W:1589–1728`). Preserve the
PPU store-conditional wake hook, which already checks the parked task's
signalled bit (`W:1547–1583`); waiting bookkeeping alone cannot invent missing
LFQueue pop-waiter records. Both protocols must agree.

Trace limit: the requested grep window confirms routing and five zero push
returns (`work/runs/run-20261107-161339.log:2246478–2246585`), but tasks
re-enter WAIT_SIGNAL at 2246573,2246583,2246597,2246610 after earlier waits.
Thus “never wake” is not established for that entire interval, nor does this
static analysis establish the live direction, waiter records, or bitset values.
