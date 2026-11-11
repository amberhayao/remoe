#pragma once

#include "video_preferences.h"
#include <cstdint>
#include <functional>
#include <string>

namespace remoe {

struct ClientLaunchSelection : VideoPreferences {
    std::string invite_url;
    std::string direct_host;
    std::uint16_t direct_port = 5000;
    std::string direct_key;
};

void show_client_launcher(std::function<void(const ClientLaunchSelection&)> start_session);

}  // namespace remoe
