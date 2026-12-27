#include "encoder_recovery.h"

#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

using namespace std::chrono_literals;
using Backend = remoe::HardwareEncoderBackend;

namespace {

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

void test_retry_budget() {
    remoe::EncoderRecovery recovery;
    const auto now = remoe::EncoderRecovery::Clock::time_point{};
    require(recovery.can_send(false, true) && !recovery.pending(), "Healthy frames are not blocked");
    require(recovery.next_backend(Backend::OneVpl) == Backend::OneVpl, "Try the active backend first");
    require(recovery.failed(now), "First failure keeps the session open");
    require(recovery.pending() && !recovery.can_send(true, true), "Pending rebuild blocks old key frames");
    require(!recovery.ready(now + 249ms) && recovery.ready(now + 250ms), "First retry is paced");
    recovery.rebuilt();
    require(recovery.needs_key_frame() && recovery.failures() == 1, "Allocating does not reset the budget");
    require(!recovery.can_send(false, true) && !recovery.can_send(true, false),
            "A replacement must start with a nonempty key frame");
    require(!recovery.sent(false, true, true) && !recovery.sent(true, false, true) &&
            !recovery.sent(true, true, false), "Delta, empty and dropped frames cannot complete recovery");
    require(recovery.failures() == 1 && recovery.can_send(true, true), "An accepted key frame is still required");
    require(recovery.next_backend(Backend::OneVpl) == Backend::Nvenc &&
            recovery.next_backend(Backend::Nvenc) == Backend::OneVpl, "Try the other backend after pre-key failure");
    require(recovery.sent(true, true, true) && recovery.failures() == 0 && !recovery.needs_key_frame(),
            "An accepted key frame resets the retry budget");
    require(!recovery.sent(true, true, true), "Recovery completion is emitted once");

    constexpr std::array delays{250ms, 500ms, 1000ms, 2000ms, 2000ms};
    auto time = now + 1s;
    for (const auto delay : delays) {
        require(recovery.failed(time), "Retry while within budget");
        require(!recovery.ready(time + delay - 1ms) && recovery.ready(time + delay), "Retry backs off up to 2s");
        time += delay;
        recovery.rebuilt();
        require(!recovery.sent(true, true, false), "Backpressure never resets an outage budget");
    }
    require(!recovery.failed(time) && !recovery.ready(time + 1h), "Consecutive failures exhaust the budget");
}

void test_backend_fallback() {
    std::vector<Backend> attempts;
    unsigned reports = 0;
    const auto report = [&](const std::exception&) { ++reports; };
    const auto open = [&](Backend backend) {
        attempts.push_back(backend);
        remoe::require_encoder_profile(backend == Backend::OneVpl ? 0x42e02au : 0x42e029u, 0x42e02au);
        return backend;
    };
    require(remoe::try_encoder_backends(Backend::OneVpl, open, report) == Backend::OneVpl &&
            attempts == std::vector{Backend::OneVpl} && reports == 0, "Keep a compatible active backend");
    attempts.clear();
    require(remoe::try_encoder_backends(Backend::Nvenc, open, report) == Backend::OneVpl &&
            attempts == std::vector{Backend::Nvenc, Backend::OneVpl} && reports == 1,
            "Try the alternate backend without accepting a mismatched H.264 profile");
    for (const bool programming_error : {false, true}) {
        attempts.clear();
        bool rejected = false;
        try {
            remoe::try_encoder_backends(Backend::OneVpl, [&](Backend backend) {
                attempts.push_back(backend);
                if (programming_error) throw std::logic_error("invalid replacement request");
                remoe::require_encoder_profile(0x42e029u, 0x42e02au);
            }, report);
        } catch (const std::exception&) { rejected = true; }
        const auto expected = programming_error ? std::vector{Backend::OneVpl} :
            std::vector{Backend::OneVpl, Backend::Nvenc};
        require(rejected && attempts == expected, "Reject incompatible candidates; do not retry programming errors");
    }
}

} // namespace

int main() {
    try {
        test_retry_budget();
        test_backend_fallback();
        std::cout << "Encoder retry, key-frame gate and profile-preserving backend fallback passed." << std::endl;
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
