#include "dma_pages.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace pectin;
using namespace pectin::xhci;
struct pectin::IOBufferMemoryDescriptor { unsigned id; };
static IOBufferMemoryDescriptor memory[128];
static uint8_t cached[262144], aliases[128];
static unsigned requests, completed, released, cleaned, cleared;
static size_t length, maximum;
static bool mapping;
enum Failure { normal, allocation, preparation, no_address, too_short, no_bytes, no_map };
static Failure failure;

extern "C" IOBufferMemoryDescriptor *kpi_IOBufferMemoryDescriptor_withOptions(
    IOOptionBits options, size_t bytes, size_t alignment) {
    assert(options == (kIODirectionInOut | (mapping ? 0u : 0x10u)));
    assert(alignment == (bytes < 65536 ? 16384 : 65536));
    assert(++requests < 128);
    if (failure == allocation || bytes > maximum) return nullptr;
    length = bytes;
    memset(cached, 0x55, length);
    memory[requests].id = requests;
    return &memory[requests];
}
extern "C" IOReturn kpi_IOGeneralMemoryDescriptor_prepare(IOMemoryDescriptor *, IODirection dir) {
    assert(dir == kIODirectionInOut);
    return failure == preparation ? kIOReturnError : kIOReturnSuccess;
}
extern "C" uint64_t kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(
    IOMemoryDescriptor *, IOByteCount offset, IOByteCount *span, IOOptionBits options) {
    assert(!offset && !options);
    *span = length - (failure == too_short);
    return failure == no_address ? 0 : uint64_t(requests) << 32;
}
extern "C" void *kpi_IOBufferMemoryDescriptor_getBytesNoCopy(IOBufferMemoryDescriptor *) {
    return failure == no_bytes ? nullptr : cached;
}
extern "C" uintptr_t kpi_ml_io_map(uint64_t pa, uint64_t bytes) {
    assert(mapping && bytes == kHostPageSize && pa == (uint64_t(requests) << 32));
    return failure == no_map ? 0 : reinterpret_cast<uintptr_t>(&aliases[requests]);
}
extern "C" IOReturn kpi_IOGeneralMemoryDescriptor_complete(IOMemoryDescriptor *, IODirection dir) {
    assert(!mapping && dir == kIODirectionInOut);
    ++completed;
    return kIOReturnSuccess;
}
extern "C" void kpi_OSObject_release(const OSObject *) { assert(!mapping); ++released; }

static void clean(void *pointer, size_t bytes) {
    assert(pointer == cached && bytes == length);
    for (size_t i = 0; i < bytes; ++i) assert(!cached[i]);
    ++cleaned;
}
static void clear(uint8_t *alias) { ++cleared; *alias = 0; }
using Pool = DmaMemory<clean, clear>;

int main() {
    maximum = sizeof cached;
    for (unsigned i = allocation; i <= no_map; ++i) {
        failure = Failure(i);
        Pool pool{};
        DmaPage page{};
        mapping = true;
        assert(!pool.acquire(page) && !page.nc_va && !page.pa);
        assert(bool(page.md) == (failure != allocation));
        pool.recycle(page);
        assert(!page.md && !cleared);
        mapping = false;
        if (failure == no_map) break;
        completed = released = requests = 0;
        DmaBuffer bulk{};
        assert(!pool.bulk(bulk, 262144) && !bulk.md && !bulk.va);
        assert(requests == 4 && completed == (failure > preparation ? 4u : 0u));
        assert(released == (failure == allocation ? 0u : 4u));
    }
    failure = normal;
    requests = cleaned = completed = released = 0;
    DmaBuffer bulk{};
    constexpr unsigned limits[] = {262144, 131072, 65536, 16384};
    for (auto limit : limits) {
        maximum = limit;
        assert(Pool::bulk(bulk, 262144) && bulk.size == limit && bulk.va == cached);
    }
    assert(!Pool::bulk(bulk, 16383) && !bulk.md && !bulk.va && !bulk.size && !bulk.pa);
    assert(requests == 10 && completed == 4 && released == 4 && cleaned == 4);
    mapping = true;
    requests = 0;
    Pool pool{};
    for (unsigned i = 1; i <= 9; ++i) {
        DmaPage page{};
        assert(pool.acquire(page) && page.md->id == i);
        *page.nc_va = 1;
        pool.retire_report(page);
        assert(!page.md && !page.nc_va && !page.pa);
        assert(cleared == (i == 9));
    }
    for (unsigned i = 2; i <= 9; ++i) assert(aliases[i] == 1);
    DmaPage held[65]{};
    for (auto &page : held) assert(pool.acquire(page));
    assert(held[0].md->id == 1 && requests == 73);
    for (auto &page : held) pool.recycle(page);
    for (unsigned i = 64; i; --i) {
        DmaPage page{};
        assert(pool.acquire(page) && page.md->id == (i == 1 ? 1 : i + 8));
    }
    DmaPage extra{};
    assert(pool.acquire(extra) && requests == 74);
    puts("PASS USB mapped page reuse, delayed HID retirement, pool overflow and bulk DMA cleanup");
}
