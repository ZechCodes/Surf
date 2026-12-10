# Privacy and recovery decision

Decision recorded 2026-10-18 from the user's coordinator-thread reply (message 914), relayed on task #4 in comment `tc-01M57RQ3Z48FQ984BCSFQ0T1W6`. These choices are settled; implementation and numerical resource limits still require technical review.

## Selected policy

Use opt-in end-to-end encrypted history, off by default; local browsing/history works without an account. Upload new normal-mode visits only, with a separate explicit existing-history import. Recover with another approved device or a saved random recovery code plus account sign-in. Retain local and synced history until explicit deletion. Downloaded history stays available offline, including after process/device restart, expired sync lease or missing/invalid time calibration. There is no automatic age eviction, quota eviction or time-based visibility gate in the selected mode.

| Decision | Recorded value | Source/status |
| --- | --- | --- |
| History encryption | E2EE for enabled history sync; never plaintext fallback | User accepted |
| Recovery | Approved-device pairing or saved recovery code; no server escrow | User accepted; loss of all devices and code remains unrecoverable |
| History retention | Until explicit deletion, locally and remotely | User selected; supersedes proposed 90 days |
| Downloaded offline history | Available without internet or fresh time authority, including restart | User selected; supersedes strict expiry hiding |
| Clear-crossing unsent visits | Durable encrypted local quarantine; no automatic publication; discard or local-only recovery | Technical anti-resurrection design; concrete UX integration remains to validate |
| Quarantine lifetime | Until explicit discard/local clear; no age timer; durable `sync_eligibility=never` after local recovery | Follows selected retention; report local disk pressure, never silently purge |

Until-delete is a lifetime rule, not unlimited storage. Cloud admission is finite and stops before recovery/deletion reserves are exhausted. Existing local/downloaded history remains readable and queued writes remain durable at quota; no timer or silent truncation is substituted. The [storage ADR](storage-adr.md) gives personal-use sizing, warnings and capacity recovery choices. Local disk exhaustion must be surfaced without falsely acknowledging capture or discarding existing data. A paused/full cloud account does not make local capture unlimited either.

A disconnected device cannot learn remote deletion, clear, account deletion or revocation. It may display its last downloaded copy until reconnect. Once a delete/clear is authenticated, apply the local visibility barrier and remove affected replica/search/cache copies before further access; reconcile outbox separately. Revocation blocks future service access, not previously downloaded local copies. Disabling sync is not deletion. Keeping history longer increases exposure on a compromised endpoint. No server-readable mode or password-derived content-key fallback is selected.

## Trust and key storage

The sync server sees account/device identifiers, public keys, collection/schema, entity/operation IDs, record sizes, request times/IP addresses, server ingestion times, sequence, generation, key versions, deletion and pairing activity. It cannot see URL, title, visit time, redirect chain, conversation text or artifact locator. Fixed bucket padding (optional future capability) can reduce size leakage; v1 does not claim traffic-analysis protection or anonymity.

Each collection uses independent random 256-bit epoch keys; no server-side plaintext copy. Each device owns Ed25519 signing and X25519 wrapping keys. A trusted device roster records public keys, enrollment signatures, revocations and version. The first device pins its own account root/recovery public identity; later devices obtain that trust anchor through pairing or the recovery code, not an unauthenticated server roster. Server storage encryption is additional protection and not a substitute for E2EE.

Desktop keys and refresh credentials go into OS-protected storage (Linux Secret Service/keyring; macOS Keychain; Windows protected credentials). On a system without an unlocked supported key store, sync stays locked: do not write plaintext key files, environment variables, logs, renderer storage or browser preferences. Keep keys in the privileged client process with a narrow IPC API; page JavaScript and extensions receive none. Local history itself needs OS disk protection; E2EE does not claim to encrypt every local browser database. The quarantine specifically encrypts its contents with a device-local vault key and keeps its status/provenance transactionally durable.

## Account authentication and pairing

Use an external OIDC authorization-code + PKCE login through the system browser; select the provider in #8 without changing the account/crypto boundary. Validate issuer, audience, expiry, state and nonce. Server derives a private routing name from authenticated issuer/subject (keyed HMAC), never from a client-supplied account path. Explicit initial enrollment creates a new random account incarnation and first device after fresh authentication. Routine sync must never auto-create an account when the object is empty/deleted.

