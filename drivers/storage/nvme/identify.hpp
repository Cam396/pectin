#pragma once

#include "pages.hpp"

namespace pectin::nvme {

struct SmartHealth {
    bool valid;
    uint8_t critical_warning;
    uint16_t temperature_k;
    uint8_t avail_spare;
    uint8_t avail_spare_thresh;
    uint8_t pct_used;
    uint64_t data_units_read;
    uint64_t data_units_written;
    uint64_t power_cycles;
    uint64_t power_on_hours;
    uint64_t media_errors;
};

struct ControllerInfo {
    bool online;
    uint8_t pcie_gen;
    uint8_t pcie_width;
    uint8_t revision_id;
    uint16_t vendor_id;
    uint16_t device_id;
    uint16_t subsys_vendor_id;
    uint16_t subsys_id;
    uint16_t link_status;
    uint32_t nvme_version;
    uint32_t sector_bytes;
    uint64_t total_blocks;
    uint32_t max_transfer_bytes;
    uint32_t hmpre_pages;
    uint32_t hmmin_pages;
    uint32_t hmminds_pages;
    uint16_t hmmaxd;
    uint64_t hmb_bytes;
    bool supports_trim;
    bool supports_vwc;
    char model[41];
    char serial[21];
    char firmware[9];
    SmartHealth smart;
};

// Identify data and SMART logs are uncached DMA. Use byte reads even for
// naturally aligned fields so the accesses are valid for either mapping.
struct Report {
    const volatile uint8_t *bytes;

    template<class T>
    T little(unsigned offset) const noexcept {
        T result = 0;
        for (unsigned i = 0; i < sizeof(T); i++)
            result |= T(bytes[offset + i]) << (8 * i);
        return result;
    }

    template<unsigned N>
    void text(unsigned offset, char (&out)[N]) const noexcept {
        unsigned end = N - 1;
        while (end) {
            const auto ch = bytes[offset + end - 1];
            if (ch && ch != ' ') break;
            --end;
        }
        for (unsigned i = 0; i < end; i++) {
            const auto ch = bytes[offset + i];
            out[i] = ch >= ' ' && ch <= '~' ? char(ch) : ' ';
        }
        out[end] = 0;
    }

    void controller(ControllerInfo &result) const noexcept {
        text(4, result.serial);
        text(24, result.model);
        text(64, result.firmware);
        result.hmpre_pages = little<uint32_t>(272);
        result.hmmin_pages = little<uint32_t>(276);
        result.hmminds_pages = little<uint32_t>(332);
        result.hmmaxd = little<uint16_t>(336);
        result.supports_trim = (little<uint16_t>(520) & 4) != 0;
        result.supports_vwc = (bytes[525] & 1) != 0;
        result.max_transfer_bytes = protocol::transfer_limit(bytes[77]);
    }

    bool first_namespace(ControllerInfo &result) const noexcept {
        result.total_blocks = little<uint64_t>(0);
        const unsigned format = bytes[26] & 15;
        const unsigned exponent = bytes[128 + 4 * format + 2];
        if (!result.total_blocks || exponent < 9 || exponent > 16) return false;
        result.sector_bytes = 1u << exponent;
        return true;
    }

    uint16_t temperature() const noexcept { return little<uint16_t>(1); }

    SmartHealth health() const noexcept {
        // The driver publishes the low 64 bits of each 128-bit counter.
        return {true, bytes[0], temperature(), bytes[3], bytes[4], bytes[5],
                little<uint64_t>(32), little<uint64_t>(48), little<uint64_t>(112),
                little<uint64_t>(128), little<uint64_t>(160)};
    }
};

} // namespace pectin::nvme
