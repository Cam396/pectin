#pragma once
// The chip's own watchdog for tests: if the machine freezes, it restarts.
// Only a program signed with the entitlement below can use selector 37, and
// only while its connection is open. Nothing here can stop the machine except
// by a program of that kind ceasing to feed: the reset is what it asked for.
// in: 0 disarm, 1 arm or feed, 2 read. out: ticks left (65536 a second), control.
#include "vma2_kpi.hpp"
namespace pectin::hevc::guard {
constexpr const char *entitlement="io.github.cosmo.pectin.hevc.guard";
constexpr uint32_t password=0x5a000000u, rstc=0x1c, wdog=0x24, seconds=12;
inline pectin::MmioRegion pm;
inline uintptr_t armed=0;
inline void disarm(uintptr_t owner) noexcept {
    if (!owner || __atomic_load_n(&armed,__ATOMIC_ACQUIRE)!=owner) return;
    pm.wr32(rstc,password|0x102u);
    __atomic_store_n(&armed,uintptr_t(0),__ATOMIC_RELEASE);
}
inline pectin::IOReturn call(uintptr_t owner,pectin::task_t task,pectin::IOExternalMethodArguments &a) noexcept {
    auto *allowed=task ? kpi_IOUserClient_copyClientEntitlement(task,entitlement) : nullptr;
    if (!allowed) return pectin::IOReturn(0xe00002c7u);      // as if it did not exist
    kpi_OSObject_release(allowed);
    if (!owner || a.scalarInputCount!=1u || !a.scalarInput || a.scalarOutputCount!=2u || !a.scalarOutput ||
        a.scalarInput[0]>2u) return pectin::kIOReturnBadArgument;
    if (!pm.valid() && !pm.map(0x107d200000ull,0x1000u)) return pectin::kIOReturnNoMemory;
    // One program at a time. Another one can neither feed nor disarm for it.
    uintptr_t nobody=0;
    if (a.scalarInput[0]==1u) {
        if (!__atomic_compare_exchange_n(&armed,&nobody,owner,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) && nobody!=owner)
            return pectin::IOReturn(0xe00002d5u);
        pm.wr32(wdog,password|(seconds<<16));
        pm.wr32(rstc,password|(pm.rd32(rstc)&0xffffffcfu)|0x20u);   // full reset at zero
    } else if (!a.scalarInput[0]) disarm(owner);
    a.scalarOutput[0]=pm.rd32(wdog)&0xfffffu;
    a.scalarOutput[1]=pm.rd32(rstc);
    return pectin::kIOReturnSuccess;
}
}
