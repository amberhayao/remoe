import assert from 'node:assert/strict';
import { generateKeyPairSync, randomBytes, sign } from 'node:crypto';
import { on, once } from 'node:events';
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { after, before, test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';
import WebSocket from 'ws';
import { createStore, openDatabase } from '../lib/database.mjs';
import { tokenHash } from '../lib/security.mjs';

const port = 18080 + Math.floor(Math.random() * 1000);
const testDirectory = mkdtempSync(join(tmpdir(), 'remoe-signal-test-'));
const databasePath = join(testDirectory, 'remoe.db');
const testUserId = 'test_user_123456789';
const testHostId = 'test_host_123456789';
const testHostToken = 'host_token_abcdefghijklmnopqrstuvwxyz123456';
const testWebSession = 'web_session_abcdefghijklmnopqrstuvwxyz123456';
const testCredentialId = 'credential_abcdefghijklmnopqrstuvwxyz123456';
const testStaleConnectGraceMs = 1200;
let serverProcess;

before(async () => {
  const database = openDatabase(databasePath);
  const store = createStore(database);
  database.prepare('INSERT INTO users(id, created_at) VALUES(?, ?)').run(testUserId, Date.now());
  store.createHost(testHostId, testUserId, 'Test managed Host', tokenHash(testHostToken));
  store.createSession(tokenHash(testWebSession), testUserId, Date.now() + 60_000);
  store.addPasskey({
    credentialId: testCredentialId,
    userId: testUserId,
    publicKey: Buffer.from([1, 2, 3]),
    counter: 0,
    transports: JSON.stringify(['internal']),
    backupEligible: 0,
    backupState: 0,
    createdAt: Date.now(),
  });
  database.close();
  await startTestServer();
});

after(async () => {
  try {
    await stopTestServer();
  } finally {
    rmSync(testDirectory, { recursive: true, force: true });
  }
});

async function startTestServer() {
  serverProcess = spawn(process.execPath, ['server.mjs'], {
    cwd: new URL('..', import.meta.url),
    env: {
      ...process.env,
      REMOE_SIGNAL_HOST: '127.0.0.1',
      REMOE_SIGNAL_PORT: String(port),
      REMOE_DATABASE_PATH: databasePath,
      REMOE_ORIGIN: `http://localhost:${port}`,
      REMOE_RP_ID: 'localhost',
      // 让"收回残局"这条用例不用真的等 20 秒。
      REMOE_STALE_CONNECT_GRACE_MS: String(testStaleConnectGraceMs),
    },
    stdio: ['ignore', 'pipe', 'inherit'],
  });
  const signal = AbortSignal.timeout(8000);
  await Promise.race([
    once(serverProcess.stdout, 'data', { signal }),
    once(serverProcess, 'exit', { signal }).then(([code]) => {
      throw new Error(`Test signaling server exited before listening (${code})`);
    }),
  ]);
}

async function stopTestServer() {
  const child = serverProcess;
  serverProcess = undefined;
  if (!child?.pid || child.exitCode !== null || child.signalCode !== null) return;
  const exited = once(child, 'exit', { signal: AbortSignal.timeout(8000) });
  child.kill('SIGTERM');
  await exited;
}

function connect(role, session = 'test_session_1234') {
  return new WebSocket(`ws://127.0.0.1:${port}/signal?session=${session}&role=${role}`);
}

async function connectRegistered(role, session = 'test_session_1234') {
  const socket = connect(role, session);
  const opened = once(socket, 'open');
  const registration = once(socket, 'message');
  await opened;
  const [message, isBinary] = await registration;
  assert.equal(isBinary, false);
  assert.equal(message.toString(), 'registered');
  return socket;
}

async function expectRejected(role, session, expected) {
  const socket = connect(role, session);
  const response = once(socket, 'message');
  const closed = once(socket, 'close');
  await once(socket, 'open');
  const [message, isBinary] = await response;
  assert.equal(isBinary, false);
  assert.equal(message.toString(), `error:${expected}`);
  await closed;
}

async function startAndroidBinding() {
  const response = await fetch(`http://127.0.0.1:${port}/api/android/bind/start`, {
    method: 'POST',
    headers: {
      cookie: `remoe_session=${testWebSession}`,
      origin: `http://localhost:${port}`,
      'content-type': 'application/json',
    },
    body: '{}',
  });
  assert.equal(response.status, 200);
  return response.json();
}

async function claimAndroidBinding(started, clientSecret, deviceName = 'Test phone') {
  const token = new URL(started.qrUri).searchParams.get('token');
  return fetch(`http://127.0.0.1:${port}/api/android/bind/claim`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({
      token,
      clientSecret,
      deviceName,
      deviceModel: 'HONOR test model',
    }),
  });
}

function createAndroidIdentity() {
  const { privateKey, publicKey } = generateKeyPairSync('ec', { namedCurve: 'prime256v1' });
  return {
    deviceId: randomBytes(24).toString('base64url'),
    privateKey,
    publicKey: publicKey.export({ format: 'der', type: 'spki' }).toString('base64url'),
  };
}

function androidDeviceMessage(type, ...fields) {
  return Buffer.from([`remoe-android-device-${type}-v1`, ...fields].join('\n'), 'utf8');
}

async function approveAndroidBinding(started) {
  return fetch(`http://127.0.0.1:${port}/api/android/bind/approve`, {
    method: 'POST',
    headers: {
      cookie: `remoe_session=${testWebSession}`,
      origin: `http://localhost:${port}`,
      'content-type': 'application/json',
    },
    body: JSON.stringify({ bindingId: started.bindingId }),
  });
}

async function finishAndroidRegistration(started, clientSecret, identity) {
  const optionsResponse = await fetch(
    `http://127.0.0.1:${port}/api/android/device/register/options`, {
      method: 'POST',
      headers: {
        authorization: `Bearer ${clientSecret}`,
        'content-type': 'application/json',
      },
      body: JSON.stringify({ bindingId: started.bindingId }),
    });
  assert.equal(optionsResponse.status, 200);
  const options = await optionsResponse.json();
  const signature = sign(
    'sha256',
    androidDeviceMessage(
      'register', options.ceremonyId, options.challenge, started.bindingId,
      identity.deviceId, identity.publicKey,
    ),
    identity.privateKey,
  ).toString('base64url');
  const verifyResponse = await fetch(
    `http://127.0.0.1:${port}/api/android/device/register/verify`, {
      method: 'POST',
      headers: {
        authorization: `Bearer ${clientSecret}`,
        'content-type': 'application/json',
      },
      body: JSON.stringify({
        bindingId: started.bindingId,
        ceremonyId: options.ceremonyId,
        deviceId: identity.deviceId,
        publicKey: identity.publicKey,
        signature,
      }),
    });
  return { options, verifyResponse };
}

