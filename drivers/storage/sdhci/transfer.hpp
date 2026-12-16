#pragma once

#include <stdint.h>

namespace pectin::sdhci {

// SDHCI 3.0, 64-bit ADMA2 with 96-bit descriptors. Each transfer consumes
// a prefix of the pre-mapped bounce buffer. 65536 bytes encode as length 0.
struct Descriptor {
    uint32_t control, low, high;
};
static_assert(sizeof(Descriptor) == 12 && alignof(Descriptor) == 4);

struct Segment {
    uint64_t address;
    uint32_t bytes;
};

inline unsigned describe(Descriptor *table, unsigned capacity, const Segment *segments,
                         unsigned count, uint32_t bytes) noexcept {
    constexpr uint32_t valid_transfer = 0x21, end = 2, limit = 65536;
    unsigned emitted = 0;
    for (unsigned i = 0; i < count && bytes; i++) {
        const auto &s = segments[i];
        const uint32_t take = s.bytes < bytes ? s.bytes : bytes;
        for (uint32_t offset = 0; offset < take;) {
            if (emitted == capacity) return 0;
            const uint32_t length = take - offset > limit ? limit : take - offset;
            const uint64_t address = s.address + offset;
            bytes -= length;
            const auto flags = valid_transfer | (bytes ? 0u : end);
            table[emitted++] = {(length << 16) | flags, uint32_t(address), uint32_t(address >> 32)};
            offset += length;
        }
    }
    return bytes ? 0 : emitted;
}

enum class Transport { pio, adma, adma_counted };

struct Transfer {
    uint32_t size_count, argument, auto_count, command;
};

constexpr Transfer transfer(uint64_t lba, uint32_t blocks, bool read, bool high_capacity,
                            Transport path) noexcept {
    constexpr uint32_t dma = 1, use_count = 2, stop = 4, set_count = 8, input = 16, multi = 32;
    const bool multiple = blocks > 1;
    const bool counted = multiple && path == Transport::adma_counted;
    const uint32_t mode = (read ? input : 0) | (path == Transport::pio ? 0 : dma) |
                          (multiple ? multi | use_count | (counted ? set_count : stop) : 0);
    // CMD17/18 for reads, CMD24/25 for writes, 48-bit R1 with data, CRC and index.
    const uint32_t cmd = (read ? 17u : 24u) + multiple;
    return {(blocks << 16) | 0x7200, uint32_t(high_capacity ? lba : lba * 512),
            counted ? blocks : 0, (cmd << 24) | (0x3au << 16) | mode};
}

// In SDHCI long responses the CRC and end bit are absent. Use the card
// specification's bit positions, including fields that span response words.
struct CardData {
    const uint32_t *words;

    template<unsigned top, unsigned bottom>
    constexpr uint32_t bits() const noexcept {
        static_assert(top < 128 && bottom >= 8 && top >= bottom && top - bottom < 32);
        constexpr auto first = (bottom - 8) / 32;
        constexpr auto shift = (bottom - 8) % 32;
        uint64_t pair = words[first];
        if constexpr ((top - 8) / 32 != first) pair |= uint64_t(words[first + 1]) << 32;
        return uint32_t((pair >> shift) & ((1ULL << (top - bottom + 1)) - 1));
    }

    constexpr uint32_t version() const noexcept { return bits<127, 126>(); }

    constexpr uint64_t capacity() const noexcept {
        if (version() == 1) return (bits<69, 48>() + 1ULL) << 19;
        // The current reader uses the original capacity formula for all
        // other CSD structure values. No SDUC support is implied.
        return (bits<73, 62>() + 1ULL) << (bits<49, 47>() + 2 + bits<83, 80>());
    }
};

// The caller gates the SD clock before programming a nonzero frequency.
constexpr uint32_t internal_clock(uint32_t source, uint32_t target) noexcept {
    if (!target) return 0;
    uint32_t divisor = source > target ? 1 + (source - 1) / target / 2 : 0;
    if (divisor > 1023) divisor = 1023;
    return 1 | ((divisor & 255) << 8) | ((divisor >> 8) << 6);
}

} // namespace pectin::sdhci
