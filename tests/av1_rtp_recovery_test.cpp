#include "av1_rtp_receiver.h"
#include <rtc/rtc.hpp>

#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace std::chrono_literals;

void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

struct Receiver {
    std::chrono::steady_clock::time_point now{1s};
    std::vector<std::uint32_t> frames;
    std::vector<std::uint16_t> requested;
    std::vector<std::uint8_t> last_frame;
    unsigned fields = 0;
    unsigned nacks = 0;
    unsigned plis = 0;
    std::shared_ptr<rtc::MediaHandler> handler = remoe::make_av1_rtp_receiver(
        [this] { ++plis; }, {}, [this] { return now; });

    void feed(rtc::message_vector& batch) {
        handler->incoming(batch, [this](rtc::message_ptr message) {
            require(message->type == rtc::Message::Control &&
                    message->size() >= rtc::RtcpNack::Size(1), "expected RTCP NACK");
            auto* nack = reinterpret_cast<rtc::RtcpNack*>(message->data());
            const auto count = nack->getSeqNoCount();
            require(nack->header.header.payloadType() == 205 &&
                    message->size() == rtc::RtcpNack::Size(count), "invalid RTCP NACK shape");
            ++nacks;
            fields += count;
            for (unsigned i = 0; i < count; ++i) {
                const auto seq = nack->parts[i].getSequenceNumbers();
                requested.insert(requested.end(), seq.begin(), seq.end());
            }
        });
        for (const auto& frame : batch) {
            if (frame->type == rtc::Message::Control) continue;
            require(frame->frameInfo != nullptr, "raw RTP escaped the depacketizer");
            frames.push_back(frame->frameInfo->timestamp);
            last_frame.clear();
            for (auto byte : *frame) last_frame.push_back(std::to_integer<std::uint8_t>(byte));
        }
    }

    void raw(std::uint16_t sequence, std::uint32_t timestamp, bool marker,
             std::initializer_list<std::uint8_t> bytes) {
        auto packet = rtc::make_message(sizeof(rtc::RtpHeader) + bytes.size());
        auto* header = reinterpret_cast<rtc::RtpHeader*>(packet->data());
        header->preparePacket();
        header->setSeqNumber(sequence);
        header->setTimestamp(timestamp);
        header->setMarker(marker);
        header->setPayloadType(96);
        header->setSsrc(100);
        auto* payload = packet->data() + sizeof(rtc::RtpHeader);
        for (auto byte : bytes) *payload++ = static_cast<rtc::byte>(byte);
        rtc::message_vector batch{packet};
        feed(batch);
    }

    void packet(std::uint16_t sequence, std::uint32_t timestamp, bool marker, bool key = false) {
        if (key) raw(sequence, timestamp, marker, {0x18, 0x08, 0x01});
        else raw(sequence, timestamp, marker, {0x10, 0x30, 0x01});
    }
};

void repair_across_wrap() {
    Receiver r;
    r.packet(65533, 100, true, true);
    r.raw(65534, 200, false, {0x50, 0x30, 0xab});
    r.packet(2, 200, true);
    require(r.nacks == 1 && r.fields == 1 && r.requested == std::vector<std::uint16_t>{65535, 0, 1},
            "sequence wrap did not pack a burst into one NACK field");
    r.raw(0, 200, false, {0xd0, 0xef});
    r.raw(1, 200, false, {0x90, 0x21});
    require(r.frames == std::vector<std::uint32_t>{100}, "incomplete fragmented frame was emitted");
    r.raw(65535, 200, false, {0xd0, 0xcd});
    require(r.frames == std::vector<std::uint32_t>{100, 200} && r.nacks == 1 && r.plis == 0,
            "repaired frame was not emitted or sent unnecessary feedback");
    require(r.last_frame == std::vector<std::uint8_t>{0x12, 0, 0x32, 4, 0xab, 0xcd, 0xef, 0x21, 0x32, 1, 1},
            "repair changed the low-overhead AV1 bitstream or temporal delimiter");
    r.packet(2, 200, true);
    require(r.frames.size() == 2, "duplicate frame was emitted");
}

void recover_marker_and_successor() {
    Receiver r;
    r.packet(8, 100, true, true);
    r.packet(9, 200, false);
    r.packet(11, 300, true);
    require(r.requested == std::vector<std::uint16_t>{10} && r.frames.size() == 1,
            "missing marker was not requested or unmarked frame was emitted");
    r.packet(10, 200, true);
    require(r.frames == std::vector<std::uint32_t>{100, 200, 300} && r.plis == 0,
            "marker repair blocked the queued successor");
}

