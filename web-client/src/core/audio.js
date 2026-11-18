// Let the browser's WebRTC jitter buffer/Opus decoder render audio. Never
// route these packets through the video DataChannel or WebCodecs video queue.
export class RemoteAudioPlayer {
  #audio;
  #track = null;
  #target;
  #blocked;
  #unlock;
  #stopped = false;
  constructor(onBlocked = () => {}, target = globalThis.document, audio = null) {
    this.#target = target;
    this.#audio = audio ?? target.createElement('audio');
    this.#audio.autoplay = true;
    this.#audio.playsInline = true;
    this.#blocked = onBlocked;
    this.#unlock = () => { if (this.#track) void this.play(); };
    target.addEventListener('pointerdown', this.#unlock);
    target.addEventListener('keydown', this.#unlock);
  }
  attach(track) {
    if (this.#stopped || track.kind !== 'audio') return;
    if (this.#track === track) return;
    this.#track?.stop();
    this.#track = track;
    this.#audio.srcObject = new MediaStream([track]);
    void this.play();
  }
  async play() {
    if (this.#stopped) return false;
    try { await this.#audio.play(); return !this.#stopped; }
    catch { if (!this.#stopped) this.#blocked(); return false; }
  }
  stop() {
    if (this.#stopped) return;
    this.#stopped = true;
    this.#target.removeEventListener('pointerdown', this.#unlock);
    this.#target.removeEventListener('keydown', this.#unlock);
    this.#audio.pause();
    this.#audio.srcObject = null;
    this.#track?.stop();
    this.#track = null;
  }
}
