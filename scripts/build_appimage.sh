#!/usr/bin/env bash
# Package a locally compiled OveredV binary (build/OveredV) into a self-contained
# Linux AppImage (OveredV-x86_64.AppImage) that bundles non-base runtime libraries
# (vkd3d, glslang, SPIRV-Tools, SDL2/SDL3), rap2rifkey.py, icon, desktop entry, and
# a portable AppRun launcher.
#
# Usage:
#   ./scripts/build_appimage.sh [--out OveredV-x86_64.AppImage] [--no-download]
#
# Clean-room note:
#   The resulting .AppImage contains statically recompiled game code from YOUR copy
#   of EBOOT.elf. Keep it for personal use only and never upload or redistribute it.
set -euo pipefail

DIR="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$DIR/OveredV-x86_64.AppImage"
BIN="$DIR/build/OveredV"
APPDIR="$DIR/work/AppDir"
NO_DOWNLOAD=0
APPDIR_ONLY=0

while [ $# -gt 0 ]; do
    case "$1" in
        --out)
            [ $# -ge 2 ] || { echo "ERROR: --out requires a path" >&2; exit 2; }
            OUT="$2"; shift 2 ;;
        --bin)
            [ $# -ge 2 ] || { echo "ERROR: --bin requires a path" >&2; exit 2; }
            BIN="$2"; shift 2 ;;
        --appdir)
            [ $# -ge 2 ] || { echo "ERROR: --appdir requires a path" >&2; exit 2; }
            APPDIR="$2"; shift 2 ;;
        --no-download)
            NO_DOWNLOAD=1; shift ;;
        --appdir-only)
            APPDIR_ONLY=1; shift ;;
        -h|--help)
            sed -n '2,15p' "$0"; exit 0 ;;
        *)
            echo "ERROR: unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [ ! -x "$BIN" ]; then
    echo "ERROR: $BIN not found or not executable." >&2
    echo "Build first with: python3 scripts/acv_setup.py --run --apply-patches" >&2
    exit 1
fi

# Validate staging and output paths so --appdir can never delete an unrelated
# directory (e.g. repo root or $HOME) and in-repo outputs stay strictly in
# gitignored paths so game-derived binaries can never be committed by accident.
python3 -B - "$DIR" "$BIN" "$APPDIR" "$OUT" "$APPDIR_ONLY" <<'PY'
import os, sys
from pathlib import Path

repo = Path(os.path.realpath(sys.argv[1]))
bin_p = Path(os.path.realpath(sys.argv[2]))
appdir = Path(os.path.realpath(sys.argv[3]))
out_p = Path(os.path.realpath(sys.argv[4]))
appdir_only = sys.argv[5] == "1"
home = Path(os.path.realpath(os.path.expanduser("~")))

def is_same_or_inside(child: Path, parent: Path) -> bool:
    try:
        child.relative_to(parent)
        return True
    except ValueError:
        return False

if appdir in (Path("/"), home, repo) or is_same_or_inside(repo, appdir) or is_same_or_inside(bin_p, appdir):
    sys.exit(f"ERROR: Refusing unsafe --appdir path: {appdir}")

if is_same_or_inside(appdir, repo):
    allowed_stage = (
        is_same_or_inside(appdir, repo / "work")
        or is_same_or_inside(appdir, repo / "build")
        or appdir == repo / "AppDir"
    )
    if not allowed_stage:
        sys.exit(
            f"ERROR: In-repo --appdir '{appdir}' must be inside work/, build/, or AppDir/ "
            "(all gitignored) to prevent tracking game-derived binaries."
        )

if appdir.exists():
    if appdir.is_symlink() or not appdir.is_dir():
        sys.exit(f"ERROR: Refusing to overwrite non-directory/symlink --appdir: {appdir}")
    marker = appdir / ".overedv-appdir-marker"
    entries = list(appdir.iterdir())
    if entries and not marker.is_file():
        sys.exit(
            f"ERROR: Refusing to delete non-empty directory without OveredV staging marker: {appdir}\n"
            "Pass a new/empty directory or remove it manually first."
        )

