# 26. Select Mission capture: pass and texture audit

Read-only follow-up to docs/25-select-mission-textures.md; no runtime/build changes.
M = `work/rsxcap-selectmission-keep/frame_00/manifest.txt`, cited by op number.
B = `ps3recomp/libs/video/rsx_d3d12_backend.c`; L = sibling `rsx_texture_layout.c`;
G = sibling `cellGcmSys.c`. Source citations are file:line, with these abbreviations.
Correction to the supplied count: this M has op000–op108, **109 operations**,
including four CLEARs and 105 DRAWs; its header says `draws=109`, frame 18762.
Viewed the supplied backbuffer, rt_00A30000 and rt_01170000 PNGs: grid/noisy
squares are already in the saved 01170000 image; an emblem is readable.

## Ordered passes (RT offsets are raw, not guest effective addresses)

| Ops | Target | Inputs / role inferred from order |
|---|---|---|
| 000–006 | 00A30000 | Clear; 001–003 colour background; 004 depth/stencil clear (mask 3); 005–006 alpha-only (`cmask=8`). |
| 007 | 01CE0000 | t0=00A30000, 1280×720 → 320×180, FP 01AFF181. |
| 008 | 02FD2F00 | t0=01CE0000, 320×180, FP 01CDF681. |
| 009–014 | 015F1000 | t0=01CE0000 then self; viewport 352×182 then 160×90; filtering/reduction chain. |
| 015 | 01170000 | t0=00A30000 plus t1=015F1000 (160×90), FP 01CDB781; first full-size map/background composite. |
| 016–092 | 00A30000 | 016 copies/processes 01170000; 017–054 blended quads retain it as t0; 055–092 add texture quads below. |
| 093–094 | 01170000 | Reuses this RT, sampling 00A30000; 093 FP 033CFB01, blend off; 094 blended FP 00A2F981. |
| 095–107 | 00A30000 | Colour clear; 096 composites 01170000; 097–103 1024² atlas; 104–107 UI/text batches. |
| 108 | 00000000 | Backbuffer: t0=00A30000, FP 00A28101, blend off. |

All listed draws have 1280×720 viewports except the reduction chain. `n=6`
does not establish quad position/size: M has no vertex/UV dump. RT PNGs are
end-of-frame readbacks (B:3836–3844), so saved 01170000 reflects 093–094,
not just 015. It is a reused composite, not an isolated satellite producer.

## Map and marker candidates

All entries in this table have remap **0xAAE4** (M, indicated ops).
These are bindings/candidates, not proof that the FP actually samples each unit:
M prints every `.set` texture, including persistent bindings (B:3791–3797).

| Ops / unit | Guest effective offset | Format/layout | Size | Interpretation |
|---|---|---|---|---|
| 001–002 t0 | C3A3A300 | 88 SZ, DXT5/BC3 | 1024×1024 | Strongest early satellite/background candidate; FP 00A2FA01, n=6, colour writes/blending enabled. |
| 003,005–006 t0 | C3922300 | A5 LN, A8R8G8B8 | 256×256 | Other early background/mask source; 005–006 cannot paint RGB. |
| 015 t0 / t1 | C0A30000 / C15F1000 | A5 LN | 1280×720 / 160×90 | Produced RT inputs, not an independent satellite asset. |
| 016–092 t1 | C33B6B00 | 86 SZ, DXT1/BC1 | 128×128 | Small auxiliary texture introduced with map compositing. |
| 055–070 t0 | C33C5000 | 86 SZ, DXT1/BC1 | 256×256 | Sixteen repeated blended n=6 draws, FP 00A2FA01: strongest marker/noise-square atlas candidate. |
| 071–088 t0 | C587A000 | 88 SZ, DXT5/BC3 | 512×128 | Further n=6 overlay quads; 071 FP 00A2FA01, 072–088 FP 00A2F981. |
| 089–092 t0 | C581A000 | 88 SZ, DXT5/BC3 | 512×512 | Four further n=6 overlays, FP 00A2FA01; possible marker/emblem atlas. |
| 093–107 t1 | C33B9600 | 86 SZ, DXT1/BC1 | 16×16 | Introduced at later composite; small binding alone does not identify a marker. |
| 097–103 t0 | C3BD6700 | 88 SZ, DXT5/BC3 | 1024×1024 | Late frame/UI atlas candidate; outside the early map producer. |

