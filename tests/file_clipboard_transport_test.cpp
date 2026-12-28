#include "file_clipboard.h"
#include "file_download.h"
#include "webrtc_transport.h"
#include <Windows.h>
#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <thread>
using namespace std::chrono_literals;
namespace {
struct Event { bool from_offerer; bool description; std::string value, metadata; };
struct State {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<Event> events;
    std::array<bool, 2> opened{};
    std::array<remoe::FileClipboardTransfer, 2> receivers;
    remoe::download::Host host;
    remoe::download::Client client;
    std::array<std::optional<std::filesystem::path>, 2> received;
    std::string error;
};
remoe::WebRtcTransport::Callbacks callbacks(State& state, bool offerer) {
    remoe::WebRtcTransport::Callbacks cb;
    cb.on_local_description = [&, offerer](auto d) {
        { std::lock_guard lock(state.mutex); state.events.push_back({offerer, true, std::move(d.sdp), std::move(d.type)}); }
        state.changed.notify_all();
    };
    cb.on_local_candidate = [&, offerer](auto c) {
        { std::lock_guard lock(state.mutex); state.events.push_back({offerer, false, std::move(c.candidate), std::move(c.mid)}); }
        state.changed.notify_all();
    };
    cb.on_open = [&, offerer] {
        { std::lock_guard lock(state.mutex); state.opened[offerer ? 0 : 1] = true; }
        state.changed.notify_all();
    };
    cb.on_binary = [&, offerer](auto message) {
        remoe::FileClipboardHeader h;
        if (message.size() >= sizeof(h)) {
            std::memcpy(&h, message.data(), sizeof(h));
            if (h.kind >= remoe::download::Request) {
                if (offerer) state.client.receive(h, std::span<const std::uint8_t>(message).subspan(sizeof(h)));
                else state.host.control(h, message.size());
                return;
            }
        }
        const int index = offerer ? 0 : 1;
        if (auto path = state.receivers[index].receive(message)) {
            { std::lock_guard lock(state.mutex); state.received[index] = path; }
            state.changed.notify_all();
        }
    };
    cb.on_error = [&](auto error) {
        { std::lock_guard lock(state.mutex); state.error = std::move(error); }
        state.changed.notify_all();
    };
    return cb;
}
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
}
int main() {
    try {
        State state;
        remoe::WebRtcTransport::Configuration ac, oc;
        ac.role = remoe::WebRtcTransport::Role::Answerer;
        oc.role = remoe::WebRtcTransport::Role::Offerer;
        remoe::WebRtcTransport answerer(ac, callbacks(state, false));
        remoe::WebRtcTransport offerer(oc, callbacks(state, true));
        answerer.start(); offerer.start();
        auto deadline = std::chrono::steady_clock::now() + 15s;
        for (;;) {
            Event event;
            {
                std::unique_lock lock(state.mutex);
                require(state.error.empty(), "WebRTC connection failed");
                if (state.opened[0] && state.opened[1]) break;
                require(std::chrono::steady_clock::now() < deadline, "WebRTC open timeout");
                if (state.events.empty()) { state.changed.wait_for(lock, 10ms); continue; }
                event = std::move(state.events.front()); state.events.pop_front();
            }
            auto& peer = event.from_offerer ? answerer : offerer;
            if (event.description) peer.set_remote_description(event.value, event.metadata);
            else peer.add_remote_candidate(event.value, event.metadata);
        }
        const auto root = std::filesystem::temp_directory_path() / ("remoe-speed-test-" + std::to_string(GetCurrentProcessId()));
        std::filesystem::create_directory(root);
        const auto source = root / "speed.bin";
        std::vector<std::uint8_t> expected(4 * 1024 * 1024);
        std::uint32_t random = 0xBADC0DE;
        for (auto& b : expected) { random ^= random << 13; random ^= random >> 17; random ^= random << 5; b = static_cast<std::uint8_t>(random); }
        { std::ofstream f(source, std::ios::binary); f.write(reinterpret_cast<const char*>(expected.data()), expected.size()); }
        const auto measure = [&](bool reverse, bool legacy) {
            auto& peer = reverse ? answerer : offerer;
            const int destination = reverse ? 0 : 1;
            { std::lock_guard lock(state.mutex); state.received[destination].reset(); }
            remoe::FileClipboardTransfer sender;
            sender.offer(source);
            require(sender.sending(), "file offer failed");
            const auto started = std::chrono::steady_clock::now();
            const auto limit = started + 20s;
            const auto send = [&](auto bytes) { return peer.send_binary(bytes); };
            while (sender.sending()) {
                require(std::chrono::steady_clock::now() < limit, "file send timeout");
                if (legacy) {
                    for (int i = 0; i < 4; ++i) require(sender.pump(send, peer.buffered_amount()), "legacy send failed");
                } else require(sender.pump_batch(send, [&] { return peer.buffered_amount(); }), "batch send failed");
                if (sender.sending()) std::this_thread::sleep_for(legacy ? 100ms : remoe::kClipboardFileActivePoll);
            }
            std::filesystem::path received;
            {
                std::unique_lock lock(state.mutex);
                require(state.changed.wait_until(lock, limit, [&] { return state.received[destination].has_value() || !state.error.empty(); }), "file receive timeout");
                require(state.error.empty() && state.received[destination].has_value(), "file receive failed");
                received = *state.received[destination];
            }
            const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            std::ifstream f(received, std::ios::binary);
            std::vector<std::uint8_t> actual(expected.size());
            f.read(reinterpret_cast<char*>(actual.data()), actual.size());
            require(static_cast<std::size_t>(f.gcount()) == expected.size() && actual == expected, "file content differs");
            f.close(); std::filesystem::remove_all(received.parent_path());
            std::cout << (reverse ? "Host -> Client" : "Client -> Host") << (legacy ? " legacy" : " batch")
                      << ": 4 MiB / " << seconds << " s = " << (4.0 / seconds) << " MiB/s\n" << std::flush;
            return seconds;
        };
        for (const bool reverse : {false, true}) {
            const auto old_seconds = measure(reverse, true);
            const auto new_seconds = measure(reverse, false);
            std::cout << "Loopback scheduling speedup: " << old_seconds / new_seconds << "x\n";
        }
        // Exercise a complete explicit download over the same open channel.
        const auto destination = root / "download.bin";
        constexpr std::size_t large = 94 * 1024 * 1024;
        {
            std::ofstream out(source, std::ios::binary);
            for (std::size_t i = 0; i < large; i += expected.size()) {
                expected[0] = static_cast<std::uint8_t>(i / expected.size());
                out.write(reinterpret_cast<const char*>(expected.data()), (std::min)(expected.size(), large - i));
            }
        }
        remoe::FileClipboardTransfer automatic;
        automatic.offer(source);
        require(!automatic.sending(), "94 MiB must not be offered automatically");
        const auto started = std::chrono::steady_clock::now();
        const auto choose = [&](const auto& name, auto size) {
            require(name == L"speed.bin" && size == large, "incorrect download offer");
            return destination;
        };
        state.client.update(true, choose);
        {
            std::jthread worker([&](std::stop_token stop) {
                while (!stop.stop_requested()) {
                    state.host.serve([&](auto& file, const auto&) { file.offer(source); },
                        [&](auto data) { return answerer.send_binary(data); },
                        [&] { return answerer.buffered_amount(); }, [&] { return !stop.stop_requested(); });
                    std::this_thread::sleep_for(2ms);
                }
            });
            while (!std::filesystem::exists(destination)) {
                require(std::chrono::steady_clock::now() - started < 55s, "download timed out");
                state.client.update(false, choose);
                if (auto cmd = state.client.take_command()) {
                    require(cmd->kind != remoe::download::Cancel, "download rejected");
                    require(offerer.send_binary(remoe::make_file_clipboard_message(*cmd)), "command failed");
                }
                std::this_thread::sleep_for(5ms);
            }
        }
        require(std::filesystem::file_size(destination) == large, "download size differs");
        {
            std::ifstream input(destination, std::ios::binary);
            std::vector<std::uint8_t> actual(expected.size());
            for (std::size_t i = 0; i < large; i += expected.size()) {
                expected[0] = static_cast<std::uint8_t>(i / expected.size());
                const auto count = (std::min)(expected.size(), large - i);
                input.read(reinterpret_cast<char*>(actual.data()), count);
                require(input && !std::memcmp(expected.data(), actual.data(), count), "download bytes differ");
            }
        }
        std::cout << "Host -> Client explicit 94 MiB verified, seconds="
                  << std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() << '\n';
        offerer.close(); answerer.close();
        std::filesystem::remove_all(root);
        return 0;
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
