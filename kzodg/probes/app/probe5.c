/* SPDX-License-Identifier: GPL-3.0-or-later */
/* M0 Probe 5:
 *   0B: P4 nibble order on a 16x16 checkerboard (low nibble vs high nibble first)
 *   0C: sceGxmTransferCopy on 1.5 MiB (+ aliased U5U6U5 format + 8888->565 convert)
 *       compared against sceDmacMemcpy and CPU memcpy
 *   0E: 64 instanced sprites via SCE_GXM_INDEX_SOURCE_INSTANCE_16BIT, indexWrap=6 */
#include "probe_common.h"
#include "probe_shaders.h"
#include <psp2/kernel/dmac.h>
#include <psp2/kernel/processmgr.h>
#include <string.h>

typedef struct { float x, y, z, u, v; } P5TexVert;
typedef struct { float x, y; } P5Corner;
typedef struct { float x, y, w, h; uint32_t abgr; } P5Instance;

static uint16_t pack_565_bgr(uint32_t abgr) {
    uint32_t r = abgr & 255u;
    uint32_t g = (abgr >> 8) & 255u;
    uint32_t b = (abgr >> 16) & 255u;
    return (uint16_t)(((b >> 3) << 11) | ((g >> 2) << 5) | (r >> 3));
}

static int run_probe5_0b(void) {
    SceGxmContext *ctx = g_gpu.ctx;
    SceGxmShaderPatcher *patch = g_gpu.patch;
    ProbeBlock b_col, b_tex, b_pal, b_geom;
    memset(&b_col, 0, sizeof(b_col));
    memset(&b_tex, 0, sizeof(b_tex));
    memset(&b_pal, 0, sizeof(b_pal));
    memset(&b_geom, 0, sizeof(b_geom));

    int rc = 0;
    SceGxmShaderPatcherId id_tv = 0, id_tf = 0;
    SceGxmVertexProgram *vp = NULL;
    SceGxmFragmentProgram *fp = NULL;
    SceGxmRenderTarget *rt = NULL;

    if ((rc = probe_alloc_block("p5b-col",  256u * 1024u, PROBE_MEM_CDRAM_RW, &b_col, NULL)) < 0) goto out;
    if ((rc = probe_alloc_block("p5b-tex",  4096u,        PROBE_MEM_MAIN_RW,  &b_tex, NULL)) < 0) goto out;
    if ((rc = probe_alloc_block("p5b-pal",  4096u,        PROBE_MEM_MAIN_RW,  &b_pal, NULL)) < 0) goto out;
    if ((rc = probe_alloc_block("p5b-geom", 4096u,        PROBE_MEM_MAIN_RW,  &b_geom, NULL)) < 0) goto out;

    /* Palette: 0=RED (0xFF0000FF), 1=GREEN (0xFF00FF00), 2=BLUE, 3=WHITE */
    uint32_t *pal = (uint32_t *)b_pal.ptr;
    pal[0] = 0xff0000ffu;
    pal[1] = 0xff00ff00u;
    pal[2] = 0xffff0000u;
    pal[3] = 0xffffffffu;

    /* 16x16 P4 linear texture (8 bytes/row): even rows 0x10, odd rows 0x01. */
    uint8_t *tex_bytes = (uint8_t *)b_tex.ptr;
    for (int y = 0; y < 16; ++y)
        memset(tex_bytes + y * 8, (y & 1) ? 0x01 : 0x10, 8);

    SceGxmTexture tex;
    rc = sceGxmTextureInitLinear(&tex, b_tex.ptr, SCE_GXM_TEXTURE_FORMAT_P4_ABGR, 16, 16, 1);
    if (!rc) rc = sceGxmTextureSetPalette(&tex, b_pal.ptr);
    if (!rc) rc = sceGxmTextureSetMinFilter(&tex, SCE_GXM_TEXTURE_FILTER_POINT);
    if (!rc) rc = sceGxmTextureSetMagFilter(&tex, SCE_GXM_TEXTURE_FILTER_POINT);
    if (rc < 0) goto out;

    P5TexVert *verts = (P5TexVert *)b_geom.ptr;
    uint16_t *idx = (uint16_t *)((uint8_t *)b_geom.ptr + 256);
    verts[0] = (P5TexVert){ 0.0f,  0.0f,  0.5f, 0.0f, 0.0f };
    verts[1] = (P5TexVert){ 16.0f, 0.0f,  0.5f, 1.0f, 0.0f };
    verts[2] = (P5TexVert){ 16.0f, 16.0f, 0.5f, 1.0f, 1.0f };
    verts[3] = (P5TexVert){ 0.0f,  16.0f, 0.5f, 0.0f, 1.0f };
    idx[0] = 0; idx[1] = 1; idx[2] = 2; idx[3] = 0; idx[4] = 2; idx[5] = 3;

    const SceGxmProgram *p_tv = (const SceGxmProgram *)nr_tex_v_gxp;
    const SceGxmProgram *p_tf = (const SceGxmProgram *)nr_tex_tint_f_gxp;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, p_tv, &id_tv)) < 0) goto out;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, p_tf, &id_tf)) < 0) goto out;
    SceGxmVertexAttribute attrs[2] = {
        { 0, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_tv, "aPosition")) },
        { 0, 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_tv, "aTexcoord")) },
    };
    SceGxmVertexStream st = { .stride = sizeof(P5TexVert), .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT };
    if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_tv, attrs, 2, &st, 1, &vp)) < 0) goto out;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_tf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_tv, &fp)) < 0) goto out;

    SceGxmColorSurface cs;
    memset(&cs, 0, sizeof(cs));
    if ((rc = sceGxmColorSurfaceInit(&cs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                     SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                                     64, 64, 64, b_col.ptr)) < 0) goto out;
    SceGxmRenderTargetParams rtp;
    memset(&rtp, 0, sizeof(rtp));
    rtp.width = 64; rtp.height = 64; rtp.scenesPerFrame = 1; rtp.driverMemBlock = -1; rtp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rtp, &rt)) < 0) goto out;

    float ortho[16];
    probe_make_ortho(ortho, 64.0f, 64.0f);
    memset(b_col.ptr, 0, 64 * 64 * 4);
    sceGxmBeginScene(ctx, 0, rt, NULL, NULL, NULL, &cs, NULL);
    sceGxmSetViewport(ctx, 32.0f, 32.0f, 32.0f, -32.0f, 0.0f, 1.0f);
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 63, 63);
    sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
    sceGxmSetVertexProgram(ctx, vp);
    sceGxmSetFragmentProgram(ctx, fp);
    void *vu = NULL, *fu = NULL;
    sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
    sceGxmSetUniformDataF(vu, sceGxmProgramFindParameterByName(p_tv, "wvp"), 0, 16, ortho);
    sceGxmSetFragmentTexture(ctx, 0, &tex);
    sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fu);
    const float one4[4] = { 1, 1, 1, 1 };
    sceGxmSetUniformDataF(fu, sceGxmProgramFindParameterByName(p_tf, "uTintColor"), 0, 4, one4);
    sceGxmSetVertexStream(ctx, 0, verts);
    sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 6);
    sceGxmEndScene(ctx, NULL, NULL);
    sceGxmFinish(ctx);

    const uint32_t *px = (const uint32_t *)b_col.ptr;
    uint32_t p00 = px[0], p10 = px[1];
    int low_first = (p00 == 0xff0000ffu && p10 == 0xff00ff00u);
    int high_first = (p00 == 0xff00ff00u && p10 == 0xff0000ffu);
    unsigned mismatches = 0;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            uint32_t want;
            if (low_first) want = ((x ^ y) & 1) ? 0xff00ff00u : 0xff0000ffu;
            else if (high_first) want = ((x ^ y) & 1) ? 0xff0000ffu : 0xff00ff00u;
            else want = 0xff0000ffu;
            if (px[y * 64 + x] != want) mismatches++;
        }
    }
    const char *order = low_first ? "LOW_NIBBLE_FIRST" : high_first ? "HIGH_NIBBLE_FIRST" : "UNKNOWN";
    probe_log("PROBE5_0B order=%s p00=%08x p10=%08x mismatches=%u/256\n",
              order, (unsigned)p00, (unsigned)p10, mismatches);
    rc = ((low_first || high_first) && mismatches == 0) ? 0 : -51;

