#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace remoe {

// Clipboard history is negotiated independently of the v12 clipboard flags.
// All integers on this channel are little endian.
inline constexpr std::uint32_t kClipboardHistoryRequestMagic = 0x51484c43; // CLHQ
inline constexpr std::uint32_t kClipboardHistoryChunkMagic = 0x48504c43; // CLPH
inline constexpr std::size_t kClipboardHistoryMaxEntries = 50;
inline constexpr std::size_t kClipboardHistoryMaxBytes = 10 * 1024 * 1024;
inline constexpr std::size_t kClipboardHistoryMaxMessage = 16 * 1024;
inline constexpr std::size_t kClipboardHistoryChunkHeaderSize = 16;
inline constexpr std::size_t kClipboardHistoryPayloadHeaderSize = 8;
inline constexpr std::size_t kClipboardHistoryEntryHeaderSize = 12;
inline constexpr std::size_t kClipboardHistoryMaxPayload = kClipboardHistoryMaxBytes +
    kClipboardHistoryPayloadHeaderSize + kClipboardHistoryMaxEntries * kClipboardHistoryEntryHeaderSize;

struct ClipboardHistoryEntry {
    std::string text;
    std::uint64_t timestamp_ms = 0;
};

class ClipboardHistory {
public:
    bool record(std::string_view text, std::uint64_t timestamp_ms);
    const std::vector<ClipboardHistoryEntry>& entries() const noexcept { return entries_; }
    std::uint64_t revision() const noexcept { return revision_; }

private:
    std::vector<ClipboardHistoryEntry> entries_;
    std::size_t text_bytes_ = 0;
    std::uint64_t revision_ = 0;
};

// Request: magic + nonzero subscription id + 0 (unsubscribe) or 1 (subscribe).
struct ClipboardHistoryRequest {
    std::uint32_t id;
    bool subscribe;
};
std::optional<ClipboardHistoryRequest> decode_clipboard_history_request(
    std::span<const std::uint8_t> message);

// Snapshot payload: status (0=enabled, 1=disabled) + count +
// [text size, Unix time in milliseconds (u64), UTF-8 bytes] for each entry.
std::vector<std::uint8_t> encode_clipboard_history_payload(const ClipboardHistory* history);
std::optional<ClipboardHistory> decode_clipboard_history_payload(std::span<const std::uint8_t> bytes);

// Fragment: magic + subscription id + total payload size + offset + payload bytes.
std::vector<std::uint8_t> encode_clipboard_history_chunk(std::uint32_t id,
    std::span<const std::uint8_t> payload, std::size_t offset);

// One bounded snapshot per session; the reliable control channel is ordered.
class ClipboardHistoryTransfer {
public:
    void set_subscription(std::uint32_t id) {
        if (id_ == id) return;
        id_ = id;
        pause();
    }

    void pause() {
        revision_.reset();
        payload_ = std::vector<std::uint8_t>{};
        offset_ = 0;
    }

    template <class Snapshot, class Send, class Buffered, class StillRequested>
    void pump_batch(Snapshot&& snapshot, Send&& send, Buffered&& buffered, StillRequested&& requested) {
        if (!id_ || !requested(id_) || buffered() > kQueueLimit - kClipboardHistoryMaxMessage) return;
        if (payload_.empty()) {
            auto pending = snapshot(revision_);
            if (!pending) return;
            payload_ = std::move(*pending);
        }
        for (std::size_t i = 0; i < kMaxChunksPerBatch; ++i) {
            if (!requested(id_) || buffered() > kQueueLimit - kClipboardHistoryMaxMessage) return;
            const auto chunk = encode_clipboard_history_chunk(id_, payload_, offset_);
            if (chunk.empty() || !send(chunk)) return;
            offset_ += chunk.size() - kClipboardHistoryChunkHeaderSize;
            if (offset_ == payload_.size()) {
                payload_ = std::vector<std::uint8_t>{};
                offset_ = 0;
                return;
            }
        }
    }

private:
    static constexpr std::size_t kQueueLimit = 64 * 1024;
    static constexpr std::size_t kMaxChunksPerBatch = 4;
    std::uint32_t id_ = 0;
    std::optional<std::uint64_t> revision_;
    std::vector<std::uint8_t> payload_;
    std::size_t offset_ = 0;
};

} // namespace remoe
