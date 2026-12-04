# Third-Party Notices & Attributions

This repository contains only original port glue, launcher/input/HUD code, build
scripts, documentation, and runtime patches. It does **not** include any
copyrighted game code, game assets, encryption keys, or Sony PlayStation 3
firmware.

## Embedded Third-Party Data

### Fira Sans (SIL Open Font License 1.1)
- **Used in:** `port/acv_font.h` (pre-baked `32x32` signed-distance-field glyph
  atlas for the in-window D3D12 launcher and `F1` HUD overlay).
- **Upstream:** Fira Sans by Carrois Apostrophe / Mozilla (`FiraSans-Medium`).
- **License:** SIL Open Font License, Version 1.1 (`OFL-1.1`).
  - Full license text: <https://openfontlicense.org/open-font-license-official-text/>
  - No Reserved Font Names are claimed by this project; the embedded bitmap/SDF
    tables are used strictly as UI typography within the compiled executable.

## External Runtime & Tooling (Not Bundled; Cloned Separately)

### ps3recomp (MIT License)
- **Upstream:** <https://github.com/sp00nznet/ps3recomp>
- **Copyright:** Copyright (c) 2026 Ned Heller / sp00nznet
- **License:** MIT License.
- **Usage:** Checked out separately by the user at pinned commit
  `9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` and patched locally via
  `scripts/apply_patches.sh`.

### Soulbrandt (Reference Architecture)
- **Upstream:** <https://github.com/JonathanDC64/Soulbrandt>
- **Usage:** Architectural reference for PS3 static recompilation workflow,
  portable toolchain packaging, and firmware LLE integration.

## Release-Bundled & On-Demand Open-Source Components

Prebuilt GitHub Releases (`OveredV-x86_64.AppImage` and `OveredV-win64.zip`)
and the Setup Wizard's on-demand toolchain cache (`scripts/toolchain.json`) use
the following unmodified open-source components:

- **FFmpeg 8.1.3** (`libavcodec` + `libavutil`, MPEG-2 video decoder and parser
  only): **LGPL-2.1-or-later**. Upstream source archive:
  <https://ffmpeg.org/releases/ffmpeg-8.1.3.tar.xz>
  (SHA-256 `7138d28c96d9d3e3af4ee3d8cad72741f8ffb40da90c1112235dea3ecd3178a3`).
  Loaded dynamically at runtime; users may replace the shared library / DLLs
  with their own ABI-compatible build.
- **SDL2**: **Zlib License** (<https://github.com/libsdl-org/SDL>).
- **vkd3d 2.1** (Linux AppImage D3D12-on-Vulkan runtime): **LGPL-2.1-or-later**
  (<https://dl.winehq.org/vkd3d/source/vkd3d-2.1.tar.xz>).
- **glslang / SPIRV-Tools** (Linux AppImage shader compilation): **Apache-2.0 /
  BSD-3-Clause** (<https://github.com/KhronosGroup/glslang>).
- **LLVM / Clang + LLD 22.1.8** (on-demand portable compiler downloaded into
  `<data_dir>/tools/llvm` when no local Clang is present):
  **Apache-2.0 WITH LLVM-exception** (<https://github.com/llvm/llvm-project>),
  with minimal **libxml2 2.9.14** (**MIT License**) on Linux.
- **Python 3.13** (on-demand portable runtime downloaded into
  `<data_dir>/tools/python` when no Python >= 3.10 is present):
  **PSF-2.0** (official Windows embeddable package from <https://www.python.org/>;
  Linux standalone package from <https://github.com/astral-sh/python-build-standalone>).

## Trademarks

*Armored Core V* is a registered trademark of FromSoftware, Inc. and Bandai
Namco Entertainment Inc. PlayStation and PS3 are registered trademarks of Sony
Interactive Entertainment Inc. This is an independent, non-commercial
preservation and interoperability project and is not affiliated with or endorsed
by FromSoftware, Bandai Namco, or Sony.