out:
    sceGxmFinish(ctx);
    if (rt) sceGxmDestroyRenderTarget(rt);
    if (fp) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp);
    if (vp) sceGxmShaderPatcherReleaseVertexProgram(patch, vp);
    if (id_tv) sceGxmShaderPatcherUnregisterProgram(patch, id_tv);
    if (id_tf) sceGxmShaderPatcherUnregisterProgram(patch, id_tf);
    probe_free_block(&b_geom);
    probe_free_block(&b_pal);
    probe_free_block(&b_tex);
    probe_free_block(&b_col);
    return rc;
}

static int run_probe5_0c(void) {
    enum { COPY_BYTES = 1536u * 1024u, MAX_REPS = 10 };
    unsigned reps = g_gpu.fast_mode ? 2u : MAX_REPS;
    ProbeBlock b_src, b_dst_m, b_dst_c;
    memset(&b_src, 0, sizeof(b_src));
    memset(&b_dst_m, 0, sizeof(b_dst_m));
    memset(&b_dst_c, 0, sizeof(b_dst_c));
    int rc = 0;

    if ((rc = probe_alloc_block("p5c-src",   2048u * 1024u, PROBE_MEM_MAIN_RW,  &b_src, NULL)) < 0) goto out;
    if ((rc = probe_alloc_block("p5c-dst-m", 2048u * 1024u, PROBE_MEM_MAIN_RW,  &b_dst_m, NULL)) < 0) goto out;
    if ((rc = probe_alloc_block("p5c-dst-c", 2048u * 1024u, PROBE_MEM_CDRAM_RW, &b_dst_c, NULL)) < 0) goto out;

    /* Fill deterministic test pattern into 1.5 MiB source. */
    uint32_t *src32 = (uint32_t *)b_src.ptr;
    for (uint32_t i = 0; i < COPY_BYTES / 4u; ++i)
        src32[i] = 0xff000000u | ((i * 2654435761u) & 0x00ffffffu);

    volatile uint32_t *nc = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P5_COPY;
    uint32_t seq = *nc;
    uint32_t times[MAX_REPS];
    int any_fail = 0;

    /* 1. transfer_u8888_main_to_main */
    for (unsigned i = 0; i < 4; ++i) {
        const char *label = NULL;
        int is_cdram = 0, is_alias565 = 0, is_conv = 0;
        if (i == 0) { label = "transfer_u8888_main_to_main"; }
        else if (i == 1) { label = "transfer_u8888_main_to_cdram"; is_cdram = 1; }
        else if (i == 2) { label = "transfer_alias_u565_1_5mib"; is_alias565 = 1; }
        else { label = "transfer_convert_8888_to_565"; is_conv = 1; }

        void *dst = is_cdram ? b_dst_c.ptr : b_dst_m.ptr;
        memset(dst, 0xaa, COPY_BYTES);
        int trc = 0;
        for (unsigned r = 0; r <= reps; ++r) {
            uint32_t target = ++seq;
            SceGxmNotification n = { .address = nc, .value = target };
            uint64_t t0 = sceKernelGetProcessTimeWide();
            if (is_alias565) {
                trc = sceGxmTransferCopy(1024, 768, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
                    SCE_GXM_TRANSFER_FORMAT_U5U6U5_BGR, SCE_GXM_TRANSFER_LINEAR, b_src.ptr, 0, 0, 2048,
                    SCE_GXM_TRANSFER_FORMAT_U5U6U5_BGR, SCE_GXM_TRANSFER_LINEAR, dst, 0, 0, 2048,
                    NULL, 0, &n);
            } else if (is_conv) {
                trc = sceGxmTransferCopy(1024, 384, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
                    SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, SCE_GXM_TRANSFER_LINEAR, b_src.ptr, 0, 0, 4096,
                    SCE_GXM_TRANSFER_FORMAT_U5U6U5_BGR, SCE_GXM_TRANSFER_LINEAR, dst, 0, 0, 2048,
                    NULL, 0, &n);
            } else {
                trc = sceGxmTransferCopy(1024, 384, 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE,
                    SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, SCE_GXM_TRANSFER_LINEAR, b_src.ptr, 0, 0, 4096,
                    SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, SCE_GXM_TRANSFER_LINEAR, dst, 0, 0, 4096,
                    NULL, 0, &n);
            }
            if (trc < 0) break;
            if (probe_wait_notify(nc, target, 5000000u) < 0) { trc = -60; break; }
            uint32_t dt = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
            if (r > 0) times[r - 1u] = dt;
        }
        sceGxmTransferFinish();

        int verify_ok = 0;
        if (trc == 0) {
            if (!is_conv) {
                verify_ok = (memcmp(dst, b_src.ptr, COPY_BYTES) == 0);
            } else {
                const uint16_t *d16 = (const uint16_t *)dst;
                unsigned bad = 0;
                for (uint32_t p = 0; p < 1024u * 384u; ++p) {
                    if (d16[p] != pack_565_bgr(src32[p])) bad++;
                }
                verify_ok = (bad == 0);
                if (!verify_ok) probe_log("PROBE5_0C_CONV_BAD bad=%u first_got=%04x first_exp=%04x\n",
                                          bad, (unsigned)d16[0], (unsigned)pack_565_bgr(src32[0]));
            }
        }
        uint32_t med = 0, mx = 0;
        probe_stats_u32(times, reps, &med, &mx);
        uint32_t mbs = (med > 0) ? (uint32_t)(((uint64_t)(is_conv ? COPY_BYTES / 2u : COPY_BYTES) * 1000000ull) / ((uint64_t)med * 1024ull * 1024ull)) : 0;
        int emu_unsupported = (is_conv && !verify_ok && g_gpu.is_vita3k_build);
        probe_log("PROBE5_0C case=%s rc=%08x ok=%d%s med_us=%u max_us=%u mib_s=%u\n",
                  label, (unsigned)trc, verify_ok, emu_unsupported ? " emu_unsupported=1" : "", med, mx, mbs);
        if ((trc != 0 || !verify_ok) && !emu_unsupported) any_fail++;
    }

    /* 2. sceDmacMemcpy 1.5 MiB */
    memset(b_dst_m.ptr, 0x55, COPY_BYTES);
    int drc = 0;
    for (unsigned r = 0; r <= reps; ++r) {
        uint64_t t0 = sceKernelGetProcessTimeWide();
        drc = sceDmacMemcpy(b_dst_m.ptr, b_src.ptr, COPY_BYTES);
        uint32_t dt = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
        if (drc < 0) break;
        if (r > 0) times[r - 1u] = dt;
    }
    {
        int ok = (drc >= 0 && memcmp(b_dst_m.ptr, b_src.ptr, COPY_BYTES) == 0);
        uint32_t med = 0, mx = 0;
        probe_stats_u32(times, reps, &med, &mx);
        uint32_t mbs = (med > 0) ? (uint32_t)(((uint64_t)COPY_BYTES * 1000000ull) / ((uint64_t)med * 1024ull * 1024ull)) : 0;
        probe_log("PROBE5_0C case=dmac_memcpy_1_5mib rc=%08x ok=%d med_us=%u max_us=%u mib_s=%u\n",
                  (unsigned)drc, ok, med, mx, mbs);
        if (!ok) any_fail++;
    }

    /* 3. CPU memcpy 1.5 MiB */
    memset(b_dst_m.ptr, 0x77, COPY_BYTES);
    for (unsigned r = 0; r <= reps; ++r) {
        uint64_t t0 = sceKernelGetProcessTimeWide();
        memcpy(b_dst_m.ptr, b_src.ptr, COPY_BYTES);
        uint32_t dt = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
        if (r > 0) times[r - 1u] = dt;
    }
    {
        int ok = (memcmp(b_dst_m.ptr, b_src.ptr, COPY_BYTES) == 0);
        uint32_t med = 0, mx = 0;
        probe_stats_u32(times, reps, &med, &mx);
        uint32_t mbs = (med > 0) ? (uint32_t)(((uint64_t)COPY_BYTES * 1000000ull) / ((uint64_t)med * 1024ull * 1024ull)) : 0;
        probe_log("PROBE5_0C case=cpu_memcpy_1_5mib rc=0 ok=%d med_us=%u max_us=%u mib_s=%u\n",
                  ok, med, mx, mbs);
        if (!ok) any_fail++;
    }

    rc = any_fail ? -52 : 0;
out:
    sceGxmTransferFinish();
    probe_free_block(&b_dst_c);
    probe_free_block(&b_dst_m);
    probe_free_block(&b_src);
    return rc;
}