if not appdir_only:
    if is_same_or_inside(out_p, repo):
        allowed_out = (
            out_p.name.endswith(".AppImage")
            or is_same_or_inside(out_p, repo / "work")
            or is_same_or_inside(out_p, repo / "build")
        )
        if not allowed_out:
            sys.exit(
                f"ERROR: In-repo --out '{out_p}' must end in .AppImage or live under work/ or build/ "
                "(gitignored) to prevent tracking game-derived binaries."
            )
    if out_p.exists() and out_p.is_dir():
        sys.exit(f"ERROR: --out points to a directory: {out_p}")
PY

rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib" "$APPDIR/usr/share/overedv"
printf 'OveredV AppDir staging marker\n' > "$APPDIR/.overedv-appdir-marker"

echo "==> Staging OveredV binary and helpers into $APPDIR"
install -m 0755 "$BIN" "$APPDIR/usr/bin/OveredV"
install -m 0644 "$DIR/scripts/rap2rifkey.py" "$APPDIR/usr/share/overedv/rap2rifkey.py"

# Bundle non-system-base shared libraries (vkd3d, glslang, SPIRV-Tools, SDL2/SDL3)
# so the AppImage runs as a single self-contained executable on Linux systems with
# a compatible host glibc/libstdc++ (core libc/libstdc++/Vulkan/X11/Wayland/audio
# driver libs stay on the host). To run on an older glibc target (e.g. SteamOS or
# older Ubuntu LTS), build on that oldest target distro/container.
bundle_lib() {
    local src="$1"
    local soname="$2"
    if [ ! -r "$src" ]; then
        echo "ERROR: Required shared library not readable: $soname ($src)" >&2
        exit 1
    fi
    local real
    real="$(readlink -f "$src")"
    if [ ! -r "$real" ]; then
        echo "ERROR: Resolved shared library not readable: $soname ($real)" >&2
        exit 1
    fi
    if [ ! -e "$APPDIR/usr/lib/$soname" ]; then
        cp -L "$real" "$APPDIR/usr/lib/$soname"
        chmod 0755 "$APPDIR/usr/lib/$soname"
        echo "  + bundled $soname ($(du -h "$APPDIR/usr/lib/$soname" | cut -f1))"
    fi
}

is_bundle_candidate() {
    case "$1" in
        libvkd3d*.so*|libglslang*.so*|libSPIRV*.so*|libSDL2*.so*|libSDL3*.so*)
            return 0 ;;
        *)
            return 1 ;;
    esac
}

echo "==> Bundling non-base shared libraries"
LDD_OUT="$(ldd "$BIN")"
PARSED_LIBS="$(python3 -B - "$LDD_OUT" <<'PY'
import re, sys
text = sys.argv[1]
missing = []
rows = []
for raw in text.splitlines():
    line = raw.strip()
    if not line:
        continue
    if "=>" in line:
        left, right = line.split("=>", 1)
        soname = left.strip()
        right = right.strip()
        if right.startswith("not found"):
            missing.append(soname)
            continue
        m = re.match(r"^(.*?)\s+\(0x[0-9a-fA-F]+\)$", right)
        path = m.group(1).strip() if m else right
        if soname and path:
            rows.append((soname, path))
if missing:
    sys.exit("ERROR: Unresolved shared libraries reported by ldd: " + ", ".join(missing))
for s, p in rows:
    print(f"{s}\t{p}")
PY
)"
while IFS=$'\t' read -r soname libpath; do
    if [ -n "$soname" ] && is_bundle_candidate "$soname"; then
        bundle_lib "$libpath" "$soname"
    fi
done <<< "$PARSED_LIBS"

