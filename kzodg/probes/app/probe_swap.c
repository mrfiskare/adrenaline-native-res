/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Link-time SceGxm wrapper, 1-scene recorder, and fragment shader swapper
 * for kzodg_probe M0.5. All calls from libgegxm.a are intercepted via
 * -Wl,--wrap=... without modifying ge-gxm. */
#include "probe_swap.h"
#include "probe_common.h"
#include "probe_shaders.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/power.h>
#include <stdlib.h>
#include <string.h>

/* ---- Real SceGxm symbols provided by linker --wrap ---- */
extern int __real_sceGxmShaderPatcherRegisterProgram(SceGxmShaderPatcher *p, const SceGxmProgram *hdr, SceGxmShaderPatcherId *id);
extern int __real_sceGxmShaderPatcherUnregisterProgram(SceGxmShaderPatcher *p, SceGxmShaderPatcherId id);
extern int __real_sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher *p, SceGxmShaderPatcherId id,
    const SceGxmVertexAttribute *attrs, unsigned attrCount, const SceGxmVertexStream *streams, unsigned streamCount, SceGxmVertexProgram **vp);
extern int __real_sceGxmShaderPatcherReleaseVertexProgram(SceGxmShaderPatcher *p, SceGxmVertexProgram *vp);
extern int __real_sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher *p, SceGxmShaderPatcherId id,
    SceGxmOutputRegisterFormat outFmt, SceGxmMultisampleMode msaa, const SceGxmBlendInfo *blend,
    const SceGxmProgram *vp, SceGxmFragmentProgram **fp);
extern int __real_sceGxmShaderPatcherReleaseFragmentProgram(SceGxmShaderPatcher *p, SceGxmFragmentProgram *fp);
extern int __real_sceGxmBeginScene(SceGxmContext *ctx, unsigned flags, const SceGxmRenderTarget *rt,
    const SceGxmValidRegion *valid, SceGxmSyncObject *vsync, SceGxmSyncObject *fsync,
    const SceGxmColorSurface *csurf, const SceGxmDepthStencilSurface *dsurf);
extern int __real_sceGxmEndScene(SceGxmContext *ctx, const SceGxmNotification *vn, const SceGxmNotification *fn);
extern void __real_sceGxmSetViewport(SceGxmContext *ctx, float xOff, float xScale, float yOff, float yScale, float zOff, float zScale);
extern void __real_sceGxmSetCullMode(SceGxmContext *ctx, SceGxmCullMode mode);
extern void __real_sceGxmSetRegionClip(SceGxmContext *ctx, SceGxmRegionClipMode mode, unsigned xMin, unsigned yMin, unsigned xMax, unsigned yMax);
extern void __real_sceGxmSetTwoSidedEnable(SceGxmContext *ctx, SceGxmTwoSidedMode enable);
extern void __real_sceGxmSetFrontDepthFunc(SceGxmContext *ctx, SceGxmDepthFunc df);
extern void __real_sceGxmSetFrontDepthWriteEnable(SceGxmContext *ctx, SceGxmDepthWriteMode dw);
extern void __real_sceGxmSetFrontStencilFunc(SceGxmContext *ctx, SceGxmStencilFunc func,
    SceGxmStencilOp sfail, SceGxmStencilOp dfail, SceGxmStencilOp dpass, unsigned char cmpMask, unsigned char wrMask);
extern void __real_sceGxmSetFrontStencilRef(SceGxmContext *ctx, unsigned sref);
extern void __real_sceGxmSetVertexProgram(SceGxmContext *ctx, const SceGxmVertexProgram *vp);
extern void __real_sceGxmSetFragmentProgram(SceGxmContext *ctx, const SceGxmFragmentProgram *fp);
extern int __real_sceGxmSetVertexStream(SceGxmContext *ctx, unsigned idx, const void *data);
extern int __real_sceGxmSetVertexUniformBuffer(SceGxmContext *ctx, unsigned idx, const void *data);
extern int __real_sceGxmReserveVertexDefaultUniformBuffer(SceGxmContext *ctx, void **out);
extern int __real_sceGxmSetFragmentTexture(SceGxmContext *ctx, unsigned idx, const SceGxmTexture *tex);
extern int __real_sceGxmReserveFragmentDefaultUniformBuffer(SceGxmContext *ctx, void **out);
extern int __real_sceGxmSetFragmentUniformBuffer(SceGxmContext *ctx, unsigned idx, const void *data);
extern int __real_sceGxmDraw(SceGxmContext *ctx, SceGxmPrimitiveType ptype, SceGxmIndexFormat itype, const void *idata, unsigned icount);

/* ---- Program & FP tracking ---- */
typedef enum {
    GE_KIND_HELPER = 0,
    GE_KIND_PLAIN,
    GE_KIND_TEX,
    GE_KIND_TEX_FOG,
    GE_KIND_TEX_ATEST,
    GE_KIND_TEX_FOG_ATEST,
    GE_KIND_READ_PLAIN,
    GE_KIND_READ_TEX,
    GE_KIND_PIXEL_FALLBACK,
} GeKind;

enum {
    MAX_PROGS = 128,
    MAX_FPS   = 256,
    MAX_VPS   = 256,
    MAX_SWAP_CACHE = 128,
    SWAP_FLAT = 0,
    SWAP_TEX,
    SWAP_TEX_FOG,
    SWAP_TEX_ATEST,
    SWAP_TEX_FOG_ATEST,
    SWAP_FBREAD,
    SWAP_NUM_SHADERS,
};

typedef struct {
    SceGxmShaderPatcherId id;
    const SceGxmProgram *hdr;
    uint32_t ubuf_bytes;
    GeKind kind;
    int slot_fog;        /* float offset of fogColor, or -1 */
    int slot_test;       /* float offset of test, or -1 */
    int slot_stencil;    /* float offset of stencil, or -1 */
    int slot_src_from;   /* float offset of sourceFrom, or -1 */
    int slot_dst_from;   /* float offset of targetFrom, or -1 */
    int slot_alpha_out;  /* float offset of alphaOut, or -1 */
    int has_discard;
    int has_tex;
    int has_fog_param;
    int is_read;
    int is_fallback;
    uint32_t rec_draws;
} ProgInfo;

typedef struct {
    const SceGxmVertexProgram *vp;
    uint32_t ubuf_bytes;
} VpInfo;

typedef struct {
    const SceGxmFragmentProgram *fp;
    const ProgInfo *pi;
    int has_blend;
    SceGxmBlendInfo blend;
} FpInfo;

typedef struct {
    int shader_slot;
    int has_blend;
    SceGxmBlendInfo blend;
    SceGxmFragmentProgram *fp;
} SwapCacheEnt;

static ProgInfo g_progs[MAX_PROGS];
static unsigned g_nprogs;
static VpInfo g_vps[MAX_VPS];
static unsigned g_nvps;
static FpInfo g_fps[MAX_FPS];
static unsigned g_nfps;

static SceGxmShaderPatcher *g_swap_patch;
static SceGxmShaderPatcherId g_swap_ids[SWAP_NUM_SHADERS];
static int g_swap_fog_slot[SWAP_NUM_SHADERS];
static int g_swap_test_slot[SWAP_NUM_SHADERS];
static uint32_t g_swap_ubuf[SWAP_NUM_SHADERS];
static SwapCacheEnt g_swap_cache[MAX_SWAP_CACHE];
static unsigned g_nswap_cache;
static int g_swap_ready;

/* Untimed full-screen zero-clear helper for B1 CRC verification. */
typedef struct { float x, y, z; uint32_t rgba; } SwapClearVert;
static SceGxmShaderPatcherId g_clr_vid, g_clr_fid;
static SceGxmVertexProgram *g_clr_vp;
static SceGxmFragmentProgram *g_clr_fp;
static const SceGxmProgramParameter *g_clr_wvp;
static ProbeBlock g_clr_geom;

/* Dedicated S8D24 depth-stencil surface for B4/B5 (ge-gxm's own surface is DF32). */
static ProbeBlock g_s8d24_blk;
static SceGxmDepthStencilSurface g_s8d24_dsurf;
static int g_has_s8d24;

static const float k_zero4[4] = { 0, 0, 0, 0 };
static const float k_pass_test[4] = { -1.0f, 256.0f, 1.0f, 255.0f };

static int param_float_slot(const SceGxmProgram *hdr, const char *name) {
    const SceGxmProgramParameter *p = sceGxmProgramFindParameterByName(hdr, name);
    if (!p) return -1;
    if (sceGxmProgramParameterGetCategory(p) != SCE_GXM_PARAMETER_CATEGORY_UNIFORM) return -1;
    return (int)sceGxmProgramParameterGetResourceIndex(p);
}

