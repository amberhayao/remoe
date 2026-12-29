// @vitest-environment happy-dom
import { afterEach, expect, test, vi } from 'vitest';
import { createApp } from 'vue';
import App from '../src/App.vue';

const hostId = 'test/host 1';
const hostPath = `/api/hosts/${encodeURIComponent(hostId)}`;
const connectionId = 'm7hX80HUTliF4txJ-Abc_d';
const invite = 'wss://example.test/signal#temporary';
const takeoverId = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ1234_-';
const confirmedPolicy = { connectionPolicy: 'takeover', supportsTakeoverConfirmation: true };
const occupied = {
  error: 'Host is already in use', takeoverId,
};

let app;
let container;

afterEach(() => {
  app?.unmount();
  container?.remove();
  vi.restoreAllMocks();
  vi.unstubAllGlobals();
});

function button(label, scope = container) {
  return [...(scope?.querySelectorAll('button') ?? [])].find((el) => el.textContent.trim() === label);
}

function openDialog(title) {
  return container.querySelector(`dialog[open][aria-labelledby="${title}-confirm-title"]`);
}

function takeoverButton(label) {
  return button(label, openDialog('takeover'));
}

async function mountDashboard(connectResponse, takeoverResponse, { hostPolicy = {}, confirmationAccount } = {}) {
  const requests = [];
  const popups = [];
  const host = { id: hostId, name: 'Test computer', online: true, lastSeenAt: null, ...hostPolicy };
  const account = { authenticated: true, accountId: 'test-account', passkeys: [], hosts: [host] };
  let accountRequests = 0;
  vi.stubGlobal('screen', { availWidth: 1280, availHeight: 720, orientation: { unlock: vi.fn() } });
  vi.spyOn(window, 'open').mockImplementation(() => {
    const popup = {
      name: '', closed: false, location: { replace: vi.fn() },
      moveTo: vi.fn(), resizeTo: vi.fn(), close: vi.fn(() => { popup.closed = true; }), focus: vi.fn(),
    };
    popups.push(popup);
    return popup;
  });
  vi.stubGlobal('fetch', vi.fn(async (path, init) => {
    requests.push({ path, ...init });
    if (path === '/api/account') {
      return Response.json(++accountRequests === 1 || !confirmationAccount ? account : confirmationAccount(account));
    }
    if (path === `${hostPath}/connect`) return connectResponse;
    if (path === `${hostPath}/takeover` && takeoverResponse) return takeoverResponse;
    throw new Error(`Unexpected request: ${path}`);
  }));
  container = document.createElement('div');
  document.body.append(container);
  app = createApp(App);
  app.mount(container);
  await vi.waitFor(() => expect(button('连接')).toBeDefined());
  return { requests, popups, posts: () => requests.filter(({ method }) => method === 'POST') };
}

const connectRequest = {
  path: `${hostPath}/connect`, method: 'POST', body: '{}',
  credentials: 'same-origin', headers: { 'content-type': 'application/json' },
};
const takeOverRequest = {
  ...connectRequest,
  path: `${hostPath}/takeover`,
  body: JSON.stringify({ takeoverId }),
  redirect: 'error',
};

test('legacy connection still sends the same authenticated POST and opens its invitation', async () => {
  const { posts, popups } = await mountDashboard(Response.json({ invite }));
  button('连接').click();
  await vi.waitFor(() => expect(popups[0].location.replace).toHaveBeenCalledOnce());
  expect(posts()).toEqual([connectRequest]);
  expect(takeoverButton('确认接管')).toBeUndefined();
  expect(popups[0].name).toContain(invite);
});

test('replace mode opens the invited window directly without a second HTTP request', async () => {
  const { posts, popups } = await mountDashboard(Response.json({ invite }), undefined, {
    hostPolicy: { ...confirmedPolicy, connectionPolicy: 'replace' },
  });
  button('连接').click();
  await vi.waitFor(() => expect(popups[0].location.replace).toHaveBeenCalledOnce());
  expect(posts()).toEqual([connectRequest]);
  expect(popups).toHaveLength(1);
  expect(takeoverButton('确认接管')).toBeUndefined();
  expect(popups[0].name).toContain(invite);
});

