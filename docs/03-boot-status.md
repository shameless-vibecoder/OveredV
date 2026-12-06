# 03. Boot status (OveredV v0.1 Alpha, Split AppImage/Win64 Releases, & Controller/KB+M Menus)

**OveredV** (the recompiled Armored Core V `BLUS30516` v01.03 port, buildable as `build/OveredV` / `build/OveredV.exe` or packaged into `OveredV-x86_64.AppImage` and `OveredV-win64.zip`) boots cleanly through an **Armored Core V-themed in-window D3D12 Main Menu (5 sections incl. dedicated `Aim & Reticle`, full 2D D-pad/stick & mouse navigation), 2-Page `ESC` / `L3+R3` (`F1` fallback) In-Game HUD Overlay, & Native On-Screen Keyboard (`cellOskDialog` host)**
(`port/acv_config.*`, `port/acv_fps.*`, `port/acv_input.*`, `port/acv_ui_mouse.*`, `port/acv_glyphs.*`, `port/acv_osk_logic.h`, `port/acv_menu.*`, `port/acv_overlay_d3d12.*`, `port/acv_font.h`)
rendered with an **`8×`-supersampled 8-bit Fira Sans `32×32` SDF font atlas** (exact 2D EDT baked at `256×256` -> `32×32`, pixel-snapped glyph origins, `fwidth` anti-aliasing, auto-fit button labels, HiDPI coordinate scaling, ACV monitor-bezel chrome, electric-cyan selection framing, fiery-orange gauge bars, directional `◄ ►` steppers, and a custom **hardware orange chevron/caret mouse cursor** on Linux & Windows), supporting isolated **Save Game Profiles** (Default untouched + New/Clone/Delete under `gamedata/profiles/<name>/`,
verified live with real `cellSaveDataAutoSave2` disk writes and `AutoLoad2` reload round-trips),
**Server & Online ID selection** (Offline / Custom `psnr` Server on default port `36100` + configurable
`P2P UDP Port` default `3658` for multi-client LAN/local play, preserving `--psnr` / `PSNR_SERVER` /
`PS3_NET_ONLINE` / `PS3_NET_P2P_PORT` / `PS3_NP_ONLINE_ID` overrides and keeping offline `open_psid`
untouched), **native in-window keyboard text input** for `Name AC`, `Pilot Name`, `Save AC Data`, and
other `cellOskDialog` prompts on both Linux and Windows (auto-disabled under `PS3_NO_USER_INPUT=1`,
`PAD_FILE`, `ACV_AUTOPAD=1`, or `ACV_OSK_OVERLAY=0`, with `PS3_OSK_TEXT` override preserved),
**targeting-reticle-coupled Keyboard + Mouse controls, dedicated `Aim & Reticle` calibration page (live FCS optics preview), unified closed-loop Tier-1.5 in-game mouse menus, continuous Workshop orbit drag, & 4-family dynamic in-game button glyphs** (`WASD` move,
**Chase Reticle** coupled directly to ACV's live `CLockSightManager::Update` targeting reticle projection & camera yaw/pitch angles for 1:1 angular turn drain across leg types and shoulder/pitch/Sniper-zoom tracking [default, customizable **`Cyan` / `Blue` / `Green` / `Orange` / `White`** color & **`25%..100%`** opacity translucent `+` crosshair + always-visible **Scan Mode** reticle in both Chase & Direct modes] + fixed **Direct Stick** leaky-velocity mode,
live-tunable **`Chase Elasticity`** [`25%..200%`], **`Stick Deadzone Comp.`** [`15%..45%` with convex monotonic soft-axial lift + `1.25 vpx` tight deadband + `140 ms` slow 1-count micro-aim accumulation so fine adjustments never stall], **`Aim Response Curve`** [`0.45..1.00`], **`Mouse Y Scale`** [`50%..200%`], `1.35×` reversal braking, live `ESC` / `L3+R3` (`[ DISPLAY, FPS & CONTROLS ]` | `[ AIM & RETICLE CALIBRATION ]`) switching, strict 3D-only `F2` / click-to-capture [never captures on FromSoft logo, Welcome Tips, loading screens, or garage] & `Esc` release, **Workshop / Assembly / Shop / Paint / View-Mode continuous hold-and-drag 3D AC camera orbit** [LMB on empty space or MMB anywhere rotates continuously until button release, while scroll wheel scrolls lists], **unified closed-loop `ListNav` Tier-1.5 DRB menu + `CMenuListCtrl` (`disp_cur`-aligned hitboxes, `circular_x`/`circular_y`, sub-dialog `focus_dlg_va` tracking, and strict `!shifts_view && !list_scrolling` hover policy preventing runaway scrolling in Workshop Cust./Paint/Emblem while clicking any visible row walks native `OnInput` + highlight bar straight to that exact row before confirming `Cross`) + `CMenuSliderCtrl` live drag + Options `◄ ►` stepper mouse control**
across boot popups, World Menu, Team Menu, Mission Select, Workshop, Assembly/Shop/Workshop Cust./Paint/Emblem lists, top horizontal part strips, Paint RGB/Material live-drag sliders, Options/Screen Settings volume/brightness/toggle/HUD-color bars, and in-game `SELECT`/`Tab` Pause Menu with automatic capture handoff, **dynamic KB+M / Xbox 360 / Steam Deck / PlayStation in-game button glyph hot-swap** [`button_glyphs=auto|kbm|ps3|xbox360|steamdeck`, smart controller-name auto-detection] using 100% original procedural DXT5 sheets with zero copyrighted data in git, `LMB`/`RMB` R/L weapons, `Q`/`E` shoulders, `Space`/`Shift`/`C`/`R`/`Tab`/`P`), and live-switchable video/audio/filter/frame-rate
settings (**Internal Resolution `720p` / `1080p` / `1440p` / `4K`** via `RSX_SCALE`, **Anti-Aliasing `OFF` / `FXAA` / `SMAA`** via `RSX_AA`, **Upscale / Output Filter `Bilinear` / `Sharp (Bicubic)` / `FSR 1.0 (EASU+RCAS)` / `CAS Sharpen`** via `RSX_OUTFILTER`, **Anisotropic Filtering `Auto` / `4x` / `8x` / `16x`** via `RSX_ANISO`, **live-toggleable `Frame Rate` `30 FPS (Native)` / `60 FPS`** via `port/acv_fps.*` [default `30 FPS (Native)`, supported in both Offline and Online PvP — verified `0.994×–1.016×` combat parity, ~25 Hz frame-rate-independent UDP netcode, `0.02–0.04 s` match clock parity, and `0.23–0.79 m` 3D remote AC sync across `60 vs 30` and `60 vs 60` live PvP], Borderless, `AUDIO_LAG_BLOCKS`, `SPURS_BOOST_MULTI_SPUS`, `Skip Boot Menu`), while
auto-skipping on `PAD_FILE` / `ACV_SKIP_MENU=1` / `ACV_AUTOPAD=1`.
With **zero synthetic hacks** in `run.sh`, **Patches 0001–0053** (including ZPASS-scoped label deferral, SPURS JobChain SDK jobs, NP/Voice queues, FSR 1.0 EASU+RCAS, and RSX local VRAM readback capping), **100% `JOBCRT Ver13` SPU coverage**
(all **28/28** EBOOT `JOBCRT` binaries lifted across both libspurs_jq Slot A & Slot B + JobChain worker
`jc_01A21F00`; `overlays=35/35`, `images=24/24`, `jobs=2/2`, `jc_jobs=1/1`, `0` SPU dispatch misses),
and 5 native SSE4.1/FMA EdgeGeometry hooks in `port/`, ACV:
- plays **clean, full-speed (`1.0000×`, 10 s continuous `NCC = +1.000000`) main-menu BGM, FMOD voice audio, and combat SFX** (`SPURS_ROUND_NOTIFY_SKIP=40459180,01D7A980,01D7AA00`; `187.5 blocks/s`, `0.0%` steady-state silence, `0` dropped frames/s) and **crisp 720p color `cellSail` FMV cinematics & picture-in-picture tutorial videos** (`Extra -> Cinematics -> acv_opening.pam`, `1280×720 @ 24 fps`, LPCM 6→2 ch, `301` decoded frames visually verified with clean `START` skip; plus `Basic Movement` PiP `.pam` inside live 3D at locked `30.00 FPS`),
- renders the **full World Menu & Select Mission satellite terrain map, `Team Menu`, `Extra -> Credits`, first-time empty-profile `Setup` -> Story 00 Prologue (`30.00 FPS`), and Workshop Assembly / Paint (verified Save `Yes` + `AutoSave2`) / 128-layer Emblem Editor / `Name AC` (`cellOskDialog`) / Shop (incl. live `Grind Blade` Overed Weapon activation/purge/6-blade charge in AC Test Arena at locked `30.00 FPS`) at 60 FPS — verified live at `720p` (`100%`), `1080p` (`150%`), `1440p` (`200%`), and `4K` (`300%` = `3840×2160`) internal resolution scales with live `FSR 1.0 (EASU+RCAS)` + `SMAA` + `16x` anisotropic filtering**,
- has been live-verified across **14 distinct Story, Order, Boss, Training, & PvP biomes at locked `30 FPS`** (`Story 00 Opening Invasion m0001` real-time 3D cutscene & empty-profile Prologue, `Story 01/02 Urban Highway m0100`, `Order 01 Abandoned Facility m2500`, `Order 02 / Story 01 Night City m0050`, `Story 03 Contaminated Wasteland m0300`, `Story 05 Underground Service Tunnel m0500`, `Story 06 Underground Highway Tunnel m0600`, `Story 09 Coastal Sector m0900`, `Story 09 Final Boss Exusia m1000` giant energy beam, `Mining Area m2000` + `Basic Movement` PiP tutorial, `Desert Canyon m2100`, `Urban Waterway m2200`, `Alpine Snow Mountains m2300`, `Night City Arena Boss m2700`, and `Offshore Facility / Desert / Alpine PvP`), with zero streetlamp light bleed, zero combat shader/label-poll stalls (`dma200k=0`), zero occlusion flicker, and zero `CellSpursJobChain` load hangs, and
- **supports experimental 2-player online Ranked & Player/Custom Match 1v1 PvP duels & Leaderboards over a private `psnr` server** (`HELLO` -> `CREATE_ROOM` -> `SEARCH_ROOMS` [Quick Match & Custom Match room browser] -> `JOIN_ROOM` -> mesh signaling -> 5 `SOCK_DGRAM_P2P` virtual ports -> synchronized Lobby/Briefing/3D PvP combat at **`30.00` / `30.07 FPS` simultaneously** -> mid-match disconnect detection `ALL ENEMIES DESTROYED` + `Versus Result` `+25 -> 1525` + `RECORD_SCORE` + `"was disconnected from the room."` + clean `LEAVE_ROOM` -> creating Room #2 & Match 2 PvP at `30/30 FPS`, plus working empty & populated `Free Leaderboards` and **zero unresolved online/voice/DRM NIDs**; experimental — no public matchmaking server yet).
End-user setup tooling (`scripts/spu_table.json`, `scripts/acv_setup.py`, `docs/setup-guide.md`) and a
zero-dependency `GPROG.DAT` **save editor & multiplayer-prep profile cloner** (`scripts/acv_save_edit.py`,
`--mp-ready` unlocking `99,999,999 Au`, Team Level 50, all 338 shop parts + 5 Overed Weapons, 93 missions,
543 emblems, and workshop items into isolated `gamedata/profiles/<name>/` without touching `gamedata/savedata/`)
ship with zero game bytes.
See `docs/07-resume.md` (Update 2026-12-04 15:00).

## Reached

1. Boots, loads its modules, opens the window (vkd3d backend), creates SPURS tasksets.
2. Runs its SPU programs through the lifted images (`work/spu-lifted/`, 24 images): the
   Dantelion2 graphics dispatcher and the DMA copy task that uploads textures.
   The FMOD mixer now runs after patches 0019/0020.
3. Reads its 01.03 update: `cellGameBootCheck` reports the patch and `cellGamePatchCheck`
   exists (`patches/0002-cellgame-patch-detection.patch`), so the game maps `patch:` to
   `/dev_hdd0/game/BLUS30516/USRDIR` and reads `bind/patch.bnd` (patched key guide, menu
   system). Without this it panics in `AppKeyGuide.cpp` (version 0x100 on disc, 0x101 wanted).
4. Finishes boot: fonts, shaders, filters, every `param/*.bin`, pads, trophies (NPWR03050),
   NP (offline), user info. Needs `patches/0001-spurs-round-notify-on-task-exit.patch`:
   the one-shot DMA copy tasks exit without the taskset's event flag being notified, and the
   main thread waited on it forever.
5. Renders its own dialogs at 30 fps and takes controller input: "It is recommended that you
   sign in" (OK), "You are not signed in" (OK / Cancel), "The following features will not
   be available offline" (OK). Driven from the pad file (`PAD_FILE=work/pad.txt`;
   `spectacle -b -n -f -o shot.png` for the screen). Masks are parsed with `strtoul` base 0,
   so write `0x4000` (CROSS) and `0x0020` (RIGHT), not `4000`. The "You are not signed in"
   dialog needs RIGHT then CROSS to pick Cancel.
