#pragma once
#include "gem.hpp"
#include <stddef.h>

namespace pectin::eth::iface {

// Darwin 'i' group from sys/sockio.h. Only decode complete supported requests.
// Other commands belong to ether_ioctl.
enum class Operation { Delegate, Flags, Mtu, Address, Acknowledge, Media };

struct Request {
    Operation operation;
    unsigned pointerOffset = 0, pointerWidth = 0;
};

constexpr Request decode(unsigned long command) noexcept {
    const unsigned long bytes = (command >> 16) & 0x1fff;
    const unsigned long key = command & ~(0x1ffful << 16);
    if (key == 0xc0006938ul || key == 0xc0006948ul) {
        // XNU translates extended queries into ordinary ones before ifnet.
        // Also accept the extended encodings handled by earlier clients.
        if (bytes == 40 && key == 0xc0006938ul) return {Operation::Media, 36, 4};
        if (bytes == 44 || bytes == 48) return {Operation::Media, unsigned(bytes - 8), 8};
    }
    if (bytes == 32) {
        switch (key) {
        case 0x80006910ul: return {Operation::Flags};
        case 0x80006934ul: return {Operation::Mtu};
        case 0x8000693cul: return {Operation::Address};
        case 0x80006931ul: case 0x80006932ul: // multicast filtered above the GEM
        case 0xc0006937ul: return {Operation::Acknowledge}; // PHY remains in autonegotiation
        }
    }
    return {Operation::Delegate};
}

struct FlagChange {
    bool filter, engine, promiscuous, running;
};

constexpr FlagChange changes(bool running, bool promiscuous, uint16_t flags) noexcept {
    const bool up = flags & 1, all = flags & 0x100;
    return {all != promiscuous, up != running, all, up};
}

constexpr size_t nameBytes = 16;
constexpr size_t addressOffset = nameBytes + 2;  // sockaddr length and family
inline unsigned mtu(const void *payload) noexcept {
    if (!payload) return 0;
    uint32_t value = 0;
    __builtin_memcpy(&value, static_cast<const uint8_t *>(payload) + nameBytes, sizeof value);
    return value >= 68 && value <= 1500 ? value : 0;
}

constexpr int automatic = 0x20, disconnected = 0x22;
constexpr int full = 1 << 20, half = 1 << 21, flow = 1 << 22;
constexpr int copper(unsigned mbps) noexcept {
    return 0x20 | (mbps == 1000 ? 16 : mbps == 100 ? 6 : 3);
}
inline constexpr int capabilities[] = {
    automatic, disconnected, copper(1000) | full | flow, copper(100) | full | flow, copper(10) | full
};
constexpr int available = sizeof capabilities / sizeof *capabilities;

struct Media {
    int selected, mask, status, active, count;
};
static_assert(sizeof(Media) == 20);

template<class Copy>
int report(Request request, void *payload, bool up, gem::Mode link, Copy copy) noexcept {
    if (!payload || request.operation != Operation::Media) return 22;
    auto *bytes = static_cast<uint8_t *>(payload);
    int capacity;
    __builtin_memcpy(&capacity, bytes + nameBytes + offsetof(Media, count), sizeof capacity);
    if (capacity < 0) return 22;
    const int negotiated = copper(link.mbps) | (link.full ? full | flow : half);
    const Media media{automatic, 0, up ? 3 : 1, up ? negotiated : disconnected, available};
    __builtin_memcpy(bytes + nameBytes, &media, sizeof media);
    if (!capacity) return 0;

    // The packed public record may place a 64-bit list address at offset 36.
    uint64_t list = 0;
    if (request.pointerWidth == 4) __builtin_memcpy(&list, bytes + request.pointerOffset, 4);
    else __builtin_memcpy(&list, bytes + request.pointerOffset, 8);
    if (list) {
        const int n = capacity < available ? capacity : available;
        const int error = copy(capabilities, list, n * sizeof(int));
        if (error) return error;
    }
    return capacity < available ? 7 : 0; // E2BIG, with the required count already reported
}

} // namespace pectin::eth::iface
