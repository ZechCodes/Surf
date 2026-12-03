#!/usr/bin/env bash
# Extracts the accepted dependencies read-only from their pinned commits into
# the ignored .local/sync-it tree and builds the test binaries. Nothing here
# touches production credentials or deploys anything.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
out="$root/.local/sync-it"
history_commit=c8eb0f0c40d4594bf670eb0864c242425dbc2f2a   # #7 history Store
helper_commit=c0bd192d72753d60ec2a32eadc4cdd81673a917b      # #9 account helper
backend_commit=ef4a22f2708c61a362a701e46eb747b244780c99   # #8 backend
rm -rf "$out/src"
mkdir -p "$out/src/history" "$out/src/auth" "$out/backend" "$out/build"
git -C "$root" archive "$history_commit" native/history/store.h native/history/store.cc | tar -x -C "$out/src/history"
git -C "$root" archive "$helper_commit" native/auth | tar -x -C "$out/src/auth"
if [ ! -f "$out/backend/.commit" ] || [ "$(cat "$out/backend/.commit")" != "$backend_commit" ]; then
  rm -rf "$out/backend"
  mkdir -p "$out/backend"
  git -C "$root" archive "$backend_commit" backend/cloudflare contracts/sync | tar -x -C "$out/backend"
  (cd "$out/backend/backend/cloudflare" && npm ci --ignore-scripts --no-audit --no-fund >/dev/null && node scripts/build.mjs)
  echo "$backend_commit" > "$out/backend/.commit"
fi
cmake -S "$out/src/auth/native/auth" -B "$out/build/auth" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$out/build/auth" --target auth-integration-driver -j4 >/dev/null
cmake -S "$root/native/sync" -B "$out/build/sync" -DCMAKE_BUILD_TYPE=Release \
  -DSURF_HISTORY_SOURCE="$out/src/history" >/dev/null
cmake --build "$out/build/sync" -j4 >/dev/null
printf '{"history":"%s","helper":"%s","backend":"%s"}\n' "$history_commit" "$helper_commit" "$backend_commit"
