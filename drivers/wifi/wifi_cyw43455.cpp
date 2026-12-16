#include "wifi_cyw43455.hpp"
#include "platform.hpp"

#include "cyw43455_debug.hpp"
#include "cyw43455_firmware.hpp"
#include "vc_mailbox.hpp"
#if PECTIN_WIFI_NATIVE_RUNTIME
#include "wifi_native_registry.hpp"
#endif

namespace pectin::wifi {
namespace {

constexpr uint8_t kClockRequestOff = 0x20;
constexpr uint8_t kAlpRequest = 0x08;
constexpr uint8_t kAlpAvailable = 0x40;
constexpr uint8_t kForceAlp = 0x01;
constexpr uint32_t kChipCommonId = kEnumerationBase;
constexpr uint32_t kChipCommonErom = kEnumerationBase + 0xfcu;

bool validate_firmware(MmioRegion &firmware, FirmwareDescriptor &descriptor) noexcept {
    IORegistryEntry *chosen = kpi_IOBSDRegistryEntryForDeviceTree("/chosen");
    if (!chosen) return false;
    OSObject *property = kpi_IORegistryEntry_copyProperty(chosen, "pi5-wifi-firmware");
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(chosen));
    if (!property) return false;

    bool valid = false;
    if (kpi_OSMetaClassBase_metaCast(property, "OSData")) {
        const auto *data = reinterpret_cast<const OSData *>(property);
        const auto *bytes = static_cast<const uint8_t *>(kpi_OSData_getBytesNoCopy(data));
        valid = decode_firmware_descriptor(bytes, kpi_OSData_getLength(data), descriptor);
    }
    kpi_OSObject_release(property);
    if (!valid) return false;

    // The address and total length were checked against the unmanaged boot reservation.
    // This one boot-lifetime mapping is read only by the driver. Stage-1 cleans it to PoC.
    if (!firmware.map(kFirmwarePa, descriptor.bytes)) return false;
    const uint32_t crc = firmware_crc32([&firmware](uint32_t off) { return firmware.rd32(off); },
                                        descriptor.bytes);
    if (crc != descriptor.crc32) {
        klog("[pectin:wifi] firmware checksum mismatch (got=%08x expected=%08x)\n", crc, descriptor.crc32);
        return false;
    }
    klog("[pectin:wifi] firmware handoff verified (bin=%u nvram=%u clm=%u crc32=%08x)\n",
         descriptor.binary_bytes, descriptor.nvram_bytes, descriptor.clm_bytes, crc);
    return true;
}

bool alp_on(sdio::Bcm2712Host &host) noexcept {
    uint8_t clock = 0;
    if (!host.write(1, kClockCsr, kClockRequestOff | kAlpRequest)) return false;
    const auto start = now_usec();
    do {
        if (!host.read(1, kClockCsr, clock)) return false;
        if ((clock & 0x3fu) != (kClockRequestOff | kAlpRequest)) return false;
        if (clock & kAlpAvailable) {
            if (!host.write(1, kClockCsr, kClockRequestOff | kForceAlp)) return false;
            udelay(65);
            return true;
        }
        udelay(50);
    } while (now_usec() - start < 15000u);
    return false;
}

bool read_identity(Backplane &bus, WlanCores &cores) noexcept {
    auto read = [&bus](uint32_t addr, uint32_t &value) {
        return addr >= kEnumerationBase && addr < kEnumerationLimit && bus.read32(addr, value);
    };
    uint32_t id = 0;
    if (!read(kChipCommonId, id)) return false;
    const unsigned chip = id & 0xffffu;
    const unsigned revision = (id >> 16) & 0x0fu;
    const unsigned interconnect = id >> 28;
    klog("[pectin:wifi] chipcommon id=%04x rev=%u interconnect=%u (raw=%08x)\n",
         chip, revision, interconnect, id);
    if (chip != 0x4345u || revision != 6u || interconnect != 1u) return false;

    uint32_t erom = 0;
    if (!read(kChipCommonErom, erom) || !read_wlan_cores(read, erom, cores)) {
        klog("[pectin:wifi] unreadable or incomplete AI EROM (PA=%08x)\n", erom);
        return false;
    }
    klog("[pectin:wifi] EROM CR4 rev=%u regs=%08x wrapper=%08x SDIO rev=%u regs=%08x wrapper=%08x\n",
         cores.arm_cr4.revision, cores.arm_cr4.registers, cores.arm_cr4.wrapper,
         cores.sdio.revision, cores.sdio.registers, cores.sdio.wrapper);
    return true;
}

bool identify_chip(sdio::Bcm2712Host &host, Backplane &bus, WlanCores &cores, bool keep_alp) noexcept {
    uint8_t original = 0;
    if (!host.read(1, kClockCsr, original)) return false;
    const bool identified = alp_on(host) && read_identity(bus, cores);
    if ((!identified || !keep_alp) && !host.write(1, kClockCsr, original & 0x3fu)) {
        klog("[pectin:wifi] failed to restore backplane clock request\n");
        return false;
    }
    if (!identified) klog("[pectin:wifi] ALP/backplane identification failed\n");
    return identified;
}

}  // namespace

