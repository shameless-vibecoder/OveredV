#!/usr/bin/env python3
"""Armored Core V (BLUS30516) GPROG.DAT save editor & profile helper.

Zero-dependency stdlib CLI for inspecting, validating, editing, and safely
cloning isolated save profiles for ACV recomp testing and multiplayer prep
(skip singleplayer grinding by unlocking Shop/Team Level, Au, parts, missions,
emblems, and workshop items on an isolated profile).

All offsets are verified against EBOOT.elf (BLUS30516 v01.03) and live
cellSaveDataAutoLoad2 / cellSaveDataAutoSave2 round-trips:
  - File size:  0x38510 (230,672 bytes), big-endian, no inner checksum
  - 0x01710:    Mission records (160 x 0x28 B; u16 mission_id, u8 rank, +0x0F/+0x10 clear flags)
  - 0x03410:    Emblem pieces table (u32 count <= 2048, count x (u16 id, u8 state, u8 pad))
  - 0x05414:    Workshop customization tables (u32 c1 <= 32 @ 0x541C, u32 c2 <= 2048 @ 0x549C)
  - 0x07500:    WORG tuned weapons container ("WORG", ver 0x9000, u32 count <= 999, stride 0x58)
  - 0x1D04C:    Pilot greeting (UTF-16BE, max 31 BMP chars + NUL)
  - 0x1D170:    Equipped AC part IDs (12 x u16)
  - 0x27728:    Pilot name (UTF-16BE, 64 B, max 31 BMP chars + NUL)
  - 0x27768:    Money / Cash in Au (u32)
  - 0x27770:    Playtime in seconds (IEEE-754 f32)
  - 0x27778:    Garage owned parts inventory (u32 count <= 1500, entries @ 0x27780 stride 0x10:
                u8 category, u8 flags [0x80=seen, 0x40=owned], u16 part_id, u32 0, u64 uid;
                u32 max_capacity @ 0x2D54C, default 800)
  - 0x38398:    Offline Team EXP & Level block (total_exp @ +0x00, cur_exp @ +0x0C,
                team_lv @ +0x14, lv_floor_exp @ +0x1C, next_lv_exp @ +0x24;
                Team Level 50 unlocks all 338 parts in offlineshoplineup.bin)
  - 0x38508:    Packed local save timestamp (2 x u32: date + time)
"""

from __future__ import annotations

import argparse
import datetime
import errno
import json
import math
import os
import pathlib
import re
import shutil
import struct
import sys
import tempfile
from typing import Dict, List, Optional, Sequence, Tuple

GPROG_SIZE = 0x38510  # 230,672 bytes

# Mission table (0x01710..0x03010)
MISSION_OFF = 0x01710
MISSION_STRIDE = 0x28
MISSION_SLOTS = 160
MISSION_EMPTY_ID = 0xFFFF
MISSION_RANK_UNCLEARED = 0xFF
MISSION_RANK_CLEARED_NORANK = 0x06

# Emblem pieces table (0x03410..0x05414)
EMBLEM_COUNT_OFF = 0x03410
EMBLEM_ENTRIES_OFF = 0x03414
EMBLEM_MAX_ENTRIES = 2048

# Workshop themes & props tables (0x05414..0x074A0)
WORKSHOP_C1_OFF = 0x05414
WORKSHOP_C2_OFF = 0x05418
WORKSHOP_T1_OFF = 0x0541C
WORKSHOP_T1_MAX = 32
WORKSHOP_T2_OFF = 0x0549C
WORKSHOP_T2_MAX = 2048

# WORG tuned weapons container (0x07500..0x1CCD0)
WORG_OFF = 0x07500
WORG_MAGIC = b"WORG"
WORG_VERSION = 0x00009000
WORG_COUNT_OFF = 0x07508
WORG_ENTRIES_OFF = 0x07510
WORG_STRIDE = 0x58
WORG_MAX_ENTRIES = 999

# Pilot greeting, equipped AC, pilot name, money, playtime
GREETING_OFF = 0x1D04C
GREETING_BYTES = 64  # max 31 UTF-16BE BMP chars + NUL
EQUIPPED_AC_OFF = 0x1D170
PILOT_NAME_OFF = 0x27728
PILOT_NAME_BYTES = 64  # max 31 UTF-16BE BMP chars + NUL
MONEY_OFF = 0x27768
MONEY_MAX = 999_999_999
PLAYTIME_OFF = 0x27770

# Garage owned parts inventory (0x27778..0x2D550)
GARAGE_COUNT_OFF = 0x27778
GARAGE_ENTRIES_OFF = 0x27780
GARAGE_STRIDE = 0x10
GARAGE_MAX_ARRAY = 1500  # 0x5DC0 / 0x10
GARAGE_CAPACITY_OFF = 0x2D54C
GARAGE_FLAG_SEEN = 0x80
GARAGE_FLAG_OWNED = 0x40
GARAGE_FLAG_OWNED_SEEN = GARAGE_FLAG_SEEN | GARAGE_FLAG_OWNED

# Offline Team Level & EXP block (0x38398..0x383C0)
TEAM_TOTAL_EXP_OFF = 0x38398
TEAM_CUR_EXP_OFF = 0x383A4
TEAM_LEVEL_OFF = 0x383AC
TEAM_FLOOR_EXP_OFF = 0x383B4
TEAM_NEXT_EXP_OFF = 0x383BC
TEAM_LEVEL_MIN = 1
TEAM_LEVEL_MAX = 999
TEAM_LEVEL_STANDALONE_MAX = 121  # Closed-form formula matches offlineexp2teamlv.bin 0..121 exactly
TEAM_LEVEL_ALL_SHOP = 50

# Save timestamp (0x38508..0x38510)
TIMESTAMP_OFF = 0x38508

# GPROG.DAT[0x27780] part category names (verified from EBOOT.elf @ 0x01D134A0)
CATEGORY_NAMES: Dict[int, str] = {
    0: "Head",
    1: "Core",
    2: "Arms",
    3: "Legs",
    4: "FCS",
    5: "Generator",
    6: "Booster",
    9: "Recon Unit",
    10: "Arm Unit",
    12: "Overed Weapon",
    14: "Shoulder Unit",
}

# Mapping from offlineshoplineup.bin / acvparts.bin category indices to
# GPROG.DAT[0x27780] category codes (inverse of func_00442C6C table @ 0x01D134A0)
SHOP_TO_GPROG_CATEGORY: Dict[int, int] = {
    0: 0,
    1: 1,
    2: 2,
    3: 3,
    4: 4,
    5: 5,
    6: 6,
    10: 10,
    11: 12,
    12: 14,
    13: 9,
}

RESERVED_PROFILE_NAMES = frozenset({
    "default", "con", "prn", "aux", "nul",
    *(f"com{i}" for i in range(1, 10)),
    *(f"lpt{i}" for i in range(1, 10)),
})

PROFILE_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,31}$")

# Per-category record strides in acvparts.bin (header 0x34 + sum(counts[i] * strides[i]) == file size)
ACVPARTS_HEADER_SIZE = 0x34
ACVPARTS_STRIDES: Tuple[int, ...] = (
    0x144,  # 0: Head
    0x144,  # 1: Core
    0x148,  # 2: Arms
    0x174,  # 3: Legs
    0x148,  # 4: FCS
    0x144,  # 5: Generator
    0x150,  # 6: Booster
    0,      # 7: unused
    0,      # 8: unused
    0,      # 9: unused
    0x1A0,  # 10: Arm Unit
    0x1AC,  # 11: Overed Weapon
    0x1C4,  # 12: Shoulder Unit
    0x134,  # 13: Recon Unit
)
# Non-playable / event / tutorial mission IDs excluded from --unlock-all-missions
EXCLUDED_ORDER_MISSION_IDS = frozenset({4006, 4023, 4048})


