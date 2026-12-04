# 19. FromSoftware tooling research (web, 2026-11-08)

Web-only notes for debugging the ACV (BLUS30516 1.03) recomp. Claims have URLs. Gaps say **not found**.

## Engine name

The community calls the PS3/X360-era FromSoftware engine **Dantelion**, after the low-level **dantelion2** component (memory mapping, platform utils). There is no known official engine name. It uses Havok, FMOD, and Bink. Enchanted Arms through later titles share it; Armored Core games are “structured quite differently” but still share most formats and components. DS2 is treated as a fork (“Katana”).
https://soulsmodding.com/doku.php?id=topic:engines
https://soulsmodding.wikidot.com/game-engine-file-formats

RPCS3 logs for ACV print `[Dantelion2 Panic]` from `MagicOrchestra_FMOD/Source/FMOD/MOFmodCallback.cpp`.
https://github.com/RPCS3/rpcs3/issues/8951

## 1. Community tools and formats

| Tool | What it is | ACV / ACVD? |
|---|---|---|
| **SoulsFormats** (JKAnderson, archived 2025-05-26) | .NET R/W library. Focus DeS/DS/BB/Sekiro; “other From games may be supported to varying degrees.” | Not named. Formats used by ACV exist here. |
| **SoulsFormatsNEXT** (soulsmods) | Continuation. Lists DeS, DS1–3, BB, Sekiro, ER, **AC6**. DCX class comment also names **ACV, ACVD**. | Formats yes; game list is AC6, not ACV. |
| **Yabber** (JKAnderson) | Unpack/repack `.bnd`, `.bhd/.bdt`, `.dcx`, `.fmg`, `.tpf`, GPARAM, Lua. **Not dvdbnds.** DeS, DS1–3, BB, Sekiro. | Not named. |
| **WitchyBND** (ividyon) | Yabber successor. DCX, BND3/4, BXF3/4, FMG, TPF, PARAM, FFXDLSE, FXR1/3, GPARAM, MTD, MQB, … Games listed: DeS, DS1–3, BB, Sekiro, ER, **AC6**. AC4/FA subtitle format DBSUB exists. | **AC6 / AC4-FA, not ACV.** |
| **YabberExtended** (WarpZephyr) | Yabber fork. MLB unpack for **ACV and ACVD US PS3** (1.1.5). MQB and other AC formats. Changelog 1.2.1: DCX EDGE fix. | **Yes (MLB + EDGE).** Still “does not support dvdbnds.” |
| **UXM / UXM Selective Unpack** (TKGP / Nordgaren) | Unpack PC dvdbnds + patch exe. DS1, DS2, DS3, Sekiro, ER, Nightreign; Nordgaren README also names PTDE/DSR. | **No ACV.** |
| **DSMapStudio** (soulsmods) | Map/param/text studio. DeS, DS1–3, BB, Sekiro, ER, experimental **AC6**. | **No ACV.** |
| **Smithbox** (vawser) | DSMapStudio fork. Same Souls set + AC6. **1.0.23: “basic support for Armored Core: For Answer, Armored Core 5 and Armored Core: Verdict Day”** (WarpZephyr). | **Basic ACV/ACVD (from 1.0.23).** |
| **DSParamStudio** (Philiquaz) | Param editor: DS1/2/3, DeS, BB, Sekiro. | **No ACV.** |
| **AcParamEditor** (WarpZephyr) | Lightweight param editor. Games include **Armored Core V** and **Verdict Day**. Uses SoulsFormatsNEXT. ACFAParamEditor is deprecated in favour of this. | **Yes.** |
| **ACVParamEditor** | | **Not found** (that name). Use AcParamEditor. |
| **ArmoredCoreTools** | | **Not found** (that name). WarpZephyr’s ACV/ACVD suite is the practical equivalent. |
| **DVDUnbinder** (WarpZephyr, TKGP/Dropoff) | Unpack BHD5 with a hash dictionary. Releases ship ACV/ACVD dicts; DVDRebinder tested on ACVD, “ACV will probably work.” | **Yes.** |
| **BinderHandler** | Library for large BHD5 unpack/repack. | Used by ACVLooseLoader. |
| **ACVLooseLoader** | Loose-loads **ACV and ACVD** (PS3 + 360). Unpacks bind archives, boot/mission binders, scripts; packs ACV map `_m` / texture binders; hides `.bhd` so the game loose-loads; pads `se_weapon.fsb` for a PS3 FMOD crash. | **Yes.** |
| **FsUnboundMapper** | Loose-load unpacker for AC4, ACFA, **ACV**, **ACVD** (PS3/360). Uses BinderKeys. | **Yes.** |
| **BinderKeys** (JKAnderson) | Hash dicts (+ keys) for dvdbnds. **ArmoredCore5_PS3 / dvdbnd5**: 19,779 / 19,972 hashes (99.03%), sources include **BLUS30516**. ACVD_PS3 too. | **Yes.** |
| **BinderTool** (Atvaark) | DS2/DS3/BB/ER bdt/bhd/bnd/dcx. | **No ACV.** |
| **Paramdex** (soulsmods) | XML paramdefs: DES, DS1/R, DS2S, DS3, BB, SDT, ER, AC6. | **No ACV folder.** |