test('cancelling a takeover closes the original placeholder and sends no further request', async () => {
  const { posts, popups } = await mountDashboard(Response.json(occupied, { status: 409 }), undefined, { hostPolicy: confirmedPolicy });
  button('连接').click();
  await vi.waitFor(() => expect(takeoverButton('取消')).toBeDefined());
  expect(popups[0].close).toHaveBeenCalledOnce();
  expect(posts()).toEqual([connectRequest]);
  expect(openDialog('takeover').textContent).toContain('接管会断开原有连接');
  expect(openDialog('takeover').textContent).toContain('原邀请失效');
  expect(container.textContent).not.toContain(takeoverId);
  takeoverButton('取消').click();
  await vi.waitFor(() => expect(takeoverButton('确认接管')).toBeUndefined());
  expect(posts()).toEqual([connectRequest]);
  expect(popups).toHaveLength(1);
});

test('explicit confirmation sends one authenticated takeover for the same one-time challenge', async () => {
  const { posts, popups, requests } = await mountDashboard(Response.json(occupied, { status: 409 }),
    Response.json({ invite }), { hostPolicy: confirmedPolicy });
  button('连接').click();
  await vi.waitFor(() => expect(takeoverButton('确认接管')).toBeDefined());
  expect(posts()).toEqual([connectRequest]);
  const confirm = takeoverButton('确认接管');
  confirm.click();
  confirm.click();
  await vi.waitFor(() => expect(popups[1].location.replace).toHaveBeenCalledOnce());
  expect(posts()).toEqual([connectRequest, takeOverRequest]);
  expect(requests.map(({ path }) => path)).toEqual(['/api/account', `${hostPath}/connect`, '/api/account', `${hostPath}/takeover`]);
  expect(requests[2]).toMatchObject({ cache: 'no-store', credentials: 'same-origin' });
  expect(popups[1].name).toContain(invite);
  expect(popups[1].name).not.toContain(connectionId);
  expect(popups[1].name).not.toContain(takeoverId);
});

test.each([
  ['protected host', occupied, 409, { ...confirmedPolicy, connectionPolicy: 'protect' }],
  ['replace-mode host', occupied, 409, { ...confirmedPolicy, connectionPolicy: 'replace' }],
  ['missing permission', occupied, 409, { connectionPolicy: 'takeover' }],
  ['non-boolean permission', occupied, 409, { ...confirmedPolicy, supportsTakeoverConfirmation: 'true' }],
  ['missing challenge', { ...occupied, takeoverId: undefined }, 409],
  ['blank challenge', { ...occupied, takeoverId: '  ' }, 409],
  ['short challenge', { ...occupied, takeoverId: 'too-short' }, 409],
  ['invalid challenge characters', { ...occupied, takeoverId: `/${takeoverId.slice(1)}` }, 409],
  ['non-string challenge', { ...occupied, takeoverId: 123 }, 409],
  ['legacy error', { error: occupied.error }, 409, {}],
  ['legacy generation and permission', { error: occupied.error, code: 'host-in-use', takeoverAllowed: true, connectionId }, 409],
  ['other 409 error', { ...occupied, error: 'Confirmation expired; connect again' }, 409],
  ['wrong HTTP status', occupied, 403],
])('%s does not offer a takeover', async (_label, body, status, hostPolicy = confirmedPolicy) => {
  const { posts, popups } = await mountDashboard(Response.json(body, { status }), undefined, { hostPolicy });
  button('连接').click();
  await vi.waitFor(() => expect(container.querySelector('.notice.error')).not.toBeNull());
  expect(takeoverButton('确认接管')).toBeUndefined();
  expect(posts()).toEqual([connectRequest]);
  expect(popups[0].close).toHaveBeenCalledOnce();
  expect(popups[0].location.replace).not.toHaveBeenCalled();
});

