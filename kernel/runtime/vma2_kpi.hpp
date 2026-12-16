#pragma once
#include "darwin_abi.hpp"

// Freestanding services shared by drivers. The ABI declarations and generated
// slot indices are release-specific. These adapters own no kernel objects.
namespace pectin {

// The assembly bridge copies argument words to the Darwin variadic stack.
extern "C" void pectin_darwin_iolog_tramp(const char *fmt, const uint64_t *args, size_t count);

template <typename T>
inline uint64_t to_darwin_vararg(T v) noexcept {
    if constexpr (__is_pointer(T)) {
        return reinterpret_cast<uint64_t>(v);
    } else {
        return static_cast<uint64_t>(v);
    }
}

/* Darwin ARM64 PCS passes variadic arguments on the stack (unlike ELF AAPCS64 x1..x7).
 * klog() marshals all arguments cleanly onto [sp + 0..] before calling XNU's _IOLog. */
template <typename... Args>
inline void klog(const char *fmt, Args... args) noexcept {
    if constexpr (sizeof...(Args) == 0) {
        pectin_darwin_iolog_tramp(fmt, nullptr, 0u);
    } else {
        const uint64_t packed[sizeof...(Args)] = {to_darwin_vararg(args)...};
        pectin_darwin_iolog_tramp(fmt, packed, sizeof...(Args));
    }
}

inline void mem_zero(void *dst, size_t len) noexcept {
    auto *p = static_cast<uint8_t *>(dst);
    for (size_t i = 0; i < len; ++i) p[i] = 0;
}

inline void mem_copy(void *dst, const void *src, size_t len) noexcept {
    auto *d = static_cast<uint8_t *>(dst);
    const auto *s = static_cast<const uint8_t *>(src);
    for (size_t i = 0; i < len; ++i) d[i] = s[i];
}

inline uint64_t now_usec() noexcept {
    uint64_t abstime = 0;
    uint64_t ns = 0;
    kpi_clock_get_uptime(&abstime);
    kpi_absolutetime_to_nanoseconds(abstime, &ns);
    return ns / 1000ULL;
}

/* Sub-millisecond hardware timer spin via ARM Generic Timer (CNTVCT_EL0 / CNTFRQ_EL0).
 * Deterministic across all cores without triggering a sleeping timer callout. */
inline void udelay(uint32_t us) noexcept {
    if (us == 0u) return;
    uint64_t freq = 0;
    uint64_t start = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    if (freq == 0u) freq = 54000000ULL;
    __asm__ volatile("isb\nmrs %0, cntvct_el0" : "=r"(start));
    const uint64_t ticks = (static_cast<uint64_t>(us) * freq + 999999ULL) / 1000000ULL;
    for (;;) {
        uint64_t cur = 0;
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(cur));
        if ((cur - start) >= ticks) break;
    }
}

inline void cpu_cache_clean_inv(void *vaddr, size_t len) noexcept {
    uintptr_t p = reinterpret_cast<uintptr_t>(vaddr) & ~63ULL;
    const uintptr_t end = reinterpret_cast<uintptr_t>(vaddr) + len;
    for (; p < end; p += 64) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
    }
    __asm__ volatile("dsb sy" ::: "memory");
}

inline void complete_storage(IOStorageCompletion *completion, IOReturn status,
                             uint64_t actualBytes) noexcept {
    if (completion && completion->action) {
        completion->action(completion->target, completion->parameter, status, actualBytes);
    }
}

// ml_io_map maps whole pages. Device register offsets are relative to the
// requested physical byte, even when the device starts inside a page.
struct IoPages {
    uint64_t start, length, displacement;

    static constexpr IoPages covering(uint64_t physical, size_t bytes) noexcept {
        constexpr uint64_t mask = kHostPageSize - 1;
        static_assert((kHostPageSize & mask) == 0);
        if (!bytes || bytes - 1 > UINT64_MAX - physical) return {};
        const auto first = physical & ~mask;
        const auto last = (physical + (bytes - 1)) | mask;
        return {first, last - first + 1, physical & mask};
    }
};

