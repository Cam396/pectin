#pragma once
#include "inputs.h"
#include "context.h"
#include "programs.h"
#include "packets.h"

// Draws use two fixed vertex layouts shared by the Metal entry points.
// Keep offsets coupled to the types that actually populate the buffers.
typedef struct {
    uint8_t stride, count, offset[4], components[4];
} PectinVertexLayout;

static const PectinVertexLayout pectin_quad = {
    sizeof(PectinQuadVertex), 3,
    { offsetof(PectinQuadVertex, x), offsetof(PectinQuadVertex, u), offsetof(PectinQuadVertex, r) },
    { 2, 2, 4 }
};
static const PectinVertexLayout pectin_mesh = {
    sizeof(PectinMeshVertex), 4,
    { offsetof(PectinMeshVertex, px), offsetof(PectinMeshVertex, nx),
      offsetof(PectinMeshVertex, r), offsetof(PectinMeshVertex, u) },
    { 3, 3, 4, 2 }
};

typedef struct {
    const uint32_t *constants;
    uint32_t storage[3];
} PectinBindings;

typedef struct {
    int pipe;
    const PectinVertexLayout *layout;
    uint32_t vertex, limit, first, count;
    uint32_t index, index_bytes, index_width;  // 0 for an array draw, 2 or 4 for indices
    PectinBindings bindings;
    bool cull, depth, write_depth;
    int blend;  // 0 opaque, 1 premultiplied, 2 straight
} PectinDraw;

// Return the CPU view and the GPU address of the same aligned allocation.
// A failed request still consumes any alignment padding in the stream.
static inline uint8_t *pectin_indirect(PectinRenderer *ctx, uint32_t alignment,
                                       uint32_t bytes, uint32_t *address) {
    const uint32_t mask = alignment - 1;
    const uint64_t start = ((uint64_t)ctx->pass.indirect_bytes + mask) & ~(uint64_t)mask;
    if (start > UINT32_MAX) return NULL;
    ctx->pass.indirect_bytes = (uint32_t)start;
    if (start + bytes > ctx->indirect.size || start + bytes > UINT32_MAX) return NULL;
    *address = ctx->indirect.gpuVa + ctx->pass.indirect_bytes;
    ctx->pass.indirect_bytes += bytes;
    return ctx->indirect.cpu + start;
}

static inline uint32_t pectin_uniform_word(const PectinRenderer *ctx, const PectinBindings *b,
                                           uint32_t kind, uint32_t arg) {
    switch (kind) {
    case PECTIN_VIEWPORT_X_SCALE: return fui(64.f * pectin_half_width(ctx));
    case PECTIN_VIEWPORT_Y_SCALE: return fui(64.f * -pectin_half_height(ctx));
    case PECTIN_VIEWPORT_Z_SCALE: return fui(1.f);
    case PECTIN_VIEWPORT_Z_OFFSET: return fui(0.f);
    case PECTIN_SSBO_OFFSET: return arg < 3 ? b->storage[arg] : 0;
    case PECTIN_TMU_CONFIG_P0:
    case PECTIN_TMU_CONFIG_P1:
        return b->storage[kind == PECTIN_TMU_CONFIG_P1] | (arg & 0xffffff);
    case PECTIN_WORK_GROUP_BASE: return 0;
    case PECTIN_INLINE_UBO: return b->constants ? b->constants[arg] : 0;
    default: return arg;
    }
}

static inline uint32_t pectin_uniforms(PectinRenderer *ctx, const PectinProgram *shader,
                                       const PectinBindings *bindings) {
    uint32_t gpu;
    uint32_t *words = (uint32_t *)pectin_indirect(ctx, 4, 4 * (shader->uniform_count + 2), &gpu);
    if (!words) return 0;
    for (unsigned i = 0; i < shader->uniform_count; i++) {
        const PectinUniform uniform = pectin_bindings[shader->first_uniform + i];
        words[i] = pectin_uniform_word(ctx, bindings, uniform.kind, uniform.value);
    }
    words[shader->uniform_count] = 0;  // QPU prefetch guard, followed by one padding word
    return gpu;
}

