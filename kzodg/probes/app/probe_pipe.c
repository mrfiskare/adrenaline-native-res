/* SPDX-License-Identifier: GPL-3.0-or-later */
/* M0.7: the CPU's share of KZODG's main picture as one pipeline, on a Vita.
 *   C0  copy the list out of uncached memory, as PSP RAM is for the plugin
 *   C1  probe_pipe.h: walk, compare, group, write indices into GPU memory
 *   C2  issue exactly C1's groups through GXM: programs, textures, state,
 *       uniforms with the game's own matrices, draws
 * Each is timed for both strides (probe_pipe.h "small step"), and both are
 * drawn. The same picture from both proves that this GPU takes a stream whose
 * stride is smaller than its vertex. The compared picture
 * is a map of all layers, not the game's look: in the timed pictures too every
 * texture is white, blending is one of two kinds, sprites are missing, and
 * nothing is lit. */
#include "probe_common.h"
#include "probe_pipe.h"
#include "probe_shaders.h"
#include "ge.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include <stdlib.h>
#include <string.h>

/* build.sh wraps these for the recorder of probe_swap.c; the timed path goes past it. */
extern __typeof__(sceGxmBeginScene) __real_sceGxmBeginScene;
extern __typeof__(sceGxmDraw) __real_sceGxmDraw;
extern __typeof__(sceGxmEndScene) __real_sceGxmEndScene;
extern __typeof__(sceGxmReserveFragmentDefaultUniformBuffer) __real_sceGxmReserveFragmentDefaultUniformBuffer;
extern __typeof__(sceGxmReserveVertexDefaultUniformBuffer) __real_sceGxmReserveVertexDefaultUniformBuffer;
extern __typeof__(sceGxmSetCullMode) __real_sceGxmSetCullMode;
extern __typeof__(sceGxmSetFragmentProgram) __real_sceGxmSetFragmentProgram;
extern __typeof__(sceGxmSetFragmentTexture) __real_sceGxmSetFragmentTexture;
extern __typeof__(sceGxmSetFrontDepthFunc) __real_sceGxmSetFrontDepthFunc;
extern __typeof__(sceGxmSetFrontDepthWriteEnable) __real_sceGxmSetFrontDepthWriteEnable;
extern __typeof__(sceGxmSetFrontStencilFunc) __real_sceGxmSetFrontStencilFunc;
extern __typeof__(sceGxmSetTwoSidedEnable) __real_sceGxmSetTwoSidedEnable;
extern __typeof__(sceGxmSetVertexProgram) __real_sceGxmSetVertexProgram;
extern __typeof__(sceGxmSetVertexStream) __real_sceGxmSetVertexStream;
extern __typeof__(sceGxmSetVertexUniformBuffer) __real_sceGxmSetVertexUniformBuffer;
extern __typeof__(sceGxmSetViewport) __real_sceGxmSetViewport;
extern __typeof__(sceGxmShaderPatcherCreateFragmentProgram) __real_sceGxmShaderPatcherCreateFragmentProgram;
extern __typeof__(sceGxmShaderPatcherCreateVertexProgram) __real_sceGxmShaderPatcherCreateVertexProgram;
extern __typeof__(sceGxmShaderPatcherRegisterProgram) __real_sceGxmShaderPatcherRegisterProgram;
extern __typeof__(sceGxmShaderPatcherReleaseFragmentProgram) __real_sceGxmShaderPatcherReleaseFragmentProgram;
extern __typeof__(sceGxmShaderPatcherReleaseVertexProgram) __real_sceGxmShaderPatcherReleaseVertexProgram;
extern __typeof__(sceGxmShaderPatcherUnregisterProgram) __real_sceGxmShaderPatcherUnregisterProgram;

#define PIPE_RAM   0x08000000u
#define PIPE_W     960u
#define PIPE_H     544u
#define PIPE_PITCH 1024u
#define PIPE_REPS  32u
#define PIPE_NOTE_V 8u /* notification slots of its own */
#define PIPE_NOTE_F 9u

enum { PIPE_GROUPS = 16384, PIPE_INDICES = 512 * 1024, PIPE_POOL = 1024 * 1024, PIPE_PROGRAMS = 64, PIPE_TEXTURES = 256, PIPE_UNIFORMS = 4096 };
enum { V_ONE, V_FOUR, V_EIGHT, V_COUNT };
enum { U_WVP, U_WORLD, U_VIEW, U_PROJ, U_FOG, U_VIEWPORT, U_UVSCALE, U_FORMAT, U_RAWUV, U_MATERIAL, U_COLORS, U_SKIN, U_BONES, U_COUNT };
static const char *const k_uniforms[U_COUNT] = {
    "wvp", "uWorld", "uView", "uProj", "uFog", "uViewport", "uUvScale", "uFormat", "uRawUv", "uMaterial", "uColors", "uSkin", "uBones",
};

typedef struct { uint32_t magic, memory, rows, words, writes, blobs, address, display; } PipeHeader;
typedef struct {
    const SceGxmProgram *program;
    SceGxmShaderPatcherId id;
    int slot[U_COUNT];
    uint32_t bytes, bones;
} PipeVertex;
typedef struct { uint32_t vtype, step, variant; SceGxmVertexProgram *vp; } PipeProgram;
typedef struct { uint32_t key; SceGxmTexture tex; } PipeTexture;
typedef struct { uint32_t draws, vertex_programs, fragment_programs, textures, uniforms, uniform_bytes, fragment_uniforms, states; } PipeCounts;

