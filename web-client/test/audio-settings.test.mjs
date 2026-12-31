// @vitest-environment happy-dom
import { test, expect } from 'vitest';
import { createApp, h, nextTick } from 'vue';
import ConnectPanel from '../src/components/ConnectPanel.vue';
import DevicePanel from '../src/components/DevicePanel.vue';
for (const [name, component] of [['invite', ConnectPanel], ['managed devices', DevicePanel]]) {
  test(name + ' exposes numeric Opus kbps and only opts in via the sound action', async () => {
    const root = document.createElement('div'); document.body.append(root);
    let selected = 0;
    const connections = [];
    const app = createApp({ render: () => h(component, {
      invite: '', fps: 60, bitrate: 20, rateControl: 'cbr', quality: 28, scale: 100,
      ...(name === 'invite' ? { running: false, supported: true }
        : { hosts: [{ id: 'online-host', name: '电脑', online: true }], passkeys: [], accountId: null, busy: false, error: '' }),
      onConnect: (...args) => { connections.push(args); },
      'onUpdate:audioBitrate': (value) => { selected = value; },
    }) });
    app.mount(root);
    try {
      const label = [...root.querySelectorAll('label')].find((element) => element.textContent.includes('Opus kbps'));
      const input = label?.querySelector('input[type=number]');
      const invite = name === 'invite';
      const actions = root.querySelector(invite ? '.actions' : '.host-connect-actions');
      const [normal, withSound] = actions.querySelectorAll('button');
      const args = (enabled) => invite ? [enabled] : ['online-host', enabled];
      expect(input).toBeInstanceOf(HTMLInputElement); expect(input.value).toBe('96');
      expect(connections).toEqual([]);
      normal.click();
      expect(connections).toEqual([args(false)]);
      input.value = '192'; input.dispatchEvent(new Event('input', { bubbles: true }));
      await nextTick(); expect(selected).toBe(192);
      expect(connections).toEqual([args(false)]);
      withSound.click();
      normal.click();
      expect(connections).toEqual([args(false), args(true), args(false)]);
    } finally { app.unmount(); root.remove(); }
  });
}
