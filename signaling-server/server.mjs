import http from 'node:http';
import { createPublicKey, verify as verifySignature } from 'node:crypto';
import { mkdirSync } from 'node:fs';
import { dirname } from 'node:path';
import {
  generateAuthenticationOptions,
  generateRegistrationOptions,
  verifyAuthenticationResponse,
  verifyRegistrationResponse,
} from '@simplewebauthn/server';
import { WebSocket, WebSocketServer } from 'ws';
import { createStore, openDatabase } from './lib/database.mjs';
import { createSignalingSessionHandlers } from './lib/signaling-session.mjs';
import {
  createPairingCode,
  createRecoveryCode,
  hashesEqual,
  parseRecoveryCode,
  randomToken,
  tokenHash,
} from './lib/security.mjs';

const listenHost = process.env.REMOE_SIGNAL_HOST ?? '127.0.0.1';
const listenPort = Number.parseInt(process.env.REMOE_SIGNAL_PORT ?? '8080', 10);
const databasePath = process.env.REMOE_DATABASE_PATH ?? './data/remoe.db';
const rpId = process.env.REMOE_RP_ID ?? 'localhost';
const expectedOrigin = process.env.REMOE_ORIGIN ?? `http://localhost:${listenPort}`;
const secureCookies = expectedOrigin.startsWith('https://');
const maxPendingBytes = 2 * 1024 * 1024;
const maxTotalPendingBytes = 32 * 1024 * 1024;
const maxSessions = 1024;
/**
 * "上一场会话看着还在、其实客户端已经走了"要等多久才允许收回。
 *
 * ★ 存在的唯一理由是保护**刚拿到邀请、正在连**的那一次：客户端拿到 invite 到 WS 连上来之间
 *   有一小段窗口，那时候 `session.client` 还是 null。宽限期要大于那一段（正常 <1 秒），
 *   所以 20 秒非常宽松。
 */
const staleConnectGraceMs =
  Number.parseInt(process.env.REMOE_STALE_CONNECT_GRACE_MS ?? '20000', 10);
const sessionIdleTimeoutMs = 2 * 60 * 1000;
const webSessionLifetimeMs = 30 * 24 * 60 * 60 * 1000;
const ceremonyLifetimeMs = 5 * 60 * 1000;
const pairingLifetimeMs = 10 * 60 * 1000;
const deviceAuthorizationLifetimeMs = 10 * 60 * 1000;
const androidBindingLifetimeMs = 2 * 60 * 1000;
const nativeAccessLifetimeMs = 15 * 60 * 1000;
const nativeRefreshLifetimeMs = 90 * 24 * 60 * 60 * 1000;
const sessionPattern = /^[A-Za-z0-9_-]{8,64}$/;
const idPattern = /^[A-Za-z0-9_-]{16,64}$/;
const sessions = new Map();
const ceremonies = new Map();
const pairings = new Map();
const deviceAuthorizations = new Map();
const deviceAuthorizationCodes = new Map();
const nativeAccessTokens = new Map();
const androidCeremonies = new Map();
const managedHosts = new Map();
let totalPendingBytes = 0;

if (!Number.isInteger(listenPort) || listenPort < 1 || listenPort > 65535) {
  throw new Error('REMOE_SIGNAL_PORT must be an integer between 1 and 65535');
}
if (process.env.NODE_ENV === 'production' &&
    (!process.env.REMOE_RP_ID || !process.env.REMOE_ORIGIN || !secureCookies)) {
  throw new Error('Production requires REMOE_RP_ID and an https REMOE_ORIGIN');
}

mkdirSync(dirname(databasePath), { recursive: true });
const database = openDatabase(databasePath);
const store = createStore(database);

function parseCookies(request) {
  const cookies = {};
  for (const part of (request.headers.cookie ?? '').split(';')) {
    const separator = part.indexOf('=');
    if (separator < 1) continue;
    cookies[part.slice(0, separator).trim()] = decodeURIComponent(part.slice(separator + 1).trim());
  }
  return cookies;
}

function cookie(name, value, { maxAge, clear = false } = {}) {
  const parts = [`${name}=${encodeURIComponent(value)}`, 'Path=/', 'HttpOnly', 'SameSite=Strict'];
  if (secureCookies) parts.push('Secure');
  if (clear) parts.push('Max-Age=0');
  else if (maxAge) parts.push(`Max-Age=${Math.floor(maxAge / 1000)}`);
  return parts.join('; ');
}

function json(response, status, body, headers = {}) {
  const bytes = Buffer.from(JSON.stringify(body));
  response.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'content-length': bytes.length,
    'cache-control': 'no-store',
    ...headers,
  });
  response.end(bytes);
}

async function readJson(request) {
  const chunks = [];
  let size = 0;
  for await (const chunk of request) {
    size += chunk.length;
    if (size > 256 * 1024) throw Object.assign(new Error('Request is too large'), { status: 413 });
    chunks.push(chunk);
  }
  try {
    return JSON.parse(Buffer.concat(chunks).toString('utf8') || '{}');
  } catch {
    throw Object.assign(new Error('Invalid JSON'), { status: 400 });
  }
}

function requestUser(request) {
  const raw = parseCookies(request).remoe_session;
  if (!raw) return null;
  const session = store.sessionByHash(tokenHash(raw));
  return session?.user_id ?? null;
}

function requireUser(request) {
  const userId = requestUser(request);
  if (!userId) throw Object.assign(new Error('Authentication required'), { status: 401 });
  return userId;
}

function requireSameOrigin(request) {
  if (request.headers.origin !== expectedOrigin) {
    throw Object.assign(new Error('Origin rejected'), { status: 403 });
  }
}

function bearerToken(request) {
  const match = /^Bearer ([A-Za-z0-9_-]{32,256})$/.exec(request.headers.authorization ?? '');
  return match?.[1] ?? null;
}

function requireNativeSession(request) {
  const raw = bearerToken(request);
  const hash = raw ? tokenHash(raw) : null;
  const session = hash ? nativeAccessTokens.get(hash) : null;
  if (!session || session.expiresAt <= Date.now()) {
    if (hash) nativeAccessTokens.delete(hash);
    throw Object.assign(new Error('Client authentication required'), { status: 401 });
  }
  return session;
}

function issueNativeAccess(userId, refreshHash) {
  for (const [hash, session] of nativeAccessTokens) {
    if (session.refreshHash === refreshHash) nativeAccessTokens.delete(hash);
  }
  const accessToken = randomToken();
  const expiresAt = Date.now() + nativeAccessLifetimeMs;
  nativeAccessTokens.set(tokenHash(accessToken), { userId, refreshHash, expiresAt });
  return { accessToken, expiresIn: Math.floor(nativeAccessLifetimeMs / 1000) };
}

function issueNativeSession(userId, clientNameValue, androidDeviceId = null) {
  const refreshToken = randomToken();
  const refreshHash = tokenHash(refreshToken);
  store.createNativeSession(
    refreshHash, userId, clientNameValue, Date.now() + nativeRefreshLifetimeMs, androidDeviceId);
  return { refreshToken, ...issueNativeAccess(userId, refreshHash) };
}