static const ProgInfo *find_prog(SceGxmShaderPatcherId id) {
    for (unsigned i = 0; i < g_nprogs; ++i)
        if (g_progs[i].id == id) return &g_progs[i];
    return NULL;
}

static const VpInfo *find_vp(const SceGxmVertexProgram *vp) {
    for (unsigned i = 0; i < g_nvps; ++i)
        if (g_vps[i].vp == vp) return &g_vps[i];
    return NULL;
}

static const FpInfo *find_fp(const SceGxmFragmentProgram *fp) {
    for (unsigned i = 0; i < g_nfps; ++i)
        if (g_fps[i].fp == fp) return &g_fps[i];
    return NULL;
}

static GeKind classify_prog(const SceGxmProgram *hdr, int *has_tex, int *has_fog, int *has_disc, int *is_read, int *is_fallback) {
    int tex = (sceGxmProgramFindParameterByName(hdr, "tex") != NULL);
    int disc = (sceGxmProgramIsDiscardUsed(hdr) != 0);
    int rd = (sceGxmProgramFindParameterByName(hdr, "sourceFixed") != NULL);
    int fog_p = (sceGxmProgramFindParameterByName(hdr, "fogColor") != NULL);
    int least_p = (sceGxmProgramFindParameterByName(hdr, "least") != NULL);
    int size_p = (sceGxmProgramFindParameterByName(hdr, "sizeInfo") != NULL);
    int st_p = (sceGxmProgramFindParameterByName(hdr, "stencil") != NULL);
    *has_tex = tex; *has_fog = fog_p; *has_disc = disc; *is_read = rd; *is_fallback = (!least_p && !rd && (size_p || st_p));
    if (!least_p && !rd) return (size_p || st_p) ? GE_KIND_PIXEL_FALLBACK : GE_KIND_HELPER;
    if (rd) return tex ? GE_KIND_READ_TEX : GE_KIND_READ_PLAIN;
    if (!tex) return GE_KIND_PLAIN;
    if (disc && fog_p) return GE_KIND_TEX_FOG_ATEST;
    if (disc) return GE_KIND_TEX_ATEST;
    if (fog_p) return GE_KIND_TEX_FOG;
    return GE_KIND_TEX;
}

/* ---- Scene recorder ---- */
typedef enum {
    CMD_VIEWPORT = 1,
    CMD_CULL,
    CMD_REGION_CLIP,
    CMD_TWO_SIDED,
    CMD_DEPTH_FUNC,
    CMD_DEPTH_WRITE,
    CMD_STENCIL_FUNC,
    CMD_STENCIL_REF,
    CMD_SET_VP,
    CMD_SET_FP,
    CMD_SET_STREAM,
    CMD_SET_VUB,
    CMD_SET_FTEX,
    CMD_SET_FUB,
    CMD_DRAW,
} CmdType;

typedef struct {
    uint8_t type;
    uint8_t u8_a, u8_b, u8_c;
    uint32_t u32_a, u32_b, u32_c, u32_d;
    union {
        struct { float xOff, xScale, yOff, yScale, zOff, zScale; } vp;
        struct { const void *ptr; } ptr;
        struct { SceGxmTexture tex; } tex;
        struct {
            const void *indexData;
            uint32_t indexCount;
            uint32_t primType;
            uint32_t indexType;
            uint32_t vu_off, vu_len;
            uint32_t fu_off, fu_len;
            uint32_t fp_idx;
            uint8_t is_p10_ff;
            uint8_t fog_active;
            uint8_t atest_active;
            uint8_t kind;
            float fog_rgb[4];
            float test_v[4];
        } draw;
    } d;
} RecCmd;

static int g_rec_armed;
static int g_rec_in_scene;
static int g_rec_done;
static int g_rec_err;

static const SceGxmRenderTarget *g_rec_rt;
static unsigned g_rec_flags;
static SceGxmColorSurface g_rec_csurf;
static SceGxmDepthStencilSurface g_rec_dsurf;
static int g_rec_has_dsurf;

static RecCmd *g_rec_cmds;
static unsigned g_rec_ncmds, g_rec_cap;
static uint8_t *g_rec_ublob;
static uint32_t g_rec_ulen, g_rec_ucap;

static const SceGxmVertexProgram *g_cur_vp;
static const SceGxmFragmentProgram *g_cur_fp;
static void *g_last_vub;
static void *g_last_fub;
static uint32_t g_last_fu_off;
static uint32_t g_last_fu_len;
static int g_vub_dirty;
static int g_fub_dirty;
static SwapCounts g_rec_counts;

/* Mirror stencil/depth state during replay so we can cleanly restore after P10. */
static int g_last_st_func;
static int g_last_st_sfail, g_last_st_dfail, g_last_st_dpass;
static unsigned char g_last_st_cmask, g_last_st_wmask;
static unsigned g_last_st_ref;

static int rec_push_cmd(const RecCmd *c) {
    if (g_rec_ncmds >= g_rec_cap) {
        unsigned ncap = g_rec_cap ? g_rec_cap * 2u : 4096u;
        if (ncap > 262144u) { g_rec_err = -90; return -90; }
        RecCmd *p = (RecCmd *)realloc(g_rec_cmds, ncap * sizeof(RecCmd));
        if (!p) { g_rec_err = -91; return -91; }
        g_rec_cmds = p;
        g_rec_cap = ncap;
    }
    g_rec_cmds[g_rec_ncmds++] = *c;
    return 0;
}

static uint32_t rec_push_ublob(const void *src, uint32_t bytes) {
    if (!src || !bytes) return 0;
    uint32_t align_len = (bytes + 15u) & ~15u;
    if (g_rec_ulen + align_len > g_rec_ucap) {
        uint32_t ncap = g_rec_ucap ? g_rec_ucap * 2u : (256u * 1024u);
        while (ncap < g_rec_ulen + align_len) ncap *= 2u;
        if (ncap > 16u * 1024u * 1024u) { g_rec_err = -92; return 0; }
        uint8_t *p = (uint8_t *)realloc(g_rec_ublob, ncap);
        if (!p) { g_rec_err = -93; return 0; }
        g_rec_ublob = p;
        g_rec_ucap = ncap;
    }
    uint32_t off = g_rec_ulen;
    memcpy(g_rec_ublob + off, src, bytes);
    g_rec_ulen += align_len;
    return off;
}

/* ---- Link-time wrappers ---- */
int __wrap_sceGxmShaderPatcherRegisterProgram(SceGxmShaderPatcher *p, const SceGxmProgram *hdr, SceGxmShaderPatcherId *id) {
    int rc = __real_sceGxmShaderPatcherRegisterProgram(p, hdr, id);
    if (rc == 0 && id && *id && g_nprogs < MAX_PROGS) {
        ProgInfo *pi = &g_progs[g_nprogs++];
        memset(pi, 0, sizeof(*pi));
        pi->id = *id;
        pi->hdr = hdr;
        pi->ubuf_bytes = (sceGxmProgramGetDefaultUniformBufferSize(hdr) + 15u) & ~15u;
        pi->kind = classify_prog(hdr, &pi->has_tex, &pi->has_fog_param, &pi->has_discard, &pi->is_read, &pi->is_fallback);
        pi->slot_fog = param_float_slot(hdr, "fogColor");
        pi->slot_test = param_float_slot(hdr, "test");
        pi->slot_stencil = param_float_slot(hdr, "stencil");
        pi->slot_src_from = param_float_slot(hdr, "sourceFrom");
        pi->slot_dst_from = param_float_slot(hdr, "targetFrom");
        pi->slot_alpha_out = param_float_slot(hdr, "alphaOut");
    }
    return rc;
}

int __wrap_sceGxmShaderPatcherUnregisterProgram(SceGxmShaderPatcher *p, SceGxmShaderPatcherId id) {
    for (unsigned i = 0; i < g_nprogs; ++i) {
        if (g_progs[i].id == id) {
            /* Keep g_fps[].pi pointing to valid entries by shifting/clearing only dead ones. */
            const ProgInfo *dead = &g_progs[i];
            for (unsigned j = 0; j < g_nfps; ++j) {
                if (g_fps[j].pi == dead) g_fps[j].pi = NULL;
                else if (g_fps[j].pi == &g_progs[g_nprogs - 1]) g_fps[j].pi = &g_progs[i];
            }
            g_progs[i] = g_progs[--g_nprogs];
            break;
        }
    }
    return __real_sceGxmShaderPatcherUnregisterProgram(p, id);
}

