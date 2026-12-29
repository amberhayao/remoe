#include "protocol.h"
#include "text_input.h"

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
void expect(bool value, std::string_view description) {
    if (!value) throw std::runtime_error(std::string(description));
}

std::vector<std::uint8_t> message(std::string_view text) {
    remoe::protocol::TextInputHeader header;
    header.payload_size = static_cast<std::uint32_t>(text.size());
    std::vector<std::uint8_t> bytes(sizeof(header) + text.size());
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::memcpy(bytes.data() + sizeof(header), text.data(), text.size());
    return bytes;
}
} // namespace

int main() {
    // Shared with Android's TextInputCodecTest, including unsigned sequence.
    const std::vector<std::uint8_t> golden{
        0x54, 0x45, 0x58, 0x54, 0x0c, 0x00, 0x10, 0x00,
        0x07, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
        0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x9a, 0x80,
    };
    const auto unicode = remoe::text_input_events(golden);
    expect(unicode && unicode->size() == 6, "Chinese and surrogate pair produce six events");
    const WORD units[]{0x4e2d, 0xd83d, 0xde80};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& down = (*unicode)[i * 2];
        const auto& up = (*unicode)[i * 2 + 1];
        expect(down.type == INPUT_KEYBOARD && down.ki.wVk == 0 && down.ki.wScan == units[i] &&
               down.ki.dwFlags == KEYEVENTF_UNICODE &&
               down.ki.dwExtraInfo == remoe::protocol::kInjectedInputMarker, "Unicode down event");
        expect(up.ki.wScan == units[i] && up.ki.dwFlags == (KEYEVENTF_UNICODE | KEYEVENTF_KEYUP),
               "Unicode release event");
    }
    const auto lines = remoe::text_input_events(message("a\r\nb\nc\rd\t"));
    expect(lines && lines->size() == 16, "CRLF produces only one Enter");
    for (std::size_t index : {2u, 6u, 10u, 14u}) {
        expect((*lines)[index].ki.dwFlags == KEYEVENTF_SCANCODE, "line ending and tab use scan codes");
        expect((*lines)[index].ki.wScan == (index == 14 ? 0x0f : 0x1c), "Enter/Tab scan code");
    }
    expect(remoe::text_input_events(message(""))->empty(), "empty text is a no-op");
    expect(remoe::text_input_events(message(std::string(4096, 'x')))->size() == 8192, "maximum payload");
    expect(!remoe::text_input_events(message(std::string(4097, 'x'))), "oversized payload rejected");
    for (const auto invalid : {std::string_view("\xc3\x28", 2), std::string_view("\xc0\x80", 2),
                               std::string_view("\xed\xa0\x80", 3), std::string_view("a\0b", 3)}) {
        expect(!remoe::text_input_events(message(invalid)), "invalid Unicode rejected before injection");
    }
    for (std::size_t offset : {0u, 4u, 6u, 8u}) {
        auto invalid = golden;
        invalid[offset] ^= 1;
        expect(!remoe::text_input_events(invalid), "invalid header rejected");
    }
    auto truncated = golden;
    truncated.pop_back();
    expect(!remoe::text_input_events(truncated), "truncated payload rejected");
    expect(!remoe::text_input_events(std::span(golden).first(15)), "truncated header rejected");
    // Shared RTXE replacement sample with Android TextEditCodecTest.
    const std::vector<std::uint8_t> replacement{
        0x52, 0x54, 0x58, 0x45, 0x0c, 0x00, 0x18, 0x00,
        0x02, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x9a, 0x80,
    };
    const auto edit = remoe::text_edit_events(replacement);
    expect(edit && edit->sequence == 2 && edit->base == 1 && edit->inputs.size() == 10,
           "two backspaces followed by Chinese and a surrogate pair");
    for (std::size_t index = 0; index < 4; ++index) {
        const auto& input = edit->inputs[index];
        const DWORD flags = KEYEVENTF_SCANCODE | (index % 2 ? KEYEVENTF_KEYUP : 0);
        expect(input.ki.wScan == 0x0e && input.ki.dwFlags == flags &&
               input.ki.dwExtraInfo == remoe::protocol::kInjectedInputMarker, "Backspace scan pairs");
    }
    expect(edit->inputs[4].ki.wScan == 0x4e2d && edit->inputs[6].ki.wScan == 0xd83d &&
           edit->inputs[8].ki.wScan == 0xde80, "replacement text follows all deletions");
    expect(!remoe::text_input_events(replacement) && !remoe::text_edit_events(golden),
           "RTXE and commit-only TEXT cannot be confused");
    auto old_rtxt = replacement;
    old_rtxt[3] = 0x54;
    old_rtxt[6] = 20;
    old_rtxt.erase(old_rtxt.begin() + 20, old_rtxt.begin() + 24);
    expect(!remoe::text_edit_events(old_rtxt), "legacy RTXT is not the extension");
    expect(!remoe::text_edit_events(std::vector<std::uint8_t>(sizeof(remoe::protocol::InputEvent))),
           "fixed input frames never decode as edits");
    for (std::size_t offset : {0u, 4u, 6u, 9u, 12u, 16u, 20u, 24u}) {
        auto invalid = replacement;
        invalid[offset] = offset == 16 || offset == 20 || offset == 24 ? 0 : 0xff;
        expect(!remoe::text_edit_events(invalid), "invalid edit header or content rejected");
    }
    expect(!remoe::text_edit_events(std::span(replacement).first(23)), "short header rejected");
    expect(!remoe::text_edit_events(std::span(replacement).first(30)), "truncated payload rejected");
    auto limit = replacement;
    limit.resize(24 + 16384, static_cast<std::uint8_t>('x'));
    limit[12] = 0;
    limit[13] = 0x40;
    expect(remoe::text_edit_events(limit).has_value(), "maximum payload accepted");
    limit.push_back('x');
    limit[12] = 1;
    expect(!remoe::text_edit_events(limit), "payload limit is in bytes");
    auto only_delete = replacement;
    only_delete.resize(24);
    only_delete[12] = 0;
    expect(remoe::text_edit_events(only_delete)->inputs.size() == 4, "deletion-only edit");
    only_delete[8] = 0;
    expect(!remoe::text_edit_events(only_delete), "empty edit rejected");

    remoe::TextEditChain chain;
    remoe::TextEdit first{1, 0, false, false, {}};
    expect(chain.begin(first), "fresh append starts a chain");
    chain.finish(first, true);
    expect(chain.begin(*edit), "replacement uses successfully applied base");
    chain.finish(*edit, false);
    expect(!chain.begin(*edit), "failed edit is not replayed");
    expect(!chain.begin({3, 2, true, false, {}}), "partial send cannot authorize dependent deletion");
    const remoe::TextEdit fresh{4, 0, false, false, {}};
    expect(chain.begin(fresh), "new composition starts without deleting");
    chain.finish(fresh, true);
    chain.invalidate();
    expect(!chain.begin({5, 4, true, false, {}}), "focus or external input breaks chain");
    remoe::TextEditChain reopened;
    expect(!reopened.begin(*edit), "new session cannot inherit a base");
    const remoe::TextEdit boundary{6, 0, false, true, {}};
    expect(chain.begin(boundary), "cursor boundary itself can be delivered");
    chain.finish(boundary, true);
    expect(!chain.begin({7, 6, true, false, {}}), "no replacement after a cursor boundary");
    const remoe::TextEdit last{0xffffffffu, 0, false, false, {}};
    remoe::TextEditChain wrapping;
    expect(wrapping.begin(last), "serial may start near its wrap point");
    wrapping.finish(last, true);
    expect(wrapping.begin({1, 0xffffffffu, true, false, {}}), "sequence wrap skips zero");

    std::cout << "Text input protocol and Unicode event tests passed\n";
}
