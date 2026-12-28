#pragma once

#include "async_sender.h"
#include "protocol.h"

namespace remoe {

class ClientInputSender final : public AsyncSender<protocol::InputEvent, 1024> {
public:
    explicit ClientInputSender(Send send)
        : AsyncSender(std::move(send), [](const auto& last, const auto& next) {
            // Only absolute positions supersede one another. Never cross a
            // button, key, relative motion, wheel or recovery request.
            return last.type == protocol::InputType::MouseMove &&
                   next.type == protocol::InputType::MouseMove;
        }) {}
};

} // namespace remoe