function beginAndroidCeremony(state) {
  if (androidCeremonies.size >= 1024) {
    throw Object.assign(new Error('Service is busy'), { status: 503 });
  }
  const secret = randomToken();
  androidCeremonies.set(tokenHash(secret), {
    ...state,
    expiresAt: Date.now() + ceremonyLifetimeMs,
  });
  return secret;
}

function takeAndroidCeremony(value, expectedType) {
  const secret = String(value ?? '');
  const hash = tokenHash(secret);
  const ceremony = secret ? androidCeremonies.get(hash) : null;
  if (secret) androidCeremonies.delete(hash);
  if (!ceremony || ceremony.expiresAt <= Date.now() || ceremony.type !== expectedType) {
    throw Object.assign(new Error('Android authentication ceremony expired'), { status: 400 });
  }
  return ceremony;
}

function normalizeDeviceCode(value) {
  const normalized = String(value ?? '').toUpperCase().replace(/[^A-Z0-9]/g, '');
  return normalized.length === 8 ? `${normalized.slice(0, 4)}-${normalized.slice(4)}` : null;
}

function clientName(value) {
  const normalized = String(value ?? '').trim().replace(/[\u0000-\u001f\u007f]/g, '');
  return normalized.slice(0, 80) || 'remoe client';
}

function deviceLabel(value, fallback) {
  const normalized = String(value ?? '').trim().replace(/[\u0000-\u001f\u007f]/g, '');
  return normalized.slice(0, 80) || fallback;
}

function androidDeviceMessage(type, ...fields) {
  return Buffer.from([`remoe-android-device-${type}-v1`, ...fields].join('\n'), 'utf8');
}

function androidPublicKey(value) {
  const encoded = String(value ?? '');
  if (!/^[A-Za-z0-9_-]{80,1024}$/.test(encoded)) {
    throw Object.assign(new Error('Android device public key is invalid'), { status: 400 });
  }
  try {
    const der = Buffer.from(encoded, 'base64url');
    const key = createPublicKey({ key: der, format: 'der', type: 'spki' });
    if (key.asymmetricKeyType !== 'ec' || key.asymmetricKeyDetails?.namedCurve !== 'prime256v1') {
      throw new Error('Unsupported key');
    }
    return { der, key };
  } catch {
    throw Object.assign(new Error('Android device public key is invalid'), { status: 400 });
  }
}

function validDeviceId(value) {
  const id = String(value ?? '');
  return idPattern.test(id) ? id : null;
}

function validDeviceSignature(value) {
  const encoded = String(value ?? '');
  if (!/^[A-Za-z0-9_-]{8,512}$/.test(encoded)) return null;
  try {
    return Buffer.from(encoded, 'base64url');
  } catch {
    return null;
  }
}

function publicAndroidBinding(binding) {
  return {
    bindingId: binding.id,
    status: binding.state.toLowerCase(),
    expiresAt: binding.expires_at,
    ...(binding.device_name ? { deviceName: binding.device_name } : {}),
    ...(binding.device_model ? { deviceModel: binding.device_model } : {}),
    ...(binding.comparison_code ? { comparisonCode: binding.comparison_code } : {}),
  };
}

function createLoginSession(userId) {
  const value = randomToken();
  store.createSession(tokenHash(value), userId, Date.now() + webSessionLifetimeMs);
  return cookie('remoe_session', value);
}

function beginCeremony(state) {
  const id = randomToken(24);
  ceremonies.set(id, { ...state, expiresAt: Date.now() + ceremonyLifetimeMs });
  return cookie('remoe_ceremony', id, { maxAge: ceremonyLifetimeMs });
}

function takeCeremony(request, expectedTypes) {
  const id = parseCookies(request).remoe_ceremony;
  const ceremony = id ? ceremonies.get(id) : null;
  if (id) ceremonies.delete(id);
  if (!ceremony || ceremony.expiresAt <= Date.now() || !expectedTypes.includes(ceremony.type)) {
    throw Object.assign(new Error('Authentication ceremony expired'), { status: 400 });
  }
  return ceremony;
}

function passkeyForVerification(row) {
  return {
    id: row.credential_id,
    publicKey: new Uint8Array(row.public_key),
    counter: row.counter,
    transports: JSON.parse(row.transports),
  };
}

function passkeyRecord(userId, registrationInfo, response) {
  return {
    credentialId: registrationInfo.credential.id,
    userId,
    publicKey: Buffer.from(registrationInfo.credential.publicKey),
    counter: registrationInfo.credential.counter,
    transports: JSON.stringify(response.response.transports ?? []),
    backupEligible: registrationInfo.credentialDeviceType === 'multiDevice' ? 1 : 0,
    backupState: registrationInfo.credentialBackedUp ? 1 : 0,
    createdAt: Date.now(),
  };
}

function publicHost(row) {
  return {
    id: row.id,
    name: row.name,
    connectionPolicy: row.connection_policy,
    supportsTakeoverConfirmation: true,
    online: managedHosts.get(row.id)?.readyState === WebSocket.OPEN,
    lastSeenAt: row.last_seen_at,
  };
}

function publicPasskey(row) {
  return {
    id: row.credential_id,
    createdAt: row.created_at,
    lastUsedAt: row.last_used_at,
    backedUp: Boolean(row.backup_state),
  };
}

async function createRegistrationOptions(
  userId, existing, compatibilityMode, residentKey = 'preferred') {
  const userName = `remoe-${userId.slice(0, 8)}`;
  const options = await generateRegistrationOptions({
    rpName: 'remoe',
    rpID: rpId,
    userID: new TextEncoder().encode(userId),
    userName,
    userDisplayName: userName,
    attestationType: 'none',
    excludeCredentials: existing.map((row) => ({
      id: row.credential_id,
      transports: JSON.parse(row.transports),
    })),
    authenticatorSelection: compatibilityMode ? {
      authenticatorAttachment: 'platform',
      requireResidentKey: false,
      userVerification: 'required',
    } : {
      authenticatorAttachment: 'platform',
      residentKey,
      userVerification: 'required',
    },
  });
  if (compatibilityMode) {
    delete options.authenticatorSelection.residentKey;
    options.authenticatorSelection.requireResidentKey = false;
  }
  return options;
}

function localCredentialIds(body) {
  if (!Array.isArray(body.credentialIds)) return [];
  return [...new Set(body.credentialIds)]
    .filter((id) => typeof id === 'string' && /^[A-Za-z0-9_-]{16,1400}$/.test(id))
    .slice(0, 32);
}

