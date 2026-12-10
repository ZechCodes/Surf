// Two-client history sync integration test (task #37).
//
// Real pieces: the accepted #8 backend (ef4a22f, production worker bundle in
// Miniflare), the #9 account helper (this branch's native/auth with the #44
// fixed sync actions, test driver over an isolated Secret Service), the #7
// history Store (c8eb0f0) on one SQLite profile per device, and the portable
// native/sync client with the HelperPorts adapter (#44).
//
// Every backend request the sync client makes goes through the helper's
// sync_handshake/sync_push/sync_pull/sync_ack actions; the helper attaches its
// own stored token. The sync driver has no backend channel: a direct backend
// call from it fails the test. Fixtures: the issuer key and access tokens
// (test_credentials), the Miniflare backend host and the session keyring.
//
// Simulated device boundaries (labelled [device A] / [device B] in the log):
// each device has its own helper profile, its own history database, its own
// device id and its own fixture access token. Every native call is a fresh
// process, so all state crosses a restart. "Offline" means the harness drops
// that device's helper backend calls before they reach the backend; the
// helper then reports network_unavailable.
//
// Credentials are ordinary fixture JWTs signed by a key generated in this
// process. Nothing logs tokens, envelopes or history content.
import {spawn} from 'node:child_process';
import {createInterface} from 'node:readline';
import {randomUUID, randomBytes} from 'node:crypto';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {mkdtempSync, readFileSync, rmSync} from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import assert from 'node:assert/strict';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
const it = path.join(root, '.local/sync-it');
const backend = path.join(it, 'backend/backend/cloudflare');
const authDriver = path.join(it, 'build/auth/auth-integration-driver');
const syncDriver = process.env.SURF_SYNC_DRIVER ?? path.join(it, 'build/sync/sync-integration-driver');
process.chdir(backend);
const helpers = await import(pathToFileURL(path.join(backend, 'test/helpers.mjs')));
const {SignJWT} = await import(pathToFileURL(path.join(backend, 'node_modules/jose/dist/webapi/index.js')));

const jwk = {...helpers.publicJWK, kid: 'sync-integration-1'};
const issuer = 'https://issuer.surf-integration.net';
const config = {issuer, client_id: 'surf-native', audience: 'surf-sync',
  authorization_endpoint: issuer + '/authorize', token_endpoint: issuer + '/token',
  revocation_endpoint: issuer + '/revoke', api_base_url: 'https://sync.surf-integration.net',
  pinned_jwks: {keys: [jwk]}};
const h = await helpers.setup({production: true,
  bindings: {AUTH_ISSUER: issuer, AUTH_JWKS: JSON.stringify(config.pinned_jwks)}});
const scratch = mkdtempSync(path.join(os.tmpdir(), 'surf-sync-it-'));
const log = [];
const helperActions = {};  // helper action -> count, from the sync driver
const note = (device, step, detail = {}) => {
  const line = {device, step, ...detail};
  log.push(line);
  console.log(JSON.stringify(line));
};

async function credential(subject, account, device) {
  const now = Math.floor(Date.now() / 1000);
  const claims = {sub: subject, iat: now, exp: now + 300, auth_time: now,
    scope: 'surf:bootstrap surf:enroll surf:sync',
    ...(account ? {account_id: account} : {}), ...(device ? {device_id: device} : {})};
  return {access_token: await new SignJWT(claims)
      .setProtectedHeader({alg: 'EdDSA', typ: 'at+jwt', kid: jwk.kid})
      .setIssuer(issuer).setAudience('surf-sync').sign(helpers.issuer.privateKey),
    token_type: 'Bearer', expires_in: 300, refresh_token: randomBytes(32).toString('base64url')};
}

