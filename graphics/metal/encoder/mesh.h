#pragma once
#include "../renderer/inputs.h"
#include <stdbool.h>
#include <string.h>

// Compact application vertex stream and vertex constants. Matrix storage
// is column-major. Depth uses the canvas width, independent of color pitch.
typedef struct {
    float x, y, z, nx, ny, nz;
    float r, g, b, a;
} PectinVertex;

typedef struct {
    float mvp[16], lightDir[4];
} PectinLighting;
_Static_assert(sizeof(PectinVertex) == 40 && sizeof(PectinLighting) == 80, "Vertex inputs");

// The app selects the vertex stride with the size of its uniform block.
// Metal permits byte offsets, so copy the compact form before reading it.
typedef struct {
    PectinMeshUniforms constants;
    bool has_uv;
} PectinMeshInput;

static inline PectinMeshInput pectin_mesh_input(const void *source, size_t length) {
    PectinMeshInput input = {0};
    PectinMeshUniforms *out = &input.constants;
    if (source && length >= sizeof *out) {
        memcpy(out, source, sizeof *out);
        input.has_uv = true;
        return input;
    }

    for (unsigned i = 0; i < 16; i += 5) out->mvp[i] = out->model[i] = 1;
    out->camPos[2] = 5;
    out->camPos[3] = .45f;
    if (source && length >= sizeof(PectinLighting)) {
        PectinLighting lighting;
        memcpy(&lighting, source, sizeof lighting);
        memcpy(out->mvp, lighting.mvp, sizeof lighting.mvp);
        memcpy(out->lightDir, lighting.lightDir, sizeof lighting.lightDir);
    } else {
        out->lightDir[1] = 1;
        out->lightDir[3] = .25f;
    }
    return input;
}