6. After the last dialog: `cellSaveDataListLoad2` (no save). After the save-data check no
   input is needed; the hangar loads start about 100 s later on their own.
7. The LFQueue init path is fixed. `_cellSpursLFQueueInitialize` (0x011EE38B) and
   `cellSpursLFQueueAttachLv2EventQueue` (0x1656D49F) are routed to the lifted libsre via
   `LIBSRE_LLE_ONLY` in `run.sh`. Both return 0. The queue at 0x40459280 is Sony's layout:
   size 0x20, depth 0x10, buffer 0x40459300 (the pointer is the low half of the u64 at
   Q+0x18, so Q+0x1C). Before the pushes, the game opens its first `.dcx` files from
   `/dev_bdvd`: `model/ac/parts/hanger/hgr0001/hgr0001.tpf.dcx` and the `_m` / `_a`
   `.bnd.dcx` of `hgr0001` and `hgl0001`. The `/dev_hdd0` `ac_patch` copies fail to open,
   which is expected: the update has no such files.
8. Patch 0012 keeps the HLE taskset bitsets consistent, so Sony's
   `_cellSpursSendSignal` accepts the push. The four image-1 tasks (taskset 0x40457880,
   ids 60–63, entry 0x1a16c00, arg = queue 0x40459280) park, get signalled, and resume.
