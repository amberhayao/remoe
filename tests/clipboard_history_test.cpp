#include "clipboard_history.h"

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

std::string hex(std::span<const std::uint8_t> bytes) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string result;
    for (const auto byte : bytes) {
        result += digits[byte >> 4];
        result += digits[byte & 15];
    }
    return result;
}

} // namespace

int main() {
    using namespace remoe;
    ClipboardHistory history;
    check(history.record("first", 1), "first text not saved");
    check(history.record("中文😀", 0x0102030405060708), "UTF-8 text not saved");
    check(!history.record("", 0), "empty text was saved");
    check(!history.record(std::string_view("x\0y", 3), 0), "NUL text was saved");
    check(!history.record("\xed\xa0\x80", 0), "invalid UTF-8 was saved");
    const auto payload = encode_clipboard_history_payload(&history);
    const auto packet = encode_clipboard_history_chunk(1, payload, 0);
    // The Android test decodes this same fixed cross-language sample.
    check(hex(packet) == "434c5048010000002f0000000000000000000000020000000a0000000807060504030201e4b8ade69687f09f98800500000001000000000000006669727374",
        "wire sample mismatch");
    const auto decoded = decode_clipboard_history_payload(payload);
    check(decoded && decoded->entries().size() == 2 && decoded->entries()[0].text == "中文😀", "snapshot round trip");
    check(!decode_clipboard_history_payload(std::span(payload).first(payload.size() - 1)), "truncated payload accepted");
    auto modified = payload;
    modified.push_back(0);
    check(!decode_clipboard_history_payload(modified), "trailing bytes accepted");
    modified = payload;
    modified[4] = 99;
    check(!decode_clipboard_history_payload(modified), "overlarge count accepted");
    check(history.record("first", 9) && history.entries().size() == 2 &&
        history.entries().front().timestamp_ms == 9 && history.entries().front().text == "first", "duplicate move failed");

    std::vector<std::uint8_t> request{0x43, 0x4c, 0x48, 0x51, 1, 0, 0, 0, 1, 0, 0, 0};
    auto subscription = decode_clipboard_history_request(request);
    check(subscription && subscription->id == 1 && subscription->subscribe, "subscribe not decoded");
    request[8] = 0;
    subscription = decode_clipboard_history_request(request);
    check(subscription && !subscription->subscribe, "unsubscribe not decoded");
    request[8] = 2;
    check(!decode_clipboard_history_request(request), "unknown subscription action accepted");
    request[8] = 1;
    request[4] = 0;
    check(!decode_clipboard_history_request(request), "zero subscription id accepted");

    ClipboardHistory count_limited;
    for (int i = 0; i < 51; ++i) count_limited.record(std::to_string(i), i);
    check(count_limited.entries().size() == 50 && count_limited.entries().back().text == "1", "count limit");
    ClipboardHistory bytes_limited;
    const auto limit = kClipboardHistoryMaxBytes / 10;
    for (int i = 0; i < 11; ++i) bytes_limited.record(std::string(limit, static_cast<char>('a' + i)), i);
    check(bytes_limited.entries().size() == 10 && bytes_limited.entries().back().text.front() == 'b', "byte limit");
    check(!bytes_limited.record(std::string(limit + 1, 'x'), 0), "oversized entry accepted");

    ClipboardHistoryTransfer transfer;
    std::size_t buffered = 0;
    std::size_t chunks = 0;
    std::size_t snapshots = 0;
    std::uint32_t wanted = 4;
    const auto large = encode_clipboard_history_payload(&bytes_limited);
    const auto pump = [&] {
        transfer.pump_batch([&](auto& revision) -> std::optional<std::vector<std::uint8_t>> {
            if (revision) return std::nullopt;
            revision = 1;
            ++snapshots;
            return large;
        }, [&](auto chunk) {
            check(chunk.size() <= kClipboardHistoryMaxMessage, "message exceeds control-channel limit");
            buffered += chunk.size();
            ++chunks;
            return true;
        }, [&] { return buffered; }, [&](auto id) { return id == wanted; });
    };
    pump();
    check(!chunks && !snapshots, "unsolicited data sent");
    transfer.set_subscription(wanted);
    buffered = 64 * 1024;
    pump();
    check(!chunks && !snapshots, "snapshot allocated under backpressure");
    buffered = 0;
    pump();
    check(chunks == 4 && snapshots == 1 && buffered <= 64 * 1024, "incorrect bounded batch");
    wanted = 0;
    buffered = 0;
    pump();
    check(chunks == 4, "transfer continued once unsubscribed");
    transfer.set_subscription(0);
    wanted = 5;
    transfer.set_subscription(wanted);
    pump();
    check(chunks == 8 && snapshots == 2, "fresh subscription did not start a snapshot");
    std::cout << "Clipboard history protocol, bounds and transfer checks passed\n";
}