static int run_probe5_0e(void) {
    SceGxmContext *ctx = g_gpu.ctx;
    SceGxmShaderPatcher *patch = g_gpu.patch;
    ProbeBlock b_col, b_geom;
    memset(&b_col, 0, sizeof(b_col));
    memset(&b_geom, 0, sizeof(b_geom));

    int rc = 0;
    SceGxmShaderPatcherId id_iv = 0, id_cf = 0;
    SceGxmVertexProgram *vp = NULL;
    SceGxmFragmentProgram *fp = NULL;
    SceGxmRenderTarget *rt = NULL;

    if ((rc = probe_alloc_block("p5e-col",  768u * 1024u, PROBE_MEM_CDRAM_RW, &b_col, NULL)) < 0) goto out;
    if ((rc = probe_alloc_block("p5e-geom", 16u * 1024u,  PROBE_MEM_MAIN_RW,  &b_geom, NULL)) < 0) goto out;

    P5Corner *corners = (P5Corner *)b_geom.ptr;
    P5Instance *inst = (P5Instance *)((uint8_t *)b_geom.ptr + 256);
    uint16_t *idx = (uint16_t *)((uint8_t *)b_geom.ptr + 4096);

    const uint32_t bg = 0xff302010u;
    const uint32_t sentinel = 0xff112233u;

    corners[0] = (P5Corner){ 0.0f, 0.0f };
    corners[1] = (P5Corner){ 1.0f, 0.0f };
    corners[2] = (P5Corner){ 1.0f, 1.0f };
    corners[3] = (P5Corner){ 0.0f, 1.0f };
    idx[0] = 0; idx[1] = 1; idx[2] = 2; idx[3] = 0; idx[4] = 2; idx[5] = 3;

    /* Instance 0 draws the full-screen background quad; instances 1..64 draw sprites. */
    inst[0] = (P5Instance){ 0.0f, 0.0f, 480.0f, 272.0f, bg };
    for (unsigned row = 0; row < 8; ++row) {
        for (unsigned col = 0; col < 8; ++col) {
            unsigned i = row * 8 + col;
            uint32_t r = 24u + col * 28u;
            uint32_t g = 24u + row * 28u;
            uint32_t b = 32u + ((col + row) & 7u) * 24u;
            inst[1u + i].x = (float)(16u + col * 56u);
            inst[1u + i].y = (float)(8u + row * 32u);
            inst[1u + i].w = 48.0f;
            inst[1u + i].h = 24.0f;
            inst[1u + i].abgr = 0xff000000u | (b << 16) | (g << 8) | r;
        }
    }

    const SceGxmProgram *p_iv = (const SceGxmProgram *)kz_instanced_v_gxp;
    const SceGxmProgram *p_cf = (const SceGxmProgram *)nr_color_f_gxp;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, p_iv, &id_iv)) < 0) goto out;
    if ((rc = sceGxmShaderPatcherRegisterProgram(patch, p_cf, &id_cf)) < 0) goto out;

    unsigned reg_c = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_iv, "aCorner"));
    unsigned reg_r = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_iv, "aRect"));
    unsigned reg_col = sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName(p_iv, "aColor"));
    SceGxmVertexAttribute attrs[3] = {
        { 0, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, reg_c },
        { 1, 0,  SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, reg_r },
        { 1, 16, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, reg_col },
    };
    SceGxmVertexStream streams[2] = {
        { .stride = sizeof(P5Corner),   .indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT },
        { .stride = sizeof(P5Instance), .indexSource = SCE_GXM_INDEX_SOURCE_INSTANCE_16BIT },
    };
    if ((rc = sceGxmShaderPatcherCreateVertexProgram(patch, id_iv, attrs, 3, streams, 2, &vp)) < 0) goto out;
    if ((rc = sceGxmShaderPatcherCreateFragmentProgram(patch, id_cf, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, NULL, p_iv, &fp)) < 0) goto out;

    SceGxmColorSurface cs;
    memset(&cs, 0, sizeof(cs));
    if ((rc = sceGxmColorSurfaceInit(&cs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                     SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                                     480, 272, 480, b_col.ptr)) < 0) goto out;
    SceGxmRenderTargetParams rtp;
    memset(&rtp, 0, sizeof(rtp));
    rtp.width = 480; rtp.height = 272; rtp.scenesPerFrame = 1; rtp.driverMemBlock = -1; rtp.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&rtp, &rt)) < 0) goto out;

    float ortho[16];
    probe_make_ortho(ortho, 480.0f, 272.0f);

    uint32_t *fb = (uint32_t *)b_col.ptr;
    volatile uint32_t *nf = sceGxmGetNotificationRegion() + PROBE_NOTIFY_P5_INST;
    uint32_t seq = *nf;
    int drc = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < 480u * 272u; ++i) fb[i] = sentinel;
        sceGxmBeginScene(ctx, 0, rt, NULL, NULL, NULL, &cs, NULL);
        sceGxmSetViewport(ctx, 240.0f, 240.0f, 136.0f, -136.0f, 0.0f, 1.0f);
        sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_NONE, 0, 0, 479, 271);
        sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);

        sceGxmSetVertexProgram(ctx, vp);
        sceGxmSetFragmentProgram(ctx, fp);
        void *vu = NULL;
        sceGxmReserveVertexDefaultUniformBuffer(ctx, &vu);
        sceGxmSetUniformDataF(vu, sceGxmProgramFindParameterByName(p_iv, "wvp"), 0, 16, ortho);
        sceGxmSetVertexStream(ctx, 0, corners);
        sceGxmSetVertexStream(ctx, 1, inst);
        drc = sceGxmDrawInstanced(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 65u * 6u, 6u);
        uint32_t target = ++seq;
        SceGxmNotification nfn = { .address = nf, .value = target };
        sceGxmEndScene(ctx, NULL, &nfn);
        if (probe_wait_notify(nf, target, 5000000u) < 0) { rc = -60; goto out; }
        sceGxmFinish(ctx);
    }

    unsigned changed_px = 0;
    for (unsigned i = 0; i < 480u * 272u; ++i)
        if ((fb[i] & 0x00ffffffu) != (sentinel & 0x00ffffffu)) changed_px++;

    unsigned sprites_ok = 0, bg_ok = 0, mismatches = 0;
    uint32_t first_got = 0, first_exp = 0;
    for (unsigned row = 0; row < 8; ++row) {
        for (unsigned col = 0; col < 8; ++col) {
            unsigned i = 1u + row * 8u + col;
            unsigned cx = (unsigned)inst[i].x + 24u;
            unsigned cy = (unsigned)inst[i].y + 12u;
            uint32_t got = fb[cy * 480u + cx] & 0x00ffffffu;
            uint32_t exp = inst[i].abgr & 0x00ffffffu;
            if (got == exp) sprites_ok++;
            else {
                if (!mismatches) { first_got = got; first_exp = exp; }
                mismatches++;
            }
        }
    }
    for (unsigned row = 0; row < 8; ++row) {
        uint32_t got = fb[(8u + row * 32u + 12u) * 480u + 4u] & 0x00ffffffu;
        if (got == (bg & 0x00ffffffu)) bg_ok++;
        else {
            if (!mismatches) { first_got = got; first_exp = bg & 0x00ffffffu; }
            mismatches++;
        }
    }

    probe_log("PROBE5_0E draw_rc=%08x changed=%u sprites_ok=%u/64 bg_ok=%u/8 mismatches=%u first=%06x/%06x\n",
              (unsigned)drc, changed_px, sprites_ok, bg_ok, mismatches, (unsigned)first_got, (unsigned)first_exp);
    rc = (drc == 0 && sprites_ok == 64 && bg_ok == 8) ? 0 : -53;

out:
    sceGxmFinish(ctx);
    if (rt) sceGxmDestroyRenderTarget(rt);
    if (fp) sceGxmShaderPatcherReleaseFragmentProgram(patch, fp);
    if (vp) sceGxmShaderPatcherReleaseVertexProgram(patch, vp);
    if (id_iv) sceGxmShaderPatcherUnregisterProgram(patch, id_iv);
    if (id_cf) sceGxmShaderPatcherUnregisterProgram(patch, id_cf);
    probe_free_block(&b_geom);
    probe_free_block(&b_col);
    return rc;
}

int run_probe5(void) {
    probe_log("PROBE5 start\n");
    probe_log_clocks("probe5_start");
    int rc_b = run_probe5_0b();
    int rc_c = run_probe5_0c();
    int rc_e = run_probe5_0e();
    probe_log("PROBE5 done rc_0b=%d rc_0c=%d rc_0e=%d\n", rc_b, rc_c, rc_e);
    return (rc_b || rc_c || rc_e) ? -50 : 0;
}