9. With `LIBSRE_LLE_ONLY` including the LFQueue NIDs, patch 0012, and
   `SPURS_ROUND_NOTIFY_SKIP=40459180` (now set by `run.sh`), the SPU decompresses
   the `.dcx` files: 39 jobs, zero inflate errors in `run-20261107-182619.log`
   (grep: 39 `[LFQPUSH]` records, no `EDGE ZLIB ERROR` or
   `edgeZlibInflateRawData failed` matches).
10. Loads `lang/jp/menu/fromlogo`, emblem thumbnails, pilot menu textures,
    `param/welcometips.bin`, and `sound/bgm.fsb`, then reaches the save-data screen
    with audio. `patches/0013-acv-diagnostics-and-round-notify-skip.patch` packages
    the selective round-notify skip and the diagnostics used to identify it.

## Resolved blocker: early round notification

Previously the screen stayed black after five DCX jobs: EDGE zlib saw the wrong
compressed bytes and rejected the output size. The generic taskset round notifier
faked the decompressor flag (0x40459180) when idle poppers parked, releasing the
PPU wait before inflation finished; the loader then refilled the shared staging
buffer mid-job. Skipping round notification for this flag leaves completion to
the SPU's work counter and event-flag code. The earlier missing-payload-read
hypothesis was superseded by the per-push dumps. Details are in
`docs/07-resume.md` (Update 18:30), `docs/10-dcx-submit-protocol.md`, and
`docs/09-lfqueue-push-analysis.md` (the push-side fix in 0012).

