# Local operations, deployment prerequisites and external gates

No cloud deployment, account setup, purchase, native UI or AI service is part of this assignment. There is no D1, R2, queue, inference provider, app backup or generic job execution binding.

## Tooling and reproducible local execution

Use Node 22.12+ and the committed npm lock. Production dependency is `jose` 6.2.12. Local runtime is Miniflare 4.20260730.0/workerd; Wrangler 4.151.1 builds/deploys; esbuild bundles and Prettier formats. Stable Miniflare's pinned transitive `sharp`/`undici` versions had reported advisories: explicit compatible overrides to sharp 0.35.5 and undici 7.29.1 remove those findings. The final audit is recorded in [dependency-audit.txt](evidence/dependency-audit.txt). These packages are development tooling, not bundled into the deployed Worker; no dependency source was patched.

From `backend/cloudflare`:

```sh
npm ci --ignore-scripts
npm run verify:baseline
npm test
npm run measure
npm run test:worst-case
npm run test:volume
npm run format:check
npm audit
npm run deploy:dry
```

Each test run creates isolated temporary SQLite persistence and ephemeral asymmetric issuer/device keys. It runs real gateway/DO code in workerd. Test-only fixture loading, fault injection and clock/rate controls exist only in `test/worker.js`, a different entrypoint; Wrangler always bundles `src/index.js`. The production entrypoint is also tested and rejects the test route. No test authority is embedded in deployed code. Tests don't contact an auth issuer or Cloudflare account.

For optional interactive localhost development:

```sh
npm run dev:configure
npm run dev -- --ip 127.0.0.1
```

The configuration command generates `.dev.vars` and an issuer private JWK under `.artifacts`, mode 0600, refusing overwrite. They are ignored, development-only and never provisioned as secrets. Local plan selection simulates Paid for testing; it purchases nothing. Blank shipped configuration returns 503 by design. The native client's OS-keychain rule is not weakened by the separate test issuer. Delete/regenerate the local files only with the understanding that changing its routing key creates a new local subject mapping.

## Deployment configuration and migration

`wrangler.jsonc` defines a SQLite `AccountSync` migration (`new_sqlite_classes`, tag `v1`) and private `ACCOUNTS` binding. An internal `migrations` table installs schema v1 atomically under `blockConcurrencyWhile`; restart does not reinitialize state. Future migrations must preserve account, generation, receipt and denied-incarnation fences and add a new version explicitly. Unknown future versions fail closed. Workerd rejects `PRAGMA user_version`; the real-runtime test caught this and the implementation uses a supported table instead.

Current required configuration:

| Setting | Requirement |
| --- | --- |
| `DEPLOYMENT` | `staging` or `production` outside localhost. |
| `CAPACITY_PROFILE` | Exactly `paid-v1`; not interchangeable with a Free profile. |
| `PROVIDER_PLAN` | `workers-paid`, set only after operator verifies the actual account plan/limits. This configuration assertion does not query/prove the provider plan. |
| `AUTH_ISSUER`, `AUTH_AUDIENCE` | Exact broker HTTPS issuer and dedicated Surf API audience; no upstream ID-token substitution. |
| `AUTH_JWKS` | Pinned public Ed25519 key set with 1–8 unique production key IDs. Read [authentication](authentication.md) before rotation. |
| `ROUTING_SECRET` | Random 32-byte base64url HMAC namespace key, held as a Worker secret and kept stable. |
| `PAGE_SECRET` | Separate random 32-byte base64url continuation-token key. |
| Account/domain | Existing authorized Cloudflare account, Workers Paid, approved HTTPS route/domain, scoped deploy credentials and a staging namespace distinct from production. |

Missing issuer/audience/keys/secrets, malformed key configuration, unsupported plan/profile and development issuer/key on nonlocal deployments fail closed. `workers_dev` and preview URLs are disabled, observability is disabled, and Wrangler telemetry is disabled. Provision no plaintext request/body capture at a proxy or downstream log sink.

After separately approved configuration/provider setup, an operator can review a configuration change, then use the following commands. **They were not run against Cloudflare in this task.** Use Wrangler's interactive secret input; do not put secrets into command arguments, Git, task comments or evidence.

```sh
npx wrangler secret put AUTH_JWKS
npx wrangler secret put ROUTING_SECRET
npx wrangler secret put PAGE_SECRET
npm run deploy:dry
npx wrangler deploy
```

The configuration must already contain the approved account/route and nonsecret variables before those commands. `deploy:dry` bundles and validates bindings only; its passing evidence is not a deployed migration or proof of plan entitlements.

With a real, registered staging device and broker-issued token stored in a mode-0600 file, the content-suppressed smoke command is:

```sh
SURF_STAGING_BASE_URL=https://approved-staging-host.example \
SURF_STAGING_TOKEN_FILE=/protected/path/staging-token \
npm run staging:smoke
```

That performs handshake/policy/binding and aggregate diagnostics checks. It is not a substitute for native pairing, destructive lifecycle, maximum-load or provider failure tests. Use only disposable registered staging accounts for those separate tests; no production fixture loader is provided.

## Cleanup, failure and recovery operations