int __wrap_sceGxmShaderPatcherCreateVertexProgram(SceGxmShaderPatcher *p, SceGxmShaderPatcherId id,
    const SceGxmVertexAttribute *attrs, unsigned attrCount, const SceGxmVertexStream *streams, unsigned streamCount, SceGxmVertexProgram **vp) {
    int rc = __real_sceGxmShaderPatcherCreateVertexProgram(p, id, attrs, attrCount, streams, streamCount, vp);
    if (rc == 0 && vp && *vp && g_nvps < MAX_VPS) {
        const ProgInfo *pi = find_prog(id);
        g_vps[g_nvps].vp = *vp;
        g_vps[g_nvps].ubuf_bytes = pi ? pi->ubuf_bytes : 64u;
        g_nvps++;
    }
    return rc;
}

int __wrap_sceGxmShaderPatcherReleaseVertexProgram(SceGxmShaderPatcher *p, SceGxmVertexProgram *vp) {
    for (unsigned i = 0; i < g_nvps; ++i) {
        if (g_vps[i].vp == vp) { g_vps[i] = g_vps[--g_nvps]; break; }
    }
    return __real_sceGxmShaderPatcherReleaseVertexProgram(p, vp);
}

int __wrap_sceGxmShaderPatcherCreateFragmentProgram(SceGxmShaderPatcher *p, SceGxmShaderPatcherId id,
    SceGxmOutputRegisterFormat outFmt, SceGxmMultisampleMode msaa, const SceGxmBlendInfo *blend,
    const SceGxmProgram *vp, SceGxmFragmentProgram **fp) {
    int rc = __real_sceGxmShaderPatcherCreateFragmentProgram(p, id, outFmt, msaa, blend, vp, fp);
    if (rc == 0 && fp && *fp && g_nfps < MAX_FPS) {
        FpInfo *fi = &g_fps[g_nfps++];
        memset(fi, 0, sizeof(*fi));
        fi->fp = *fp;
        fi->pi = find_prog(id);
        if (blend) { fi->has_blend = 1; fi->blend = *blend; }
    }
    return rc;
}

int __wrap_sceGxmShaderPatcherReleaseFragmentProgram(SceGxmShaderPatcher *p, SceGxmFragmentProgram *fp) {
    for (unsigned i = 0; i < g_nfps; ++i) {
        if (g_fps[i].fp == fp) { g_fps[i] = g_fps[--g_nfps]; break; }
    }
    return __real_sceGxmShaderPatcherReleaseFragmentProgram(p, fp);
}

int __wrap_sceGxmBeginScene(SceGxmContext *ctx, unsigned flags, const SceGxmRenderTarget *rt,
    const SceGxmValidRegion *valid, SceGxmSyncObject *vsync, SceGxmSyncObject *fsync,
    const SceGxmColorSurface *csurf, const SceGxmDepthStencilSurface *dsurf) {
    if (g_rec_armed && !g_rec_done) {
        g_rec_in_scene = 1;
        g_rec_flags = flags;
        g_rec_rt = rt;
        if (csurf) g_rec_csurf = *csurf;
        if (dsurf) { g_rec_dsurf = *dsurf; g_rec_has_dsurf = 1; }
        else g_rec_has_dsurf = 0;
        g_cur_vp = NULL; g_cur_fp = NULL;
        g_last_vub = NULL; g_last_fub = NULL;
        g_last_fu_off = 0; g_last_fu_len = 0;
        g_vub_dirty = 0; g_fub_dirty = 0;
    }
    return __real_sceGxmBeginScene(ctx, flags, rt, valid, vsync, fsync, csurf, dsurf);
}

int __wrap_sceGxmEndScene(SceGxmContext *ctx, const SceGxmNotification *vn, const SceGxmNotification *fn) {
    if (g_rec_in_scene) {
        g_rec_in_scene = 0;
        g_rec_done = 1;
    }
    return __real_sceGxmEndScene(ctx, vn, fn);
}

void __wrap_sceGxmSetViewport(SceGxmContext *ctx, float xOff, float xScale, float yOff, float yScale, float zOff, float zScale) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_VIEWPORT;
        c.d.vp.xOff = xOff; c.d.vp.xScale = xScale;
        c.d.vp.yOff = yOff; c.d.vp.yScale = yScale;
        c.d.vp.zOff = zOff; c.d.vp.zScale = zScale;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetViewport(ctx, xOff, xScale, yOff, yScale, zOff, zScale);
}

void __wrap_sceGxmSetCullMode(SceGxmContext *ctx, SceGxmCullMode mode) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_CULL; c.u32_a = (uint32_t)mode;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetCullMode(ctx, mode);
}

void __wrap_sceGxmSetRegionClip(SceGxmContext *ctx, SceGxmRegionClipMode mode, unsigned xMin, unsigned yMin, unsigned xMax, unsigned yMax) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_REGION_CLIP;
        c.u8_a = (uint8_t)mode;
        c.u32_a = xMin; c.u32_b = yMin; c.u32_c = xMax; c.u32_d = yMax;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetRegionClip(ctx, mode, xMin, yMin, xMax, yMax);
}

void __wrap_sceGxmSetTwoSidedEnable(SceGxmContext *ctx, SceGxmTwoSidedMode enable) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_TWO_SIDED; c.u32_a = (uint32_t)enable;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetTwoSidedEnable(ctx, enable);
}

void __wrap_sceGxmSetFrontDepthFunc(SceGxmContext *ctx, SceGxmDepthFunc df) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_DEPTH_FUNC; c.u32_a = (uint32_t)df;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetFrontDepthFunc(ctx, df);
}

void __wrap_sceGxmSetFrontDepthWriteEnable(SceGxmContext *ctx, SceGxmDepthWriteMode dw) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_DEPTH_WRITE; c.u32_a = (uint32_t)dw;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetFrontDepthWriteEnable(ctx, dw);
}

void __wrap_sceGxmSetFrontStencilFunc(SceGxmContext *ctx, SceGxmStencilFunc func,
    SceGxmStencilOp sfail, SceGxmStencilOp dfail, SceGxmStencilOp dpass, unsigned char cmpMask, unsigned char wrMask) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_STENCIL_FUNC;
        c.u8_a = cmpMask; c.u8_b = wrMask;
        c.u32_a = (uint32_t)func; c.u32_b = (uint32_t)sfail;
        c.u32_c = (uint32_t)dfail; c.u32_d = (uint32_t)dpass;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetFrontStencilFunc(ctx, func, sfail, dfail, dpass, cmpMask, wrMask);
}

void __wrap_sceGxmSetFrontStencilRef(SceGxmContext *ctx, unsigned sref) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_STENCIL_REF; c.u32_a = sref;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetFrontStencilRef(ctx, sref);
}

void __wrap_sceGxmSetVertexProgram(SceGxmContext *ctx, const SceGxmVertexProgram *vp) {
    if (g_rec_in_scene) {
        g_cur_vp = vp;
        g_last_vub = NULL;
        g_vub_dirty = 0;
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_SET_VP; c.d.ptr.ptr = vp;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetVertexProgram(ctx, vp);
}

void __wrap_sceGxmSetFragmentProgram(SceGxmContext *ctx, const SceGxmFragmentProgram *fp) {
    if (g_rec_in_scene) {
        g_cur_fp = fp;
        g_last_fub = NULL;
        g_last_fu_off = 0; g_last_fu_len = 0;
        g_fub_dirty = 0;
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_SET_FP; c.d.ptr.ptr = fp;
        rec_push_cmd(&c);
    }
    __real_sceGxmSetFragmentProgram(ctx, fp);
}

int __wrap_sceGxmSetVertexStream(SceGxmContext *ctx, unsigned idx, const void *data) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_SET_STREAM; c.u32_a = idx; c.d.ptr.ptr = data;
        rec_push_cmd(&c);
    }
    return __real_sceGxmSetVertexStream(ctx, idx, data);
}

int __wrap_sceGxmSetVertexUniformBuffer(SceGxmContext *ctx, unsigned idx, const void *data) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_SET_VUB; c.u32_a = idx; c.d.ptr.ptr = data;
        rec_push_cmd(&c);
    }
    return __real_sceGxmSetVertexUniformBuffer(ctx, idx, data);
}

int __wrap_sceGxmReserveVertexDefaultUniformBuffer(SceGxmContext *ctx, void **out) {
    int rc = __real_sceGxmReserveVertexDefaultUniformBuffer(ctx, out);
    if (g_rec_in_scene && rc == 0 && out) {
        g_last_vub = *out;
        g_vub_dirty = 1;
    }
    return rc;
}

