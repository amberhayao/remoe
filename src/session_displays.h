#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <vector>

namespace remoe::display_session {

// Independent of the stream and input wire headers. All fields are little-endian.
inline constexpr std::uint32_t magic = 0x50534452; // RDSP
inline constexpr std::uint32_t version = 1;
inline constexpr std::size_t header_size = 24;
inline constexpr std::size_t max_rows = 64;

enum class Op : std::uint8_t { List = 1, Select, OpenVirtual, ResizeVirtual, Resume, Arm, Catalog = 128, Resumed };
enum class Result : std::uint32_t { Ok, Unavailable, Failed };
inline constexpr std::uint16_t locked = 1, can_open_virtual = 2, can_resize_virtual = 4;

// Keep opaque ids stable across catalog refreshes and reconnects in this host.
// A different monitor with identical dimensions is not the same viewport.
class TargetIds {
public:
    std::uint32_t get(const std::wstring& monitor_path) {
        if (const auto found = ids_.find(monitor_path); found != ids_.end()) return found->second;
        if (!next_) next_ = 1u + (std::random_device{}() & 0x3fffffffu);
        return ids_.emplace(monitor_path, next_++).first->second;
    }

private:
    std::map<std::wstring, std::uint32_t> ids_;
    std::uint32_t next_ = 0;
};

struct Request {
    Op op;
    std::uint32_t token, a, b;
};
struct Mode {
    std::uint32_t width, height;
    bool operator==(const Mode&) const = default;
};
struct Target {
    std::uint32_t id;
    Mode size;
    bool virtual_display;
};

inline std::uint32_t get32(std::span<const std::uint8_t> bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
        (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
        (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
        (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}
inline bool matches(std::span<const std::uint8_t> bytes) {
    return bytes.size() >= 4 && get32(bytes, 0) == magic;
}
inline bool valid_mode(Mode size) {
    return size.width > 0 && size.height > 0 && size.width <= 16'384 && size.height <= 16'384;
}
inline std::optional<Request> decode_request(std::span<const std::uint8_t> bytes) {
    if (!matches(bytes) || bytes.size() != header_size || bytes[4] != version ||
        bytes[6] != 0 || bytes[7] != 0 || get32(bytes, 20) != 0) return std::nullopt;
    const Request request{static_cast<Op>(bytes[5]), get32(bytes, 8), get32(bytes, 12), get32(bytes, 16)};
    if (!request.token) return std::nullopt;
    switch (request.op) {
    case Op::List:
    case Op::OpenVirtual:
        if (request.a || request.b) return std::nullopt;
        break;
    case Op::Select:
    case Op::Resume:
    case Op::Arm:
        if (!request.a || request.b) return std::nullopt;
        break;
    case Op::ResizeVirtual:
        if (!valid_mode({request.a, request.b})) return std::nullopt;
        break;
    default: return std::nullopt;
    }
    return request;
}

inline std::array<std::uint8_t, header_size> encode_resumed(std::uint32_t token, std::uint32_t generation) {
    std::array<std::uint8_t, header_size> bytes{'R', 'D', 'S', 'P', version, static_cast<std::uint8_t>(Op::Resumed)};
    for (int i = 0; i < 4; ++i) {
        bytes[8 + i] = static_cast<std::uint8_t>(token >> (8 * i));
        bytes[12 + i] = static_cast<std::uint8_t>(generation >> (8 * i));
    }
    return bytes;
}

inline std::vector<std::uint8_t> encode_catalog(std::uint32_t token, std::uint32_t active,
    std::uint32_t generation, Result result, std::uint16_t flags, Mode encoded,
    std::span<const Target> targets, std::span<const Mode> modes) {
    std::vector<std::uint8_t> bytes;
    const auto put32 = [&](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::uint8_t>(value >> shift));
    };
    put32(magic);
    put32(version | (static_cast<std::uint32_t>(Op::Catalog) << 8) |
          (static_cast<std::uint32_t>(flags) << 16));
    put32(token);
    put32(active);
    put32(generation);
    put32(static_cast<std::uint32_t>(result));
    put32(encoded.width);
    put32(encoded.height);
    put32(static_cast<std::uint32_t>((std::min)(targets.size(), max_rows)));
    put32(static_cast<std::uint32_t>((std::min)(modes.size(), max_rows)));
    for (const auto& target : targets.first((std::min)(targets.size(), max_rows))) {
        put32(target.id);
        put32(target.size.width);
        put32(target.size.height);
        put32(target.virtual_display ? 1 : 0);
    }
    for (const auto& mode : modes.first((std::min)(modes.size(), max_rows))) {
        put32(mode.width);
        put32(mode.height);
    }
    return bytes;
}

} // namespace remoe::display_session
