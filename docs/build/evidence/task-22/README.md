Task #22 repairs the three P2 bootstrap findings accepted from independent review
#21, evidence commit `d572aaa64bd053867b883e24f6779a9e03520098`. Starting overlay:
`529b3ff568688466622d0dca8ab060a06fff5085`. Implementation stays in the canonical
managed repository on `surf/chromium-bootstrap`. Build metadata confirmed the
assigned model as GPT-6-Astra with high effort. The full review/task timeline and
all six final attachments were read before implementation.

**Result: R1–R3 repaired, with 22 passing regressions; ready for independent
re-review.** This is a guard repair, not a new Chromium build, new native platform
result, or certification of historical outputs. #5 still requires native macOS
and actual CI execution, separately from acceptance of these repairs.

Changes and evidence:

- R1: `scripts/surf.py` explicitly checks acquired Git revisions and tracked
  index/worktree state before fetch reuse/sync and before/after build. Its root
  temporary-index comparison overrides ignore-submodule configuration while
  retaining exactly the three approved Surf patches. Git repositories listed by
  acquisition but not represented as root Git links are checked too. Newly
  acquired inventories are hashed in fetch metadata. Legacy acquisition metadata
  is read without rewriting it. No reset/clean is used on actual source.
- R2: build invalidates prior success before args/GN/Ninja output changes; only
  successful compilation, source revalidation and complete runtime capture can
  atomically publish schema-2 provenance. The saved inventory binds the GN list,
  membership, bytes, types, regular/directory modes and symlink targets/modes.
  Packaging verifies that saved inventory and a private staging copy, then emits
  an archive with normalized owner/time metadata. Output locks serialize these
  scripts, unique build IDs distinguish incremental successes, and existing
  artifacts are not overwritten. No packaging-time capture substitutes for the
  successful-build boundary. Old executable-only provenance is rejected.
- R3: Git's cwd resolves from the current configured source at call time. The
  minimal checker supports exact pinned local blobs, validates fixture hashes,
  applies/reverses the whole patch stack, and rejects unrelated source edits.
  Its test runs from a temporary minimal overlay with no `.local` checkout.

Exact commands, run from the canonical Surf repository root:

```sh
python3 tests/bootstrap/test_integrity.py
python3 scripts/check-bootstrap.py --fixture-dir tests/bootstrap/fixtures
python3 -m py_compile scripts/surf.py scripts/runtime_integrity.py scripts/package-runtime.py scripts/check-bootstrap.py tests/bootstrap/test_integrity.py tests/bootstrap/inspect_retained.py
git diff --check
GIT_OPTIONAL_LOCKS=0 python3 tests/bootstrap/inspect_retained.py
```

`regressions.log` is the complete final unittest output, `checker.log` the direct
offline checker output, and `retained-validation.json` the read-only retained
asset observations. `preserved-before.json` records artifact/evidence hashes
before edits. The validation repeats those hashes and asserts equality. The
retained-only inspection needs this workspace's existing `.local` assets; the
regression suite and offline checker need neither those assets nor network.

Regression controls include clean patched-source acceptance; unstaged/staged
and committed dependency changes; an acquired dependency outside root Git links;
changed inventory bytes and missing repositories; clean fetch reuse and dirty fetch refusal;
unrelated main-source changes; and source mutation during compilation. Runtime
controls cover an unchanged package with exact tar membership/content/modes/links,
changed executable/library/resource/nested resource, additions/removals/renames,
changed GN membership, file/directory mode changes, link target/type changes,
legacy/modified metadata, and byte/type/mode mutations during staging. Failure controls cover
GN failure, compiler failure, capture failure, an actual SIGINT to the fixture
build process group after partial library output, and subsequent successful
recovery with a new build ID. Lock contention and duplicate publication fail.
Containment and unsupported file-type controls remain enforced.

The fixture invokes the actual build orchestration and package writer. Only GN
and compilation use small executable stand-ins; these are not runnable Surf
binaries or platform evidence. Source regressions use real Git repositories,
Git links and the five original Chromium blobs at
`5869fe313571d75152b77813cf0a4ee26a4e6df0`, with gclient's ignore-dirty setting
and a submodule-specific ignore setting enabled. Fixture blob SHA-256s match
#21's reported inputs and are committed in `tests/bootstrap/fixtures/manifest.json`.
All fixture mutations/resets are confined to temporary scratch directories.
Reviewer sources and reviewer evidence were not altered.

Retained identity observations:

| Input | Before and after |
| --- | --- |
| Chromium | `155.0.8059.84` / `5869fe313571d75152b77813cf0a4ee26a4e6df0` |
| Packaged overlay | `91b0e2dd255479d85d6fa4f6a0e5309fa922d0bd` |
| Archive SHA-256 | `e8fb33f9408388b7b02095fcfc2da1aeb750bbe07b440d75223950d6686aac80` |
| Executable SHA-256 | `bbe3916ea2bc04fa0d83b7c606f6cb1c617b1a26c263be76bf044bb2bec0bff8` |
| Chromium `git diff --binary HEAD` SHA-256 | `dcc0d854a6a4f1b842ed981516d2d6be406b76e8b664b0f9be72c24bf28ee8ba` |
| Git records checked | 168 expected revisions; dependency tracked state clean |
| Historical runtime entries checked | All 5,301 in each of build output and retained extraction |

The current GN runtime graph also matches the historical manifest membership.
The new collector observes 5,623 entries when including parent directory
metadata. This is only a read-only observation of the old artifact, not a new
build-completion manifest. The retained provenance, manifest, archive, extraction,
source patches, acquisition inventory and committed historical evidence remain
unchanged. No new archive was built from historical output, and the legacy
packager rejection creates no artifact directory or success metadata.

Limits are documented in `docs/build/README.md`: tracked Git state does not
attest ignored/generated files or non-Git toolchain/download contents; local
metadata is unsigned; locks do not govern arbitrary external writers. A future
successful incremental build establishes a new capture boundary, not a hermetic
rebuild or proof of the origin of every pre-existing output. Archive timestamps
and ownership are normalized, hardlinks become regular files, and privileged or
special files and paths through symlink directories are rejected. Native Mac
framework layouts remain unvalidated. The selected pin, patches, browser
functionality, GN configuration and CI workflow are unchanged by #22.