## Resolved: FMOD mixer and Start Game

Patches 0017/0018 execute JobQueue jobs loaded into local store, with kernel
service handoff and Sony poll-return packing. Start Game loads the garage's
models and AC textures. Patch 0019 interprets runtime-loaded SPU code, including
FMOD DSP plugins; patch 0020 fixes return ownership so mixer rounds no longer
leak host frames into the recursion guard. In run-20261108-011943.log, depth
stayed at 9 with 17,927 real completions of 0x01D7A980 and no blocked waits or
assertions (`docs/07-resume.md`, Update 01:40; docs/16–20).

Both `0x01D7A980` (FMOD mix completion) and `0x01D7AA00` (FMOD SPU MP3 stream-decode completion) are
SPU-owned and listed in `SPURS_ROUND_NOTIFY_SKIP=40459180,01D7A980,01D7AA00` (both `run.sh` and
`port/acv_config.cpp`). Previously omitting `01D7AA00` caused SPURS round-notify to poke the MP3 decoder
wait flag at `187.5 Hz`, making BGM choppy and ~3–4× too fast. The earlier forced-A assertions
and stalled mixer are historical, not current blockers. The DLC-bank hide
(`PS3_FS_HIDE=acv_dlc_stationary.fev`, patch 0016) previously bypassed the
DLC loader stall and reached Basic Guide; mixer execution was subsequently fixed.

