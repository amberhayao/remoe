import { afterEach, describe, expect, it, vi } from 'vitest';
import { createManagedHostConnection } from '../src/managed-host-connection.ts';

const fakeId = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ1234_-';
const invite = 'wss://offline.invalid/signal#simulated';
const accountResponse = { authenticated: true, accountId: 'synthetic-account' };
const busy = { error: 'Host is already in use', takeoverId: fakeId };
const connectPath = '/api/hosts/host/connect';
const takeoverPath = '/api/hosts/host/takeover';

afterEach(() => vi.unstubAllGlobals());

function mockFlow(connectResponse = busy, connectStatus = 409) {
  let login = { accountId: accountResponse.accountId };
  let expectedResult = { invite };
  let expectedStatus = 200;
  let currentAccount = accountResponse;
  const fetchMock = vi.fn(async (path) => {
    if (path === connectPath) return Response.json(connectResponse, { status: connectStatus });
    if (path === '/api/account') return Response.json(currentAccount);
    if (path === takeoverPath) return Response.json(expectedResult, { status: expectedStatus });
    throw new Error('Unexpected test request');
  });
  vi.stubGlobal('fetch', fetchMock);
  const popups = [];
  const launchWindow = vi.fn();
  const openWindow = vi.fn(() => {
    const popup = { closed: false, close: vi.fn(() => { popup.closed = true; }) };
    popups.push(popup);
    return popup;
  });
  const flow = createManagedHostConnection({ currentLogin: () => login, openWindow, launchWindow });
  return {
    flow, popups, openWindow, launchWindow, fetchMock,
    attempt: (receiveAudio = false, audioBitrateKbps = 96) => ({
      hostId: 'host', hostName: '测试设备', receiveAudio, audioBitrateKbps, login,
    }),
    changeLogin: (accountId = accountResponse.accountId) => { login = { accountId }; },
    setCurrentAccount: (value) => { currentAccount = value; },
    setTakeoverReply: (value, status) => { expectedResult = value; expectedStatus = status; },
  };
}

describe('Web 手动连接与一次性接管窗口', () => {
  it('空闲设备直接沿用当前邀请，不出现第二个窗口或确认请求', async () => {
    const { flow, attempt, openWindow, launchWindow, popups, fetchMock } = mockFlow({ invite }, 200);
    const connecting = flow.start(attempt());
    expect(openWindow).toHaveBeenCalledOnce();
    await expect(connecting).resolves.toBeUndefined();
    expect(launchWindow).toHaveBeenCalledExactlyOnceWith(popups[0], invite, false, 96);
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath]);
  });

  it.each([false, true])('确认从用户点击同步打开窗口、只提交一次，并保持本次声音决定（%s）', async (receiveAudio) => {
    const { flow, attempt, openWindow, launchWindow, popups, fetchMock } = mockFlow();
    const audioBitrateKbps = receiveAudio ? 192 : 96;
    const connecting = flow.start(attempt(receiveAudio, audioBitrateKbps));
    expect(openWindow).toHaveBeenCalledOnce();
    await expect(connecting).resolves.toEqual({ hostName: '测试设备', receiveAudio });
    expect(popups[0].closed).toBe(true);
    expect(launchWindow).not.toHaveBeenCalled();
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath]);
    const confirming = flow.confirm();
    expect(openWindow).toHaveBeenCalledTimes(2);
    await flow.confirm();
    await confirming;
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath, '/api/account', takeoverPath]);
    expect(fetchMock.mock.lastCall[1].body).toBe(JSON.stringify({ takeoverId: fakeId }));
    expect(launchWindow).toHaveBeenCalledExactlyOnceWith(popups[1], invite, receiveAudio, audioBitrateKbps);
  });

  it('取消只清除本次机会，不开新窗口、不发接管或账号复核请求', async () => {
    const { flow, attempt, openWindow, launchWindow, popups, fetchMock } = mockFlow();
    await flow.start(attempt(true));
    flow.cancel();
    await flow.confirm();
    expect(openWindow).toHaveBeenCalledOnce();
    expect(popups[0].closed).toBe(true);
    expect(launchWindow).not.toHaveBeenCalled();
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath]);
    await expect(flow.start(attempt())).resolves.toEqual({ hostName: '测试设备', receiveAudio: false });
  });

  it('确认窗口受阻不发接管请求，也不能用同一确认重复提交', async () => {
    const { flow, attempt, openWindow, launchWindow, fetchMock } = mockFlow();
    await flow.start(attempt());
    openWindow.mockReturnValueOnce(null);
    await expect(flow.confirm()).rejects.toThrow('浏览器阻止了远程窗口');
    await flow.confirm();
    expect(openWindow).toHaveBeenCalledTimes(2);
    expect(launchWindow).not.toHaveBeenCalled();
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath]);
  });

  it('页面内即使重新登录同一账号，旧确认也不允许联网或打开窗口', async () => {
    const { flow, attempt, changeLogin, openWindow, fetchMock } = mockFlow();
    await flow.start(attempt());
    changeLogin();
    await expect(flow.confirm()).rejects.toThrow('登录、连接状态已变化');
    expect(openWindow).toHaveBeenCalledOnce();
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath]);
  });

  it.each([{ authenticated: false }, { authenticated: true, accountId: 'other-account' }])(
    '跨标签页换账号或登出（%j）时关闭窗口且不提交接管', async (current) => {
      const { flow, attempt, setCurrentAccount, popups, launchWindow, fetchMock } = mockFlow();
      await flow.start(attempt());
      setCurrentAccount(current);
      await expect(flow.confirm()).rejects.toThrow('重试');
      expect(popups[1].closed).toBe(true);
      expect(launchWindow).not.toHaveBeenCalled();
      expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath, '/api/account']);
    },
  );

  it('旧的连接请求在切换账号后才返回时，不出现确认或遗留窗口', async () => {
    const { flow, attempt, changeLogin, popups, launchWindow, fetchMock } = mockFlow();
    const connecting = flow.start(attempt());
    changeLogin('other-account');
    await expect(connecting).rejects.toThrow('重试');
    await flow.confirm();
    expect(popups[0].closed).toBe(true);
    expect(launchWindow).not.toHaveBeenCalled();
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath]);
  });

  it('接管过期或占用已变化时只提示重新连接，不使用服务端返回的新挑战', async () => {
    const { flow, attempt, setTakeoverReply, popups, launchWindow, fetchMock } = mockFlow();
    await flow.start(attempt());
    setTakeoverReply(busy, 409);
    await expect(flow.confirm()).rejects.toThrow('重试');
    await flow.confirm();
    expect(popups[1].closed).toBe(true);
    expect(launchWindow).not.toHaveBeenCalled();
    expect(fetchMock.mock.calls.map(([path]) => path)).toEqual([connectPath, '/api/account', takeoverPath]);
  });
});
