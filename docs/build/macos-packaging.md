# macOS packaging: drag-to-Applications DMG

This page is self-contained for whoever runs it on a Mac. It packages an
**existing** native Surf build into a DMG and then checks a real install with a
fresh profile. Nothing here rebuilds Chromium, signs or notarizes anything,
uploads files, or deletes an existing artifact.

## Status

| Item | State |
| --- | --- |
| Packager | `scripts/package-macos.py package` (written on Linux; **not yet run on a Mac**) |
| Install check | `scripts/package-macos.py check-install` (**not yet run on a Mac**) |
| Architecture | `mac-arm64` (Apple Silicon). `mac-x64` is supported by the script, but nobody has built it yet |
| Signing | Not signed with a Developer ID. Chromium's build output is at most ad-hoc signed; the report records what `codesign` says |
| Notarization | None. Gatekeeper rejects a downloaded copy on first launch |
| Bundle ID | `org.surf.browser`. This is provisional: nobody has established ownership of it |
| Download path | The local `.local/artifacts/` folder on the Mac that packaged it. Nothing is uploaded or published |
| Checksums | The `.sha256` sidecar next to each DMG, also recorded in its `.json` report |

No installer pass is claimed until the Mac results below are posted.

## Missing access for a signed, notarized release

These are release gates. Nobody should work around them with a developer build.

1. An owned bundle identifier to replace the provisional `org.surf.browser`.
2. An Apple Developer Program team and a **Developer ID Application** certificate
   with its private key, held in a keychain or CI secret store, never in the repo.
3. Notarization credentials for `xcrun notarytool`: an App Store Connect API key,
   or an Apple ID with an app-specific password, plus the team ID.
4. Hardened-runtime entitlements reviewed for Chromium's helper apps (GPU,
   renderer, plugin, alerts) and for the framework, then signing done
   inside-out.
5. A tested `stapler staple` step, and a Gatekeeper check (`spctl`) on a clean
   Mac after a real download, so that the quarantine attribute is present.

## Prerequisites

- A native Mac with Xcode and with Python 3.11 or newer.
- A successful native build made by `./scripts/surf.py build --target mac-arm64`
  from a clean overlay checkout. You can reuse an existing build: the packager
  only reads `.local/chromium/src/out/Surf-mac-arm64/`, together with the
  `surf-provenance.json` (schema 2) and `surf-runtime-manifest.json` written when
  that build completed.
- The DMG contains whatever overlay the existing build was made from; the
  report's `overlay_commit` names it. Builds of 955e532 or 8d5ba9b do **not**
  include history sync in the browser (there `native/sync` is only a portable
  library). A sync-enabled `Surf.app` needs a fresh native `mac-arm64` build of an
  overlay carrying the browser patches 0004–0008 (patch 0008 wires sync in).
  Those patches have not yet been built on a Mac, and on macOS `surf.py build`
  does not build the Linux-only auth helper. Package that build with the same
  two commands once it exists.

## 1. Update the checkout without losing local work

```sh
cd /path/to/Surf
git status --short          # commit or copy anything you want to keep first
git fetch origin
git switch build/macos-package   # this PR's branch; use surf/chromium-bootstrap after merge
git pull --ff-only
git rev-parse HEAD           # report this
```

Checking out this branch does not touch `.local/`. It is gitignored, and the
existing Chromium checkout and build stay where they are.

## 2. Package

```sh
python3 scripts/package-macos.py package --target mac-arm64
```

The packager:

1. Takes the build output lock. It then requires schema-2 provenance from a clean
   overlay, and the right target. The manifest hash and the
   `Surf.app/Contents/MacOS/Surf` hash must match that provenance.
2. Re-runs the full GN runtime-closure check that the Linux packager uses
   (`verify_snapshot`).
3. Takes a full inventory of `Surf.app`: every file's bytes, sha256 and mode,
   every directory mode, and every symlink target. Every bundle entry that the
   build recorded must be byte-identical in that inventory.
4. Checks with `lipo -archs` that the executable is only `arm64` (or only
   `x86_64` for `mac-x64`). It records `codesign`, `spctl` and `stapler` output
   without changing the bundle.
5. Copies `Surf.app` into private staging with `ditto`, then re-inventories the
   staged copy, which must match exactly. It adds an `Applications` symlink,
   `Read Me.txt`, and a hidden `.surf/` folder holding the provenance and the
   bundle inventory.
