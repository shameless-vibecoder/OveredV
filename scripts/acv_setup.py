#!/usr/bin/env python3
"""End-user setup, verification, and build driver for Armored Core V (BLUS30516 v01.03).

Validates the user's own game dump, PS3 firmware PRXs, pinned ps3recomp checkout + patches,
and host toolchain against scripts/spu_table.json (offsets, sizes, and hashes only; zero game
bytes or keys), then runs or previews the full static recompilation pipeline.

Examples:
    python3 scripts/acv_setup.py --check
    python3 scripts/acv_setup.py --check --verify-spu --json
    python3 scripts/acv_setup.py --dry-run
    python3 scripts/acv_setup.py --run --jobs 8
"""
import argparse
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_TABLE = ROOT / "scripts" / "spu_table.json"


def be16(buf: bytes, off: int) -> int:
    return (buf[off] << 8) | buf[off + 1]


def be32(buf: bytes, off: int) -> int:
    return (buf[off] << 24) | (buf[off + 1] << 16) | (buf[off + 2] << 8) | buf[off + 3]


def spu_img_size(buf: bytes) -> int:
    """Compute SPU ELF on-disk extent matching ps3recomp's spu_workload_fingerprint."""
    if len(buf) < 0x34 or buf[:4] != b"\x7fELF":
        return len(buf)
    e_phoff, e_shoff = be32(buf, 0x1C), be32(buf, 0x20)
    e_phentsize, e_phnum = be16(buf, 0x2A), be16(buf, 0x2C)
    e_shentsize, e_shnum = be16(buf, 0x2E), be16(buf, 0x30)
    end = e_shoff + e_shnum * e_shentsize
    for k in range(e_phnum):
        po = e_phoff + k * e_phentsize
        if po + 0x14 > len(buf):
            break
        end = max(end, be32(buf, po + 0x04) + be32(buf, po + 0x10))
    for k in range(e_shnum):
        so = e_shoff + k * e_shentsize
        if so + 0x18 > len(buf):
            break
        if be32(buf, so + 0x04) != 8:  # skip SHT_NOBITS
            end = max(end, be32(buf, so + 0x10) + be32(buf, so + 0x14))
    return min(end, len(buf))


