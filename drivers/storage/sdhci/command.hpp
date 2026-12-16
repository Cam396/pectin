#pragma once
#include <stdint.h>

namespace pectin::sdhci::command {

// BCM2712 combines Transfer Mode and Command in a single 32-bit write.
enum Register : uint32_t {
    block = 0x04, argument = 0x08, issue = 0x0c, response = 0x10,
    data = 0x20, present = 0x24, interrupt = 0x30
};
enum Event : uint32_t { complete = 1, finished = 2, readable = 32, error = 0x8000 };
constexpr uint64_t timeout = 100000, busy_timeout = 500000, block_timeout = 1000000;

struct Request {
    unsigned index;
    uint32_t parameter, flags;
    unsigned bytes = 0;

    constexpr bool busy() const { return (flags & 3) == 3; }
    // CMD12 must be allowed to stop an ongoing transfer.
    constexpr unsigned inhibit() const { return bytes || (busy() && index != 12) ? 3 : 1; }

    template<class IO>
    void start(IO &io) const {
        io.wr32(interrupt, ~0u);
        if (bytes) io.wr32(block, 0x17000u | (bytes & 0xfff));
        io.wr32(argument, parameter);
        const uint32_t code = ((index & 63) << 24) | ((flags & 255) << 16);
        io.wr32(issue, code | (bytes ? 0x10u : 0));
    }
};

// The same request encoding is also used for CMD19 tuning, where the
// controller consumes the data itself and the caller polls only BRR.
constexpr Request read(unsigned index, uint32_t parameter, unsigned bytes) {
    return {index, parameter, 0x3a, bytes};
}

template<class IO, class Host>
bool execute(IO &io, Host &host, Request request, uint32_t *reply, uint8_t *payload) {
    if (!host.available(request.inhibit())) {
        if (!request.bytes) host.inhibited(request.index);
        return false;
    }
    request.start(io);
    const auto await = [&](Event event, uint64_t budget, unsigned spins) {
        const auto status = host.poll(event, budget, spins);
        if ((status & (error | event)) == event) {
            io.wr32(interrupt, event);
            return true;
        }
        if (status) io.wr32(interrupt, status);
        if (request.busy() && !(status & error) && event == finished) host.busy_expired(request.index);
        host.recover();
        return false;
    };

    if (!await(complete, request.index ? timeout : 10000, request.bytes ? 0 : 256)) return false;
    if (request.bytes) {
        if (!await(readable, block_timeout, 0)) return false;
        host.receive(payload, request.bytes);
        return await(finished, timeout, 0);
    }
    if (request.busy()) {
        if (!await(finished, busy_timeout, 0)) return false;
        (void)host.available(2);
    }
    if (reply)
        for (unsigned i = 0; i < 4; ++i) reply[i] = io.rd32(response + i * 4);
    return true;
}

} // namespace pectin::sdhci::command