## Reached at 04:45 on 2026-11-08: lobby and Select Mission render

The black lobby was caused by FIFO self-JUMP handling, not a lost dispatcher
wakeup. ACV appends a segment behind a park while PUT already points farther
on, then patches the park 2–6 ms later. Immediate GET-to-PUT resync skipped the
segment and its label-255 release, leaving the main thread waiting forever
(`docs/22-lobby-black-screen-diagnosis.md`, `docs/23-self-jump-fifo-mechanism.md`, `docs/24-lobby-jump-park-verification.md`, `docs/07-resume.md` Update 04:45).

Patch 0023 adds `GCM_JUMP_PARK_WAIT_MS=<ms>` to poll inside the drain pass;
`run.sh` sets 3000. In run-20261108-042957.log, 65,536+ parks were patched in
2–6 ms with no timeouts. The lobby renders at 30–40 fps; automated CROSS
presses advance World Menu -> Start Mission -> Select Mission. Screenshots:
`work/shots/20261108-042957-500.png` and `-704.png`.
The satellite map is missing (dark blue grid remains) and mission markers are
noise squares. Their cause is unconfirmed; the next step is a triggered frame
capture and texture-path diagnosis in `docs/25-select-mission-textures.md`.

## Also open
- Lifted-task SPU printf/read_ls ownership and mailbox acknowledgements remain
  unresolved (`spu_id=0`); the diagnostic dump exposes text but does not fix that path.
- `lv2 syscall 144` is stubbed (called 6 times at boot).
- The game picks `lang/jp` for some params (`lang/jp/param/missioninfo.bin`); check the
  system-language HLE.
- 45 DLC `.edat` params in the update need a RIF key from the player's RAP (`run.sh` derives `PS3_RIF_KEY` automatically via `scripts/rap2rifkey.py`). `sceNpDrmIsAvailable` (`0xAD218FAF`) is implemented in Patch `0047`; `0` unresolved NIDs are hit across offline campaign, DLC load, Leaderboards, Voice, and live 2P online PvP.
