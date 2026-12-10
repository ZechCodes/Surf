# macOS sync auth helper: build, bundle and native check

This branch adds the sync account helper (`surf-auth-service`) to the macOS
build. Its base is the published Mac sync inputs commit `8842161`
(`mac-sync-inputs.md`). On that commit, `scripts/surf.py build --target
mac-arm64` builds the browser but not the helper, so a Mac build has no way to
sign in or sync. Nothing on this branch has been built or run on a Mac yet. The
steps below are for the arm64 Mac that will do that.

## What changed

| Area | Change | Files |
| --- | --- | --- |
| Helper build | CMake builds the helper on Apple. It uses the macOS Keychain instead of libsecret, links OpenSSL (3.2 or later, for HPKE) statically, and takes libcurl, Security and CoreFoundation from the macOS SDK | `native/auth/CMakeLists.txt` |
| Keychain vault | New `KeychainVault`, described below | `native/auth/store_mac.cc` |
| Portability | Linux-only calls get macOS equivalents: `prctl` is Linux-only; `SOCK_CLOEXEC`/`accept4` → `fcntl(FD_CLOEXEC)`; `MSG_NOSIGNAL` → `SO_NOSIGPIPE`; `xdg-open` → `/usr/bin/open`; `fsync` → `F_FULLFSYNC`, because macOS `fsync` is not durable | `native/auth/main.cc`, `transport.cc`, `store.cc` |
| Browser lookup | `pipe2` does not exist on macOS, so the browser uses `pipe` plus `FD_CLOEXEC`. The lookup is unchanged: `DIR_EXE/surf-auth-service`, which on macOS is `Surf.app/Contents/MacOS/` | `native/auth/chromium/.../surf_account_client.cc`, `patches/chromium/0005-surf-account.patch` |
| Bundle placement | GN `bundle_data` copies the wrapper-built helper into `Surf.app/Contents/MacOS/surf-auth-service`. The `chrome_app` bundle depends on it, so it is inside the app before the runtime inventory is taken | `patches/chromium/0007-surf-native-registration.patch` |
| Build wrapper | `surf.py build --target mac-arm64` (and `mac-x64`) builds the helper first. It refuses a helper that is not single-architecture or that links anything outside `/usr/lib` and `/System/Library`. After Ninja it checks that the bundled copy and the runtime inventory entry both match the hash it built, and it records `auth_helper_sha256` in provenance | `scripts/surf.py`, `tests/bootstrap/test_mac_helper.py` |
| Vault interaction policy | `keychain-policy-tests` (in `ctest`, every platform) runs the policy in `keychain_policy.h` against a fake Keychain: each operation runs once with interaction off, never retried; interaction-required fails as `secret_store_locked` or `secret_store_unavailable`, including a lock right after the status check | `native/auth/keychain_policy.h`, `native/auth/tests/keychain_policy_test.cc` |
| Native vault check | `keychain-vault-check` exercises the vault on a throwaway profile id: save, replace, load, capacity limit and erase, with a decoy keychain holding a same-named item first in the search list. `--lock-test` locks the keychain after the vault opened and checks that a synthetic secret is refused and appears in no scanned file; `--after-unlock` checks the earlier item survives. Built only on Apple; not part of `ctest` | `native/auth/tests/keychain_vault_check.cc` |
| Browser launch | `LaunchOptions.kill_on_parent_death` exists only on Linux and ChromeOS in the pinned Chromium, so it is set only there | `surf_account_client.cc`, `0005` |
| Account dialog | Keychain errors name the macOS login keychain instead of the Linux Secret Service | `surf_account_dialog.cc`, `0005` |

The Linux path is unchanged:
- `.local/native-auth`, the `surf-auth-service` beside `chrome`, libsecret, `xdg-open` and `pipe2` are all as before.
- The Linux binary's code differs only by the guarded portability helpers.

### Keychain vault

