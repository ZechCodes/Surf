#!/usr/bin/env bash
set -euo pipefail
auth_test_root=$(cd "$(dirname "$0")/../../.." && pwd)
auth_test_tmp=$(mktemp -d)
trap 'rm -rf "$auth_test_tmp"' EXIT
export XDG_CONFIG_HOME="$auth_test_tmp/config"
export XDG_DATA_HOME="$auth_test_tmp/data"
export XDG_RUNTIME_DIR="$auth_test_tmp/runtime"
mkdir -p "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_RUNTIME_DIR"
chmod 700 "$XDG_RUNTIME_DIR"
export GNOME_KEYRING_CONTROL="$XDG_RUNTIME_DIR/keyring"
mkdir -p "$GNOME_KEYRING_CONTROL"
chmod 700 "$GNOME_KEYRING_CONTROL"
export SURF_AUTH_TEST_ROOT="$auth_test_root"
dbus-run-session -- bash -eu -c '
  printf "%s" "ephemeral-integration-keyring-password" | gnome-keyring-daemon --unlock --components=secrets --control-directory="$GNOME_KEYRING_CONTROL" >/dev/null
  node "$SURF_AUTH_TEST_ROOT/native/auth/tests/backend_integration.mjs"
'
