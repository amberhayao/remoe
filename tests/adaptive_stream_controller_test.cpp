#include "adaptive_stream_controller.h"
#include "session_extension.h"

#include <iostream>
#include <stdexcept>

int main() {
    try {
        using Controller = remoe::AdaptiveStreamController;
        using namespace std::chrono_literals;
        Controller controller(20'000'000, 60);
        const auto initial = controller.initial_decision();
        if (initial.media_bitrate_bps != 20'000'000 ||
            initial.pacing_bitrate_bps != 40'000'000 ||
            initial.pacing_interval.count() != 2) {
            throw std::runtime_error("controller did not honor the requested initial rate");
        }

        remoe::AdaptiveStreamController::NetworkFeedback severe;
        severe.loss_fraction = 0.08;
        controller.observe_network(severe);
        auto decrease = controller.take_decision();
        if (!decrease || decrease->media_bitrate_bps != 17'000'000 ||
            decrease->force_key_frame) {
            throw std::runtime_error("severe loss did not reduce bitrate without an IDR burst");
        }

        remoe::AdaptiveStreamController::LocalFeedback local;
        local.scheduler_lateness_ms = 4.5;
        controller.observe_local(local);
        auto high_rate_lateness = controller.take_decision();
        if (high_rate_lateness && high_rate_lateness->pacing_interval.count() == 5) {
            throw std::runtime_error("high bitrate incorrectly selected a 5 ms burst interval");
        }

        Controller overflow_controller(20'000'000, 60);
        local.dropped_batches = 1;
        overflow_controller.observe_local(local);
        auto overflow = overflow_controller.take_decision();
        if (!overflow || overflow->pacing_interval.count() > 3 || !overflow->force_key_frame) {
            throw std::runtime_error("local pacing pressure was not applied");
        }

        controller.observe_network(severe);
        if (controller.take_decision()) {
            throw std::runtime_error("repeated feedback bypassed the bitrate cooldown");
        }

        Controller low_rate_controller(6'000'000, 60);
        remoe::AdaptiveStreamController::LocalFeedback late_scheduler;
        late_scheduler.scheduler_lateness_ms = 4.5;
        low_rate_controller.observe_local(late_scheduler);
        auto relaxed_interval = low_rate_controller.take_decision();
        if (!relaxed_interval || relaxed_interval->pacing_interval.count() != 5) {
            throw std::runtime_error("low bitrate did not relax an overloaded scheduler");
        }

        const Controller::Clock::time_point start{};
        Controller delay(20'000'000, 60);
        Controller::NetworkFeedback delivery;
        delivery.delivered_bps = 16'000'000;
        delay.observe_network(delivery, start);
        if (delay.take_decision()) throw std::runtime_error("idle screen capped bandwidth");
        delivery.delay_overuse = true;
        delay.observe_network(delivery, start + 1s);
        const auto early = delay.take_decision();
        if (!early || early->media_bitrate_bps != 13'600'000)
            throw std::runtime_error("delay estimate ignored before loss");
        using Policy = Controller::Policy;
        for (const bool queue : {false, true}) {
            Controller weak(20'000'000, 60, Policy::WeakNetwork);
            weak.observe_network(delivery, start);
            if (weak.take_decision()) throw std::runtime_error("weak mode used the delivery estimate");
            auto loss = delivery;
            loss.loss_fraction = 0.08;
            weak.observe_network(loss, start);
            const auto decision = weak.take_decision();
            if (!decision || decision->media_bitrate_bps != 17'000'000)
                throw std::runtime_error("weak mode did not use receiver loss");
            Controller::NetworkFeedback clean;
            clean.receiver_report = true;
            weak.observe_network(clean, start + 4s);
            weak.observe_network(clean, start + 5s);
            if (queue) {
                Controller::LocalFeedback queued;
                queued.queue_delay_ms = 40.0;
                weak.observe_local(queued, start + 5s + 50ms);
                weak.observe_local({}, start + 5s + 100ms);
            } else {
                Controller::NetworkFeedback nack;
                nack.nack_packets = 1;
                weak.observe_network(nack, start + 5s + 50ms);
            }
            weak.observe_network(clean, start + 6s);
            weak.observe_network(clean, start + 7s);
            if (weak.take_decision()) throw std::runtime_error("weak mode restored rate across recent pressure");
            weak.observe_network(clean, start + 8s);
            if (const auto recovered = weak.take_decision(); !recovered || recovered->media_bitrate_bps <= 17'000'000)
                throw std::runtime_error("weak mode did not recover after three new clean reports");
        }

        using Extension = remoe::SessionExtension;
        constexpr Extension handlers[]{Extension::WeakNetwork, Extension::AdaptiveResolution};
        const std::string weak_offer[]{"x-remoe-weak-network:1"};
        const std::string resize_offer[]{"x-remoe-adaptive-resolution:1"};
        const std::string both[]{weak_offer[0], resize_offer[0]};
        const std::string conflict[]{weak_offer[0], "x-remoe-weak-network:2", resize_offer[0]};
        if (remoe::accepted_control_extensions(weak_offer, handlers) != static_cast<unsigned>(Extension::WeakNetwork) ||
            remoe::accepted_control_extensions(resize_offer, handlers) != static_cast<unsigned>(Extension::AdaptiveResolution) ||
            remoe::accepted_control_extensions(both, handlers) != (16u | 32u) ||
            remoe::accepted_control_extensions(conflict, handlers) != static_cast<unsigned>(Extension::AdaptiveResolution) ||
            remoe::accepted_control_extensions({}, handlers) || remoe::accepted_control_extensions(both, {}))
            throw std::runtime_error("video adaptation options were not negotiated independently");

        Controller jitter(20'000'000, 60);
        Controller::NetworkFeedback sample;
        sample.round_trip_time = 20ms;
        jitter.observe_network(sample, start);
        sample.round_trip_time = 90ms;
        jitter.observe_network(sample, start + 250ms);
        if (jitter.take_decision()) throw std::runtime_error("one RTT spike reduced rate");
        jitter.observe_network(sample, start + 500ms);
        if (!jitter.take_decision()) throw std::runtime_error("sustained RTT ignored");

        Controller burst(20'000'000, 60);
        sample = {};
        sample.nack_packets = 4;
        burst.observe_network(sample, start);
        burst.observe_network(sample, start + 300ms);
        if (burst.take_decision()) throw std::runtime_error("old NACKs accumulated");
        burst.observe_network(sample, start + 320ms);
        if (!burst.take_decision()) throw std::runtime_error("split NACK burst ignored");

        Controller mild(20'000'000, 60);
        sample = {};
        sample.receiver_report = true;
        sample.loss_fraction = 0.025;
        for (int i = 0; i < 3; ++i) {
            mild.observe_network(sample, start + i * 1s);
            const auto d = mild.take_decision();
            if (!d || d->capture_fps != 60) throw std::runtime_error("mild loss halved capture FPS");
        }

        Controller path(20'000'000, 60);
        sample = {};
        sample.receiver_report = true;
        sample.loss_fraction = 0.30;
        for (int i = 0; i < 4; ++i) {
            path.observe_network(sample, start + i * 1s);
            const auto d = path.take_decision();
            if (!d || d->capture_fps != (i == 0 ? 60u : i < 3 ? 30u : 15u) ||
                d->media_bitrate_bps < 2'000'000 || d->force_key_frame ||
                (i == 2 && d->media_bitrate_bps > 4'000'000))
                throw std::runtime_error("sustained loss backoff failed");
            if (i == 0 && path.fallback_fps(*d, 20'000'000) != 33)
                throw std::runtime_error("driver fallback did not throttle capture");
        }
        sample.loss_fraction = 0;
        auto last = path.initial_decision();
        for (int i = 4; i <= 40; ++i) {
            path.observe_network(sample, start + i * 1s);
            if (const auto d = path.take_decision()) {
                if (i < 6 || d->capture_fps > 60 || d->capture_fps > last.capture_fps * 1.25 ||
                    d->media_bitrate_bps > 20'000'000 ||
                    (d->media_bitrate_bps > last.media_bitrate_bps && d->capture_fps > last.capture_fps))
                    throw std::runtime_error("unsafe recovery step");
                last = *d;
            }
        }
        if (last.capture_fps != 60 || last.media_bitrate_bps != 20'000'000)
            throw std::runtime_error("stable path never recovered");

        // Idealized one-second link model. Feed back the fraction exceeding a
        // 4 Mbps bottleneck, then remove the limit and check convergence.
        Controller link(20'000'000, 60);
        auto target = link.initial_decision();
        for (int t = 0; t < 60; ++t) {
            const auto capacity = t < 30 ? 4'000'000.0 : 20'000'000.0;
            sample.loss_fraction = target.media_bitrate_bps > capacity ?
                1.0 - capacity / target.media_bitrate_bps : 0;
            link.observe_network(sample, start + t * 1s);
            if (const auto d = link.take_decision()) target = *d;
            if (t >= 2 && t < 30 && target.media_bitrate_bps > 5'000'000)
                throw std::runtime_error("failed to follow simulated bottleneck");
        }
        if (target.media_bitrate_bps != 20'000'000 || target.capture_fps != 60)
            throw std::runtime_error("simulated link did not recover");

        Controller slow(1'000'000, 8);
        slow.observe_network(severe, start);
        slow.observe_network(severe, start + 1s);
        if (slow.take_decision()) throw std::runtime_error("low user cap exceeded");
        Controller merged(6'000'000, 60);
        merged.observe_local(local, start);
        merged.observe_local({}, start + 50ms);
        const auto recovery = merged.take_decision();
        if (!recovery || !recovery->force_key_frame || recovery->pacing_interval != 2ms)
            throw std::runtime_error("pacer change lost pending key frame");
        std::cout << "Adaptive stream controller test passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Adaptive stream controller test failed: " << error.what() << '\n';
        return 1;
    }
}
