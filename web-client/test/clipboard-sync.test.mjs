import { test } from 'vitest';
import assert from 'node:assert/strict';
import { ClipboardSynchronizer } from '../src/core/clipboard-sync.js';

function deferred() {
  let resolve;
  let reject;
  const promise = new Promise((ok, fail) => { resolve = ok; reject = fail; });
  return { promise, resolve, reject };
}

function clipboardFixture(testContext) {
  const clipboard = Object.assign(new EventTarget(), {
    onclipboardchange: null,
    text: 'initial local',
    async readText() { return this.text; },
    async writeText(text) { this.text = text; },
  });
  const document = Object.assign(new EventTarget(), {
    focused: true,
    hasFocus() { return this.focused; },
  });
  const window = new EventTarget();
  const sent = [];
  const sync = new ClipboardSynchronizer(
    (text) => { sent.push(text); return true; }, { clipboard, document, window },
  );
  testContext.onTestFinished?.(() => sync.stop());
  return { clipboard, document, window, sent, sync };
}

// Let all promise continuations from a simulated browser operation finish.
const settled = () => new Promise((resolve) => setImmediate(resolve));

test('resuming text sync after a file upload does not replace the remote file clipboard', async (t) => {
  const { clipboard, sent, sync } = clipboardFixture(t);
  sync.start();
  await settled();
  sync.stop();
  clipboard.text = 'local text already present when the remote file was published';
  await sync.rememberLocalText();
  sync.start();
  await settled();
  assert.deepEqual(sent, ['initial local']);
  clipboard.text = 'new text copied after the file upload';
  clipboard.dispatchEvent(new Event('clipboardchange'));
  await settled();
  assert.deepEqual(sent, ['initial local', 'new text copied after the file upload']);
});

test('restarting does not send an unfinished read from the previous lifecycle', async (t) => {
  const { clipboard, sent, sync } = clipboardFixture(t);
  const oldRead = deferred();
  clipboard.readText = () => oldRead.promise;
  sync.start();
  sync.stop();
  clipboard.readText = async () => 'current local';
  sync.start();
  oldRead.resolve('stale local');
  await settled();
  assert.deepEqual(sent, ['current local']);
});

test('remote writes are single-flight and keep only the latest pending text', async (t) => {
  const { clipboard, sent, sync, window } = clipboardFixture(t);
  const firstWrite = deferred();
  const writes = [];
  clipboard.writeText = async (text) => {
    writes.push(text);
    if (text === 'first') await firstWrite.promise;
    clipboard.text = text;
  };
  sync.start();
  await settled();
  const first = sync.receiveRemote('first');
  void sync.receiveRemote('middle');
  void sync.receiveRemote('last');
  window.dispatchEvent(new Event('focus'));
  firstWrite.resolve();
  assert.equal(await first, true);
  await settled();
  assert.deepEqual(writes, ['first', 'last']);
  assert.equal(clipboard.text, 'last');
  clipboard.dispatchEvent(new Event('clipboardchange'));
  await settled();
  assert.deepEqual(sent, ['initial local']);
});

test('remote clipboard can return to the last synced value while another write is pending', async (t) => {
  const { clipboard, sync } = clipboardFixture(t);
  const firstWrite = deferred();
  const writes = [];
  clipboard.writeText = async (text) => {
    writes.push(text);
    if (text === 'temporary') await firstWrite.promise;
    clipboard.text = text;
  };
  sync.start();
  await settled();
  const first = sync.receiveRemote('temporary');
  void sync.receiveRemote('initial local');
  firstWrite.resolve();
  await first;
  await settled();
  assert.deepEqual(writes, ['temporary', 'initial local']);
  assert.equal(clipboard.text, 'initial local');
});

test('unfocused and blocked writes still retry the most recent text on interaction', async (t) => {
  const { clipboard, document, sync, window } = clipboardFixture(t);
  const writes = [];
  const deniedWrite = deferred();
  clipboard.writeText = async (text) => {
    writes.push(text);
    if (writes.length === 1) await deniedWrite.promise;
    clipboard.text = text;
  };
  document.focused = false;
  sync.start();
  assert.equal(await sync.receiveRemote('older'), false);
  assert.equal(await sync.receiveRemote('latest'), false);
  assert.deepEqual(writes, []);
  document.focused = true;
  window.dispatchEvent(new Event('focus'));
  deniedWrite.reject(new Error('clipboard permission denied'));
  await settled();
  assert.deepEqual(writes, ['latest']);
  document.dispatchEvent(new Event('pointerdown'));
  await settled();
  assert.deepEqual(writes, ['latest', 'latest']);
  assert.equal(clipboard.text, 'latest');
});

test('stopping drops an enqueued remote write and invalidates the outstanding result', async (t) => {
  const { clipboard, sync, window } = clipboardFixture(t);
  const firstWrite = deferred();
  const writes = [];
  clipboard.writeText = async (text) => {
    writes.push(text);
    if (text === 'in flight') await firstWrite.promise;
    clipboard.text = text;
  };
  sync.start();
  await settled();
  const pending = sync.receiveRemote('in flight');
  void sync.receiveRemote('discard me');
  sync.stop();
  firstWrite.resolve();
  assert.equal(await pending, false);
  window.dispatchEvent(new Event('focus'));
  await settled();
  assert.deepEqual(writes, ['in flight']);
});