test('relays binary messages in both directions', async () => {
  const host = await connectRegistered('host');
  const client = await connectRegistered('client');

  const hostMessage = once(host, 'message');
  client.send(Buffer.from([1, 2, 3]));
  const [hostData, hostBinary] = await hostMessage;
  assert.equal(hostBinary, true);
  assert.deepEqual(hostData, Buffer.from([1, 2, 3]));

  const clientMessage = once(client, 'message');
  host.send(Buffer.from([4, 5, 6]));
  const [clientData, clientBinary] = await clientMessage;
  assert.equal(clientBinary, true);
  assert.deepEqual(clientData, Buffer.from([4, 5, 6]));
  host.close();
  client.close();
});

test('rejects a client when the host invite is absent', async () => {
  await expectRejected('client', 'missing_session_1234', 'invite-not-found');
});

test('rejects duplicate roles', async () => {
  const first = await connectRegistered('host', 'duplicate_session');
  await expectRejected('host', 'duplicate_session', 'host-in-use');
  first.close();
});

test('expires the invite when its host disconnects', async () => {
  const session = 'reusable_session_1234';
  const firstHost = await connectRegistered('host', session);
  const firstClient = await connectRegistered('client', session);
  const clientClosed = once(firstClient, 'close');
  firstHost.close();
  await once(firstHost, 'close');
  await clientClosed;

  await expectRejected('client', session, 'invite-not-found');

  const secondHost = await connectRegistered('host', session);
  const secondClient = await connectRegistered('client', session);
  const freshMessage = once(secondClient, 'message');
  secondHost.send(Buffer.from('fresh'));
  const [data] = await freshMessage;
  assert.equal(data.toString(), 'fresh');
  secondHost.close();
  secondClient.close();
});

test('assigns an authenticated managed Host without exposing an invite to the user', async () => {
  const host = new WebSocket(`ws://127.0.0.1:${port}/host`,
    `remoe-host.${testHostId}.${testHostToken}`);
  const registration = once(host, 'message');
  await once(host, 'open');
  assert.equal((await registration)[0].toString(), 'registered');

  const accountResponse = await fetch(`http://127.0.0.1:${port}/api/account`, {
    headers: { cookie: `remoe_session=${testWebSession}` },
  });
  const account = await accountResponse.json();
  assert.equal(account.authenticated, true);
  assert.equal(account.accountId, testUserId);
  assert.equal(account.hosts[0].online, true);

  const connectResponse = await fetch(
    `http://127.0.0.1:${port}/api/hosts/${testHostId}/connect`, {
      method: 'POST',
      headers: {
        cookie: `remoe_session=${testWebSession}`,
        origin: `http://localhost:${port}`,
        'content-type': 'application/json',
      },
      body: '{}',
    });
  assert.equal(connectResponse.status, 200);
  const { invite } = await connectResponse.json();
  const session = new URL(invite).hash.slice(1);
  assert.match(session, /^[A-Za-z0-9_-]{20,64}$/);

  const client = await connectRegistered('client', session);
  const hostMessage = once(host, 'message');
  client.send(Buffer.from([7, 8, 9]));
  const [hostData, hostBinary] = await hostMessage;
  assert.equal(hostBinary, true);
  assert.deepEqual(hostData, Buffer.from([7, 8, 9]));
  client.close();
  host.close();
});

test('reclaims a managed Host after the previous session loses its client', async () => {
  const host = new WebSocket(`ws://127.0.0.1:${port}/host`,
    `remoe-host.${testHostId}.${testHostToken}`);
  const registration = once(host, 'message');
  await once(host, 'open');
  assert.equal((await registration)[0].toString(), 'registered');

  const connect = () => fetch(`http://127.0.0.1:${port}/api/hosts/${testHostId}/connect`, {
    method: 'POST',
    headers: {
      cookie: `remoe_session=${testWebSession}`,
      origin: `http://localhost:${port}`,
      'content-type': 'application/json',
    },
    body: '{}',
  });

  // 第一次拿到邀请，但**故意不接客户端** —— 这正是"客户端不干净地消失"之后留下的样子。
  const first = await connect();
  assert.equal(first.status, 200);
  const firstInvite = (await first.json()).invite;

  // ★ 紧接着再要一次：**仍在宽限期内，必须照旧拒绝** ——
  //   否则会踩掉"刚拿到邀请、正在连"的那一次。
  const immediate = await connect();
  assert.equal(immediate.status, 409);

  // 宽限期过后：客户端始终没出现 ⇒ 残局应当被收回，而不是永远占着。
  await new Promise((resolve) => setTimeout(resolve, 1400));
  const reclaimed = await connect();
  assert.equal(reclaimed.status, 200);
  const secondInvite = (await reclaimed.json()).invite;
  assert.notEqual(secondInvite, firstInvite);

  host.close();
});

test('pairs a new Host to an authenticated account', async () => {
  const pairingSocket = new WebSocket(`ws://127.0.0.1:${port}/host`, 'remoe-pair.new');
  const pairingMessage = once(pairingSocket, 'message');
  await once(pairingSocket, 'open');
  const code = (await pairingMessage)[0].toString().replace('pairing:', '');
  assert.match(code, /^[A-Z2-9]{4}-[A-Z2-9]{4}$/);

  const pairedMessage = once(pairingSocket, 'message');
  const response = await fetch(`http://127.0.0.1:${port}/api/hosts/pair`, {
    method: 'POST',
    headers: {
      cookie: `remoe_session=${testWebSession}`,
      origin: `http://localhost:${port}`,
      'content-type': 'application/json',
    },
    body: JSON.stringify({ code, name: 'New paired Host' }),
  });
  assert.equal(response.status, 200);
  const paired = (await pairedMessage)[0].toString();
  assert.match(paired, /^paired:[A-Za-z0-9_-]{16,64}:[A-Za-z0-9_-]{32,128}$/);
});

test('repairs an existing Host by keeping its id and rotating its token', async () => {
  const repairSocket = new WebSocket(`ws://127.0.0.1:${port}/host`,
    `remoe-pair.${testHostId}.${testHostToken}`);
  const pairingMessage = once(repairSocket, 'message');
  await once(repairSocket, 'open');
  const code = (await pairingMessage)[0].toString().replace('pairing:', '');

  const pairedMessage = once(repairSocket, 'message');
  const response = await fetch(`http://127.0.0.1:${port}/api/hosts/pair`, {
    method: 'POST',
    headers: {
      cookie: `remoe_session=${testWebSession}`,
      origin: `http://localhost:${port}`,
      'content-type': 'application/json',
    },
    body: JSON.stringify({ code, name: 'Repaired Host' }),
  });
  assert.equal(response.status, 200);
  const [prefix, repairedId, repairedToken] = (await pairedMessage)[0].toString().split(':');
  assert.equal(prefix, 'paired');
  assert.equal(repairedId, testHostId);
  assert.notEqual(repairedToken, testHostToken);

  const host = new WebSocket(`ws://127.0.0.1:${port}/host`,
    `remoe-host.${repairedId}.${repairedToken}`);
  const registration = once(host, 'message');
  await once(host, 'open');
  assert.equal((await registration)[0].toString(), 'registered');
  host.close();
});

