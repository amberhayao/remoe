import { test, expect, vi } from 'vitest';
import { RemoteAudioPlayer } from '../src/core/audio.js';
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
test('late autoplay rejection after stop does not change session status', async () => {
  const { player, audio, blocked } = fixture();
  let reject;
  audio.play.mockReturnValue(new Promise((_r, r) => { reject = r; }));
  player.attach({ kind: 'audio', stop: vi.fn() }); player.stop(); reject(new Error('stopped'));
  await Promise.resolve(); expect(blocked).not.toHaveBeenCalled();
  vi.unstubAllGlobals();
});
