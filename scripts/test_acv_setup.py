#!/usr/bin/env python3
"""Unit tests for scripts/spu_table.json and scripts/acv_setup.py."""
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import acv_setup  # noqa: E402


class TestSpuTableManifest(unittest.TestCase):
    def setUp(self):
        self.manifest = acv_setup.load_manifest(ROOT / "scripts" / "spu_table.json")

    def test_schema_counts_and_formats(self):
        self.assertEqual(self.manifest["title"]["title_id"], "BLUS30516")
        self.assertEqual(self.manifest["title"]["version"], "01.03")
        self.assertEqual(len(self.manifest["images"]), 24)
        self.assertIn("jq_pm", self.manifest["jobs"])
        self.assertEqual(len(self.manifest["overlays"]), 35)
        self.assertGreaterEqual(len(self.manifest.get("jc_jobs", [])), 1)

        hex64 = re.compile(r"^0x[0-9A-F]{16}$")
        sha_rx = re.compile(r"^[0-9a-f]{64}$")
        for name, spec in self.manifest["images"].items():
            self.assertRegex(spec["fnv"], hex64, msg=name)
            self.assertRegex(spec["sha256"], sha_rx, msg=name)
            self.assertGreater(spec["file_size"], 0)
            self.assertGreater(spec["img_size"], 0)

        for ov in self.manifest["overlays"]:
            self.assertRegex(ov["fnv"], hex64, msg=ov["name"])
            self.assertRegex(ov["sha256"], sha_rx, msg=ov["name"])
            self.assertGreater(ov["size"], 0)
            self.assertTrue(ov["lsas"])
            if ov["name"].startswith("jq_"):
                slot_b = f"0x{(0x3F000 - ov['size']) & ~0x7F:05X}"
                self.assertEqual(ov["lsas"], ["0x07C00", slot_b], msg=ov["name"])

        # Zero raw game bytes in manifest (no embedded byte signatures).
        for name, job in self.manifest["jobs"].items():
            self.assertNotIn("sig16", job, msg=f"{name} must not embed raw game bytes")

    def test_hooks_match_relift_and_build_scripts(self):
        relift = (ROOT / "scripts" / "relift_fmod_master.sh").read_text(encoding="utf-8")
        spu0 = self.manifest["images"]["spu_0000_at_01A06C00"]
        for hook in spu0["native_hooks"]:
            self.assertIn(hook, relift)
        spu1 = self.manifest["images"]["spu_0001_at_01A20380"]
        for sw in spu1["bi_switch"]:
            self.assertIn(sw, relift)
        for hook in spu1["native_hooks"]:
            self.assertIn(hook, relift)
        for blk in spu1["native_blocks"]:
            self.assertIn(blk, relift)

        jobs_py = (ROOT / "scripts" / "build_spu_jobs.py").read_text(encoding="utf-8")
        for ov in self.manifest["overlays"]:
            self.assertIn(ov["name"], jobs_py)
            self.assertIn(ov["ea"], jobs_py)
        for jb in self.manifest.get("jc_jobs", []):
            self.assertIn(jb["name"], jobs_py)
            self.assertIn(jb["ea"], jobs_py)


