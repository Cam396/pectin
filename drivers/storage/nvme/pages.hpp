#pragma once

#include <stdint.h>

namespace pectin::nvme::protocol {

constexpr uint32_t page_size = 4096;
constexpr uint32_t list_capacity = page_size / sizeof(uint64_t);
constexpr uint32_t max_bytes = page_size * list_capacity;

// Only the configured 4 KiB controller page can address our queue and PRP layout.
// CAP.MPSMIN is bits 51:48 of CAP, read via the high register.
constexpr bool supports_pages(uint32_t cap_high) noexcept {
    return ((cap_high >> 16) & 15u) == 0;
}

// MDTS zero leaves the host in charge. For nonzero values, double only
// while another controller page can be represented in the single PRP list.
constexpr uint32_t transfer_limit(uint8_t mdts) noexcept {
    if (!mdts) return max_bytes;
    uint32_t size = page_size;
    while (mdts-- && size < max_bytes) size *= 2;
    return size;
}

// A physical segment may cover several controller pages. Only PRP1 can
// include a byte offset. A short final page ends the whole transfer.
struct Pages {
    volatile uint64_t *list;
    uint64_t first = 0;
    uint32_t count = 0;

    bool append(uint64_t address, uint64_t length, bool last) noexcept {
        constexpr uint64_t mask = page_size - 1;
        if (!length || (count && (address & mask))) return false;
        if (!last && ((address + length) & mask)) return false;
        while (length) {
            if (count > list_capacity) return false;
            if (count == 0) first = address;
            else list[count - 1] = address;
            ++count;
            const auto room = page_size - (address & mask);
            if (length <= room) break;
            address += room;
            length -= room;
        }
        return true;
    }

    bool uses_list() const noexcept { return count > 2; }

    uint64_t second(uint64_t list_address) const noexcept {
        if (uses_list()) return list_address;
        return count == 2 ? list[0] : 0;
    }
};

} // namespace pectin::nvme::protocol