static struct {
    PipeVertex vertex[V_COUNT];
    PipeProgram programs[PIPE_PROGRAMS];
    unsigned nprograms;
    PipeTexture textures[PIPE_TEXTURES];
    SceGxmShaderPatcherId fid;
    SceGxmFragmentProgram *fp[3]; /* opaque, blended, added */
    int fog_slot;
    uint32_t fbytes;
    SceGxmRenderTarget *rt;
    SceGxmColorSurface color;
    SceGxmDepthStencilSurface depth;
    ProbeBlock guest, index, color_mem, depth_mem, white;
    float shadow[PIPE_UNIFORMS / 4u];
    uint32_t hunt; /* the last scene's number, KZ_HANG_HUNT only */
} P;

static volatile uint32_t g_pipe_sink;
__attribute__((unused)) static void pipe_evict(uint8_t *buf, size_t bytes, uint32_t seed) {
    uint32_t s = seed;
    for (size_t i = 0; i < bytes; i += 32u) { buf[i] ^= (uint8_t)s; s += buf[i]; }
    g_pipe_sink = s;
}

static inline float f24(uint32_t val) { union { uint32_t u; float f; } v = { val << 8 }; return v.f; }

/* The GE keeps matrices by columns, the program takes rows. */
static void rows3(float *to, const uint32_t *m) {
    for (unsigned r = 0; r < 3u; ++r) for (unsigned c = 0; c < 4u; ++c) to[4u * r + c] = f24(m[3u * c + r]);
}
static void rows4(float *to, const uint32_t *m) {
    for (unsigned r = 0; r < 4u; ++r) for (unsigned c = 0; c < 4u; ++c) to[4u * r + c] = f24(m[4u * c + r]);
}

static int pipe_programs(void) {
    static const unsigned char *const bins[V_COUNT] = { nr_raw_plain_v_gxp, nr_raw_plain4_v_gxp, nr_raw_v_gxp };
    static const uint32_t bones[V_COUNT] = { 1u, 4u, 8u };
    for (unsigned i = 0; i < V_COUNT; ++i) {
        PipeVertex *v = &P.vertex[i];
        v->program = (const SceGxmProgram *)bins[i];
        int rc = __real_sceGxmShaderPatcherRegisterProgram(g_gpu.patch, v->program, &v->id);
        if (rc) return rc;
        v->bytes = (sceGxmProgramGetDefaultUniformBufferSize(v->program) + 15u) & ~15u;
        v->bones = bones[i];
        probe_log("M07_PROGRAM bones=%u uniform_bytes=%u\n", bones[i], v->bytes);
        if (v->bytes > PIPE_UNIFORMS) return -80;
        for (unsigned u = 0; u < U_COUNT; ++u) {
            const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(v->program, k_uniforms[u]);
            v->slot[u] = p && sceGxmProgramParameterGetCategory(p) == SCE_GXM_PARAMETER_CATEGORY_UNIFORM
                ? (int)sceGxmProgramParameterGetResourceIndex(p) : -1;
        }
        if (v->slot[U_WVP] < 0 || v->slot[U_WORLD] < 0 || v->slot[U_PROJ] < 0 || v->slot[U_BONES] < 0) return -81;
    }
    const SceGxmProgram *f = (const SceGxmProgram *)nr_textured_nospec_f_gxp;
    int rc = __real_sceGxmShaderPatcherRegisterProgram(g_gpu.patch, f, &P.fid);
    if (rc) return rc;
    const SceGxmProgramParameter *fog = sceGxmProgramFindParameterByName(f, "uFogAndScale");
    if (!fog) return -82;
    P.fog_slot = (int)sceGxmProgramParameterGetResourceIndex(fog);
    P.fbytes = (sceGxmProgramGetDefaultUniformBufferSize(f) + 15u) & ~15u;
    static const SceGxmBlendInfo add = {
        .colorMask = SCE_GXM_COLOR_MASK_ALL, .colorFunc = SCE_GXM_BLEND_FUNC_ADD, .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
        .colorSrc = SCE_GXM_BLEND_FACTOR_ONE, .colorDst = SCE_GXM_BLEND_FACTOR_ONE,
        .alphaSrc = SCE_GXM_BLEND_FACTOR_ONE, .alphaDst = SCE_GXM_BLEND_FACTOR_ZERO,
    }, blend = {
        .colorMask = SCE_GXM_COLOR_MASK_ALL, .colorFunc = SCE_GXM_BLEND_FUNC_ADD, .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
        .colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA, .colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaSrc = SCE_GXM_BLEND_FACTOR_ONE, .alphaDst = SCE_GXM_BLEND_FACTOR_ZERO,
    };
    for (unsigned i = 0; i < 3u; ++i) {
        rc = __real_sceGxmShaderPatcherCreateFragmentProgram(g_gpu.patch, P.fid, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
            SCE_GXM_MULTISAMPLE_NONE, i == 2u ? &add : i ? &blend : NULL, P.vertex[V_ONE].program, &P.fp[i]);
        if (rc) return rc;
    }
    return 0;
}