The Mac vault mirrors the libsecret one:
- **One item per profile.** It is a generic password in the user's default (login) keychain, with service `org.surf.NativeAccount.v1` and account set to the helper's profile id (hash of the canonical profile path). The label is `Surf encrypted history account`.
- **Value.** The same canonical JSON as on Linux, limited to 512000 bytes (`vault_capacity`).
- **Only the default keychain.** The vault keeps the default keychain it opened. Every lookup is restricted to it (`kSecMatchSearchList`), a new item is added to it (`kSecUseKeychain`), and update and delete act on the exact item found there, whose keychain is checked again. A same-named item in another keychain on the search list is never read, changed or deleted.
- **Never interactive, on every operation.** Each Keychain call runs exactly once with user interaction disallowed, and is never retried with it allowed (`native/auth/keychain_policy.h`). If a call needs interaction and the keychain is locked at that moment, it fails as `secret_store_locked`. That includes a lock that happens after the vault opened, for example during the sign-in wait before the account is saved. If the keychain is unlocked, the call fails as `secret_store_unavailable`. An earlier unlocked status never permits a prompt. The helper never shows an unlock or access prompt. No default keychain fails as `secret_store_missing`. Other Keychain errors fail as `secret_store_unavailable` or `secret_store_write_failed`. Nothing falls back to a plaintext file.
- **Which keychain.** It uses the file-based login keychain. The data-protection keychain needs a team-signed `keychain-access-groups` entitlement, and there is no signing identity yet.
- **A different helper binary.** The item's access list trusts the binary that created it. A rebuilt, ad-hoc-signed helper is a different binary, so reading the item needs confirmation; the helper does not ask and fails as `secret_store_unavailable` ("Surf cannot use the macOS login keychain."). The sign-in stays stored. To keep it, open Keychain Access, find the `Surf encrypted history account` item, and add the new `surf-auth-service` under Access Control. A Developer ID–signed release keeps one identity across updates; signing is not in this change.
- **Not Chromium's item.** This is separate from Chromium's own `Surf Safe Storage` item, which #48 tracks.

### Not in this change

