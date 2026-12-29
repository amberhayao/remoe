#pragma once

#include "confirmed_file_clipboard_model.h"

namespace remoe::confirmed_file {

inline constexpr wchar_t kInboxRoot[] = L"RemoeFileInbox";
inline constexpr wchar_t kInboxName[] = L"Inbox";

struct SavedInboxFile {
    FileClipboardHeader header;
    std::wstring name;
    FILE_ID_INFO identity;
};

// LocalAppData is selected by the host, never by the peer.
std::optional<SavedInboxFile> save_inbox_file(const std::wstring& local_app_data, const PendingFile& file,
    const std::function<bool()>& active);

// Keep the file and all ancestors pinned while publishing the verified path.
bool with_inbox_file(const std::wstring& local_app_data, const SavedInboxFile& file,
    const std::function<bool(const std::wstring&)>& publish);

} // namespace remoe::confirmed_file