/* The vertex program that reads this PSP format with this stride. */
static const PipeProgram *pipe_program(const KzpGroup *g, int *rc_out) {
    const uint32_t vt = g->vtype & 0x81dfffu;
    const uint32_t variant = g->bones <= 1u ? V_ONE : g->bones <= 4u ? V_FOUR : V_EIGHT;
    for (unsigned i = 0; i < P.nprograms; ++i)
        if (P.programs[i].vtype == vt && P.programs[i].step == g->step) return &P.programs[i];
    if (P.nprograms == PIPE_PROGRAMS) { *rc_out = -83; return NULL; }
    static const uint8_t bytes[4] = { 0, 1, 2, 4 };
    static const uint8_t whole[4] = { SCE_GXM_ATTRIBUTE_FORMAT_U8, SCE_GXM_ATTRIBUTE_FORMAT_U8, SCE_GXM_ATTRIBUTE_FORMAT_U16, SCE_GXM_ATTRIBUTE_FORMAT_F32 };
    static const uint8_t sign[4] = { SCE_GXM_ATTRIBUTE_FORMAT_S8, SCE_GXM_ATTRIBUTE_FORMAT_S8, SCE_GXM_ATTRIBUTE_FORMAT_S16, SCE_GXM_ATTRIBUTE_FORMAT_F32 };
    const uint32_t tt = vt & 3u, ct = vt >> 2 & 7u, nt = vt >> 5 & 3u, pt = vt >> 7 & 3u, wt = vt >> 9 & 3u;
    uint32_t at = bytes[wt] * g->bones, tex_at = 0, color_at = 0, position_at;
    if (tt) { at = kzodg_cpu_align(at, bytes[tt]); tex_at = at; at += 2u * bytes[tt]; }
    if (ct) { at = kzodg_cpu_align(at, ct == 7u ? 4u : 2u); color_at = at; at += ct == 7u ? 4u : 2u; }
    if (nt) { at = kzodg_cpu_align(at, bytes[nt]); at += 3u * bytes[nt]; }
    if (!pt) { *rc_out = -84; return NULL; }
    position_at = kzodg_cpu_align(at, bytes[pt]);
    const PipeVertex *v = &P.vertex[variant];
    const struct { const char *name; uint32_t at, format, n; } all[] = {
        { "aPosition", position_at, sign[pt], 3u },
        { "aTexcoord", tex_at, tt ? whole[tt] : SCE_GXM_ATTRIBUTE_FORMAT_U8, 2u },
        { "aColorBytes", color_at, SCE_GXM_ATTRIBUTE_FORMAT_U8, 2u },
        { "aColor32", color_at, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4u },
        { "aWeight", 0u, whole[wt], 1u },
        { "aWeights0", 0u, whole[wt], g->bones > 4u ? 4u : g->bones ? g->bones : 1u },
        { "aWeights1", g->bones > 4u ? 4u * bytes[wt] : 0u, whole[wt], g->bones > 4u ? g->bones - 4u : 1u },
        { "aNormal", 0u, SCE_GXM_ATTRIBUTE_FORMAT_S8, 3u },
    };
    SceGxmVertexAttribute attributes[8];
    unsigned n = 0;
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; ++i) {
        const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(v->program, all[i].name);
        if (!p || sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) continue;
        attributes[n++] = (SceGxmVertexAttribute){ .offset = (uint16_t)all[i].at, .format = (uint8_t)all[i].format,
            .componentCount = (uint8_t)all[i].n, .regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p) };
    }
    SceGxmVertexStream stream = { .stride = g->step, .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
    PipeProgram *made = &P.programs[P.nprograms];
    int rc = __real_sceGxmShaderPatcherCreateVertexProgram(g_gpu.patch, v->id, attributes, n, &stream, 1, &made->vp);
    probe_log("M07_FORMAT vtype=%06x size=%u step=%u bones=%u attributes=%u rc=%08x\n",
              (unsigned)vt, g->size, g->step, g->bones, n, (unsigned)rc);
    if (rc) { *rc_out = rc; return NULL; }
    made->vtype = vt; made->step = g->step; made->variant = variant;
    ++P.nprograms;
    return made;
}

/* A stand-in for the texture cache's answer: found by address, size, format
 * and palette, as a real one would be; the texels are always white. */
static const SceGxmTexture *pipe_texture(const uint32_t *r) {
    uint32_t key = r[0xa0] ^ r[0xa8] * 0x9e3779b1u ^ r[0xb8] * 0x85ebca6bu ^ r[0xc3] << 20 ^ r[0xb0] * 31u ^ r[0xc5] << 8 ^ r[0xc6] << 4 ^ r[0xc7];
    key |= 1u;
    uint32_t at = (key * 0x9e3779b1u) >> 24;
    for (unsigned i = 0; i < PIPE_TEXTURES; ++i, at = (at + 1u) & (PIPE_TEXTURES - 1u)) {
        PipeTexture *t = &P.textures[at];
        if (t->key == key) return &t->tex;
        if (!t->key) {
            if (sceGxmTextureInitLinear(&t->tex, P.white.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 1)) return NULL;
            t->key = key;
            return &t->tex;
        }
    }
    return &P.textures[at].tex;
}

static void put(const PipeVertex *v, unsigned which, const float *from, unsigned floats) {
    if (v->slot[which] >= 0) memcpy(P.shadow + v->slot[which], from, floats * 4u);
}

/* All that GXM is told for C1's groups. `proof` adds a little light for every
 * layer instead of blending and hiding, so that each triangle leaves a trace. */
