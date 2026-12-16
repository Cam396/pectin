#pragma once

#include "darwin_abi.hpp"
#include "identify.hpp"

namespace pectin::nvme::smart {

// NVMeSMARTLib.plugin on 26B131. The plug-in passes output addresses
// in the request, even for SMARTReadData. Only copyout may use them.
constexpr uint32_t client_type = 12;
constexpr uint32_t health_size = 512;
constexpr uint32_t identify_size = 4096;

enum class Read { health, warning, controller, first_namespace };
struct Request {
    Read read;
    uint64_t destination;
    uint32_t size;
};

inline IOReturn decode(uint32_t selector, const IOExternalMethodArguments &a, Request &out) noexcept {
    if (a.asyncWakePort || a.structureInputDescriptor || a.structureOutputDescriptor ||
        a.structureOutputSize) return kIOReturnBadArgument;
    if (selector == 18) { // GetCriticalWarning
        if (a.scalarInputCount || a.structureInputSize || a.scalarOutputCount != 1 || !a.scalarOutput)
            return kIOReturnBadArgument;
        out = {Read::warning, 0, 0};
        return kIOReturnSuccess;
    }
    if (a.scalarOutputCount) return kIOReturnBadArgument;
    if (selector == 0) { // SMARTReadData
        if (a.scalarInputCount != 1 || !a.scalarInput || a.structureInputSize)
            return kIOReturnBadArgument;
        out = {Read::health, a.scalarInput[0], health_size};
    } else {
        if (selector != 1 && selector != 5) return kIOReturnUnsupported;
        if (a.scalarInputCount || !a.structureInput || a.structureInputSize != (selector == 1 ? 12u : 16u))
            return kIOReturnBadArgument;
        // Packed little-endian fields. Never assume alignment of an inline request.
        const Report in{static_cast<const uint8_t *>(a.structureInput)};
        const auto address = in.little<uint64_t>(0);
        const auto id = in.little<uint32_t>(8);
        if (selector == 1) { // GetIdentifyData, controller or the single attached namespace
            if (id > 1) return kIOReturnUnsupported;
            out = {id ? Read::first_namespace : Read::controller, address, identify_size};
        } else { // GetLogPage, only SMART / Health Information. NUMD is zero-based.
            if (id != 2) return kIOReturnUnsupported;
            const auto numd = in.little<uint32_t>(12);
            if (numd >= health_size / 4) return kIOReturnBadArgument;
            out = {Read::health, address, (numd + 1) * 4};
        }
    }
    return out.destination ? kIOReturnSuccess : kIOReturnBadArgument;
}

template<unsigned N>
inline void snapshot(uint8_t (&output)[N], Report dma) noexcept {
    for (unsigned i = 0; i < N; ++i) output[i] = dma.bytes[i];
}

// Access only under the controller lock. Rate-limit failed samples too,
// without turning an old successful log into a healthy current reading.
struct HealthLog {
    uint8_t bytes[health_size];
    uint64_t next_us;
    bool available;

    template<class Fetch>
    bool sample(uint64_t now, SmartHealth &summary, Fetch fetch) noexcept {
        if (now < next_us) return available;
        next_us = now + 30000000ULL;
        const auto *page = fetch();
        available = page != nullptr;
        if (available) {
            snapshot(bytes, Report{page});
            summary = Report{bytes}.health();
        }
        return available;
    }
};

} // namespace pectin::nvme::smart
