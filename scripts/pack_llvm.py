#!/usr/bin/env python3
"""Pack a stripped, freestanding portable LLVM archive from official LLVM releases
for OveredV's zero-install Setup Wizard (Windows x64 zip & Linux x64 tar.xz).

Keeps ONLY:
  - Windows: bin/clang.exe, bin/lld-link.exe, lib/clang/<major>/include/**, licenses/
  - Linux:   bin/clang, bin/ld.lld, lib/clang/<major>/include/**, lib/libxml2.so.2 (if passed), licenses/

Also provides `smoke` to compile, link, load, and call a freestanding test .so/.dll
using ONLY the unpacked archive (zero system headers, zero libc/SDK).
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import lzma
import os
import posixpath
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile
from pathlib import Path, PurePosixPath

CHUNK = 1 << 20


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for b in iter(lambda: f.read(CHUNK), b""):
            h.update(b)
    return h.hexdigest()


def safe_rel(name: str) -> str | None:
    s = name.replace("\\", "/")
    while s.startswith("./"):
        s = s[2:]
    parts = PurePosixPath(s).parts
    if not parts:
        return None
    if s.startswith("/") or ":" in parts[0] or ".." in parts:
        raise RuntimeError(f"Unsafe archive member path: {name!r}")
    return "/".join(parts[1:]) if len(parts) > 1 else ""


def extract_windows(archive: Path, llvm_major: int, stage: Path) -> None:
    hdr_prefix = f"lib/clang/{llvm_major}/include/"
    keep_bins = {"bin/clang.exe", "bin/lld-link.exe"}
    found: set[str] = set()
    with tarfile.open(archive, "r|xz") as tf:
        for m in tf:
            rel = safe_rel(m.name)
            if not rel or m.isdir():
                continue
            if rel in keep_bins or rel.startswith(hdr_prefix):
                if not m.isreg():
                    raise RuntimeError(f"Unexpected non-regular member {rel}")
                dst = stage / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                with tf.extractfile(m) as src, open(dst, "wb") as out:
                    shutil.copyfileobj(src, out, CHUNK)
                if rel in keep_bins:
                    found.add(rel)
    missing = keep_bins - found
    if missing:
        raise RuntimeError(f"Missing expected Windows binaries in archive: {sorted(missing)}")


def extract_linux(archive: Path, llvm_major: int, stage: Path, extra_files: list[str]) -> None:
    hdr_prefix = f"lib/clang/{llvm_major}/include/"
    # Stream-extract bin/clang*, bin/lld*, bin/ld.lld, and headers into a scratch dir
    # so symlinks (bin/clang -> clang-22, bin/ld.lld -> lld) resolve cleanly to real files.
    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td).resolve()
        links: dict[str, str] = {}
        reg_files: dict[str, Path] = {}
        with tarfile.open(archive, "r|xz") as tf:
            for m in tf:
                rel = safe_rel(m.name)
                if not rel or m.isdir():
                    continue
                is_bin = rel.startswith("bin/") and (
                    Path(rel).name in ("clang", f"clang-{llvm_major}", "lld", "ld.lld")
                )
                is_hdr = rel.startswith(hdr_prefix)
                if not (is_bin or is_hdr):
                    continue
                if m.issym() or m.islnk():
                    target = m.linkname.replace("\\", "/")
                    if target.startswith("/") or (len(target) >= 2 and target[1] == ":"):
                        raise RuntimeError(f"Unsafe absolute archive link target in {m.name}: {target}")
                    if m.islnk():
                        t_rel = safe_rel(target)
                    else:
                        t_rel = posixpath.normpath(posixpath.join(posixpath.dirname(rel), target))
                    if not t_rel or t_rel.startswith("/") or t_rel == ".." or t_rel.startswith("../"):
                        raise RuntimeError(f"Archive link escapes root in {m.name}: {target} -> {t_rel}")
                    links[rel] = t_rel
                elif m.isreg():
                    base = stage.resolve() if is_hdr else tmp
                    dst = (base / rel).resolve()
                    try:
                        dst.relative_to(base)
                    except ValueError:
                        raise RuntimeError(f"Archive member escapes staging root: {m.name}")
                    dst.parent.mkdir(parents=True, exist_ok=True)
                    with tf.extractfile(m) as src, open(dst, "wb") as out:
                        shutil.copyfileobj(src, out, CHUNK)
                    if is_bin:
                        os.chmod(dst, 0o755)
                        reg_files[rel] = dst

        def resolve_bin(rel: str) -> Path:
            cur = rel
            seen: set[str] = set()
            for _ in range(8):
                if cur in seen:
                    break
                seen.add(cur)
                if cur in reg_files:
                    return reg_files[cur]
                if cur in links:
                    cur = links[cur]
                else:
                    break
            raise RuntimeError(f"Could not resolve Linux LLVM binary {rel} (links={links})")

        for name in ("bin/clang", "bin/ld.lld"):
            src = resolve_bin(name)
            dst = stage / name
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
            os.chmod(dst, 0o755)

    for spec in extra_files:
        rel, src_p = spec.split("=", 1)
        dst = stage / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src_p, dst)
        os.chmod(dst, 0o755 if rel.startswith(("bin/", "lib/")) else 0o644)


def copy_licenses(licenses_dir: Path | None, stage: Path) -> None:
    if not licenses_dir or not licenses_dir.is_dir():
        return
    dst_dir = stage / "licenses"
    dst_dir.mkdir(parents=True, exist_ok=True)
    for p in sorted(licenses_dir.iterdir()):
        if p.is_file():
            shutil.copy2(p, dst_dir / p.name)


def pack_cmd(args: argparse.Namespace) -> int:
    archive = Path(args.archive).resolve()
    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    got_sha = sha256_file(archive)
    if args.source_sha256 and got_sha.lower() != args.source_sha256.lower():
        raise RuntimeError(f"Archive SHA-256 mismatch: expected {args.source_sha256}, got {got_sha}")

    llvm_major = int(args.llvm_version.split(".")[0])
    with tempfile.TemporaryDirectory() as td:
        stage = Path(td) / "llvm"
        stage.mkdir()
        if args.system == "windows":
            extract_windows(archive, llvm_major, stage)
        else:
            extract_linux(archive, llvm_major, stage, args.extra or [])
        copy_licenses(Path(args.licenses) if args.licenses else None, stage)

        # Verify required builtin headers exist
        inc = stage / "lib" / "clang" / str(llvm_major) / "include"
        for req in ("stddef.h", "stdint.h", "stdatomic.h", "smmintrin.h"):
            if not (inc / req).is_file():
                raise RuntimeError(f"Missing expected clang header: {inc / req}")

        files = sorted(p for p in stage.rglob("*") if p.is_file())
        if args.system == "windows":
            out_file = out_dir / f"{args.name}-{args.version}.zip"
            with zipfile.ZipFile(out_file, "w", compression=zipfile.ZIP_LZMA) as zf:
                for p in files:
                    rel = p.relative_to(stage).as_posix()
                    zi = zipfile.ZipInfo(rel, date_time=(2026, 6, 16, 0, 0, 0))
                    zi.compress_type = zipfile.ZIP_LZMA
                    zi.external_attr = (0o100755 if rel.startswith("bin/") else 0o100644) << 16
                    zf.writestr(zi, p.read_bytes())
        else:
            out_file = out_dir / f"{args.name}-{args.version}.tar.xz"
            with lzma.open(out_file, "wb", preset=6) as xzf:
                with tarfile.open(fileobj=xzf, mode="w", format=tarfile.PAX_FORMAT) as tf:
                    for p in files:
                        rel = p.relative_to(stage).as_posix()
                        ti = tf.gettarinfo(str(p), arcname=rel)
                        ti.uid = ti.gid = 0
                        ti.uname = ti.gname = ""
                        ti.mtime = 1781568000
                        ti.mode = 0o755 if rel.startswith(("bin/", "lib/lib")) else 0o644
                        with open(p, "rb") as f:
                            tf.addfile(ti, f)

    size = out_file.stat().st_size
    digest = sha256_file(out_file)
    meta = {
        "name": args.name,
        "version": args.version,
        "url": args.url,
        "size": size,
        "sha256": digest,
    }
    meta_file = out_dir / f"{args.name}-{args.version}.json"
    meta_file.write_text(json.dumps(meta, indent=2) + "\n", encoding="utf-8")
    print(f"Packed {out_file.name}: {size:,} bytes, sha256={digest}")
    return 0


def smoke_cmd(args: argparse.Namespace) -> int:
    tools = Path(args.tools).resolve()
    work = Path(args.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    is_win = os.name == "nt"

    src = work / "smoke.c"
    src.write_text(
        "#include <stdint.h>\n"
        "#define __MM_MALLOC_H\n"
        "#define _MM_MALLOC_H_INCLUDED\n"
        "#include <smmintrin.h>\n"
        "#ifdef _WIN32\n"
        "__declspec(dllexport)\n"
        "#else\n"
        "__attribute__((visibility(\"default\")))\n"
        "#endif\n"
        "uint32_t smoke_add(uint32_t a, uint32_t b) {\n"
        "    __m128i va = _mm_set1_epi32((int)a);\n"
        "    __m128i vb = _mm_set1_epi32((int)b);\n"
        "    return (uint32_t)_mm_cvtsi128_si32(_mm_add_epi32(va, vb));\n"
        "}\n",
        encoding="utf-8",
    )

    env = os.environ.copy()
    if is_win:
        clang = tools / "bin" / "clang.exe"
        lld = tools / "bin" / "lld-link.exe"
        obj = work / "smoke.obj"
        dll = work / "smoke.dll"
        subprocess.run(
            [str(clang), "--driver-mode=cl", "/nologo", "/O2", "/clang:-msse4.1",
             "/clang:-nostdlibinc", "/c", str(src), f"/Fo{obj}"],
            check=True, env=env,
        )
        subprocess.run(
            [str(lld), "/dll", "/nodefaultlib", "/noentry", f"/out:{dll}", str(obj)],
            check=True, env=env,
        )
        lib = ctypes.CDLL(str(dll))
    else:
        clang = tools / "bin" / "clang"
        lld = tools / "bin" / "ld.lld"
        lib_dir = tools / "lib"
        if lib_dir.is_dir():
            env["LD_LIBRARY_PATH"] = f"{lib_dir}:{env.get('LD_LIBRARY_PATH', '')}".rstrip(":")
        obj = work / "smoke.o"
        so = work / "smoke.so"
        subprocess.run(
            [str(clang), "-O2", "-fPIC", "-fvisibility=hidden", "-msse4.1", "-nostdlibinc",
             "-c", str(src), "-o", str(obj)],
            check=True, env=env,
        )
        subprocess.run(
            [str(clang), "-fPIC", "-nostdlib", f"-fuse-ld={lld}", "-Wl,-z,defs",
             "-shared", "-o", str(so), str(obj)],
            check=True, env=env,
        )
        # Verify 0 NEEDED shared libraries
        rd = subprocess.check_output(["readelf", "-d", str(so)], text=True)
        if "NEEDED" in rd:
            raise RuntimeError(f"Freestanding smoke .so unexpectedly has NEEDED libs:\n{rd}")
        lib = ctypes.CDLL(str(so))

    lib.smoke_add.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.smoke_add.restype = ctypes.c_uint32
    got = lib.smoke_add(19, 23)
    if got != 42:
        raise RuntimeError(f"smoke_add(19, 23) returned {got}, expected 42")
    print("SMOKE TEST PASSED: smoke_add(19, 23) == 42")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_pack = sub.add_parser("pack")
    p_pack.add_argument("--system", choices=("windows", "linux"), required=True)
    p_pack.add_argument("--archive", required=True)
    p_pack.add_argument("--source-sha256", default="")
    p_pack.add_argument("--llvm-version", required=True)
    p_pack.add_argument("--name", required=True)
    p_pack.add_argument("--version", required=True)
    p_pack.add_argument("--licenses", default="")
    p_pack.add_argument("--url", required=True)
    p_pack.add_argument("--extra", action="append", default=[])
    p_pack.add_argument("--out", required=True)

    p_smoke = sub.add_parser("smoke")
    p_smoke.add_argument("--tools", required=True)
    p_smoke.add_argument("--work", required=True)

    args = ap.parse_args()
    return pack_cmd(args) if args.cmd == "pack" else smoke_cmd(args)


if __name__ == "__main__":
    sys.exit(main())
