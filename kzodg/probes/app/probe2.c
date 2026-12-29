/* SPDX-License-Identifier: GPL-3.0-or-later */
/* M0 Probe 2: Fill-rate & memory-placement matrix.
 * Measures 0 (control), 1, 2, 4, and 8 full-screen draws per scene using
 * dedicated GXM vertex & fragment notifications timed against
 * sceKernelGetProcessTimeWide(). Verifies rendered pixels on every config. */
#include "probe_common.h"
#include "probe_shaders.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <string.h>

enum {
    P2_TEX_W = 256,
    P2_TEX_H = 256,
    P2_MAX_REPS = 30,
};

typedef enum {
    P2_SHADE_FLAT = 0,
    P2_SHADE_TEX_POINT,
    P2_SHADE_TEX_LINEAR,
} P2Shade;

typedef enum {
    P2_DEPTH_NONE = 0,
    P2_DEPTH_CDRAM_NOLS,
    P2_DEPTH_CDRAM_LS,
    P2_DEPTH_MAIN_NOLS,
    P2_DEPTH_MAIN_LS,
} P2Depth;

typedef enum {
    P2_OP_OPAQUE = 0,
    P2_OP_BLEND,
    P2_OP_ALPHA_TEST,
    P2_OP_FB_READ,
} P2Op;

typedef enum {
    P2_TFMT_8888 = 0,
    P2_TFMT_565,
    P2_TFMT_P8,
} P2TexFmt;

typedef struct {
    const char *name;
    int width, height;
    int col_cdram;
    int col_565;
    P2Depth depth;
    P2Shade shade;
    int tex_cdram;
    P2TexFmt tex_fmt;
    P2Op op;
    int include_zero;
} P2Config;

typedef struct { float x, y, z; uint32_t rgba; } P2ColorVert;
typedef struct { float x, y, z, u, v; } P2TexVert;
typedef struct { float x, y, z, w, u, v; uint32_t rgba; float fog, q; uint32_t spec; } P2GeVert;

