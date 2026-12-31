import { test } from 'vitest';
import assert from 'node:assert/strict';
import { FileClipboardReceiver, encodeFileMessage, decodeFileMessage, sendClipboardFile, safeFileName, MAX_FILE_SIZE } from '../src/core/file-clipboard.js';
const text = new TextEncoder();
const frame = (kind, size, offset = 0, payload = new Uint8Array(), id = 7) => encodeFileMessage({kind, id, size, offset}, payload);
test('rejects unsafe names and permits unicode filenames', () => {
  for (const name of ['', '.', '..', '../x', 'a/b', 'x\\y', 'x:ads', 'CON.txt', 'LPT1', 'COM¹.txt', 'a.', 'a ', 'x\0', 'a'.repeat(241)]) assert.equal(safeFileName(name), false, name);
  assert.equal(safeFileName('中文-🚀.bin'), true);
});
test('wire layout matches native packed 36-byte little endian header', () => {
  const bytes = frame(1, 3, 0, text.encode('x'));
  assert.deepEqual([...bytes.slice(0,16)], [70,67,76,80,1,0,36,0,1,0,0,0,7,0,0,0]);
  assert.equal(bytes[16],3); assert.equal(bytes[32],1);
});
test('transfers empty, binary and chunk boundary files with exact content', async () => {
  for (const size of [0,1,16384,50003]) {
    const data = Uint8Array.from({length:size}, (_, i) => i*31 % 256);
    const file = new Blob([data]); file.name = '中文.bin';
    const receiver = new FileClipboardReceiver(); let result; let frames = 0;
    await sendClipboardFile({readyState:'open', bufferedAmount:0, send(bytes) {
      ++frames; assert.ok(bytes.length <= 16420); const r = receiver.receive(bytes); if (r) result=r;
    }}, file, 7);
    assert.ok(frames >= 2); assert.equal(result.name, file.name);
    assert.deepEqual(new Uint8Array(await result.blob.arrayBuffer()), data);
  }
});
test('rejects malformed headers, oversized files and traversal', () => {
  assert.throws(() => decodeFileMessage(new Uint8Array(35)));
  assert.throws(() => decodeFileMessage(frame(1, MAX_FILE_SIZE+1)));
  assert.throws(() => new FileClipboardReceiver().receive(frame(1,0,0,text.encode('../x'))));
  const bad=frame(1,0); bad[4]=2; assert.throws(() => decodeFileMessage(bad));
});
test('never publishes incomplete, reordered, overlong or cancelled files', () => {
  for (const chunk of [frame(3,2,0), frame(2,2,1,new Uint8Array([1])), frame(2,2,0,new Uint8Array([1,2,3]))]) {
    const r=new FileClipboardReceiver(); r.receive(frame(1,2,0,text.encode('a.bin')));
    assert.throws(() => r.receive(chunk)); assert.throws(() => r.receive(frame(3,2,2)));
  }
  const r=new FileClipboardReceiver(); r.receive(frame(1,2,0,text.encode('a.bin')));
  assert.equal(r.receive(frame(4,2)),null); assert.throws(() => r.receive(frame(3,2,2)));
});
test('disconnect and invalid input reject without sending file contents', async () => {
  const file=new Blob(['a']); file.name='a.txt';
  await assert.rejects(sendClipboardFile({readyState:'closed',bufferedAmount:0}, file, 1));
  file.name='CON'; await assert.rejects(sendClipboardFile({readyState:'open',bufferedAmount:0}, file, 1));
});
test('a failed disk read cancels the active FCLP upload, never a stopped one', async () => {
  for (const stopped of [false, true]) {
    let active = true;
    const fail = new Error('test read failure');
    const file = { name: 'a.txt', size: 1, slice: () => ({ arrayBuffer: async () => {
      if (stopped) active = false;
      throw fail;
    } }) };
    const frames = [];
    await assert.rejects(sendClipboardFile({ readyState: 'open', bufferedAmount: 0,
      send: bytes => frames.push(decodeFileMessage(bytes).kind),
    }, file, 1, () => {}, () => active), error => error === fail);
    assert.deepEqual(frames, stopped ? [1] : [1, 4]);
  }
});

test('backpressure yields until queued bytes drain', async () => {
  const file=new Blob(['bytes']); file.name='a.txt'; let frames=0;
  const channel={readyState:'open',bufferedAmount:300000,send(){++frames;}};
  setTimeout(() => { assert.equal(frames,0); channel.bufferedAmount=0; },20);
  await sendClipboardFile(channel,file,1); assert.equal(frames,3);
});
