import { connectHost, getAccount, hostBusyMessage, takeoverHost, TakeoverRequestError, takeoverRetryMessage, type AccountState } from './api';

export interface ManagedLogin {
  // Object identity represents a login as observed by this page, not just the account ID.
  readonly accountId: string;
}

export interface TakeoverPrompt {
  readonly hostName: string;
  readonly receiveAudio: boolean;
}

interface ManagedAttempt extends TakeoverPrompt {
  readonly audioBitrateKbps: number;
  readonly hostId: string;
  readonly login: ManagedLogin;
}

interface RemoteWindow {
  readonly closed: boolean;
  close(): void;
}

export function createManagedHostConnection<Popup extends RemoteWindow>(options: {
  currentLogin(): ManagedLogin | null;
  canConfirmTakeover?(hostId: string, current?: AccountState): boolean;
  openWindow(): Popup | null;
  launchWindow(popup: Popup, invite: string, receiveAudio: boolean, audioBitrateKbps: number): void;
}) {
  let pending: (ManagedAttempt & { takeoverId: string }) | null = null;
  let inFlight = false;

  function openPopup() {
    const popup = options.openWindow();
    if (!popup) throw new Error('浏览器阻止了远程窗口，请允许本站弹出窗口后重试');
    return popup;
  }

  async function start(attempt: ManagedAttempt): Promise<TakeoverPrompt | undefined> {
    if (inFlight || pending) return;
    if (options.currentLogin() !== attempt.login) throw new Error('登录已变化，请重新点击连接重试。');
    const popup = openPopup();
    inFlight = true;
    try {
      const response = await connectHost(attempt.hostId, 'manual');
      if (options.currentLogin() !== attempt.login) throw new Error('登录已变化，请重新点击连接重试。');
      if (popup.closed) return;
      if (response.kind === 'confirm-takeover') {
        if (options.canConfirmTakeover?.(attempt.hostId) === false) throw new Error(hostBusyMessage);
        popup.close();
        pending = { ...attempt, takeoverId: response.takeoverId };
        // The UI gets only display data. The one-time ID stays in this closure.
        return { hostName: attempt.hostName, receiveAudio: attempt.receiveAudio };
      }
      options.launchWindow(popup, response.invite, attempt.receiveAudio, attempt.audioBitrateKbps);
    } catch (error) {
      popup.close();
      throw error;
    } finally {
      inFlight = false;
    }
  }

  function cancel() {
    pending = null;
  }

  async function confirm() {
    const attempt = pending;
    pending = null; // Consume before opening a window or starting any I/O.
    if (!attempt) return;
    if (options.currentLogin() !== attempt.login) throw new Error(takeoverRetryMessage);
    const popup = openPopup(); // Still in the confirmation button's user activation.
    inFlight = true;
    try {
      // Detect account changes from another tab. The server also binds the ID to the exact login.
      const current = await getAccount();
      if (popup.closed || options.currentLogin() !== attempt.login ||
          !current.authenticated || current.accountId !== attempt.login.accountId ||
          options.canConfirmTakeover?.(attempt.hostId, current) === false) {
        throw new Error(takeoverRetryMessage);
      }
      const invite = await takeoverHost(attempt.hostId, attempt.takeoverId);
      if (popup.closed || options.currentLogin() !== attempt.login) throw new Error(takeoverRetryMessage);
      options.launchWindow(popup, invite, attempt.receiveAudio, attempt.audioBitrateKbps);
    } catch (error) {
      popup.close();
      if (error instanceof TakeoverRequestError) throw error;
      throw new Error(takeoverRetryMessage);
    } finally {
      inFlight = false;
    }
  }

  return { start, cancel, confirm };
}