# Arch/CachyOS ships sdl2-compat, where libSDL2-2.0.so.0 dlopens libSDL3.so.0 at runtime.
# Bundle libSDL3.so.0 whenever the bundled libSDL2 references it so sdl2-compat does
# not fail on hosts without system SDL3 installed.
if [ -r "$APPDIR/usr/lib/libSDL2-2.0.so.0" ] && LC_ALL=C grep -aq "libSDL3\.so\.0" "$APPDIR/usr/lib/libSDL2-2.0.so.0"; then
    sdl3_src=""
    if command -v ldconfig >/dev/null 2>&1; then
        sdl3_src="$(ldconfig -p 2>/dev/null | awk '!found && /libSDL3\.so\.0[[:space:]]/ && /x86-64/ {sub(/^.*=>[[:space:]]*/, ""); print; found=1}')"
    fi
    if [ -z "$sdl3_src" ] || [ ! -r "$sdl3_src" ]; then
        for cand in /usr/lib/libSDL3.so.0 /usr/lib64/libSDL3.so.0 /usr/lib/x86_64-linux-gnu/libSDL3.so.0; do
            if [ -r "$cand" ]; then
                sdl3_src="$cand"
                break
            fi
        done
    fi
    if [ -z "$sdl3_src" ] || [ ! -r "$sdl3_src" ]; then
        echo "ERROR: Bundled libSDL2-2.0.so.0 (sdl2-compat) requires libSDL3.so.0, but libSDL3.so.0 could not be found." >&2
        exit 1
    fi
    bundle_lib "$sdl3_src" "libSDL3.so.0"
fi

# Report host glibc ABI floor so users know the minimum glibc version needed to run this build.
if command -v readelf >/dev/null 2>&1; then
    MAX_GLIBC="$(python3 -B - "$APPDIR/usr/bin/OveredV" "$APPDIR/usr/lib" <<'PY'
import re, subprocess, sys
from pathlib import Path

files = [Path(sys.argv[1])] + sorted(Path(sys.argv[2]).glob("*.so*"))
best = None
for f in files:
    if not f.is_file():
        continue
    out = subprocess.run(["readelf", "-V", str(f)], capture_output=True, text=True).stdout
    for m in re.finditer(r"GLIBC_(\d+)\.(\d+)(?:\.(\d+))?", out):
        ver = (int(m.group(1)), int(m.group(2)), int(m.group(3) or 0))
        if best is None or ver > best:
            best = ver
if best is not None:
    print(f"GLIBC_{best[0]}.{best[1]}" + (f".{best[2]}" if best[2] else ""))
PY
)"
    if [ -n "$MAX_GLIBC" ]; then
        echo "  i host ABI floor: $MAX_GLIBC (build on oldest target distro/container for older glibc systems)"
    fi
fi

echo "==> Generating OveredV 256x256 icon"
python3 -B - "$APPDIR/overedv.png" <<'PY'
import math, struct, sys, zlib

out_path = sys.argv[1]
W = H = 256
px = bytearray(W * H * 4)

def put(x, y, r, g, b, a=255):
    if 0 <= x < W and 0 <= y < H:
        i = (y * W + x) * 4
        if a >= 255 or px[i + 3] == 0:
            px[i:i+4] = bytes((r, g, b, a))
        else:
            fa = a / 255.0
            ia = 1.0 - fa
            px[i]   = int(r * fa + px[i] * ia)
            px[i+1] = int(g * fa + px[i+1] * ia)
            px[i+2] = int(b * fa + px[i+2] * ia)
            px[i+3] = min(255, int(a + px[i+3] * ia))

def seg_dist(x, y, ax, ay, bx, by):
    vx, vy = bx - ax, by - ay
    wx, wy = x - ax, y - ay
    l2 = vx * vx + vy * vy
    t = 0.0 if l2 == 0.0 else max(0.0, min(1.0, (wx * vx + wy * vy) / l2))
    dx, dy = x - (ax + t * vx), y - (ay + t * vy)
    return math.hypot(dx, dy)

