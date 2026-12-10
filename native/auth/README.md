# Native Linux account service

Task #9 implementation for review. Account-free browsing is the default. The
native account dialog and private browser adapter compile against the pinned
Chromium headers; integrated browser launch and independent security review are
still required. Production sign-in remains blocked on the missing compatible
Surf broker/registered-device exchange (#30) and external staging gates (#27).
No test result here claims a working production broker, provider deployment,
complete history transport (#10), or macOS support. macOS sources (Keychain
vault, `store_mac.cc`) are unverified on a Mac; see
`docs/build/macos-sync-helper.md`.

Build with OpenSSL >=3.2 (HPKE API), libsecret-1 and libcurl development packages:

```sh
cmake -S native/auth -B .local/native-auth -DCMAKE_BUILD_TYPE=Release
cmake --build .local/native-auth -j2
ctest --test-dir .local/native-auth --output-on-failure
python3 native/auth/tests/prepare_backend.py
(cd .local/auth-backend/backend/cloudflare && node scripts/build.mjs)
bash native/auth/tests/run_integration.sh
python3 native/auth/tests/check_chromium_adapter.py
```

The backend preparation script extracts accepted ef4a22f read-only into this
workspace's ignored `.local` tree and reuses its installed dependencies. It never
edits accepted sources/evidence. Integration tests use a disposable DBus session,
GNOME Secret Service directories and workerd SQLite state. They start a fresh
native process for each action. Test binaries allow synthetic broker credentials
or transport bridging; these capabilities are absent from `surf-auth-service`.

Only `surf-auth-service` is packaged. The shell owner registers it as a GN data
dependency before the successful-build runtime inventory. Never copy it into a
package after integrity verification. See [integration](docs/integration.md),
[security transitions](docs/security.md), [broker wire v1](docs/broker-wire-v1.md),
and [handoff](docs/handoff.md). Exact imported source identities are in
`vendor/manifest.json`. Crypto fixtures include the accepted envelope vector and
an attributed CFRG RFC9180 X25519/HKDF-SHA256/AES-256-GCM receiver vector.
