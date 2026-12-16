// Runs before the MMU. The firmware pointer must fit below the resident
// monitor, exactly as required for the later handoff to the guest.
#include "console.hpp"
extern "C" unsigned boot_console(const uint8_t *tree, uintptr_t limit) {
    const uintptr_t start=reinterpret_cast<uintptr_t>(tree);
    if (!start || (start&7) || start>=limit || limit-start<40) return 0;
    const auto size=pectin::firmware::load_be32(tree+4);
    if (size>limit-start) return 0;
    return static_cast<unsigned>(pectin::console::select({tree,size}));
}