test('issues WebAuthn registration and discoverable login challenges', async () => {
  const headers = {
    origin: `http://localhost:${port}`,
    'content-type': 'application/json',
  };
  const registrationResponse = await fetch(
    `http://127.0.0.1:${port}/api/auth/register/options`, {
      method: 'POST', headers, body: '{}',
    });
  assert.equal(registrationResponse.status, 200);
  assert.match(registrationResponse.headers.get('set-cookie'), /remoe_ceremony=/);
  const registration = await registrationResponse.json();
  assert.equal(registration.rp.id, 'localhost');
  assert.equal(registration.authenticatorSelection.authenticatorAttachment, 'platform');
  assert.equal(registration.authenticatorSelection.residentKey, 'preferred');
  assert.equal(registration.authenticatorSelection.requireResidentKey, false);
  assert.equal(registration.authenticatorSelection.userVerification, 'required');
  assert.ok(registration.challenge.length >= 32);

  const compatibilityResponse = await fetch(
    `http://127.0.0.1:${port}/api/auth/register/options`, {
      method: 'POST', headers, body: JSON.stringify({ compatibilityMode: true }),
    });
  assert.equal(compatibilityResponse.status, 200);
  const compatibility = await compatibilityResponse.json();
  assert.equal(compatibility.authenticatorSelection.authenticatorAttachment, 'platform');
  assert.equal('residentKey' in compatibility.authenticatorSelection, false);
  assert.equal(compatibility.authenticatorSelection.requireResidentKey, false);
  assert.equal(compatibility.authenticatorSelection.userVerification, 'required');

  const loginResponse = await fetch(`http://127.0.0.1:${port}/api/auth/login/options`, {
    method: 'POST', headers, body: '{}',
  });
  assert.equal(loginResponse.status, 200);
  const authentication = await loginResponse.json();
  assert.equal(authentication.rpId, 'localhost');
  assert.equal(authentication.userVerification, 'required');
  assert.deepEqual(authentication.allowCredentials, []);

  const localLoginResponse = await fetch(`http://127.0.0.1:${port}/api/auth/login/options`, {
    method: 'POST', headers,
    body: JSON.stringify({ credentialIds: [testCredentialId, 'invalid'] }),
  });
  assert.equal(localLoginResponse.status, 200);
  const localAuthentication = await localLoginResponse.json();
  assert.deepEqual(localAuthentication.allowCredentials, [{
    id: testCredentialId,
    type: 'public-key',
    transports: ['internal'],
  }]);

  const unknownLoginResponse = await fetch(`http://127.0.0.1:${port}/api/auth/login/options`, {
    method: 'POST', headers,
    body: JSON.stringify({ credentialIds: ['credential_unknown_123456789'] }),
  });
  assert.equal(unknownLoginResponse.status, 400);
  assert.deepEqual(await unknownLoginResponse.json(), { error: 'Passkey is not registered' });
});

test('refreshes an authenticated login as a browser-session cookie', async () => {
  const response = await fetch(`http://127.0.0.1:${port}/api/account`, {
    headers: { cookie: `remoe_session=${testWebSession}` },
  });
  assert.equal(response.status, 200);
  const setCookie = response.headers.get('set-cookie');
  assert.match(setCookie, /^remoe_session=/);
  assert.match(setCookie, /HttpOnly/);
  assert.doesNotMatch(setCookie, /Max-Age|Expires/i);
});

test('authorizes a native client through the signed-in browser', async () => {
  const startResponse = await fetch(`http://127.0.0.1:${port}/api/client/device/start`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ clientName: 'Test Windows client' }),
  });
  assert.equal(startResponse.status, 200);
  const started = await startResponse.json();
  assert.match(started.userCode, /^[A-Z2-9]{4}-[A-Z2-9]{4}$/);
  assert.equal(new URL(started.verificationUrl).searchParams.get('clientCode'), started.userCode);

  const pendingResponse = await fetch(`http://127.0.0.1:${port}/api/client/device/poll`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ requestId: started.requestId, deviceSecret: started.deviceSecret }),
  });
  assert.equal(pendingResponse.status, 202);
  assert.deepEqual(await pendingResponse.json(), { status: 'pending' });

  const inspectResponse = await fetch(
    `http://127.0.0.1:${port}/api/client/device/authorization?code=${started.userCode}`, {
      headers: { cookie: `remoe_session=${testWebSession}` },
    });
  assert.equal(inspectResponse.status, 200);
  assert.equal((await inspectResponse.json()).clientName, 'Test Windows client');

  const authorizeResponse = await fetch(
    `http://127.0.0.1:${port}/api/client/device/authorize`, {
      method: 'POST',
      headers: {
        cookie: `remoe_session=${testWebSession}`,
        origin: `http://localhost:${port}`,
        'content-type': 'application/json',
      },
      body: JSON.stringify({ code: started.userCode }),
    });
  assert.equal(authorizeResponse.status, 200);

  const pollResponse = await fetch(`http://127.0.0.1:${port}/api/client/device/poll`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ requestId: started.requestId, deviceSecret: started.deviceSecret }),
  });
  assert.equal(pollResponse.status, 200);
  const authorized = await pollResponse.json();
  assert.equal(authorized.status, 'authorized');
  assert.ok(authorized.accessToken.length >= 32);
  assert.ok(authorized.refreshToken.length >= 32);

  const hostsResponse = await fetch(`http://127.0.0.1:${port}/api/client/hosts`, {
    headers: { authorization: `Bearer ${authorized.accessToken}` },
  });
  assert.equal(hostsResponse.status, 200);
  const hosts = await hostsResponse.json();
  assert.equal(hosts.hosts[0].id, testHostId);

  const refreshResponse = await fetch(`http://127.0.0.1:${port}/api/client/token/refresh`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ refreshToken: authorized.refreshToken }),
  });
  assert.equal(refreshResponse.status, 200);
  assert.ok((await refreshResponse.json()).accessToken.length >= 32);

  const logoutResponse = await fetch(`http://127.0.0.1:${port}/api/client/logout`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ refreshToken: authorized.refreshToken }),
  });
  assert.equal(logoutResponse.status, 200);
  const revokedResponse = await fetch(`http://127.0.0.1:${port}/api/client/token/refresh`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ refreshToken: authorized.refreshToken }),
  });
  assert.equal(revokedResponse.status, 401);
});