SoulsFormats: https://github.com/JKAnderson/SoulsFormats
FORMATS.md: https://github.com/JKAnderson/SoulsFormats/blob/master/FORMATS.md
SoulsFormatsNEXT: https://github.com/soulsmods/SoulsFormatsNEXT
Yabber: https://github.com/JKAnderson/Yabber
WitchyBND: https://github.com/ividyon/WitchyBND
YabberExtended: https://github.com/WarpZephyr/YabberExtended
UXM Selective: https://github.com/Nordgaren/UXM-Selective-Unpack
DSMapStudio: https://github.com/soulsmods/DSMapStudio
Smithbox: https://github.com/vawser/Smithbox
Smithbox 1.0.23: https://github.com/vawser/Smithbox/releases/tag/1.0.23
DSParamStudio: https://github.com/Philiquaz/DSParamStudio
AcParamEditor: https://github.com/WarpZephyr/AcParamEditor
DVDUnbinder: https://github.com/WarpZephyr/DVDUnbinder
ACVLooseLoader: https://github.com/WarpZephyr/ACVLooseLoader
FsUnboundMapper: https://github.com/WarpZephyr/FsUnboundMapper
BinderKeys: https://github.com/JKAnderson/BinderKeys
BinderTool: https://github.com/Atvaark/BinderTool
Paramdex: https://github.com/soulsmods/Paramdex

### Format coverage (library, not ACV-tested unless noted)

- **DCX / DCP / DCS / EDGE.** DCX is a single-file compressor. Magic `DCX\0` or shorter `DCP\0`. Format tag at the DCP slot is `DFLT`, `EDGE`, later `KRAK`/`ZSTD`. EDGE is chunked zlib: `DCS\0` holds uncompressed/compressed sizes; `EgdT` is a per-block table. Wiki: EDGE = Demon's Souls; Deflate = DS1/2/3/BB. SoulsFormatsNEXT DCX comment includes ACV/ACVD. DCP_EDGE is listed for ACE:R; DCX_EDGE for DeS. YabberExtended fixed DCX EDGE for AC work.
  https://github.com/JKAnderson/SoulsFormats/blob/master/SoulsFormats/Formats/DCX.cs
  https://github.com/JKAnderson/SoulsTemplates/blob/master/DCX.bt
  https://github.com/soulsmods/SoulsFormatsNEXT/blob/master/SoulsFormats/Formats/DCX.cs
  https://soulsmodding.com/doku.php?id=format:dcx
