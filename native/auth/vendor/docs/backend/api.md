# Backend API v1

All routes are JSON POST, with `Authorization: Bearer <broker access token>` and `Content-Type: application/json`. Responses are `Cache-Control: no-store`, contain a random request ID, and never echo credentials or error input. TLS terminates at Workers. The DO binding must remain private to this gateway/trusted deployment operators. No browser cookies or CORS authorization are used.

Maximum request: 1,048,576 UTF-8 bytes, streamed with a hard cap. Parser rejects duplicate keys (including escaped aliases), invalid UTF-8, lone surrogates, unsafe numeric values and nesting over 12. Operations reject unknown fields and must satisfy the imported signed schema plus semantic checks. Integer sequence/generation strings retain full signed-SQLite precision through BigInt and SQL text casts. Canonicalization is RFC 8785 over the constrained wire domain: ASCII schema keys, safe integer numeric fields, integer strings for sequence/generation, no floating-point payload metadata. [Transport types](../../backend/cloudflare/src/types.d.ts) define the enabled collection union; reserved future collections are rejected and cannot execute jobs or commands.

The server verifies Ed25519 signatures over canonical unsigned operations, including the encrypted envelope. It checks canonical unpadded base64url, nonce/tag sizes, suite/version and 65,536-byte complete-operation limit. It cannot decrypt or certify URL/title semantics or GCM authentication; those are client verification gates. No history plaintext field is accepted. E2EE client keys never enter the Worker.

## Sync routes

| Route | Request | Result / enforcement |
| --- | --- | --- |
| `/v1/handshake` | `{protocol:1,device_id,read_schemas:{"history.visit":[1]},write_schemas:{"history.visit":[1]},capabilities:[...]}` | Account/stream/generation/head/floor, selected until-delete/offline policy, active key/roster, device roster, this device's encrypted wrap/approval proof, latest signed rotation, usage/limits and 80% capacity warnings. Persists negotiation without extending lease. |
| `/v1/push` | `{protocol:1,operations:[signed operation...]}` | 1–100 sequential per-operation transactions. Clear must stand alone. `accepted`, `duplicate`, `already_deleted`, or `rejected` in input order; head and generations. Body/framing failure rejects before any operation. Signature/conflict/admission failures are per-operation. Unexpected transaction failure may follow earlier committed operations: retry exact bytes. |
| `/v1/pull` | `{cursor:{stream_id,seq},limit?:1..500}` or `{page_token,limit?}` | Fixed head, scanned cursor, events, `has_more`, optional authenticated ten-minute continuation. Enrolled, negotiated, unexpired lease required. Default limit 100. Limits apply to response bytes as well as rows. |
| `/v1/ack` | `{cursor:{stream_id,seq}}` | Rejects advance beyond contiguous issued progress or rollback below prior acknowledgement. Renews lease for 30 days; client asserts durable local application. |
| `/v1/checkpoints` | `{}` | One persisted recovery session/copy for the account, bound to device/stream/generation. Exact retry returns same ID/deadlines. Expired enrolled devices may recover. Another device gets `snapshot_busy`. |
| `/v1/checkpoints/{id}/page` | `{after:""}` initially, then issued entity ID | At most 500 records and 1 MiB, nested operation JSON, immutable first ingestion and null expiry. Keyset scan cannot jump past issued progress. |
| `/v1/checkpoints/{id}/tail` | `{cursor:H}` then issued tail cursor | Requires complete snapshot. First call fixes T. Restricted recovery can issue only through T, with an explicit empty-tail transition. Late writes wait for ordinary pull. |
| `/v1/checkpoints/{id}/complete` | `{applied_cursor:T}` | Requires final snapshot and tail issued through exactly T. Saves ack/lease plus latest bounded receipt and logically releases copy. Exact retry returns original result without renewal. |
| `/v1/diagnostics` | `{}` | Account-authorized aggregate reservation usage, SQLite allocation size, cleanup state and stable error counters only. No operations, identifiers, tokens or history. |

Required capabilities: `history.visit@1`, `delete@1`, `clear@1`, `checkpoint@1`, `envelope.aes256gcm@1`, `history.until-delete@1`, `history.offline-read@1`. Unsupported major/policy rejects with 426; client keeps local data and outbox. Unknown type/schema rejects with 422; hold that intent rather than guessing or dropping it.

