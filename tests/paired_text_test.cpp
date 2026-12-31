#include "paired_text.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
using remoe::paired_text::Disposition;
using remoe::paired_text::Inbound;

void check(bool ok, const char* name) {
    if (!ok) {
        std::cerr << "FAILED: " << name << '\n';
        std::exit(1);
    }
}

// Construct independent byte fixtures in the control boundary's normalized form.
Bytes packet(bool commit, const Bytes& payload, std::uint32_t sequence,
             std::uint32_t backspaces = 0) {
    Bytes out = commit ? Bytes{'T', 'E', 'X', 'T', 11, 0, 16, 0}
                       : Bytes{'R', 'T', 'X', 'T', 11, 0, 20, 0};
    const auto push_le32 = [&](std::uint32_t value) {
        for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
    };
    if (!commit) push_le32(backspaces);
    push_le32(static_cast<std::uint32_t>(payload.size()));
    push_le32(sequence);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

} // namespace

int main() {
    Inbound incoming;
    const Bytes text{0xe4, 0xbd, 0xa0, 0xf0, 0x9f, 0x99, 0x82}; // U+4F60, U+1F642
    const Bytes commit{0x54, 0x45, 0x58, 0x54, 0x0b, 0, 0x10, 0, 7, 0, 0, 0,
                       0x78, 0x56, 0x34, 0x12, 0xe4, 0xbd, 0xa0, 0xf0, 0x9f, 0x99, 0x82};
    auto message = commit;
    check(incoming.normalize(message, 11, 0x40) == Disposition::Drop && message == commit,
          "v11 cannot enable TEXT even with bit 6");
    check(incoming.normalize(message, 12, 0x3f) == Disposition::Drop, "absent bit 6");
    check(incoming.normalize(message, 12, 0x40) == Disposition::Converted, "convert TEXT");
    check(message == packet(false, text, 0x12345678), "exact legacy header and unchanged UTF-8");
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "cross-format replay");
    message = commit;
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "duplicate TEXT");

    auto edit = packet(false, text, 0x1234567a, 4);
    const auto expected_edit = edit;
    check(incoming.normalize(edit, 12, 0x40) == Disposition::Unchanged && edit == expected_edit,
          "replacement keeps backspaces and UTF-8");
    message = packet(true, text, 0x12345679);
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "older sequence");
    auto erase = packet(false, {}, 0x1234567b, 4096);
    const auto expected_erase = erase;
    check(incoming.normalize(erase, 12, 0x40) == Disposition::Unchanged && erase == expected_erase,
          "backspace-only with empty payload");
    check(incoming.normalize(erase, 11, 0) == Disposition::Unchanged && erase == expected_erase,
          "legacy RTXT untouched");
    check(incoming.normalize(erase, 12, 0) == Disposition::Unchanged, "v12 RTXT without bit 6");

    constexpr auto seq = 0x1234567cu;
    for (const auto& bad : std::vector<Bytes>{{}, {0x61, 0, 0x62}, {0x80}, {0xc0, 0x80},
              {0xc2}, {0xe0, 0x80, 0x80}, {0xed, 0xa0, 0x80}, {0xe4, 0xbd, 0x41},
              {0xf0, 0x8f, 0xbf, 0xbf}, {0xf4, 0x90, 0x80, 0x80}, {0xff}, Bytes(4097, 0x61)}) {
        message = packet(true, bad, seq);
        check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "bad TEXT payload");
    }
    message = packet(true, text, seq);
    message[4] = 12;
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "must already be normalized");
    message[4] = 11;
    message[6] = 20;
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "wrong TEXT header size");
    message[6] = 16;
    message.push_back(0x61);
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "trailing bytes");
    message.resize(16);
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "truncated payload");
    message.resize(4);
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "truncated header");
    message = {'T', 'E', 'X', 'Z'};
    check(incoming.normalize(message, 12, 0x40) == Disposition::Unchanged, "unrelated magic");
    message = packet(false, text, seq, 4097);
    check(incoming.normalize(message, 12, 0x40) == Disposition::Drop, "bad RTXT edit count");

    Bytes max_text(4096, 0x61);
    std::copy(text.begin(), text.end(), max_text.end() - text.size());
    message = packet(true, max_text, seq);
    check(incoming.normalize(message, 12, 0x40) == Disposition::Converted &&
              message == packet(false, max_text, seq), "invalid packets do not consume sequence");
    const Bytes long_text(65536, 0x61);
    message = packet(false, long_text, seq + 1);
    check(incoming.normalize(message, 12, 0x40) == Disposition::Unchanged &&
              message == packet(false, long_text, seq + 1), "full legacy limit remains intact");

    Inbound fresh;
    message = packet(true, {0xf4, 0x8f, 0xbf, 0xbf}, 0xffffffff);
    check(fresh.normalize(message, 12, 0x40) == Disposition::Converted, "fresh state and U+10FFFF");
    message = packet(true, {0x09, 0x0d, 0x0a}, 0);
    check(fresh.normalize(message, 12, 0x40) == Disposition::Converted &&
              message == packet(false, {0x09, 0x0d, 0x0a}, 0), "wrap and literal controls");
    message = packet(true, text, 0xffffffff);
    check(fresh.normalize(message, 12, 0x40) == Disposition::Drop, "old before wrap");
    std::cout << "paired text tests passed\n";
}