test('binds Android only after the browser confirms matching device details', async () => {
  const started = await startAndroidBinding();
  const qr = new URL(started.qrUri);
  assert.equal(qr.protocol, 'remoe:');
  assert.equal(qr.hostname, 'bind');
  assert.equal(qr.searchParams.get('server'), `http://localhost:${port}`);
  assert.equal(started.qrUri.includes(testUserId), false);
  assert.ok(started.expiresAt > Date.now());

  const clientSecret = 'android_client_secret_abcdefghijklmnopqrstuvwxyz123456';
  const claimResponse = await claimAndroidBinding(started, clientSecret, 'Alice phone');
  assert.equal(claimResponse.status, 200);
  const claimed = await claimResponse.json();
  assert.equal(claimed.status, 'claimed');
  assert.equal(claimed.deviceName, 'Alice phone');
  assert.match(claimed.comparisonCode, /^[A-Z2-9]{4}-[A-Z2-9]{4}$/);
  const database = openDatabase(databasePath);
  const storedBinding = database.prepare('SELECT * FROM android_bindings WHERE id = ?')
    .get(started.bindingId);
  database.close();
  assert.notEqual(storedBinding.client_secret_hash, clientSecret);
  assert.equal(JSON.stringify(storedBinding).includes(new URL(started.qrUri).searchParams.get('token')), false);

  const webStatusResponse = await fetch(
    `http://127.0.0.1:${port}/api/android/bind/status?id=${started.bindingId}`, {
      headers: { cookie: `remoe_session=${testWebSession}` },
    });
  assert.equal(webStatusResponse.status, 200);
  const webStatus = await webStatusResponse.json();
  assert.equal(webStatus.deviceModel, 'HONOR test model');
  assert.equal(webStatus.comparisonCode, claimed.comparisonCode);

  const approveResponse = await approveAndroidBinding(started);
  assert.equal(approveResponse.status, 200);
  assert.equal((await approveResponse.json()).status, 'approved');

  const identity = createAndroidIdentity();
  const registration = await finishAndroidRegistration(started, clientSecret, identity);
  assert.ok(registration.options.ceremonyId.length >= 32);
  assert.ok(registration.options.challenge.length >= 32);
  assert.equal(registration.verifyResponse.status, 200);
  const tokens = await registration.verifyResponse.json();
  assert.ok(tokens.refreshToken.length >= 32);

  const androidStatusResponse = await fetch(
    `http://127.0.0.1:${port}/api/android/bind/status?id=${started.bindingId}`, {
      headers: { authorization: `Bearer ${clientSecret}` },
    });
  assert.equal(androidStatusResponse.status, 200);
  assert.equal((await androidStatusResponse.json()).status, 'completed');
});

test('allows multiple device keys for one account and logs in by signed challenge', async () => {
  const started = await startAndroidBinding();
  const clientSecret = 'second_device_secret_abcdefghijklmnopqrstuvwxyz123456';
  assert.equal((await claimAndroidBinding(started, clientSecret, 'Second phone')).status, 200);
  assert.equal((await approveAndroidBinding(started)).status, 200);
  const identity = createAndroidIdentity();
  const registration = await finishAndroidRegistration(started, clientSecret, identity);
  assert.equal(registration.verifyResponse.status, 200);

  const database = openDatabase(databasePath);
  const devices = database.prepare(
    'SELECT * FROM android_devices WHERE user_id = ? ORDER BY created_at').all(testUserId);
  database.close();
  assert.equal(devices.length, 2);
  assert.notEqual(devices[0].id, devices[1].id);

  const response = await fetch(`http://127.0.0.1:${port}/api/android/device/login/options`, {
    method: 'POST',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ deviceId: identity.deviceId }),
  });
  assert.equal(response.status, 200);
  const login = await response.json();
  assert.ok(login.ceremonyId.length >= 32);
  assert.ok(login.challenge.length >= 32);
  const signature = sign(
    'sha256',
    androidDeviceMessage('login', login.ceremonyId, login.challenge, identity.deviceId),
    identity.privateKey,
  ).toString('base64url');
  const verifyResponse = await fetch(
    `http://127.0.0.1:${port}/api/android/device/login/verify`, {
      method: 'POST',
      headers: { 'content-type': 'application/json' },
      body: JSON.stringify({
        ceremonyId: login.ceremonyId,
        deviceId: identity.deviceId,
        signature,
      }),
    });
  assert.equal(verifyResponse.status, 200);
  assert.ok((await verifyResponse.json()).refreshToken.length >= 32);
});

test('allows only one Android claimant and rejects QR reuse', async () => {
  const started = await startAndroidBinding();
  const secrets = [
    'first_android_secret_abcdefghijklmnopqrstuvwxyz123456',
    'second_android_secret_abcdefghijklmnopqrstuvwxyz123456',
  ];
  const responses = await Promise.all(secrets.map((secret) =>
    claimAndroidBinding(started, secret)));
  assert.deepEqual(responses.map((response) => response.status).sort(), [200, 409]);

  const reuse = await claimAndroidBinding(
    started, 'third_android_secret_abcdefghijklmnopqrstuvwxyz123456');
  assert.equal(reuse.status, 409);
});

test('reports rejected and expired Android bindings as terminal states', async () => {
  const rejected = await startAndroidBinding();
  const clientSecret = 'rejected_android_secret_abcdefghijklmnopqrstuvwxyz123456';
  assert.equal((await claimAndroidBinding(rejected, clientSecret)).status, 200);
  const rejectResponse = await fetch(`http://127.0.0.1:${port}/api/android/bind/reject`, {
    method: 'POST',
    headers: {
      cookie: `remoe_session=${testWebSession}`,
      origin: `http://localhost:${port}`,
      'content-type': 'application/json',
    },
    body: JSON.stringify({ bindingId: rejected.bindingId }),
  });
  assert.equal(rejectResponse.status, 200);
  assert.equal((await rejectResponse.json()).status, 'rejected');

  const approveRejected = await fetch(`http://127.0.0.1:${port}/api/android/bind/approve`, {
    method: 'POST',
    headers: {
      cookie: `remoe_session=${testWebSession}`,
      origin: `http://localhost:${port}`,
      'content-type': 'application/json',
    },
    body: JSON.stringify({ bindingId: rejected.bindingId }),
  });
  assert.equal(approveRejected.status, 409);

  const expired = await startAndroidBinding();
  const database = openDatabase(databasePath);
  database.prepare('UPDATE android_bindings SET expires_at = ? WHERE id = ?')
    .run(Date.now() - 1, expired.bindingId);
  database.close();
  const expiredStatusResponse = await fetch(
    `http://127.0.0.1:${port}/api/android/bind/status?id=${expired.bindingId}`, {
      headers: { cookie: `remoe_session=${testWebSession}` },
    });
  assert.equal(expiredStatusResponse.status, 200);
  assert.equal((await expiredStatusResponse.json()).status, 'expired');
  assert.equal((await claimAndroidBinding(
    expired, 'expired_android_secret_abcdefghijklmnopqrstuvwxyz123456')).status, 409);
});

