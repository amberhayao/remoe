import assert from 'node:assert/strict';
import test from 'node:test';
import { createSignalingSessionHandlers } from '../lib/signaling-session.mjs';

const OPEN = 1;
const CLOSING = 2;
const packet = Buffer.from([1, 2, 3]);

function socket(readyState = OPEN) {
  return {
    readyState,
    sent: [],
    closed: [],
    terminations: 0,
    send(...args) { this.sent.push(args); },
    close(...args) { this.closed.push(args); },
    terminate() { this.terminations++; },
  };
}

function fixture() {
  const sessions = new Map();
  const discarded = [];
  const enqueueAttempts = [];
  function register(id, host, client, managedHostId = null) {
    const session = { id, host, client, managedHostId, lastActivity: 0 };
    sessions.set(id, session);
    if (managedHostId && host) host.managedSession = session;
    return session;
  }
  function removeSession(session) {
    sessions.delete(session.id);
    if (session.managedHostId && session.host?.managedSession === session) {
      session.host.managedSession = null;
    }
  }
  return {
    sessions, register, removeSession, discarded, enqueueAttempts,
    ...createSignalingSessionHandlers({
      sessions, openState: OPEN, removeSession,
      discardPendingFor: (session, role) => { discarded.push([session.id, role]); },
      enqueueFor: (session, role, message) => enqueueAttempts.push([session.id, role, message]) <= 1,
      onManagedClientDisconnect: () => {},
    }),
  };
}

test('late messages and close from a reclaimed session leave its reused host alone', () => {
  const f = fixture();
  const host = socket();
  const oldClient = socket(CLOSING);
  const oldSession = f.register('old', host, oldClient, 'managed');
  f.removeSession(oldSession);
  const newClient = socket();
  const newSession = f.register('new', host, newClient, 'managed');

  f.relayMessage(oldClient, oldSession, 'client', packet, true);
  f.closeSignalPeer(oldClient, oldSession, 'client');

  assert.deepEqual(host.sent, []);
  assert.deepEqual(host.closed, []);
  assert.deepEqual(f.enqueueAttempts, []);
  assert.deepEqual(f.discarded, []);
  assert.equal(oldSession.lastActivity, 0);
  assert.equal(host.managedSession, newSession);
  assert.equal(f.sessions.get('new'), newSession);

  f.relayMessage(newClient, newSession, 'client', packet, true);
  f.relayMessage(host, newSession, 'host', packet, true);
  assert.deepEqual(host.sent, [[packet, { binary: true }]]);
  assert.deepEqual(newClient.sent, [[packet, { binary: true }]]);
  assert.ok(newSession.lastActivity > 0);

  f.closeSignalPeer(newClient, newSession, 'client');
  assert.deepEqual(host.closed, [[4001, 'Client disconnected']]);
  assert.deepEqual(f.discarded, [['new', 'host']]);
  assert.equal(f.sessions.size, 0);
  assert.equal(host.managedSession, null);
});

test('same invitation ID cannot make a detached session current', () => {
  const f = fixture();
  const host = socket();
  const oldClient = socket(CLOSING);
  const oldSession = f.register('same', host, oldClient, 'managed');
  f.removeSession(oldSession);
  const current = f.register('same', host, socket(), 'managed');

  f.relayMessage(oldClient, oldSession, 'client', packet, true);
  f.closeSignalPeer(oldClient, oldSession, 'client');

  assert.equal(f.sessions.get('same'), current);
  assert.equal(host.managedSession, current);
  assert.deepEqual(host.closed, []);
  assert.deepEqual(host.sent, []);
});

test('only the current socket for a role may relay or close that role', () => {
  const f = fixture();
  const client = socket();
  const host = socket();
  const current = f.register('live', host, client, 'managed');
  const formerClient = socket(CLOSING);

  f.relayMessage(formerClient, current, 'client', packet, true);
  f.closeSignalPeer(formerClient, current, 'client');
  assert.equal(current.client, client);
  assert.equal(f.sessions.get('live'), current);
  assert.deepEqual(host.sent, []);
  assert.deepEqual(host.closed, []);
});

test('an active peer still enforces binary frames and the queue limit', () => {
  const f = fixture();
  const host = socket();
  const session = f.register('invite', host, null);
  f.relayMessage(host, session, 'host', 'text', false);
  f.relayMessage(host, session, 'host', packet, true);
  f.relayMessage(host, session, 'host', packet, true);
  assert.deepEqual(f.enqueueAttempts, [['invite', 'client', packet], ['invite', 'client', packet]]);
  assert.deepEqual(host.closed, [
    [1003, 'Binary signaling messages required'], [1009, 'Pending signaling limit exceeded'],
  ]);
});

test('closing the current unmanaged host still expires its invitation', () => {
  const f = fixture();
  const host = socket();
  const client = socket();
  const session = f.register('invite', host, client);
  f.closeSignalPeer(host, session, 'host');
  assert.deepEqual(client.closed, [[4001, 'Invite expired']]);
  assert.deepEqual(f.discarded, [['invite', 'client']]);
  assert.equal(f.sessions.size, 0);
});

test('idle cleanup keeps an unused managed host online and explicitly closes a used one', () => {
  const f = fixture();
  const idleHost = socket();
  const pending = f.register('pending', idleHost, null, 'idle-managed');
  f.expireIdleSession(pending);
  assert.deepEqual(idleHost.closed, []);
  assert.equal(idleHost.terminations, 0);
  assert.equal(idleHost.managedSession, null);

  const usedHost = socket();
  const client = socket();
  const used = f.register('used', usedHost, client, 'used-managed');
  f.expireIdleSession(used);
  assert.equal(client.terminations, 1);
  assert.deepEqual(usedHost.closed, [[4001, 'Client disconnected']]);
  assert.equal(usedHost.terminations, 0);
  assert.equal(usedHost.managedSession, null);
  f.closeSignalPeer(client, used, 'client');
  assert.equal(usedHost.closed.length, 1);

  const plainHost = socket();
  const plainClient = socket();
  f.expireIdleSession(f.register('plain', plainHost, plainClient));
  assert.equal(plainHost.terminations, 1);
  assert.equal(plainClient.terminations, 1);
  assert.equal(f.sessions.size, 0);
});
