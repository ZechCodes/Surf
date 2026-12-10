// Scoped tests for the helper's four sync transport actions (#44 proposal for
// #9 review): sync_handshake, sync_push, sync_pull, sync_ack.
//
// Real pieces: the accepted #8 backend (production worker bundle in
// Miniflare), the helper core through its test driver over an isolated Secret
// Service. Every helper invocation is a fresh process. The bridge counts
// backend calls so pre-network refusals are proven by a zero count; it can
// also replace a backend reply's status to exercise 401/410/426/429/503 and
// drop a call to simulate an offline network.
//
// Usage: SURF_AUTH_DRIVER=<auth-integration-driver> SURF_BACKEND=<dir> node sync_actions.mjs
// Credentials are fixture JWTs signed by a key generated in this process.
import {spawn} from 'node:child_process';
import {createInterface} from 'node:readline';
import {randomUUID, randomBytes} from 'node:crypto';
import {pathToFileURL} from 'node:url';
import path from 'node:path';
import assert from 'node:assert/strict';

const driver = process.env.SURF_AUTH_DRIVER;
const backend = process.env.SURF_BACKEND;
assert.ok(driver && backend, 'SURF_AUTH_DRIVER and SURF_BACKEND are required');
process.chdir(backend);
const helpers = await import(pathToFileURL(path.join(backend, 'test/helpers.mjs')));
const {SignJWT} = await import(pathToFileURL(path.join(backend, 'node_modules/jose/dist/webapi/index.js')));
const jwk = {...helpers.publicJWK, kid: 'sync-actions-1'};
const issuer = 'https://issuer.surf-integration.net';
const config = {issuer, client_id: 'surf-native', audience: 'surf-sync',
  authorization_endpoint: issuer + '/authorize', token_endpoint: issuer + '/token',
  revocation_endpoint: issuer + '/revoke', api_base_url: 'https://sync.surf-integration.net',
  pinned_jwks: {keys: [jwk]}};
const h = await helpers.setup({production: true,
  bindings: {AUTH_ISSUER: issuer, AUTH_JWKS: JSON.stringify(config.pinned_jwks)}});

let checks = 0;
const results = [];
const record = (name, detail) => { checks++; results.push({check: name, ...detail}); console.error('check', checks, name); };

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

// One helper process. `options.status` replaces the backend reply status for
// a route; `options.drop` drops that route's call (no HTTP response).
function helper(profile, command, options = {}) {
  return new Promise((resolve, reject) => {
    const p = spawn(driver, [], {stdio: ['pipe', 'pipe', 'pipe']});
    const calls = [];
    let result, failed = false, processing = Promise.resolve();
    const timer = setTimeout(() => { p.kill('SIGKILL'); reject(Error('native_timeout')); }, 45000);
    p.stderr.on('data', () => {});
    createInterface({input: p.stdout}).on('line', line => {
      processing = processing.then(async () => {
        const m = JSON.parse(line);
        if (!m.call) { result = m; return; }
        calls.push({path: m.call, body: m.body});
        if (options.drop === m.call) { p.stdin.write(JSON.stringify({drop: true}) + '\n'); return; }
        const r = await h.raw(m.call, m.token, m.body);
        let body = await r.json();
        if (options.mutate?.[m.call]) body = options.mutate[m.call](body);
        const status = options.status?.[m.call] ?? r.status;
        p.stdin.write(JSON.stringify({status, body: status === r.status ? body : {code: 'fixture_status'}}) + '\n');
      }).catch(e => { failed = true; p.kill('SIGKILL'); reject(e); });
    });
    p.on('exit', async () => {
      await processing; clearTimeout(timer);
      if (!failed) resolve({...(result ?? {error: 'native_failed'}), calls});
    });
    p.stdin.write(JSON.stringify({profile, config, command}) + '\n');
  });
}
async function ok(profile, command, options) {
  const r = await helper(profile, command, options);
  assert.ok(r.result, `${command.action}: ${r.error}`);
  return r;
}
async function refused(name, profile, command, code, options) {
  const r = await helper(profile, command, options);
  assert.equal(r.error, code, `${name}: ${JSON.stringify(r.result ?? r.error)}`);
  return r;
}
async function before(name, profile, command, code) {
  const r = await refused(name, profile, command, code);
  assert.equal(r.calls.length, 0, `${name}: reached the network`);
  record(name, {error: code, backend_calls: 0});
}
const status = async profile => (await ok(profile, {action: 'status'})).result;
const login = async (profile, subject, account, device) =>
  ok(profile, {action: 'test_credentials', tokens: await credential(subject, account, device)});

