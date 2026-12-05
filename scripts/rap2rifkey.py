#!/usr/bin/env python3
"""Derive an EDAT RIF key from the player's 16-byte RAP (read-only input).

Pure Python 3 (zero external dependencies; works identically on Linux, Steam Deck,
and stock Windows). Default output is only a four-hex-digit preview. --hex emits
the complete key for PS3_RIF_KEY; --out writes 16 raw bytes to a NEW .rifkey file
with mode 0600. See docs/06-rap-rif-key.md.

Reference: RPCS3 Crypto/key_vault.cpp rap_to_rif and key_vault.h RAP constants,
revision b94078bed10ccdb86c5e4b9f73bff8f479089fa4. The initial CBC decrypt with
zero IV of one block is equivalent to ECB; subsequent rounds use byte arithmetic.
"""
import argparse
import os
from pathlib import Path

# Public format constants, never the player's RAP or derived key.
RAP_KEY = bytes.fromhex('869f7745c13fd890ccf29188e3cc3edf')
PBOX = bytes.fromhex('0c030604010b0f08020700050a0e0d09')
E1 = bytes.fromhex('a93e1fd67c55a329b75fdda62a95c7a5')
E2 = bytes.fromhex('67d45da3296d006a4e7c537bf5538c74')

# Standard FIPS-197 AES-128 S-box / inverse S-box / round constants.
_SBOX = bytes((
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
))
_INV_SBOX = bytes(_SBOX.index(i) for i in range(256))
_RCON = (0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36)


def _gmul(a: int, b: int) -> int:
    p = 0
    for _ in range(8):
        if b & 1:
            p ^= a
        hi = a & 0x80
        a = (a << 1) & 0xff
        if hi:
            a ^= 0x1b
        b >>= 1
    return p


def _aes128_decrypt_block(block: bytes, key16: bytes) -> bytearray:
    rk = bytearray(key16)
    for r in range(10):
        t = (_SBOX[rk[-3]] ^ _RCON[r], _SBOX[rk[-2]], _SBOX[rk[-1]], _SBOX[rk[-4]])
        for i in range(4):
            rk.append(rk[-16] ^ t[i])
        for _ in range(3):
            for i in range(4):
                rk.append(rk[-16] ^ rk[-4])

    s = bytearray(b ^ rk[160 + i] for i, b in enumerate(block))
    for rnd in range(9, -1, -1):
        # InvShiftRows
        s[1], s[5], s[9], s[13] = s[13], s[1], s[5], s[9]
        s[2], s[6], s[10], s[14] = s[10], s[14], s[2], s[6]
        s[3], s[7], s[11], s[15] = s[7], s[11], s[15], s[3]
        # InvSubBytes + AddRoundKey
        base = rnd * 16
        for i in range(16):
            s[i] = _INV_SBOX[s[i]] ^ rk[base + i]
        # InvMixColumns (all rounds except final round 0)
        if rnd > 0:
            for c in (0, 4, 8, 12):
                a0, a1, a2, a3 = s[c], s[c + 1], s[c + 2], s[c + 3]
                s[c]     = _gmul(a0, 14) ^ _gmul(a1, 11) ^ _gmul(a2, 13) ^ _gmul(a3, 9)
                s[c + 1] = _gmul(a0, 9)  ^ _gmul(a1, 14) ^ _gmul(a2, 11) ^ _gmul(a3, 13)
                s[c + 2] = _gmul(a0, 13) ^ _gmul(a1, 9)  ^ _gmul(a2, 14) ^ _gmul(a3, 11)
                s[c + 3] = _gmul(a0, 11) ^ _gmul(a1, 13) ^ _gmul(a2, 9)  ^ _gmul(a3, 14)
    return s


def rap_to_rif(rap):
    if len(rap) != 16:
        raise ValueError('RAP must contain exactly 16 bytes')
    key = _aes128_decrypt_block(bytes(rap), RAP_KEY)
    for _ in range(5):
        for p in PBOX:
            key[p] ^= E1[p]
        for i in range(15, 0, -1):
            key[PBOX[i]] ^= key[PBOX[i - 1]]
        borrow = 0
        for p in PBOX:
            value = (key[p] - borrow) & 0xff
            # A borrow from a zero byte must survive the wrap to 0xff.
            if not (borrow == 1 and value == 0xff):
                borrow = int(value < E2[p])
            key[p] = (value - E2[p]) & 0xff
    return bytes(key)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rap', type=Path)
    group = ap.add_mutually_exclusive_group()
    group.add_argument('--hex', action='store_true', help='print full key for PS3_RIF_KEY')
    group.add_argument('--out', type=Path, help='create a raw 16-byte sidecar (no overwrite)')
    a = ap.parse_args()
    try:
        # Limit the read so malformed files cannot cause large allocations.
        with a.rap.open('rb') as source:
            key = rap_to_rif(source.read(17))
        if a.out:
            fd = os.open(a.out, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
            with os.fdopen(fd, 'wb') as output:
                output.write(key)
        elif a.hex:
            print(key.hex())
        else:
            print(key.hex()[:4] + ' (preview; full key hidden)')
    except (OSError, ValueError) as exc:
        ap.exit(1, f'rap2rifkey: {exc}\n')


if __name__ == '__main__':
    main()