async function handleApi(request, response, url) {
  if (request.method === 'POST' && url.pathname === '/api/android/device/register/options') {
    const body = await readJson(request);
    const bindingId = String(body.bindingId ?? '');
    const clientSecret = bearerToken(request);
    const binding = clientSecret && idPattern.test(bindingId)
      ? store.androidBindingByClient(bindingId, tokenHash(clientSecret))
      : null;
    if (!binding || binding.state !== 'APPROVED') {
      throw Object.assign(new Error('Approved Android binding required'), { status: 403 });
    }
    const challenge = randomToken();
    const ceremonyId = beginAndroidCeremony({
      type: 'device-register', bindingId, userId: binding.user_id,
      clientSecretHash: tokenHash(clientSecret), challenge,
    });
    return json(response, 200, { ceremonyId, challenge });
  }

  if (request.method === 'POST' && url.pathname === '/api/android/device/register/verify') {
    const body = await readJson(request);
    const ceremonyId = String(body.ceremonyId ?? '');
    const ceremony = takeAndroidCeremony(ceremonyId, 'device-register');
    const clientSecret = bearerToken(request);
    if (!clientSecret || !hashesEqual(ceremony.clientSecretHash, tokenHash(clientSecret)) ||
        body.bindingId !== ceremony.bindingId) {
      throw Object.assign(new Error('Android binding authentication changed'), { status: 403 });
    }
    const deviceId = validDeviceId(body.deviceId);
    const publicKeyEncoded = String(body.publicKey ?? '');
    const publicKey = androidPublicKey(publicKeyEncoded);
    const signature = validDeviceSignature(body.signature);
    if (!deviceId || !signature || !verifySignature(
      'sha256',
      androidDeviceMessage(
        'register', ceremonyId, ceremony.challenge, ceremony.bindingId,
        deviceId, publicKeyEncoded,
      ),
      publicKey.key,
      signature,
    )) {
      throw Object.assign(new Error('Android device key verification failed'), { status: 400 });
    }
    const refreshToken = randomToken();
    const refreshHash = tokenHash(refreshToken);
    const binding = store.completeAndroidDeviceRegistration(
      ceremony.bindingId, ceremony.clientSecretHash, deviceId, publicKey.der, refreshHash,
      Date.now() + nativeRefreshLifetimeMs,
    );
    if (!binding) {
      throw Object.assign(new Error('Android binding is no longer approved'), { status: 409 });
    }
    return json(response, 200, {
      verified: true,
      refreshToken,
      ...issueNativeAccess(binding.user_id, refreshHash),
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/android/device/login/options') {
    const body = await readJson(request);
    const deviceId = validDeviceId(body.deviceId);
    const device = deviceId ? store.androidDeviceById(deviceId) : null;
    if (!device) throw Object.assign(new Error('Android device is not registered'), { status: 400 });
    const challenge = randomToken();
    return json(response, 200, {
      ceremonyId: beginAndroidCeremony({
        type: 'device-login', challenge, deviceId, userId: device.user_id,
      }),
      challenge,
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/android/device/login/verify') {
    const body = await readJson(request);
    const ceremonyId = String(body.ceremonyId ?? '');
    const ceremony = takeAndroidCeremony(ceremonyId, 'device-login');
    const deviceId = validDeviceId(body.deviceId);
    const device = deviceId ? store.androidDeviceById(deviceId) : null;
    const signature = validDeviceSignature(body.signature);
    if (!device || device.id !== ceremony.deviceId || device.user_id !== ceremony.userId ||
        !signature || !verifySignature(
          'sha256',
          androidDeviceMessage('login', ceremonyId, ceremony.challenge, device.id),
          createPublicKey({ key: device.public_key, format: 'der', type: 'spki' }),
          signature,
        )) {
      throw Object.assign(new Error('Android device key verification failed'), { status: 400 });
    }
    store.touchAndroidDevice(device.id);
    return json(response, 200, {
      verified: true,
      ...issueNativeSession(device.user_id, device.device_name, device.id),
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/android/bind/claim') {
    const body = await readJson(request);
    const qrToken = String(body.token ?? '');
    const clientSecret = String(body.clientSecret ?? '');
    if (!/^[A-Za-z0-9_-]{32,256}$/.test(qrToken) ||
        !/^[A-Za-z0-9_-]{32,256}$/.test(clientSecret)) {
      throw Object.assign(new Error('Binding credentials are invalid'), { status: 400 });
    }
    const binding = store.claimAndroidBinding(
      tokenHash(qrToken),
      tokenHash(clientSecret),
      deviceLabel(body.deviceName, 'Android device'),
      deviceLabel(body.deviceModel, 'Android'),
      createPairingCode(),
    );
    if (!binding) {
      throw Object.assign(new Error('Binding is invalid, expired, or already claimed'), { status: 409 });
    }
    return json(response, 200, publicAndroidBinding(binding));
  }

  if (request.method === 'POST' && url.pathname === '/api/client/device/start') {
    if (deviceAuthorizations.size >= 1024) {
      throw Object.assign(new Error('Service is busy'), { status: 503 });
    }
    const body = await readJson(request);
    const requestId = randomToken(18);
    const deviceSecret = randomToken();
    let userCode;
    do userCode = createPairingCode(); while (deviceAuthorizationCodes.has(userCode));
    const authorization = {
      requestId,
      secretHash: tokenHash(deviceSecret),
      userCode,
      clientName: clientName(body.clientName),
      expiresAt: Date.now() + deviceAuthorizationLifetimeMs,
      userId: null,
    };
    deviceAuthorizations.set(requestId, authorization);
    deviceAuthorizationCodes.set(userCode, requestId);
    return json(response, 200, {
      requestId,
      deviceSecret,
      userCode,
      verificationUrl: `${expectedOrigin}/?clientCode=${encodeURIComponent(userCode)}`,
      expiresIn: Math.floor(deviceAuthorizationLifetimeMs / 1000),
      pollInterval: 3,
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/client/device/poll') {
    const body = await readJson(request);
    const authorization = deviceAuthorizations.get(String(body.requestId ?? ''));
    if (!authorization || authorization.expiresAt <= Date.now() ||
        !hashesEqual(authorization.secretHash, tokenHash(String(body.deviceSecret ?? '')))) {
      throw Object.assign(new Error('Device authorization is invalid or expired'), { status: 400 });
    }
    if (!authorization.userId) return json(response, 202, { status: 'pending' });
    deviceAuthorizations.delete(authorization.requestId);
    deviceAuthorizationCodes.delete(authorization.userCode);
    const refreshToken = randomToken();
    const refreshHash = tokenHash(refreshToken);
    store.createNativeSession(refreshHash, authorization.userId, authorization.clientName,
                              Date.now() + nativeRefreshLifetimeMs);
    return json(response, 200, {
      status: 'authorized',
      refreshToken,
      ...issueNativeAccess(authorization.userId, refreshHash),
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/client/token/refresh') {
    const body = await readJson(request);
    const refreshToken = String(body.refreshToken ?? '');
    const refreshHash = tokenHash(refreshToken);
    const session = refreshToken ? store.nativeSessionByHash(refreshHash) : null;
    if (!session) throw Object.assign(new Error('Client session is invalid or expired'), { status: 401 });
    store.touchNativeSession(refreshHash);
    return json(response, 200, issueNativeAccess(session.user_id, refreshHash));
  }

  if (request.method === 'POST' && url.pathname === '/api/client/logout') {
    const body = await readJson(request);
    const refreshHash = tokenHash(String(body.refreshToken ?? ''));
    store.deleteNativeSession(refreshHash);
    for (const [hash, session] of nativeAccessTokens) {
      if (session.refreshHash === refreshHash) nativeAccessTokens.delete(hash);
    }
    return json(response, 200, { ok: true });
  }

  if (request.method === 'GET' && url.pathname === '/api/client/hosts') {
    const session = requireNativeSession(request);
    return json(response, 200, {
      hosts: store.hostsForUser(session.userId).map(publicHost),
    });
  }

  if (request.method === 'GET' && url.pathname === '/api/client/device/authorization') {
    requireUser(request);
    const userCode = normalizeDeviceCode(url.searchParams.get('code'));
    const requestId = userCode ? deviceAuthorizationCodes.get(userCode) : null;
    const authorization = requestId ? deviceAuthorizations.get(requestId) : null;
    if (!authorization || authorization.expiresAt <= Date.now() || authorization.userId) {
      throw Object.assign(new Error('Device authorization is invalid or expired'), { status: 400 });
    }
    return json(response, 200, {
      userCode: authorization.userCode,
      clientName: authorization.clientName,
      expiresAt: authorization.expiresAt,
    });
  }

  const nativePolicyPath = url.pathname.match(/^\/api\/client\/hosts\/([A-Za-z0-9_-]+)\/connection-policy$/);
  if (request.method === 'POST' && nativePolicyPath) {
    return updateConnectionPolicy(request, response, nativePolicyPath[1], requireNativeSession(request).userId);
  }
  const nativeTakeoverPath = url.pathname.match(/^\/api\/client\/hosts\/([A-Za-z0-9_-]+)\/takeover$/);
  if (request.method === 'POST' && nativeTakeoverPath) {
    return confirmTakeover(request, response, url, nativeTakeoverPath[1], true);
  }
  const nativeConnectPath = url.pathname.match(
    /^\/api\/client\/hosts\/([A-Za-z0-9_-]+)\/connect$/);
  if (request.method === 'POST' && nativeConnectPath) {
    const nativeSession = requireNativeSession(request);
    const host = store.hostForUser(nativeConnectPath[1], nativeSession.userId);
    return issueManagedInvite(request, response, url, host, nativeSession);
  }

  if (request.method === 'GET' && url.pathname === '/api/account') {
    const sessionToken = parseCookies(request).remoe_session;
    const userId = requestUser(request);
    if (!userId) return json(response, 200, { authenticated: false });
    return json(response, 200, {
      authenticated: true,
      accountId: userId,
      hosts: store.hostsForUser(userId).map(publicHost),
      passkeys: store.passkeysForUser(userId).map(publicPasskey),
    }, {
      'set-cookie': cookie('remoe_session', sessionToken),
    });
  }

  if (request.method === 'GET' && url.pathname === '/api/android/bind/status') {
    const bindingId = url.searchParams.get('id') ?? '';
    if (!idPattern.test(bindingId)) {
      throw Object.assign(new Error('Binding id is invalid'), { status: 400 });
    }
    const userId = requestUser(request);
    const clientSecret = bearerToken(request);
    const binding = userId
      ? store.androidBindingForUser(bindingId, userId)
      : clientSecret
        ? store.androidBindingByClient(bindingId, tokenHash(clientSecret))
        : null;
    if (!binding) throw Object.assign(new Error('Binding not found'), { status: 404 });
    return json(response, 200, publicAndroidBinding(binding));
  }

  if (request.method === 'POST' || request.method === 'PATCH' || request.method === 'DELETE') {
    requireSameOrigin(request);
  }

  if (request.method === 'POST' && url.pathname === '/api/android/bind/start') {
    const userId = requireUser(request);
    const bindingId = randomToken(18);
    const qrToken = randomToken();
    const expiresAt = Date.now() + androidBindingLifetimeMs;
    store.createAndroidBinding(bindingId, userId, tokenHash(qrToken), expiresAt);
    const qrUri = `remoe://bind?v=1&server=${encodeURIComponent(expectedOrigin)}&token=${qrToken}`;
    return json(response, 200, { bindingId, qrUri, expiresAt });
  }

  if (request.method === 'POST' &&
      (url.pathname === '/api/android/bind/approve' ||
       url.pathname === '/api/android/bind/reject')) {
    const userId = requireUser(request);
    const body = await readJson(request);
    const bindingId = String(body.bindingId ?? '');
    if (!idPattern.test(bindingId)) {
      throw Object.assign(new Error('Binding id is invalid'), { status: 400 });
    }
    const decision = url.pathname.endsWith('/approve') ? 'APPROVED' : 'REJECTED';
    if (!store.decideAndroidBinding(bindingId, userId, decision)) {
      throw Object.assign(new Error('Binding cannot be changed in its current state'), { status: 409 });
    }
    const binding = store.androidBindingForUser(bindingId, userId);
    return json(response, 200, publicAndroidBinding(binding));
  }

  if (request.method === 'POST' && url.pathname === '/api/client/device/authorize') {
    const userId = requireUser(request);
    const body = await readJson(request);
    const userCode = normalizeDeviceCode(body.code);
    const requestId = userCode ? deviceAuthorizationCodes.get(userCode) : null;
    const authorization = requestId ? deviceAuthorizations.get(requestId) : null;
    if (!authorization || authorization.expiresAt <= Date.now()) {
      throw Object.assign(new Error('Device authorization is invalid or expired'), { status: 400 });
    }
    if (authorization.userId) {
      throw Object.assign(new Error('Device authorization has already been approved'), { status: 409 });
    }
    authorization.userId = userId;
    return json(response, 200, { authorized: true, clientName: authorization.clientName });
  }

  if (request.method === 'POST' && url.pathname === '/api/auth/register/options') {
    const body = await readJson(request);
    const currentUser = requestUser(request);
    const userId = currentUser ?? randomToken(18);
    const existing = currentUser ? store.passkeysForUser(userId) : [];
    const compatibilityMode = body.compatibilityMode === true;
    const options = await createRegistrationOptions(userId, existing, compatibilityMode);
    return json(response, 200, options, {
      'set-cookie': beginCeremony({
        type: currentUser ? 'add' : 'new', userId, challenge: options.challenge,
      }),
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/recovery/options') {
    const body = await readJson(request);
    const parsed = parseRecoveryCode(body.code);
    const record = parsed ? store.recoveryByLookup(parsed.lookup) : null;
    if (!record || !hashesEqual(record.secret_hash, tokenHash(parsed.secret))) {
      throw Object.assign(new Error('Recovery code is invalid'), { status: 400 });
    }
    const existing = store.passkeysForUser(record.user_id);
    const options = await createRegistrationOptions(
      record.user_id, existing, body.compatibilityMode === true);
    return json(response, 200, options, {
      'set-cookie': beginCeremony({
        type: 'recover', userId: record.user_id, challenge: options.challenge,
        recoveryLookup: record.lookup, recoveryHash: record.secret_hash,
      }),
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/auth/register/verify') {
    const body = await readJson(request);
    const ceremony = takeCeremony(request, ['new', 'add', 'recover']);
    if (ceremony.type === 'add' && requestUser(request) !== ceremony.userId) {
      throw Object.assign(new Error('Authentication changed during registration'), { status: 403 });
    }
    if (ceremony.type === 'recover') {
      const current = store.recoveryByLookup(ceremony.recoveryLookup);
      if (!current || !hashesEqual(current.secret_hash, ceremony.recoveryHash)) {
        throw Object.assign(new Error('Recovery code has already been used'), { status: 400 });
      }
    }
    const verification = await verifyRegistrationResponse({
      response: body,
      expectedChallenge: ceremony.challenge,
      expectedOrigin,
      expectedRPID: rpId,
      requireUserVerification: true,
    });
    if (!verification.verified || !verification.registrationInfo) {
      throw Object.assign(new Error('Passkey registration failed'), { status: 400 });
    }
    const record = passkeyRecord(ceremony.userId, verification.registrationInfo, body);
    const recovery = ceremony.type === 'add' ? null : createRecoveryCode();
    if (ceremony.type === 'new') {
      store.createUserWithPasskeyAndRecovery(ceremony.userId, record, recovery);
    } else if (ceremony.type === 'recover') {
      store.recoverWithPasskey(ceremony.userId, record, recovery);
    } else {
      store.addPasskey(record);
    }
    return json(response, 200, {
      verified: true,
      recoveryCode: recovery?.display ?? null,
    }, {
      'set-cookie': [
        createLoginSession(ceremony.userId),
        cookie('remoe_ceremony', '', { clear: true }),
      ],
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/auth/login/options') {
    const body = await readJson(request);
    const requestedCredentialIds = localCredentialIds(body);
    const knownCredentials = requestedCredentialIds
      .map((id) => store.passkeyById(id))
      .filter(Boolean);
    if (requestedCredentialIds.length && !knownCredentials.length) {
      throw Object.assign(new Error('Passkey is not registered'), { status: 400 });
    }
    const options = await generateAuthenticationOptions({
      rpID: rpId,
      userVerification: 'required',
      allowCredentials: knownCredentials.map((row) => ({
        id: row.credential_id,
        transports: JSON.parse(row.transports),
      })),
    });
    return json(response, 200, options, {
      'set-cookie': beginCeremony({ type: 'login', challenge: options.challenge }),
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/auth/login/verify') {
    const body = await readJson(request);
    const ceremony = takeCeremony(request, ['login']);
    const row = store.passkeyById(body.id);
    if (!row) throw Object.assign(new Error('Passkey is not registered'), { status: 400 });
    const verification = await verifyAuthenticationResponse({
      response: body,
      expectedChallenge: ceremony.challenge,
      expectedOrigin,
      expectedRPID: rpId,
      credential: passkeyForVerification(row),
      requireUserVerification: true,
    });
    if (!verification.verified) throw Object.assign(new Error('Passkey verification failed'), { status: 400 });
    store.updatePasskeyUse(row.credential_id, verification.authenticationInfo.newCounter,
                           verification.authenticationInfo.credentialBackedUp);
    return json(response, 200, { verified: true }, {
      'set-cookie': [
        createLoginSession(row.user_id),
        cookie('remoe_ceremony', '', { clear: true }),
      ],
    });
  }

  if (request.method === 'POST' && url.pathname === '/api/auth/logout') {
    const raw = parseCookies(request).remoe_session;
    if (raw) store.deleteSession(tokenHash(raw));
    return json(response, 200, { ok: true }, {
      'set-cookie': cookie('remoe_session', '', { clear: true }),
    });
  }

  const passkeyDelete = url.pathname.match(/^\/api\/passkeys\/([A-Za-z0-9_-]+)$/);
  if (request.method === 'DELETE' && passkeyDelete) {
    const userId = requireUser(request);
    if (!store.deletePasskey(userId, passkeyDelete[1])) {
      throw Object.assign(new Error('The last passkey cannot be removed'), { status: 400 });
    }
    return json(response, 200, { ok: true });
  }

  if (request.method === 'POST' && url.pathname === '/api/recovery/rotate') {
    const userId = requireUser(request);
    const recovery = createRecoveryCode();
    store.rotateRecovery(userId, recovery);
    return json(response, 200, { recoveryCode: recovery.display });
  }

  if (request.method === 'POST' && url.pathname === '/api/hosts/pair') {
    const userId = requireUser(request);
    const body = await readJson(request);
    const normalizedCode = String(body.code ?? '').toUpperCase().replace(/[^A-Z0-9]/g, '');
    const pairing = [...pairings.values()].find((item) =>
      item.normalizedCode === normalizedCode && item.expiresAt > Date.now());
    if (!pairing || pairing.claimed) {
      throw Object.assign(new Error('Pairing code is invalid or expired'), { status: 400 });
    }
    const name = String(body.name ?? '').trim().slice(0, 80) || 'Windows Host';
    const deviceId = pairing.hostId ?? randomToken(18);
    const deviceToken = randomToken();
    if (pairing.hostId && store.hostById(pairing.hostId)) {
      store.rebindHost(deviceId, userId, name, tokenHash(deviceToken));
      detachManagedHost(deviceId, 4003, 'Host rebound');
    } else {
      store.createHost(deviceId, userId, name, tokenHash(deviceToken));
    }
    pairing.claimed = true;
    pairing.socket.send(`paired:${deviceId}:${deviceToken}`);
    pairing.socket.close(1000, 'Paired');
    pairings.delete(pairing.id);
    return json(response, 200, { host: publicHost(store.hostById(deviceId)) });
  }

  const hostPath = url.pathname.match(/^\/api\/hosts\/([A-Za-z0-9_-]+)$/);
  if (hostPath && request.method === 'PATCH') {
    const userId = requireUser(request);
    const body = await readJson(request);
    const name = String(body.name ?? '').trim().slice(0, 80);
    if (!name || !store.renameHost(hostPath[1], userId, name)) {
      throw Object.assign(new Error('Host not found or name is empty'), { status: 400 });
    }
    return json(response, 200, { ok: true });
  }
  if (hostPath && request.method === 'DELETE') {
    const userId = requireUser(request);
    if (!store.deleteHost(hostPath[1], userId)) {
      throw Object.assign(new Error('Host not found'), { status: 404 });
    }
    detachManagedHost(hostPath[1], 4003, 'Host revoked');
    return json(response, 200, { ok: true });
  }

  const policyPath = url.pathname.match(/^\/api\/hosts\/([A-Za-z0-9_-]+)\/connection-policy$/);
  if (request.method === 'POST' && policyPath) {
    return updateConnectionPolicy(request, response, policyPath[1], requireUser(request));
  }
  const takeoverPath = url.pathname.match(/^\/api\/hosts\/([A-Za-z0-9_-]+)\/takeover$/);
  if (request.method === 'POST' && takeoverPath) {
    return confirmTakeover(request, response, url, takeoverPath[1], false);
  }
  const connectPath = url.pathname.match(/^\/api\/hosts\/([A-Za-z0-9_-]+)\/connect$/);
  if (connectPath && request.method === 'POST') {
    const userId = requireUser(request);
    const host = store.hostForUser(connectPath[1], userId);
    return issueManagedInvite(request, response, url, host);
  }

  return json(response, 404, { error: 'Not found' });
}

const server = http.createServer(async (request, response) => {
  try {
    const url = new URL(request.url, 'http://localhost');
    if (request.method === 'GET' && url.pathname === '/healthz') {
      return json(response, 200, {
        status: 'ok', sessions: sessions.size, managedHosts: managedHosts.size,
      });
    }
    if (url.pathname.startsWith('/api/')) return await handleApi(request, response, url);
    response.writeHead(404, { 'content-type': 'text/plain; charset=utf-8' });
    response.end('Not Found\n');
  } catch (error) {
    const status = Number.isInteger(error.status) ? error.status : 500;
    if (status === 500) console.error(error);
    json(response, status, { error: status === 500 ? 'Internal server error' : error.message });
  }
});

const websocketServer = new WebSocketServer({
  noServer: true,
  maxPayload: 1024 * 1024 + 1024,
  perMessageDeflate: false,
});

function rejectUpgrade(socket, status, reason) {
  socket.write(`HTTP/1.1 ${status} ${reason}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
  socket.destroy();
}

function createSession(id, existingHost = null) {
  if (sessions.size >= maxSessions) return null;
  const session = {
    id,
    host: existingHost,
    client: null,
    pendingHost: [],
    pendingHostBytes: 0,
    pendingClient: [],
    pendingClientBytes: 0,
    lastActivity: Date.now(),
    managedHostId: null,
  };
  sessions.set(id, session);
  return session;
}

function enqueueFor(session, destinationRole, message) {
  const queueName = destinationRole === 'host' ? 'pendingHost' : 'pendingClient';
  const bytesName = destinationRole === 'host' ? 'pendingHostBytes' : 'pendingClientBytes';
  if (session[bytesName] + message.length > maxPendingBytes ||
      totalPendingBytes + message.length > maxTotalPendingBytes) return false;
  session[queueName].push(Buffer.from(message));
  session[bytesName] += message.length;
  totalPendingBytes += message.length;
  return true;
}

function flushPending(session, role, socket) {
  const queueName = role === 'host' ? 'pendingHost' : 'pendingClient';
  const bytesName = role === 'host' ? 'pendingHostBytes' : 'pendingClientBytes';
  for (const message of session[queueName]) socket.send(message, { binary: true });
  totalPendingBytes -= session[bytesName];
  session[queueName] = [];
  session[bytesName] = 0;
}

function discardPendingFor(session, destinationRole) {
  const queueName = destinationRole === 'host' ? 'pendingHost' : 'pendingClient';
  const bytesName = destinationRole === 'host' ? 'pendingHostBytes' : 'pendingClientBytes';
  totalPendingBytes -= session[bytesName];
  session[queueName] = [];
  session[bytesName] = 0;
}

function discardPending(session) {
  discardPendingFor(session, 'host');
  discardPendingFor(session, 'client');
}

async function updateConnectionPolicy(request, response, id, userId) {
  const body = await readJson(request);
  const policy = body?.connectionPolicy;
  if ((policy !== 'protect' && policy !== 'replace' && policy !== 'takeover') || Object.keys(body).length !== 1) {
    throw Object.assign(new Error('Invalid connection policy'), { status: 400 });
  }
  if (!store.setConnectionPolicy(id, userId, policy)) {
    throw Object.assign(new Error('Host not found'), { status: 404 });
  }
  const current = managedHosts.get(id)?.managedSession ?? awaitingHosts.get(id);
  current?.confirmations?.clear();
  // Saving a preference must never terminate a live session.
  return json(response, 200, { connectionPolicy: policy });
}

// A replacement is bound to the authenticated Host ID, never to an arbitrary /signal host.
const awaitingHosts = new Map();
function detachManagedHost(id, code, reason) {
  const socket = managedHosts.get(id);
  const session = socket?.managedSession ?? awaitingHosts.get(id);
  if (session) {
    removeSession(session);
    const client = session.client;
    session.client = null;
    session.host = null;
    client?.close(code, reason);
  }
  if (socket) {
    managedHosts.delete(id);
    if (code === 4001 && socket.readyState === WebSocket.OPEN) socket.send('session:replaced');
    socket.close(code, reason);
  }
}

function takeoverLogin(request, nativeSession) {
  // Bind to one authenticated login. A native access token may rotate within it.
  return nativeSession ? `app:${nativeSession.refreshHash}` : `web:${tokenHash(parseCookies(request).remoe_session)}`;
}

function offerTakeover(response, session, login) {
  const takeoverId = randomToken(24);
  const confirmations = session.confirmations ??= new Map();
  const now = Date.now();
  for (const [id, pending] of confirmations) {
    if (pending.until <= now || pending.login === login) confirmations.delete(id);
  }
  if (confirmations.size >= 16) confirmations.delete(confirmations.keys().next().value);
  confirmations.set(takeoverId, { login, until: now + 30_000 });
  return json(response, 409, { error: 'Host is already in use', takeoverId });
}

async function confirmTakeover(request, response, url, hostId, native) {
  const body = await readJson(request);
  // Recheck authentication and ownership after the last await. Check + handoff is synchronous.
  const nativeSession = native ? requireNativeSession(request) : null;
  const userId = nativeSession?.userId ?? requireUser(request);
  const host = store.hostForUser(hostId, userId);
  if (!host) throw Object.assign(new Error('Host not found'), { status: 404 });
  const id = body?.takeoverId;
  if (typeof id !== 'string' || !/^[A-Za-z0-9_-]{32}$/.test(id) || Object.keys(body).length !== 1) {
    throw Object.assign(new Error('Invalid confirmation'), { status: 400 });
  }
  const current = managedHosts.get(hostId)?.managedSession ?? awaitingHosts.get(hostId);
  const pending = current?.confirmations?.get(id);
  const login = takeoverLogin(request, nativeSession);
  if (host.connection_policy !== 'takeover' || !pending || pending.login !== login ||
      pending.until <= Date.now() || isResumeRequest(request, url)) {
    throw Object.assign(new Error('Confirmation expired; connect again'), { status: 409 });
  }
  current.confirmations.delete(id);
  return issueManagedInvite(request, response, url, host, nativeSession, current);
}

function isResumeRequest(request, url) {
  return request.headers['x-remoe-reconnect'] === '1' || url.searchParams.get('reconnect') === '1';
}

function issueManagedInvite(request, response, url, host, nativeSession = null, confirmed = null) {
  if (!host) throw Object.assign(new Error('Host not found'), { status: 404 });
  const id = host.id;
  let socket = managedHosts.get(id);
  const previous = socket?.managedSession ?? awaitingHosts.get(id);
  const reconnect = isResumeRequest(request, url);
  const replace = !reconnect && (host.connection_policy === 'replace' || (confirmed && confirmed === previous));
  // A still-valid, unused invitation under confirmation mode must not be silently retired.
  if (previous && !replace && (host.connection_policy === 'takeover' ||
      awaitingHosts.has(id) || managedSessionInUse(previous))) {
    if (!reconnect && host.connection_policy === 'takeover') {
      return offerTakeover(response, previous, takeoverLogin(request, nativeSession));
    }
    throw Object.assign(new Error('Host is already in use'), { status: 409 });
  }
  if (socket?.readyState !== WebSocket.OPEN && !awaitingHosts.has(id)) {
    throw Object.assign(new Error('Host is offline'), { status: 409 });
  }
  if (!previous && sessions.size >= maxSessions) {
    throw Object.assign(new Error('Service is busy'), { status: 503 });
  }
  if (previous && previous.client && replace) {
    // An established transport cannot be reassigned in place: its old ICE/SDP may still arrive.
    detachManagedHost(id, 4001, 'Replaced by a newer connection');
    socket = null;
  } else if (previous) {
    // No old media peer for an unused invitation. Preserve normal stale reclaim semantics.
    reclaimManagedSession(previous);
  }
  const session = createSession(randomToken(16), socket ?? null);
  if (!session) throw Object.assign(new Error('Service is busy'), { status: 503 });
  session.managedHostId = id;
  if (socket) {
    socket.managedSession = session;
  } else {
    awaitingHosts.set(id, session);
    // Pongs or a queued offer cannot keep an orphaned handoff alive forever.
    session.handoffTimer = setTimeout(() => {
      if (awaitingHosts.get(id) !== session) return;
      removeSession(session);
      session.client?.close(4001, 'Host did not reconnect');
    }, 25_000);
    session.handoffTimer.unref();
  }
  return json(response, 200, { invite: `${expectedOrigin.replace(/^http/, 'ws')}/signal#${session.id}` });
}

function clearHandoff(session) {
  if (awaitingHosts.get(session.managedHostId) === session) awaitingHosts.delete(session.managedHostId);
  clearTimeout(session.handoffTimer);
  session.handoffTimer = null;
}

function removeSession(session) {
  clearHandoff(session);
  session.confirmations?.clear();
  discardPending(session);
  sessions.delete(session.id);
  if (session.managedHostId && session.host?.managedSession === session) {
    session.host.managedSession = null;
  }
}

const { relayMessage, closeSignalPeer, expireIdleSession } = createSignalingSessionHandlers({
  sessions,
  openState: WebSocket.OPEN,
  enqueueFor,
  discardPendingFor,
  removeSession,
  onManagedClientDisconnect: (session) => {
    console.log(`[signal] client left a managed session -> closing host ${session.managedHostId}`);
  },
});

/**
 * 这场"已占用"的会话，到底还有没有客户端在用？
 *
 * ★ 判据刻意**不是**"`socket.managedSession` 在不在"。
 *
 * 客户端一旦**不干净地消失**（App 被冻结/被杀，WebSocket 来不及发出 close 帧），服务端只能靠
 * 心跳（30 秒一轮）或空闲清扫（`sessionIdleTimeoutMs` = 2 分钟，每 30 秒扫一次）才发现 ——
 * 最长 **~2.5 分钟**里 host 会一直被 409 `Host is already in use` 拒掉。
 * 用户看到的现象就是"**连不回来，只有把 App 杀掉重开才能连**"：
 * 进程一死，操作系统立刻关掉 socket，服务端这才释放。
 *
 * ⇒ 正确的判据是"**有没有活着的客户端**"：
 *   - 客户端 socket 仍是 OPEN ⇒ 真的在用，照旧拒绝；
 *   - 客户端 socket 已经不是 OPEN（半死），或压根没有客户端、且已过了宽限期 ⇒ 残局，收回；
 *   - 没有客户端但还在宽限期内 ⇒ 可能有人刚拿到邀请正准备连，照旧拒绝。
 */
function managedSessionInUse(session) {
  const client = session.client;
  if (client && client.readyState === WebSocket.OPEN) return true;
  return Date.now() - session.lastActivity <= staleConnectGraceMs;
}

/** 收回残局：把上面那份会话撤掉（`removeSession` 会顺手清掉 `host.managedSession`）。 */
function reclaimManagedSession(session) {
  const idleSeconds = Math.round((Date.now() - session.lastActivity) / 1000);
  console.log(
    `reclaiming stale managed connection (idle ${idleSeconds}s)`,
  );
  removeSession(session);
  session.client?.close(4001, 'Reclaimed by a newer connection');
}

function offeredProtocol(request) {
  return (request.headers['sec-websocket-protocol'] ?? '').split(',')[0].trim();
}

function parseHostProtocol(protocol) {
  const parts = protocol.split('.');
  if (parts[0] === 'remoe-host' && parts.length === 3 && idPattern.test(parts[1])) {
    return { type: 'host', hostId: parts[1], token: parts[2] };
  }
  if (parts[0] === 'remoe-pair' && parts[1] === 'new' && parts.length === 2) {
    return { type: 'pair', hostId: null };
  }
  if (parts[0] === 'remoe-pair' && parts.length === 3 && idPattern.test(parts[1])) {
    return { type: 'pair', hostId: parts[1], token: parts[2] };
  }
  return null;
}

function validateHostAuth(hostId, token) {
  const host = store.hostById(hostId);
  return host && hashesEqual(host.device_token_hash, tokenHash(token)) ? host : null;
}

server.on('upgrade', (request, socket, head) => {
  let url;
  try {
    url = new URL(request.url, 'http://localhost');
  } catch {
    return rejectUpgrade(socket, 400, 'Bad Request');
  }

  if (url.pathname === '/host') {
    const auth = parseHostProtocol(offeredProtocol(request));
    if (!auth || (auth.hostId && !validateHostAuth(auth.hostId, auth.token))) {
      return rejectUpgrade(socket, 401, 'Unauthorized');
    }
    return websocketServer.handleUpgrade(request, socket, head, (websocket) => {
      websocketServer.emit('connection', websocket, request, auth);
    });
  }

  if (url.pathname !== '/signal') return rejectUpgrade(socket, 404, 'Not Found');
  const id = url.searchParams.get('session') ?? '';
  const role = url.searchParams.get('role') ?? '';
  if (!sessionPattern.test(id) || (role !== 'host' && role !== 'client')) {
    return rejectUpgrade(socket, 400, 'Bad Request');
  }
  let session = sessions.get(id);
  let rejection = null;
  const waiting = session && awaitingHosts.get(session.managedHostId) === session;
  if (role === 'host' && waiting) rejection = 'host-in-use';
  if (role === 'client' && !waiting && (!session || session.host?.readyState !== WebSocket.OPEN)) {
    rejection = 'invite-not-found';
  }
  if (!session && role === 'host') session = createSession(id);
  if (!session && !rejection) rejection = 'service-unavailable';
  if (session?.[role]) rejection = role === 'client' ? 'invite-in-use' : 'host-in-use';
  websocketServer.handleUpgrade(request, socket, head, (websocket) => {
    websocketServer.emit('connection', websocket, request, { type: 'signal', id, role, session, rejection });
  });
});

function handlePairingSocket(socket, context) {
  const id = randomToken(18);
  const code = createPairingCode();
  const pairing = {
    id,
    socket,
    hostId: context.hostId,
    code,
    normalizedCode: code.replace('-', ''),
    expiresAt: Date.now() + pairingLifetimeMs,
    claimed: false,
  };
  pairings.set(id, pairing);
  socket.isAlive = true;
  socket.send(`pairing:${code}`);
  socket.on('pong', () => { socket.isAlive = true; });
  socket.on('close', () => pairings.delete(id));
  socket.on('error', (error) => console.error('Pairing WebSocket error:', error.message));
}

function handleManagedHost(socket, context) {
  if (managedHosts.has(context.hostId)) {
    console.log(`[host] ${context.hostId} REJECTED: already online (managedHosts=${managedHosts.size})`);
    socket.send('error:host-in-use');
    socket.close(4004, 'Host already online');
    return;
  }
  socket.isAlive = true;
  socket.managedSession = null;
  socket.hostId = context.hostId;
  managedHosts.set(context.hostId, socket);
  const pending = awaitingHosts.get(context.hostId);
  if (pending) {
    clearHandoff(pending);
    pending.host = socket;
    socket.managedSession = pending;
    pending.lastActivity = Date.now();
  }
  store.touchHost(context.hostId);
  // ★ 诊断日志（2026-10-15）：host 上下线此前一行都不记，出了"连不上/连上就断"
  //   完全查不到断在哪一步。这里与下面的 close / heartbeat 三处配套。
  console.log(`[host] ${context.hostId} ONLINE (managedHosts=${managedHosts.size})`);
  socket.send('registered');
  if (pending) flushPending(pending, 'host', socket);
  socket.on('pong', () => {
    socket.isAlive = true;
    store.touchHost(context.hostId);
  });
  socket.on('message', (message, isBinary) => {
    const session = socket.managedSession;
    if (!session) {
      // ★ 2026-10-15：这条是"host 发了数据但服务端还没给它绑定会话"的唯一痕迹，
      //   之前静默关闭 ⇒ host 只报 "Failed to send ... over signaling transport"，看不出是服务端关的。
      console.log(`[host] ${context.hostId} sent data with NO bound session -> closing 1008`);
      socket.close(1008, 'No authorized client session');
      return;
    }
    relayMessage(socket, session, 'host', message, isBinary);
  });
  socket.on('close', (code, reason) => {
    // ★ 2026-10-15：这一行是本次排查的关键 —— 它会给出"谁关的、什么 code"。
    console.log(
      `[host] ${context.hostId} OFFLINE code=${code}` +
      ` reason=${reason?.length ? reason.toString() : '(none)'}`,
    );
    if (managedHosts.get(context.hostId) === socket) managedHosts.delete(context.hostId);
    if (socket.managedSession) {
      socket.managedSession.client?.close(4001, 'Host disconnected');
      removeSession(socket.managedSession);
    }
  });
  socket.on('error', (error) => console.error(`Managed Host ${context.hostId}:`, error.message));
}

function handleSignalSocket(socket, context) {
  const { id, role, session, rejection } = context;
  if (rejection) {
    console.log(`[signal] ${role} rejected session=${id} reason=${rejection}`);
    socket.send(`error:${rejection}`);
    socket.close(4004, 'Registration rejected');
    return;
  }
  socket.isAlive = true;
  session[role] = socket;
  session.lastActivity = Date.now();
  // ★ 2026-10-15：客户端/主机的会话成员上线时间点（排查"连上就断"必需）。
  console.log(`[signal] ${role} joined session=${id} managedHost=${session.managedHostId ?? '-'}`);
  socket.send('registered');
  flushPending(session, role, socket);
  socket.on('pong', () => {
    socket.isAlive = true;
    session.lastActivity = Date.now();
  });
  socket.on('message', (message, isBinary) => relayMessage(socket, session, role, message, isBinary));
  socket.on('error', (error) => console.error(`WebSocket error for ${role} session ${id}:`, error.message));
  socket.on('close', (code, reason) => {
    // ★ 2026-10-15：这一条能证明"客户端断开导致主机被连带关闭"这条设计路径。
    console.log(
      `[signal] ${role} left session=${id} code=${code}` +
      ` reason=${reason?.length ? reason.toString() : '(none)'}`,
    );
    closeSignalPeer(socket, session, role);
  });
}

websocketServer.on('connection', (socket, request, context) => {
  if (context.type === 'pair') return handlePairingSocket(socket, context);
  if (context.type === 'host') return handleManagedHost(socket, context);
  return handleSignalSocket(socket, context);
});

const heartbeat = setInterval(() => {
  for (const socket of websocketServer.clients) {
    if (!socket.isAlive) {
      // ★ 2026-10-15：心跳踢人此前完全静默。若 host 的 OFFLINE 日志显示 1006，
      //   多半就是这里 terminate 掉的（说明对端没回 pong）。
      console.log(
        `[heartbeat] terminating unresponsive socket` +
        `${socket.hostId ? ` host=${socket.hostId}` : ''}`,
      );
      socket.terminate();
      continue;
    }
    socket.isAlive = false;
    socket.ping();
  }
  const now = Date.now();
  for (const [id, ceremony] of ceremonies) if (ceremony.expiresAt <= now) ceremonies.delete(id);
  for (const [id, ceremony] of androidCeremonies) {
    if (ceremony.expiresAt <= now) androidCeremonies.delete(id);
  }
  for (const [id, authorization] of deviceAuthorizations) {
    if (authorization.expiresAt > now) continue;
    deviceAuthorizations.delete(id);
    deviceAuthorizationCodes.delete(authorization.userCode);
  }
  for (const [hash, session] of nativeAccessTokens) {
    if (session.expiresAt <= now) nativeAccessTokens.delete(hash);
  }
  for (const [id, pairing] of pairings) {
    if (pairing.expiresAt > now) continue;
    pairing.socket.close(4008, 'Pairing expired');
    pairings.delete(id);
  }
  for (const session of sessions.values()) {
    if (session.lastActivity >= now - sessionIdleTimeoutMs) continue;
    expireIdleSession(session);
  }
  store.deleteExpiredSessions();
  store.deleteExpiredNativeSessions();
  store.expireAndroidBindings(now);
}, 30_000);
heartbeat.unref();

server.listen(listenPort, listenHost, () => {
  console.log(`remoe signaling server listening on ${listenHost}:${listenPort}`);
});

function shutdown() {
  clearInterval(heartbeat);
  for (const socket of websocketServer.clients) socket.close(1001, 'Server shutting down');
  server.close(() => {
    database.close();
    process.exit(0);
  });
  setTimeout(() => process.exit(1), 5_000).unref();
}

process.on('SIGTERM', shutdown);
process.on('SIGINT', shutdown);
