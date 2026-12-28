import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { randomBytes } from 'node:crypto';
import { once } from 'node:events';
import { mkdtempSync, rmSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import WebSocket from 'ws';
import { createStore, openDatabase } from '../lib/database.mjs';
import { tokenHash } from '../lib/security.mjs';

const randomId = () => randomBytes(24).toString('base64url');

async function fixture(t, policy) {
  const reservation = createServer().listen(0, '127.0.0.1');
  await once(reservation, 'listening');
  const { port } = reservation.address();
  await new Promise((resolve) => reservation.close(resolve));
  const origin = `http://127.0.0.1:${port}`;
  const directory = mkdtempSync(join(tmpdir(), 'remoe-connection-policy-'));
  const databasePath = join(directory, 'remoe.db');
  const database = openDatabase(databasePath);
  const sockets = [];
  let child;
  t.after(async () => {
    for (const socket of sockets) socket.terminate();
    if (child && child.exitCode === null && child.signalCode === null) {
      const exited = once(child, 'exit');
      child.kill('SIGTERM');
      await exited;
    }
    database.close();
    rmSync(directory, { recursive: true, force: true });
  });
  const store = createStore(database);
  const owner = randomId();
  const outsider = randomId();
  const hostId = randomId();
  const hostToken = randomId();
  const webToken = randomId();
  const outsiderToken = randomId();
  const refreshToken = randomId();
  const deviceId = randomId();
  const now = Date.now();
  const insertUser = database.prepare('INSERT INTO users(id, created_at) VALUES(?, ?)');
  insertUser.run(owner, now);
  insertUser.run(outsider, now);
  database.prepare(`INSERT INTO android_devices
    (id, user_id, public_key, algorithm, device_name, device_model, created_at)
    VALUES(?, ?, ?, 'ES256', 'Test Device', 'Test Model', ?)
  `).run(deviceId, owner, Buffer.alloc(0), now);
  store.createHost(hostId, owner, 'Test Host', tokenHash(hostToken));
  store.createSession(tokenHash(webToken), owner, now + 60_000);
  store.createSession(tokenHash(outsiderToken), outsider, now + 60_000);
  store.createNativeSession(tokenHash(refreshToken), owner, 'Test Device', now + 60_000, deviceId);
  const env = { ...process.env, REMOE_SIGNAL_PORT: String(port), REMOE_DATABASE_PATH: databasePath,
    REMOE_ORIGIN: origin, REMOE_RP_ID: 'localhost', NODE_ENV: 'test' };
  if (policy === undefined) delete env.REMOE_MANAGED_CONNECTION_POLICY;
  else env.REMOE_MANAGED_CONNECTION_POLICY = policy;
  child = spawn(process.execPath, ['server.mjs'], {
    cwd: new URL('..', import.meta.url), env, stdio: ['ignore', 'pipe', 'inherit'],
  });
  await Promise.race([
    once(child.stdout, 'data'),
    once(child, 'exit').then(([code]) => { throw new Error(`Signaling server exited with ${code}`); }),
  ]);
  const refresh = await fetch(`${origin}/api/client/token/refresh`, {
    method: 'POST', headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ refreshToken }),
  });
  assert.equal(refresh.status, 200);
  const { accessToken } = await refresh.json();
  const auth = {
    native: { authorization: `Bearer ${accessToken}` },
    web: { cookie: `remoe_session=${webToken}` },
    outsider: { cookie: `remoe_session=${outsiderToken}` },
  };
  const request = (path, method = 'GET', who = 'web') => fetch(`${origin}${path}`, {
    method, headers: { origin, ...auth[who] }, signal: AbortSignal.timeout(4000),
  });
  const connect = (operation, who = 'web', expected) => {
    const path = `/api/${who === 'native' ? 'client/' : ''}hosts/${hostId}/${operation}`;
    const query = expected === undefined ? '' : `?expectedConnectionId=${encodeURIComponent(expected)}`;
    return request(path + query, 'POST', who);
  };
  const ws = (path, protocol) => {
    const socket = new WebSocket(`${origin.replace('http:', 'ws:')}${path}`, protocol);
    socket.on('error', () => {});
    sockets.push(socket);
    return socket;
  };
  const openHost = async () => registered(ws('/host', `remoe-host.${hostId}.${hostToken}`));
  const rawClient = (invite) => ws(`/signal?role=client&session=${new URL(invite).hash.slice(1)}`);
  const openClient = async (invite) => registered(rawClient(invite));
  return { connect, request, openHost, openClient, rawClient, hostId, revokeDevice: () => {
    database.prepare('UPDATE android_devices SET revoked_at = ? WHERE id = ?').run(Date.now(), deviceId);
  } };
}

async function registered(socket) {
  assert.equal((await once(socket, 'message'))[0].toString(), 'registered');
  return socket;
}

async function connection(response) {
  assert.equal(response.status, 200);
  const result = await response.json();
  assert.match(result.connectionId, /^[A-Za-z0-9_-]{22}$/);
  assert.notEqual(result.connectionId, new URL(result.invite).hash.slice(1));
  return result;
}

async function conflict(response, code) {
  assert.equal(response.status, 409);
  const body = await response.json();
  assert.equal(body.code, code);
  assert.equal(body.invite, undefined);
  return body;
}

async function checkRelay(from, to, text) {
  const received = once(to, 'message');
  from.send(Buffer.from(text));
  const [bytes, binary] = await received;
  assert.equal(binary, true);
  assert.equal(bytes.toString(), text);
}

