#include "clipboard.h"

#include "clipboard_privacy.h"
#include "protocol.h"

#include <Windows.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace remoe {
namespace {

bool open_clipboard_with_retry() {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(nullptr)) return true;
        Sleep(5);
    }
    return false;
}

// See Microsoft Win32 "Cloud Clipboard and Clipboard History Formats".
// The legacy viewer marker is also used by applications such as KeePass.
bool opened_clipboard_allows_text_sync() {
    const clipboard_detail::PrivacyFormats formats{
        RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"),
        RegisterClipboardFormatW(L"Clipboard Viewer Ignore"),
        RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"),
        RegisterClipboardFormatW(L"CanUploadToCloudClipboard"),
    };
    return clipboard_detail::allows_text_sync(formats,
        [](UINT previous) -> std::optional<UINT> {
            SetLastError(ERROR_SUCCESS);
            const UINT next = EnumClipboardFormats(previous);
            if (!next && GetLastError() != ERROR_SUCCESS) return std::nullopt;
            return next;
        },
        [](UINT format) -> std::optional<std::uint32_t> {
            const HGLOBAL data = GetClipboardData(format);
            // GlobalAlloc can round the allocation up; only the first DWORD is meaningful.
            if (!data || GlobalSize(data) < sizeof(DWORD)) return std::nullopt;
            const void* bytes = GlobalLock(data);
            if (!bytes) return std::nullopt;
            DWORD value = 0;
            std::memcpy(&value, bytes, sizeof(value));
            SetLastError(ERROR_SUCCESS);
            if (!GlobalUnlock(data) && GetLastError() != ERROR_SUCCESS) return std::nullopt;
            return static_cast<std::uint32_t>(value);
        });
}

} // namespace

std::optional<std::string> read_clipboard_text() {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !open_clipboard_with_retry()) {
        return std::nullopt;
    }
    struct ClipboardCloser {
        ~ClipboardCloser() { CloseClipboard(); }
    } closer;
    if (!opened_clipboard_allows_text_sync()) return std::nullopt;
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (!data) return std::nullopt;
    const auto* text = static_cast<const wchar_t*>(GlobalLock(data));
    if (!text) return std::nullopt;
    const std::size_t capacity = GlobalSize(data) / sizeof(wchar_t);
    const std::size_t length = wcsnlen_s(text, capacity);
    if (capacity == 0 || length == capacity ||
        length > protocol::kMaxClipboardTextSize) {
        GlobalUnlock(data);
        return std::nullopt;
    }
    std::string utf8;
    if (length != 0) {
        const int required = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text,
            static_cast<int>(length), nullptr, 0, nullptr, nullptr);
        if (required <= 0 || static_cast<std::size_t>(required) >
                protocol::kMaxClipboardTextSize) {
            GlobalUnlock(data);
            return std::nullopt;
        }
        utf8.resize(static_cast<std::size_t>(required));
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, static_cast<int>(length),
                            utf8.data(), required, nullptr, nullptr);
    }
    GlobalUnlock(data);
    return utf8;
}

bool write_clipboard_text(std::string_view utf8) {
    if (utf8.size() > protocol::kMaxClipboardTextSize) return false;
    int wide_length = 0;
    if (!utf8.empty()) {
        wide_length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                          static_cast<int>(utf8.size()), nullptr, 0);
        if (wide_length <= 0) return false;
    }
    const std::size_t bytes = (static_cast<std::size_t>(wide_length) + 1) * sizeof(wchar_t);
    HGLOBAL storage = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!storage) return false;
    auto* output = static_cast<wchar_t*>(GlobalLock(storage));
    if (!output) {
        GlobalFree(storage);
        return false;
    }
    if (wide_length != 0) {
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                            static_cast<int>(utf8.size()), output, wide_length);
    }
    output[wide_length] = L'\0';
    GlobalUnlock(storage);
    if (!open_clipboard_with_retry()) {
        GlobalFree(storage);
        return false;
    }
    const bool accepted = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, storage);
    CloseClipboard();
    if (!accepted) GlobalFree(storage);
    return accepted;
}

std::vector<std::uint8_t> make_clipboard_message(std::string_view text,
                                                  std::uint32_t sequence) {
    if (text.size() > protocol::kMaxClipboardTextSize) {
        throw std::length_error("clipboard text exceeds the protocol limit");
    }
    protocol::ClipboardHeader header;
    header.payload_size = static_cast<std::uint32_t>(text.size());
    header.sequence = sequence;
    std::vector<std::uint8_t> message(sizeof(header) + text.size());
    std::memcpy(message.data(), &header, sizeof(header));
    if (!text.empty()) std::memcpy(message.data() + sizeof(header), text.data(), text.size());
    return message;
}