static const P2Config k_configs[] = {
    /* 1. Color placement & format (960x544, flat opaque) */
    { "960_flat_cdram_8888",        960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 1 },
    { "960_flat_main_8888",         960, 544, 0, 0, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 1 },
    { "960_flat_cdram_565",         960, 544, 1, 1, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_flat_main_565",          960, 544, 0, 1, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },

    /* 2. Depth placement & force load/store (960x544, flat opaque) */
    { "960_flat_cdram_dcdram_nols", 960, 544, 1, 0, P2_DEPTH_CDRAM_NOLS, P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_flat_cdram_dcdram_ls",   960, 544, 1, 0, P2_DEPTH_CDRAM_LS,   P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_flat_cdram_dmain_nols",  960, 544, 1, 0, P2_DEPTH_MAIN_NOLS,  P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_flat_cdram_dmain_ls",    960, 544, 1, 0, P2_DEPTH_MAIN_LS,    P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_flat_main_dmain_nols",   960, 544, 0, 0, P2_DEPTH_MAIN_NOLS,  P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_flat_main_dmain_ls",     960, 544, 0, 0, P2_DEPTH_MAIN_LS,    P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },

    /* 3. Texture format, filter & placement (960x544, opaque) */
    { "960_tex_pt_cdram_c8888_tcd", 960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_tex_bl_cdram_c8888_tcd", 960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_tex_pt_cdram_c8888_tmn", 960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  0, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_tex_bl_cdram_c8888_tmn", 960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 0, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_tex_pt_main_c8888_tcd",  960, 544, 0, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_tex_pt_main_c8888_tmn",  960, 544, 0, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  0, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "960_tex_bl_cdram_565_tcd",   960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 1, P2_TFMT_565,  P2_OP_OPAQUE, 0 },
    { "960_tex_bl_cdram_565_tmn",   960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 0, P2_TFMT_565,  P2_OP_OPAQUE, 0 },
    { "960_tex_bl_cdram_p8_tcd",    960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 1, P2_TFMT_P8,   P2_OP_OPAQUE, 0 },
    { "960_tex_bl_cdram_p8_tmn",    960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 0, P2_TFMT_P8,   P2_OP_OPAQUE, 0 },

    /* 4. Blend, alpha-test (discard), framebuffer read (__nativecolor) */
    { "960_flat_blend_cdram_8888",  960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_BLEND,  0 },
    { "960_flat_blend_main_8888",   960, 544, 0, 0, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_BLEND,  0 },
    { "960_tex_blend_cdram_8888",   960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 1, P2_TFMT_8888, P2_OP_BLEND,  0 },
    { "960_tex_blend_main_8888",    960, 544, 0, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 0, P2_TFMT_8888, P2_OP_BLEND,  0 },
    { "960_tex_blend_cdram_565",    960, 544, 1, 1, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 1, P2_TFMT_565,  P2_OP_BLEND,  0 },
    { "960_tex_blend_main_565",     960, 544, 0, 1, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 0, P2_TFMT_565,  P2_OP_BLEND,  0 },
    { "960_tex_atest_cdram_8888",   960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  1, P2_TFMT_8888, P2_OP_ALPHA_TEST, 0 },
    { "960_tex_atest_main_8888",    960, 544, 0, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  0, P2_TFMT_8888, P2_OP_ALPHA_TEST, 0 },
    { "960_tex_fbread_cdram_8888",  960, 544, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  1, P2_TFMT_8888, P2_OP_FB_READ, 0 },
    { "960_tex_fbread_main_8888",   960, 544, 0, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_POINT,  0, P2_TFMT_8888, P2_OP_FB_READ, 0 },

    /* 5. PSP resolution (480x272) controls */
    { "480_flat_cdram_8888",        480, 272, 1, 0, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 1 },
    { "480_flat_main_8888",         480, 272, 0, 0, P2_DEPTH_NONE,       P2_SHADE_FLAT,       1, P2_TFMT_8888, P2_OP_OPAQUE, 0 },
    { "480_tex_blend_cdram_8888",   480, 272, 1, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 1, P2_TFMT_8888, P2_OP_BLEND,  0 },
    { "480_tex_blend_main_8888",    480, 272, 0, 0, P2_DEPTH_NONE,       P2_SHADE_TEX_LINEAR, 0, P2_TFMT_8888, P2_OP_BLEND,  0 },
};

static const float k_zero4[4] = { 0, 0, 0, 0 };
static const float k_one4[4]  = { 1, 1, 1, 1 };

static void set_u4(void *buf, const SceGxmProgram *prog, const char *name, const float v[4]) {
    const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(prog, name);
    if (p) sceGxmSetUniformDataF(buf, p, 0, 4, v);
}

static int p2_check_pixel(uint32_t actual, uint32_t expect, int is_565) {
    if (is_565) {
        int r0 = (int)(actual & 31u), r1 = (int)(expect & 31u);
        int g0 = (int)((actual >> 5) & 63u), g1 = (int)((expect >> 5) & 63u);
        int b0 = (int)((actual >> 11) & 31u), b1 = (int)((expect >> 11) & 31u);
        return (r0 - r1 >= -2 && r0 - r1 <= 2) &&
               (g0 - g1 >= -3 && g0 - g1 <= 3) &&
               (b0 - b1 >= -2 && b0 - b1 <= 2);
    }
    for (int ch = 0; ch < 3; ++ch) {
        int a = (int)((actual >> (ch * 8)) & 255u);
        int e = (int)((expect >> (ch * 8)) & 255u);
        if (a - e < -4 || a - e > 4) return 0;
    }
    return 1;
}

static uint32_t p2_pack_565_col_bgr(uint8_t r, uint8_t g, uint8_t b) {
    /* Real PS Vita SCE_GXM_COLOR_FORMAT_U5U6U5_BGR stores B in high 5 bits,
     * G in middle 6, R in low 5 (0x00e508 for R=64, G=160, B=224).
     * Vita3K 4691 reverses R/B (0x00451c). */
    if (g_gpu.is_vita3k_build)
        return ((uint32_t)(r >> 3) << 11) | ((uint32_t)(g >> 2) << 5) | (uint32_t)(b >> 3);
    return ((uint32_t)(b >> 3) << 11) | ((uint32_t)(g >> 2) << 5) | (uint32_t)(r >> 3);
}

static uint32_t p2_expand_565_bgr_to_abgr(uint16_t v) {
    uint32_t r = v & 31u;
    uint32_t g = (v >> 5) & 63u;
    uint32_t b = (v >> 11) & 31u;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return (b << 16) | (g << 8) | r;
}

int run_probe2(void) {
    probe_log("PROBE2 start configs=%u\n", (unsigned)(sizeof(k_configs) / sizeof(k_configs[0])));
    probe_log_clocks("probe2_start");

    /* Allocate temporary Probe 2 memory pools (all freed on exit). */
    ProbeBlock b_col_cd, b_col_mn, b_dep_cd, b_dep_mn;
    ProbeBlock b_tex_cd, b_tex_mn, b_pal, b_geom;
    memset(&b_col_cd, 0, sizeof(b_col_cd));
    memset(&b_col_mn, 0, sizeof(b_col_mn));
    memset(&b_dep_cd, 0, sizeof(b_dep_cd));
    memset(&b_dep_mn, 0, sizeof(b_dep_mn));
    memset(&b_tex_cd, 0, sizeof(b_tex_cd));
    memset(&b_tex_mn, 0, sizeof(b_tex_mn));
    memset(&b_pal, 0, sizeof(b_pal));
    memset(&b_geom, 0, sizeof(b_geom));

    int rc = 0;
    SceGxmShaderPatcher *patch = g_gpu.patch;
    SceGxmContext *ctx = g_gpu.ctx;

    SceGxmShaderPatcherId id_cv = 0, id_cf = 0, id_tv = 0, id_tf = 0, id_pv = 0, id_atf = 0, id_rdf = 0;
    SceGxmVertexProgram *vp_col = NULL, *vp_tex = NULL, *vp_ge = NULL;
    SceGxmFragmentProgram *fp_col = NULL, *fp_col_bl = NULL, *fp_col_565 = NULL, *fp_col_bl_565 = NULL;
    SceGxmFragmentProgram *fp_tex = NULL, *fp_tex_bl = NULL, *fp_tex_565 = NULL, *fp_tex_bl_565 = NULL;
    SceGxmFragmentProgram *fp_at = NULL, *fp_rd = NULL;
    SceGxmRenderTarget *rt960 = NULL, *rt480 = NULL;

    /* 960x544x4 = 2.0 MiB rounded up to 2.25 MiB; depth S8D24 960x576x4 = 2.11 MiB -> 2.5 MiB */
    if ((rc = probe_alloc_block("p2-col-cd", 2560u * 1024u, PROBE_MEM_CDRAM_RW, &b_col_cd, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2-col-mn", 2560u * 1024u, PROBE_MEM_MAIN_RW,  &b_col_mn, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2-dep-cd", 2560u * 1024u, PROBE_MEM_CDRAM_RW, &b_dep_cd, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2-dep-mn", 2560u * 1024u, PROBE_MEM_MAIN_RW,  &b_dep_mn, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2-tex-cd", 512u * 1024u,  PROBE_MEM_CDRAM_RW, &b_tex_cd, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2-tex-mn", 512u * 1024u,  PROBE_MEM_MAIN_RW,  &b_tex_mn, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2-pal",    4096u,         PROBE_MEM_MAIN_RW,  &b_pal, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2-geom",   64u * 1024u,   PROBE_MEM_MAIN_RW,  &b_geom, NULL)) < 0) goto cleanup;

    /* Fill textures: solid known color (R=64, G=160, B=224, A=255 -> 0xFFE0A040) so pixel check is exact. */
    const uint32_t tex_rgba = 0xffe0a040u;
    const uint16_t tex_565  = (uint16_t)(((224u >> 3) << 11) | ((160u >> 2) << 5) | (64u >> 3));
    const uint16_t col_565_exp = (uint16_t)p2_pack_565_col_bgr(64, 160, 224);
    const uint32_t tex_565_exp_8888 = p2_expand_565_bgr_to_abgr(tex_565);
    uint32_t *pal = (uint32_t *)b_pal.ptr;
    for (unsigned i = 0; i < 256; ++i) pal[i] = tex_rgba;

    for (unsigned off = 0; off < 2; ++off) {
        uint8_t *base = (uint8_t *)(off ? b_tex_mn.ptr : b_tex_cd.ptr);
        uint32_t *t8888 = (uint32_t *)base;
        for (unsigned i = 0; i < P2_TEX_W * P2_TEX_H; ++i) t8888[i] = tex_rgba;
        uint16_t *t565 = (uint16_t *)(base + 256u * 1024u);
        for (unsigned i = 0; i < P2_TEX_W * P2_TEX_H; ++i) t565[i] = tex_565;
        uint8_t *tp8 = base + 384u * 1024u;
        memset(tp8, 1, P2_TEX_W * P2_TEX_H);
    }

    /* Geometry buffer layout inside b_geom. */
    uint8_t *gp = (uint8_t *)b_geom.ptr;
    P2ColorVert *cv960 = (P2ColorVert *)(gp + 0x0000);
    P2ColorVert *cv480 = (P2ColorVert *)(gp + 0x0100);
    P2TexVert   *tv960 = (P2TexVert   *)(gp + 0x0200);
    P2TexVert   *tv480 = (P2TexVert   *)(gp + 0x0300);
    P2GeVert    *gv960 = (P2GeVert    *)(gp + 0x0400);
    float *u_scissor   = (float       *)(gp + 0x0800);
    uint16_t *indices  = (uint16_t    *)(gp + 0x0900);

    static const uint16_t quad_idx[6] = { 0, 1, 2, 0, 2, 3 };
    memcpy(indices, quad_idx, sizeof(quad_idx));

    /* Opaque green-blue quad or half-alpha blend quad (R=64, G=160, B=224, A=128) */
    const uint32_t flat_col = 0xffe0a040u;
    const float cx[4] = { 0, 1, 1, 0 }, cy[4] = { 0, 0, 1, 1 };
    for (int i = 0; i < 4; ++i) {
        cv960[i] = (P2ColorVert){ cx[i] * 960.0f, cy[i] * 544.0f, 0.5f, flat_col };
        cv480[i] = (P2ColorVert){ cx[i] * 480.0f, cy[i] * 272.0f, 0.5f, flat_col };
        tv960[i] = (P2TexVert){ cx[i] * 960.0f, cy[i] * 544.0f, 0.5f, cx[i], cy[i] };
        tv480[i] = (P2TexVert){ cx[i] * 480.0f, cy[i] * 272.0f, 0.5f, cx[i], cy[i] };
        gv960[i] = (P2GeVert){ cx[i] * 960.0f, cy[i] * 544.0f, 0.5f, 1.0f, cx[i], cy[i], 0xffffffffu, 1.0f, 1.0f, 0u };
    }
    u_scissor[0] = 0.0f; u_scissor[1] = 0.0f; u_scissor[2] = 961.0f; u_scissor[3] = 545.0f;

    /* Register & patch programs. */
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_color_v_gxp, &id_cv)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_color_f_gxp, &id_cf)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_tex_v_gxp, &id_tv)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_tex_tint_f_gxp, &id_tf)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)gxm_pixel_v_gxp, &id_pv)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)gxm_quick_short_tested_f_gxp, &id_atf)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)gxm_quick_tex_read_f_gxp, &id_rdf)) < 0) goto cleanup;

    const SceGxmProgram *p_cv = (const SceGxmProgram *)nr_color_v_gxp;
    const SceGxmProgram *p_tv = (const SceGxmProgram *)nr_tex_v_gxp;
    const SceGxmProgram *p_pv = (const SceGxmProgram *)gxm_pixel_v_gxp;
    const SceGxmProgram *p_tf = (const SceGxmProgram *)nr_tex_tint_f_gxp;
    const SceGxmProgram *p_atf = (const SceGxmProgram *)gxm_quick_short_tested_f_gxp;
    const SceGxmProgram *p_rdf = (const SceGxmProgram *)gxm_quick_tex_read_f_gxp;

    /* Color vertex program */
    {
        SceGxmVertexAttribute attrs[2] = {
            { .streamIndex = 0, .offset = 0, .format = SCE_GXM_ATTRIBUTE_FORMAT_F32, .componentCount = 3,
              .regIndex = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_cv, "aPosition")) },
            { .streamIndex = 0, .offset = 12, .format = SCE_GXM_ATTRIBUTE_FORMAT_U8N, .componentCount = 4,
              .regIndex = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_cv, "aColor")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(P2ColorVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_cv, attrs, 2, &st, 1, &vp_col)) < 0) goto cleanup;
    }
    /* Texture vertex program */
    {
        SceGxmVertexAttribute attrs[2] = {
            { .streamIndex = 0, .offset = 0, .format = SCE_GXM_ATTRIBUTE_FORMAT_F32, .componentCount = 3,
              .regIndex = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_tv, "aPosition")) },
            { .streamIndex = 0, .offset = 12, .format = SCE_GXM_ATTRIBUTE_FORMAT_F32, .componentCount = 2,
              .regIndex = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_tv, "aTexcoord")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(P2TexVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_tv, attrs, 2, &st, 1, &vp_tex)) < 0) goto cleanup;
    }
    /* GE pixel_v vertex program (for quick_short_tested_f & quick_textured_read_f) */
    {
        SceGxmVertexAttribute attrs[6] = {
            { 0, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aPosition")) },
            { 0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aTexcoord")) },
            { 0, 24, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aColor")) },
            { 0, 28, SCE_GXM_ATTRIBUTE_FORMAT_F32, 1, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aFog")) },
            { 0, 32, SCE_GXM_ATTRIBUTE_FORMAT_F32, 1, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aProjected")) },
            { 0, 36, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aSpecular")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(P2GeVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_pv, attrs, 6, &st, 1, &vp_ge)) < 0) goto cleanup;
    }

    SceGxmBlendInfo blend_on = {
        .colorMask = SCE_GXM_COLOR_MASK_ALL,
        .colorFunc = SCE_GXM_BLEND_FUNC_ADD,
        .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
        .colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
        .colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaSrc = SCE_GXM_BLEND_FACTOR_ONE,
        .alphaDst = SCE_GXM_BLEND_FACTOR_ZERO,
    };
    SceGxmBlendInfo blend_off = { .colorMask = SCE_GXM_COLOR_MASK_ALL, .colorFunc = SCE_GXM_BLEND_FUNC_NONE, .alphaFunc = SCE_GXM_BLEND_FUNC_NONE };

    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_cf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_cv, &fp_col)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_cf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_on, p_cv, &fp_col_bl)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_cf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_cv, &fp_col_565)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_cf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_on, p_cv, &fp_col_bl_565)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_tf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_tv, &fp_tex)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_tf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_on, p_tv, &fp_tex_bl)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_tf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_tv, &fp_tex_565)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_tf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_on, p_tv, &fp_tex_bl_565)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_atf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_pv, &fp_at)) < 0) goto cleanup;
    /* __nativecolor program MUST be created with GXM blending disabled */
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_rdf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_off, p_pv, &fp_rd)) < 0) goto cleanup;

    SceGxmRenderTargetParams rtp;
    memset(&rtp, 0, sizeof(rtp));
    rtp.width = 960; rtp.height = 544; rtp.scenesPerFrame = 1; rtp.driverMemBlock = -1; rtp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rtp, &rt960)) < 0) goto cleanup;
    rtp.width = 480; rtp.height = 272;
    if ((rc = sceGxmCreateRenderTarget(&rtp, &rt480)) < 0) goto cleanup;

    const SceGxmProgramParameter *wvp_col = sceGxmProgramFindParameterByName(p_cv, "wvp");
    const SceGxmProgramParameter *wvp_tex = sceGxmProgramFindParameterByName(p_tv, "wvp");
    const SceGxmProgramParameter *wvp_ge  = sceGxmProgramFindParameterByName(p_pv, "wvp");
    const SceGxmProgramParameter *u_tint  = sceGxmProgramFindParameterByName(p_tf, "uTintColor");

    volatile uint32_t *nv = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_V;
    volatile uint32_t *nf = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_F;
    uint32_t seq_v = *nv, seq_f = *nf;

    unsigned reps = g_gpu.fast_mode ? 2u : P2_MAX_REPS;
    unsigned px_fails = 0;
    unsigned ncfg = (unsigned)(sizeof(k_configs) / sizeof(k_configs[0]));

    for (unsigned ci = 0; ci < ncfg; ++ci) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
        const P2Config *cfg = &k_configs[ci];
        void *col_mem = cfg->col_cdram ? b_col_cd.ptr : b_col_mn.ptr;
        SceGxmColorSurface csurf;
        memset(&csurf, 0, sizeof(csurf));
        rc = sceGxmColorSurfaceInit(&csurf,
                                    cfg->col_565 ? SCE_GXM_COLOR_FORMAT_U5U6U5_BGR : SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                    SCE_GXM_COLOR_SURFACE_LINEAR,
                                    SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                                    (uint32_t)cfg->width, (uint32_t)cfg->height, (uint32_t)cfg->width,
                                    col_mem);
        if (rc < 0) { probe_log("P2_ERR cfg=%s csurf rc=%08x\n", cfg->name, (unsigned)rc); goto cleanup; }

        SceGxmDepthStencilSurface dsurf;
        SceGxmDepthStencilSurface *dptr = NULL;
        if (cfg->depth != P2_DEPTH_NONE) {
            int d_cdram = (cfg->depth == P2_DEPTH_CDRAM_NOLS || cfg->depth == P2_DEPTH_CDRAM_LS);
            int d_ls    = (cfg->depth == P2_DEPTH_CDRAM_LS   || cfg->depth == P2_DEPTH_MAIN_LS);
            uint32_t dw = ((uint32_t)cfg->width + 31u) & ~31u;
            memset(&dsurf, 0, sizeof(dsurf));
            rc = sceGxmDepthStencilSurfaceInit(&dsurf, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                               SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, dw,
                                               d_cdram ? b_dep_cd.ptr : b_dep_mn.ptr, NULL);
            if (rc < 0) { probe_log("P2_ERR cfg=%s dsurf rc=%08x\n", cfg->name, (unsigned)rc); goto cleanup; }
            sceGxmDepthStencilSurfaceSetForceLoadMode(&dsurf,
                d_ls ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
            sceGxmDepthStencilSurfaceSetForceStoreMode(&dsurf,
                d_ls ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
            dptr = &dsurf;
        }

        SceGxmTexture tex;
        if (cfg->shade != P2_SHADE_FLAT) {
            uint8_t *tbase = (uint8_t *)(cfg->tex_cdram ? b_tex_cd.ptr : b_tex_mn.ptr);
            SceGxmTextureFormat tfmt = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
            void *tdata = tbase;
            if (cfg->tex_fmt == P2_TFMT_565) { tfmt = SCE_GXM_TEXTURE_FORMAT_U5U6U5_BGR; tdata = tbase + 256u * 1024u; }
            else if (cfg->tex_fmt == P2_TFMT_P8) { tfmt = SCE_GXM_TEXTURE_FORMAT_P8_ABGR; tdata = tbase + 384u * 1024u; }
            rc = sceGxmTextureInitLinear(&tex, tdata, tfmt, P2_TEX_W, P2_TEX_H, 1);
            if (!rc && cfg->tex_fmt == P2_TFMT_P8) rc = sceGxmTextureSetPalette(&tex, b_pal.ptr);
            SceGxmTextureFilter flt = (cfg->shade == P2_SHADE_TEX_LINEAR)
                ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT;
            if (!rc) rc = sceGxmTextureSetMinFilter(&tex, flt);
            if (!rc) rc = sceGxmTextureSetMagFilter(&tex, flt);
            if (rc < 0) { probe_log("P2_ERR cfg=%s tex rc=%08x\n", cfg->name, (unsigned)rc); goto cleanup; }
        }

        float ortho[16];
        probe_make_ortho(ortho, (float)cfg->width, (float)cfg->height);
        SceGxmRenderTarget *rt = (cfg->width == 960) ? rt960 : rt480;

        static const unsigned layer_list[] = { 0, 1, 2, 4, 8 };
        for (unsigned li = 0; li < 5; ++li) {
            unsigned layers = layer_list[li];
            if (layers == 0 && !cfg->include_zero) continue;

            uint32_t v_times[P2_MAX_REPS];
            uint32_t f_times[P2_MAX_REPS];

            /* Pre-fill sentinel before pixel check on 1-layer draw (or 0-layer control). */
            uint32_t sentinel32 = 0xff112233u;
            uint16_t sentinel16 = 0x1234u;
            if (layers <= 1) {
                if (cfg->col_565) {
                    uint16_t *p = (uint16_t *)col_mem;
                    for (int i = 0; i < cfg->width * cfg->height; ++i) p[i] = sentinel16;
                } else {
                    uint32_t *p = (uint32_t *)col_mem;
                    for (int i = 0; i < cfg->width * cfg->height; ++i) p[i] = sentinel32;
                }
            }

            for (unsigned rep = 0; rep <= reps; ++rep) {
                sceGxmBeginScene(ctx, 0, rt, NULL, NULL, NULL, &csurf, dptr);
                sceGxmSetViewport(ctx, cfg->width * 0.5f, cfg->width * 0.5f,
                                  cfg->height * 0.5f, -cfg->height * 0.5f, 0.0f, 1.0f);
                sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, (unsigned)cfg->width - 1u, (unsigned)cfg->height - 1u);
                sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
                if (dptr) {
                    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
                    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
                } else {
                    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
                    sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
                }

                for (unsigned d = 0; d < layers; ++d) {
                    if (cfg->op == P2_OP_ALPHA_TEST || cfg->op == P2_OP_FB_READ) {
                        sceGxmSetVertexProgram(ctx, vp_ge);
                        sceGxmSetFragmentProgram(ctx, cfg->op == P2_OP_ALPHA_TEST ? fp_at : fp_rd);
                        void *vu = NULL;
                        sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                        sceGxmSetUniformDataF(vu, wvp_ge, 0, 16, ortho);
                        sceGxmSetVertexUniformBuffer(ctx, 1, u_scissor);
                        sceGxmSetFragmentTexture(ctx, 0, &tex);
                        void *fu = NULL;
                        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu);
                        const SceGxmProgram *fp = (cfg->op == P2_OP_ALPHA_TEST) ? p_atf : p_rdf;
                        const float part_v[4] = { 1.0f, 1.0f, 1.0f, 0.0f };
                        const float test_v[4] = { 0.5f, 255.5f, 1.0f, 255.0f };
                        const float scis_v[4] = { 0.0f, 0.0f, 960.0f, 544.0f };
                        const float sten_v[4] = { -1.0f, 256.0f, 1.0f, 0.0f };
                        const float sfix_v[4] = { 255.0f, 255.0f, 255.0f, 1.0f };
                        const float tfix_v[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                        const float aout_v[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
                        const float fog_v[4]  = { 0.0f, 0.0f, 0.0f, 1.0f };
                        set_u4(fu, fp, "part", part_v);
                        set_u4(fu, fp, "least", k_zero4);
                        set_u4(fu, fp, "alpha", (const float[4]){ 0.0f, 1.0f, 0.0f, 0.0f });
                        set_u4(fu, fp, "fogColor", fog_v);
                        set_u4(fu, fp, "fixedSource", (const float[4]){ 1.0f, 1.0f, 1.0f, 0.0f });
                        set_u4(fu, fp, "test", test_v);
                        if (cfg->op == P2_OP_FB_READ) {
                            set_u4(fu, fp, "scissor", scis_v);
                            set_u4(fu, fp, "stencil", sten_v);
                            set_u4(fu, fp, "sourceFixed", sfix_v);
                            set_u4(fu, fp, "sourceFrom", k_zero4);
                            set_u4(fu, fp, "targetFixed", tfix_v);
                            set_u4(fu, fp, "targetFrom", k_zero4);
                            set_u4(fu, fp, "alphaOut", aout_v);
                        }
                        sceGxmSetVertexStream(ctx, 0, gv960);
                    } else if (cfg->shade == P2_SHADE_FLAT) {
                        sceGxmSetVertexProgram(ctx, vp_col);
                        SceGxmFragmentProgram *fp = (cfg->op == P2_OP_BLEND)
                            ? (cfg->col_565 ? fp_col_bl_565 : fp_col_bl)
                            : (cfg->col_565 ? fp_col_565 : fp_col);
                        sceGxmSetFragmentProgram(ctx, fp);
                        void *vu = NULL;
                        sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                        sceGxmSetUniformDataF(vu, wvp_col, 0, 16, ortho);
                        sceGxmSetVertexStream(ctx, 0, cfg->width == 960 ? cv960 : cv480);
                    } else {
                        sceGxmSetVertexProgram(ctx, vp_tex);
                        SceGxmFragmentProgram *fp = (cfg->op == P2_OP_BLEND)
                            ? (cfg->col_565 ? fp_tex_bl_565 : fp_tex_bl)
                            : (cfg->col_565 ? fp_tex_565 : fp_tex);
                        sceGxmSetFragmentProgram(ctx, fp);
                        void *vu = NULL;
                        sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                        sceGxmSetUniformDataF(vu, wvp_tex, 0, 16, ortho);
                        sceGxmSetFragmentTexture(ctx, 0, &tex);
                        void *fu = NULL;
                        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu);
                        sceGxmSetUniformDataF(fu, u_tint, 0, 4, k_one4);
                        sceGxmSetVertexStream(ctx, 0, cfg->width == 960 ? tv960 : tv480);
                    }
                    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 6);
                }

                uint32_t target_v = ++seq_v;
                uint32_t target_f = ++seq_f;
                SceGxmNotification nvn = { .address = nv, .value = target_v };
                SceGxmNotification nfn = { .address = nf, .value = target_f };
                uint64_t t0 = sceKernelGetProcessTimeWide();
                sceGxmEndScene(ctx, &nvn, &nfn);
                if (probe_wait_notify(nv, target_v, 5000000u) < 0) {
                    probe_log("P2_TIMEOUT_V cfg=%s layers=%u\n", cfg->name, layers);
                    rc = -60; goto cleanup;
                }
                uint32_t vt = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
                if (probe_wait_notify(nf, target_f, 5000000u) < 0) {
                    probe_log("P2_TIMEOUT_F cfg=%s layers=%u\n", cfg->name, layers);
                    rc = -61; goto cleanup;
                }
                uint32_t ft = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
                if (rep > 0) {
                    v_times[rep - 1u] = vt;
                    f_times[rep - 1u] = ft;
                }
            }

            /* Pixel check on 1-layer and 0-layer verification scenes. */
            int px_ok = 1;
            uint32_t drawn_exp = cfg->col_565
                ? (uint32_t)col_565_exp
                : ((cfg->shade != P2_SHADE_FLAT && cfg->tex_fmt == P2_TFMT_565) ? tex_565_exp_8888 : (flat_col & 0x00ffffffu));
            uint32_t sample = 0, expect = drawn_exp;
            if (layers == 0 || layers == 1) {
                sceGxmFinish(ctx);
                int xs[5] = { 1, cfg->width - 2, 1, cfg->width - 2, cfg->width / 2 };
                int ys[5] = { 1, 1, cfg->height - 2, cfg->height - 2, cfg->height / 2 };
                uint32_t sent_exp = cfg->col_565 ? (uint32_t)sentinel16 : (sentinel32 & 0x00ffffffu);
                if (layers == 0) expect = sent_exp;
                for (int k = 0; k < 5; ++k) {
                    uint32_t px = cfg->col_565
                        ? (uint32_t)((uint16_t *)col_mem)[ys[k] * cfg->width + xs[k]]
                        : (((uint32_t *)col_mem)[ys[k] * cfg->width + xs[k]] & 0x00ffffffu);
                    if (k == 4) sample = px;
                    if (layers == 0) {
                        /* Undrawn target must not contain drawn color; Vita3K may zero-clear on begin. */
                        int ok0 = !p2_check_pixel(px, drawn_exp, cfg->col_565) && (px == sent_exp || px == 0u);
                        if (!ok0) { px_ok = 0; sample = px; }
                    } else if (!p2_check_pixel(px, drawn_exp, cfg->col_565)) {
                        px_ok = 0;
                        sample = px;
                    }
                }
                if (!px_ok) px_fails++;
            }

            uint32_t v_med = 0, v_max = 0, f_med = 0, f_max = 0;
            probe_stats_u32(v_times, reps, &v_med, &v_max);
            probe_stats_u32(f_times, reps, &f_med, &f_max);
            probe_log("P2 cfg=%s layers=%u reps=%u v_med_us=%u v_max_us=%u f_med_us=%u f_max_us=%u "
                      "px_ok=%d px=%06x exp=%06x cpu=%d gpu=%d bus=%d\n",
                      cfg->name, layers, reps, v_med, v_max, f_med, f_max,
                      px_ok, (unsigned)sample, (unsigned)expect,
                      scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetBusClockFrequency());
        }
    }

    probe_log("PROBE2 done configs=%u px_fails=%u rc=0\n", ncfg, px_fails);
    rc = px_fails ? -20 : 0;

