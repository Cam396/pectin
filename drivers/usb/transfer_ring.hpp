#pragma once
#include <stdint.h>

namespace pectin::xhci {

// xHCI 1.1 §§4.9–4.11 and 6.4. The RP1 uses one segment per ring.
// Event rings use every slot. Other rings need a Link before the end.
constexpr uint32_t ring_size = 64;
constexpr uint32_t transfer_boundary = 1u << 16;
struct alignas(16) Trb {
    volatile uint32_t p0, p1, status, ctrl;
};
static_assert(sizeof(Trb) == 16);

namespace ring {
constexpr uint32_t toggle = 1u << 1;
constexpr uint32_t report_short = 1u << 2;
constexpr uint32_t chain = 1u << 4;
constexpr uint32_t notify = 1u << 5;
constexpr uint32_t immediate = 1u << 6;
constexpr uint32_t input = 1u << 16;
constexpr uint32_t normal = 1u << 10;
constexpr uint32_t setup = 2u << 10;
constexpr uint32_t data = 3u << 10;
constexpr uint32_t status = 4u << 10;
constexpr uint32_t link = 6u << 10;

struct Descriptor {
    uint32_t low, high, length, flags;
    static constexpr Descriptor address(uint64_t value, uint32_t length, uint32_t flags) {
        return {uint32_t(value), uint32_t(value >> 32), length, flags};
    }
};

struct Control {
    uint8_t request_type, request;
    uint16_t value, index, length;

    constexpr bool incoming() const { return (request_type & 128) != 0; }

    constexpr Descriptor begin() const {
        const unsigned mode = length == 0 ? 0 : incoming() ? 3 : 2;
        return {request_type | uint32_t(request) << 8 | uint32_t(value) << 16,
                index | uint32_t(length) << 16, 8, setup | immediate | (mode << 16)};
    }
    constexpr Descriptor payload(uint64_t buffer) const {
        return Descriptor::address(buffer, length, data | (incoming() ? input | report_short : 0));
    }
    constexpr Descriptor finish() const {
        return {0, 0, 0, status | notify | (length && incoming() ? 0 : input)};
    }
};

// The caller owns the cursor and the lock. Publish ownership only after
// the controller can see all three payload dwords.
template<class Order>
struct Writer {
    Trb *slots;
    uint64_t base;
    uint32_t &next;
    uint8_t &cycle;
    Order order;

    void publish(Trb &slot, Descriptor d) {
        slot.p0 = d.low;
        slot.p1 = d.high;
        slot.status = d.length;
        order.store();
        slot.ctrl = (d.flags & ~1u) | cycle;
    }

    void reserve(uint32_t count) {
        if (count < ring_size - next) return;
        // An early Link skips the tail. Mark all skipped entries with this
        // lap's cycle before handing off the Link. Otherwise a longer next
        // lap can replay stale SuperSpeed transfers from two laps ago.
        for (auto i = next + 1; i < ring_size; ++i) {
            Trb &stale = slots[i];
            stale.p0 = 0;
            stale.p1 = 0;
            stale.status = 0;
            stale.ctrl = cycle;
        }
        publish(slots[next], Descriptor::address(base, 0, link | toggle));
        cycle ^= 1;
        next = 0;
    }

    uint64_t append(Descriptor d) {
        reserve(1);
        const auto i = next++;
        publish(slots[i], d);
        order.store();
        return base + i * sizeof(Trb);
    }
};

template<class Order>
bool consume(const Trb *slots, uint32_t &next, uint8_t &cycle, Trb &event, Order order) {
    order.load();
    const auto &slot = slots[next];
    const uint32_t flags = slot.ctrl;
    if ((flags & 1) != cycle) return false;
    order.load();
    event.p0 = slot.p0;
    event.p1 = slot.p1;
    event.status = slot.status;
    event.ctrl = flags;
    if (++next == ring_size) {
        next = 0;
        cycle ^= 1;
    }
    return true;
}

// The endpoint buffer is bounded to eight normal TRBs. Determine its
// extent arithmetically before touching the ring, even for an unaligned
// DMA base. Zero-length transfers still produce one completion.
struct Bulk {
    static constexpr uint32_t capacity = 8;
    uint64_t addresses[capacity]{};
    uint32_t ends[capacity]{};
    uint32_t count = 0;

    template<class Order>
    bool submit(Writer<Order> &queue, uint64_t buffer, uint32_t bytes, uint32_t packet) {
        constexpr uint32_t mask = transfer_boundary - 1;
        const uint32_t offset = uint32_t(buffer) & mask;
        count = 0;
        if (!packet || bytes > capacity * transfer_boundary - offset) return false;
        count = bytes ? (offset + bytes - 1) / transfer_boundary + 1 : 1;
        queue.reserve(count);
        uint32_t consumed = 0;
        for (unsigned i = 0; i < count; ++i) {
            const bool final = i + 1 == count;
            ends[i] = final ? bytes : (i + 1) * transfer_boundary - offset;
            const auto left = bytes - ends[i];
            const uint32_t packets = left ? (left - 1) / packet + 1 : 0;
            const uint32_t length = ends[i] - consumed;
            const uint32_t size = (packets < 31 ? packets : 31) << 17;
            const uint32_t flags = normal | report_short | (final ? notify : chain);
            addresses[i] = queue.append(Descriptor::address(buffer + consumed, length | size, flags));
            consumed = ends[i];
        }
        return true;
    }

    uint32_t completed(uint32_t index, uint32_t residue) const {
        if (index >= count) return 0;
        const auto start = index ? ends[index - 1] : 0;
        return residue <= ends[index] - start ? ends[index] - residue : start;
    }
};

} // namespace ring
} // namespace pectin::xhci
