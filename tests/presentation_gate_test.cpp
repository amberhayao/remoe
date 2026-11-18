#include "presentation_gate.h"
#include <iostream>
#include <stdexcept>
using namespace std::chrono_literals;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
int main() {
    try {
        using Gate = remoe::PresentationGate;
        const Gate::Time start{};
        Gate gate(start);
        require(!gate.acquire(false, start + 1ms), "busy queue must drop without blocking");
        require(gate.acquire(true, start + 2ms), "latency signal permits presentation");
        gate.completed(false, start + 2ms); // WAS_STILL_DRAWING or OCCLUDED
        for (int i = 3; i < 200; ++i) {
            require(gate.acquire(false, start + i * 1ms), "failed Present lost readiness forever");
            gate.completed(false, start + i * 1ms);
        }
        require(gate.acquire(false, start + 200ms), "restore must not require a fresh signal");
        gate.completed(true, start + 200ms);
        require(!gate.ready(), "successful Present must consume permission");
        require(!gate.acquire(false, start + 449ms), "normal pacing must remain active");
        require(gate.acquire(false, start + 450ms), "missing driver signal must permit bounded probe");
        gate.completed(true, start + 450ms);
        require(!gate.acquire(false, start + 451ms), "probe must not disable pacing");
        require(gate.acquire(false, start + 24h), "long idle must recover without signal");
        gate.completed(true, start + 24h);
        require(gate.acquire(true, start + 24h + 1ms), "normal signaling after idle");
        std::cout << "presentation readiness retention, missing signal probe, and 24-hour idle passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
