/* RP1 Synopsys DWC3 / USB 3.0 xHCI Host Controller & Native IOHIDDevice
 * USB Keyboard/Mouse Driver for macOS 27.2.1 on Raspberry Pi 5.
 *
 * Architecture:
 *   - Probes & initializes BOTH RP1 Synopsys DWC3 xHCI 1.1 host controllers:
 *       * xHCI0 @ RP1 BAR1 + 0x200000 (USB 3.0 + USB 2.0 ports)
 *       * xHCI1 @ RP1 BAR1 + 0x300000 (USB 3.0 + USB 2.0 ports)
 *   - Uses BCM2712 PCIe2 hole-free 64 GiB inbound DMA window (0x10_0000_0000 -> Host 0x0)
 *   - Uncached ml_io_map() DMA rings (DCBAA, Command Ring, Event Ring, Transfer Rings,
 *     Device Contexts, Scratchpad Array) -> zero ARM64 64B cache-line false sharing
 *   - Hot-plug enumerates USB HID keyboards, mice, and combo receivers (class 3)
 *   - Publishes native macOS IOHIDDevice subclasses (`PectinUSBHIDDevice`) feeding raw USB
 *     HID Interrupt-IN reports directly into stock Apple IOHIDEventDriver -> WindowServer!
 */

#include "xhci_rp1.hpp"
#include "rp1.hpp"
#include "platform.hpp"
#include "configuration.hpp"
#include "controller.hpp"
#include "dma_pages.hpp"
#include "hid.hpp"
#include "endpoint.hpp"
#include "bulk_storage.hpp"
#include "vma2_kpi.hpp"

namespace pectin::xhci {

namespace {

inline constexpr uint64_t kRp1DmaHiMask   = 0x1000000000ULL; /* RC_BAR4 64 GiB @ 0x10_0000_0000 */
inline constexpr uint32_t kNumControllers = 2u;
inline constexpr uint32_t kMaxSlotsPerHc  = 16u;
inline constexpr uint32_t kMaxHidDevs     = 8u;
inline constexpr uint32_t kHidInstanceSz  = 0x400u;
inline constexpr uint32_t kHidStateOff    = 0x380u;

/* xHCI PORTSC masks (xHCI 1.1 Table 5-26): preserve WOE/WDE/WCE/PIC/PP, never set PED/PR/LWS */
inline constexpr uint32_t kPortScPreserve = 0x0E00C200u;
inline constexpr uint32_t kPortScCsc      = (1u << 17);
inline constexpr uint32_t kPortScPec      = (1u << 18);
inline constexpr uint32_t kPortScPrc      = (1u << 21);
inline constexpr uint32_t kPortScClrChg   = kPortScCsc | kPortScPec | kPortScPrc;

/* xHCI TRB types */
inline constexpr uint32_t kTrbEnableSlot  = 9u;
inline constexpr uint32_t kTrbAddrDev     = 11u;
inline constexpr uint32_t kTrbConfigEp    = 12u;
inline constexpr uint32_t kTrbEvalCtx     = 13u;
inline constexpr uint32_t kTrbXferEvt     = 32u;
inline constexpr uint32_t kTrbCmdCompEvt  = 33u;

enum CommandType : uint32_t { disable_slot = 10 };
enum CompletionCode : uint32_t { success = 1, stalled = 6, short_packet = 13 };

struct HidDeviceCtx {
    bool active;
    uint8_t hc_idx;
    uint8_t port_num;
    uint8_t slot_id;
    uint8_t ep_dci;
    uint16_t vid;
    uint16_t pid;
    char mfg[64];
    char prod[64];
    uint16_t ep_mps;
    uint16_t report_desc_len;
    uint8_t proto; /* 1=keyboard, 2=mouse, 0=generic HID */
    uint8_t tr_pcs;
    uint32_t tr_enq;
    /* Endpoint/topology data kept so the endpoint can be recovered or re-added later. */
    uint8_t if_num;
    uint8_t ep_addr;
    uint8_t ep_ival;   /* bInterval as in the endpoint descriptor */
    uint8_t xhci_ival; /* Endpoint Context Interval (period = 125 us << xhci_ival) */
    uint8_t speed;
    uint8_t root_port; /* 1-based root hub port */
    uint32_t route_str;
    uint32_t tt_word;
    /* Error handling and per-interface delivery statistics. */
    bool needs_recover; /* endpoint Halted: Reset Endpoint + Set TR Dequeue pending (worker) */
    uint8_t last_err_cc;
    uint8_t readd_tries;
    uint32_t reports;
    uint32_t errors;
    uint32_t recovers;
    uint32_t stat_last_reports;
    uint64_t next_recover_us;
    uint64_t next_stat_us;
    DmaPage ep_ring;
    DmaPage report_buf;
    IOMemoryDescriptor *report_md;
    void *iohid_obj;
    uint8_t report_desc[512];
};

struct XhciController {
    bool online;
    uint8_t idx;
    MmioRegion mmio;
    uint32_t op_off;
    uint32_t db_off;
    uint32_t rt_off;
    uint32_t max_slots;
    uint32_t max_ports;
    uint32_t ctx_size; /* 32 or 64 bytes */
    uint32_t cmd_enq;
    uint8_t cmd_pcs;
    uint32_t evt_deq;
    uint8_t evt_ccs;
    IOLock *lock;
    uint8_t port_enumerated[16];
    uint8_t port_slot[16];
    uint8_t slot_parent[kMaxSlotsPerHc + 1u]; /* hub slot a device hangs off (0 = root port) */
    uint8_t slot_live[kMaxSlotsPerHc + 1u];
    IOService *prof_ctrl;                      /* AppleUSBHostController subclass (System Profiler) */
    IOService *slot_dev[kMaxSlotsPerHc + 1u];  /* unregistered IOUSBHostDevice subclass per live slot */
    uint32_t slot_loc_id[kMaxSlotsPerHc + 1u]; /* macOS USB locationID per live slot */

    DmaPage dcbaa;
    DmaPage cmd_ring;
    DmaPage evt_ring;
    DmaPage erst;
    DmaPage scratch_arr;
    DmaPage scratch_bufs[8];
    DmaPage in_ctx;
    DmaPage ctrl_buf;
    DmaPage dev_ctx[kMaxSlotsPerHc + 1u];
    DmaPage ep0_ring[kMaxSlotsPerHc + 1u];
    uint32_t ep0_enq[kMaxSlotsPerHc + 1u];
    uint8_t ep0_pcs[kMaxSlotsPerHc + 1u];
};

inline constexpr uint32_t kMaxBulkDevs = 4u;
inline constexpr uint32_t kMaxBulkXferBytes = 262144u; /* 256 KiB cacheable contiguous DMA buffer */

struct BulkTransportCtx {
    usb_stor::bot::Probe probe;
    bool active;
    uint8_t hc_idx;
    uint8_t slot_id;
    uint8_t in_dci;
    uint8_t out_dci;
    uint8_t in_ep_addr;
    uint8_t out_ep_addr;
    uint8_t if_num; /* bInterfaceNumber of the BOT interface (wIndex of its class requests) */
    uint8_t in_pcs;
    uint8_t out_pcs;
    uint16_t in_mps;
    uint16_t out_mps;
    uint32_t in_enq;
    uint32_t out_enq;
    DmaPage in_ring;
    DmaPage out_ring;
    DmaBuffer xfer_buf;
};

struct UsbDriverState {
    XhciController hc[kNumControllers];
    HidDeviceCtx hid[kMaxHidDevs];
    BulkTransportCtx bulk[kMaxBulkDevs];
    IOService *usb_provider;
    CustomMetaClass prov_meta;
    CustomMetaClass hid_meta;
    uint64_t *hid_vptr;
    bool hid_class_ready;
    /* System Profiler SPUSBHostReporter hierarchy (panic-proof IOService stubs) */
    CustomMetaClass bridge_meta;
    CustomMetaClass ctrl_meta;
    CustomMetaClass dev_meta;
    uint64_t *bridge_vptr;
    uint64_t *ctrl_vptr;
    uint64_t *dev_vptr;
    IOService *usb_bridge;
    const IORegistryPlane *svc_plane;
    const IORegistryPlane *usb_plane;
    bool usb_prof_ready;
};

UsbDriverState *g_usb = nullptr;

inline uint64_t to_rp1_dma(uint64_t host_pa) noexcept {
    return host_pa | kRp1DmaHiMask;
}

inline void zero_uncached_page(uint8_t *nc_va) noexcept {
    if (!nc_va) return;
    auto *p = reinterpret_cast<volatile uint64_t *>(nc_va);
    for (size_t i = 0u; i < kHostPageSize / sizeof(uint64_t); ++i) p[i] = 0ULL;
    __asm__ volatile("dsb st" ::: "memory");
}

DmaMemory<cpu_cache_clean_inv, zero_uncached_page> usb_memory{};

void release_bulk_memory(BulkTransportCtx &device) noexcept {
    device.probe.cancel();
    usb_memory.recycle(device.in_ring);
    usb_memory.recycle(device.out_ring);
    usb_memory.release(device.xfer_buf);
}

/* =========================================================================
 * Native macOS IOHIDDevice Subclass (`PectinUSBHIDDevice`)
 * ========================================================================= */
const OSMetaClass *usb_prov_getMetaClass(const void *) noexcept { return g_usb->prov_meta.as_meta(); }
const OSMetaClass *usb_hid_getMetaClass(const void *) noexcept { return g_usb->hid_meta.as_meta(); }
const OSMetaClass *usb_bridge_getMetaClass(const void *) noexcept { return g_usb->bridge_meta.as_meta(); }
const OSMetaClass *usb_ctrl_getMetaClass(const void *) noexcept { return g_usb->ctrl_meta.as_meta(); }
const OSMetaClass *usb_dev_getMetaClass(const void *) noexcept { return g_usb->dev_meta.as_meta(); }
OSObject *alloc_null(const OSMetaClass *) noexcept { return nullptr; }
void dtor_noop(void *) noexcept {}

inline HidDeviceCtx *hid_ctx_of(const void *self) noexcept {
    return *reinterpret_cast<HidDeviceCtx *const *>(
        static_cast<const uint8_t *>(self) + kHidStateOff);
}

using usb::HidIdentity;

OSObject *hid_property(const char *text) noexcept {
    return text ? kpi_OSString_withCString(text) : nullptr;
}

OSObject *hid_property(uint32_t number) noexcept {
    return kpi_OSNumber_withNumber(number, 32);
}

template<auto Property>
OSObject *hid_query(const void *self) noexcept {
    return hid_property(HidIdentity::from(hid_ctx_of(self)).*Property);
}

IOReturn copy_hid_descriptor(const void *self, IOMemoryDescriptor **result) noexcept {
    const auto *input = hid_ctx_of(self);
    if (!result || !input) return kIOReturnError;
    const auto bytes = input->report_desc_len;
    if (!bytes || bytes > sizeof input->report_desc) return kIOReturnError;
    auto *storage = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, bytes, 1);
    if (!storage) return kIOReturnNoMemory;
    if (auto *address = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(storage)) {
        mem_copy(address, input->report_desc, bytes);
        *result = reinterpret_cast<IOMemoryDescriptor *>(storage);
        return kIOReturnSuccess;
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(storage));
    return kIOReturnNoMemory;
}

void install_hid_queries(uint64_t *table) noexcept {
    set_vslot(table, kpi::kSlotHidNewTransportString, hid_query<&HidIdentity::transport>);
    set_vslot(table, kpi::kSlotHidNewManufacturerString, hid_query<&HidIdentity::manufacturer>);
    set_vslot(table, kpi::kSlotHidNewProductString, hid_query<&HidIdentity::product>);
    set_vslot(table, kpi::kSlotHidNewVendorIDNumber, hid_query<&HidIdentity::vendor_id>);
    set_vslot(table, kpi::kSlotHidNewProductIDNumber, hid_query<&HidIdentity::product_id>);
    set_vslot(table, kpi::kSlotHidNewPrimaryUsageNumber, hid_query<&HidIdentity::usage>);
    set_vslot(table, kpi::kSlotHidNewPrimaryUsagePageNumber, hid_query<&HidIdentity::page>);
    set_vslot(table, kpi::kSlotHidNewReportDescriptor, copy_hid_descriptor);
}

// The host outlives removable devices. Both storage and HID depend on it,
// independently of the optional IOUSB reporting plane.
bool publish_host() noexcept {
    auto *parent=rp1::provider();
    if (!parent) return false;
    auto *mod=kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!mod) return false;
    const bool ready=g_usb->prov_meta.init("PectinRP1USB",&kpi_gMetaClass_IOService,0x180u,alloc_null);
    if (kpi_OSMetaClass_postModLoad(mod) || !ready) return false;
    auto *methods=clone_vtable(kpi_vtable_IOService,kpi::kVtableSlotsIOService);
    auto *prov=static_cast<IOService *>(kpi_IOMallocData(0x180u));
    if (!methods || !prov) return false;
    mem_zero(prov,0x180u);
    set_vslot(methods,kpi::kSlotDtorD1,dtor_noop);
    set_vslot(methods,kpi::kSlotDtorD0,dtor_noop);
    set_vslot(methods,kpi::kSlotGetMetaClass,usb_prov_getMetaClass);
    kpi_IOService_ctor(prov,g_usb->prov_meta.as_meta());
    install_vptr(prov,methods);
    kpi_OSMetaClass_instanceConstructed(g_usb->prov_meta.as_meta());
    if (!kpi_IOService_init(prov,nullptr)) return false;
    kpi_IORegistryEntry_setName(prov,"usb",nullptr);
    kpi_IORegistryEntry_setPropStr(prov,"IOClass","PectinRP1USB");
    if (!kpi_IOService_attach(prov,parent) || !kpi_IOService_start(prov,parent)) return false;
    g_usb->usb_provider=prov;
    kpi_IOService_registerService(prov,0);
    return true;
}

