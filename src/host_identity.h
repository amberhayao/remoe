#pragma once

#include "webrtc_websocket_signaling.h"

#include <optional>
#include <string>

namespace remoe {

// Reads the Host identity. Machine scope first, legacy user scope as a fallback,
// so an installation paired before the machine-scope change keeps its binding.
std::optional<ManagedHostIdentity> load_host_identity();

// Writes the identity to the MACHINE-scoped location, encrypted with
// CRYPTPROTECT_LOCAL_MACHINE so the LocalSystem service worker can read it.
void save_host_identity(const ManagedHostIdentity& identity);

// Copies whatever load_host_identity() finds into the machine-scoped location and
// leaves the old file where it is. This is the one-time step that lets the SYSTEM
// worker (the shape Windows requires for lock-screen access) authenticate with the
// SAME binding the user host already has, instead of falling back to pairing -
// a pairing code printed into a service with no console, i.e. a host that can
// never connect.
//
// It is a separate, explicit call rather than something save_host_identity does
// automatically: re-encrypting a credential and moving the file that decides which
// server this machine belongs to (iron rule 157) is not something to do behind the
// operator's back on some ordinary start.
//
// Returns a human-readable result and sets `ok`. Never throws for the expected
// cases (no identity, wrong scope); those are reported through the message.
bool migrate_host_identity_to_machine_scope(std::string& message);

// Where each location is, for diagnostics. Empty when it cannot be resolved.
std::string machine_identity_path_for_log();
std::string legacy_identity_path_for_log();

} // namespace remoe
