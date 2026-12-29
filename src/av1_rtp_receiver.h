#pragma once

#include <rtc/mediahandler.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace remoe {

// Internal to the native AV1 transport. Tests feed synthetic RTP to the same
// handler and may supply a clock to advance retransmission deadlines offline.
std::shared_ptr<rtc::MediaHandler> make_av1_rtp_receiver(
    std::function<void()> request_keyframe, std::function<void(std::string)> diagnostic,
    std::function<std::chrono::steady_clock::time_point()> now = std::chrono::steady_clock::now);

} // namespace remoe
