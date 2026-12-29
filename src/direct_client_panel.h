#pragma once

#include "direct_connection.h"

#include <windows.h>

#include <charconv>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace remoe {

inline constexpr std::size_t kDirectClientKeyCharacters = 64;

inline std::uint16_t direct_client_port(std::string_view text) noexcept {
    if (text.empty() || text.size() > 5) return 0;
    unsigned int value = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value == 0 || value > 65535) return 0;
    return static_cast<std::uint16_t>(value);
}

// The launcher passes the sole owner to its existing session worker. Nothing in
// this type is serialized, and the worker clears the key as soon as setup ends.
class DirectClientTarget final {
public:
    static std::unique_ptr<DirectClientTarget> endpoint(std::string address, std::string_view port) {
        const auto number = direct_client_port(port);
        if (number == 0 || !valid_direct_address(address)) return nullptr;
        return std::unique_ptr<DirectClientTarget>(new DirectClientTarget(std::move(address), number));
    }

    DirectClientTarget(const DirectClientTarget&) = delete;
    DirectClientTarget& operator=(const DirectClientTarget&) = delete;
    ~DirectClientTarget() { clear_key(); }

    const std::string address;
    const std::uint16_t port;

    bool set_key(std::wstring_view value) {
        clear_key();
        if (value.size() != kDirectClientKeyCharacters) return false;
        for (const wchar_t ch : value) {
            if (static_cast<unsigned int>(ch) > 0x7Fu) return false;
        }
        key_.resize(value.size());
        for (std::size_t i = 0; i < value.size(); ++i) key_[i] = static_cast<char>(value[i]);
        if (!valid_direct_key(key_)) {
            clear_key();
            return false;
        }
        return true;
    }

    const std::string& key() const noexcept { return key_; }
    void clear_key() noexcept {
        if (!key_.empty()) SecureZeroMemory(key_.data(), key_.size());
        key_.clear();
    }

private:
    DirectClientTarget(std::string host, std::uint16_t number)
        : address(std::move(host)), port(number) {}
    std::string key_;
};

}  // namespace remoe
