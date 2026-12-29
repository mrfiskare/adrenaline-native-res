/* SPDX-License-Identifier: GPL-3.0-or-later */
/* M0 Probe 3: God of War 11953 replay via ge-gxm library.
 *   1. Prep (scale=1, exact, CDRAM): full replay + capture VRAM effect snapshots
 *      at stall points + write PIXF #0 (full_1x) and #1 (merged_1x) with diff stats.
 *   2. 3A full_cdram:        scale=2, quick, 32 MiB CDRAM buffers (full 13 passes)
 *   3. 3B full_main:         scale=2, quick, 32 MiB MAIN buffers  (full 13 passes)
 *   4. 3C main_only_cdram & main_merged_cdram (1 scene, PIXF #2 downsampled)
 *   5. 3D main_only_main  & main_merged_main  (1 scene) */
#include "probe_common.h"
#include "probe_swap.h"
#include "pass_filter.h"
#include "ge_gxm.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <stdlib.h>
#include <string.h>

#define P3_RAM_BASE   0x08000000u
#define P3_VRAM_BASE  0x04000000u
#define P3_GEP_MAX    (8u * 1024u * 1024u)
#define P3_ARENA_B    (16u * 1024u * 1024u)
#define P3_BUF_B      (32u * 1024u * 1024u)
#define P3_TEX_B      (8u * 1024u * 1024u)
#define P3_MAX_SCENES 64u
#define P3_MAX_REPS   5u

typedef struct {
    uint32_t magic, memory, rows, words, writes, blobs, address, display;
} P3GepHeader;

typedef struct {
    uint32_t at, to, size, pitch, rows, from;
} P3GepWrite;

static P3GepHeader g_hdr;
static uint8_t *g_guest_mem;
static uint32_t g_guest_len;
static uint32_t *g_list_only;
static int g_list_only_words;
static uint32_t *g_list_merged;
static int g_list_merged_words;
static uint8_t *g_vram;
static uint8_t *g_vram_prep;
static uint8_t *g_snap_data[KZODG_MAX_SNAPSHOTS];
static uint32_t g_snap_bytes[KZODG_MAX_SNAPSHOTS];
static KzodgPassPlan g_plan;

static uint32_t g_cur_mem_len;
static uint8_t *g_cur_mem;

static uint32_t g_scene_count;
static uint32_t g_scene_total_px_us;
static uint32_t g_scene_total_vx_us;
static uint32_t g_scene_main_px_us;
static uint32_t g_scene_main_vx_us;
static int g_log_scenes;

static uint32_t p3_clock(void) { return sceKernelGetProcessTimeLow(); }

static void p3_on_scene(const GeGxmScene *sc) {
    /* Ignore ge_gxm_pixels()'s internal 0x00000000 / 0x0 / 0-draw copy scene when
     * counting real render scenes. */
    if (sc->address == 0u && sc->draws == 0u) {
        if (g_log_scenes) {
            probe_log("P3_COPY_SCENE vx_us=%u px_us=%u\n", (unsigned)sc->vertex_us, (unsigned)sc->pixel_us);
        }
        return;
    }
    g_scene_count++;
    g_scene_total_px_us += sc->pixel_us;
    g_scene_total_vx_us += sc->vertex_us;
    if ((sc->address & 0x1fffffu) == (g_hdr.address & 0x1fffffu)) {
        g_scene_main_px_us += sc->pixel_us;
        g_scene_main_vx_us += sc->vertex_us;
    }
    if (g_log_scenes) {
        probe_log("P3_SCENE n=%u addr=%08x %ux%u fmt=%u draws=%u subs=%u vx_us=%u px_us=%u depth=%08x dload=%u dt=%u dw=%u\n",
                  g_scene_count, (unsigned)sc->address, (unsigned)sc->width, (unsigned)sc->height,
                  (unsigned)sc->format, (unsigned)sc->draws, (unsigned)sc->submits,
                  (unsigned)sc->vertex_us, (unsigned)sc->pixel_us,
                  (unsigned)sc->depth, (unsigned)sc->depth_loaded,
                  (unsigned)sc->depth_tests, (unsigned)sc->depth_writes);
    }
}

static const uint8_t *p3_read(void *user, uint32_t addr, uint32_t size) {
    (void)user;
    if ((addr >> 24) == 4u) {
        uint32_t off = addr & 0x1fffffu;
        return (size <= KZODG_VRAM_SIZE - off) ? (g_vram + off) : NULL;
    }
    uint32_t off = addr - P3_RAM_BASE;
    return (off <= g_cur_mem_len && size <= g_cur_mem_len - off) ? (g_cur_mem + off) : NULL;
}

static uint8_t *p3_write(void *user, uint32_t addr, uint32_t size) {
    return (uint8_t *)p3_read(user, addr, size);
}

static uint32_t p3_shown_pixel(unsigned x, unsigned y) {
    unsigned stride = g_hdr.display & 0xffffu;
    unsigned format = g_hdr.display >> 16;
    unsigned bytes = (format == 3u) ? 4u : 2u;
    const uint8_t *p = g_vram + ((g_hdr.address + (y * stride + x) * bytes) & 0x1fffffu & ~(bytes - 1u));
    if (format == 3u) return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    unsigned v = (unsigned)p[0] | ((unsigned)p[1] << 8);
    if (format == 0u) {
        unsigned r = v & 31u, g = (v >> 5) & 63u, b = (v >> 11) & 31u;
        return ((r << 3) | (r >> 2)) | (((g << 2) | (g >> 4)) << 8) | (((b << 3) | (b >> 2)) << 16);
    }
    if (format == 1u) {
        unsigned r = v & 31u, g = (v >> 5) & 31u, b = (v >> 10) & 31u;
        return ((r << 3) | (r >> 2)) | (((g << 3) | (g >> 2)) << 8) | (((b << 3) | (b >> 2)) << 16);
    }
    return ((v & 15u) * 17u) | (((v >> 4) & 15u) * 17u << 8) | (((v >> 8) & 15u) * 17u << 16);
}

static void p3_capture_display(uint32_t *out480, uint32_t *crc_out, uint32_t *nonblack_out) {
    uint32_t crc = ~0u, nb = 0;
    for (unsigned y = 0; y < 272u; ++y) {
        for (unsigned x = 0; x < 480u; ++x) {
            uint32_t px = p3_shown_pixel(x, y);
            out480[y * 480u + x] = px;
            if (px != 0) nb++;
        }
    }
    crc = probe_crc32((const uint8_t *)out480, 480u * 272u * 4u);
    if (crc_out) *crc_out = crc;
    if (nonblack_out) *nonblack_out = nb;
}

typedef struct {
    GeGxm *backend;
    Ge *ge;
    ProbeBlock b_arena, b_buf, b_tex, b_readback;
} P3Ctx;

static int p3_ctx_open(P3Ctx *c, int buf_cdram, uint32_t buf_bytes) {
    memset(c, 0, sizeof(*c));
    probe_log_memory(buf_cdram ? "p3_open_cdram" : "p3_open_main");
    int rc = 0;
    if ((rc = probe_alloc_block("p3-arena", P3_ARENA_B, PROBE_MEM_MAIN_RW, &c->b_arena, NULL)) < 0) goto fail;
    if ((rc = probe_alloc_block("p3-buf",   buf_bytes,  buf_cdram ? PROBE_MEM_CDRAM_RW : PROBE_MEM_MAIN_RW, &c->b_buf, NULL)) < 0) goto fail;
    if ((rc = probe_alloc_block("p3-tex",   P3_TEX_B,   PROBE_MEM_MAIN_RW, &c->b_tex, NULL)) < 0) goto fail;
    if ((rc = probe_alloc_block("p3-rb",    GE_GXM_READBACK, PROBE_MEM_MAIN_RW, &c->b_readback, NULL)) < 0) goto fail;

    GeGxmMemory mem;
    memset(&mem, 0, sizeof(mem));
    mem.arena = c->b_arena.ptr;
    mem.arena_bytes = P3_ARENA_B;
    mem.buffers = c->b_buf.ptr;
    mem.buffer_bytes = buf_bytes;
    mem.readback = c->b_readback.ptr;
    mem.textures = c->b_tex.ptr;
    mem.texture_bytes = P3_TEX_B;
    mem.fragment_ring = PROBE_FRAG_RING;
    mem.vdm_ring = PROBE_VDM_RING;

    c->ge = ge_create();
    if (!c->ge) {
        probe_log("P3_CTX_FAIL step=ge_create\n");
        rc = -1;
        goto fail;
    }
    rc = ge_gxm_create(&c->backend, g_gpu.ctx, g_gpu.patch, &mem);
    if (rc < 0) {
        probe_log("P3_CTX_FAIL step=ge_gxm_create rc=%08x\n", (unsigned)rc);
        goto fail;
    }
    volatile uint32_t *slot = sceGxmGetNotificationRegion() + PROBE_NOTIFY_GEGXM;
    *slot = 0;
    ge_gxm_set_notification(c->backend, slot);
    ge_gxm_set_clock(c->backend, p3_clock);
    ge_gxm_set_scenes(c->backend, p3_on_scene);
    return 0;
fail:
    if (c->backend) { ge_gxm_destroy(c->backend); c->backend = NULL; }
    if (c->ge) { ge_destroy(c->ge); c->ge = NULL; }
    probe_free_block(&c->b_readback);
    probe_free_block(&c->b_tex);
    probe_free_block(&c->b_buf);
    probe_free_block(&c->b_arena);
    probe_gpu_reset_context();
    return rc;
}

