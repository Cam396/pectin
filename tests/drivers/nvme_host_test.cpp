#include "controller.hpp"
#include "host_memory.hpp"
#include "identify.hpp"
#include "smart.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace pectin::nvme::protocol;

static void smart_requests() {
    using namespace pectin;
    using namespace pectin::nvme::smart;
    Request r{};
    IOExternalMethodArguments a{};
    constexpr uint64_t address = 0x1234567834567890;
    assert(decode(0, a, r) == kIOReturnBadArgument);
    a.scalarInput = &address;
    a.scalarInputCount = 1;
    assert(!decode(0, a, r) && r.read == Read::health && r.size == 512 && r.destination == address);
    assert(decode(4, a, r) == kIOReturnUnsupported);
    a.asyncWakePort = 1;
    assert(decode(0, a, r) == kIOReturnBadArgument);
    a = {};
    uint64_t output;
    a.scalarOutput = &output;
    a.scalarOutputCount = 1;
    assert(!decode(18, a, r) && r.read == Read::warning);
    a = {};
    uint8_t input[17]{};
    memcpy(input+1, &address, 8);
    a.structureInput = input+1;
    a.structureInputSize = 12;
    assert(!decode(1, a, r) && r.read == Read::controller && r.destination == address && r.size == 4096);
    input[9] = 1;
    assert(!decode(1, a, r) && r.read == Read::first_namespace);
    input[9] = 2;
    assert(decode(1, a, r) == kIOReturnUnsupported);
    assert(decode(5, a, r) == kIOReturnBadArgument);
    a.structureInputSize = 16;
    assert(!decode(5, a, r) && r.size == 4);
    input[13] = 127;
    assert(!decode(5, a, r) && r.size == 512 && r.read == Read::health && r.destination == address);
    input[13] = 128;
    assert(decode(5, a, r) == kIOReturnBadArgument);
    memset(input+13, 255, 4);
    assert(decode(5, a, r) == kIOReturnBadArgument);
    input[9] = 3;
    assert(decode(5, a, r) == kIOReturnUnsupported);
    memset(input+1, 0, 16);
    assert(decode(1, a, r) == kIOReturnBadArgument);
    a.structureInputSize = 12;
    assert(decode(1, a, r) == kIOReturnBadArgument);
}

static void smart_sampling() {
    using namespace pectin::nvme;
    SmartHealth summary{};
    smart::HealthLog log{};
    uint8_t dma[512]{};
    unsigned reads = 0;
    auto fetch = [&]() -> const uint8_t * { return ++reads == 2 ? nullptr : dma; };
    dma[0] = 2;
    dma[1] = 42;
    dma[2] = 1;
    dma[47] = 0x80;
    dma[511] = 0xa5;
    assert(log.sample(0, summary, fetch) && summary.critical_warning == 2 && summary.temperature_k == 298);
    assert(!memcmp(log.bytes, dma, sizeof dma));
    memset(dma, 0, sizeof dma);
    assert(log.sample(29999999, summary, fetch) && reads == 1 && log.bytes[47] == 0x80 && log.bytes[511] == 0xa5);
    assert(!log.sample(30000000, summary, fetch));
    assert(!log.sample(59999999, summary, fetch) && reads == 2);
    dma[5] = 13;
    assert(log.sample(60000000, summary, fetch) && reads == 3 && summary.pct_used == 13);
    assert(!summary.critical_warning && !memcmp(log.bytes, dma, sizeof dma));
}

static void commands() {
    constexpr uint64_t page = 0x1122334455667000ULL;
    constexpr uint64_t list = 0x8910111213145000ULL;
    const auto read = transfer(false, 0x0123456789abcdefULL, 65536, page, list);
    constexpr uint32_t expected[] = {
        2, 1, 0, 0, 0, 0, 0x55667000, 0x11223344, 0x13145000, 0x89101112,
        0x89abcdef, 0x01234567, 65535, 0, 0, 0
    };
    assert(!memcmp(&read, expected, sizeof read));
    const auto write = transfer(true, 7, 1, page, 0);
    assert(write.word[0] == 1 && write.word[1] == 1 && write.word[12] == 0);
    const auto cq = create(Queue::completion, 64, page);
    const auto sq = create(Queue::submission, 64, list);
    assert(cq.word[0] == 5 && cq.word[10] == 0x3f0001 && cq.word[11] == 1);
    assert(sq.word[0] == 1 && sq.word[10] == cq.word[10] && sq.word[11] == 0x10001);
    assert(request_pair().word[10] == 7 && !request_pair().word[11]);
    assert(doorbell(0, Queue::submission, 4) == 0x1000);
    assert(doorbell(0, Queue::completion, 4) == 0x1004);
    assert(doorbell(1, Queue::submission, 16) == 0x1020);
    assert(doorbell(1, Queue::completion, 16) == 0x1030);
    assert(health(page).word[1] == 0xffffffff && health(page).word[10] == 0x7f0002);
    const auto ctrl = identify(Identify::controller, page);
    const auto ns = identify(Identify::first_namespace, page);
    assert(ctrl.word[1] == 0 && ctrl.word[10] == 1);
    assert(ns.word[1] == 1 && ns.word[10] == 0);
    assert(flush().word[0] == 0 && flush().word[1] == 1);
    const auto trim = deallocate(page);
    assert(trim.word[0] == 9 && trim.word[10] == 0 && trim.word[11] == 4);
}