int __wrap_sceGxmSetFragmentTexture(SceGxmContext *ctx, unsigned idx, const SceGxmTexture *tex) {
    if (g_rec_in_scene && tex) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_SET_FTEX; c.u32_a = idx; c.d.tex.tex = *tex;
        rec_push_cmd(&c);
    }
    return __real_sceGxmSetFragmentTexture(ctx, idx, tex);
}

int __wrap_sceGxmReserveFragmentDefaultUniformBuffer(SceGxmContext *ctx, void **out) {
    int rc = __real_sceGxmReserveFragmentDefaultUniformBuffer(ctx, out);
    if (g_rec_in_scene && rc == 0 && out) {
        g_last_fub = *out;
        g_fub_dirty = 1;
    }
    return rc;
}

int __wrap_sceGxmSetFragmentUniformBuffer(SceGxmContext *ctx, unsigned idx, const void *data) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_SET_FUB; c.u32_a = idx; c.d.ptr.ptr = data;
        rec_push_cmd(&c);
    }
    return __real_sceGxmSetFragmentUniformBuffer(ctx, idx, data);
}

int __wrap_sceGxmDraw(SceGxmContext *ctx, SceGxmPrimitiveType ptype, SceGxmIndexFormat itype, const void *idata, unsigned icount) {
    if (g_rec_in_scene) {
        RecCmd c; memset(&c, 0, sizeof(c));
        c.type = CMD_DRAW;
        c.d.draw.primType = (uint32_t)ptype;
        c.d.draw.indexType = (uint32_t)itype;
        c.d.draw.indexData = idata;
        c.d.draw.indexCount = icount;
        if (g_vub_dirty && g_last_vub) {
            const VpInfo *vi = find_vp(g_cur_vp);
            uint32_t len = vi ? vi->ubuf_bytes : 64u;
            c.d.draw.vu_off = rec_push_ublob(g_last_vub, len);
            c.d.draw.vu_len = len;
            g_vub_dirty = 0;
        }
        const FpInfo *fi = find_fp(g_cur_fp);
        uint32_t fp_idx = fi ? (uint32_t)(fi - g_fps) : 0xffffffffu;
        c.d.draw.fp_idx = fp_idx;
        if (g_fub_dirty && g_last_fub) {
            uint32_t len = (fi && fi->pi) ? fi->pi->ubuf_bytes : 0;
            if (len) {
                c.d.draw.fu_off = rec_push_ublob(g_last_fub, len);
                c.d.draw.fu_len = len;
                g_last_fu_off = c.d.draw.fu_off;
                g_last_fu_len = len;
            }
            g_fub_dirty = 0;
        } else if (g_last_fu_len) {
            c.d.draw.fu_off = g_last_fu_off;
            c.d.draw.fu_len = g_last_fu_len;
        }
        /* General GE rule classification for B4/B5 shader swapping. */
        GeKind kind = (fi && fi->pi) ? fi->pi->kind : GE_KIND_HELPER;
        if (fi && fi->pi) ((ProgInfo *)fi->pi)->rec_draws++;
        c.d.draw.kind = (uint8_t)kind;
        memcpy(c.d.draw.test_v, k_pass_test, sizeof(k_pass_test));
        const float *fuf = c.d.draw.fu_len ? (const float *)(g_rec_ublob + c.d.draw.fu_off) : NULL;
        if (fi && fi->pi && fuf) {
            const ProgInfo *pi = fi->pi;
            if (pi->slot_fog >= 0 && (uint32_t)(pi->slot_fog + 4) * 4u <= c.d.draw.fu_len) {
                memcpy(c.d.draw.fog_rgb, fuf + pi->slot_fog, 16);
                if (kind == GE_KIND_TEX_FOG || kind == GE_KIND_TEX_FOG_ATEST) {
                    /* quick_short_fog always has fog active; quick_read_f/quick_textured_f use fogColor.w < 0.5. */
                    c.d.draw.fog_active = (pi->slot_src_from >= 0 || pi->has_discard) ? (c.d.draw.fog_rgb[3] < 0.5f) : 1;
                } else if (kind == GE_KIND_READ_TEX || kind == GE_KIND_READ_PLAIN) {
                    c.d.draw.fog_active = (c.d.draw.fog_rgb[3] < 0.5f);
                }
            }
            if (pi->has_discard && pi->slot_test >= 0 && (uint32_t)(pi->slot_test + 4) * 4u <= c.d.draw.fu_len) {
                memcpy(c.d.draw.test_v, fuf + pi->slot_test, 16);
                if (c.d.draw.test_v[0] > 0.0f || c.d.draw.test_v[1] < 255.0f || c.d.draw.test_v[2] < 0.0f)
                    c.d.draw.atest_active = 1;
            }
            if ((kind == GE_KIND_READ_TEX || kind == GE_KIND_READ_PLAIN) &&
                pi->slot_src_from >= 0 && pi->slot_dst_from >= 0 && pi->slot_alpha_out >= 0 &&
                (uint32_t)(pi->slot_alpha_out + 4) * 4u <= c.d.draw.fu_len) {
                const float *sf = fuf + pi->slot_src_from;
                const float *df = fuf + pi->slot_dst_from;
                const float *ao = fuf + pi->slot_alpha_out;
                int const_blend = (sf[0] == 0 && sf[1] == 0 && sf[2] == 0 && df[0] == 0 && df[1] == 0 && df[2] == 0);
                int stencil_keep = (ao[0] > 0.5f);
                if (const_blend && stencil_keep) c.d.draw.is_p10_ff = 1;
                if (g_rec_counts.n_p10_s8d24 + g_rec_counts.n_fbread_other < 32u) {
                    const float *st = (pi->slot_stencil >= 0 && (uint32_t)(pi->slot_stencil + 4) * 4u <= c.d.draw.fu_len)
                        ? (fuf + pi->slot_stencil) : k_zero4;
                    probe_log("M05_READ_DRAW idx=%u kind=%d ic=%u p10=%d fog=%d st=(%.0f,%.0f,%.0f,%.0f) "
                              "sf=(%.2f,%.2f,%.2f) df=(%.2f,%.2f,%.2f) ao=(%.2f,%.2f,%.2f)\n",
                              g_rec_counts.draws, (int)kind, icount, (int)c.d.draw.is_p10_ff, (int)c.d.draw.fog_active,
                              st[0], st[1], st[2], st[3],
                              sf[0], sf[1], sf[2], df[0], df[1], df[2], ao[0], ao[1], ao[2]);
                }
            }
        }
        /* Also mark fog_active on quick_short_fog when its uniform was constant/absent. */
        if (kind == GE_KIND_TEX_FOG && !c.d.draw.fog_active) c.d.draw.fog_active = 1;

        g_rec_counts.draws++;
        if (kind == GE_KIND_HELPER) g_rec_counts.n_helper++;
        else if (kind == GE_KIND_PIXEL_FALLBACK) g_rec_counts.n_fallback++;
        else if (kind == GE_KIND_PLAIN) g_rec_counts.n_plain++;
        else if (c.d.draw.is_p10_ff) g_rec_counts.n_p10_s8d24++;
        else if (kind == GE_KIND_READ_TEX || kind == GE_KIND_READ_PLAIN) g_rec_counts.n_fbread_other++;
        else if (c.d.draw.fog_active && c.d.draw.atest_active) g_rec_counts.n_fog_atest++;
        else if (c.d.draw.atest_active) g_rec_counts.n_atest++;
        else if (c.d.draw.fog_active) g_rec_counts.n_fog++;
        else g_rec_counts.n_tex++;

        rec_push_cmd(&c);
    }
    return __real_sceGxmDraw(ctx, ptype, itype, idata, icount);
}

