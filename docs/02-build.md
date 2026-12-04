# 02. Building

Checkouts (not in git; clone them beside this file's folder):

- `ps3recomp/`: https://github.com/JonathanDC64/ps3recomp at commit
  `9ff4bd239f6c22ec03efc3fc0de52993ded21fbc` (tag `des-0.14.0-4`, the one Soulbrandt 0.1.0 shipped with).
- `soulbrandt-ref/`: https://github.com/JonathanDC64/Soulbrandt, for reference only (its `port/` is the
  Demon's Souls host; its `docs/` describe the Linux build and the split game library).

Packages (CachyOS/Arch): clang, cmake, ninja, sdl2, vulkan-headers, vkd3d, ffmpeg (headers), glslang,
spirv-tools, python.

## Lift

    python3 ps3recomp/tools/ppu_loader.py work/game/EBOOT.elf -o work/loader
    python3 ps3recomp/tools/ppu_lifter.py work/game/EBOOT.elf \
        --functions work/loader/EBOOT.functions.json --hle-stubs work/loader/EBOOT.imports.json \
        --shadow-stack --chunk-lines 150000 --output work/recomp -j 16

## Build

`port/` is ps3recomp's `templates/project` with these changes: the executable is `ACVRecomp`, the lifted
sources come from `../work/recomp`, SPU from `../work/spu-lifted`, the runner is ps3recomp's
instrumented `runtime/ppu/tests/boot_main.cpp` (crash filter, watchdog, debug console) rather than the
template's bare `main.cpp`, and the lifted chunks compile at `-O1 -msse4.1 -fwrapv` (fast to build; raise
to -O2 later for speed).

    cmake -S port -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
        -DPS3RECOMP_DIR=$PWD/ps3recomp -DRECOMP_DIR=$PWD/work/recomp \
        -DPS3RECOMP_RSX_D3D12_VKD3D=ON -DPS3RECOMP_RSX_VULKAN=ON -DPS3RECOMP_FFMPEG_RUNTIME=ON
    ninja -C build -j 14

On Linux `boot_main.cpp` presents through the D3D12-on-vkd3d backend (what Demon's Souls first ran on
on Linux). The portable renderer (`PS3RECOMP_RSX_HAL`) needs configure-time downloads of glslang,
SPIRV-Tools, Vulkan-Headers and volk, so it is left for later.

## Run

    PS3_VFS_ROOT=<folder holding PS3_GAME> ./build/ACVRecomp work/game/EBOOT.elf