- **BND3 / BXF3 / BHD5+BDT.** BND3 = pre-DS2 binder (`.bnd`). BXF3 = split header+data. BHD5 = hashed dvdbnd header; BDT = payload. ACV’s big archive is BinderKeys **dvdbnd5**. Yabber/Witchy unpack BND3/BXF3 after the dvdbnd is open; they refuse the dvdbnd itself.
  https://github.com/JKAnderson/SoulsFormats/blob/master/FORMATS.md
- **FMG.** ID→string tables. Yabber and Witchy serialize them. Used in all listed Souls games.
- **PARAM / PARAMDEF.** Row tables; need a paramdef. Shipped defs for DeS/DS1/BB; others reverse-engineered. AcParamEditor ships ACV/ACVD defs. Paramdex has no ACV tree.
- **TPF.** “Container for platform-specific texture data.” `TPFPlatform.PS3` (value 2) is big-endian, headerless DDS, padding/swizzle. **“GTF” as a SoulsFormats type: not found**; PS3 TPF is documented as headerless DDS.
  https://deepwiki.com/soulsmods/SoulsFormatsNEXT
- **FLVER.** FLVER0 (ver < 0x10000, DeS) vs FLVER2 (DS1+). ACV FLVER generation **not found**.
- **MSB.** Per-game classes (MSB1 DS1, MSBD DeS read-only). ACV MSB class **not found**.
- **TAE.** SoulsFormats TAE3 is DS3. ACV TAE **not found**.
- **FFX.** FFXDLSE = DS2; FXR3 = DS3+. ACV FFX **not found**.
- **EMEVD / EMELD, ESD, DRB.** In SoulsFormats (event scripts, state machines, GUI). Smithbox 1.0.23 has WIP EMEVD/ESD. AC4/ACFA ports parse **DRB inside BND3** for a PC settings row; they do not parse FLVER/DCX/params.
  https://github.com/JonathanDC64/Soulbrandt/blob/master/docs/31-ac4-acfa-ports.md

## 2. ACV engine internals (public)

**dvdbnd5.** BinderKeys treats ACV PS3’s sole hashed archive as binder **dvdbnd5**. ACVLooseLoader: the main archives are `.bhd`/`.bdt` pairs in the **bind** folder; `.bhd` is the file list, `.bdt` the data; ACV PS3 has one pair (ACVD 360 has several). Names are 32-bit path hashes, lowercase, Unix slashes, leading `/`. Aliases live in `system/acv.ini` (ACVD: `acv2.ini`). If the game cannot find the `.bhd`, it loose-loads. The virtual path `/dev_bdvd/PS3_GAME/USRDIR/bind/dvdbnd5.bhd` is the disc-style name of that header; BinderKeys coverage is for that binder across BLES01440, BLUS30516, BLJM60378, NPJB90482.
https://github.com/JKAnderson/BinderKeys
https://github.com/WarpZephyr/ACVLooseLoader

**patch.bnd / update layout.** Public wiki/tool docs for a FromSoftware `patch.bnd` update binder: **not found**. RPCS3 needs an HDD install (`BLUS30516_INSTALL` workaround) before ACV proceeds; that is the game’s install-to-HDD path, not a documented patch format.
https://forums.rpcs3.net/archive/index.php/thread-198296.html

**Boot / loose-load order (ACVLooseLoader).** Unpack main bind archives → unpack **boot binders** to root → decrypt PS3 **SDAT** scripts (scene → `scene/`, else `/airesource/script`) → unpack mission binders → for ACV, pack loose map models into `_m.dcx.bnd` and textures into `_htdcx.bnd` (`_l.tpf.dcx` stays separate) → rename `.bhd` so the game misses it → pad `se_weapon.fsb`. Map pieces are loose inside the dvdbnd; loose-load requires those binders. DVDUnbinder unpacks the hashed archive first; Yabber/Witchy then unpack BND/DCX.
https://github.com/WarpZephyr/ACVLooseLoader

