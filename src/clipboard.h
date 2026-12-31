#pragma once

#include "clipboard_history.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace remoe {

// Text-only Windows clipboard helpers. Text is UTF-8 at this boundary.
// Reading for automatic sync/history returns nullopt for private, unavailable, or
// unreadable items; allowed empty text remains an empty string.
std::optional<std::string> read_clipboard_text();
bool write_clipboard_text(std::string_view utf8);

std::vector<std::uint8_t> make_clipboard_message(std::string_view text,
                                                  std::uint32_t sequence);
bool validate_clipboard_message(std::span<const std::uint8_t> message);
std::string_view clipboard_message_text(std::span<const std::uint8_t> message);

/**
 * Serialises [history] into a kClipboardHistoryMagic message.
 *
 * Throws std::length_error when the encoded payload would exceed the protocol limits. The
 * caller trims the history to fit before calling; this check is a backstop, because a wire
 * format that can be made to overflow by copying a lot of text is not one worth shipping.
 */
std::vector<std::uint8_t> make_clipboard_history_message(const ClipboardHistory& history,
                                                        std::uint32_t sequence);

/**
 * Decodes a history message into [out].
 *
 * Rejects a wrong magic/version/header size, a payload size or entry count over the protocol
 * limits, an entry that runs past the payload, and invalid UTF-8. The entry count is checked
 * against what the payload can actually hold before iterating, so a forged count cannot make
 * this loop.
 *
 * @return false when the message is malformed; [out] is then unspecified.
 */
bool decode_clipboard_history_message(std::span<const std::uint8_t> message,
                                      ClipboardHistory& out);

/**
 * Persistence for the host history: `%LOCALAPPDATA%\remoe\clipboard-history.json`.
 *
 * The format is deliberately simple JSON (`items` array of `text` / `timestamp_ms`), written
 * atomically through a temporary file. Invalid or missing data yields an empty history rather
 * than an error: history is a convenience, and a corrupt file must not stop a host from
 * starting or from keeping the current clipboard working.
 *
 * ★ The file contains whatever the user copied, which can be sensitive. It is written only
 *   when the host is already recording history; see main.cpp's gate.
 */
std::filesystem::path clipboard_history_path();
bool load_clipboard_history(const std::filesystem::path& path, ClipboardHistory& history);
bool save_clipboard_history(const std::filesystem::path& path, const ClipboardHistory& history);

} // namespace remoe