def load_overed_weapons(param_dir: pathlib.Path) -> List[Tuple[int, int]]:
    """Load playable player Overed Weapons (gprog_cat=12, pid % 10 == 0, pid < 9000) from acvparts.bin."""
    p = param_dir / "acvparts.bin"
    if not p.is_file():
        raise SaveError(f"Missing acvparts.bin in {param_dir}")
    data = p.read_bytes()
    if len(data) < ACVPARTS_HEADER_SIZE:
        raise SaveError(f"acvparts.bin too small: {p}")
    counts = struct.unpack_from(">14H", data, 4)
    expected_size = ACVPARTS_HEADER_SIZE + sum(c * s for c, s in zip(counts, ACVPARTS_STRIDES))
    if expected_size != len(data):
        raise SaveError(
            f"Unexpected acvparts.bin layout ({len(data)} B != expected {expected_size} B): {p}"
        )
    off = ACVPARTS_HEADER_SIZE + sum(counts[c] * ACVPARTS_STRIDES[c] for c in range(11))
    stride = ACVPARTS_STRIDES[11]
    gprog_cat = SHOP_TO_GPROG_CATEGORY[11]
    out: List[Tuple[int, int]] = []
    seen = set()
    for i in range(counts[11]):
        pid = struct.unpack_from(">H", data, off + i * stride)[0]
        if pid != 0 and pid < 9000 and (pid % 10) == 0 and pid not in seen:
            seen.add(pid)
            out.append((gprog_cat, pid))
    out.sort()
    return out


class SaveError(ValueError):
    """Raised when a GPROG.DAT file, edit parameter, or profile path is invalid."""


def validate_profile_name(name: str) -> None:
    """Enforce the exact profile naming rules used by port/acv_config.cpp."""
    if not name or len(name) > 32:
        raise SaveError("Profile name must be 1-32 characters")
    if not PROFILE_NAME_RE.match(name):
        raise SaveError(
            "Profile name must start with a letter or digit and use only "
            "ASCII letters, digits, '_' or '-'"
        )
    if name.lower() in RESERVED_PROFILE_NAMES:
        raise SaveError(f"Reserved profile name: {name!r}")