static int pipe_issue(SceGxmContext *ctx, const KzpOut *out, const KzpStats *stats, int proof,
                      const SceGxmNotification *vn, const SceGxmNotification *fn, uint64_t *done, PipeCounts *counts) {
    static const SceGxmDepthFunc depth[8] = {
        SCE_GXM_DEPTH_FUNC_NEVER, SCE_GXM_DEPTH_FUNC_ALWAYS, SCE_GXM_DEPTH_FUNC_EQUAL, SCE_GXM_DEPTH_FUNC_NOT_EQUAL,
        SCE_GXM_DEPTH_FUNC_LESS, SCE_GXM_DEPTH_FUNC_LESS_EQUAL, SCE_GXM_DEPTH_FUNC_GREATER, SCE_GXM_DEPTH_FUNC_GREATER_EQUAL,
    };
    static const float weight_scale[4] = { 1.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    static const float position_scale[4] = { 1.0f, 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f };
    static const float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    static const float flat_z[4] = { 0, 0, 2.0f / 65535.0f, -1.0f }, one4[4] = { 1, 1, 1, 1 };
    static const float white[4] = { 255.0f, 255.0f, 255.0f, 255.0f }, none[4] = { 0, 0, 0, 0 }, no_fog[4] = { 0, 1.0f, 1.0f, 0 };
    static const float no_clip[4] = { 16777216.0f, 16777216.0f, 16777216.0f, 16777216.0f };
    float ortho[16];
    probe_make_ortho(ortho, 480.0f, 272.0f);
    memset(counts, 0, sizeof *counts);

    int rc = __real_sceGxmBeginScene(ctx, 0, P.rt, NULL, NULL, NULL, &P.color, &P.depth);
    if (rc) return rc;
    sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);
    __real_sceGxmSetTwoSidedEnable(ctx, SCE_GXM_TWO_SIDED_DISABLED);
    __real_sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    __real_sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xff, 0);
    memset(P.shadow, 0, sizeof P.shadow);
    const PipeProgram *program = NULL;
    const PipeVertex *v = NULL;
    const SceGxmFragmentProgram *fp = NULL;
    uint32_t held_state = ~0u, held_matrices = ~0u, held_bone = ~0u, held_through = 2u, held_vtype = ~0u;
    const uint32_t *r = NULL;
    for (uint32_t i = 0; i < stats->groups; ++i) {
        const KzpGroup *g = &out->groups[i];
        if (!g->count) continue;
        const uint32_t through = g->vtype >> 23 & 1u;
        const int new_state = g->state != held_state || through != held_through;
        int new_uniforms = 0, all = 0;
        r = out->pool + g->state;

        if (!program || g->vtype != held_vtype || g->step != program->step) {
            const PipeProgram *next = pipe_program(g, &rc);
            if (!next) { __real_sceGxmEndScene(ctx, NULL, NULL); return rc; }
            if (next != program) {
                program = next;
                __real_sceGxmSetVertexProgram(ctx, program->vp);
                ++counts->vertex_programs;
                all = v != &P.vertex[program->variant];
                v = &P.vertex[program->variant];
                if (program->variant == V_EIGHT) __real_sceGxmSetVertexUniformBuffer(ctx, 1, no_clip);
            }
            held_vtype = g->vtype;
            new_uniforms = 1; /* the format's scales */
            const float format[4] = { through ? 1.0f : position_scale[g->vtype >> 7 & 3u], (float)(g->vtype >> 2 & 7u), 0, 0 };
            put(v, U_FORMAT, format, 4u);
        }
        if (all) {
            put(v, U_WVP, ortho, 16u); put(v, U_UVSCALE, one4, 2u); put(v, U_MATERIAL, white, 4u); put(v, U_COLORS, none, 4u);
            const float format[4] = { through ? 1.0f : position_scale[g->vtype >> 7 & 3u], (float)(g->vtype >> 2 & 7u), 0, 0 };
            put(v, U_FORMAT, format, 4u);
        }
        if (new_state) {
            ++counts->states;
            const uint32_t clear = r[0xd3] & 1u;
            const SceGxmFragmentProgram *want = P.fp[proof ? 2 : !clear && (r[0x21] & 1u)];
            __real_sceGxmSetFrontDepthFunc(ctx, proof || clear || !(r[0x23] & 1u) ? SCE_GXM_DEPTH_FUNC_ALWAYS : depth[r[0xde] & 7u]);
            __real_sceGxmSetFrontDepthWriteEnable(ctx, !proof && (clear ? r[0xd3] >> 10 & 1u : (r[0x23] & 1u) && !(r[0xe7] & 1u))
                ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED);
            const SceGxmTexture *t = pipe_texture(r);
            if (!t) { __real_sceGxmEndScene(ctx, NULL, NULL); return -85; }
            __real_sceGxmSetFragmentTexture(ctx, 0, t);
            ++counts->textures;
            if (want != fp) { fp = want; __real_sceGxmSetFragmentProgram(ctx, fp); ++counts->fragment_programs; }
            void *u = NULL;
            rc = __real_sceGxmReserveFragmentDefaultUniformBuffer(ctx, &u);
            if (rc) { __real_sceGxmEndScene(ctx, NULL, NULL); return rc; }
            const float fog[4] = { (float)(r[0xcf] & 255u), (float)(r[0xcf] >> 8 & 255u), (float)(r[0xcf] >> 16 & 255u), proof ? 1.0f / 32.0f : r[0xc9] >> 16 & 1u ? 2.0f : 1.0f };
            memset(u, 0, P.fbytes);
            memcpy((float *)u + P.fog_slot, fog, 16);
            ++counts->fragment_uniforms;
        }
        if (new_state || all) {
            const float zs = through ? 0.5f : f24(r[0x44]) / 65535.0f, zc = through ? 0.5f : f24(r[0x47]) / 65535.0f;
            __real_sceGxmSetViewport(ctx, PIPE_W / 2.0f, PIPE_W / 2.0f, PIPE_H / 2.0f, -(PIPE_H / 2.0f), 0.5f + 0.5f * (zc + zs), zs);
            const float view[4] = { f24(r[0x45]) - (float)(r[0x4c] & 0xffffu) / 16.0f, f24(r[0x46]) - (float)(r[0x4d] & 0xffffu) / 16.0f, f24(r[0x42]), f24(r[0x43]) };
            static const float plain[4] = { 0, 0, 1.0f, 1.0f };
            put(v, U_VIEWPORT, through ? plain : view, 4u);
            const float fog[4] = { 1.0f, f24(r[0xcd]), f24(r[0xce]), 0 };
            put(v, U_FOG, !proof && !through && (r[0x1f] & 1u) ? fog : no_fog, 4u);
            const float uv[4] = { f24(r[0x48]), f24(r[0x49]), f24(r[0x4a]), f24(r[0x4b]) };
            put(v, U_RAWUV, uv, 4u);
            held_state = g->state;
            new_uniforms = 1;
        }
        if (all || g->matrices != held_matrices || through != held_through) {
            float m[16];
            if (through) {
                memcpy(m, identity, sizeof m);
                put(v, U_WORLD, m, 12u); put(v, U_VIEW, m, 12u);
                memcpy(m + 8, flat_z, 16);
                put(v, U_PROJ, m, 16u);
            } else {
                rows3(m, out->pool + g->matrices); put(v, U_WORLD, m, 12u);
                rows3(m, out->pool + g->matrices + 12u); put(v, U_VIEW, m, 12u);
                rows4(m, out->pool + g->matrices + 24u); put(v, U_PROJ, m, 16u);
            }
            held_matrices = g->matrices;
            held_through = through;
            new_uniforms = 1;
        }
        if (all || g->bone != held_bone || (g->changed & KZP_BONE) || new_uniforms) {
            const float skin[4] = { g->bones ? 1.0f : 0.0f, g->bones ? weight_scale[g->vtype >> 9 & 3u] : 0.0f, g->bones ? 0.0f : 1.0f, 0 };
            float *to = P.shadow + v->slot[U_BONES];
            if (g->bones) {
                for (uint32_t b = 0; b < v->bones; ++b)
                    if (b < g->bones) rows3(to + 12u * b, out->pool + g->bone + 12u * b);
                    else memset(to + 12u * b, 0, 48u);
            } else memcpy(to, identity, 48u);
            put(v, U_SKIN, skin, 4u);
            held_bone = g->bone;
            new_uniforms = 1;
        }
        if (new_uniforms) {
            void *u = NULL;
            rc = __real_sceGxmReserveVertexDefaultUniformBuffer(ctx, &u);
            if (rc) { __real_sceGxmEndScene(ctx, NULL, NULL); return rc; }
            memcpy(u, P.shadow, v->bytes);
            ++counts->uniforms;
            counts->uniform_bytes += v->bytes;
        }
        rc = __real_sceGxmSetVertexStream(ctx, 0, (const uint8_t *)P.guest.ptr + (g->base - PIPE_RAM));
        if (!rc) rc = __real_sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, out->index + g->first, g->count);
        if (rc) { __real_sceGxmEndScene(ctx, NULL, NULL); return rc; }
        ++counts->draws;
    }
    rc = __real_sceGxmEndScene(ctx, vn, fn);
    *done = sceKernelGetProcessTimeWide();
    return rc;
}

