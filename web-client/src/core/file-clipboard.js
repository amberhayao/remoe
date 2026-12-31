export const FILE_MAGIC = 0x504c4346;
export const MAX_FILE_SIZE = 64 * 1024 * 1024;
export const FILE_CHUNK = 16 * 1024;
const encoder = new TextEncoder();
const decoder = new TextDecoder('utf-8', { fatal: true });
export function safeFileName(name) {
  return typeof name === 'string' && encoder.encode(name).length > 0 && encoder.encode(name).length <= 240 &&
    !/[\x00-\x1f\x7f<>:"/\\|?*]/u.test(name) && !/[. ]$/u.test(name) &&
    !/^(CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[0-9¹²³]|LPT[0-9¹²³]) *(\.|$)/iu.test(name);
}
export function encodeFileMessage({ kind, id, size, offset = 0 }, payload = new Uint8Array()) {
  const bytes = new Uint8Array(36 + payload.length);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, FILE_MAGIC, true); view.setUint16(4, 1, true); view.setUint16(6, 36, true);
  view.setUint32(8, kind, true); view.setUint32(12, id, true);
  view.setBigUint64(16, BigInt(size), true); view.setBigUint64(24, BigInt(offset), true);
  view.setUint32(32, payload.length, true); bytes.set(payload, 36);
  return bytes;
}
export function decodeFileMessage(bytes) {
  if (bytes.length < 36) throw new Error('文件帧不完整');
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const kind = view.getUint32(8, true), id = view.getUint32(12, true);
  const size = Number(view.getBigUint64(16, true)), offset = Number(view.getBigUint64(24, true));
  const length = view.getUint32(32, true);
  if (view.getUint32(0, true) !== FILE_MAGIC || view.getUint16(4, true) !== 1 ||
      view.getUint16(6, true) !== 36 || !id || size > MAX_FILE_SIZE || offset > size ||
      kind < 1 || kind > 6 || length > FILE_CHUNK || bytes.length !== 36 + length) throw new Error('无效文件帧');
  return { kind, id, size, offset, payload: bytes.subarray(36) };
}
export class FileClipboardReceiver {
  #pending = null;
  reset() { this.#pending = null; }
  receive(bytes) {
    try {
      const h = decodeFileMessage(bytes);
      if (h.kind === 4) {
        if (h.payload.length) throw new Error('无效文件取消帧');
        this.reset();
        return null;
      }
      if (h.kind === 1) {
        const name = decoder.decode(h.payload);
        if (h.offset || !safeFileName(name)) throw new Error('无效文件名');
        this.#pending = { id: h.id, size: h.size, offset: 0, name, chunks: [] };
        return null;
      }
      const p = this.#pending;
      if (!p || h.id !== p.id || h.size !== p.size || h.offset !== p.offset) throw new Error('文件分块顺序错误');
      if (h.kind === 2) {
        if (!h.payload.length || h.payload.length > p.size - p.offset) throw new Error('文件分块长度错误');
        p.chunks.push(h.payload.slice()); p.offset += h.payload.length;
        return null;
      }
      if (h.kind !== 3 || h.payload.length || p.offset !== p.size) throw new Error('文件接收不完整');
      const result = { name: p.name, blob: new Blob(p.chunks, { type: 'application/octet-stream' }) };
      this.reset(); return result;
    } catch (error) { this.reset(); throw error; }
  }
}
// Send bounded chunks and yield for input/video; reject on disconnect or a stalled queue.
export async function sendClipboardFile(channel, file, id, onProgress = () => {}, active = () => true) {
  if (!safeFileName(file.name) || file.size > MAX_FILE_SIZE) throw new Error('仅支持安全文件名的单个文件，最大 64 MiB');
  let began = false;
  const send = async (kind, offset, payload) => {
    const deadline = Date.now() + 30_000;
    while (channel.bufferedAmount > 256 * 1024) {
      if (!active() || channel.readyState !== 'open') throw new Error('文件传输已取消或断开');
      if (Date.now() > deadline) throw new Error('文件传输超时');
      await new Promise(resolve => setTimeout(resolve, 10));
    }
    if (!active() || channel.readyState !== 'open') throw new Error('文件传输已取消或断开');
    channel.send(encodeFileMessage({ kind, id, size: file.size, offset }, payload));
    if (kind === 1) began = true;
  };
  try {
    await send(1, 0, encoder.encode(file.name));
    // Read a larger disk batch, but retain 16 KiB compatible wire frames.
    // Yield by time budget, not after every 64 KiB (nested timers can clamp to
    // 4 ms). Report UI progress at most 10 times/sec, rather than per chunk.
    let lastYield = performance.now(), lastProgress = 0;
    for (let batch = 0; batch < file.size; batch += 1024 * 1024) {
      const data = new Uint8Array(await file.slice(batch, batch + 1024 * 1024).arrayBuffer());
      for (let local = 0; local < data.length; local += FILE_CHUNK) {
        const payload = data.subarray(local, local + FILE_CHUNK);
        const offset = batch + local;
        await send(2, offset, payload);
        const now = performance.now();
        if (now - lastProgress >= 100 || offset + payload.length === file.size) {
          onProgress(Math.round((offset + payload.length) / file.size * 100)); lastProgress = now;
        }
        if (now - lastYield >= 8) {
          await new Promise(resolve => setTimeout(resolve, 0)); lastYield = performance.now();
        }
      }
    }
    await send(3, file.size);
  } catch (error) {
    if (began && active() && channel.readyState === 'open') {
      try { channel.send(encodeFileMessage({ kind: 4, id, size: file.size })); } catch { /* keep the original error */ }
    }
    throw error;
  }
}