bool validate_clipboard_message(std::span<const std::uint8_t> message) {
    if (message.size() < sizeof(protocol::ClipboardHeader)) return false;
    protocol::ClipboardHeader header;
    std::memcpy(&header, message.data(), sizeof(header));
    return header.magic == protocol::kClipboardMagic &&
        header.version == protocol::kVersion && header.header_size == sizeof(header) &&
        header.payload_size <= protocol::kMaxClipboardTextSize &&
        message.size() == sizeof(header) + header.payload_size;
}

std::string_view clipboard_message_text(std::span<const std::uint8_t> message) {
    return {reinterpret_cast<const char*>(message.data() + sizeof(protocol::ClipboardHeader)),
            message.size() - sizeof(protocol::ClipboardHeader)};
}

namespace {

// Minimal well-formed UTF-8 check (RFC 3629): rejects overlong forms, surrogate halves and
// code points above U+10FFFF. The decoder is the trust boundary, so it validates rather than
// assuming the host wrote the bytes.
bool valid_utf8(std::string_view text) {
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        if (lead < 0x80) {
            ++index;
            continue;
        }
        std::size_t length = 0;
        std::uint32_t codepoint = 0;
        if ((lead & 0xE0) == 0xC0) {
            length = 2;
            codepoint = lead & 0x1Fu;
        } else if ((lead & 0xF0) == 0xE0) {
            length = 3;
            codepoint = lead & 0x0Fu;
        } else if ((lead & 0xF8) == 0xF0) {
            length = 4;
            codepoint = lead & 0x07u;
        } else {
            return false;
        }
        if (index + length > text.size()) return false;
        for (std::size_t offset = 1; offset < length; ++offset) {
            const auto continuation = static_cast<unsigned char>(text[index + offset]);
            if ((continuation & 0xC0) != 0x80) return false;
            codepoint = (codepoint << 6) | (continuation & 0x3Fu);
        }
        // Overlong encodings, UTF-16 surrogate halves, and values beyond Unicode.
        if ((length == 2 && codepoint < 0x80) || (length == 3 && codepoint < 0x800) ||
            (length == 4 && codepoint < 0x10000) ||
            (codepoint >= 0xD800 && codepoint <= 0xDFFF) ||
            codepoint > 0x10FFFF) {
            return false;
        }
        index += length;
    }
    return true;
}

std::uint32_t read_u32(const std::uint8_t* data) {
    return static_cast<std::uint32_t>(data[0]) |
        (static_cast<std::uint32_t>(data[1]) << 8) |
        (static_cast<std::uint32_t>(data[2]) << 16) |
        (static_cast<std::uint32_t>(data[3]) << 24);
}

std::uint64_t read_u64(const std::uint8_t* data) {
    std::uint64_t value = 0;
    for (int shift = 0; shift < 64; shift += 8) {
        value |= static_cast<std::uint64_t>(data[shift / 8]) << shift;
    }
    return value;
}

} // namespace

std::vector<std::uint8_t> make_clipboard_history_message(const ClipboardHistory& history,
                                                        std::uint32_t sequence) {
    std::size_t payload_size = 0;
    for (const auto& entry : history.entries()) {
        payload_size += sizeof(std::uint32_t) + sizeof(std::uint64_t) + entry.text.size();
    }
    if (payload_size > protocol::kMaxClipboardHistoryBytes ||
        history.size() > protocol::kMaxClipboardHistoryEntries) {
        throw std::length_error("clipboard history exceeds the protocol limits");
    }
    protocol::ClipboardHistoryHeader header;
    header.payload_size = static_cast<std::uint32_t>(payload_size);
    header.entry_count = static_cast<std::uint32_t>(history.size());
    header.sequence = sequence;

    std::vector<std::uint8_t> message(sizeof(header) + payload_size);
    std::memcpy(message.data(), &header, sizeof(header));
    std::uint8_t* cursor = message.data() + sizeof(header);
    for (const auto& entry : history.entries()) {
        const std::uint32_t size = static_cast<std::uint32_t>(entry.text.size());
        for (int shift = 0; shift < 32; shift += 8) {
            *cursor++ = static_cast<std::uint8_t>((size >> shift) & 0xFFu);
        }
        for (int shift = 0; shift < 64; shift += 8) {
            *cursor++ = static_cast<std::uint8_t>((entry.timestamp_ms >> shift) & 0xFFu);
        }
        if (!entry.text.empty()) {
            std::memcpy(cursor, entry.text.data(), entry.text.size());
            cursor += entry.text.size();
        }
    }
    return message;
}

