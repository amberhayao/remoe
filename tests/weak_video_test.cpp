#include "weak_video.h"
#include "adaptive_resolution.h"
#include "av1_rtp_receiver.h"

#include <iostream>
#include <stdexcept>

namespace {
using namespace remoe::weak;
using namespace std::chrono_literals;

void check(bool good, const char* why) {
    if (!good) throw std::runtime_error(why);
}

void test_repair() {
    ParitySender sender;
    rtc::message_vector media;
    rtc::binary parity;
    const Clock::time_point start{};
    for (unsigned i = 0; i < 10; ++i) {
        auto packet = rtc::make_message(sizeof(rtc::RtpHeader) + 3 + i);
        auto* h = reinterpret_cast<rtc::RtpHeader*>(packet->data());
        h->preparePacket();
        h->setSeqNumber(static_cast<std::uint16_t>(65530 + i));
        h->setPayloadType(96);
        h->setSsrc(42);
        h->setTimestamp(9000);
        h->setMarker(i == 9);
        auto* payload = packet->data() + sizeof(rtc::RtpHeader);
        payload[0] = i == 0 ? rtc::byte{0x18} : rtc::byte{0x10};
        payload[1] = i == 0 ? rtc::byte{0x08} : rtc::byte{0x30};
        payload[2] = static_cast<rtc::byte>(i);
        parity = sender.push(*packet, 10);
        media.push_back(std::move(packet));
    }
    check(!parity.empty(), "no parity");
    for (unsigned drop = 0; drop < 10; ++drop) {
        ParityReceiver receiver;
        for (unsigned i = 0; i < 10; ++i)
            if (i != drop) receiver.media(media[i], start);
        auto fixed = receiver.parity(parity, start + 5ms);
        check(fixed && *fixed == *media[drop], "incorrect RTP reconstruction");
        check(!receiver.parity(parity, start + 6ms), "duplicate parity replayed");
    }
    ParityReceiver early;
    check(!early.parity(parity, start), "parity alone emitted media");
    for (unsigned i = 0; i < 8; ++i)
        check(!early.media(media[i], start + 10ms), "two gaps cannot be repaired");
    auto result = early.media(media[9], start + 12ms);
    check(result && *result == *media[8], "early parity did not recover");
    ParityReceiver expired;
    expired.parity(parity, start);
    for (unsigned i = 0; i < 9; ++i)
        check(!expired.media(media[i], start + 350ms), "expired parity used");
    check(!expired.parity(rtc::binary(3), start + 360ms), "short parity accepted");
    parity[0] ^= rtc::byte{1};
    check(!expired.parity(parity, start + 360ms), "wrong version accepted");
    parity[0] ^= rtc::byte{1};

    unsigned delivered = 0;
    Receiver pipeline(remoe::make_av1_rtp_receiver([] {}, {}),
        [&](rtc::binary frame, rtc::FrameInfo info) {
            check(info.timestamp == 9000 && !frame.empty(), "bad recovered frame");
            ++delivered;
        }, [](const DelayReport&) {});
    auto damaged = media;
    damaged.erase(damaged.begin() + 4);
    pipeline.incoming(damaged, {});
    check(delivered == 0, "incomplete frame delivered");
    pipeline.parity(parity);
    check(delivered == 1, "repair never reached AV1 decoder input");
    rtc::message_vector late{media[4]};
    pipeline.incoming(late, {});
    check(delivered == 1, "late retransmit duplicated frame");
}

void test_trendline() {
    const Clock::time_point start{};
    DelayEstimator stable, congested;
    bool overuse = false;
    unsigned reports = 0;
    for (unsigned i = 0; i < 90; ++i) {
        const auto ts = 0xffff8000u + i * 1800;
        if (auto report = stable.observe(ts, 1000, start + i * 20ms)) {
            check(report->delivered_bps == 400000 && !report->overuse, "stable delivery misclassified");
            ++reports;
        }
        if (auto report = congested.observe(ts, 1000, start + i * 28ms))
            overuse |= report->overuse == 1;
    }
    check(reports > 4 && overuse, "delay trendline did not detect growing queue");
    check(!congested.observe(800000, 1000, start + 5s), "idle gap reported as congestion");
}

void test_resize() {
    const Clock::time_point start{};
    remoe::ResolutionLadder sizes({1920, 1080}, 20'000'000);
    check(!sizes.poll(4'000'000, start), "immediate resize");
    check(!sizes.poll(18'000'000, start + 2s), "short dip not cancelled");
    check(!sizes.poll(4'000'000, start + 3s), "dip debounce failed");
    auto down = sizes.poll(4'000'000, start + 6s);
    check(down && down->width == 1286 && down->height == 722, "first resize");
    sizes.applied();
    sizes.poll(4'000'000, start + 7s);
    down = sizes.poll(4'000'000, start + 10s);
    check(down && down->width == 960 && down->height == 540, "second resize");
    sizes.applied();
    sizes.poll(20'000'000, start + 11s);
    check(!sizes.poll(20'000'000, start + 16s), "recovered too soon");
    check(sizes.poll(20'000'000, start + 17s).has_value(), "no recovery");
    sizes.applied();
    sizes.poll(20'000'000, start + 18s);
    auto full = sizes.poll(20'000'000, start + 24s);
    check(full && full->width == 1920 && full->height == 1080, "did not restore dimensions");
    sizes.disable();
    check(!sizes.poll(20'000'000, start + 32s), "retried after failed resize");

    remoe::Av1SequenceTracker tracker;
    std::vector<std::uint8_t> frame{0x12, 0, 0x0a, 1, 33, 0x32, 1, 4};
    check(!tracker.changed(frame), "first header reset decoder");
    frame.back()++;
    check(!tracker.changed(frame), "ordinary key reset decoder");
    frame[4]++;
    check(tracker.changed(frame) && !tracker.changed(frame), "sequence change missed or repeated");
}
} // namespace

int main() {
    try {
        test_repair();
        test_trendline();
        test_resize();
        std::cout << "FEC, delay trendline, resize and AV1 sequence tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
