// Audio uses the browser's WebRTC jitter buffer and Opus decoder, not the video queue.
export function offerPairedAudio(peer) {
  let opus;
  try {
    opus = globalThis.RTCRtpReceiver?.getCapabilities?.('audio')?.codecs?.filter(({ mimeType }) =>
      mimeType.toLowerCase() === 'audio/opus');
  } catch { return null; }
  if (!opus?.length) return null;
  let transceiver;
  try { transceiver = peer.addTransceiver('audio', { direction: 'recvonly' }); }
  catch { return null; }
  // If preferences are unavailable, the paired Host still selects only Opus.
  try { transceiver.setCodecPreferences?.(opus); } catch { /* optional browser API */ }
  return transceiver;
}

export function acceptsPairedAudio(sdp, mid) {
  const sections = sdp.split(/\r?\n(?=m=)/u).filter((section) => section.startsWith('m=audio '));
  if (sections.length !== 1 || mid === null) return false;
  const [media, ...attributes] = sections[0].split(/\r?\n/u);
  const [, port, , ...payloads] = media.split(/ +/u);
  if (!/^\d+$/u.test(port) || Number(port) < 1 || Number(port) > 65535) return false;
  const mids = attributes.filter((line) => line.startsWith('a=mid:'));
  const directions = attributes.filter((line) => /^a=(sendonly|recvonly|sendrecv|inactive)$/u.test(line));
  return mids.length === 1 && mids[0] === `a=mid:${mid}` &&
    directions.length === 1 && directions[0] === 'a=sendonly' &&
    payloads.length === 1 && /^\d{1,3}$/u.test(payloads[0]) && Number(payloads[0]) <= 127 &&
    attributes.some((line) => line.toLowerCase() === `a=rtpmap:${payloads[0]} opus/48000/2`);
}

export class PairedAudioPlayer {
  #onState;
  #accepted = false;
  #closed = false;
  #blocked = false;
  #audio = null;
  #track = null;
  #ended = () => this.#finish('ended');

  constructor(onState) { this.#onState = onState; }

  attach(track) {
    if (this.#track === track) return;
    if (this.#closed || this.#track) { track.stop(); return; }
    if (track.readyState === 'ended') { this.#finish('ended'); return; }
    this.#track = track;
    track.addEventListener('ended', this.#ended);
    this.#start();
  }

  settle(accepted) {
    if (this.#closed) return;
    if (!accepted) { this.#finish('rejected'); return; }
    this.#accepted = true;
    this.#start();
  }

  #start() {
    if (!this.#accepted || !this.#track || this.#audio) return;
    try {
      this.#audio = document.createElement('audio');
      this.#audio.onerror = () => this.#finish('failed');
      this.#audio.srcObject = new MediaStream([this.#track]);
    } catch { this.#finish('failed'); return; }
    void this.#play();
  }

  async #play() {
    this.#blocked = false;
    try { await this.#audio.play(); }
    catch (error) {
      if (this.#closed) return;
      if (error?.name === 'NotAllowedError') {
        this.#blocked = true;
        this.#onState('blocked');
      } else this.#finish('failed');
      return;
    }
    if (!this.#closed) this.#onState('playing');
  }

  resume() {
    // Keep play() inside the explicit click's user activation. No global input retry.
    if (this.#blocked && !this.#closed) void this.#play();
  }

  #finish(state) {
    if (this.#closed) return;
    this.stop();
    this.#onState(state);
  }

  stop() {
    if (this.#closed) return;
    this.#closed = true;
    if (this.#audio) {
      this.#audio.onerror = null;
      this.#audio.pause();
      this.#audio.srcObject = null;
      this.#audio = null;
    }
    this.#track?.removeEventListener('ended', this.#ended);
    this.#track?.stop();
    this.#track = null;
  }
}
