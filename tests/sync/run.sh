#!/usr/bin/env bash
# Two-client local integration test. Run tests/sync/prepare.sh first.
# Isolated session bus + throwaway GNOME keyring; temp XDG dirs; no network
# beyond the in-process Miniflare backend.
set -euo pipefail
sync_test_root=$(cd "$(dirname "$0")/../.." && pwd)
sync_test_tmp=$(mktemp -d)
trap 'rm -rf "$sync_test_tmp"' EXIT
export XDG_CONFIG_HOME="$sync_test_tmp/config"
export XDG_DATA_HOME="$sync_test_tmp/data"
export XDG_RUNTIME_DIR="$sync_test_tmp/runtime"
mkdir -p "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_RUNTIME_DIR"
chmod 700 "$XDG_RUNTIME_DIR"
export GNOME_KEYRING_CONTROL="$XDG_RUNTIME_DIR/keyring"
mkdir -p "$GNOME_KEYRING_CONTROL"
chmod 700 "$GNOME_KEYRING_CONTROL"
export SURF_SYNC_TEST_ROOT="$sync_test_root"
dbus-run-session -- bash -eu -c '
  printf "%s" "ephemeral-integration-keyring-password" | gnome-keyring-daemon --unlock --components=secrets --control-directory="$GNOME_KEYRING_CONTROL" >/dev/null
  node "$SURF_SYNC_TEST_ROOT/tests/sync/two_client.mjs"
'
