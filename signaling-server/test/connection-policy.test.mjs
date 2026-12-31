import assert from 'node:assert/strict';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { createStore, openDatabase } from '../lib/database.mjs';

test('v4 hosts default to protection, persist choices independently, and never inherit a replaced owner preference', (t) => {
  const directory = mkdtempSync(join(tmpdir(), 'paired-policy-'));
  const file = join(directory, 'policy.sqlite');
  let db = openDatabase(file);
  t.after(() => {
    if (db.open) db.close();
    assert.ok(directory.startsWith(join(tmpdir(), 'paired-policy-')));
    rmSync(directory, { recursive: true, force: true });
  });
  db.exec(`ALTER TABLE hosts DROP COLUMN confirm_takeover;
           ALTER TABLE hosts DROP COLUMN connection_policy;
           DELETE FROM schema_migrations WHERE version >= 5;
           INSERT INTO users(id, created_at) VALUES ('owner', 1), ('other', 1);
           INSERT INTO hosts(id, user_id, name, device_token_hash, created_at, last_seen_at)
             VALUES ('first', 'owner', 'Test A', 'fixture-a', 1, 1), ('second', 'owner', 'Test B', 'fixture-b', 1, 1);`);
  db.close();
  db = openDatabase(file);
  let store = createStore(db);
  assert.equal(store.hostById('first').connection_policy, 'protect');
  assert.equal(store.setConnectionPolicy('first', 'other', 'replace'), false);
  assert.equal(store.setConnectionPolicy('first', 'owner', 'replace'), true);
  assert.throws(() => store.setConnectionPolicy('first', 'owner', 'unknown'), /CHECK/);
  db.close();
  db = openDatabase(file);
  store = createStore(db);
  assert.equal(store.hostById('first').connection_policy, 'replace');
  assert.equal(store.hostById('second').connection_policy, 'protect');
  assert.equal(store.hostById('first').name, 'Test A');
  store.rebindHost('first', 'other', 'New binding', 'fixture-c');
  assert.equal(store.hostForUser('first', 'other').connection_policy, 'protect');
  assert.equal(store.hostForUser('first', 'owner'), undefined);
});

test('v5 keeps the legacy two-value CHECK and normalizes confirmed takeover through every host lookup', (t) => {
  const directory = mkdtempSync(join(tmpdir(), 'paired-policy-'));
  const file = join(directory, 'policy.sqlite');
  let db = openDatabase(file);
  t.after(() => {
    if (db.open) db.close();
    assert.ok(directory.startsWith(join(tmpdir(), 'paired-policy-')));
    rmSync(directory, { recursive: true, force: true });
  });
  db.exec(`ALTER TABLE hosts DROP COLUMN confirm_takeover;
           DELETE FROM schema_migrations WHERE version = 6;
           INSERT INTO users(id, created_at) VALUES ('owner', 1), ('other', 1);
           INSERT INTO hosts(id, user_id, name, device_token_hash, created_at, last_seen_at, connection_policy)
             VALUES ('first', 'owner', 'Test A', 'fixture-a', 1, 1, 'replace'),
                    ('second', 'owner', 'Test B', 'fixture-b', 1, 1, 'protect');`);
  db.close();
  db = openDatabase(file);
  let store = createStore(db);
  const rawPolicy = () => db.prepare(
    'SELECT connection_policy, confirm_takeover FROM hosts WHERE id = ?',
  ).get('first');
  const assertPolicyInAllLookups = (user, expected) => {
    assert.equal(store.hostById('first').connection_policy, expected);
    assert.equal(store.hostForUser('first', user).connection_policy, expected);
    assert.equal(store.hostsForUser(user).find((host) => host.id === 'first')?.connection_policy, expected);
  };
  assertPolicyInAllLookups('owner', 'replace');
  assert.deepEqual(rawPolicy(), { connection_policy: 'replace', confirm_takeover: 0 });
  assert.throws(() => db.prepare('UPDATE hosts SET connection_policy = ? WHERE id = ?')
    .run('takeover', 'first'), /CHECK/);
  assert.equal(store.setConnectionPolicy('first', 'other', 'takeover'), false);
  assert.equal(store.setConnectionPolicy('first', 'owner', 'takeover'), true);
  assert.deepEqual(rawPolicy(), { connection_policy: 'protect', confirm_takeover: 1 });
  db.close();
  db = openDatabase(file);
  store = createStore(db);
  assertPolicyInAllLookups('owner', 'takeover');
  assert.equal(store.hostForUser('second', 'owner').connection_policy, 'protect');
  for (const policy of ['replace', 'protect']) {
    assert.equal(store.setConnectionPolicy('first', 'owner', policy), true);
    assertPolicyInAllLookups('owner', policy);
    assert.deepEqual(rawPolicy(), { connection_policy: policy, confirm_takeover: 0 });
    assert.equal(store.setConnectionPolicy('first', 'owner', 'takeover'), true);
  }
  store.rebindHost('first', 'other', 'New binding', 'fixture-c');
  assertPolicyInAllLookups('other', 'protect');
  assert.equal(store.hostForUser('first', 'owner'), undefined);
  assert.deepEqual(rawPolicy(), { connection_policy: 'protect', confirm_takeover: 0 });
});
