# Claude foundation probes

Run from the Surf source directory. Requirements: Python 3.9+, Node 22+,
internet access, and a Linux full Chromium/Chrome for Testing binary with a
working sandbox. No npm/pip packages or account credentials are needed.
Use full Chrome headless mode, not the separate headless-shell binary.

## Retrieve and inspect

```sh
python3 probes/claude/inspect_crx.py --output probes/claude/.local/static.json
```

The tool prints the newly extracted `extension_directory`, original ID, version
and SHA-256. It refuses a changed CRX hash unless `--allow-new-version` is
explicitly passed for a new compatibility review. The store is mutable: the
recorded version may no longer be downloadable. To inspect a retained copy:

```sh
python3 probes/claude/inspect_crx.py \
  --crx probes/claude/.local/claude.crx \
  --output probes/claude/.local/static.json
```

Extraction rejects traversal/symlinks and caps expanded size. The parser records
metadata/hashes and lexical matches; it does **not** verify Google's CRX signing
chain. It does not alter the manifest or vendor code. The manifest's public key
derives the production extension ID and is preserved for unpacked loading.

## Run the Linux probe

Substitute the extraction directory printed above and your full browser binary:

```sh
node probes/claude/runtime.mjs \
  /usr/lib/chromium/chromium \
  /absolute/path/to/extension-directory \
  probes/claude/.local/runtime.json
```

For the exact reference version used in this spike, obtain the `linux64` Chrome
archive from the official
[Chrome for Testing version index](https://googlechromelabs.github.io/chrome-for-testing/known-good-versions-with-downloads.json).
The artifact used here is
[155.0.8059.84 Linux64](https://storage.googleapis.com/chrome-for-testing-public/155.0.8059.84/linux64/chrome-linux64.zip),
SHA-256 `cf0f049892dea22e6a6db26d47ed0d7776b7158edcbec4634086633df8bafcbc`.
Extract it locally, preserve executable permissions, and pass `chrome-linux64/chrome`
as the binary. `evidence/candidate.json` records its provenance. Chrome for
Testing is a reference binary, not the result of building Surf.

The harness:

- Creates a unique empty profile under `.local/`; uses a CDP pipe and no listening
  debug port. It preserves browser sandboxing and forces site-per-process.
- Loads the extension unchanged, waits for worker bindings, checks its identity
  and permission grants, and exercises the documented operations in the matrix.
- Creates a tiny stdio native host under that profile's `NativeMessagingHosts`
  directory, restricted to the Claude extension origin. No system/user-global
  native-host registration is written.
- Opens the extension login document, captures it, adds a temporary probe button
  to that document, and sends actual input to exercise side-panel user-gesture
  handling. It then removes the button and clicks the real vendor login button.
  This changes only the temporary page DOM, not downloaded files.
- Records OAuth URL metadata without state/challenge values. It does not enter
  credentials, import a user profile or complete login.
- Records sandbox/site-isolation status and Linux process security fields, closes
  its own browser, and writes JSON, `.stderr.log`, and `.login.png` files.

Exit zero means the scoped checks completed with no unexpected probe failures.
The intentional worker `sidePanel.open` rejection is a negative security check;
the trusted click and resulting SIDE_PANEL context must pass. Failures inside
individual operations remain visible in JSON. A successful probe does not
verify authenticated Claude behavior, store install/update, release startup
performance, native Desktop/Code pairing, or all methods of an API.

The runtime probe keeps scratch profiles for diagnosis. They contain unauthenticated
extension state and network caches. Close the probe before deleting its own
`.local/profile-*` directory. Do not upload entire profiles. Never point this
harness at an existing user profile or disable the sandbox to make it run.
Mac execution is not validated; use the architecture handoff to prepare a runner
and adapt/verify platform-specific process evidence there.

## Evidence locations

Checked-in evidence under `docs/foundation/evidence/` is from this spike. New
runs should write under `.local/` until reviewed. CRX files, downloaded browsers,
vendor implementation bundles, source checkouts and scratch profiles are ignored
local assets; do not integrate them with the documentation/probe changes.
