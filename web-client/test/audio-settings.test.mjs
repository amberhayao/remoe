// @vitest-environment happy-dom
import { test, expect } from 'vitest';
import { createApp, h, nextTick, ref } from 'vue';
import ConnectPanel from '../src/components/ConnectPanel.vue';
import DevicePanel from '../src/components/DevicePanel.vue';
for (const [name, component] of [['invite', ConnectPanel], ['managed devices', DevicePanel]]) {
  test(name + ' exposes and emits numeric Opus kbps settings', async () => {
    const root = document.createElement('div'); document.body.append(root);
    let selected = 0;
    const receiveAudio = ref(false);
    const app = createApp({ render: () => h(component, {
      invite: '', fps: 60, bitrate: 20, rateControl: 'cbr', quality: 28, scale: 100,
      ...(name === 'invite' ? { running: false, supported: true }
        : { hosts: [], passkeys: [], accountId: null, busy: false, error: '' }),
      receiveAudio: receiveAudio.value,
      'onUpdate:receiveAudio': (value) => { receiveAudio.value = value; },
      'onUpdate:audioBitrate': (value) => { selected = value; },
    }) });
    app.mount(root);
    try {
      const input = root.querySelector('input[min="6"][max="510"]');
      const checkbox = root.querySelector('input[type=checkbox]');
      expect(input).not.toBe(null); expect(input.value).toBe('96');
      expect(checkbox.checked).toBe(false); expect(input.disabled).toBe(true);
      checkbox.click(); await nextTick();
      expect(receiveAudio.value).toBe(true); expect(input.disabled).toBe(false);
      input.value = '192'; input.dispatchEvent(new Event('input', { bubbles: true }));
      await nextTick(); expect(selected).toBe(192);
      checkbox.click(); await nextTick();
      expect(receiveAudio.value).toBe(false); expect(input.disabled).toBe(true);
    } finally { app.unmount(); root.remove(); }
  });
}
