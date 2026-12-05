#!/usr/bin/env python3
"""Synthetic vectors verified against RPCS3's compiled rap_to_rif reference.
Run: python3 -B scripts/test_rap2rifkey.py (pure Python, zero external deps).
"""
import os
import tempfile
from pathlib import Path
import subprocess
import sys
import unittest
from rap2rifkey import rap_to_rif

VECTORS = [('00000000000000000000000000000000', 'a0b21c84d2ef63699e75c34eed055380'), ('ffffffffffffffffffffffffffffffff', '680415c81c0459e2ee941857315550d7'), ('000102030405060708090a0b0c0d0e0f', '56b28b74268d9326cf9b3a522e7215b4')]


class RapTests(unittest.TestCase):
    def test_reference_vectors(self):
        for raw, expected in VECTORS:
            self.assertEqual(rap_to_rif(bytes.fromhex(raw)).hex(), expected)

    def test_invalid_lengths(self):
        for size in [0, 15, 17]:
            with self.assertRaises(ValueError):
                rap_to_rif(bytes(size))

    def test_cli_sidecar(self):
        with tempfile.TemporaryDirectory() as directory:
            src, dst = Path(directory)/'input.rap', Path(directory)/'output.rifkey'
            src.write_bytes(bytes.fromhex(VECTORS[0][0]))
            cmd = [sys.executable, '-B', str(Path(__file__).with_name('rap2rifkey.py')), str(src)]
            preview = subprocess.check_output(cmd, text=True)
            self.assertEqual(preview.split()[0], VECTORS[0][1][:4])
            subprocess.run(cmd + ['--out', str(dst)], check=True)
            self.assertEqual(dst.read_bytes().hex(), VECTORS[0][1])
            if os.name != 'nt':
                self.assertEqual(dst.stat().st_mode & 0o777, 0o600)
            result = subprocess.run(cmd + ['--out', str(dst)], capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(dst.read_bytes().hex(), VECTORS[0][1])
            self.assertEqual(src.read_bytes().hex(), VECTORS[0][0])


if __name__ == '__main__':
    unittest.main()
