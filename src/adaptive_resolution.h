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

class ResolutionLadder {
public:
    using Clock = std::chrono::steady_clock;
    struct Size { std::uint32_t width, height; };
    ResolutionLadder(Size initial, std::uint32_t ceiling) : initial_(initial), ceiling_(ceiling) {}

    // Keep the original aspect ratio and use separate thresholds for the
    // down/up transitions. The old encoder remains live during preparation.
    std::optional<Size> poll(std::uint32_t target, Clock::time_point now) {
        using namespace std::chrono_literals;
        if (disabled_) return {};
        const double fraction = static_cast<double>(target) / ceiling_;
        unsigned wanted = level_;
        if (level_ == 0 && fraction <= 0.45) wanted = 1;
        if (level_ == 1 && fraction <= 0.22) wanted = 2;
        if (level_ == 1 && fraction >= 0.78) wanted = 0;
        if (level_ == 2 && fraction >= 0.48) wanted = 1;
        if (wanted == level_) { pending_.reset(); return {}; }
        if (pending_ != wanted) {
            pending_ = wanted;
            since_ = now;
            return {};
        }
        if (now - since_ < (wanted > level_ ? 3s : 6s)) return {};
        const unsigned percent[] = {100, 67, 50};
        const auto scale = [&](std::uint32_t v) { return (v * percent[wanted] / 100) & ~1u; };
        const Size size{scale(initial_.width), scale(initial_.height)};
        if ((std::min)(size.width, size.height) < 360) return {};
        return size;
    }

    void applied() { level_ = pending_.value(); pending_.reset(); }
    void disable() { disabled_ = true; }

private:
    Size initial_;
    std::uint32_t ceiling_;
    unsigned level_ = 0;
    std::optional<unsigned> pending_;
    Clock::time_point since_{};
    bool disabled_ = false;
};

} // namespace remoe
