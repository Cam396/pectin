#pragma once

#include "vma2_kpi.hpp"

namespace pectin::platform {

// Descriptor ownership moves explicitly during a display mode change.
// Callers release the retired region after the hardware stops using it.
// Keep this a plain value type with no implicit destructor.
struct UncachedDmaRegion {
    IOBufferMemoryDescriptor *desc{};
    uint64_t phys{};
    uintptr_t uncached_va{};
    size_t size_bytes{};

    bool valid() const noexcept { return desc && phys && uncached_va; }

    template<class Element>
    Element *as() const noexcept { return reinterpret_cast<Element *>(uncached_va); }

    void release() noexcept {
        if (desc) finish(desc);
        *this = {};
    }

    bool alloc(size_t bytes, size_t alignment = 4096) noexcept {
        release();
        constexpr size_t limit = 36 * 1024 * 1024;
        if (!bytes || bytes > limit) return false;
        constexpr size_t mask = 4095;
        const size_t capacity = (bytes + mask) & ~mask;
        constexpr IOOptionBits contiguous = 0x10;
        auto *storage = kpi_IOBufferMemoryDescriptor_withOptions(
            contiguous | kIODirectionInOut, capacity, alignment);
        if (!storage) return false;

        auto *memory = reinterpret_cast<IOMemoryDescriptor *>(storage);
        if (kpi_IOGeneralMemoryDescriptor_prepare(memory, kIODirectionInOut) != kIOReturnSuccess) {
            drop(storage);
            return false;
        }

        IOByteCount span = 0;
        const auto address = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(memory, 0, &span, 0);
        if (address && span >= capacity) {
            // Publish the uncached alias only after clearing the cached copy.
            if (auto *cached = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(storage)) {
                mem_zero(cached, capacity);
                cpu_cache_clean_inv(cached, capacity);
            }
            if (auto alias = kpi_ml_io_map(address, capacity)) {
                *this = {storage, address, alias, capacity};
                __asm__ volatile ("dsb sy" ::: "memory");
                return true;
            }
        }
        finish(storage);
        return false;
    }

private:
    static void drop(IOBufferMemoryDescriptor *storage) noexcept {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(storage));
    }

    static void finish(IOBufferMemoryDescriptor *storage) noexcept {
        auto *memory = reinterpret_cast<IOMemoryDescriptor *>(storage);
        kpi_IOGeneralMemoryDescriptor_complete(memory, kIODirectionInOut);
        drop(storage);
    }
};

// Contiguous memory that only a device reads and writes, such as an NVMe
// host memory buffer. The CPU never accesses it after allocation, so it
// needs no uncached alias. The cached copy is zeroed and cleaned once so
// no dirty line can later be written back over device data.
struct DeviceDmaRegion {
    IOBufferMemoryDescriptor *desc{};
    uint64_t phys{};
    size_t size_bytes{};

    void release() noexcept {
        if (desc) {
            kpi_IOGeneralMemoryDescriptor_complete(reinterpret_cast<IOMemoryDescriptor *>(desc),
                                                   kIODirectionInOut);
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(desc));
        }
        *this = {};
    }

    bool alloc(size_t bytes, size_t alignment = 4096) noexcept {
        release();
        constexpr size_t mask = 4095;
        if (!bytes || (bytes & mask)) return false;
        constexpr IOOptionBits contiguous = 0x10;
        auto *storage = kpi_IOBufferMemoryDescriptor_withOptions(
            contiguous | kIODirectionInOut, bytes, alignment);
        if (!storage) return false;
        auto *memory = reinterpret_cast<IOMemoryDescriptor *>(storage);
        if (kpi_IOGeneralMemoryDescriptor_prepare(memory, kIODirectionInOut) != kIOReturnSuccess) {
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(storage));
            return false;
        }
        desc = storage;
        IOByteCount span = 0;
        const auto address = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(memory, 0, &span, 0);
        auto *cached = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(storage);
        if (!address || span < bytes || !cached) {
            release();
            return false;
        }
        mem_zero(cached, bytes);
        cpu_cache_clean_inv(cached, bytes);
        __asm__ volatile ("dsb sy" ::: "memory");
        phys = address;
        size_bytes = bytes;
        return true;
    }
};

} // namespace pectin::platform