bool ensure_hid_classes() noexcept {
    if (g_usb->hid_class_ready) return true;
    auto *mod=kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    if (!mod) return false;
    const bool ready=g_usb->hid_meta.init("PectinUSBHIDDevice",&kpi_gMetaClass_IOHIDDevice,kHidInstanceSz,alloc_null);
    if (kpi_OSMetaClass_postModLoad(mod) || !ready) return false;
    g_usb->hid_vptr=clone_vtable(kpi_vtable_IOHIDDevice,kpi::kVtableSlotsIOHIDDevice);
    if (!g_usb->hid_vptr) return false;
    set_vslot(g_usb->hid_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_usb->hid_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_usb->hid_vptr, kpi::kSlotGetMetaClass, usb_hid_getMetaClass);
    install_hid_queries(g_usb->hid_vptr);
    g_usb->hid_class_ready = true;
    return true;
}

bool publish_iohid_device(HidDeviceCtx &ctx) noexcept {
    if (!ensure_hid_classes() || !g_usb->usb_provider) return false;
    void *obj = kpi_IOMallocData(kHidInstanceSz);
    if (!obj) return false;
    mem_zero(obj, kHidInstanceSz);
    *reinterpret_cast<HidDeviceCtx **>(static_cast<uint8_t *>(obj) + kHidStateOff) = &ctx;

    kpi_IOHIDDevice_ctor(obj, g_usb->hid_meta.as_meta());
    install_vptr(obj, g_usb->hid_vptr);
    kpi_OSMetaClass_instanceConstructed(g_usb->hid_meta.as_meta());
    if (!kpi_IOHIDDevice_init(obj, nullptr)) return false;

    auto *svc = static_cast<IOService *>(obj);
    const auto identity = HidIdentity::from(&ctx);
    kpi_IORegistryEntry_setName(svc, identity.usage == 2 ? "PectinUSBMouse" : "PectinUSBKeyboard", nullptr);
    kpi_IORegistryEntry_setPropStr(svc, "IOClass", "PectinUSBHIDDevice");
    identity.publish(
        [&](const char *key, const char *value) { kpi_IORegistryEntry_setPropStr(svc, key, value); },
        [&](const char *key, uint32_t value) { kpi_IORegistryEntry_setPropU64(svc, key, value, 32); });
    if (!kpi_IOService_attach(svc, g_usb->usb_provider)) return false;
    if (!kpi_IOHIDDevice_start(obj, g_usb->usb_provider)) return false;
    kpi_IOService_registerService(svc, 0u);
    ctx.iohid_obj = obj;
    klog("[pectin:usb] Published native IOHIDDevice (%s vid=0x%04x pid=0x%04x repDesc=%uB) -> WindowServer!\n",
         ctx.proto == 2u ? "Mouse" : (ctx.proto == 1u ? "Keyboard" : "HID"),
         ctx.vid, ctx.pid, ctx.report_desc_len);
    return true;
}

/* =========================================================================
 * System Profiler (SPUSBHostReporter) IORegistry Hierarchy
 *
 * Safety invariants verified against macOS 27.2.1 (vma2_arm64.img) + dexts:
 *  - PectinRP1USBBridge (AppleARMIODevice subclass) is NEVER registerService()'d:
 *    exists purely as IOService parent so SPUSBHostController shows "Built-in".
 *  - PectinRP1USBXHCI (direct AppleUSBHostController subclass, IOService vtable)
 *    IS registerService()'d so IOServiceMatching("AppleUSBHostController") finds it.
 *    Zero kexts/dexts match AppleUSBHostController; AppleUSBHostPacketFilter
 *    ignores non-{UHCI,OHCI,EHCI,XHCI,VHCI,UserHCI} subclasses; IOService::newUserClient
 *    returns kIOReturnUnsupported.
 *  - PectinRP1USBDevice (IOUSBHostDevice subclass, IOService vtable) is NEVER
 *    registerService()'d: SPUSBHostReporter walks IOUSB plane children directly via
 *    IORegistryEntryGetChildIterator(..., "IOUSB"), so zero USB kexts/dexts can
 *    match or cast our device stubs.
 * ========================================================================= */
bool ensure_usb_profiler_classes() noexcept {
    if (g_usb->usb_prof_ready) return true;
    (void)kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOUSBHostFamily");
    const bool has_armio = (*reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_AppleARMIODevice) != 0ULL);
    const bool has_ctrl = (*reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_AppleUSBHostController) != 0ULL);
    const bool has_dev = (*reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOUSBHostDevice) != 0ULL);
    if (!has_armio || !has_ctrl || !has_dev) {
        klog("[pectin:usb] Profiler classes unavailable (armio=%u ctrl=%u dev=%u)\n",
             has_armio ? 1u : 0u, has_ctrl ? 1u : 0u, has_dev ? 1u : 0u);
        return false;
    }

    auto *host = g_usb->usb_provider;
    g_usb->svc_plane = kpi_IORegistryEntry_getPlane("IOService");
    g_usb->usb_plane = kpi_IORegistryEntry_getPlane("IOUSB");
    if (!g_usb->usb_plane) g_usb->usb_plane = kpi_IORegistryEntry_makePlane("IOUSB");
    if (!host || !g_usb->svc_plane || !g_usb->usb_plane) return false;

    void *mod = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const bool ok1 = g_usb->bridge_meta.init("PectinRP1USBBridge", &kpi_gMetaClass_AppleARMIODevice, 0x180u, alloc_null);
    const bool ok2 = g_usb->ctrl_meta.init("PectinRP1USBXHCI", &kpi_gMetaClass_AppleUSBHostController, 0x180u, alloc_null);
    const bool ok3 = g_usb->dev_meta.init("PectinRP1USBDevice", &kpi_gMetaClass_IOUSBHostDevice, 0x180u, alloc_null);
    if (mod) kpi_OSMetaClass_postModLoad(mod);
    if (!ok1 || !ok2 || !ok3) return false;

    g_usb->bridge_vptr = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    g_usb->ctrl_vptr = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    g_usb->dev_vptr = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    void *bridge_mem = kpi_IOMallocData(0x180u);
    if (!g_usb->bridge_vptr || !g_usb->ctrl_vptr || !g_usb->dev_vptr || !bridge_mem) return false;

    set_vslot(g_usb->bridge_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_usb->bridge_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_usb->bridge_vptr, kpi::kSlotGetMetaClass, usb_bridge_getMetaClass);

    set_vslot(g_usb->ctrl_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_usb->ctrl_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_usb->ctrl_vptr, kpi::kSlotGetMetaClass, usb_ctrl_getMetaClass);

    set_vslot(g_usb->dev_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_usb->dev_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_usb->dev_vptr, kpi::kSlotGetMetaClass, usb_dev_getMetaClass);

    mem_zero(bridge_mem, 0x180u);
    auto *bridge = static_cast<IOService *>(bridge_mem);
    kpi_IOService_ctor(bridge, g_usb->bridge_meta.as_meta());
    install_vptr(bridge, g_usb->bridge_vptr);
    kpi_OSMetaClass_instanceConstructed(g_usb->bridge_meta.as_meta());
    if (!kpi_IOService_init(bridge, nullptr)) return false;
    kpi_IORegistryEntry_setName(bridge, "rp1-usb", nullptr);
    kpi_IORegistryEntry_setPropStr(bridge, "IOClass", "PectinRP1USBBridge");
    if (!kpi_IOService_attach(bridge, host)) return false;
    kpi_IOService_start(bridge, host);
    /* Intentionally NOT calling registerService() on bridge. */
    g_usb->usb_bridge = bridge;
    g_usb->usb_prof_ready = true;
    return true;
}

void publish_usb_controller(XhciController &hc) noexcept {
    if (hc.prof_ctrl || !ensure_usb_profiler_classes() || !g_usb->usb_bridge) return;
    void *mem = kpi_IOMallocData(0x180u);
    if (!mem) return;
    mem_zero(mem, 0x180u);
    auto *ctrl = static_cast<IOService *>(mem);
    kpi_IOService_ctor(ctrl, g_usb->ctrl_meta.as_meta());
    install_vptr(ctrl, g_usb->ctrl_vptr);
    kpi_OSMetaClass_instanceConstructed(g_usb->ctrl_meta.as_meta());
    if (!kpi_IOService_init(ctrl, nullptr)) return;

    const uint32_t loc_id = static_cast<uint32_t>(hc.idx) << 24;
    kpi_IORegistryEntry_setName(ctrl, hc.idx == 0u ? "RP1USBXHCI0" : "RP1USBXHCI1", nullptr);
    kpi_IORegistryEntry_setPropStr(ctrl, "IOClass", "PectinRP1USBXHCI");
    kpi_IORegistryEntry_setPropStr(ctrl, "UsbHostControllerProtocolRevision", "3.0");
    kpi_IORegistryEntry_setPropU64(ctrl, "locationID", loc_id, 32u);
    if (!kpi_IOService_attach(ctrl, g_usb->usb_bridge)) return;
    if (IOService *root = kpi_IORegistryEntry_getRegistryRoot()) {
        (void)kpi_IORegistryEntry_attachToParent(ctrl, root, g_usb->usb_plane);
    }
    kpi_IOService_start(ctrl, g_usb->usb_bridge);
    kpi_IOService_registerService(ctrl, 0u);
    hc.prof_ctrl = ctrl;
    klog("[pectin:usb] Published System Profiler controller PectinRP1USBXHCI%u (loc=0x%08x)\n",
         static_cast<uint32_t>(hc.idx), loc_id);
}

