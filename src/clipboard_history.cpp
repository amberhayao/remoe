#include "clipboard_history.h"

#include <algorithm>
#include <utility>

namespace remoe {

ClipboardHistory::ClipboardHistory(std::size_t capacity, std::size_t byte_budget)
    : capacity_(capacity), byte_budget_(byte_budget) {
    // 0 would mean "keep nothing", which is never what a caller wants; fall back to the
    // defaults rather than silently recording into a black hole.
    if (capacity_ == 0) capacity_ = kDefaultCapacity;
    if (byte_budget_ == 0) byte_budget_ = kDefaultByteBudget;
}

bool ClipboardHistory::record(std::string_view text, std::uint64_t timestamp_ms) {
    if (text.empty()) return false;

    // Copying the same text again is a "use", not a new item: move it to the front so the
    // most recently copied string is always first, and never show two identical rows.
    auto existing = std::find_if(entries_.begin(), entries_.end(),
                                 [&](const Entry& entry) { return entry.text == text; });
    if (existing != entries_.end()) {
        Entry moved = std::move(*existing);
        entries_.erase(existing);
        moved.timestamp_ms = timestamp_ms;
        entries_.insert(entries_.begin(), std::move(moved));
        // The set of bytes did not change, only their order and one timestamp.
        return true;
    }

    Entry entry;
    entry.text.assign(text.data(), text.size());
    entry.timestamp_ms = timestamp_ms;
    byte_size_ += entry.text.size();
    entries_.insert(entries_.begin(), std::move(entry));
    trim();
    return true;
}

void ClipboardHistory::clear() {
    entries_.clear();
    byte_size_ = 0;
}

void ClipboardHistory::set_limits(std::size_t capacity, std::size_t byte_budget) {
    capacity_ = capacity == 0 ? kDefaultCapacity : capacity;
    byte_budget_ = byte_budget == 0 ? kDefaultByteBudget : byte_budget;
    trim();
}

void ClipboardHistory::trim() {
    // Trim from the back (oldest first). The newest entry is never dropped, even when it alone
    // exceeds the byte budget: with an empty history that is the one item a clipboard panel
    // still has to be able to show, and dropping it would present "nothing was copied".
    while (entries_.size() > capacity_) {
        byte_size_ -= entries_.back().text.size();
        entries_.pop_back();
    }
    while (entries_.size() > 1 && byte_size_ > byte_budget_) {
        byte_size_ -= entries_.back().text.size();
        entries_.pop_back();
    }
}

} // namespace remoe