struct Device {
    unsigned depth, submitted = 0, acknowledged = 0, step = 0;
    bool late = false, wrong_id = false, failed = false;
    Completion entry{};

    void store(unsigned slot, const Command &c) {
        assert(step++ == 0 && slot == submitted % depth);
        assert(c.word[0] == (((submitted % 65535) + 1) << 16 | 1));
        entry.id = uint16_t(c.word[0] >> 16) + wrong_id;
        entry.result = 0x12345678;
        entry.status = uint16_t(((acknowledged / depth) % 2 == 0) | (failed ? 2 : 0));
    }
    void ring(Queue q, unsigned index) {
        if (q == Queue::submission) {
            assert(step++ == 1 && index == ++submitted % depth);
        } else {
            assert(step == 3 && index == ++acknowledged % depth);
            entry = {};  // the controller can immediately reclaim this slot
            step = 0;
        }
    }
    const Completion *wait(unsigned slot, bool phase) {
        assert(step++ == 2 && slot == acknowledged % depth);
        assert(phase == bool(entry.status & 1));
        return late ? nullptr : &entry;
    }
};

static void wrap(unsigned depth) {
    Cursor cursor;
    cursor.reset();
    Device device{depth};
    const auto c = transfer(true, 5, 1, 0x1000, 0);
    uint32_t result = 0;
    for (unsigned i = 0; i < 131072; ++i) {
        assert(cursor.execute(device, depth, c, &result) == Outcome::success);
        assert(result == 0x12345678);
    }
    device.failed = true;
    assert(cursor.execute(device, depth, c, nullptr) == Outcome::device_error);
    device.wrong_id = true;
    assert(cursor.execute(device, depth, c, nullptr) == Outcome::out_of_sync);
    device.late = true;
    result = 0;
    const auto before = cursor.head;
    assert(cursor.execute(device, depth, c, &result) == Outcome::timeout);
    assert(!result && cursor.head == before);
    assert(device.submitted == 131075 && device.acknowledged == 131074);
    cursor.reset();
    assert(!cursor.tail && !cursor.head && cursor.next == 1 && cursor.phase);
}

static void reports() {
    uint8_t bytes[4096]{};
    pectin::nvme::ControllerInfo info{};
    const pectin::nvme::Report page{bytes};
    memcpy(bytes + 4, " S1   ", 6);
    memset(bytes + 24, 'X', 40);
    bytes[25] = 0xff;
    bytes[64] = 'R';
    bytes[77] = 1;
    bytes[273] = 2;
    bytes[276] = 3;
    bytes[520] = 4;
    bytes[525] = 1;
    bytes[333] = 1;
    bytes[336] = 8;
    page.controller(info);
    assert(!strcmp(info.serial, " S1") && !strcmp(info.firmware, "R"));
    assert(strlen(info.model) == 40 && info.model[1] == ' ');
    assert(info.supports_vwc && info.supports_trim);
    assert(info.hmpre_pages == 512 && info.hmmin_pages == 3);
    assert(info.hmminds_pages == 256 && info.hmmaxd == 8);
    assert(info.max_transfer_bytes == 8192);
    for (unsigned mdts = 0; mdts <= 255; ++mdts) {
        bytes[77] = mdts;
        page.controller(info);
        const auto bound = mdts && mdts < 9 ? 4096u << mdts : 2097152u;
        assert(info.max_transfer_bytes == bound);
    }
    for (unsigned min = 0; min < 16; ++min)
        assert(supports_pages(0xfff0ffffu | (min << 16)) == (min == 0));
    memset(bytes, 0, sizeof bytes);
    bytes[26] = 0x1f;
    bytes[190] = 12;
    assert(!page.first_namespace(info));
    bytes[4] = 7;
    for (unsigned n = 0; n < 256; n++) {
        bytes[190] = n;
        assert(page.first_namespace(info) == (n >= 9 && n <= 16));
        if (n >= 9 && n <= 16) assert(info.sector_bytes == 1u << n);
    }
    assert(info.total_blocks == 7ULL << 32);
    bytes[1] = 44;
    bytes[2] = 1;
    bytes[39] = 0x80;
    bytes[40] = 99;
    bytes[48] = 7;
    bytes[112] = 4;
    bytes[128] = 3;
    bytes[160] = 2;
    const auto smart = page.health();
    assert(smart.valid && smart.temperature_k == 300 && smart.avail_spare_thresh == 7);
    assert(smart.data_units_read == 1ULL << 63 && smart.data_units_written == 7);
    assert(smart.power_cycles == 4 && smart.power_on_hours == 3 && smart.media_errors == 2);
}

