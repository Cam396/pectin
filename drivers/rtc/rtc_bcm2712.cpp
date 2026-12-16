// IORTC adapter for the Pi 5 / CM5 DA9091 clock.
#include "pmic_clock.hpp"
#include "platform.hpp"
#include "vc_mailbox.hpp"

namespace pectin::rtc {
namespace {

struct Firmware {
    static bool get(uint32_t reg, uint32_t &out) noexcept { return mbox::get_rtc_reg(reg, &out); }
    static bool set(uint32_t reg, uint32_t value) noexcept { return mbox::set_rtc_reg(reg, value); }
};

constexpr char name[] = "PectinRTC";
constexpr uint32_t object_bytes = 512;
CustomMetaClass metadata{};
IOService *service{};
IOLock *write_lock{};
Clock<Firmware> clock{};
unsigned rejected{};

void publish_time(IOService *target, Sample value) noexcept {
    if (!target || !value.readable) return;
    kpi_IORegistryEntry_setPropU64(target, "RTCEpochSeconds", value.raw, 64);
    kpi_IORegistryEntry_setPropBool(target, "RTCTimeValid", value.valid());
}

void publish_snapshot(IOService *target, const Snapshot &state) noexcept {
    const auto &battery = state.battery;
    const auto number = [target](const char *key, uint32_t value) {
        kpi_IORegistryEntry_setPropU64(target, key, value, 32);
    };
    publish_time(target, state.time);
    kpi_IORegistryEntry_setPropBool(target, "RTCBatteryPresent", is_battery_present(battery));
    if (battery.bbat_ok) {
        number("RTCBatteryMicrovolts", battery.bbat_uv);
        number("RTCBatteryMillivolts", uv_to_mv(battery.bbat_uv));
    }
    if (battery.chg_ok) {
        number("RTCChargeMicrovolts", battery.chg_uv);
        number("RTCChargeMillivolts", uv_to_mv(battery.chg_uv));
    }
    if (battery.chg_range_ok) {
        number("RTCChargeMinMicrovolts", battery.chg_min_uv);
        number("RTCChargeMaxMicrovolts", battery.chg_max_uv);
    }
    if (state.alarm_known) number("RTCAlarmEnabled", state.alarm & 1);
}

long read_seconds(void *) noexcept {
    const auto value = clock.sample();
    publish_time(service, value);
    return value.seconds();
}

void read_utc(void *self, unsigned long *seconds, unsigned int *ns) noexcept {
    const auto time = read_seconds(self);
    if (seconds) *seconds = static_cast<unsigned long>(time);
    if (ns) *ns = 0;
}

void store(uint64_t seconds, uint32_t ns) noexcept {
    Change result;
    uint32_t written = 0;
    {
        platform::ScopedIoLock guard(write_lock);
        result = clock.update(seconds, ns, now_usec(), written);
        if (result == Change::stored) publish_time(service, {written, true});
        if (result == Change::invalid) {
            if (rejected >= 8) return;
            ++rejected;
        }
    }
    if (result == Change::invalid) klog("[pectin:rtc] time outside PMIC range\n");
    if (result == Change::failed) klog("[pectin:rtc] firmware write failed\n");
    if (result == Change::stored) klog("[pectin:rtc] wrote %u seconds\n", written);
}

void write_seconds(void *, long seconds) noexcept {
    // Negative signed epochs convert outside the valid firmware range.
    store(static_cast<uint64_t>(seconds), 0);
}

void write_utc(void *, unsigned long seconds, unsigned int ns) noexcept {
    store(seconds, ns);
}

void alarm(void *, IOOptionBits enabled) noexcept {
    clock.enable_alarm(enabled != 0);
}

// Use the shared kernel interface layer for the five IORTC methods.
IOService *attach_clock(IOService *provider) noexcept {
    void *module = kpi_OSMetaClass_preModLoad("com.apple.driver.FairPlayIOKit");
    const auto ok = metadata.init(name, &kpi_gMetaClass_IORTC, object_bytes,
                                  [](const OSMetaClass *) -> OSObject * { return nullptr; });
    if (module) kpi_OSMetaClass_postModLoad(module);
    if (!ok) return nullptr;

    auto *methods = clone_vtable(kpi_vtable_IORTC, kpi::kVtableSlotsIORTC);
    if (!methods) return nullptr;
    auto no_destroy = +[](void *) noexcept {};
    set_vslot(methods, kpi::kSlotDtorD0, no_destroy);
    set_vslot(methods, kpi::kSlotDtorD1, no_destroy);
    set_vslot(methods, kpi::kSlotGetMetaClass, +[](const void *) noexcept -> const OSMetaClass * {
        return metadata.as_meta();
    });
    set_vslot(methods, kpi::kSlotRtcGetGMTTimeOfDay, read_seconds);
    set_vslot(methods, kpi::kSlotRtcSetGMTTimeOfDay, write_seconds);
    set_vslot(methods, kpi::kSlotRtcGetUTCTimeOfDay, read_utc);
    set_vslot(methods, kpi::kSlotRtcSetUTCTimeOfDay, write_utc);
    set_vslot(methods, kpi::kSlotRtcSetAlarmEnable, alarm);

    auto *instance = static_cast<IOService *>(kpi_IOMallocData(object_bytes));
    if (!instance) return nullptr;
    mem_zero(instance, object_bytes);
    kpi_IORTC_ctor(instance, metadata.as_meta());
    install_vptr(instance, methods);
    kpi_OSMetaClass_instanceConstructed(metadata.as_meta());
    if (kpi_IOService_init(instance, nullptr) && kpi_IOService_attach(instance, provider))
        return instance;
    kpi_IOFreeData(instance, object_bytes);
    return nullptr;
}

// A virtual clock may still have sysctl clients. Keep the references for
// the life of this boot, even if termination is asynchronous.
void retire_previous_clocks(IOService *replacement) noexcept {
    static IOService *retained[8]{};
    constexpr IOOptionBits required = 1;
    for (auto &slot : retained) {
        auto *query = kpi_IOService_serviceMatching("IORTC", nullptr);
        if (!query) return;
        auto *found = kpi_IOService_copyMatchingService(query);
        kpi_OSObject_release(reinterpret_cast<OSObject *>(query));
        if (!found) return;
        if (found == replacement) {
            kpi_OSObject_release(reinterpret_cast<OSObject *>(found));
            return;
        }
        slot = found;
        if (!kpi_IOService_terminate(found, required)) return;
    }
}

} // namespace

bool register_rtc() noexcept {
    if (service) return true;
    int enabled = 1;
    if (kpi_PE_parse_boot_argn("pectin_rtc", &enabled, sizeof enabled) && !enabled) return false;
    if (!mbox::is_ready()) return false;
    const auto initial = clock.inspect();
    if (!initial.time.readable) return false;

    auto *resources = kpi_IOService_getResourceService();
    if (!resources) return false;
    if (!write_lock) write_lock = kpi_IOLockAlloc();
    auto *instance = attach_clock(resources);
    if (!instance) return false;
    retire_previous_clocks(instance);
    kpi_IORegistryEntry_setName(instance, name, nullptr);
    kpi_IORegistryEntry_setPropStr(instance, "IOClass", name);
    publish_snapshot(instance, initial);
    kpi_IOService_start(instance, resources);
    kpi_IOService_registerService(instance, 0);
    kpi_IOService_publishResource("IORTC", reinterpret_cast<OSObject *>(instance));
    service = instance;

    char status[64]{};
    format_battery_summary(initial.battery, status, sizeof status);
    klog("[pectin:rtc] DA9091 clock %u seconds, %s\n", initial.time.seconds(), status);
    if (initial.time.valid()) kpi_clock_initialize_calendar();
    return true;
}

} // namespace pectin::rtc