cleanup:
    sceGxmFinish(ctx);
    if (rt960) sceGxmDestroyRenderTarget(rt960);
    if (rt480) sceGxmDestroyRenderTarget(rt480);
    if (fp_col) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_col);
    if (fp_col_bl) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_col_bl);
    if (fp_col_565) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_col_565);
    if (fp_col_bl_565) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_col_bl_565);
    if (fp_tex) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_tex);
    if (fp_tex_bl) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_tex_bl);
    if (fp_tex_565) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_tex_565);
    if (fp_tex_bl_565) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_tex_bl_565);
    if (fp_at) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_at);
    if (fp_rd) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_rd);
    if (vp_col) sceGxmShaderPatcherReleaseVertexProgram(patch, vp_col);
    if (vp_tex) sceGxmShaderPatcherReleaseVertexProgram(patch, vp_tex);
    if (vp_ge) sceGxmShaderPatcherReleaseVertexProgram(patch, vp_ge);
    if (id_cv) sceGxmShaderPatcherUnregisterProgram(patch, id_cv);
    if (id_cf) sceGxmShaderPatcherUnregisterProgram(patch, id_cf);
    if (id_tv) sceGxmShaderPatcherUnregisterProgram(patch, id_tv);
    if (id_tf) sceGxmShaderPatcherUnregisterProgram(patch, id_tf);
    if (id_pv) sceGxmShaderPatcherUnregisterProgram(patch, id_pv);
    if (id_atf) sceGxmShaderPatcherUnregisterProgram(patch, id_atf);
    if (id_rdf) sceGxmShaderPatcherUnregisterProgram(patch, id_rdf);
    probe_free_block(&b_geom);
    probe_free_block(&b_pal);
    probe_free_block(&b_tex_mn);
    probe_free_block(&b_tex_cd);
    probe_free_block(&b_dep_mn);
    probe_free_block(&b_dep_cd);
    probe_free_block(&b_col_mn);
    probe_free_block(&b_col_cd);
    probe_gpu_reset_context();
    probe_log_memory("after_probe2");
    return rc;
}

