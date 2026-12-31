/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tries kz_live.c without a game: a recording is drawn as M1 does, then once more by
 * playing its list as a game would send it, in pieces and over several frames, through
 * the same threads the plugin has. Both pictures have to be the same. In Vita3K:
 * LIVE_TEST=1 FOR_VITA3K=1 build.sh, then run_vita3k.py with KZODG_LIVE=1. */
#define main m1_main
#include "main.c"
#undef main
#include "kz_live.h"

enum { FRAMES = 6 };

extern uint8_t *kz_try_room;
int kz_try_fill(SceGxmContext *ctx);
int kz_live_again(SceGxmContext *ctx, uint32_t issue[24], uint32_t us[24], uint8_t is[24], uint32_t *scenes);
/* One thing left out at a time: what does the GPU's time go into? Few pictures in Vita3K:
 * it stops itself after about 180, as nothing is shown and no frame ever ends for it. */
#ifdef FOR_VITA3K_BUILD
enum { TRIES = 6 };
#else
enum { TRIES = 18 };
#endif
static int tries(const char *tag) {
    static const struct { const char *name; uint32_t what; } way[] = {
        { "as_it_is", 0 },  { "small_textures", KZ_TRY_SMALL }, { "point", KZ_TRY_POINT }, { "no_texture", KZ_TRY_NO_TEXTURE }, { "no_fog", KZ_TRY_NO_FOG },
        { "no_fog_no_texture", KZ_TRY_NO_FOG | KZ_TRY_NO_TEXTURE }, { "no_blended", KZ_TRY_NO_BLENDED }, { "no_opaque", KZ_TRY_NO_OPAQUE },
        { "scenes_alone", KZ_TRY_NOTHING }, { "as_it_is_again", 0 },
        { "vertices_alone", KZ_TRY_NO_PIXELS } };
    for (unsigned w = 0; w < sizeof way / sizeof *way; ++w) {
        static uint32_t us[24][TRIES - 2], gave[24][TRIES - 2], all[TRIES - 2];
        uint32_t n = 0, least, middle, most;
        uint8_t is[24];
        kz_try = way[w].what;
        sceGxmFinish(g_gpu.ctx);
        kz_render_forget();
        for (unsigned k = 0; k < TRIES; ++k) {
            uint32_t one[24] = { 0 }, issue[24] = { 0 };
            const int rc = kz_live_again(g_gpu.ctx, issue, one, is, &n);
            if (rc) { probe_log("TRY tag=%s what=%s rc=%08x\n", tag, way[w].name, (unsigned)rc); n = 0; break; }
            if (k < 2u) continue; /* textures are made */
            all[k - 2u] = 0;
            for (uint32_t i = 0; i < n; ++i) { us[i][k - 2u] = one[i]; gave[i][k - 2u] = issue[i]; all[k - 2u] += one[i]; }
        }
        if (!n) continue;
        probe_stats_minmax_u32(all, TRIES - 2, &least, &middle, &most);
        probe_log("TRY tag=%s what=%s all min_us=%u med_us=%u max_us=%u\n", tag, way[w].name, (unsigned)least, (unsigned)middle, (unsigned)most);
        for (uint32_t i = 0; i < n; ++i) {
            probe_stats_minmax_u32(us[i], TRIES - 2, &least, &middle, &most);
            uint32_t first, usual, last;
            probe_stats_minmax_u32(gave[i], TRIES - 2, &first, &usual, &last);
            probe_log("TRY_SCENE tag=%s what=%s scene=%u is=%u gpu_us=%u/%u/%u cpu_us=%u\n", tag, way[w].name, (unsigned)i, (unsigned)is[i], (unsigned)least, (unsigned)middle, (unsigned)most, (unsigned)usual);
        }
    }
    kz_try = 0;
    return 0;
}

/* What a scene costs that draws nothing, or one opaque picture: by where and how its pixels
 * and depth are kept. Four in a row, so that the time to start and to notice counts less. */
