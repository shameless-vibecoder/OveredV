#!/usr/bin/env python3
"""Unit tests for scripts/overedv_builder.py (PARAM.SFO parsing, wrong-region
detection, env file quoting, constructor stripping, and scan edge cases)."""
import hashlib
import json
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import overedv_builder as ob  # noqa: E402


def make_param_sfo(fields: dict[str, str]) -> bytes:
    keys_buf = bytearray()
    vals_buf = bytearray()
    entries = []
    for k, v in fields.items():
        k_off = len(keys_buf)
        keys_buf.extend(k.encode("utf-8") + b"\x00")
        v_off = len(vals_buf)
        vb = v.encode("utf-8") + b"\x00"
        vals_buf.extend(vb)
        entries.append((k_off, 0x0204, len(vb), len(vb), v_off))
    key_off = 20 + len(entries) * 16
    data_off = key_off + len(keys_buf)
    hdr = struct.pack("<4sIIII", b"\x00PSF", 0x00000101, key_off, data_off, len(entries))
    tbl = b"".join(struct.pack("<HHIII", *e) for e in entries)
    return hdr + tbl + bytes(keys_buf) + bytes(vals_buf)


class TestOveredvBuilder(unittest.TestCase):
    def test_param_sfo_and_region_validation(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            us = root / "us" / "PS3_GAME"
            us.mkdir(parents=True)
            (us / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLUS30516",
                "TITLE": "ARMORED CORE V",
            }))
            ok, tid, msg = ob.validate_disc_dir(root / "us")
            self.assertTrue(ok)
            self.assertEqual(tid, "BLUS30516")
            self.assertIn("ARMORED CORE V", msg)
            # Also accepts passing PS3_GAME directly
            ok2, tid2, _ = ob.validate_disc_dir(us)
            self.assertTrue(ok2)
            self.assertEqual(tid2, "BLUS30516")

            eu = root / "eu" / "PS3_GAME"
            eu.mkdir(parents=True)
            (eu / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLES01440",
                "TITLE": "ARMORED CORE V",
            }))
            ok_eu, tid_eu, msg_eu = ob.validate_disc_dir(root / "eu")
            self.assertFalse(ok_eu)
            self.assertEqual(tid_eu, "BLES01440")
            self.assertIn("Europe", msg_eu)

    def test_env_file_roundtrip_with_spaces_and_quotes(self):
        with tempfile.TemporaryDirectory() as td:
            env_p = Path(td) / "gamedata" / "acv_paths.env"
            src = {
                "PS3_VFS_ROOT": "/tmp/Player's Games/Armored Core V",
                "ACV_EBOOT": "/tmp/work/EBOOT.elf",
            }
            ob.write_env_file(env_p, src)
            parsed = ob.parse_env_file(env_p)
            self.assertEqual(parsed, src)

    def test_firmware_hash_mismatch_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            fw = root / "fw"
            fw.mkdir()
            # Valid ELF magic but wrong content/size -> must be rejected by hash verification
            (fw / "libsre.prx").write_bytes(b"\x7fELF" + b"\x00" * 64)
            (fw / "libspurs_jq.prx").write_bytes(b"\x7fELF" + b"\x00" * 64)
            info = ob.scan_environment(root / "data", ROOT, firmware_dir=str(fw))
            self.assertFalse(info["firmware"]["ok"])
            self.assertIn("mismatch", info["firmware"]["message"].lower())

    def test_data_dir_lock_prevents_concurrent_builders(self):
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            with ob.DataDirLock(d):
                with self.assertRaises(RuntimeError):
                    with ob.DataDirLock(d):
                        pass

    def test_download_and_extract_tool_integrity_and_zipslip(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            z_ok = root / "tool.zip"
            with zipfile.ZipFile(z_ok, "w", compression=zipfile.ZIP_DEFLATED) as zf:
                zf.writestr("bin/clang.exe", b"fake-clang")
                zf.writestr("lib/clang/22/include/stdint.h", b"/* h */")
            ok_bytes = z_ok.read_bytes()
            ok_sha = hashlib.sha256(ok_bytes).hexdigest()
            em = ob.Emitter(json_mode=False)

            dst = root / "out" / "llvm"
            ob.download_and_extract_tool(
                {"url": z_ok.as_uri(), "size": len(ok_bytes), "sha256": ok_sha},
                dst,
                em,
                label_prefix="Test LLVM",
            )
            self.assertEqual((dst / "bin" / "clang.exe").read_bytes(), b"fake-clang")
            self.assertEqual((dst / ".toolchain.stamp").read_text(encoding="utf-8").strip(), ok_sha)

            # Wrong SHA-256 must be rejected before extraction
            with self.assertRaises(RuntimeError):
                ob.download_and_extract_tool(
                    {"url": z_ok.as_uri(), "size": len(ok_bytes), "sha256": "0" * 64},
                    root / "out" / "bad_sha",
                    em,
                )

            # Zip-slip traversal entry must be rejected
            z_bad = root / "evil.zip"
            with zipfile.ZipFile(z_bad, "w") as zf:
                zf.writestr("../escape.txt", b"nope")
            bad_bytes = z_bad.read_bytes()
            with self.assertRaises(RuntimeError):
                ob.download_and_extract_tool(
                    {"url": z_bad.as_uri(), "size": len(bad_bytes), "sha256": hashlib.sha256(bad_bytes).hexdigest()},
                    root / "out" / "evil",
                    em,
                )

    def test_strip_constructor(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "in.c"
            dst = Path(td) / "out.c"
            src.write_text(
                "void acv_spu_register_all(void) {}\n"
                "__attribute__((constructor)) static void auto_reg(void) { acv_spu_register_all(); }\n",
                encoding="utf-8",
            )
            ob._strip_constructor(src, dst)
            text = dst.read_text(encoding="utf-8")
            self.assertNotIn("constructor", text.split("/*")[0])
            self.assertIn("void acv_spu_register_all", text)

    def test_scan_reports_wrong_region_and_missing_inputs(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            eu = root / "eu_disc" / "PS3_GAME"
            eu.mkdir(parents=True)
            (eu / "PARAM.SFO").write_bytes(make_param_sfo({
                "TITLE_ID": "BLES01440",
                "TITLE": "ARMORED CORE V",
            }))
            info = ob.scan_environment(root / "data", ROOT, vfs_root=str(root / "eu_disc"))
            self.assertFalse(info["disc"]["ok"])
            self.assertIn("BLES01440", info["disc"]["message"])
            self.assertFalse(info["can_build"])

    def test_pack_llvm_rejects_escaping_symlinks(self):
        import io
        import tarfile
        import pack_llvm

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            for label, target in (("abs", "/etc/hostname"), ("rel", "../../../etc/passwd")):
                tar_p = root / f"bad_{label}.tar.xz"
                with tarfile.open(tar_p, "w:xz") as tf:
                    ti = tarfile.TarInfo("llvm-22.1.8/bin/clang")
                    ti.type = tarfile.SYMTYPE
                    ti.linkname = target
                    tf.addfile(ti)
                stage = root / f"stage_{label}"
                stage.mkdir()
                with self.assertRaises(RuntimeError):
                    pack_llvm.extract_linux(tar_p, 22, stage, [])


if __name__ == "__main__":
    unittest.main()
