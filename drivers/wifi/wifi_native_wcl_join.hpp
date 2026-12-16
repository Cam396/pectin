#pragma once

#include "cyw43455_scan.hpp"

namespace pectin::wifi {
class ControlLink;
struct StationBss;
}

namespace pectin::wifi::native {

inline constexpr uint32_t kWclAssociate = 442;
inline constexpr size_t kWclAssociateBytes = 0x6fc;

enum class PersonalAuthentication { Open, Wpa2Psk, Wpa3Sae };
enum class JoinRequestResult { Valid, Invalid, UnsupportedAuthentication };

struct WclJoinCandidate {
    uint8_t bssid[6];
    uint16_t chanspec;
};

struct WclJoinRequest {
    PersonalAuthentication authentication;
    ByteView ssid;
    unsigned candidate_count;
    // The SSID, candidate records and association IEs borrow the request buffer.
    ByteView candidates;
    ByteView association_ies;

    bool candidate_at(unsigned index, WclJoinCandidate &out) const noexcept;
    uint32_t candidate_rank(const ScanBss &bss) const noexcept;
};

JoinRequestResult read_wcl_join_request(ByteView wire, WclJoinRequest &out) noexcept;
// Runs on the radio worker. Success means the firmware accepted the join
// command. Association and authorization arrive separately.
bool begin_wcl_personal_join(ControlLink &radio, ByteView wire, StationBss &selected) noexcept;
bool begin_wcl_native_join(ControlLink &radio, ByteView wire, const uint8_t *pmk, unsigned pmk_len,
                           bool pmk_passphrase, StationBss &selected,
                           uint8_t *beacon_out = nullptr, size_t *beacon_len = nullptr) noexcept;

} // namespace pectin::wifi::native