There is no fresh large satellite t0 binding in 01170000: 015 and 093–094
sample 00A30000. But 001–002 DO submit a large texture before 015, so
“map texture never bound / missing SPU-generated draw” is not established.
The 1024² A5 C15F1000 at t11 is persistent even in 001; its raw offset aliases
the reduction RT. Do not identify it as satellite art by dimensions alone
(M:001,009–015; host RT substitution uses raw offset, B:11875–11881).

## What is suspicious, and what the manifest cannot decide

- Actual format census: 81,86,88,A5,B0,BC. DXT1/5 are supported, mapped to
  BC1/3 (B:6755–6765,6782–6792; L:66–68); there is no 87/DXT3 or 85 here.
  SZ means LN bit clear in this log, not verified physical swizzling.
  Compressed uploads copy linear block rows without byte conversion/deswizzle
  (B:7176–7191,7418; L:87–95,268–274). A block/byte-layout bug remains a
  testable hypothesis, not an unsupported-format finding.
- A5 is supported linear base85; 81 is B8, SZ but only 1×1 at C1CDE880,
  remap 02E7. BC is linear base9C/R32F (C2F88000,64²); B0 is linear base90
  depth24/D8 (C1E50000,1280², introduced at 007). Base90 is excluded by
  `vp_tex_fmt_ok`, yielding NULL unless another substitution handles it
  (B:6782–6795,11875–11922; L:74,82). Persistent B0 is not proof of sampling.
- Other persistent DXT bindings: C30B8400/t7 86 SZ 256² (001–006,016 onward),
  CEF76D80/t8 88 SZ 512² and CE6FE280/t14 88 SZ 64²; all AAE4 (M:001,007,016).
  Thus DXT/SZ is shared with unrelated art, not unique to the broken map.
- AAE4 is the identity crossbar; remap is implemented (L:306–332;
  B:6665–6702,11902–11907). All map/marker candidates share it; no unusual
  candidate-specific remap is visible. Linear padded pitch remains untestable:
  B:7176 uses the unpitched helper, while L:106 accepts pitch; M omits pitch.
- All printed texture effective addresses are Cxxxxxxx (local pool; G:591
  sets localAddress=C0000000), including CE...; none is a 4xxxxxxx main-memory
  texture. Local residency neither proves nor excludes an SPU/transfer origin.
  M records no DMA/blit writes, timestamps or source snapshots (B:3783–3797).
  It cannot show that a particular offset was written after cache inspection.
- Stale bytes remain plausible: sparse checksums (B:6712–6728), worker prechecks
  (B:6840), and same-frame `c->used` return before NOCACHE/VERIFY (B:7201–7229).
  A manifest binding proves neither a successful upload nor correct payload.

## Next dumps and distinguishing results (proposal only)

First dump **C3A3A300, 0x100000 bytes** (1024² DXT5, before ops001–002)
and **C33C5000, 0x8000 bytes** (256² DXT1, before op055): raw level-0 bytes
plus the actual uploaded BC payload/resource. Decode independently as linear
BC3/BC1; apply AAE4. If these are unrelated art, next inspect C3922300
(0x40000 bytes, A5 256²), then C581A000 (0x40000 bytes, DXT5 512²).

No `TEX_DUMP` / `dump_texture` knob exists in B. `TEX_SAVE=1` writes only
the first eight converted ARGB uploads (`tex_<EA>_<W>x<H>_{rgb,a}.bmp` in
process CWD), plus up to eight varying wide B8 images; it has no offset filter
and does not dump DXT (B:7504–7580). It cannot obtain the two priority dumps.
For a future run, `TEX_STAT=1 TEX_VERIFY=1 TEX_CSUM_THREADS=0` enables the
128-distinct-offset location census and full-check verification of sparse hits
(B:15955–15975,7210–7229,6904). `TEX_NOCACHE=1` forces first-bind reuploads;
neither it nor VERIFY bypasses same-frame reuse (B:7201–7204). These are
diagnostics, not an existing command to export an arbitrary texture offset.

Valid satellite/icons in raw bytes but corrupt uploaded data implicates upload;
valid raw AND uploaded images implicate binding, UV/shader/remap/compositing.
Noise/zeros in raw bytes implicates source/address/layout, but cannot by itself
prove an SPU failure. Compare full raw/upload hashes at recording, first upload
and suspect draw: newer raw bytes with old uploaded bytes proves stale caching;
unchanged bad bytes supports missing/wrong production. Establishing SPU versus
NV3089 responsibility requires write tracing, absent from this capture.