/* =========================================================================
 * xHCI Ring, Command, Control Transfer, and Interrupt-IN Helpers
 * ========================================================================= */
inline uint32_t op_rd32(const XhciController &hc, uint32_t off) noexcept {
    return hc.mmio.rd32(hc.op_off + off);
}
inline void op_wr32(const XhciController &hc, uint32_t off, uint32_t v) noexcept {
    hc.mmio.wr32(hc.op_off + off, v);
}
inline void ring_db(const XhciController &hc, uint32_t slot, uint32_t target) noexcept {
    hc.mmio.wr32(hc.db_off + slot * 4u, target);
}

struct DmaOrder {
    void store() const noexcept { __asm__ volatile("dsb st" ::: "memory"); }
    void load() const noexcept { __asm__ volatile("dsb ld" ::: "memory"); }
};

ring::Writer<DmaOrder> producer(DmaPage &page, uint32_t &index, uint8_t &cycle) noexcept {
    return {reinterpret_cast<Trb *>(page.nc_va), to_rp1_dma(page.pa), index, cycle, {}};
}

bool poll_event(XhciController &hc, Trb &out_evt) noexcept {
    auto *slots = reinterpret_cast<const Trb *>(hc.evt_ring.nc_va);
    if (!ring::consume(slots, hc.evt_deq, hc.evt_ccs, out_evt, DmaOrder{})) return false;
    const uint64_t erdp = to_rp1_dma(hc.evt_ring.pa + static_cast<uint64_t>(hc.evt_deq) * sizeof(Trb));
    host::write_pair(hc.mmio, hc.rt_off + host::interrupter + host::dequeue, erdp | 8); // EHB
    return true;
}

void arm_hid_intr_in(XhciController &hc, HidDeviceCtx &h) noexcept;
inline bool cc_halts_endpoint(uint32_t cc) noexcept;

/* Length of the single Normal TRB armed on a HID interrupt-IN ring (one max packet). */
inline uint32_t hid_xfer_len(const HidDeviceCtx &h) noexcept {
    return (h.ep_mps >= 1u && h.ep_mps <= 64u) ? h.ep_mps : 8u;
}

void dispatch_hid_xfer_event_locked(XhciController &hc, const Trb &ev) noexcept {
    const uint8_t slot_id = static_cast<uint8_t>((ev.ctrl >> 24) & 0xFFu);
    const uint8_t ep_id = static_cast<uint8_t>((ev.ctrl >> 16) & 0x1Fu);
    const uint32_t cc = (ev.status >> 24) & 0xFFu;
    for (uint32_t i = 0; i < kMaxHidDevs; ++i) {
        HidDeviceCtx &h = g_usb->hid[i];
        if (h.active && h.hc_idx == hc.idx && h.slot_id == slot_id && h.ep_dci == ep_id) {
            if (cc == CompletionCode::success || cc == CompletionCode::short_packet) {
                __asm__ volatile("dsb ld" ::: "memory");
                const uint32_t xfer_len = hid_xfer_len(h);
                const uint32_t rem = ev.status & 0xFFFFFFu;
                const uint32_t got = (rem <= xfer_len) ? (xfer_len - rem) : 0u;
                /* A short report must not hand the tail of the previous (longer) one to the HID
                 * parser: report_md always spans one max packet. */
                for (uint32_t b = got; b < xfer_len; ++b) h.report_buf.nc_va[b] = 0u;
                __asm__ volatile("dsb st" ::: "memory");
                ++h.reports;
                if (h.reports == 1u) {
                    const uint8_t *r = h.report_buf.nc_va;
                    klog("[pectin:usb] HIDRX xHCI%u slot=%u if#%u dci=%u first report len=%u: "
                         "%02x %02x %02x %02x %02x %02x %02x %02x\n",
                         static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(h.slot_id),
                         static_cast<uint32_t>(h.if_num), static_cast<uint32_t>(h.ep_dci), got, r[0], r[1],
                         r[2], r[3], r[4], r[5], r[6], r[7]);
                }
                if (h.iohid_obj && h.report_md) {
                    (void)kpi_IOHIDDevice_handleReport(h.iohid_obj, h.report_md, 0u, 0u);
                }
                arm_hid_intr_in(hc, h);
            } else if (cc == 26u || cc == 27u || cc == 28u) {
                /* Stopped: the TD stays on the ring and resumes on the next doorbell. Arming
                 * another TRB here would put two TDs on one report buffer. */
                ring_db(hc, h.slot_id, h.ep_dci);
            } else {
                ++h.errors;
                h.last_err_cc = static_cast<uint8_t>(cc);
                static uint32_t s_hid_err_logs = 0u;
                if (s_hid_err_logs < 32u) {
                    ++s_hid_err_logs;
                    klog("[pectin:usb] HIDERR xHCI%u slot=%u if#%u dci=%u cc=%u rem=%u errs=%u reports=%u%s\n",
                         static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(h.slot_id),
                         static_cast<uint32_t>(h.if_num), static_cast<uint32_t>(h.ep_dci), cc,
                         ev.status & 0xFFFFFFu, h.errors, h.reports,
                         cc_halts_endpoint(cc) ? " -> halted, recovery queued" : "");
                }
                if (cc_halts_endpoint(cc)) {
                    /* A Halted endpoint ignores doorbells until Reset Endpoint (xHCI 1.1 §4.8.3):
                     * re-arming here, as before, left the interface silent for the rest of the
                     * boot. Recovery issues commands, so it runs from the worker loop, never from
                     * inside another command's or transfer's event wait. */
                    h.needs_recover = true;
                } else {
                    arm_hid_intr_in(hc, h);
                }
            }
            return;
        }
    }
}

/* True when a Transfer Event names one of an attached mass-storage device's bulk endpoints. */
bool is_bulk_ep_event(const XhciController &hc, const Trb &ev) noexcept {
    const uint8_t slot_id = static_cast<uint8_t>((ev.ctrl >> 24) & 0xFFu);
    const uint8_t ep_id = static_cast<uint8_t>((ev.ctrl >> 16) & 0x1Fu);
    for (uint32_t i = 0; i < kMaxBulkDevs; ++i) {
        const BulkTransportCtx &b = g_usb->bulk[i];
        if (b.active && b.hc_idx == hc.idx && b.slot_id == slot_id && (b.in_dci == ep_id || b.out_dci == ep_id)) {
            return true;
        }
    }
    return false;
}

/* An event that reached a waiter (or the worker) for a TRB nobody is waiting on. Bounded. */
void log_stale_event(const XhciController &hc, const Trb &ev, const char *where, uint64_t want_trb,
                     uint32_t want_cnt) noexcept {
    static uint32_t s_stale_logs = 0u;
    const uint32_t cc = (ev.status >> 24) & 0xFFu;
    /* Stopped / Stopped - Length Invalid / Stopped - Short Packet: the by-product of our own
     * Stop Endpoint command during a resync, not a stray completion. */
    if (cc == 26u || cc == 27u || cc == 28u) return;
    if (s_stale_logs >= 48u) return;
    ++s_stale_logs;
    klog("[pectin:usb] STALEEV xHCI%u %s type=%u slot=%u ep=%u cc=%u rem=%u trb=0x%llx want=0x%llx(+%u)\n",
         static_cast<uint32_t>(hc.idx), where, (ev.ctrl >> 10) & 0x3Fu, (ev.ctrl >> 24) & 0xFFu,
         (ev.ctrl >> 16) & 0x1Fu, cc, ev.status & 0xFFFFFFu,
         static_cast<unsigned long long>((static_cast<uint64_t>(ev.p1) << 32) | ev.p0),
         static_cast<unsigned long long>(want_trb), want_cnt);
}

enum class EvWait : uint8_t {
    kTimeout,      /* nothing for the awaited TRBs within the bound */
    kMatched,      /* out_evt is the event of trbs[*out_idx] */
    kForeignError, /* the awaited endpoint reported an error on a TRB that is not ours: it has halted */
};

/* Completion codes after which an endpoint is Halted (or in Error) and runs no further TRBs:
 * Data Buffer, Babble, USB Transaction, TRB, Stall, Split Transaction (xHCI 1.1 table 130). */
inline bool cc_halts_endpoint(uint32_t cc) noexcept {
    return cc == 2u || cc == 3u || cc == 4u || cc == 5u || cc == CompletionCode::stalled || cc == 36u;
}

/* Bounded wait for the event that completes one of the caller's own TRBs. An event of the wanted
 * type (and slot/endpoint, when given) is accepted only if its TRB pointer is one of
 * trbs[0..trb_cnt): matching on slot+endpoint alone lets an event left over from an earlier TD or
 * command complete the next one, after which host and device are one transfer apart. Such
 * leftovers are logged and dropped, never reported as a completion.
 * The ring is polled before the deadline is tested, so an event that is already queued when a
 * long HID upcall or a descheduled thread returns is still consumed instead of timing out. */
EvWait wait_event_for(XhciController &hc, uint32_t want_type, uint32_t timeout_ms, Trb &out_evt,
                      const uint64_t *trbs, uint32_t trb_cnt, uint8_t match_slot = 0u, uint8_t match_ep = 0u,
                      uint32_t *out_idx = nullptr) noexcept {
    const uint64_t start = now_usec();
    const uint64_t deadline = start + static_cast<uint64_t>(timeout_ms) * 1000ULL;
    for (;;) {
        Trb ev{};
        if (poll_event(hc, ev)) {
            const uint32_t etype = (ev.ctrl >> 10) & 0x3Fu;
            const uint8_t ev_slot = static_cast<uint8_t>((ev.ctrl >> 24) & 0xFFu);
            const uint8_t ev_ep = static_cast<uint8_t>((ev.ctrl >> 16) & 0x1Fu);
            if (etype == want_type && (match_slot == 0u || ev_slot == match_slot) &&
                (match_ep == 0u || ev_ep == match_ep)) {
                const uint64_t ev_trb = (static_cast<uint64_t>(ev.p1) << 32) | ev.p0;
                for (uint32_t i = 0u; i < trb_cnt; ++i) {
                    if (trbs[i] == ev_trb) {
                        out_evt = ev;
                        if (out_idx) *out_idx = i;
                        return EvWait::kMatched;
                    }
                }
                log_stale_event(hc, ev, "wait", trb_cnt ? trbs[0] : 0ULL, trb_cnt);
                if (etype == kTrbXferEvt && cc_halts_endpoint((ev.status >> 24) & 0xFFu)) {
                    out_evt = ev;
                    return EvWait::kForeignError;
                }
            } else if (etype == kTrbXferEvt) {
                /* Another endpoint's event. HID interrupt-IN goes to its handler; a bulk endpoint
                 * has no waiter but us, so its event is a leftover worth recording. */
                if (is_bulk_ep_event(hc, ev)) {
                    log_stale_event(hc, ev, "other-ep", trb_cnt ? trbs[0] : 0ULL, trb_cnt);
                } else {
                    dispatch_hid_xfer_event_locked(hc, ev);
                }
            }
            /* An event that is not ours never extends the wait: a device or controller that keeps
             * the ring non-empty must not hold the caller (and hc.lock) past its bound. */
            if (now_usec() >= deadline) return EvWait::kTimeout;
            continue;
        }
        const uint64_t now = now_usec();
        if (now >= deadline) return EvWait::kTimeout;
        const uint64_t elapsed = now - start;
        if (elapsed < 250ULL) {
            __asm__ volatile("yield" ::: "memory");
        } else if (elapsed < 2000ULL) {
            udelay(5u);
        } else {
            udelay(50u);
        }
    }
}

