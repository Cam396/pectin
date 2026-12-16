#pragma once
#include <stdint.h>

// Values from TF-A include/lib/psci/psci.h. Only the three operations
// forwarded to firmware are advertised by this guest's PSCI interface.
#define CPU_ON64     0xc4000003ULL
#define SYSTEM_OFF   0x84000008ULL
#define SYSTEM_RESET 0x84000009ULL

enum action { Reply, Wake, PowerDown, Unknown };
struct power_call {
    enum action action;
    uint64_t value;  // immediate result, logical CPU, or firmware function
};

static inline struct power_call power_request(uint64_t fid, uint64_t argument,
                                              unsigned count, unsigned reserved) {
    switch (fid) {
    case 0x84000000: return (struct power_call){Reply, 0x10001}; // PSCI 1.1
    case 0x8400000a: {
        int known = argument == CPU_ON64 || argument == SYSTEM_OFF || argument == SYSTEM_RESET;
        return (struct power_call){Reply, known ? 0 : UINT64_MAX};
    }
    case SYSTEM_OFF:
    case SYSTEM_RESET: return (struct power_call){PowerDown, fid};
    case CPU_ON64: {
        unsigned index = argument & 255;
        if (index && index < count && index != reserved)
            return (struct power_call){Wake, index};
        return (struct power_call){Reply, (uint64_t)-2};
    }
    default: return (struct power_call){Unknown, UINT64_MAX};
    }
}

static inline uint64_t wake_result(uint64_t status) {
    return status == (uint64_t)-4 ? 0 : status; // ALREADY_ON also consumes the event
}
