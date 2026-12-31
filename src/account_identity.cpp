/*
 * Account detection for the unlock panel.
 *
 * See account_identity.h for why the local name is the wrong answer on a Microsoft-account
 * machine. Two independent sources are consulted, most reliable first:
 *
 *   1. HKCU\SOFTWARE\Microsoft\IdentityCRL\UserExtendedProperties\<e-mail>
 *      Windows writes one subkey per Microsoft account used on this machine, named with the
 *      e-mail itself. This host runs as SYSTEM in the interactive session, so HKCU is the
 *      logged-on user's hive and the key is visible.
 *
 *   2. GetUserNameW - the local name, used as the fallback.
 *
 * ★ Deliberately does NOT try to figure out a password or a PIN: neither is recoverable, and
 *   pretending otherwise is what made the Credential Provider approach fail on 2026-10-23.
 */

#include "account_identity.h"

#include <Windows.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <string>
#include <vector>

namespace remoe {
namespace {

std::string narrow(const wchar_t* text, int length = -1) {
    if (!text || !*text) return {};
    const int required = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
    if (required <= 0) return {};
    std::string out(static_cast<std::size_t>(length < 0 ? required - 1 : required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), static_cast<int>(out.size()),
                        nullptr, nullptr);
    return out;
}

// The local account name of the interactive user this process can see.
std::string current_local_name() {
    wchar_t buffer[256]{};
    DWORD size = static_cast<DWORD>(std::size(buffer));
    if (!GetUserNameW(buffer, &size)) return {};
    // "DESKTOP-CT9J3NG\amber" -> "amber"
    std::wstring name = buffer;
    const auto slash = name.find_last_of(L'\\');
    if (slash != std::wstring::npos) name = name.substr(slash + 1);
    return narrow(name.c_str());
}

// Opens HKU\<SID> for the user logged on to the active console session, or nullptr.
//
// ★ Returns a hive the CALLER must close. Nullptr means "stay with HKEY_CURRENT_USER", which is
//   right when this process already runs as that user.
HKEY open_console_user_hive() {
    // Which user is on the console? This is the same session the worker runs in (session 1), and
    // WTS is the only API that names it without walking tokens.
    const DWORD console_session = WTSGetActiveConsoleSessionId();
    if (console_session == 0xFFFFFFFFu) return nullptr;

    LPWSTR raw_user = nullptr;
    DWORD raw_size = 0;
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, console_session, WTSUserName,
                                     &raw_user, &raw_size) ||
        !raw_user || !*raw_user) {
        if (raw_user) WTSFreeMemory(raw_user);
        return nullptr;
    }
    const std::wstring user_name = raw_user;
    WTSFreeMemory(raw_user);

    // Resolve the SID. LookupAccountName handles both local and domain accounts; the
    // MicrosoftAccount\ form does not resolve, so ask for the plain name.
    BYTE sid_buffer[SECURITY_MAX_SID_SIZE]{};
    DWORD sid_size = sizeof(sid_buffer);
    wchar_t domain[256]{};
    DWORD domain_size = static_cast<DWORD>(std::size(domain));
    SID_NAME_USE use{};
    if (!LookupAccountNameW(nullptr, user_name.c_str(), sid_buffer, &sid_size, domain,
                            &domain_size, &use)) {
        return nullptr;
    }

    // SID -> string, then HKU\<sid string>.
    LPWSTR raw_sid = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<PSID>(sid_buffer), &raw_sid) || !raw_sid) {
        return nullptr;
    }
    const std::wstring subkey = std::wstring(L"\\") + raw_sid;
    LocalFree(raw_sid);

    HKEY hive = nullptr;
    if (RegOpenKeyExW(HKEY_USERS, subkey.c_str(), 0, KEY_READ, &hive) != ERROR_SUCCESS) {
        return nullptr;
    }
    return hive;
}

// One e-mail per Microsoft account used here; returns the first that looks like one.
//
// ★★★ WHICH HIVE. The host's worker runs as NT AUTHORITY\SYSTEM inside the interactive session,
// and for a SYSTEM process HKCU is HKU\.DEFAULT - NOT the logged-on user's hive. Measured
// 2026-10-25 on this machine: `HKCU\...\IdentityCRL` was readable from a normal user shell but the
// worker found nothing, which is exactly why the unlock panel came up with an empty account field.
//
// So the hive has to be chosen from the SESSION USER, not from the token:
//   - ask WTS for the user name of the active console session,
//   - map that to a SID,
//   - open HKU\<SID> (a hive that is loaded for as long as the user is logged on).
//
// Falls back to HKCU for the case where this code runs as the user (tests, a manual host run).
std::string microsoft_account_email() {
    constexpr const wchar_t* kKey =
        L"SOFTWARE\\Microsoft\\IdentityCRL\\UserExtendedProperties";

    // Candidate hives, most likely first. HKEY_CURRENT_USER is last because under SYSTEM it is
    // the service hive, which never has this key.
    std::vector<HKEY> roots;
    std::vector<HKEY> owned;   // hives opened here, to be closed before returning

    if (HKEY console_hive = open_console_user_hive()) {
        roots.push_back(console_hive);
        owned.push_back(console_hive);
    }
    roots.push_back(HKEY_CURRENT_USER);

    std::string found;
    for (HKEY base : roots) {
        HKEY root = nullptr;
        if (RegOpenKeyExW(base, kKey, 0, KEY_READ, &root) != ERROR_SUCCESS) continue;

        for (DWORD index = 0;; ++index) {
            wchar_t name[512]{};
            DWORD name_length = static_cast<DWORD>(std::size(name));
            const LSTATUS status = RegEnumKeyExW(root, index, name, &name_length, nullptr, nullptr,
                                                 nullptr, nullptr);
            if (status != ERROR_SUCCESS) break;   // ERROR_NO_MORE_ITEMS ends the loop
            if (wcschr(name, L'@') != nullptr) {  // an e-mail, not a local account name
                found = narrow(name, static_cast<int>(name_length));
                break;
            }
        }
        RegCloseKey(root);
        if (!found.empty()) break;
    }

    for (HKEY hive : owned) RegCloseKey(hive);
    return found;
}

}  // namespace

AccountIdentity detect_account_identity() {
    AccountIdentity identity;
    identity.local_name = current_local_name();

    const std::string email = microsoft_account_email();
    if (!email.empty()) {
        identity.suggested_user = email;
        identity.microsoft_account = true;
        return identity;
    }

    // No Microsoft account key: fall back to the local name, which is what a local-account
    // machine needs and what LogonUser accepts there.
    identity.suggested_user = identity.local_name;
    identity.microsoft_account = false;
    return identity;
}

}  // namespace remoe
