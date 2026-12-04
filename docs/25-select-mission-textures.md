# 25. Select Mission: missing map and noisy markers (2026-11-08)

Read-only runtime analysis; no game run or renderer change. Viewed both
`work/shots/20261108-042957-500.png` and `20261108-042957-704.png`:
text/borders and a white emblem remain legible; square markers contain noise
at different positions; the central map is dark blue with a grid. The satellite
map expected from the reported RPCS3 comparison is absent. Screenshots alone
cannot establish a format, source address, or which pass paints those pixels.

Citations below use paths relative to `ps3recomp/`; B abbreviates
`libs/video/rsx_d3d12_backend.c`, L `libs/video/rsx_texture_layout.c`,
G `libs/video/cellGcmSys.c`, E `libs/video/rsx_draw_engine.c`.

## What can produce noise?

- Wrong format/packing: base format is `fmt & 0x9F`, stripping LN/UN flags.
  B:6782 lists supported upload classes within 0x81–0x9F (not every value).
  L:44–83 maps byte, packed colour, float and compressed formats;
  0x86/0x87/0x88 become BC1/BC2/BC3 (DXT1/3/5), with 8/16/16-byte blocks.
  B:6755 maps those to DXGI; L:269 copies BC payloads without CPU decompression.
  A wrong block type, offset, endianness or dimensions can turn data into noise.
- Wrong SZ/LN interpretation: LN is bit 0x20. L:89–107 forces compressed
  formats to linear block rows; uncompressed POT textures with LN clear use
  Morton order (L:16, L:298). A manifest's SZ label reflects the flag, not
  necessarily the decoder's effective layout. Do not blindly deswizzle DXT.
  B:7176 calls the unpitched layout helper even though L:33 supports pitch:
  a padded linear source is another concrete stride hypothesis.
- Correct decode of wrong/unready bytes: bad local/main resolution, a wrong
  level-0 address, an incomplete SPU upload, or guest reuse before deferred
  rendering. B:15955 logs raw format/location via TEX_STAT; B:16007 has
  TEX_PROBE location heuristics. B:7760 documents record-to-render reuse;
  RSX_LATE_CHECK compares texture/FP hashes at both points (B:7879).
  A changed hash proves mutation, not whether it was a valid upload or reuse.
- Stale upload after an SPU/DMA write: the VP texture cache uses source-byte
  checksums, not a universal SPU write invalidation event. Sparse reads can miss
  changes (B:6712); checksum workers may read earlier in the frame (B:6840).
  `c->used` returns immediately on later binds in the same frame, even before
  TEX_NOCACHE (B:7201). Thus writes after the first bind can remain invisible
  until another frame; disabling cache does not remove that same-frame shortcut.
  SPU writes do reach guest memory (e.g. runtime/spu/spu_raw.c:454); SPU
  reservation coherence is not itself a D3D12 texture-cache invalidation API.
- Remap/alpha: component crossbar decode and forced zero/one channels can
  corrupt colours or transparency (B:6665; L:314). This more naturally explains
  flat/transparent output than spatial noise; test after checking the payload.

## What can make the map absent entirely?

- Zero/unwritten or misaddressed memory; skipped/unsupported transfer; an
  unsupported format or failed upload yields a NULL SRV (B:11882–11926).
  Slot exhaustion and upload budgets also leave textures unbound (B:7154,7290).
- The texture exists but UVs, channel/alpha remap, shader translation, blending,
  depth/scissor or a later pass hide it. No map draw at all points to submission
  or game state, rather than decoding. Manifest order and intermediate RTs
  distinguish an absent producer from a later overwrite (B:3763–3846).
- Host-rendered surfaces need the correct RT/resolve source, not zero guest
  bytes: B:11829 substitutes screen copies; B:11879 prefers an offscreen RT.
  These heuristics can also choose an unintended source.