6. Checks the build, its provenance and its manifest again, then writes a
   compressed DMG with `hdiutil create -format UDZO` and runs `hdiutil verify`.
7. Publishes the DMG under a new name and refuses to overwrite:

```
.local/artifacts/surf-mac-arm64-<chromium version>-<overlay commit 12>-<build id>.dmg
.local/artifacts/surf-mac-arm64-<...>.sha256
.local/artifacts/surf-mac-arm64-<...>.json
```

The JSON report records the following:

- the DMG's sha256 and size
- bundle ID, version, minimum macOS and architectures
- signing details, the `codesign --verify` exit, the Gatekeeper verdict, and whether a ticket is stapled
- the bundle file count and size
- the Chromium revision and version
- the overlay commit and build ID
- the packaging commit and host

## 3. Install, launch, relaunch with a fresh profile

```sh
# Screenshots need System Settings > Privacy & Security > Screen Recording
# enabled for your terminal app; without it they show only the desktop.
DMG=$(ls -t .local/artifacts/surf-mac-arm64-*.dmg | head -1)
(cd .local/artifacts && shasum -a 256 -c "$(basename "${DMG%.dmg}").sha256")
python3 scripts/package-macos.py check-install --dmg "$DMG" \
  --screenshots ~/Desktop/surf-dmg-check
```

`check-install`:

1. Checks the DMG against its `.sha256` and `.json` sidecars and runs
   `hdiutil verify`.
2. Mounts the DMG read-only. The `Applications` shortcut must point at
   `/Applications`, and the embedded inventory must match the report.
3. Installs `Surf.app` with `ditto` into `~/Applications`, which needs no admin
   rights. Use `--applications /Applications` to test the system folder. It
   refuses to replace an existing copy unless you pass `--replace`, which
   **deletes** the existing `Surf.app` in that folder before installing. The
   installed bundle must match the packaged inventory exactly.
4. Records the quarantine attribute, the architectures and the signing status of
   the installed copy.
5. Starts the installed Surf with a brand-new temporary `--user-data-dir` at
   `https://example.com/`. After `--wait` seconds (15 by default) it takes a
   screenshot, then quits Surf gracefully with SIGTERM. It reads the profile's
   `Default/History`, which must contain the page.
6. Relaunches with the same profile and no URL. Surf must stay running and quit
   cleanly, and the history entry must still be there. It takes a second
   screenshot.

It exits non-zero and prints `Launch/relaunch history check FAILED` when either
launch dies early, exits uncleanly, or loses the history row. The temporary
profile is deleted unless you pass `--keep-profile`. Your real Surf profile
(`~/Library/Application Support/Surf`) is never used.

### Manual drag-to-Applications check

The script copies the app with `ditto`. Also do the steps a person would do once
by hand:

1. Open the DMG in Finder. Check that the window shows `Surf.app`, an
   `Applications` shortcut and `Read Me.txt`.
2. Drag `Surf.app` onto `Applications`.
3. Launch it from Launchpad or Finder, and visit `https://example.com/`.
4. Quit with ⌘Q, reopen Surf, and open History with ⌘Y. Check that
   **Example Domain** is listed.

Take a screenshot of the History page.

A DMG that you build locally is not quarantined, so Gatekeeper does not get in
the way here. A **downloaded** copy is quarantined. Its first launch is refused
until you allow it under System Settings → Privacy & Security → **Open Anyway**.
If macOS instead reports that Surf "is damaged and can't be opened" with no Open
Anyway button (likely when `codesign_verify_exit` in the report is not 0), check
the DMG against its `.sha256` and then run
`xattr -dr com.apple.quarantine /Applications/Surf.app`. Report which case you hit.
That refusal is the expected result for an unsigned build, so report it rather
than treat it as a failure.

## 4. Report back

Comment on the GitHub PR with the following:

- `git rev-parse HEAD`, plus the Mac model and macOS version
- the full JSON printed by `package` (or the error)
- the `.sha256` line
- the full JSON printed by `check-install` (or the error) and its exit code
- the two screenshots, and the manual History screenshot. Check that the Surf
  window is visible in each one; an exit code of 0 from `screencapture` proves nothing
- `signing.codesign_verify_exit` from the reports
- whether a Keychain access prompt appeared at any launch (Surf may still use
  Chromium's default "Chromium Safe Storage" item)

If the Mac needs script fixes, publish them as a separate GitHub PR. Don't push
them to this branch.
