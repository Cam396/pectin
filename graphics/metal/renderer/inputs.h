#pragma once
#include <stddef.h>
#include <stdint.h>

// Fixed vertex and uniform layouts consumed by the shader recipes.
// The compact mesh form stops at the UV pair.
typedef struct {
    float x, y, u, v;
    float r, g, b, a;
} PectinQuadVertex;

typedef struct {
    float px, py, pz, nx, ny, nz;
    float r, g, b, a, u, v;
} PectinMeshVertex;

typedef struct {
    float mvp[16], model[16];
    float lightDir[4], camPos[4];
    uint32_t texW, texH, texPitchU32, texFlags;
} PectinMeshUniforms;

typedef struct {
    uint32_t w, h, pitchU32;
    uint32_t flags, pitch1Bytes;
} PectinQuadUniforms;

_Static_assert(sizeof(PectinQuadVertex) == 32, "quad vertex stride");
_Static_assert(sizeof(PectinMeshVertex) == 48 && offsetof(PectinMeshVertex, u) == 40, "mesh UV layout");
_Static_assert(sizeof(PectinMeshUniforms) == 176 && offsetof(PectinMeshUniforms, texW) == 160, "mesh uniforms");
_Static_assert(sizeof(PectinQuadUniforms) == 20 && offsetof(PectinQuadUniforms, pitch1Bytes) == 16, "quad uniforms");
