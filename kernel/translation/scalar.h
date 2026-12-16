#pragma once
#include <stdint.h>

// A single emulated scalar spans at most two address-translation results.
// PAR_EL1 supplies the physical address above bit 11, regardless of the
// kernel page size. Resolve all pieces before the first data access.
typedef int (*resolve_byte)(void *, uint64_t, int, volatile uint8_t **);

static inline int scalar_access(void *context, resolve_byte resolve, uint64_t address,
                                unsigned width, int store, uint64_t *value) {
    volatile uint8_t *parts[2];
    int status = resolve(context, address, store, &parts[0]);
    if (status) return status;
    if (!(address & (width - 1))) {
        // Preserve the single naturally aligned access of the guest.
#define ACCESS(bytes, type) case bytes: { \
        volatile type *p = (volatile type *)parts[0]; \
        if (store) *p = (type)*value; else *value = *p; \
        return 0; \
    }
        switch (width) {
            ACCESS(1, uint8_t)
            ACCESS(2, uint16_t)
            ACCESS(4, uint32_t)
            ACCESS(8, uint64_t)
        }
#undef ACCESS
        __builtin_unreachable();
    }

    unsigned split = 4096 - (address & 4095);
    if (split < width) {
        status = resolve(context, address + split, store, &parts[1]);
        if (status) return status;
    }
    volatile uint8_t *cursor = parts[0];
    uint64_t result = 0;
    for (unsigned index = 0; index < width; ++index) {
        if (index == split) cursor = parts[1];
        if (store) *cursor = (uint8_t)(*value >> (index * 8));
        else result |= (uint64_t)*cursor << (index * 8);
        ++cursor;
    }
    if (!store) *value = result;
    return 0;
}

static inline uint64_t extend_load(uint64_t value, unsigned bytes, unsigned operation) {
    if (operation == 1) return value;
    uint64_t sign = 1ULL << (8 * bytes - 1);
    uint64_t extended = (value ^ sign) - sign;
    return operation == 3 ? (uint32_t)extended : extended;
}
