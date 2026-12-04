#!/usr/bin/env bash
# See docs/05-helper-scripts.md. --dry-run never creates or changes files.
set -euo pipefail
cd "$(dirname "$0")/.."
exec python3 -B scripts/rebuild.py "$@"