/* ---- Swapper init / shutdown ---- */
int probe_swap_init(SceGxmShaderPatcher *patch) {
    if (g_swap_ready) return 0;
    g_swap_patch = patch;
    static const unsigned char *const bins[SWAP_NUM_SHADERS] = {
        kz_flat_col_f_gxp,
        kz_simple_tex_f_gxp,
        kz_simple_tex_fog_f_gxp,
        kz_simple_tex_atest_f_gxp,
        kz_simple_tex_fog_atest_f_gxp,
        kz_simple_fbread_f_gxp,
    };
    for (unsigned i = 0; i < SWAP_NUM_SHADERS; ++i) {
        const SceGxmProgram *hdr = (const SceGxmProgram *)bins[i];
        int rc = __real_sceGxmShaderPatcherRegisterProgram(patch, hdr, &g_swap_ids[i]);
        if (rc < 0) {
            probe_log("SWAP_INIT_FAIL i=%u rc=%08x\n", i, (unsigned)rc);
            return rc;
        }
        g_swap_fog_slot[i] = param_float_slot(hdr, "fogColor");
        g_swap_test_slot[i] = param_float_slot(hdr, "test");
        g_swap_ubuf[i] = (sceGxmProgramGetDefaultUniformBufferSize(hdr) + 15u) & ~15u;
    }

    const SceGxmProgram *cv = (const SceGxmProgram *)nr_color_v_gxp;
    const SceGxmProgram *cf = (const SceGxmProgram *)nr_color_f_gxp;
    int rc = __real_sceGxmShaderPatcherRegisterProgram(patch, cv, &g_clr_vid);
    if (rc < 0) { probe_log("SWAP_CLR_V_FAIL rc=%08x\n", (unsigned)rc); return rc; }
    rc = __real_sceGxmShaderPatcherRegisterProgram(patch, cf, &g_clr_fid);
    if (rc < 0) { probe_log("SWAP_CLR_F_FAIL rc=%08x\n", (unsigned)rc); return rc; }
    {
        SceGxmVertexAttribute attrs[2] = {
            { 0, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(cv, "aPosition")) },
            { 0, 12, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(cv, "aColor")) },
        };
        SceGxmVertexStream st = { .stride = sizeof(SwapClearVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
        rc = __real_sceGxmShaderPatcherCreateVertexProgram(patch, g_clr_vid, attrs, 2, &st, 1, &g_clr_vp);
        if (rc < 0) { probe_log("SWAP_CLR_VP_FAIL rc=%08x\n", (unsigned)rc); return rc; }
    }
    rc = __real_sceGxmShaderPatcherCreateFragmentProgram(patch, g_clr_fid,
        SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, cv, &g_clr_fp);
    if (rc < 0) { probe_log("SWAP_CLR_FP_FAIL rc=%08x\n", (unsigned)rc); return rc; }
    g_clr_wvp = sceGxmProgramFindParameterByName(cv, "wvp");
    rc = probe_alloc_block("swap-clr", 4096u, PROBE_MEM_MAIN_RW, &g_clr_geom, NULL);
    if (rc < 0) { probe_log("SWAP_CLR_MEM_FAIL rc=%08x\n", (unsigned)rc); return rc; }
    {
        SwapClearVert *v = (SwapClearVert *)g_clr_geom.ptr;
        v[0] = (SwapClearVert){   0.0f,   0.0f, 0.5f, 0x00000000u };
        v[1] = (SwapClearVert){ 960.0f,   0.0f, 0.5f, 0x00000000u };
        v[2] = (SwapClearVert){ 960.0f, 544.0f, 0.5f, 0x00000000u };
        v[3] = (SwapClearVert){   0.0f, 544.0f, 0.5f, 0x00000000u };
        uint16_t *idx = (uint16_t *)((uint8_t *)g_clr_geom.ptr + 256u);
        static const uint16_t q[6] = { 0, 1, 2, 0, 2, 3 };
        memcpy(idx, q, sizeof(q));
    }

    g_nswap_cache = 0;
    g_swap_ready = 1;
    return 0;
}

void probe_swap_shutdown(void) {
    probe_swap_rec_free();
    if (!g_swap_ready || !g_swap_patch) return;
    if (g_clr_fp) { __real_sceGxmShaderPatcherReleaseFragmentProgram(g_swap_patch, g_clr_fp); g_clr_fp = NULL; }
    if (g_clr_vp) { __real_sceGxmShaderPatcherReleaseVertexProgram(g_swap_patch, g_clr_vp); g_clr_vp = NULL; }
    if (g_clr_fid) { sceGxmShaderPatcherUnregisterProgram(g_swap_patch, g_clr_fid); g_clr_fid = 0; }
    if (g_clr_vid) { sceGxmShaderPatcherUnregisterProgram(g_swap_patch, g_clr_vid); g_clr_vid = 0; }
    probe_free_block(&g_clr_geom);
    for (unsigned i = 0; i < g_nswap_cache; ++i) {
        if (g_swap_cache[i].fp)
            __real_sceGxmShaderPatcherReleaseFragmentProgram(g_swap_patch, g_swap_cache[i].fp);
    }
    g_nswap_cache = 0;
    for (unsigned i = 0; i < SWAP_NUM_SHADERS; ++i) {
        if (g_swap_ids[i]) {
            sceGxmShaderPatcherUnregisterProgram(g_swap_patch, g_swap_ids[i]);
            g_swap_ids[i] = 0;
        }
    }
    g_swap_ready = 0;
}

static SceGxmFragmentProgram *get_swap_fp(int shader_slot, const SceGxmBlendInfo *blend) {
    int has_blend = (blend != NULL);
    for (unsigned i = 0; i < g_nswap_cache; ++i) {
        SwapCacheEnt *e = &g_swap_cache[i];
        if (e->shader_slot == shader_slot && e->has_blend == has_blend &&
            (!has_blend || memcmp(&e->blend, blend, sizeof(*blend)) == 0))
            return e->fp;
    }
    if (g_nswap_cache >= MAX_SWAP_CACHE) {
        probe_log("SWAP_CACHE_FULL\n");
        return NULL;
    }
    SceGxmFragmentProgram *fp = NULL;
    int rc = __real_sceGxmShaderPatcherCreateFragmentProgram(
        g_swap_patch, g_swap_ids[shader_slot],
        SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE,
        blend, (const SceGxmProgram *)gxm_pixel_v_gxp, &fp);
    if (rc < 0) {
        probe_log("SWAP_FP_FAIL slot=%d rc=%08x\n", shader_slot, (unsigned)rc);
        return NULL;
    }
    SwapCacheEnt *e = &g_swap_cache[g_nswap_cache++];
    e->shader_slot = shader_slot;
    e->has_blend = has_blend;
    if (has_blend) e->blend = *blend;
    e->fp = fp;
    return fp;
}

void probe_swap_rec_begin(void) {
    probe_swap_rec_free();
    memset(&g_rec_counts, 0, sizeof(g_rec_counts));
    for (unsigned i = 0; i < g_nprogs; ++i) g_progs[i].rec_draws = 0;
    g_rec_done = 0;
    g_rec_in_scene = 0;
    g_rec_err = 0;
    g_rec_armed = 1;
}

int probe_swap_rec_end(SwapCounts *counts_out) {
    g_rec_armed = 0;
    g_rec_in_scene = 0;
    for (unsigned i = 0; i < g_nprogs; ++i) {
        const ProgInfo *pi = &g_progs[i];
        if (!pi->rec_draws) continue;
        probe_log("SWAP_PROG kind=%d draws=%u tex=%d fog=%d disc=%d rd=%d fb=%d ubuf=%u "
                  "slots=(fog:%d test:%d st:%d sf:%d df:%d ao:%d)\n",
                  (int)pi->kind, pi->rec_draws, pi->has_tex, pi->has_fog_param,
                  pi->has_discard, pi->is_read, pi->is_fallback, pi->ubuf_bytes,
                  pi->slot_fog, pi->slot_test, pi->slot_stencil,
                  pi->slot_src_from, pi->slot_dst_from, pi->slot_alpha_out);
    }
    if (counts_out) *counts_out = g_rec_counts;
    if (g_rec_err) {
        probe_log("SWAP_REC_ERR rc=%d\n", g_rec_err);
        return g_rec_err;
    }
    if (!g_rec_done || !g_rec_ncmds) {
        probe_log("SWAP_REC_EMPTY done=%d ncmds=%u\n", g_rec_done, g_rec_ncmds);
        return -94;
    }
    return 0;
}

void probe_swap_rec_free(void) {
    probe_free_block(&g_s8d24_blk);
    memset(&g_s8d24_dsurf, 0, sizeof(g_s8d24_dsurf));
    g_has_s8d24 = 0;
    free(g_rec_cmds); g_rec_cmds = NULL;
    g_rec_ncmds = g_rec_cap = 0;
    free(g_rec_ublob); g_rec_ublob = NULL;
    g_rec_ulen = g_rec_ucap = 0;
    g_rec_done = 0;
    g_rec_armed = 0;
    g_rec_in_scene = 0;
}

