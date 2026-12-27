import { test, expect } from 'vitest';
import { withOpusBitrate, opusBitrateFromSdp, validateOpusBitrate, opusPlaybackBitrate } from '../src/core/opus-sdp.js';
const video = 'm=video 9 UDP/TLS/RTP/SAVPF 111\r\na=rtpmap:111 H264/90000\r\na=fmtp:111 profile-level-id=42e01f\r\n';
const audio = 'm=audio 9 UDP/TLS/RTP/SAVPF 109 0\r\na=mid:audio\r\na=rtpmap:109 opus/48000/2\r\na=fmtp:109 minptime=10;useinbandfec=1;maxaveragebitrate=96000\r\n';
test('uses the offered Opus payload and preserves video and other parameters', () => {
  const changed = withOpusBitrate('v=0\r\n' + video + audio, 32);
  expect(changed).toContain(video);
  expect(changed).toContain('a=fmtp:109 minptime=10;useinbandfec=1;maxaveragebitrate=32000');
  expect(opusBitrateFromSdp(changed)).toBe(32000);
  expect(withOpusBitrate(changed, 192)).not.toContain('maxaveragebitrate=32000');
  expect(opusBitrateFromSdp(withOpusBitrate(changed, 192))).toBe(192000);
});
test('adds absent fmtp, supports LF input and range boundaries', () => {
  for (const kbps of [6, 96, 510]) {
    const sdp = withOpusBitrate('v=0\nm=audio 9 UDP/TLS/RTP/SAVPF 111\na=rtpmap:111 opus/48000/2\n', kbps);
    expect(opusBitrateFromSdp(sdp)).toBe(kbps * 1000);
    expect(sdp.endsWith('\r\n')).toBe(true);
  }
});
test('rejects invalid values before connecting and ignores removed audio media', () => {
  for (const value of [0, 5, 511, -1, 96.5, NaN, Infinity, '96', null]) {
    expect(() => validateOpusBitrate(value)).toThrow();
  }
  expect(() => withOpusBitrate(video, 96)).toThrow();
  expect(() => withOpusBitrate(audio.replace('m=audio 9 ', 'm=audio 0 '), 96)).toThrow();
  expect(opusBitrateFromSdp(video)).toBe(null);
});
test('only plays the offered, accepted Opus MID within the selected cap', () => {
  const answer = audio + 'a=sendonly\r\n';
  expect(opusPlaybackBitrate(answer + video, 'audio', 96)).toBe(96000);
  expect(opusPlaybackBitrate(withOpusBitrate(answer, 192), 'audio', 192)).toBe(192000);
  expect(opusPlaybackBitrate(answer, 'audio', 32)).toBe(null);
  expect(opusPlaybackBitrate(answer, null, 96)).toBe(null);
  expect(opusPlaybackBitrate(video, 'audio', 96)).toBe(null);
  for (const [from, to] of [
    ['m=audio 9 ', 'm=audio 0 '],
    ['a=mid:audio', 'a=mid:other'],
    ['a=sendonly', 'a=inactive'],
    ['a=sendonly', 'a=recvonly'],
    ['a=sendonly', 'a=sendrecv'],
    ['SAVPF 109 0', 'SAVPF 112 0'],
    ['opus/48000/2', 'opus/48000/1'],
    ['maxaveragebitrate=96000', 'maxaveragebitrate=96000;MAXAVERAGEBITRATE=32000'],
    ['maxaveragebitrate=96000', 'maxaveragebitrate=96x'],
    ['maxaveragebitrate=96000', 'stereo=1'],
  ]) expect(opusPlaybackBitrate(answer.replace(from, to), 'audio', 96), from).toBe(null);
});
