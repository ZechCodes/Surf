// Dependency-free vector check, not a production crypto/canonicalization library.
import assert from 'node:assert/strict';
import { createCipheriv, createDecipheriv, createPrivateKey, createPublicKey, hkdfSync, sign, verify, webcrypto } from 'node:crypto';
import { readFileSync, writeFileSync } from 'node:fs';

const path = new URL('./envelope-vector.json', import.meta.url);
const b64 = bytes => Buffer.from(bytes).toString('base64url');
const bytes = text => Buffer.from(text, 'base64url');
// This vector uses ASCII property names and safe integers only. General RFC 8785
// number/Unicode/duplicate-key validation requires a reviewed JCS implementation.
function canonical(value) {
  if (Array.isArray(value)) return '[' + value.map(canonical).join(',') + ']';
  if (value !== null && typeof value === 'object') {
    return '{' + Object.keys(value).sort().map(k => JSON.stringify(k) + ':' + canonical(value[k])).join(',') + '}';
  }
  return JSON.stringify(value);
}
function aad(op) {
  const { protocol, account_id, stream_id, device_id, op_id, collection, generation, kind, entity_id, schema, base_seq } = op;
  const { suite, key_version } = op.envelope;
  return canonical({ protocol, account_id, stream_id, device_id, op_id, collection, generation, kind, entity_id, schema, base_seq, suite, key_version });
}
function key(epochKey, op) {
  return Buffer.from(hkdfSync('sha256', epochKey, Buffer.from(op.account_id), Buffer.from(`surf-sync-v1/${op.collection}/${op.envelope.key_version}/${op.op_id}`), 32));
}
function makeFixture() {
  const epochKey = Buffer.from(Array.from({ length: 32 }, (_, i) => i));
  const seed = Buffer.from(Array.from({ length: 32 }, (_, i) => i + 64));
  const nonce = Buffer.from(Array.from({ length: 12 }, (_, i) => i));
  const privateKey = createPrivateKey({ key: Buffer.concat([Buffer.from('302e020100300506032b657004220420', 'hex'), seed]), format: 'der', type: 'pkcs8' });
  const op = {
    protocol: 1,
    account_id: '00000000-0000-4000-8000-000000000001',
    stream_id: '00000000-0000-4000-8000-000000000002',
    device_id: '00000000-0000-4000-8000-000000000003',
    op_id: '00000000-0000-4000-8000-000000000004',
    collection: 'history.visit', generation: '1', kind: 'create',
    entity_id: '1:00000000-0000-4000-8000-000000000005', schema: 1, base_seq: '0',
    envelope: { suite: 'A256GCM', key_version: 1, nonce: b64(nonce), ciphertext: '' }
  };
  const plaintext = {
    visit_id: op.entity_id,
    navigation_id: '00000000-0000-4000-8000-000000000006',
    url: 'https://example.test/final', title: 'Example visit',
    visited_at: '2026-10-17T12:00:00.000Z', transition: 'link',
    redirect_chain: ['https://example.test/start', 'https://example.test/final']
  };
  const derived = key(epochKey, op);
  const cipher = createCipheriv('aes-256-gcm', derived, nonce);
  cipher.setAAD(Buffer.from(aad(op)));
  op.envelope.ciphertext = b64(Buffer.concat([cipher.update(canonical(plaintext)), cipher.final(), cipher.getAuthTag()]));
  const unsigned = canonical(op);
  op.signature = b64(sign(null, Buffer.from(unsigned), privateKey));
  return {
    warning: 'PUBLIC TEST KEYS ONLY. Never reuse these keys or nonces in a real client.',
    epoch_key_hex: epochKey.toString('hex'), signing_seed_hex: seed.toString('hex'),
    signing_public_spki_hex: createPublicKey(privateKey).export({ format: 'der', type: 'spki' }).toString('hex'),
    derived_key_hex: derived.toString('hex'), aad_utf8: aad(op),
    plaintext, plaintext_utf8: canonical(plaintext), unsigned_utf8: unsigned, operation: op
  };
}
function decrypt(fixture, op) {
  const cipher = bytes(op.envelope.ciphertext);
  const decipher = createDecipheriv('aes-256-gcm', key(Buffer.from(fixture.epoch_key_hex, 'hex'), op), bytes(op.envelope.nonce));
  decipher.setAAD(Buffer.from(aad(op)));
  decipher.setAuthTag(cipher.subarray(-16));
  return Buffer.concat([decipher.update(cipher.subarray(0, -16)), decipher.final()]).toString('utf8');
}
if (process.argv.includes('--write-fixture')) {
  writeFileSync(path, JSON.stringify(makeFixture(), null, 2) + '\n');
  console.log('Wrote deterministic public test vector.');
} else {
  const fixture = JSON.parse(readFileSync(path, 'utf8'));
  assert.deepEqual(makeFixture(), fixture, 'golden vector changed');
  assert.equal(decrypt(fixture, fixture.operation), fixture.plaintext_utf8);
  const publicKey = createPublicKey({ key: Buffer.from(fixture.signing_public_spki_hex, 'hex'), format: 'der', type: 'spki' });
  assert(verify(null, Buffer.from(fixture.unsigned_utf8), publicKey, bytes(fixture.operation.signature)));
  // Test a separate WebCrypto call surface used by a possible client adapter.
  const imported = await webcrypto.subtle.importKey('raw', Buffer.from(fixture.derived_key_hex, 'hex'), 'AES-GCM', false, ['decrypt']);
  const opened = await webcrypto.subtle.decrypt({ name: 'AES-GCM', iv: bytes(fixture.operation.envelope.nonce), additionalData: Buffer.from(fixture.aad_utf8), tagLength: 128 }, imported, bytes(fixture.operation.envelope.ciphertext));
  assert.equal(Buffer.from(opened).toString('utf8'), fixture.plaintext_utf8);
  const mutations = {
    protocol: 2, account_id: 'other-account', stream_id: 'other-stream', device_id: 'other-device',
    op_id: 'other-operation', collection: 'agent.run', generation: '2', kind: 'replace',
    entity_id: '1:other-entity', schema: 2, base_seq: '7'
  };
  for (const [field, value] of Object.entries(mutations)) {
    const modified = structuredClone(fixture.operation);
    modified[field] = value;
    assert.throws(() => decrypt(fixture, modified), `AAD transplant: ${field}`);
    const { signature, ...unsigned } = modified;
    assert(!verify(null, Buffer.from(canonical(unsigned)), publicKey, bytes(signature)), field);
  }
  for (const [field, value] of Object.entries({ suite: 'different-suite', key_version: 2, nonce: b64(Buffer.alloc(12, 99)) })) {
    const modified = structuredClone(fixture.operation);
    modified.envelope[field] = value;
    assert.throws(() => decrypt(fixture, modified), field);
  }
  const modified = structuredClone(fixture.operation);
  const ciphertext = bytes(modified.envelope.ciphertext);
  ciphertext[0] ^= 1;
  modified.envelope.ciphertext = b64(ciphertext);
  assert.throws(() => decrypt(fixture, modified), 'ciphertext tampering');
  console.log('PASS golden HKDF/AES-GCM/Ed25519 envelope; WebCrypto decrypt; 15 tamper/transplant cases.');
}
