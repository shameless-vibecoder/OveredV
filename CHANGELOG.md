# Changelog

All notable user-facing changes to **OveredV** are documented here.
Each tagged release automatically publishes its matching section below as the GitHub Release patch notes.

## [v0.1.7-alpha] - 2026-12-05

### Controller & Menu Navigation
- **Redesigned 2D spatial D-pad / Left-Stick navigation** across the Pre-Boot Launcher and In-Game Overlay:
  - All 5 top-left sidebar section tabs (**Save Profiles**, **Online (Exp.)**, **Display & Audio**, **Controls (KB+M)**, **Aim & Reticle**) are now directly focusable and highlighted with the focus frame and directional caret, along with **LAUNCH GAME** and **QUIT** on the left rail.
  - Highlighting a sidebar tab previews that section live; pressing **Right** or **A** enters the section's controls, and pressing **Left** or **B** returns cleanly to the active tab without accidental tab switches.
  - Fixed 2-column grids (**Controls (KB+M)** 2×2 settings and **In-Game Overlay Page 0** left/right columns) and made both In-Game Overlay top page tabs D-pad navigable.
  - **`A` (Cross)** selects/toggles or cycles `< Value >` settings forward; **`X` (Square)** steps `< Value >` settings backward.
  - Pre-boot opens with controller focus visible immediately when a gamepad is connected (such as on Steam Deck), while keeping mouse/trackpad hover seamless on desktop.

### Documentation & Release Pipeline
- Added a prominent **Platform Testing Disclaimer** to the top of `README.md` noting primary testing on CachyOS and SteamOS (Steam Deck) with minimal Windows testing.
- Automated per-version **patch notes** on GitHub Releases from `CHANGELOG.md` (with commit-history fallback).

---

## [v0.1.6-alpha] - 2026-12-05

### Steam Deck & Linux Performance
- **Fixed broken shader cache inside the AppImage** (`PS3_SHADER_CACHE` was unset, causing silent `EROFS` writes inside the read-only AppImage squashfs mount and 9+ second shader/PSO stalls on every launch). Shaders now persist in `~/.local/share/OveredV/shader_cache` (and `<data_dir>/shader_cache` on Windows), cutting warm transition stutter from `9.01s` down to `0.03s`.
- **Cut Linux/Steam Deck 3D `render_frame` CPU overhead in half** by capping oversized RSX-local VRAM CPU readbacks (`RSX_WRITE_COLOR_MAX_LOCAL_PX=65536`) while preserving host-DMA paint/decal baking and exposure targets.
- **Silenced hot `cellSpurs` stdout spam** (~244 lines/sec) unless `PS3_VERBOSE=1` is enabled.

### Controller Menu Support
- Added initial controller navigation (`SDL_GameController` on Linux/Steam Deck including pre-boot, XInput + Sony HID on Windows) across the Pre-Boot Menu, In-Game Overlay, modals, and In-Game OSK, with a pad-release guard so closing menus never bleeds button presses into gameplay.

---

## [v0.1.5-alpha] - 2026-12-05

### Audio Fixes
- **Fixed missing mission music and SFX** (where only vocals played in missions) by resolving FMOD DSP/bank playback issues on Linux/Steam Deck and desktop.
- **Fixed choppy combat audio** by tuning audio buffering and runtime scheduling so mission audio stays clean under load.

---

## [v0.1.4-alpha] - 2026-12-05

### Steam Deck & New-Profile Fixes
- **Fixed empty Select Emblem screen** when creating a new save profile on Steam Deck by ensuring required `USRDIR` emblem/param assets are preserved during game extraction/setup.
- **Fixed Steam Deck mouse detection** and cursor/input handling in Desktop and Game Mode.

### Windows Setup Fixes
- Fixed Windows `>2 GB` file/build handling and toolchain compilation issues in the Setup Wizard and split game module build.

---

## [v0.1.3-alpha] - 2026-12-05

### Firmware Compatibility
- **Dynamic PS3 firmware PRX support:** Setup Wizard and recompiler now accept official PS3 firmware **`4.8x`–`4.92+`** (`libsre.sprx` / `libspurs_jq.sprx`) dynamically instead of requiring one hardcoded firmware hash.

---

## [v0.1.2-alpha] - 2026-12-05

### Controls & Steam Deck Usability
- **Changed In-Game Overlay toggle** to **`ESC`** (keyboard) and **`L3 + R3`** (click both sticks on controller / Steam Deck), keeping `F1` as fallback.
- **Hardened Steam Deck Setup Wizard builds** with clearer diagnostics and readable error logs on the Deck's 1280×800 screen.

---

## [v0.1.1-alpha] - 2026-12-05

### Setup Wizard & Steam Deck / EmuDeck Polish
- Added direct **decrypted `.iso` / `.dec.iso` extraction** in the Setup Wizard (no manual extraction required).
- Added automatic **Sony Update `01.03` PKG download & installation** (with local `.pkg` / `EBOOT.BIN` support).
- Added automatic **RPCS3 / EmuDeck path and save detection** on Steam Deck and Linux.

---

## [v0.1.0-alpha] - 2026-12-04

### Initial Alpha Release
- First standalone clean-room releases for **Linux (`OveredV-x86_64.AppImage`)** and **Windows (`OveredV-win64.zip`)** with bundled graphical Setup Wizard, zero-install portable toolchain bootstrap, and LGPL MPEG-2 FMV playback.
- Playable Campaign, Order Missions, Bosses, Workshop, Assembly, Paint, Emblem Editor, Shop, Overed Weapons, and FMVs for *Armored Core V* (`BLUS30516` US v01.03).
- Native 30 FPS gameplay (60 FPS menus/garage) + optional offline-only 60 FPS SP Test mode, live `720p`–`4K` internal scaling, `FXAA`/`SMAA`, `FSR 1.0`/`CAS`/`Sharp` upscaling, `16x` anisotropic filtering, full Keyboard + Mouse support (Chase Reticle & Direct Stick), live-switching controller glyphs, isolated Save Profiles, and experimental `psnr` online play.
