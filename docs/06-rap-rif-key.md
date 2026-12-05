# RAP to RIF key (task E)

`scripts/rap2rifkey.py` reads exactly 16 bytes from the player's RAP and derives the
16-byte RIF key used by EDAT license types 1/2. Pure Python 3 (zero external dependencies;
works identically on Linux, Steam Deck, and stock Windows).
The input file is opened read-only. Default output shows only the first four hex digits:

```sh
python3 -B scripts/rap2rifkey.py '/path/to/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap'
```

To pass the full key directly to the runtime without printing it:

```sh
export PS3_RIF_KEY="$(python3 -B scripts/rap2rifkey.py '/path/to/player.rap' --hex)"
```

Alternatively, `--out /path/to/file.edat.rifkey` creates a **new** file containing 16 raw
bytes, with permissions 0600. The runtime reads `<actual-host-edat-path>.rifkey`, e.g.
`shoul.bin.edat.rifkey`, rather than a sidecar next to the RAP. Existing files are never
overwritten. `PS3_RIF_KEY` takes precedence over sidecars. Keep RAPs, full keys and sidecars
out of Git; use the environment option when the game folder must remain read-only.
These instructions do not modify `run.sh` or enable EDAT handling themselves.

The transform is one AES-128 decrypt followed by five permutation/XOR/subtraction rounds,
including the wrapped-byte borrow case. The public format constants and reference algorithm
are in RPCS3 revision `b94078bed10ccdb86c5e4b9f73bff8f479089fa4`:
[rap_to_rif](https://github.com/RPCS3/rpcs3/blob/b94078bed10ccdb86c5e4b9f73bff8f479089fa4/rpcs3/Crypto/key_vault.cpp),
[constants](https://github.com/RPCS3/rpcs3/blob/b94078bed10ccdb86c5e4b9f73bff8f479089fa4/rpcs3/Crypto/key_vault.h).
Runtime lookup is implemented in `ps3recomp/libs/filesystem/edat.c`, `edat_rif_key`.

## Validation

- `python3 -B scripts/test_rap2rifkey.py`: synthetic reference vectors, invalid lengths,
  preview output, raw sidecar size/content/permissions, no overwrite, and unchanged input.
- 256 synthetic RAP inputs agree with an independently compiled copy of RPCS3's reference
  function, using libcrypto for AES. Only synthetic vectors are committed.
- The player's named RAP at RPCS3's
  `dev_hdd0/home/00000001/exdata/UP0700-BLUS30516_00-ACVDLC0000010000.rap`
  derived a valid 16-byte RIF key (kept strictly in process memory for validation; no real key bytes are committed).
- Compiled the existing runtime `edat.c` alone as a temporary shared library under `/tmp`
  and called `edat_decrypt_file` with `PS3_RIF_KEY` set in that test process. The update's
  `USRDIR/param/shoul.bin.edat` (version 3, license 2, flags 0x3c) decrypted successfully:
  return 0, 134 plaintext bytes. The output lived in a temporary directory and was removed.
  A before/after SHA-256 comparison confirmed the RAP remained unchanged.

The game and RAP inputs were read directly from the player's RPCS3 installation. No game
or firmware files, full keys, or decrypted outputs are included in this repository.
