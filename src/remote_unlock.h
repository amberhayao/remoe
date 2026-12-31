#pragma once

// Remote unlock: the Windows credential used to drive an RDP session on this machine.
//
// HISTORY
// -------
// This file started life as the credential store for the (abandoned) Credential Provider
// approach, archived at tools/archive/remote-unlock-20261023/. That implementation validated
// with LogonUserW(user, ".", ...) and could only hand the credential FILE to a provider; it
// could never read the pair back, because the provider was the reader.
//
// The 2026-10-25 RDP approach (remoe-RDP远程解锁-实施方案.md) needs the opposite: the host
// itself launches `mstsc` against 127.0.0.1, so the host must be able to retrieve the plaintext
// user/password pair. That is what `load_remote_unlock_credential` adds.
//
// Security properties are unchanged and deliberate:
//
//   * never logged, never written in plaintext;
//   * DPAPI LOCAL_MACHINE scope, file ACL SYSTEM + Administrators only;
//     => readable by the service (SYSTEM) and by Administrators, not by other local users;
//   * the password is decrypted only on the unlock path, held in memory for the lifetime of one
//     mstsc launch, and never persisted elsewhere.
//
// ★ WHAT THIS COSTS. Storing the account password machine-wide means anyone who can run code as
//   SYSTEM/Administrator here can recover it. That is the price of a fully automatic unlock, and
//   it is why the half-automatic path (the user runs _unlock-to-console.bat by hand, with no
//   credential stored at all) remains supported.

#include <string>
#include <string_view>

namespace remoe {

struct RemoteUnlockCredential {
    std::string user;
    std::string password;
};

// Stores (with `clear`, removes) the credential. Returns false when the write fails.
bool store_remote_unlock_credential(std::string_view user, std::string_view password);
bool clear_remote_unlock_credential();
bool remote_unlock_credential_present();

// ★ Added for the RDP path: decrypts the stored credential.
//
// Returns false when nothing is stored or the blob cannot be decrypted (for example after the
// machine SID changed, which invalidates the DPAPI machine key). The caller must treat false as
// "ask the user for the password again", never as "retry forever".
bool load_remote_unlock_credential(RemoteUnlockCredential& out);

// Checks the credential with LogonUser without creating an interactive session.
//
// ★ Microsoft accounts: `user` may be the plain e-mail (user@example.invalid), the
//   "MicrosoftAccount\\<e-mail>" form, or the local name ("amber"). The first is what a person
//   types; the second is what RDP wants. `normalize_unlock_user` converts between them.
//
// ★ PINs cannot be used: they are Windows Hello/NGC secrets tied to the TPM and LogonUser has no
//   PIN form. Measured 2026-10-23: this account's PIN was rejected with error 1326.
bool validate_remote_unlock_credential(std::string_view user, std::string_view password);

// Turns what a person types into the form RDP/LogonUser want:
//
//   "user@example.invalid"                  -> "MicrosoftAccount\\user@example.invalid"
//   "MicrosoftAccount\\user@example.invalid" -> unchanged
//   "DESKTOP-CT9J3NG\\amber"             -> unchanged
//   "amber"                             -> unchanged (a plain local name)
//
// Detects a Microsoft account by '@', which a local account name may not contain.
std::string normalize_unlock_user(std::string_view user);

}  // namespace remoe