static void mapping() {
    uint64_t list[list_capacity]{};
    constexpr uint64_t base = 0x1000000000;
    for (unsigned offset = 0; offset < page_size; ++offset) {
        Pages p{list};
        assert(p.append(base + offset, page_size - offset, false));
        assert(p.first == base + offset && !p.uses_list() && !p.second(0x7000));
        assert(p.append(0x3000, page_size, false));
        assert(!p.uses_list() && p.second(0x7000) == 0x3000);
        assert(p.append(0x5000, 7, true));
        assert(p.uses_list() && p.second(0x7000) == 0x7000);
        assert(list[0] == 0x3000 && list[1] == 0x5000);
    }
    Pages invalid{list};
    assert(!invalid.append(base, 0, true));
    assert(!invalid.append(base, 3, false));
    assert(invalid.append(base + 3, 4093, false));
    assert(!invalid.append(0x3001, 4095, true));
    Pages full{list};
    assert(full.append(base + 7, max_bytes, true));
    assert(full.count == 513 && list[511] == base + max_bytes);
    Pages too_many{list};
    assert(!too_many.append(base, max_bytes + 4097, true));
}

static void startup() {
    for (unsigned value = 0; value < 4096; ++value) {
        const auto cap = Timing::decode((value << 24) | 0xffffff, value >> 8);
        assert(cap.stride == (4u << (value >> 8)));
        assert(cap.timeout_ms == ((value & 255) ? (value & 255) * 500 : 5000));
        assert(settled(value, false) == !(value & 1));
        assert(settled(value, true) == ((value & 1) && !(value & 2)));
        assert(fatal(value) == bool(value & 2));
    }

    struct Registers {
        unsigned count{};
        void wr32(unsigned offset, unsigned word) {
            const unsigned offsets[] = {12, 20, 36, 40, 44, 48, 52, 20};
            const unsigned values[] = {~0u, 0, 0x1f001f, 0x1000, 16, 0x2000, 17, 0x460001};
            assert(count < 8 && offset == offsets[count] && word == values[count]);
            ++count;
        }
    };
    for (unsigned fail = 0; fail <= 5; ++fail) {
        Registers regs;
        unsigned steps = 0, allocations = 0;
        bool published = false;
        auto wait = [&](bool enabled) {
            assert(enabled == (steps == 1) && enabled == published);
            assert(regs.count == (enabled ? 8u : 2u));
            return ++steps != fail;
        };
        auto prepare = [&](unsigned id) -> QueueAddresses {
            assert(allocations++ == id && steps == (id ? 3u : 1u));
            if (id) return {0x1200003000, 0x1300004000};
            return {0x1000001000, 0x1100002000};
        };
        auto barrier = [&] {
            assert(regs.count == 7 && steps == 1 && allocations == 1);
            published = true;
        };
        auto submit = [&](const Command &cmd) {
            assert(published && regs.count == 8);
            if (steps == 2) {
                assert(cmd.word[0] == 9 && cmd.word[10] == 7 && !cmd.word[11]);
            } else {
                const bool sq = steps == 4;
                assert(cmd.word[0] == (sq ? 1u : 5u) && cmd.word[10] == 0x3f0001);
                assert(cmd.word[6] == (sq ? 0x3000u : 0x4000u));
                assert(cmd.word[7] == (sq ? 18u : 19u));
            }
            return ++steps != fail;
        };
        assert(start(regs, wait, prepare, barrier, submit) == !fail);
        assert(steps == (fail ? fail : 5));
        assert(allocations == (fail == 1 ? 0u : fail == 2 || fail == 3 ? 1u : 2u));
    }
}