int probe_swap_setup_s8d24(uint32_t height) {
    probe_free_block(&g_s8d24_blk);
    memset(&g_s8d24_dsurf, 0, sizeof(g_s8d24_dsurf));
    g_has_s8d24 = 0;
    if (!g_rec_has_dsurf) {
        probe_log("M05_S8D24 skipped reason=no_recorded_dsurf\n");
        return 0;
    }
    uint32_t stride = sceGxmDepthStencilSurfaceGetStrideInSamples(&g_rec_dsurf);
    uint32_t th = (height + 31u) & ~31u;
    if (!stride || !th) {
        probe_log("M05_S8D24_ERR bad_dims stride=%u th=%u\n", stride, th);
        return -41;
    }
    uint32_t bytes = (stride * th * 4u + 65535u) & ~65535u;
    int rc = probe_alloc_block("swap-s8d24", bytes, PROBE_MEM_MAIN_RW, &g_s8d24_blk, NULL);
    if (rc < 0) {
        probe_log("M05_S8D24_ERR alloc bytes=%u rc=%08x\n", bytes, (unsigned)rc);
        return rc;
    }
    memset(g_s8d24_blk.ptr, 0, bytes);
    rc = sceGxmDepthStencilSurfaceInit(&g_s8d24_dsurf, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
        SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, stride, g_s8d24_blk.ptr, NULL);
    if (rc < 0) {
        probe_log("M05_S8D24_ERR init rc=%08x\n", (unsigned)rc);
        probe_free_block(&g_s8d24_blk);
        return rc;
    }
    float bg_depth = sceGxmDepthStencilSurfaceGetBackgroundDepth(&g_rec_dsurf);
    SceGxmDepthStencilForceLoadMode fload = sceGxmDepthStencilSurfaceGetForceLoadMode(&g_rec_dsurf);
    SceGxmDepthStencilForceStoreMode fstore = sceGxmDepthStencilSurfaceGetForceStoreMode(&g_rec_dsurf);
    SceGxmDepthStencilFormat orig_fmt = sceGxmDepthStencilSurfaceGetFormat(&g_rec_dsurf);
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&g_s8d24_dsurf, bg_depth);
    sceGxmDepthStencilSurfaceSetBackgroundStencil(&g_s8d24_dsurf, 0u);
    sceGxmDepthStencilSurfaceSetForceLoadMode(&g_s8d24_dsurf, fload);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&g_s8d24_dsurf, fstore);
    g_has_s8d24 = 1;
    probe_log("M05_S8D24 stride=%u th=%u bytes=%u orig_fmt=%08x fload=%d fstore=%d rc=0\n",
              stride, th, bytes, (unsigned)orig_fmt, (int)fload, (int)fstore);
    return 0;
}

const char *probe_swap_mode_name(SwapMode mode) {
    switch (mode) {
    case SWAP_B1_BASE:      return "B1_base";
    case SWAP_B2_NO_FRAG:   return "B2_no_frag";
    case SWAP_B3_FLAT:      return "B3_flat";
    case SWAP_B4_LOWER:     return "B4_lower_bound";
    case SWAP_B5_REALISTIC: return "B5_realistic";
    default:                return "unknown";
    }
}

static const SceGxmBlendInfo k_blend_off = {
    .colorMask = SCE_GXM_COLOR_MASK_ALL,
    .colorFunc = SCE_GXM_BLEND_FUNC_NONE,
    .alphaFunc = SCE_GXM_BLEND_FUNC_NONE,
};
static const SceGxmBlendInfo k_blend_alpha = {
    .colorMask = SCE_GXM_COLOR_MASK_ALL,
    .colorFunc = SCE_GXM_BLEND_FUNC_ADD,
    .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
    .colorSrc  = SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
    .colorDst  = SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
    .alphaSrc  = SCE_GXM_BLEND_FACTOR_ONE,
    .alphaDst  = SCE_GXM_BLEND_FACTOR_ZERO,
};
static const SceGxmBlendInfo k_blend_p10 = {
    .colorMask = SCE_GXM_COLOR_MASK_ALL,
    .colorFunc = SCE_GXM_BLEND_FUNC_ADD,
    .alphaFunc = SCE_GXM_BLEND_FUNC_ADD,
    .colorSrc  = SCE_GXM_BLEND_FACTOR_ONE,
    .colorDst  = SCE_GXM_BLEND_FACTOR_SRC_ALPHA,
    .alphaSrc  = SCE_GXM_BLEND_FACTOR_ONE,
    .alphaDst  = SCE_GXM_BLEND_FACTOR_ZERO,
};

