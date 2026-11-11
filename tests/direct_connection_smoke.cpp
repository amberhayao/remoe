#include "direct_connection.h"
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <Windows.h>
using namespace std::chrono_literals;
int main() {
    try {
        const std::string key(64, 'a');
        if (!remoe::valid_direct_key(key) || remoe::valid_direct_key("password") ||
            remoe::valid_direct_key(std::string(64, 'g')) ||
            !remoe::valid_direct_ip("127.0.0.1") || !remoe::valid_direct_ip("::1") ||
            remoe::valid_direct_ip("remoe.example.com") ||
            !remoe::valid_direct_address("home.oza-oza.top") ||
            !remoe::valid_direct_address("localhost") ||
            !remoe::valid_direct_address("home.oza-oza.top.") ||
            remoe::valid_direct_address("home.oza-oza.top..") ||
            remoe::valid_direct_address("https://home.oza-oza.top") ||
            remoe::valid_direct_address("home.oza-oza.top:5000") ||
            remoe::valid_direct_address("-bad.example") ||
            remoe::valid_direct_address("999.999.999.999")) throw std::runtime_error("validation failed");
        const auto port = static_cast<std::uint16_t>(40000 + GetCurrentProcessId() % 15000);
        remoe::DirectHostListener listener("127.0.0.1", port);
        std::atomic_bool stop{false};
        auto bad_host = std::async(std::launch::async, [&] {
            try { (void)listener.accept(key, {}, [&] { return stop.load(); }); }
            catch (const std::exception&) { return true; }
            return false;
        });
        bool rejected = false;
        try { (void)remoe::connect_direct("127.0.0.1", port, std::string(64, 'b'), {}, 5s); }
        catch (const std::exception&) { rejected = true; }
        if (!rejected || !bad_host.get()) throw std::runtime_error("wrong PSK was not rejected");
        struct Round {
            std::promise<std::vector<std::uint8_t>> message;
            std::promise<void> closed;
        };
        std::vector<std::shared_ptr<Round>> rounds;
        for (int i = 0; i < 4; ++i) rounds.push_back(std::make_shared<Round>());
        // Keep closed transports alive deliberately. TCP must close at close(),
        // not when the final rtc callback/shared_ptr is eventually destroyed.
        std::vector<std::unique_ptr<remoe::WebRtcTransport>> old_hosts, old_clients;
        auto host_future = std::async(std::launch::async, [&] {
            for (const auto& round : rounds) {
                remoe::WebRtcTransport::Callbacks callbacks;
                auto closed = round->closed.get_future();
                callbacks.on_binary = [round](auto bytes) { round->message.set_value(std::move(bytes)); };
                callbacks.on_closed = [round] { round->closed.set_value(); };
                auto host = listener.accept(key, std::move(callbacks), [&] { return stop.load(); });
                if (closed.wait_for(2s) != std::future_status::ready) {
                    stop = true;
                    throw std::runtime_error("Host did not observe direct close within 2 seconds");
                }
                host->close();
                old_hosts.push_back(std::move(host));
            }
        });
        for (std::size_t i = 0; i < rounds.size(); ++i) {
            auto received = rounds[i]->message.get_future();
            auto client = remoe::connect_direct("localhost", port, key, {}, 5s);
            const std::vector<std::uint8_t> expected{1, 2, 3, static_cast<std::uint8_t>(i)};
            if (!client->send_binary(expected) || received.wait_for(2s) != std::future_status::ready ||
                received.get() != expected) throw std::runtime_error("authenticated WebRTC control failed");
            client->close();
            old_clients.push_back(std::move(client));
            // No sleep or delay: start the next connect immediately.
        }
        host_future.get();
        std::cout << "Direct TLS-PSK/WebRTC passed; wrong PSK rejected; 4 immediate reconnects passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
