# inisettings.pam: event and frame protocol (read-only analysis)

The supplied log does **not** establish a missing video-poll loop or a Sail
state-number mismatch. It contains 80 HLE records for GraphicsAdapterGetFrame
(NID 0x0247C69E, lr=0x01524CD0), including calls after Start:
work/runs/run-20261107-192157.log:2032590, :2107396.
The sole diagnostic is printed on call 1 and every 300 calls, after an early
return; it is not a call count for the entire run. Source:
ps3recomp/libs/codec/cellSail.c:1196, :1201.

## Player events

Use P for the title's movie object: player=P+0x40, graphics wrapper G=P+0x590,
graphics adapter=G+8. Here P=0x44DF8460 and G=0x44DF89F0.
Sources: work/recomp/ppu_recomp_072.cpp:768,
work/recomp/ppu_recomp_046.cpp:4068, :9450.
OPD 0x01CED008 resolves to 0x0151F888 (work/loader/EBOOT.functions.json:232682).
That callback preserves r4=packed event, r5=arg0, r6=arg1 and queues them via
P+0x6E4; CALL_COMPLETED major 2/minor 1 also has immediate boot setup.
Sources: work/recomp/ppu_recomp_046.cpp:2362, :2388, :2393, :2440.

01520A88 consumes one queued event per invocation; its jump table at guest
0x01520BCC maps majors as follows (relative words are also visible in the lift).
Sources: work/recomp/ppu_recomp_072.cpp:1856, :1900, :1908.

- 1 ERROR: sets P+0x70C=2 if previously zero; handles error 0x8001003A.
- 2 CALL_COMPLETED: minor 2/3 clears u64 P+0x6F0.
- 3 PLAYER_STATE_CHANGED: records low 32 bits of arg0 at P+0x6F8.
  Every value is recorded; 5 additionally clears byte P+0x7B0.
  Value 6, if P+0x7B1 and previous state 5, performs a deferred Stop and
  clears P+0x7B1. No translation table changes state numbering.
- 4 STREAM_OPENED: stores descriptor at P+0x38 and calls 01520F48.
- 5 STREAM_CLOSED: temporarily stores descriptor, removes it, clears P+0x38,
  sets byte P+0x710=1.
- 8 SOURCE_EOS: sets byte P+0x711=1.
- 9 ES_OPENED: arg0=0 sets P+0x70C=1; arg0=1 continues ES setup.
- 0, 6, 7 and majors above 9 have no dispatched action here.

Sources: work/recomp/ppu_recomp_072.cpp:1989, :2004, :2013, :2018,
:2030, :2036, :2045, :2055, :2070.

## Graphics adapter

The five non-null table entries at 0x01B8AFD8 are OPDs
01CED100/108/120/110/118: makeup, cleanup, format, alloc, free.
Makeup and cleanup both resolve to 014A09C4, returning zero.
There is **no write-frame callback**: the following word is zero.
Table/OPDs were read from work/game/EBOOT.elf at file offsets
0x1B7AFD8 and 0x1CDD100; callback implementations:
work/recomp/ppu_recomp_044.cpp:139804;
work/recomp/ppu_recomp_046.cpp:9090, :9163, :9214.

Alloc 01524AB0 expects (G, byteSize, requestedCount, pointerArray): allocates
through G's allocator with alignment 0x80, writes guest buffer addresses to
the array, returns count. Its effective count is max(global minimum, request).
Free 01524B80 expects (G, count, pointerArray), frees non-null entries, returns 0.
Format 01524C00 copies 32 bytes to G+0x110 only while G+0x130==0xFFFFFFFF.
Sources: work/recomp/ppu_recomp_046.cpp:9115, :9131, :9147, :9189, :9216.

The consumer 01524C90 calls GetFrame(G+8, FrameInfo), records PTS at G+0x130,
refreshes format when session changes, and queues FrameInfo.tag for graphics.
01520A88 fetches into P+0x790 and builds a texture in its rotating texture
array, setting P+0x78C only on success; 0151F768 exposes that texture only
when P+0x78C and the frame buffer are valid. Thus a drawable movie needs a
received frame; player readiness P+0x70C=1 itself comes from ES_OPENED,
not a first-frame flag. Sources: work/recomp/ppu_recomp_072.cpp:5255, :5262,
:5280, :1950, :1978; work/recomp/ppu_recomp_046.cpp:2308, :2354.

## Start and completion predicate

0151F418 permits Start when P+0x6F8==4 or P+0x710!=0; it calls Start with
player=P+0x40 at lr=0151F548, then sets P+0x7B0=1 and P+0x711=0.
Sources: work/recomp/ppu_recomp_072.cpp:778, :843, :854.
Caller 001EB8F8 sets scene state S+0x13C=4 after Start (also sets S+0x128).
It subsequently polls 0151F57C; false pumps 01520A88 again. True permits
the caller's stop/finish path, with its additional scene flags and frame delay.
Sources: work/recomp/ppu_recomp_003.cpp:147100, :147175, :147236.

0151F57C is exactly: P+0x7B0 must be zero AND state at P+0x6F8 must
be outside {3,5,6,7,8}. In particular OPENED=4 satisfies it; RUNNING=6
does not. P+0x7B0 is a pending-start gate cleared by processing state 5,
not a first-video-frame flag. Neither PTS nor SOURCE_EOS is tested here.
Sources: work/recomp/ppu_recomp_072.cpp:883, :2036, :2074.
PTS conversion is used separately by the time query 0151F5D0, only in state 6:
work/recomp/ppu_recomp_046.cpp:2168, :2200, :2227.

## Runtime comparison and smallest justified action

sail_notify passes (userArg, major<<32|minor, arg0, arg1), matching the handler.
SAIL_ST values are 1 boot, 2 closed, 3 opening, 4 opened, 5 starting,
6 running, 7 stopping, 8 closing; these agree with the title's predicates.
Start emits 5/completion/6 synchronously, then sets playing=1 and starts
the movie clock. EOS emits SOURCE_EOS, 7, 4. Sources:
ps3recomp/libs/codec/cellSail.c:168, :195, :210, :525.
GetFrame allocates and copies frames only on its pull path; before the movie
clock starts sail_movie_video returns no frame. UpdateAvSync is a no-op.
Sources: ps3recomp/libs/codec/cellSail.c:1212, :1216, :1337;
ps3recomp/libs/codec/sail_movie.cpp:829.

No factual basis here selects a runtime change guaranteed to fix this screen:
the proposed state/first-frame mismatch is contradicted by the code and trace.
The remaining plausible protocol failure is delivery/consumption of queued
state events: verify P+0x7B0 clears on 5 and P+0x6F8 reaches 4 after EOS.
The smallest conditional repair would be restoring delivery of those existing
events, not changing OPENED's number or inventing a write-frame callback.
PS3_SAIL_SKIP=inisettings.pam should satisfy this movie-completion predicate:
it leaves no movie, and Start immediately emits the same EOS/7/4 sequence;
queued state 5 still clears the pending gate. This is conditional on event
processing, and does not prove the entire screen will advance.
Sources: ps3recomp/libs/codec/cellSail.c:346, :414, :533, :538.
No runtime edits, build, game execution, or commit were performed.
