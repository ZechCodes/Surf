// Two-client history sync integration test (task #37).
//
// Real pieces: the accepted #8 backend (ef4a22f, production worker bundle in
// Miniflare), the #9 account helper (c0bd192 test driver over an isolated
// Secret Service), the #7 history Store (c8eb0f0) on one SQLite profile per
// device, and the portable native/sync client.
//
// Simulated device boundaries (labelled [device A] / [device B] in the log):
// each device has its own helper profile, its own history database, its own
// device id and its own fixture access token. Every native call is a fresh
// process, so all state crosses a restart. "Offline" means the harness drops
// that device's backend calls before they reach the backend.
//
// Credentials are ordinary fixture JWTs signed by a key generated in this
// process. Nothing logs tokens, envelopes or history content.
import {spawn} from 'node:child_process';
import {createInterface} from 'node:readline';
import {randomUUID, randomBytes} from 'node:crypto';
import {fileURLToPath, pathToFileURL} from 'node:url';
import {mkdtempSync, rmSync} from 'node:fs';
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

// The #9 helper: its own lifecycle calls go to the backend with its own token.
const helper = (profile, command) => child(authDriver, {profile, config, command}, async m => {
  const r = await h.raw(m.call, m.token, m.body);
  return {status: r.status, body: await r.json()};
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
      if (m.helper) return helper(this.profile, m.helper);
      if (!this.online) return {drop: true};
      // Transport realization: owns the device token; the client never sees it.
      const token = (await credential(this.subject, this.account, this.device)).access_token;
      const r = await h.raw(m.call, token, m.body);
      const retry = r.headers.get('retry-after');
      return {status: r.status, body: await r.json(),
        ...(retry ? {retry_after_ms: Number(retry) * 1000} : {})};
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

  console.log(JSON.stringify({status: 'passed', steps: log.length,
    backend_commit: 'ef4a22f2708c61a362a701e46eb747b244780c99',
    history_commit: 'c8eb0f0c40d4594bf670eb0864c242425dbc2f2a',
    helper_commit: 'c0bd192d72753d60ec2a32eadc4cdd81673a917b',
    devices: 2, native_process_restarts: true}));
} finally {
  await h.close();
  rmSync(scratch, {recursive: true, force: true});
}