// One JSON-lines child: first line in, bridged requests out, final line out.
function child(binary, first, onBridge) {
  return new Promise((resolve, reject) => {
    const p = spawn(binary, [], {stdio: ['pipe', 'pipe', 'pipe']});
    let result, failed = false, processing = Promise.resolve(), stderr = '';
    const timer = setTimeout(() => { p.kill('SIGKILL'); reject(Error('native_timeout')); }, 60000);
    p.stderr.on('data', d => { stderr += d; });
    createInterface({input: p.stdout}).on('line', line => {
      processing = processing.then(async () => {
        const message = JSON.parse(line);
        if ('result' in message || 'error' in message) result = message;
        else p.stdin.write(JSON.stringify(await onBridge(message)) + '\n');
      }).catch(e => { failed = true; p.kill('SIGKILL'); reject(e); });
    });
    p.on('exit', async () => {
      await processing; clearTimeout(timer);
      if (!failed) resolve(result ?? {error: 'native_failed', stderr});
    });
    p.stdin.write(JSON.stringify(first) + '\n');
  });
}

// The #9 helper: every backend call (lifecycle and sync) carries the token
// the helper itself stored. `device.online === false` drops the call.
const routes = {};  // path -> {helper token calls, dropped}
const helper = (profile, command, device) => child(authDriver, {profile, config, command}, async m => {
  const tally = routes[m.call] ??= {calls: 0, dropped: 0};
  if (device && !device.online) { tally.dropped++; return {drop: true}; }
  tally.calls++;
  if (device?.fault?.(m.call)) return {status: 503, body: {code: 'fixture_unavailable'}};
  const r = await h.raw(m.call, m.token, m.body);
  const body = await r.json();
  device?.observe?.(m.call, m.body, r.status, body);
  return {status: r.status, body};
});
async function ok(profile, command) {
  const r = await helper(profile, command);
  assert.ok(r.result, r.error ?? 'missing_result');
  return r.result;
}
const login = async (profile, subject, account, device) =>
  ok(profile, {action: 'test_credentials', tokens: await credential(subject, account, device)});

class Device {
  constructor(label, profile, subject) {
    this.label = label; this.profile = profile; this.subject = subject;
    this.db = path.join(scratch, label.replace(/\W/g, '') + '.sqlite');
    this.online = true;
  }
  async run(command) {
    const r = await child(syncDriver, {db: this.db, command}, async m => {
      // The only channel out of the sync driver is the helper.
      assert.ok(m.helper && !m.call, 'sync driver tried to reach the backend directly');
      helperActions[m.helper.action] = (helperActions[m.helper.action] ?? 0) + 1;
      return helper(this.profile, m.helper, this);
    });
    assert.ok(r.result, `${this.label}: ${r.error} ${r.stderr ?? ''}`);
    return r.result;
  }
  async visit(url, title) {
    const r = await this.run({action: 'visit', url, title, visited_at: new Date().toISOString()});
    note(this.label, 'capture visit', {url});
    return r;
  }
  async retitle(url, title) { await this.run({action: 'retitle', url, title}); note(this.label, 'retitle visit', {url}); }
  async remove(url) { await this.run({action: 'delete', url}); note(this.label, 'delete visit', {url}); }
  async sync(expect = 'synced') {
    const r = await this.run({action: 'sync'});
    note(this.label, this.online ? 'sync (online)' : 'sync (offline)', r);
    assert.equal(r.state, expect, `${this.label} sync: ${JSON.stringify(r)}`);
    return r;
  }
  async titles() { return Object.fromEntries((await this.run({action: 'state'})).visits.map(v => [v.url, v.title])); }
  async urls() { return (await this.run({action: 'state'})).visits.map(v => v.url); }
  async state() { return this.run({action: 'state'}); }
}

const X = 'https://example.com/arrives', Y = 'https://example.org/offline-b',
  W = 'https://example.org/after-reauth', Z = 'https://example.net/while-b-offline';