cx = cy = 127.5
for y in range(H):
    for x in range(W):
        # Chamfered octagonal armored plate silhouette (wide flat edges + 45-deg corners)
        ax, ay = abs(x - cx), abs(y - cy)
        d_oct = max(ax - 116.0, ay - 116.0, (ax + ay) * 0.70710678 - 134.0)
        if d_oct > 1.5:
            continue
        # Gunmetal vertical gradient with subtle blueprint grid
        t = y / (H - 1)
        br = int(20 + 10 * (1.0 - t))
        bg = int(25 + 12 * (1.0 - t))
        bb = int(32 + 16 * (1.0 - t))
        if (x % 32 == 0 or y % 32 == 0) and d_oct < -10.0:
            br += 6; bg += 11; bb += 14
        # Outer steel bevel + cyan inner trim
        if -5.5 <= d_oct <= 0.5:
            br, bg, bb = 62, 76, 94
        elif -10.0 <= d_oct <= -7.5:
            br, bg, bb = 72, 184, 206
        alpha = 255 if d_oct <= 0.0 else int(max(0.0, 1.0 - d_oct / 1.5) * 255)
        put(x, y, br, bg, bb, alpha)

        # Cyan ACV lock-on reticle arcs (drawn behind the V emblem)
        d_c = math.hypot(x - cx, y - cy)
        if abs(d_c - 78.0) < 2.2 and (ax < 22.0 or ay < 22.0):
            put(x, y, 78, 214, 232, 175)

        # Glowing fiery-orange Overed "V" chevron emblem (cleanly inside the plate)
        d_l = seg_dist(x, y, 66.0, 66.0, 127.5, 194.0)
        d_r = seg_dist(x, y, 189.0, 66.0, 127.5, 194.0)
        d_v = min(d_l, d_r)
        if d_v < 22.0:
            if d_v < 11.5:
                # Bright orange-gold core
                g_val = int(130 + 78 * max(0.0, 1.0 - d_v / 11.5))
                put(x, y, 248, g_val, 34, 255)
            elif d_v < 14.5:
                put(x, y, 224, 92, 18, 255)
            else:
                glow = int(max(0.0, 1.0 - (d_v - 14.5) / 7.5) * 110)
                put(x, y, 255, 120, 24, glow)

def chunk(tag, data):
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

raw_rows = b"".join(b"\x00" + bytes(px[y*W*4:(y+1)*W*4]) for y in range(H))
ihdr = struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0)
png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw_rows, 9)) + chunk(b"IEND", b"")
with open(out_path, "wb") as f:
    f.write(png)
PY
cp "$APPDIR/overedv.png" "$APPDIR/.DirIcon"

cat > "$APPDIR/OveredV.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=OveredV
GenericName=Armored Core V Static Recompilation
Comment=Native PC static recompilation of Armored Core V (BLUS30516 v01.03)
Exec=OveredV
Icon=overedv
Categories=Game;ActionGame;
Terminal=false
EOF

if command -v desktop-file-validate >/dev/null 2>&1; then
    desktop-file-validate "$APPDIR/OveredV.desktop"
fi

cat > "$APPDIR/AppRun" <<'EOF'
#!/usr/bin/env bash
# OveredV AppImage portable entrypoint.
# Resolves game data (work/game/EBOOT.elf or EBOOT.elf, gamedata/, and PS3_GAME/)
# relative to the directory containing the .AppImage so double-clicking works
# without any external .sh launcher.
set -u

HERE="$(cd "$(dirname "$0")" && pwd)"
ORIG_PWD="$PWD"

APPIMAGE_HOME=""
if [ -n "${APPIMAGE:-}" ]; then
    APPIMAGE_REAL="$(readlink -f "$APPIMAGE" 2>/dev/null || printf '%s' "$APPIMAGE")"
    HOST_DIR="$(dirname "$APPIMAGE_REAL")"
    # Optional portable .AppImage.home directory support
    if [ -d "${APPIMAGE_REAL}.home" ]; then
        APPIMAGE_HOME="${APPIMAGE_REAL}.home"
        export HOME="$APPIMAGE_HOME"
    fi
else
    HOST_DIR="$ORIG_PWD"
fi

# Prefer sibling gamedata/ next to the AppImage; fall back to .AppImage.home/gamedata/
if [ -d "$HOST_DIR/gamedata" ] || [ -z "$APPIMAGE_HOME" ] || [ ! -d "$APPIMAGE_HOME/gamedata" ]; then
    DATA_BASE="$HOST_DIR"
else
    DATA_BASE="$APPIMAGE_HOME"
fi
DATA_DIR="$DATA_BASE/gamedata"

notify_err() {
    local msg="$1"
    printf 'ERROR: %s\n' "$msg" >&2
    if [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ] && [ ! -t 1 ]; then
        if command -v kdialog >/dev/null 2>&1; then
            kdialog --title "OveredV" --error "$msg" 2>/dev/null || true
        elif command -v zenity >/dev/null 2>&1; then
            zenity --error --title="OveredV" --text="$msg" 2>/dev/null || true
        fi
    fi
}

