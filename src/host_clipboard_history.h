#pragma once

#include "clipboard_history.h"

#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

namespace remoe {

// A process-scoped, current-user clipboard history. No Win+V settings are changed.
class HostClipboardHistory {
public:
    static std::unique_ptr<HostClipboardHistory> create();
    std::optional<std::vector<std::uint8_t>> snapshot_if_changed(
        std::optional<std::uint64_t>& revision);

private:
    explicit HostClipboardHistory(std::filesystem::path path);
    void poll(std::stop_token stop);

    const std::filesystem::path path_;
    std::mutex mutex_;
    ClipboardHistory history_;
    std::jthread worker_;
};

} // namespace remoe
