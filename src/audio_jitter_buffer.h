#pragma once
#include "opus_audio.h"
#include <algorithm>
#include <cstdint>
#include <deque>
#include <optional>
#include <utility>
#include <vector>
namespace remoe {
// Caller serializes access. Bounded to 120 ms. Signed timestamp deltas support
// RTP wraparound; duplicates and packets already played are discarded.
class AudioJitterBuffer {
public:
    struct Packet { std::uint32_t timestamp; std::vector<std::uint8_t> bytes; };
    bool push(Packet packet) {
        if (packet.bytes.empty() || packet.bytes.size() > kAudioMaxPacketBytes) return false;
        if (playing_ && delta(packet.timestamp, next_) < 0) return false;
        auto it = std::find_if(queue_.begin(), queue_.end(), [&](const auto& p) {
            return delta(p.timestamp, packet.timestamp) >= 0;
        });
        if (it != queue_.end() && it->timestamp == packet.timestamp) return false;
        queue_.insert(it, std::move(packet));
        if (queue_.size() > 6) {
            while (queue_.size() > 3) queue_.pop_front();
            next_ = queue_.front().timestamp;
        }
        return true;
    }
    // nullopt means idle; an empty packet requests one PLC frame.
    std::optional<Packet> pop() {
        if (!playing_) {
            if (queue_.size() < 2) return std::nullopt;
            next_ = queue_.front().timestamp; playing_ = true;
        }
        while (!queue_.empty() && delta(queue_.front().timestamp, next_) < 0) queue_.pop_front();
        if (!queue_.empty() && (delta(queue_.front().timestamp, next_) > kAudioSampleRate / 5 ||
            delta(queue_.front().timestamp, next_) % kAudioFrameSamples != 0))
            next_ = queue_.front().timestamp; // discontinuity, do not replay stale silence
        Packet result{next_, {}};
        if (!queue_.empty() && queue_.front().timestamp == next_) {
            result = std::move(queue_.front()); queue_.pop_front(); missing_ = 0;
        } else if (++missing_ > 5) {
            playing_ = false; missing_ = 0; return std::nullopt;
        }
        next_ += kAudioFrameSamples;
        return result;
    }
    std::size_t size() const { return queue_.size(); }
    void clear() { queue_.clear(); playing_ = false; missing_ = 0; }
private:
    static std::int32_t delta(std::uint32_t a, std::uint32_t b) {
        return static_cast<std::int32_t>(a - b);
    }
    std::deque<Packet> queue_;
    std::uint32_t next_ = 0;
    bool playing_ = false;
    unsigned missing_ = 0;
};
} // namespace remoe
