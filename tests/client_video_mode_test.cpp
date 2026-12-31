#include "adaptive_resolution.h"
#include "client_input_sender.h"
#include "client_options.h"

#include <array>
#include <chrono>
#include <future>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace std::chrono_literals;
using remoe::ClientVideoMode;
namespace protocol = remoe::protocol;

void require(bool result, const char* message) {
    if (!result) throw std::runtime_error(message);
}

remoe::ClientOptions parse(std::initializer_list<const char*> args) {
    return remoe::parse_client_options({args.begin(), args.size()}).value();
}

void test_modes() {
    const auto defaults = parse({});
    const auto low_latency = remoe::make_client_config(defaults);
    require(defaults.video_mode == ClientVideoMode::LowLatency && defaults.codec == "auto" &&
            !defaults.receive_audio && !defaults.files && defaults.direct_port == 5000 &&
            low_latency.flags == (protocol::kClientClipboardText | protocol::kClientLowLatencyVideo) &&
            low_latency.rate_control == protocol::VideoRateControl::Cbr && low_latency.quality == 0 &&
            low_latency.bitrate_bps == 20'000'000 && low_latency.fps_num == 60 &&
            low_latency.scale_percent == 100, "Original client defaults changed");

    const auto saved = parse({"--video-mode", "low-latency", "--quality", "19", "--bitrate", "12"});
    const auto fixed = remoe::make_client_config(saved);
    require(fixed.flags == low_latency.flags && fixed.rate_control == protocol::VideoRateControl::FixedQuality &&
            fixed.quality == 19, "Low-latency fixed quality changed");
    auto weak_from_gui = saved;
    weak_from_gui.video_mode = ClientVideoMode::WeakNetwork;
    static_cast<remoe::VideoPreferences&>(weak_from_gui) =
        remoe::session_video_preferences(saved, weak_from_gui.video_mode);
    const auto weak = remoe::make_client_config(weak_from_gui);
    const auto weak_from_cli = remoe::make_client_config(parse({"--video-mode", "weak-network", "--bitrate", "12"}));
    require(weak.flags == (protocol::kClientClipboardText | protocol::kClientStreamStatus) &&
            weak.flags == weak_from_cli.flags && weak.rate_control == protocol::VideoRateControl::Cbr &&
            weak.quality == 0 && weak.bitrate_bps == 12'000'000 &&
            saved.fixed_quality && saved.quality == 19 && weak_from_gui.quality == 19,
            "Weak network must use CBR without overwriting the saved fixed quality");

    const auto options = parse({"--file-clipboard", "on", "--audio-bitrate", "64"});
    require(options.files && options.receive_audio && options.audio_bitrate_kbps == 64 &&
            remoe::make_client_config(options).flags == low_latency.flags,
            "Opt-in must not change the legacy clipboard flags before negotiation");
    const auto rejects = [](std::initializer_list<const char*> args, std::string_view reason) {
        try { (void)parse(args); }
        catch (const std::runtime_error& e) { return std::string_view(e.what()).find(reason) != std::string_view::npos; }
        return false;
    };
    require(rejects({"--video-mode", "weak-network", "--quality", "23"}, "CBR only") &&
            rejects({"--quality", "23", "--video-mode", "weak-network"}, "CBR only") &&
            rejects({"--video-mode", "rtp"}, "must be low-latency or weak-network"),
            "Invalid mode or conflict accepted");
}

void test_host_rate() {
    remoe::ClientHostRate rate;
    protocol::StreamStatus status;
    require(!rate.observe(status, 20'000'000), "Missing target confirmed adaptation");
    status.media_bitrate_bps = 20'000'000;
    status.pacing_bitrate_bps = 40'000'000;
    require(rate.observe(status, 20'000'000) && !rate.target_changed, "Initial rate confirmed adaptation");
    status.pacing_bitrate_bps = 30'000'000;
    require(rate.observe(status, 20'000'000) && !rate.target_changed, "Pacer-only change confirmed adaptation");
    status.media_bitrate_bps = 4'000'000;
    --status.version;
    require(!rate.observe(status, 20'000'000), "Wrong telemetry version accepted");
    ++status.version;
    require(rate.observe(status, 20'000'000) && rate.target_changed && rate.last_target_bps == 4'000'000,
            "Host bitrate change was not recognized");
    status.media_bitrate_bps = 20'000'001;
    require(!rate.observe(status, 20'000'000) && rate.last_target_bps == 4'000'000, "Over-ceiling rate accepted");
}

void test_av1_sequence() {
    const std::array<std::uint8_t, 3> header_one{0x0a, 0x01, 0x12};
    const std::array<std::uint8_t, 3> header_two{0x0a, 0x01, 0x34};
    const std::array<std::uint8_t, 3> truncated{0x0a, 0x02, 0x56};
    remoe::Av1SequenceTracker tracker;
    require(!tracker.changed(header_one) && !tracker.changed(header_one) && !tracker.changed(truncated) &&
            tracker.changed(header_two) && !tracker.changed(header_two),
            "A reset is due only when a valid AV1 sequence header changes");
    remoe::Av1SequenceTracker next_session;
    require(!next_session.changed(header_two), "A previous session's AV1 state leaked");
}

void test_async_input() {
    using protocol::InputEvent;
    using protocol::InputType;
    std::promise<void> started, release;
    auto gate = release.get_future();
    auto first = started.get_future();
    std::vector<std::uint32_t> received;
    bool timed_out = false;
    remoe::ClientInputSender sender([&](const InputEvent& event) {
        received.push_back(event.sequence);
        if (event.sequence == 0) {
            started.set_value();
            timed_out = gate.wait_for(3s) != std::future_status::ready;
        }
        return true;
    });
    const auto post = [&](InputType type, std::uint32_t sequence) {
        InputEvent event;
        event.type = type;
        event.sequence = sequence;
        require(sender.post(event), "Input queue rejected a test event while send was blocked");
    };
    post(InputType::Keyboard, 0);
    require(first.wait_for(1s) == std::future_status::ready, "Sender never started worker");
    post(InputType::MouseMove, 1);
    post(InputType::MouseMove, 2);
    post(InputType::Keyboard, 3);
    post(InputType::MouseMove, 4);
    post(InputType::MouseMoveRelative, 5);
    post(InputType::MouseMoveRelative, 6);
    post(InputType::RequestKeyFrame, 7);
    release.set_value();
    sender.stop(true);
    require(!timed_out && received == std::vector<std::uint32_t>{0, 2, 3, 4, 5, 6, 7},
            "Absolute motion coalescing reordered or discarded nonreplaceable events");
    require(!sender.post(InputEvent{}), "Stopped sender accepted late input");
}

} // namespace

int main() {
    try {
        test_modes();
        test_host_rate();
        test_av1_sequence();
        test_async_input();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
