#pragma once

#include "pages.hpp"
#include "queue.hpp"

// Host Memory Buffer (NVMe 1.4, Set Features 0Dh).
//
// DRAM-less controllers keep part of their mapping tables in host memory.
// Identify Controller reports how much they want (HMPRE), the least they
// can use (HMMIN), the smallest descriptor they accept (HMMINDS) and the
// most descriptors they accept (HMMAXD). All sizes are in 4 KiB units, the
// memory page size this driver programs into CC.MPS.
namespace pectin::nvme::protocol {

struct HostMemoryEntry {
    uint64_t address; // BADD: page aligned bus address
    uint32_t pages;   // BSIZE: contiguous memory pages
    uint32_t reserved;
};
static_assert(sizeof(HostMemoryEntry) == 16);

// One controller page holds the whole descriptor list.
constexpr uint32_t host_memory_entries = page_size / sizeof(HostMemoryEntry);

constexpr uint32_t host_memory_enable = 1; // EHM
constexpr uint32_t host_memory_return = 2; // MR: same buffer and contents as before

constexpr Command host_memory(uint32_t flags, uint32_t pages, uint64_t list, uint32_t entries) noexcept {
    Command c{{0x09}};
    c.word[10] = 0x0d;
    c.word[11] = flags;
    c.word[12] = pages;
    c.word[13] = uint32_t(list);
    c.word[14] = uint32_t(list >> 32);
    c.word[15] = entries;
    return c;
}

// Linux caps the buffer at 128 MiB by default (nvme.max_host_mem_size_mb).
// Controllers accept less than HMPRE as long as HMMIN is met.
constexpr uint64_t host_memory_default_cap = uint64_t{128} << 20;
// Chunks up to 4 MiB, as Linux allocates on arm64 with 4 KiB pages.
constexpr uint64_t host_memory_chunk = uint64_t{4} << 20;

struct HostMemoryPlan {
    uint64_t target;   // bytes to offer, 0 = do not enable
    uint64_t minimum;  // smallest total the controller accepts
    uint64_t largest;  // first chunk size to try
    uint64_t smallest; // last chunk size to try
    uint32_t entries;  // descriptor limit
};

constexpr uint64_t round_down_pages(uint64_t bytes) noexcept {
    return bytes & ~uint64_t(page_size - 1);
}

constexpr HostMemoryPlan plan_host_memory(uint32_t preferred_pages, uint32_t minimum_pages,
                                          uint32_t descriptor_pages, uint16_t descriptors,
                                          uint64_t cap) noexcept {
    HostMemoryPlan plan{};
    const uint64_t preferred = uint64_t(preferred_pages) * page_size;
    plan.minimum = uint64_t(minimum_pages) * page_size;
    plan.target = round_down_pages(preferred < cap ? preferred : cap);
    if (!plan.target || plan.minimum > plan.target) return {};
    plan.entries = descriptors && descriptors < host_memory_entries ? descriptors : host_memory_entries;
    // HMMINDS bounds every descriptor. Like Linux, never go below two pages.
    const uint64_t floor = uint64_t(descriptor_pages > 2 ? descriptor_pages : 2) * page_size;
    if (floor > plan.target) return {};
    uint64_t largest = host_memory_chunk;
    while (largest / 2 >= plan.target && largest / 2 >= floor) largest /= 2;
    plan.largest = largest > floor ? largest : floor;
    plan.smallest = floor;
    return plan;
}

// A partial allocation is usable when it meets HMMIN.
constexpr bool host_memory_usable(uint64_t bytes, const HostMemoryPlan &plan) noexcept {
    return bytes && bytes >= plan.minimum;
}

} // namespace pectin::nvme::protocol
