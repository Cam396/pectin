#include "sysinfo_pi5.cpp"

#include <cassert>
#include <cstring>

// Raspberry Pi's published revision codes, including the 500+ board read
// from /chosen/board-id. Check the same strings published to /product.
static void check(uint32_t revision, const char *expected) {
    char name[96]{};
    assert(pectin::sysinfo::format_product_name(revision, name, sizeof(name)));
    assert(std::strcmp(name, expected) == 0);
}

int main() {
    check(0xd04190, "Raspberry Pi 500 (Rev 1.0)");
    check(0xe04190, "Raspberry Pi 500+ (Rev 1.0)");
    check(0xe04171, "Raspberry Pi 5 (Model B, Rev 1.1)");
    check(0xe04180, "Raspberry Pi CM5 (eMMC, Rev 1.0)");
    check(0xe041a0, "Raspberry Pi CM5 (Lite, Rev 1.0)");
}
