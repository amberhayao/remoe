const defaultPollInterval = 1_000;

export class ClipboardSynchronizer {
  #send;
  #clipboard;
  #document;
  #window;
  #pollInterval;
  #timer = null;
  #started = false;
  #readBlocked = false;
  #readInFlight = null;
  #writeInFlight = false;
  #lifecycle = 0;
  #generation = 0;
  #lastText = null;
  #pendingRemoteText = null;

  constructor(send, options = {}) {
    this.#send = send;
    this.#clipboard = options.clipboard ?? globalThis.navigator?.clipboard;
    this.#document = options.document ?? globalThis.document;
    this.#window = options.window ?? globalThis.window;
    this.#pollInterval = options.pollInterval ?? defaultPollInterval;
  }

  start() {
    if (this.#started || !this.#clipboard) return;
    this.#started = true;
    this.#window.addEventListener('focus', this.#handleOpportunity);
    this.#document.addEventListener('pointerdown', this.#handleInteraction, true);
    if ('onclipboardchange' in this.#clipboard) {
      this.#clipboard.addEventListener('clipboardchange', this.#handleClipboardChange);
    } else {
      this.#timer = this.#window.setInterval(() => {
        if (!this.#readBlocked && this.#document.hasFocus()) void this.syncLocal();
      }, this.#pollInterval);
    }
    void this.syncLocal();
  }

  stop() {
    if (!this.#started) return;
    this.#started = false;
    this.#lifecycle += 1;
    this.#generation += 1;
    this.#readInFlight = null;
    this.#pendingRemoteText = null;
    this.#window.removeEventListener('focus', this.#handleOpportunity);
    this.#document.removeEventListener('pointerdown', this.#handleInteraction, true);
    this.#clipboard?.removeEventListener?.('clipboardchange', this.#handleClipboardChange);
    if (this.#timer !== null) this.#window.clearInterval(this.#timer);
    this.#timer = null;
  }

  // After a file upload, treat the existing local text as a baseline; do not overwrite the remote file clipboard.
  async rememberLocalText() {
    if (this.#started || !this.#clipboard?.readText) return;
    const lifecycle = this.#lifecycle;
    try {
      const text = await this.#clipboard.readText();
      if (!this.#started && lifecycle === this.#lifecycle) this.#lastText = text;
    } catch { /* clipboard permissions may be unavailable */ }
  }

  async syncLocal() {
    if (!this.#started || this.#readInFlight || this.#pendingRemoteText !== null ||
        !this.#document.hasFocus() || !this.#clipboard?.readText) return false;
    const read = {};
    this.#readInFlight = read;
    const generation = this.#generation;
    try {
      const text = await this.#clipboard.readText();
      if (!this.#started || generation !== this.#generation) return false;
      this.#readBlocked = false;
      if (text === this.#lastText) return false;
      if (!this.#send(text)) return false;
      this.#lastText = text;
      return true;
    } catch {
      if (this.#started && generation === this.#generation) this.#readBlocked = true;
      return false;
    } finally {
      if (this.#readInFlight === read) this.#readInFlight = null;
    }
  }

  async receiveRemote(text) {
    if (!this.#started || (this.#pendingRemoteText === null && text === this.#lastText)) return false;
    if (text === this.#pendingRemoteText) return this.#flushRemote();
    this.#generation += 1;
    this.#pendingRemoteText = text;
    return this.#flushRemote();
  }

  async #flushRemote() {
    const text = this.#pendingRemoteText;
    if (!this.#started || this.#writeInFlight || text === null ||
        !this.#document.hasFocus() || !this.#clipboard?.writeText) return false;
    const lifecycle = this.#lifecycle;
    this.#writeInFlight = true;
    try {
      await this.#clipboard.writeText(text);
      if (!this.#started || lifecycle !== this.#lifecycle) return false;
      if (this.#pendingRemoteText === text) this.#pendingRemoteText = null;
      this.#lastText = text;
      return true;
    } catch {
      return false;
    } finally {
      this.#writeInFlight = false;
      // A newer text may have arrived while Chromium or another browser handled the write.
      // Do not retry an unchanged, denied write until the next focus/interaction.
      if (this.#pendingRemoteText !== null &&
          (this.#pendingRemoteText !== text || this.#lifecycle !== lifecycle)) {
        void this.#flushRemote();
      }
    }
  }

  #handleClipboardChange = () => {
    if (this.#pendingRemoteText === null) void this.syncLocal();
  };

  #handleOpportunity = () => {
    this.#readBlocked = false;
    if (this.#pendingRemoteText !== null) void this.#flushRemote();
    else void this.syncLocal();
  };

  #handleInteraction = () => {
    this.#handleOpportunity();
  };
}
