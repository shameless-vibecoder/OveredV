#!/usr/bin/env bash
# Optional checkout path permits testing without touching the active runtime.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
checkout="${1:-$root/ps3recomp}"
if (( $# > 1 )); then
    echo "usage: $0 [ps3recomp-checkout]" >&2
    exit 2
fi
if [[ -n "$(git -C "$checkout" status --porcelain)" ]]; then
    echo "Refusing to change a dirty runtime checkout: $checkout" >&2
    exit 1
fi
export LC_ALL=C
shopt -s nullglob
patches=("$root"/patches/*.patch)
if (( ${#patches[@]} == 0 )); then
    echo 'No patches found' >&2
    exit 1
fi
git -C "$checkout" config core.autocrlf false
git -C "$checkout" checkout 9ff4bd239f6c22ec03efc3fc0de52993ded21fbc
for patch in "${patches[@]}"; do
    echo "Applying ${patch##*/}"
    git -C "$checkout" apply --check "$patch"
    git -C "$checkout" apply "$patch"
done