- Audit 2D producers: G:1279 assumes subchannel layouts without tracking
  SET_OBJECT; unexpected bindings can silently drop state. NV308A inline
  transfers write guest words (G:1335–1360); NV0039 and NV3089 are separate
  paths (G:1365 onward). NV3089 unsupported colour formats are explicitly
  skipped (G:1204–1213); NV309E swizzled output is a restricted 32-bit path
  (G:1142–1187). Read/write bridges to host engine surfaces are also restricted
  to 32-bit pixels (G:1054–1084). Missing transfer coverage can leave zero or
  old data, explaining absence or noise respectively.

## Existing diagnostics and limits

- RSX_CAP writes backbuffer + used offscreen RT BMPs and a per-draw manifest,
  including FP, viewport, blend/depth and every set texture (B:3754–3846).
  Example syntax: `t0 off=0xC6A84000 fmt=0xA5 (LN) 1280x720 remap=0xA993`.
  This is illustrative, not an identified Select Mission binding. 0xA5 means
  linear base 0x85; the manifest does not dump sampled texture payloads.
- TEX_STAT is an offset census with format/location (B:15955); TEX_SRCDBG=N
  samples source nonzero counts and nearby memory (B:7300). TEX_BINDDBG=N
  logs NULL SRVs (B:11913); TEXUP_DBG=1 reports uploads (B:3720).
  These caps can exhaust at boot; nonzero bytes do not prove valid image data.
- TEX_VERIFY=1 full-checks sparse cache hits and reports `[TEX] stale`;
  TEX_NOCACHE=1 forces first-bind reuploads; TEX_CSUM_THREADS=0 avoids worker
  prechecks (B:7202–7229,6904). None is a DMA-completion tracer.
- TEX_SAVE=1 dumps only the first few converted ARGB RGB/alpha BMPs and wide
  B8 images, not a general DXT export (B:7504,7543). Another path has
  LD_TEXRGBA_DUMP=<hex base fmt> (12 decoded PPMs) and LD_PLANE_DUMP
  (`libs/video/rsx_live_draw.c:2287,2314`); these require that path to execute.
  RSX_CENSUS counts methods/draws, not texture payloads (G:1575–1614).
- TEX_REMAP=1 searches the VRAM upload registry by size when a source looks
  empty (B:7263); it is a heuristic address substitution, distinct from channel
  remap. REMAPDBG / TEX_REMAP_ID test channels (B:6681). FP_TEX=<unit>,
  FP_TEX_FP=<hex> and FP_TEX_UV=1 isolate sample versus shader/UV issues
  (B:6572). Keep these overrides off for the initial evidence capture.
- RSX_ENGINE_SHADER_DUMP=<existing dir> dumps new engine pipeline HLSL and
  guest FP bytes/address (E:1407), not textures. E:934 rehashes cached texture
  content once per presented frame; its write-range invalidation is E:1006.
  Establish whether the engine or legacy VP path produced a suspect draw before
  interpreting path-specific knob results.

## Concrete next capture (proposed only)

For the next authorized run, set RSX_CAP_TRIGGER to an absolute trigger path,
RSX_CAP_DIR to a fresh directory, and enable TEX_STAT, TEX_VERIFY=1,
RSX_LATE_CHECK=1, TEX_CSUM_THREADS=0, TEX_SRCDBG=512, TEX_BINDDBG=512.
Precreate a shader dump directory if using RSX_ENGINE_SHADER_DUMP. On Select
Mission, stop automated input and write the absolute output directory plus a
newline into the trigger file. Patch 0021 polls at most every 250 ms, consumes
that file and captures the next checked frame, including empty batches
(B:13155). Repeat with a second output directory after one second.

Identify map/marker draws by viewport, FP, texture sizes and RT images; compare
both manifests and logs. Use NV3089_GATE=<existing gate file> for screen-time
blit geometry and NV3089_DBG=N / GCM2D_TRACE=1 for transfer coverage
(G:1100,1262,1279). Then make one controlled cache-disabled comparison or
FP_TEX probe for an identified FP/unit. If those remain inconclusive, obtain
raw source bytes and decode them offline in declared format/layout; existing
frame capture cannot prove SPU completion or export every sampled texture.
