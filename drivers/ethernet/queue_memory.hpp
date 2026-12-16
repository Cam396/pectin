#pragma once
#include "gem.hpp"

namespace pectin::eth::gem {

// RP1 GEM DMA address registers. Queue zero has independent high halves.
// Unused priority queues point at the two parked descriptors.
constexpr uint32_t rx_base = 0x18, tx_base = 0x1c;
constexpr uint32_t rx_upper = 0x4d4, tx_upper = 0x4c8;
constexpr uint32_t secondary_rx = 0x480, secondary_tx = 0x440, secondary_disable = 0x620;

template<class Device>
void program_queues(Device &port, uint64_t rx, uint64_t tx, uint64_t parked, uint32_t enabled) {
    auto base = [&](uint32_t low, uint32_t high, uint64_t address) {
        port.wr32(low, uint32_t(address));
        port.wr32(high, uint32_t(address >> 32));
    };
    base(rx_base, rx_upper, rx);
    base(tx_base, tx_upper, tx);
    for (unsigned i = 0; i != 7; ++i) {
        if (!(enabled & (2u << i))) continue;
        port.wr32(secondary_rx + i * 4, uint32_t(parked));
        port.wr32(secondary_tx + i * 4, uint32_t(parked + sizeof(Descriptor)));
        port.wr32(secondary_disable + i * 4, ~0u);
    }
}

enum PageIndex : unsigned { receive, transmit, parked, linear, page_count };

// Allocate all pages before preparing their mappings. Rings are uncached.
// The shared transmit copy is CPU-written and flushed for each packet.
template<class Memory, class DescriptorType>
bool allocate_pages(Memory &memory, DescriptorType *owners, void **mapped, uint64_t *addresses) {
    bool allocated = true;
    for (unsigned i = 0; i != page_count; ++i) {
        owners[i] = memory.allocate();
        if (!owners[i]) allocated = false;
    }
    if (!allocated) return false;

    bool ready = true;
    for (unsigned i = 0; i != page_count; ++i) {
        mapped[i] = memory.prepare(owners[i], addresses[i], i != linear);
        if (!mapped[i]) ready = false;
    }
    return ready;
}

} // namespace pectin::eth::gem