void reorder_timestamp_wrap() {
    Receiver r;
    r.packet(1, 0xfffffff0u, true, true);
    r.packet(3, 10, true);
    require(r.frames.size() == 1, "later frame was emitted ahead of the missing packet");
    r.packet(2, 0xfffffff8u, true);
    require(r.frames == std::vector<std::uint32_t>{0xfffffff0u, 0xfffffff8u, 10} && r.plis == 0,
            "cross-frame reorder failed across timestamp wrap");
    r.now += 14h;
    r.packet(4, 0x80000010u, true, true);
    require(r.frames.back() == 0x80000010u, "long idle was mistaken for a late old timestamp");
}

void bound_feedback_and_gate_deltas() {
    Receiver r;
    r.packet(1, 100, true, true);
    r.packet(102, 200, true);
    require(r.nacks == 1 && r.fields == 4 && r.requested.size() == 64 &&
            r.requested.front() == 2 && r.requested.back() == 65,
            "large burst exceeded the per-round packet budget");
    for (unsigned round = 1; round <= 4; ++round) {
        r.now += 30ms * round - 1ms;
        r.packet(102, 200, true);
        require(r.nacks == round, "NACK retry violated its backoff");
        r.now += 1ms;
        r.packet(102, 200, true);
        require(r.nacks == (round < 4 ? round + 1 : 4), "NACK retry budget or schedule failed");
    }
    require(r.frames.size() == 1 && r.plis == 0 && r.requested.size() == 256,
            "incomplete frame escaped before the 300 ms deadline");
    r.now += 1ms;
    r.packet(103, 300, true);
    require(r.frames.size() == 1 && r.plis == 1, "expired loss did not gate delta frames");
    r.raw(104, 400, true, {});
    require(r.frames.size() == 1 && r.plis == 1, "malformed input bypassed PLI throttling");
    r.packet(105, 500, true, true);
    r.packet(106, 600, true);
    require(r.frames == std::vector<std::uint32_t>{100, 500, 600} && r.plis == 1,
            "valid key frame did not reopen delta delivery");
}

void supersede_only_after_valid_key() {
    Receiver r;
    r.packet(1, 100, true, true);
    r.packet(2, 200, false);
    r.raw(5, 400, true, {0x18, 0x30, 0x01}); // N without a sequence header.
    require(r.frames.size() == 1 && r.plis == 0, "false key overtook the repairable frame");
    r.packet(3, 200, true);
    require(r.frames == std::vector<std::uint32_t>{100, 200} && r.plis == 1,
            "invalid key candidate evicted a frame that could be repaired");

    Receiver good;
    good.packet(1, 100, true, true);
    good.packet(2, 200, false);
    good.packet(5, 400, false, true);
    require(good.frames.size() == 1 && good.plis == 0, "incomplete key overtook older history");
    good.packet(6, 400, true);
    good.packet(4, 300, true); // Previously unseen, but superseded by timestamp 400.
    good.packet(3, 200, true);
    good.packet(7, 500, true);
    require(good.frames == std::vector<std::uint32_t>{100, 400, 500} && good.plis == 0,
            "valid key did not supersede missing history or a late frame escaped");
}

void bound_queued_frames_and_forward_control() {
    Receiver r;
    r.packet(1, 100, true, true);
    for (std::uint16_t seq = 3; seq <= 15; ++seq) r.packet(seq, seq * 100u, true);
    require(r.frames.size() == 1 && r.plis == 1, "frame-count limit did not retire an unrepairable gap");
    auto control = rtc::make_message(8, rtc::Message::Control);
    rtc::message_vector batch{control};
    r.feed(batch);
    require(batch.size() == 1 && batch.front() == control, "RTCP control was consumed or changed");
    r.packet(16, 1600, true, true);
    require(r.frames == std::vector<std::uint32_t>{100, 1600}, "key did not recover after the frame-count limit");
}

} // namespace

int main() {
    try {
        repair_across_wrap();
        recover_marker_and_successor();
        reorder_timestamp_wrap();
        bound_feedback_and_gate_deltas();
        supersede_only_after_valid_key();
        bound_queued_frames_and_forward_control();
        std::cout << "AV1 RTP recovery: 6 offline scenarios passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