static int emit_recorded_scene(SceGxmContext *ctx, SwapMode mode,
                               const SceGxmNotification *vn, const SceGxmNotification *fn,
                               unsigned p10_ref, int skip_p10, uint64_t *t_end_out) {
    const SceGxmDepthStencilSurface *dsurf = NULL;
    if (g_rec_has_dsurf) {
        if ((mode == SWAP_B4_LOWER || mode == SWAP_B5_REALISTIC) && g_has_s8d24)
            dsurf = &g_s8d24_dsurf;
        else
            dsurf = &g_rec_dsurf;
    }
    int rc = __real_sceGxmBeginScene(ctx, g_rec_flags, g_rec_rt, NULL, NULL, NULL,
                                     &g_rec_csurf, dsurf);
    if (rc < 0) return rc;

    if (mode == SWAP_B2_NO_FRAG)
        sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_DISABLED);
    else
        sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);

    /* Track last original FP from CMD_SET_FP so CMD_DRAW can resolve it cleanly. */
    const SceGxmFragmentProgram *orig_fp = NULL;
    const SceGxmFragmentProgram *bound_fp = NULL;
    int first_helper_done = 0;
    int stencil_forced = 0;
    g_last_st_func = SCE_GXM_STENCIL_FUNC_ALWAYS;
    g_last_st_sfail = g_last_st_dfail = g_last_st_dpass = SCE_GXM_STENCIL_OP_KEEP;
    g_last_st_cmask = 0xff; g_last_st_wmask = 0; g_last_st_ref = 0;

    for (unsigned i = 0; i < g_rec_ncmds; ++i) {
        const RecCmd *c = &g_rec_cmds[i];
        switch (c->type) {
        case CMD_VIEWPORT:
            __real_sceGxmSetViewport(ctx, c->d.vp.xOff, c->d.vp.xScale, c->d.vp.yOff, c->d.vp.yScale, c->d.vp.zOff, c->d.vp.zScale);
            break;
        case CMD_CULL:
            __real_sceGxmSetCullMode(ctx, (SceGxmCullMode)c->u32_a);
            break;
        case CMD_REGION_CLIP:
            __real_sceGxmSetRegionClip(ctx, (SceGxmRegionClipMode)c->u8_a, c->u32_a, c->u32_b, c->u32_c, c->u32_d);
            break;
        case CMD_TWO_SIDED:
            __real_sceGxmSetTwoSidedEnable(ctx, (SceGxmTwoSidedMode)c->u32_a);
            break;
        case CMD_DEPTH_FUNC:
            __real_sceGxmSetFrontDepthFunc(ctx, (SceGxmDepthFunc)c->u32_a);
            break;
        case CMD_DEPTH_WRITE:
            __real_sceGxmSetFrontDepthWriteEnable(ctx, (SceGxmDepthWriteMode)c->u32_a);
            break;
        case CMD_STENCIL_FUNC:
            g_last_st_func = (int)c->u32_a; g_last_st_sfail = (int)c->u32_b;
            g_last_st_dfail = (int)c->u32_c; g_last_st_dpass = (int)c->u32_d;
            g_last_st_cmask = c->u8_a; g_last_st_wmask = c->u8_b;
            __real_sceGxmSetFrontStencilFunc(ctx, (SceGxmStencilFunc)c->u32_a,
                (SceGxmStencilOp)c->u32_b, (SceGxmStencilOp)c->u32_c, (SceGxmStencilOp)c->u32_d, c->u8_a, c->u8_b);
            break;
        case CMD_STENCIL_REF:
            g_last_st_ref = c->u32_a;
            __real_sceGxmSetFrontStencilRef(ctx, c->u32_a);
            break;
        case CMD_SET_VP:
            __real_sceGxmSetVertexProgram(ctx, (const SceGxmVertexProgram *)c->d.ptr.ptr);
            break;
        case CMD_SET_FP:
            orig_fp = (const SceGxmFragmentProgram *)c->d.ptr.ptr;
            if (mode == SWAP_B1_BASE) {
                __real_sceGxmSetFragmentProgram(ctx, orig_fp);
                bound_fp = orig_fp;
            }
            break;
        case CMD_SET_STREAM:
            __real_sceGxmSetVertexStream(ctx, c->u32_a, c->d.ptr.ptr);
            break;
        case CMD_SET_VUB:
            __real_sceGxmSetVertexUniformBuffer(ctx, c->u32_a, c->d.ptr.ptr);
            break;
        case CMD_SET_FTEX:
            __real_sceGxmSetFragmentTexture(ctx, c->u32_a, &c->d.tex.tex);
            break;
        case CMD_SET_FUB:
            if (mode == SWAP_B1_BASE)
                __real_sceGxmSetFragmentUniformBuffer(ctx, c->u32_a, c->d.ptr.ptr);
            break;
        case CMD_DRAW: {
            if (c->d.draw.vu_len) {
                void *vub = NULL;
                if (__real_sceGxmReserveVertexDefaultUniformBuffer(ctx, &vub) == 0 && vub)
                    memcpy(vub, g_rec_ublob + c->d.draw.vu_off, c->d.draw.vu_len);
            }
            if (mode == SWAP_B1_BASE) {
                if (c->d.draw.fu_len) {
                    void *fub = NULL;
                    if (__real_sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fub) == 0 && fub)
                        memcpy(fub, g_rec_ublob + c->d.draw.fu_off, c->d.draw.fu_len);
                }
            } else if (mode == SWAP_B2_NO_FRAG) {
                SceGxmFragmentProgram *fp = get_swap_fp(SWAP_FLAT, NULL);
                if (fp && bound_fp != fp) { __real_sceGxmSetFragmentProgram(ctx, fp); bound_fp = fp; }
            } else {
                const FpInfo *fi = (c->d.draw.fp_idx < g_nfps) ? &g_fps[c->d.draw.fp_idx] : NULL;
                GeKind kind = (GeKind)c->d.draw.kind;
                int slot = SWAP_FLAT;
                const SceGxmBlendInfo *blend = (fi && fi->has_blend) ? &fi->blend : NULL;
                int use_p10_stencil = 0;

                if (kind == GE_KIND_HELPER || (kind == GE_KIND_PIXEL_FALLBACK && mode == SWAP_B5_REALISTIC)) {
                    /* Keep initial depth-clear helper untouched (and in B4/B5 write stencil 0x10
                     * so P10 hardware stencil test genuinely passes and shades every pixel). */
                    if (orig_fp && bound_fp != orig_fp) { __real_sceGxmSetFragmentProgram(ctx, orig_fp); bound_fp = orig_fp; }
                    if (c->d.draw.fu_len) {
                        void *fub = NULL;
                        if (__real_sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fub) == 0 && fub)
                            memcpy(fub, g_rec_ublob + c->d.draw.fu_off, c->d.draw.fu_len);
                    }
                    if (kind == GE_KIND_HELPER && !first_helper_done && g_has_s8d24 && (mode == SWAP_B4_LOWER || mode == SWAP_B5_REALISTIC)) {
                        __real_sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS,
                            SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_REPLACE, 0xff, 0xff);
                        __real_sceGxmSetFrontStencilRef(ctx, 0x10u);
                        stencil_forced = 1;
                    }
                    if (kind == GE_KIND_HELPER) first_helper_done = 1;
                    __real_sceGxmDraw(ctx, (SceGxmPrimitiveType)c->d.draw.primType,
                        (SceGxmIndexFormat)c->d.draw.indexType, c->d.draw.indexData, c->d.draw.indexCount);
                    if (stencil_forced) {
                        __real_sceGxmSetFrontStencilFunc(ctx, (SceGxmStencilFunc)g_last_st_func,
                            (SceGxmStencilOp)g_last_st_sfail, (SceGxmStencilOp)g_last_st_dfail,
                            (SceGxmStencilOp)g_last_st_dpass, g_last_st_cmask, g_last_st_wmask);
                        __real_sceGxmSetFrontStencilRef(ctx, g_last_st_ref);
                        stencil_forced = 0;
                    }
                    break;
                }

                if (skip_p10 && c->d.draw.is_p10_ff) break;

                if (mode == SWAP_B3_FLAT) {
                    slot = SWAP_FLAT;
                    if (kind == GE_KIND_READ_TEX || kind == GE_KIND_READ_PLAIN) blend = &k_blend_alpha;
                } else if (mode == SWAP_B4_LOWER) {
                    slot = (kind == GE_KIND_PLAIN || kind == GE_KIND_READ_PLAIN) ? SWAP_FLAT : SWAP_TEX;
                    if (c->d.draw.is_p10_ff) {
                        blend = &k_blend_p10;
                        use_p10_stencil = g_has_s8d24;
                    } else if (kind == GE_KIND_READ_TEX || kind == GE_KIND_READ_PLAIN) {
                        blend = &k_blend_alpha;
                    }
                } else { /* SWAP_B5_REALISTIC */
                    if (kind == GE_KIND_PLAIN) {
                        slot = SWAP_FLAT;
                    } else if (c->d.draw.is_p10_ff) {
                        slot = c->d.draw.fog_active ? SWAP_TEX_FOG : SWAP_TEX;
                        blend = &k_blend_p10;
                        use_p10_stencil = g_has_s8d24;
                    } else if (kind == GE_KIND_READ_TEX || kind == GE_KIND_READ_PLAIN) {
                        slot = SWAP_FBREAD;
                        blend = &k_blend_off;
                    } else if (c->d.draw.fog_active && c->d.draw.atest_active) {
                        slot = SWAP_TEX_FOG_ATEST;
                    } else if (c->d.draw.atest_active) {
                        slot = SWAP_TEX_ATEST;
                    } else if (c->d.draw.fog_active) {
                        slot = SWAP_TEX_FOG;
                    } else {
                        slot = SWAP_TEX;
                    }
                }

                SceGxmFragmentProgram *fp = get_swap_fp(slot, blend);
                if (!fp) { __real_sceGxmEndScene(ctx, NULL, NULL); return -95; }
                if (bound_fp != fp) { __real_sceGxmSetFragmentProgram(ctx, fp); bound_fp = fp; }

                if (g_swap_ubuf[slot] > 0) {
                    void *fub = NULL;
                    if (__real_sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fub) == 0 && fub) {
                        memset(fub, 0, g_swap_ubuf[slot]);
                        float *ff = (float *)fub;
                        if (g_swap_fog_slot[slot] >= 0)
                            memcpy(ff + g_swap_fog_slot[slot], c->d.draw.fog_active ? c->d.draw.fog_rgb : k_zero4, 16);
                        if (g_swap_test_slot[slot] >= 0)
                            memcpy(ff + g_swap_test_slot[slot], c->d.draw.atest_active ? c->d.draw.test_v : k_pass_test, 16);
                    }
                }

                if (use_p10_stencil) {
                    __real_sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_EQUAL,
                        SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xffu, 0x00u);
                    __real_sceGxmSetFrontStencilRef(ctx, p10_ref);
                    stencil_forced = 1;
                }
            }

            __real_sceGxmDraw(ctx, (SceGxmPrimitiveType)c->d.draw.primType,
                (SceGxmIndexFormat)c->d.draw.indexType, c->d.draw.indexData, c->d.draw.indexCount);

            if (stencil_forced) {
                __real_sceGxmSetFrontStencilFunc(ctx, (SceGxmStencilFunc)g_last_st_func,
                    (SceGxmStencilOp)g_last_st_sfail, (SceGxmStencilOp)g_last_st_dfail,
                    (SceGxmStencilOp)g_last_st_dpass, g_last_st_cmask, g_last_st_wmask);
                __real_sceGxmSetFrontStencilRef(ctx, g_last_st_ref);
                stencil_forced = 0;
            }
            break;
        }
        default:
            break;
        }
    }

    if (mode == SWAP_B2_NO_FRAG)
        sceGxmSetFrontFragmentProgramEnable(ctx, SCE_GXM_FRAGMENT_PROGRAM_ENABLED);

    if (t_end_out) *t_end_out = sceKernelGetProcessTimeWide();
    return __real_sceGxmEndScene(ctx, vn, fn);
}

