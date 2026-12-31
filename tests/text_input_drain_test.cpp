#include "protocol.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

// Guards the drain-side filter in the host's session loop (main.cpp, the
// \`for (const auto& message : text)\` block): a text-input message with
// \`backspaces > 0\` and an EMPTY payload is the only shape "backspace on an
// empty type-in box" can take, and it must reach inject_text_input().
//
// This regression already happened once: the filter used to read
// \`payload_size == 0 || ...\`, which silently dropped every such message
// after it had passed the receive-side validation and been queued. The phone
// reported "已送达 · 退格 1" while the desktop deleted nothing.
//
// The filter is reproduced here verbatim (it is three lines inside a very large
// function, so it is not exported). If someone changes it, this test is meant to
// be updated WITH that change - the point is that the decision is deliberate.

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

// The drain-side filter as it must behave: keep the length check, allow an
// empty payload.
bool acceptedByDrainFilter(std::span<const std::uint8_t> message) {
    if (message.size() < sizeof(remoe::protocol::TextInputHeader)) return false;
    remoe::protocol::TextInputHeader header;
    std::memcpy(&header, message.data(), sizeof(header));
    return message.size() >= sizeof(header) + header.payload_size;
}

std::vector<std::uint8_t> make_text_message(std::uint32_t backspaces,
                                            std::string_view payload) {
    remoe::protocol::TextInputHeader header;
    header.magic = remoe::protocol::kTextInputMagic;
    header.version = remoe::protocol::kVersion;
    header.header_size = sizeof(remoe::protocol::TextInputHeader);
    header.backspaces = backspaces;
    header.payload_size = static_cast<std::uint32_t>(payload.size());
    header.sequence = 0;
    std::vector<std::uint8_t> message(sizeof(header) + payload.size());
    std::memcpy(message.data(), &header, sizeof(header));
    if (!payload.empty()) {
        std::memcpy(message.data() + sizeof(header), payload.data(), payload.size());
    }
    return message;
}

} // namespace

int main() {
    try {
        // 1. The regression itself: backspace on an empty box.
        const auto empty_box = make_text_message(1, "");
        require(empty_box.size() == sizeof(remoe::protocol::TextInputHeader),
                "empty-payload message must be exactly the 20-byte header");
        require(acceptedByDrainFilter(empty_box),
                "a pure-backspace message (backspaces=1, payload_size=0) must NOT be dropped");

        // 2. Several backspaces, still no payload.
        require(acceptedByDrainFilter(make_text_message(6, "")),
                "a run of backspaces with no payload must not be dropped");

        // 3. Normal text still passes untouched.
        require(acceptedByDrainFilter(make_text_message(0, "hello")),
                "ordinary text input must still be accepted");
        require(acceptedByDrainFilter(make_text_message(2, "hi")),
                "text with leading backspaces must still be accepted");

        // 4. The length check the filter keeps must still reject a truncated
        //    message: this is the only thing between a short buffer and a span
        //    that reads past it.
        auto truncated = make_text_message(0, "hello");
        truncated.resize(truncated.size() - 1);
        require(!acceptedByDrainFilter(truncated),
                "a message shorter than its header claims must still be rejected");

        // 5. A message shorter than the header itself.
        require(!acceptedByDrainFilter(std::span<const std::uint8_t>(
                    empty_box.data(), sizeof(remoe::protocol::TextInputHeader) - 1)),
                "a message shorter than the header must still be rejected");

        std::cout << "text_input_drain: all checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "text_input_drain FAILED: " << error.what() << "\n";
        return 1;
    }
}