static int pipe_open(uint32_t guest_bytes) {
    int rc = 0;
    if ((rc = probe_alloc_block("pipe-guest", guest_bytes + 256u, PROBE_MEM_MAIN_RW, &P.guest, NULL)) < 0) return rc;
    if ((rc = probe_alloc_block("pipe-index", PIPE_INDICES * 2u, PROBE_MEM_MAIN_RW, &P.index, NULL)) < 0) return rc;
    if ((rc = probe_alloc_block("pipe-color", PIPE_PITCH * PIPE_H * 4u, PROBE_MEM_MAIN_RW, &P.color_mem, NULL)) < 0) return rc;
    if ((rc = probe_alloc_block("pipe-depth", PIPE_PITCH * PIPE_H * 4u, PROBE_MEM_MAIN_RW, &P.depth_mem, NULL)) < 0) return rc;
    if ((rc = probe_alloc_block("pipe-white", 4096u, PROBE_MEM_MAIN_RW, &P.white, NULL)) < 0) return rc;
    memset(P.white.ptr, 0xff, 4096u);
    rc = sceGxmColorSurfaceInit(&P.color, SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
        SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, PIPE_W, PIPE_H, PIPE_PITCH, P.color_mem.ptr);
    if (rc) return rc;
    rc = sceGxmDepthStencilSurfaceInit(&P.depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, PIPE_PITCH, P.depth_mem.ptr, NULL);
    if (rc) return rc;
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&P.depth, 0.0f);
    SceGxmRenderTargetParams rt;
    memset(&rt, 0, sizeof rt);
    rt.width = PIPE_W; rt.height = PIPE_H; rt.scenesPerFrame = 1; rt.driverMemBlock = -1;
    rt.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rt, &P.rt)) < 0) return rc;
    return pipe_programs();
}

static void pipe_close(void) {
    sceGxmFinish(g_gpu.ctx);
    /* Nothing the shared context still has bound may go before it is new. */
    probe_gpu_reset_context();
    for (unsigned i = 0; i < P.nprograms; ++i) __real_sceGxmShaderPatcherReleaseVertexProgram(g_gpu.patch, P.programs[i].vp);
    for (unsigned i = 0; i < 3u; ++i) if (P.fp[i]) __real_sceGxmShaderPatcherReleaseFragmentProgram(g_gpu.patch, P.fp[i]);
    if (P.fid) __real_sceGxmShaderPatcherUnregisterProgram(g_gpu.patch, P.fid);
    for (unsigned i = 0; i < V_COUNT; ++i) if (P.vertex[i].id) __real_sceGxmShaderPatcherUnregisterProgram(g_gpu.patch, P.vertex[i].id);
    if (P.rt) sceGxmDestroyRenderTarget(P.rt);
    ProbeBlock *const blocks[] = { &P.white, &P.depth_mem, &P.color_mem, &P.index, &P.guest };
    for (unsigned i = 0; i < sizeof blocks / sizeof blocks[0]; ++i) if (blocks[i]->ptr) probe_free_block(blocks[i]);
    memset(&P, 0, sizeof P);
}