bool submit_cmd(XhciController &hc, uint32_t p0, uint32_t p1, uint32_t status, uint32_t ctrl,
                Trb &out_comp) noexcept {
    auto commands = producer(hc.cmd_ring, hc.cmd_enq, hc.cmd_pcs);
    const auto cmd_trb = commands.append({p0, p1, status, ctrl});
    ring_db(hc, 0u, 0u);
    /* A completion that arrives after its own 250 ms bound must not answer the next command. */
    if (wait_event_for(hc, kTrbCmdCompEvt, 250u, out_comp, &cmd_trb, 1u) != EvWait::kMatched) return false;
    const uint32_t cc = (out_comp.status >> 24) & 0xFFu;
    return cc == 1u; /* Success */
}

EndpointState endpoint_state(const XhciController &hc, uint8_t slot, uint8_t id) noexcept {
    if (!slot || slot > kMaxSlotsPerHc || !id || id > 31 || !hc.dev_ctx[slot].nc_va)
        return EndpointState::Disabled;
    DmaOrder{}.load();
    const auto *context = hc.dev_ctx[slot].nc_va + id * hc.ctx_size;
    return static_cast<EndpointState>(*reinterpret_cast<const volatile uint32_t *>(context) & 7);
}

Endpoint::Outcome discard_locked(XhciController &hc, Endpoint ep) noexcept {
    return ep.discard([&] { return endpoint_state(hc, ep.slot, ep.id); },
                      [&](ring::Descriptor cmd) {
                          Trb completion{};
                          return submit_cmd(hc, cmd.low, cmd.high, cmd.length, cmd.flags, completion);
                      });
}

void recover_ep0_locked(XhciController &hc, uint8_t slot) noexcept {
    // Restore the control pipe before the next request, including class resets.
    (void)discard_locked(hc, {slot, 1, to_rp1_dma(hc.ep0_ring[slot].pa),
                              hc.ep0_enq[slot], hc.ep0_pcs[slot]});
}

bool usb_control_xfer(XhciController &hc, uint8_t slot_id,
                      uint8_t bmReq, uint8_t bReq, uint16_t wVal, uint16_t wIdx,
                      uint16_t wLen, uint8_t *out_data, uint32_t *out_got) noexcept {
    auto ep = producer(hc.ep0_ring[slot_id], hc.ep0_enq[slot_id], hc.ep0_pcs[slot_id]);
    const ring::Control request{bmReq, bReq, wVal, wIdx, wLen};
    const bool dir_in = request.incoming();
    uint64_t td_trbs[3]{};
    uint32_t td_cnt = 0;
    td_trbs[td_cnt++] = ep.append(request.begin());
    if (wLen) {
        if (!dir_in && out_data) {
            mem_copy(hc.ctrl_buf.nc_va, out_data, wLen);
            DmaOrder{}.store();
        }
        td_trbs[td_cnt++] = ep.append(request.payload(to_rp1_dma(hc.ctrl_buf.pa)));
    }
    td_trbs[td_cnt++] = ep.append(request.finish());
    ring_db(hc, slot_id, 1u); /* EP0 DCI = 1 */

    Trb ev{};
    uint32_t ev_idx = 0u;
    EvWait waited = wait_event_for(hc, kTrbXferEvt, 300u, ev, td_trbs, td_cnt, slot_id, 1u, &ev_idx);
    /* Residue of the data stage. The Status TRB's own event always carries 0, so when the short
     * data stage is reported on the Data TRB its residue is taken from that event. */
    uint32_t data_rem = 0u;
    if (waited == EvWait::kMatched && ((ev.status >> 24) & 0xFFu) == 13u && ev_idx + 1u < td_cnt) {
        /* Short data stage reported on the Data TRB: the Status stage still completes with its
         * own event, which must not be left on the ring for the next request. */
        data_rem = ev.status & 0xFFFFFFu;
        waited = wait_event_for(hc, kTrbXferEvt, 300u, ev, &td_trbs[td_cnt - 1u], 1u, slot_id, 1u);
    } else if (waited == EvWait::kMatched) {
        data_rem = ev.status & 0xFFFFFFu;
    }
    const uint32_t ev_cc = (waited == EvWait::kTimeout) ? 0u : ((ev.status >> 24) & 0xFFu);
    if (waited != EvWait::kMatched || (ev_cc != 1u && ev_cc != 13u)) {
        recover_ep0_locked(hc, slot_id);
        static uint32_t s_ctrl_fail_logs = 0u;
        if (s_ctrl_fail_logs < 32u) {
            ++s_ctrl_fail_logs;
            uint32_t psc[3]{};
            for (uint32_t p = 0u; p < 3u && p < hc.max_ports; ++p) psc[p] = op_rd32(hc, host::port(p));
            klog("[pectin:usb] CTRLFAIL xHCI%u slot=%u req=0x%02x/0x%02x wIdx=%u %s cc=%u portsc=%08x/%08x/%08x\n",
                 static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(slot_id), static_cast<uint32_t>(bmReq),
                 static_cast<uint32_t>(bReq), static_cast<uint32_t>(wIdx),
                 (waited == EvWait::kTimeout) ? "TIMEOUT" : "ERROR", ev_cc, psc[0], psc[1], psc[2]);
        }
        return false;
    }
    if (wLen > 0u && dir_in && out_data) {
        __asm__ volatile("dsb ld" ::: "memory");
        const uint32_t rem = data_rem;
        const uint32_t got = (rem <= wLen) ? (wLen - rem) : wLen;
        mem_copy(out_data, hc.ctrl_buf.nc_va, got);
        if (out_got) *out_got = got;
    } else if (out_got) {
        *out_got = wLen;
    }
    return true;
}

void arm_hid_intr_in(XhciController &hc, HidDeviceCtx &h) noexcept {
    auto ep = producer(h.ep_ring, h.tr_enq, h.tr_pcs);
    ep.append(ring::Descriptor::address(to_rp1_dma(h.report_buf.pa), hid_xfer_len(h),
                                        ring::normal | ring::notify | ring::report_short));
    ring_db(hc, h.slot_id, h.ep_dci);
}

/* Highest DCI that any configured endpoint of this slot uses, and at least `floor`. Every
 * Configure Endpoint here sets A0, so its Slot Context's Context Entries replaces the slot's
 * value: it must cover all enabled endpoints, not just the one being added (xHCI 1.1 §6.2.2),
 * or a later interface with a lower endpoint number would cut off an earlier one. */
uint8_t slot_max_dci(const XhciController &hc, uint8_t slot_id, uint8_t floor) noexcept {
    uint8_t m = floor;
    for (uint32_t i = 0; i < kMaxHidDevs; ++i) {
        const HidDeviceCtx &o = g_usb->hid[i];
        if (o.active && o.hc_idx == hc.idx && o.slot_id == slot_id && o.ep_dci > m) m = o.ep_dci;
    }
    for (uint32_t i = 0; i < kMaxBulkDevs; ++i) {
        const BulkTransportCtx &b = g_usb->bulk[i];
        if (!b.active || b.hc_idx != hc.idx || b.slot_id != slot_id) continue;
        if (b.in_dci > m) m = b.in_dci;
        if (b.out_dci > m) m = b.out_dci;
    }
    return m;
}

/* Output Endpoint Context state of a HID endpoint: 0 Disabled, 1 Running, 2 Halted, 3 Stopped,
 * 4 Error (xHCI 1.1 table 60). */
uint32_t hid_ep_state(const XhciController &hc, const HidDeviceCtx &h) noexcept {
    return static_cast<uint32_t>(endpoint_state(hc, h.slot_id, h.ep_dci));
}

/* Configure Endpoint that adds the HID interrupt-IN endpoint, its ring starting at tr_enq/tr_pcs
 * (a fresh ring: enq 0, cycle 1). Logged either way: the next boot shows each interface's DCI,
 * interval and Context Entries. */
InputContext begin_endpoints(XhciController &hc, unsigned entries, unsigned port, unsigned speed,
                             uint32_t path, uint32_t translator) noexcept {
    mem_zero(hc.in_ctx.nc_va, 2048);
    InputContext ctx{reinterpret_cast<volatile uint32_t *>(hc.in_ctx.nc_va), hc.ctx_size / 4u};
    ctx.route(entries, port, speed, path, translator);
    return ctx;
}

bool commit_context(XhciController &hc, unsigned slot, uint32_t type, Trb &completion) noexcept {
    DmaOrder{}.store();
    const auto dma = to_rp1_dma(hc.in_ctx.pa);
    return submit_cmd(hc, uint32_t(dma), uint32_t(dma >> 32), 0,
                      (type << 10) | (slot << 24), completion);
}

bool configure_hid_ep_locked(XhciController &hc, HidDeviceCtx &h, const char *why, bool drop_first = false) noexcept {
    const auto ctx_entries = slot_max_dci(hc, h.slot_id, h.ep_dci);
    auto ctx = begin_endpoints(hc, ctx_entries, h.root_port, h.speed, h.route_str, h.tt_word);
    ctx.endpoint(h.ep_dci, 7, to_rp1_dma(h.ep_ring.pa), h.ep_mps, 0, h.xhci_ival, h.tr_pcs, drop_first);
    Trb comp{};
    const bool ok = commit_context(hc, h.slot_id, kTrbConfigEp, comp);
    klog("[pectin:usb] HIDEP xHCI%u slot=%u if#%u proto=%u ep=0x%02x dci=%u mps=%u bInterval=%u speed=%u "
         "-> ival=%u (%u us) ctxEntries=%u %s: %s cc=%u state=%u\n",
         static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(h.slot_id), static_cast<uint32_t>(h.if_num),
         static_cast<uint32_t>(h.proto), static_cast<uint32_t>(h.ep_addr), static_cast<uint32_t>(h.ep_dci),
         static_cast<uint32_t>(h.ep_mps), static_cast<uint32_t>(h.ep_ival), static_cast<uint32_t>(h.speed),
         static_cast<uint32_t>(h.xhci_ival), 125u << h.xhci_ival, static_cast<uint32_t>(ctx_entries), why,
         ok ? "ok" : "FAILED", (comp.status >> 24) & 0xFFu, hid_ep_state(hc, h));
    return ok;
}

void recover_hid_ep_locked(XhciController &hc, HidDeviceCtx &h) noexcept {
    h.needs_recover = false;
    ++h.recovers;
    const auto recovery = discard_locked(hc, {h.slot_id, h.ep_dci, to_rp1_dma(h.ep_ring.pa),
                                               h.tr_enq, h.tr_pcs});
    const bool was_halted = recovery.toggleReset;
    const bool deq_ok = recovery.positioned;
    bool clear_ok = true;
    if (was_halted && h.active) {
        clear_ok = usb_control_xfer(hc, h.slot_id, 0x02u, 0x01u, 0u, h.ep_addr, 0u, nullptr, nullptr);
    }
    static uint32_t s_recover_logs = 0u;
    if (s_recover_logs < 24u) {
        ++s_recover_logs;
        klog("[pectin:usb] HIDRECOVER xHCI%u slot=%u if#%u dci=%u lastcc=%u n=%u resetEp=%u setDeq=%u clearHalt=%u "
             "state=%u\n",
             static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(h.slot_id), static_cast<uint32_t>(h.if_num),
             static_cast<uint32_t>(h.ep_dci), static_cast<uint32_t>(h.last_err_cc), h.recovers,
             was_halted ? 1u : 0u, deq_ok ? 1u : 0u, clear_ok ? 1u : 0u, hid_ep_state(hc, h));
    }
    if (h.active && deq_ok) arm_hid_intr_in(hc, h);
    else if (h.active) h.needs_recover = true;
}

