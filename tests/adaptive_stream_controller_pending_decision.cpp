#include "adaptive_stream_controller.h"

#include <chrono>
#include <iostream>

namespace {
using remoe::AdaptiveStreamController;
using namespace std::chrono_literals;

bool check(bool condition, const char* name) {
    std::cout << (condition ? "PASS " : "FAIL ") << name << '\n';
    return condition;
}

void severe_loss(AdaptiveStreamController& controller) {
    AdaptiveStreamController::NetworkFeedback feedback;
    feedback.loss_fraction = 0.05;
    controller.observe_network(feedback);
}
} // namespace

int main() {
    bool ok = true;
    {
        AdaptiveStreamController controller(11'000'000u);
        controller.observe_local({0.0, 2.0, 0});
        ok &= check(!controller.take_decision(), "unchanged interval above 10 Mbps");
        severe_loss(controller);
        const auto decision = controller.take_decision();
        ok &= check(decision && decision->media_bitrate_bps == 9'350'000u &&
                        decision->pacing_bitrate_bps == 18'700'000u &&
                        decision->pacing_interval == 3ms && !decision->force_key_frame,
                    "crossing 10 Mbps publishes matching pacing immediately");
    }
    {
        AdaptiveStreamController controller(7'000'000u);
        controller.observe_local({0.0, 4.0, 0});
        severe_loss(controller);
        const auto decision = controller.take_decision();
        ok &= check(decision && decision->media_bitrate_bps == 5'950'000u &&
                        decision->pacing_interval == 5ms,
                    "crossing 6 Mbps publishes matching pacing immediately");
    }
    {
        AdaptiveStreamController controller(9'000'000u);
        controller.observe_local({0.0, 2.0, 0});
        severe_loss(controller);
        const auto decision = controller.take_decision();
        ok &= check(decision && decision->media_bitrate_bps == 7'650'000u &&
                        decision->pacing_interval == 3ms,
                    "changed bitrate replaces an equally paced pending decision");
    }
    {
        AdaptiveStreamController controller(6'000'000u);
        controller.observe_local({0.0, 0.0, 1});
        controller.observe_local({0.0, 4.0, 1});
        const auto decision = controller.take_decision();
        ok &= check(decision && decision->media_bitrate_bps == 5'100'000u &&
                        decision->pacing_interval == 5ms && decision->force_key_frame,
                    "scheduler-only update preserves pending keyframe");
        ok &= check(!controller.take_decision(), "decision is consumed once");
        controller.observe_local({0.0, 0.0, 1});
        const auto next = controller.take_decision();
        ok &= check(next && next->pacing_interval == 2ms && !next->force_key_frame,
                    "consumed keyframe does not carry into later decisions");
    }
    return ok ? 0 : 1;
}
