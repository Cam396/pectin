#pragma once
#include <stdint.h>

namespace pectin::usb {

// One set of values for IOHIDDevice queries and IORegistry publication.
// Keep unknown protocols on the keyboard usage for existing receivers.
struct HidIdentity {
    const char *transport = "USB";
    const char *manufacturer = nullptr;
    const char *product = nullptr;
    uint32_t vendor_id = 0x05ac, product_id = 0x024f;
    uint32_t page = 1, usage = 6;

    template<class Input>
    static HidIdentity from(const Input *input) {
        HidIdentity info;
        if (input) {
            if (input->mfg[0]) info.manufacturer = input->mfg;
            if (input->prod[0]) info.product = input->prod;
            info.vendor_id = input->vid;
            info.product_id = input->pid;
            if (input->proto == 2) info.usage = 2;
        }
        return info;
    }

    template<class Text, class Number>
    void publish(Text text, Number number) const {
        text("Transport", transport);
        // Required for keyboard matching by the macOS 27 event driver.
        text("HIDDefaultBehavior", "");
        number("VendorID", vendor_id);
        number("ProductID", product_id);
        if (manufacturer) text("Manufacturer", manufacturer);
        if (product) text("Product", product);
        number("PrimaryUsagePage", page);
        number("PrimaryUsage", usage);
    }
};

} // namespace pectin::usb
