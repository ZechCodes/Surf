# Reproducing the bootstrap

## Inputs and ownership

`build/upstream.json` locks Chromium 155.0.8059.84 at
5869fe313571d75152b77813cf0a4ee26a4e6df0 and depot_tools at
d38909eb68d85b91259f4bf20fe5ebcd38461bc2. Chromium DEPS pins dependency/toolchain
revisions; gclient sync and hooks retrieve them. The pinned depot_tools bootstrap
explicitly installs its hermetic Python before invoking autoninja; disabling
auto-update must not skip this bootstrap. Acquisition uses shallow history.
The initial pin was reviewed in #2; it is not a perpetual security approval.

The build engineer owns build configuration and patches. Desktop feature owners
must keep subsequent patches narrow, document purpose and upstream conflicts,
and preserve permission checks and process isolation. WebKit clients must never
import `desktop/chromium` or Chromium generated headers. Contracts, services and
shared fixtures remain independent directories until their designs are accepted.

## Linux

Use a non-root native x86_64 host with Python 3.11+, Git, Node 22+ (probes),
pkg-config and upstream Linux build dependencies. Upstream primarily tests Ubuntu;
this task's actual host is Omarchy/Arch, so Ubuntu success cannot be inferred.
On a dedicated Ubuntu runner install dependencies with Chromium's
`build/install-build-deps.sh` after fetching source. Inspect that script before
using its privileged installation. The bootstrap does not alter host packages.

Run the four commands in the root README. `fetch` runs gclient hooks, including
pinned Clang and Debian sysroot downloads. GN sets `use_sysroot=true` and builds
locally (`use_remoteexec=false`). `build` uses 16 compile jobs by default to leave
headroom on this shared 32-CPU machine. It writes full inputs, patch hashes,
overlay commit, dependency revisions, binary hash, complete runtime inventory and build duration to `out/Surf-linux-x64/surf-provenance.json`.
This is a component developer build with symbols disabled, not a release package.
Keep the whole output directory: the executable alone lacks runtime dependencies.

After a successful build, `python3 scripts/package-runtime.py --target linux-x64`
archives GN's complete `//chrome:chrome` runtime dependency list in
`.local/artifacts/`. The archive contains a `surf` launcher, original build
provenance, and the build-completion manifest with every runtime file's SHA-256.
The packager compares current GN membership, bytes, file types, permissions and
symlink targets to that saved inventory, then verifies a private staging copy.
It rejects old executable-only provenance; do not generate a new manifest to
relabel historical outputs. Each successful build gets a unique build ID, and
existing archives are never overwritten. Its `.sha256` and
JSON sidecars identify the whole archive. Extract it into an empty directory and
run `./surf` there; preserve the directory structure and executable permissions.
This is an unsigned Linux developer artifact with host library dependencies,
not a universal distribution package. macOS packaging (an unsigned
drag-to-Applications DMG) is in [macos-packaging.md](macos-packaging.md) and is
not yet validated on a Mac. CI preserves the current Linux archive and provenance separately.

`./scripts/surf` starts the compiled browser. The source patch changes the default
profile to `$XDG_CONFIG_HOME/surf` (normally `~/.config/surf`); an explicit
`--user-data-dir` still overrides it. Never use a Chrome/Chromium profile for Surf.
The internal Linux executable remains `chrome` as upstream expects. Its default
desktop application ID is `surf.desktop`, so window grouping is separate from
Chromium; no desktop shortcut or default-browser registration is installed. Primary
product labels identify Surf; upstream copyrights and secondary prose are retained.
Icons are still upstream development artwork. No Google API/OAuth keys are set;
Google Sync and branded service integration are not part of this bootstrap.

## macOS prerequisite

