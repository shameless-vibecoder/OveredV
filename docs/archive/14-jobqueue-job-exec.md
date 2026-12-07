# JobQueue job execution at the garage (2026-11-07)

Read-only source/binary inspection and grep of `run-20261107-204301.log`;
no build or game run. Most likely blocker: a stale lifted zero-word function
shadows runtime-loaded job code. The log does **not** prove the live bytes at
the job entry are nonzero, so a failed code load remains an alternative.

## 1. The call and the PM cut

The cut is 31,488 bytes (0x7B00), starting at firmware-image offset 29,184
(0x7200), mapped at LS 0xA00: interval **[0xA00, 0x8500)**.
`scripts/rebuild.py:83–91` extracts it; `work/spu-jobs/jobs.json:1` specifies
base/entry 0xA00 and fingerprint length 16,384. `scripts/build_spu_jobs.py:41–80`
wraps/lifts the entire cut but fingerprints only that prefix.
`work/spu-lifted/jobmods_register.c:14–16` registers image 100 and fingerprint
0x176499270D9C012A. The requested docs were read first; the current
`docs/05-helper-scripts.md` does not contain the referenced “task A step 4”
extraction details; the script and generated registration supply them.

At **0x5834** the PM makes an indirect linked call through r91; **0x5838 is
the return address**, where saved r126 starts being restored. r3 receives r90
(observed 0x68D0), r4 receives r92, and r126 receives the target.
See `work/spu-lifted/jq_pm/spu_recomp.c:5812–5821`.
The preceding wrapper at 0x5670 reads r91 from the word at argument+20,
then rewrites that field's low 18 bits to 0x7A10 while retaining the original
target in r91 (`:5706–5750`). This is a callable job context/entry path,
not an indexed jump-table dispatch at 0x7C00.

The recent-PC trail ends `...04680 046A8 04730 04738 047AC ...04FDC
05A50 05820 07C00`; 0x5A50 calls through r80 and deliberately asserts if
that callee returns (`spu_recomp.c:5960–5967`). The trail records dispatched
function entries, not every instruction: absence of 0x5670 in it does not
mean its wrapper was skipped. LR=0x5838 identifies the final r91 call.

At cut-relative offset **0x7200 = 0x7C00−0xA00**, direct byte inspection
(`od`, 128 bytes) finds all zeros. This corresponds to firmware-image offset
0xE400. The lift has `jq_pm_spu_func_00007C00` containing only `stop 0`
(`spu_recomp.c:6728–6730`) and registers it (`:7336`). Thus this is a
zero-filled region in the original cut, not missing PM instructions beyond
its end. A raw blob alone cannot distinguish linker BSS from padding.
The best interpretation is a job entry into a region repurposed at runtime;
extending the cut cannot recover job instructions at this already-covered address.

## 2. Why the interpreter does not take over

`ps3recomp/libs/spurs/cellSpurs.c:1788–1805,1834–1848` resolves the PM by
fingerprint and runs virtual-SPU workers through `spu_run_policy_module`.
`ps3recomp/runtime/spu/spurs_policy.c:40–125,151–188,287–304` retains a context
per workload/lane, copies the supplied PM at 0xA00 on first use, supplies the
kernel ABI (including the Sony ABI option), sets image 100/policy mode,
and executes the lifted entry with `spu_run_with_halt`.
The registered lift covers more than the initial 16-KiB workload load;
the Sony ABI supports the PM fetching its own remainder from guest memory.

The workload registry does not automatically interpret an unknown image:
`spu_workload_dispatch_async` reports a miss and returns
(`ps3recomp/runtime/spu/spu_workload.c:1950–1983`). The separate HLE job runner
copies `eaBinary`/`sizeBinary<<4` to LS zero in a new context
(`ps3recomp/runtime/spu/spurs_job.c:150–180`); that is not this PM's job call.

Indirect dispatch looks up resident code/task/overlay, then the current image
(`ps3recomp/runtime/spu/spu_channels.c:3217–3240`), and executes a found
function (`:3514–3527`). Here the registered zero-word function is a hit.
The FMOD `SPU_INTERP_UNLIFTED` fallback is inside
`!fn && !ctx->policy_mode && pc >= SPU_JM2_KERNEL_BASE` (`:3289–3345`):
it cannot rescue this policy-mode hit, even if that environment variable is set.
Image-2 WWS-specific job fallbacks also do not apply to image 100.

The exact “stopped ... in lifted code” message is from
`ps3recomp/runtime/spu/spu_drain.c:533–558`: a resumed lifted function leaves
STOPPED_BY_STOP at the same PC, so the drain halts the enclosing run.
It describes the compiled zero-word stub, **not a readback of live LS bytes**.
Simply calling `spu_interp_run` is insufficient too: its rejoin test immediately
returns on a lifted address (`spu_interp.c:359–396`), using the same registry
(`spu_channels.c:2356–2359`). Both dispatch and interpreter rejoin must bypass
stale lift entries in the runtime job-code region.

## 3. DMA evidence and its limit

Grep of the requested log window (779700–779900) finds no image-100 single
GET record with cmd 0x40, 0x41, or 0x44, and no logged destination near 0x7C00.
The image-100 records there are GETL 0x46: destination 0x12880, list 0x3F030,
64 bytes/eight elements/tag 0 (779895–779896); destination 0x30D00,
list 0x3F130, 64 bytes/eight elements/tag 1 (779897–779898).
Another attempt uses 0x12880 and 0x34200 (779909–779913), then stops identically.
These show data-list staging, not a recorded binary-load EA or byte count.

There is nevertheless a binary-load path in the executed PM:
`spu_recomp.c:4410–4474` extracts the descriptor's binary EA with low flag bits
cleared, shifts its size by four, and at **0x45C4** calls 0x5C90 with
destination r82 and **cmd 66 = 0x42 (GETB)**. This is outside the three
command values requested. `:6141–6201` splits the transfer into chunks;
the repeated 0x5CAC/0x5D30 entries are this DMA helper's loop. The recent
trail starts inside such a transfer and then reaches 0x4680.
This supports a staged binary, but does not numerically establish r82,
the source EA, or whether the transfer covered 0x7C00 in this run.
Ordinary DMA tracing is conditional/sampled (`spu_dma.h:423–435`), so absence
of a GET log is not evidence that no GET occurred.

## 4. Smallest justified repair and graphics symptoms

Most likely: the raw-data lift's registered 0x7C00 stop shadows the staged
job. A narrowly scoped runtime repair would intercept image-100 job execution
before the ordinary lift lookup, interpret the live job-code span, and suppress
lifted rejoin within that span while allowing returns/callbacks into genuine PM
code. Preserve the existing registers/LS and the return at 0x5838. This avoids
rerunning the job through the separate LS-zero HLE runner. It requires valid
live code at the target; verify the target bytes and binary DMA arguments before
claiming success. Removing only the 0x7C00 registration or widening the FMOD
guard is insufficient because other stale entries/rejoin hits remain possible.
No cut extension is indicated, and no execution fix was tested here.

The image-2 zero-size PUTs and first FIFO resyncs precede the first recorded
PM halt (779885–779899), so they cannot be established as consequences of that
halt. They concern a different SPU image and the graphics FIFO. Treat them as
a separate graphics issue pending dependency evidence; the subsequent repeated
resyncs may be aggravated by absent JobQueue output, but this log proves no
causal link. Repairing job dispatch is necessary evidence, not proof that it
alone resolves the garage freeze.
