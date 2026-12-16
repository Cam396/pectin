#pragma once
#include <stdint.h>
#include <stddef.h>

namespace pectin::hevc::hw::bus {
// The only permissible windows inside the shared 16 KiB host page.
// Offset 0 is the IOMMU2 controller, 0xa00 the centralized IOMMUC.
enum class Reg : uint32_t {
    control=0, root=4, cap=0x14, shoot=0x18, start=0x1c, end=0x20,
    misc=0x24, illegal=0x30, violation=0x34, debug=0x38, control4=0x100, control5=0x180, shared=0xa00
};
bool map_once() noexcept;
uint32_t read(Reg) noexcept;
void write(Reg,uint32_t) noexcept;
uint64_t usec() noexcept;
void publish(void *,size_t) noexcept;
void acquire(void *,size_t) noexcept;
void barrier() noexcept;
} // namespace pectin::hevc::hw::bus
