#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace remoe {

// RTP carries the new sequence header with the first random-access frame.
// Inspect it in decode order, after stale frames have been dropped.
inline std::span<const std::uint8_t> av1_sequence_header(std::span<const std::uint8_t> frame) noexcept {
    std::size_t offset = 0;
    while (offset < frame.size()) {
        const std::uint8_t header = frame[offset++];
        if ((header & 0x81u) != 0) return {};
        const std::uint8_t type = (header >> 3) & 0x0fu;
        if ((header & 0x04u) != 0 && offset++ >= frame.size()) return {};
        if ((header & 0x02u) == 0) return {};
        std::size_t payload_size = 0;
        unsigned shift = 0;
        bool complete = false;
        for (unsigned index = 0; index < 8 && offset < frame.size(); ++index) {
            const std::uint8_t current = frame[offset++];
            if (shift < sizeof(std::size_t) * 8) {
                payload_size |= static_cast<std::size_t>(current & 0x7fu) << shift;
            }
            if ((current & 0x80u) == 0) {
                complete = true;
                break;
            }
            shift += 7;
        }
        if (!complete || payload_size > frame.size() - offset) return {};
        if (type == 1) return frame.subspan(offset, payload_size);
        offset += payload_size;
    }
    return {};
}

class Av1SequenceTracker {
public:
    bool changed(std::span<const std::uint8_t> frame) {
        const auto header = av1_sequence_header(frame);
        if (header.empty() || std::equal(header.begin(), header.end(), previous_.begin(), previous_.end()))
            return false;
        const bool reset = !previous_.empty();
        previous_.assign(header.begin(), header.end());
        return reset;
    }
private:
    std::vector<std::uint8_t> previous_;
};
} // namespace remoe

namespace remoe::paired_resolution {

struct Size {
    std::uint32_t width;
    std::uint32_t height;
    constexpr bool operator==(const Size&) const noexcept = default;
};

// Author's AV1 ladder, relative to the user's already-scaled encoding ceiling.
// Polling proposes only; a rung is applied after the encoder is safely installed.
class ResolutionLadder {
public:
    using Clock = std::chrono::steady_clock;

    ResolutionLadder(Size ceiling, std::uint32_t bitrate_ceiling) noexcept
        : ceiling_(ceiling), bitrate_ceiling_(bitrate_ceiling) {}

    [[nodiscard]] std::optional<Size> poll(std::uint32_t bitrate, Clock::time_point now) noexcept {
        using namespace std::chrono_literals;
        if (disabled_ || bitrate_ceiling_ == 0) return {};
        const auto ratio = std::uint64_t{bitrate} * 100;
        const auto threshold = [this](unsigned percent) {
            return std::uint64_t{bitrate_ceiling_} * percent;
        };
        unsigned wanted = level_;
        if (level_ == 0 && ratio <= threshold(45)) wanted = 1;
        if (level_ == 1 && ratio <= threshold(22)) wanted = 2;
        if (level_ == 1 && ratio >= threshold(78)) wanted = 0;
        if (level_ == 2 && ratio >= threshold(48)) wanted = 1;
        if (wanted == level_ || !level_is_valid(wanted)) {
            pending_.reset();
            return {};
        }
        if (pending_ != wanted) {
            pending_ = wanted;
            since_ = now;
            return {};
        }
        if (now - since_ < (wanted > level_ ? 3s : 6s)) return {};
        return size_for(wanted);
    }

    // The caller has installed the size returned by poll().
    void applied() noexcept {
        if (pending_) level_ = *pending_;
        pending_.reset();
    }

    void disable() noexcept {
        disabled_ = true;
        pending_.reset();
    }

    // Called only for a committed desktop dimension change (not a capture reconnect).
    // Preserve the current rung under congestion, unless it is unavailable on the
    // new desktop. Clear the old dwell timer because its geometry is no longer valid.
    void rebase(Size ceiling) noexcept {
        ceiling_ = ceiling;
        if (disabled_) level_ = 0;
        while (level_ != 0 && !level_is_valid(level_)) --level_;
        pending_.reset();
    }

    [[nodiscard]] Size current_size() const noexcept { return size_for(level_); }

private:
    [[nodiscard]] Size size_for(unsigned level) const noexcept {
        if (level == 0) return ceiling_;
        constexpr unsigned scales[] = {100, 67, 50};
        const auto percent = scales[level];
        const auto even_scale = [percent](std::uint32_t value) {
            return static_cast<std::uint32_t>(std::uint64_t{value} * percent / 100) & ~1u;
        };
        return {even_scale(ceiling_.width), even_scale(ceiling_.height)};
    }

    [[nodiscard]] bool level_is_valid(unsigned level) const noexcept {
        if (level == 0) return true;
        const Size next = size_for(level);
        return (std::min)(next.width, next.height) >= 360 && next != size_for(level - 1);
    }

    Size ceiling_;
    std::uint32_t bitrate_ceiling_;
    unsigned level_ = 0;
    std::optional<unsigned> pending_;
    Clock::time_point since_{};
    bool disabled_ = false;
};

} // namespace remoe::paired_resolution
