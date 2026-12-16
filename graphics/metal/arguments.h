#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// The fixed Metal argument record stores addresses, opaque resource IDs
// and sampler presence in eight-byte fields. Client offsets may be unaligned.
enum { PECTIN_ARGUMENT_BYTES = 512, PECTIN_ARGUMENT_ALIGN = 8 };

static inline size_t pectin_argument_offset(size_t offset, size_t element) {
    if (element > (SIZE_MAX - offset) / PECTIN_ARGUMENT_BYTES) return SIZE_MAX;
    return offset + element * PECTIN_ARGUMENT_BYTES;
}

static inline uint8_t *pectin_argument_slot(void *bytes, size_t length, size_t offset, size_t index) {
    if (!bytes || length < offset || index >= (length - offset) / sizeof(uint64_t)) return NULL;
    return (uint8_t *)bytes + offset + index * sizeof(uint64_t);
}

static inline void pectin_encode(uint8_t *field, uint64_t value) {
    memcpy(field, &value, sizeof value);
}

// IDs cross the boundary between the argument encoder and compositor.
// The low word contains 20 generation bits and 12 slot bits. The tag and
// the treatment of zero in either field are part of the existing ABI.
enum { PECTIN_TEXTURE_SLOTS = 4096 };
static const uint64_t pectin_texture_tag = 0x5241565900000000ULL;

typedef struct {
    uint64_t id;
    void *object;
} PectinTextureEntry;

typedef struct {
    uint32_t issued;
    PectinTextureEntry slots[PECTIN_TEXTURE_SLOTS];
} PectinTextureTable;

static inline unsigned pectin_texture_slot(uint64_t id) {
    return id & (PECTIN_TEXTURE_SLOTS - 1);
}

// The device holds its lock until lookup has also retained the result.
// Entries themselves do not own a retain on textures.
static inline uint64_t pectin_publish_texture(PectinTextureTable *table, void *object) {
    const uint32_t number = 1u + ++table->issued; // first token is 2
    const unsigned slot = pectin_texture_slot(number);
    const uint32_t generation = number / PECTIN_TEXTURE_SLOTS;
    const unsigned index = slot ? slot : 1;
    const uint64_t id = pectin_texture_tag | (generation ? generation : 1) * PECTIN_TEXTURE_SLOTS | index;
    table->slots[index] = (PectinTextureEntry){id, object};
    return id;
}

static inline void *pectin_find_texture(const PectinTextureTable *table, uint64_t id) {
    const PectinTextureEntry *entry = &table->slots[pectin_texture_slot(id)];
    return entry->id == id ? entry->object : NULL;
}

static inline void pectin_retire_texture(PectinTextureTable *table, uint64_t id, const void *object) {
    PectinTextureEntry *entry = &table->slots[pectin_texture_slot(id)];
    if (entry->object == object) *entry = (PectinTextureEntry){0};
}
