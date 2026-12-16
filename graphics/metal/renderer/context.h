#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../../../drivers/gpu/jobs.h"

typedef struct {
    uint32_t handle, gpuVa;
    uint64_t size;
    uint8_t *cpu;
} PectinGpuBuffer;

typedef struct {
    uint8_t *base, *cur;
    uint32_t gpuBase, cap;
} PectinCommandStream;

typedef struct {
    uint32_t address, handle;
    size_t width, height, pitch;  // validate host dimensions before packet encoding
    uint32_t clear;
    bool load, depth;
} PectinRenderTarget;

// This is the entire lifetime of one render pass. Starting a new target
// resets its streams, cursors and referenced buffers together.
typedef struct {
    PectinRenderTarget target;
    PectinCommandStream binning, rendering;
    uint32_t indirect_bytes, vertex_bytes;
    uint32_t dependencies[28], dependency_count;
    uint32_t draws;
    bool active;
} PectinRenderPass;

typedef struct {
    mach_port_t conn;
    bool initialized, draw_index_record;
    PectinGpuBuffer programs, tiles, tile_state;
    PectinGpuBuffer binning, rendering, indirect, vertices;
    PectinRenderPass pass;
    struct {
        uint64_t passes, draws, dispatches, microseconds;
    } stats;
} PectinRenderer;

static inline float pectin_half_width(const PectinRenderer *ctx) {
    return ctx->pass.target.width * .5f;
}

static inline float pectin_half_height(const PectinRenderer *ctx) {
    return ctx->pass.target.height * .5f;
}
