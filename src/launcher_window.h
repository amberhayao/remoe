#pragma once

#include "client_options.h"
#include <functional>

namespace remoe {

void show_client_launcher(ClientVideoMode initial_mode,
                          ClientCodecPreference initial_codec,
                          std::function<void(const ClientOptions&)> start_session);

}  // namespace remoe
