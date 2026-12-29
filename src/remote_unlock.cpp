#include "remote_unlock.h"

#include "protocol.h"

#include <Windows.h>
#include <dpapi.h>
#include <sddl.h>

#include <cstdint>
#include <cstring>
#include <vector>

namespace remoe {
namespace {

constexpr wchar_t kDirectory[] = L"C:\\ProgramData\\remoe";
constexpr wchar_t kCredentialPath[] = L"C:\\ProgramData\\remoe\\unlock-credential.bin";
constexpr wchar_t kRequestPath[] = L"C:\\ProgramData\\remoe\\unlock-request.bin";

std::wstring widen(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int required = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                             static_cast<int>(utf8.size()), nullptr, 0);
    if (required <= 0) return {};
    std::wstring wide(static_cast<std::size_t>(required), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                        static_cast<int>(utf8.size()), wide.data(), required);
    return wide;
}

// Wide -> UTF-8, for handing a decrypted credential back to the caller.
std::string narrow_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int required = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                             static_cast<int>(wide.size()), nullptr, 0,
                                             nullptr, nullptr);
    if (required <= 0) return {};
    std::string out(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(),
                        required, nullptr, nullptr);
    return out;
}

bool protect(const std::vector<std::uint8_t>& clear, std::vector<std::uint8_t>& protected_bytes) {
    DATA_BLOB input{static_cast<DWORD>(clear.size()),
                    const_cast<BYTE*>(reinterpret_cast<const BYTE*>(clear.data()))};
    DATA_BLOB output{};
    // ★ Machine scope: the credential provider runs as SYSTEM inside LogonUI, which is a different
    //   user from the interactive one. A user-scoped blob could not be decrypted there.
    if (!CryptProtectData(&input, L"remoe remote unlock", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_LOCAL_MACHINE, &output)) {
        return false;
    }
    protected_bytes.assign(output.pbData, output.pbData + output.cbData);
    LocalFree(output.pbData);
    return true;
}

bool unprotect(const std::vector<std::uint8_t>& protected_bytes,
               std::vector<std::uint8_t>& clear) {
    if (protected_bytes.empty()) return false;
    DATA_BLOB input{static_cast<DWORD>(protected_bytes.size()),
                    const_cast<BYTE*>(protected_bytes.data())};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_LOCAL_MACHINE, &output)) {
        return false;
    }
    clear.assign(output.pbData, output.pbData + output.cbData);
    LocalFree(output.pbData);
    return true;
}

// UTF-16LE form shared with the credential provider:
//   [u32 userChars][u32 passwordChars][user][password]
std::vector<std::uint8_t> encode(const std::wstring& user, const std::wstring& password) {
    const std::uint32_t user_chars = static_cast<std::uint32_t>(user.size());
    const std::uint32_t password_chars = static_cast<std::uint32_t>(password.size());
    const std::size_t user_bytes = user.size() * sizeof(wchar_t);
    const std::size_t password_bytes = password.size() * sizeof(wchar_t);
    std::vector<std::uint8_t> buffer(8 + user_bytes + password_bytes);
    std::memcpy(buffer.data(), &user_chars, 4);
    std::memcpy(buffer.data() + 4, &password_chars, 4);
    std::memcpy(buffer.data() + 8, user.data(), user_bytes);
    std::memcpy(buffer.data() + 8 + user_bytes, password.data(), password_bytes);
    return buffer;
}

bool decode(const std::vector<std::uint8_t>& buffer, std::wstring& user, std::wstring& password) {
    if (buffer.size() < 8) return false;
    std::uint32_t user_chars = 0;
    std::uint32_t password_chars = 0;
    std::memcpy(&user_chars, buffer.data(), 4);
    std::memcpy(&password_chars, buffer.data() + 4, 4);
    if (8 + (static_cast<std::size_t>(user_chars) + password_chars) * 2 != buffer.size()) {
        return false;
    }
    user.assign(reinterpret_cast<const wchar_t*>(buffer.data() + 8), user_chars);
    password.assign(reinterpret_cast<const wchar_t*>(buffer.data() + 8 + user_chars * 2),
                    password_chars);
    return true;
}

bool write_protected_file(const wchar_t* path, const std::vector<std::uint8_t>& clear) {
    std::vector<std::uint8_t> encrypted;
    if (!protect(clear, encrypted)) return false;
    CreateDirectoryW(kDirectory, nullptr);

    // ACL: SYSTEM and Administrators only. The request is a credential hand-off; another local
    // user must not be able to read it even if it appears for a few seconds.
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, FALSE};
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;FA;;;SY)(A;;FA;;;BA)", SDDL_REVISION_1, &descriptor, nullptr)) {
        attributes.lpSecurityDescriptor = descriptor;
    }
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, &attributes, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (descriptor) LocalFree(descriptor);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(file, encrypted.data(), static_cast<DWORD>(encrypted.size()),
                              &written, nullptr);
    CloseHandle(file);
    return ok && written == encrypted.size();
}