int run_probe2_min_fbread(void) {
    probe_log("PROBE2_MIN_FBREAD start\n");
    probe_log_clocks("min_fbread_start");
    probe_log_memory("before_min_fbread");

    ProbeBlock b_col_cd, b_col_mn, b_geom;
    memset(&b_col_cd, 0, sizeof(b_col_cd));
    memset(&b_col_mn, 0, sizeof(b_col_mn));
    memset(&b_geom, 0, sizeof(b_geom));

    int rc = 0;
    SceGxmShaderPatcher *patch = g_gpu.patch;
    SceGxmContext *ctx = g_gpu.ctx;
    SceGxmShaderPatcherId id_cv = 0, id_cf = 0, id_min_fb = 0;
    SceGxmVertexProgram *vp_col = NULL;
    SceGxmFragmentProgram *fp_col = NULL, *fp_min_fb = NULL;
    SceGxmRenderTarget *rt960 = NULL;

    if ((rc = probe_alloc_block("p2m-col-cd", 2560u * 1024u, PROBE_MEM_CDRAM_RW, &b_col_cd, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2m-col-mn", 2560u * 1024u, PROBE_MEM_MAIN_RW,  &b_col_mn, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("p2m-geom",   64u * 1024u,   PROBE_MEM_MAIN_RW,  &b_geom,   NULL)) < 0) goto cleanup;

    uint8_t *gp = (uint8_t *)b_geom.ptr;
    P2ColorVert *cv960 = (P2ColorVert *)(gp + 0x0000);
    uint16_t *indices  = (uint16_t    *)(gp + 0x0100);
    static const uint16_t quad_idx[6] = { 0, 1, 2, 0, 2, 3 };
    memcpy(indices, quad_idx, sizeof(quad_idx));

    const uint32_t flat_col = 0xffe0a040u;
    const float cx[4] = { 0, 1, 1, 0 }, cy[4] = { 0, 0, 1, 1 };
    for (int i = 0; i < 4; ++i)
        cv960[i] = (P2ColorVert){ cx[i] * 960.0f, cy[i] * 544.0f, 0.5f, flat_col };

    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_color_v_gxp, &id_cv)) < 0) {
        probe_log("P2M_ERR reg_cv rc=%08x\n", (unsigned)rc); goto cleanup;
    }
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_color_f_gxp, &id_cf)) < 0) {
        probe_log("P2M_ERR reg_cf rc=%08x\n", (unsigned)rc); goto cleanup;
    }
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)kz_min_fbread_f_gxp, &id_min_fb)) < 0) {
        probe_log("P2M_ERR reg_min_fb rc=%08x\n", (unsigned)rc); goto cleanup;
    }

    const SceGxmProgram *p_cv = (const SceGxmProgram *)nr_color_v_gxp;
    {
        SceGxmVertexAttribute attrs[2] = {
            { .streamIndex = 0, .offset = 0, .format = SCE_GXM_ATTRIBUTE_FORMAT_F32, .componentCount = 3,
              .regIndex = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_cv, "aPosition")) },
            { .streamIndex = 0, .offset = 12, .format = SCE_GXM_ATTRIBUTE_FORMAT_U8N, .componentCount = 4,
              .regIndex = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_cv, "aColor")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(P2ColorVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_cv, attrs, 2, &st, 1, &vp_col)) < 0) {
            probe_log("P2M_ERR vp_col rc=%08x\n", (unsigned)rc); goto cleanup;
        }
    }

    SceGxmBlendInfo blend_off = { .colorMask = SCE_GXM_COLOR_MASK_ALL, .colorFunc = SCE_GXM_BLEND_FUNC_NONE, .alphaFunc = SCE_GXM_BLEND_FUNC_NONE };
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_cf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_cv, &fp_col)) < 0) {
        probe_log("P2M_ERR fp_col rc=%08x\n", (unsigned)rc); goto cleanup;
    }
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_min_fb, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_off, p_cv, &fp_min_fb)) < 0) {
        probe_log("P2M_ERR fp_min_fb rc=%08x\n", (unsigned)rc); goto cleanup;
    }

    SceGxmRenderTargetParams rtp;
    memset(&rtp, 0, sizeof(rtp));
    rtp.width = 960; rtp.height = 544; rtp.scenesPerFrame = 1; rtp.driverMemBlock = -1; rtp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rtp, &rt960)) < 0) {
        probe_log("P2M_ERR rt960 rc=%08x\n", (unsigned)rc); goto cleanup;
    }

    const SceGxmProgramParameter *wvp_col = sceGxmProgramFindParameterByName(p_cv, "wvp");
    float ortho[16];
    probe_make_ortho(ortho, 960.0f, 544.0f);

    volatile uint32_t *nv = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_V;
    volatile uint32_t *nf = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_F;
    uint32_t seq_v = *nv, seq_f = *nf;

    unsigned reps = g_gpu.fast_mode ? 2u : P2_MAX_REPS;
    unsigned px_fails = 0;

    static const struct { const char *name; int col_cdram; } cfgs[2] = {
        { "960_min_fbread_cdram_8888", 1 },
        { "960_min_fbread_main_8888",  0 },
    };
    static const unsigned layer_list[5] = { 0, 1, 2, 4, 8 };

    for (unsigned ci = 0; ci < 2; ++ci) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
        void *col_mem = cfgs[ci].col_cdram ? b_col_cd.ptr : b_col_mn.ptr;
        SceGxmColorSurface csurf;
        memset(&csurf, 0, sizeof(csurf));
        rc = sceGxmColorSurfaceInit(&csurf,
                                    SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                    SCE_GXM_COLOR_SURFACE_LINEAR,
                                    SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                    SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                                    960u, 544u, 960u, col_mem);
        if (rc < 0) { probe_log("P2M_ERR cfg=%s csurf rc=%08x\n", cfgs[ci].name, (unsigned)rc); goto cleanup; }

        for (unsigned li = 0; li < 5; ++li) {
            unsigned layers = layer_list[li];
            uint32_t v_times[P2_MAX_REPS];
            uint32_t f_times[P2_MAX_REPS];
            const uint32_t sentinel32 = 0xff112233u;
            const uint32_t drawn_exp = flat_col & 0x00ffffffu;

            if (layers == 0) {
                uint32_t *p = (uint32_t *)col_mem;
                for (unsigned i = 0; i < 960u * 544u; ++i) p[i] = sentinel32;
            } else if (layers == 1) {
                /* Untimed GPU pre-fill so surface holds flat_col before min_fbread runs. */
                sceGxmBeginScene(ctx, 0, rt960, NULL, NULL, NULL, &csurf, NULL);
                sceGxmSetViewport(ctx, 480.0f, 480.0f, 272.0f, -272.0f, 0.0f, 1.0f);
                sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959u, 543u);
                sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
                sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
                sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
                sceGxmSetVertexProgram(ctx, vp_col);
                sceGxmSetFragmentProgram(ctx, fp_col);
                void *vu = NULL;
                sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                sceGxmSetUniformDataF(vu, wvp_col, 0, 16, ortho);
                sceGxmSetVertexStream(ctx, 0, cv960);
                sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 6);
                sceGxmEndScene(ctx, NULL, NULL);
                sceGxmFinish(ctx);
            }

            for (unsigned rep = 0; rep <= reps; ++rep) {
                sceGxmBeginScene(ctx, 0, rt960, NULL, NULL, NULL, &csurf, NULL);
                sceGxmSetViewport(ctx, 480.0f, 480.0f, 272.0f, -272.0f, 0.0f, 1.0f);
                sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959u, 543u);
                sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
                sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
                sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);

                for (unsigned d = 0; d < layers; ++d) {
                    sceGxmSetVertexProgram(ctx, vp_col);
                    sceGxmSetFragmentProgram(ctx, fp_min_fb);
                    void *vu = NULL;
                    sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                    sceGxmSetUniformDataF(vu, wvp_col, 0, 16, ortho);
                    sceGxmSetVertexStream(ctx, 0, cv960);
                    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 6);
                }

                uint32_t target_v = ++seq_v;
                uint32_t target_f = ++seq_f;
                SceGxmNotification nvn = { .address = nv, .value = target_v };
                SceGxmNotification nfn = { .address = nf, .value = target_f };
                uint64_t t0 = sceKernelGetProcessTimeWide();
                sceGxmEndScene(ctx, &nvn, &nfn);
                if (probe_wait_notify(nv, target_v, 5000000u) < 0) {
                    probe_log("P2M_TIMEOUT_V cfg=%s layers=%u\n", cfgs[ci].name, layers);
                    rc = -60; goto cleanup;
                }
                uint32_t vt = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
                if (probe_wait_notify(nf, target_f, 5000000u) < 0) {
                    probe_log("P2M_TIMEOUT_F cfg=%s layers=%u\n", cfgs[ci].name, layers);
                    rc = -61; goto cleanup;
                }
                uint32_t ft = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
                if (rep > 0) {
                    v_times[rep - 1u] = vt;
                    f_times[rep - 1u] = ft;
                }
            }

            int px_ok = 1;
            uint32_t sample = 0, expect = (layers == 0) ? (sentinel32 & 0x00ffffffu) : drawn_exp;
            if (layers == 0 || layers == 1) {
                sceGxmFinish(ctx);
                static const int xs[5] = { 1, 958, 1, 958, 480 };
                static const int ys[5] = { 1, 1, 542, 542, 272 };
                uint32_t sent_exp = sentinel32 & 0x00ffffffu;
                for (int k = 0; k < 5; ++k) {
                    uint32_t px = ((uint32_t *)col_mem)[ys[k] * 960 + xs[k]] & 0x00ffffffu;
                    if (k == 4) sample = px;
                    if (layers == 0) {
                        int ok0 = !p2_check_pixel(px, drawn_exp, 0) && (px == sent_exp || px == 0u);
                        if (!ok0) { px_ok = 0; sample = px; }
                    } else if (!p2_check_pixel(px, drawn_exp, 0)) {
                        px_ok = 0;
                        sample = px;
                    }
                }
                if (!px_ok) px_fails++;
            }

            uint32_t v_med = 0, v_max = 0, f_med = 0, f_max = 0;
            probe_stats_u32(v_times, reps, &v_med, &v_max);
            probe_stats_u32(f_times, reps, &f_med, &f_max);
            probe_log("P2_MIN_FBREAD cfg=%s layers=%u reps=%u v_med_us=%u v_max_us=%u f_med_us=%u f_max_us=%u "
                      "px_ok=%d px=%06x exp=%06x cpu=%d gpu=%d bus=%d\n",
                      cfgs[ci].name, layers, reps, v_med, v_max, f_med, f_max,
                      px_ok, (unsigned)sample, (unsigned)expect,
                      scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetBusClockFrequency());
        }
    }

    rc = px_fails ? -21 : 0;
    probe_log("PROBE2_MIN_FBREAD done px_fails=%u rc=%d\n", px_fails, rc);