function policyFixtureId() {
  return randomBytes(24).toString('base64url');
}

function seedPolicyLogin(store, userId) {
  const webSession = policyFixtureId();
  const refreshToken = policyFixtureId();
  const expiresAt = Date.now() + 60 * 60_000;
  store.createSession(tokenHash(webSession), userId, expiresAt);
  store.createNativeSession(tokenHash(refreshToken), userId, 'Policy test client', expiresAt);
  return { userId, webSession, refreshToken };
}

function seedConnectionPolicyFixture() {
  const database = openDatabase(databasePath);
  try {
    const store = createStore(database);
    const account = () => {
      const userId = policyFixtureId();
      database.prepare('INSERT INTO users(id, created_at) VALUES(?, ?)').run(userId, Date.now());
      return seedPolicyLogin(store, userId);
    };
    const owner = account();
    const otherAccount = account();
    const sameOwnerNewLogin = seedPolicyLogin(store, owner.userId);
    const hostId = policyFixtureId();
    const hostToken = policyFixtureId();
    const otherHostId = policyFixtureId();
    const otherHostToken = policyFixtureId();
    store.createHost(hostId, owner.userId, 'Policy test host', tokenHash(hostToken));
    store.createHost(otherHostId, owner.userId, 'Second policy test host', tokenHash(otherHostToken));
    return { owner, sameOwnerNewLogin, otherAccount, hostId, hostToken, otherHostId, otherHostToken };
  } finally {
    database.close();
  }
}

function policyApi(path, { headers = {}, body } = {}) {
  return fetch(`http://127.0.0.1:${port}${path}`, {
    signal: AbortSignal.timeout(6000),
    method: body === undefined ? 'GET' : 'POST',
    headers: body === undefined ? headers : { 'content-type': 'application/json', ...headers },
    body: body === undefined ? undefined : JSON.stringify(body),
  });
}

async function policyChannels(account) {
  const response = await policyApi('/api/client/token/refresh', {
    body: { refreshToken: account.refreshToken },
  });
  assert.equal(response.status, 200);
  const { accessToken } = await response.json();
  assert.ok(typeof accessToken === 'string' && accessToken.length >= 32);
  return {
    browser: {
      base: '/api/hosts', list: '/api/account',
      headers: { cookie: `remoe_session=${account.webSession}`, origin: `http://localhost:${port}` },
    },
    native: {
      base: '/api/client/hosts', list: '/api/client/hosts',
      headers: { authorization: `Bearer ${accessToken}` },
    },
  };
}

function writePolicy(channel, hostId, body, headers = channel.headers) {
  return policyApi(`${channel.base}/${hostId}/connection-policy`, { headers, body });
}

async function setPolicy(channel, hostId, connectionPolicy) {
  const response = await writePolicy(channel, hostId, { connectionPolicy });
  assert.equal(response.status, 200);
  assert.deepEqual(await response.json(), { connectionPolicy });
}

async function assertHostPolicy(channel, hostId, expected) {
  const response = await policyApi(channel.list, { headers: channel.headers });
  assert.equal(response.status, 200);
  const { hosts } = await response.json();
  const host = hosts.find((entry) => entry.id === hostId);
  assert.equal(host?.connectionPolicy, expected);
  assert.equal(host.supportsTakeoverConfirmation, true);
  assert.equal(Object.hasOwn(host, 'takeoverId'), false);
}

function policyInvite(channel, hostId, { headers = {}, query = '' } = {}) {
  return policyApi(`${channel.base}/${hostId}/connect${query}`, {
    headers: { ...channel.headers, ...headers }, body: {},
  });
}

function policyTakeover(channel, hostId, body, { headers = channel.headers, query = '' } = {}) {
  return policyApi(`${channel.base}/${hostId}/takeover${query}`, { headers, body });
}

async function takeoverChallenge(channel, hostId) {
  const response = await policyInvite(channel, hostId);
  assert.equal(response.status, 409);
  const body = await response.json();
  assert.deepEqual(Object.keys(body).sort(), ['error', 'takeoverId']);
  assert.ok(body.error === 'Host is already in use', 'Expected a busy host with an explicit confirmation challenge');
  assert.ok(typeof body.takeoverId === 'string' && /^[A-Za-z0-9_-]{32}$/.test(body.takeoverId),
    'Expected a 32-character confirmation ID');
  assert.ok(!response.headers.get('location')?.includes(body.takeoverId), 'Confirmation ID must not enter a URL');
  return body.takeoverId;
}

async function assertTakeoverDenied(response, status, { busy = false, takeoverId } = {}) {
  assert.equal(response.status, status);
  const text = await response.text();
  assert.ok(!takeoverId || !text.includes(takeoverId), 'Rejected requests must not echo the confirmation ID');
  const body = JSON.parse(text);
  assert.equal(Object.hasOwn(body, 'takeoverId'), false);
  assert.equal(Object.hasOwn(body, 'invite'), false);
  if (busy) assert.ok(body.error === 'Host is already in use', 'Expected a busy response without a challenge');
}

async function assertAutoReconnectDenied(browser, native, hostId) {
  await assertTakeoverDenied(await policyInvite(browser, hostId, { query: '?reconnect=1' }), 409, { busy: true });
  await assertTakeoverDenied(await policyInvite(native, hostId, { headers: { 'X-Remoe-Reconnect': '1' } }), 409, { busy: true });
}

async function inviteSession(response, takeoverId) {
  assert.equal(response.status, 200);
  const body = await response.json();
  assert.deepEqual(Object.keys(body), ['invite']);
  assert.ok(typeof body.invite === 'string' && (!takeoverId || !body.invite.includes(takeoverId)),
    'Expected an invitation URL without a confirmation ID');
  const session = new URL(body.invite).hash.slice(1);
  assert.ok(/^[A-Za-z0-9_-]{20,64}$/.test(session), 'Expected a server-issued invitation');
  return session;
}

function trackPolicySocket(t, socket) {
  socket.on('error', () => {}); // Awaited events surface errors; cleanup may also terminate a connecting socket.
  t.after(() => socket.terminate());
  return socket;
}