bool read_file(const wchar_t* path, std::vector<std::uint8_t>& bytes) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    if (size.QuadPart <= 0 || size.QuadPart > 64 * 1024) {
        CloseHandle(file);
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size.QuadPart));
    DWORD read = 0;
    const BOOL ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(file);
    return ok && read == bytes.size();
}

} // namespace

bool store_remote_unlock_credential(std::string_view user, std::string_view password) {
    const std::wstring wide_user = widen(user);
    const std::wstring wide_password = widen(password);
    if (wide_user.empty() || wide_password.empty()) return false;
    return write_protected_file(kCredentialPath, encode(wide_user, wide_password));
}

bool clear_remote_unlock_credential() {
    DeleteFileW(kCredentialPath);
    DeleteFileW(kRequestPath);
    return true;
}

bool remote_unlock_credential_present() {
    return GetFileAttributesW(kCredentialPath) != INVALID_FILE_ATTRIBUTES;
}

bool write_remote_unlock_request() {
    std::vector<std::uint8_t> encrypted;
    if (!read_file(kCredentialPath, encrypted)) return false;
    std::vector<std::uint8_t> clear;
    if (!unprotect(encrypted, clear)) return false;
    std::wstring user;
    std::wstring password;
    if (!decode(clear, user, password)) return false;
    return write_protected_file(kRequestPath, encode(user, password));
}

void clear_remote_unlock_request() {
    DeleteFileW(kRequestPath);
}

bool validate_remote_unlock_credential(std::string_view user, std::string_view password) {
    const std::wstring wide_user = widen(user);
    const std::wstring wide_password = widen(password);
    if (wide_user.empty() || wide_password.empty()) return false;

    // ★ Try the forms Windows accepts for this account, in the order a person is likely to have
    //   typed them.
    //
    //   "." + plain name             - local account; the original Credential Provider case.
    //   "MicrosoftAccount" + e-mail  - what a Microsoft-account login actually is. Measured on
    //                                  this machine 2026-10-25: LogonUser rejects the bare
    //                                  e-mail with 1326 but accepts this qualified form.
    //   NULL domain + user           - worst case, let LSA do its own parsing.
    struct Attempt {
        const wchar_t* domain;
        std::wstring user;
    };
    std::vector<Attempt> attempts;
    attempts.push_back({L".", wide_user});
    if (wide_user.find(L'@') != std::wstring::npos) {
        attempts.push_back({L"MicrosoftAccount", wide_user});
    } else if (wide_user.rfind(L"MicrosoftAccount\\", 0) == 0) {
        attempts.push_back({L".", wide_user.substr(std::wstring(L"MicrosoftAccount\\").size())});
    }
    attempts.push_back({nullptr, wide_user});

    for (const auto& attempt : attempts) {
        HANDLE token = nullptr;
        const BOOL ok = LogonUserW(attempt.user.c_str(), attempt.domain, wide_password.c_str(),
                                   LOGON32_LOGON_NETWORK, LOGON32_PROVIDER_DEFAULT, &token);
        if (token) CloseHandle(token);
        if (ok) return true;
    }
    return false;
}

std::string normalize_unlock_user(std::string_view user) {
    if (user.empty()) return {};
    // Already qualified ("DOMAIN\name" or "MicrosoftAccount\e-mail"): leave it alone.
    if (user.find('\\') != std::string_view::npos) return std::string(user);
    // An '@' with no domain prefix is a Microsoft-account e-mail. RDP and LogonUser both want it
    // qualified; otherwise they look for a LOCAL account with that name and fail with 1326.
    if (user.find('@') != std::string_view::npos) {
        return std::string("MicrosoftAccount\\") + std::string(user);
    }
    return std::string(user);
}

bool load_remote_unlock_credential(RemoteUnlockCredential& out) {
    std::vector<std::uint8_t> encrypted;
    if (!read_file(kCredentialPath, encrypted)) return false;
    std::vector<std::uint8_t> clear;
    if (!unprotect(encrypted, clear)) return false;

    std::wstring wide_user;
    std::wstring wide_password;
    if (!decode(clear, wide_user, wide_password)) return false;

    // The stored form is whatever was typed at save time. Normalize on the way out so every
    // consumer (mstsc, LogonUser) sees the qualified form without having to remember to do it.
    out.user = normalize_unlock_user(narrow_utf8(wide_user));
    out.password = narrow_utf8(wide_password);
    // ★ Wipe the intermediates: this is the only place in the process where the plaintext
    //   password sits in an ordinary, pageable buffer.
    SecureZeroMemory(clear.data(), clear.size());
    if (!wide_password.empty()) {
        SecureZeroMemory(wide_password.data(), wide_password.size() * sizeof(wchar_t));
    }
    const bool ok = !out.user.empty() && !out.password.empty();
    if (!ok) {
        out.user.clear();
        out.password.clear();
    }
    return ok;
}

} // namespace remoe
