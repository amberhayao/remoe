#include "video_recovery_watchdog.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace std::chrono_literals;
using Watchdog = remoe::VideoRecoveryWatchdog;
using Reason = Watchdog::Reason;
constexpr Watchdog::Time start{};

void check(bool good, const char* message) {
    if (good) return;
    std::fputs(message, stderr);
    std::fputc(10, stderr);
    std::exit(1);
}
} // namespace

int main() {
    Watchdog startup(start);
    check(startup.timer_reason(true, start + 999ms) == Reason::None, "startup grace");
    check(startup.timer_reason(true, start + 1s) == Reason::WaitingForKey, "known missing key");
    check(!startup.reserve_request(Reason::None, start + 1s), "no reason cannot reserve");
    check(startup.reserve_request(Reason::WaitingForKey, start + 1s), "first packet hint");
    check(!startup.reserve_request(Reason::WaitingForKey, start + 1999ms), "shared retry limit");
    check(startup.reserve_request(Reason::WaitingForKey, start + 2s), "timer retries without a packet");
    check(startup.timer_reason(false, start + 2999ms) == Reason::None, "startup before stall");
    check(startup.timer_reason(false, start + 3s) == Reason::NoCompleteFrame, "no startup frames");

    Watchdog quiet(start);
    quiet.packet_received(start + 1s);
    quiet.frame_queued(start + 1s);
    quiet.frame_decoded();
    check(quiet.timer_reason(false, start + 3999ms) == Reason::None, "recent healthy video");
    check(quiet.timer_reason(false, start + 4s) == Reason::QuietProbe, "one idle probe");
    check(quiet.reserve_request(Reason::QuietProbe, start + 4s), "reserve idle probe");
    quiet.packet_received(start + 5s, false);
    check(quiet.timer_reason(false, start + 15s) == Reason::None, "static desktop is not ongoing loss");
    check(quiet.packet_silence_ms(start + 15s) == 10000, "late packet still counts as traffic");
    quiet.packet_received(start + 16s);
    check(quiet.timer_reason(false, start + 16s) == Reason::None, "fresh fragment after idle");
    check(quiet.timer_reason(false, start + 19s) == Reason::NoCompleteFrame, "partial frame stalled");
    check(quiet.packet_silence_ms(start + 19s) == 3000, "last incoming packet timing");
    check(quiet.frame_silence_ms(start + 19s) == 18000, "last accepted encoded frame timing");
    quiet.frame_queued(start + 20s);
    quiet.frame_decoded();
    check(quiet.timer_reason(false, start + 23s) == Reason::QuietProbe, "rearm after actual progress");

    Watchdog decode(start);
    for (int millisecond = 100; millisecond <= 3100; millisecond += 100) {
        const auto now = start + std::chrono::milliseconds(millisecond);
        decode.packet_received(now);
        decode.frame_queued(now);
    }
    check(decode.timer_reason(false, start + 3100ms) == Reason::NoDecodedFrame,
          "continuous arrivals cannot hide missing decoder output");
    check(decode.reserve_request(Reason::NoDecodedFrame, start + 3100ms), "force decoder recovery");
    check(decode.timer_reason(false, start + 5s) == Reason::None, "give recovered key time to decode");
    check(decode.timer_reason(true, start + 5s) == Reason::WaitingForKey, "key wait continues");
    decode.frame_decoded();
    check(decode.timer_reason(false, start + 5s) == Reason::None,
          "decode is progress even when DXGI has not presented");
    std::puts("video recovery watchdog: OK");
}