async function registerPolicySocket(t, socket, queued) {
  trackPolicySocket(t, socket);
  const messages = on(socket, 'message', { signal: AbortSignal.timeout(6000) });
  try {
    const { value: [message, binary] } = await messages.next();
    assert.equal(binary, false);
    assert.equal(message.toString(), 'registered');
    if (queued !== undefined) {
      const { value: [pending, pendingBinary] } = await messages.next();
      assert.equal(pendingBinary, true);
      assert.deepEqual(pending, queued);
    }
    return socket;
  } finally {
    await messages.return();
  }
}

function policyHost(t, { hostId, hostToken }, queued) {
  return registerPolicySocket(t, new WebSocket(`ws://127.0.0.1:${port}/host`,
    `remoe-host.${hostId}.${hostToken}`), queued);
}

function waitForSocketEvent(socket, event) {
  const pending = once(socket, event, { signal: AbortSignal.timeout(6000) });
  pending.catch(() => {}); // The caller awaits this later, after the trigger request.
  return pending;
}

async function assertPolicyRelay(from, to, payload) {
  const received = waitForSocketEvent(to, 'message');
  const bytes = Buffer.from(payload);
  from.send(bytes);
  const [data, binary] = await received;
  assert.equal(binary, true);
  assert.deepEqual(data, bytes);
}

async function assertSignalDenied(t, role, session, reason) {
  const socket = trackPolicySocket(t, connect(role, session));
  const upgraded = waitForSocketEvent(socket, 'message').then(([data, binary]) => ({ data, binary }));
  const rejected = waitForSocketEvent(socket, 'unexpected-response').then(([, response]) => {
    response.resume();
    return { status: response.statusCode };
  });
  const outcome = await Promise.race([upgraded, rejected]);
  if (outcome.status !== undefined && !reason) {
    assert.ok([400, 401, 403, 404, 409].includes(outcome.status));
    return;
  }
  assert.equal(outcome.binary, false);
  if (reason) assert.equal(outcome.data.toString(), `error:${reason}`);
  else assert.match(outcome.data.toString(), /^error:/);
}

function countReplacementNotices(socket) {
  let count = 0;
  socket.on('message', (message, binary) => {
    if (!binary && message.toString() === 'session:replaced') count++;
  });
  return () => count;
}

async function assertReplaced(closed) {
  const [code, reason] = await closed;
  assert.equal(code, 4001);
  assert.equal(reason.toString(), 'Replaced by a newer connection');
}

test('shares host connection policy across browser and native sessions, with owner and input checks',
  { timeout: 25_000 }, async () => {
    const { owner, otherAccount, hostId, otherHostId } = seedConnectionPolicyFixture();
    const { browser, native } = await policyChannels(owner);
    const foreign = await policyChannels(otherAccount);
    const replace = { connectionPolicy: 'replace' };
    await assertHostPolicy(browser, hostId, 'protect');
    await assertHostPolicy(native, hostId, 'protect');
    assert.equal((await writePolicy(browser, hostId, replace, { origin: browser.headers.origin })).status, 401);
    assert.equal((await writePolicy(native, hostId, replace, {})).status, 401);
    assert.equal((await writePolicy(browser, hostId, replace, {
      ...browser.headers, origin: 'http://127.0.0.1',
    })).status, 403);
    for (const [channel, wrongOwner] of [[browser, foreign.browser], [native, foreign.native]]) {
      assert.equal((await writePolicy(wrongOwner, hostId, replace)).status, 404);
      for (const invalid of [{}, { connectionPolicy: 'Replace' }, { connectionPolicy: 1 }, {
        connectionPolicy: 'replace', extra: true,
      }]) {
        assert.equal((await writePolicy(channel, hostId, invalid)).status, 400);
      }
      await assertHostPolicy(channel, hostId, 'protect');
    }
    await setPolicy(browser, hostId, 'replace');
    await assertHostPolicy(native, hostId, 'replace');
    await assertHostPolicy(native, otherHostId, 'protect');
    await setPolicy(native, hostId, 'takeover');
    await assertHostPolicy(browser, hostId, 'takeover');
    await assertHostPolicy(native, hostId, 'takeover');
    await assertHostPolicy(browser, otherHostId, 'protect');
    await setPolicy(native, hostId, 'protect');
    await assertHostPolicy(browser, hostId, 'protect');
  });

test('replacement revokes an unused invitation and reuses the authenticated host',
  { timeout: 20_000 }, async (t) => {
    const fixture = seedConnectionPolicyFixture();
    const { hostId } = fixture;
    const { browser, native } = await policyChannels(fixture.owner);
    const host = await policyHost(t, fixture);
    const first = await inviteSession(await policyInvite(browser, hostId));
    assert.equal((await policyInvite(native, hostId)).status, 409); // Default protects the unused invite.
    const hostNotices = countReplacementNotices(host);
    await setPolicy(browser, hostId, 'replace');
    const second = await inviteSession(await policyInvite(native, hostId));
    assert.ok(first !== second, 'Replacement must issue a new invitation');
    await assertSignalDenied(t, 'client', first, 'invite-not-found');
    const client = await registerPolicySocket(t, connect('client', second));
    await assertPolicyRelay(client, host, 'new invite to original host');
    await assertPolicyRelay(host, client, 'original host to new invite');
    // The later relay reached the same ordered socket: no replacement notice preceded it.
    assert.equal(hostNotices(), 0);
  });