static void completion_policy() {
    for (unsigned status = 0; status < 65536; ++status) {
        const auto code = (status >> 1) & 255;
        const auto type = (status >> 9) & 7;
        auto expected = Outcome::success;
        if (code || type) expected = (status >> 15) ? Outcome::no_retry : Outcome::device_error;
        assert(decode_status(status) == expected);
    }
    const Command commands[] = {transfer(false, 0, 1, 4096, 0), transfer(true, 0, 1, 4096, 0),
                                deallocate(4096), flush()};
    const Outcome results[] = {Outcome::success, Outcome::no_retry, Outcome::timeout,
                               Outcome::out_of_sync, Outcome::device_error};
    for (const auto &cmd : commands) for (auto first : results) for (auto last : results)
    for (int flags = 0; flags < 4; ++flags) {
        const bool cfs = flags & 1;
        const bool recovered = flags & 2;
        unsigned sent = 0, resets = 0;
        auto issue = [&](const Command &c) {
            assert(!memcmp(&c, &cmd, sizeof cmd) && sent < 2);
            return sent++ == 0 ? first : last;
        };
        bool ok = run_io(cmd, issue, [&] { return cfs; }, [&] { ++resets; return recovered; });
        auto reset = [&](Outcome r) {
            return r != Outcome::success && (cfs || r == Outcome::timeout || r == Outcome::out_of_sync);
        };
        bool again = &cmd == commands && first != Outcome::no_retry && first != Outcome::success &&
                     (!reset(first) || recovered);
        assert(sent == 1u + again);
        assert(resets == unsigned(reset(first)) + (again && reset(last)));
        assert(ok == (first == Outcome::success || (again && last == Outcome::success)));
    }
}

static void host_memory_buffer() {
    constexpr uint64_t mib = 1 << 20;
    const auto enable = host_memory(host_memory_enable | host_memory_return, 32768,
                                    0x1122334455667010ULL, 3);
    constexpr uint32_t expected[] = {9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0d, 3, 32768,
                                     0x55667010, 0x11223344, 3};
    assert(!memcmp(&enable, expected, sizeof enable));

    // Phison E13 (DRAM-less): HMPRE 69836 pages, capped like Linux at 128 MiB.
    auto plan = plan_host_memory(69836, 0, 0, 0, host_memory_default_cap);
    assert(plan.target == 128 * mib && plan.minimum == 0 && plan.entries == 256);
    assert(plan.largest == 4 * mib && plan.smallest == 8192);
    assert(host_memory_usable(4096, plan) && !host_memory_usable(0, plan));
    // Below the cap the preferred size wins, and chunks shrink to fit it.
    plan = plan_host_memory(512, 256, 0, 0, host_memory_default_cap);
    assert(plan.target == 2 * mib && plan.minimum == mib && plan.largest == 2 * mib);
    assert(!host_memory_usable(mib - 4096, plan) && host_memory_usable(mib, plan));
    // HMMINDS raises the smallest chunk and HMMAXD limits the descriptors.
    plan = plan_host_memory(16384, 0, 512, 8, host_memory_default_cap);
    assert(plan.smallest == 2 * mib && plan.largest == 4 * mib && plan.entries == 8);
    plan = plan_host_memory(16384, 0, 2048, 0, host_memory_default_cap);
    assert(plan.smallest == 8 * mib && plan.largest == 8 * mib);
    // Nothing to offer: no request, disabled by the cap, or HMMIN above the cap.
    assert(!plan_host_memory(0, 0, 0, 0, host_memory_default_cap).target);
    assert(!plan_host_memory(69836, 0, 0, 0, 0).target);
    assert(!plan_host_memory(69836, 65536, 0, 0, host_memory_default_cap).target);
    assert(!plan_host_memory(4, 0, 8, 0, host_memory_default_cap).target);
    assert(plan_host_memory(69836, 0, 0, 0, 64 * mib + 100).target == 64 * mib);
}

int main() {
    host_memory_buffer();
    smart_requests();
    smart_sampling();
    completion_policy();
    startup();
    reports();
    mapping();
    commands();
    wrap(32);
    wrap(64);
    puts("PASS NVMe initialization, SMART requests and refresh, reports, physical pages, queue wrap, command IDs, DMA words, errors, late and mismatched completions");
}