/* Per-controller HID health check, from the worker loop every ~256 ms:
 *  - runs queued recoveries (rate-limited to one per endpoint per 250 ms);
 *  - catches an endpoint whose context says Halted/Error although no error event reached us,
 *    a Stopped endpoint (doorbell), and a Disabled one (re-added, at most 3 times);
 *  - logs per-interface delivery counts: 5 s after arming, then every 10 s while they change
 *    (plus the first three periods), from a fixed line budget. */
void hid_watchdog_locked(XhciController &hc) noexcept {
    const uint64_t now = now_usec();
    static uint32_t s_wd_logs = 0u;
    static uint32_t s_stat_logs = 0u;
    for (uint32_t i = 0; i < kMaxHidDevs; ++i) {
        HidDeviceCtx &h = g_usb->hid[i];
        if (!h.active || h.hc_idx != hc.idx) continue;
        const uint32_t st = hid_ep_state(hc, h);
        if (!h.needs_recover && (st == 2u || st == 4u)) {
            if (s_wd_logs < 16u) {
                ++s_wd_logs;
                klog("[pectin:usb] HIDWD xHCI%u slot=%u if#%u dci=%u context state=%u without an error event\n",
                     static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(h.slot_id),
                     static_cast<uint32_t>(h.if_num), static_cast<uint32_t>(h.ep_dci), st);
            }
            h.needs_recover = true;
        } else if (st == 3u) {
            ring_db(hc, h.slot_id, h.ep_dci);
        } else if (st == 0u && h.readd_tries < 3u) {
            ++h.readd_tries;
            if (s_wd_logs < 16u) {
                ++s_wd_logs;
                klog("[pectin:usb] HIDWD xHCI%u slot=%u if#%u dci=%u endpoint DISABLED in device context: re-adding\n",
                     static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(h.slot_id),
                     static_cast<uint32_t>(h.if_num), static_cast<uint32_t>(h.ep_dci));
            }
            mem_zero(h.ep_ring.nc_va, ring_size * sizeof(Trb));
            h.tr_enq = 0u;
            h.tr_pcs = 1u;
            __asm__ volatile("dsb st" ::: "memory");
            if (configure_hid_ep_locked(hc, h, "re-add", true) && h.active) {
                /* The re-added endpoint starts at DATA0: bring the device side there too. */
                (void)usb_control_xfer(hc, h.slot_id, 0x02u, 0x01u, 0u, h.ep_addr, 0u, nullptr, nullptr);
                if (h.active) arm_hid_intr_in(hc, h);
            }
        }
        if (h.active && h.needs_recover && now >= h.next_recover_us) {
            h.next_recover_us = now + 250000ULL;
            recover_hid_ep_locked(hc, h);
        }
        if (h.active && h.next_stat_us != 0u && now >= h.next_stat_us) {
            h.next_stat_us = now + 10000000ULL;
            const bool changed = (h.reports != h.stat_last_reports);
            if (s_stat_logs < 96u && (changed || s_stat_logs < 9u)) {
                ++s_stat_logs;
                klog("[pectin:usb] HIDSTAT xHCI%u slot=%u if#%u proto=%u dci=%u reports=%u (+%u) errs=%u lastcc=%u "
                     "recov=%u state=%u enq=%u\n",
                     static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(h.slot_id),
                     static_cast<uint32_t>(h.if_num), static_cast<uint32_t>(h.proto),
                     static_cast<uint32_t>(h.ep_dci), h.reports, h.reports - h.stat_last_reports, h.errors,
                     static_cast<uint32_t>(h.last_err_cc), h.recovers, hid_ep_state(hc, h), h.tr_enq);
            }
            h.stat_last_reports = h.reports;
        }
    }
}

Endpoint::Outcome resync_bulk_ep_locked(XhciController &hc, const BulkTransportCtx &b, bool input) noexcept {
    const auto &ring = input ? b.in_ring : b.out_ring;
    return discard_locked(hc, {b.slot_id, input ? b.in_dci : b.out_dci, to_rp1_dma(ring.pa),
                               input ? b.in_enq : b.out_enq, input ? b.in_pcs : b.out_pcs});
}

// The address of a bulk context survives removal and can move to another
// controller. Consult the old attachment before dereferencing that address.
BulkTransportCtx *connected_transport(const usb_stor::BulkDeviceConfig &port) noexcept {
    if (!port.connected()) return nullptr;
    auto *b = static_cast<BulkTransportCtx *>(port.transport_ctx);
    return b && b->active && b->hc_idx == port.hc_idx && b->slot_id == port.slot_id ? b : nullptr;
}

bool xhci_bulk_xfer(const usb_stor::BulkDeviceConfig &port, bool dir_in, void *buf, uint32_t len, uint32_t *got_out) noexcept {
    if (!g_usb || port.hc_idx >= kNumControllers) return false;
    XhciController &hc = g_usb->hc[port.hc_idx];
    if (!hc.online) return false;
    platform::ScopedIoLock guard(hc.lock);
    auto *b = connected_transport(port);
    if (!b || !b->xfer_buf.va || len > b->xfer_buf.size) return false;

    DmaPage &ring_pg = dir_in ? b->in_ring : b->out_ring;
    uint32_t &enq = dir_in ? b->in_enq : b->out_enq;
    uint8_t &pcs = dir_in ? b->in_pcs : b->out_pcs;
    const uint8_t dci = dir_in ? b->in_dci : b->out_dci;
    const uint32_t mps = dir_in ? (b->in_mps ? b->in_mps : 512u) : (b->out_mps ? b->out_mps : 512u);

    if (len > 0u) {
        if (!dir_in && buf) mem_copy(b->xfer_buf.va, buf, len);
        /* Clean (TX) or clean+invalidate (RX, preventing dirty writeback over incoming DMA). */
        cpu_cache_clean_inv(b->xfer_buf.va, len);
    }

    auto ep = producer(ring_pg, enq, pcs);
    ring::Bulk transfer;
    if (!transfer.submit(ep, to_rp1_dma(b->xfer_buf.pa), len, mps)) return false;
    ring_db(hc, b->slot_id, dci);

    Trb ev{};
    uint32_t match_idx = 0u;
    /* Bring-up diagnostics (local build, not upstream), bounded. */
    static uint32_t s_bulk_fail_logs = 0u;
    const EvWait waited =
        wait_event_for(hc, kTrbXferEvt, 5000u, ev, transfer.addresses, transfer.count, b->slot_id, dci, &match_idx);
    if (waited == EvWait::kTimeout) {
        /* Timed out: the TD is still owned by the controller. Stop the endpoint and move the
         * dequeue pointer past it before xfer_buf is reused for the next transfer. */
        (void)resync_bulk_ep_locked(hc, *b, dir_in);
        if (s_bulk_fail_logs < 48u) {
            ++s_bulk_fail_logs;
            klog("[pectin:usb] BULKFAIL xHCI%u slot=%u %s len=%u TIMEOUT 5000ms\n", static_cast<uint32_t>(hc.idx),
                 static_cast<uint32_t>(b->slot_id), dir_in ? "IN" : "OUT", len);
        }
        return false;
    }
    const uint32_t cc = (ev.status >> 24) & 0xFFu;
    if (waited == EvWait::kForeignError || (cc != CompletionCode::success && cc != CompletionCode::short_packet)) {
        /* The endpoint is halted, either on this TD or (foreign) on a TRB of no current TD: the
         * caller's stall recovery resets it and skips whatever is still queued. */
        if (s_bulk_fail_logs < 48u) {
            ++s_bulk_fail_logs;
            klog("[pectin:usb] BULKFAIL xHCI%u slot=%u %s len=%u cc=%u rem=%u%s\n", static_cast<uint32_t>(hc.idx),
                 static_cast<uint32_t>(b->slot_id), dir_in ? "IN" : "OUT", len, cc, ev.status & 0xFFFFFFu,
                 (waited == EvWait::kForeignError) ? " foreign-trb" : "");
        }
        return false;
    }

    const auto got = transfer.completed(match_idx, ev.status & 0xFFFFFFu);

    /* Per xHCI 1.1 §4.10.1.1: a mid-TD Short Packet with ISP=1 emits a second Transfer Event when
     * the controller skips to the final IOC=1 TRB. Drain it so no stale event remains on the ring. */
    if (cc == CompletionCode::short_packet && match_idx + 1u < transfer.count) {
        Trb ev_tail{};
        if (wait_event_for(hc, kTrbXferEvt, 500u, ev_tail, &transfer.addresses[transfer.count - 1u], 1u, b->slot_id, dci) !=
            EvWait::kMatched) {
            (void)resync_bulk_ep_locked(hc, *b, dir_in);
        }
    }

    if (dir_in && got > 0u && buf) {
        cpu_cache_clean_inv(b->xfer_buf.va, got);
        mem_copy(buf, b->xfer_buf.va, got);
    }
    if (got_out) *got_out = got;
    return true;
}

bool xhci_recover_bulk_stall(const usb_stor::BulkDeviceConfig &port, bool dir_in) noexcept {
    if (!g_usb || port.hc_idx >= kNumControllers) return false;
    XhciController &hc = g_usb->hc[port.hc_idx];
    if (!hc.online) return false;
    platform::ScopedIoLock guard(hc.lock);
    auto *b = connected_transport(port);
    if (!b) return false;

    const uint8_t ep_addr = dir_in ? b->in_ep_addr : b->out_ep_addr;
    const auto recovery = resync_bulk_ep_locked(hc, *b, dir_in);
    const bool cleared = !recovery.toggleReset ||
        usb_control_xfer(hc, b->slot_id, 0x02u, 0x01u, 0u, ep_addr, 0u, nullptr, nullptr);
    return recovery.positioned && cleared;
}

/* BOT Reset Recovery (USB MSC BOT 1.0 §5.3.4): Bulk-Only Mass Storage Reset, then bring both bulk
 * endpoints back to a known state. The class reset does not touch the endpoints' halt state or
 * sequence numbers, and CLEAR_FEATURE(ENDPOINT_HALT) resets the device-side sequence number, so
 * it is sent only for an endpoint the host had Halted (Reset Endpoint resets the host side to
 * match); clearing a non-halted endpoint would leave host and device sequence numbers apart.
 * Every step is a bounded command/control wait. */