static int surfaces(void) {
    enum { TILED = 1, FAST = 2, DEPTH_FAST = 4, LOAD = 8, STORE = 16, D16 = 32, SMALL = 64, S8 = 128, ROWS = 256, BOTH = 512 /* S8 alone: the Vita refused it in a game; not among the ways */ };
    static const struct { const char *name; uint32_t is; } way[] = {
        { "main", 0 }, { "main_tiled", TILED }, { "cdram", FAST }, { "cdram_tiled", FAST | TILED },
        { "main_store", STORE }, { "main_load_store", LOAD | STORE }, { "main_tiled_load_store", TILED | LOAD | STORE },
        { "main_d16_load_store", D16 | LOAD | STORE }, { "main_depth_cdram_load_store", DEPTH_FAST | LOAD | STORE },
        { "cdram_all_load_store", FAST | DEPTH_FAST | LOAD | STORE }, { "main_quarter", SMALL }, { "main_quarter_load_store", SMALL | LOAD | STORE } };
    const uint32_t bytes = 960u * 544u * 4u;
    ProbeBlock block[4];
    memset(block, 0, sizeof block);
    int rc = 0;
    for (unsigned i = 0; i < 4u && !rc; ++i) rc = probe_alloc_block("surface", bytes, i & 1u ? PROBE_MEM_CDRAM_RW : PROBE_MEM_MAIN_RW, &block[i], NULL);
    if (rc) { probe_log("SURFACE rc=%08x\n", (unsigned)rc); return rc; }
    SceGxmRenderTargetParams p;
    SceGxmRenderTarget *rt;
    memset(&p, 0, sizeof p);
    p.width = 960; p.height = 544; p.scenesPerFrame = 8; p.driverMemBlock = -1; p.multisampleMode = SCE_GXM_MULTISAMPLE_NONE;
    if ((rc = sceGxmCreateRenderTarget(&p, &rt)) != 0) return rc;
    kz_try_room = S.slot[0].uniforms.ptr;
    volatile unsigned int *const note = sceGxmGetNotificationRegion() + 30;
    uint32_t value = *note = 0;
    for (unsigned w = 0; w < sizeof way / sizeof *way; ++w) {
        const uint32_t is = way[w].is;
        SceGxmColorSurface color;
        SceGxmDepthStencilSurface depth;
        rc = sceGxmColorSurfaceInit(&color, SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, is & TILED ? SCE_GXM_COLOR_SURFACE_TILED : SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
            SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, 960, 544, 960, block[is & FAST ? 1 : 0].ptr);
        if (!rc && (is & S8)) rc = sceGxmDepthStencilSurfaceInit(&depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8, is & ROWS ? SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR : SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, 960, NULL, block[2].ptr);
        else if (!rc && (is & BOTH)) rc = sceGxmDepthStencilSurfaceInit(&depth, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32_S8, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, 960, block[2].ptr, block[3].ptr);
        else if (!rc) rc = sceGxmDepthStencilSurfaceInit(&depth, is & D16 ? SCE_GXM_DEPTH_STENCIL_FORMAT_D16 : SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, 960, block[is & DEPTH_FAST ? 3 : 2].ptr, NULL);
        if (rc) { probe_log("SURFACE what=%s rc=%08x\n", way[w].name, (unsigned)rc); continue; }
        sceGxmDepthStencilSurfaceSetForceLoadMode(&depth, is & LOAD ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        sceGxmDepthStencilSurfaceSetForceStoreMode(&depth, is & STORE ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
        const SceGxmValidRegion quarter = { 479, 271 };
        uint32_t us[2][8], least, middle[2], most;
        int drawn = 0, ended = 0;
        for (unsigned filled = 0; filled < 2u; ++filled) {
            for (unsigned k = 0; k < 8u; ++k) {
                sceGxmFinish(g_gpu.ctx);
                const uint32_t from = (uint32_t)sceKernelGetProcessTimeWide();
                for (unsigned n = 0; n < 4u; ++n) {
                    if ((rc = sceGxmBeginScene(g_gpu.ctx, 0, rt, is & SMALL ? &quarter : NULL, NULL, NULL, &color, &depth)) != 0) { if (!k && !n) probe_log("SURFACE what=%s begin=%08x\n", way[w].name, (unsigned)rc); continue; }
                    if (filled && (rc = kz_try_fill(g_gpu.ctx)) != 0) drawn = rc;
                    const SceGxmNotification done = { note, ++value };
                    if ((rc = sceGxmEndScene(g_gpu.ctx, NULL, &done)) != 0) ended = rc;
                }
                if (rc) { us[filled][k] = 0; continue; }
                while (*note != value && (uint32_t)sceKernelGetProcessTimeWide() - from < 1000000u) sceKernelDelayThread(50);
                us[filled][k] = ((uint32_t)sceKernelGetProcessTimeWide() - from) / 4u;
            }
            probe_stats_minmax_u32(us[filled], 8, &least, &middle[filled], &most);
        }
        probe_log("SURFACE what=%s empty_us=%u filled_us=%u drawn=%08x ended=%08x\n", way[w].name, (unsigned)middle[0], (unsigned)middle[1], (unsigned)drawn, (unsigned)ended);
    }
    sceGxmFinish(g_gpu.ctx);
    sceGxmDestroyRenderTarget(rt);
    for (unsigned i = 0; i < 4u; ++i) probe_free_block(&block[i]);
    return 0;
}

static int live(const char *tag, uint32_t picture) {
    ProbeBlock surfaces = { 0 }, slots = { 0 }, fast = { 0 };
    uint32_t bytes[3];
    int rc;
    kz_live_bytes(&bytes[0], &bytes[1], &bytes[2]);
    uint8_t *const cached = memalign(64, bytes[2]);
    if (!cached) { probe_log("LIVE tag=%s no room for cached=%u\n", tag, (unsigned)bytes[2]); return -20; }
    if ((rc = probe_alloc_block("live-surfaces", bytes[0], PROBE_MEM_MAIN_RW, &surfaces, NULL)) != 0) return rc;
    if ((rc = probe_alloc_block("live-slots", bytes[1], PROBE_MEM_MAIN_RW, &slots, NULL)) != 0) return rc;
    if ((rc = probe_alloc_block("live-fast", KZ_FAST, PROBE_MEM_CDRAM_RW, &fast, NULL)) != 0) return rc;
    probe_log("LIVE tag=%s surfaces=%u slots=%u cached=%u\n", tag, (unsigned)bytes[0], (unsigned)bytes[1], (unsigned)bytes[2]);
    const KzLiveMemory m = { S.ram.ptr, S.h.memory, S.vram, surfaces.ptr, slots.ptr, cached, sceGxmGetNotificationRegion() + 20, NULL, fast.ptr };
    if ((rc = kz_live_open(&m)) != 0) return rc;
    if ((rc = kz_live_draw_open(g_gpu.patch)) != 0) return rc;
    const uint32_t end = KZ_RAM_BASE + S.h.words * 4u;
    const void *pixels = NULL;
    uint32_t number = 0, shown = 0;
    for (uint32_t f = 0; f < FRAMES; ++f) {
        /* Frame 3 comes with the GE's state lost, as after a full event ring. */
        if (f == 3u) kz_live_reset();
        /* Before frame 4 something else (Sony's dialogs) uses the GE and puts back what was there. */
        if (f == 4u) { static uint32_t none[1024]; kz_live_save(0x48000000u); kz_live_state(none); kz_live_restore(0x08000000u); }
        kz_live_enqueue(KZ_RAM_BASE | 0x40000000u, KZ_RAM_BASE + 4u * (1u + f), (int32_t)f, 0, 0);
        for (uint32_t k = 1; k <= 7u; ++k) kz_live_stall((int32_t)f, KZ_RAM_BASE + (S.h.words * k / 8u) * 4u);
        kz_live_stall((int32_t)f, f & 1u ? 0u : end);
        if (!(f & 1u)) kz_live_stall((int32_t)f, 0u);
        kz_live_flip(S.h.address | 0x04000000u);
        for (uint32_t tries = 0; tries < 1500u; ++tries) {
            rc = kz_live_draw(g_gpu.ctx, &pixels, &number);
            if (rc) break;
            sceKernelDelayThread(2000);
        }
        KzLiveNumbers n;
        kz_live_numbers(&n);
        probe_log("LIVE_FRAME tag=%s frame=%u rc=%d number=%u bad_lists=%u dropped=%u overflowed=%u words=%u groups=%u draws=%u skipped=%u missing=%04x indices=%u pool=%u corners=%u uniforms=%u kept=%u sources=%u lost=%u full=%u gathered=%u us_walk=%u passes=%u texels=%u mains=%u deep=%u us_gpu=%u us_plan=%u us_group=%u us_cull=%u us_issue=%u scanned=%u looked=%u known=%u rewritten=%u\n", tag, (unsigned)f, rc, (unsigned)number,
            (unsigned)n.bad_lists, (unsigned)n.dropped, (unsigned)n.overflowed, (unsigned)n.words, (unsigned)n.groups, (unsigned)n.draws, (unsigned)n.skipped, (unsigned)n.missing, (unsigned)n.indices, (unsigned)n.pool, (unsigned)n.corners, (unsigned)n.uniforms,
            (unsigned)n.kept, (unsigned)n.sources, (unsigned)n.lost, (unsigned)n.full, (unsigned)n.gathered, (unsigned)n.us_walk, (unsigned)n.passes, (unsigned)n.texels, (unsigned)n.mains, (unsigned)n.deep, (unsigned)n.us_gpu, (unsigned)n.us_plan, (unsigned)n.us_group, (unsigned)n.us_cull, (unsigned)n.us_issue, (unsigned)n.scanned, (unsigned)n.looked, (unsigned)n.known, (unsigned)n.rewritten);
        probe_log("LIVE_SCENES tag=%s n=%u alphas=%u first=%u us\n", tag, (unsigned)n.scenes, (unsigned)n.alphas, (unsigned)n.scene_us[0]);
        if (rc != 1) return n.overflowed ? 1 : -21;
        if (probe_wait_notify(m.notify + 1, f + 1u, PATIENCE) < 0) give_up("live picture");
        ++shown;
        memcpy(S.color[1].ptr, pixels, KZ_PITCH * KZ_H * 4u);
        const uint32_t crc = compare(tag, 1, "live");
        uint32_t differ = 0;
        const uint32_t *a = S.color[0].ptr, *b = S.color[1].ptr;
        for (uint32_t i = 0; i < KZ_W * KZ_H; ++i) differ += ((a[i] ^ b[i]) & 0xffffffu) != 0;
        probe_log("LIVE_PICTURE tag=%s frame=%u crc=%08x differ=%u of 522240\n", tag, (unsigned)f, (unsigned)crc, (unsigned)differ);
        if (f + 1u == FRAMES && g_gpu.dump_pixels) probe_write_pixf_rect(picture, S.picture, KZ_W, KZ_H, KZ_W);
    }
    uint32_t used[64], kib = 0;
    kz_live_vram(used);
    for (uint32_t i = 0; i < 64u; ++i) kib += (uint32_t)__builtin_popcount(used[i]);
    probe_log("LIVE_DONE tag=%s shown=%u vram_kib=%u\n", tag, (unsigned)shown, (unsigned)kib);
    return 0;
}

int main(void) {
    KzCounts c;
    probe_log_init();
    probe_log_thread();
    probe_set_max_clocks(); /* 444/222/222/166, as inside a game with KZODG */
    int rc = probe_gpu_init();
    probe_log_clocks("live");
#ifndef FOR_VITA3K_BUILD
    const SceUID watch = sceKernelCreateThread("kz-watch", watching, sceKernelGetThreadCurrentPriority() - 1, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (watch >= 0) sceKernelStartThread(watch, 0, NULL);
#endif
    memset(&S, 0, sizeof S);
    if (!rc) rc = load("ux0:data/kzodg0001_gow.kzm");
    if (!rc) rc = open_all();
    if (!rc) {
        Slot *s = &S.slot[0];
        group(s);
        S.fill = 1;
        for (uint32_t i = 0; i < s->stats.groups; ++i) if (kz_clears_all(s->pool + s->groups[i].state)) S.fill = 0;
        rc = issue(s, 0, 2, 0, &c);
        if (!rc) {
            gpu_done(S.pictures, "replay");
            compare("replay", 0, "first"); /* and S.vram has all the frame's copies now */
            /* What it started with goes back over what later uploads left there: a game's own textures don't
             * change in the middle of a frame, only a recording's do (a texture read past the end of depth). */
            for (uint32_t i = 0; i < S.h.writes; ++i) for (uint32_t y = 0; y < S.writes[i].rows; ++y) {
                const KzWrite *w = &S.writes[i];
                const uint32_t to = (w->to & (KZ_VRAM - 1u)) + y * w->pitch, from = w->from + y * w->pitch;
                if (to + w->size <= KZ_VRAM && from + w->size <= S.h.blobs && !memcmp(S.vram_start + to, S.blobs + from, w->size)) memcpy(S.vram + to, S.blobs + from, w->size);
            }
            probe_gpu_reset_context();
            kz_render_close();
            rc = live("live", 40u);
            if (!rc) rc = tries("live");
            if (!rc) rc = surfaces();
        }
    }
    /* The threads have no end: the process is it. */
    probe_log("DONE rc=%d cleanup=0\n", rc);
    probe_log_flush(); sceKernelExitProcess(rc ? 1 : 0);
    return 0;
}
