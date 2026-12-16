#pragma once
#include <stdint.h>

enum diagnostic { RegisterAccess, Service, Translation, Unhandled, DiagnosticCount };

// Early events matter most. Sample exponentially until the 256th occurrence,
// then stop writing to this counter for the remainder of this CPU's session.
static inline int should_report(uint16_t *seen) {
    if (*seen >= 256) return 0;
    unsigned n = ++*seen;
    return (n & (n - 1)) == 0;
}