/* The proof starts from black. In Vita3K a plain memset doesn't reach a drawn
 * surface, so a rectangle of the PSP's through mode does it, behind the recording. */
static int pipe_black(uint32_t guest_bytes) {
    static const int16_t corner[4][2] = { { 0, 0 }, { 480, 0 }, { 0, 272 }, { 480, 272 } };
    static const uint16_t order[6] = { 0, 1, 2, 2, 1, 3 };
    static uint32_t pool[KZP_POOL_STATE + 52u];
    KzpGroup g = { .count = 6, .base = PIPE_RAM + guest_bytes, .vtype = 0x80011cu, .size = 12, .step = 12, .matrices = KZP_POOL_STATE };
    KzpStats stats = { .groups = 1 };
    KzpOut out = { &g, 1, (uint16_t *)((uint8_t *)P.guest.ptr + guest_bytes + 64u), 6, pool, sizeof pool / 4u };
    PipeCounts counts;
    uint64_t end;
    for (unsigned i = 0; i < 4u; ++i) {
        uint8_t *v = (uint8_t *)P.guest.ptr + guest_bytes + 12u * i;
        memset(v, 0, 12u);
        memcpy(v + 4, corner[i], 4u);
    }
    memcpy(out.index, order, sizeof order);
    pool[0xd3] = 1u; /* clear mode: nothing blends or hides */
    return pipe_issue(g_gpu.ctx, &out, &stats, 0, NULL, NULL, &end, &counts);
}

static uint32_t pipe_crc(uint32_t *copy, uint32_t *covered) {
    const uint32_t *c = P.color_mem.ptr;
    uint32_t rows[PIPE_H];
    *covered = 0;
    for (unsigned y = 0; y < PIPE_H; ++y) {
        memcpy(copy + y * PIPE_W, c + y * PIPE_PITCH, PIPE_W * 4u);
        rows[y] = probe_crc32((const uint8_t *)(copy + y * PIPE_W), PIPE_W * 4u);
        for (unsigned x = 0; x < PIPE_W; ++x) *covered += (copy[y * PIPE_W + x] & 0xffffffu) != 0u;
    }
    return probe_crc32((const uint8_t *)rows, sizeof rows);
}

