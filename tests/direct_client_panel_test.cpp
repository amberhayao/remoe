#include "direct_client_panel.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>

namespace {
int failures = 0;

void check(bool condition, const char* description) {
    if (!condition) {
        std::cerr << "FAIL: " << description << "\n";
        ++failures;
    }
}
void test_key_file(const std::string& fixture) {
    wchar_t folder[MAX_PATH + 1]{};
    wchar_t filename[MAX_PATH + 1]{};
    const DWORD n = GetTempPathW(MAX_PATH + 1, folder);
    if (n == 0 || n > MAX_PATH || !GetTempFileNameW(folder, L"rmd", 0, filename)) {
        check(false, "create isolated test fixture");
        return;
    }
    struct Cleanup {
        const wchar_t* path;
        ~Cleanup() { DeleteFileW(path); }
    } cleanup{filename};
    const std::filesystem::path path(filename);
    const auto u8 = path.u8string();
    const std::string utf8_path(reinterpret_cast<const char*>(u8.data()), u8.size());
    const auto write_fixture = [&](std::string_view text) {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(text.data(), static_cast<std::streamsize>(text.size()));
        file.close();
        if (!file) throw std::runtime_error("write isolated test fixture");
    };
    for (const auto& invalid : {fixture + "g", fixture.substr(1), std::string(129, 'a')}) {
        write_fixture(invalid);
        bool rejected = false;
        try { (void)remoe::load_direct_key_file(utf8_path); }
        catch (const std::runtime_error&) { rejected = true; }
        check(rejected, "invalid key file rejected");
    }
    write_fixture(fixture + "\r\n");
    check(remoe::load_direct_key_file(utf8_path) == fixture, "author PSK file with CRLF accepted");
}
}  // namespace

int main() {
    using remoe::DirectClientTarget;
    using remoe::direct_client_port;
    static_assert(!std::is_copy_constructible_v<DirectClientTarget>);
    static_assert(!std::is_move_constructible_v<DirectClientTarget>);
    check(direct_client_port("1") == 1, "minimum valid port");
    check(direct_client_port("65535") == 65535, "maximum valid port");
    check(direct_client_port("00800") == 800, "strict decimal with leading zeroes");
    for (const std::string_view invalid : {"", "0", "65536", "999999999", "+443", "-1",
                                           " 443", "443 ", "443x", "0x50", "000001"}) {
        check(direct_client_port(invalid) == 0, "invalid decimal port rejected");
    }
    check(direct_client_port(std::string_view("443\0", 4)) == 0, "embedded NUL rejected");
    for (const char* address : {"192.0.2.10", "2001:db8::1", "pc.example.test"}) {
        const auto target = DirectClientTarget::endpoint(address, "443");
        check(target && target->address == address && target->port == 443, "valid endpoint preserved");
    }
    for (const char* address : {"", "https://pc.example.test", "pc.example.test:443", "[2001:db8::1]",
                                "pc.example.test/", " pc.example.test", "256.0.2.1"}) {
        check(!DirectClientTarget::endpoint(address, "443"), "invalid endpoint rejected");
    }
    check(!DirectClientTarget::endpoint("pc.example.test", ""), "blank port does not pick a default");
    auto target = DirectClientTarget::endpoint("pc.example.test", "443");
    if (!target) return 1;
    check(target->key().empty(), "no default credential");
    const std::wstring fixture = L"0123456789aBcDeF0123456789aBcDeF0123456789aBcDeF0123456789aBcDeF";
    check(target->set_key(fixture) && target->key().size() == 64, "64 mixed-case hex characters accepted");
    for (const std::size_t n : {0, 16, 63, 65}) {
        check(!target->set_key(std::wstring(n, L'A')) && target->key().empty(),
              "invalid length rejected and previous credential cleared");
    }
    for (const wchar_t ch : {L'g', L' ', L'\0', static_cast<wchar_t>(0xFF21)}) {
        auto invalid = fixture;
        invalid.back() = ch;
        check(!target->set_key(invalid) && target->key().empty(), "non-ASCII-hex character rejected");
    }
    check(target->set_key(fixture), "credential accepted before explicit cleanup");
    target->clear_key();
    check(target->key().empty(), "explicit cleanup leaves no reusable credential");
    try { test_key_file(std::string(fixture.begin(), fixture.end())); }
    catch (const std::exception& error) { check(false, error.what()); }
    if (failures == 0) std::cout << "direct client panel logic passed\n";
    return failures == 0 ? 0 : 1;
}
