#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// The encoder owns the copy. Reuse a large allocation across draws while
// keeping small constants in the slot itself. Only length marks a live copy.
typedef struct {
    size_t length, capacity;
    uint8_t *large;
    uint8_t local[512];
} PectinInlineData;

static inline const uint8_t *pectin_inline_bytes(const PectinInlineData *slot) {
    if (!slot->length) return NULL;
    return slot->length <= sizeof(slot->local) ? slot->local : slot->large;
}

static inline void pectin_inline_copy(PectinInlineData *slot, const void *bytes, size_t length) {
    slot->length = 0;
    if (!bytes || !length || length > UINT32_MAX) return;
    uint8_t *dst = slot->local;
    if (length > sizeof(slot->local)) {
        if (length > slot->capacity) {
            uint8_t *p = realloc(slot->large, length);
            if (!p) return;
            slot->large = p;
            slot->capacity = length;
        }
        dst = slot->large;
    }
    memcpy(dst, bytes, length);
    slot->length = length;
}
