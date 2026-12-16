#pragma once
#include "../partition_map.hpp"

namespace pectin::sdhci::card {

constexpr unsigned sector = 512, prefixBlocks = 34, backupBlocks = 33;
constexpr unsigned programmedBytes = 64 * 1024, dmaBytes = 512 * 1024;
static_assert((prefixBlocks + backupBlocks) * sector <= programmedBytes);

struct Capacity {
    unsigned bytes;
    unsigned blocks() const noexcept { return bytes / sector; }
};

inline uint32_t checksum(const uint8_t *data, unsigned bytes) noexcept {
    // Reflected CRC-32, one nibble per lookup.
    constexpr uint32_t step[] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac,
        0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c,
        0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c
    };
    uint32_t value = ~0u;
    while (bytes--) {
        value ^= *data++;
        value = (value >> 4) ^ step[value & 15];
        value = (value >> 4) ^ step[value & 15];
    }
    return ~value;
}

template<class T>
inline void put(uint8_t *p, T value) noexcept { __builtin_memcpy(p, &value, sizeof value); }

// Only restore missing headers for the 16 KiB entry layout that fits the
// existing read window. Never synthesize partition entries. The caller
// supplies the first 34 sectors and separate scratch for the last 33.
template<class ReadBackup>
bool reconstruct(uint8_t *front, uint64_t blocks, ReadBackup readBackup) noexcept {
    using namespace storage::gpt;
    if (blocks <= prefixBlocks + backupBlocks) return false;
    for (unsigned i = 0; i < 2 * sector; ++i)
        if (front[i]) return false;
    auto *tail = front + prefixBlocks * sector;
    const auto start = blocks - backupBlocks;
    if (!readBackup(start, backupBlocks, tail)) return false;
    constexpr unsigned entryBytes = (backupBlocks - 1) * sector;
    auto *header = tail + entryBytes;
    const auto table = Table::parse(header);
    const auto size = read<uint32_t>(header + 12);
    if (table.start != start || size < 92 || size > sector ||
        (table.width & (table.width - 1)) || uint64_t(table.width) * table.count != entryBytes ||
        read<uint64_t>(header + 24) != blocks - 1 || read<uint64_t>(header + 32) != 1) return false;
    const auto first = read<uint64_t>(header + 40), last = read<uint64_t>(header + 48);
    if (first < prefixBlocks || first > last || last >= start) return false;
    const auto expected = read<uint32_t>(header + 16);
    put(header + 16, 0u);
    if (checksum(header, size) != expected || checksum(tail, entryBytes) != read<uint32_t>(header + 88))
        return false;
    for (unsigned i = 0; i < entryBytes; ++i)
        if (front[2 * sector + i] != tail[i]) return false;

    // The first two sectors were entirely zero. Populate the protective
    // partition and move the verified backup header into the primary role.
    uint8_t *record = front + 446;
    record[2] = 2;  // start at cylinder 0, head 0, sector 2
    record[4] = 0xee;
    record[5] = record[6] = record[7] = 0xff;
    put(record + 8, 1u);
    put(record + 12, blocks - 1 > UINT32_MAX ? UINT32_MAX : uint32_t(blocks - 1));
    put(front + 510, uint16_t{0xaa55});
    put(header + 24, uint64_t{1});
    put(header + 32, blocks - 1);
    put(header + 72, uint64_t{2});
    put(header + 16, checksum(header, size));
    for (unsigned i = 0; i < sector; ++i) front[sector + i] = header[i];
    return true;
}

enum class Repair { None, Refused, Failed, Written };

template<class Transfer, class Match>
storage::gpt::Partitions inspect(uint8_t *front, Capacity capacity, uint64_t blocks, bool requested,
                                 Repair &outcome, Transfer transfer, Match root) noexcept {
    outcome = requested ? Repair::Refused : Repair::None;
    const auto snapshot = [&] { return transfer(0, prefixBlocks, true, front); };
    if (!front || blocks < prefixBlocks || capacity.blocks() < prefixBlocks || !snapshot()) return {};
    if (requested && capacity.blocks() >= prefixBlocks + backupBlocks &&
        reconstruct(front, blocks, [&](uint64_t lba, unsigned count, uint8_t *scratch) {
            return transfer(lba, count, true, scratch);
        })) {
        outcome = transfer(0, 2, false, front) ? Repair::Written : Repair::Failed;
        // Classify only bytes read back from the medium, including after a failed write.
        if (!snapshot()) return {};
    }
    return storage::gpt::prefix(front, prefixBlocks, root);
}

} // namespace pectin::sdhci::card
