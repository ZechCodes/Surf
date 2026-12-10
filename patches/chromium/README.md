# Chromium patch ownership

Apply numbered `.patch` files in lexical order to the exact source pin using
`scripts/surf.py patch`. The tool accepts already applied patches, rejects a
mismatched HEAD and checks each patch before applying it.

`0001-surf-identity.patch` — build/bootstrap owner: primary product names, macOS
bundle identity, Linux/macOS default profile isolation. Does not change security,
API permissions or service authentication. Copyright notices remain upstream.
Review bundle-ID ownership and artwork before distribution. Secondary Chromium
copy is intentionally not comprehensively rebranded in this minimal bootstrap.

For each future patch add its owner, purpose, affected tests and upstream
reconciliation plan here. Do not accumulate unrelated formatting changes.

`0002-linux-desktop-id.patch` — build/bootstrap owner: default Linux desktop
application ID `surf.desktop`, separating window grouping from installed Chromium.
The upstream explicit CHROME_DESKTOP override remains supported. No user desktop
configuration or default-browser registration is modified by this repository.

`0008-surf-history-sync.patch` — history sync owner (#44): per-profile
`SurfSyncService` (regular profiles only) that drives opt-in history sync
through the four helper-owned account operations; the token and endpoint stay
inside the helper. Adds `//chrome/browser/surf/sync:core`, which compiles the
frozen portable client from `native/sync` with exceptions on and the Chromium
style plugin off; the service in `//chrome/browser/ui` stays `-fno-exceptions`
and reaches it only through `surf_sync_runner.h`. History writes go through
`HistoryService::ScheduleDBTask` and the `native/history` adapter from 0006.
Touches `chrome/browser/ui/BUILD.gn` and profile factory registration only.
Tests: `native/sync` CMake suite and `tests/sync/two_client.mjs`. Upstream
plan: none; rebase with the ui/BUILD.gn source list and factory list.
