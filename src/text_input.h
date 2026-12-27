#pragma once

#include <Windows.h>

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace remoe {

// Validates the complete wire message before constructing any input events.
// Returning the events separately lets tests inspect them without typing.
std::optional<std::vector<INPUT>> text_input_events(std::span<const std::uint8_t> message);

// Distinct from the commit-only TEXT frame and the old RTXT frame.
inline constexpr std::uint32_t kTextEditMagic = 0x45585452; // "RTXE"

struct TextEdit {
    std::uint32_t sequence = 0;
    std::uint32_t base = 0;
    bool destructive = false;
    bool cursor_boundary = false;
    std::vector<INPUT> inputs;
};

std::optional<TextEdit> text_edit_events(std::span<const std::uint8_t> message);

// One per reliable, ordered control channel. A queued send is not sufficient
// to authorize a later replacement: its base must have reached SendInput.
class TextEditChain {
public:
    bool begin(const TextEdit& edit);
    void finish(const TextEdit& edit, bool applied);
    void invalidate() { applied_ = 0; }

private:
    std::uint32_t seen_ = 0;
    std::uint32_t applied_ = 0;
};

} // namespace remoe
