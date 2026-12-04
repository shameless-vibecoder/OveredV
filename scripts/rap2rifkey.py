#!/usr/bin/env python3
"""Derive an EDAT RIF key from the player's 16-byte RAP (read-only input).

Requires Python 3 and the OpenSSL command-line tool. Default output is only a
four-hex-digit preview. --hex emits the complete key for PS3_RIF_KEY; --out writes
16 raw bytes to a NEW .rifkey file with mode 0600. See docs/06-rap-rif-key.md.

Reference: RPCS3 Crypto/key_vault.cpp rap_to_rif and key_vault.h RAP constants,
revision b94078bed10ccdb86c5e4b9f73bff8f479089fa4. The initial CBC decrypt with
zero IV of one block is equivalent to ECB; subsequent rounds use byte arithmetic.
"""
import argparse
import os
from pathlib import Path
import subprocess

# Public format constants, never the player's RAP or derived key.
RAP_KEY = '869f7745c13fd890ccf29188e3cc3edf'
PBOX = bytes.fromhex('0c030604010b0f08020700050a0e0d09')
E1 = bytes.fromhex('a93e1fd67c55a329b75fdda62a95c7a5')
E2 = bytes.fromhex('67d45da3296d006a4e7c537bf5538c74')


def rap_to_rif(rap):
    if len(rap) != 16:
        raise ValueError('RAP must contain exactly 16 bytes')
    try:
        result = subprocess.run(['openssl', 'enc', '-aes-128-ecb', '-d', '-nopad',
                                 '-nosalt', '-K', RAP_KEY], input=rap,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=True)
    except FileNotFoundError as exc:
        raise ValueError('OpenSSL executable not found') from exc
    except subprocess.CalledProcessError as exc:
        raise ValueError('OpenSSL AES decryption failed') from exc
    if len(result.stdout) != 16:
        raise ValueError('OpenSSL returned an invalid AES block')
    key = bytearray(result.stdout)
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
