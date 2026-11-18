// @vitest-environment happy-dom
import { test, expect } from 'vitest';
import { createApp, h, nextTick } from 'vue';
import ConnectPanel from '../src/components/ConnectPanel.vue';
import DevicePanel from '../src/components/DevicePanel.vue';
for (const [name, component] of [['invite', ConnectPanel], ['managed devices', DevicePanel]]) {
  test(name + ' exposes and emits numeric Opus kbps settings', async () => {
    const root = document.createElement('div'); document.body.append(root);
    let selected = 0;
    const app = createApp({ render: () => h(component, {
      invite: '', fps: 60, bitrate: 20, rateControl: 'cbr', quality: 28, scale: 100,
      ...(name === 'invite' ? { running: false, supported: true }
        : { hosts: [], passkeys: [], accountId: null, busy: false, error: '' }),
      'onUpdate:audioBitrate': (value) => { selected = value; },
    }) });
    app.mount(root);
    try {
      const input = root.querySelector('input[min="6"][max="510"]');
      expect(input).not.toBe(null); expect(input.value).toBe('96');
      input.value = '192'; input.dispatchEvent(new Event('input', { bubbles: true }));
      await nextTick(); expect(selected).toBe(192);
    } finally { app.unmount(); root.remove(); }
  });
}