static void p3_ctx_close(P3Ctx *c) {
    int had_ctx = (c->backend != NULL || c->ge != NULL);
    if (c->backend) { ge_gxm_end(c->backend); ge_gxm_destroy(c->backend); c->backend = NULL; }
    if (c->ge) { ge_destroy(c->ge); c->ge = NULL; }
    probe_free_block(&c->b_readback);
    probe_free_block(&c->b_tex);
    probe_free_block(&c->b_buf);
    probe_free_block(&c->b_arena);
    if (had_ctx) probe_gpu_reset_context();
}

static int p3_run_once(P3Ctx *c, uint8_t *mem_buf, uint32_t mem_len,
                       const uint8_t *initial_vram, unsigned scale, int quick,
                       int capture_snaps, int log_scenes,
                       uint32_t *out480, uint32_t *crc_out, uint32_t *nb_out) {
    g_cur_mem = mem_buf;
    g_cur_mem_len = mem_len;
    if (initial_vram) memcpy(g_vram, initial_vram, KZODG_VRAM_SIZE);
    else memset(g_vram, 0, KZODG_VRAM_SIZE);

    ge_reset(c->ge);
    ge_gxm_forget(c->backend);
    ge_quick(c->ge, quick ? (GE_QUICK | GE_MESHES) : 0);
    ge_gxm_set_quick(c->backend, quick ? 1 : 0);
    ge_gxm_set_ahead(c->backend, 1);

    g_scene_count = 0;
    g_scene_total_px_us = 0;
    g_scene_total_vx_us = 0;
    g_scene_main_px_us = 0;
    g_scene_main_vx_us = 0;
    g_log_scenes = log_scenes;

    int rc = ge_start(c->ge, P3_RAM_BASE);
    if (!rc) rc = ge_gxm_begin(c->backend, scale);
    unsigned stall_i = 0;
    for (;;) {
        uint32_t stall = (capture_snaps && stall_i < g_plan.num_stalls)
            ? (P3_RAM_BASE + g_plan.stall_words[stall_i] * 4u) : 0u;
        rc = ge_gxm_run_memory(c->backend, c->ge, stall, 1u << 20, p3_read, p3_write, NULL);
        if (rc == 1 && capture_snaps && stall_i < g_plan.num_stalls) {
            uint32_t widx = g_plan.stall_words[stall_i];
            int s_rc = ge_gxm_sync(c->backend, c->ge, P3_VRAM_BASE, KZODG_VRAM_SIZE, 0, p3_read, p3_write, NULL);
            if (s_rc) { rc = s_rc; break; }
            for (uint32_t si = 0; si < g_plan.num_snapshots; ++si) {
                const KzodgSnapshot *sn = &g_plan.snapshots[si];
                if (sn->stall_word_idx != widx) continue;
                uint32_t row_bytes = sn->tw * sn->bpp;
                uint32_t dst_pitch = sn->dst_stride * sn->bpp;
                uint32_t src_pitch = sn->src_stride * sn->bpp;
                if (!g_snap_data[si]) g_snap_data[si] = (uint8_t *)malloc(sn->dst_bytes);
                if (!g_snap_data[si]) { rc = -70; break; }
                memset(g_snap_data[si], 0, sn->dst_bytes);
                for (uint32_t y = 0; y < sn->th; ++y) {
                    uint32_t soff = sn->src_addr + y * src_pitch;
                    if (soff + row_bytes > KZODG_VRAM_SIZE) break;
                    memcpy(g_snap_data[si] + y * dst_pitch, g_vram + soff, row_bytes);
                }
                g_snap_bytes[si] = sn->dst_bytes;
            }
            if (rc < 0) break;
            stall_i++;
            continue;
        }
        if (rc <= 0) break;
        if (rc == 1) break;
    }
    int end_rc = ge_gxm_end(c->backend);
    if (!rc) rc = end_rc;

    if (!rc && out480) {
        if (scale == 1u) {
            rc = ge_gxm_sync(c->backend, c->ge, P3_VRAM_BASE, KZODG_VRAM_SIZE, 0, p3_read, p3_write, NULL);
            if (!rc) p3_capture_display(out480, crc_out, nb_out);
        } else {
            const uint32_t *pix = NULL;
            uint32_t pitch = 0;
            rc = ge_gxm_pixels(c->backend, 480u * scale, 272u * scale, &pix, &pitch);
            if (!rc && pix) {
                uint32_t nb = 0;
                for (unsigned y = 0; y < 272u; ++y) {
                    for (unsigned x = 0; x < 480u; ++x) {
                        uint32_t px = pix[(y * scale) * pitch + (x * scale)] & 0x00ffffffu;
                        out480[y * 480u + x] = px;
                        if (px != 0) nb++;
                    }
                }
                if (crc_out) *crc_out = probe_crc32((const uint8_t *)out480, 480u * 272u * 4u);
                if (nb_out) *nb_out = nb;
            }
        }
    }
    return rc;
}

static int p3_bench_variant(P3Ctx *c, const char *label, uint8_t *mem_buf, uint32_t mem_len,
                            const uint8_t *init_vram, unsigned reps,
                            uint32_t *out480, int dump_idx,
                            uint32_t *out_total_med, uint32_t *out_main_med, uint32_t *out_scenes) {
    uint32_t total_px[P3_MAX_REPS], main_px[P3_MAX_REPS], total_vx[P3_MAX_REPS], main_vx[P3_MAX_REPS];
    uint32_t crc = 0, nb = 0, last_scenes = 0;
    int rc = 0;
    for (unsigned r = 0; r < reps; ++r) {
        rc = p3_run_once(c, mem_buf, mem_len, init_vram, 2u, 1, 0, r == 0,
                         (r == reps - 1u) ? out480 : NULL, &crc, &nb);
        if (rc < 0) {
            probe_log("P3_RUN label=%s rc=%d\n", label, rc);
            return rc;
        }
        total_px[r] = g_scene_total_px_us;
        main_px[r] = g_scene_main_px_us;
        total_vx[r] = g_scene_total_vx_us;
        main_vx[r] = g_scene_main_vx_us;
        last_scenes = g_scene_count;
    }
    uint32_t t_med = 0, t_max = 0, m_med = 0, m_max = 0, v_med = 0, v_max = 0, mv_med = 0, mv_max = 0;
    probe_stats_u32(total_px, reps, &t_med, &t_max);
    probe_stats_u32(main_px, reps, &m_med, &m_max);
    probe_stats_u32(total_vx, reps, &v_med, &v_max);
    probe_stats_u32(main_vx, reps, &mv_med, &mv_max);
    if (out_total_med) *out_total_med = t_med;
    if (out_main_med) *out_main_med = m_med;
    if (out_scenes) *out_scenes = last_scenes;

    if (dump_idx >= 0 && g_gpu.dump_pixels && out480)
        probe_write_pixf((uint32_t)dump_idx, out480, 480u, 272u, 480u);

    probe_log("P3_RUN label=%s rc=0 scenes=%u reps=%u total_px_med_us=%u total_px_max_us=%u "
              "main_px_med_us=%u main_px_max_us=%u total_vx_med_us=%u total_vx_max_us=%u "
              "main_vx_med_us=%u main_vx_max_us=%u px_crc=%08x px_nonblack=%u\n",
              label, last_scenes, reps, t_med, t_max, m_med, m_max, v_med, v_max,
              mv_med, mv_max, (unsigned)crc, nb);
    return 0;
}

static const char *p3_gate(uint32_t us) {
    if (us <= 28000u) return "GO";
    if (us <= 45000u) return "CHOOSE";
    return "STOP";
}