static int clear_recorded_target(SceGxmContext *ctx) {
    if (!g_clr_vp || !g_clr_fp || !g_clr_geom.ptr) return -1;
    int rc = __real_sceGxmBeginScene(ctx, 0, g_rec_rt, NULL, NULL, NULL, &g_rec_csurf, NULL);
    if (rc < 0) return rc;
    __real_sceGxmSetViewport(ctx, 480.0f, 480.0f, 272.0f, -272.0f, 0.0f, 1.0f);
    __real_sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 959u, 543u);
    __real_sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    __real_sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    __real_sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    __real_sceGxmSetFrontStencilFunc(ctx, SCE_GXM_STENCIL_FUNC_ALWAYS,
        SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xffu, 0x00u);
    __real_sceGxmSetVertexProgram(ctx, g_clr_vp);
    __real_sceGxmSetFragmentProgram(ctx, g_clr_fp);
    void *vu = NULL;
    if (__real_sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu) == 0 && vu) {
        float ortho[16];
        probe_make_ortho(ortho, 960.0f, 544.0f);
        sceGxmSetUniformDataF(vu, g_clr_wvp, 0, 16, ortho);
    }
    __real_sceGxmSetVertexStream(ctx, 0, g_clr_geom.ptr);
    const uint16_t *idx = (const uint16_t *)((const uint8_t *)g_clr_geom.ptr + 256u);
    __real_sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 6);
    return __real_sceGxmEndScene(ctx, NULL, NULL);
}

int probe_swap_render_once(SceGxmContext *ctx, SwapMode mode, unsigned p10_ref, int skip_p10) {
    if (!g_rec_done) return -1;
    sceGxmFinish(ctx);
    int rc = clear_recorded_target(ctx);
    if (rc < 0) return rc;
    sceGxmFinish(ctx);
    rc = emit_recorded_scene(ctx, mode, NULL, NULL, p10_ref, skip_p10, NULL);
    if (rc < 0) return rc;
    sceGxmFinish(ctx);
    return 0;
}

int probe_swap_replay_single(const char *tag, SceGxmContext *ctx, SwapMode mode,
                             unsigned reps, uint32_t *col_buf, uint32_t width, uint32_t height,
                             uint32_t stride, uint32_t *crc_out, uint32_t *px_med_out) {
    if (!g_rec_done || reps == 0 || reps > 64) return -1;
    volatile uint32_t *nv = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_V;
    volatile uint32_t *nf = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_F;
    uint32_t seq_v = *nv, seq_f = *nf;
    uint32_t cpu_times[64], v_times[64], f_times[64], tot_f_times[64];

    for (unsigned r = 0; r <= reps; ++r) {
        uint32_t tv = ++seq_v, tf = ++seq_f;
        SceGxmNotification nvn = { .address = nv, .value = tv };
        SceGxmNotification nfn = { .address = nf, .value = tf };
        uint64_t t0 = sceKernelGetProcessTimeWide();
        uint64_t t_end = t0;
        int rc = emit_recorded_scene(ctx, mode, &nvn, &nfn, 0x10u, 0, &t_end);
        if (rc < 0) return rc;
        if (probe_wait_notify(nv, tv, 10000000u) < 0) { probe_log("SWAP_TIMEOUT_V tag=%s\n", tag); return -60; }
        uint64_t t_v = sceKernelGetProcessTimeWide();
        if (probe_wait_notify(nf, tf, 10000000u) < 0) { probe_log("SWAP_TIMEOUT_F tag=%s\n", tag); return -61; }
        uint64_t t_f = sceKernelGetProcessTimeWide();
        if (r > 0) {
            cpu_times[r - 1u]   = (uint32_t)(t_end - t0);
            v_times[r - 1u]     = (uint32_t)(t_v - t_end);
            f_times[r - 1u]     = (uint32_t)(t_f - t_end);
            tot_f_times[r - 1u] = (uint32_t)(t_f - t0);
        }
    }

    uint32_t crc = 0;
    if (col_buf && width && height && height <= 544u && stride >= width) {
        int crc_rc = probe_swap_render_once(ctx, mode, 0x10u, 0);
        if (crc_rc < 0) return crc_rc;
        uint32_t row_crcs[544];
        for (uint32_t y = 0; y < height; ++y)
            row_crcs[y] = probe_crc32((const uint8_t *)(col_buf + y * stride), width * 4u);
        crc = probe_crc32((const uint8_t *)row_crcs, height * 4u);
    }
    if (crc_out) *crc_out = crc;

    uint32_t c_min = 0, c_med = 0, c_max = 0;
    uint32_t v_min = 0, v_med = 0, v_max = 0;
    uint32_t f_min = 0, f_med = 0, f_max = 0;
    uint32_t tf_min = 0, tf_med = 0, tf_max = 0;
    probe_stats_minmax_u32(cpu_times, reps, &c_min, &c_med, &c_max);
    probe_stats_minmax_u32(v_times, reps, &v_min, &v_med, &v_max);
    probe_stats_minmax_u32(f_times, reps, &f_min, &f_med, &f_max);
    probe_stats_minmax_u32(tot_f_times, reps, &tf_min, &tf_med, &tf_max);
    if (px_med_out) *px_med_out = f_med;

    probe_log("M05_SINGLE tag=%s mode=%s reps=%u "
              "cpu_min_us=%u cpu_med_us=%u cpu_max_us=%u "
              "vx_min_us=%u vx_med_us=%u vx_max_us=%u "
              "px_min_us=%u px_med_us=%u px_max_us=%u "
              "tot_px_min_us=%u tot_px_med_us=%u tot_px_max_us=%u "
              "crc=%08x cpu=%d gpu=%d bus=%d xbar=%d\n",
              tag, probe_swap_mode_name(mode), reps,
              c_min, c_med, c_max, v_min, v_med, v_max, f_min, f_med, f_max,
              tf_min, tf_med, tf_max, (unsigned)crc,
              scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency(),
              scePowerGetBusClockFrequency(), scePowerGetGpuXbarClockFrequency());
    return 0;
}

int probe_swap_replay_b2b(const char *tag, SceGxmContext *ctx, SwapMode mode,
                          unsigned count, unsigned ahead) {
    if (!g_rec_done || !count) return -1;
    if (ahead < 1) ahead = 1;
    if (ahead > 8) ahead = 8;
    volatile uint32_t *nf = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P2_F;
    uint32_t seq = *nf;

    /* Warmup 2 scenes and drain idle. */
    for (unsigned w = 0; w < 2; ++w) {
        uint32_t tf = ++seq;
        SceGxmNotification nfn = { .address = nf, .value = tf };
        int rc = emit_recorded_scene(ctx, mode, NULL, &nfn, 0x10u, 0, NULL);
        if (rc < 0) return rc;
    }
    if (probe_wait_notify(nf, seq, 10000000u) < 0) return -61;
    sceGxmFinish(ctx);

    uint64_t t0 = sceKernelGetProcessTimeWide();
    uint64_t cpu_sum_us = 0, wait_sum_us = 0;
    uint32_t base_seq = seq;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t tf = ++seq;
        SceGxmNotification nfn = { .address = nf, .value = tf };
        uint64_t c0 = sceKernelGetProcessTimeWide();
        int rc = emit_recorded_scene(ctx, mode, NULL, &nfn, 0x10u, 0, NULL);
        cpu_sum_us += sceKernelGetProcessTimeWide() - c0;
        if (rc < 0) return rc;
        if (i + 1u >= ahead) {
            uint32_t wait_target = base_seq + (i + 1u - ahead) + 1u;
            uint64_t w0 = sceKernelGetProcessTimeWide();
            int wrc = probe_wait_notify(nf, wait_target, 15000000u);
            wait_sum_us += sceKernelGetProcessTimeWide() - w0;
            if (wrc < 0) {
                probe_log("SWAP_B2B_TIMEOUT tag=%s i=%u\n", tag, i);
                return -62;
            }
        }
    }
    uint64_t w0 = sceKernelGetProcessTimeWide();
    int wrc = probe_wait_notify(nf, seq, 15000000u);
    wait_sum_us += sceKernelGetProcessTimeWide() - w0;
    if (wrc < 0) return -63;
    uint64_t total_us = sceKernelGetProcessTimeWide() - t0;
    uint32_t per_pic_us = (uint32_t)(total_us / count);
    uint32_t cpu_per_pic_us = (uint32_t)(cpu_sum_us / count);
    uint32_t wait_per_pic_us = (uint32_t)(wait_sum_us / count);
    const char *limit = (cpu_per_pic_us * 10u >= per_pic_us * 9u) ? "CPU" : "GPU";
    probe_log("M05_B2B tag=%s mode=%s count=%u ahead=%u total_us=%u per_pic_us=%u "
              "cpu_per_pic_us=%u wait_per_pic_us=%u limit=%s "
              "cpu=%d gpu=%d bus=%d xbar=%d\n",
              tag, probe_swap_mode_name(mode), count, ahead,
              (unsigned)total_us, per_pic_us, cpu_per_pic_us, wait_per_pic_us, limit,
              scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency(),
              scePowerGetBusClockFrequency(), scePowerGetGpuXbarClockFrequency());
    return 0;
}