def _encode_utf16be_fixed(text: str, byte_len: int, field_name: str, allow_empty: bool) -> bytes:
    if "\x00" in text:
        raise SaveError(f"{field_name} cannot contain NUL characters")
    if not allow_empty and not text:
        raise SaveError(f"{field_name} cannot be empty")
    for ch in text:
        cp = ord(ch)
        if cp > 0xFFFF or (0xD800 <= cp <= 0xDFFF):
            raise SaveError(
                f"{field_name} contains unsupported UTF-16 code point U+{cp:04X} "
                "(only non-surrogate BMP characters are supported)"
            )
    max_chars = (byte_len // 2) - 1
    if len(text) > max_chars:
        raise SaveError(f"{field_name} too long ({len(text)} > {max_chars} chars)")
    try:
        encoded = text.encode("utf-16-be")
    except UnicodeEncodeError as exc:
        raise SaveError(f"{field_name} failed UTF-16BE encoding: {exc}") from exc
    return encoded + b"\x00" * (byte_len - len(encoded))


def _decode_utf16be_fixed(buf: bytes, off: int, byte_len: int) -> str:
    raw = buf[off : off + byte_len]
    # Find first 2-byte NUL terminator aligned to 2 bytes
    end = byte_len
    for i in range(0, byte_len, 2):
        if raw[i] == 0 and raw[i + 1] == 0:
            end = i
            break
    return raw[:end].decode("utf-16-be", errors="replace")


def decode_timestamp(buf: bytes) -> Dict[str, int]:
    d0, d1 = struct.unpack_from(">II", buf, TIMESTAMP_OFF)
    return {
        "year": (d0 >> 18) & 0x3FFF,
        "month": (d0 >> 14) & 0xF,
        "day": (d0 >> 9) & 0x1F,
        "hour": (d1 >> 27) & 0x1F,
        "minute": (d1 >> 21) & 0x3F,
        "second": (d1 >> 15) & 0x3F,
        "ms": (d1 >> 5) & 0x3FF,
        "raw0": d0,
        "raw1": d1,
    }


def encode_timestamp(dt: Optional[datetime.datetime] = None) -> bytes:
    if dt is None:
        dt = datetime.datetime.now()
    ms = min(dt.microsecond // 1000, 999)
    d0 = ((dt.year & 0x3FFF) << 18) | ((dt.month & 0xF) << 14) | ((dt.day & 0x1F) << 9)
    d1 = (
        ((dt.hour & 0x1F) << 27)
        | ((dt.minute & 0x3F) << 21)
        | ((dt.second & 0x3F) << 15)
        | ((ms & 0x3FF) << 5)
    )
    return struct.pack(">II", d0, d1)


def exp_for_team_level_standalone(level: int) -> int:
    """Exact closed-form EXP floor for levels 0..121 (matches offlineexp2teamlv.bin)."""
    if level < 0 or level > TEAM_LEVEL_STANDALONE_MAX + 1:
        raise SaveError(
            f"Team level {level} exceeds standalone curve limit ({TEAM_LEVEL_STANDALONE_MAX}); "
            "pass --param-dir or --bdvd to read offlineexp2teamlv.bin for higher levels"
        )
    exp = 0
    for k in range(level):
        if k < 15:
            exp += 200
        elif k < 30:
            exp += 400
        elif k < 39:
            exp += 800
        elif k < 45:
            exp += 1500
        elif k < 50:
            exp += 2000
        else:
            exp += 3000 + (k - 50) * 100
    return exp


def _parse_param_rows(
    path: pathlib.Path,
    min_row_size: int = 1,
) -> Tuple[bytes, List[Tuple[int, int, int]], int]:
    data = path.read_bytes()
    if len(data) < 0x30:
        raise SaveError(f"PARAM file too small: {path}")
    _, _, _, _, nrows = struct.unpack_from(">IHHHH", data, 0)
    row_table_end = 0x30 + nrows * 12
    if row_table_end > len(data):
        raise SaveError(f"Corrupt PARAM row table: {path}")
    rows: List[Tuple[int, int, int]] = []
    for i in range(nrows):
        rid, roff, noff = struct.unpack_from(">III", data, 0x30 + i * 12)
        if roff < row_table_end or roff + min_row_size > len(data):
            raise SaveError(
                f"Corrupt PARAM row {i} (id={rid}) offset 0x{roff:X} "
                f"(valid payload range 0x{row_table_end:X}..0x{len(data):X}, "
                f"need {min_row_size} B): {path}"
            )
        rows.append((rid, roff, noff))
    stride = (rows[1][1] - rows[0][1]) if nrows > 1 else 0
    return data, rows, stride


def load_team_level_exp_table(param_dir: Optional[pathlib.Path]) -> Optional[Dict[int, int]]:
    if param_dir is None:
        return None
    p = param_dir / "offlineexp2teamlv.bin"
    if not p.is_file():
        return None
    data, rows, _ = _parse_param_rows(p, min_row_size=4)
    table: Dict[int, int] = {}
    for rid, roff, _ in rows:
        table[rid] = struct.unpack_from(">I", data, roff)[0]
    return table


def exp_for_team_level(level: int, exp_table: Optional[Dict[int, int]] = None) -> Tuple[int, int]:
    """Return (floor_exp, next_level_exp) for a target Offline Team Level (1..999)."""
    if level < TEAM_LEVEL_MIN or level > TEAM_LEVEL_MAX:
        raise SaveError(f"Team level must be {TEAM_LEVEL_MIN}..{TEAM_LEVEL_MAX} (got {level})")
    if exp_table is not None:
        if level not in exp_table or (level + 1) not in exp_table:
            raise SaveError(f"offlineexp2teamlv.bin missing entries for level {level}/{level + 1}")
        return exp_table[level], exp_table[level + 1]
    return (
        exp_for_team_level_standalone(level),
        exp_for_team_level_standalone(level + 1),
    )


def load_shop_lineup(param_dir: pathlib.Path) -> List[Tuple[int, int]]:
    """Load unique (gprog_category, part_id) entries from the user's offlineshoplineup.bin."""
    p = param_dir / "offlineshoplineup.bin"
    if not p.is_file():
        raise SaveError(f"Missing offlineshoplineup.bin in {param_dir}")
    data, rows, _ = _parse_param_rows(p, min_row_size=8)
    seen = set()
    parts: List[Tuple[int, int]] = []
    for _, roff, _ in rows:
        _lv, shop_cat, _pad, pid, _tail = struct.unpack_from(">HBBHH", data, roff)
        gprog_cat = SHOP_TO_GPROG_CATEGORY.get(shop_cat)
        if gprog_cat is None or pid == 0:
            continue
        # Double-shoulder Arms use legacy xx5 IDs in offlineshoplineup.bin (e.g. 115..525)
        # while acvparts.bin & GPROG.DAT store them as 5000 + (pid - 5) (5110..5520).
        if shop_cat == 2 and (pid % 10) == 5 and pid < 5000:
            pid = 5000 + (pid - 5)
        key = (gprog_cat, pid)
        if key not in seen:
            seen.add(key)
            parts.append(key)
    parts.sort()
    return parts


def load_playable_missions(param_dir: pathlib.Path) -> List[int]:
    """Load playable Story (0..10 excl deleted 4) + Order (2000..4047) mission IDs."""
    p = param_dir / "missionmenudataparam.bin"
    if not p.is_file():
        raise SaveError(f"Missing missionmenudataparam.bin in {param_dir}")
    data, rows, _ = _parse_param_rows(p, min_row_size=8)
    mission_ids: List[int] = []
    for rid, roff, _ in rows:
        mtype, _area, _f2, req = data[roff : roff + 4]
        u4 = struct.unpack_from(">I", data, roff + 4)[0]
        if u4 == 0xFFFFFFFF:
            continue
        # Story missions: type 0, id < 11 (skip ChapterEX id=11 with req=255)
        if mtype == 0 and rid < 11 and req != 255:
            mission_ids.append(rid)
        # Order & Arena Order missions: id 2000..2799 (type 2, req != 255)
        # and id 4000..4047 (type 2 or 5, excluding tutorial/event)
        elif 2000 <= rid < 2800 and mtype == 2 and req != 255:
            mission_ids.append(rid)
        elif 4000 <= rid <= 4047 and rid not in EXCLUDED_ORDER_MISSION_IDS:
            if rid == 4000 or req != 255:
                mission_ids.append(rid)
    return sorted(set(mission_ids))


def discover_param_dir(
    param_dir_arg: Optional[str] = None,
    bdvd_arg: Optional[str] = None,
) -> Optional[pathlib.Path]:
    """Locate the user's PS3_GAME/USRDIR/param directory without hardcoding game data."""
    candidates: List[pathlib.Path] = []
    if param_dir_arg:
        candidates.append(pathlib.Path(param_dir_arg))
    if bdvd_arg:
        bp = pathlib.Path(bdvd_arg)
        candidates.extend([bp / "PS3_GAME/USRDIR/param", bp / "USRDIR/param", bp / "param", bp])
    vfs_env = os.environ.get("PS3_VFS_ROOT")
    if vfs_env:
        vp = pathlib.Path(vfs_env)
        candidates.extend([vp / "PS3_GAME/USRDIR/param", vp / "USRDIR/param"])

    # Check local gamedata/acv_paths.env, standard local folders, and sibling run.sh (best-effort)
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    candidates.extend([
        repo_root / "gamedata/PS3_GAME/USRDIR/param",
        repo_root / "game/PS3_GAME/USRDIR/param",
    ])
    for env_file in (repo_root / "gamedata/acv_paths.env", repo_root / "run.sh"):
        if env_file.is_file():
            try:
                txt = env_file.read_text(errors="replace")
                rpcs3_m = re.search(r'^(?:export\s+)?RPCS3(?:_DIR)?="([^"]+)"', txt, re.MULTILINE)
                vfs_m = re.search(r'^(?:export\s+)?PS3_VFS_ROOT="([^"]+)"', txt, re.MULTILINE)
                if vfs_m:
                    raw_vfs = vfs_m.group(1)
                    if rpcs3_m:
                        raw_vfs = raw_vfs.replace("$RPCS3_DIR", rpcs3_m.group(1)).replace("$RPCS3", rpcs3_m.group(1))
                    candidates.append(pathlib.Path(raw_vfs) / "PS3_GAME/USRDIR/param")
                elif rpcs3_m:
                    rp = pathlib.Path(rpcs3_m.group(1))
                    candidates.append(rp / "games/Armored Core V/PS3_GAME/USRDIR/param")
                    candidates.append(rp / "games/BLUS30516/PS3_GAME/USRDIR/param")
            except OSError:
                pass
    home = pathlib.Path.home()
    for base in (home / ".config/rpcs3/games", home / ".var/app/net.rpcs3.RPCS3/config/rpcs3/games"):
        candidates.append(base / "Armored Core V/PS3_GAME/USRDIR/param")
        candidates.append(base / "BLUS30516/PS3_GAME/USRDIR/param")

    for c in candidates:
        if c.is_dir() and (c / "offlineshoplineup.bin").is_file():
            return c.resolve()
    return None


def verify_gprog(buf: bytes) -> List[str]:
    """Validate GPROG.DAT structural integrity; returns a list of error strings (empty = valid)."""
    errors: List[str] = []
    if len(buf) != GPROG_SIZE:
        errors.append(f"Invalid size: {len(buf)} bytes (expected {GPROG_SIZE} / 0x{GPROG_SIZE:X})")
        return errors

    magic = buf[WORG_OFF : WORG_OFF + 4]
    if magic != WORG_MAGIC:
        errors.append(f"Invalid WORG magic at 0x{WORG_OFF:X}: {magic!r} (expected {WORG_MAGIC!r})")
    ver, worg_cnt = struct.unpack_from(">II", buf, WORG_OFF + 4)
    if ver != WORG_VERSION:
        errors.append(f"Unexpected WORG version at 0x{WORG_OFF + 4:X}: 0x{ver:08X} (expected 0x{WORG_VERSION:08X})")
    if worg_cnt > WORG_MAX_ENTRIES:
        errors.append(f"WORG count out of range: {worg_cnt} > {WORG_MAX_ENTRIES}")

    ecnt = struct.unpack_from(">I", buf, EMBLEM_COUNT_OFF)[0]
    if ecnt > EMBLEM_MAX_ENTRIES:
        errors.append(f"Emblem count out of range: {ecnt} > {EMBLEM_MAX_ENTRIES}")

    c1, c2 = struct.unpack_from(">II", buf, WORKSHOP_C1_OFF)
    if c1 > WORKSHOP_T1_MAX:
        errors.append(f"Workshop theme count out of range: {c1} > {WORKSHOP_T1_MAX}")
    if c2 > WORKSHOP_T2_MAX:
        errors.append(f"Workshop prop count out of range: {c2} > {WORKSHOP_T2_MAX}")

    gcnt = struct.unpack_from(">I", buf, GARAGE_COUNT_OFF)[0]
    gcap = struct.unpack_from(">I", buf, GARAGE_CAPACITY_OFF)[0]
    if gcnt > GARAGE_MAX_ARRAY:
        errors.append(f"Garage part count exceeds buffer: {gcnt} > {GARAGE_MAX_ARRAY}")
    if gcap > 0 and gcnt > gcap:
        errors.append(f"Garage part count exceeds capacity: {gcnt} > {gcap}")

    # Verify UTF-16BE NUL termination and valid UTF-16BE content for pilot name & greeting
    for label, off, blen in (
        ("Pilot name", PILOT_NAME_OFF, PILOT_NAME_BYTES),
        ("Greeting", GREETING_OFF, GREETING_BYTES),
    ):
        chunk = buf[off : off + blen]
        nul_pos = None
        for i in range(0, blen, 2):
            if chunk[i] == 0 and chunk[i + 1] == 0:
                nul_pos = i
                break
        if nul_pos is None:
            errors.append(f"{label} at 0x{off:X} is missing UTF-16BE NUL terminator")
        else:
            try:
                decoded = chunk[:nul_pos].decode("utf-16-be", errors="strict")
                if any(ord(ch) > 0xFFFF for ch in decoded):
                    errors.append(f"{label} at 0x{off:X} contains non-BMP surrogate pair")
            except UnicodeDecodeError as exc:
                errors.append(f"{label} at 0x{off:X} contains invalid UTF-16BE: {exc}")

    money = struct.unpack_from(">I", buf, MONEY_OFF)[0]
    if money > MONEY_MAX:
        errors.append(f"Money exceeds maximum: {money} > {MONEY_MAX}")

    playtime_s = struct.unpack_from(">f", buf, PLAYTIME_OFF)[0]
    if not math.isfinite(playtime_s) or playtime_s < 0.0:
        errors.append(f"Invalid playtime float at 0x{PLAYTIME_OFF:X}: {playtime_s!r}")

    team_lv = struct.unpack_from(">I", buf, TEAM_LEVEL_OFF)[0]
    if team_lv > TEAM_LEVEL_MAX:
        errors.append(f"Offline Team Level out of range: {team_lv} > {TEAM_LEVEL_MAX}")

    ts = decode_timestamp(buf)
    if ts["year"] != 0:
        if not (1 <= ts["month"] <= 12 and 1 <= ts["day"] <= 31 and ts["hour"] <= 23 and ts["minute"] <= 59 and ts["second"] <= 59):
            errors.append(
                f"Invalid packed save timestamp: "
                f"{ts['year']:04d}-{ts['month']:02d}-{ts['day']:02d} "
                f"{ts['hour']:02d}:{ts['minute']:02d}:{ts['second']:02d}.{ts['ms']:03d}"
            )
    return errors


def inspect_gprog(buf: bytes) -> Dict[str, object]:
    errors = verify_gprog(buf)
    if len(buf) != GPROG_SIZE:
        return {"valid": False, "size": len(buf), "errors": errors}

    ts = decode_timestamp(buf)
    money = struct.unpack_from(">I", buf, MONEY_OFF)[0]
    playtime_s = struct.unpack_from(">f", buf, PLAYTIME_OFF)[0]
    total_exp = struct.unpack_from(">I", buf, TEAM_TOTAL_EXP_OFF)[0]
    cur_exp = struct.unpack_from(">I", buf, TEAM_CUR_EXP_OFF)[0]
    team_lv = struct.unpack_from(">I", buf, TEAM_LEVEL_OFF)[0]
    lv_floor = struct.unpack_from(">I", buf, TEAM_FLOOR_EXP_OFF)[0]
    lv_next = struct.unpack_from(">I", buf, TEAM_NEXT_EXP_OFF)[0]

    # Garage inventory breakdown
    gcnt = struct.unpack_from(">I", buf, GARAGE_COUNT_OFF)[0]
    gcap = struct.unpack_from(">I", buf, GARAGE_CAPACITY_OFF)[0]
    by_cat: Dict[str, int] = {}
    owned_cnt = 0
    for i in range(min(gcnt, GARAGE_MAX_ARRAY)):
        off = GARAGE_ENTRIES_OFF + i * GARAGE_STRIDE
        cat, flags, _pid = struct.unpack_from(">BBH", buf, off)
        if flags & GARAGE_FLAG_OWNED:
            owned_cnt += 1
        cname = CATEGORY_NAMES.get(cat, f"Cat{cat}")
        by_cat[cname] = by_cat.get(cname, 0) + 1

    worg_cnt = struct.unpack_from(">I", buf, WORG_COUNT_OFF)[0]

    # Missions summary
    missions_total = 0
    missions_cleared = 0
    story_cleared = 0
    order_cleared = 0
    for i in range(MISSION_SLOTS):
        off = MISSION_OFF + i * MISSION_STRIDE
        mid = struct.unpack_from(">H", buf, off)[0]
        if mid == MISSION_EMPTY_ID:
            continue
        missions_total += 1
        cleared = (buf[off + 0x10] != 0) or (buf[off + 0x0F] == 2)
        if cleared:
            missions_cleared += 1
            if mid < 100:
                story_cleared += 1
            else:
                order_cleared += 1

    # Emblems summary
    ecnt = min(struct.unpack_from(">I", buf, EMBLEM_COUNT_OFF)[0], EMBLEM_MAX_ENTRIES)
    emblem_owned = sum(
        1 for i in range(ecnt) if buf[EMBLEM_ENTRIES_OFF + i * 4 + 2] == 1
    )

    # Workshop summary
    c1 = min(struct.unpack_from(">I", buf, WORKSHOP_C1_OFF)[0], WORKSHOP_T1_MAX)
    c2 = min(struct.unpack_from(">I", buf, WORKSHOP_C2_OFF)[0], WORKSHOP_T2_MAX)
    ws_themes_owned = sum(
        1 for i in range(c1) if buf[WORKSHOP_T1_OFF + i * 4 + 2] in (1, 4)
    )
    ws_props_owned = sum(
        1 for i in range(c2) if buf[WORKSHOP_T2_OFF + i * 4 + 2] in (1, 4)
    )

    equipped = list(struct.unpack_from(">12H", buf, EQUIPPED_AC_OFF))

    return {
        "valid": len(errors) == 0,
        "errors": errors,
        "size": len(buf),
        "timestamp": (
            f"{ts['year']:04d}-{ts['month']:02d}-{ts['day']:02d} "
            f"{ts['hour']:02d}:{ts['minute']:02d}:{ts['second']:02d}.{ts['ms']:03d}"
        ),
        "pilot_name": _decode_utf16be_fixed(buf, PILOT_NAME_OFF, PILOT_NAME_BYTES),
        "greeting": _decode_utf16be_fixed(buf, GREETING_OFF, GREETING_BYTES),
        "money_au": money,
        "playtime_seconds": round(playtime_s, 1) if math.isfinite(playtime_s) else None,
        "team_level": team_lv,
        "team_exp_total": total_exp,
        "team_exp_current": cur_exp,
        "team_exp_floor": lv_floor,
        "team_exp_next": lv_next,
        "all_shop_parts_unlocked": team_lv >= TEAM_LEVEL_ALL_SHOP,
        "garage_entries": gcnt,
        "garage_owned": owned_cnt,
        "garage_capacity": gcap,
        "garage_by_category": by_cat,
        "worg_tuned_weapons": worg_cnt,
        "equipped_part_ids": equipped,
        "missions_recorded": missions_total,
        "missions_cleared": missions_cleared,
        "story_cleared": story_cleared,
        "order_cleared": order_cleared,
        "emblems_owned": emblem_owned,
        "emblems_total": ecnt,
        "workshop_themes_owned": ws_themes_owned,
        "workshop_themes_total": c1,
        "workshop_props_owned": ws_props_owned,
        "workshop_props_total": c2,
    }


def apply_edits(
    raw: bytes,
    *,
    money: Optional[int] = None,
    team_level: Optional[int] = None,
    pilot_name: Optional[str] = None,
    greeting: Optional[str] = None,
    own_parts: Optional[Sequence[Tuple[int, int]]] = None,
    unlock_missions: Optional[Sequence[int]] = None,
    unlock_emblems: bool = False,
    unlock_workshop: bool = False,
    exp_table: Optional[Dict[int, int]] = None,
    update_timestamp: bool = True,
    now: Optional[datetime.datetime] = None,
) -> Tuple[bytes, List[str]]:
    """Return (edited_bytes, change_summary_lines). Input buffer is never mutated."""
    errs = verify_gprog(raw)
    if errs:
        raise SaveError("Refusing to edit invalid GPROG.DAT: " + "; ".join(errs))

    buf = bytearray(raw)
    changes: List[str] = []

    if money is not None:
        if money < 0 or money > MONEY_MAX:
            raise SaveError(f"Money must be 0..{MONEY_MAX} (got {money})")
        old_money = struct.unpack_from(">I", buf, MONEY_OFF)[0]
        struct.pack_into(">I", buf, MONEY_OFF, money)
        changes.append(f"Money: {old_money:,} Au -> {money:,} Au")

    if team_level is not None:
        floor_exp, next_exp = exp_for_team_level(team_level, exp_table)
        old_lv = struct.unpack_from(">I", buf, TEAM_LEVEL_OFF)[0]
        struct.pack_into(">I", buf, TEAM_TOTAL_EXP_OFF, floor_exp)
        struct.pack_into(">I", buf, TEAM_CUR_EXP_OFF, floor_exp)
        struct.pack_into(">I", buf, TEAM_LEVEL_OFF, team_level)
        struct.pack_into(">I", buf, TEAM_FLOOR_EXP_OFF, floor_exp)
        struct.pack_into(">I", buf, TEAM_NEXT_EXP_OFF, next_exp)
        shop_note = " (all 338 shop parts unlocked)" if team_level >= TEAM_LEVEL_ALL_SHOP else ""
        changes.append(
            f"Offline Team Level: {old_lv} -> {team_level} "
            f"(EXP {floor_exp:,}, next {next_exp:,}){shop_note}"
        )

    if pilot_name is not None:
        old_name = _decode_utf16be_fixed(buf, PILOT_NAME_OFF, PILOT_NAME_BYTES)
        encoded = _encode_utf16be_fixed(pilot_name, PILOT_NAME_BYTES, "Pilot name", allow_empty=False)
        buf[PILOT_NAME_OFF : PILOT_NAME_OFF + PILOT_NAME_BYTES] = encoded
        changes.append(f"Pilot name: {old_name!r} -> {pilot_name!r}")

    if greeting is not None:
        old_greet = _decode_utf16be_fixed(buf, GREETING_OFF, GREETING_BYTES)
        encoded = _encode_utf16be_fixed(greeting, GREETING_BYTES, "Greeting", allow_empty=True)
        buf[GREETING_OFF : GREETING_OFF + GREETING_BYTES] = encoded
        changes.append(f"Greeting: {old_greet!r} -> {greeting!r}")

    if own_parts is not None:
        gcnt = struct.unpack_from(">I", buf, GARAGE_COUNT_OFF)[0]
        gcap = struct.unpack_from(">I", buf, GARAGE_CAPACITY_OFF)[0]
        limit = min(gcap if gcap > 0 else GARAGE_MAX_ARRAY, GARAGE_MAX_ARRAY)

        # Read existing entries, preserving tuned weapons (uid != 0) verbatim
        existing: List[Tuple[int, int, int, int, int]] = []
        untuned_idx: Dict[Tuple[int, int], int] = {}
        for i in range(gcnt):
            off = GARAGE_ENTRIES_OFF + i * GARAGE_STRIDE
            cat, flags, pid, u4, uid = struct.unpack_from(">BBHIQ", buf, off)
            existing.append((cat, flags, pid, u4, uid))
            if uid == 0:
                untuned_idx[(cat, pid)] = len(existing) - 1

        added = 0
        upgraded = 0
        skipped_cap = 0
        for cat, pid in own_parts:
            if not (0 <= cat <= 255 and 1 <= pid <= 65535):
                raise SaveError(f"Invalid part tuple (category={cat}, part_id={pid})")
            key = (cat, pid)
            if key in untuned_idx:
                idx = untuned_idx[key]
                c0, fl0, p0, u40, uid0 = existing[idx]
                if not (fl0 & GARAGE_FLAG_OWNED):
                    existing[idx] = (c0, fl0 | GARAGE_FLAG_OWNED_SEEN, p0, u40, uid0)
                    upgraded += 1
            else:
                if len(existing) >= limit:
                    skipped_cap += 1
                    continue
                untuned_idx[key] = len(existing)
                existing.append((cat, GARAGE_FLAG_OWNED_SEEN, pid, 0, 0))
                added += 1

        # Sort canonically by (cat, part_id, uid)
        existing.sort(key=lambda r: (r[0], r[2], r[4]))

        # Write back entries and zero any unused tail slots
        struct.pack_into(">I", buf, GARAGE_COUNT_OFF, len(existing))
        struct.pack_into(">I", buf, GARAGE_COUNT_OFF + 4, 0)
        for i, (cat, flags, pid, u4, uid) in enumerate(existing):
            off = GARAGE_ENTRIES_OFF + i * GARAGE_STRIDE
            struct.pack_into(">BBHIQ", buf, off, cat, flags, pid, u4, uid)
        tail_start = GARAGE_ENTRIES_OFF + len(existing) * GARAGE_STRIDE
        tail_end = GARAGE_ENTRIES_OFF + GARAGE_MAX_ARRAY * GARAGE_STRIDE
        buf[tail_start:tail_end] = b"\x00" * (tail_end - tail_start)
        cap_note = f", {skipped_cap} skipped at cap {limit}" if skipped_cap else ""
        changes.append(
            f"Garage parts: {gcnt} -> {len(existing)} (+{added} added, {upgraded} marked owned{cap_note})"
        )

    if unlock_missions is not None:
        # Map existing mission_id -> slot index
        existing_m: Dict[int, int] = {}
        empty_slots: List[int] = []
        for i in range(MISSION_SLOTS):
            off = MISSION_OFF + i * MISSION_STRIDE
            mid = struct.unpack_from(">H", buf, off)[0]
            if mid == MISSION_EMPTY_ID:
                empty_slots.append(i)
            else:
                existing_m[mid] = i

        added_m = 0
        cleared_m = 0
        for mid in unlock_missions:
            if not (0 <= mid < MISSION_EMPTY_ID):
                raise SaveError(f"Invalid mission ID: {mid}")
            if mid in existing_m:
                slot = existing_m[mid]
                off = MISSION_OFF + slot * MISSION_STRIDE
                already_cleared = (buf[off + 0x10] != 0) or (buf[off + 0x0F] == 2)
                if not already_cleared:
                    if buf[off + 0x02] == MISSION_RANK_UNCLEARED:
                        buf[off + 0x02] = MISSION_RANK_CLEARED_NORANK
                    buf[off + 0x0F] = 0x02
                    buf[off + 0x10] = 0x01
                    cleared_m += 1
            else:
                if not empty_slots:
                    raise SaveError(f"Mission table full ({MISSION_SLOTS} slots); cannot add mission {mid}")
                slot = empty_slots.pop(0)
                off = MISSION_OFF + slot * MISSION_STRIDE
                buf[off : off + MISSION_STRIDE] = b"\x00" * MISSION_STRIDE
                struct.pack_into(">H", buf, off, mid)
                buf[off + 0x02] = MISSION_RANK_CLEARED_NORANK
                buf[off + 0x0F] = 0x02
                buf[off + 0x10] = 0x01
                existing_m[mid] = slot
                added_m += 1
        changes.append(
            f"Missions: +{added_m} added, {cleared_m} uncleared marked cleared "
            f"(total recorded: {len(existing_m)}/{MISSION_SLOTS})"
        )

    if unlock_emblems:
        ecnt = struct.unpack_from(">I", buf, EMBLEM_COUNT_OFF)[0]
        flipped = 0
        for i in range(ecnt):
            off = EMBLEM_ENTRIES_OFF + i * 4 + 2
            if buf[off] == 2:
                buf[off] = 1
                flipped += 1
        changes.append(f"Emblem pieces: unlocked {flipped} locked pieces ({ecnt} total)")

    if unlock_workshop:
        c1, c2 = struct.unpack_from(">II", buf, WORKSHOP_C1_OFF)
        f1 = 0
        for i in range(c1):
            off = WORKSHOP_T1_OFF + i * 4 + 2
            if buf[off] == 2:
                buf[off] = 1
                f1 += 1
        f2 = 0
        for i in range(c2):
            off = WORKSHOP_T2_OFF + i * 4 + 2
            if buf[off] == 2:
                buf[off] = 1
                f2 += 1
        changes.append(f"Workshop customizations: unlocked {f1} themes + {f2} props")

    if update_timestamp and changes:
        buf[TIMESTAMP_OFF : TIMESTAMP_OFF + 8] = encode_timestamp(now)

    post_errs = verify_gprog(bytes(buf))
    if post_errs:
        raise SaveError("Internal error: edited GPROG.DAT failed verification: " + "; ".join(post_errs))
    return bytes(buf), changes


def atomic_write_bytes(target: pathlib.Path, data: bytes) -> None:
    """Write data atomically to target via same-directory temp file + fsync + os.replace."""
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.tmp.", dir=str(target.parent))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_path, target)
    except BaseException:
        try:
            tmp_path.unlink()
        except OSError:
            pass
        raise


def atomic_write_backup(target: pathlib.Path, data: bytes) -> pathlib.Path:
    """Atomically create a non-clobbering backup (<file>.bak or <file>.bak.<timestamp>[.<n>])."""
    target.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{target.name}.bak.tmp.", dir=str(target.parent))
    tmp_path = pathlib.Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())

        stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        candidates = [
            target.with_name(target.name + ".bak"),
            target.with_name(f"{target.name}.bak.{stamp}"),
        ]
        idx = 1
        while True:
            if candidates:
                cand = candidates.pop(0)
            else:
                cand = target.with_name(f"{target.name}.bak.{stamp}.{idx}")
                idx += 1
            try:
                os.link(tmp_path, cand)
                return cand
            except FileExistsError:
                continue
            except OSError as exc:
                if exc.errno not in (errno.EPERM, errno.EOPNOTSUPP, errno.EXDEV, errno.EMLINK):
                    raise
                # Filesystem does not support hard links (e.g. FAT/exFAT): use atomic O_CREAT|O_EXCL
                try:
                    excl_fd = os.open(str(cand), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
                except FileExistsError:
                    continue
                with os.fdopen(excl_fd, "wb") as bf:
                    bf.write(data)
                    bf.flush()
                    os.fsync(bf.fileno())
                return cand
    finally:
        try:
            tmp_path.unlink()
        except OSError:
            pass


def _is_strictly_inside(child: pathlib.Path, parent: pathlib.Path) -> bool:
    try:
        c = child.resolve()
        p = parent.resolve()
        return c != p and p in c.parents
    except OSError:
        return False


def _copy_profile_tree_no_symlinks(src: pathlib.Path, dst: pathlib.Path) -> int:
    """Copy a save profile directory strictly inside dst, refusing symlinks."""
    if not src.is_dir() or src.is_symlink():
        raise SaveError(f"Source profile directory is missing or is a symlink: {src}")
    dst.mkdir(parents=True, exist_ok=False)
    copied = 0
    for root, dirs, files in os.walk(src, followlinks=False):
        root_p = pathlib.Path(root)
        # Do not descend into symlinked subdirectories
        safe_dirs = []
        for d in dirs:
            dp = root_p / d
            if dp.is_symlink():
                continue
            safe_dirs.append(d)
            rel_d = dp.relative_to(src)
            out_d = dst / rel_d
            if not _is_strictly_inside(out_d, dst):
                raise SaveError(f"Refusing to create directory outside target profile: {out_d}")
            out_d.mkdir(parents=True, exist_ok=True)
        dirs[:] = safe_dirs

        for fn in files:
            fp = root_p / fn
            if fp.is_symlink() or not fp.is_file():
                continue
            rel_f = fp.relative_to(src)
            out_f = dst / rel_f
            if not _is_strictly_inside(out_f, dst):
                raise SaveError(f"Refusing to copy file outside target profile: {out_f}")
            out_f.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(fp, out_f)
            copied += 1
    return copied


def find_gprog_in_profile(profile_dir: pathlib.Path) -> pathlib.Path:
    matches = [
        p for p in sorted(profile_dir.rglob("GPROG.DAT"))
        if p.is_file() and not p.is_symlink()
    ]
    if not matches:
        raise SaveError(f"No GPROG.DAT found under {profile_dir}")
    if len(matches) > 1:
        raise SaveError(f"Multiple GPROG.DAT files found under {profile_dir}: {[str(m) for m in matches]}")
    return matches[0]


def _resolve_edit_inputs(args: argparse.Namespace) -> Tuple[dict, List[str]]:
    """Translate CLI edit flags + --mp-ready preset into kwargs for apply_edits()."""
    warnings: List[str] = []
    param_dir = discover_param_dir(args.param_dir, args.bdvd)

    money = args.money
    team_level = args.team_level
    unlock_emblems = bool(args.unlock_emblems)
    unlock_workshop = bool(args.unlock_workshop)
    want_own_parts = bool(args.own_all_parts)
    want_overed = bool(args.own_overed_weapons)
    want_unlock_missions = bool(args.unlock_all_missions)

    if args.mp_ready:
        if money is None:
            money = 99_999_999
        if team_level is None:
            team_level = TEAM_LEVEL_ALL_SHOP
        unlock_emblems = True
        unlock_workshop = True
        if param_dir is not None:
            want_own_parts = True
            if (param_dir / "acvparts.bin").is_file():
                want_overed = True
            want_unlock_missions = True
        else:
            if not want_own_parts and not want_overed and not want_unlock_missions:
                warnings.append(
                    "BDVD param/ directory not found: skipped --own-all-parts, --own-overed-weapons, and "
                    "--unlock-all-missions (Team Level 50 + 99,999,999 Au still unlock "
                    "all 338 Shop parts in-game; pass --bdvd <PS3_GAME_parent> or "
                    "--param-dir <USRDIR/param> to also pre-own all parts and unlock all missions)."
                )

    own_parts: Optional[List[Tuple[int, int]]] = None
    if want_own_parts or want_overed:
        if param_dir is None:
            raise SaveError(
                "--own-all-parts / --own-overed-weapons require your game's param/ directory; "
                "pass --param-dir <USRDIR/param> or --bdvd <PS3_GAME_parent> or set PS3_VFS_ROOT"
            )
        combined: List[Tuple[int, int]] = []
        if want_own_parts:
            combined.extend(load_shop_lineup(param_dir))
        if want_overed:
            combined.extend(load_overed_weapons(param_dir))
        own_parts = sorted(set(combined))

    unlock_missions: Optional[List[int]] = None
    if want_unlock_missions:
        if param_dir is None:
            raise SaveError(
                "--unlock-all-missions requires your game's param/missionmenudataparam.bin; "
                "pass --param-dir <USRDIR/param> or --bdvd <PS3_GAME_parent> or set PS3_VFS_ROOT"
            )
        unlock_missions = load_playable_missions(param_dir)

    exp_table = load_team_level_exp_table(param_dir)

    kwargs = {
        "money": money,
        "team_level": team_level,
        "pilot_name": args.pilot_name,
        "greeting": args.greeting,
        "own_parts": own_parts,
        "unlock_missions": unlock_missions,
        "unlock_emblems": unlock_emblems,
        "unlock_workshop": unlock_workshop,
        "exp_table": exp_table,
        "update_timestamp": not args.keep_timestamp,
    }
    return kwargs, warnings


def _add_edit_flags(p: argparse.ArgumentParser) -> None:
    p.add_argument("--mp-ready", action="store_true",
                   help="Multiplayer preset: 99,999,999 Au, Team Lv 50 (all 338 shop parts unlocked), "
                        "all emblems & workshop items, plus all owned shop parts & unlocked missions when param/ is found")
    p.add_argument("--money", type=int, default=None, help=f"Set Cash in Au (0..{MONEY_MAX})")
    p.add_argument("--team-level", type=int, default=None,
                   help=f"Set Offline Team Level ({TEAM_LEVEL_MIN}..{TEAM_LEVEL_MAX}; 50 unlocks all 338 Shop parts)")
    p.add_argument("--pilot-name", type=str, default=None, help="Set Pilot Name (1-31 chars)")
    p.add_argument("--greeting", type=str, default=None, help="Set Pilot Greeting (0-31 chars)")
    p.add_argument("--own-all-parts", action="store_true",
                   help="Add all 338 parts from offlineshoplineup.bin directly into Garage inventory")
    p.add_argument("--own-overed-weapons", action="store_true",
                   help="Add the 5 playable Overed Weapons from acvparts.bin directly into Garage inventory")
    p.add_argument("--unlock-all-missions", action="store_true",
                   help="Unlock all playable Story & Order missions from missionmenudataparam.bin")
    p.add_argument("--unlock-emblems", action="store_true", help="Unlock all emblem pieces")
    p.add_argument("--unlock-workshop", action="store_true", help="Unlock all workshop themes & props")
    p.add_argument("--param-dir", type=str, default=None, help="Path to PS3_GAME/USRDIR/param directory")
    p.add_argument("--bdvd", type=str, default=None, help="Path to disc root containing PS3_GAME/USRDIR/param")
    p.add_argument("--keep-timestamp", action="store_true", help="Do not update the packed save timestamp")


def _format_playtime(seconds: Optional[float]) -> str:
    if seconds is None or not math.isfinite(seconds) or seconds < 0.0:
        return f"invalid ({seconds!r})"
    total = int(seconds)
    h, rem = divmod(total, 3600)
    m, s = divmod(rem, 60)
    return f"{h}h {m:02d}m {s:02d}s ({seconds:.1f}s)"


def cmd_inspect(args: argparse.Namespace) -> int:
    path = pathlib.Path(args.file)
    if not path.is_file():
        print(f"ERROR: file not found: {path}", file=sys.stderr)
        return 1
    info = inspect_gprog(path.read_bytes())
    if args.json:
        print(json.dumps(info, indent=2))
        return 0 if info["valid"] else 1

    print(f"File       : {path} ({info['size']:,} bytes)")
    print(f"Status     : {'VALID' if info['valid'] else 'INVALID'}")
    if info["errors"]:
        for e in info["errors"]:
            print(f"  ERROR: {e}")
        if info["size"] != GPROG_SIZE:
            return 1
    print(f"Saved At   : {info['timestamp']}")
    print(f"Pilot Name : {info['pilot_name']}")
    print(f"Greeting   : {info['greeting']}")
    print(f"Money      : {info['money_au']:,} Au")
    print(f"Playtime   : {_format_playtime(info['playtime_seconds'])}")
    shop_str = "ALL 338 shop parts unlocked" if info["all_shop_parts_unlocked"] else f"unlocks full shop at Lv {TEAM_LEVEL_ALL_SHOP}"
    print(f"Team Level : {info['team_level']} (EXP {info['team_exp_current']:,}, next {info['team_exp_next']:,}; {shop_str})")
    print(f"Garage     : {info['garage_owned']} owned / {info['garage_entries']} entries (cap {info['garage_capacity']}); WORG tuned weapons: {info['worg_tuned_weapons']}")
    if info["garage_by_category"]:
        parts_str = ", ".join(f"{k}={v}" for k, v in sorted(info["garage_by_category"].items()))
        print(f"  By Cat   : {parts_str}")
    print(f"Missions   : {info['missions_cleared']} cleared ({info['story_cleared']} Story, {info['order_cleared']} Order) / {info['missions_recorded']} recorded")
    print(f"Emblems    : {info['emblems_owned']}/{info['emblems_total']} owned")
    print(f"Workshop   : {info['workshop_themes_owned']}/{info['workshop_themes_total']} themes, {info['workshop_props_owned']}/{info['workshop_props_total']} props")
    return 0 if info["valid"] else 1


def cmd_verify(args: argparse.Namespace) -> int:
    path = pathlib.Path(args.file)
    if not path.is_file():
        print(f"ERROR: file not found: {path}", file=sys.stderr)
        return 1
    errs = verify_gprog(path.read_bytes())
    if errs:
        print(f"INVALID: {path}", file=sys.stderr)
        for e in errs:
            print(f"  - {e}", file=sys.stderr)
        return 1
    print(f"OK: {path} ({GPROG_SIZE:,} bytes)")
    return 0


def cmd_edit(args: argparse.Namespace) -> int:
    src = pathlib.Path(args.file)
    if not src.is_file():
        print(f"ERROR: file not found: {src}", file=sys.stderr)
        return 1
    if bool(args.in_place) == bool(args.out):
        print("ERROR: specify exactly one of --in-place or --out <path>", file=sys.stderr)
        return 2

    kwargs, warnings = _resolve_edit_inputs(args)
    for w in warnings:
        print(f"WARNING: {w}", file=sys.stderr)

    raw = src.read_bytes()
    edited, changes = apply_edits(raw, **kwargs)
    if not changes:
        print("No edit options specified; nothing changed.")
        return 0

    dst = src if args.in_place else pathlib.Path(args.out)
    if args.in_place and not args.no_backup:
        bak = atomic_write_backup(src, raw)
        print(f"Backup     : {bak}")

    atomic_write_bytes(dst, edited)
    print(f"Wrote      : {dst} ({len(edited):,} bytes)")
    for line in changes:
        print(f"  - {line}")
    return 0


def _paths_overlap(a: pathlib.Path, b: pathlib.Path) -> bool:
    ra = a.resolve()
    rb = b.resolve()
    return ra == rb or ra in rb.parents or rb in ra.parents


def cmd_clone_profile(args: argparse.Namespace) -> int:
    validate_profile_name(args.name)
    if args.from_profile != "default":
        validate_profile_name(args.from_profile)

    repo_root = pathlib.Path(__file__).resolve().parent.parent
    gamedata = pathlib.Path(args.gamedata) if args.gamedata else (repo_root / "gamedata")
    default_save = gamedata / "savedata"
    profiles_root = gamedata / "profiles"

    if profiles_root.is_symlink():
        raise SaveError(f"Refusing to use symlinked profiles directory: {profiles_root}")

    src_dir = default_save if args.from_profile == "default" else (profiles_root / args.from_profile)
    if args.from_profile != "default" and not _is_strictly_inside(src_dir, profiles_root):
        raise SaveError(f"Source profile escapes profiles root: {src_dir}")
    if not src_dir.is_dir() or src_dir.is_symlink():
        raise SaveError(f"Source profile not found: {src_dir}")

    profiles_root.mkdir(parents=True, exist_ok=True)
    dst_dir = profiles_root / args.name
    if not _is_strictly_inside(dst_dir, profiles_root):
        raise SaveError(f"Target profile escapes profiles root: {dst_dir}")
    if _paths_overlap(src_dir, dst_dir):
        raise SaveError(f"Refusing to clone profile onto itself or an overlapping path: {src_dir} -> {dst_dir}")
    if default_save.exists() and _paths_overlap(default_save, dst_dir):
        raise SaveError(f"Refusing to write into default savedata path: {dst_dir}")

    dst_exists = dst_dir.exists() or dst_dir.is_symlink()
    if dst_exists:
        if not args.force:
            raise SaveError(f"Target profile already exists: {dst_dir} (pass --force to replace)")
        if dst_dir.is_symlink() or not dst_dir.is_dir():
            raise SaveError(f"Refusing to replace non-directory or symlink: {dst_dir}")

    # Resolve/validate all edit flags BEFORE modifying any existing profile directory!
    kwargs, warnings = _resolve_edit_inputs(args)
    for w in warnings:
        print(f"WARNING: {w}", file=sys.stderr)

    # Stage full clone + verified edits in a temp sibling before replacing dst_dir!
    stage_dir = pathlib.Path(tempfile.mkdtemp(prefix=f".clone_{args.name}_", dir=str(profiles_root)))
    old_dir: Optional[pathlib.Path] = None
    try:
        shutil.rmtree(stage_dir)
        copied = _copy_profile_tree_no_symlinks(src_dir, stage_dir)
        gprog_path = find_gprog_in_profile(stage_dir)
        raw = gprog_path.read_bytes()
        edited, changes = apply_edits(raw, **kwargs)
        if changes:
            atomic_write_bytes(gprog_path, edited)

        if dst_exists:
            old_dir = pathlib.Path(tempfile.mkdtemp(prefix=f".old_{args.name}_", dir=str(profiles_root)))
            shutil.rmtree(old_dir)
            dst_dir.rename(old_dir)
            try:
                stage_dir.rename(dst_dir)
            except BaseException:
                # Roll back original profile if publish fails
                if old_dir.exists() and not dst_dir.exists():
                    old_dir.rename(dst_dir)
                raise
            shutil.rmtree(old_dir, ignore_errors=True)
            old_dir = None
        else:
            stage_dir.rename(dst_dir)
    except BaseException:
        if stage_dir.exists():
            shutil.rmtree(stage_dir, ignore_errors=True)
        raise

    print(f"Cloned     : {src_dir} -> {dst_dir} ({copied} files)")
    print(f"Save file  : {find_gprog_in_profile(dst_dir)}")
    if changes:
        for line in changes:
            print(f"  - {line}")
    else:
        print("  - (exact clone; no edits applied)")
    print(f"Launcher   : Open Save Profiles tab and select '{args.name}' (default save untouched).")
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Armored Core V (BLUS30516) GPROG.DAT save editor & profile cloner"
    )
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_ins = sub.add_parser("inspect", help="Display a summary of a GPROG.DAT save file")
    p_ins.add_argument("file", help="Path to GPROG.DAT")
    p_ins.add_argument("--json", action="store_true", help="Output machine-readable JSON")
    p_ins.set_defaults(func=cmd_inspect)

    p_ver = sub.add_parser("verify", help="Verify GPROG.DAT structure and invariants")
    p_ver.add_argument("file", help="Path to GPROG.DAT")
    p_ver.set_defaults(func=cmd_verify)

    p_ed = sub.add_parser("edit", help="Edit a GPROG.DAT save file")
    p_ed.add_argument("file", help="Input GPROG.DAT path")
    p_ed.add_argument("--out", type=str, default=None, help="Output path (leaves input untouched)")
    p_ed.add_argument("--in-place", action="store_true", help="Edit in place (writes automatic .bak backup)")
    p_ed.add_argument("--no-backup", action="store_true", help="Skip .bak backup when using --in-place")
    _add_edit_flags(p_ed)
    p_ed.set_defaults(func=cmd_edit)

    p_cl = sub.add_parser(
        "clone-profile",
        help="Clone a save profile into gamedata/profiles/<name>/ and apply edits (leaves default save untouched)",
    )
    p_cl.add_argument("--name", required=True, help="New profile name (1-32 ASCII letters, digits, '_' or '-')")
    p_cl.add_argument("--from", dest="from_profile", default="default",
                      help="Source profile ('default' or existing name under gamedata/profiles/)")
    p_cl.add_argument("--gamedata", type=str, default=None, help="Path to gamedata/ root (default: <repo>/gamedata)")
    p_cl.add_argument("--force", action="store_true", help="Replace existing target profile")
    _add_edit_flags(p_cl)
    p_cl.set_defaults(func=cmd_clone_profile)

    return parser


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except (SaveError, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
