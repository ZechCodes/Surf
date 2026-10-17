# Task #2 review handoff

Ready for review: choose full Chromium with a small Surf patch set. This is a
completed feasibility spike, not completion of #5's browser build or #14's
authenticated extension compatibility milestone.

The candidate is maintained Linux Stable 155.0.8059.84, source SHA
`5869fe313571d75152b77813cf0a4ee26a4e6df0`, checked against ChromiumDash and the
October 15 security release. The exact-SHA Chrome for Testing binary and the
older installed Chromium baseline both ran the unmodified Claude 1.0.101 CRX
with its production ID. CRX SHA-256:
`c903bbd649dd9907f55888c904693d8b113ddbca0e2fb33b39c75c41857fee2b`.

Both final probe runs have zero unexpected failures: MV3 initialization,
identity, tested scripting/debugger/tab-group/storage/alarm/navigation methods,
offscreen documents, DNR rule presence, synthetic native-messaging roundtrip,
and actual SIDE_PANEL creation passed. Unauthorized side-panel opening was
rejected as expected. The vendor login document rendered and its login button
opened the expected production PKCE authorization URL. Namespace/seccomp
sandbox and Site Per Process status were observed. No credentials were used.

Evidence:

- `architecture-decision.md`: alternatives, source/security pin, platform
  proposal, build estimates, update strategy, licenses/services, #5 instructions.
- `claude-compatibility.md`: permission-by-permission matrix, authentication and
  identity findings, vendor policy versus observed behavior, #14 gates.
- `evidence/runtime-cft-155.json`: exact revision, commands, operation results,
  process security and launch observation (275 ms to CDP; 10,142 ms total).
- `evidence/runtime-system-chromium.json`: older 152 baseline (329 ms; 9,296 ms).
- `evidence/claude-static.json`: manifest facts, package/bundle hashes, static
  code locations. `evidence/verification.txt`: parser rejection checks and probe
  verification. Login PNGs depict the extension document, not an authenticated
  chat or a Surf UI.
- `probes/claude/inspect_crx.py`, `runtime.mjs`, and README: reproducible tools.

Review the recommendation with these limits: no unbranded Surf source build,
no CWS install/update verification, no completed OAuth/token exchange, no
authenticated task, and no genuine Anthropic Desktop/Code host pairing. Mac
hardware/Xcode is unavailable. Ubuntu/Wayland/X11 and macOS remain proposed
coverage; current runtime evidence is Linux headless only. Runtime logs contain
software-WebGL and Google push-registration errors, so neither is claimed tested.

The source compile was explicitly assigned to #5 by the coordinator. This host
has sufficient hardware; that is not a build success. The stopped partial
checkout in `probes/claude/.local/chromium` is only 88 KiB of configuration and
Git initialization, with no reusable source content. The neighboring
`depot_tools` clone can be reused. No source download/build remains running.

Only `docs/foundation/` and the probe sources/README/ignore file belong in the
review. `.local/` contains vendor packages, browsers and scratch profiles and
must not be integrated. This source directory is a Build rift workspace,
not a Git checkout, so no commit or Git review snapshot was created. File
evidence and task attachments are the handoff.