cleanup:
    sceGxmFinish(ctx);
    if (rt960) sceGxmDestroyRenderTarget(rt960);
    if (fp_min_fb) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_min_fb);
    if (fp_col) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_col);
    if (vp_col) sceGxmShaderPatcherReleaseVertexProgram(patch, vp_col);
    if (id_min_fb) sceGxmShaderPatcherUnregisterProgram(patch, id_min_fb);
    if (id_cf) sceGxmShaderPatcherUnregisterProgram(patch, id_cf);
    if (id_cv) sceGxmShaderPatcherUnregisterProgram(patch, id_cv);
    probe_free_block(&b_geom);
    probe_free_block(&b_col_mn);
    probe_free_block(&b_col_cd);
    probe_gpu_reset_context();
    probe_log_memory("after_min_fbread");
    return rc;
}

int run_probe_m05_a(void) {
    probe_set_game_clocks(); /* 333/222/222/111 matching GoW & NFS */
    probe_log("M05A start\n");
    probe_log_clocks("m05a_start");
    probe_log_memory("before_m05a");

    ProbeBlock b_col_mn, b_dep_mn, b_tex_mn, b_geom;
    memset(&b_col_mn, 0, sizeof(b_col_mn));
    memset(&b_dep_mn, 0, sizeof(b_dep_mn));
    memset(&b_tex_mn, 0, sizeof(b_tex_mn));
    memset(&b_geom, 0, sizeof(b_geom));

    int rc = 0;
    SceGxmShaderPatcher *patch = g_gpu.patch;
    SceGxmContext *ctx = g_gpu.ctx;

    SceGxmShaderPatcherId id_cv = 0, id_cf = 0, id_tv = 0, id_tf = 0, id_pv = 0;
    SceGxmShaderPatcherId id_qsf = 0, id_qstf = 0, id_inc = 0;
    SceGxmVertexProgram *vp_col = NULL, *vp_tex = NULL, *vp_ge = NULL;
    SceGxmFragmentProgram *fp_col = NULL, *fp_tex_bl = NULL, *fp_p10 = NULL;
    SceGxmFragmentProgram *fp_qsf_bl = NULL, *fp_qstf_bl = NULL, *fp_inc = NULL;
    SceGxmRenderTarget *rt960 = NULL;

    if ((rc = probe_alloc_block("m5a-col",  2560u * 1024u, PROBE_MEM_MAIN_RW, &b_col_mn, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("m5a-dep",  2560u * 1024u, PROBE_MEM_MAIN_RW, &b_dep_mn, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("m5a-tex",   512u * 1024u, PROBE_MEM_MAIN_RW, &b_tex_mn, NULL)) < 0) goto cleanup;
    if ((rc = probe_alloc_block("m5a-geom",   64u * 1024u, PROBE_MEM_MAIN_RW, &b_geom,   NULL)) < 0) goto cleanup;

    const uint32_t tex_rgba = 0xffe0a040u; /* R=64, G=160, B=224, A=255 */
    uint32_t *t8888 = (uint32_t *)b_tex_mn.ptr;
    for (unsigned i = 0; i < P2_TEX_W * P2_TEX_H; ++i) t8888[i] = tex_rgba;

    uint8_t *gp = (uint8_t *)b_geom.ptr;
    P2ColorVert *cv960 = (P2ColorVert *)(gp + 0x0000);
    P2TexVert   *tv960 = (P2TexVert   *)(gp + 0x0100);
    P2GeVert    *gv960 = (P2GeVert    *)(gp + 0x0200);
    float *u_scissor   = (float       *)(gp + 0x0600);
    uint16_t *indices  = (uint16_t    *)(gp + 0x0700);
    static const uint16_t quad_idx[6] = { 0, 1, 2, 0, 2, 3 };
    memcpy(indices, quad_idx, sizeof(quad_idx));

    const float cx[4] = { 0, 1, 1, 0 }, cy[4] = { 0, 0, 1, 1 };
    const uint32_t bg_col = 0xff204060u; /* R=96, G=64, B=32, A=255 */
    for (int i = 0; i < 4; ++i) {
        cv960[i] = (P2ColorVert){ cx[i] * 960.0f, cy[i] * 544.0f, 0.5f, bg_col };
        tv960[i] = (P2TexVert){ cx[i] * 960.0f, cy[i] * 544.0f, 0.5f, cx[i], cy[i] };
        /* Alpha=0x80 (~0.5) so alpha-blended quick_short_f / tested_f cannot be HSR-hidden. */
        gv960[i] = (P2GeVert){ cx[i] * 960.0f, cy[i] * 544.0f, 0.5f, 1.0f, cx[i], cy[i], 0x80ffffffu, 1.0f, 1.0f, 0u };
    }
    u_scissor[0] = 0.0f; u_scissor[1] = 0.0f; u_scissor[2] = 961.0f; u_scissor[3] = 545.0f;

    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_color_v_gxp, &id_cv)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_color_f_gxp, &id_cf)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_tex_v_gxp, &id_tv)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)nr_tex_tint_f_gxp, &id_tf)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)gxm_pixel_v_gxp, &id_pv)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)gxm_quick_short_f_gxp, &id_qsf)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)gxm_quick_short_tested_f_gxp, &id_qstf)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, (const SceGxmProgram *)kz_fbread_inc_f_gxp, &id_inc)) < 0) goto cleanup;

    const SceGxmProgram *p_cv = (const SceGxmProgram *)nr_color_v_gxp;
    const SceGxmProgram *p_tv = (const SceGxmProgram *)nr_tex_v_gxp;
    const SceGxmProgram *p_pv = (const SceGxmProgram *)gxm_pixel_v_gxp;
    const SceGxmProgram *p_tf = (const SceGxmProgram *)nr_tex_tint_f_gxp;
    const SceGxmProgram *p_qsf = (const SceGxmProgram *)gxm_quick_short_f_gxp;
    const SceGxmProgram *p_qstf = (const SceGxmProgram *)gxm_quick_short_tested_f_gxp;

    {
        SceGxmVertexAttribute attrs[2] = {
            { 0, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_cv, "aPosition")) },
            { 0, 12, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_cv, "aColor")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(P2ColorVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_cv, attrs, 2, &st, 1, &vp_col)) < 0) goto cleanup;
    }
    {
        SceGxmVertexAttribute attrs[2] = {
            { 0, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_tv, "aPosition")) },
            { 0, 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_tv, "aTexcoord")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(P2TexVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_tv, attrs, 2, &st, 1, &vp_tex)) < 0) goto cleanup;
    }
    {
        SceGxmVertexAttribute attrs[6] = {
            { 0, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aPosition")) },
            { 0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aTexcoord")) },
            { 0, 24, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aColor")) },
            { 0, 28, SCE_GXM_ATTRIBUTE_FORMAT_F32, 1, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aFog")) },
            { 0, 32, SCE_GXM_ATTRIBUTE_FORMAT_F32, 1, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aProjected")) },
            { 0, 36, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_pv, "aSpecular")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(P2GeVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_pv, attrs, 6, &st, 1, &vp_ge)) < 0) goto cleanup;
    }

    SceGxmBlendInfo blend_on = {
        .colorMask = SCE_GXM_COLOR_MASK_ALL,
        .colorFunc = SCE_GXM_BLEND_FUNC_ADD,
        .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
        .colorSrc = SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
        .colorDst = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaSrc = SCE_GXM_BLEND_FACTOR_ONE,
        .alphaDst = SCE_GXM_BLEND_FACTOR_ZERO,
    };
    SceGxmBlendInfo blend_p10 = {
        .colorMask = SCE_GXM_COLOR_MASK_ALL,
        .colorFunc = SCE_GXM_BLEND_FUNC_ADD,
        .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
        .colorSrc = SCE_GXM_BLEND_FACTOR_ONE,
        .colorDst = SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
        .alphaSrc = SCE_GXM_BLEND_FACTOR_ONE,
        .alphaDst = SCE_GXM_BLEND_FACTOR_ZERO,
    };
    SceGxmBlendInfo blend_off = { .colorMask = SCE_GXM_COLOR_MASK_ALL, .colorFunc = SCE_GXM_BLEND_FUNC_NONE, .alphaFunc = SCE_GXM_BLEND_FUNC_NONE };

    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_cf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_cv, &fp_col)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_tf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_on, p_tv, &fp_tex_bl)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_tf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_p10, p_tv, &fp_p10)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_qsf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_on, p_pv, &fp_qsf_bl)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_qstf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_on, p_pv, &fp_qstf_bl)) < 0) goto cleanup;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_inc, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, &blend_off, p_cv, &fp_inc)) < 0) goto cleanup;

    SceGxmRenderTargetParams rtp;
    memset(&rtp, 0, sizeof(rtp));
    rtp.width = 960; rtp.height = 544; rtp.scenesPerFrame = 1; rtp.driverMemBlock = -1; rtp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rtp, &rt960)) < 0) goto cleanup;

    const SceGxmProgramParameter *wvp_col = sceGxmProgramFindParameterByName(p_cv, "wvp");
    const SceGxmProgramParameter *wvp_tex = sceGxmProgramFindParameterByName(p_tv, "wvp");
    const SceGxmProgramParameter *wvp_ge  = sceGxmProgramFindParameterByName(p_pv, "wvp");
    const SceGxmProgramParameter *u_tint  = sceGxmProgramFindParameterByName(p_tf, "uTintColor");
    float ortho[16];
    probe_make_ortho(ortho, 960.0f, 544.0f);

    SceGxmColorSurface csurf;
    memset(&csurf, 0, sizeof(csurf));
    rc = sceGxmColorSurfaceInit(&csurf, SCE_GXM_COLOR_FORMAT_A8B8G8R8,
                                SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, 960u, 544u, 960u, b_col_mn.ptr);
    if (rc < 0) goto cleanup;

    SceGxmDepthStencilSurface dsurf_ls, dsurf_nols;
    memset(&dsurf_ls, 0, sizeof(dsurf_ls));
    memset(&dsurf_nols, 0, sizeof(dsurf_nols));
    rc = sceGxmDepthStencilSurfaceInit(&dsurf_ls, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                       SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, 960u, b_dep_mn.ptr, NULL);
    if (rc < 0) goto cleanup;
    dsurf_nols = dsurf_ls;
    sceGxmDepthStencilSurfaceSetForceLoadMode(&dsurf_ls, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&dsurf_ls, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED);
    sceGxmDepthStencilSurfaceSetForceLoadMode(&dsurf_nols, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&dsurf_nols, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);

    SceGxmTexture tex;
    rc = sceGxmTextureInitLinear(&tex, b_tex_mn.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, P2_TEX_W, P2_TEX_H, 1);
    if (!rc) rc = sceGxmTextureSetMinFilter(&tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (!rc) rc = sceGxmTextureSetMagFilter(&tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc < 0) goto cleanup;

    volatile uint32_t *nv = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_V;
    volatile uint32_t *nf = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_F;
    uint32_t seq_v = *nv, seq_f = *nf;
    unsigned reps = g_gpu.fast_mode ? 2u : P2_MAX_REPS;
    unsigned px_fails = 0;

    enum { M5A_QSF = 0, M5A_QSTF, M5A_NRTF, M5A_FBINC, M5A_P10_LS, M5A_P10_NOLS, M5A_COUNT };
    static const char *const k_names[M5A_COUNT] = {
        "m05a_quick_short_blend_main",
        "m05a_quick_short_tested_blend_main",
        "m05a_nr_tex_tint_blend_main",
        "m05a_fbread_inc_main",
        "m05a_p10_ff_s8d24_ls_main",
        "m05a_p10_ff_s8d24_nols_main",
    };
    static const unsigned layer_list[5] = { 0, 1, 2, 4, 8 };
    const float tint_half[4] = { 1.0f, 1.0f, 1.0f, 0.5f };
    const float tint_p10[4]  = { 0.4f, 0.4f, 0.4f, 0.6f };
    const uint32_t inc_init  = 0xff020406u; /* R=6, G=4, B=2 */
    const uint32_t drawn_exp = tex_rgba & 0x00ffffffu;
    const uint32_t p10_1x_exp = 0x006d6653u; /* 0.4*(64,160,224) + 0.6*(96,64,32) */

    for (unsigned ci = 0; ci < M5A_COUNT; ++ci) {
        sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
        int is_p10 = (ci == M5A_P10_LS || ci == M5A_P10_NOLS);
        SceGxmDepthStencilSurface *dptr = (ci == M5A_P10_LS) ? &dsurf_ls : ((ci == M5A_P10_NOLS) ? &dsurf_nols : NULL);

        for (unsigned li = 0; li < 5; ++li) {
            unsigned layers = layer_list[li];
            uint32_t v_times[P2_MAX_REPS], f_times[P2_MAX_REPS];

            /* Pre-fill surface via GPU clear quad so GPU-cached targets (e.g. Vita3K)
             * always hold the exact initial color before timed reps run. */
            uint32_t prefill_col = (layers == 0) ? 0xff112233u : ((ci == M5A_FBINC) ? inc_init : bg_col);
            {
                for (int i = 0; i < 4; ++i) cv960[i].rgba = prefill_col;
                sceGxmBeginScene(ctx, 0, rt960, NULL, NULL, NULL, &csurf, is_p10 ? &dsurf_ls : NULL);
                sceGxmSetViewport(ctx, 480.0f, 480.0f, 272.0f, -272.0f, 0.0f, 1.0f);
                sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959u, 543u);
                sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
                sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
                sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
                if (is_p10) {
                    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS,
                        SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_REPLACE, 0xffu, 0xffu);
                    sceGxmSetFrontStencilRef(ctx, 0x10u);
                }
                sceGxmSetVertexProgram(ctx, vp_col);
                sceGxmSetFragmentProgram(ctx, fp_col);
                void *vu = NULL;
                sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                sceGxmSetUniformDataF(vu, wvp_col, 0, 16, ortho);
                sceGxmSetVertexStream(ctx, 0, cv960);
                sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 6);
                sceGxmEndScene(ctx, NULL, NULL);
                sceGxmFinish(ctx);
            }

            /* For P10 L1, verify exact 1-draw blend+stencil result before timed reps converge. */
            int p10_1x_ok = 1;
            uint32_t p10_1x_px = 0;
            if (is_p10 && layers == 1) {
                sceGxmBeginScene(ctx, 0, rt960, NULL, NULL, NULL, &csurf, &dsurf_ls);
                sceGxmSetViewport(ctx, 480.0f, 480.0f, 272.0f, -272.0f, 0.0f, 1.0f);
                sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959u, 543u);
                sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
                sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
                sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
                sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_EQUAL,
                    SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0x10u, 0x00u);
                sceGxmSetFrontStencilRef(ctx, 0x10u);
                sceGxmSetVertexProgram(ctx, vp_tex);
                sceGxmSetFragmentProgram(ctx, fp_p10);
                void *vu = NULL;
                sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                sceGxmSetUniformDataF(vu, wvp_tex, 0, 16, ortho);
                sceGxmSetFragmentTexture(ctx, 0, &tex);
                void *fu = NULL;
                sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu);
                sceGxmSetUniformDataF(fu, u_tint, 0, 4, tint_p10);
                sceGxmSetVertexStream(ctx, 0, tv960);
                sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 6);
                sceGxmEndScene(ctx, NULL, NULL);
                sceGxmFinish(ctx);
                p10_1x_px = ((uint32_t *)b_col_mn.ptr)[272 * 960 + 480] & 0x00ffffffu;
                p10_1x_ok = p2_check_pixel(p10_1x_px, p10_1x_exp, 0);
                if (!p10_1x_ok) px_fails++;
            }

            for (unsigned rep = 0; rep <= reps; ++rep) {
                sceGxmBeginScene(ctx, 0, rt960, NULL, NULL, NULL, &csurf, dptr);
                sceGxmSetViewport(ctx, 480.0f, 480.0f, 272.0f, -272.0f, 0.0f, 1.0f);
                sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959u, 543u);
                sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
                sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
                sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);

                if (ci == M5A_P10_NOLS && layers > 0) {
                    /* Write stencil 0x10 inside this scene so nols stencil test still passes. */
                    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS,
                        SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_REPLACE, 0xffu, 0xffu);
                    sceGxmSetFrontStencilRef(ctx, 0x10u);
                    sceGxmSetVertexProgram(ctx, vp_col);
                    sceGxmSetFragmentProgram(ctx, fp_col);
                    void *vu = NULL;
                    sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                    sceGxmSetUniformDataF(vu, wvp_col, 0, 16, ortho);
                    sceGxmSetVertexStream(ctx, 0, cv960);
                    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 6);
                }

                if (is_p10) {
                    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_EQUAL,
                        SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0x10u, 0x00u);
                    sceGxmSetFrontStencilRef(ctx, 0x10u);
                } else {
                    sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS,
                        SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xffu, 0x00u);
                }

                for (unsigned d = 0; d < layers; ++d) {
                    if (ci == M5A_QSF || ci == M5A_QSTF) {
                        sceGxmSetVertexProgram(ctx, vp_ge);
                        sceGxmSetFragmentProgram(ctx, (ci == M5A_QSF) ? fp_qsf_bl : fp_qstf_bl);
                        void *vu = NULL;
                        sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                        sceGxmSetUniformDataF(vu, wvp_ge, 0, 16, ortho);
                        sceGxmSetVertexUniformBuffer(ctx, 1, u_scissor);
                        sceGxmSetFragmentTexture(ctx, 0, &tex);
                        void *fu = NULL;
                        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu);
                        const SceGxmProgram *fp = (ci == M5A_QSF) ? p_qsf : p_qstf;
                        set_u4(fu, fp, "part", (const float[4]){ 1.0f, 1.0f, 1.0f, 0.0f });
                        set_u4(fu, fp, "least", k_zero4);
                        set_u4(fu, fp, "alpha", (const float[4]){ 0.0f, 1.0f, 0.0f, 0.0f });
                        set_u4(fu, fp, "fogColor", (const float[4]){ 0.0f, 0.0f, 0.0f, 1.0f });
                        set_u4(fu, fp, "fixedSource", (const float[4]){ 1.0f, 1.0f, 1.0f, 0.0f });
                        set_u4(fu, fp, "test", (const float[4]){ 0.5f, 255.5f, 1.0f, 255.0f });
                        sceGxmSetVertexStream(ctx, 0, gv960);
                    } else if (ci == M5A_NRTF || is_p10) {
                        sceGxmSetVertexProgram(ctx, vp_tex);
                        sceGxmSetFragmentProgram(ctx, is_p10 ? fp_p10 : fp_tex_bl);
                        void *vu = NULL;
                        sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                        sceGxmSetUniformDataF(vu, wvp_tex, 0, 16, ortho);
                        sceGxmSetFragmentTexture(ctx, 0, &tex);
                        void *fu = NULL;
                        sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu);
                        sceGxmSetUniformDataF(fu, u_tint, 0, 4, is_p10 ? tint_p10 : tint_half);
                        sceGxmSetVertexStream(ctx, 0, tv960);
                    } else { /* M5A_FBINC */
                        sceGxmSetVertexProgram(ctx, vp_col);
                        sceGxmSetFragmentProgram(ctx, fp_inc);
                        void *vu = NULL;
                        sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
                        sceGxmSetUniformDataF(vu, wvp_col, 0, 16, ortho);
                        sceGxmSetVertexStream(ctx, 0, cv960);
                    }
                    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 6);
                }

                uint32_t tv = ++seq_v, tf = ++seq_f;
                SceGxmNotification nvn = { .address = nv, .value = tv };
                SceGxmNotification nfn = { .address = nf, .value = tf };
                uint64_t t0 = sceKernelGetProcessTimeWide();
                sceGxmEndScene(ctx, &nvn, &nfn);
                if (probe_wait_notify(nv, tv, 5000000u) < 0) { probe_log("M05A_TIMEOUT_V cfg=%s layers=%u\n", k_names[ci], layers); rc = -60; goto cleanup; }
                uint32_t vt = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
                if (probe_wait_notify(nf, tf, 5000000u) < 0) { probe_log("M05A_TIMEOUT_F cfg=%s layers=%u\n", k_names[ci], layers); rc = -61; goto cleanup; }
                uint32_t ft = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
                if (rep > 0) { v_times[rep - 1u] = vt; f_times[rep - 1u] = ft; }
            }

            int px_ok = p10_1x_ok;
            uint32_t sample = 0, expect = 0x112233u;
            if (layers == 0 || ci == M5A_FBINC || layers == 1) {
                sceGxmFinish(ctx);
                static const int xs[5] = { 1, 958, 1, 958, 480 };
                static const int ys[5] = { 1, 1, 542, 542, 272 };
                if (layers == 0) {
                    expect = 0x112233u;
                } else if (ci == M5A_FBINC) {
                    uint32_t delta = (reps + 1u) * layers;
                    uint32_t er = (6u + delta) & 255u;
                    uint32_t eg = (4u + delta) & 255u;
                    uint32_t eb = (2u + delta) & 255u;
                    expect = (eb << 16) | (eg << 8) | er;
                } else if (ci == M5A_P10_NOLS) {
                    /* Each rep redraws bg_col before blending 1x P10. */
                    expect = p10_1x_exp;
                } else if (ci == M5A_P10_LS) {
                    /* Initial 1x verify draw + (reps + 1) timed blends of 0.4*tex + 0.6*dst. */
                    double r = 96.0, g = 64.0, b = 32.0;
                    for (unsigned s = 0; s < reps + 2u; ++s) {
                        r = 64.0 * 0.4 + r * 0.6;
                        g = 160.0 * 0.4 + g * 0.6;
                        b = 224.0 * 0.4 + b * 0.6;
                    }
                    expect = ((uint32_t)(b + 0.5) << 16) | ((uint32_t)(g + 0.5) << 8) | (uint32_t)(r + 0.5);
                } else if (ci == M5A_QSF || ci == M5A_QSTF || ci == M5A_NRTF) {
                    /* (reps + 1) alpha-blends of tex over bg_col (alpha ~ 0.5). */
                    double a = (ci == M5A_NRTF) ? 0.5 : (128.0 / 255.0);
                    double r = 96.0, g = 64.0, b = 32.0;
                    for (unsigned s = 0; s < reps + 1u; ++s) {
                        r = 64.0 * a + r * (1.0 - a);
                        g = 160.0 * a + g * (1.0 - a);
                        b = 224.0 * a + b * (1.0 - a);
                    }
                    expect = ((uint32_t)(b + 0.5) << 16) | ((uint32_t)(g + 0.5) << 8) | (uint32_t)(r + 0.5);
                } else {
                    expect = drawn_exp;
                }
                for (int k = 0; k < 5; ++k) {
                    uint32_t px = ((uint32_t *)b_col_mn.ptr)[ys[k] * 960 + xs[k]] & 0x00ffffffu;
                    if (k == 4) sample = px;
                    if (layers == 0) {
                        if (!(px == 0x112233u || px == 0u)) { px_ok = 0; sample = px; }
                    } else if (ci == M5A_FBINC) {
                        /* Exact match proves every single layer of every rep executed! */
                        if (px != expect) { px_ok = 0; sample = px; }
                    } else if (!p2_check_pixel(px, expect, 0)) {
                        px_ok = 0; sample = px;
                    }
                }
                if (is_p10 && layers == 1 && !p10_1x_ok) {
                    sample = p10_1x_px;
                    expect = p10_1x_exp;
                }
                if (!px_ok) px_fails++;
            }

            uint32_t v_min = 0, v_med = 0, v_max = 0, f_min = 0, f_med = 0, f_max = 0;
            probe_stats_minmax_u32(v_times, reps, &v_min, &v_med, &v_max);
            probe_stats_minmax_u32(f_times, reps, &f_min, &f_med, &f_max);
            probe_log("M05A cfg=%s layers=%u reps=%u v_min_us=%u v_med_us=%u v_max_us=%u "
                      "f_min_us=%u f_med_us=%u f_max_us=%u px_ok=%d px=%06x exp=%06x "
                      "cpu=%d gpu=%d bus=%d xbar=%d\n",
                      k_names[ci], layers, reps, v_min, v_med, v_max, f_min, f_med, f_max,
                      px_ok, (unsigned)sample, (unsigned)expect,
                      scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency(),
                      scePowerGetBusClockFrequency(), scePowerGetGpuXbarClockFrequency());
        }
    }

    rc = px_fails ? -22 : 0;
    probe_log("M05A done px_fails=%u rc=%d\n", px_fails, rc);