No actual available Mac runner has been identified. CI labels below are required
capacity, not proof that a runner exists. Acquire a native Apple Silicon and/or
Intel runner for each agreed target, with sufficient SSD/RAM, full Xcode and its
accepted license, and an SDK satisfying the pinned source's `build/config/mac/mac_sdk.gni`.
#2 recorded SDK 26.5 / 25F70 and deployment floor 13.0; validate these against
checkout and runner before generating. Do not infer native execution from a
cross-build. Then run `fetch` and `build --target mac-arm64` or `mac-x64` natively.

The patch sets `Surf.app`, bundle ID `org.surf.browser` (provisional, ownership
not established), and Application Support/Surf. Signing/notarization is not
configured. Release distribution needs an owned bundle ID, Apple Developer ID
Application identity and team, secure signing key access, notarization credentials,
entitlements reviewed for Chromium's helper processes, and a tested stapling and
Gatekeeper workflow. Do not commit keys or configure a release from a developer
build. Missing hardware and credentials are explicit release gates.

## Costs, caches and evidence

Measured before acquisition: 738 GiB free on the project filesystem, 76 GiB RAM
available (125 GiB total), 32 logical CPUs. The first Linux compile took
4h25m47s wall time at 16 jobs. Source, dependencies and output used 37.8 GiB
(including 9.6 GiB output); depot_tools used another 1.1 GiB. These are this
component build's measurements, not a release-build capacity guarantee.
Reserve 300+ GiB for one checkout/build. Acquisition
refuses to start with less than 150 GiB free. A full build can take hours. Keep
`.local/chromium`, `.local/depot_tools`, and output directories on persistent SSD.
Do not cache profiles or credentials. Never upload the entire source/output tree
as a generic CI cache; scope persistent runners and outputs by pin, OS/CPU and GN
args, and archive provenance and test logs. Invalidate generated output after
incompatible toolchain/args changes; do not silently wipe a developer's checkout.

Run `python3 scripts/surf.py status` for HEAD/disk measurements. Capture each stage
with shell `pipefail` and `tee .local/logs/<stage>.log`. A fetch success is not a
build success. A compiled binary is not native UI, sandbox or extension evidence.
The compatibility command is in `probes/claude/README.md`; point it at the newly
built `chrome`, never the reference Chrome for Testing artifact. That probe is
Linux headless evidence only. Wayland and X11-through-XWayland headed checks
passed on the recorded host; macOS native execution remains required before
claiming task #5 passes. See `evidence/linux-x64/README.md` for exact scope.

## Upstream updates and security

Before distributing anything, inspect ChromiumDash Stable and the official
Chrome Releases security notices, choose a maintained revision and record the
check time/link. The 48-hour response target from #2 remains a proposal. Avoid
Chrome-specific keys, Google Sync assumptions, or suppressing sandbox failures.

An update rehearsal must check the real patch against a distinct upstream
revision without changing the active checkout; record old/new SHA and results.
For an actual update, retain a clean previous build, reverse only Surf's known
patches, update the reviewed lock, sync DEPS/hooks, apply patches, regenerate and
build. Resolve conflicts explicitly; never use force/reset/clean to discard work.
Re-run native UI, isolated profiles, sandbox/process and Claude API probes on
both OS families. Publish binaries only with provenance and completed gates;
retain the previous known-good artifact for rollback while fixing security issues.

Upstream references:
- https://chromium.googlesource.com/chromium/src/+/5869fe313571d75152b77813cf0a4ee26a4e6df0/docs/linux/build_instructions.md
- https://chromium.googlesource.com/chromium/src/+/5869fe313571d75152b77813cf0a4ee26a4e6df0/docs/mac_build_instructions.md
- https://chromiumdash.appspot.com/releases
- https://chromereleases.googleblog.com/search/label/Stable%20updates

## Integrity boundaries

