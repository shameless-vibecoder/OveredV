# FMOD descriptor, null GET, and unlock fault (2026-11-08)

Static inspection only; no build, execution, or commit. Read docs/16 and docs/07's 00:20 update first. L = [run-20261108-001416.log](../work/runs/run-20261108-001416.log).
**The evidence does not establish a missing plugin-image import. The substituted 352-byte transfer is consumed as mutable DSP object data.** Exact PPU ownership of its zero source and the faulting mutex EA remain unproved by this log.

## 1. Three different structures must be distinguished

| Structure | Fields actually used | Source |
|---|---|---|
| Control header at 01D7AC00 | +0 root size (here 0x170); +4 record size 0xC0; +8 DSP object size 0x160; +0x0C channels; +0x50 work flag | [PPU initializer][header], [SPU unpack][unpack] |
| Task arg word 2, 49308B00 | Source of root-object GET to LS 392F0; size comes from header+0; root+0xD0 also controls a local copy | [root GET][root], [root processing][process] |
| Record fetched to LS 39460 | GET size 0xC0; source computed from the current pointer minus header+0x0C; its +0x88 supplies the next GET EA | [record and object GETs][gets] |

The next GET goes to **LS 14620**, size **header+8 = 352**, EA from **LS 39460+0x88**. Neither size nor destination is a plugin-image field in 49308B00. The destination is the constant installed in LS global 39B30.
The mixer then changes object+0x50, calls 0x101A8 on it, and accesses object+0x110/+0x114 as flags and a pointer ([GET continuation][gets], [assert][assert]).
This establishes an object-data interpretation; naming the exact C++ class needs more evidence.

`descriptor@49308B00` is only the DMA diagnostic's **last GET of size 368**: one function-static variable, without image or causal association.
Substitution matches **every nonempty EA-zero GET**, without checking size/span, destination, ELF identity, or descriptor fields ([runtime][dma], lines 639–664).
Consequently that message cannot identify a null plugin-image field at 49308B00.

PPU `func_000AE3B8` builds the control header and publishes task args: word 1 = root+0x134; word 2 = `*(system+0x10C0)`; word 3 = control header ([publication][publish]).
The root is an FMOD DSP graph object: initialization creates system+0x10C0 through `func_00052B88`, then connects it to system+0x10C4 ([PPU graph setup][graph]).
A concrete related record writer is `func_000A1804`, which stores endpoint objects at record+0x88/+0x8C and indices at +0x94/+0x96 ([writer][writer]). This is a producer candidate to watch, not proof that this invocation wrote the zero consumed by the SPU.

The actual image-extraction helper is **func_000AD30C**, not an API returning an image EA in r3: it imports ELF r3 into a stack `sys_spu_image`, sums COPY sizes,
and writes optional outputs: r4 gets first segment+0x10 source, r5 entry,
r6 total COPY size, r7 first LS address, r8 FILL size, r9 FILL LS address,
r10 FILL source. It closes the descriptor afterward ([helper][helper]).
Callers include 0xEEC1C/0xEED3C/0xEEE44, filling object+0x13C..+0x154 from
an ELF pointer returned through another object's +0x48 ([caller][caller]).
The import HLE **already writes source at segment+0x10 and +0x14**, and returns
zero as CELL_OK; its image descriptor contains entry, segments, count
([import][import], lines 672–740). Thus “returns 0” alone is not failed initialization.
The log records successful imports of **01AD5580**, entry 248, three segments ([L1423–1484][imports]); no static link from those imports to the null object GET was established.

API audit: `_sys_spu_image_import` is stub 0190C060, called by AD30C; `sys_spu_image_close` is 0190C000, a runtime success no-op ([stubs][stubs], [close][close]).
`sys_spu_image_open` has a VFS/ELF implementation, not a universal zero-output stub
([open][open]); no FMOD call to it was identified here.
FMOD task setup calls `_cellSpursTasksetAttributeInitialize` (01909060),
`cellSpursTasksetAttributeSetName` (019091C0), `cellSpursCreateTasksetWithAttribute`
(019093E0), and `cellSpursCreateTask` (019093C0), with checked results
([setup][setup], [publication][publish], [NID mapping][mapping]). Runtime CreateTask
publishes TaskInfo and dispatches ([implementation][tasks]). No EBOOT import stubs
for TaskGetReadOnlyAreaPattern, TaskGetContextSaveAreaSize, FiberPpuSelf, or
FiberPpuWaitSignal were found by their registered NIDs ([mapping][mapping]).
The first two implementations write an LS bit pattern/context size, not an image EA
([patterns][patterns]); Self/WaitSignal are zero-return stubs ([fiber][fiber]).
Their existence does not establish an FMOD call or explain this null.

