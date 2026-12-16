#pragma once
#include "queue.hpp"

namespace pectin::nvme::protocol {

// NVMe over PCIe, BAR0. One polled queue pair for each role. CC uses
// the default 4 KiB page size and the command/completion sizes in queue.hpp.
enum Register : uint32_t {
    cap_low = 0, cap_high = 4, version = 8, mask = 0xc, config = 0x14,
    status = 0x1c, queue_sizes = 0x24, submissions = 0x28, completions = 0x30
};
constexpr unsigned admin_depth = 32, io_depth = 64;
constexpr unsigned entry_sizes = (6 << 16) | (4 << 20);
static_assert(sizeof(Command) == (1 << 6) && sizeof(Completion) == (1 << 4));

struct Timing {
    uint32_t stride, timeout_ms;
    static constexpr Timing decode(uint32_t low, uint32_t high) {
        const auto ticks = low >> 24;
        return {4u << (high & 15), ticks ? ticks * 500 : 5000};
    }
};

constexpr bool fatal(uint32_t value) { return value & 2; }
constexpr bool settled(uint32_t value, bool enabled) {
    // A fatal controller may still be disabled during recovery.
    return enabled ? (value & 3) == 1 : !(value & 1);
}

struct QueueAddresses {
    uint64_t submission, completion;
};

// Prepare resets a queue and returns its bus addresses. The I/O pair
// must remain untouched until the controller accepts Set Features.
template<class IO, class Wait, class Prepare, class Publish, class Submit>
bool start(IO &io, Wait wait, Prepare prepare, Publish publish, Submit submit) {
    io.wr32(mask, ~0u);
    io.wr32(config, 0);
    if (!wait(false)) return false;

    const auto admin = prepare(0);
    const auto base = [&](unsigned offset, uint64_t bytes) {
        io.wr32(offset, uint32_t(bytes));
        io.wr32(offset + 4, uint32_t(bytes >> 32));
    };
    io.wr32(queue_sizes, (admin_depth - 1) * 0x10001u);
    base(submissions, admin.submission);
    base(completions, admin.completion);
    publish();
    io.wr32(config, entry_sizes | 1);
    if (!wait(true) || !submit(request_pair())) return false;

    const auto data = prepare(1);
    return submit(create(Queue::completion, io_depth, data.completion)) &&
           submit(create(Queue::submission, io_depth, data.submission));
}

} // namespace pectin::nvme::protocol
