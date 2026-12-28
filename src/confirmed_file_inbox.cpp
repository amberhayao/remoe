#include "confirmed_file_inbox.h"

#include <aclapi.h>
#include <objbase.h>
#include <sddl.h>

#include <algorithm>
#include <iterator>
#include <memory>

namespace remoe::confirmed_file {
namespace {
constexpr std::wstring_view kExtendedPrefix = L"\\\\?\\";
constexpr std::uint64_t kDiskReserve = 8ull * 1024 * 1024;

using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
Handle handle(HANDLE h) { return {h == INVALID_HANDLE_VALUE ? nullptr : h, CloseHandle}; }

// Reject remote, device and aliased paths before adding the extended prefix.
bool ordinary_fixed_path(std::wstring_view path) {
    if (path.size() < 4 || path.size() > 32000 ||
        !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\' || path.find_first_of(L"/:", 2) != std::wstring_view::npos ||
        path.find(L'\0') != std::wstring_view::npos) return false;
    for (std::size_t pos = 3; pos < path.size();) {
        const auto end = path.find(L'\\', pos);
        const auto part = path.substr(pos, end == std::wstring_view::npos ? end : end - pos);
        if (part.empty() || part.back() == L'.' || part.back() == L' ') return false;
        if (end == std::wstring_view::npos) break;
        pos = end + 1;
        if (pos == path.size()) return false;
    }
    const wchar_t drive[]{path[0], L':', L'\\', L'\0'};
    return GetDriveTypeW(drive) == DRIVE_FIXED;
}

class PrivateDirectoryAcl {
public:
    ~PrivateDirectoryAcl() { if (descriptor_) LocalFree(descriptor_); }

    bool initialize() {
        HANDLE raw_token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token)) return false;
        const auto token = handle(raw_token);
        DWORD bytes = 0;
        GetTokenInformation(token.get(), TokenUser, nullptr, 0, &bytes);
        if (bytes < sizeof(TOKEN_USER)) return false;
        user_info_.resize(bytes);
        if (!GetTokenInformation(token.get(), TokenUser, user_info_.data(), bytes, &bytes)) return false;
        user_ = reinterpret_cast<const TOKEN_USER*>(user_info_.data())->User.Sid;
        if (!IsValidSid(user_) || IsWellKnownSid(user_, WinLocalSystemSid) ||
            IsWellKnownSid(user_, WinLocalServiceSid) || IsWellKnownSid(user_, WinNetworkServiceSid)) return false;
        wchar_t* text = nullptr;
        if (!ConvertSidToStringSidW(user_, &text)) return false;
        const std::unique_ptr<wchar_t, decltype(&LocalFree)> owned_text(text, LocalFree);
        const std::wstring sddl = std::wstring(L"O:") + text + L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;" + text + L")";
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                &descriptor_, nullptr)) return false;
        attrs_ = {sizeof(attrs_), descriptor_, FALSE};
        return true;
    }

    bool owned_by_user_and_private(HANDLE dir) const noexcept {
        PACL acl = nullptr;
        PSID owner = nullptr;
        PSECURITY_DESCRIPTOR raw = nullptr;
        const DWORD error = GetSecurityInfo(dir, SE_FILE_OBJECT,
            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr, &acl, nullptr, &raw);
        const std::unique_ptr<void, decltype(&LocalFree)> descriptor(raw, LocalFree);
        if (error != ERROR_SUCCESS || !raw || !acl || !owner || !EqualSid(user_, owner)) return false;
        SECURITY_DESCRIPTOR_CONTROL control{};
        DWORD revision = 0;
        if (!GetSecurityDescriptorControl(raw, &control, &revision) || !(control & SE_DACL_PROTECTED)) return false;
        bool user_allowed = false;
        for (DWORD i = 0; i < acl->AceCount; ++i) {
            void* ptr = nullptr;
            if (!GetAce(acl, i, &ptr)) return false;
            const auto* ace = static_cast<ACCESS_ALLOWED_ACE*>(ptr);
            if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
            auto* sid = const_cast<DWORD*>(&ace->SidStart);
            if (!IsValidSid(sid)) return false;
            if (EqualSid(sid, user_)) user_allowed = true;
            else if (!IsWellKnownSid(sid, WinLocalSystemSid)) return false;
        }
        return user_allowed;
    }

    SECURITY_ATTRIBUTES* attrs() noexcept { return &attrs_; }

private:
    std::vector<std::uint8_t> user_info_;
    PSID user_ = nullptr;
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
    SECURITY_ATTRIBUTES attrs_{};
};

struct PinnedDirectory {
    std::wstring path;
    std::vector<Handle> ancestors;
};

bool pin_one(PinnedDirectory& dir, const std::wstring& prefix, PrivateDirectoryAcl* acl, bool create) {
    auto path = std::wstring(kExtendedPrefix) + prefix;
    if (create && (!acl || (!CreateDirectoryW(path.c_str(), acl->attrs()) && GetLastError() != ERROR_ALREADY_EXISTS)))
        return false;
    auto pinned = handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | (acl ? READ_CONTROL : 0),
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!pinned || !GetFileInformationByHandle(pinned.get(), &info) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        (acl && !acl->owned_by_user_and_private(pinned.get()))) return false;
    dir.path.swap(path);
    dir.ancestors.push_back(std::move(pinned));
    return true;
}

