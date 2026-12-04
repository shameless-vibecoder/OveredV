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
- **Usage:** Architectural reference for PS3 static recompilation workflow and
  firmware LLE integration.

## Trademarks

*Armored Core V* is a registered trademark of FromSoftware, Inc. and Bandai
Namco Entertainment Inc. PlayStation and PS3 are registered trademarks of Sony
Interactive Entertainment Inc. This is an independent, non-commercial
preservation and interoperability project and is not affiliated with or endorsed
by FromSoftware, Bandai Namco, or Sony.
