#pragma once

#include <rtc/mediahandler.hpp>

#include <functional>
#include <memory>
#include <string>

namespace remoe {

// Feed raw RTP to the same AV1 handler in native sessions and loss simulations.
std::shared_ptr<rtc::MediaHandler> make_av1_rtp_receiver(
    std::function<void()> request_keyframe, std::function<void(std::string)> diagnostic);

} // namespace remoe
