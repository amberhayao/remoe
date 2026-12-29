#include "clipboard_history.h"

#include "protocol.h"

#include <algorithm>
#include <utility>

namespace remoe {
namespace {

void append_integer(std::vector<std::uint8_t>& bytes, std::uint64_t value, std::size_t width = 4) {
    for (std::size_t i = 0; i != width; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}

std::uint64_t read_integer(std::span<const std::uint8_t> bytes, std::size_t offset, std::size_t width = 4) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i != width; ++i) value |= std::uint64_t{bytes[offset + i]} << (i * 8);
    return value;
}

bool valid_text(std::string_view text) {
    if (text.empty() || text.size() > protocol::kMaxClipboardTextSize) return false;
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<std::uint8_t>(text[i++]);
        if (first == 0) return false;
        if (first <= 0x7f) continue;
        if (first < 0xc2 || first > 0xf4) return false;
        const std::size_t extra = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (extra > text.size() - i) return false;
        const auto second = static_cast<std::uint8_t>(text[i]);
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return false;
        for (std::size_t j = 0; j < extra; ++j) {
            if ((static_cast<std::uint8_t>(text[i++]) & 0xc0) != 0x80) return false;
        }
    }
    return true;
}

} // namespace

bool ClipboardHistory::record(std::string_view text, std::uint64_t timestamp_ms) {
    if (timestamp_ms > INT64_MAX || !valid_text(text)) return false;
    const auto existing = std::find_if(entries_.begin(), entries_.end(),
        [&](const auto& entry) { return entry.text == text; });
    if (existing != entries_.end()) {
        if (existing == entries_.begin() && existing->timestamp_ms == timestamp_ms) return false;
        ClipboardHistoryEntry entry = std::move(*existing);
        entries_.erase(existing);
        entry.timestamp_ms = timestamp_ms;
        entries_.insert(entries_.begin(), std::move(entry));
    } else {
        entries_.insert(entries_.begin(), ClipboardHistoryEntry{std::string(text), timestamp_ms});
        text_bytes_ += text.size();
        while (entries_.size() > kClipboardHistoryMaxEntries || text_bytes_ > kClipboardHistoryMaxBytes) {
            text_bytes_ -= entries_.back().text.size();
            entries_.pop_back();
        }
    }
    ++revision_;
    return true;
}

std::optional<ClipboardHistoryRequest> decode_clipboard_history_request(
    std::span<const std::uint8_t> message) {
    if (message.size() != 12 || read_integer(message, 0) != kClipboardHistoryRequestMagic) return std::nullopt;
    const auto id = static_cast<std::uint32_t>(read_integer(message, 4));
    const auto action = read_integer(message, 8);
    if (id == 0 || action > 1) return std::nullopt;
    return ClipboardHistoryRequest{id, action == 1};
}

std::vector<std::uint8_t> encode_clipboard_history_payload(const ClipboardHistory* history) {
    std::vector<std::uint8_t> payload;
    append_integer(payload, history ? 0 : 1);
    append_integer(payload, history ? history->entries().size() : 0);
    if (history) {
        for (const auto& entry : history->entries()) {
            append_integer(payload, entry.text.size());
            append_integer(payload, entry.timestamp_ms, 8);
            payload.insert(payload.end(), entry.text.begin(), entry.text.end());
        }
    }
    return payload;
}

std::optional<ClipboardHistory> decode_clipboard_history_payload(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < kClipboardHistoryPayloadHeaderSize || bytes.size() > kClipboardHistoryMaxPayload ||
        read_integer(bytes, 0) != 0) return std::nullopt;
    const auto count = read_integer(bytes, 4);
    if (count > kClipboardHistoryMaxEntries || count >
        (bytes.size() - kClipboardHistoryPayloadHeaderSize) / kClipboardHistoryEntryHeaderSize) return std::nullopt;
    std::vector<ClipboardHistoryEntry> entries;
    std::size_t offset = kClipboardHistoryPayloadHeaderSize;
    std::uint64_t total_text = 0;
    for (std::size_t i = 0; i < count; ++i) {
        if (bytes.size() - offset < kClipboardHistoryEntryHeaderSize) return std::nullopt;
        const auto length = static_cast<std::size_t>(read_integer(bytes, offset));
        const auto timestamp = read_integer(bytes, offset + 4, 8);
        offset += kClipboardHistoryEntryHeaderSize;
        total_text += length;
        if (length == 0 || length > protocol::kMaxClipboardTextSize || length > bytes.size() - offset ||
            total_text > kClipboardHistoryMaxBytes) return std::nullopt;
        entries.push_back({std::string(reinterpret_cast<const char*>(bytes.data() + offset), length), timestamp});
        offset += length;
    }
    if (offset != bytes.size()) return std::nullopt;
    ClipboardHistory history;
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        if (!history.record(it->text, it->timestamp_ms)) return std::nullopt;
    }
    if (history.entries().size() != count) return std::nullopt;
    return history;
}

std::vector<std::uint8_t> encode_clipboard_history_chunk(std::uint32_t id,
    std::span<const std::uint8_t> payload, std::size_t offset) {
    if (id == 0 || payload.size() < kClipboardHistoryPayloadHeaderSize ||
        payload.size() > kClipboardHistoryMaxPayload || offset >= payload.size()) return {};
    const auto data = payload.subspan(offset, (std::min)(payload.size() - offset,
        kClipboardHistoryMaxMessage - kClipboardHistoryChunkHeaderSize));
    std::vector<std::uint8_t> message;
    message.reserve(kClipboardHistoryChunkHeaderSize + data.size());
    append_integer(message, kClipboardHistoryChunkMagic);
    append_integer(message, id);
    append_integer(message, payload.size());
    append_integer(message, offset);
    message.insert(message.end(), data.begin(), data.end());
    return message;
}

} // namespace remoe