int run_probe3(void) {
    SceUID fd = sceIoOpen(PROBE_GEP_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) {
        probe_log("PROBE3 skipped reason=missing_gep\n");
        return 0;
    }
    probe_log("PROBE3 start\n");
    probe_log_clocks("probe3_start");
    probe_log_memory("before_probe3");

    int rc = 0;
    uint32_t *img_full1 = NULL, *img_mrg1 = NULL, *img_tmp = NULL;
    P3Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));

    if (sceIoRead(fd, &g_hdr, sizeof(g_hdr)) != (int)sizeof(g_hdr) || g_hdr.magic != 0x46504547u) {
        probe_log("PROBE3 err=bad_header magic=%08x\n", (unsigned)g_hdr.magic);
        sceIoClose(fd);
        return -30;
    }
    if (g_hdr.memory == 0 || g_hdr.memory > P3_GEP_MAX || g_hdr.writes != 0) {
        probe_log("PROBE3 err=unsupported_gep mem=%u writes=%u\n", (unsigned)g_hdr.memory, (unsigned)g_hdr.writes);
        sceIoClose(fd);
        return -31;
    }
    g_guest_len = g_hdr.memory;
    g_guest_mem = (uint8_t *)malloc(g_guest_len);
    g_vram      = (uint8_t *)malloc(KZODG_VRAM_SIZE);
    g_vram_prep = (uint8_t *)malloc(KZODG_VRAM_SIZE);
    img_full1   = (uint32_t *)malloc(480u * 272u * 4u);
    img_mrg1    = (uint32_t *)malloc(480u * 272u * 4u);
    img_tmp     = (uint32_t *)malloc(480u * 272u * 4u);
    if (!g_guest_mem || !g_vram || !g_vram_prep || !img_full1 || !img_mrg1 || !img_tmp) {
        probe_log("PROBE3 err=malloc_fail mem=%u\n", (unsigned)g_guest_len);
        sceIoClose(fd);
        rc = -32;
        goto cleanup;
    }
    if (sceIoRead(fd, g_guest_mem, g_guest_len) != (int)g_guest_len) {
        sceIoClose(fd);
        rc = -33;
        goto cleanup;
    }
    sceIoClose(fd);

    /* Drop commands ge_accepts() refuses, matching ge-gxm/app/main.c. */
    uint32_t dropped = 0;
    uint32_t *list = (uint32_t *)g_guest_mem;
    for (uint32_t i = 0; i < g_hdr.words; ++i) {
        if (!ge_accepts(list[i])) { list[i] = 0; dropped++; }
    }

    int prc = kzodg_analyze_passes(list, g_hdr.words, g_hdr.address, &g_plan);
    probe_log("P3_PLAN rc=%d disp=%08x words=%u dropped=%u passes=%u main=%u effect=%u snaps=%u snap_bytes=%u stalls=%u\n",
              prc, (unsigned)g_hdr.address, (unsigned)g_hdr.words, dropped,
              g_plan.num_passes, g_plan.num_main_passes, g_plan.num_effect_passes,
              g_plan.num_snapshots, g_plan.snapshot_bytes_total, g_plan.num_stalls);
    for (uint32_t i = 0; i < g_plan.num_snapshots; ++i) {
        const KzodgSnapshot *sn = &g_plan.snapshots[i];
        probe_log("P3_SNAP i=%u pass=%u stall=%u src=%06x(s=%u) -> dst=%06x(s=%u) %ux%u bytes=%u\n",
                  i, sn->pass_idx, sn->stall_word_idx,
                  sn->src_addr, sn->src_stride, sn->dst_addr, sn->dst_stride,
                  sn->tw, sn->th, sn->dst_bytes);
    }
    if (prc < 0) { rc = -34; goto cleanup; }

    /* Build filtered guest memory copies (main_only & main_merged). */
    uint32_t extra_words = g_hdr.words + 512u;
    uint32_t tail_bytes = g_guest_len - g_hdr.words * 4u;
    uint32_t filt_cap_bytes = extra_words * 4u + tail_bytes;
    g_list_only = (uint32_t *)malloc(filt_cap_bytes);
    g_list_merged = (uint32_t *)malloc(filt_cap_bytes);
    if (!g_list_only || !g_list_merged) {
        probe_log("PROBE3 err=filter_malloc_fail bytes=%u\n", (unsigned)filt_cap_bytes);
        rc = -35;
        goto cleanup;
    }
    memset(g_list_only, 0, filt_cap_bytes);
    memset(g_list_merged, 0, filt_cap_bytes);

    /* IMPORTANT: ppplay.py embeds absolute RAM pointers into vertex/texture data
     * located at byte offset >= start (where `start = align16(words * 4)`).
     * So we copy the tail at the exact same offset ONLY if the filtered list fits,
     * otherwise we keep the tail at `g_hdr.words * 4` aligned! Actually to keep ALL
     * vertex/texture pointers 100% valid without relocating them, we MUST keep the
     * tail at the SAME byte offset inside the buffer — so only emit inside `g_hdr.words`! */
    /* Wait: our filtered list only adds at most a few dozen words if snapshots are
     * relocated; let's check if it fits inside `g_hdr.words` (it always does because
     * hundreds of effect `FBP`/`FBW`/`DRAW` words were skipped!). */
    g_list_only_words = kzodg_build_filtered_list(list, g_hdr.words, &g_plan, 1, g_list_only, g_hdr.words);
    g_list_merged_words = kzodg_build_filtered_list(list, g_hdr.words, &g_plan, 0, g_list_merged, g_hdr.words);
    if (g_list_only_words < 0 || g_list_merged_words < 0) {
        probe_log("PROBE3 err=filter_overflow only=%d merged=%d orig=%u\n",
                  g_list_only_words, g_list_merged_words, (unsigned)g_hdr.words);
        rc = -36;
        goto cleanup;
    }
    memcpy((uint8_t *)g_list_only + g_hdr.words * 4u, g_guest_mem + g_hdr.words * 4u, tail_bytes);
    memcpy((uint8_t *)g_list_merged + g_hdr.words * 4u, g_guest_mem + g_hdr.words * 4u, tail_bytes);
    probe_log("P3_LISTS orig_words=%u main_only_words=%d main_merged_words=%d\n",
              (unsigned)g_hdr.words, g_list_only_words, g_list_merged_words);

    /* 1. Preparation pass (scale=1, exact, CDRAM): capture VRAM snapshots. */
    if ((rc = p3_ctx_open(&ctx, 1, 16u * 1024u * 1024u)) < 0) goto cleanup;
    uint32_t crc_f1 = 0, nb_f1 = 0, crc_m1 = 0, nb_m1 = 0;
    rc = p3_run_once(&ctx, g_guest_mem, g_guest_len, NULL, 1u, 0, 1, 0, img_full1, &crc_f1, &nb_f1);
    if (rc < 0) { probe_log("PROBE3 err=prep_full rc=%d\n", rc); goto cleanup; }
    memcpy(g_vram_prep, g_vram, KZODG_VRAM_SIZE);
    /* Start main_only / main_merged from a clean main color & depth buffer,
     * just like full_1x (do not inherit full_1x's final drawn frame). */
    {
        uint32_t fb_bytes = g_plan.main_fb_stride * 272u * kzodg_ge_bpp(g_plan.main_fb_fmt);
        if (g_plan.main_fb_addr < KZODG_VRAM_SIZE) {
            if (fb_bytes > KZODG_VRAM_SIZE - g_plan.main_fb_addr) fb_bytes = KZODG_VRAM_SIZE - g_plan.main_fb_addr;
            memset(g_vram_prep + g_plan.main_fb_addr, 0, fb_bytes);
        }
        if (g_plan.main_zb_stride && g_plan.main_zb_addr < KZODG_VRAM_SIZE) {
            uint32_t zb_bytes = g_plan.main_zb_stride * 272u * 2u;
            if (zb_bytes > KZODG_VRAM_SIZE - g_plan.main_zb_addr) zb_bytes = KZODG_VRAM_SIZE - g_plan.main_zb_addr;
            memset(g_vram_prep + g_plan.main_zb_addr, 0, zb_bytes);
        }
    }
    for (uint32_t si = 0; si < g_plan.num_snapshots; ++si) {
        const KzodgSnapshot *sn = &g_plan.snapshots[si];
        if (g_snap_data[si]) memcpy(g_vram_prep + sn->dst_addr, g_snap_data[si], sn->dst_bytes);
    }
    probe_log("P3_PREP_FULL rc=0 crc=%08x nonblack=%u\n", (unsigned)crc_f1, nb_f1);
    if (g_gpu.dump_pixels) probe_write_pixf(0, img_full1, 480u, 272u, 480u);

    /* Verify main_merged at scale=1 (exact mode) vs full_1x. */
    rc = p3_run_once(&ctx, (uint8_t *)g_list_merged, g_guest_len, g_vram_prep, 1u, 0, 0, 0, img_mrg1, &crc_m1, &nb_m1);
    if (rc < 0) { probe_log("PROBE3 err=prep_merged rc=%d\n", rc); goto cleanup; }
    if (g_gpu.dump_pixels) probe_write_pixf(1, img_mrg1, 480u, 272u, 480u);
    {
        unsigned exact = 0, max_diff = 0;
        uint64_t sum_diff = 0;
        for (unsigned i = 0; i < 480u * 272u; ++i) {
            uint32_t a = img_full1[i], b = img_mrg1[i];
            if (a == b) exact++;
            for (int ch = 0; ch < 3; ++ch) {
                int d = (int)((a >> (ch * 8)) & 255u) - (int)((b >> (ch * 8)) & 255u);
                if (d < 0) d = -d;
                if ((unsigned)d > max_diff) max_diff = (unsigned)d;
                sum_diff += (uint64_t)d;
            }
        }
        uint32_t mean_x100 = (uint32_t)((sum_diff * 100ull) / (480ull * 272ull * 3ull));
        probe_log("P3_VERIFY_MERGED_1X scenes=%u crc=%08x nonblack=%u exact=%u/130560 max_diff=%u mean_x100=%u\n",
                  g_scene_count, (unsigned)crc_m1, nb_m1, exact, max_diff, mean_x100);
    }
    p3_ctx_close(&ctx);

    unsigned reps = g_gpu.fast_mode ? 1u : P3_MAX_REPS;
    uint32_t full_cd = 0, full_cd_main = 0, full_mn = 0, full_mn_main = 0;
    uint32_t only_cd = 0, mrg_cd = 0, only_mn = 0, mrg_mn = 0;
    uint32_t sc_mrg_cd = 0, sc_mrg_mn = 0;

    /* 3A & 3C: CDRAM 32 MiB */
    probe_log_clocks("probe3_cdram");
    if ((rc = p3_ctx_open(&ctx, 1, P3_BUF_B)) < 0) goto cleanup;
    if ((rc = p3_bench_variant(&ctx, "full_cdram", g_guest_mem, g_guest_len, NULL, reps, img_tmp, -1, &full_cd, &full_cd_main, NULL)) < 0) goto cleanup;
    if ((rc = p3_bench_variant(&ctx, "main_only_cdram", (uint8_t *)g_list_only, g_guest_len, g_vram_prep, reps, img_tmp, -1, &only_cd, NULL, NULL)) < 0) goto cleanup;
    if ((rc = p3_bench_variant(&ctx, "main_merged_cdram", (uint8_t *)g_list_merged, g_guest_len, g_vram_prep, reps, img_tmp, 2, &mrg_cd, NULL, &sc_mrg_cd)) < 0) goto cleanup;
    p3_ctx_close(&ctx);

    /* 3B & 3D: MAIN 32 MiB */
    probe_log_clocks("probe3_main");
    if ((rc = p3_ctx_open(&ctx, 0, P3_BUF_B)) < 0) goto cleanup;
    if ((rc = p3_bench_variant(&ctx, "full_main", g_guest_mem, g_guest_len, NULL, reps, img_tmp, -1, &full_mn, &full_mn_main, NULL)) < 0) goto cleanup;
    if ((rc = p3_bench_variant(&ctx, "main_only_main", (uint8_t *)g_list_only, g_guest_len, g_vram_prep, reps, img_tmp, -1, &only_mn, NULL, NULL)) < 0) goto cleanup;
    if ((rc = p3_bench_variant(&ctx, "main_merged_main", (uint8_t *)g_list_merged, g_guest_len, g_vram_prep, reps, img_tmp, -1, &mrg_mn, NULL, &sc_mrg_mn)) < 0) goto cleanup;
    p3_ctx_close(&ctx);

    probe_log("PROBE3_SUMMARY emu_only=%d full_cd_us=%u full_cd_main_us=%u full_mn_us=%u full_mn_main_us=%u "
              "only_cd_us=%u mrg_cd_us=%u mrg_cd_scenes=%u only_mn_us=%u mrg_mn_us=%u mrg_mn_scenes=%u "
              "gate_cd=%s gate_mn=%s\n",
              g_gpu.is_vita3k_build,
              full_cd, full_cd_main, full_mn, full_mn_main,
              only_cd, mrg_cd, sc_mrg_cd, only_mn, mrg_mn, sc_mrg_mn,
              p3_gate(mrg_cd), p3_gate(mrg_mn));

    rc = (sc_mrg_cd == 1 && sc_mrg_mn == 1) ? 0 : -37;

