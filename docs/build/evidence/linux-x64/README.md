# Built Surf Linux evidence

Surf 155.0.8059.84 was built from source and the extracted developer artifact
passed native Wayland, X11 via XWayland, and the reviewed Claude probe on
2026-10-18 UTC (2026-10-17 local time). macOS remains a required, unvalidated
target: no available native Mac/Xcode runner has been identified. Task #5 is
not fully complete. The CI workflow is prepared and its YAML parses; no hosted
or self-hosted CI execution is claimed.

## Exact inputs and artifacts

- Chromium: `5869fe313571d75152b77813cf0a4ee26a4e6df0` (`155.0.8059.84`).
- depot_tools: `d38909eb68d85b91259f4bf20fe5ebcd38461bc2`.
- Full compile overlay: `b4b9929af1cb59855aea6ca413eb1dd2091af645`, clean.
- Final artifact overlay: `91b0e2dd255479d85d6fa4f6a0e5309fa922d0bd`, clean.
- Executable SHA-256: `bbe3916ea2bc04fa0d83b7c606f6cb1c617b1a26c263be76bf044bb2bec0bff8`.
- Archive SHA-256: `e8fb33f9408388b7b02095fcfc2da1aeb750bbe07b440d75223950d6686aac80`.
- Archive: `.local/artifacts/surf-linux-x64-155.0.8059.84-91b0e2dd2554.tar.gz`
  in the repository, 467,551,248 bytes. It contains 5,301 runtime entries,
  1,359,509,192 file bytes, plus the manifest, provenance and launcher.

`surf-provenance.json` records the final inputs, GN args and patch hashes;
`initial-build-provenance.json` records the long compile. The final third patch
corrected native window titles discovered during smoke testing. It required
only resource regeneration, so the executable hash stayed the same while the
archive hash changed. `surf-runtime-manifest.json` hashes every GN-declared
runtime file. Every extracted file was checked against that manifest, and
`ldd-extracted-final-chrome.txt` resolves all libraries without referring to
the original build tree. The internal executable name remains `chrome`.

`dependency-revisions.txt` retains all 249 actual gclient dependency records;
`toolchain-versions.json` records Clang, GN, Ninja and interpreter versions.
`summary.json` retains exact original invocations and full-log paths/hashes.
Large source trees, build logs and archives stay ignored locally. The full
compile log is also attached to the task handoff.

## Reproduction

From the repository root, after the documented host prerequisites:

```sh
python3 scripts/surf.py preflight
python3 scripts/surf.py fetch
bash -o pipefail -c '{ time python3 -u scripts/surf.py build --target linux-x64 --jobs 16; } 2>&1 | tee .local/logs/build-linux-x64.log'
python3 scripts/package-runtime.py --target linux-x64
```

Extract the resulting archive into an empty directory. The final runs used
`.local/artifacts/verified-final-linux-x64`:

```sh
node scripts/smoke-linux.mjs .local/artifacts/verified-final-linux-x64/chrome wayland .local/logs/smoke-wayland.json
node scripts/smoke-linux.mjs .local/artifacts/verified-final-linux-x64/chrome x11 .local/logs/smoke-x11.json
node scripts/smoke-linux.mjs .local/artifacts/verified-final-linux-x64/chrome headless .local/logs/smoke-headless.json
python3 probes/claude/inspect_crx.py --crx /path/to/retained/claude.crx --output .local/logs/claude-static.json
node probes/claude/runtime.mjs .local/artifacts/verified-final-linux-x64/chrome probes/claude/.local/extension-c903bbd649dd-zj8olhh3 .local/logs/claude-runtime-surf.json
python3 scripts/check-bootstrap.py
python3 scripts/rehearse-update.py 155.0.8059.85
```

Use the extraction directory printed by `inspect_crx.py` on a new run. The
retained unmodified Claude package is version 1.0.101, ID
`fcoeoabgfenejglbffodgkkbkcdhcgfn`, CRX SHA-256
`c903bbd649dd9907f55888c904693d8b113ddbca0e2fb33b39c75c41857fee2b`.

## Observed behavior and limits

Both headed runs show a mapped compositor window titled `Surf native smoke - Surf`
with application class `surf`/`Surf`. They use a fresh config root and no explicit
user-data-dir or site-isolation switch. The default profile is `surf/Default`;
namespace/seccomp sandbox, renderer NoNewPrivs and default Site Per Process pass.
X11 evidence is through XWayland on Hyprland, not a separate Xorg session.
The headless run separately validates upstream's temporary `surf-headless`
profile behavior; an initial harness assumption that it used the headed profile
path was corrected without changing browser flags or security policy.

`claude-runtime-surf.json` has no unexpected failures. Extension API operations,
the intentional rejection of side-panel opening without a gesture, a trusted
click opening SIDE_PANEL, and synthetic native-messaging transport pass. Login
reaches Claude's OAuth authorization URL with S256 PKCE and the original
extension callback. This is headless, unpacked-extension evidence: no credentials,
completed authentication, store install/update, or real Claude Desktop/Code
pairing were tested. Those remain separate end-to-end gates.

The primary product label, profile, app ID and window title identify Surf.
Upstream artwork, secondary prose, copyrights and compatibility user-agent/CDP
product tokens remain. The runtime revision field is zeros because upstream
`build/util/lastchange.gni` defaults `use_dummy_lastchange = !is_official_build`;
the Git SHA in provenance is authoritative for this developer build. Screenshots
are CDP page content, while JSON records the actual headed compositor windows.

Raw stderr is retained, including nonfatal Ozone/graphics diagnostics, a Mesa
driver access diagnostic on XWayland, and Google messaging registration errors
with no service credentials configured. Headless WebGL also reports fallback
diagnostics. The tested pages rendered and the scoped assertions passed; GPU
acceleration, graphics performance and Google messaging integration are not
validated. No sandbox or graphics-security bypass was added to suppress these
messages.

The `.85` rehearsal at `0e66b94549a8bd85f03fbdf189b752d6e7b63c32` applies all three
patches cleanly. It is patch applicability only: no candidate dependency sync,
compile or security approval. The built Linux pin remains `.84`; recheck the
maintained release and security notices before any release distribution.

## Measured cost and remaining platform gate

The first full build completed 56,540 Ninja steps: 15,947.337 seconds shell wall
time (4h25m47s), including 15,939.63 seconds in Ninja. The title-resource rebuild
took 48.945 seconds wall time (41.22 seconds in Ninja). Both used 16 jobs on a
32-logical-CPU Threadripper 2950X with 125 GiB RAM, Omarchy/Arch x86_64,
Linux 7.2.5 and glibc 2.44. Debian sysroot and pinned Clang 24 were used.

Source/dependencies/output occupy 37.8 GiB, including 9.6 GiB output;
depot_tools occupies 1.1 GiB. Final free project disk was about 682 GiB after
retaining both initial and final archives/extractions. `resources-final.json`
and `build-resources.jsonl` contain host-wide snapshots, not peak build RSS;
other workloads share this machine. Initial acquisition completed at
22:10:01Z, approximately 16 minutes after starting. Cache guidance remains in
the build guide; release configurations can cost considerably more.

mac-arm64/mac-x64 GN and CI configurations are prepared, but neither has been
compiled or launched. A native Mac with full licensed Xcode and a compatible
SDK is needed next; #2 recorded SDK 26.5 / 25F70 and deployment floor 13.0.
Validate these against the chosen runner. Signing/notarization additionally
requires an owned bundle ID, Developer ID/team, secure signing and notarization
credentials, and helper-entitlement review. The provisional bundle ID and this
unsigned Linux developer archive do not satisfy those distribution gates.
