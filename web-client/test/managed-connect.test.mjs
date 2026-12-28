// @vitest-environment happy-dom
import { afterEach, expect, test, vi } from 'vitest';
import { createApp } from 'vue';
import App from '../src/App.vue';

const hostId = 'test/host 1';
const hostPath = `/api/hosts/${encodeURIComponent(hostId)}`;
const connectionId = 'm7hX80HUTliF4txJ-Abc_d';
const invite = 'wss://example.test/signal#temporary';
const occupied = {
  error: 'Host is already in use', code: 'host-in-use', takeoverAllowed: true, connectionId,
};

let app;
let container;

afterEach(() => {
  app?.unmount();
  container?.remove();
  vi.restoreAllMocks();
  vi.unstubAllGlobals();
});

function button(label) {
  return [...container.querySelectorAll('button')].find((el) => el.textContent.trim() === label);
}

async function mountDashboard(connectResponse, takeoverResponse) {
  const requests = [];
  const popups = [];
  vi.stubGlobal('screen', { availWidth: 1280, availHeight: 720, orientation: { unlock: vi.fn() } });
  vi.spyOn(window, 'open').mockImplementation(() => {
    const popup = {
      name: '', location: { replace: vi.fn() },
      moveTo: vi.fn(), resizeTo: vi.fn(), close: vi.fn(), focus: vi.fn(),
    };
    popups.push(popup);
    return popup;
  });
  vi.stubGlobal('fetch', vi.fn(async (path, init) => {
    requests.push({ path, ...init });
    if (path === '/api/account') return Response.json({
      authenticated: true, accountId: 'test-account', passkeys: [],
      hosts: [{ id: hostId, name: 'Test computer', online: true, lastSeenAt: null }],
    });
    if (path === `${hostPath}/connect`) return connectResponse;
    if (path.startsWith(`${hostPath}/takeover?`) && takeoverResponse) return takeoverResponse;
    throw new Error(`Unexpected request: ${path}`);
  }));
  container = document.createElement('div');
  document.body.append(container);
  app = createApp(App);
  app.mount(container);
  await vi.waitFor(() => expect(button('连接')).toBeDefined());
  return { popups, posts: () => requests.filter(({ method }) => method === 'POST') };
}

const connectRequest = {
  path: `${hostPath}/connect`, method: 'POST', body: '{}',
  credentials: 'same-origin', headers: { 'content-type': 'application/json' },
};
const takeOverRequest = {
  ...connectRequest,
  path: `${hostPath}/takeover?expectedConnectionId=${connectionId}`,
  redirect: 'error',
};

test('legacy connection still sends the same authenticated POST and opens its invitation', async () => {
  const { posts, popups } = await mountDashboard(Response.json({ invite }));
  button('连接').click();
  await vi.waitFor(() => expect(popups[0].location.replace).toHaveBeenCalledOnce());
  expect(posts()).toEqual([connectRequest]);
  expect(button('确认接管')).toBeUndefined();
});

test('cancelling a takeover closes the original placeholder and sends no further request', async () => {
  const { posts, popups } = await mountDashboard(Response.json(occupied, { status: 409 }));
  button('连接').click();
  await vi.waitFor(() => expect(button('取消')).toBeDefined());
  expect(popups[0].close).toHaveBeenCalledOnce();
  expect(posts()).toEqual([connectRequest]);
  expect(container.textContent).toContain('接管会断开当前连接');
  expect(container.textContent).not.toContain(connectionId);
  button('取消').click();
  await vi.waitFor(() => expect(button('确认接管')).toBeUndefined());
  expect(posts()).toEqual([connectRequest]);
  expect(popups).toHaveLength(1);
});

test('explicit confirmation sends one authenticated takeover for the same generation', async () => {
  const { posts, popups } = await mountDashboard(Response.json(occupied, { status: 409 }),
    Response.json({ invite, connectionId: 'replacement-generation' }));
  button('连接').click();
  await vi.waitFor(() => expect(button('确认接管')).toBeDefined());
  expect(posts()).toEqual([connectRequest]);
  const confirm = button('确认接管');
  confirm.click();
  confirm.click();
  await vi.waitFor(() => expect(popups[1].location.replace).toHaveBeenCalledOnce());
  expect(posts()).toEqual([connectRequest, takeOverRequest]);
  expect(popups[1].name).toContain(invite);
  expect(popups[1].name).not.toContain(connectionId);
});

test.each([
  ['protected host', { ...occupied, takeoverAllowed: false }, 409],
  ['missing generation', { ...occupied, connectionId: undefined }, 409],
  ['blank generation', { ...occupied, connectionId: '  ' }, 409],
  ['short generation', { ...occupied, connectionId: 'too-short' }, 409],
  ['invalid generation characters', { ...occupied, connectionId: 'test/generation-with-slash' }, 409],
  ['non-string generation', { ...occupied, connectionId: 123 }, 409],
  ['non-boolean permission', { ...occupied, takeoverAllowed: 'true' }, 409],
  ['legacy error', { error: occupied.error }, 409],
  ['other 409 code', { ...occupied, code: 'connection-changed' }, 409],
  ['wrong HTTP status', occupied, 403],
])('%s does not offer a takeover', async (_label, body, status) => {
  const { posts, popups } = await mountDashboard(Response.json(body, { status }));
  button('连接').click();
  await vi.waitFor(() => expect(container.querySelector('.notice.error')).not.toBeNull());
  expect(button('确认接管')).toBeUndefined();
  expect(posts()).toEqual([connectRequest]);
  expect(popups[0].close).toHaveBeenCalledOnce();
});

test.each([
  ['changed generation', Response.json({ error: `Changed ${connectionId}`, code: 'connection-changed' }, { status: 409 }), '当前连接已变化，未接管'],
  ['missing route on legacy server', new Response('Not found', { status: 404 }), '服务器不支持接管'],
])('%s ends confirmation without retry or fallback', async (_label, response, message) => {
  const { posts, popups } = await mountDashboard(Response.json(occupied, { status: 409 }), response);
  button('连接').click();
  await vi.waitFor(() => expect(button('确认接管')).toBeDefined());
  button('确认接管').click();
  await vi.waitFor(() => expect(container.textContent).toContain(message));
  expect(posts()).toEqual([connectRequest, takeOverRequest]);
  expect(popups[1].close).toHaveBeenCalledOnce();
  expect(popups[1].location.replace).not.toHaveBeenCalled();
  expect(button('确认接管')).toBeUndefined();
  expect(container.textContent).not.toContain(connectionId);
});
