#include "av1_rtp_receiver.h"
#include <rtc/rtc.hpp>

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

struct Receiver {
    std::vector<std::uint32_t> frames;
    std::vector<std::uint16_t> requested;
    unsigned fields = 0;
    unsigned plis = 0;
    std::shared_ptr<rtc::MediaHandler> handler = remoe::make_av1_rtp_receiver([this] { ++plis; }, {});

    void packet(std::uint16_t sequence, std::uint32_t timestamp, bool marker, bool key = false) {
        auto packet = rtc::make_message(sizeof(rtc::RtpHeader) + 3);
        auto* header = reinterpret_cast<rtc::RtpHeader*>(packet->data());
        header->preparePacket();
        header->setSeqNumber(sequence);
        header->setTimestamp(timestamp);
        header->setMarker(marker);
        header->setPayloadType(96);
        header->setSsrc(100);
        // One complete OBU per packet. W=1, N set only for the first key packet.
        auto* payload = packet->data() + sizeof(rtc::RtpHeader);
        payload[0] = key ? rtc::byte{0x18} : rtc::byte{0x10};
        payload[1] = key ? rtc::byte{0x08} : rtc::byte{0x30};
        payload[2] = rtc::byte{0x01};
        rtc::message_vector batch{packet};
        handler->incoming(batch, [this](rtc::message_ptr message) {
            auto* nack = reinterpret_cast<rtc::RtcpNack*>(message->data());
            require(message->type == rtc::Message::Control && nack->header.header.payloadType() == 205,
                    "expected RTCP NACK");
            fields += nack->getSeqNoCount();
            for (unsigned i = 0; i < nack->getSeqNoCount(); ++i) {
                const auto seq = nack->parts[i].getSequenceNumbers();
                requested.insert(requested.end(), seq.begin(), seq.end());
            }
        });
        for (const auto& frame : batch) frames.push_back(frame->frameInfo->timestamp);
    }
};
} // namespace

int main() {
    try {
        Receiver gap;
        gap.packet(65533, 100, true, true);
        gap.packet(65534, 200, false);
        gap.packet(2, 200, true);
        require(gap.fields == 1 && gap.requested == std::vector<std::uint16_t>{65535, 0, 1},
                "burst across sequence wrap was not packed into one NACK");
        gap.packet(3, 300, true);
        gap.packet(0, 200, false);
        gap.packet(1, 200, false);
        gap.packet(65535, 200, false);
        require(gap.frames == std::vector<std::uint32_t>{100, 200, 300} && !gap.plis,
                "repaired frame blocked its queued successor");

        Receiver burst;
        burst.packet(1, 100, true, true);
        burst.packet(102, 200, true);
        require(burst.requested.size() == 64 && burst.fields == 4 &&
                burst.requested.front() == 2 && burst.requested.back() == 65,
                "large loss bypassed retransmission budget");

        Receiver tail;
        tail.packet(8, 100, true, true);
        tail.packet(9, 200, false);
        tail.packet(11, 300, true);
        require(tail.requested == std::vector<std::uint16_t>{10} && tail.frames.size() == 1,
                "lost marker was not requested or unmarked frame was emitted");
        tail.packet(10, 200, true);
        require(tail.frames.size() == 3 && !tail.plis, "marker repair failed");

        Receiver reorder;
        reorder.packet(1, 0xfffffff0u, true, true);
        reorder.packet(3, 10, true);
        reorder.packet(2, 0xfffffff8u, true);
        require(reorder.frames == std::vector<std::uint32_t>{0xfffffff0u, 0xfffffff8u, 10},
                "cross-frame reordering across timestamp wrap failed");

        Receiver recovery;
        recovery.packet(1, 100, true, true);
        recovery.packet(2, 200, false);
        recovery.packet(5, 400, false, true);
        require(recovery.frames.size() == 1, "incomplete key emitted");
        recovery.packet(6, 400, true);
        recovery.packet(4, 300, true);
        recovery.packet(3, 200, true);
        recovery.packet(7, 500, true);
        require(recovery.frames == std::vector<std::uint32_t>{100, 400, 500} && !recovery.plis,
                "fresh key did not supersede damaged or late frames");
        std::cout << "AV1 RTP loss, reorder, wrap and recovery passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
