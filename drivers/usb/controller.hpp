#pragma once
#include "transfer_ring.hpp"

namespace pectin::xhci::host {

// USB xHCI 1.1 chapter 5. Offsets in the operational and runtime blocks
// are relative to the bases reported by this controller.
constexpr uint32_t port(uint32_t index) { return 0x400 + 16 * index; }
constexpr uint32_t interrupter = 0x20;
constexpr uint32_t dequeue = 0x18;
constexpr uint32_t scratch_count(uint32_t hcs2) {
    return ((hcs2 >> 16) & 0x3e0) | (hcs2 >> 27);
}

struct Capabilities {
    uint32_t first, version, synopsys, operational, doorbell, runtime;
    uint32_t slots, ports, stride, scratch;
    bool valid() const {
        return operational >= 0x20 && operational <= 0x80 && version && version != 0xffff;
    }
};

template<class IO>
Capabilities probe(IO &io, uint32_t slot_budget) {
    Capabilities caps{};
    caps.first = io.rd32(0);
    caps.operational = caps.first & 255;
    caps.version = caps.first >> 16;
    if (!caps.valid()) return caps;

    // DWC3 global block. Silicon IDs for USB 3.0 and 3.1 share the
    // host direction, burst enables and RP1 AXI pipeline limit.
    caps.synopsys = io.rd32(0xc120);
    const auto family = caps.synopsys >> 16;
    if (family == 0x5533 || family == 0x3331) {
        const auto set = [&](uint32_t reg, uint32_t mask, uint32_t bits) {
            io.wr32(reg, (io.rd32(reg) & ~mask) | bits);
        };
        set(0xc110, 3 << 12, 1 << 12);
        set(0xc100, 255, 0x0e);
        set(0xc104, 15 << 8, 8 << 8);
    }

    const uint32_t resources = io.rd32(4);
    caps.ports = resources >> 24;
    caps.slots = resources & 255;
    if (caps.slots > slot_budget) caps.slots = slot_budget;
    caps.scratch = scratch_count(io.rd32(8));
    caps.stride = (io.rd32(0x10) & 4) ? 64 : 32;
    caps.doorbell = io.rd32(0x14) & ~3u;
    caps.runtime = io.rd32(0x18) & ~31u;
    return caps;
}

template<class IO>
void write_pair(IO &io, uint32_t offset, uint64_t address) {
    io.wr32(offset, uint32_t(address));
    io.wr32(offset + 4, uint32_t(address >> 32));
}

struct Rings {
    uint64_t contexts, commands, events, table;
};

struct alignas(16) Segment {
    volatile uint32_t low, high, count, reserved;
    void describe(uint64_t events) volatile {
        low = uint32_t(events);
        high = uint32_t(events >> 32);
        count = ring_size;
        reserved = 0;
    }
};
static_assert(sizeof(Segment) == 16);

template<class IO, class Delay>
struct Controller {
    IO &io;
    const Capabilities &caps;
    Delay delay;

    static constexpr uint32_t run = 1, reset = 2, interrupts = 4;
    static constexpr uint32_t halted = 1, not_ready = 1 << 11;
    bool stopped() const { return io.rd32(caps.operational + 4) & halted; }

    // These are settling intervals. The final USBSTS.HCH read, after
    // powering the ports, determines whether the controller came online.
    void restart() const {
        const auto cmd = caps.operational;
        io.wr32(cmd, io.rd32(cmd) & ~run);
        wait(200, 100, [&] { return stopped(); });
        io.wr32(cmd, reset);
        wait(500, 1000, [&] {
            return !(io.rd32(cmd) & reset) && !(io.rd32(cmd + 4) & not_ready);
        });
    }

    template<class Order>
    void bind(Rings rings, volatile Segment &segment, Order order) const {
        const auto op = caps.operational, irq = caps.runtime + interrupter;
        io.wr32(op + 0x38, caps.slots);
        write_pair(io, op + 0x30, rings.contexts);
        write_pair(io, op + 0x18, rings.commands | 1); // initial ring cycle
        segment.describe(rings.events);
        order.store();
        io.wr32(irq + 8, 1); // single event ring segment
        write_pair(io, irq + dequeue, rings.events);
        write_pair(io, irq + 0x10, rings.table);
        io.wr32(irq + 4, 500); // moderation in 250 ns units
        io.wr32(irq, 2);
    }

    uint32_t start(uint32_t port_budget) const {
        io.wr32(caps.operational, run | interrupts);
        wait(100, 100, [&] { return !stopped(); });
        constexpr uint32_t power = 1 << 9;
        uint32_t connected = 0;
        for (uint32_t i = 0; i < caps.ports && i < port_budget; ++i) {
            const auto offset = caps.operational + port(i);
            const uint32_t status = io.rd32(offset);
            if (!(status & power)) io.wr32(offset, (status & 0x0e01c3e0) | power);
            connected |= (status & 1) << i;
        }
        return connected;
    }

private:
    template<class Ready>
    void wait(unsigned attempts, unsigned interval, Ready ready) const {
        for (unsigned i = 0; i < attempts; ++i) {
            if (ready()) return;
            delay(interval);
        }
    }
};

} // namespace pectin::xhci::host