## 2. What 08B68 asserts

At 08AF8, object = r11 = 14620; load object+0x114, extract its pointer word,
compute `r3 = pointer & 3`, then `r13 = (r3 == 0) ? -1 : 0`, `r12 = -r13`.
`heqi r12,0` halts if the pointer is **not four-byte aligned** ([assert][assert]).
Expected r3 is **0**, not a successful DSP return code. L1682 has r16/r19=1C080411,
r3=1. These are instruction-like bytes supplied by the substituted executable,
now interpreted as object fields; object+0x110 likewise contains B244C999.
The substitution is sufficient to explain this assertion without executing that
“plugin.” Zero-filling this object would pass this alignment test, but does not
produce a valid object or prove subsequent progress ([L1680–1685][failure]).

## 3. PPU fault and minimum justified next change

`func_00057D1C` locks `*(system+0x10B4)`, drains a system command list, then
reloads that field and unlocks through AB98C ([lock/unlock][mutexcaller]).
`func_0009E23C` supplies its object's +0x14 system pointer ([outer][outer]).
AB98C rejects a zero argument with FMOD error 0x25; otherwise it calls 0190BBE0
and discards the API error ([wrapper][wrapper]). The fault therefore does not
establish a literal zero mutex. Runtime unlock reads mutex+0x0C and unconditionally
writes recursion/owner at +0x0C/+0, without validating mapped writable memory,
ownership, or a known mutex ([unlock][unlock]). L2581–2595 contains no argument
registers or fault address: bogus EA, read-only page, lifetime corruption, and
causality from mixer exit cannot be distinguished ([backtrace][backtrace]).
No shown path obtains this mutex from an SPU result structure. Earlier completion
was already visible before the failed GET ([L1671–1680][precompletion]); task exit
alone does not prove the mutex corruption mechanism.

**Recommendation:** first disable/restrict the blanket EA-zero substitution for
this object-data path; no evidence justifies mapping an embedded ELF into 14620.
Log at B4AC/B56C: original record EA, its 0xC0 bytes, +0x88/+0x8C, root EA,
original GET EA/size, and image ID. Watch the corresponding PPU record stores,
including A1804, and log AD30C's ELF/output addresses and extracted segment values.
Only a demonstrated null *image* output warrants changing the import producer.
For unlock, log incoming r3, system+0x10B4 before/after list draining, LR/thread,
mapping permissions, owner and recursion; validate guest memory and return an
appropriate guest error before writes. That guard prevents a host fault, not
the FMOD data defect; AB98C's error suppression must not be mistaken for recovery.

[header]: ../work/recomp/ppu_recomp_055.cpp#L26685
[unpack]: ../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L17680
[root]: ../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L325
[process]: ../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L6690
[gets]: ../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L10283
[assert]: ../work/spu-lifted/spu_0003_at_01AA1200/spu_recomp.c#L6922
[dma]: ../ps3recomp/runtime/spu/spu_dma.h#L639
[publish]: ../work/recomp/ppu_recomp_055.cpp#L26820
[graph]: ../work/recomp/ppu_recomp_000.cpp#L91548
[writer]: ../work/recomp/ppu_recomp_001.cpp#L29454
[helper]: ../work/recomp/ppu_recomp_055.cpp#L25917
[caller]: ../work/recomp/ppu_recomp_001.cpp#L127442
[import]: ../ps3recomp/runtime/ppu/ppu_sysprx.cpp#L672
[imports]: ../work/runs/run-20261108-001416.log#L1423
[stubs]: ../work/recomp/ppu_recomp_054.cpp#L91553
[close]: ../ps3recomp/runtime/spu/spu_raw.c#L688
[open]: ../ps3recomp/runtime/syscalls/lv2_register.c#L2257
[setup]: ../work/recomp/ppu_recomp_001.cpp#L45025
[mapping]: ../build/ppu_hle_nids.cpp#L2021
[tasks]: ../ps3recomp/libs/spurs/cellSpurs.c#L1178
[patterns]: ../ps3recomp/libs/spurs/cellSpurs.c#L3458
[fiber]: ../ps3recomp/libs/spurs/cellFiber.c#L420
[failure]: ../work/runs/run-20261108-001416.log#L1680
[mutexcaller]: ../work/recomp/ppu_recomp_000.cpp#L89704
[outer]: ../work/recomp/ppu_recomp_001.cpp#L25115
[wrapper]: ../work/recomp/ppu_recomp_001.cpp#L42169
[unlock]: ../ps3recomp/runtime/ppu/ppu_sysprx.cpp#L325
[backtrace]: ../work/runs/run-20261108-001416.log#L2581
[precompletion]: ../work/runs/run-20261108-001416.log#L1671
