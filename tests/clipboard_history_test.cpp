// Covers ClipboardHistory, the retention rules behind the clipboard-history panel.
//
// The panel promises "the last 50 text clips, at most 10 MB". Those numbers are only
// meaningful if the edge cases hold:
//
//   * copying the same text twice must not produce two identical rows;
//   * dropping old items must not leave byte_size_ lying (it decides the next trim);
//   * a single huge clip must survive alone - dropping it would show "nothing copied".
//
// Pure logic, no desktop and no file I/O, so it runs on any machine.

#include "clipboard_history.h"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& what) {
    if (condition) {
        std::printf("  ok   %s\n", what.c_str());
        return;
    }
    std::printf("  FAIL %s\n", what.c_str());
    ++g_failures;
}

using remoe::ClipboardHistory;

void test_newest_first() {
    ClipboardHistory history;
    history.record("one", 1);
    history.record("two", 2);
    history.record("three", 3);
    expect(history.size() == 3, "three distinct clips are kept");
    expect(history.entries()[0].text == "three", "the newest clip is first");
    expect(history.entries()[2].text == "one", "the oldest clip is last");
    expect(history.entries()[0].timestamp_ms == 3, "the stored timestamp is the recorded one");
}

void test_empty_is_not_an_entry() {
    ClipboardHistory history;
    expect(!history.record("", 1), "empty text does not change the history");
    expect(history.size() == 0, "clearing the clipboard does not add an empty row");
}

void test_duplicate_moves_to_front() {
    ClipboardHistory history;
    history.record("a", 1);
    history.record("b", 2);
    history.record("a", 3);
    expect(history.size() == 2, "a duplicate is collapsed, not appended");
    expect(history.entries()[0].text == "a", "the duplicate moves to the front");
    expect(history.entries()[0].timestamp_ms == 3, "the duplicate refreshes its timestamp");
    expect(history.entries()[1].text == "b", "the other entry keeps its position");
}

void test_capacity_is_newest_wins() {
    ClipboardHistory history(3, ClipboardHistory::kDefaultByteBudget);
    for (int i = 0; i < 5; ++i) history.record("item" + std::to_string(i), i);
    expect(history.size() == 3, "capacity limits the number of entries");
    expect(history.entries()[0].text == "item4", "the newest survives a capacity trim");
    expect(history.entries()[2].text == "item2", "the oldest beyond capacity is dropped");
}

void test_byte_budget_keeps_the_newest_alone() {
    ClipboardHistory history(50, 10);
    history.record("12345", 1);
    history.record("67890", 2);
    expect(history.size() == 2, "two clips fit in the budget");
    expect(history.byte_size() == 10, "byte_size tracks the stored bytes");
    history.record("abcdef", 3);
    // 16 > 10 after the new clip, so the oldest 5-byte clip goes first - but 11 is still over
    // budget, so the next oldest goes too. The budget is a hard total, not "drop exactly one".
    expect(history.size() == 1, "old clips are dropped until the total fits the byte budget");
    expect(history.entries()[0].text == "abcdef", "the new clip is first and survives");
    expect(history.byte_size() == 6, "byte_size tracks the trimmed total");
}

void test_single_oversized_clip_survives() {
    ClipboardHistory history(50, 4);
    history.record("123456789", 1);
    expect(history.size() == 1, "an oversized clip is still kept, alone");
    expect(history.byte_size() == 9, "its bytes are counted even though over budget");
}

void test_clear_and_limits() {
    ClipboardHistory history(50, 100);
    history.record("a", 1);
    history.record("b", 2);
    history.clear();
    expect(history.size() == 0, "clear removes every entry");
    expect(history.byte_size() == 0, "clear resets the byte count");

    history.record("a", 3);
    history.record("b", 4);
    history.set_limits(1, 0);
    expect(history.size() == 1, "set_limits trims immediately");
    expect(history.entries()[0].text == "b", "trimming keeps the newest");
}

} // namespace

int main() {
    std::printf("clipboard history\n");
    test_newest_first();
    test_empty_is_not_an_entry();
    test_duplicate_moves_to_front();
    test_capacity_is_newest_wins();
    test_byte_budget_keeps_the_newest_alone();
    test_single_oversized_clip_survives();
    test_clear_and_limits();
    if (g_failures != 0) {
        std::printf("%d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("all clipboard-history checks passed\n");
    return 0;
}
