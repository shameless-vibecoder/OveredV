# 01. Feasibility: can ps3recomp take Armored Core V?

Date: 2026-11-07. Target: BLUS30516 update 01.03 EBOOT. Reference: Demon's Souls (BLUS30443 1.00),
the one game ps3recomp has shipped, via Soulbrandt 0.1.0.

## PPU code

`ppu_loader.py` on the decrypted EBOOT:

| | ACV 01.03 | Demon's Souls 1.00 |
|---|---|---|
| decrypted ELF | 30.6 MB | (Soulbrandt's inputs) |
| code segment | 0x1AE7FE8 bytes (28.2 MB) | |
| functions found | 47,093 | 73,295 |
| OPD entries | 131,124 | |
| firmware imports | 476 across 28 libraries | 389 across 25 libraries |

The lift itself: see "Lift result" below.

## HLE coverage (imports)

Method (`scripts/nid_gap.py`): an ACV import counts as implemented if Demon's Souls imports the
same NID (that game runs, so it is), or if a function name embedded in the Soulbrandt runtime
binary hashes to it. Calibration: Demon's Souls itself scores 85% by the name test alone, so the
name test undercounts; the DeS-shared set is the firm floor.

| ACV imports | 476 |
|---|---|
| also imported by Demon's Souls | 325 |
| not in DeS, but a runtime name matches | 89 |
| no evidence of an implementation | **62** |

The 62 by library (`docs/01-import-gap.txt`):

- `sceNp` 14, `sceNp2` 4, `sceNpCommerce2` 1: NP lookup/matching/commerce. Online needs its own
  server anyway (Soulbrandt wrote one), so these are stubs plus a network design, not HLE work.
- `cellSpursJq` 10: the SPURS **JobQueue** library, which Demon's Souls does not use. This is the
  one real runtime gap. ps3recomp's HLE SPURS covers tasksets and job chains; JobQueue is another
  scheduler on top, and its jobs run on SPU (see below).
- `cellJpgEnc` 6, `cellPngEnc` 6: screenshot/emblem encoders. Trivial on a host.
- `cellVoice` 5, `cellMic` 2: voice chat. Stubs.
- `cellSysutilAvconfExt` 4: display config queries. Stubs.
- `sysPrxForUser` 4, `cellSysutil` 2, `sys_fs` 1, `sys_net` 1, `cellGame` 1, `cellSysutilAvc2` 1:
  individual functions, names not resolved yet (ps3recomp's small built-in NID list). Need naming
  against RPCS3's module tables.

Libraries ACV uses that Demon's Souls does not: cellGame, cellJpgEnc, cellMic, cellPngEnc,
cellSpursJq, cellSysutilAvconfExt, cellVoice, sceNpCommerce2.
Libraries Demon's Souls uses that ACV does not: cellAtrac, cellHttp, cellHttpUtil, cellL10n,
cellSaveData (ACV must save through another path; check what it calls).

## SPU code

`extract_spu_images.py`: 24 embedded SPU ELFs, 418,740 bytes total (Demon's Souls: 12 images,
858,572 bytes, plus 2 SPURS job blobs).

| image | what it is |
|---|---|
| 0000 (45 KB) | Sony Edge zlib decompressor (`1.2.3.0-PS3-SPU-EDGE`): host zlib can replace it |
| 0001 (80 KB) | **Dantelion2 `DLGfxCommandDispatcher_Ps3Spu`**: FromSoft's engine builds GCM command buffers on SPU. The one that matters for rendering. |
| 0002 (4 KB) | `SpursTaskDmaCopy`: a DMA memcpy task |
| 0003-0023 (21 images, ~290 KB) | FMOD Ex SPU master, MP3/ADPCM/raw codecs and DSP effects (chorus, reverb, EQ, ...) |

Not yet counted: SPURS JobQueue job binaries (raw blobs, not ELFs). `cellSpursJq` is imported, so
there are some; Soulbrandt's `build_spu.py` has the discovery logic for job blobs.

## Lift result

`ppu_lifter.py` with `--shadow-stack --chunk-lines 150000 -j 16`, no overrides or hooks:

| | |
|---|---|
| wall time | 1 min 20 s (Ryzen 7 7435HS, 16 threads) |
| functions lifted | 89,904 (47,093 from the OPD plus call targets the lifter promoted) |
| unique call targets | 31,333 |
| output | 77 chunks, 11,629,824 lines of C++, 617 MB in `work/recomp/` |
| errors / warnings | none |

So the whole binary lifts cleanly on the first try. Compiling it is the next check (Soulbrandt's
notes: GCC needs about 2 GB per 150k-line chunk at -O1; this machine has 64 GB, so about 16 chunks
at a time).

## Verdict so far

Workable, and the lift is clean. The PPU side is smaller than Demon's Souls, 87% of imports have evidence of an
implementation, and most of the remainder are stubs. The two real unknowns are the SPURS JobQueue
(scheduler HLE plus whatever jobs it runs) and the Dantelion2 SPU command dispatcher, which must
either be lifted (ps3recomp has an SPU lifter) or replaced by a host implementation that emits the
same GCM commands. Audio is 21 FMOD SPU programs; a host FMOD/own mixer makes them moot.