async function closeConnection(client, host) {
  const closed = Promise.all([once(client, 'close'), once(host, 'close')]);
  client.close();
  await closed;
}

test('resume is idle-only even in legacy replace mode, and stale generations cannot revive', { timeout: 12_000 }, async (t) => {
  const f = await fixture(t);
  const listing = await (await f.request('/api/client/hosts', 'GET', 'native')).json();
  assert.equal(listing.connectionPolicy, 'replace');
  assert.equal(listing.hosts[0].id, f.hostId);
  const firstHost = await f.openHost();
  const first = await connection(await f.connect('connect', 'native'));
  await conflict(await f.connect('resume', 'native', first.connectionId), 'host-in-use');
  const firstClient = await f.openClient(first.invite);
  await conflict(await f.connect('resume', 'native', first.connectionId), 'host-in-use');
  await checkRelay(firstClient, firstHost, 'resume did not disturb the live client');
  await closeConnection(firstClient, firstHost);
  await conflict(await f.connect('resume', 'native', first.connectionId), 'host-offline');
  const nextHost = await f.openHost();
  await conflict(await f.connect('resume', 'web', first.connectionId), 'connection-changed');
  const resumed = await connection(await f.connect('resume', 'native', first.connectionId));
  const nextClient = await f.openClient(resumed.invite);
  await checkRelay(nextClient, nextHost, 'resumed');
  await closeConnection(nextClient, nextHost);
  await f.openHost();
  await conflict(await f.connect('resume', 'native', first.connectionId), 'connection-changed');
  f.revokeDevice();
  assert.equal((await f.connect('resume', 'native', resumed.connectionId)).status, 401);
  assert.equal((await f.connect('connect', 'native')).status, 401);
  await connection(await f.connect('connect'));
});

test('protect keeps pending and active invites intact for both authenticated clients', { timeout: 12_000 }, async (t) => {
  const f = await fixture(t, 'protect');
  const host = await f.openHost();
  const account = await (await f.request('/api/account')).json();
  assert.equal(account.authenticated, true);
  assert.equal(account.connectionPolicy, 'protect');
  assert.equal(account.hosts[0].id, f.hostId);
  const first = await connection(await f.connect('connect'));
  for (const who of ['web', 'native']) {
    const pending = await conflict(await f.connect('connect', who), 'host-in-use');
    assert.equal(pending.takeoverAllowed, false);
    assert.equal(pending.connectionId, undefined);
  }
  const client = await f.openClient(first.invite);
  for (const who of ['web', 'native']) {
    await conflict(await f.connect('connect', who), 'host-in-use');
    await conflict(await f.connect('takeover', who, first.connectionId), 'host-in-use');
  }
  assert.equal((await f.connect('takeover', 'missing')).status, 401);
  assert.equal((await f.connect('takeover', 'outsider', first.connectionId)).status, 404);
  await checkRelay(client, host, 'protected client survived');
});

test('a conditional takeover has one winner and old callbacks cannot remove its successor', { timeout: 12_000 }, async (t) => {
  const f = await fixture(t, 'takeover');
  const firstHost = await f.openHost();
  const first = await connection(await f.connect('connect', 'native'));
  const firstClient = await f.openClient(first.invite);
  for (const who of ['web', 'native']) {
    const busy = await conflict(await f.connect('connect', who), 'host-in-use');
    assert.equal(busy.takeoverAllowed, true);
    assert.equal(busy.connectionId, first.connectionId);
  }
  assert.equal((await f.connect('takeover')).status, 400);
  await conflict(await f.connect('takeover', 'web', randomId()), 'connection-changed');
  await checkRelay(firstClient, firstHost, 'wrong generation did not evict');
  const closed = Promise.all([once(firstClient, 'close'), once(firstHost, 'close')]);
  const rivals = await Promise.all(['native', 'web'].map((who) => f.connect('takeover', who, first.connectionId)));
  assert.deepEqual(rivals.map((response) => response.status).sort(), [200, 409]);
  await conflict(rivals.find((response) => response.status === 409), 'connection-changed');
  const successor = await connection(rivals.find((response) => response.status === 200));
  assert.notEqual(successor.connectionId, first.connectionId);
  for (const [code, reason] of await closed) {
    assert.equal(code, 4001);
    assert.equal(reason.toString(), 'Replaced by a newer connection');
  }
  await conflict(await f.connect('resume', 'native', first.connectionId), 'connection-changed');
  const rejected = f.rawClient(first.invite);
  assert.equal((await once(rejected, 'message'))[0].toString(), 'error:invite-not-found');
  const nextClient = await f.openClient(successor.invite);
  const nextHost = await f.openHost();
  await checkRelay(nextClient, nextHost, 'successor survived the old closes');
});

test('revoking a host also invalidates its pending invitation while the host is rebuilding', { timeout: 12_000 }, async (t) => {
  const f = await fixture(t);
  const host = await f.openHost();
  await connection(await f.connect('connect'));
  const hostClosed = once(host, 'close');
  const pending = await connection(await f.connect('connect'));
  await hostClosed;
  const pendingClient = await f.openClient(pending.invite);
  const clientClosed = once(pendingClient, 'close');
  assert.equal((await f.request(`/api/hosts/${f.hostId}`, 'DELETE')).status, 200);
  assert.equal((await clientClosed)[0], 4001);
  assert.equal((await f.connect('resume', 'web', pending.connectionId)).status, 404);
  const rejected = f.rawClient(pending.invite);
  assert.equal((await once(rejected, 'message'))[0].toString(), 'error:invite-not-found');
});
