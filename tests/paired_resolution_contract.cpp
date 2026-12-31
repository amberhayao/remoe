#include "paired_resolution.h"

#include <chrono>
#include <cstdlib>
#include <iostream>

namespace {
using namespace std::chrono_literals;
using namespace remoe::paired_resolution;
constexpr auto t0 = ResolutionLadder::Clock::time_point{};

void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void geometry_contract() {
    constexpr Size desktop{3441, 1441};
    constexpr Size manual{1720, 720};
    constexpr Size lower{1152, 482};
    check(stream_header_size(true, desktop, manual) == desktop, "bit 8 announces real odd desktop dimensions");
    check(stream_header_size(true, desktop, lower) == desktop, "encoder rung cannot alter paired desktop geometry");
    check(stream_header_size(false, desktop, manual) == manual, "legacy header keeps scaled dimensions");
    check(!needs_geometry_rebuild(true, desktop, desktop, false), "unchanged geometry is not a switch");
    check(!needs_geometry_rebuild(true, desktop, desktop, true), "origin only does not reset paired viewport");
    check(needs_geometry_rebuild(false, desktop, desktop, true), "legacy origin-only behavior unchanged");
    check(needs_geometry_rebuild(true, desktop, {3440, 1441}, false), "width-only change is announced");
    check(needs_geometry_rebuild(true, desktop, {3441, 1440}, false), "height-only change is announced");
    check(can_adapt(true, true, true), "paired AV1 with feedback can adapt");
    check(!can_adapt(false, true, true), "unnegotiated session cannot adapt");
    check(!can_adapt(true, false, true), "non-AV1 cannot adapt");
    check(!can_adapt(true, true, false), "fixed quality or no feedback cannot adapt");
}

void ladder_contract() {
    constexpr Size top{1720, 720};
    constexpr Size middle{1152, 482};
    constexpr Size bottom{860, 360};
    ResolutionLadder ladder(top, 10'000'000);
    check(ladder.current_size() == top, "starts at the manual encoding ceiling");
    check(!ladder.poll(4'500'001, t0), "45% downward threshold is exact");
    check(!ladder.poll(4'500'000, t0 + 1s), "downward transition starts dwell");
    check(!ladder.poll(4'500'000, t0 + 3999ms), "transient congestion must not downshift");
    check(ladder.poll(4'500'000, t0 + 4s) == middle, "sustained congestion yields 67% even rung");
    check(ladder.current_size() == top, "proposal alone must not replace the live rung");
    ladder.applied();
    check(!ladder.poll(2'200'000, t0 + 5s), "next lower rung starts separate dwell");
    check(ladder.poll(2'200'000, t0 + 8s) == bottom, "22% sustained yields 50% rung");
    ladder.applied();
    check(!ladder.poll(4'799'999, t0 + 9s), "insufficient recovery stays low");
    check(!ladder.poll(4'800'000, t0 + 10s), "upward transition starts dwell");
    check(!ladder.poll(4'800'000, t0 + 15999ms), "upshift waits six seconds");
    check(ladder.poll(4'800'000, t0 + 16s) == middle, "48% sustained restores the middle rung");
    ladder.applied();
    check(!ladder.poll(7'800'000, t0 + 17s), "next recovery starts separate dwell");
    check(ladder.poll(7'800'000, t0 + 23s) == top, "78% sustained restores only the manual ceiling");
    ladder.applied();
    check(ladder.current_size() == top, "ceiling remains the manual scale");
}

void recovery_contract() {
    ResolutionLadder ladder({1720, 720}, 10'000'000);
    check(!ladder.poll(4'500'000, t0), "first low sample cannot change size");
    check(!ladder.poll(5'000'000, t0 + 2s), "short recovery cancels pending downshift");
    check(!ladder.poll(4'500'000, t0 + 3s), "congestion must restart the full dwell");
    check(ladder.poll(4'500'000, t0 + 6s) == Size{1152, 482}, "restarted dwell expires");
    ladder.applied();
    check(!ladder.poll(2'200'000, t0 + 7s), "second rung has a pending transition");
    ladder.rebase({1280, 700});
    check(ladder.current_size() == Size{856, 468}, "actual desktop change preserves a valid rung");
    check(!ladder.poll(2'200'000, t0 + 20s), "cannot drop below 360 pixels on either axis");
    ladder.rebase({640, 480});
    check(ladder.current_size() == Size{640, 480}, "invalid rung on smaller display returns to its ceiling");
    ladder.disable();
    ladder.rebase({1720, 720});
    check(!ladder.poll(0, t0 + 30s) && !ladder.poll(0, t0 + 45s), "failed candidate disables ladder for session");
    check(ladder.current_size() == Size{1720, 720}, "failed candidate does not change installed size");
    ResolutionLadder no_budget({1720, 720}, 0);
    check(!no_budget.poll(0, t0) && !no_budget.poll(0, t0 + 10s), "zero ceiling cannot adapt");
}

} // namespace

int main() {
    geometry_contract();
    ladder_contract();
    recovery_contract();
    std::cout << "paired_resolution_contract: PASS\n";
}