**FMOD.** Souls modding wiki: Dantelion “typically makes use of … Fmod”. ACVLooseLoader: ACV/ACVD **PS3 crash** on `se_weapon.fsb`; fix is +20,000,000 null bytes. Crash is `DL2Panic` after any weapon sound then leaving a level; TTY has Japanese text. RPCS3 #8951: `MOFmodCallback.cpp` heap panic (`FMODCallbacktype:4194304`, alloc 2976, MaxFree 2208) in **MagicOrchestra_FMOD**. `.fsb` is FMOD Sample Bank (FSB3/4 in this era). Designer `.fev` + PS3 SPU mixer internals for ACV: **not found** beyond the FSB crash and MOFmodCallback panic.
https://github.com/WarpZephyr/ACVLooseLoader
https://github.com/RPCS3/rpcs3/issues/8951
https://wiki.xentax.spektr.name/index.php/FMOD_Audio_FSB

**EDGE SPU.** DCX EDGE is chunked zlib with an `EgdT` block table (SoulsTemplates category “Dantelion”). That matches Sony EDGE zlib jobs (SPU inflate of 64 KiB-class blocks). Geometry EDGE jobs for ACV: **not found** as a separate public write-up.

## 3. Prior PS3 recomp / RPCS3

**Soulbrandt** (JonathanDC64/Soulbrandt, also DemonsSoulsRecomp): native Windows/Linux port of DeS **BLUS30443 1.00** via ps3recomp. 0.1.0 alpha plays through. Approach: static PPU+SPU recomp, HLE system libs, D3D12/Vulkan.
https://github.com/JonathanDC64/Soulbrandt
https://github.com/JonathanDC64/Soulbrandt/blob/master/README.md

Hard parts they documented:

- **SPURS.** Boot blocked on `sys_event_queue_receive(q=1)` until SPU completion. SPURS kernel is in firmware `cellSpurs.prx`, not the EBOOT; they HLE the kernel (Option B) and lift task images. `cellSpursQueuePopBody` parked HighGraphics. Unbound SPU `send_event` ports 12/14 need `CELL_ENOTCONN` (RPCS3 SPUThread.cpp); a naive copy of that broke level load until synthetic vs real events were split. GETLLAR/PUTLLC reservation rules froze the game if commit hooks were skipped.
  https://github.com/JonathanDC64/Soulbrandt/blob/master/docs/09-spu-spurs.md
  https://github.com/JonathanDC64/Soulbrandt/blob/master/docs/28-in-game.md
- **Audio.** DeS uses **MultiStream** (`MOMainThread`, `MOMixerThread`, `_sys_MixerChStrip`) and cellAudio, not a documented FMOD Designer project. WASAPI mixed two blocks back-to-back and played silence; they wait for the game’s notify. LLE `libsre` made MultiStream’s SPU side diverge and stalled `Core.Res.Decompressor` in `cellSpursEventFlagWait`.
  https://github.com/JonathanDC64/Soulbrandt/blob/master/docs/28-in-game.md
- **RSX.** Missing shields/hoods (S1 normalised attributes), sun flare through walls (ZCULL/ZPASS), exposure needing colour-buffer readback. Survey: https://github.com/JonathanDC64/Soulbrandt/blob/master/docs/29-rpcs3-des-issues.md
- **JobQueue.** DeS uses SPURS tasksets/job chains. Soulbrandt public docs do not implement `cellSpursJq` (JobQueue). ACV-specific JobQueue notes on the web: **not found**.

**AC4 / ACFA ports** (SulphurS16, Project Glintburn): own C++ recompiler; **LLE libsre/SPURS** from the player’s firmware; MultiStream race patches; DRB menu inject. Havok/Dantelion/Edge: **not mentioned** in those trees.
https://github.com/JonathanDC64/Soulbrandt/blob/master/docs/31-ac4-acfa-ports.md
https://github.com/SulphurS16/ACFA-Port

