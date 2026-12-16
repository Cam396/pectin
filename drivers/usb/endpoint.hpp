#pragma once
#include "transfer_ring.hpp"

namespace pectin::xhci {

// Non-stream endpoints. The output context supplies the current state,
// including when a transfer event has been lost. xHCI 1.2b §§4.6.7–4.6.9.
enum class EndpointState : uint8_t { Disabled, Running, Halted, Stopped, Error };

struct Endpoint {
    uint8_t slot, id;
    uint64_t base;
    uint32_t next;
    uint8_t cycle;

    struct Outcome {
        bool toggleReset;
        bool positioned;
    };

    template<class Read, class Issue>
    Outcome discard(Read read, Issue issue) const noexcept {
        if (!slot || !id || id > 31 || !base || (base & 15) || next >= ring_size || cycle > 1)
            return {};
        const auto command = [&](unsigned type, uint64_t address = 0) {
            const uint32_t control = (uint32_t(slot) << 24) | (uint32_t(id) << 16) | (type << 10);
            return issue(ring::Descriptor::address(address, 0, control));
        };

        constexpr unsigned stop = 15, reset = 14, dequeue = 16;
        auto state = read();
        if (state == EndpointState::Running) {
            // A transfer can halt between the snapshot and the Stop command.
            state = command(stop) ? EndpointState::Stopped : read();
        }
        const bool halted = state == EndpointState::Halted;
        if (halted) {
            if (!command(reset)) return {};
        } else if (state != EndpointState::Stopped && state != EndpointState::Error) {
            return {};
        }
        const uint64_t resume = base + next * sizeof(Trb);
        return {halted, command(dequeue, resume | cycle)};
    }
};

} // namespace pectin::xhci