cd "$DATA_BASE" || true

# Optional local overrides (same format as run.sh)
if [ -r "$DATA_DIR/acv_paths.env" ]; then
    # shellcheck disable=SC1091
    . "$DATA_DIR/acv_paths.env"
elif [ -r "$HOST_DIR/gamedata/acv_paths.env" ]; then
    # shellcheck disable=SC1091
    . "$HOST_DIR/gamedata/acv_paths.env"
fi

# Locate decrypted BLUS30516 v01.03 EBOOT.elf
EBOOT="${ACV_EBOOT:-}"
if [ -z "$EBOOT" ]; then
    for cand in \
        "$HOST_DIR/work/game/EBOOT.elf" \
        "$HOST_DIR/EBOOT.elf" \
        "$DATA_DIR/EBOOT.elf" \
        "${APPIMAGE_HOME:+$APPIMAGE_HOME/work/game/EBOOT.elf}" \
        "${APPIMAGE_HOME:+$APPIMAGE_HOME/EBOOT.elf}" \
        "$ORIG_PWD/work/game/EBOOT.elf" \
        "$ORIG_PWD/EBOOT.elf"; do
        if [ -n "$cand" ] && [ -r "$cand" ]; then
            EBOOT="$cand"
            break
        fi
    done
fi

if [ -z "$EBOOT" ] || [ ! -r "$EBOOT" ]; then
    notify_err "Could not find decrypted BLUS30516 v01.03 EBOOT.elf.
Place EBOOT.elf in '$HOST_DIR/work/game/EBOOT.elf' or '$HOST_DIR/EBOOT.elf' (or set ACV_EBOOT)."
    exit 1
fi

# Auto-discover RPCS3 config directory if RPCS3_DIR is unset
if [ -z "${RPCS3_DIR:-}" ]; then
    for cand in \
        "$HOME/.config/rpcs3" \
        "$HOME/.var/app/net.rpcs3.RPCS3/config/rpcs3"; do
        if [ -d "$cand" ]; then
            RPCS3_DIR="$cand"
            break
        fi
    done
fi

# Auto-discover PS3_VFS_ROOT (parent dir of PS3_GAME/)
if [ -z "${PS3_VFS_ROOT:-}" ]; then
    for cand in \
        "$DATA_DIR" \
        "$HOST_DIR/gamedata" \
        "$HOST_DIR/game" \
        "$HOST_DIR" \
        "$ORIG_PWD/gamedata" \
        "${RPCS3_DIR:+$RPCS3_DIR/games/Armored Core V}" \
        "${RPCS3_DIR:+$RPCS3_DIR/games/BLUS30516}" \
        "${RPCS3_DIR:+$RPCS3_DIR/dev_hdd0/disc/BLUS30516}"; do
        if [ -n "$cand" ] && [ -d "$cand/PS3_GAME" ]; then
            PS3_VFS_ROOT="$cand"
            break
        fi
    done
fi

if [ -z "${PS3_VFS_ROOT:-}" ] || [ ! -d "$PS3_VFS_ROOT/PS3_GAME" ]; then
    notify_err "Could not locate your BLUS30516 disc dump (PS3_GAME/).
Place PS3_GAME/ in '$DATA_DIR/PS3_GAME/', set PS3_VFS_ROOT, or configure '$DATA_DIR/acv_paths.env'."
    exit 1
fi

# Auto-discover PS3_DEV_FLASH (optional)
if [ -z "${PS3_DEV_FLASH:-}" ]; then
    for cand in \
        "$DATA_DIR/dev_flash" \
        "$HOST_DIR/gamedata/dev_flash" \
        "${RPCS3_DIR:+$RPCS3_DIR/dev_flash}"; do
        if [ -n "$cand" ] && [ -d "$cand" ]; then
            PS3_DEV_FLASH="$cand"
            break
        fi
    done
fi

export PS3_VFS_ROOT
export PS3_HDD0_ROOT="${PS3_HDD0_ROOT:-$DATA_DIR/dev_hdd0}"
export PS3_HDD1_ROOT="${PS3_HDD1_ROOT:-$DATA_DIR/dev_hdd1}"
export PS3_SAVEDATA_ROOT="${PS3_SAVEDATA_ROOT:-$DATA_DIR/savedata}"
if [ -n "${PS3_DEV_FLASH:-}" ]; then
    export PS3_DEV_FLASH