void probe() noexcept {
    int enabled = 0;
    if (!kpi_PE_parse_boot_argn("pi5_wifi", &enabled, sizeof(enabled)) || enabled != 1) return;
    mbox::Telemetry board{};
    mbox::query_telemetry(board);
    const bool new_style = (board.board_rev & (1u << 23)) != 0u;
    const uint32_t proc = (board.board_rev >> 12) & 0xfu;
    const uint32_t model = (board.board_rev >> 4) & 0xffu;
    if (!new_style || proc != 4u || (model != 0x17u && model != 0x18u && model != 0x19u && model != 0x1au)) {
        klog("[pectin:wifi] unsupported board revision %08x\n", board.board_rev);
        return;
    }
    MmioRegion firmware;
    FirmwareDescriptor descriptor{};
    if (!validate_firmware(firmware, descriptor)) {
        klog("[pectin:wifi] firmware handoff missing or invalid; SDIO probe skipped\n");
        return;
    }

    int firmware_enabled = 0;
    const bool run_firmware = kpi_PE_parse_boot_argn("pi5_wifi_fw", &firmware_enabled, sizeof(firmware_enabled))
                           && firmware_enabled == 1;
    const bool is_d0 = platform::is_bcm2712_d0(board.board_rev);
    int debug = 0;
    kpi_PE_parse_boot_argn("pi5_wifi_debug", &debug, sizeof(debug));
#if PECTIN_WIFI_NATIVE_RUNTIME
    int native_enabled = 0;
    kpi_PE_parse_boot_argn("pi5_wifi_native", &native_enabled, sizeof(native_enabled));
    if (native_enabled == 1) {
        if (debug == 1) {
            klog("[pectin:wifi] choose one radio owner: pi5_wifi_native or pi5_wifi_debug\n");
            return;
        }
        if (!run_firmware || !native::start_native_station(is_d0, firmware, descriptor, identify_chip))
            klog("[pectin:wifi] native station initialization failed before IOKit start\n");
        return;
    }
#endif
#if !PECTIN_WIFI_NATIVE_RUNTIME
    if (debug == 1) {
        if (!run_firmware || !start_debug_station(is_d0, firmware, descriptor, identify_chip))
            klog("[pectin:wifi] wifi-debug initialization failed; releasing WLAN pins\n");
        return;
    }
#endif
    sdio::Bcm2712Host host;
    Backplane bus(host);
    WlanCores cores{};
    if (!host.initialize(is_d0) || !identify_chip(host, bus, cores, run_firmware)) {
        klog("[pectin:wifi] SDIO probe stopped; releasing WLAN pins\n");
        return;
    }
    if (!run_firmware) {
        klog("[pectin:wifi] CYW43455 transport identified; ending probe before firmware upload\n");
        return;
    }
    int scan = 0, irq = 0;
    kpi_PE_parse_boot_argn("pi5_wifi_scan", &scan, sizeof(scan));
    kpi_PE_parse_boot_argn("pi5_wifi_irq", &irq, sizeof(irq));
    host.begin_firmware_probe();
    if (run_firmware_probe(host, bus, cores, firmware, descriptor, scan == 1, irq == 1)) {
        klog("[pectin:wifi] firmware probe PASS; releasing WLAN pins\n");
    } else {
        klog("[pectin:wifi] firmware probe stopped; releasing WLAN pins\n");
    }
}

}  // namespace pectin::wifi