bool decode_clipboard_history_message(std::span<const std::uint8_t> message,
                                      ClipboardHistory& out) {
    if (message.size() < sizeof(protocol::ClipboardHistoryHeader)) return false;
    protocol::ClipboardHistoryHeader header;
    std::memcpy(&header, message.data(), sizeof(header));
    const bool shape_ok = header.magic == protocol::kClipboardHistoryMagic &&
        header.version == protocol::kVersion &&
        header.header_size == sizeof(header) &&
        header.payload_size <= protocol::kMaxClipboardHistoryBytes &&
        header.entry_count <= protocol::kMaxClipboardHistoryEntries &&
        message.size() == sizeof(header) + header.payload_size;
    if (!shape_ok) return false;

    // A forged entry_count cannot make this loop: it is checked against the bytes that are
    // actually present before the first iteration.
    const std::size_t minimum_entry_bytes = sizeof(std::uint32_t) + sizeof(std::uint64_t);
    if (header.entry_count > header.payload_size / minimum_entry_bytes) return false;

    std::vector<ClipboardHistory::Entry> entries;
    entries.reserve(header.entry_count);
    const std::uint8_t* cursor = message.data() + sizeof(header);
    const std::uint8_t* const end = cursor + header.payload_size;
    for (std::uint32_t index = 0; index < header.entry_count; ++index) {
        if (static_cast<std::size_t>(end - cursor) < minimum_entry_bytes) return false;
        const std::uint32_t text_size = read_u32(cursor);
        const std::uint64_t timestamp_ms = read_u64(cursor + sizeof(std::uint32_t));
        cursor += minimum_entry_bytes;
        if (text_size > static_cast<std::size_t>(end - cursor)) return false;
        const std::string_view text(reinterpret_cast<const char*>(cursor), text_size);
        if (!valid_utf8(text)) return false;
        entries.push_back(ClipboardHistory::Entry{std::string(text), timestamp_ms});
        cursor += text_size;
    }
    if (cursor != end) return false;

    out.clear();
    out.set_limits(protocol::kMaxClipboardHistoryEntries,
                   protocol::kMaxClipboardHistoryBytes);
    // `record` inserts at the front; feed oldest-last so iteration reconstructs the order.
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        out.record(it->text, it->timestamp_ms);
    }
    return true;
}

namespace {

std::string json_escape(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 16);
    for (const char raw : text) {
        const auto character = static_cast<unsigned char>(raw);
        switch (character) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (character < 0x20) {
                static constexpr char kHex[] = "0123456789abcdef";
                out += "\\u00";
                out += kHex[(character >> 4) & 0x0F];
                out += kHex[character & 0x0F];
            } else {
                out += raw;
            }
        }
    }
    return out;
}

