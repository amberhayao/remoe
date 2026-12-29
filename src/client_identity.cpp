#include "client_identity.h"

#if REMOE_ENABLE_PAIRED_DIRECT
#include "direct_connection.h"
#endif

#include <windows.h>
#include <dpapi.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace remoe {
namespace {

std::filesystem::path identity_path() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &raw))) {
        throw std::runtime_error("could not locate LocalAppData");
    }
    const std::filesystem::path result = std::filesystem::path(raw) / L"remoe" /
                                         L"client-identity.bin";
    CoTaskMemFree(raw);
    return result;
}

void append_u32(std::vector<std::uint8_t>& bytes, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
}

std::uint32_t read_u32(const std::vector<std::uint8_t>& bytes, std::size_t& offset) {
    if (offset + 4 > bytes.size()) throw std::runtime_error("saved client identity is truncated");
    std::uint32_t value = 0;
    for (int shift = 0; shift < 32; shift += 8) value |= std::uint32_t(bytes[offset++]) << shift;
    return value;
}

void append_text(std::vector<std::uint8_t>& bytes, const std::string& value) {
    append_u32(bytes, static_cast<std::uint32_t>(value.size()));
    bytes.insert(bytes.end(), value.begin(), value.end());
}

std::string read_text(const std::vector<std::uint8_t>& bytes, std::size_t& offset) {
    const std::uint32_t size = read_u32(bytes, offset);
    if (size > 16 * 1024 || offset + size > bytes.size()) {
        throw std::runtime_error("saved client identity is invalid");
    }
    std::string result(reinterpret_cast<const char*>(bytes.data() + offset), size);
    offset += size;
    return result;
}

#if REMOE_ENABLE_PAIRED_DIRECT
// Separate from account identity: forgetting a direct PSK never logs out the account.
std::filesystem::path direct_profile_path() {
    return identity_path().parent_path() / L"client-direct.bin";
}
struct WipedBytes {
    std::vector<std::uint8_t> bytes;
    ~WipedBytes() { if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size()); }
};
struct ProtectedBlob {
    DATA_BLOB blob{};
    ~ProtectedBlob() {
        if (blob.pbData) { SecureZeroMemory(blob.pbData, blob.cbData); LocalFree(blob.pbData); }
    }
};
constexpr std::uint32_t kDirectProfileMagic = 0x3152444D; // MDR1
#endif

}  // namespace

std::optional<ClientIdentity> load_client_identity() {
    const auto path = identity_path();
    std::ifstream file(path, std::ios::binary);
    if (!file) return std::nullopt;
    std::vector<std::uint8_t> encrypted((std::istreambuf_iterator<char>(file)), {});
    if (encrypted.empty() || encrypted.size() > 64 * 1024) return std::nullopt;
    DATA_BLOB input{static_cast<DWORD>(encrypted.size()), encrypted.data()};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) return std::nullopt;
    std::vector<std::uint8_t> plain(output.pbData, output.pbData + output.cbData);
    LocalFree(output.pbData);
    try {
        std::size_t offset = 0;
        if (read_u32(plain, offset) != 1) return std::nullopt;
        ClientIdentity result{read_text(plain, offset), read_text(plain, offset)};
        if (offset != plain.size() || result.server_origin.empty() || result.refresh_token.empty()) {
            return std::nullopt;
        }
        return result;
    } catch (...) {
        return std::nullopt;
    }
}

void save_client_identity(const ClientIdentity& identity) {
    std::vector<std::uint8_t> plain;
    append_u32(plain, 1);
    append_text(plain, identity.server_origin);
    append_text(plain, identity.refresh_token);
    DATA_BLOB input{static_cast<DWORD>(plain.size()), plain.data()};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"remoe client session", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        throw std::runtime_error("could not protect the client session with DPAPI");
    }
    const auto path = identity_path();
    std::filesystem::create_directories(path.parent_path());
    const auto temporary = path.wstring() + L".tmp";
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        if (!file) {
            LocalFree(output.pbData);
            throw std::runtime_error("could not create the client identity file");
        }
        file.write(reinterpret_cast<const char*>(output.pbData), output.cbData);
    }
    LocalFree(output.pbData);
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        throw std::runtime_error("could not save the client identity file");
    }
}