Operation/CAS rules are the immutable [protocol baseline](../sync/protocol-v1.md). Receipt/digest checks precede new capacity admission after authoritative authentication. Delete wins over all revisions, including an as-yet-unseen entity within the identity pool. Repeated deletion of an existing guard allocates no event/receipt. A changed signed body under a retained op ID is rejected. Clear advances generation, publishes its signed old/new-generation control and moves the cursor floor to just before that control; older cursors must checkpoint. The latest clear receipt is retained until the next clear. Repeated clears coalesce that fixed control slot.

History and tombstones never expire by age. Ordinary log copies can be compacted after 30 days while live records and current-generation receipts/guards remain. Explicit deletion hides all old payload copies on every read immediately; bounded scrub jobs remove stored obsolete ciphertext. Clear logically hides the old generation immediately and freezes new mutation admission while old rows are reclaimed. It does not disable clear/revoke/account deletion. Delete intents during clear reclamation return `cleanup_in_progress` and remain queued. Recovery replacement cannot start while any prior copy row remains.

Recovery idle deadline is 600 seconds from creation/new contiguous progress, absolute deadline seven days from creation. Duplicate pages/creation/polls do not extend either. Explicit delete/clear invalidates active recovery, and revocation disables fresh requests immediately. Rate rejection never renews recovery. Expiry discards only transfer resources. Completion receipt expiry does not erase history. A persistent service-clock high watermark prevents backwards clock movement from extending operational authority; local history visibility never uses that clock.

## Lifecycle routes

Exact signing transcripts are in [authentication](authentication.md). Enrollment is never inferred from a bearer claim.

| Route | Payload / action |
| --- | --- |
| `/v1/bootstrap` | Explicit opt-in first-account self-signed device/root setup; random server account and stream IDs. Empty subject mapping only. |
| `/v1/devices/challenge` | Candidate device/keys/nonce and candidate proof; single-use ten-minute transcript. |
| `/v1/devices/approve` | Signed lifecycle payload `{challenge:<exact issued transcript>,wrapped_keyring}` from an active device. |
| `/v1/devices/revoke` | Signed lifecycle payload `{device_id}`. Preserves public verification key, blocks access and pauses encrypted writes pending rotation. |
| `/v1/keys/rotate` | Signed lifecycle payload `{key_version:<next>,wraps:{<every active device ID>:<opaque bundle>},recovery_bundle}`. Atomic roster CAS. |
| `/v1/recovery/configure` | Signed lifecycle payload `{recovery_version:<next>,signing:<public key>,bundle}`. Invalidates pending challenges. |
| `/v1/recovery/challenge` | Candidate proof plus fresh account auth; five-minute transcript. |
| `/v1/recovery/enroll` | `{challenge_id,signature:<recovery signature over entire issued transcript>}`. Returns encrypted recovery bundle and rotation requirement. |
| `/v1/recovery/bundle` | Registered device, fresh `surf:sync` auth and current device/recovery dual proof. Returns the version-bound encrypted recovery bundle without enrollment, another slot or persisted receipt; see [exact transcript and stale/expired continuation](authentication.md#registered-device-bundle-continuation-26). |
| `/v1/account/delete` | Signed lifecycle payload `{confirm_account_id}`. Denies access, schedules erasure, retains denied mapping. Repeat deletion is terminal success. |

## Error and queue contract

401: reauthenticate. 403: wrong/unknown/revoked/deleted binding. 409: generation/key/CAS/capacity/cleanup conflict. 410: expired transfer or cursor/lease requiring checkpoint; `recovery_proof_expired` requires a new authorized bundle proof, not reenrollment. `recovery_binding_changed` (409) requires current handshake versions and new dual signatures. 413: size/batch bound. 422: unsupported/invalid operation shape. 426: upgrade/handshake/policy requirement. 429: rate or pinned-tail backpressure with Retry-After. 503: unavailable/configuration/transaction failure. Stable error bodies contain only code, status via HTTP, and request ID. Push exposes per-operation codes under HTTP 200 for expected semantic rejection.

All capacity/conflict/retry failures preserve the client's exact outbox bytes. After a clear, the client must persist the generation floor and quarantine ambiguous old-generation creates instead of relabeling them or minting new IDs. A selected-mode downloaded replica stays available offline, including while checkpoint completion retry is pending. Apply authenticated delete/clear barriers to visible, search and staging state before further reads; native atomicity and durable acknowledgements are independent client gates. `already_deleted` is terminal acknowledgement, not a request to retry with a new op ID.