Server-issued access tokens live five minutes and bind account incarnation, device and audience; rotating refresh tokens are hashed at rest with reuse detection. Every request checks the authoritative device/account state inside the account Durable Object, so revocation does not wait for JWT expiry. Authentication provider access does not confer data decryption. Enrollment, revoke, recovery change and account deletion require recent reauthentication (≤5 minutes).

**Implementation gate retained from review:** the sequence below does not yet define the exact return fingerprint/transcript by which the new device authenticates the approving account root. The new-device QR alone cannot supply that return trust anchor. Before #9 acceptance, specify out-of-band verification of the approving root, whether the one-use secret remains hidden from the server, and authenticated roster/root transitions. A server-provided signer plus a substituted self-consistent roster is insufficient; HPKE base mode supplies no sender authentication by itself. These are unresolved transcript/integration requirements, not properties proven by the data-envelope fixture.

Pairing sequence:

1. New device signs in, generates local keys, and displays a QR containing account ID, new device ID, signing/wrapping public keys, random 256-bit one-use pairing secret and nonce. A 10-minute pending enrollment is not an authorized device and cannot read history.
2. Existing approved/unlocked device scans and checks the same account; user confirms both device names and a fingerprint. Approval signs the full enrollment transcript (including expiry and both keys). Never trust a server-substituted public key without this out-of-band check. Manual fallback compares the full fingerprint; a short numeric code alone is not a key-authentication scheme.
3. Existing device encrypts the current and still-needed historical collection keyring to the new X25519 key using a reviewed HPKE implementation: RFC 9180 base mode, DHKEM(X25519, HKDF-SHA256) / HKDF-SHA256 / AES-256-GCM; bind account/device IDs and transcript hash as info/AAD. The device signature authenticates the sender. Server atomically consumes the invitation and registers the approved device; replay fails.
4. New device verifies the pinned roster and transcript, unwraps keys into OS storage, fetches checkpoint, then may sync. Pairing cannot occur solely by loading a replicated record.

