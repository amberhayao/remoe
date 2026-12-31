#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace remoe {

/**
 * The host's own rolling text-clipboard history.
 *
 * ## Why this exists instead of Windows' own history
 *
 * Windows keeps up to 25 items in its Win+V history, but that store is a WinRT API
 * (`Windows.ApplicationModel.DataTransfer.Clipboard::GetHistoryItemsAsync`) with
 * package-identity caveats, it is off by default, and it can contain images and files this
 * protocol deliberately cannot carry. The host instead records what it already observes in
 * its session loop: every change of the text clipboard. That gives a history that works on
 * every supported Windows version, is text-only by construction, and whose retention policy
 * is ours (the user asked for 50 items / 10 MB).
 *
 * ## What is stored
 *
 * Only `CF_UNICODETEXT` converted to UTF-8. The observer uses `read_clipboard_text()`
 * to exclude private or unreadable items before recording; this value type cannot
 * infer Windows privacy markers from an already captured string. Images, files and
 * rich formats are ignored.
 *
 * ## Retention
 *
 * Newest first, duplicates collapsed (copying the same text twice moves it to the front
 * rather than adding a second row). Two limits apply, and the tighter one wins:
 *
 *  * [capacity] items (50 by default);
 *  * [byte_budget] bytes of UTF-8 text in total (10 MiB by default).
 *
 * The current item always fits: a single text larger than the byte budget is kept alone
 * rather than dropped, because "the only thing on the clipboard" is exactly what a
 * clipboard panel must be able to show.
 *
 * ## Persistence
 *
 * The history is deliberately a value type with no file I/O, so the interesting rules are
 * testable without a desktop. `load_clipboard_history()` / `save_clipboard_history()` in
 * clipboard.cpp handle the JSON file; this class only decides what the list is.
 */
class ClipboardHistory {
public:
    /** One recorded clipboard text. */
    struct Entry {
        std::string text;
        /** Milliseconds since the Unix epoch, for display ordering and "x minutes ago". */
        std::uint64_t timestamp_ms = 0;
    };

    static constexpr std::size_t kDefaultCapacity = 50;
    static constexpr std::size_t kDefaultByteBudget = 10u * 1024u * 1024u;

    ClipboardHistory() = default;
    ClipboardHistory(std::size_t capacity, std::size_t byte_budget);

    /**
     * Records [text], newest first.
     *
     * Empty text is ignored (clearing the clipboard is not a history entry). Text identical
     * to an existing entry moves that entry to the front and refreshes its timestamp, so the
     * list never shows the same string twice. When over a limit the **oldest** entries are
     * dropped.
     *
     * @return true when the history changed (a new item or a move to the front), false when
     *         the text was empty or already the newest item with the same content.
     */
    bool record(std::string_view text, std::uint64_t timestamp_ms);

    /** Drops every entry. The capacity and byte budget are unchanged. */
    void clear();

    const std::vector<Entry>& entries() const noexcept { return entries_; }

    std::size_t size() const noexcept { return entries_.size(); }

    /** Total UTF-8 bytes currently stored, i.e. what the byte budget is checked against. */
    std::size_t byte_size() const noexcept { return byte_size_; }

    std::size_t capacity() const noexcept { return capacity_; }
    std::size_t byte_budget() const noexcept { return byte_budget_; }

    /** Replaces the limits, then trims to the new ones. Used when loading persisted data. */
    void set_limits(std::size_t capacity, std::size_t byte_budget);

private:
    void trim();

    std::vector<Entry> entries_;
    std::size_t byte_size_ = 0;
    std::size_t capacity_ = kDefaultCapacity;
    std::size_t byte_budget_ = kDefaultByteBudget;
};

} // namespace remoe
