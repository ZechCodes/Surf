# Browser and history integration

The dedicated `patches/chromium/0005-surf-account.patch` only adds four files:

* `chrome/browser/surf/account/surf_account_client.h`
* `chrome/browser/surf/account/surf_account_client.cc`
* `chrome/browser/ui/views/surf/surf_account_dialog.h`
* `chrome/browser/ui/views/surf/surf_account_dialog.cc`

#6 owns the shared registration and footer. Add these sources to the existing
browser UI target (relative paths there: `../surf/account/surf_account_client.*`
and `views/surf/surf_account_dialog.*`). They use existing dependencies
`//base`, `//chrome/browser/profiles:profile`, `//ui/base`, `//ui/gfx`, `//ui/views`
and the containing browser UI target. No new OpenSSL/libsecret linkage enters
Chromium. Call `surf::ShowAccountDialog(Browser*)` from the native account footer.

Build `native/auth` with CMake, stage `.local/native-auth/surf-auth-service` as
`$root_out_dir/surf-auth-service` through a declared GN copy/data dependency, and
include it in runtime_deps before capturing the successful-build inventory. The
helper source manifest, ELF hash and `ldd` dependencies are recorded with this
handoff. Packaging must verify that ELF and its system runtime requirements.
The test drivers and synthetic credentials must never be packaged.
On macOS the same wrapper-built helper is GN `bundle_data` of the app, at
`Surf.app/Contents/MacOS/surf-auth-service` (the browser's `DIR_EXE`); see
`docs/build/macos-sync-helper.md`.

The browser resolves only `base::DIR_EXE/surf-auth-service`, requires a regular
executable owned by the current user or root without group/other write bits,
and does not search PATH. Argument vector contains only `--profile` and the
absolute profile directory. A private stdin/stdout pipe carries one JSON request
and reply, maximum 1 MiB each. Reply protocol is exactly integer `1`. Stderr goes
to `/dev/null`; no bodies/tokens enter logs or shell strings. Helper suppresses
core dumps. Off-the-record profiles are refused before launch. The helper takes
an exclusive per-profile lock, failing concurrent operations as `account_busy`.
Browser worker timeout is 240 seconds; network requests have 30-second deadlines,
login waits at most 180 seconds for a callback. A dead helper/oversize/incompatible
reply fails closed. Callback uses a WeakPtr: closing the dialog discards UI
completion; it does not roll back an already submitted account mutation. The
pending signed request remains retryable. Browser exit kills a running helper.

The async privileged browser API is:

```cpp
void surf::RequestAccountAction(
    Profile*, base::DictValue,
    base::OnceCallback<void(base::DictValue)>);
```

No renderer/WebUI/extension endpoint is registered. History integration posts the
result to its DB sequence and commits against the entire intent and authority
fence. Request:

```json
{"action":"seal_history","authority_generation":7,"header":{},"payload":{}}
```

`header` contains exactly the eleven operation fields excluding envelope and
signature. Data payload is a validated history.visit object; delete/clear payload
is null. Response result contains `authority_generation`, `op_id` and
`operation_bytes`, the exact canonical signed operation. Account, stream, device
and history generation must match the pinned binding. Missing/locked keys,
consent off, known denied authority or unproven roster stop sealing. Offline
capture can seal under previously authenticated authority; this does not permit
transport to upload with expired credentials.

The helper durably journals returned bytes before replying. Retry of the same
pending intent returns identical bytes. At most 128 entries and the 512-KiB
vault cap bound the pending journal; full capacity is an explicit failure.
After **successful durable history DB commit**, send:

```json
{"action":"seal_committed","op_id":"...","operation_bytes":"..."}
```

Never send this after a failed commit. History retains committed operation IDs
and exact bytes; it must never ask the helper to reseal a committed operation ID.
No plaintext intent is an uploadable queue item. Already sealed bytes survive
same-account refresh/fence changes unchanged. Unsealed intents need same-binding,
same-generation revalidation before updating their fence; a stale pending
helper-journal entry must be reconciled with DB state first. Do not relabel an
old-account or clear-crossing intent. Sign-out retains binding and local keys,
sets consent/authentication false and increments authority generation. History
must call SetAuthority with that retained binding and disabled state, never an
empty replacement binding. Configuration/keyring failure also disables new
upload without erasing the existing account-bound queue.

`open_history` takes exact `operation_bytes`, verifies trusted historical signing
identity, header, AEAD and payload before returning plaintext. It does not require
a fresh access token: downloaded local history remains readable offline and after
sign-out. #10 remains responsible for authenticated remote event provenance,
delete/clear visibility barriers, generation reconciliation, staging/cache
atomicity, acknowledgements and quarantined local-only recovery. This helper does
not claim to implement that transport or expose secrets to history.

## Sync transport actions (#44 proposal)

The browser's sync client never holds the access token or the endpoint. It asks
the helper for four fixed backend requests. Each maps to one fixed POST route
inside the helper; there is no path parameter.

| Action | Route | Request fields besides `action` | Result |
| --- | --- | --- | --- |
| `sync_handshake` | `/v1/handshake` | `authority_generation` | the verified handshake response |
| `sync_push` | `/v1/push` | `authority_generation`, `operations`: 1–100 exact `operation_bytes` strings | the backend push response |
| `sync_pull` | `/v1/pull` | `authority_generation`, `request`: `{"limit":1..500,"cursor":{"stream_id","seq"}}` or `{"limit","page_token"}` | the backend pull page |
| `sync_ack` | `/v1/ack` | `authority_generation`, `cursor`: `{"stream_id","seq"}` | the backend ack response |

Before any network I/O every action requires, in order:

1. a binding and device id (`not_enrolled`);
2. consent, authentication, keys and confirmed recovery, and no
   `integrity_blocked` (`sync_unavailable`);
3. `authority_generation` equal to the current one (`stale_authority`), so a
   request from before a pause, sign-out or fence is refused;
4. the exact field set (`unknown_fields`/`missing_field`), the bound stream id
   for cursors (`wrong_account`), and for push: canonical bytes
   (`invalid_operation`), the bound account and stream, this device's id
   (`wrong_device`) and a valid signature by this device's key
   (`invalid_signature`);
5. `Authorized("surf:sync")`.

The request then goes through the same `Call` as lifecycle requests: 401 sets
authentication false and fences, and 403 also withdraws consent and fences.
`sync_handshake` runs the existing verified `Handshake()`: a binding, policy or
roster mismatch sets `integrity_blocked` and fences, and only the `handshake`
action can clear it. Other statuses become `authority_conflict` (409),
`proof_expired` (410), `unsupported_request` (422), `upgrade_required` (426),
`rate_limited` (429) or `service_unavailable`. A failed connection is
`network_unavailable`. `Retry-After` is not returned; the client uses its own
backoff. These actions never read or change the seal journal.

`native/auth/tests/sync_actions.mjs` covers these actions against the accepted
backend.
