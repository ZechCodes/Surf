# Mac sync build inputs (mac-arm64 candidate)

This branch adds, on top of the public `surf/chromium-bootstrap` base (8d5ba9b),
the build inputs for the first Surf browser build with history sync. They are
copied byte-for-byte from the internal integration commit
`f77f13686ffc44a523194e22c0a375697187b3fa`. That commit's history also carries
internal run logs, screenshots and staging material, and none of that is
published here.

## Status

| Item | State |
| --- | --- |
| Patches 0004–0008 applied to the pinned Chromium revision | Checked on Linux: each patch applies in order to `5869fe31…` |
| Native sources match the files the patches add | Checked on Linux: 26 of 26 identical |
| Browser built on macOS with these patches | **Not yet.** This branch exists so that a Mac can try it |
| Sync auth helper (`native/auth`) on macOS | **Not built at this commit.** `scripts/surf.py build` only builds it for `linux-x64`. Branch `build/mac-sync-helper` adds the Mac build, Keychain vault and bundle placement (`macos-sync-helper.md`); not yet built natively |
| Enrolled history sync on macOS | **Unverified.** No macOS helper, Keychain storage or enrolment has been tested |
| Signing / notarization | None. Developer build only; see `macos-packaging.md` on PR 2 |

A Mac build from this branch shows whether the browser patches compile and the
app launches. It does not show that sync works on a Mac.

## What is included

| Path | Why |
| --- | --- |
| `patches/chromium/0004`–`0008`, `README.md` | Native shell, account, history, registration and history sync |
| `native/auth/**` except `docs/evidence/` | Account glue compiled into Chromium; helper sources, tests and vendored contracts |
| `native/history/*` | History store compiled into Chromium (`surf/native/history`) |
| `native/sync/**` | Sync client, Chromium service and its test |
| `scripts/surf.py` | Verifies that the native sources match the patches, and records them in provenance |
| `scripts/check-bootstrap.py` | Patch check against the pinned upstream files |
| `tests/bootstrap`, `tests/history`, `tests/sync` | Fixtures and tests for the inputs above |

Left out on purpose:

- `native/auth/docs/evidence/` (14 run logs with local machine paths). Two
  docs, `native/auth/docs/handoff.md` and `compiler-compatibility.md`, still
  link to it.
- `docs/shell`, `docs/staging`, `docs/backend`, `docs/history`, `docs/sync`,
  `backend/cloudflare`, `contracts/sync` and `tests/shell`. These are run
  evidence, backend and staging material, and the Linux UI harness; the browser
  build reads none of them.
- `scripts/test_provenance.py`, and the f77f136 change to
  `scripts/smoke-linux.mjs` that calls it. They need `tests/shell`.
  `smoke-linux.mjs` stays at the public-base version.

Known gaps carried over unchanged from f77f136:

- `scripts/check-bootstrap.py --fixture-dir tests/bootstrap/fixtures` fails on
  a missing fixture,
  `chrome/browser/profiles/chrome_browser_main_extra_parts_profiles.cc`, which
  patch 0008 touches. Without `--fixture-dir` the script fetches from
  googlesource.
- `tests/sync/prepare.sh` archives backend commit `ef4a22f`, which is not
  public, so that two-client test only runs internally.
- Because `native/auth/docs/evidence/` is absent, the `native_source_sha256` map
  in a build's provenance has 14 fewer entries than an internal f77f136 build.
  The browser sources are the same.

## Checking that the inputs are the same as f77f136

`mac-sync-inputs.manifest` lists the git blob id of every published input. Each
listed path has the same blob id at f77f136. From a checkout of this branch:

```sh
P="patches/chromium native scripts/surf.py scripts/check-bootstrap.py tests/bootstrap tests/sync tests/history"
git ls-files -s -- $P | awk '{print $2, $4}' | diff - <(grep -v '^#' docs/build/mac-sync-inputs.manifest) && echo inputs-match-manifest
```

Where f77f136 is available (internal):

```sh
git diff --stat f77f13686ffc44a523194e22c0a375697187b3fa HEAD -- $P
```

The only difference listed is the 14 deleted files under `native/auth/docs/evidence/`.

The manifest describes the inputs at `8842161`. Branch `build/mac-sync-helper`
changes some of them on purpose, so this check lists those files there. To see
exactly what it changes: `git diff --stat 8842161 HEAD -- $P`.
