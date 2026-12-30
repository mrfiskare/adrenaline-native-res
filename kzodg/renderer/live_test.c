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

static int live(const char *tag, uint32_t picture) {
    ProbeBlock surfaces = { 0 }, slots = { 0 };
    uint32_t bytes[3];
    int rc;
    kz_live_bytes(&bytes[0], &bytes[1], &bytes[2]);
    uint8_t *const cached = memalign(64, bytes[2]);
    if (!cached) return -20;
    if ((rc = probe_alloc_block("live-surfaces", bytes[0], PROBE_MEM_MAIN_RW, &surfaces, NULL)) != 0) return rc;
    if ((rc = probe_alloc_block("live-slots", bytes[1], PROBE_MEM_MAIN_RW, &slots, NULL)) != 0) return rc;
    probe_log("LIVE tag=%s surfaces=%u slots=%u cached=%u\n", tag, (unsigned)bytes[0], (unsigned)bytes[1], (unsigned)bytes[2]);
    const KzLiveMemory m = { S.ram.ptr, S.h.memory, S.vram, surfaces.ptr, slots.ptr, cached, sceGxmGetNotificationRegion() + 20, NULL };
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
        probe_log("LIVE_FRAME tag=%s frame=%u rc=%d number=%u bad_lists=%u dropped=%u overflowed=%u words=%u groups=%u draws=%u skipped=%u missing=%04x indices=%u pool=%u corners=%u uniforms=%u kept=%u sources=%u lost=%u full=%u gathered=%u us_walk=%u passes=%u texels=%u mains=%u deep=%u us_gpu=%u\n", tag, (unsigned)f, rc, (unsigned)number,
            (unsigned)n.bad_lists, (unsigned)n.dropped, (unsigned)n.overflowed, (unsigned)n.words, (unsigned)n.groups, (unsigned)n.draws, (unsigned)n.skipped, (unsigned)n.missing, (unsigned)n.indices, (unsigned)n.pool, (unsigned)n.corners, (unsigned)n.uniforms,
            (unsigned)n.kept, (unsigned)n.sources, (unsigned)n.lost, (unsigned)n.full, (unsigned)n.gathered, (unsigned)n.us_walk, (unsigned)n.passes, (unsigned)n.texels, (unsigned)n.mains, (unsigned)n.deep, (unsigned)n.us_gpu);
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
    int rc = probe_gpu_init();
    memset(&S, 0, sizeof S);
    if (!rc) rc = load("ux0:data/kzodg0001_gow.kzm");
    if (!rc) rc = open_all();
    if (!rc) {
        Slot *s = &S.slot[0];
        group(s);
        S.fill = 1;
        for (uint32_t i = 0; i < s->stats.groups; ++i) if ((s->pool[s->groups[i].state + 0xd3u] & 0x101u) == 0x101u) S.fill = 0;
        rc = issue(s, 0, 2, 0, &c);
        if (!rc) {
            gpu_done(S.pictures, "replay");
            compare("replay", 0, "first"); /* and S.vram has all the frame's copies now */
            probe_gpu_reset_context();
            kz_render_close();
            rc = live("live", 40u);
        }
    }
    /* The threads have no end: the process is it. */
    probe_log("DONE rc=%d cleanup=0\n", rc);
    probe_log_flush(); sceKernelExitProcess(rc ? 1 : 0);
    return 0;
}
