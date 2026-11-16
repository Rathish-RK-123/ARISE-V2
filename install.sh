#!/usr/bin/env bash
set -euo pipefail

# Compatibility entry point.  Keep every source installation on the canonical
# CMake-based deployment path so the daemon, all workload plugins, assets, and
# delegated systemd units stay in sync.
ROOT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
exec "$ROOT_DIR/scripts/install.sh" "$@"
