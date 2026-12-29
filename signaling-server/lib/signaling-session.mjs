function peerRole(role) {
  return role === 'host' ? 'client' : 'host';
}

// Shared by the managed host and invitation sockets; no listener or timers here.
export function createSignalingSessionHandlers({
  sessions, openState, enqueueFor, discardPendingFor, removeSession, onManagedClientDisconnect,
}) {
  function isCurrentPeer(socket, session, role) {
    return sessions.get(session.id) === session && session[role] === socket;
  }

  function relayMessage(socket, session, role, message, isBinary) {
    if (!isCurrentPeer(socket, session, role)) return;
    session.lastActivity = Date.now();
    if (!isBinary) {
      socket.close(1003, 'Binary signaling messages required');
      return;
    }
    const destinationRole = peerRole(role);
    const destination = session[destinationRole];
    if (destination?.readyState === openState) {
      destination.send(message, { binary: true });
    } else if (!enqueueFor(session, destinationRole, message)) {
      socket.close(1009, 'Pending signaling limit exceeded');
    }
  }

  function disconnectManagedHost(session) {
    onManagedClientDisconnect(session);
    session.host?.close(4001, 'Client disconnected');
  }

  function closeSignalPeer(socket, session, role) {
    // A retired invitation may still reference the host socket of its successor.
    if (!isCurrentPeer(socket, session, role)) return;
    session[role] = null;
    discardPendingFor(session, peerRole(role));
    if (role === 'host') {
      session.client?.close(4001, 'Invite expired');
      removeSession(session);
    } else if (session.managedHostId) {
      disconnectManagedHost(session);
      removeSession(session);
    } else if (!session.host) {
      removeSession(session);
    }
  }

  function expireIdleSession(session) {
    // Preserve disconnect semantics without relying on a retired client's late close.
    const { client, host, managedHostId } = session;
    removeSession(session);
    client?.terminate();
    if (!managedHostId) host?.terminate();
    else if (client) disconnectManagedHost(session);
  }

  return { relayMessage, closeSignalPeer, expireIdleSession };
}
