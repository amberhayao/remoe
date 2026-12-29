#include "session_displays.h"

#include <array>
#include <cstdio>

int main() {
    using namespace remoe::display_session;
    const auto require = [](bool condition, const char* label) {
        if (!condition) std::fprintf(stderr, "%s\n", label);
        return condition;
    };
    bool ok = true;
    TargetIds ids;
    const auto first = ids.get(L"screen-a");
    const auto second = ids.get(L"screen-b");
    ok &= require(first && second && first != second && first == ids.get(L"screen-a") &&
                  second == ids.get(L"screen-b"), "refresh and reconnect preserve distinct target ids");
    std::array<std::uint8_t, 24> request{'R', 'D', 'S', 'P', 1, 4, 0, 0, 7, 0, 0, 0,
                                       0x80, 0x07, 0, 0, 0x38, 0x04, 0, 0, 0, 0, 0, 0};
    const auto resize = decode_request(request);
    ok &= require(resize && resize->op == Op::ResizeVirtual && resize->token == 7 &&
                  resize->a == 1920 && resize->b == 1080, "valid Android resize fixture");
    ok &= require(!decode_request(std::span(request).first(23)), "truncated request");
    request[15] = 0xff;
    ok &= require(!decode_request(request), "oversized mode");
    request[15] = 0;
    request[6] = 1;
    ok &= require(!decode_request(request), "reserved flags");
    request[6] = 0;
    request[5] = 6;
    request[16] = request[17] = 0;
    const auto arm = decode_request(request);
    ok &= require(arm && arm->op == Op::Arm, "valid geometry-ready handshake");
    const auto resumed = encode_resumed(7, 2);
    ok &= require(matches(resumed) && get32(resumed, 4) == 0x8101 &&
                  get32(resumed, 8) == 7 && get32(resumed, 12) == 2 && !decode_request(resumed),
                  "host-only resume acknowledgement");
    request[8] = 0;
    ok &= require(!decode_request(request), "zero transaction token");
    request[8] = 7;
    request[0] = 'X';
    ok &= require(!matches(request), "unrelated magic remains on the legacy path");

    const std::array<Target, 1> targets{{{9, {1920, 1080}, true}}};
    const std::array<Mode, 1> modes{{{1280, 720}}};
    const auto catalog = encode_catalog(7, 9, 2, Result::Ok, can_open_virtual | can_resize_virtual,
                                        {1920, 1080}, targets, modes);
    ok &= require(catalog.size() == 64 && matches(catalog) && get32(catalog, 4) == 0x00068001 &&
                  get32(catalog, 8) == 7 && get32(catalog, 12) == 9 && get32(catalog, 16) == 2 &&
                  get32(catalog, 32) == 1 && get32(catalog, 36) == 1 && get32(catalog, 52) == 1 &&
                  get32(catalog, 56) == 1280 && get32(catalog, 60) == 720, "Android catalog fixture");
    const std::vector<Target> many_targets(200, targets.front());
    const std::vector<Mode> many_modes(200, modes.front());
    const auto bounded = encode_catalog(0, 0, 0, Result::Ok, 0, {1920, 1080}, many_targets, many_modes);
    ok &= require(bounded.size() == 1576 && get32(bounded, 32) == 64 && get32(bounded, 36) == 64,
                  "catalog cannot exceed the control transport message limit");
    return ok ? 0 : 1;
}