Use a maintained, audited HPKE implementation and [RFC 9180 test vectors](https://www.rfc-editor.org/rfc/rfc9180.html); this design does not implement HPKE from scratch. The executable envelope vector covers data AES-GCM/signatures only, not pairing.

## Recovery and loss

Generate a 256-bit random recovery secret on an unlocked approved device; display an encoded printable code with checksum and require a save/verification step. Never send the secret to the server. HKDF-SHA256 with account ID as salt and distinct info strings `surf-recovery-wrap-v1` and `surf-recovery-sign-v1` derives a wrapping key and Ed25519 recovery signing seed. Store only the recovery public key and AES-GCM-encrypted keyring server-side, versioned and signed by an approved device. AAD binds account incarnation, recovery bundle version and keyring version. Random nonce per bundle rewrite; maximum one million rewrites before replacing the recovery secret.

Recovery requires both account reauthentication and possession of the secret: server issues a single-use five-minute challenge binding account, candidate device keys, recovery version and nonce; the candidate signs with the derived recovery key. It locally decrypts the bundle, verifies integrity and installs keys. Server checks proof, consumes challenge and enrolls the new device atomically. Account sign-in or password reset alone cannot unwrap the bundle. Recovery code alone is insufficient to retrieve the bundle through the API, but a stolen code plus a copied bundle exposes included keys.

After recovery, show all enrolled devices and offer revocation; rotate the recovery code and current write keys. Losing all devices **and** the code makes encrypted history unrecoverable. Offer explicit destructive 'Reset encrypted sync' that creates a new account incarnation/stream/keyring and empty replica, never a covert key reset that makes old ciphertext look recovered. Local-only history remains locally available under its own policy; do not auto-import it.

## Revocation and rotation

Revoke first: account object disables the device, refresh tokens, invitations, snapshots and ongoing paginated reads. Each page rechecks revocation. Set encrypted writes to `rotation_required`; an authorized unlocked device generates the next collection keys and wraps them only for remaining approved devices plus the current recovery bundle. Commit new write-key version, signed roster version and complete wraps atomically using a CAS; two rotations racing cannot split the roster. If no unlocked device is available, writes remain paused until recovery. Old-version outbox creates remain durable and can be re-encrypted with a new op_id only after checking the old receipt and confirming the entity wasn't accepted/deleted; deletes/clear do not require a content key. This key-version change is not a history generation change.

Old keys remain available to authorized devices while current records need them. Re-encrypt live records with normal CAS replacements in bounded batches; a deletion concurrent with rekey wins and cannot be recreated. Retain old verification public keys for provenance of existing signed records; revocation blocks new writes, not verification of historically accepted ones. At completion compact obsolete ciphertext and drop obsolete key wraps when no live record/log/checkpoint depends on them. Rotate after suspected compromise or one million encrypted operations, whichever comes first; periodic rotation may also be chosen.

Revocation cannot erase previously downloaded plaintext or make previously copied ciphertext/keys unreadable. A stolen recovery secret requires replacement; changing only device wraps is insufficient. Current-key rotation protects future data, not past copies. Routine rotation does not provide forward secrecy for a fully compromised endpoint.

## Deletion, backups and AI sharing

Clear history removes the synced collection and its server ciphertext copies, preserves the generation fence and minimal receipt, and instructs clients to remove replicated history/search/derived caches. It does not sign devices out. Exact deletion affects known visit IDs, not a permanent URL block. Derived summaries/artifacts are independent collections: v1 history clear does not falsely promise cascading AI-content erasure. Before enabling derived collections, specify provenance-based deletion and explain separately retained user-authored content.

Account deletion disables access first, erases records/logs/snapshots/key bundles/device credentials, cancels alarms and invitations, and retains only the minimum denied-incarnation/routing marker required to reject old tokens. No URLs, ciphertext or decryption keys belong in that marker. A new sign-up gets a new incarnation; old tokens never map to it. Logical deletion is immediate; bounded physical cleanup runs to completion with retries. Cloudflare recovery storage can retain deleted bytes during its recovery window; do not promise immediate forensic deletion. No app-level backup/PITR restoration of history is allowed in v1 because restoring old tombstones/epochs could republish deleted content. Infrastructure corruption recovers to a new empty stream after explicit user confirmation, not an old history snapshot. The [ADR](storage-adr.md) records this limit.

The sync service has no inference plaintext access. A future inference service requires a separate user action showing exact selected content, destination/model, purpose and retention. Client decrypts only that selection and submits it under a scoped, expiring job authorization; it never sends the master key, whole keyring, silent history feed or recovery secret. Sync consent is not AI consent. Replicated agent-run records are passive display data; scheduling, browser control permissions and tool execution require independent authorization. Untrusted page text is data, not an instruction to share more content.

## UX state/copy requirements

| State | Meaning/copy constraint |
| --- | --- |
| Off / local-only | 'History stays on this device.' Enabling is explicit, not implied by sign-in. |
| Connecting | Authentication/pairing/handshake pending; no upload before opt-in and keys. |
| Syncing | Pending durable operations or catch-up; no promise about other devices' progress. |
| Synced | This device has no unresolved outbox work and applied a server head. Other devices may be offline. |
| Offline queue | 'Saved here; waiting to sync.' Deletes: 'Removed here; removal from other devices is pending.' |
| Paused | Transport paused; remote history remains unless explicitly deleted. |
| Auth required | Reauthenticate; avoid asking for a recovery code when only access token expired. |
| Locked keys | 'Unlock this device to sync' or explicit recovery when keys are absent; never plaintext fallback. |
| Refreshing replica | 'Refreshing synced history; queued visits are preserved.' Existing downloaded history remains available unless a learned delete/clear requires removal. Lease/cursor expiry is not history expiry. |
| Clear crossed offline queue | **Proposed:** 'History was cleared on another device. Review unsynced visits kept on this device.' Hidden durable quarantine survives restart; no automatic publication. |
| Service/integrity error | Local history stays usable; preserve queue and report stable non-sensitive code. |
| Revoked | Stop service reads/writes and new sync application; previously downloaded local history remains available. Require explicit new pairing for sync. |
| Cloud capacity reached | 'Saved on this device; cloud sync is full.' Keep local history and queue, show used/limit values, retry after capacity changes; never suggest automatic age deletion. |

The review/quarantine state is durably persisted before deleting any outbox row; restart, reconnect, sign-in and checkpoint completion cannot move it back into upload eligibility. Quarantine has no automatic expiry under the selected policy. Show its size and explicit discard/local-clear controls; local disk limits are visible failures, not silent data loss. UI must distinguish discarded old replicated copies from preserved never-confirmed local captures.
