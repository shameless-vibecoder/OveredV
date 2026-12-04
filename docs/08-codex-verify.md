# Codex verification (2026-11-07)

Read README and docs/02, 03, 04, 05, 07 before implementation. No commits or
SPURS protocol changes; no rebuild script. Existing unrelated edits were preserved.

## LFQueue verification

To avoid game writes under `gamedata/`, copied its contents to
`work/verify-vfs/` and made `work/verify-run.sh` from `run.sh`, changing only
the script directory resolution and HDD/save roots to that copy. All launches
below use this otherwise identical launcher. Logs were searched, not printed whole.

Ran `SPURS_TRACE=1 PAD_FILE=work/pad.txt timeout 180 bash work/verify-run.sh`
(console: `work/verify-trace-console.txt`; log: `work/runs/run-20261107-160119.log`).
Lines 5–8 confirm both lifted firmware modules loaded. Lines 54–56 report
`SDL video init failed: No available video device`, window creation failure,
and RSX backend initialization failure. Line 90 also reports ENOENT opening
`/dev_bdvd/PS3_GAME/USRDIR/bind/dvdbnd5.bhd`.

Searched with `rg -n` for `011EE38B|1656D49F|1D2BCA4B|8A85674D|\.dcx|ListLoad|PAD_FILE|UNRESOLVED`:
no matches in this log. Neither requested `-> libsre` route appeared; neither
LFQueuePushBody/PopBody call appeared; there was no first `.dcx` open. The 180-second timeout ended with exit 124; the log has 235 lines. This
run did not reach the dialog/input stage, so CROSS presses could not advance it.
The runtime pad reader (`libs/input/cellPad.c:1602–1645`) was inspected: it
consumes a mask and optional hold count from PAD_FILE, then clears the file.

Ran `ACV_GDB=1 ACV_GDB_SCRIPT=work/gdb-lfq.gdb PAD_FILE=work/pad.txt
timeout 240 bash work/verify-run.sh` (exit 1). In
`work/runs/run-20261107-160200.log`, lines 10–12 report failure to trace the
inferior, `ptrace: Operation not permitted`, and startup exit 127. Lines 14–16
show the dump script failed on its first taskset read. No LFQueue dump exists
from this attempt; whether 0x40459280 is still zero is **unknown**. The dialogs
were never dismissed, so the requested interrupt 60 seconds afterward was
not possible.

Both DISPLAY=:0 and WAYLAND_DISPLAY=wayland-0 are set, but direct Unix-socket
connection probes to `/tmp/.X11-unix/X0` and `/run/user/1000/wayland-0` each
returned `PermissionError(1, 'Operation not permitted')`. The current sandbox
blocks display access and ptrace; its approval policy disallows escalation.
These attempts do not establish whether LFQueue routing works in a normal
desktop launch. No protocol fixes were attempted.

## Task D

Added logged no-op handlers in `libs/spurs/cellFiber.c`, `libs/network/sceNp.c`,
and `libs/network/sysNet.c` (the actual filename; `sys_net.c` does not exist).
Self returns zero, WaitSignal and free_thread_context return CELL_OK, and the
invitation count handler writes zero using vm_write32 to the guest output.
Saved the pre-edit diff to `work/verify-runtime-before.patch`; generated
`patches/0011-stubs.patch` directly against the three files' pre-edit contents,
so it contains only these new hunks. An independent temporary reconstruction
of HEAD plus the saved baseline plus 0011 matched every modified runtime file
byte for byte.

Ran `python3 ps3recomp/tools/gen_hle_nids.py --out build/ppu_hle_nids.cpp --all`
because the CMake generation rule does not depend on library source changes,
then `ninja -C build` (exit 0). `work/verify-build.log:3–15` shows only the three
runtime C objects, runtime archive, registration object and executable rebuilt.
Lines 5–11 contain two existing unused-variable warnings in sceNp.c.
No lifted game sources were rebuilt.

`build/ppu_hle_nids.cpp:1402–1403,2290,2483` registers all four names with NIDs
0x5D9A7034, 0x6C164B3B, 0xAF505DEF, 0xFDB8F926 respectively. `nm build/ACVRecomp`
confirmed all four linked definitions (`work/verify-stub-symbols.txt:1–4`).

Created detached worktree `/tmp/acv-verify-stubs` at pinned revision
9ff4bd239f6c22ec03efc3fc0de52993ded21fbc. Applied patches 0001–0010 in order,
then ran `git apply --check` on 0011 successfully. Evidence:
`work/verify-patch-check.log:1–13`; removed the temporary worktree afterward.
`git -C ps3recomp diff --check` passed.

Ran `PAD_FILE=work/pad.txt timeout 120 bash work/verify-run.sh` after rebuilding
(console: `work/verify-stubs-console.txt`; log:
`work/runs/run-20261107-160244.log`; timeout exit 124 after 120 seconds,
235 log lines). Lines 33–35 again show display/window/RSX
initialization failure; line 90 again shows the missing disc file. None of
the four NIDs appears as UNRESOLVED, but none of the four new handler log
lines appears either. Thus registration/linking is verified; live invocation
and full-boot absence of these unresolved imports remain unverified.

Appended task D usage and validation notes to docs/05-helper-scripts.md.
