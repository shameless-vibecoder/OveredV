# OveredV

A static recompilation of *Armored Core V* for PlayStation 3 to a native Linux / Windows executable, built on [ps3recomp](https://github.com/sp00nznet/ps3recomp) (inspired by [Soulbrandt](https://github.com/JonathanDC64/Soulbrandt)).

> **Supported Version — `BLUS30516` (US) v01.03 ONLY**
>
> This project targets **only** the North American PlayStation 3 release **`BLUS30516`** patched to **Update `01.03`** (decrypted `EBOOT.elf` SHA-256 `6adc2112efb2fde0bdf630802388cd24bd0c3465e994bfb54d37481b9fa3d801`, `30,608,792` bytes).
> Unpatched `01.00`, European (`BLES01440`), and Japanese (`BLJM60378`) builds have different binary addresses and SPU layouts and are **not supported in v0.1**.

> **Clean-Room & Legal Notice**
>
> This repository contains **only** original scripts, port glue, launcher/UI code, runtime patches, and documentation. It contains **no copyrighted game code, no game assets, no encryption keys, and no Sony firmware**. You must supply your own legally dumped `BLUS30516` disc files, `01.03` update, and PS3 firmware modules. **Never share or commit `work/`, `build/`, or `gamedata/`.**

## Current Status (v0.1)

- **Campaign & Modes:** Playable vanilla Story, Order, Boss, Training, and 2-player online PvP across 14+ verified biomes (including empty-profile Story 00 Prologue through Story 09 Final Boss, Overed Weapons, Workshop, Assembly, Shop, Paint, 128-layer Emblem Editor, Team Menu, Credits, and crisp 720p `cellSail` FMV cinematics & PiP tutorials).
- **Performance & Graphics:**
  - Locked **30 FPS** native gameplay (`60 FPS` menus/garage) with zero-gap `1.0000×` audio and 100% (`28/28`) `JOBCRT Ver13` SPU overlay coverage + SSE4.1/FMA EdgeGeometry acceleration.
  - Live-switchable internal resolution (**`720p`**, **`1080p`**, **`1440p`**, **`4K`**), Anti-Aliasing (**`FXAA`**, **`SMAA`**), Upscaling/Output Filters (**`Bilinear`**, **`Sharp (Bicubic)`**, **`FSR 1.0 (EASU+RCAS)`**, **`CAS Sharpen`**), and Anisotropic Filtering (**`4x`/`8x`/`16x`**) — all applied live on the next frame via **`F1`** with no restart.
  - Experimental **offline-only `60 FPS (SP Test)`** toggle (default OFF; hard-locked OFF whenever Online / Custom Server mode is active).
- **Native PC Controls, Mouse Menus, & Launcher:**
  - ACV-themed in-window D3D12 pre-boot launcher & 2-page **`F1`** live HUD overlay (`8×`-supersampled Fira Sans SDF typography, procedural orange chevron hardware cursor, isolated Save Profiles, native in-window `cellOskDialog` keyboard text input).
  - Full controller-free **Keyboard + Mouse** controls with a dedicated **`Aim & Reticle`** calibration tab (targeting-reticle-coupled **`Chase Reticle`** + Scan Mode reticle + **`Direct Stick`**, customizable color/opacity/elasticity/sensitivity/deadzone comp./curve).
  - Unified in-game mouse menu navigation (`CMenuListCtrl` rows/grids, Paint sliders, Options steppers, continuous hold-drag 3D Workshop camera orbit) and **4-family dynamic in-game button glyphs** (`Auto` / `KB+M` / `PlayStation` / `Xbox 360` / `Steam Deck`).
- **Online Multiplayer (`psnr`):** Live 2-player Ranked & Player/Custom Match 1v1 PvP duels and Leaderboards against a private `psnr` server (configurable endpoint + `P2P UDP Port`).

## Required User-Supplied Inputs (Not in Git)

1. **Base disc dump (`BLUS30516`):** `PS3_GAME/` (mounted read-only via `PS3_VFS_ROOT`).
2. **Update `01.03`:** Installed under `gamedata/dev_hdd0/game/BLUS30516/`, plus decrypted `EBOOT.BIN` -> `work/game/EBOOT.elf` (decryptable via `rpcs3 --decrypt`).
3. **Decrypted PS3 firmware PRXs:** `work/firmware/libsre.prx` and `work/firmware/libspurs_jq.prx` (from `dev_flash/sys/external/`).
4. **Optional DLC `.rap`:** `UP0700-BLUS30516_00-ACVDLC0000010000.rap` (converted locally at launch via `scripts/rap2rifkey.py` so the `01.03` `.edat` parameter files open).

## Quick Start

### 1. Clone `ps3recomp` at the pinned commit

```bash
git clone https://github.com/sp00nznet/ps3recomp.git ps3recomp
git -C ps3recomp checkout 9ff4bd239f6c22ec03efc3fc0de52993ded21fbc
```

### 2. Verify inputs, apply patches, lift, and build

```bash
# Verify toolchain, pinned ps3recomp checkout, and SHA-256 digests of your inputs
python3 scripts/acv_setup.py --check

# Apply patches/0001..0048, lift PPU + SPU + firmware PRXs, and build build/OveredV
python3 scripts/acv_setup.py --run --apply-patches --jobs 8
```

### 3. Optional: Package a Single-File Linux AppImage

Package your locally built `build/OveredV` and its non-system runtime libraries (`vkd3d`, `glslang`, `SPIRV-Tools`, `SDL2`/`SDL3`) into a single self-contained **`OveredV-x86_64.AppImage`** (no loose `.sh` launcher needed; runs on Linux systems with a glibc matching or newer than the build host — build on an older baseline distro/container if moving a single AppImage to an older glibc host such as SteamOS):

```bash
./scripts/build_appimage.sh
```

> **Note:** Like `build/` and `work/`, your compiled `OveredV-x86_64.AppImage` contains code lifted from your copy of `EBOOT.elf` — keep it for personal use only and never redistribute it.

### 4. Launch

- **Linux (AppImage):**
  ```bash
  ./OveredV-x86_64.AppImage
  ```
  Place `OveredV-x86_64.AppImage` next to `gamedata/` and `work/game/EBOOT.elf` (or `EBOOT.elf`), or point `PS3_VFS_ROOT` / `gamedata/acv_paths.env` to your `PS3_GAME/` dump.
- **Linux (direct launcher script):**
  ```bash
  # Point to your BLUS30516 disc dump (or place PS3_GAME/ under ./gamedata/PS3_GAME/)
  PS3_VFS_ROOT="/path/to/Armored Core V" ./run.sh
  ```
  You can also save `PS3_VFS_ROOT`, `PS3_DEV_FLASH`, or `RPCS3_DIR` once in `gamedata/acv_paths.env` (gitignored) so both `./OveredV-x86_64.AppImage` and `./run.sh` launch directly with no arguments.
- **Windows:**
  ```bat
  set PS3_VFS_ROOT=C:\path\to\Armored Core V
  run.bat
  ```

## Documentation & Utilities

- [`docs/setup-guide.md`](docs/setup-guide.md) — Complete build instructions, controls, runtime knobs, and `acv_save_edit.py` usage.
- [`docs/03-boot-status.md`](docs/03-boot-status.md) — Compatibility matrix, verified biomes, and performance notes.
- [`docs/07-resume.md`](docs/07-resume.md) — Engineering changelog and detailed technical history.
- `scripts/acv_save_edit.py` — Zero-dependency `GPROG.DAT` save inspector, validator, editor, and isolated `--mp-ready` profile cloner.
- [`LICENSE`](LICENSE) & [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) — MIT license and third-party attributions (`ps3recomp`, Fira Sans SIL OFL 1.1).