cleanup:
    p3_ctx_close(&ctx);
    for (uint32_t i = 0; i < KZODG_MAX_SNAPSHOTS; ++i) { free(g_snap_data[i]); g_snap_data[i] = NULL; }
    free(img_tmp); free(img_mrg1); free(img_full1);
    free(g_vram_prep); g_vram_prep = NULL;
    free(g_vram); g_vram = NULL;
    free(g_list_merged); g_list_merged = NULL;
    free(g_list_only); g_list_only = NULL;
    free(g_guest_mem); g_guest_mem = NULL;
    probe_log_memory("after_probe3");
    return rc;
}

/* `size` is one row; rows are `pitch` apart in the blob as well (ge-gxm app/main.c). */
static void apply_gep_writes_to_vram(const P3GepWrite *writes, uint32_t nwrites, const uint8_t *blobs, uint32_t nblobs) {
    for (uint32_t i = 0; i < nwrites; ++i) {
        const P3GepWrite *w = &writes[i];
        const uint32_t off = w->to & 0x1fffffu;
        for (uint32_t y = 0; y < w->rows; ++y) {
            const uint64_t dst = off + (uint64_t)y * w->pitch, src = w->from + (uint64_t)y * w->pitch;
            if (dst + w->size > KZODG_VRAM_SIZE || src + w->size > nblobs) break;
            memcpy(g_vram + dst, blobs + src, w->size);
        }
    }
}

static uint32_t m05_rect_crc(const uint32_t *buf, uint32_t w, uint32_t h, uint32_t stride,
                             uint32_t *copy_out, uint32_t *nonblack_out) {
    uint32_t row_crcs[544];
    uint32_t nb = 0;
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t *row = buf + y * stride;
        row_crcs[y] = probe_crc32((const uint8_t *)row, w * 4u);
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t px = row[x] & 0x00ffffffu;
            if (copy_out) copy_out[y * w + x] = px;
            if (px != 0u) nb++;
        }
    }
    if (nonblack_out) *nonblack_out = nb;
    return probe_crc32((const uint8_t *)row_crcs, h * 4u);
}

static void m05_diff_rgb(const uint32_t *a, const uint32_t *b, uint32_t count,
                         uint32_t *changed_out, uint32_t *mean_x100_out, uint32_t *max_diff_out) {
    uint32_t changed = 0, max_d = 0;
    uint64_t sum_d = 0;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t pa = a[i] & 0x00ffffffu, pb = b[i] & 0x00ffffffu;
        if (pa != pb) changed++;
        for (int ch = 0; ch < 3; ++ch) {
            int d = (int)((pa >> (ch * 8)) & 255u) - (int)((pb >> (ch * 8)) & 255u);
            if (d < 0) d = -d;
            if ((uint32_t)d > max_d) max_d = (uint32_t)d;
            sum_d += (uint64_t)d;
        }
    }
    if (changed_out) *changed_out = changed;
    if (mean_x100_out) *mean_x100_out = count ? (uint32_t)((sum_d * 100ull) / ((uint64_t)count * 3ull)) : 0u;
    if (max_diff_out) *max_diff_out = max_d;
}

static int m05_pic_check(const char *tag, SwapMode mode, uint32_t *col_ptr,
                         uint32_t w, uint32_t h, uint32_t stride,
                         const uint32_t *img_b1, uint32_t *img_tmp, int save_idx) {
    int rc = probe_swap_render_once(g_gpu.ctx, mode, 0x10u, 0);
    if (rc < 0) return rc;
    uint32_t nb = 0, mean_x100 = 0, max_d = 0;
    uint32_t crc = m05_rect_crc(col_ptr, w, h, stride, img_tmp, &nb);
    m05_diff_rgb(img_b1, img_tmp, w * h, NULL, &mean_x100, &max_d);
    probe_log("M05_PIC tag=%s mode=%s crc=%08x nonblack=%u/%u mean_x100=%u max_diff=%u\n",
              tag, probe_swap_mode_name(mode), (unsigned)crc, nb, w * h, mean_x100, max_d);
    if (save_idx >= 0) {
        int prc = probe_write_pixf_rect((uint32_t)save_idx, col_ptr, w, h, stride);
        if (prc < 0) probe_log("M05_PIC_WRITE_FAIL tag=%s idx=%d rc=%d\n", tag, save_idx, prc);
    }
    return 0;
}

