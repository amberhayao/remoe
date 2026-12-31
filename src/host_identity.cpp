#include "host_identity.h"

#include <Windows.h>
#include <dpapi.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace remoe {
namespace {

// ─────────────────────────────────────────────────────────────────────────────
// Where the Host identity lives, and why it is machine-scoped.
//
// ★★★ 2026-10-23: it used to live in %LOCALAPPDATA%\remoe, encrypted with the
// USER-scoped DPAPI. That works for exactly one host shape - the one started by
// the logged-in user with --admin - and it makes the shape Windows actually
// requires for lock-screen access impossible:
//
//   The Winlogon desktop's security descriptor admits a very restricted set of
//   SIDs. An ordinary administrator is not on it (measured: OpenInputDesktop
//   returns ERROR_ACCESS_DENIED, remoe_host_capture.log 17:10:42), so the host
//   must run as LocalSystem inside the interactive session - the shape
//   windows_service.cpp already builds, and the shape Parsec uses (its SYSTEM
//   parsecd.exe holds the network connection; the amber one is only the UI).
//
//   A LocalSystem worker has no %LOCALAPPDATA% of its own, so it could neither
//   find nor decrypt a user-scoped identity. It would fall through to
//   pair_managed_webrtc_host() and print a pairing code into a console that does
//   not exist - i.e. it could never connect. That is not a cosmetic difference:
//   it is the difference between "the service can host" and "the service is
//   dead weight".
//
// Machine scope fixes both halves with one move:
//   * CryptoProtectData gains CRYPTPROTECT_LOCAL_MACHINE, so any account on this
//     machine can decrypt it (SYSTEM included). Same API pair this project
//     already used for the remote-unlock credential, for the same reason (see
//     remoe-技术实现-当前落地.md §24.4).
//   * The file moves to %ProgramData%\remoe, which both the user host and the
//     SYSTEM worker can reach.
//
// What does NOT change: this is still one identity per machine, still obtained
// by the same pairing handshake, and it still follows the server it was paired
// with (iron rule 157 - "changing servers means changing the binding"). Only the
// storage location and the DPAPI scope move.
//
// ★ The old user-scoped file is NOT deleted. load_host_identity() falls back to
//   it (read-only) so an existing installation keeps its binding without
//   re-pairing; the first save() migrates it to the machine-scoped location.
//   Deleting it would strand every current install with a 401, which is exactly
//   the failure iron rule 157 was written about.
// ─────────────────────────────────────────────────────────────────────────────

std::filesystem::path machine_identity_path() {
    wchar_t program_data[MAX_PATH]{};
    const DWORD size = GetEnvironmentVariableW(L"ProgramData", program_data, MAX_PATH);
    std::filesystem::path base;
    if (size > 0 && size < MAX_PATH) {
        base = std::filesystem::path(program_data);
    } else {
        // Fall back to the documented location rather than throwing: a host that
        // cannot resolve %ProgramData% should still be able to pair, and
        // C:\ProgramData is where the installer puts everything else anyway.
        base = L"C:\\ProgramData";
    }
    return base / L"remoe" / L"host-identity.bin";
}

// The pre-2026-10-23 location. Read-only compatibility: see the block above.
std::filesystem::path legacy_user_identity_path() {
    std::wstring local_app_data(32768, L'\0');
    const DWORD size = GetEnvironmentVariableW(
        L"LOCALAPPDATA", local_app_data.data(), static_cast<DWORD>(local_app_data.size()));
    if (size == 0 || size >= local_app_data.size()) return {};
    local_app_data.resize(size);
    return std::filesystem::path(local_app_data) / L"remoe" / L"host-identity.bin";
}

DATA_BLOB blob_for(std::vector<std::uint8_t>& bytes) {
    return {
        static_cast<DWORD>(bytes.size()),
        reinterpret_cast<BYTE*>(bytes.data()),
    };
}

// Decrypt one file. `machine_scoped` decides the DPAPI scope, because the two
// cannot be tried blindly: CryptUnprotectData with the wrong scope simply fails,
// and a machine-scoped file decrypted as user-scoped (or vice versa) would need
// the flag the creator used.
std::optional<ManagedHostIdentity> read_identity(const std::filesystem::path& path,
                                                 bool machine_scoped) {
    if (path.empty() || !std::filesystem::exists(path)) return std::nullopt;

    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Failed to open the saved Host identity");
    std::vector<std::uint8_t> encrypted(
        (std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (encrypted.empty()) throw std::runtime_error("The saved Host identity is empty");

    DATA_BLOB encrypted_blob = blob_for(encrypted);
    DATA_BLOB clear_blob{};
    const DWORD flags = CRYPTPROTECT_UI_FORBIDDEN |
                        (machine_scoped ? CRYPTPROTECT_LOCAL_MACHINE : 0);
    if (!CryptUnprotectData(&encrypted_blob, nullptr, nullptr, nullptr, nullptr, flags,
                            &clear_blob)) {
        // Distinguish "this scope cannot read it" from "the file is corrupt": the
        // caller falls back to the other location, so a plain nullopt is right for
        // the legacy file, but a throw is right for the machine-scoped one.
        if (machine_scoped) {
            throw std::runtime_error(
                "The saved Host identity cannot be decrypted; run with --repair");
        }
        return std::nullopt;
    }
    std::string clear(reinterpret_cast<const char*>(clear_blob.pbData), clear_blob.cbData);
    LocalFree(clear_blob.pbData);
    const std::size_t separator = clear.find('\n');
    if (separator == std::string::npos) {
        throw std::runtime_error("The saved Host identity is invalid; run with --repair");
    }
    ManagedHostIdentity identity{clear.substr(0, separator), clear.substr(separator + 1)};
    if (!valid_managed_host_identity(identity)) {
        throw std::runtime_error("The saved Host identity is invalid; run with --repair");
    }
    return identity;
}

} // namespace

std::optional<ManagedHostIdentity> load_host_identity() {
    // Machine scope first: that is where a newly paired or migrated install keeps it.
    if (auto identity = read_identity(machine_identity_path(), /*machine_scoped=*/true)) {
        return identity;
    }
    // Then the legacy user-scoped file, so an installation paired before this
    // change keeps working without re-pairing. Read-only: nothing is written back
    // here; the next save_host_identity() migrates it.
    return read_identity(legacy_user_identity_path(), /*machine_scoped=*/false);
}

void save_host_identity(const ManagedHostIdentity& identity) {
    if (!valid_managed_host_identity(identity)) {
        throw std::invalid_argument("Cannot save an invalid Host identity");
    }
    std::string clear = identity.device_id + '\n' + identity.token;
    std::vector<std::uint8_t> clear_bytes(clear.begin(), clear.end());
    DATA_BLOB clear_blob = blob_for(clear_bytes);
    DATA_BLOB encrypted_blob{};
    // ★ CRYPTPROTECT_LOCAL_MACHINE is what lets the LocalSystem service worker
    //   read this. Without it the file is bound to the account that wrote it and
    //   the service silently falls back to pairing - see the block at the top.
    if (!CryptProtectData(&clear_blob, L"remoe Host identity", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN | CRYPTPROTECT_LOCAL_MACHINE,
                          &encrypted_blob)) {
        throw std::runtime_error("Failed to protect the Host identity with Windows DPAPI");
    }

    const auto path = machine_identity_path();
    std::error_code directory_error;
    std::filesystem::create_directories(path.parent_path(), directory_error);
    const auto temporary = path.wstring() + L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(encrypted_blob.pbData), encrypted_blob.cbData);
        if (!output) {
            LocalFree(encrypted_blob.pbData);
            throw std::runtime_error("Failed to write the protected Host identity");
        }
    }
    LocalFree(encrypted_blob.pbData);
    if (!MoveFileExW(temporary.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        throw std::runtime_error("Failed to activate the protected Host identity");
    }
}

bool migrate_host_identity_to_machine_scope(std::string& message) {
    const auto machine = machine_identity_path();
    const auto legacy = legacy_user_identity_path();

    // Already migrated? Say so and do not rewrite: re-encrypting on every start
    // would churn the file for no benefit.
    if (std::filesystem::exists(machine)) {
        message = "already machine-scoped: " + machine.string();
        return true;
    }

    std::optional<ManagedHostIdentity> identity;
    try {
        // Deliberately only the LEGACY location here. Calling load_host_identity()
        // would also look at the machine path, and "there was nothing to migrate"
        // must stay distinguishable from "the machine copy is unreadable".
        identity = read_identity(legacy, /*machine_scoped=*/false);
    } catch (const std::exception& error) {
        message = std::string("cannot read the existing Host identity: ") + error.what();
        return false;
    }
    if (!identity) {
        message = "no Host identity to migrate at " + legacy.string() +
                  " (this machine has not been paired yet)";
        return false;
    }

    try {
        save_host_identity(*identity);
    } catch (const std::exception& error) {
        message = std::string("failed to write the machine-scoped identity: ") + error.what();
        return false;
    }
    message = "migrated " + legacy.string() + " -> " + machine.string() +
              " (DPAPI machine scope; the service worker can now read it)";
    return true;
}

std::string machine_identity_path_for_log() { return machine_identity_path().string(); }

std::string legacy_identity_path_for_log() {
    const auto legacy = legacy_user_identity_path();
    return legacy.empty() ? std::string("<unresolvable>") : legacy.string();
}

} // namespace remoe
