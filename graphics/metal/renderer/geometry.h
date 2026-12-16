#pragma once
#include "draw.h"

// A pass has a bounded synchronization list in addition to its own
// command, indirect, dynamic vertex and destination buffers.
static inline void pectin_reference(PectinRenderer *ctx, uint32_t handle) {
    const unsigned capacity = sizeof ctx->pass.dependencies / sizeof ctx->pass.dependencies[0];
    if (!handle || ctx->pass.dependency_count >= capacity) return;
    for (unsigned i = 0; i < ctx->pass.dependency_count; i++)
        if (ctx->pass.dependencies[i] == handle) return;
    ctx->pass.dependencies[ctx->pass.dependency_count++] = handle;
}

static inline void *pectin_vertices(PectinRenderer *ctx, size_t count, size_t stride, uint32_t *gpu) {
    const uint64_t start = ((uint64_t)ctx->pass.vertex_bytes + 15) & ~15ULL;
    if (start > UINT32_MAX) return NULL;
    ctx->pass.vertex_bytes = (uint32_t)start;
    if (start > ctx->vertices.size || count > (ctx->vertices.size - start) / stride) return NULL;
    *gpu = ctx->vertices.gpuVa + ctx->pass.vertex_bytes;
    ctx->pass.vertex_bytes += (uint32_t)(count * stride);
    return ctx->vertices.cpu + start;
}

typedef struct {
    float x, y, width, height;
    float u0, v0, u1, v1;
    float r, g, b, a;
} PectinQuad;

static inline bool pectin_draw_quad(PectinRenderer *ctx, int pipe, PectinQuad q,
                                     PectinBindings bindings, uint32_t handle, int blend) {
    if (!ctx || !ctx->pass.active) return false;
    uint32_t address;
    PectinQuadVertex *out = pectin_vertices(ctx, 6, sizeof *out, &address);
    if (!out) return false;
    const float x[] = {2 * (q.x / ctx->pass.target.width) - 1, 2 * ((q.x + q.width) / ctx->pass.target.width) - 1};
    const float y[] = {1 - 2 * (q.y / ctx->pass.target.height), 1 - 2 * ((q.y + q.height) / ctx->pass.target.height)};
    const unsigned corners[] = {0, 1, 3, 0, 3, 2};
    for (unsigned i = 0; i < 6; i++) {
        const unsigned right = corners[i] & 1, bottom = corners[i] >> 1;
        out[i] = (PectinQuadVertex){ x[right], y[bottom], right ? q.u1 : q.u0,
                                  bottom ? q.v1 : q.v0, q.r, q.g, q.b, q.a };
    }
    pectin_reference(ctx, handle);
    return pectin_draw(ctx, (PectinDraw){
        .pipe = pipe, .layout = &pectin_quad, .vertex = address, .count = 6, .limit = 6,
        .bindings = bindings, .blend = blend,
    });
}

typedef struct {
    const void *data;
    size_t bytes, offset;
} PectinSpan;

static inline const uint8_t *pectin_element(PectinSpan span, size_t index, size_t stride) {
    if (!span.data || span.offset > span.bytes || index >= (span.bytes - span.offset) / stride)
        return NULL;
    return (const uint8_t *)span.data + span.offset + index * stride;
}

// The compact layout contains ten floats, ending immediately before UV.
// Indices can refer to either layout. Expand to one packed triangle stream.
typedef enum { PECTIN_STAGED, PECTIN_NO_SPACE, PECTIN_INVALID_MESH } PectinStage;

static inline PectinStage pectin_stage_mesh(PectinRenderer *ctx, PectinSpan vertices, bool with_uv,
                                      size_t first, size_t count, PectinSpan indices,
                                      unsigned index_width, uint32_t *address) {
    if (index_width && index_width != 2 && index_width != 4) return PECTIN_INVALID_MESH;
    const size_t stride = with_uv ? sizeof(PectinMeshVertex) : offsetof(PectinMeshVertex, u);
    const uint32_t saved = ctx->pass.vertex_bytes;
    PectinMeshVertex *out = pectin_vertices(ctx, count, sizeof *out, address);
    if (!out) return PECTIN_NO_SPACE;
    if (with_uv && !index_width) {
        const void *base = pectin_element(vertices, first, stride);
        if (!base || count > (vertices.bytes - vertices.offset) / stride - first) goto invalid;
        memcpy(out, base, count * stride);
        return PECTIN_STAGED;
    }
    for (size_t i = 0; i < count; i++) {
        size_t index = first + i;
        if (index < first) goto invalid;
        if (index_width) {
            const void *element = pectin_element(indices, i, index_width);
            if (!element) goto invalid;
            uint32_t value = 0;
            memcpy(&value, element, index_width);
            index = value;
        }
        const void *vertex = pectin_element(vertices, index, stride);
        if (!vertex) goto invalid;
        memcpy(out + i, vertex, stride);
        if (!with_uv) out[i].u = out[i].v = 0;
    }
    return PECTIN_STAGED;
invalid:
    ctx->pass.vertex_bytes = saved;
    return PECTIN_INVALID_MESH;
}

static inline void pectin_draw_mesh(PectinRenderer *ctx, uint32_t address, uint32_t first,
                                     uint32_t count, const PectinMeshUniforms *params, uint32_t texture,
                                     uint32_t handle, bool cull) {
    if (!address || count < 3) return;
    pectin_reference(ctx, handle);
    pectin_draw(ctx, (PectinDraw){
        .pipe = texture ? PECTIN_MESH_TEXTURE : PECTIN_MESH_LIT, .layout = &pectin_mesh,
        .vertex = address, .first = first, .count = count, .limit = first + count,
        .bindings = { (const uint32_t *)params, { texture } },
        .cull = cull, .depth = true, .write_depth = true,
    });
}