fi
export PS3_TITLE="${PS3_TITLE:-OveredV — Armored Core V}"

# Required ACV BLUS30516 v01.03 runtime settings
export SPU_INTERP_UNLIFTED=1
export AUDIO_LAG_BLOCKS="${AUDIO_LAG_BLOCKS-2}"
export YDKJ_NO_REENTRY_ISO=1
export SPURS_PM_SONY_ABI=1
export SPURS_PM_YIELD_AFTER=64
export SPURS_BOOST_MULTI_SPUS="${SPURS_BOOST_MULTI_SPUS-4}"
export SPURS_ROUND_NOTIFY_SKIP="${SPURS_ROUND_NOTIFY_SKIP-40459180,01D7A980,01D7AA00}"
export GCM_JUMP_PARK_WAIT_MS="${GCM_JUMP_PARK_WAIT_MS-3000}"
export LIBSRE_LLE=1
export LIBSRE_LLE_ONLY=0F03F712,26FA81B4,43DDAB4F,8C97A96C,8CE4CFFA,983BE7FC,B53436E7,C39173A4,C485D207,F11FE0F1,F244E799,F5DE6363,FACB3CED,1D2BCA4B,8A85674D,73E06F91,011EE38B,1656D49F

# Optional DLC license (.rap -> PS3_RIF_KEY)
if [ -n "${PS3_RIF_KEY:-}" ]; then
    export PS3_RIF_KEY
else
    RAP=""
    for cand in \
        "$DATA_DIR/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap" \
        "$PS3_HDD0_ROOT/home/00000001/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap" \
        "${RPCS3_DIR:+$RPCS3_DIR/dev_hdd0/home/00000001/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap}"; do
        if [ -n "$cand" ] && [ -r "$cand" ]; then
            RAP="$cand"
            break
        fi
    done
    if [ -n "$RAP" ] && command -v python3 >/dev/null 2>&1; then
        PS3_RIF_KEY="$(python3 -B "$HERE/usr/share/overedv/rap2rifkey.py" "$RAP" --hex)" && export PS3_RIF_KEY
    fi
fi

mkdir -p "$PS3_HDD1_ROOT" "$PS3_SAVEDATA_ROOT"

export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
exec "$HERE/usr/bin/OveredV" "$EBOOT" "$@"
EOF
chmod 0755 "$APPDIR/AppRun"
bash -n "$APPDIR/AppRun"

if [ "$APPDIR_ONLY" = "1" ]; then
    echo "OK: staged $APPDIR (--appdir-only)"
    exit 0
fi

# Locate or download appimagetool
TOOL="${APPIMAGETOOL:-}"
if [ -z "$TOOL" ]; then
    if command -v appimagetool >/dev/null 2>&1; then
        TOOL="$(command -v appimagetool)"
    elif [ -x "$DIR/work/tools/appimagetool-x86_64.AppImage" ]; then
        TOOL="$DIR/work/tools/appimagetool-x86_64.AppImage"
    fi
fi

if [ -z "$TOOL" ]; then
    if [ "$NO_DOWNLOAD" = "1" ]; then
        echo "ERROR: appimagetool not found and --no-download was specified." >&2
        exit 1
    fi
    mkdir -p "$DIR/work/tools"
    TOOL="$DIR/work/tools/appimagetool-x86_64.AppImage"
    URL="https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage"
    echo "==> Downloading appimagetool into $TOOL"
    curl -fL --retry 3 -o "$TOOL.tmp" "$URL"
    chmod 0755 "$TOOL.tmp"
    mv "$TOOL.tmp" "$TOOL"
fi

echo "==> Building $OUT"
mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
if [[ "$TOOL" == *.AppImage ]]; then
    ARCH=x86_64 "$TOOL" --appimage-extract-and-run --no-appstream "$APPDIR" "$OUT"
else
    ARCH=x86_64 "$TOOL" --no-appstream "$APPDIR" "$OUT"
fi
chmod 0755 "$OUT"
ls -lh "$OUT"
echo "Done! Launch with: $OUT"
