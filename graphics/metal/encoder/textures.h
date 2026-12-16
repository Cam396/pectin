#pragma once

// Private state of the manually reference-counted Metal render encoder.
// Each bound slot owns one reference. Indirect resources are a separate
// ordered set used by the compositor when resolving an argument buffer.
enum {
    PECTIN_VERTEX_TEXTURES = 16,
    PECTIN_FRAGMENT_TEXTURES = 32,
    PECTIN_INDIRECT_TEXTURES = 32,
};

typedef struct {
    PectinV3DTexture *fragment[PECTIN_FRAGMENT_TEXTURES];
    PectinV3DTexture *vertex[PECTIN_VERTEX_TEXTURES];
    PectinV3DTexture *indirect[PECTIN_INDIRECT_TEXTURES];
    uint32_t indirect_count, fragment_mask;
} PectinEncoderTextures;

static inline PectinV3DTexture *pectin_as_texture(id object) {
    const char *name = object ? object_getClassName(object) : NULL;
    if (!name || strcmp(name, "PectinV3DTexture")) return nil;
    return (PectinV3DTexture *)object;
}

typedef enum { PECTIN_BIND_VERTEX, PECTIN_BIND_FRAGMENT } PectinTextureStage;

static void pectin_set_textures(PectinEncoderTextures *set, PectinTextureStage stage,
                                NSUInteger first, NSUInteger count, const id *textures) {
    const bool fragment = stage == PECTIN_BIND_FRAGMENT;
    const unsigned limit = fragment ? PECTIN_FRAGMENT_TEXTURES : PECTIN_VERTEX_TEXTURES;
    if (first >= limit) return;
    if (count > limit - first) count = limit - first;
    PectinV3DTexture **slots = fragment ? set->fragment : set->vertex;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned slot = (unsigned)first + i;
        PectinV3DTexture *next = textures ? pectin_as_texture(textures[i]) : nil;
        PectinV3DTexture *old = slots[slot];
        if (next == old) continue;
        slots[slot] = [next retain];
        if (fragment) {
            const uint32_t bit = 1u << slot;
            if (next) set->fragment_mask |= bit;
            else set->fragment_mask &= ~bit;
        }
        [old release];
    }
}

// Metal callers are responsible for resource lifetime. Our compositor
// additionally keeps the first distinct textures alive until encoder teardown.
static void pectin_use_textures(PectinEncoderTextures *set, const id *resources, NSUInteger count) {
    if (!resources) return;
    for (NSUInteger i = 0; i < count && set->indirect_count < PECTIN_INDIRECT_TEXTURES; ++i) {
        PectinV3DTexture *candidate = pectin_as_texture(resources[i]);
        if (!candidate) continue;
        unsigned position = 0;
        while (position < set->indirect_count && set->indirect[position] != candidate) ++position;
        if (position == set->indirect_count)
            set->indirect[set->indirect_count++] = [candidate retain];
    }
}

static void pectin_release_textures(PectinEncoderTextures *set) {
    for (unsigned i = 0; i < PECTIN_VERTEX_TEXTURES; ++i) [set->vertex[i] release];
    for (unsigned i = 0; i < PECTIN_FRAGMENT_TEXTURES; ++i) [set->fragment[i] release];
    for (unsigned i = 0; i < set->indirect_count; ++i) [set->indirect[i] release];
}