test('manual replacement closes active peers, queues a successor and ignores the retired client close',
  { timeout: 25_000 }, async (t) => {
    const fixture = seedConnectionPolicyFixture();
    const { hostId } = fixture;
    const { browser, native } = await policyChannels(fixture.owner);
    const oldHost = await policyHost(t, fixture);
    const first = await inviteSession(await policyInvite(native, hostId));
    const oldClient = await registerPolicySocket(t, connect('client', first));
    assert.equal((await policyInvite(browser, hostId)).status, 409); // Default protects a live peer.
    await setPolicy(native, hostId, 'replace');
    assert.equal((await policyInvite(native, hostId, {
      headers: { 'X-Remoe-Reconnect': '1' },
    })).status, 409);
    assert.equal((await policyInvite(browser, hostId, { query: '?reconnect=1' })).status, 409);
    await assertPolicyRelay(oldClient, oldHost, 'setting change and auto-resume did not kick peers');
    await assertPolicyRelay(oldHost, oldClient, 'active session is still attached');

    const oldClientNotices = countReplacementNotices(oldClient);
    const oldClientClosed = waitForSocketEvent(oldClient, 'close');
    const oldHostClosed = waitForSocketEvent(oldHost, 'close');
    const oldHostNotice = waitForSocketEvent(oldHost, 'message');
    // Hold the retired client close handshake while the successor becomes fully usable.
    oldClient.pause();
    const second = await inviteSession(await policyInvite(browser, hostId));
    assert.ok(first !== second, 'Replacement must issue a new invitation');
    const [notice, noticeBinary] = await oldHostNotice;
    assert.equal(noticeBinary, false);
    assert.equal(notice.toString(), 'session:replaced');
    await assertReplaced(oldHostClosed);
    await assertSignalDenied(t, 'client', first, 'invite-not-found');
    await assertSignalDenied(t, 'host', second); // The invitation cannot substitute for host credentials.
    // Still in replace mode, but automatic recovery must not consume the waiting invitation.
    assert.equal((await policyInvite(native, hostId, {
      headers: { 'X-Remoe-Reconnect': '1' },
    })).status, 409);
    const client = await registerPolicySocket(t, connect('client', second));
    const queued = Buffer.from('queued before the authenticated host reconnects');
    const pong = waitForSocketEvent(client, 'pong');
    client.send(queued);
    client.ping(); // WebSocket order makes the pong a barrier behind the binary frame.
    await pong;
    // Switch back while the host is absent, then challenge the same waiting session manually.
    await setPolicy(browser, hostId, 'protect');
    assert.equal((await policyInvite(native, hostId)).status, 409);
    const host = await policyHost(t, fixture, queued);
    await assertPolicyRelay(host, client, 'new host is attached before retired client close');
    assert.equal(oldClient.readyState, WebSocket.OPEN);
    oldClient.resume();
    await assertReplaced(oldClientClosed);
    assert.equal(oldClientNotices(), 0);

    await assertPolicyRelay(client, host, 'successor survives retired client close');
    assert.equal((await policyInvite(native, hostId)).status, 409);
    await assertPolicyRelay(host, client, 'restored protection preserves the successor');
  });

test('ordinary client transport loss closes the managed host without a replacement notice',
  { timeout: 20_000 }, async (t) => {
    const fixture = seedConnectionPolicyFixture();
    const { browser } = await policyChannels(fixture.owner);
    await setPolicy(browser, fixture.hostId, 'replace');
    const host = await policyHost(t, fixture);
    const session = await inviteSession(await policyInvite(browser, fixture.hostId));
    const client = await registerPolicySocket(t, connect('client', session));
    await assertPolicyRelay(client, host, 'both peers are attached before transport loss');
    const hostNotices = countReplacementNotices(host);
    const hostClosed = waitForSocketEvent(host, 'close');
    client.terminate();
    const [code, reason] = await hostClosed;
    assert.equal(code, 4001);
    assert.equal(reason.toString(), 'Client disconnected');
    assert.equal(hostNotices(), 0);
  });

test('takeover confirmation is scoped to the same host, account and specific web or native login',
  { timeout: 25_000 }, async (t) => {
    const fixture = seedConnectionPolicyFixture();
    const { owner, sameOwnerNewLogin, otherAccount, hostId, otherHostId, otherHostToken } = fixture;
    const { browser, native } = await policyChannels(owner);
    const newLogin = await policyChannels(sameOwnerNewLogin);
    const foreign = await policyChannels(otherAccount);
    await setPolicy(browser, hostId, 'takeover');
    await setPolicy(native, otherHostId, 'takeover');
    const host = await policyHost(t, fixture);
    const otherHost = await policyHost(t, { hostId: otherHostId, hostToken: otherHostToken });
    const first = await inviteSession(await policyInvite(browser, hostId));
    const client = await registerPolicySocket(t, connect('client', first));
    const unrelated = await inviteSession(await policyInvite(native, otherHostId));
    const unrelatedClient = await registerPolicySocket(t, connect('client', unrelated));
    const hostNotices = countReplacementNotices(host);

    for (const [channel, secondLogin, otherProtocol, wrongOwner] of [
      [browser, newLogin.browser, native, foreign.browser],
      [native, newLogin.native, browser, foreign.native],
    ]) {
      const takeoverId = await takeoverChallenge(channel, hostId);
      const body = { takeoverId };
      const expectDenied = async (target, destination, status, options) => {
        await assertTakeoverDenied(await policyTakeover(target, destination, body, options), status, { takeoverId });
      };
      const anonymousHeaders = channel === browser ? { origin: browser.headers.origin } : {};
      await expectDenied(channel, hostId, 401, { headers: anonymousHeaders });
      await expectDenied(wrongOwner, hostId, 404);
      await expectDenied(channel, otherHostId, 409); // Same owner, also busy and configured for confirmation.
      await expectDenied(secondLogin, hostId, 409);
      await expectDenied(otherProtocol, hostId, 409);
      for (const invalid of [null, [], {}, { takeoverId: 7 }, { takeoverId: 'a'.repeat(31) },
        { takeoverId: 'a'.repeat(33) }, { takeoverId: `${'a'.repeat(31)}!` }, { ...body, extra: true }]) {
        await assertTakeoverDenied(await policyTakeover(channel, hostId, invalid), 400, { takeoverId });
      }
      await expectDenied(channel, hostId, 409, { query: '?reconnect=1' });
      await expectDenied(channel, hostId, 409, { headers: { ...channel.headers, 'X-Remoe-Reconnect': '1' } });
      await assertHostPolicy(channel, hostId, 'takeover');
    }

    // Both logout routes make the old credential unauthorized. A new login to the
    // same account is authorized but cannot confirm the previous login's challenge.
    const oldWebId = await takeoverChallenge(browser, hostId);
    const oldNativeId = await takeoverChallenge(native, hostId);
    assert.equal((await policyApi('/api/auth/logout', { headers: browser.headers, body: {} })).status, 200);
    assert.equal((await policyApi('/api/client/logout', { body: { refreshToken: owner.refreshToken } })).status, 200);
    for (const [original, renewed, takeoverId] of [
      [browser, newLogin.browser, oldWebId], [native, newLogin.native, oldNativeId],
    ]) {
      const body = { takeoverId };
      await assertTakeoverDenied(await policyTakeover(original, hostId, body), 401, { takeoverId });
      await assertTakeoverDenied(await policyTakeover(renewed, hostId, body), 409, { takeoverId });
    }

    const takeoverId = await takeoverChallenge(newLogin.browser, hostId);
    await setPolicy(newLogin.native, hostId, 'protect');
    await assertTakeoverDenied(await policyTakeover(newLogin.browser, hostId, { takeoverId }), 409, { takeoverId });
    await assertTakeoverDenied(await policyInvite(newLogin.browser, hostId), 409, { busy: true });
    await assertPolicyRelay(client, host, 'denied confirmations and policy changes preserve the original client');
    await assertPolicyRelay(otherHost, unrelatedClient, 'confirmation cannot affect the other busy host');
    assert.equal(hostNotices(), 0);
  });