#ifndef KZ_HANG_HUNT
int run_probe_m07_pipe(const char *tag, const char *path, uint32_t picture) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) { probe_log("M07_PIPE tag=%s skipped reason=missing_gep\n", tag); return 0; }
    probe_set_game_clocks();
    probe_log("M07_PIPE tag=%s start\n", tag);
    probe_log_clocks("m07_pipe");
    PipeHeader h;
    int rc = -86;
    uint32_t *cached = NULL, *pool = NULL, *pics[2] = { NULL, NULL };
    KzpGroup *groups = NULL;
    KzpWork *work = NULL;
    uint8_t *evict = NULL;
    const size_t evict_bytes = 4u * 1024u * 1024u;
    if (sceIoRead(fd, &h, sizeof h) != (int)sizeof h || h.magic != 0x46504547u || !h.memory || h.memory > 8u * 1024u * 1024u || h.words > h.memory / 4u) goto done;
    cached = malloc(h.memory);
    pool = malloc(PIPE_POOL * 4u);
    groups = malloc(PIPE_GROUPS * sizeof *groups);
    work = malloc(sizeof *work);
    evict = malloc(evict_bytes);
    for (unsigned i = 0; i < 2u; ++i) pics[i] = malloc(PIPE_W * PIPE_H * 4u);
    if (!cached || !pool || !groups || !work || !evict || !pics[0] || !pics[1]) { rc = -87; goto done; }
    if (sceIoRead(fd, cached, h.memory) != (int)h.memory) { rc = -88; goto done; }
    for (uint32_t i = 0; i < h.words; ++i) if (!ge_accepts(cached[i])) cached[i] = 0;
    memset(evict, 0x5a, evict_bytes);
    if ((rc = pipe_open(h.memory)) != 0) goto done;
    memcpy(P.guest.ptr, cached, h.memory);

    const unsigned reps = g_gpu.fast_mode ? 3u : 30u;
    uint32_t t0[PIPE_REPS], t1[PIPE_REPS], t2[PIPE_REPS], tv[PIPE_REPS], tf[PIPE_REPS], mn, md, mx, crc[2] = { 0, 0 };
    const KzpOut out = { groups, PIPE_GROUPS, P.index.ptr, PIPE_INDICES, pool, PIPE_POOL };
    volatile uint32_t *nv = sceGxmGetNotificationRegion() + PIPE_NOTE_V, *nf = sceGxmGetNotificationRegion() + PIPE_NOTE_F;

    for (unsigned k = 0; k < reps; ++k) {
        pipe_evict(evict, evict_bytes, 700u + k);
        const uint64_t a = sceKernelGetProcessTimeWide();
        memcpy(cached, P.guest.ptr, h.words * 4u);
        t0[k] = (uint32_t)(sceKernelGetProcessTimeWide() - a);
    }
    probe_stats_minmax_u32(t0, reps, &mn, &md, &mx);
    probe_log("M07_C0 tag=%s reps=%u min_us=%u med_us=%u max_us=%u bytes=%u\n", tag, reps, mn, md, mx, (unsigned)(h.words * 4u));

    for (int small = 0; small < 2; ++small) {
        const char *name = small ? "small_step" : "same_stride";
        KzpStats stats;
        PipeCounts counts;
        uint64_t end = 0;
        /* Once without the clock: it makes the programs. */
        kzp_group(cached, h.words, (const uint8_t *)cached, h.memory, PIPE_RAM, h.address, small, work, &out, &stats);
        if (stats.overflow) { probe_log("M07_ERR tag=%s mode=%s overflow\n", tag, name); rc = -89; goto close; }
        rc = pipe_issue(g_gpu.ctx, &out, &stats, 0, NULL, NULL, &end, &counts);
        sceGxmFinish(g_gpu.ctx);
        if (rc) { probe_log("M07_ERR tag=%s mode=%s issue rc=%08x\n", tag, name, (unsigned)rc); goto close; }
        for (unsigned k = 0; k < reps; ++k) {
            const SceGxmNotification vn = { .address = nv, .value = *nv + 1u }, fn = { .address = nf, .value = *nf + 1u };
            pipe_evict(evict, evict_bytes, 800u + k);
            uint64_t a = sceKernelGetProcessTimeWide();
            kzp_group(cached, h.words, (const uint8_t *)cached, h.memory, PIPE_RAM, h.address, small, work, &out, &stats);
            t1[k] = (uint32_t)(sceKernelGetProcessTimeWide() - a);
            pipe_evict(evict, evict_bytes, 900u + k);
            a = sceKernelGetProcessTimeWide();
            rc = pipe_issue(g_gpu.ctx, &out, &stats, 0, &vn, &fn, &end, &counts);
            if (rc) goto close;
            t2[k] = (uint32_t)(end - a);
            if ((rc = probe_wait_notify(nv, vn.value, 10000000u)) < 0) goto close;
            tv[k] = (uint32_t)(sceKernelGetProcessTimeWide() - end);
            if ((rc = probe_wait_notify(nf, fn.value, 10000000u)) < 0) goto close;
            tf[k] = (uint32_t)(sceKernelGetProcessTimeWide() - end);
            rc = 0;
        }
        probe_log("M07_GROUPS tag=%s mode=%s prims=%u groups=%u indices=%u sprites=%u other=%u split_state=%u split_matrix=%u split_vertex=%u split_barrier=%u only_vertex=%u bad=%u\n",
            tag, name, stats.prims, stats.groups, stats.indices, stats.sprites, stats.other, stats.split_state, stats.split_matrix,
            stats.split_vertex, stats.split_barrier, stats.vertex_only, stats.bad_index);
        probe_stats_minmax_u32(t1, reps, &mn, &md, &mx);
        probe_log("M07_C1 tag=%s mode=%s reps=%u min_us=%u med_us=%u max_us=%u cpu=%d\n", tag, name, reps, mn, md, mx, scePowerGetArmClockFrequency());
        probe_stats_minmax_u32(t2, reps, &mn, &md, &mx);
        probe_log("M07_C2 tag=%s mode=%s reps=%u min_us=%u med_us=%u max_us=%u draws=%u vertex_programs=%u fragment_programs=%u textures=%u uniforms=%u uniform_bytes=%u fragment_uniforms=%u states=%u\n",
            tag, name, reps, mn, md, mx, counts.draws, counts.vertex_programs, counts.fragment_programs, counts.textures,
            counts.uniforms, counts.uniform_bytes, counts.fragment_uniforms, counts.states);
        probe_stats_minmax_u32(tv, reps, &mn, &md, &mx);
        probe_log("M07_GPU tag=%s mode=%s part=vertex min_us=%u med_us=%u max_us=%u\n", tag, name, mn, md, mx);
        probe_stats_minmax_u32(tf, reps, &mn, &md, &mx);
        probe_log("M07_GPU tag=%s mode=%s part=pixel min_us=%u med_us=%u max_us=%u\n", tag, name, mn, md, mx);
        rc = pipe_black(h.memory);
        if (!rc) rc = pipe_issue(g_gpu.ctx, &out, &stats, 1, NULL, NULL, &end, &counts);
        sceGxmFinish(g_gpu.ctx);
        if (rc) goto close;
        uint32_t covered = 0;
        crc[small] = pipe_crc(pics[small], &covered);
        probe_log("M07_PIC tag=%s mode=%s crc=%08x nonblack=%u/%u\n", tag, name, (unsigned)crc[small], covered, PIPE_W * PIPE_H);
        if (picture) probe_write_pixf_rect(picture + (unsigned)small, P.color_mem.ptr, PIPE_W, PIPE_H, PIPE_PITCH);
    }
    {
        uint32_t differ = 0;
        for (unsigned i = 0; i < PIPE_W * PIPE_H; ++i) differ += pics[0][i] != pics[1][i];
        probe_log("M07_SAME tag=%s same=%d differ=%u\n", tag, crc[0] == crc[1] && !differ, differ);
    }
    probe_log("M07_PIPE tag=%s done rc=0\n", tag);
close:
    if (rc) probe_log("M07_ERR tag=%s rc=%08x\n", tag, (unsigned)rc);
done:
    sceIoClose(fd);
    pipe_close();
    free(pics[1]); free(pics[0]); free(evict); free(work); free(groups); free(pool); free(cached);
    if (rc) probe_log("M07_PIPE tag=%s failed rc=%08x\n", tag, (unsigned)rc);
    probe_log_memory("after_m07_pipe");
    return rc;
}
#else
/* M0.7 stopped on the Vita between the race's timed pictures and the map of
 * all layers. The same scenes again, by the same code, but each one is in the
 * log before it starts and is waited for alone, at most five seconds. The last
 * two are as they were: straight after each other. 1 means the GPU is stuck:
 * nothing may be freed any more. */
