import { test, expect, vi } from 'vitest';
import { RemoteAudioPlayer } from '../src/core/audio.js';
import { RemoeBrowserClient } from '../src/core/remoe-client.js';
import { encodeSignal, SIGNAL_TYPE } from '../src/core/protocol.js';
function fixture() {
  const handlers = new Map();
  const target = {
    addEventListener: (name, fn) => handlers.set(name, fn),
    removeEventListener: (name) => handlers.delete(name),
  };
  const audio = { play: vi.fn().mockResolvedValue(undefined), pause: vi.fn(), srcObject: null };
  vi.stubGlobal('MediaStream', class { constructor(tracks) { this.tracks = tracks; } });
  const blocked = vi.fn();
  const player = new RemoteAudioPlayer(blocked, target, audio);
  return { player, handlers, audio, blocked };
}
test('attaches Opus WebRTC audio independently and cleans resources on stop', async () => {
  const { player, handlers, audio } = fixture();
  const track = { kind: 'audio', stop: vi.fn() };
  player.attach({ kind: 'video' }); expect(audio.srcObject).toBe(null);
  player.attach(track); await Promise.resolve();
  expect(audio.srcObject.tracks).toEqual([track]);
  expect(audio.play).toHaveBeenCalledTimes(1);
  player.attach(track); expect(audio.play).toHaveBeenCalledTimes(1);
  player.stop(); player.stop();
  expect(track.stop).toHaveBeenCalledTimes(1);
  expect(audio.pause).toHaveBeenCalledTimes(1);
  expect(audio.srcObject).toBe(null); expect(handlers.size).toBe(0);
  expect(await player.play()).toBe(false);
  vi.unstubAllGlobals();
});
test('autoplay denial is nonfatal and retries on a user gesture', async () => {
  const { player, handlers, audio, blocked } = fixture();
  audio.play.mockRejectedValueOnce(new Error('NotAllowedError'));
  player.attach({ kind: 'audio', stop: vi.fn() });
  await Promise.resolve(); await Promise.resolve();
  expect(blocked).toHaveBeenCalledTimes(1);
  handlers.get('pointerdown')(); await Promise.resolve();
  expect(audio.play).toHaveBeenCalledTimes(2);
  player.stop(); vi.unstubAllGlobals();
});
test.each([
  ['not selected', false, true, false],
  ['no local Opus', true, false, false],
  ['older host rejected the track', true, true, false],
  ['selected Opus', true, true, true],
])('%s gates the audio offer and playback without stopping the session', async (_name, receiveAudio, supported, accepts) => {
  const video = 'v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 96\r\na=mid:video\r\n';
  const opus = 'm=audio 9 UDP/TLS/RTP/SAVPF 111\r\na=mid:audio\r\na=rtpmap:111 opus/48000/2\r\n';
  const track = { kind: 'audio', stop: vi.fn() };
  const device = { play: vi.fn().mockResolvedValue(), pause: vi.fn(), srcObject: null };
  const document = { createElement: vi.fn(() => device), addEventListener() {}, removeEventListener() {} };
  const onAudioBitrate = vi.fn(), onError = vi.fn();
  let socket, peer;
  vi.stubGlobal('document', document);
  vi.stubGlobal('isSecureContext', true);
  vi.stubGlobal('VideoDecoder', class {});
  vi.stubGlobal('MediaStream', class { constructor(tracks) { this.tracks = tracks; } });
  vi.stubGlobal('WebSocket', class {
    static OPEN = 1;
    readyState = 1;
    constructor() { socket = this; }
    send() {}
    close() {}
  });
  vi.stubGlobal('RTCRtpReceiver', { getCapabilities: (kind) => ({
    codecs: kind === 'audio' && supported ? [{ mimeType: 'audio/opus' }] : [],
  }) });
  vi.stubGlobal('RTCPeerConnection', class {
    constructor() { peer = this; this.addTransceiver = vi.fn(this.addTransceiver); }
    addTransceiver(kind) {
      const transceiver = { mid: kind, setCodecPreferences() {} };
      if (kind === 'audio') this.audio = transceiver;
      return transceiver;
    }
    createDataChannel() { return { close() {} }; }
    async createOffer() { return { type: 'offer', sdp: video + (this.audio ? opus + 'a=recvonly\r\n' : '') }; }
    async setLocalDescription(offer) { this.offer = offer.sdp; }
    async setRemoteDescription() { this.ontrack({ track, transceiver: this.audio }); }
    close() {}
  });
  const client = new RemoeBrowserClient({ websocket: 'mock:', stun: 'mock:' },
    { receiveAudio, audioBitrateKbps: 192 }, { onAudioBitrate, onError });
  try {
    const connection = client.connect();
    socket.onmessage({ data: 'registered' });
    await connection;
    const offered = receiveAudio && supported;
    if (offered) {
      expect(peer.addTransceiver).toHaveBeenCalledWith('audio', { direction: 'recvonly' });
      expect(peer.offer).toContain('maxaveragebitrate=192000');
    } else {
      expect(peer.addTransceiver).not.toHaveBeenCalledWith('audio', expect.anything());
      expect(peer.offer).not.toContain('m=audio');
    }
    expect(document.createElement).not.toHaveBeenCalled();
    const answer = video + (accepts ? opus + 'a=sendonly\r\na=fmtp:111 maxaveragebitrate=192000\r\n'
      : offered ? opus.replace('m=audio 9', 'm=audio 0') + 'a=inactive\r\n' : '');
    socket.onmessage({ data: encodeSignal(SIGNAL_TYPE.description, answer, 'answer') });
    await vi.waitFor(() => expect(onAudioBitrate).toHaveBeenCalledWith(accepts ? 192000 : null));
    expect(onError).not.toHaveBeenCalled();
    expect(device.play).toHaveBeenCalledTimes(accepts ? 1 : 0);
  } finally {
    client.stop();
    vi.unstubAllGlobals();
  }
});

test('late autoplay rejection after stop does not change session status', async () => {
  const { player, audio, blocked } = fixture();
  let reject;
  audio.play.mockReturnValue(new Promise((_r, r) => { reject = r; }));
  player.attach({ kind: 'audio', stop: vi.fn() }); player.stop(); reject(new Error('stopped'));
  await Promise.resolve(); expect(blocked).not.toHaveBeenCalled();
  vi.unstubAllGlobals();
});
