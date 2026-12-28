#pragma once

#include "confirmed_file_clipboard.h"

#include <utility>

namespace remoe::confirmed_file {

using Clock = std::chrono::steady_clock;
inline constexpr auto kConfirmationTimeout = std::chrono::seconds(60);

struct Frame {
    FileClipboardHeader header;
    std::span<const std::uint8_t> payload;
};

inline std::optional<Frame> decode(std::span<const std::uint8_t> bytes) noexcept {
    FileClipboardHeader h;
    if (bytes.size() < sizeof(h)) return {};
    std::memcpy(&h, bytes.data(), sizeof(h));
    if (h.magic != kFileClipboardMagic || h.version != 1 || h.header_size != sizeof(h) ||
        h.kind < 1 || h.kind > 6 || !h.id || h.size > kMaxClipboardFileSize || h.offset > h.size ||
        h.payload_size > kClipboardFileChunk || bytes.size() != sizeof(h) + h.payload_size) return {};
    return Frame{h, bytes.subspan(sizeof(h))};
}

struct PendingFile {
    FileClipboardHeader header;
    std::string name;
    std::vector<std::uint8_t> data;
    DWORD sequence;
    Clock::time_point deadline;
    bool complete = false;
};

enum class ReceivePrompt { None, Receiving, ConfirmCopy, ConfirmSave, CopySaved };

inline ReceivePrompt receive_prompt(HostFileClipboardMode mode, const PendingFile* pending, bool saved) noexcept {
    if (!confirms_files(mode)) return ReceivePrompt::None;
    if (pending) {
        if (!pending->complete) return ReceivePrompt::Receiving;
        return mode == HostFileClipboardMode::ConfirmIntoInbox ? ReceivePrompt::ConfirmSave : ReceivePrompt::ConfirmCopy;
    }
    return mode == HostFileClipboardMode::ConfirmIntoInbox && saved ? ReceivePrompt::CopySaved : ReceivePrompt::None;
}

class InboxQuota {
public:
    bool allows(std::uint64_t size) const noexcept {
        return size <= kMaxClipboardFileSize && files_ < kMaxClipboardSessionFiles &&
            size <= kMaxClipboardSessionBytes - bytes_;
    }
    void store(std::uint64_t size) noexcept { if (allows(size)) { ++files_; bytes_ += size; } }

private:
    std::uint64_t bytes_ = 0;
    std::uint32_t files_ = 0;
};

// FCLP does not wait at Begin. Keep one validated file in RAM until the
// local operator confirms the completed item; this class cannot open files.
class Inbox {
public:
    void ingest(const Frame& frame, DWORD sequence, Clock::time_point now) {
        const auto& [h, payload] = frame;
        if (h.kind == 1) {
            if (pending_) return;
            std::string name(reinterpret_cast<const char*>(payload.data()), payload.size());
            if (h.offset || !safe_clipboard_filename(name)) return;
            PendingFile item{h, std::move(name), {}, sequence, now + kConfirmationTimeout};
            // Reserve no more than the declared size. Small chunks cannot force
            // a second geometric allocation beyond the FCLP file size limit.
            item.data.reserve(static_cast<std::size_t>(h.size));
            pending_ = std::move(item);
            ++revision_;
        } else if (pending_ && h.id == pending_->header.id && h.size == pending_->header.size) {
            if (h.kind == 4 && payload.empty()) {
                (void)reject();
            } else if (!pending_->complete && (h.kind == 2 || h.kind == 3)) {
                if (h.offset != pending_->data.size()) {
                    (void)reject();
                } else if (h.kind == 2 && !payload.empty() && payload.size() <= h.size - h.offset) {
                    pending_->data.insert(pending_->data.end(), payload.begin(), payload.end());
                } else if (h.kind == 3 && payload.empty() && h.offset == h.size) {
                    pending_->complete = true;
                    pending_->header = h;
                    pending_->deadline = now + kConfirmationTimeout;
                    ++revision_;
                } else {
                    (void)reject();
                }
            }
        }
    }

    const PendingFile* pending() const noexcept { return pending_ ? &*pending_ : nullptr; }
    std::uint64_t revision() const noexcept { return revision_; }

    std::optional<PendingFile> approve(std::uint64_t revision, Clock::time_point now) {
        if (!pending_ || !pending_->complete || revision != revision_ || now >= pending_->deadline) return {};
        ++revision_;
        return std::exchange(pending_, std::nullopt);
    }

    std::optional<FileClipboardHeader> reject() noexcept {
        if (!pending_) return {};
        const auto header = pending_->header;
        pending_.reset();
        ++revision_;
        return header;
    }

    std::optional<FileClipboardHeader> expire(Clock::time_point now) noexcept {
        return pending_ && now >= pending_->deadline ? reject() : std::nullopt;
    }

private:
    std::optional<PendingFile> pending_;
    std::uint64_t revision_ = 0;
};

} // namespace remoe::confirmed_file