bool xhci_bot_reset_recovery(const usb_stor::BulkDeviceConfig &port) noexcept {
    if (!g_usb || port.hc_idx >= kNumControllers) return false;
    XhciController &hc = g_usb->hc[port.hc_idx];
    if (!hc.online) return false;
    platform::ScopedIoLock guard(hc.lock);
    auto *b = connected_transport(port);
    if (!b) return false;

    /* Skip whatever the failed command left on the rings before talking to the device again. */
    const bool in_halted = resync_bulk_ep_locked(hc, *b, true).toggleReset;
    const bool out_halted = resync_bulk_ep_locked(hc, *b, false).toggleReset;
    const bool reset_ok = usb_control_xfer(hc, b->slot_id, 0x21u, 0xFFu, 0u, b->if_num, 0u, nullptr, nullptr);
    bool in_clear_ok = true;
    bool out_clear_ok = true;
    if (in_halted) {
        in_clear_ok = usb_control_xfer(hc, b->slot_id, 0x02u, 0x01u, 0u, b->in_ep_addr, 0u, nullptr, nullptr);
    }
    if (out_halted) {
        out_clear_ok = usb_control_xfer(hc, b->slot_id, 0x02u, 0x01u, 0u, b->out_ep_addr, 0u, nullptr, nullptr);
    }

    static uint32_t s_reset_logs = 0u;
    if (s_reset_logs < 48u) {
        ++s_reset_logs;
        klog("[pectin:usb] BOTRESET xHCI%u slot=%u if=%u reset=%u in_halted=%u(clear=%u) out_halted=%u(clear=%u)\n",
             static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(b->slot_id), static_cast<uint32_t>(b->if_num),
             reset_ok ? 1u : 0u, in_halted ? 1u : 0u, in_clear_ok ? 1u : 0u, out_halted ? 1u : 0u,
             out_clear_ok ? 1u : 0u);
    }
    return reset_ok;
}

void enumerate_device_locked(XhciController &hc, uint32_t root_port_idx, uint32_t speed, uint32_t route_str,
                             uint8_t parent_hub_slot, uint8_t parent_hub_port) noexcept;

void configure_and_scan_hub_locked(XhciController &hc, uint8_t hub_slot, uint32_t root_port_idx,
                                   uint32_t speed, uint32_t parent_route) noexcept {
    uint8_t hd[16]{};
    uint32_t got = 0u;
    const uint16_t desc_val = (speed >= 4u) ? 0x2A00u : 0x2900u;
    if (!usb_control_xfer(hc, hub_slot, 0xA0u, 6u, desc_val, 0u, 9u, hd, &got) || got < 7u) return;
    const uint8_t nports = hd[2] > 15u ? 15u : hd[2];
    const uint32_t pwr_ms = static_cast<uint32_t>(hd[5]) * 2u + 20u;

    /* Mark slot as a Hub via xHCI EVALUATE_CONTEXT (Hub=1, Number of Ports=nports) */
    const uint32_t cs = hc.ctx_size;
    mem_zero(hc.in_ctx.nc_va, 512u);
    auto *icc = reinterpret_cast<volatile uint32_t *>(hc.in_ctx.nc_va + 0u * cs);
    auto *slot = reinterpret_cast<volatile uint32_t *>(hc.in_ctx.nc_va + 1u * cs);
    icc[1] = 0x01u; /* Evaluate Slot Context */
    slot[0] = (1u << 27) | (1u << 26) /* Hub=1 */ | (speed << 20) | (parent_route & 0xFFFFFu);
    slot[1] = ((root_port_idx + 1u) << 16) | (static_cast<uint32_t>(nports) << 24);
    __asm__ volatile("dsb st" ::: "memory");
    Trb comp{};
    const uint64_t in_dma = to_rp1_dma(hc.in_ctx.pa);
    (void)submit_cmd(hc, static_cast<uint32_t>(in_dma & 0xFFFFFFFFULL), static_cast<uint32_t>(in_dma >> 32),
                     0u, (kTrbEvalCtx << 10) | (static_cast<uint32_t>(hub_slot) << 24), comp);

    for (uint8_t p = 1u; p <= nports; ++p) {
        (void)usb_control_xfer(hc, hub_slot, 0x23u, 3u, usb::PortFeature::power, p, 0u, nullptr, nullptr);
    }
    udelay(pwr_ms * 1000u);

    uint32_t enumerated = 0u;
    for (uint8_t p = 1u; p <= nports; ++p) {
        uint8_t pst[4]{};
        if (!usb_control_xfer(hc, hub_slot, 0xA3u, 0u, 0u, p, 4u, pst, &got) || got < 4u) continue;
        uint16_t st = static_cast<uint16_t>(pst[0] | (pst[1] << 8));
        if (!usb::Port{st}.connected()) continue;

        /* Reset downstream hub port and enumerate attached device (tier 1 behind root hub) */
        (void)usb_control_xfer(hc, hub_slot, 0x23u, 3u, usb::PortFeature::reset, p, 0u, nullptr, nullptr);
        udelay(60000u);
        (void)usb_control_xfer(hc, hub_slot, 0x23u, 1u, usb::PortFeature::reset_changed, p, 0u, nullptr, nullptr);
        (void)usb_control_xfer(hc, hub_slot, 0x23u, 1u, usb::PortFeature::connection_changed, p, 0u, nullptr, nullptr);
        if (!usb_control_xfer(hc, hub_slot, 0xA3u, 0u, 0u, p, 4u, pst, &got) || got < 4u) continue;
        st = static_cast<uint16_t>(pst[0] | (pst[1] << 8));
        const usb::Port port{st};
        if (!port.enabled()) continue;
        const uint32_t dev_speed = port.speed_id(speed);
        if (parent_route == 0u && p <= 15u) {
            enumerate_device_locked(hc, root_port_idx, dev_speed, static_cast<uint32_t>(p), hub_slot, p);
            ++enumerated;
        }
    }
    klog("[pectin:usb] Hub xHCI%u slot=%u: %u downstream port(s), %u device(s) enumerated\n", hc.idx, hub_slot,
         nports, enumerated);
}

void teardown_slot_locked(XhciController &hc, uint8_t slot_id, uint32_t depth = 0u) noexcept {
    if (slot_id == 0u || slot_id > kMaxSlotsPerHc || !hc.slot_live[slot_id]) return;
    hc.slot_live[slot_id] = 0u;
    const uint8_t parent_hub = hc.slot_parent[slot_id];
    /* Devices behind a hub have their own slots: tear those down first (max 5 hub tiers). */
    if (depth < 5u) {
        for (uint32_t s = 1u; s <= kMaxSlotsPerHc; ++s) {
            if (hc.slot_live[s] && hc.slot_parent[s] == slot_id) {
                teardown_slot_locked(hc, static_cast<uint8_t>(s), depth + 1u);
            }
        }
    }
    hc.slot_parent[slot_id] = 0u;

    if (hc.slot_dev[slot_id]) {
        IOService *dev = hc.slot_dev[slot_id];
        hc.slot_dev[slot_id] = nullptr;
        hc.slot_loc_id[slot_id] = 0u;
        IOService *parent = (parent_hub != 0u && parent_hub <= kMaxSlotsPerHc && hc.slot_dev[parent_hub])
                                ? hc.slot_dev[parent_hub]
                                : hc.prof_ctrl;
        if (parent && g_usb->usb_plane) {
            kpi_IORegistryEntry_detachFromParent(dev, parent, g_usb->usb_plane);
        }
        if (parent && g_usb->svc_plane) {
            kpi_IORegistryEntry_detachFromParent(dev, parent, g_usb->svc_plane);
        }
    }

    usb_stor::detach_slot(hc.idx, slot_id);
    bool hid_dead[kMaxHidDevs]{};
    for (uint32_t i = 0; i < kMaxHidDevs; ++i) {
        HidDeviceCtx &h = g_usb->hid[i];
        if (h.active && h.hc_idx == hc.idx && h.slot_id == slot_id) {
            h.active = false;
            hid_dead[i] = true;
            if (h.iohid_obj) {
                kpi_IOService_terminate(static_cast<IOService *>(h.iohid_obj), 0u);
                h.iohid_obj = nullptr;
            }
            if (h.report_md) {
                kpi_OSObject_release(reinterpret_cast<const OSObject *>(h.report_md));
                h.report_md = nullptr;
            }
        }
    }
    bool bulk_dead[kMaxBulkDevs]{};
    for (uint32_t i = 0; i < kMaxBulkDevs; ++i) {
        BulkTransportCtx &b = g_usb->bulk[i];
        if (b.active && b.hc_idx == hc.idx && b.slot_id == slot_id) {
            b.active = false;
            bulk_dead[i] = true;
        }
    }
    /* Issue Disable Slot and clear DCBAA BEFORE releasing/recycling any endpoint rings
     * or transfer buffers so xHCI cannot DMA into recycled memory. */
    Trb comp{};
    (void)submit_cmd(hc, 0u, 0u, 0u, (CommandType::disable_slot << 10) | (static_cast<uint32_t>(slot_id) << 24),
                     comp);
    auto *dcbaa = reinterpret_cast<volatile uint64_t *>(hc.dcbaa.nc_va);
    dcbaa[slot_id] = 0ULL;
    __asm__ volatile("dsb st" ::: "memory");
    for (uint32_t i = 0; i < kMaxHidDevs; ++i) {
        if (!hid_dead[i]) continue;
        HidDeviceCtx &h = g_usb->hid[i];
        usb_memory.recycle(h.ep_ring);
        usb_memory.retire_report(h.report_buf);
    }
    for (uint32_t i = 0; i < kMaxBulkDevs; ++i) {
        if (!bulk_dead[i]) continue;
        release_bulk_memory(g_usb->bulk[i]);
    }
    usb_memory.recycle(hc.dev_ctx[slot_id]);
    usb_memory.recycle(hc.ep0_ring[slot_id]);
}

void teardown_port_slot_locked(XhciController &hc, uint32_t port_idx) noexcept {
    const uint8_t slot_id = hc.port_slot[port_idx];
    hc.port_slot[port_idx] = 0u;
    teardown_slot_locked(hc, slot_id);
}

/* Many Linux configfs HID keyboard gadgets encode the 6-key array's
 * Logical Maximum as 1-byte `25 e7` (-25 signed per USB HID 1.11 §6.2.2.7) instead of 2-byte
 * `26 e7 00` (+231). macOS IOHIDElementPrivate::processReport sign-extends whenever
 * logicalMax < 0, turning array keycodes >= 0x80 negative. Rewrite the exact pattern
 * `15 00 25 <hi> 05 07 19 00 29 <hi>` (hi >= 0x80) to `15 00 26 <hi> 00 ...`. */
bool fixup_kbd_report_desc(uint8_t *desc, uint16_t &len, uint16_t cap) noexcept {
    if (len < 10u || len >= cap) return false;
    for (uint16_t i = 0u; i + 10u <= len; ++i) {
        const uint8_t hi = desc[i + 3u];
        if (hi >= 0x80u && desc[i] == 0x15u && desc[i + 1u] == 0x00u && desc[i + 2u] == 0x25u &&
            desc[i + 4u] == 0x05u && desc[i + 5u] == 0x07u && desc[i + 6u] == 0x19u &&
            desc[i + 7u] == 0x00u && desc[i + 8u] == 0x29u && desc[i + 9u] == hi) {
            for (uint16_t j = len; j > i + 4u; --j) {
                desc[j] = desc[j - 1u];
            }
            desc[i + 2u] = 0x26u;
            desc[i + 4u] = 0x00u;
            ++len;
            return true;
        }
    }
    return false;
}