class MmioRegion {
    volatile uint8_t *base_ = nullptr;
    size_t size_ = 0;

    template<class Word>
    Word load(uint32_t offset) const noexcept {
        Word value = *reinterpret_cast<volatile Word *>(base_ + offset);
        __asm__ volatile("dmb ld" ::: "memory");
        return value;
    }

    template<class Word>
    void store(uint32_t offset, Word value) const noexcept {
        __asm__ volatile("dmb st" ::: "memory");
        *reinterpret_cast<volatile Word *>(base_ + offset) = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }

public:
    bool map(uint64_t address, size_t bytes) noexcept {
        const auto pages = IoPages::covering(address, bytes);
        if (!pages.length) return false;
        const auto mapped = kpi_ml_io_map(pages.start, pages.length);
        if (!mapped) return false;
        base_ = reinterpret_cast<volatile uint8_t *>(mapped + pages.displacement);
        size_ = bytes;
        return true;
    }

    bool valid() const noexcept { return size_ != 0; }
    volatile uint8_t *raw() const noexcept { return base_; }
    uint16_t rd16(uint32_t off) const noexcept { return load<uint16_t>(off); }
    uint32_t rd32(uint32_t off) const noexcept { return load<uint32_t>(off); }
    void wr16(uint32_t off, uint16_t v) const noexcept { store(off, v); }
    void wr32(uint32_t off, uint32_t v) const noexcept { store(off, v); }
};

// The linker supplies the start of the Itanium ABI table. An object's
// address point skips the signed top adjustment and type information.
struct MethodTable {
    int64_t adjustment;
    uint64_t type;
    uint64_t *methods() noexcept { return reinterpret_cast<uint64_t *>(this + 1); }

    static MethodTable *duplicate(const uint64_t *table, uint32_t count) noexcept {
        const size_t bytes = sizeof(MethodTable) + sizeof(uint64_t) * count;
        auto *result = static_cast<MethodTable *>(kpi_IOMallocData(bytes));
        if (result) mem_copy(result, table, bytes);
        return result;
    }
};
static_assert(sizeof(MethodTable) == 16);

inline uint64_t *clone_vtable(const uint64_t *table, uint32_t count) noexcept {
    auto *copy = MethodTable::duplicate(table, count);
    return copy ? copy->methods() : nullptr;
}

template<class Fn>
inline void set_vslot(uint64_t *methods, uint32_t index, Fn fn) noexcept {
    methods[index] = reinterpret_cast<uintptr_t>(fn);
}

inline void install_vptr(void *instance, const uint64_t *methods) noexcept {
    mem_copy(instance, &methods, sizeof methods);
}

struct alignas(8) CustomMetaClass {
    using Factory = OSObject *(*)(const OSMetaClass *);
    uint8_t storage[64];
    uint64_t *vptr;

    OSMetaClass *as_meta() noexcept { return reinterpret_cast<OSMetaClass *>(storage); }
    const OSMetaClass *as_meta() const noexcept {
        return reinterpret_cast<const OSMetaClass *>(storage);
    }

    bool init(const char *name, const OSMetaClass *parent, uint32_t bytes, Factory create) noexcept {
        static_assert(kpi::kSlotMetaClassAlloc < kpi::kVtableSlotsOSMetaClass);
        auto *table = MethodTable::duplicate(kpi_vtable_OSMetaClass, kpi::kVtableSlotsOSMetaClass);
        if (!table) return false;
        // Prepare the override privately. Construction installs XNU's own
        // address point, so publish our table only after it returns.
        auto *methods = table->methods();
        set_vslot(methods, kpi::kSlotMetaClassAlloc, create);
        mem_zero(storage, sizeof storage);
        kpi_OSMetaClass_ctor(as_meta(), name, parent, bytes);
        vptr = methods;
        install_vptr(storage, methods);
        return true;
    }
};
static_assert(sizeof(CustomMetaClass) == 72);

}  // namespace pectin