// A deliberately small JSON reader for the shape this file writes itself. It is not a
// general-purpose parser; unknown fields are skipped by scanning to the next delimiter, and
// malformed input makes the whole load fail (the caller then starts empty).
bool parse_history_json(std::string_view json, std::vector<ClipboardHistory::Entry>& entries) {
    std::size_t position = 0;
    const auto skip_space = [&] {
        while (position < json.size() &&
               (json[position] == ' ' || json[position] == '\n' || json[position] == '\r' ||
                json[position] == '\t')) {
            ++position;
        }
    };
    const auto expect = [&](char wanted) {
        skip_space();
        if (position >= json.size() || json[position] != wanted) return false;
        ++position;
        return true;
    };
    const auto parse_string = [&](std::string& out) {
        skip_space();
        if (position >= json.size() || json[position] != '"') return false;
        ++position;
        out.clear();
        while (position < json.size()) {
            const char character = json[position++];
            if (character == '"') return true;
            if (character != '\\') {
                out += character;
                continue;
            }
            if (position >= json.size()) return false;
            const char escape = json[position++];
            switch (escape) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                if (position + 4 > json.size()) return false;
                unsigned value = 0;
                for (int digit = 0; digit < 4; ++digit) {
                    const char hex = json[position++];
                    value <<= 4;
                    if (hex >= '0' && hex <= '9') value |= static_cast<unsigned>(hex - '0');
                    else if (hex >= 'a' && hex <= 'f') value |= static_cast<unsigned>(hex - 'a' + 10);
                    else if (hex >= 'A' && hex <= 'F') value |= static_cast<unsigned>(hex - 'A' + 10);
                    else return false;
                }
                // The writer only emits \u00XX for control characters, all of which are ASCII.
                if (value > 0x7F) return false;
                out += static_cast<char>(value);
                break;
            }
            default: return false;
            }
        }
        return false;
    };
    const auto parse_u64 = [&](std::uint64_t& value) {
        skip_space();
        if (position >= json.size() || json[position] < '0' || json[position] > '9') return false;
        value = 0;
        while (position < json.size() && json[position] >= '0' && json[position] <= '9') {
            const std::uint64_t digit = static_cast<std::uint64_t>(json[position++] - '0');
            if (value > (UINT64_MAX - digit) / 10) return false;
            value = value * 10 + digit;
        }
        return true;
    };

    if (!expect('{')) return false;
    bool saw_items = false;
    while (true) {
        skip_space();
        if (position < json.size() && json[position] == '}') {
            ++position;
            break;
        }
        std::string key;
        if (!parse_string(key)) return false;
        if (!expect(':')) return false;
        if (key == "items") {
            if (!expect('[')) return false;
            saw_items = true;
            while (true) {
                skip_space();
                if (position < json.size() && json[position] == ']') {
                    ++position;
                    break;
                }
                if (!expect('{')) return false;
                ClipboardHistory::Entry entry;
                bool has_text = false;
                while (true) {
                    skip_space();
                    if (position < json.size() && json[position] == '}') {
                        ++position;
                        break;
                    }
                    std::string field;
                    if (!parse_string(field)) return false;
                    if (!expect(':')) return false;
                    if (field == "text") {
                        if (!parse_string(entry.text)) return false;
                        has_text = true;
                    } else if (field == "timestamp_ms") {
                        if (!parse_u64(entry.timestamp_ms)) return false;
                    } else {
                        std::string ignored;
                        if (position < json.size() && json[position] == '"') {
                            if (!parse_string(ignored)) return false;
                        } else {
                            std::uint64_t ignored_number = 0;
                            if (!parse_u64(ignored_number)) return false;
                        }
                    }
                    skip_space();
                    if (position < json.size() && json[position] == ',') {
                        ++position;
                        continue;
                    }
                    if (position < json.size() && json[position] == '}') {
                        ++position;
                        break;
                    }
                    return false;
                }
                if (!has_text) return false;
                entries.push_back(std::move(entry));
                skip_space();
                if (position < json.size() && json[position] == ',') {
                    ++position;
                    continue;
                }
                if (position < json.size() && json[position] == ']') {
                    ++position;
                    break;
                }
                return false;
            }
        } else {
            // Unknown top-level field: skip a string or number. This keeps the file readable
            // if a future version adds fields.
            if (position < json.size() && json[position] == '"') {
                std::string ignored;
                if (!parse_string(ignored)) return false;
            } else if (position < json.size() && json[position] == '[') {
                // Skip a nested array by bracket matching (only strings can contain brackets,
                // and parse_string above is not used here; the writer never emits one).
                int depth = 0;
                do {
                    if (position >= json.size()) return false;
                    const char character = json[position++];
                    if (character == '[') ++depth;
                    else if (character == ']') --depth;
                } while (depth > 0);
            } else {
                std::uint64_t ignored_number = 0;
                if (!parse_u64(ignored_number)) return false;
            }
        }
        skip_space();
        if (position < json.size() && json[position] == ',') {
            ++position;
            continue;
        }
        if (position < json.size() && json[position] == '}') {
            ++position;
            break;
        }
        return false;
    }
    if (!saw_items) return false;
    skip_space();
    return position == json.size();
}

} // namespace

std::filesystem::path clipboard_history_path() {
    wchar_t base[MAX_PATH]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", base, static_cast<DWORD>(std::size(base)));
    if (length == 0 || length >= std::size(base)) {
        return std::filesystem::path(L"clipboard-history.json");
    }
    return std::filesystem::path(base) / L"remoe" / L"clipboard-history.json";
}

bool load_clipboard_history(const std::filesystem::path& path, ClipboardHistory& history) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::string contents((std::istreambuf_iterator<char>(input)),
                         std::istreambuf_iterator<char>());
    std::vector<ClipboardHistory::Entry> entries;
    if (!parse_history_json(contents, entries)) return false;
    history.clear();
    history.set_limits(protocol::kMaxClipboardHistoryEntries,
                       protocol::kMaxClipboardHistoryBytes);
    // The file is stored oldest-last (newest first); record from the back so the reconstructed
    // order matches what was saved.
    for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
        history.record(it->text, it->timestamp_ms);
    }
    return true;
}

bool save_clipboard_history(const std::filesystem::path& path, const ClipboardHistory& history) {
    std::error_code ignored;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), ignored);
    }
    std::string json = "{\n  \"version\": 1,\n  \"items\": [\n";
    const auto& entries = history.entries();
    for (std::size_t index = 0; index < entries.size(); ++index) {
        json += "    {\"text\": \"";
        json += json_escape(entries[index].text);
        json += "\", \"timestamp_ms\": ";
        json += std::to_string(entries[index].timestamp_ms);
        json += "}";
        if (index + 1 != entries.size()) json += ",";
        json += "\n";
    }
    json += "  ]\n}\n";

    const std::filesystem::path temporary = path.wstring() + L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) return false;
        output.write(json.data(), static_cast<std::streamsize>(json.size()));
        if (!output) return false;
    }
    std::filesystem::rename(temporary, path, ignored);
    if (ignored) {
        std::filesystem::remove(temporary, ignored);
        return false;
    }
    return true;
}

} // namespace remoe