static int hunt_wait(const char *what, unsigned from, unsigned to, uint64_t start) {
    volatile uint32_t *nv = sceGxmGetNotificationRegion() + PIPE_NOTE_V, *nf = sceGxmGetNotificationRegion() + PIPE_NOTE_F;
    const uint32_t value = P.hunt;
    const int v = probe_wait_notify(nv, value, 5000000u), f = v < 0 ? v : probe_wait_notify(nf, value, 5000000u);
    if (v < 0 || f < 0) { probe_log("HUNT_STUCK scene=%s groups=%u-%u part=%s vertex=%u fragment=%u wanted=%u\n", what, from, to, v < 0 ? "vertex" : "pixel", (unsigned)*nv, (unsigned)*nf, (unsigned)value); return 1; }
    probe_log("HUNT_OK scene=%s groups=%u-%u us=%u\n", what, from, to, (unsigned)(sceKernelGetProcessTimeWide() - start));
    return 0;
}
static int hunt_scene(const char *what, const KzpOut *out, const KzpStats *stats, unsigned from, unsigned to, int proof, int wait) {
    volatile uint32_t *nv = sceGxmGetNotificationRegion() + PIPE_NOTE_V, *nf = sceGxmGetNotificationRegion() + PIPE_NOTE_F;
    const SceGxmNotification vn = { .address = nv, .value = ++P.hunt }, fn = { .address = nf, .value = P.hunt };
    KzpOut some = *out;
    KzpStats part = *stats;
    PipeCounts counts;
    uint64_t end = 0;
    const uint64_t start = sceKernelGetProcessTimeWide();
    some.groups += from; part.groups = to - from;
    probe_log("HUNT scene=%s groups=%u-%u\n", what, from, to);
    const int rc = pipe_issue(g_gpu.ctx, &some, &part, proof, &vn, &fn, &end, &counts);
    if (rc) { probe_log("HUNT_ERR scene=%s rc=%08x\n", what, (unsigned)rc); return -1; }
    return wait ? hunt_wait(what, from, to, start) : 0;
}
int run_hang_hunt(const char *path) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return 0;
    PipeHeader h;
    int rc = -86;
    uint32_t *cached = NULL, *pool = malloc(PIPE_POOL * 4u), *picture = malloc(PIPE_W * PIPE_H * 4u);
    KzpGroup *groups = malloc(PIPE_GROUPS * sizeof *groups);
    KzpWork *work = malloc(sizeof *work);
    if (sceIoRead(fd, &h, sizeof h) != (int)sizeof h || h.memory > 8u * 1024u * 1024u || h.words > h.memory / 4u) goto done;
    cached = malloc(h.memory);
    if (!cached || !pool || !groups || !work || !picture) { rc = -87; goto done; }
    if (sceIoRead(fd, cached, h.memory) != (int)h.memory) { rc = -88; goto done; }
    if ((rc = pipe_open(h.memory)) != 0) goto done;
    memcpy(P.guest.ptr, cached, h.memory);
    *(sceGxmGetNotificationRegion() + PIPE_NOTE_V) = *(sceGxmGetNotificationRegion() + PIPE_NOTE_F) = 0;
    const KzpOut out = { groups, PIPE_GROUPS, P.index.ptr, PIPE_INDICES, pool, PIPE_POOL };
    for (int small = 0; small < 2; ++small) {
        KzpStats stats;
        uint32_t covered = 0;
        kzp_group(cached, h.words, (const uint8_t *)cached, h.memory, PIPE_RAM, h.address, small, work, &out, &stats);
        probe_log("HUNT_GROUPS small_step=%d groups=%u overflow=%u\n", small, stats.groups, stats.overflow);
        if (stats.overflow) { rc = -89; goto done; }
        if ((rc = hunt_scene("timed_look", &out, &stats, 0, stats.groups, 0, 1)) != 0) goto done;
        for (unsigned i = 0; i < 32u; ++i)
            if ((rc = hunt_scene("map_part", &out, &stats, stats.groups * i / 32u, stats.groups * (i + 1u) / 32u, 1, 1)) != 0) goto done;
        if ((rc = hunt_scene("map_whole", &out, &stats, 0, stats.groups, 1, 1)) != 0) goto done;
        probe_log("HUNT scene=black_alone\n");
        if ((rc = pipe_black(h.memory)) != 0) goto done;
        if ((rc = hunt_scene("after_black", &out, &stats, 0, 1, 0, 1)) != 0) goto done;
        probe_log("HUNT scene=black, straight before the next\n");
        if ((rc = pipe_black(h.memory)) != 0) goto done;
        if ((rc = hunt_scene("map_whole_as_before", &out, &stats, 0, stats.groups, 1, 1)) != 0) goto done;
        probe_log("HUNT reading the map\n");
        const uint32_t crc = pipe_crc(picture, &covered);
        probe_log("HUNT_MAP small_step=%d crc=%08x nonblack=%u\n", small, (unsigned)crc, (unsigned)covered);
        probe_log("HUNT sceGxmFinish\n");
        sceGxmFinish(g_gpu.ctx);
    }
    probe_log("HUNT_DONE nothing got stuck\n");
done:
    sceIoClose(fd);
    if (rc == 1) return 1;
    pipe_close();
    free(picture); free(work); free(groups); free(pool); free(cached);
    if (rc) probe_log("HUNT_FAIL rc=%08x\n", (unsigned)rc);
    return rc;
}
#endif
