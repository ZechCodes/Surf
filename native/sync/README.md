# Desktop history sync client (#37, under #10)

This is a portable C++20 client for opt-in browsing-history sync. It speaks protocol v1:

- `docs/sync/protocol-v1.md` (#4)
- `docs/backend/api.md` (#8, at ef4a22f)

It does not depend on the browser, OS, network library or key store. Linux and macOS build the same sources. Only the three port realizations differ.

| Port | Realized by | Responsibility |
| --- | --- | --- |
| `History` | `StoreHistory` (`store_history.cc`) over the #7 `surf::history::Store` | Durable outbox, replica, cursor, tombstones. Every call runs on the history DB sequence. |
| `Account` | `HelperAccount` over the #9 helper's JSON actions | `status`, `seal_history`, `seal_committed`, `open_history`. Keys never leave the helper. |
| `Transport` | Platform code | Authorized POST of an exact JSON body. It owns the token, so the client never sees one. |

## One `Client::Sync()` round

1. **Bind the authority.**
   - Read the helper `status`.
   - Pass `{binding, fence = authority_generation, history generation, enabled = status=="ready"}` to `Store::SetAuthority`.
   - The Store refuses a different account, stream or device, or an older fence. The client never relabels.
   - If the helper is not ready, the result is `disabled` and nothing uploads.
2. **Refence and seal.** This step works offline.
   - The helper bumps its fence on every credential or consent change.
   - Intents that are still unsealed and match the same binding and history generation move to the current fence.
   - Each pending intent is sealed by the helper. The Store commits the exact bytes, and only then does the client confirm `seal_committed`.
3. **Handshake.** The client sends its own `/v1/handshake` through the Transport. It checks:
   - the account and stream match;
   - every capability is present;
   - `retention_mode == "until_delete"`, `offline_read` is set, and `expires_at` is null;
   - the cursor is at or above `min_cursor`.
4. **Push.**
   - Batches hold at most 100 operations and 1 MiB, and a clear always travels alone. The bytes sent are the exact stored wire bytes.
   - Results must come back in input order with the same `op_id`s.
   - `accepted`, `duplicate` and `already_deleted` are acknowledged in one transaction.
   - `rejected` operations stay queued, and their codes are reported in `held`.
   - A clear is only resolved by the pulled control event (`LearnClear`).
5. **Pull.**
   - The client follows `page_token` and checks the stream and that `seq` ascends.
   - Every data, delete or clear operation is verified with `open_history`, which checks the signer, header and AEAD, before it is applied.
   - Each page's changes and its cursor CAS go into one transaction.
   - Redacted events are skipped.
   - A foreign account or stream returns `integrity_error`. An unknown collection returns `unsupported_type`. Any expiry returns `policy_conflict`.
6. **Ack.** The client sends `/v1/ack` with the durably applied cursor, which also renews the lease.

`Report.state` is one of `synced`, `offline` (no HTTP response), `retry` (429/503 with `retry_after_ms`), `disabled`, `not_enrolled` or `stopped` with a fixed `code`. Pacing is the scheduler's job: `BackoffMs(attempt, uniform, retry_after_ms)` gives exponential backoff with full jitter, capped at 5 min, and Retry-After wins when it is longer. In the report, `applied`, `deleted` and `cleared` count verified events handed to the Store, including this device's own events echoed back. The Store treats an echo as a no-op.

## Tests

- **Unit tests:** `cmake -S native/sync -B out && cmake --build out && out/sync-tests`. These use in-memory fakes for all three ports.
- **Two-client integration:** run `tests/sync/prepare.sh` and then `tests/sync/run.sh`.
  - `prepare.sh` extracts the pinned #7 (c8eb0f0), #9 (c0bd192) and #8 (ef4a22f) sources into the ignored `.local/sync-it`, then builds them.
  - `run.sh` starts the production worker bundle in Miniflare, an isolated GNOME Secret Service, and two labelled devices. Each device has its own helper profile, SQLite history DB, device id and fixture JWT.
  - Every native call is a fresh process.
  - The test covers a visit arriving, offline changes (capture, delete, re-login fence bump) catching up, and the deletion persisting across offline and reconnect cycles.
  - Replay from a clean checkout:
    ```sh
    tests/sync/prepare.sh && tests/sync/run.sh   # prints {"status":"passed",...}, exit 0
    ```
  - Committed evidence is in `native/sync/evidence/`:
    - `two-client.log` is the passing run.
    - `control-refence-disabled.log` and `control-remote-delete-dropped.log` are negative controls. Each one fails the same test when Refence or remote-delete application is disabled in an untracked copy.
  - Credentials are fixture JWTs signed by a key generated in that process. No production credentials or deployment are involved.

## Remaining browser hookup (behind the #7 and #9 acceptance)

The live browser integration stays held until the #7 and #9 reviews are accepted. To wire it up:

1. **An authorized sync call in the helper.**
   - The helper holds the access token and refreshes it. Today it exposes no generic authorized POST.
   - Add a narrow action, for example `sync_call {path, body}`, allowlisted to `/v1/handshake|push|pull|ack`. It should return `{status, body, retry_after_ms}` and map transport failure to `network_unavailable`.
   - Realize `Transport` with `surf::RequestAccountAction`.
   - Alternative: let the browser obtain short-lived tokens. That needs a #9 decision, so it is not assumed here.
2. **The `History` realization in Chromium.**
   - `StoreHistory` takes the `ChromiumHistory` `Store`, its `ChromiumDatabase`, and `Run = ChromiumHistory::Run`. `Run` provides the savepoint, the notification batch and `CommitSurfChanges`.
   - Use `Decoder = DecodeVerifiedRecord` (chromium_history.cc), which applies the GURL canonical and sensitive-URL checks that the portable `DecodeVisit` does not.
   - Every port call must run on the HistoryBackend task runner.
3. **`HelperAccount::Call`.** Bind it to `RequestAccountAction`. That call is asynchronous today, so either run `Sync()` on a sequence that may block on the helper reply, or split the round at each helper call.
4. **The scheduler.** It runs a round:
   - after capture or delete (debounced);
   - on network-change and online events;
   - on a timer, with `BackoffMs` on `offline` and `retry`.

   It stops on `stopped`, then surfaces `reauthentication_required`, `upgrade_required` or `resync_required` through the #9 account UI.
5. **GN registration and macOS.**
   - Add `native/sync/*.cc` to the same GN target as the #7 sources.
   - macOS needs a Keychain realization of the #9 helper vault. The sync sources are unchanged.

## Out of scope / known gaps

- **Checkpoint and resync.** A cursor below `min_cursor`, a 410 response, or the floor a clear raises all stop with `resync_required`. The replica and outbox are kept, and staged checkpoint import is a follow-up.
- **`revision_conflict` rebase.** A conflicted replace stays held. The rejection code is reported.
- **Fence change, unsealed vs sealed.** In the two-client run, W was still *unsealed* when device B's helper session changed (the re-login bumped the fence from 5 to 6). Refence covers only that case. Y and the delete of X had already been sealed under fence 5 and were waiting for acknowledgment. They uploaded unchanged, because the backend does not see the local fence. Recovering an operation that is already sealed and waiting for acknowledgment, across a helper change that invalidates it (sign-out, rebinding, a revoked device, rotated keys), is a separate #9 dependency for the browser integration under #10. This client does not attempt it.
- **Helper seal journal.** If the Store fails to commit a seal, the helper journal entry is kept, so a retry with the same intent returns the same bytes. If `seal_committed` cannot be confirmed after the Store commit, the round reports `seal_commit_unconfirmed`, and the journal entry stays until the helper's 128-entry cap is reached.
- **Opaque storage of future collection types.** Unknown collections stop the round (`unsupported_type`) instead of being acknowledged past.
- **Production credentials, deployment and live browser wiring.**