test('web confirmation replaces an active generation; native confirmation can replace its waiting successor',
  { timeout: 25_000 }, async (t) => {
    const fixture = seedConnectionPolicyFixture();
    const { hostId } = fixture;
    const { browser, native } = await policyChannels(fixture.owner);
    await setPolicy(native, hostId, 'takeover');
    const oldHost = await policyHost(t, fixture);
    const first = await inviteSession(await policyInvite(native, hostId));
    const oldClient = await registerPolicySocket(t, connect('client', first));
    // Dismissing a prompt sends no confirmation. Creating another prompt does not replace the peers either.
    await takeoverChallenge(browser, hostId);
    await assertAutoReconnectDenied(browser, native, hostId);
    await assertPolicyRelay(oldClient, oldHost, 'manual probe and automatic retries did not disconnect the client');
    await assertPolicyRelay(oldHost, oldClient, 'manual probe and automatic retries did not disconnect the host');
    const retiredGeneration = await takeoverChallenge(native, hostId);
    const webId = await takeoverChallenge(browser, hostId);
    const oldHostNotice = waitForSocketEvent(oldHost, 'message');
    const oldHostClosed = waitForSocketEvent(oldHost, 'close');
    const oldClientClosed = waitForSocketEvent(oldClient, 'close');
    const second = await inviteSession(await policyTakeover(browser, hostId, { takeoverId: webId }), webId);
    assert.ok(second !== first, 'Confirmed takeover must issue a new invitation');
    const [notice, noticeBinary] = await oldHostNotice;
    assert.equal(noticeBinary, false);
    assert.equal(notice.toString(), 'session:replaced');
    await assertReplaced(oldHostClosed);
    await assertReplaced(oldClientClosed);
    await assertSignalDenied(t, 'client', first, 'invite-not-found');

    // The second invitation is awaiting the old host's authenticated re-registration.
    // The native login is unchanged, so these failures distinguish generation and reconnect intent.
    await assertTakeoverDenied(await policyTakeover(native, hostId, { takeoverId: retiredGeneration }),
      409, { takeoverId: retiredGeneration });
    await assertTakeoverDenied(await policyTakeover(browser, hostId, { takeoverId: webId }), 409, { takeoverId: webId });
    await assertAutoReconnectDenied(browser, native, hostId);
    const nativeId = await takeoverChallenge(native, hostId);
    const third = await inviteSession(await policyTakeover(native, hostId, { takeoverId: nativeId }), nativeId);
    assert.ok(third !== second, 'Confirmed takeover must revoke the waiting invitation');
    await assertSignalDenied(t, 'client', second, 'invite-not-found');
    const client = await registerPolicySocket(t, connect('client', third));
    const host = await policyHost(t, fixture);
    await assertPolicyRelay(client, host, 'new client connects through the original host identity');
    await assertPolicyRelay(host, client, 'newly registered host is attached to the confirmed generation');
  });

test('native takeover of an unused invite reuses the host and allows only one confirmation',
  { timeout: 20_000 }, async (t) => {
    const fixture = seedConnectionPolicyFixture();
    const { owner, hostId } = fixture;
    const { browser, native } = await policyChannels(owner);
    await setPolicy(browser, hostId, 'takeover');
    const host = await policyHost(t, fixture);
    const first = await inviteSession(await policyInvite(browser, hostId));
    const hostNotices = countReplacementNotices(host);
    // Takeover still requires consent for the unused invitation after the protect-mode reclaim grace.
    await delay(testStaleConnectGraceMs + 50);
    const takeoverId = await takeoverChallenge(native, hostId);
    await assertAutoReconnectDenied(browser, native, hostId);
    const body = { takeoverId };
    // Issue the challenge while the old access token is still valid. Refresh invalidates it,
    // but the same login must still be able to complete the pending confirmation exactly once.
    const refreshedNative = (await policyChannels(owner)).native;
    await assertTakeoverDenied(await policyTakeover(native, hostId, body), 401, { takeoverId });
    const responses = await Promise.all([
      policyTakeover(refreshedNative, hostId, body),
      policyTakeover(refreshedNative, hostId, body),
    ]);
    assert.deepEqual(responses.map((response) => response.status).sort(), [200, 409]);
    const second = await inviteSession(responses.find((response) => response.status === 200), takeoverId);
    await assertTakeoverDenied(responses.find((response) => response.status === 409), 409, { takeoverId });
    assert.ok(second !== first, 'Confirmed takeover must revoke the unused invitation');
    await assertSignalDenied(t, 'client', first, 'invite-not-found');
    const client = await registerPolicySocket(t, connect('client', second));
    await assertPolicyRelay(client, host, 'confirmed client reaches original authenticated host');
    await assertPolicyRelay(host, client, 'original host was not closed for an unused invite');
    assert.equal(hostNotices(), 0);
  });

test('persists each host connection policy across a signaling server restart',
  { timeout: 25_000 }, async () => {
    const { owner, hostId, otherHostId } = seedConnectionPolicyFixture();
    const { browser } = await policyChannels(owner);
    await setPolicy(browser, hostId, 'takeover');
    await setPolicy(browser, otherHostId, 'replace');
    await stopTestServer();
    await startTestServer();
    const afterRestart = await policyChannels(owner);
    await assertHostPolicy(afterRestart.browser, hostId, 'takeover');
    await assertHostPolicy(afterRestart.native, hostId, 'takeover');
    await assertHostPolicy(afterRestart.native, otherHostId, 'replace');
  });

test('an expired confirmation cannot take over a still-active generation',
  { timeout: 50_000 }, async (t) => {
    const fixture = seedConnectionPolicyFixture();
    const { hostId } = fixture;
    const { browser } = await policyChannels(fixture.owner);
    await setPolicy(browser, hostId, 'takeover');
    const host = await policyHost(t, fixture);
    const first = await inviteSession(await policyInvite(browser, hostId));
    const client = await registerPolicySocket(t, connect('client', first));
    const takeoverId = await takeoverChallenge(browser, hostId);
    // Exercise the shipped 30-second confirmation lifetime without changing the server's configuration.
    await delay(30_050);
    await assertTakeoverDenied(await policyTakeover(browser, hostId, { takeoverId }), 409, { takeoverId });
    await assertPolicyRelay(host, client, 'confirmation expiry did not disconnect the active client');
    assert.ok((await takeoverChallenge(browser, hostId)) !== takeoverId, 'A new manual attempt issues a fresh confirmation');
  });
