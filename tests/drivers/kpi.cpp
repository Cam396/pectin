#include "vma2_kpi.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace pectin;
alignas(16) static uint8_t registers[2*kHostPageSize];
static bool fail;
static unsigned constructed;
static uint64_t words[kpi::kVtableSlotsOSMetaClass + 2];

extern "C" uintptr_t kpi_ml_io_map(uint64_t address, uint64_t length) {
    assert(address == 0x4000 && length == sizeof registers);
    return fail ? 0 : reinterpret_cast<uintptr_t>(registers);
}
extern "C" void *kpi_IOMallocData(size_t n) {
    assert(n == sizeof words);
    return fail ? nullptr : words;
}
extern "C" const uint64_t kpi_vtable_OSMetaClass[kpi::kVtableSlotsOSMetaClass + 2] = {7, 42, 33};
extern "C" void kpi_OSMetaClass_ctor(OSMetaClass *object, const char *name,
                                     const OSMetaClass *parent, unsigned bytes) {
    assert(!parent && !strcmp(name, "Device") && bytes == 256);
    uint8_t zero[64] = {};
    assert(!memcmp(object, zero, sizeof zero));
    install_vptr(object, kpi_vtable_OSMetaClass + 2);
    ++constructed;
}
static OSObject *factory(const OSMetaClass *) { return nullptr; }

int main() {
    static_assert(IoPages::covering(0, 16384).length == 16384);
    static_assert(IoPages::covering(1, 16384).length == 32768);
    static_assert(IoPages::covering(UINT64_MAX, 2).length == 0);
    static_assert(IoPages::covering(0, UINT64_MAX).length == 0);
    MmioRegion r;
    assert(!r.valid() && !r.map(0, 0) && r.map(0x7ffc, 8));
    r.wr16(0, 9);
    r.wr16(2, 2);
    r.wr32(4, 0x12345678);
    assert(r.rd32(0) == 0x20009 && r.rd16(6) == 0x1234);
    fail = true;
    assert(!r.map(0x7ffc, 16) && r.raw() == registers + 16380);
    CustomMetaClass cls{};
    assert(!cls.init("Device", nullptr, 256, factory) && !constructed);
    fail = false;
    assert(cls.init("Device", nullptr, 256, factory) && constructed == 1);
    assert(cls.vptr == words + 2 && !memcmp(cls.storage, &cls.vptr, sizeof cls.vptr));
    for (unsigned i = 0; i != kpi::kVtableSlotsOSMetaClass + 2; ++i) {
        if (i == kpi::kSlotMetaClassAlloc + 2)
            assert(words[i] == reinterpret_cast<uintptr_t>(factory) && !kpi_vtable_OSMetaClass[i]);
        else assert(words[i] == kpi_vtable_OSMetaClass[i]);
    }
    puts("PASS I/O page planning, register widths and metaclass registration");
}