static inline void pectin_attributes(uint8_t *out, const PectinDraw *draw,
                                     const PectinPipeline *pipe) {
    const PectinVertexLayout *layout = draw->layout;
    for (unsigned i = 0; i < layout->count; i++) {
        const struct V3D71_GL_SHADER_STATE_ATTRIBUTE_RECORD attr = {
            .type = ATTRIBUTE_FLOAT,
            .vec_size = layout->components[i] % 4,  // four floats encode as zero
            .address = draw->vertex + layout->offset[i],
            .stride = layout->stride,
            .maximum_index = draw->limit,
            .number_of_values_read_by_vertex_shader = pipe->vertex.vattr_sizes[i],
            .number_of_values_read_by_coordinate_shader = pipe->coordinate.vattr_sizes[i],
        };
        V3D71_GL_SHADER_STATE_ATTRIBUTE_RECORD_pack(NULL, out, &attr);
        out += V3D71_GL_SHADER_STATE_ATTRIBUTE_RECORD_length;
    }
}

static inline bool pectin_shader_state(PectinRenderer *ctx, const PectinDraw *draw, uint32_t *gpu) {
    const PectinPipeline *p = &pectin_pipelines[draw->pipe];
    const PectinProgram *cs = &p->coordinate, *vs = &p->vertex, *fs = &p->fragment;
    const uint32_t coord = pectin_uniforms(ctx, cs, &draw->bindings);
    const uint32_t vertex = pectin_uniforms(ctx, vs, &draw->bindings);
    const uint32_t fragment = pectin_uniforms(ctx, fs, &draw->bindings);
    if (!coord || !vertex || !fragment) return false;

    const unsigned size = V3D71_GL_SHADER_STATE_RECORD_length +
                          V3D71_GL_SHADER_STATE_ATTRIBUTE_RECORD_length * draw->layout->count;
    uint8_t *out = pectin_indirect(ctx, 32, size, gpu);
    if (!out) return false;
    // On 7.1.10 the old implicit-varying bit inserts a primitive ID,
    // shifting each interpolated color and texture coordinate by one.
    _Static_assert(V3D71_GL_SHADER_STATE_RECORD_length == V3D71_GL_SHADER_STATE_RECORD_DRAW_INDEX_length,
                   "attribute record offset");
#define PECTIN_ENCODE_STATE(type) do { \
    const struct type state = { \
        .enable_clipping = true, \
        .fragment_shader_code_address = ctx->programs.gpuVa + fs->byte_offset, \
        .fragment_shader_uniforms_address = fragment, \
        .fragment_shader_4_way_threadable = fs->threads == 4, \
        .fragment_shader_start_in_final_thread_section = !!fs->single_seg, \
        .number_of_varyings_in_fragment_shader = fs->num_inputs, \
        .disable_implicit_point_line_varyings = !fs->impl_pl, \
        .do_scoreboard_wait_on_first_thread_switch = !!fs->lock_sb, \
        .fragment_shader_uses_real_pixel_centre_w_in_addition_to_centroid_w2 = !!fs->uses_center_w, \
        .turn_off_early_z_test = !!fs->disable_ez, \
        .fragment_shader_does_z_writes = !!fs->writes_z, \
        .coordinate_shader_code_address = ctx->programs.gpuVa + cs->byte_offset, \
        .coordinate_shader_uniforms_address = coord, \
        .coordinate_shader_4_way_threadable = cs->threads == 4, \
        .coordinate_shader_start_in_final_thread_section = !!cs->single_seg, \
        .coordinate_shader_input_vpm_segment_size = cs->vpm_in, \
        .coordinate_shader_output_vpm_segment_size = cs->vpm_out, \
        .min_coord_shader_input_segments_required_in_play = cs->As, \
        .min_coord_shader_output_segments_required_in_play_in_addition_to_vcm_cache_size = cs->Ve, \
        .vertex_shader_code_address = ctx->programs.gpuVa + vs->byte_offset, \
        .vertex_shader_uniforms_address = vertex, \
        .vertex_shader_4_way_threadable = vs->threads == 4, \
        .vertex_shader_start_in_final_thread_section = !!vs->single_seg, \
        .vertex_shader_input_vpm_segment_size = vs->vpm_in, \
        .vertex_shader_output_vpm_segment_size = vs->vpm_out, \
        .min_vertex_shader_input_segments_required_in_play = vs->As, \
        .min_vertex_shader_output_segments_required_in_play_in_addition_to_vcm_cache_size = vs->Ve, \
    }; \
    type##_pack(NULL, out, &state); \
} while (0)
    if (ctx->draw_index_record)
        PECTIN_ENCODE_STATE(V3D71_GL_SHADER_STATE_RECORD_DRAW_INDEX);
    else
        PECTIN_ENCODE_STATE(V3D71_GL_SHADER_STATE_RECORD);