static int run_m05_one_frame(const char *tag, const char *gep_path, int is_gow) {
    SceUID fd = sceIoOpen(gep_path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        probe_log("M05_FRAME tag=%s skipped reason=missing_gep\n", tag);
        return 0;
    }
    probe_set_game_clocks(); /* 333/222/222/111 matching GoW & NFS */
    probe_log("M05_FRAME tag=%s start\n", tag);
    probe_log_clocks(tag);
    probe_log_memory(tag);

    int rc = 0;
    P3GepWrite *writes = NULL;
    uint8_t *blobs = NULL;
    uint32_t *img_full1 = NULL, *img_mrg1 = NULL;
    uint32_t *img_b1 = NULL, *img_tmp = NULL;
    P3Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));

    if (sceIoRead(fd, &g_hdr, sizeof(g_hdr)) != (int)sizeof(g_hdr) || g_hdr.magic != 0x46504547u) {
        probe_log("M05_FRAME tag=%s err=bad_header magic=%08x\n", tag, (unsigned)g_hdr.magic);
        sceIoClose(fd);
        return -30;
    }
    if (g_hdr.memory == 0 || g_hdr.memory > P3_GEP_MAX) {
        probe_log("M05_FRAME tag=%s err=bad_mem mem=%u\n", tag, (unsigned)g_hdr.memory);
        sceIoClose(fd);
        return -31;
    }
    g_guest_len = g_hdr.memory;
    g_guest_mem = (uint8_t *)malloc(g_guest_len);
    g_vram      = (uint8_t *)malloc(KZODG_VRAM_SIZE);
    g_vram_prep = (uint8_t *)malloc(KZODG_VRAM_SIZE);
    img_full1   = (uint32_t *)malloc(480u * 272u * 4u);
    img_mrg1    = (uint32_t *)malloc(480u * 272u * 4u);
    if (!g_guest_mem || !g_vram || !g_vram_prep || !img_full1 || !img_mrg1) {
        probe_log("M05_FRAME tag=%s err=malloc_fail\n", tag);
        sceIoClose(fd);
        rc = -32; goto cleanup;
    }
    if (sceIoRead(fd, g_guest_mem, g_guest_len) != (int)g_guest_len) {
        sceIoClose(fd); rc = -33; goto cleanup;
    }
    if (g_hdr.writes > 0) {
        writes = (P3GepWrite *)malloc(g_hdr.writes * sizeof(P3GepWrite));
        if (!writes || sceIoRead(fd, writes, g_hdr.writes * sizeof(P3GepWrite)) != (int)(g_hdr.writes * sizeof(P3GepWrite))) {
            sceIoClose(fd); rc = -33; goto cleanup;
        }
    }
    if (g_hdr.blobs > 0) {
        blobs = (uint8_t *)malloc(g_hdr.blobs);
        if (!blobs || sceIoRead(fd, blobs, g_hdr.blobs) != (int)g_hdr.blobs) {
            sceIoClose(fd); rc = -33; goto cleanup;
        }
    }
    sceIoClose(fd);

    uint32_t *list = (uint32_t *)g_guest_mem;
    uint32_t dropped = 0;
    for (uint32_t i = 0; i < g_hdr.words; ++i) {
        if (!ge_accepts(list[i])) { list[i] = 0; dropped++; }
    }
    int prc = kzodg_analyze_passes(list, g_hdr.words, g_hdr.address, &g_plan);
    probe_log("M05_PLAN tag=%s rc=%d disp=%08x words=%u writes=%u blobs=%u dropped=%u passes=%u main=%u effect=%u snaps=%u\n",
              tag, prc, (unsigned)g_hdr.address, (unsigned)g_hdr.words, (unsigned)g_hdr.writes,
              (unsigned)g_hdr.blobs, dropped, g_plan.num_passes, g_plan.num_main_passes,
              g_plan.num_effect_passes, g_plan.num_snapshots);
    if (prc < 0) { rc = -34; goto cleanup; }

    uint32_t tail_bytes = g_guest_len - g_hdr.words * 4u;
    g_list_merged = (uint32_t *)malloc(g_guest_len);
    if (!g_list_merged) { rc = -35; goto cleanup; }
    memset(g_list_merged, 0, g_guest_len);
    g_list_merged_words = kzodg_build_filtered_list(list, g_hdr.words, &g_plan, 0, g_list_merged, g_hdr.words);
    if (g_list_merged_words < 0) {
        probe_log("M05_FRAME tag=%s err=filter_overflow merged=%d orig=%u\n", tag, g_list_merged_words, (unsigned)g_hdr.words);
        rc = -36; goto cleanup;
    }
    memcpy((uint8_t *)g_list_merged + g_hdr.words * 4u, g_guest_mem + g_hdr.words * 4u, tail_bytes);

    /* 1. Prep at scale=1 (exact, CDRAM) to capture VRAM snapshots + verify 1x merge. */
    if ((rc = p3_ctx_open(&ctx, 1, 16u * 1024u * 1024u)) < 0) goto cleanup;
    uint8_t *init_vram = NULL;
    if (g_hdr.writes > 0 && writes && blobs) {
        memset(g_vram, 0, KZODG_VRAM_SIZE);
        apply_gep_writes_to_vram(writes, g_hdr.writes, blobs, g_hdr.blobs);
        memcpy(g_vram_prep, g_vram, KZODG_VRAM_SIZE);
        init_vram = g_vram_prep;
    }
    uint32_t crc_f1 = 0, nb_f1 = 0, crc_m1 = 0, nb_m1 = 0;
    rc = p3_run_once(&ctx, g_guest_mem, g_guest_len, init_vram, 1u, 0, 1, 0, img_full1, &crc_f1, &nb_f1);
    if (rc < 0) { probe_log("M05_FRAME tag=%s err=prep_full rc=%d\n", tag, rc); goto cleanup; }
    memcpy(g_vram_prep, g_vram, KZODG_VRAM_SIZE);
    {
        uint32_t fb_bytes = g_plan.main_fb_stride * 272u * kzodg_ge_bpp(g_plan.main_fb_fmt);
        if (g_plan.main_fb_addr < KZODG_VRAM_SIZE) {
            if (fb_bytes > KZODG_VRAM_SIZE - g_plan.main_fb_addr) fb_bytes = KZODG_VRAM_SIZE - g_plan.main_fb_addr;
            memset(g_vram_prep + g_plan.main_fb_addr, 0, fb_bytes);
        }
        if (g_plan.main_zb_stride && g_plan.main_zb_addr < KZODG_VRAM_SIZE) {
            uint32_t zb_bytes = g_plan.main_zb_stride * 272u * 2u;
            if (zb_bytes > KZODG_VRAM_SIZE - g_plan.main_zb_addr) zb_bytes = KZODG_VRAM_SIZE - g_plan.main_zb_addr;
            memset(g_vram_prep + g_plan.main_zb_addr, 0, zb_bytes);
        }
    }
    if (g_hdr.writes > 0 && writes && blobs) {
        memcpy(g_vram, g_vram_prep, KZODG_VRAM_SIZE);
        apply_gep_writes_to_vram(writes, g_hdr.writes, blobs, g_hdr.blobs);
        memcpy(g_vram_prep, g_vram, KZODG_VRAM_SIZE);
    }
    for (uint32_t si = 0; si < g_plan.num_snapshots; ++si) {
        const KzodgSnapshot *sn = &g_plan.snapshots[si];
        if (g_snap_data[si]) memcpy(g_vram_prep + sn->dst_addr, g_snap_data[si], sn->dst_bytes);
    }
    rc = p3_run_once(&ctx, (uint8_t *)g_list_merged, g_guest_len, g_vram_prep, 1u, 0, 0, 0, img_mrg1, &crc_m1, &nb_m1);
    if (rc < 0) { probe_log("M05_FRAME tag=%s err=prep_merged rc=%d\n", tag, rc); goto cleanup; }
    {
        unsigned exact = 0, max_diff = 0;
        for (unsigned i = 0; i < 480u * 272u; ++i) {
            uint32_t a = img_full1[i], b = img_mrg1[i];
            if (a == b) exact++;
            for (int ch = 0; ch < 3; ++ch) {
                int d = (int)((a >> (ch * 8)) & 255u) - (int)((b >> (ch * 8)) & 255u);
                if (d < 0) d = -d;
                if ((unsigned)d > max_diff) max_diff = (unsigned)d;
            }
        }
        probe_log("M05_VERIFY_1X tag=%s scenes=%u crc_f=%08x crc_m=%08x exact=%u/130560 max_diff=%u\n",
                  tag, g_scene_count, (unsigned)crc_f1, (unsigned)crc_m1, exact, max_diff);
    }
    p3_ctx_close(&ctx);

    /* 2. Open MAIN 32 MiB P3Ctx, record 1 live main_merged scene (scale=2, quick). */
    if ((rc = p3_ctx_open(&ctx, 0, P3_BUF_B)) < 0) goto cleanup;
    probe_swap_rec_begin();
    uint32_t live_crc = 0, live_nb = 0;
    rc = p3_run_once(&ctx, (uint8_t *)g_list_merged, g_guest_len, g_vram_prep, 2u, 1, 0, 1, NULL, &live_crc, &live_nb);
    if (rc < 0) {
        probe_swap_rec_free();
        probe_log("M05_FRAME tag=%s err=live_rec rc=%d\n", tag, rc);
        goto cleanup;
    }
    SwapCounts sc;
    rc = probe_swap_rec_end(&sc);
    if (rc < 0) goto cleanup;
    probe_log("M05_CATS tag=%s scenes=%u draws=%u helper=%u fallback=%u plain=%u tex=%u fog=%u atest=%u fog_atest=%u p10_s8d24=%u fbread_other=%u\n",
              tag, g_scene_count, sc.draws, sc.n_helper, sc.n_fallback, sc.n_plain, sc.n_tex, sc.n_fog,
              sc.n_atest, sc.n_fog_atest, sc.n_p10_s8d24, sc.n_fbread_other);
    if (g_scene_count != 1) {
        probe_log("M05_FRAME tag=%s err=not_single_scene scenes=%u\n", tag, g_scene_count);
        rc = -38; goto cleanup;
    }

    /* Grab pointer & dims of the live 960x544 color buffer for B1 CRC check & picture checks. */
    const void *live_ptr = NULL;
    uint32_t live_w = 0, live_h = 0, live_stride = 0;
    uint32_t *col_ptr = NULL;
    uint32_t live_buf_crc = 0;
    sceGxmFinish(g_gpu.ctx);
    if (ge_gxm_present_surface(ctx.backend, g_hdr.address, &live_ptr, &live_w, &live_h, &live_stride) == 0 &&
        live_ptr && live_w > 0 && live_h > 0 && live_h <= 544u && live_stride >= live_w) {
        col_ptr = (uint32_t *)live_ptr;
        live_buf_crc = m05_rect_crc(col_ptr, live_w, live_h, live_stride, NULL, NULL);
        img_b1  = (uint32_t *)malloc(live_w * live_h * 4u);
        img_tmp = (uint32_t *)malloc(live_w * live_h * 4u);
        if (!img_b1 || !img_tmp) { rc = -32; goto cleanup; }
    }

    /* Allocate dedicated S8D24 surface in main memory for B4/B5 before timing. */
    if ((rc = probe_swap_setup_s8d24(live_h ? live_h : 544u)) < 0) {
        probe_log("M05_FRAME tag=%s err=s8d24_setup rc=%d\n", tag, rc);
        goto cleanup;
    }

    unsigned reps = g_gpu.fast_mode ? 2u : 30u;
    unsigned b2b_n = g_gpu.fast_mode ? 8u : 60u;
    unsigned b2b_ahead = (sc.draws > 2000u) ? 2u : 4u;

    uint32_t b1_crc = 0;
    if ((rc = probe_swap_replay_single(tag, g_gpu.ctx, SWAP_B1_BASE, reps, col_ptr, live_w, live_h, live_stride, &b1_crc, NULL)) < 0) goto cleanup;
    int crc_match = col_ptr ? (b1_crc == live_buf_crc) : 1;
    probe_log("M05_CRC_CHECK tag=%s w=%u h=%u stride=%u live=%08x b1=%08x crc_match=%d\n",
              tag, live_w, live_h, live_stride, (unsigned)live_buf_crc, (unsigned)b1_crc, crc_match);
    if (col_ptr) {
        uint32_t b1_nb = 0;
        uint32_t pcrc = m05_rect_crc(col_ptr, live_w, live_h, live_stride, img_b1, &b1_nb);
        probe_log("M05_PIC tag=%s mode=B1_base crc=%08x nonblack=%u/%u mean_x100=0 max_diff=0\n",
                  tag, (unsigned)pcrc, b1_nb, live_w * live_h);
        int prc = probe_write_pixf_rect(is_gow ? 0u : 10u, col_ptr, live_w, live_h, live_stride);
        if (prc < 0) probe_log("M05_PIC_WRITE_FAIL tag=%s idx=%u rc=%d\n", tag, is_gow ? 0u : 10u, prc);
    }
    if ((rc = probe_swap_replay_b2b(tag, g_gpu.ctx, SWAP_B1_BASE, b2b_n, b2b_ahead)) < 0) goto cleanup;

    if (is_gow) {
        if ((rc = probe_swap_replay_single(tag, g_gpu.ctx, SWAP_B2_NO_FRAG, reps, NULL, 0, 0, 0, NULL, NULL)) < 0) goto cleanup;
        if ((rc = probe_swap_replay_single(tag, g_gpu.ctx, SWAP_B3_FLAT, reps, NULL, 0, 0, 0, NULL, NULL)) < 0) goto cleanup;
        if (col_ptr && (rc = m05_pic_check(tag, SWAP_B3_FLAT, col_ptr, live_w, live_h, live_stride, img_b1, img_tmp, -1)) < 0) goto cleanup;
    }

    if (sc.n_p10_s8d24 > 0 && col_ptr) {
        /* Untimed hardware S8D24 stencil proof: P10 ref=0x10 must change pixels, ref=0x20 must not. */
        uint32_t changed_20 = 0, changed_10 = 0;
        if ((rc = probe_swap_render_once(g_gpu.ctx, SWAP_B4_LOWER, 0x10u, 1)) < 0) goto cleanup;
        uint32_t crc_nop10 = m05_rect_crc(col_ptr, live_w, live_h, live_stride, img_tmp, NULL);
        if ((rc = probe_swap_render_once(g_gpu.ctx, SWAP_B4_LOWER, 0x20u, 0)) < 0) goto cleanup;
        uint32_t crc_20 = m05_rect_crc(col_ptr, live_w, live_h, live_stride, NULL, NULL);
        for (uint32_t y = 0; y < live_h; ++y)
            for (uint32_t x = 0; x < live_w; ++x)
                if ((col_ptr[y * live_stride + x] & 0x00ffffffu) != img_tmp[y * live_w + x]) changed_20++;
        if ((rc = probe_swap_render_once(g_gpu.ctx, SWAP_B4_LOWER, 0x10u, 0)) < 0) goto cleanup;
        uint32_t crc_10 = m05_rect_crc(col_ptr, live_w, live_h, live_stride, NULL, NULL);
        for (uint32_t y = 0; y < live_h; ++y)
            for (uint32_t x = 0; x < live_w; ++x)
                if ((col_ptr[y * live_stride + x] & 0x00ffffffu) != img_tmp[y * live_w + x]) changed_10++;
        int st_pass = (changed_20 == 0u && changed_10 > 0u && crc_20 == crc_nop10 && crc_10 != crc_20);
        probe_log("M05_STENCIL_PROOF tag=%s pass=%d status=%s crc_nop10=%08x crc_0x20=%08x changed_0x20=%u crc_0x10=%08x changed_0x10=%u\n",
                  tag, st_pass, st_pass ? "VALID" : "INVALID",
                  (unsigned)crc_nop10, (unsigned)crc_20, changed_20, (unsigned)crc_10, changed_10);
        if (!st_pass) {
            probe_log("M05_INVALID tag=%s modes=B4,B5 reason=stencil_proof_failed\n", tag);
            rc = -39;
            goto cleanup;
        }
    }

    if ((rc = probe_swap_replay_single(tag, g_gpu.ctx, SWAP_B4_LOWER, reps, NULL, 0, 0, 0, NULL, NULL)) < 0) goto cleanup;
    if (col_ptr && (rc = m05_pic_check(tag, SWAP_B4_LOWER, col_ptr, live_w, live_h, live_stride, img_b1, img_tmp, is_gow ? 1 : 11)) < 0) goto cleanup;
    if ((rc = probe_swap_replay_b2b(tag, g_gpu.ctx, SWAP_B4_LOWER, b2b_n, b2b_ahead)) < 0) goto cleanup;

    if ((rc = probe_swap_replay_single(tag, g_gpu.ctx, SWAP_B5_REALISTIC, reps, NULL, 0, 0, 0, NULL, NULL)) < 0) goto cleanup;
    if (col_ptr && (rc = m05_pic_check(tag, SWAP_B5_REALISTIC, col_ptr, live_w, live_h, live_stride, img_b1, img_tmp, is_gow ? 2 : 12)) < 0) goto cleanup;
    if ((rc = probe_swap_replay_b2b(tag, g_gpu.ctx, SWAP_B5_REALISTIC, b2b_n, b2b_ahead)) < 0) goto cleanup;

    if (is_gow) {
        /* Repeat ONLY baseline (B1) at 444/222/222/166 for comparison with M0 Run 1b. */
        probe_set_max_clocks();
        probe_log_clocks("gow_b1_444");
        if ((rc = probe_swap_replay_single("gow_444", g_gpu.ctx, SWAP_B1_BASE, reps, NULL, 0, 0, 0, NULL, NULL)) < 0) goto cleanup;
        if ((rc = probe_swap_replay_b2b("gow_444", g_gpu.ctx, SWAP_B1_BASE, b2b_n, b2b_ahead)) < 0) goto cleanup;
        probe_set_game_clocks();
    }

    probe_log("M05_FRAME tag=%s done rc=0\n", tag);

