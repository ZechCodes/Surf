# Account transitions and trust

All production secrets are one atomic replacement record in an existing unlocked
Linux Secret Service default collection, keyed by a hash of the canonical
profile path. libsecret never requests implicit unlock or creates a plaintext
fallback collection. Missing service, missing collection, locked item/collection,
ambiguous records and failed writes are distinct blocked states. Test keyrings
are isolated from the desktop session. Sign-out/disable first fsync a public
marker in the profile; if the keyring is locked, credential cleanup is deferred
but future sync actions remain fenced. Local content keys are retained so local
downloaded history remains readable when the keyring is unlocked. Sign-out does
not imply remote erasure, upstream logout or revocation of all devices.

Candidate Ed25519/X25519 keys and device ID commit before enrollment. Bootstrap
is an exact persisted self-signed request; response loss retries that request,
never allocates another identity. Since the backend assigns account_id, bootstrap
uses provisional random recovery authority and opaque material that is never
presented as a saved code. After receiving the root/account/stream binding, the
client derives real recovery signing/wrapping keys from a new random 256-bit
secret and the account ID, prepares the post-configuration snapshot and commits
an exact signed `/v1/recovery/configure` request. Lost configuration response is
retried through its retained lifecycle receipt. The code is shown only after
that commit, and recovery-ready requires entering the saved code again. A
backend receipt superseded by unrelated concurrent lifecycle changes is an
explicit authority conflict; native never treats that as proof of success.

The printable `SURF1` code contains version, account/stream/root/recovery-version
binding, the random secret and a SHA-256 corruption checksum. It is sensitive,
not a password. Distinct accepted HKDF labels derive the recovery signing seed
and wrapping key; AES-GCM AAD binds account, stream, root, recovery and key
versions. The encrypted bundle contains the trusted roster snapshot and all
retained history keys. Secret/code plaintext never goes to the server.

Pairing is explicit manual out-of-band transfer in this revision. The new device
receives an account anchor from an approved device, signs its candidate proof,
checks the exact issued challenge and persists a random 256-bit one-use secret.
It displays a ticket containing that challenge and secret plus its **complete
256-bit fingerprint**. The approved device receives the ticket directly and the
user compares the entire fingerprint. It verifies its pinned root/account/stream,
fresh roster/recovery version and expiry, then wraps the keyring with OpenSSL's
RFC9180 base-mode X25519/HKDF-SHA256/AES-256-GCM implementation. HPKE info and AAD
are identical canonical `surf-pair-hpke-v1` context binding account, stream,
candidate device and SHA-256 of the entire enrollment transcript. The device
signs the accepted lifecycle transcript including that ciphertext.

The return receipt contains the pre-approval trusted snapshot, exact signed
lifecycle transcript, signature and approver ID. AES-GCM authenticates/encrypts
the complete receipt using an HKDF-derived key from the one-use secret (salt
`surf-pair-return-v1`, info `return-receipt`, same domain as AAD). The secret is
never sent to the service. The new device must receive the return receipt from
the approved device, verify it under that secret, compare the persisted challenge
exactly, verify the active approving signer and unwrap HPKE. Merely accepting a
self-consistent server roster is forbidden. Consuming the local secret prevents
replay. Pending approval context and return receipt commit with lifecycle state,
so a dropped approval response can be retried and its receipt retrieved.

Recovery persists the same candidate, challenge and signed enrollment request.
After a lost enrollment response, reauthenticate that same candidate and use
handshake plus `/v1/recovery/bundle`, with fresh signatures by both current
device/recovery keys over exact current versions and a bounded proof window.
No new slot is allocated. Bundle decryption authenticates the snapshot; only the
candidate's own recorded recovery enrollment may bridge its immediately preceding
snapshot by one roster version. Every other gap blocks. Recovered writes remain
paused until explicit key rotation. Tests use the actual tenth lifetime slot.

Root identity is immutable within an account incarnation. Arbitrary root changes,
roster rollback/substitution and unexplained transitions are rejected. A learned
integrity failure durably fences signing; a later exact valid handshake or trusted
reconnect clears that fence. For a stale enrolled device, the UI supplies
Request/Approve/Finish device verification: a new secret ticket binds its existing
public keys and root, a current approved device verifies the full fingerprint
and registered active identity, and returns a signed snapshot/keyring through
HPKE plus authenticated return receipt. Historical keys cannot silently change
or disappear. This is an explicit trusted-peer reconnection, not server trust
reset. A current saved code can instead authenticate a current recovery bundle.

The backend supplies only latest lifecycle proofs. A stale recovery bundle
separated from current state by unprovided transitions cannot be promoted to
current authority. A current approved device must rotate/update the bundle or
provide the trusted reconnect receipt. If no such device/current bundle exists,
that continuation remains blocked; it does not authorize destructive reset.
No backend root-reset endpoint or full historical proof-chain fetch is invented.

Revocation records the target and pauses writes; rotation wraps a new history key
for every active device plus the recovery bundle, preserving historical keys.
It commits under the accepted roster CAS. Exact pending lifecycle bytes are
retained across response loss. Native caps encrypted operations at one million
per epoch; the backend independently enforces its own cap. Trusted historical
signing keys remain available to verify already downloaded records after revoke.

The process uses vetted OpenSSL crypto, not a new HPKE construction. The private
helper avoids BoringSSL symbol collisions and disables core dumps. In-memory
JSON buffers are ordinary process memory; OS swap/disk protection is outside
E2EE. The manual return-ticket UX, cryptographic composition, IPC, account
continuations and actual browser launch still need independent security/runtime
review before acceptance. Test success is evidence for that review, not its
replacement.