try {
  // ---- Enrol device A (bootstrap + recovery) and pair device B. ------------
  const subject = randomUUID();
  const A = 'sync-actions-a-' + randomUUID(), B = 'sync-actions-b-' + randomUUID();
  const deviceA = (await ok(A, {action: 'test_device'})).result.device_id;
  await login(A, subject); await ok(A, {action: 'enable'});
  const account = (await ok(A, {action: 'bootstrap'})).result.binding.account_id;
  await login(A, subject, account, deviceA);
  const code = (await ok(A, {action: 'configure_recovery'})).result.recovery_code;
  await ok(A, {action: 'confirm_recovery', code});
  await ok(A, {action: 'handshake'});
  const anchor = (await ok(A, {action: 'pair_anchor'})).result.anchor;
  const deviceB = (await ok(B, {action: 'test_device'})).result.device_id;
  await login(B, subject, account); await ok(B, {action: 'enable'});
  const pairing = (await ok(B, {action: 'begin_pair', anchor})).result;
  await ok(A, {action: 'approve_pair', ticket: pairing.ticket, fingerprint: pairing.fingerprint});
  const approved = (await ok(A, {action: 'pair_return'})).result;
  await ok(B, {action: 'finish_pair', receipt: approved.receipt});
  await login(B, subject, account, deviceB);
  await ok(B, {action: 'handshake'});
  let s = await status(A);
  assert.equal(s.status, 'ready');
  const stream = s.binding.stream_id;
  let g = s.authority_generation;
  const cursor = {stream_id: stream, seq: '0'};

  // ---- Verified handshake fit. --------------------------------------------
  {
    const r = await ok(A, {action: 'sync_handshake', authority_generation: g});
    assert.deepEqual(r.calls.map(c => c.path), ['/v1/handshake']);
    const body = r.calls[0].body;
    assert.deepEqual(Object.keys(body).sort(),
      ['capabilities', 'device_id', 'protocol', 'read_schemas', 'write_schemas']);
    assert.equal(body.device_id, deviceA);
    assert.equal(r.result.account_id, account);
    assert.equal(r.result.stream_id, stream);
    assert.equal(r.result.retention_mode, 'until_delete');
    assert.ok('min_cursor' in r.result);
    assert.equal((await status(A)).authority_generation, g);  // accepted: no fence
    record('sync_handshake returns the verified handshake', {backend_calls: 1, fence_unchanged: true});
  }

  // ---- Push of this device's own sealed operation. -------------------------
  const sealOp = async (profile, device) => {
    const st = await status(profile);
    const op = randomUUID();
    const generation = st.binding.generations['history.visit'];
    const entity = String(generation) + ':' + randomUUID();
    const header = {protocol: 1, account_id: account, stream_id: stream, device_id: device,
      op_id: op, collection: 'history.visit', entity_id: entity, kind: 'delete',
      schema: null, base_seq: null, generation};
    const r = await helper(profile, {action: 'seal_history',
      authority_generation: st.authority_generation, header, payload: null});
    return {r, op};
  };
  {
    const sealed = await sealOp(A, deviceA);
    assert.ok(sealed.r.result, sealed.r.error);
    const bytes = sealed.r.result.operation_bytes;
    const r = await ok(A, {action: 'sync_push', authority_generation: g, operations: [bytes]});
    assert.deepEqual(r.calls.map(c => c.path), ['/v1/push']);
    // The exact sealed bytes reach the backend.
    assert.equal(JSON.stringify(r.calls[0].body.operations[0]), bytes);
    assert.equal(r.result.results[0].op_id, sealed.op);
    assert.ok(['accepted', 'duplicate', 'already_deleted'].includes(r.result.results[0].status));
    await ok(A, {action: 'seal_committed', op_id: sealed.op, operation_bytes: bytes});
    record('sync_push sends exact sealed bytes', {status: r.result.results[0].status});
  }

  // ---- Pull and ack. ------------------------------------------------------
  {
    const r = await ok(A, {action: 'sync_pull', authority_generation: g, request: {limit: 10, cursor}});
    assert.deepEqual(r.calls.map(c => c.path), ['/v1/pull']);
    assert.ok(Array.isArray(r.result.events) && typeof r.result.has_more === 'boolean');
    assert.equal(r.result.cursor.stream_id, stream);
    record('sync_pull reaches /v1/pull', {events: r.result.events.length});
    const a = await ok(A, {action: 'sync_ack', authority_generation: g, cursor: r.result.cursor});
    assert.deepEqual(a.calls.map(c => c.path), ['/v1/ack']);
    record('sync_ack reaches /v1/ack', {backend_calls: 1});
  }

  // ---- Pre-network refusals. ----------------------------------------------
  await before('stale authority generation', A,
    {action: 'sync_pull', authority_generation: g - 1, request: {limit: 10, cursor}}, 'stale_authority');
  await before('missing authority generation', A,
    {action: 'sync_handshake'}, 'stale_authority');
  await before('pull for another stream', A,
    {action: 'sync_pull', authority_generation: g, request: {limit: 10, cursor: {stream_id: randomUUID(), seq: '0'}}},
    'wrong_account');
  await before('ack for another stream', A,
    {action: 'sync_ack', authority_generation: g, cursor: {stream_id: randomUUID(), seq: '0'}}, 'wrong_account');
  await before('pull with extra field', A,
    {action: 'sync_pull', authority_generation: g, request: {limit: 10, cursor, path: '/v1/admin'}}, 'unknown_fields');
  await before('push with extra field', A,
    {action: 'sync_push', authority_generation: g, operations: ['{}'], path: '/v1/admin'}, 'unknown_fields');
  await before('push of an empty batch', A,
    {action: 'sync_push', authority_generation: g, operations: []}, 'invalid_request');
  await before('push of a non-canonical operation', A,
    {action: 'sync_push', authority_generation: g, operations: ['{ }']}, 'invalid_operation');

  // Mandatory fixture: B's own sealed operation (a pending journal entry).
  const sealedB = await sealOp(B, deviceB);
  assert.ok(sealedB.r.result?.operation_bytes, `B seal fixture: ${sealedB.r.error}`);
  record('B seal fixture sealed', {op: 'pending'});
  await before('push of another device\'s operation', A,
    {action: 'sync_push', authority_generation: g, operations: [sealedB.r.result.operation_bytes]}, 'wrong_device');
  {
    const tampered = JSON.parse(sealedB.r.result.operation_bytes);
    tampered.device_id = deviceA;
    const bytes = JSON.stringify(Object.fromEntries(Object.entries(tampered).sort()));
    await before('push of a re-labelled operation', A,
      {action: 'sync_push', authority_generation: g, operations: [bytes]}, 'invalid_signature');
  }

  // Pull limit boundary (backend accepts 1..500), both request forms.
  {
    const r = await ok(A, {action: 'sync_pull', authority_generation: g, request: {limit: 500, cursor}});
    assert.deepEqual(r.calls.map(c => c.path), ['/v1/pull']);
    assert.equal(r.calls[0].body.limit, 500);
    record('pull limit 500 (cursor form) succeeds', {backend_calls: 1});
    // A real page token: a second sealed operation, then a 1-event page.
    const second = await sealOp(A, deviceA);
    assert.ok(second.r.result, second.r.error);
    await ok(A, {action: 'sync_push', authority_generation: g, operations: [second.r.result.operation_bytes]});
    await ok(A, {action: 'seal_committed', op_id: second.op, operation_bytes: second.r.result.operation_bytes});
    const first = await ok(A, {action: 'sync_pull', authority_generation: g, request: {limit: 1, cursor}});
    assert.equal(first.result.has_more, true);
    assert.ok(first.result.page_token);
    const t = await ok(A, {action: 'sync_pull', authority_generation: g,
      request: {limit: 500, page_token: first.result.page_token}});
    assert.deepEqual(t.calls.map(c => c.path), ['/v1/pull']);
    assert.equal(t.calls[0].body.limit, 500);
    assert.ok(t.result.events.length >= 1);
    record('pull limit 500 (page_token form) succeeds', {backend_calls: 1, events: t.result.events.length});
    g = (await status(A)).authority_generation;
  }
  for (const limit of [501, 1000, 0])
    for (const form of [{cursor}, {page_token: 'not-a-real-token'}])
      await before(`pull limit ${limit} (${Object.keys(form)[0]} form)`, A,
        {action: 'sync_pull', authority_generation: g, request: {limit, ...form}}, 'invalid_request');

  // Disabled (paused) profile.
  await ok(A, {action: 'disable'});
  s = await status(A);
  await before('paused (consent off)', A,
    {action: 'sync_handshake', authority_generation: s.authority_generation}, 'sync_unavailable');
  await ok(A, {action: 'enable'});
  g = (await status(A)).authority_generation;
  // Enabling fences: the generation before the pause is now stale.
  await before('generation from before pause', A,
    {action: 'sync_handshake', authority_generation: s.authority_generation}, 'stale_authority');

  // Unbound profile: signed in and opted in but never enrolled.
  const U = 'sync-actions-u-' + randomUUID();
  await login(U, randomUUID()); await ok(U, {action: 'enable'});
  const su = await status(U);
  await before('unbound profile', U,
    {action: 'sync_handshake', authority_generation: su.authority_generation}, 'not_enrolled');

  // ---- Verified handshake transitions. ------------------------------------
  {
    const r = await refused('handshake for another account', A,
      {action: 'sync_handshake', authority_generation: g}, 'wrong_account_or_root',
      {mutate: {'/v1/handshake': b => ({...b, account_id: randomUUID()})}});
    assert.equal(r.calls.length, 1);
    const after = await status(A);
    assert.ok(after.authority_generation > g);
    assert.equal(after.status, 'verification_required');
    await before('sync while verification required', A,
      {action: 'sync_handshake', authority_generation: after.authority_generation}, 'sync_unavailable');
    record('substituted handshake -> integrity_blocked + fence', {before: g, after: after.authority_generation});
    // The existing helper handshake action is the only way back.
    await ok(A, {action: 'handshake'});
    const back = await status(A);
    assert.equal(back.status, 'ready');
    assert.ok(back.authority_generation > after.authority_generation);
    g = back.authority_generation;
    await ok(A, {action: 'sync_handshake', authority_generation: g});
    record('verified handshake action clears the block; sync resumes', {generation: g});
  }

  // ---- Retry and authority outcomes from the backend. ---------------------
  const pull = gen => ({action: 'sync_pull', authority_generation: gen, request: {limit: 10, cursor}});
  for (const [st, code] of [[429, 'rate_limited'], [503, 'service_unavailable'],
                            [410, 'proof_expired'], [426, 'upgrade_required'],
                            [422, 'unsupported_request'], [409, 'authority_conflict']]) {
    const r = await refused(`backend ${st}`, A, pull(g), code, {status: {'/v1/pull': st}});
    assert.equal(r.calls.length, 1);
    const after = await status(A);
    assert.equal(after.authority_generation, g, `${st} must not fence`);
    assert.equal(after.status, 'ready');
    record(`backend ${st} -> ${code}`, {fenced: false});
  }
  {
    const r = await refused('network drop', A, pull(g), 'network_unavailable', {drop: '/v1/pull'});
    assert.equal(r.calls.length, 1);
    assert.equal((await status(A)).authority_generation, g);
    record('dropped call -> network_unavailable', {fenced: false});
  }
  // 401 fences: authenticated false, generation advances, binding kept.
  {
    await refused('backend 401', A, pull(g), 'reauthentication_required', {status: {'/v1/pull': 401}});
    const after = await status(A);
    assert.ok(after.authority_generation > g);
    assert.equal(after.authenticated, false);
    assert.equal(after.binding.account_id, account);
    await before('after 401 (unauthenticated)', A, pull(after.authority_generation), 'sync_unavailable');
    record('backend 401 -> reauthentication_required + fence', {before: g, after: after.authority_generation});
    await login(A, subject, account, deviceA);
    g = (await status(A)).authority_generation;
  }
  // 403 fences and withdraws consent.
  {
    await refused('backend 403', A, pull(g), 'account_access_denied', {status: {'/v1/pull': 403}});
    const after = await status(A);
    assert.ok(after.authority_generation > g);
    assert.equal(after.consent, false);
    record('backend 403 -> account_access_denied + fence + consent off', {before: g, after: after.authority_generation});
  }

  // A pending seal on B survives every transport error above (B untouched by
  // them) and a B-side network error: journal entry still confirmable.
  {
    const gb = (await status(B)).authority_generation;
    await refused('B offline pull', B, pull(gb), 'network_unavailable', {drop: '/v1/pull'});
    await refused('B 503 ack', B, {action: 'sync_ack', authority_generation: gb, cursor}, 'service_unavailable',
      {status: {'/v1/ack': 503}});
    const c = await ok(B, {action: 'seal_committed', op_id: sealedB.op,
      operation_bytes: sealedB.r.result.operation_bytes});
    assert.equal(c.result.status, 'committed');
    record('seal journal preserved across transport errors', {committed_after_errors: true});
  }

  console.log(JSON.stringify({status: 'passed', checks, results}, null, 1));
} finally {
  await h.close();
}
