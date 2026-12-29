import { afterEach, describe, expect, it, vi } from 'vitest';
import { createSSRApp, h } from 'vue';
import { renderToString } from 'vue/server-renderer';
import DevicePanel from '../src/components/DevicePanel.vue';
import { canSetHostConnectionPolicy, connectHost, getAccount, setHostConnectionPolicy, takeoverHost } from '../src/api.ts';

afterEach(() => vi.unstubAllGlobals());

function jsonResponse(value, status = 200) {
  return new Response(JSON.stringify(value), { status });
}

const takeoverId = 'abcdefghijklmnopqrstuvwxyz0123_-';

describe('同账号设备连接策略', () => {
  it('只公开服务端明确支持的策略，不猜测旧服务和未知值', async () => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(jsonResponse({ authenticated: true, hosts: [
      { id: 'synthetic-protected', connectionPolicy: 'protect' },
      { id: 'synthetic-replacement', connectionPolicy: 'replace' },
      { id: 'synthetic-confirmed', connectionPolicy: 'takeover', supportsTakeoverConfirmation: true },
      { id: 'synthetic-string-marker', connectionPolicy: 'protect', supportsTakeoverConfirmation: 'true' },
      { id: 'synthetic-old' },
      { id: 'synthetic-unknown', connectionPolicy: 'future' },
    ] })));
    expect((await getAccount()).hosts).toEqual([
      { id: 'synthetic-protected', connectionPolicy: 'protect' },
      { id: 'synthetic-replacement', connectionPolicy: 'replace' },
      { id: 'synthetic-confirmed', connectionPolicy: 'takeover', supportsTakeoverConfirmation: true },
      { id: 'synthetic-string-marker', connectionPolicy: 'protect' },
      { id: 'synthetic-old' },
      { id: 'synthetic-unknown' },
    ]);
  });

  it('设备面板只在有策略字段时显示策略，只在标记为 true 时显示第三项', async () => {
    for (const [connectionPolicy, supportsTakeoverConfirmation, visible, canConfirm] of [
      [undefined, true, false, false],
      ['protect', undefined, true, false],
      ['replace', false, true, false],
      ['protect', 'true', true, false],
      ['takeover', undefined, true, false],
      ['protect', true, true, true],
    ]) {
      const host = { id: 'fake-host', name: '模拟设备', online: true, connectionPolicy, supportsTakeoverConfirmation };
      const panel = await renderToString(createSSRApp({ render: () => h(DevicePanel, { hosts: [host], passkeys: [],
        accountId: 'owner', busy: false, error: '', fps: 30, bitrate: 10, rateControl: 'cbr', quality: 20, scale: 100 }) }));
      expect(panel.includes('value="protect"')).toBe(visible);
      expect(panel.includes('value="replace"')).toBe(visible);
      expect(panel.includes('value="takeover"')).toBe(canConfirm);
      expect(canSetHostConnectionPolicy(host, 'takeover')).toBe(canConfirm);
    }
  });

  it('可以选两种接管策略也可以切回保护，只发单字段且只接受同值回显', async () => {
    const fetchMock = vi.fn()
      .mockResolvedValueOnce(jsonResponse({ connectionPolicy: 'replace' }))
      .mockResolvedValueOnce(jsonResponse({ connectionPolicy: 'takeover' }))
      .mockResolvedValueOnce(jsonResponse({ connectionPolicy: 'protect' }));
    vi.stubGlobal('fetch', fetchMock);
    const id = 'synthetic/id';
    expect(await setHostConnectionPolicy(id, 'replace')).toBe('replace');
    expect(await setHostConnectionPolicy(id, 'takeover')).toBe('takeover');
    expect(await setHostConnectionPolicy(id, 'protect')).toBe('protect');
    expect(fetchMock.mock.calls).toEqual(['replace', 'takeover', 'protect'].map((connectionPolicy) => [
      '/api/hosts/synthetic%2Fid/connection-policy',
      { method: 'POST', credentials: 'same-origin', headers: { 'content-type': 'application/json' },
        body: JSON.stringify({ connectionPolicy }) },
    ]));
  });

  it.each([
    ['旧服务错误', 404, { error: 'synthetic error' }],
    ['回显相反策略', 200, { connectionPolicy: 'replace' }],
    ['缺少回显', 200, {}],
    ['非约定的成功状态', 201, { connectionPolicy: 'protect' }],
  ])('%s时拒绝保存结果', async (_label, status, value) => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(jsonResponse(value, status)));
    await expect(setHostConnectionPolicy('synthetic-host', 'protect')).rejects.toThrow('未能确认连接策略已保存');
  });

  it('无效策略不向服务端发请求，手动连接仍走原接口', async () => {
    const fetchMock = vi.fn().mockResolvedValue(jsonResponse({ invite: 'wss://offline.invalid/#synthetic' }));
    vi.stubGlobal('fetch', fetchMock);
    await expect(setHostConnectionPolicy('synthetic-host', 'invalid')).rejects.toThrow('无效的连接策略');
    expect(fetchMock).not.toHaveBeenCalled();
    await expect(connectHost('synthetic-host', 'manual')).resolves.toEqual({ kind: 'invite', invite: 'wss://offline.invalid/#synthetic' });
    expect(fetchMock).toHaveBeenCalledExactlyOnceWith('/api/hosts/synthetic-host/connect', {
      method: 'POST', body: '{}', credentials: 'same-origin', headers: { 'content-type': 'application/json' },
    });
  });

  it('仅手动连接接收合法的占用挑战；重连发送标记并仍按忙处理', async () => {
    const fetchMock = vi.fn().mockImplementation(async () => jsonResponse({ error: 'Host is already in use', takeoverId }, 409));
    vi.stubGlobal('fetch', fetchMock);
    await expect(connectHost('synthetic-host', 'manual')).resolves.toEqual({ kind: 'confirm-takeover', takeoverId });
    await expect(connectHost('synthetic-host', 'reconnect')).rejects.toThrow('Host 正在被连接');
    expect(fetchMock.mock.calls).toEqual([
      ['/api/hosts/synthetic-host/connect', { method: 'POST', body: '{}', credentials: 'same-origin',
        headers: { 'content-type': 'application/json' } }],
      ['/api/hosts/synthetic-host/connect', { method: 'POST', body: '{}', credentials: 'same-origin',
        headers: { 'content-type': 'application/json', 'X-Remoe-Reconnect': '1' } }],
    ]);
  });

  it.each([undefined, null, 123, takeoverId.slice(1), `${takeoverId}A`, `${takeoverId}\n`, `/${takeoverId.slice(1)}`])(
    '占用挑战标识不合法时只报告占用（%j）', async (invalidId) => {
      vi.stubGlobal('fetch', vi.fn().mockResolvedValue(jsonResponse({ error: 'Host is already in use', takeoverId: invalidId }, 409)));
      await expect(connectHost('synthetic-host', 'manual')).rejects.toThrow('Host 正在被连接');
    },
  );

  it.each([
    [200, 'Host is already in use'],
    [403, 'Host is already in use'],
    [409, 'Host is offline'],
    [409, 'unknown'],
  ])('不把非约定的 %s %s 识别为挑战', async (status, error) => {
    vi.stubGlobal('fetch', vi.fn().mockResolvedValue(jsonResponse({ error, takeoverId }, status)));
    await expect(connectHost('synthetic-host', 'manual')).rejects.toThrow();
  });

  it('仅在同源 POST 请求体中提交标识，拒绝重定向并取得邀请', async () => {
    const invite = 'wss://offline.invalid/signal#synthetic';
    const fetchMock = vi.fn().mockResolvedValue(jsonResponse({ invite }));
    vi.stubGlobal('fetch', fetchMock);
    await expect(takeoverHost('synthetic/id', 'invalid')).rejects.toThrow('重试');
    expect(fetchMock).not.toHaveBeenCalled();
    await expect(takeoverHost('synthetic/id', takeoverId)).resolves.toBe(invite);
    expect(fetchMock).toHaveBeenCalledExactlyOnceWith('/api/hosts/synthetic%2Fid/takeover', {
      method: 'POST', body: JSON.stringify({ takeoverId }), credentials: 'same-origin', redirect: 'error',
      headers: { 'content-type': 'application/json' },
    });
  });

  it.each([401, 409, 201, 200])('接管返回非约定的结果（%s）时不透传数据或重试', async (status) => {
    const body = status === 201 ? { invite: 'wss://offline.invalid/signal#synthetic' } : { error: takeoverId };
    const fetchMock = vi.fn().mockResolvedValue(jsonResponse(body, status));
    vi.stubGlobal('fetch', fetchMock);
    await expect(takeoverHost('synthetic-host', takeoverId)).rejects.toThrow(/^无法确认接管.*重试。$/);
    expect(fetchMock).toHaveBeenCalledOnce();
  });
});
