#include "wifi_native_wcl_kernel.hpp"
#include "vma2_kpi.hpp"

namespace pectin::wifi::native {

extern "C" void kpi_IO80211Controller_postMessage(IO80211Controller *, IO80211SkywalkInterface *,
                                                 uint32_t, void *, size_t, bool);
using GateAction = IOReturn (*)(OSObject *, void *, void *, void *, void *);
extern "C" IOReturn native_CommandGate_runAction(IO80211CommandGate *, GateAction, void *, void *, void *, void *);

namespace {

struct ScanMessage {
    const WclKernelTarget &target;
    uint32_t type;
    ByteView payload;
};

IOReturn queue_scan_message(OSObject *, void *opaque, void *, void *, void *) noexcept {
    const auto &message = *static_cast<const ScanMessage *>(opaque);
    // The stock post office checks the work-loop gate before copying the payload.
    kpi_IO80211Controller_postMessage(message.target.controller, message.target.station, message.type,
                                    const_cast<uint8_t *>(message.payload.bytes), message.payload.count, true);
    return kIOReturnSuccess;
}

} // namespace

void post_stock_scan_event(void *context, uint32_t type, ByteView payload) noexcept {
    const auto &target = *static_cast<const WclKernelTarget *>(context);
    ScanMessage message{target, type, payload};
    const auto result = native_CommandGate_runAction(target.gate, queue_scan_message,
                                                     &message, nullptr, nullptr, nullptr);
    if (result != kIOReturnSuccess)
        klog("[pectin:wifi] native WCL event gate type=0x%x rc=0x%x\n", type, static_cast<uint32_t>(result));
}

} // namespace pectin::wifi::native
