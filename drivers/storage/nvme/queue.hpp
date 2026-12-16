#pragma once

#include <stdint.h>

// NVMe over PCIe. The controller and BCM2712 use little-endian dwords.
// The driver configures a single I/O queue pair and uses namespace 1.
namespace pectin::nvme::protocol {

struct alignas(64) Command {
    uint32_t word[16];

    constexpr void pair(unsigned index, uint64_t value) noexcept {
        word[index] = uint32_t(value);
        word[index + 1] = uint32_t(value >> 32);
    }

    constexpr void tag(uint16_t id) noexcept {
        word[0] = (uint32_t(id) << 16) | (word[0] & 0xffff);
    }
};
static_assert(sizeof(Command) == 64);

enum class Queue { submission, completion };
enum class Identify { controller, first_namespace };

constexpr Command request_pair() noexcept {
    Command c{{0x09}};             // Set Features
    c.word[10] = 7;                // Number of Queues, both counts zero-based
    return c;
}

constexpr Command create(Queue kind, uint32_t depth, uint64_t address) noexcept {
    const bool sq = kind == Queue::submission;
    Command c{{sq ? 0x01u : 0x05u}};
    c.pair(6, address);
    c.word[10] = ((depth - 1) << 16) | 1;
    c.word[11] = (sq ? 1u << 16 : 0) | 1; // CQ 1 for SQ 1, contiguous, polled
    return c;
}

constexpr Command identify(Identify target, uint64_t address) noexcept {
    Command c{{0x06}};
    c.word[1] = target == Identify::first_namespace;
    c.pair(6, address);
    c.word[10] = target == Identify::controller;
    return c;
}

constexpr Command health(uint64_t address) noexcept {
    Command c{{0x02, 0xffffffffu}};
    c.pair(6, address);
    c.word[10] = (127u << 16) | 2;  // 512 bytes, SMART / Health log
    return c;
}

constexpr Command transfer(bool write, uint64_t lba, uint32_t blocks,
                           uint64_t first, uint64_t second) noexcept {
    Command c{{write ? 1u : 2u, 1}};
    c.pair(6, first);
    c.pair(8, second);
    c.pair(10, lba);
    c.word[12] = blocks - 1;
    return c;
}

constexpr Command flush() noexcept { return Command{{0, 1}}; }

struct Range {
    uint32_t attributes;
    uint32_t blocks;
    uint64_t start;
};
static_assert(sizeof(Range) == 16);

constexpr Command deallocate(uint64_t range) noexcept {
    Command c{{0x09, 1}};
    c.pair(6, range);
    c.word[11] = 1u << 2; // AD for one range
    return c;
}

struct alignas(16) Completion {
    uint32_t result, reserved;
    uint16_t submission_head, queue, id, status;
};
static_assert(sizeof(Completion) == 16);

enum class Outcome { success, device_error, no_retry, out_of_sync, timeout };

constexpr Outcome decode_status(uint16_t status) noexcept {
    // CQE DW3 upper half. Bits 11:1 hold SCT and SC, bit 0 is the phase.
    if (!(status & 0x0ffe)) return Outcome::success;
    return status & 0x8000 ? Outcome::no_retry : Outcome::device_error;
}

constexpr bool lost_queue(Outcome result) noexcept {
    return result == Outcome::out_of_sync || result == Outcome::timeout;
}

// The I/O queue alone uses opcode 02h for Read. Never replay a mutation.
// An invalid queue always needs recovery, even when the caller must fail.
template<class Issue, class Fatal, class Reset>
bool run_io(const Command &cmd, Issue issue, Fatal fatal, Reset reset) noexcept {
    bool may_repeat = (cmd.word[0] & 0xff) == 2;
    for (;;) {
        const auto result = issue(cmd);
        if (result == Outcome::success) return true;
        if ((lost_queue(result) || fatal()) && !reset()) return false;
        if (!may_repeat || result == Outcome::no_retry) return false;
        may_repeat = false;
    }
}

struct Cursor {
    uint16_t tail, head, next;
    bool phase;

    void reset() noexcept { *this = {0, 0, 1, true}; }

    // Only one command can be outstanding under the driver's I/O lock.
    // A timeout leaves the completion pointer alone until controller reset.
    template<class Port>
    Outcome execute(Port &port, uint32_t depth, Command command, uint32_t *output) noexcept {
        const auto id = next;
        next = id == 0xffff ? 1 : uint16_t(id + 1);
        command.tag(id);
        port.store(tail, command);
        tail = tail + 1u == depth ? 0 : uint16_t(tail + 1);
        port.ring(Queue::submission, tail);
        const volatile Completion *entry = port.wait(head, phase);
        if (!entry) return Outcome::timeout;

        // Snapshot all fields before returning this slot to the controller.
        const uint32_t value = entry->result;
        const uint16_t completed = entry->id;
        const auto result = decode_status(entry->status);
        if (++head == depth) {
            head = 0;
            phase = !phase;
        }
        port.ring(Queue::completion, head);
        if (output) *output = value;
        if (completed != id) return Outcome::out_of_sync;
        return result;
    }
};

constexpr uint32_t doorbell(uint16_t id, Queue kind, uint32_t stride) noexcept {
    return 0x1000 + (2u * id + (kind == Queue::completion)) * stride;
}

} // namespace pectin::nvme::protocol