cleanup:
    probe_swap_rec_free();
    p3_ctx_close(&ctx);
    for (uint32_t i = 0; i < KZODG_MAX_SNAPSHOTS; ++i) { free(g_snap_data[i]); g_snap_data[i] = NULL; }
    free(blobs); free(writes);
    free(img_tmp); free(img_b1);
    free(img_mrg1); free(img_full1);
    free(g_vram_prep); g_vram_prep = NULL;
    free(g_vram); g_vram = NULL;
    free(g_list_merged); g_list_merged = NULL;
    free(g_guest_mem); g_guest_mem = NULL;
    probe_log_memory("after_m05_frame");
    return rc;
}

int run_probe_m05_bc(void) {
    sceIoRemove(PROBE_PIXELS_PATH);
    int rc_gow = run_m05_one_frame("gow", PROBE_GEP_PATH, 1);
    int rc_nfs = run_m05_one_frame("nfs", PROBE_NFS_GEP_PATH, 0);
    probe_log("M05BC_SUMMARY rc_gow=%d rc_nfs=%d\n", rc_gow, rc_nfs);
    return rc_gow ? rc_gow : rc_nfs;
}

/* `base` numbers the frame's pictures: B1, B5, B6, B7. */
static int run_m06_one_frame(const char *tag, const char *path, uint32_t base, int is_gow) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        probe_log("M06_GPU tag=%s skipped reason=missing_gep\n", tag);
        return 0;
    }
    probe_set_game_clocks(); /* 333/222/222/111 matching GoW */
    probe_log("M06_GPU tag=%s start\n", tag);
    probe_log_clocks("m06_gpu_start");
    probe_log_memory("m06_gpu_start");

    int rc = 0;
    P3GepWrite *writes = NULL;
    uint8_t *blobs = NULL, *init_vram = NULL;
    uint32_t *img_full1 = NULL, *img_mrg1 = NULL;
    uint32_t *img_b1 = NULL, *img_tmp = NULL;
    P3Ctx ctx;
    memset(&ctx, 0, sizeof(ctx));

    if (sceIoRead(fd, &g_hdr, sizeof(g_hdr)) != (int)sizeof(g_hdr) || g_hdr.magic != 0x46504547u) {
        probe_log("M06_GPU err=bad_header magic=%08x\n", (unsigned)g_hdr.magic);
        sceIoClose(fd);
        return -30;
    }
    if (g_hdr.memory == 0 || g_hdr.memory > P3_GEP_MAX) {
        probe_log("M06_GPU err=unsupported_gep mem=%u writes=%u\n", (unsigned)g_hdr.memory, (unsigned)g_hdr.writes);
        sceIoClose(fd);
        return -31;
    }
    g_guest_len = g_hdr.memory;
    g_guest_mem = (uint8_t *)malloc(g_guest_len);
    g_vram      = (uint8_t *)malloc(KZODG_VRAM_SIZE);
    g_vram_prep = (uint8_t *)malloc(KZODG_VRAM_SIZE);
    img_full1   = (uint32_t *)malloc(480u * 272u * 4u);
    img_mrg1    = (uint32_t *)malloc(480u * 272u * 4u);
    if (!g_guest_mem || !g_vram || !g_vram_prep || !img_full1 || !img_mrg1) {
        probe_log("M06_GPU err=malloc_fail\n");
        sceIoClose(fd);
        rc = -32; goto cleanup;
    }
    if (sceIoRead(fd, g_guest_mem, g_guest_len) != (int)g_guest_len) {
        sceIoClose(fd); rc = -33; goto cleanup;
    }
    if (g_hdr.writes) {
        const uint32_t bytes = g_hdr.writes * (uint32_t)sizeof *writes;
        writes = g_hdr.writes <= 65536u && g_hdr.blobs <= P3_GEP_MAX ? (P3GepWrite *)malloc(bytes) : NULL;
        blobs = writes ? (uint8_t *)malloc(g_hdr.blobs + 1u) : NULL;
        if (!blobs || sceIoRead(fd, writes, bytes) != (int)bytes || sceIoRead(fd, blobs, g_hdr.blobs) != (int)g_hdr.blobs) {
            sceIoClose(fd); rc = -33; goto cleanup;
        }
    }
    sceIoClose(fd);

    uint32_t *list = (uint32_t *)g_guest_mem;
    uint32_t dropped = 0;
    for (uint32_t i = 0; i < g_hdr.words; ++i) {
        if (!ge_accepts(list[i])) { list[i] = 0; dropped++; }
    }
    int prc = kzodg_analyze_passes(list, g_hdr.words, g_hdr.address, &g_plan);
    probe_log("M05_PLAN tag=%s rc=%d disp=%08x words=%u dropped=%u passes=%u main=%u effect=%u snaps=%u\n",
              tag, prc, (unsigned)g_hdr.address, (unsigned)g_hdr.words, dropped,
              g_plan.num_passes, g_plan.num_main_passes, g_plan.num_effect_passes, g_plan.num_snapshots);
    if (prc < 0) { rc = -34; goto cleanup; }

    uint32_t tail_bytes = g_guest_len - g_hdr.words * 4u;
    g_list_merged = (uint32_t *)malloc(g_guest_len);
    if (!g_list_merged) { rc = -35; goto cleanup; }
    memset(g_list_merged, 0, g_guest_len);
    g_list_merged_words = kzodg_build_filtered_list(list, g_hdr.words, &g_plan, 0, g_list_merged, g_hdr.words);
    if (g_list_merged_words < 0) { rc = -36; goto cleanup; }
    memcpy((uint8_t *)g_list_merged + g_hdr.words * 4u, g_guest_mem + g_hdr.words * 4u, tail_bytes);

    /* 1. Prep at scale=1 (exact, CDRAM) to capture VRAM snapshots + verify 1x merge. */
    if ((rc = p3_ctx_open(&ctx, 1, 16u * 1024u * 1024u)) < 0) goto cleanup;
    if (g_hdr.writes) {
        memset(g_vram, 0, KZODG_VRAM_SIZE);
        apply_gep_writes_to_vram(writes, g_hdr.writes, blobs, g_hdr.blobs);
        memcpy(g_vram_prep, g_vram, KZODG_VRAM_SIZE);
        init_vram = g_vram_prep;
    }
    uint32_t crc_f1 = 0, nb_f1 = 0, crc_m1 = 0, nb_m1 = 0;
    rc = p3_run_once(&ctx, g_guest_mem, g_guest_len, init_vram, 1u, 0, 1, 0, img_full1, &crc_f1, &nb_f1);
    if (rc < 0) { probe_log("M06_GPU err=prep_full rc=%d\n", rc); goto cleanup; }
    memcpy(g_vram_prep, g_vram, KZODG_VRAM_SIZE);
    {
        uint32_t fb_bytes = g_plan.main_fb_stride * 272u * kzodg_ge_bpp(g_plan.main_fb_fmt);
        if (g_plan.main_fb_addr < KZODG_VRAM_SIZE) {
            if (fb_bytes > KZODG_VRAM_SIZE - g_plan.main_fb_addr) fb_bytes = KZODG_VRAM_SIZE - g_plan.main_fb_addr;
            memset(g_vram_prep + g_plan.main_fb_addr, 0, fb_bytes);
        }
        if (g_plan.main_zb_stride && g_plan.main_zb_addr < KZODG_VRAM_SIZE) {
            uint32_t zb_bytes = g_plan.main_zb_stride * 272u * 2u;
            if (zb_bytes > KZODG_VRAM_SIZE - g_plan.main_zb_addr) zb_bytes = KZODG_VRAM_SIZE - g_plan.main_zb_addr;
            memset(g_vram_prep + g_plan.main_zb_addr, 0, zb_bytes);
        }
    }
    if (g_hdr.writes) {
        memcpy(g_vram, g_vram_prep, KZODG_VRAM_SIZE);
        apply_gep_writes_to_vram(writes, g_hdr.writes, blobs, g_hdr.blobs);
        memcpy(g_vram_prep, g_vram, KZODG_VRAM_SIZE);
    }
    for (uint32_t si = 0; si < g_plan.num_snapshots; ++si) {
        const KzodgSnapshot *sn = &g_plan.snapshots[si];
        if (g_snap_data[si]) memcpy(g_vram_prep + sn->dst_addr, g_snap_data[si], sn->dst_bytes);
    }
    rc = p3_run_once(&ctx, (uint8_t *)g_list_merged, g_guest_len, g_vram_prep, 1u, 0, 0, 0, img_mrg1, &crc_m1, &nb_m1);
    if (rc < 0) { probe_log("M06_GPU err=prep_merged rc=%d\n", rc); goto cleanup; }
    {
        unsigned exact = 0, max_diff = 0;
        for (unsigned i = 0; i < 480u * 272u; ++i) {
            uint32_t a = img_full1[i], b = img_mrg1[i];
            if (a == b) exact++;
            for (int ch = 0; ch < 3; ++ch) {
                int d = (int)((a >> (ch * 8)) & 255u) - (int)((b >> (ch * 8)) & 255u);
                if (d < 0) d = -d;
                if ((unsigned)d > max_diff) max_diff = (unsigned)d;
            }
        }
        probe_log("M05_VERIFY_1X tag=%s scenes=%u crc_f=%08x crc_m=%08x exact=%u/130560 max_diff=%u\n",
                  tag, g_scene_count, (unsigned)crc_f1, (unsigned)crc_m1, exact, max_diff);
    }