void publish_usb_device_locked(XhciController &hc, uint8_t slot_id, uint32_t port_idx, uint32_t speed,
                               uint8_t parent_hub_slot, uint8_t parent_hub_port,
                               const uint8_t *dev_desc, uint32_t max_power_ma,
                               const char *mfg, const char *prod, const char *ser) noexcept {
    if (!g_usb->usb_prof_ready || !hc.prof_ctrl || slot_id == 0u || slot_id > kMaxSlotsPerHc) return;
    if (hc.slot_dev[slot_id]) return;

    const uint16_t vid = static_cast<uint16_t>(dev_desc[8] | (static_cast<uint16_t>(dev_desc[9]) << 8));
    const uint16_t pid = static_cast<uint16_t>(dev_desc[10] | (static_cast<uint16_t>(dev_desc[11]) << 8));
    const uint16_t bcd_dev = static_cast<uint16_t>(dev_desc[12] | (static_cast<uint16_t>(dev_desc[13]) << 8));

    uint32_t loc_id = (static_cast<uint32_t>(hc.idx) << 24) | (((port_idx + 1u) & 0xFu) << 20);
    IOService *parent = hc.prof_ctrl;
    if (parent_hub_slot != 0u && parent_hub_slot <= kMaxSlotsPerHc && hc.slot_dev[parent_hub_slot]) {
        parent = hc.slot_dev[parent_hub_slot];
        loc_id = hc.slot_loc_id[parent_hub_slot] | ((static_cast<uint32_t>(parent_hub_port) & 0xFu) << 16);
    }

    uint64_t speed_bps = 12000000ULL;
    if (speed == 2u) speed_bps = 1500000ULL;           /* Low Speed (1.5 Mb/s) */
    else if (speed == 1u) speed_bps = 12000000ULL;     /* Full Speed (12 Mb/s) */
    else if (speed == 3u) speed_bps = 480000000ULL;    /* High Speed (480 Mb/s) */
    else if (speed == 4u) speed_bps = 5000000000ULL;   /* SuperSpeed (5 Gb/s) */
    else if (speed >= 5u) speed_bps = 10000000000ULL;  /* SuperSpeed+ (10 Gb/s) */

    void *mem = kpi_IOMallocData(0x180u);
    if (!mem) return;
    mem_zero(mem, 0x180u);
    auto *dev = static_cast<IOService *>(mem);
    kpi_IOService_ctor(dev, g_usb->dev_meta.as_meta());
    install_vptr(dev, g_usb->dev_vptr);
    kpi_OSMetaClass_instanceConstructed(g_usb->dev_meta.as_meta());
    if (!kpi_IOService_init(dev, nullptr)) return;

    const char *name = prod[0] ? prod : (dev_desc[4] == usb::Interface::hub ? "USB Hub" : "USB Device");
    kpi_IORegistryEntry_setName(dev, name, nullptr);
    kpi_IORegistryEntry_setPropStr(dev, "IOClass", "PectinRP1USBDevice");
    kpi_IORegistryEntry_setPropU64(dev, "locationID", loc_id, 32u);
    kpi_IORegistryEntry_setPropU64(dev, "idVendor", vid, 32u);
    kpi_IORegistryEntry_setPropU64(dev, "idProduct", pid, 32u);
    kpi_IORegistryEntry_setPropU64(dev, "bcdDevice", bcd_dev, 32u);
    kpi_IORegistryEntry_setPropU64(dev, "bDeviceClass", dev_desc[4], 32u);
    kpi_IORegistryEntry_setPropU64(dev, "bDeviceSubClass", dev_desc[5], 32u);
    kpi_IORegistryEntry_setPropU64(dev, "bDeviceProtocol", dev_desc[6], 32u);
    kpi_IORegistryEntry_setPropU64(dev, "USBPortType", 0u /* Removable */, 32u);
    kpi_IORegistryEntry_setPropU64(dev, "UsbLinkSpeed", speed_bps, 64u);
    if (max_power_ma > 0u) {
        kpi_IORegistryEntry_setPropU64(dev, "kUSBBusCurrentAllocation", max_power_ma, 32u);
    }
    if (mfg[0]) kpi_IORegistryEntry_setPropStr(dev, "kUSBVendorString", mfg);
    if (ser[0]) kpi_IORegistryEntry_setPropStr(dev, "kUSBSerialNumberString", ser);

    /* Attach in IOService + IOUSB planes WITHOUT registerService() so no Apple USB kext/dext
     * can match or cast this stub, while SPUSBHostReporter walks IOUSB children cleanly. */
    (void)kpi_IORegistryEntry_attachToParent(dev, parent, g_usb->svc_plane);
    (void)kpi_IORegistryEntry_attachToParent(dev, parent, g_usb->usb_plane);
    hc.slot_dev[slot_id] = dev;
    hc.slot_loc_id[slot_id] = loc_id;
    klog("[pectin:usb] Profiler device xHCI%u slot=%u '%s' (%s) loc=0x%08x %04x:%04x %umA\n",
         static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(slot_id), name, mfg[0] ? mfg : "-",
         loc_id, static_cast<uint32_t>(vid), static_cast<uint32_t>(pid), max_power_ma);
}

bool enumerate_port_locked(XhciController &hc, uint32_t port_idx) noexcept {
    const uint32_t p_off = host::port(port_idx);
    uint32_t psc = op_rd32(hc, p_off);
    if ((psc & 1u) == 0u) return false;

    if ((psc & 2u) == 0u) {
        op_wr32(hc, p_off, (psc & kPortScPreserve) | (1u << 4) | (1u << 9));
        for (uint32_t i = 0; i < 200u; ++i) {
            udelay(1000u);
            psc = op_rd32(hc, p_off);
            if ((psc & kPortScPrc) != 0u || (psc & 2u) != 0u) break;
        }
        op_wr32(hc, p_off, (psc & kPortScPreserve) | kPortScClrChg | (1u << 9));
        udelay(15000u);
        psc = op_rd32(hc, p_off);
    } else if ((psc & kPortScClrChg) != 0u) {
        /* USB 3.0 ports auto-train to PED=1 with CSC=1 latched: clear change bits so the
         * hot-plug scanner does not mistake initial attach for a later disconnect/re-plug. */
        op_wr32(hc, p_off, (psc & kPortScPreserve) | kPortScClrChg | (1u << 9));
        psc = op_rd32(hc, p_off);
    }
    if ((psc & 2u) == 0u) return false;
    const uint32_t speed = (psc >> 10) & 0xFu;
    enumerate_device_locked(hc, port_idx, speed, 0u, 0u, 0u);
    return true;
}

InputContext control_context(XhciController &hc) noexcept {
    mem_zero(hc.in_ctx.nc_va, 512);
    return {reinterpret_cast<volatile uint32_t *>(hc.in_ctx.nc_va), hc.ctx_size / 4};
}

uint8_t open_slot(XhciController &hc, usb::Link link) noexcept {
    Trb result{};
    if (!submit_cmd(hc, 0, 0, 0, kTrbEnableSlot << 10, result)) return 0;
    const uint8_t id = result.ctrl >> 24;
    if (!id || id > kMaxSlotsPerHc) return 0;

    // Unplug must retire the slot even if an allocation or command fails.
    hc.slot_live[id] = 1;
    hc.slot_parent[id] = link.parent;
    if (!link.route) hc.port_slot[link.port] = id;
    auto &device = hc.dev_ctx[id];
    auto &control = hc.ep0_ring[id];
    if (!usb_memory.acquire(device) || !usb_memory.acquire(control)) return 0;
    hc.ep0_pcs[id] = 1;
    hc.ep0_enq[id] = 0;
    reinterpret_cast<volatile uint64_t *>(hc.dcbaa.nc_va)[id] = to_rp1_dma(device.pa);
    DmaOrder{}.store();
    control_context(hc).address(link, to_rp1_dma(control.pa));
    return commit_context(hc, id, kTrbAddrDev, result) ? id : 0;
}

void enumerate_device_locked(XhciController &hc, uint32_t port_idx, uint32_t speed, uint32_t route_str,
                             uint8_t parent_hub_slot, uint8_t parent_hub_port) noexcept {

    const usb::Link link{port_idx, speed, route_str, parent_hub_slot, parent_hub_port};
    const uint8_t slot_id = open_slot(hc, link);
    if (!slot_id) return;
    usb::Device device;
    auto read = [&](uint16_t descriptor, uint16_t language, uint8_t *bytes, uint16_t size) {
        uint32_t count = 0;
        return usb_control_xfer(hc, slot_id, 0x80, 6, descriptor, language, size, bytes, &count)
            ? int(count) : -1;
    };
    auto evaluate = [&](uint16_t packet) {
        control_context(hc).control_packet(packet);
        Trb completion{};
        if (commit_context(hc, slot_id, kTrbEvalCtx, completion))
            klog("[pectin:usb] xHCI%u slot=%u updated EP0 MaxPacketSize -> %u\n",
                 hc.idx, slot_id, unsigned(packet));
    };
    if (!device.identify(link, read, kpi_IOSleep, evaluate)) return;
    const auto *dev_desc = device.descriptor;
    const auto vid = device.vendor_id(), pid = device.product_id();
    klog("[pectin:usb] xHCI%u port %u speed=%u slot=%u VID:PID=%04x:%04x class=%u\n",
         hc.idx, port_idx + 1u, speed, slot_id, vid, pid, dev_desc[4]);

    if (!device.select(read, [&](uint8_t config) {
        return usb_control_xfer(hc, slot_id, 0, 9, config, 0, 0, nullptr, nullptr);
    })) return;
    publish_usb_device_locked(hc, slot_id, port_idx, speed, parent_hub_slot, parent_hub_port,
                              dev_desc, device.milliamps(link), device.maker, device.product, device.serial);
    const auto tt_word = link.translator();

    if (dev_desc[4] == usb::Interface::hub) {
        configure_and_scan_hub_locked(hc, slot_id, port_idx, speed, route_str);
    }

    auto announce = [&](uint8_t number, usb::Interface type) {
        klog("[pectin:usb] xHCI%u slot=%u if#%u class=0x%02x(%s) sub=0x%02x proto=0x%02x\n",
             hc.idx, slot_id, number, type.kind, type.label(), type.subclass, type.protocol);
        if (type.kind == usb::Interface::hub && dev_desc[4] != usb::Interface::hub)
            configure_and_scan_hub_locked(hc, slot_id, port_idx, speed, route_str);
    };
    auto attach = [&](const usb::HidInterface &input) {
        const auto &ep = input.endpoint;
        /* Allocate HidDeviceCtx slot */
        HidDeviceCtx *h = nullptr;
        for (uint32_t i = 0; i < kMaxHidDevs; ++i) {
            if (!g_usb->hid[i].active) { h = &g_usb->hid[i]; break; }
        }
        if (!h) return false;
        mem_zero(h, sizeof(*h));
        h->hc_idx = hc.idx;
        h->port_num = static_cast<uint8_t>(port_idx + 1u);
        h->slot_id = slot_id;
        h->ep_dci = ep.dci();
        h->vid = vid;
        h->pid = pid;
        mem_copy(h->mfg, device.maker, sizeof(h->mfg));
        mem_copy(h->prod, device.product, sizeof(h->prod));
        h->ep_mps = ep.packet;
        h->proto = input.protocol;
        h->tr_pcs = 1u;
        h->if_num = input.number;
        h->ep_addr = ep.address;
        h->ep_ival = ep.interval;
        h->speed = static_cast<uint8_t>(speed);
        h->xhci_ival = ep.polling_interval(speed);
        h->root_port = static_cast<uint8_t>(port_idx + 1u);
        h->route_str = route_str;
        h->tt_word = tt_word;

        /* SET_IDLE(0) & fetch real USB HID Report Descriptor */
        (void)usb_control_xfer(hc, slot_id, 0x21u, 0x0Au, 0u, input.number, 0u, nullptr, nullptr);
        uint16_t want_rep = (input.report_bytes > sizeof(h->report_desc)) ? sizeof(h->report_desc) : input.report_bytes;
        uint32_t rep_got = 0u;
        if (usb_control_xfer(hc, slot_id, 0x81u, 6u, 0x2200u, input.number, want_rep, h->report_desc, &rep_got) &&
            rep_got >= 16u) {
            h->report_desc_len = static_cast<uint16_t>(rep_got);
            if (h->proto == 1u &&
                fixup_kbd_report_desc(h->report_desc, h->report_desc_len,
                                      static_cast<uint16_t>(sizeof(h->report_desc)))) {
                klog("[pectin:usb] HID xHCI%u slot=%u if#%u: patched signed LogicalMax in keyboard "
                     "report descriptor (%uB -> %uB)\n",
                     static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(slot_id),
                     static_cast<uint32_t>(input.number), rep_got,
                     static_cast<uint32_t>(h->report_desc_len));
            }
            if (usb_memory.acquire(h->ep_ring) && usb_memory.acquire(h->report_buf)) {
                /* Configure Interrupt-IN endpoint in xHCI */
                if (configure_hid_ep_locked(hc, *h, "add")) {
                    h->report_md = kpi_IOMemoryDescriptor_withPhysicalAddress(
                        h->report_buf.pa, hid_xfer_len(*h), kIODirectionInOut);
                    if (h->report_md && publish_iohid_device(*h)) {
                        h->active = true;
                        h->next_stat_us = now_usec() + 5000000ULL;
                        arm_hid_intr_in(hc, *h);
                    }
                }
            }
        } else {
            klog("[pectin:usb] HID xHCI%u slot=%u if#%u: report descriptor fetch failed (got=%u of %u)\n",
                 static_cast<uint32_t>(hc.idx), static_cast<uint32_t>(slot_id),
                 static_cast<uint32_t>(input.number), rep_got, static_cast<uint32_t>(want_rep));
        }
        return true;
    };
    const auto disk = usb::configure(device.config, device.length, announce, attach);
    if (disk.complete()) {
        BulkTransportCtx *b = nullptr;
        for (uint32_t i = 0; i < kMaxBulkDevs; ++i) {
            if (!g_usb->bulk[i].active) {
                b = &g_usb->bulk[i];
                break;
            }
        }
        if (!b) return;
        if (!usb_memory.acquire(b->in_ring) || !usb_memory.acquire(b->out_ring) ||
            !usb_memory.bulk(b->xfer_buf, kMaxBulkXferBytes)) {
            release_bulk_memory(*b);
            return;
        }
        b->hc_idx = hc.idx;
        b->slot_id = slot_id;
        b->in_ep_addr = disk.in.address;
        b->out_ep_addr = disk.out.address;
        b->if_num = disk.number;
        b->in_dci = disk.in.dci();
        b->out_dci = disk.out.dci();
        b->in_mps = disk.in.packet;
        b->out_mps = disk.out.packet;
        b->in_enq = b->out_enq = 0;
        b->in_pcs = b->out_pcs = 1;

        const auto max_dci = slot_max_dci(hc, slot_id, b->in_dci > b->out_dci ? b->in_dci : b->out_dci);
        auto ctx = begin_endpoints(hc, max_dci, port_idx + 1, speed, route_str, tt_word);
        ctx.bulk(disk.in, to_rp1_dma(b->in_ring.pa));
        ctx.bulk(disk.out, to_rp1_dma(b->out_ring.pa));
        Trb comp{};
        if (!commit_context(hc, slot_id, kTrbConfigEp, comp)) {
            release_bulk_memory(*b);
            return;
        }
        b->active = true;
        usb_stor::BulkDeviceConfig scfg{};
        scfg.host = g_usb->usb_provider;
        scfg.transport_ctx = b;
        scfg.bulk_xfer = xhci_bulk_xfer;
        scfg.recover_stall = xhci_recover_bulk_stall;
        scfg.reset_recovery = xhci_bot_reset_recovery;
        scfg.vid = vid;
        scfg.pid = pid;
        scfg.max_xfer_bytes = b->xfer_buf.size;
        scfg.hc_idx = hc.idx;
        scfg.slot_id = slot_id;
        scfg.proto = disk.protocol;
        scfg.is_superspeed = (speed >= 4u);
        /* SCSI commands call xhci_bulk_xfer(), which takes hc.lock. */
        kpi_IOLockUnlock(hc.lock);
        const bool attached = b->probe.start(scfg);
        kpi_IOLockLock(hc.lock);
        if (!attached) {
            b->active = false;
            release_bulk_memory(*b);
        }
    }
}

