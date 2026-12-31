#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace remoe {

struct ClientIdentity {
    std::string server_origin;
    std::string refresh_token;
};

std::optional<ClientIdentity> load_client_identity();
void save_client_identity(const ClientIdentity& identity);
void delete_client_identity() noexcept;

#if REMOE_ENABLE_PAIRED_DIRECT
// Last direct endpoint and PSK, encrypted with user-scoped Windows DPAPI.
struct DirectClientProfile {
    std::string host;
    std::uint16_t port = 5000;
    std::string key;
};
std::optional<DirectClientProfile> load_direct_client_profile();
void save_direct_client_profile(const DirectClientProfile& profile);
void delete_direct_client_profile();
#endif

}  // namespace remoe