`fetch` checks acquired Git dependency revisions and tracked index/worktree
changes before reusing or syncing the checkout. `build` repeats these checks at
entry and completion. Main-source comparisons allow exactly the reviewed patch
stack and explicitly override gclient/submodule ignore-dirty settings. The
acquisition inventory covers Git repositories outside root Git links too. New
fetch records bind the inventory bytes with SHA-256; the older retained fetch
record can still be checked against its existing inventory without rewriting it.
This checks Git tracked state; untracked/ignored generated files, CIPD/GCS payload
contents, toolchain caches and maliciously forged local provenance are not
attested by these guards. DEPS acquisition remains the source for those inputs.

Build and packaging share a nonblocking output lock. After source checks and
before writing args or invoking GN/Ninja, build removes previous success metadata.
A failed or interrupted generation, compilation or inventory capture therefore
leaves no packageable success marker. Only successful Ninja completion, repeated
source checks and complete runtime capture produce the new manifest and an
atomically published schema-2 success record. Metadata consists of runtime list,
path membership, regular file bytes/hash/mode, directory modes, and symlink target
and mode. Archive ownership and timestamps are deliberately normalized; hardlinks
are copied as regular files. Special files, privileged modes, escaping paths and
paths through symlink directories are rejected. Native Mac framework layouts
have not been validated against this collector; the macOS DMG packager uses it
for the full `Surf.app` inventory and awaits native results.

Packaging never updates successful-build metadata. It verifies the saved manifest
hash, current GN graph and output closure, copies to private staging, and verifies
staged bytes/metadata plus live success state again before archive creation.
Staging costs roughly one additional runtime's disk space during packaging.
The lock serializes these scripts, not arbitrary external tools. Local metadata
is not signed, and these checks are not a hostile-filesystem defense. A successful
incremental Ninja run establishes a new capture boundary, not a hermetic rebuild
or proof that pre-existing outputs were never manually edited. For new provenance
on a historical build, use separately authorized build/output handling; never
retroactively certify the retained #5 artifacts.

Regressions use real scratch Git repositories and the actual orchestration and
archive writer, with tiny GN/compiler stand-ins. They do not compile Chromium:

```sh
python3 tests/bootstrap/test_integrity.py
python3 scripts/check-bootstrap.py --fixture-dir tests/bootstrap/fixtures
```

The offline checker uses the five pinned original Chromium blobs and their
checked-in hashes. It applies and reverses all patches and rejects an unrelated
edit. Its regression runs from a minimal temporary overlay without `.local` or
network access. The online form below remains available.

## Executable checks

```sh
python3 scripts/check-bootstrap.py
python3 scripts/rehearse-update.py 155.0.8059.85
node scripts/smoke-linux.mjs .local/chromium/src/out/Surf-linux-x64/chrome wayland .local/logs/smoke-wayland.json
node scripts/smoke-linux.mjs .local/chromium/src/out/Surf-linux-x64/chrome x11 .local/logs/smoke-x11.json
```

The smoke harness passed on the built and packaged Surf binary on this host,
including both headed backends and headless CI checks. Harness checks on
installed Chromium remain diagnostic controls, not Surf evidence.

The native Linux smoke uses a fresh XDG config root, **no** `--user-data-dir`,
and checks the default Surf profile path and visible identity. It leaves default
site-isolation policy intact, checks namespace/seccomp sandbox and renderer
NoNewPrivs, and records a real mapped compositor window for the launched PID.
The current native-window inspector is specific to this host's Hyprland session
(`hyprctl clients -j`); other Linux desktop runners need an equivalent inspector.
The `headless` option checks upstream's temporary `surf-headless/scoped_dir*`
profile behavior and explicitly does not satisfy native UI coverage. It does
not replace the headed default `surf/Default` profile assertion. CDP page
screenshots show page content, not the whole browser frame.

The recorded update rehearsal applies the complete patch to upstream
155.0.8059.85 / `0e66b94549a8bd85f03fbdf189b752d6e7b63c32` with no conflicts.
This proves patch applicability only, not a build or security review of that
candidate. The active Linux pin remains .84, reconfirmed against ChromiumDash
on 2026-10-17. See `evidence/update-rehearsal.json` and `security-check.json`.
