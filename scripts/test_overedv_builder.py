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

    def test_ps3_iso_joliet_multi_extent_and_encrypted_rejection(self):
        import ps3_iso

        def _dir_rec(name_bytes: bytes, lba: int, length: int, flags: int) -> bytes:
            rec_len = 33 + len(name_bytes) + (0 if (len(name_bytes) % 2 == 1) else 1)
            rec = bytearray(rec_len)
            rec[0] = rec_len
            struct.pack_into("<I", rec, 2, lba)
            struct.pack_into(">I", rec, 6, lba)
            struct.pack_into("<I", rec, 10, length)
            struct.pack_into(">I", rec, 14, length)
            rec[25] = flags
            rec[32] = len(name_bytes)
            rec[33:33 + len(name_bytes)] = name_bytes
            return bytes(rec)

        def _build_joliet_iso(sfo_bytes: bytes, eboot_bytes: bytes, movie_parts: list[bytes]) -> bytes:
            # Sectors:
            # 0..15: blank
            # 16: PVD, 17: Joliet SVD, 18: Terminator
            # 19: root dir, 20: PS3_GAME dir, 21: USRDIR dir
            # 22: PARAM.SFO, 23: EBOOT.BIN, 24..: movie extents
            sectors: dict[int, bytes] = {}
            def pad_sec(b: bytes) -> bytes:
                rem = len(b) % 2048
                return b if rem == 0 else b + b"\x00" * (2048 - rem)

            def jname(s: str) -> bytes:
                return s.encode("utf-16-be")

            sfo_lba = 22
            sectors[sfo_lba] = pad_sec(sfo_bytes)
            eb_lba = sfo_lba + max(1, len(sectors[sfo_lba]) // 2048)
            sectors[eb_lba] = pad_sec(eboot_bytes)
            cur_lba = eb_lba + max(1, len(sectors[eb_lba]) // 2048)

            mv_recs = []
            for idx, part in enumerate(movie_parts):
                p_lba = cur_lba
                sectors[p_lba] = pad_sec(part)
                cur_lba += max(1, len(sectors[p_lba]) // 2048)
                fl = 0x80 if idx < len(movie_parts) - 1 else 0x00
                mv_recs.append(_dir_rec(jname("acv_opening.pam;1"), p_lba, len(part), fl))

            usrdir_data = (
                _dir_rec(b"\x00", 21, 2048, 0x02)
                + _dir_rec(b"\x01", 20, 2048, 0x02)
                + _dir_rec(jname("EBOOT.BIN;1"), eb_lba, len(eboot_bytes), 0x00)
                + b"".join(mv_recs)
            )
            sectors[21] = pad_sec(usrdir_data)

            ps3_game_data = (
                _dir_rec(b"\x00", 20, 2048, 0x02)
                + _dir_rec(b"\x01", 19, 2048, 0x02)
                + _dir_rec(jname("PARAM.SFO;1"), sfo_lba, len(sfo_bytes), 0x00)
                + _dir_rec(jname("USRDIR"), 21, len(sectors[21]), 0x02)
            )
            sectors[20] = pad_sec(ps3_game_data)

            root_data = (
                _dir_rec(b"\x00", 19, 2048, 0x02)
                + _dir_rec(b"\x01", 19, 2048, 0x02)
                + _dir_rec(jname("PS3_GAME"), 20, len(sectors[20]), 0x02)
            )
            sectors[19] = pad_sec(root_data)

            def make_vd(vtype: int, esc: bytes = b"") -> bytes:
                vd = bytearray(2048)
                vd[0] = vtype
                vd[1:6] = b"CD001"
                vd[6] = 1
                if esc:
                    vd[88:88 + len(esc)] = esc
                struct.pack_into("<H", vd, 128, 2048)
                struct.pack_into(">H", vd, 130, 2048)
                rrec = _dir_rec(b"\x00", 19, len(sectors[19]), 0x02)
                vd[156:156 + len(rrec)] = rrec
                return bytes(vd)

            sectors[16] = make_vd(1)
            sectors[17] = make_vd(2, b"%/E")
            term = bytearray(2048)
            term[0] = 255
            term[1:6] = b"CD001"
            sectors[18] = bytes(term)

            total_secs = cur_lba + 2
            img = bytearray(total_secs * 2048)
            for lba, blob in sectors.items():
                img[lba * 2048:lba * 2048 + len(blob)] = blob
            return bytes(img)

        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            sfo = make_param_sfo({"TITLE_ID": "BLUS30516", "TITLE": "ARMORED CORE V"})
            eboot = b"SCE\x00" + b"\x11" * 200
            part1 = b"A" * 2048
            part2 = b"B" * 123
            iso_ok = root / "Armored Core V.dec.iso"
            iso_ok.write_bytes(_build_joliet_iso(sfo, eboot, [part1, part2]))

            info = ps3_iso.inspect_ps3_iso(iso_ok)
            self.assertTrue(info["ok"], info)
            self.assertEqual(info["title_id"], "BLUS30516")
            self.assertTrue(info["joliet"])

            out_vfs = root / "extracted"
            ps3_iso.extract_ps3_game_from_iso(iso_ok, out_vfs)
            self.assertEqual((out_vfs / "PS3_GAME" / "PARAM.SFO").read_bytes(), sfo)
            self.assertEqual((out_vfs / "PS3_GAME" / "USRDIR" / "EBOOT.BIN").read_bytes(), eboot)
            self.assertEqual((out_vfs / "PS3_GAME" / "USRDIR" / "acv_opening.pam").read_bytes(), part1 + part2)

            # Second call hits sentinel cache immediately
            calls = []
            ps3_iso.extract_ps3_game_from_iso(iso_ok, out_vfs, progress_cb=lambda d, t, m: calls.append(m))
            self.assertEqual(calls, ["Extracted ISO cache up to date"])

            # Encrypted EBOOT sector must be rejected
            iso_enc = root / "encrypted.iso"
            iso_enc.write_bytes(_build_joliet_iso(sfo, b"\xDE\xAD\xBE\xEF" * 16, [b"x"]))
            enc_info = ps3_iso.inspect_ps3_iso(iso_enc)
            self.assertFalse(enc_info["ok"])
            self.assertTrue(enc_info["encrypted"])

            # Wrong region ISO must be rejected with region ID
            sfo_eu = make_param_sfo({"TITLE_ID": "BLES01440", "TITLE": "ARMORED CORE V"})
            iso_eu = root / "eu.dec.iso"
            iso_eu.write_bytes(_build_joliet_iso(sfo_eu, eboot, [b"x"]))
            eu_info = ps3_iso.inspect_ps3_iso(iso_eu)
            self.assertFalse(eu_info["ok"])
            self.assertIn("BLES01440", eu_info["message"])

            # scan_environment integrates decrypted ISO directly and auto-downloads Update 01.03
            scan = ob.scan_environment(root / "data", ROOT, vfs_root=str(iso_ok))
            self.assertTrue(scan["disc"]["ok"])
            self.assertEqual(scan["disc"]["kind"], "iso")
            self.assertTrue(scan["eboot"]["ok"])
            self.assertIn(scan["eboot"]["status"], ("auto_download", "decrypted", "encrypted"))

    def test_fast_native_aes_matches_fips197(self):
        fn = ob._make_fast_aes128_ecb()
        if fn is not None:
            k = bytes.fromhex("000102030405060708090a0b0c0d0e0f")
            pt = bytes.fromhex("00112233445566778899aabbccddeeff")
            ct = bytes.fromhex("69c4e0d86a7b0430d8cdb78070b4c55a")
            self.assertEqual(fn(k, pt * 4), ct * 4)

    def test_codex_pkg_truncation_and_iso_unterminated_extent_rejected(self):
        import hashlib
        import ps3_iso

        # 1. Truncated debug PKG must be rejected without touching existing destination files
        ps3recomp_dir = ROOT / "ps3recomp"
        if (ps3recomp_dir / "tools" / "pkg_extract.py").is_file():
            with tempfile.TemporaryDirectory() as td:
                root = Path(td)
                # Build a debug PKG declaring 1 item ("USRDIR/bind/patch.bnd") of 32 bytes
                # inside a 160-byte data_size, while actual file ends 16 bytes early.
                name = b"USRDIR/bind/patch.bnd"
                entry = struct.pack(">IIQQII", 0x20, len(name), 0x40, 32, 0, 0)
                plain = entry + name.ljust(0x20, b"\x00") + b"X" * 16
                hdr = bytearray(0xA0)
                hdr[:4] = b"\x7fPKG"
                struct.pack_into(">H", hdr, 4, 0)       # rev=0 -> debug SHA-1 keystream
                struct.pack_into(">I", hdr, 0x14, 1)    # item_count=1
                struct.pack_into(">Q", hdr, 0x20, 0xA0) # data_off
                struct.pack_into(">Q", hdr, 0x28, 0x60) # data_size=96 (declared > actual 80)
                ks = b"".join(hashlib.sha1(b"\x00" * 56 + i.to_bytes(8, "big")).digest()[:16] for i in range(6))
                enc = bytes(a ^ b for a, b in zip(plain, ks))
                pkg = root / "trunc.pkg"
                pkg.write_bytes(bytes(hdr) + enc)

                dst = root / "BLUS30516"
                (dst / "USRDIR").mkdir(parents=True)
                keep = dst / "USRDIR" / "keep.txt"
                keep.write_text("intact", encoding="utf-8")
                em = ob.Emitter(json_mode=False)
                with self.assertRaises(RuntimeError):
                    ob.extract_ps3_pkg_fast(pkg, dst, ps3recomp_dir, em)
                self.assertEqual(keep.read_text(encoding="utf-8"), "intact")

        # 2. Unterminated ISO multi-extent chain must raise ValueError
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            def _dir_rec(name_bytes: bytes, lba: int, length: int, flags: int) -> bytes:
                rec_len = 33 + len(name_bytes) + (0 if (len(name_bytes) % 2 == 1) else 1)
                rec = bytearray(rec_len)
                rec[0] = rec_len
                struct.pack_into("<I", rec, 2, lba)
                struct.pack_into("<I", rec, 10, length)
                rec[25] = flags
                rec[32] = len(name_bytes)
                rec[33:33 + len(name_bytes)] = name_bytes
                return bytes(rec)

            img = bytearray(22 * 2048)
            vd = bytearray(2048)
            vd[0] = 1
            vd[1:6] = b"CD001"
            vd[6] = 1
            struct.pack_into("<H", vd, 128, 2048)
            rrec = _dir_rec(b"\x00", 19, 2048, 0x02)
            vd[156:156 + len(rrec)] = rrec
            img[16 * 2048:17 * 2048] = vd
            # Root dir has one file with continuation bit (0x80) and no final extent
            d = _dir_rec(b"\x00", 19, 2048, 0x02) + _dir_rec(b"CUT.BIN;1", 20, 2048, 0x80)
            img[19 * 2048:19 * 2048 + len(d)] = d
            iso_bad = root / "bad_extent.iso"
            iso_bad.write_bytes(bytes(img))
            with ps3_iso.Ps3IsoReader(iso_bad) as rd:
                with self.assertRaises(ValueError):
                    rd.find_entry("CUT.BIN")


if __name__ == "__main__":
    unittest.main()
