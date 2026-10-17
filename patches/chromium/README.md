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