#undef PECTIN_ENCODE_STATE
    pectin_attributes(out + V3D71_GL_SHADER_STATE_RECORD_length, draw, p);
    return true;
}

static inline void pectin_raster_state(PectinCommandStream *commands, const PectinDraw *draw) {
    PECTIN_PACKET(commands, CFG_BITS,
        .enable_forward_facing_primitive = true,
        .enable_reverse_facing_primitive = !draw->cull,
        .clockwise_primitives = true,  // screen Y points down
        .z_clipping_mode = V3D_Z_CLIP_MODE_ZERO_TO_ONE,
        .z_updates_enable = draw->write_depth,
        .depth_test_function = draw->depth ? V3D_COMPARE_FUNC_LESS : V3D_COMPARE_FUNC_ALWAYS,
        .blend_enable = draw->blend != 0);
    PECTIN_PACKET(commands, BLEND_ENABLES, .mask = draw->blend != 0);
    if (!draw->blend) return;
    PECTIN_PACKET(commands, BLEND_CFG,
        .render_target_mask = 1,
        .alpha_blend_mode = V3D_BLEND_MODE_ADD, .color_blend_mode = V3D_BLEND_MODE_ADD,
        .alpha_blend_dst_factor = V3D_BLEND_FACTOR_INV_SRC_ALPHA,
        .color_blend_dst_factor = V3D_BLEND_FACTOR_INV_SRC_ALPHA,
        .alpha_blend_src_factor = V3D_BLEND_FACTOR_ONE,
        .color_blend_src_factor = draw->blend == 1 ? V3D_BLEND_FACTOR_ONE : V3D_BLEND_FACTOR_SRC_ALPHA);
}

static inline int pectin_draw(PectinRenderer *ctx, PectinDraw draw) {
    if (!ctx || !ctx->pass.active || (unsigned)draw.pipe >= PECTIN_PIPELINE_COUNT || draw.count < 3) return 0;
    if (draw.index_width && (!draw.index || (draw.index_width != 2 && draw.index_width != 4))) return 0;
    PectinCommandStream *commands = &ctx->pass.binning;
    if ((size_t)(commands->cur - commands->base) + 256 > commands->cap) return 0;
    uint32_t state;
    if (!pectin_shader_state(ctx, &draw, &state)) return 0;

    pectin_raster_state(commands, &draw);
    PECTIN_PACKET(commands, GL_SHADER_STATE,
        .address = state, .number_of_attribute_arrays = draw.layout->count);
    if (draw.index_width) {
        PECTIN_PACKET(commands, INDEX_BUFFER_SETUP, .address = draw.index, .size = draw.index_bytes);
        PECTIN_PACKET(commands, INDEXED_PRIM_LIST,
            .mode = V3D_PRIM_TRIANGLES, .length = draw.count,
            .index_type = draw.index_width == 4 ? INDEX_TYPE_32_BIT : INDEX_TYPE_16_BIT);
    } else {
        PECTIN_PACKET(commands, VERTEX_ARRAY_PRIMS,
            .mode = V3D_PRIM_TRIANGLES, .length = draw.count, .index_of_first_vertex = draw.first);
    }
    ctx->pass.draws++;
    return 1;
}