def spu_fnv64(buf: bytes) -> int:
    """FNV-1a-64 hash matching ps3recomp's spu_workload_fingerprint basis."""
    h = 1469598103934665603
    for x in buf:
        h = ((h ^ x) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def load_manifest(table_path: Path = DEFAULT_TABLE) -> dict:
    return json.loads(table_path.read_text(encoding="utf-8"))


def check_tools() -> list:
    if sys.platform == "win32":
        required = [("python", [sys.executable]), ("clang-cl", ["clang-cl"]),
                    ("cmake", ["cmake"]), ("ninja", ["ninja"]), ("git", ["git"])]
        results = []
        for label, cands in required:
            found = None
            for c in cands:
                if Path(c).is_file():
                    found = c
                    break
                w = shutil.which(c)
                if w:
                    found = w
                    break
            results.append({"tool": label, "ok": found is not None, "path": found or ""})
        return results
    required = ["python3", "clang", "clang++", "cmake", "ninja", "git"]
    results = []
    for name in required:
        found = shutil.which(name)
        results.append({
            "tool": name,
            "ok": found is not None,
            "path": found or "",
        })
    return results


def check_ps3recomp(root: Path, manifest: dict) -> dict:
    ps3dir = root / "ps3recomp"
    expected_commit = manifest.get("title", {}).get("ps3recomp_commit", "")
    patches = sorted((root / "patches").glob("*.patch"))
    out = {
        "dir_exists": ps3dir.is_dir(),
        "expected_commit": expected_commit,
        "head_commit": "",
        "commit_ok": False,
        "patch_count": len(patches),
        "dirty": False,
        "error": "",
    }
    if not ps3dir.is_dir():
        out["error"] = f"missing ps3recomp directory: {ps3dir}"
        return out
    try:
        head = subprocess.check_output(
            ["git", "-C", str(ps3dir), "rev-parse", "HEAD"],
            stderr=subprocess.STDOUT, text=True, timeout=10,
        ).strip()
        out["head_commit"] = head
        out["commit_ok"] = (not expected_commit) or (head == expected_commit)
        st = subprocess.check_output(
            ["git", "-C", str(ps3dir), "status", "--porcelain"],
            stderr=subprocess.STDOUT, text=True, timeout=10,
        )
        out["dirty"] = bool(st.strip())
    except Exception as exc:
        out["error"] = str(exc)
    return out


def check_inputs(root: Path, manifest: dict) -> list:
    results = []
    for key, spec in manifest.get("inputs", {}).items():
        path = root / spec["path"]
        optional = bool(spec.get("optional", False))
        rec = {
            "name": key,
            "path": str(path),
            "optional": optional,
            "exists": path.is_file(),
            "size_ok": False,
            "sha256_ok": False,
            "ok": False,
            "detail": "",
        }
        if not path.is_file():
            rec["ok"] = optional
            rec["detail"] = "missing (optional)" if optional else "missing required input"
            results.append(rec)
            continue
        sz = path.stat().st_size
        rec["size_ok"] = (sz == int(spec["size"]))
        digest = file_sha256(path)
        rec["sha256_ok"] = (digest == spec["sha256"])
        rec["ok"] = rec["size_ok"] and rec["sha256_ok"]
        if not rec["size_ok"]:
            rec["detail"] = f"size mismatch: got {sz}, expected {spec['size']}"
        elif not rec["sha256_ok"]:
            rec["detail"] = f"sha256 mismatch: got {digest[:16]}..., expected {spec['sha256'][:16]}..."
        else:
            rec["detail"] = "verified"
        results.append(rec)
    return results


def verify_spu_artifacts(root: Path, manifest: dict) -> dict:
    """Verify extracted work/spu/*.elf, work/spu-jobs/*.bin, and EBOOT overlays against manifest."""
    spu_dir = root / "work" / "spu"
    jobs_dir = root / "work" / "spu-jobs"
    eboot_path = root / manifest["inputs"]["eboot_elf"]["path"]
    report = {"images": [], "jobs": [], "overlays": [], "jc_jobs": [], "ok": True}

    for name, spec in manifest.get("images", {}).items():
        p = spu_dir / f"{name}.elf"
        if not p.is_file():
            report["images"].append({"name": name, "ok": False, "detail": "missing"})
            report["ok"] = False
            continue
        raw = p.read_bytes()
        isz = spu_img_size(raw)
        got_fnv = f"0x{spu_fnv64(raw[:isz]):016X}"
        got_sha = hashlib.sha256(raw).hexdigest()
        ok = (len(raw) == spec["file_size"] and isz == spec["img_size"]
              and got_fnv == spec["fnv"] and got_sha == spec["sha256"])
        detail = "verified" if ok else f"mismatch fnv={got_fnv} expected={spec['fnv']}"
        report["images"].append({"name": name, "ok": ok, "detail": detail})
        if not ok:
            report["ok"] = False

    for name, spec in manifest.get("jobs", {}).items():
        p = jobs_dir / f"{name}.bin"
        optional = bool(spec.get("optional", False))
        if not p.is_file():
            report["jobs"].append({
                "name": name, "ok": optional,
                "detail": "missing (optional)" if optional else "missing",
            })
            if not optional:
                report["ok"] = False
            continue
        raw = p.read_bytes()
        fpn = int(spec.get("fp_bytes", len(raw)))
        got_fnv = f"0x{spu_fnv64(raw[:fpn]):016X}"
        got_sha = hashlib.sha256(raw).hexdigest()
        ok = (len(raw) == spec["size"] and got_fnv == spec["fnv"] and got_sha == spec["sha256"])
        detail = "verified" if ok else f"mismatch fnv={got_fnv} expected={spec['fnv']}"
        report["jobs"].append({"name": name, "ok": ok, "detail": detail})
        if not ok:
            report["ok"] = False

    if eboot_path.is_file():
        eboot = eboot_path.read_bytes()
        for ov in manifest.get("overlays", []):
            ea = int(ov["ea"], 0)
            sz = int(ov["size"])
            foff = ea - 0x10000
            raw = eboot[foff:foff + sz] if foff >= 0 else b""
            got_fnv = f"0x{spu_fnv64(raw):016X}" if len(raw) == sz else "SHORT"
            got_sha = hashlib.sha256(raw).hexdigest() if len(raw) == sz else ""
            ok = (len(raw) == sz and got_fnv == ov["fnv"] and got_sha == ov["sha256"])
            detail = "verified" if ok else f"mismatch fnv={got_fnv} expected={ov['fnv']}"
            report["overlays"].append({"name": ov["name"], "ok": ok, "detail": detail})
            if not ok:
                report["ok"] = False
        for jb in manifest.get("jc_jobs", []):
            ea = int(jb["ea"], 0)
            sz = int(jb["size"])
            foff = ea - 0x10000
            raw = eboot[foff:foff + sz] if foff >= 0 else b""
            got_fnv = f"0x{spu_fnv64(raw):016X}" if len(raw) == sz else "SHORT"
            got_sha = hashlib.sha256(raw).hexdigest() if len(raw) == sz else ""
            ok = (len(raw) == sz and got_fnv == jb["fnv"] and got_sha == jb["sha256"])
            detail = "verified" if ok else f"mismatch fnv={got_fnv} expected={jb['fnv']}"
            report["jc_jobs"].append({"name": jb["name"], "ok": ok, "detail": detail})
            if not ok:
                report["ok"] = False
    else:
        report["overlays"].append({"name": "_eboot", "ok": False, "detail": "EBOOT.elf missing"})
        report["jc_jobs"].append({"name": "_eboot", "ok": False, "detail": "EBOOT.elf missing"})
        report["ok"] = False

    return report


def apply_patches_python(root: Path, expected_commit: str) -> None:
    """Cross-platform patch applier mirroring scripts/apply_patches.sh."""
    checkout = root / "ps3recomp"
    st = subprocess.check_output(
        ["git", "-C", str(checkout), "status", "--porcelain"],
        stderr=subprocess.STDOUT, text=True,
    )
    if st.strip():
        raise RuntimeError(f"Refusing to change a dirty runtime checkout: {checkout}")
    patches = sorted((root / "patches").glob("*.patch"))
    if not patches:
        raise RuntimeError("No patches found")
    if expected_commit:
        subprocess.run(["git", "-c", "core.autocrlf=false", "-C", str(checkout), "checkout", expected_commit], check=True)
    for patch in patches:
        print(f"Applying {patch.name}", flush=True)
        subprocess.run(["git", "-c", "core.autocrlf=false", "-C", str(checkout), "apply", "--check", str(patch)], check=True)
        subprocess.run(["git", "-c", "core.autocrlf=false", "-C", str(checkout), "apply", str(patch)], check=True)


def build_pipeline_commands(root: Path, jobs: int, apply_patches: bool) -> list:
    cmds = []
    if apply_patches:
        if sys.platform == "win32":
            cmds.append(("apply-patches", [
                sys.executable, "-B", str(root / "scripts" / "acv_setup.py"),
                "--root", str(root), "--apply-patches-only",
            ]))
        else:
            cmds.append(("apply-patches", ["bash", str(root / "scripts" / "apply_patches.sh")]))
    cmds.append(("rebuild", [sys.executable, "-B", str(root / "scripts" / "rebuild.py"), "--jobs", str(jobs)]))
    return cmds


def stage_inputs(root: Path, eboot_elf: str, libsre: str, libspurs_jq: str, dry_run: bool) -> list:
    copies = []
    mapping = [
        (eboot_elf, root / "work" / "game" / "EBOOT.elf"),
        (libsre, root / "work" / "firmware" / "libsre.prx"),
        (libspurs_jq, root / "work" / "firmware" / "libspurs_jq.prx"),
    ]
    for src_s, dst in mapping:
        if not src_s:
            continue
        src = Path(src_s).expanduser().resolve()
        if not src.is_file():
            raise FileNotFoundError(f"staged input does not exist: {src}")
        copies.append((str(src), str(dst)))
        if not dry_run:
            dst.parent.mkdir(parents=True, exist_ok=True)
            if src != dst.resolve():
                shutil.copy2(src, dst)
    return copies


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(ROOT), help="OveredV repository root")
    ap.add_argument("--table", default="", help="path to spu_table.json (default <root>/scripts/spu_table.json)")
    ap.add_argument("--check", action="store_true", help="validate toolchain, ps3recomp, and game/firmware inputs")
    ap.add_argument("--verify-spu", action="store_true", help="also verify extracted SPU ELFs, raw jobs, and EBOOT overlays")
    ap.add_argument("--dry-run", action="store_true", help="preview staged copies and build commands without running")
    ap.add_argument("--run", action="store_true", help="execute the build pipeline after verification")
    ap.add_argument("--apply-patches", action="store_true", help="apply patches/0001..N to ps3recomp before rebuilding")
    ap.add_argument("--apply-patches-only", action="store_true", help="apply patches/0001..N to ps3recomp and exit")
    ap.add_argument("--clone-ps3recomp", action="store_true", help="clone ps3recomp at the pinned commit if missing")
    ap.add_argument("--ps3recomp-url", default="https://github.com/sp00nznet/ps3recomp.git", help="git URL for --clone-ps3recomp")
    ap.add_argument("--eboot-elf", default="", help="copy decrypted BLUS30516 v01.03 EBOOT.elf into work/game/")
    ap.add_argument("--libsre-prx", default="", help="copy decrypted libsre.prx into work/firmware/")
    ap.add_argument("--libspurs-jq-prx", default="", help="copy decrypted libspurs_jq.prx into work/firmware/")
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 4) // 2), help="parallel build jobs")
    ap.add_argument("--json", action="store_true", help="emit machine-readable JSON report")
    args = ap.parse_args(argv)

    if args.jobs < 1:
        ap.error("--jobs must be >= 1")
    if not (args.check or args.verify_spu or args.dry_run or args.run):
        args.check = True

    root = Path(args.root).resolve()
    table_path = Path(args.table).resolve() if args.table else (root / "scripts" / "spu_table.json")
    manifest = load_manifest(table_path)
    expected_commit = manifest.get("title", {}).get("ps3recomp_commit", "")

    if args.apply_patches_only:
        apply_patches_python(root, expected_commit)
        return 0

    if args.clone_ps3recomp and not (root / "ps3recomp").is_dir():
        if not args.dry_run:
            subprocess.run(["git", "clone", "-c", "core.autocrlf=false", args.ps3recomp_url, str(root / "ps3recomp")], check=True)
            subprocess.run(["git", "-C", str(root / "ps3recomp"), "config", "core.autocrlf", "false"], check=True)
            if expected_commit:
                subprocess.run(["git", "-C", str(root / "ps3recomp"), "checkout", expected_commit], check=True)

    staged = []
    if args.eboot_elf or args.libsre_prx or args.libspurs_jq_prx:
        try:
            staged = stage_inputs(root, args.eboot_elf, args.libsre_prx, args.libspurs_jq_prx, dry_run=args.dry_run)
        except FileNotFoundError as exc:
            print(f"ERROR: {exc}", file=sys.stderr)
            return 2

    report = {
        "root": str(root),
        "title": manifest.get("title", {}),
        "staged": staged,
        "tools": check_tools(),
        "ps3recomp": check_ps3recomp(root, manifest),
        "inputs": check_inputs(root, manifest),
    }
    if args.verify_spu:
        report["spu"] = verify_spu_artifacts(root, manifest)

    tools_ok = all(t["ok"] for t in report["tools"])
    inputs_ok = all(i["ok"] for i in report["inputs"])
    ps3_ok = report["ps3recomp"]["dir_exists"] and report["ps3recomp"]["commit_ok"]
    spu_ok = report.get("spu", {"ok": True})["ok"]
    overall_ok = tools_ok and inputs_ok and ps3_ok and spu_ok
    report["ok"] = overall_ok

    cmds = build_pipeline_commands(root, args.jobs, args.apply_patches)
    report["pipeline"] = [{"step": s, "cmd": c} for s, c in cmds]

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        t = report["title"]
        print(f"Armored Core V Setup Check ({t.get('title_id')} v{t.get('version')})")
        print(f"Root: {root}")
        print("\n[Toolchain]")
        for item in report["tools"]:
            mark = "OK" if item["ok"] else "MISSING"
            print(f"  [{mark:7s}] {item['tool']:8s} {item['path']}")
        p = report["ps3recomp"]
        print("\n[ps3recomp]")
        print(f"  [{'OK' if ps3_ok else 'FAIL':7s}] commit={p['head_commit'][:12] or 'none'} "
              f"(expected {p['expected_commit'][:12]}) patches={p['patch_count']} dirty={p['dirty']}")
        if p["error"]:
            print(f"            error: {p['error']}")
        print("\n[Inputs]")
        for item in report["inputs"]:
            mark = "OK" if item["ok"] else ("OPT" if item["optional"] else "FAIL")
            print(f"  [{mark:7s}] {item['name']:16s} {item['detail']} ({item['path']})")
        if "spu" in report:
            sp = report["spu"]
            img_ok = sum(1 for x in sp["images"] if x["ok"])
            job_ok = sum(1 for x in sp["jobs"] if x["ok"])
            ov_ok = sum(1 for x in sp["overlays"] if x["ok"])
            jc_ok = sum(1 for x in sp.get("jc_jobs", []) if x["ok"])
            print("\n[SPU Manifest]")
            print(f"  [{'OK' if sp['ok'] else 'FAIL':7s}] images={img_ok}/{len(sp['images'])} "
                  f"jobs={job_ok}/{len(sp['jobs'])} overlays={ov_ok}/{len(sp['overlays'])} "
                  f"jc_jobs={jc_ok}/{len(sp.get('jc_jobs', []))}")
            for grp in ("images", "jobs", "overlays", "jc_jobs"):
                for item in sp.get(grp, []):
                    if not item["ok"]:
                        print(f"            FAIL {grp[:-1]} {item['name']}: {item['detail']}")
        if args.dry_run or args.run:
            print("\n[Pipeline]")
            for step_name, cmd in cmds:
                print(f"  # {step_name}: {shlex.join(cmd)}")
        print(f"\nOverall status: {'READY' if overall_ok else 'INCOMPLETE'}")

    if args.dry_run:
        return 0 if overall_ok else 1

    if args.run:
        if not overall_ok:
            print("ERROR: prerequisites incomplete; fix FAIL items above before --run.", file=sys.stderr)
            return 1
        for step_name, cmd in cmds:
            print(f"\n==> Running {step_name}...", flush=True)
            subprocess.run(cmd, cwd=str(root), check=True)
        return 0

    return 0 if overall_ok else 1


if __name__ == "__main__":
    sys.exit(main())