class TestAcvSetupHelpers(unittest.TestCase):
    def test_fnv64_deterministic(self):
        self.assertEqual(acv_setup.spu_fnv64(b""), 1469598103934665603)
        self.assertNotEqual(acv_setup.spu_fnv64(b"ACV"), acv_setup.spu_fnv64(b"acv"))

    def test_spu_img_size_non_elf_and_synthetic_elf(self):
        self.assertEqual(acv_setup.spu_img_size(b"not-an-elf"), 10)
        # Minimal 32-bit big-endian ELF header with 1 PT_LOAD (off=0x100, filesz=0x200) and 0 sections
        hdr = bytearray(0x400)
        hdr[0:4] = b"\x7fELF"
        struct.pack_into(">I", hdr, 0x1C, 0x34)   # e_phoff
        struct.pack_into(">I", hdr, 0x20, 0x0)    # e_shoff
        struct.pack_into(">HH", hdr, 0x2A, 0x20, 1)  # e_phentsize, e_phnum
        struct.pack_into(">HH", hdr, 0x2E, 0x28, 0)  # e_shentsize, e_shnum
        # Program header at 0x34: p_offset (+4) = 0x100, p_filesz (+16) = 0x200 -> end 0x300
        struct.pack_into(">I", hdr, 0x34 + 0x04, 0x100)
        struct.pack_into(">I", hdr, 0x34 + 0x10, 0x200)
        self.assertEqual(acv_setup.spu_img_size(bytes(hdr)), 0x300)

    def test_check_missing_and_mismatched_inputs(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "scripts").mkdir()
            (root / "patches").mkdir()
            manifest = acv_setup.load_manifest(ROOT / "scripts" / "spu_table.json")
            # Missing required inputs must fail cleanly
            res = acv_setup.check_inputs(root, manifest)
            by_name = {r["name"]: r for r in res}
            self.assertFalse(by_name["eboot_elf"]["ok"])
            self.assertFalse(by_name["libsre_prx"]["ok"])
            self.assertTrue(by_name["eboot_bin"]["ok"])  # optional

            # Bad file content must report size/sha256 mismatch
            eb = root / "work" / "game" / "EBOOT.elf"
            eb.parent.mkdir(parents=True, exist_ok=True)
            eb.write_bytes(b"corrupt")
            res2 = acv_setup.check_inputs(root, manifest)
            by_name2 = {r["name"]: r for r in res2}
            self.assertFalse(by_name2["eboot_elf"]["ok"])
            self.assertIn("size mismatch", by_name2["eboot_elf"]["detail"])

    def test_cli_dry_run_json_on_temp_root(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "patches").mkdir()
            r = subprocess.run(
                [sys.executable, "-B", str(ROOT / "scripts" / "acv_setup.py"),
                 "--root", str(root),
                 "--table", str(ROOT / "scripts" / "spu_table.json"),
                 "--dry-run", "--json"],
                capture_output=True, text=True,
            )
            self.assertEqual(r.returncode, 1)
            data = json.loads(r.stdout)
            self.assertFalse(data["ok"])
            self.assertEqual(data["title"]["title_id"], "BLUS30516")
            self.assertTrue(any(p["step"] == "rebuild" for p in data["pipeline"]))

    def test_run_blocked_when_verify_spu_fails(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "patches").mkdir()
            r = subprocess.run(
                [sys.executable, "-B", str(ROOT / "scripts" / "acv_setup.py"),
                 "--root", str(root),
                 "--table", str(ROOT / "scripts" / "spu_table.json"),
                 "--verify-spu", "--run"],
                capture_output=True, text=True,
            )
            self.assertEqual(r.returncode, 1)
            self.assertIn("prerequisites incomplete", r.stderr)

    def test_build_spu_jobs_rejects_bad_overlays_before_output(self):
        cases = [
            # Misaligned entry_off
            {"name": "fmod_bad_entry", "ea": "0x00010000", "size": 256, "lsas": ["0x14800"], "entry_off": "0x5"},
            # Out-of-bounds extra_off
            {"name": "fmod_bad_extra", "ea": "0x00010000", "size": 256, "lsas": ["0x14800"], "extra_offs": ["0x100"]},
            # Out-of-bounds native hook
            {"name": "fmod_bad_hook", "ea": "0x00010000", "size": 256, "lsas": ["0x14800"], "native_hooks": {"0x200": "h"}},
            # Misaligned LS address
            {"name": "fmod_bad_lsa", "ea": "0x00010000", "size": 256, "lsas": ["0x14804"]},
            # Non-canonical JobQueue Slot B
            {"name": "jq_bad_slotb", "ea": "0x00010000", "size": 256, "lsas": ["0x07C00", "0x30000"]},
        ]
        for bad_ov in cases:
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                jobs = root / "jobs"
                lifted = root / "lifted"
                jobs.mkdir()
                lifted.mkdir()
                eboot = root / "EBOOT.elf"
                eboot.write_bytes(b"\x00" * 4096)
                (jobs / "jobs.json").write_text(json.dumps({
                    "_jq_overlays": [
                        {"name": "fmod_ok", "ea": "0x00010000", "size": 256, "lsas": ["0x14800"]},
                        bad_ov,
                    ],
                    "_jc_jobs": [],
                }), encoding="utf-8")
                r = subprocess.run(
                    [sys.executable, "-B", str(ROOT / "scripts" / "build_spu_jobs.py"),
                     "--jobs", str(jobs), "--lifted", str(lifted), "--eboot", str(eboot)],
                    capture_output=True, text=True,
                )
                self.assertNotEqual(r.returncode, 0, msg=bad_ov["name"])
                self.assertIn("ERROR:", r.stderr, msg=bad_ov["name"])
                # Must fail before generating any lifted directory or registration file
                self.assertEqual(list(lifted.iterdir()), [], msg=bad_ov["name"])

    def test_apply_patches_python_rejects_dirty_checkout(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "patches").mkdir()
            (root / "patches" / "0001-dummy.patch").write_text("", encoding="utf-8")
            ps3 = root / "ps3recomp"
            ps3.mkdir()
            subprocess.run(["git", "-C", str(ps3), "init", "-q"], check=True)
            (ps3 / "dirty.txt").write_text("x", encoding="utf-8")
            with self.assertRaises(RuntimeError):
                acv_setup.apply_patches_python(root, "")


if __name__ == "__main__":
    unittest.main()