std::optional<PinnedDirectory> pin_inbox(const std::wstring& base, PrivateDirectoryAcl& acl, bool create) {
    PinnedDirectory dir;
    // Keep all descendants of the drive root open without sharing deletion.
    for (std::size_t pos = 3; pos < base.size();) {
        const auto end = base.find(L'\\', pos);
        if (!pin_one(dir, base.substr(0, end), nullptr, false)) return {};
        if (end == std::wstring::npos) break;
        pos = end + 1;
    }
    const auto root = base + L"\\" + kInboxRoot;
    if (!pin_one(dir, root, &acl, create) || !pin_one(dir, root + L"\\" + kInboxName, &acl, create)) return {};
    return dir;
}

std::wstring inbox_filename(std::string_view name) {
    if (!safe_clipboard_filename(name)) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(size, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()),
            result.data(), size) != size) return {};
    for (const auto ch : result) if (ch >= 0x7f && ch <= 0x9f) return {};
    return result;
}

bool file_id(HANDLE file, FILE_ID_INFO& id) noexcept {
    return GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof(id)) != FALSE;
}

bool rename_without_overwrite(HANDLE file, const std::wstring& destination) {
    const auto length = destination.size() * sizeof(wchar_t);
    std::vector<std::uint8_t> buffer(sizeof(FILE_RENAME_INFO) + length, 0);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    info->ReplaceIfExists = FALSE;
    info->RootDirectory = nullptr;
    info->FileNameLength = static_cast<DWORD>(length);
    std::memcpy(info->FileName, destination.data(), length);
    return SetFileInformationByHandle(file, FileRenameInfo, info, static_cast<DWORD>(buffer.size())) != FALSE;
}

struct PartFile {
    Handle handle;
    bool committed = false;
    ~PartFile() {
        if (handle && !committed) {
            FILE_DISPOSITION_INFO disposition{TRUE};
            (void)SetFileInformationByHandle(handle.get(), FileDispositionInfo, &disposition, sizeof(disposition));
        }
    }
};
} // namespace

std::optional<SavedInboxFile> save_inbox_file(const std::wstring& local_app_data, const PendingFile& item,
    const std::function<bool()>& active) {
    if (!active() || !item.complete || item.data.size() != item.header.size ||
        item.header.size > kMaxClipboardFileSize || !ordinary_fixed_path(local_app_data)) return {};
    SavedInboxFile saved{item.header, inbox_filename(item.name), {}};
    PrivateDirectoryAcl acl;
    if (saved.name.empty() || !acl.initialize()) return {};
    const auto dir = pin_inbox(local_app_data, acl, true);
    if (!dir || !active()) return {};
    const auto final_path = dir->path + L"\\" + saved.name;
    if (GetFileAttributesW(final_path.c_str()) != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND)
        return {};
    ULARGE_INTEGER available{};
    if (!GetDiskFreeSpaceExW(dir->path.c_str(), &available, nullptr, nullptr) ||
        available.QuadPart < item.header.size + kDiskReserve) return {};
    GUID guid{};
    wchar_t text[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, static_cast<int>(std::size(text)))) return {};
    const auto part = dir->path + L"\\.remoe-" + text + L".part";
    PartFile target{handle(CreateFileW(part.c_str(), GENERIC_WRITE | DELETE | FILE_READ_ATTRIBUTES, 0, acl.attrs(),
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr))};
    if (!target.handle) return {};
    for (std::size_t offset = 0; offset < item.data.size();) {
        if (!active()) return {};
        const auto bytes = static_cast<DWORD>((std::min)(kClipboardFileChunk, item.data.size() - offset));
        DWORD written = 0;
        if (!WriteFile(target.handle.get(), item.data.data() + offset, bytes, &written, nullptr) || written != bytes) return {};
        offset += bytes;
    }
    if (!active() || !file_id(target.handle.get(), saved.identity) || !FlushFileBuffers(target.handle.get()) ||
        !active() || !rename_without_overwrite(target.handle.get(), final_path)) return {};
    target.committed = true;
    return saved;
}

bool with_inbox_file(const std::wstring& local_app_data, const SavedInboxFile& saved,
    const std::function<bool(const std::wstring&)>& publish) {
    PrivateDirectoryAcl acl;
    if (!ordinary_fixed_path(local_app_data) || !acl.initialize()) return false;
    const auto dir = pin_inbox(local_app_data, acl, false);
    if (!dir) return false;
    const auto path = dir->path + L"\\" + saved.name;
    const auto file = handle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    constexpr DWORD unsupported = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE |
        FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
        FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_ID_INFO id{};
    if (!file || GetFileType(file.get()) != FILE_TYPE_DISK || !GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & unsupported) || info.nNumberOfLinks != 1 || !file_id(file.get(), id) ||
        id.VolumeSerialNumber != saved.identity.VolumeSerialNumber ||
        std::memcmp(&id.FileId, &saved.identity.FileId, sizeof(id.FileId)) != 0) return false;
    // Use ordinary shell paths for Explorer/CF_HDROP. Longer paths stay in the Inbox.
    const auto ordinary = path.substr(kExtendedPrefix.size());
    return ordinary.size() < MAX_PATH && publish(ordinary);
}

} // namespace remoe::confirmed_file
