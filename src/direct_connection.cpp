#include "tcp_server.h"
#include "direct_connection.h"
#include "client_session_error.h"
#include "webrtc_tcp_bootstrap.h"
#include <WS2tcpip.h>
#include <Windows.h>
#include <bcrypt.h>
#include <mbedtls/ssl.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/platform_util.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace remoe {
namespace {
// Transport based on the author's authenticated Windows direct mode (1f8e8ca).
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr int kCiphers[] = {MBEDTLS_TLS_ECDHE_PSK_WITH_CHACHA20_POLY1305_SHA256, 0};
constexpr unsigned char kIdentity[] = "remoe-direct-v1";
int random_bytes(void*, unsigned char* output, std::size_t length) {
    return BCryptGenRandom(nullptr, output, static_cast<ULONG>(length),
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0 ? 0 : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
void tls_check(int result) {
    if (result != 0) {
        throw std::runtime_error("Direct TLS failed, Mbed TLS error " + std::to_string(result));
    }
}
bool retry_tls(int value) {
    return value == MBEDTLS_ERR_SSL_WANT_READ || value == MBEDTLS_ERR_SSL_WANT_WRITE;
}

// Mbed TLS contexts are serialized, but never locked while waiting for network IO.
// Its BIO callbacks use nonblocking sockets. This allows ICE callbacks to send
// while the bootstrap thread waits for incoming TLS records.
class DirectStream : public std::enable_shared_from_this<DirectStream> {
public:
    DirectStream() { mbedtls_ssl_init(&ssl_); mbedtls_ssl_config_init(&config_); }
    ~DirectStream() {
        close();
        mbedtls_ssl_free(&ssl_);
        mbedtls_ssl_config_free(&config_);
    }
    // Explicitly close the bootstrap connection when its WebRTC session closes,
    // instead of waiting for asynchronous rtc callback ownership to release it.
    void close() noexcept {
        if (closed_.exchange(true)) return;
        {
            std::lock_guard lock(tls_mutex_);
            if (socket_ != INVALID_SOCKET) {
                // Nonblocking, best effort. TCP FIN still signals loss if WANT_WRITE.
                if (handshake_done_) (void)mbedtls_ssl_close_notify(&ssl_);
                shutdown(socket_, SD_BOTH);
                closesocket(socket_);
                socket_ = INVALID_SOCKET;
            }
        }
        // Don't hold the monitor lock while joining: its callback may re-enter close().
        std::thread monitor;
        {
            std::lock_guard lock(monitor_mutex_);
            monitor = std::move(monitor_);
        }
        if (monitor.joinable()) {
            if (monitor.get_id() == std::this_thread::get_id()) monitor.detach();
            else monitor.join();
        }
    }
    void monitor_disconnect(std::function<void()> on_disconnected) {
        std::lock_guard lock(monitor_mutex_);
        if (closed_.load()) return;
        monitor_ = std::thread([self = shared_from_this(), on_disconnected = std::move(on_disconnected)] {
            // Bootstrap may leave a final buffered ACK/candidate. Drain it; only
            // closure/error is a lifetime signal, never unauthenticated raw bytes.
            std::array<unsigned char, 4096> ignored{};
            while (!self->closed_.load()) {
                int received;
                {
                    std::lock_guard tls_lock(self->tls_mutex_);
                    if (self->closed_.load()) return;
                    received = mbedtls_ssl_read(&self->ssl_, ignored.data(), ignored.size());
                }
                if (received > 0) continue;
                if (!retry_tls(received)) {
                    if (!self->closed_.load()) {
                        try { if (on_disconnected) on_disconnected(); } catch (...) {}
                    }
                    return;
                }
                std::this_thread::sleep_for(10ms);
            }
        });
    }
    DirectStream(const DirectStream&) = delete;
    DirectStream& operator=(const DirectStream&) = delete;
    void attach(SOCKET socket) {
        socket_ = socket;
        u_long nonblocking = 1;
        if (ioctlsocket(socket_, FIONBIO, &nonblocking) != 0) throw std::runtime_error("Direct socket setup failed");
        BOOL no_delay = TRUE;
        setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&no_delay), sizeof(no_delay));
    }
    void connect_address(const std::string& address, std::uint16_t port, Clock::time_point deadline) {
        if (!valid_direct_address(address)) throw std::runtime_error("Direct address must be an IP or DNS name, without scheme/port");
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        hints.ai_flags = AI_NUMERICSERV | (valid_direct_ip(address) ? AI_NUMERICHOST : 0);
        addrinfo* raw = nullptr;
        const int resolved = getaddrinfo(address.c_str(), std::to_string(port).c_str(), &hints, &raw);
        if (resolved != 0) {
            throw ClientSessionError(ClientSessionError::Dns);
        }
        std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(raw, freeaddrinfo);
        std::size_t remaining_addresses = 0;
        for (auto* candidate = raw; candidate; candidate = candidate->ai_next) {
            if (candidate->ai_family == AF_INET || candidate->ai_family == AF_INET6) ++remaining_addresses;
        }
        // Try every A/AAAA answer. A broken first address must not prevent fallback.
        // Divide the remaining connect budget rather than spending it all on IPv6.
        int last_error = WSAETIMEDOUT;
        for (auto* candidate = raw; candidate && Clock::now() < deadline; candidate = candidate->ai_next) {
            if (candidate->ai_family != AF_INET && candidate->ai_family != AF_INET6) continue;
            const auto now = Clock::now();
            if (now >= deadline) break;
            const auto attempt_deadline = now + (deadline - now) / remaining_addresses--;
            SOCKET socket = ::socket(candidate->ai_family, SOCK_STREAM, IPPROTO_TCP);
            if (socket == INVALID_SOCKET) { last_error = WSAGetLastError(); continue; }
            attach(socket);
            if (::connect(socket_, candidate->ai_addr, static_cast<int>(candidate->ai_addrlen)) == 0) return;
            last_error = WSAGetLastError();
            if (last_error == WSAEWOULDBLOCK || last_error == WSAEINPROGRESS) {
                last_error = WSAETIMEDOUT;
                while (Clock::now() < attempt_deadline) {
                    fd_set write_set, errors;
                    FD_ZERO(&write_set); FD_ZERO(&errors);
                    FD_SET(socket_, &write_set); FD_SET(socket_, &errors);
                    timeval wait{0, 50000};
                    const int ready = select(0, nullptr, &write_set, &errors, &wait);
                    if (ready == SOCKET_ERROR) { last_error = WSAGetLastError(); break; }
                    if (ready > 0) {
                        int status = 0, length = sizeof(status);
                        if (getsockopt(socket_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&status), &length) == 0) {
                            if (status == 0) return;
                            last_error = status;
                        } else { last_error = WSAGetLastError(); }
                        break;
                    }
                }
            }
            closesocket(socket_);
            socket_ = INVALID_SOCKET;
        }
        throw ClientSessionError(last_error == WSAETIMEDOUT ? ClientSessionError::TcpTimeout : ClientSessionError::Tcp);
    }
    // If TCP uses loopback, constrain ICE to the same local loopback IP.
    // Other direct sessions retain the normal interface selection.
    std::optional<std::string> loopback_ice_address() const {
        sockaddr_storage local{};
        int size = sizeof(local);
        if (getsockname(socket_, reinterpret_cast<sockaddr*>(&local), &size) != 0) {
            throw std::runtime_error("Direct local socket address unavailable");
        }
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(&local);
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(&local);
        if (!(local.ss_family == AF_INET && (ntohl(v4->sin_addr.s_addr) >> 24) == 127) &&
            !(local.ss_family == AF_INET6 && IN6_IS_ADDR_LOOPBACK(&v6->sin6_addr))) return std::nullopt;
        std::array<char, INET6_ADDRSTRLEN> address{};
        if (getnameinfo(reinterpret_cast<const sockaddr*>(&local), size, address.data(),
                        static_cast<DWORD>(address.size()), nullptr, 0, NI_NUMERICHOST) != 0) {
            throw std::runtime_error("Direct local socket address invalid");
        }
        return std::string(address.data());
    }
    void handshake(bool server, const std::string& key, Clock::time_point deadline,
                   std::function<bool()> stop = {}) {
        if (!valid_direct_key(key)) throw std::runtime_error("Direct key must contain exactly 64 hexadecimal characters");
        stop_ = std::move(stop);
        tls_check(mbedtls_ssl_config_defaults(&config_, server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
                                              MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT));
        mbedtls_ssl_conf_min_tls_version(&config_, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_max_tls_version(&config_, MBEDTLS_SSL_VERSION_TLS1_2);
        mbedtls_ssl_conf_ciphersuites(&config_, kCiphers);
        mbedtls_ssl_conf_rng(&config_, random_bytes, nullptr);
        mbedtls_ssl_conf_renegotiation(&config_, MBEDTLS_SSL_RENEGOTIATION_DISABLED);
        mbedtls_ssl_conf_session_tickets(&config_, MBEDTLS_SSL_SESSION_TICKETS_DISABLED);
        std::array<unsigned char, 32> psk{};
        auto nibble = [](char ch) -> unsigned char {
            return static_cast<unsigned char>(ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10);
        };
        for (std::size_t i = 0; i < psk.size(); ++i) psk[i] = static_cast<unsigned char>((nibble(key[2*i]) << 4) | nibble(key[2*i+1]));
        const int configured = mbedtls_ssl_conf_psk(&config_, psk.data(), psk.size(), kIdentity, sizeof(kIdentity)-1);
        mbedtls_platform_zeroize(psk.data(), psk.size());
        tls_check(configured);
        tls_check(mbedtls_ssl_setup(&ssl_, &config_));
        // Deliberately no mbedtls_ssl_set_hostname(): no DNS name or SNI extension.
        mbedtls_ssl_set_bio(&ssl_, this, send_raw, receive_raw, nullptr);
        for (;;) {
            if (!alive(deadline)) throw std::runtime_error("Direct TLS handshake cancelled/timed out");
            const int status = mbedtls_ssl_handshake(&ssl_);
            if (status == 0) { handshake_done_ = true; break; }
            if (!retry_tls(status)) tls_check(status);
            std::this_thread::sleep_for(5ms);
        }
    }
    void forget_stop() {
        // A late RTC callback can retain this stream after accept() returns.
        // Synchronize clearing the caller's predicate before crossing that boundary.
        std::lock_guard lock(stop_mutex_);
        stop_ = {};
    }
    bool send_all(const void* data, std::size_t size) {
        std::lock_guard send_lock(send_mutex_);
        const auto deadline = Clock::now() + 15s;
        const auto* bytes = static_cast<const unsigned char*>(data);
        while (size) {
            if (!alive(deadline)) return false;
            int sent;
            {
                std::lock_guard lock(tls_mutex_);
                if (closed_.load()) return false;
                sent = mbedtls_ssl_write(&ssl_, bytes, (std::min)(size, std::size_t{16384}));
            }
            if (sent > 0) { bytes += sent; size -= sent; }
            else if (retry_tls(sent)) std::this_thread::sleep_for(5ms);
            else return false;
        }
        return true;
    }
    bool receive_all(void* data, std::size_t size, Clock::time_point deadline) {
        auto* bytes = static_cast<unsigned char*>(data);
        while (size) {
            if (!alive(deadline)) return false;
            int received;
            {
                std::lock_guard lock(tls_mutex_);
                if (closed_.load()) return false;
                received = mbedtls_ssl_read(&ssl_, bytes, size);
            }
            if (received > 0) { bytes += received; size -= received; }
            else if (retry_tls(received)) std::this_thread::sleep_for(5ms);
            else return false;
        }
        return true;
    }
private:
    bool alive(Clock::time_point deadline) {
        if (closed_.load() || Clock::now() >= deadline) return false;
        std::lock_guard lock(stop_mutex_);
        return !(stop_ && stop_());
    }
    static int send_raw(void* context, const unsigned char* data, std::size_t length) {
        const auto self = static_cast<DirectStream*>(context);
        const int result = ::send(self->socket_, reinterpret_cast<const char*>(data), static_cast<int>(length), 0);
        if (result >= 0) return result;
        return WSAGetLastError() == WSAEWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
    }
    static int receive_raw(void* context, unsigned char* data, std::size_t length) {
        const auto self = static_cast<DirectStream*>(context);
        const int result = ::recv(self->socket_, reinterpret_cast<char*>(data), static_cast<int>(length), 0);
        if (result >= 0) return result;
        return WSAGetLastError() == WSAEWOULDBLOCK ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_RECV_FAILED;
    }
    WinsockRuntime runtime_;
    SOCKET socket_ = INVALID_SOCKET;
    mbedtls_ssl_context ssl_{};
    mbedtls_ssl_config config_{};
    std::mutex tls_mutex_, send_mutex_, monitor_mutex_, stop_mutex_;
    std::atomic_bool closed_{false};
    bool handshake_done_ = false;
    std::thread monitor_;
    std::function<bool()> stop_;
};
WebRtcTcpBootstrapIo stream_io(std::shared_ptr<DirectStream> stream) {
    return {
        [stream](const void* data, std::size_t size) { return stream->send_all(data, size); },
        [stream](void* data, std::size_t size, auto deadline) { return stream->receive_all(data, size, deadline); }
    };
}
// A shared once gate avoids duplicate app notifications from the TCP monitor
// and the WebRTC close callback. It never captures an owning transport pointer.
std::unique_ptr<WebRtcTransport> establish_direct_session(
    std::shared_ptr<DirectStream> stream, WebRtcTransport::Role role,
    WebRtcTransport::Callbacks callbacks, std::chrono::milliseconds timeout,
    std::vector<WebRtcTransport::VideoCodec> codecs) {
    auto bind_address = stream->loopback_ice_address();
    auto notified = std::make_shared<std::atomic_bool>(false);
    auto disconnected = [notified, callback = callbacks.on_closed] {
        if (!notified->exchange(true)) {
            try { if (callback) callback(); } catch (...) {}
        }
    };
    callbacks.on_closed = [stream, disconnected] {
        stream->close(); // Joins the monitor before app callback state can expire.
        disconnected();
    };
    try {
        auto transport = establish_webrtc_over_tcp(role, stream_io(stream), std::move(callbacks),
            timeout, {}, std::move(codecs), std::move(bind_address));
        stream->forget_stop();
        stream->monitor_disconnect(disconnected);
        return transport;
    } catch (...) {
        stream->forget_stop();
        stream->close();
        throw;
    }
}
} // namespace
bool valid_direct_ip(std::string_view address) {
    if (address.find(char{0}) != std::string_view::npos) return false;
    const std::string value(address);
    IN_ADDR v4{}; IN6_ADDR v6{};
    return InetPtonA(AF_INET, value.c_str(), &v4) == 1 || InetPtonA(AF_INET6, value.c_str(), &v6) == 1;
}
bool valid_direct_address(std::string_view address) {
    if (address.empty() || address.find(char{0}) != std::string_view::npos) return false;
    if (valid_direct_ip(address)) return true;
    if (address.back() == '.') address.remove_suffix(1); // DNS absolute name
    if (address.empty() || address.size() > 253 || address.back() == '.') return false;
    auto alnum = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
    };
    bool has_letter = false;
    std::size_t start = 0;
    while (start < address.size()) {
        auto end = address.find('.', start);
        if (end == std::string_view::npos) end = address.size();
        const auto label = address.substr(start, end - start);
        if (label.empty() || label.size() > 63 || !alnum(label.front()) || !alnum(label.back())) return false;
        for (char ch : label) {
            if (!alnum(ch) && ch != '-') return false;
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')) has_letter = true;
        }
        start = end + 1;
    }
    return has_letter; // Do not silently resolve malformed dotted numeric IPs.
}
bool valid_direct_key(std::string_view key) noexcept {
    return key.size() == 64 && std::all_of(key.begin(), key.end(), [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    });
}
std::string load_direct_key_file(const std::string& path) {
    const std::u8string utf8_path(reinterpret_cast<const char8_t*>(path.data()), path.size());
    std::ifstream file(std::filesystem::path(utf8_path), std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open direct key file");
    std::array<char, 129> bytes{};
    file.read(bytes.data(), bytes.size());
    if (file.gcount() > 128) {
        mbedtls_platform_zeroize(bytes.data(), bytes.size());
        throw std::runtime_error("Direct key file is too large");
    }
    std::string key(bytes.data(), static_cast<std::size_t>(file.gcount()));
    mbedtls_platform_zeroize(bytes.data(), bytes.size());
    const auto end = key.find_last_not_of(" \r\n\t");
    if (end != std::string::npos) key.resize(end+1);
    if (!valid_direct_key(key)) {
        mbedtls_platform_zeroize(key.data(), key.size());
        throw std::runtime_error("Direct key file must contain 64 hexadecimal characters (256 random bits)");
    }
    return key;
}
struct DirectHostListener::Impl {
    WinsockRuntime runtime;
    TcpServer listener;
    Impl(const std::string& address, std::uint16_t port) : listener(address, port) {}
};
DirectHostListener::DirectHostListener(const std::string& address, std::uint16_t port) {
    if (!valid_direct_ip(address)) throw std::runtime_error("Direct bind must be a numeric IP address");
    impl_ = std::make_unique<Impl>(address, port);
}
DirectHostListener::~DirectHostListener() = default;
std::unique_ptr<WebRtcTransport> DirectHostListener::accept(
    const std::string& key, WebRtcTransport::Callbacks callbacks,
    std::function<bool()> stop_requested, std::vector<WebRtcTransport::VideoCodec> codecs) {
    if (!valid_direct_key(key)) throw std::runtime_error("Invalid direct key");
    while (!(stop_requested && stop_requested())) {
        std::string peer;
        const SOCKET socket = impl_->listener.accept_client(peer, 250ms);
        if (socket == INVALID_SOCKET) continue;
        std::shared_ptr<DirectStream> stream;
        try {
            stream = std::make_shared<DirectStream>();
        } catch (...) {
            closesocket(socket);
            throw;
        }
        stream->attach(socket);
        stream->handshake(true, key, Clock::now() + 10s, std::move(stop_requested));
        return establish_direct_session(stream, WebRtcTransport::Role::Answerer,
            std::move(callbacks), 15s, std::move(codecs));
    }
    throw std::runtime_error("Direct listener stopped");
}
std::unique_ptr<WebRtcTransport> connect_direct(
    const std::string& address, std::uint16_t port, const std::string& key,
    WebRtcTransport::Callbacks callbacks, std::chrono::milliseconds timeout,
    std::vector<WebRtcTransport::VideoCodec> codecs) {
    if (timeout <= 0ms) throw std::runtime_error("Direct timeout must be positive");
    if (!valid_direct_key(key)) throw std::runtime_error("Invalid direct key");
    auto stream = std::make_shared<DirectStream>();
    const auto now = Clock::now();
    const auto max_timeout = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now);
    const auto deadline = now + (std::min)(timeout, max_timeout);
    stream->connect_address(address, port, deadline);
    try {
        stream->handshake(false, key, deadline);
    } catch (const std::runtime_error&) {
        throw ClientSessionError(ClientSessionError::Tls);
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
    if (remaining <= 0ms) throw ClientSessionError(ClientSessionError::Negotiation);
    try {
        return establish_direct_session(stream, WebRtcTransport::Role::Offerer,
            std::move(callbacks), remaining, std::move(codecs));
    } catch (const std::exception&) {
        throw ClientSessionError(ClientSessionError::Negotiation);
    }
}
} // namespace remoe