cleanup:
    sceGxmFinish(ctx);
    if (rt960) sceGxmDestroyRenderTarget(rt960);
    if (fp_inc) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_inc);
    if (fp_qstf_bl) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_qstf_bl);
    if (fp_qsf_bl) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_qsf_bl);
    if (fp_p10) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_p10);
    if (fp_tex_bl) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_tex_bl);
    if (fp_col) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp_col);
    if (vp_ge) sceGxmShaderPatcherReleaseVertexProgram(patch, vp_ge);
    if (vp_tex) sceGxmShaderPatcherReleaseVertexProgram(patch, vp_tex);
    if (vp_col) sceGxmShaderPatcherReleaseVertexProgram(patch, vp_col);
    if (id_inc) sceGxmShaderPatcherUnregisterProgram(patch, id_inc);
    if (id_qstf) sceGxmShaderPatcherUnregisterProgram(patch, id_qstf);
    if (id_qsf) sceGxmShaderPatcherUnregisterProgram(patch, id_qsf);
    if (id_pv) sceGxmShaderPatcherUnregisterProgram(patch, id_pv);
    if (id_tf) sceGxmShaderPatcherUnregisterProgram(patch, id_tf);
    if (id_cf) sceGxmShaderPatcherUnregisterProgram(patch, id_cf);
    if (id_cv) sceGxmShaderPatcherUnregisterProgram(patch, id_cv);
    probe_free_block(&b_geom);
    probe_free_block(&b_tex_mn);
    probe_free_block(&b_dep_mn);
    probe_free_block(&b_col_mn);
    probe_gpu_reset_context();
    probe_log_memory("after_m05a");
    return rc;
}
