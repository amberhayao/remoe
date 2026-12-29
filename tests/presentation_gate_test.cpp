#include "presentation_gate.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace {
using namespace std::chrono_literals;
using Gate = remoe::PresentationGate;
constexpr Gate::Time start{};

void check(bool good, const char* message) {
    if (good) return;
    std::fputs(message, stderr);
    std::fputc(10, stderr);
    std::exit(1);
}
} // namespace

int main() {
    Gate first(start);
    check(first.ready(), "first candidate must not depend on a DXGI signal");
    first.completed(false, start + 1ms);
    check(first.ready(), "failed first submission must keep permission");
    first.completed(true, start + 2ms);
    check(!first.ready(), "successful submission spends permission");
    check(!first.acquire(false, start + 251ms), "busy queue before probe interval");
    check(first.acquire(false, start + 252ms), "missing signal cannot freeze playback");
    first.completed(true, start + 253ms);
    check(first.acquire(true, start + 254ms), "new signal allows immediate attempt");
    first.completed(false, start + 255ms);
    check(first.acquire(false, start + 256ms), "busy or occluded Present keeps acquired permission");
    first.completed(true, start + 257ms);
    check(!first.acquire(false, start + 258ms), "permission cannot admit two successful submissions");
    std::puts("presentation gate: OK");
}