**RPCS3 ACV (BLUS30516).** Wiki IDs: BLES01440, BLUS30516, BLAS50448, BLJM60378. Internal res 1024×720. Recommended: Framelimit **Auto** (above 30 FPS “incorrect game logic”); resolution-scale threshold 320×320; **Write color buffers On**; PSN **RPCN** or boot hangs. Netplay tested on **1.03**.
https://wiki.rpcs3.net/index.php?title=Armored_Core_V

Known issues (public):

- HDD install: create `BLUS30516_INSTALL` (and `USRDIR`) or copy a real-PS3 install.
  https://forums.rpcs3.net/archive/index.php/thread-198296.html
- `MOFmodCallback` Dantelion2 panic (FMOD heap).
  https://github.com/RPCS3/rpcs3/issues/8951
- Missing menu/gameplay music and cutscene SFX (voices OK). Same on SSD-modded real PS3. **FsUnboundMapper unpack** reported as the fix (wxvu, 2025-11-06; confirmed 2026-04-24). Issue closed 2026-09-30.
  https://github.com/RPCS3/rpcs3/issues/12975
- Flickering geometry on lock-on / zpass: RPCS3 stopped dropping depth buffers needed for zpass queries (Yahfz, kd-11). Notebookcheck still listed missing music/cutscene audio and HDD-install lock as remaining (2026-09-29).
  https://www.notebookcheck.net/RPCS3-announces-major-graphical-bug-fix-in-classic-FromSoftware-PS3-game.1411120.0.html

**RPCS3 `patch.yml` Unlock FPS for ACV: not found.** Wiki Game Patches cover Armored Core 4 / For Answer (ammo, PvP lock, volume), not ACV. Wiki instead says keep ≤30 FPS via Framelimit Auto.
https://wiki.rpcs3.net/index.php?title=Help:Game_Patches/Main
https://github.com/RPCS3/rpcs3/wiki/Game-Patches

## 4. What this means for us

**Offline file inspection**

1. Open the hashed archive with **DVDUnbinder** or **FsUnboundMapper** / **ACVLooseLoader**, using BinderKeys `ArmoredCore5_PS3` (`dvdbnd5`). That is the `bind/*.bhd`+`*.bdt` pair, not Yabber.
2. On a `.bnd.dcx` such as `hgr0001_m.bnd.dcx`: **WitchyBND / Yabber / YabberExtended** decompress DCX (need **EDGE/DCP**, which YabberExtended explicitly fixed) then unpack **BND3**. ACVLooseLoader’s name for packed map models is `_m.dcx.bnd`.
3. `param/*.bin`: **AcParamEditor** (ACV paramdefs). Smithbox ≥1.0.23 has basic AC5 support. Paramdex/DSParamStudio/UXM will not help.
4. Menu text: unpack the msg binder, then **FMG** via WitchyBND/Yabber.

**FMOD / SPURS hints to special-case**

- ACV’s FMOD wrapper is **MagicOrchestra_FMOD**; RPCS3 died in `MOFmodCallback` on a small heap. ACVLooseLoader’s only published fix is enlarging **`se_weapon.fsb`**. Missing BGM/SFX in RPCS3 tracked to packed-vs-loose install layout, not a mixer HLE.
- Soulbrandt’s DeS audio path is **MultiStream + cellAudio ring pacing**, plus “do not LLE libsre if it desyncs SPU completion.” ACV’s mixer is a **SPURS task** (this port’s `docs/16-fmod-mixer.md`); treat Soulbrandt’s **event-flag / unbound-port ENOTCONN / GETLLAR-PUTLLC** notes as the relevant special cases, not FMOD Designer `.fev`.
- DeS never used **cellSpursJq**. ACV does. RPCS3 SPURS-thread limits affected audio in other games; no ACV-specific JobQueue write-up was found.
- DCX inflate is EDGE chunked zlib (`EgdT` / `DCS`). That is the SPU job class Soulbrandt lifted as zlib workloads and this port already drives via SPURS LFQueue (`docs/10-dcx-submit-protocol.md`).
