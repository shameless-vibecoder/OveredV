# 27. C33C5000: copy semantics and source evidence

Read docs/26 first. Static inspection only; no build, execution, or commit.
Supplied TEX_DUMP/decode observations are accepted, not independently rerun.
Citation aliases (all line numbers refer to existing source):
S = `work/spu-lifted/spu_0002_at_01A33B80/spu_recomp.c`;
P = `work/recomp/ppu_recomp_038.cpp`;
Q = `work/recomp/ppu_recomp_040.cpp`;
T = `work/recomp/ppu_recomp_068.cpp`;
R = `work/runs/run-20261108-045801.log` (searched only).
Image 3 registration: `work/spu-lifted/spu_workloads.c:71–73`.

## 1. Word 3 is a completion event mask, not a texture mode

- Task main preserves incoming r3/r4 and calls copy routine 0x30C8
  (S:35–37,55–57). That routine extracts size from argument word 2,
  source from word 1, destination from word 0, and word 3 into r83
  (S:64–76). It does not branch on word 3 during the transfer.
- For this 0x8000-byte transfer, size <= 0xFFFF selects S:85–120:
  source EA goes directly into the DMA helper, LS destination = 0x4100,
  size = word 2, tag = 0, command = 64/0x40 (GET), S:97–102.
  It then uses destination EA, the same LS buffer and size, command
  34/0x22 (PUTB), S:103–116, and waits for tag completion, S:117–120.
- The helper programs EAH/EAL directly from its EA argument, issues the
  supplied command, advances EA and LSA by transferred bytes, and repeats
  in chunks no larger than 0x4000 (S:411–418,426–454,458–464).
  Thus 42BF9D90 is flat data: two 0x4000 GETs, followed by two PUTBs.
  It is neither a DMA-list address nor a descriptor to dereference.
- Larger transfers use a buffered GET/PUTB pipeline, also with literal
  commands 64 and 34 (S:145–178). Local-store reads in its tail select
  buffer addresses (S:349–377); they do not establish indirect source DMA.
- Only after waiting does it pass saved incoming r4 and word 3 to 0x3758
  (S:124–130). This routine validates an event-flag address, atomically
  GETLLARs its 128-byte record, ORs the requested mask into its event bits,
  and PUTLLCs the record, retrying on reservation failure
  (S:541–592,615–620,739–758); subsequent code handles wakeups.
  Values 2 and 8 therefore select completion bits 1 and 3 respectively.
- No decompression, decryption/descrambling, texture swizzle/conversion,
  palette expansion, or payload byte swap occurs in this copy path.
  Register rotates/shuffles here unpack arguments and manipulate addresses
  or event records; the texture payload goes through DMA unchanged.

## 2. PPU builder and the limit of source attribution

- `func_011B2C98` is the SPU-backed copy implementation. It preserves
  `{r3=dest,r4=src,r5=size}` (P:70923–70925), gets per-thread state,
  and reads event flag/taskset/mask from offsets +0x10/+8/+0xC
  (P:70929–70935). The accessor returns TLS r13-28164 (T:120898–120903).
- The initializer obtains an event-flag attachment slot, computes
  `1 << slot`, and stores that as TLS +0xC (P:71271–71294,71315–71329).
  This independently explains 2 versus 8: different completion slots.
- Equal source/destination alignment permits SPU copying; otherwise it
  falls back to `func_0016BE94` (P:70937–70945). It splits unaligned ends
  from the aligned interior (P:70966–70974,70998–71014).
  At P:71024–71035 it writes `{alignedDest,alignedSrc,interiorSize,mask}`
  to stack +0x78, calls TaskAttributeInitialize at stub 01909380
  (P:71016–71036), then CreateTaskWithAttribute at stub 019090A0
  (P:71040–71043). The task ELF comes from its TOC (P:71017);
  R:5972–5974 resolves it to 01A43B80 for this particular copy.
- Public wrapper `func_011B2C0C` dispatches the copy via a per-thread
  implementation table (P:70850–70867). A concrete texture-data path
  passes allocated destination, data-source pointer, and byte count into
  that wrapper at Q:7616–7620. Source comes from a resource accessor's
  virtual call result, saved in r25 (Q:7504–7523). Other callers include
  texture/resource uploads at Q:11514–11523 and Q:14990–14999.
  These are static callers, not a captured call stack for task 48.
- Crucial run evidence: R:5954 opens
  `model/filter/tvfilter/tvfilter_t.bnd`; the next logged task uploads
  C33BA500 from 42BEF290, then task 48 uploads C33C5000 from 42BF9D90
  (R:5966–5977). Both have size 0x8000 and completion mask 2; both
  dispatch image 3 and report completion. Earlier neighbouring groups
  follow oldfilm, shakednoise, and raindropwater filter archive opens
  (R:5801,5873,5905). This strongly suggests filter-archive texture data,
  particularly TV noise, rather than a newly rendered mission emblem.
- Exact provenance remains unproved: this log has no read-buffer/offset
  mapping or task-48 PPU backtrace. It cannot establish which archive
  member occupied 42BF9D90, its earlier writer, or a TPF/DCX decode chain.
  Neither the lift nor temporal adjacency justifies claiming a specific
  Decoretion/TexCreateThread producer failed.

## 3. Conclusion and smallest useful next diagnostic

There is no evidence for (a), a missing mode-2 transform/list operation;
changing mode 2 into mode 8 would change completion signalling incorrectly.
Nor is (b), a missing earlier producer, established by high entropy alone.
The strongest current alternative (c) is intentional filter/noise content
whose binding or interpretation as a marker atlas needs verification.
The supplied raw/upload equality excludes upload corruption for this dump,
but does not prove correct resource selection, UVs, or actual FP sampling.

Next diagnostic (proposal only): at the task builder capture PPU caller/LR,
TLS mask, resource name/member, source allocation and archive offset; snapshot
42BF9D90..42C01D90 before enqueue and C33C5000..C33CD000 after DMA completion.
Compare the complete payload against that archive member's decoded bytes.
Matching TV-noise bytes establishes intentional source content; then trace
the 16 draws' FP texture sampling and UVs. A source already differing from
the decoded member instead localizes investigation to its loader/producer;
source correct before enqueue but destination different implicates DMA or
source lifetime/order. No runtime repair is justified before that distinction.