#ifdef PROBE_ONLY_PREPARE
    /* For the renderer's replay app (kzodg/renderer): the main picture's list, video memory as
     * the effects left it, and the whole frame at the PSP's size to compare with. PC only. */
    {
        P3GepHeader kzm = g_hdr;
        kzm.magic = 0x314d5a4bu; /* "KZM1" */
        SceUID to = sceIoOpen(is_gow ? "ux0:data/kzodg0001_gow.kzm" : "ux0:data/kzodg0001_nfs.kzm", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        const struct { const void *from; uint32_t bytes; } parts[] = {
            { &kzm, sizeof kzm }, { g_list_merged, g_guest_len }, { writes, g_hdr.writes * (uint32_t)sizeof *writes },
            { blobs, g_hdr.blobs }, { g_vram_prep, KZODG_VRAM_SIZE }, { img_full1, 480u * 272u * 4u },
        };
        int ok = to >= 0;
        for (unsigned i = 0; ok && i < sizeof parts / sizeof parts[0]; ++i)
            ok = !parts[i].bytes || sceIoWrite(to, parts[i].from, parts[i].bytes) == (int)parts[i].bytes;
        if (to >= 0) sceIoClose(to);
        probe_log("PREPARED tag=%s ok=%d\n", tag, ok);
        rc = ok ? 0 : -39;
        goto cleanup;
    }
#endif
    p3_ctx_close(&ctx);

    /* 2. Open MAIN 32 MiB P3Ctx, record 1 live main_merged scene (scale=2, quick). */
    if ((rc = p3_ctx_open(&ctx, 0, P3_BUF_B)) < 0) goto cleanup;
    probe_swap_rec_begin();
    uint32_t live_crc = 0, live_nb = 0;
    rc = p3_run_once(&ctx, (uint8_t *)g_list_merged, g_guest_len, g_vram_prep, 2u, 1, 0, 1, NULL, &live_crc, &live_nb);
    if (rc < 0) {
        probe_swap_rec_free();
        probe_log("M06_GPU err=live_rec rc=%d\n", rc);
        goto cleanup;
    }
    SwapCounts sc;
    rc = probe_swap_rec_end(&sc);
    if (rc < 0) goto cleanup;
    probe_log("M05_CATS tag=%s scenes=%u draws=%u helper=%u fallback=%u plain=%u tex=%u fog=%u atest=%u fog_atest=%u p10_s8d24=%u fbread_other=%u\n",
              tag, g_scene_count, sc.draws, sc.n_helper, sc.n_fallback, sc.n_plain, sc.n_tex, sc.n_fog,
              sc.n_atest, sc.n_fog_atest, sc.n_p10_s8d24, sc.n_fbread_other);
    if (g_scene_count != 1) {
        probe_log("M06_GPU err=not_single_scene scenes=%u\n", g_scene_count);
        rc = -38; goto cleanup;
    }

    const void *live_ptr = NULL;
    uint32_t live_w = 0, live_h = 0, live_stride = 0;
    uint32_t *col_ptr = NULL;
    uint32_t live_buf_crc = 0;
    sceGxmFinish(g_gpu.ctx);
    if (ge_gxm_present_surface(ctx.backend, g_hdr.address, &live_ptr, &live_w, &live_h, &live_stride) == 0 &&
        live_ptr && live_w > 0 && live_h > 0 && live_h <= 544u && live_stride >= live_w) {
        col_ptr = (uint32_t *)live_ptr;
        live_buf_crc = m05_rect_crc(col_ptr, live_w, live_h, live_stride, NULL, NULL);
        img_b1  = (uint32_t *)malloc(live_w * live_h * 4u);
        img_tmp = (uint32_t *)malloc(live_w * live_h * 4u);
        if (!img_b1 || !img_tmp) { rc = -32; goto cleanup; }
    }

    if ((rc = probe_swap_setup_s8d24(live_h ? live_h : 544u)) < 0) {
        probe_log("M06_GPU err=s8d24_setup rc=%d\n", rc);
        goto cleanup;
    }

    unsigned reps = g_gpu.fast_mode ? 2u : 30u;
    unsigned b2b_n = g_gpu.fast_mode ? 8u : 60u;
    unsigned b2b_ahead = 2u;

    /* B1 reference CRC + picture */
    uint32_t b1_crc = 0;
    if ((rc = probe_swap_replay_single(tag, g_gpu.ctx, SWAP_B1_BASE, g_gpu.fast_mode ? 1u : 5u,
                                       col_ptr, live_w, live_h, live_stride, &b1_crc, NULL)) < 0) goto cleanup;
    int crc_match = col_ptr ? (b1_crc == live_buf_crc) : 1;
    probe_log("M05_CRC_CHECK tag=%s w=%u h=%u stride=%u live=%08x b1=%08x crc_match=%d\n",
              tag, live_w, live_h, live_stride, (unsigned)live_buf_crc, (unsigned)b1_crc, crc_match);
    if (col_ptr) {
        uint32_t b1_nb = 0;
        uint32_t pcrc = m05_rect_crc(col_ptr, live_w, live_h, live_stride, img_b1, &b1_nb);
        probe_log("M05_PIC tag=%s mode=B1_base crc=%08x nonblack=%u/%u mean_x100=0 max_diff=0\n",
                  tag, (unsigned)pcrc, b1_nb, live_w * live_h);
        int prc = probe_write_pixf_rect(base, col_ptr, live_w, live_h, live_stride);
        if (prc < 0) probe_log("M05_PIC_WRITE_FAIL tag=%s idx=%u rc=%d\n", tag, (unsigned)base, prc);
    }

    /* Hardware S8D24 stencil proof on M06_B6 (real P08 stencil writes + P10 EQUAL 0x10). */
    if (sc.n_p10_s8d24 > 0 && col_ptr) {
        uint32_t changed_20 = 0, changed_10 = 0;
        if ((rc = probe_swap_render_once(g_gpu.ctx, SWAP_M06_B6, 0x10u, 1)) < 0) goto cleanup;
        uint32_t crc_nop10 = m05_rect_crc(col_ptr, live_w, live_h, live_stride, img_tmp, NULL);
        if ((rc = probe_swap_render_once(g_gpu.ctx, SWAP_M06_B6, 0x20u, 0)) < 0) goto cleanup;
        uint32_t crc_20 = m05_rect_crc(col_ptr, live_w, live_h, live_stride, NULL, NULL);
        for (uint32_t y = 0; y < live_h; ++y)
            for (uint32_t x = 0; x < live_w; ++x)
                if ((col_ptr[y * live_stride + x] & 0x00ffffffu) != img_tmp[y * live_w + x]) changed_20++;
        if ((rc = probe_swap_render_once(g_gpu.ctx, SWAP_M06_B6, 0x10u, 0)) < 0) goto cleanup;
        uint32_t crc_10 = m05_rect_crc(col_ptr, live_w, live_h, live_stride, NULL, NULL);
        for (uint32_t y = 0; y < live_h; ++y)
            for (uint32_t x = 0; x < live_w; ++x)
                if ((col_ptr[y * live_stride + x] & 0x00ffffffu) != img_tmp[y * live_w + x]) changed_10++;
        int st_pass = (changed_20 == 0u && changed_10 > 0u && crc_20 == crc_nop10 && crc_10 != crc_20);
        probe_log("M05_STENCIL_PROOF tag=%s mode=M06_B6 pass=%d status=%s crc_nop10=%08x crc_0x20=%08x changed_0x20=%u crc_0x10=%08x changed_0x10=%u\n",
                  tag, st_pass, st_pass ? "VALID" : "INVALID",
                  (unsigned)crc_nop10, (unsigned)crc_20, changed_20, (unsigned)crc_10, changed_10);
        if (!st_pass) {
            probe_log("M05_INVALID tag=%s modes=M06_B6 reason=stencil_proof_failed\n", tag);
            rc = -39;
            goto cleanup;
        }
    }

    /* Part A modes: B5 ref, B5 nostore, B5 noprecise, vxfog (COST ONLY), B6 */
    static const struct {
        SwapMode mode;
        int pic_idx;
    } k_modes[] = {
        { SWAP_B5_REALISTIC,     1 },
        { SWAP_M06_B5_NOSTORE,  -1 },
        { SWAP_M06_B5_NOPRECISE,-1 },
        { SWAP_M06_VXFOG,       -1 },
        { SWAP_M06_B6,           2 },
        { SWAP_M07_B7,           3 },
    };
    for (unsigned mi = 0; mi < sizeof k_modes / sizeof k_modes[0]; ++mi) {
        SwapMode m = k_modes[mi].mode;
        if (!is_gow && m != SWAP_B5_REALISTIC && m != SWAP_M06_B6 && m != SWAP_M07_B7) continue;
        if ((rc = probe_swap_replay_single(tag, g_gpu.ctx, m, reps, NULL, 0, 0, 0, NULL, NULL)) < 0) goto cleanup;
        if (col_ptr && k_modes[mi].pic_idx >= 0) {
            if ((rc = m05_pic_check(tag, m, col_ptr, live_w, live_h, live_stride, img_b1, img_tmp, (int)base + k_modes[mi].pic_idx)) < 0) goto cleanup;
        }
        if ((rc = probe_swap_replay_b2b(tag, g_gpu.ctx, m, b2b_n, b2b_ahead)) < 0) goto cleanup;
        /* M0.5 allowed four pictures ahead: the same here, to compare within one run. */
        if (is_gow && m != SWAP_M06_B5_NOSTORE && m != SWAP_M06_B5_NOPRECISE && m != SWAP_M06_VXFOG
            && (rc = probe_swap_replay_b2b("gow_ahead4", g_gpu.ctx, m, b2b_n, 4u)) < 0) goto cleanup;
    }

    /* Part B5: CPU time for issuing B6 draws + uniform copy breakdown */
    unsigned b5_reps = g_gpu.fast_mode ? 3u : 30u;
    if (is_gow && (rc = probe_swap_bench_cpu_b5(g_gpu.ctx, b5_reps)) < 0) goto cleanup;

    probe_log("M06_GPU tag=%s done rc=0\n", tag);

cleanup:
    probe_swap_rec_free();
    p3_ctx_close(&ctx);
    for (uint32_t i = 0; i < KZODG_MAX_SNAPSHOTS; ++i) { free(g_snap_data[i]); g_snap_data[i] = NULL; }
    free(blobs); free(writes);
    free(img_tmp); free(img_b1);
    free(img_mrg1); free(img_full1);
    free(g_vram_prep); g_vram_prep = NULL;
    free(g_vram); g_vram = NULL;
    free(g_list_merged); g_list_merged = NULL;
    free(g_guest_mem); g_guest_mem = NULL;
    probe_log_memory("after_m06_gpu");
    return rc;
}

int run_probe_m06_gpu(void) {
    sceIoRemove(PROBE_PIXELS_PATH);
    const int gow = run_m06_one_frame("gow", PROBE_GEP_PATH, 0u, 1);
    const int nfs = run_m06_one_frame("nfs", PROBE_NFS_GEP_PATH, 10u, 0);
    return gow ? gow : nfs;
}