test.each([
  ['changed generation', Response.json({ error: 'Confirmation expired; connect again', takeoverId }, { status: 409 }), '当前连接已变化，未接管'],
  ['missing route on legacy server', new Response('Not found', { status: 404 }), '服务器不支持接管'],
  ['missing route on legacy JSON server', Response.json({ error: 'Not found' }, { status: 404 }), '服务器不支持接管'],
])('%s ends confirmation without retry or fallback', async (_label, response, message) => {
  const { posts, popups } = await mountDashboard(Response.json(occupied, { status: 409 }), response, { hostPolicy: confirmedPolicy });
  button('连接').click();
  await vi.waitFor(() => expect(takeoverButton('确认接管')).toBeDefined());
  takeoverButton('确认接管').click();
  await vi.waitFor(() => expect(container.textContent).toContain(message));
  expect(posts()).toEqual([connectRequest, takeOverRequest]);
  expect(popups[1].close).toHaveBeenCalledOnce();
  expect(popups[1].location.replace).not.toHaveBeenCalled();
  expect(takeoverButton('确认接管')).toBeUndefined();
  expect(container.textContent).not.toContain(connectionId);
  expect(container.textContent).not.toContain(takeoverId);
});

test.each([
  ['signed out', () => ({ authenticated: false })],
  ['other account', (account) => ({ ...account, accountId: 'another-account' })],
  ['missing account identity', (account) => ({ ...account, accountId: undefined })],
  ['malformed authentication', (account) => ({ ...account, authenticated: 'false' })],
  ['policy switched to protect', (account) => ({ ...account, hosts: [{ ...account.hosts[0], connectionPolicy: 'protect' }] })],
  ['no confirmation capability', (account) => ({ ...account, hosts: [{ ...account.hosts[0], supportsTakeoverConfirmation: undefined }] })],
])('%s on account recheck prevents submitting the takeover', async (_label, confirmationAccount) => {
  const { posts, popups, requests } = await mountDashboard(Response.json(occupied, { status: 409 }), undefined, {
    hostPolicy: confirmedPolicy, confirmationAccount,
  });
  button('连接').click();
  await vi.waitFor(() => expect(takeoverButton('确认接管')).toBeDefined());
  takeoverButton('确认接管').click();
  await vi.waitFor(() => expect(container.querySelector('.notice.error')?.textContent).toContain('重新点击连接重试'));
  expect(posts()).toEqual([connectRequest]);
  expect(requests.map(({ path }) => path)).toEqual(['/api/account', `${hostPath}/connect`, '/api/account']);
  expect(popups[1].close).toHaveBeenCalledOnce();
  expect(popups[1].location.replace).not.toHaveBeenCalled();
});

test('audio consent and Opus bitrate reach the invited window after confirming takeover', async () => {
  const { posts, popups } = await mountDashboard(Response.json(occupied, { status: 409 }),
    Response.json({ invite }), { hostPolicy: confirmedPolicy });
  const opusRate = [...container.querySelectorAll('label')].find((label) => label.textContent.trim() === 'Opus kbps').querySelector('input');
  opusRate.value = '192';
  opusRate.dispatchEvent(new Event('input', { bubbles: true }));
  button('带声音').click();
  expect(posts()).toEqual([]);
  button('确认并连接', openDialog('audio')).click();
  await vi.waitFor(() => expect(takeoverButton('确认接管')).toBeDefined());
  expect(openDialog('takeover').textContent).toContain('本次连接仍按刚才的授权接收主机声音');
  expect(posts()).toEqual([connectRequest]);
  takeoverButton('确认接管').click();
  await vi.waitFor(() => expect(popups[1].location.replace).toHaveBeenCalledOnce());
  expect(posts()).toEqual([connectRequest, takeOverRequest]);
  expect(popups[1].name).toMatch(/^remoe-remote:/);
  expect(JSON.parse(popups[1].name.slice('remoe-remote:'.length))).toMatchObject({
    invite, receiveAudio: true, audioBitrateKbps: 192,
  });
  expect(popups[1].name).not.toContain(takeoverId);
});
