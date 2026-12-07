# Loading spinner: established facts and remaining gap

This analysis does not identify the spinner's controlling predicate. In particular,
it would be unjustified to name an FMOD, save, NP, or async-count predicate as the
single most likely blocker from the available samples. The following narrows the
next inspection without treating a normal frame wait as the cause.

## Movie scene and ownership

S is a wrapper containing the movie pointer at S+0, not the movie P itself.
`004746B0`'s flow obtains S from its owner's +0x24, repeatedly calls
`001EBBB0(S)`, then invokes `001ECEA4(S)` when that returns true.
Sources: work/recomp/ppu_recomp_009.cpp:89280, :89292, :89320, :89339.
This establishes a direct owner field, not the identity of the active boot owner.
There are other wrapper callers; it is unsafe to assume this particular caller
is active solely because the movie exists.

A true `0151F57C(P)` does not unconditionally finish S. Byte S+0x10 can
short-circuit it; S+0x15C bit 1 sets S+0x168 instead. Otherwise it calls
`001EB724(S+0x140,0)`, checks S+0x130, rejects states 5 and 6, sets
S+0x12C=1, waits for S+0x154>9, and calls `0151F2F0(P)`.
Only a true result sets S+0x13C=5.
Sources: work/recomp/ppu_recomp_003.cpp:147100, :147108, :147155, :147169.
State 5 then waits for `0151E794(P)`; success sets state 6 and S+0x130=1,
clearing several other flags/counters. `001EBBB0` additionally tests S+0x164:
with P present and that flag clear it returns false, even after updating S.
Sources: work/recomp/ppu_recomp_003.cpp:147190, :147199, :147263, :147274.
Thus the supplied P dump proves the movie predicate, not the wrapper predicate
or the next owner's transition. Dump S as well before declaring movie-wrapper
completion. The ultimate owner's next wait has not been resolved here.

## File-read evidence

The referenced run opened the final bank on **fd 3**, not fd 4:
work/runs/run-20261107-194708.log:1699068.
Grep finds no later `[fs] read fd=3` record. That is not evidence of no reads:
`ppu_fs.cpp` logs only its first 50 reads, the first read per numeric fd,
or every read when FS_READ_ALL is set. Its counters are static per numeric fd;
the displayed first-read test does not distinguish reopening a reused fd.
Sources: ps3recomp/runtime/ppu/ppu_fs.cpp:488, :493, :496.
The existing targeted instrumentation is `PS3_FSLOG_READS=3`; it logs wanted,
actual bytes and position without that cap (same file:477).
Consequently an FMOD-bank stall remains possible, but this grep does not rank it
above other menu-transition predicates. The spinner predates this bank.

## MOMainThread

`0127601C` is a one-call wrapper around `0127DF34`. For a positive r3,
that function issues syscall 0x8D with r3 as its duration and returns.
There is no object read or polling loop in either function.
Sources: work/recomp/ppu_recomp_040.cpp:23699, :33673.
The precise syscall instruction and positive-duration branch are at
work/recomp/ppu_recomp_040.cpp:33682 and :33685.
A stack terminating at these two functions cannot identify the menu state;
the caller above `0127601C` and its saved object registers are required.

The log does establish a useful concrete object:
MOMainThread entry OPD=0x01CE44B8, argument T=0x4A2050F8.
Source: work/runs/run-20261107-194708.log:866.
The OPD bytes at EBOOT.elf file offset 0x01CD44B8 resolve to code 01308E30,
TOC 01D0E298. That entry is a generic thread trampoline: it reads T+0x20,
and, after `01275F60(T)`, invokes that object's virtual slot 0 with
argument T+0x60. This is where to recover the actual menu-thread entry;
01308E30 itself does not encode its menu state.
Sources: work/recomp/ppu_recomp_041.cpp:64676, :64684, :64695, :64704.

## Concrete confirmation, without changing guest state

First dump `x/4xw (char*)vm_base+0x4A205118` (T+0x20): the first word is
that callback object C. Dump C, then its vtable V, then the OPD at V[0];
the OPD's first word identifies the real thread function. Capture the frame
above 0127601C and its guest LR, plus its saved object pointer, at the stall.
That will select the actual polling loop instead of guessing from a sleep.
For S, capture r3 on entry to 001EB8F8 and inspect S+0x124 through S+0x168;
compare state, delay, completion and inhibition flags against the branches above.
Neither procedure has been executed here.

The busy icon's draw/update function and hide condition remain unresolved;
no factual binding to an async count, save operation, NP, DLC installation,
or FMOD completion has been established. A single most likely blocked
predicate cannot responsibly be supplied as a discovered fact by this analysis.
Only this document was written; no build, game execution, or commit was performed.