The account authority is durable SQLite state, not process memory. Synchronous SQL transactions hold operation/receipt/sequence/counters together. Crypto verification occurs outside the transaction; binding/registry state is checked again on entry. A request watchdog alarm is persisted before mutation; cleanup handler rearms before work so thrown/rolled-back cleanup cannot consume its last wakeup. On success it schedules the next required deadline or a one-hour log-maintenance interval. On failure it explicitly retries at 60 seconds in addition to provider retries. Cloudflare alarms are at-least-once and have a finite automatic retry series; the explicit rearm is deliberate. [Alarm semantics](https://developers.cloudflare.com/durable-objects/api/alarms/).

Logical delete/clear/revoke/account barriers are immediate. An alarm transaction deletes at most 500 copy rows. Explicit clear/account erasure deletes at most 500 rows per payload/receipt/identity/scrub table per turn; fixed small device/proof tables are cleared at final account erasure. Scrub uses a persisted keyset queue with a 500-row/job budget; compaction examines at most 500 ordered events and never scans unbounded live history. Active recovery pins the incremental prefix. No expiry sweep deletes live history, receipts or current-generation guards.

After invalidation/expiry, next copy reclamation is scheduled immediately and subsequent chunks at one-second intervals; ≤394 chunks cover the candidate maximum copy count. Before a replacement, the old `copy` table must be empty. Idle-session cleanup starts at its persisted idle/absolute deadline even with no requests. Challenges are deadline-scheduled; bounded completion receipts are purged by hourly maintenance at latest. Clear/account deletion can have up to roughly 8.4 million ordinary receipts (4 GiB /512) before other usage, hence at most about 16,778 receipt chunks; this is a conservative operational work bound, not a provider wall-clock SLA. Under timely one-second alarms it is under five hours plus execution, with copy/other tables processed concurrently in those turns. Outages/retries lengthen elapsed time; no copy is admitted while reclamation is pending. Local alarm wakeup, rollback/retry and restart are tested; provider scheduling deadlines remain an external gate.

No application PITR restore is supported: restoring old state could resurrect deleted data or revoked credentials. Cloudflare documents a 30-day PITR window and notes that PITR is not implemented in local development. Provider recovery copies cannot be promised immediate forensic erasure. [Storage and PITR](https://developers.cloudflare.com/durable-objects/api/sqlite-storage-api/). A corruption/reset workflow requires a separately reviewed explicit new-incarnation/empty-stream procedure; do not restore old history or rotate routing identity as an improvised recovery step.

Errors/diagnostics are content-free: stable code counts, reserved pool usage, cleanup flag and allocated-byte count. No body, URL, title, ciphertext, public account/device identifier, JWT or exception message is logged. API request IDs are random. Enable external metrics only through an explicitly reviewed redaction configuration. A physical `SQLITE_FULL` or unexpected storage exception yields 503 and no successful acknowledgement; retry must retain the original outbox. Local transaction-abort tests do not emulate provider disk exhaustion, geographic replication or billing.

## Cost assumptions

Current primary prices: Paid SQLite DO includes 25 billion reads/month, 50 million writes/month and 5 GB-month; excess is $0.001/million reads, $1/million writes and $0.20/GB-month. Index modifications, deletes and alarm writes count, and DO requests/duration are separate. [DO pricing](https://developers.cloudflare.com/durable-objects/platform/pricing/). Workers Paid's subscription baseline is $5/month, with gateway request/CPU usage separate. [Workers pricing](https://developers.cloudflare.com/workers/platform/pricing/). Recheck prices before authorization; no purchase is implied.

Three devices polling every five minutes produce 25,920 gateway/DO requests in 30 days. Inactive accounts get roughly hourly maintenance after their last watchdog; cleanup temporarily adds chunk alarms. A create/replace touches live/log/receipt/identity metadata plus indexes, state, rate and clock rows: budget 15–25 row writes per mutation pending staging billing counters. One maximum count checkpoint copies about 196,608 rows plus its index and later deletes them; repeated refreshes can dominate row writes. Reads include signature-key/state checks and page scans. The volume fixture bypasses admission during seeding, so it is not a billing benchmark.

If actual billed storage equaled the entire 8.623-GB reservation and the account's 5-GB allowance were otherwise unused, excess storage alone would be about $0.72/month. Actual physical usage, account-wide sharing, index/transaction overhead, broker costs, CPU/duration and traffic differ. No fixed monthly bill or unlimited history is promised.

## Unfulfilled external release gates

1. Select/configure the broker and validate PKCE/state/nonce, stable subject mapping, fresh-auth claims, five-minute device binding, issuer key rollover and refresh-reuse/revocation handling. No local issuer result proves these.
2. Verify Workers Paid entitlement and exact per-object/account limits. Reproduce the whole simultaneous reservation on the provider, including SQL indexes, transaction/journal/replica overhead, `SQLITE_FULL` behavior and deletion at full capacity. Local maximum copy measurements do not prove the complete provider allocation envelope.
3. Stage maximum admitted copy/replacement/transfer under the real persisted lane and adverse network retries, including slow client disk and immutable seven-day expiry. Check provider CPU and durable response timing against the 30-second attempt budget. If it fails, reduce admission or implement a newly reviewed bounded consistent construction before admitting real data; never evict accepted history.
4. Validate actual idle alarm scheduling, prolonged failure retries and bounded cleanup deadlines on the provider; verify erasure/PITR policy, operational access and measured billing counters. Exercise provider process eviction, disconnect after commit and disk/storage failure.
5. #9/native integration: approving-root transcript/fingerprint, HPKE sender/roster proof, OS keychain fail closed, recovery-code rotation, durable replica/outbox/quarantine transactions and local-only provenance; full delete/clear propagation through rendering/search/cache. Offline downloaded history must stay usable without time calibration. Local backend tests cannot certify those client properties.

Independent review of this implementation and its candidate 4-KiB reservation is still required. Missing external credentials did not block local implementation; they remain exact deployment/integration gates, not implicit success.