void delete_client_identity() noexcept {
    try { DeleteFileW(identity_path().c_str()); } catch (...) {}
}

#if REMOE_ENABLE_PAIRED_DIRECT
std::optional<DirectClientProfile> load_direct_client_profile() {
    try {
        std::ifstream file(direct_profile_path(), std::ios::binary | std::ios::ate);
        if (!file) return std::nullopt;
        const auto length = file.tellg();
        if (length <= 0 || length > 8192) return std::nullopt;
        std::vector<std::uint8_t> encrypted(static_cast<std::size_t>(length));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(encrypted.data()), static_cast<std::streamsize>(encrypted.size()))) return std::nullopt;
        DATA_BLOB input{static_cast<DWORD>(encrypted.size()), encrypted.data()};
        ProtectedBlob plain_blob;
        if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                                CRYPTPROTECT_UI_FORBIDDEN, &plain_blob.blob)) return std::nullopt;
        WipedBytes plain;
        plain.bytes.assign(plain_blob.blob.pbData, plain_blob.blob.pbData + plain_blob.blob.cbData);
        std::size_t offset = 0;
        if (read_u32(plain.bytes, offset) != kDirectProfileMagic) return std::nullopt;
        DirectClientProfile profile;
        profile.host = read_text(plain.bytes, offset);
        const auto port = read_u32(plain.bytes, offset);
        profile.key = read_text(plain.bytes, offset);
        if (offset != plain.bytes.size() || port < 1 || port > 65535 ||
            !valid_direct_address(profile.host) || !valid_direct_key(profile.key)) {
            if (!profile.key.empty()) SecureZeroMemory(profile.key.data(), profile.key.size());
            return std::nullopt;
        }
        profile.port = static_cast<std::uint16_t>(port);
        return profile;
    } catch (...) { return std::nullopt; }
}

void save_direct_client_profile(const DirectClientProfile& profile) {
    if (!valid_direct_address(profile.host) || profile.port == 0 || !valid_direct_key(profile.key)) {
        throw std::runtime_error("Invalid direct profile; key not saved");
    }
    WipedBytes plain;
    // Reserve once so reallocations do not leave copies of plaintext PSK bytes.
    plain.bytes.reserve(profile.host.size() + profile.key.size() + 32);
    append_u32(plain.bytes, kDirectProfileMagic);
    append_text(plain.bytes, profile.host);
    append_u32(plain.bytes, profile.port);
    append_text(plain.bytes, profile.key);
    DATA_BLOB input{static_cast<DWORD>(plain.bytes.size()), plain.bytes.data()};
    ProtectedBlob encrypted;
    // Intentionally no CRYPTPROTECT_LOCAL_MACHINE: bound to this Windows user.
    if (!CryptProtectData(&input, L"remoe direct connection", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &encrypted.blob)) {
        throw std::runtime_error("Could not encrypt the direct key with Windows DPAPI");
    }
    const auto path = direct_profile_path();
    std::filesystem::create_directories(path.parent_path());
    const std::wstring temporary = path.wstring() + L".tmp-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not create the encrypted direct profile");
    DWORD written = 0;
    const bool saved = WriteFile(file, encrypted.blob.pbData, encrypted.blob.cbData, &written, nullptr) &&
        written == encrypted.blob.cbData && FlushFileBuffers(file);
    CloseHandle(file);
    if (!saved) {
        DeleteFileW(temporary.c_str());
        throw std::runtime_error("Could not write the encrypted direct profile");
    }
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        throw std::runtime_error("Could not save the encrypted direct profile");
    }
}

void delete_direct_client_profile() {
    if (!DeleteFileW(direct_profile_path().c_str())) {
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) {
            throw std::runtime_error("Could not delete the saved direct profile");
        }
    }
}
#endif

}  // namespace remoe
