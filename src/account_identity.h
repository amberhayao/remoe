#pragma once

// What account is this machine logged in as, in the form the RDP client needs.
//
// WHY THIS IS NOT JUST GetUserName()
// ----------------------------------
// On a Windows machine signed in with a Microsoft account there are TWO names for the same
// person, and they are not interchangeable:
//
//   local name    : amber                  <- GetUserName / WindowsIdentity.Name
//   Microsoft     : user@example.invalid       <- what actually authenticates
//
// RDP and LogonUser take the Microsoft form. Measured on this machine 2026-10-25:
// LogonUserW(L"amber", L".", <correct password>) fails with 1326 (ERROR_LOGON_FAILURE) because
// the local account has no usable password of its own - the credential lives in the cloud.
//
// So the client's unlock panel must be pre-filled with the e-mail, not the local name. This
// module derives it, with the local name as a fallback for machines that really do use a local
// account.
//
// ★ The e-mail is read from HKCU because that is where Windows stores it, which means this only
//   works from the interactive user's context. The host's worker runs as SYSTEM in the
//   interactive session, so HKCU is the logged-on user's hive - verified on this machine.

#include <string>

namespace remoe {

struct AccountIdentity {
    // What to pre-fill in the unlock panel: the Microsoft e-mail when there is one, otherwise
    // the local name. Always non-empty when the machine has an interactive user.
    std::string suggested_user;
    // True when the suggestion is a Microsoft account e-mail.
    bool microsoft_account = false;
    // The local account name (DESKTOP-...\name -> name). Diagnostics only.
    std::string local_name;
};

// Best guess at the account a loopback RDP session should authenticate as.
AccountIdentity detect_account_identity();

}  // namespace remoe