try {
  // ---- Enrol device A (bootstrap + recovery) and pair device B. ------------
  const subject = randomUUID();
  const A = new Device('device A', 'sync-it-a-' + randomUUID(), subject);
  const B = new Device('device B', 'sync-it-b-' + randomUUID(), subject);
  A.device = (await ok(A.profile, {action: 'test_device'})).device_id;
  await login(A.profile, subject); await ok(A.profile, {action: 'enable'});
  let status = await ok(A.profile, {action: 'bootstrap'});
  A.account = status.binding.account_id;
  await login(A.profile, subject, A.account, A.device);
  const code = (await ok(A.profile, {action: 'configure_recovery'})).recovery_code;
  await ok(A.profile, {action: 'confirm_recovery', code});
  await ok(A.profile, {action: 'handshake'});
  note('device A', 'enrolled', {status: (await ok(A.profile, {action: 'status'})).status});

  const anchor = (await ok(A.profile, {action: 'pair_anchor'})).anchor;
  B.device = (await ok(B.profile, {action: 'test_device'})).device_id;
  B.account = A.account;
  await login(B.profile, subject, A.account); await ok(B.profile, {action: 'enable'});
  const pairing = await ok(B.profile, {action: 'begin_pair', anchor});
  await ok(A.profile, {action: 'approve_pair', ticket: pairing.ticket, fingerprint: pairing.fingerprint});
  const approved = await ok(A.profile, {action: 'pair_return'});
  await ok(B.profile, {action: 'finish_pair', receipt: approved.receipt});
  await login(B.profile, subject, A.account, B.device);
  await ok(B.profile, {action: 'handshake'});
  note('device B', 'paired', {status: (await ok(B.profile, {action: 'status'})).status});
  assert.notEqual(A.device, B.device);

  // ---- 1. A visit arrives on the other device. -----------------------------
  // Its title changes before the create receipt (review #39): #7 queues the
  // replace when the create is acknowledged, and the same round drains it.
  await A.sync(); await B.sync();
  await A.visit(X, 'Arrives');
  await A.retitle(X, 'Arrives (renamed)');
  const pushed = await A.sync();
  assert.equal(pushed.sealed, 2); assert.equal(pushed.acknowledged, 2);  // create, replace
  assert.equal(pushed.pending, 0); assert.equal(pushed.unconfirmed, 0);
  const arrived = await B.sync();
  assert.equal(arrived.applied, 2);
  assert.deepEqual(await B.urls(), [X]);
  assert.equal((await B.titles())[X], 'Arrives (renamed)');
  note('device B', 'RESULT visit arrived with its later title', {url: X});

  // ---- 2. Offline changes catch up. ----------------------------------------
  B.online = false;
  await B.visit(Y, 'Offline on B');
  await B.remove(X);
  const offline = await B.sync('offline');
  assert.equal(offline.sealed, 2);  // Sealing is local; upload waits.
  await B.visit(W, 'After reauth');  // Queued, unsealed ...
  const before = await ok(B.profile, {action: 'status'});
  await login(B.profile, subject, A.account, B.device);  // ... then a re-login fences the helper.
  const after = await ok(B.profile, {action: 'status'});
  assert.ok(after.authority_generation > before.authority_generation);
  note('device B', 'helper re-login while offline', {fence_before: before.authority_generation, fence_after: after.authority_generation});
  await A.visit(Z, 'While B offline');
  await A.sync();
  assert.deepEqual(await A.urls(), [X, Z]);  // B's delete has not reached A yet.

  B.online = true;
  const caught = await B.sync();
  assert.equal(caught.sealed, 1);        // W, refenced to the current authority
  assert.equal(caught.acknowledged, 3);  // Y, delete X, W
  assert.deepEqual((await B.urls()).sort(), [Y, W, Z].sort());
  const learned = await A.sync();
  assert.equal(learned.deleted, 1); assert.equal(learned.applied, 2);
  assert.deepEqual((await A.urls()).sort(), [Y, W, Z].sort());
  note('device A', 'RESULT offline changes caught up', {visits: (await A.urls()).length});

  // ---- 3. Deletion persists after reconnect. --------------------------------
  // Both devices drop off and reconnect; every step is a fresh process over
  // the persisted profiles. Re-capturing the same URL on A is a new visit,
  // never a resurrection of the deleted entity.
  A.online = false; B.online = false;
  await A.sync('offline'); await B.sync('offline');
  A.online = true; B.online = true;
  for (const d of [A, B, A, B]) {
    await d.sync();
    assert.ok(!(await d.urls()).includes(X), `${d.label} resurrected the deleted visit`);
  }
  const [sa, sb] = [await A.state(), await B.state()];
  assert.ok(sa.tombstones >= 1 && sb.tombstones >= 1);
  assert.equal(sa.outbox, 0); assert.equal(sb.outbox, 0);
  // Every helper seal confirmation was delivered (review #39).
  assert.equal(sa.unconfirmed_seals, 0); assert.equal(sb.unconfirmed_seals, 0);
  assert.equal(sa.cursor, sb.cursor);
  note('both', 'RESULT deletion persisted after reconnect', {cursor: sa.cursor, tombstones_a: sa.tombstones, tombstones_b: sb.tombstones});

  // ---- 4. Near-limit batch through the real helper framing. ---------------
  // Real visits (URL <= 8192, title <= 4096) seal to ~28 KB operations. The
  // visit size is calibrated from two real sealed visits so the client's
  // first push batch packs to within ~2 KB of its 1 MiB body budget; the
  // helper's escaped operation strings then push a single sync_push request
  // past HelperPorts' IPC budget, so it must split the batch. The second
  // helper push fails (fixture 503): the round is "retry" and nothing is
  // acknowledged. The next round re-sends the exact same bytes; every receipt
  // matches its op and keeps its first seq.
  const opSize = [];
  A.observe = (call, body) => { if (call === '/v1/push') for (const o of body.operations) opSize.push(JSON.stringify(o).length); };
  const probe = async (n, tag) => {
    await A.run({action: 'visit', url: `https://example.com/calibrate/${tag}/` + 'p'.repeat(n), title: 'T'.repeat(4000), visited_at: new Date().toISOString()});
    opSize.length = 0;
    await A.sync();
    assert.equal(opSize.length, 1);
    return opSize[0];
  };
  const w1 = await probe(4000, 'a'), w2 = await probe(8000, 'b');
  const perChar = (w2 - w1) / 4000;
  const fill = 1048576 - 2048;
  const perBatch = Math.ceil(fill / w2);
  const urlLen = Math.floor(4000 + (fill / perBatch - w1) / perChar);
  assert.ok(urlLen <= 8100, `calibrated URL too long: ${urlLen}`);
  const big = [];
  for (let k = 0; k < perBatch + 4; k++) {
    const url = `https://example.com/calibrate/n${String(k).padStart(2, '0')}/` + 'p'.repeat(urlLen);
    big.push(url);
    await A.run({action: 'visit', url, title: 'T'.repeat(4000), visited_at: new Date().toISOString()});
  }
  note('device A', 'captured near-limit visits', {count: big.length, per_batch: perBatch, url_chars: urlLen, calibration: [w1, w2]});
  const pushes = [];  // [{ops: [{op_id, bytes}], results}]
  A.observe = (call, body, status, reply) => {
    if (call !== '/v1/push') return;
    pushes.push({ops: body.operations.map(o => ({op_id: o.op_id, bytes: JSON.stringify(o)})),
      status, results: reply.results ?? null, size: JSON.stringify(body).length});
  };
  let pushCalls = 0;
  A.fault = call => call === '/v1/push' && ++pushCalls === 2;
  const failedRound = await A.sync('retry');
  assert.equal(failedRound.code, 'service_unavailable');
  assert.equal(failedRound.acknowledged, 0);
  assert.equal(failedRound.retry_after_ms, undefined);  // No Retry-After: client backoff.
  assert.equal((await A.state()).outbox, big.length);
  A.fault = null;
  const firstAttempt = new Map(pushes.flatMap(p => p.ops.map(o => [o.op_id, o.bytes])));
  const firstSeq = new Map(pushes.flatMap(p => (p.results ?? []).map(r => [r.op_id, r.seq])));
  assert.equal(pushes.length, 1);  // Chunk 1 reached the backend; chunk 2 failed before it.
  const retried = await A.sync();
  assert.equal(retried.acknowledged, big.length);
  const later = pushes.slice(1);
  assert.ok(later.length >= 3, `expected chunked pushes, got ${later.length}`);  // >= 2 chunks for batch 1 + batch 2
  assert.ok(firstAttempt.size < perBatch, 'client batch 1 was not split across helper pushes');
  for (const p of later) assert.ok(p.size <= 1048576);
  const resent = later.flatMap(p => p.ops);
  assert.equal(resent.length, big.length);
  assert.equal(new Set(resent.map(o => o.op_id)).size, big.length);
  for (const o of resent)
    if (firstAttempt.has(o.op_id)) assert.equal(o.bytes, firstAttempt.get(o.op_id), 'retry changed operation bytes');
  for (const p of later)
    p.results.forEach((r, k) => {
      assert.equal(r.op_id, p.ops[k].op_id, 'receipt does not match its operation');
      if (firstSeq.has(r.op_id)) {
        assert.equal(r.status, 'duplicate');
        assert.equal(r.seq, firstSeq.get(r.op_id));
      } else assert.equal(r.status, 'accepted');
    });
  assert.equal((await A.state()).outbox, 0);
  const chunkSizes = later.map(p => ({ops: p.ops.length, backend_body_bytes: p.size}));
  note('device A', 'RESULT near-limit batch chunked; retry kept exact bytes and receipts',
    {first_attempt_ops: firstAttempt.size, duplicates: firstSeq.size, helper_pushes: chunkSizes});
  const got = await B.sync();
  assert.equal(got.applied, big.length + 2);  // + the two calibration visits
  assert.equal((await B.urls()).filter(u => u.includes('/calibrate/n')).length, big.length);
  note('device B', 'RESULT near-limit visits arrived', {applied: got.applied});

  // ---- 5. Near-maximum single pull page through the real helper. ---------
  // The backend fills a page until 2048 + sum(event bytes + 1) would pass
  // 1 MiB. Thirty-odd max-size visits plus one filler visit sized from the
  // calibration pack one page to within a few bytes of that budget; one small
  // trailing visit forces a second page. B must drain both pages through the
  // helper and advance its cursor to head.
  const sizeOf = v => Buffer.byteLength(JSON.stringify(v));
  const pulls = [];
  B.observe = (call, body, status, reply) => {
    if (call !== '/v1/pull') return;
    const events = reply.events ?? [];
    pulls.push({status, code: reply.code ?? null, events: events.length,
      page_budget_bytes: 2048 + events.reduce((n, e) => n + sizeOf(e) + 1, 0),
      response_bytes: sizeOf(reply), has_more: reply.has_more ?? null,
      cursor: reply.cursor?.seq ?? null, head: reply.head ?? null,
      max_event: events.reduce((n, e) => Math.max(n, sizeOf(e)), 0), page_token: !!reply.page_token});
  };
  await B.sync();  // Baseline: B is at head; learn the event overhead.
  pulls.length = 0;
  const overheadProbe = [];
  B.observe = ((inner) => (call, body, status, reply) => {
    inner(call, body, status, reply);
    if (call === '/v1/pull') for (const e of reply.events ?? []) if (e.operation) overheadProbe.push(sizeOf(e) - sizeOf(e.operation));
  })(B.observe);
  await A.run({action: 'visit', url: 'https://example.com/page-probe/' + 'p'.repeat(8000), title: 'T'.repeat(4000), visited_at: new Date().toISOString()});
  await A.sync();
  await B.sync();
  assert.equal(overheadProbe.length, 1);
  const eventOverhead = overheadProbe[0];
  const maxOp = w1 + (8000 - 4000) * perChar;
  const maxEvent = Math.round(maxOp) + eventOverhead + 'page-probe/'.length - 'calibrate/b/'.length;
  const budget = 1048576 - 2048;
  let fullCount = Math.floor(budget / (maxEvent + 1));
  let rest = budget - fullCount * (maxEvent + 1);
  const minEvent = Math.round(w1 + (200 - 4000) * perChar) + eventOverhead;
  if (rest - 1 < minEvent) { fullCount--; rest += maxEvent + 1; }
  // Filler: event of (rest - 1 - margin) bytes; margin absorbs base64 steps.
  const fillerOp = rest - 1 - 8 - eventOverhead;
  const fillerUrlLen = Math.floor(4000 + (fillerOp - w1) / perChar) - 'page-fill/'.length + 'calibrate/a/'.length;
  pulls.length = 0;
  const pageUrls = [];
  for (let k = 0; k < fullCount; k++) {
    const url = `https://example.com/page-probe/${String(k).padStart(2, '0')}` + 'p'.repeat(8000 - 3);
    pageUrls.push(url);
    await A.run({action: 'visit', url, title: 'T'.repeat(4000), visited_at: new Date().toISOString()});
  }
  const fillerUrl = 'https://example.com/page-fill/' + 'p'.repeat(fillerUrlLen);
  await A.run({action: 'visit', url: fillerUrl, title: 'T'.repeat(4000), visited_at: new Date().toISOString()});
  await A.run({action: 'visit', url: 'https://example.com/page-tail', title: 'tail', visited_at: new Date().toISOString()});
  const pushedPage = await A.sync();
  assert.equal(pushedPage.acknowledged, fullCount + 2);
  pulls.length = 0;
  const beforeB = await B.state();
  const drained = await B.sync();
  const pageResult = {full_events: fullCount, filler_url_chars: fillerUrlLen, event_overhead: eventOverhead,
    pulls, b_state: drained.state, b_code: drained.code ?? null, applied: drained.applied,
    cursor_before: beforeB.cursor ?? null, cursor_after: drained.cursor};
  note('device B', 'near-max pull page', pageResult);
  const first = pulls[0];
  assert.ok(first && first.status === 200, 'first pull failed at the backend');
  assert.equal(first.events, fullCount + 1, 'page did not hold the packed events');
  assert.ok(first.page_budget_bytes <= 1048576 && first.page_budget_bytes > 1048576 - 256,
    `page not near the budget: ${first.page_budget_bytes}`);
  assert.equal(first.has_more, true);
  assert.equal(drained.applied, fullCount + 2);
  assert.equal(String(drained.cursor), pulls.at(-1).head);
  const bUrls = await B.urls();
  for (const u of [...pageUrls, fillerUrl, 'https://example.com/page-tail']) assert.ok(bUrls.includes(u), 'missing ' + u.slice(0, 40));
  note('device B', 'RESULT near-max pull page drained through the helper',
    {page_budget_bytes: first.page_budget_bytes, slack_bytes: 1048576 - first.page_budget_bytes,
     backend_response_bytes: first.response_bytes, events: first.events, pulls: pulls.length, cursor: drained.cursor});

  console.log(JSON.stringify({status: 'passed', steps: log.length,
    backend_commit: 'ef4a22f2708c61a362a701e46eb747b244780c99',
    history_commit: 'c8eb0f0c40d4594bf670eb0864c242425dbc2f2a',
    helper_commit: readFileSync(path.join(it, 'src/auth/.commit'), 'utf8').trim(),
    devices: 2, native_process_restarts: true,
    sync_client_helper_actions: helperActions, helper_backend_routes: routes}));
  for (const a of ['sync_handshake', 'sync_push', 'sync_pull', 'sync_ack'])
    assert.ok(helperActions[a] > 0, `no ${a} through the helper`);
  assert.ok(Object.values(routes).some(r => r.dropped > 0), 'offline rounds never reached the helper transport');
} finally {
  await h.close();
  rmSync(scratch, {recursive: true, force: true});
}
