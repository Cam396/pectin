#pragma once
#include "transfer_ring.hpp"
#include "vma2_kpi.hpp"

namespace pectin::xhci {

struct DmaPage {
    IOBufferMemoryDescriptor *md;
    uint8_t *nc_va;
    uint64_t pa;
};

struct DmaBuffer {
    IOBufferMemoryDescriptor *md;
    uint8_t *va;
    uint64_t pa;
    uint32_t size;
};

// A page mapped by ml_io_map cannot return to VM while the alias exists.
// Keep these separate from cacheable bulk buffers, which can be completed
// and released when their endpoint goes away.
template<auto Clean, auto ClearAlias>
class DmaMemory {
    static constexpr unsigned capacity = 64, delayed = 8;
    DmaPage spare[capacity]{}, reports[delayed]{};
    unsigned count{}, next{};

    static void drop(IOBufferMemoryDescriptor *memory, bool prepared) {
        if (prepared) kpi_IOGeneralMemoryDescriptor_complete(
            reinterpret_cast<IOMemoryDescriptor *>(memory), kIODirectionInOut);
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(memory));
    }

    // Page callers retain their descriptor even if setup stops early.
    // Bulk callers own no descriptor after a failed attempt.
    static bool prepare(DmaBuffer &out, uint32_t bytes, bool page) {
        constexpr IOOptionBits contiguous = 0x10;
        const auto alignment = bytes < transfer_boundary ? kHostPageSize : transfer_boundary;
        out.md = kpi_IOBufferMemoryDescriptor_withOptions(
            kIODirectionInOut | (page ? 0 : contiguous), bytes, alignment);
        if (!out.md) return false;
        auto *descriptor = reinterpret_cast<IOMemoryDescriptor *>(out.md);
        const bool ready = kpi_IOGeneralMemoryDescriptor_prepare(descriptor, kIODirectionInOut) == kIOReturnSuccess;
        if (ready) {
            IOByteCount span = 0;
            const auto address = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(descriptor, 0, &span, 0);
            const bool valid = address && span >= bytes;
            if (page && !valid) return false;
            auto *cached = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(out.md));
            if (valid && cached) {
                mem_zero(cached, bytes);
                Clean(cached, bytes);
                out = {out.md, cached, address, bytes};
                return true;
            }
        }
        if (!page) {
            drop(out.md, ready);
            out = {};
        }
        return false;
    }

public:
    bool acquire(DmaPage &out) {
        if (count) {
            out = spare[--count];
            spare[count] = {};
            ClearAlias(out.nc_va);
            return true;
        }
        DmaBuffer buffer{};
        const bool ready = prepare(buffer, kHostPageSize, true);
        out.md = buffer.md;
        if (!ready) return false;
        const auto uncached = kpi_ml_io_map(buffer.pa, kHostPageSize);
        if (!uncached) return false;
        out = {buffer.md, reinterpret_cast<uint8_t *>(uncached), buffer.pa};
        return true;
    }

    void recycle(DmaPage &page) {
        if (page.md && page.nc_va) {
            ClearAlias(page.nc_va);
            // Even on overflow the alias must stay backed by pinned memory.
            if (count < capacity) spare[count++] = page;
        }
        page = {};
    }

    void retire_report(DmaPage &page) {
        // IOHIDFamily termination is asynchronous. Delay clearing as well as reuse.
        if (page.md && page.nc_va) {
            auto retired = reports[next];
            reports[next] = page;
            next = (next + 1) % delayed;
            recycle(retired);
        }
        page = {};
    }

    static void release(DmaBuffer &buffer) {
        if (buffer.md) drop(buffer.md, true);
        buffer = {};
    }

    static bool bulk(DmaBuffer &buffer, uint32_t limit) {
        release(buffer);
        constexpr uint32_t sizes[] = {4 * transfer_boundary, 2 * transfer_boundary,
                                      transfer_boundary, kHostPageSize};
        for (auto bytes : sizes)
            if (bytes <= limit && prepare(buffer, bytes, false)) return true;
        return false;
    }
};

} // namespace pectin::xhci
