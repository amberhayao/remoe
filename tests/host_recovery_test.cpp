#include "host_recovery.h"
#include <iostream>
#include <stdexcept>
using namespace std::chrono_literals;
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
int main() {
    try {
        using Guard = remoe::SessionSwitchGuard;
        const auto t = Guard::Clock::time_point{};
        Guard guard;
        require(guard.should_change({}, 1, t), "Start initial worker immediately");
        require(!guard.should_change(1, {}, t), "Do not stop on transient missing WTS session");
        require(!guard.should_change(1, {}, t + 9s), "Missing session grace");
        require(!guard.should_change(1, 1, t + 9500ms), "Unlock returns to same worker");
        require(!guard.should_change(1, {}, t + 10s), "Reset missing-session timer");
        require(guard.should_change(1, {}, t + 20s), "Stop after persistent missing session");
        require(!guard.should_change(1, 2, t + 21s), "Debounce genuine session change");
        require(!guard.should_change(1, 3, t + 22s), "Unstable target resets debounce");
        require(!guard.should_change(1, 3, t + 23s), "Still debounce");
        require(guard.should_change(1, 3, t + 24s), "Switch to stable different session");
        require(!guard.should_change(3, 3, t + 25s), "No restart after switch");

        remoe::MediaRecovery media;
        require(media.ready(t), "Initial media work allowed");
        require(media.failed(t), "First media failure does not close transport");
        require(!media.ready(t + 249ms) && media.ready(t + 250ms), "Back off retries");
        auto now = t + 250ms;
        for (unsigned i = 1; i < remoe::MediaRecovery::kMaxFailures; ++i) {
            const bool retry = media.failed(now);
            require(retry == (i + 1 < remoe::MediaRecovery::kMaxFailures), "Bound consecutive failures");
            now += 2s;
        }
        require(media.exhausted() && !media.ready(now + 1h), "Do not retry permanently broken media forever");
        media.succeeded();
        require(media.failures() == 0 && media.ready(now), "Successful frame resets retry budget");
        require(media.failed(now) && !media.exhausted(), "Recovery budget reusable after success");
        std::cout << "Transient WTS unlock, stable session change and bounded media retry tests passed.\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
