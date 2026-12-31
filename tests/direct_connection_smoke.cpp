#include "direct_connection.h"
#include "client_session_error.h"
#include <Windows.h>
#include <bcrypt.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <future>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace std::chrono_literals;
using remoe::WebRtcTransport;
using Bytes = std::vector<std::uint8_t>;
constexpr char kLoopback[] = "127.0.0.1";

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::string ephemeral_key() {
    std::array<unsigned char, 32> bytes{};
    require(BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()),
                            BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0, "Test RNG failed");
    constexpr char hex[] = "0123456789abcdef";
    std::string result(64, '0');
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        result[2 * i] = hex[bytes[i] >> 4];
        result[2 * i + 1] = hex[bytes[i] & 15];
    }
    SecureZeroMemory(bytes.data(), bytes.size());
    return result;
}

struct Events {
    std::promise<Bytes> binary;
    std::promise<void> closed;
    std::atomic_uint close_calls{0};
};

WebRtcTransport::Callbacks observe(const std::shared_ptr<Events>& events) {
    WebRtcTransport::Callbacks callbacks;
    callbacks.on_binary = [events](Bytes bytes) { events->binary.set_value(std::move(bytes)); };
    callbacks.on_closed = [events] {
        if (events->close_calls.fetch_add(1) == 0) events->closed.set_value();
    };
    return callbacks;
}

void expect_binary(std::future<Bytes>& received, const Bytes& expected, const char* message) {
    require(received.wait_for(2s) == std::future_status::ready && received.get() == expected, message);
}

void test_session(remoe::DirectHostListener& listener, std::uint16_t port, const std::string& key,
                  bool client_closes, std::vector<std::unique_ptr<WebRtcTransport>>& retired) {
    const auto host_events = std::make_shared<Events>();
    const auto client_events = std::make_shared<Events>();
    auto host_message = host_events->binary.get_future();
    auto client_message = client_events->binary.get_future();
    auto host_closed = host_events->closed.get_future();
    auto client_closed = client_events->closed.get_future();
    std::promise<std::unique_ptr<WebRtcTransport>> accepted;
    auto host_result = accepted.get_future();
    std::jthread acceptor([&](std::stop_token stop) {
        try {
            accepted.set_value(listener.accept(key, observe(host_events),
                [stop] { return stop.stop_requested(); }, {WebRtcTransport::VideoCodec::Av1,
                                                         WebRtcTransport::VideoCodec::H264}));
        } catch (...) {
            accepted.set_exception(std::current_exception());
        }
    });
    auto client = remoe::connect_direct(kLoopback, port, key, observe(client_events), 8s,
                                        {WebRtcTransport::VideoCodec::H264});
    require(host_result.wait_for(2s) == std::future_status::ready, "Host bootstrap did not return");
    auto host = host_result.get();
    require(host && client && host->is_open() && client->is_open(), "Control channel did not open");
    require(host->negotiated_video_codec() == WebRtcTransport::VideoCodec::H264,
            "Host did not select the offered codec from its preference vector");

    const Bytes to_host{1, 0, 3, 5};
    const Bytes to_client{2, 0, 4, 6};
    require(client->send_binary(to_host) && host->send_binary(to_client), "Control send failed");
    expect_binary(host_message, to_host, "Client-to-host payload mismatch or timeout");
    expect_binary(client_message, to_client, "Host-to-client payload mismatch or timeout");

    (client_closes ? client : host)->close();
    require(host_closed.wait_for(2s) == std::future_status::ready &&
                client_closed.wait_for(2s) == std::future_status::ready,
            "Both sides did not observe closure");
    host->close();
    client->close();
    require(host_events->close_calls.load() == 1 && client_events->close_calls.load() == 1,
            "Close notification was duplicated");
    // Reconnect while old callback objects are still alive.
    retired.push_back(std::move(host));
    retired.push_back(std::move(client));
}
} // namespace

int main() {
    // Bound the standalone test even if a thread join ever regresses.
    std::mutex watchdog_mutex;
    std::condition_variable_any watchdog_wake;
    std::jthread watchdog([&](std::stop_token stop) {
        std::unique_lock lock(watchdog_mutex);
        watchdog_wake.wait_for(lock, stop, 30s, [] { return false; });
        if (!stop.stop_requested()) {
            std::cerr << "Direct loopback watchdog expired\n";
            std::_Exit(2);
        }
    });
    try {
        const auto key = ephemeral_key();
        require(remoe::valid_direct_key(key) && remoe::valid_direct_ip(kLoopback), "Valid test input rejected");
        require(remoe::valid_direct_address("node.example.invalid.") &&
                    !remoe::valid_direct_address("https://node.example.invalid") &&
                    !remoe::valid_direct_address("127.0.0.1:5000"), "Unexpected address validation");
        // No discovery or probe: try to bind only the explicit loopback endpoint.
        std::uint16_t port = static_cast<std::uint16_t>(40000 + GetCurrentProcessId() % 12000);
        std::unique_ptr<remoe::DirectHostListener> listener;
        for (int attempt = 0; attempt < 8; ++attempt, ++port) {
            try {
                listener = std::make_unique<remoe::DirectHostListener>(kLoopback, port);
                break;
            } catch (const std::runtime_error&) {
                if (attempt == 7) throw;
            }
        }
        std::vector<std::unique_ptr<WebRtcTransport>> retired;
        test_session(*listener, port, key, true, retired);
        test_session(*listener, port, key, false, retired);
        // A listening socket with no responder gets past TCP but cannot finish TLS.
        bool tls_timeout = false;
        try {
            (void)remoe::connect_direct(kLoopback, port, key, {}, 500ms, {WebRtcTransport::VideoCodec::Av1});
        } catch (const remoe::ClientSessionError& error) {
            tls_timeout = error.stage == remoe::ClientSessionError::Tls &&
                std::string_view(error.what()).find(key) == std::string_view::npos;
        }
        require(tls_timeout, "TLS timeout must be distinguished from TCP and video failures");
        std::cout << "Direct loopback: authenticated bootstrap, codec selection, bidirectional data, close and reconnect passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
