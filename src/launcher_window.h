#pragma once

#include "client_options.h"
#include <functional>

namespace remoe {

void show_client_launcher(ClientVideoMode initial_mode,
                          std::function<void(const ClientOptions&)> start_session);

}  // namespace remoe
