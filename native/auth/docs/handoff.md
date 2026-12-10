# Task #9 implementation handoff

2026-10-19. Native Linux account implementation is ready for integration/security
review. **Integrated browser launch, independent security review, production
broker/device exchange and provider staging remain unvalidated.** Do not mark
production sign-in or history sync complete from this bundle. macOS is deferred.

The implementation includes OS Secret Service custody with no plaintext fallback,
account-free status, explicit sync consent/sign-in, durable bootstrap/configure,
saved-code confirmation, approved-device pairing with a return trust receipt,
device roster/revocation, key rotation, sign-out and same-candidate recovery-bundle
continuation. Browser-facing native dialog/actions use the fixed helper and private
pipes; history receives only exact signed/encrypted operation bytes or validated
plaintext on its privileged DB adapter boundary. Root changes and unproven roster
gaps stop signing; explicit current-peer reconnect restores authenticated state.

The base is accepted `58dd8b6`. Accepted backend inputs are imported byte-for-byte
from `ef4a22f2708c61a362a701e46eb747b244780c99`; identities are in
`../vendor/manifest.json`. No accepted source or evidence was edited. #6 retains
shared C++/GN/patch registration and the full browser compile. #7 retains history
storage/outbox; #10 owns transport/application barriers.

Evidence in `evidence/`:

| Evidence | Result and boundary |
| --- | --- |
| `release-build.log`, `release-manifest.json` | Release CMake helper build with source SHA-256 inventory, compiler/library versions and ELF identity. |
| `ctest.log`, `crypto-checks.log` | 34 crypto/canonicalization checks; exact accepted AES-GCM/Ed25519 envelope bytes, RFC9180 HPKE receiver vector, invalid UTF-8/duplicate decoded properties/unsafe numbers, tampering and incorrect HPKE context/key rejection. |
| `broker-checks.log` | 30 synthetic token grammar checks, including ID nonce, subject/audience and ID/access authentication-time equality. No running broker success implied. |
| `backend-integration.log` | 131 checks against accepted production Worker entrypoint in local workerd plus actual isolated GNOME Secret Service. Native process restarts for every action. |
| `adapter-compile.log` | Both browser source files pass focused syntax compilation using the pinned Chromium GN compiler flags. No full browser compile was launched here. |
| `helper-smoke.json` | Seven process checks: missing broker/local-only, duplicate key and oversize rejection, unavailable keyring/no fallback, durable sign-out marker, blocked signing and no plaintext secret files. |
| `runtime-dependencies.txt` | Dynamic library dependencies to validate in the packaged Linux target. |

The 131-check integration covers default consent off; exact bootstrap retry after
lost committed response; lost account-bound recovery configuration response;
saved-code confirmation; native encrypted push accepted by the real backend;
persisted byte-for-byte sealing retry across process restart; changed-intent and
stale-fence rejection; authenticated plaintext open; root/roster substitution;
out-of-band pairing fingerprint mismatch and tampered/replayed return receipt;
lost approval response and recovered receipt; verified peer reconnect across
rotation; recovery enrollment/bundle response loss with the same candidate;
wrong-account/expired credentials; revoked-device denial; all ten actual lifetime
device entries, including recovery after a lost response at the tenth slot;
sign-out retaining the old account binding while disabling signing; and actual
D-Bus collection locking returning `secret_store_locked`. No direct fixture SQL
insertion is used to reach the device limit. OS unlock UX is not claimed tested.

Frozen helper for staging:

* Build output: `.local/native-auth/surf-auth-service`.
* SHA-256: `ad9516300ac59820b7a8467d730b0333584e00e262e460999a1feb0fb65c135e`.
* Dedicated patch: `patches/chromium/0005-surf-account.patch`.
* Patch SHA-256: `69b7b4de528997fd1165a3151ded64487a84d798885323d9d3fb265cccd5e652`.

`git apply --check` passed against the pinned Chromium tree. Patch adds only the
four documented files; it does not race shared registration. Rebuild the helper
from the handed-off commit or stage this exact verified ELF before the GN/runtime
successful-build inventory, never afterward. Only the production helper is a
runtime dependency; test drivers must not be shipped. See `integration.md` for
source/dependency registration and `broker-wire-v1.md` for #29/#30 interoperability.

Continuation and review gates:

1. #6 integrates the four sources/footer and helper data dependency serially,
   performs the integrated build and launches the real native dialog on Linux.
   Validate missing/incompatible helper, private window exclusion, real keyring
   availability, keyboard/accessibility and callback/lifetime behavior. Closing
   the dialog currently discards UI completion; durable submitted operations
   continue until helper completion/deadline and are retried explicitly.
2. Independently review account/crypto/key-store/IPC code and manual return-ticket
   UX. Current-peer reconnect and saved-code bundle paths must not bypass root
   continuity. Old unrecoverable roster gaps remain blocked without an available
   trusted proof/bundle; no silent trust reset or destructive account reset exists.
3. #30 implements/reviews the compatible broker and explicit registered-device
   exchange. The native login config and synthetic JWT checks cannot provide it.
   Actual code flow at two ephemeral ports, callback replay/cancellation, fresh
   authentication and refresh rotation/reuse/lost-response behavior need broker
   integration evidence. Production config remains absent and local-only is honest.
4. #10 wires history authority, exact-byte transport, seal-journal reconciliation,
   clear/quarantine/provenance/cache barriers and durable acknowledgements. A
   native `ready` account is not a `synced` history state. Preserve the old bound
   queue on sign-out, capacity failure and unknown generations.
5. #27 carries external provider/broker release gates; no cloud provisioning,
   purchase, deployment, global desktop change or remote message was performed
   outside the authorized project coordination.