void xhci_worker_thread(void *) {
    for (uint32_t c = 0; c < kNumControllers; ++c) {
        if (g_usb->hc[c].online) {
            publish_usb_controller(g_usb->hc[c]);
        }
    }
    uint32_t tick = 0u;
    for (;;) {
        bool any_event = false;
        for (uint32_t c = 0; c < kNumControllers; ++c) {
            XhciController &hc = g_usb->hc[c];
            if (!hc.online) continue;

            platform::ScopedIoLock guard(hc.lock);
            /* 1. Drain live Interrupt-IN HID transfer events */
            Trb ev{};
            while (poll_event(hc, ev)) {
                const uint32_t etype = (ev.ctrl >> 10) & 0x3Fu;
                if (etype == kTrbXferEvt) {
                    /* Bulk transfers are waited for synchronously under hc.lock, so a bulk event
                     * seen here completes nothing: record it instead of dropping it silently. */
                    if (is_bulk_ep_event(hc, ev)) {
                        log_stale_event(hc, ev, "idle", 0ULL, 0u);
                    } else {
                        dispatch_hid_xfer_event_locked(hc, ev);
                    }
                    any_event = true;
                }
            }

            /* 2. Periodic hot-plug port scan (~250ms) and HID endpoint health check */
            if ((tick & 63u) == 0u) {
                for (uint32_t p = 0; p < hc.max_ports && p < 16u; ++p) {
                    const uint32_t p_off = host::port(p);
                    const uint32_t psc = op_rd32(hc, p_off);
                    const bool conn = (psc & 1u) != 0u;
                    const bool ped = (psc & 2u) != 0u;
                    const bool csc = (psc & kPortScCsc) != 0u;
                    if (hc.port_enumerated[p] && (!conn || !ped || csc)) {
                        /* A fast soft-reconnect drops and raises D+
                         * between polls, leaving CCS=1, PED=0, CSC=1. Tear down the dead slot
                         * before hid_watchdog_locked() loops on cc=4, then re-enumerate below. */
                        klog("[pectin:usb] xHCI%u port %u %s (portsc=0x%08x): tearing down slot %u\n",
                             static_cast<uint32_t>(hc.idx), p + 1u,
                             !conn ? "disconnected" : (!ped ? "disabled/reset" : "connect-changed"),
                             psc, static_cast<uint32_t>(hc.port_slot[p]));
                        op_wr32(hc, p_off, (psc & kPortScPreserve) | kPortScClrChg | (1u << 9));
                        hc.port_enumerated[p] = 0u;
                        teardown_port_slot_locked(hc, p);
                    }
                    if (conn && !hc.port_enumerated[p]) {
                        if (enumerate_port_locked(hc, p)) {
                            hc.port_enumerated[p] = 1u;
                        }
                    }
                }
                hid_watchdog_locked(hc);
            }
        }
        const auto now = now_usec();
        for (auto &b : g_usb->bulk) {
            if (!b.active || !b.probe.readiness.due(now) || b.probe.resume()) continue;
            platform::ScopedIoLock guard(g_usb->hc[b.hc_idx].lock);
            b.active = false;
            release_bulk_memory(b);
        }
        tick++;
        kpi_IOSleep(any_event ? 1u : 4u);
    }
}

// A root complex with no scratchpad request leaves DCBAA[0] empty.
// Retain the eight-page RP1 budget and the existing allocation order.
bool allocate_tables(XhciController &hc, uint32_t scratch) noexcept {
    DmaPage *required[] = {&hc.dcbaa, &hc.cmd_ring, &hc.evt_ring,
                           &hc.erst, &hc.in_ctx, &hc.ctrl_buf};
    for (DmaPage *page : required)
        if (!usb_memory.acquire(*page)) return false;
    const auto capacity = sizeof hc.scratch_bufs / sizeof hc.scratch_bufs[0];
    if (!scratch || scratch > capacity) return true;
    if (!usb_memory.acquire(hc.scratch_arr)) return false;
    auto *entries = reinterpret_cast<volatile uint64_t *>(hc.scratch_arr.nc_va);
    for (uint32_t slot = 0; slot < scratch; ++slot) {
        auto &page = hc.scratch_bufs[slot];
        if (!usb_memory.acquire(page)) return false;
        entries[slot] = to_rp1_dma(page.pa);
    }
    *reinterpret_cast<volatile uint64_t *>(hc.dcbaa.nc_va) = to_rp1_dma(hc.scratch_arr.pa);
    return true;
}

bool init_controller(XhciController &hc, uint8_t idx, uint64_t phys) noexcept {
    hc.idx = idx;
    hc.lock = kpi_IOLockAlloc();
    if (!hc.lock || !hc.mmio.map(phys, 0x10000)) return false;
    const auto caps = host::probe(hc.mmio, kMaxSlotsPerHc);
    if (!caps.valid()) {
        klog("[pectin:usb] xHCI%u @ 0x%llx not responsive (cap0=0x%08x)\n",
             idx, static_cast<unsigned long long>(phys), caps.first);
        return false;
    }

    hc.op_off = caps.operational;
    hc.rt_off = caps.runtime;
    hc.db_off = caps.doorbell;
    hc.max_ports = caps.ports;
    hc.max_slots = caps.slots;
    hc.ctx_size = caps.stride;
    const host::Controller<MmioRegion, decltype(&udelay)> controller{hc.mmio, caps, udelay};
    controller.restart();
    if (!allocate_tables(hc, caps.scratch)) return false;

    hc.cmd_enq = hc.evt_deq = 0;
    hc.cmd_pcs = hc.evt_ccs = 1;
    const host::Rings rings{to_rp1_dma(hc.dcbaa.pa), to_rp1_dma(hc.cmd_ring.pa),
                            to_rp1_dma(hc.evt_ring.pa), to_rp1_dma(hc.erst.pa)};
    controller.bind(rings, *reinterpret_cast<host::Segment *>(hc.erst.nc_va), DmaOrder{});
    const auto connected = controller.start(sizeof hc.port_enumerated);
    hc.online = !controller.stopped();
    klog("[pectin:usb] xHCI%u ONLINE! @ 0x%llx DWC3=0x%08x xHCI=0x%04x ports=%u slots=%u ctx=%uB sp=%u conn=0x%x\n",
         idx, static_cast<unsigned long long>(phys), caps.synopsys, caps.version,
         caps.ports, caps.slots, caps.stride, caps.scratch, connected);
    return hc.online;
}

}  // namespace

bool register_usb() noexcept {
    if (g_usb) return true;
    if (!rp1::base()) return false;
    g_usb = static_cast<UsbDriverState *>(kpi_IOMallocData(sizeof(UsbDriverState)));
    if (!g_usb) return false;
    mem_zero(g_usb, sizeof(UsbDriverState));

    const uint64_t rp1_bar1 = pectin::rp1::base();
    const bool ok0 = init_controller(g_usb->hc[0], 0u, rp1_bar1 + 0x200000ULL);
    const bool ok1 = init_controller(g_usb->hc[1], 1u, rp1_bar1 + 0x300000ULL);
    if (!ok0 && !ok1) {
        klog("[pectin:usb] No RP1 xHCI controllers active -> skipping\n");
        return false;
    }

    if (!publish_host()) return false;
    kpi_IOCreateThread(xhci_worker_thread, nullptr);
    return true;
}

}  // namespace pectin::xhci