- **Owned-login channel (#51).** #51 adds an optional login channel to the helper and browser; it is in Linux RC3 `ab277b7`, not in `8842161`. On this branch, macOS uses the default external login: the system browser opens the broker and the callback returns to `127.0.0.1`. A later Mac candidate that combines this branch with #51 must either port the channel or leave it out, because it does not build as-is on macOS:
  - AF_UNIX `SOCK_SEQPACKET` and `SOCK_CLOEXEC` are not available.
  - `recv(MSG_TRUNC)` does not report the real length.
  - `MSG_NOSIGNAL` is missing.
- **Signing and notarization.** The developer build is ad-hoc signed.
- **Helper lifetime if the browser dies.** macOS has no `kill_on_parent_death`. A helper whose browser died is still bounded by its own waits: 180 s for the login callback, 3 s for the callback read. It also exits on writing to its closed output pipe.
- **Deployment target.** Homebrew's static `libcrypto.a` is built for the Homebrew host's macOS version, so the helper may require that macOS version or newer.

## Native steps on the arm64 Mac

You need:
- the Chromium prerequisites in `docs/build/README.md` (Xcode and SDK, depot_tools, an acquired `.local/chromium`)
- CMake 3.20 or later
- Homebrew `openssl@3` 3.2 or later. You can set `OPENSSL_ROOT_DIR` to use another prefix.

Record `git rev-parse HEAD` and `sw_vers` with the results.

1. **Helper unit checks.** These need no browser.

   ```sh
   B=.local/native-auth-check
   cmake -S native/auth -B $B -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_OSX_ARCHITECTURES=arm64 -DOPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"
   cmake --build $B -j4
   ctest --test-dir $B --output-on-failure
   otool -L $B/surf-auth-service
   ```

   Expected results:
   - `ctest` passes 3/3. `keychain-policy-tests` runs the vault's interaction policy against a fake Keychain, including a lock right after the status check, and requires that no operation ever runs with interaction allowed.
   - `otool -L` lists only `/usr/lib` and `/System/Library` paths.

   **Vault checks, as a disposable macOS user.** Create a separate standard user for steps 1, 5 and 6 so that locking its login keychain and changing its keychain search list leave the operator's own session alone. Log in to it once so it has a login keychain. Then, as that user:

   ```sh
   $B/keychain-vault-check
   $B/keychain-vault-check --lock-test "$HOME/Library/Application Support/Surf" "$TMPDIR"
   security unlock-keychain ~/Library/Keychains/login.keychain-db
   $B/keychain-vault-check --after-unlock <profile id printed by --lock-test>
   ```

   Expected results:
   - The first command prints `PASS (decoy keychain untouched)`. A disposable decoy keychain with a same-named item was first in the search list and is deleted afterwards.
   - `--lock-test` prints `PASS`. The keychain was locked after the vault opened; Load and Save of a random synthetic secret were refused as `secret_store_locked`; and no regular file under the scan directories, existing files included, contains that secret. Record whether any unlock prompt appeared; none is expected. The scan covers the directories a Surf profile and the helper write to. Create the Surf one first by launching Surf once if it does not exist yet.
   - `--after-unlock` prints `PASS`: the item saved before the lock loads unchanged and is then erased.
   - No Keychain prompt of any kind is expected. Record any that appears and which binary it named.

2. **Build.** Run `python3 scripts/surf.py build --target mac-arm64`.
   - It must finish with `Built: …/Surf.app/Contents/MacOS/Surf`.
   - In `surf-provenance.json`, `auth_helper_sha256` must not be null.
   - In `surf-runtime-manifest.json`, the entry `Surf.app/Contents/MacOS/surf-auth-service` must have that same sha256.

3. **Package and install.** Use the DMG script from PR 2 (`build/macos-package`, reviewed head `c8bf78b`; see `macos-packaging.md` there). Run `package`, then `check-install`.
   - The helper is part of the bundle inventory the packager checks, so a DMG without it, or with changed bytes, is refused.
   - After installing, confirm the helper is present:

     ```sh
     ls -l ~/Applications/Surf.app/Contents/MacOS/surf-auth-service
     shasum -a 256 ~/Applications/Surf.app/Contents/MacOS/surf-auth-service
     ```

     The hash must equal `auth_helper_sha256`.

4. **Helper launch from the installed app, without a broker.**
   - Start the installed Surf with a fresh profile, open the account dialog from the native account footer and check sync status.
   - Expected: "History stays on this device…" (`local_only`, `broker_not_configured`).
   - This proves the installed browser found and launched the bundled helper. A missing or unsafe helper shows `account_helper_missing_or_unsafe` instead.

5. **Normal account flow using the Keychain.** This needs a broker. Quit Surf.
   - Put the operator-supplied `SurfAuthConfig.json` (format in `native/auth/docs/broker-wire-v1.md`; it holds endpoints, not credentials) in the profile directory, `~/Library/Application Support/Surf/Default/`.
   - Relaunch Surf and turn sync on in the account dialog.
   - Sign in. The system browser opens the broker, then shows "Return to Surf to continue."
   - Confirm the dialog reports signed in with keys ready.
   - Check that the item exists, without printing its value:

     ```sh
     security find-generic-password -s org.surf.NativeAccount.v1
     ```

     Expected: exit 0. Do not use `-w` or `-g`. That exit code only shows that an item exists.
   - Quit and relaunch Surf; it must still be signed in.
   - Sign out. Expect `remote_revocation` to be `confirmed` or `unconfirmed`, and the dialog to show signed out.
   - No Keychain prompt is expected. Record any that appears: which binary asked, and when.

6. **Locked Keychain in the installed app.** Run this as the disposable user from step 1, before step 5's sign-out or after signing in again.
   - Quit Surf, lock the login keychain (`security lock-keychain ~/Library/Keychains/login.keychain-db`), relaunch Surf, and open the account dialog.
   - Record what the dialog shows. Expected: "History stays on this device. Unlock your login keychain to continue." (`secret_store_locked`).
   - Record whether an unlock prompt appeared. None is expected.
   - The file-based check for a plaintext fallback is step 1's `--lock-test`, which uses a synthetic secret. Do not search for real account values.
   - Unlock the keychain, reopen account status, and confirm the existing sign-in still works without signing in again.
   - Then check the item for this profile, with output suppressed:

     ```sh
     P="$HOME/Library/Application Support/Surf/Default"
     ID=$(printf %s "$(cd "$P" && pwd -P)" | openssl dgst -sha256 -binary | openssl base64 -A | tr '+/' '-_' | tr -d '=')
     security find-generic-password -s org.surf.NativeAccount.v1 -a "$ID" >/dev/null 2>&1; echo $?
     ```

     Expected: `0`. That only shows the item exists. The account id is the unpadded base64url SHA-256 of the canonical profile path, the same id the helper uses.

Do not include tokens, the vault contents, `-w` output or account credentials in any report.

Report:
- the source commit and the provenance `build_id`
- the result of each step
- the first step that failed, with its error code

Live two-platform sync is accepted separately (#41).
