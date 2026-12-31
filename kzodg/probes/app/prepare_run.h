/* SPDX-License-Identifier: GPL-3.0-or-later */
/* For the renderer's replay app (kzodg/renderer), on a PC only; part of probe3.c. Writes
 * the list, what the PSP's chip had put into video memory where the main picture reads it
 * (prepare.h), and the whole frame at the PSP's size to compare with. */
#include "prepare.h"

static int prepare_recording(const char *tag, const char *path, uint32_t *list, P3GepWrite *writes, const uint8_t *blobs, uint32_t *picture) {
    static KzpPlan plan;
    P3Ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    int rc = -40;
    uint32_t crc = 0, nonblack = 0, done = 0, used = 0;
    const uint32_t cap = g_hdr.writes * 2u + 64u;
    _Static_assert(sizeof(KzpWrite) == sizeof(P3GepWrite), "one format");
    KzpWrite *keep = malloc(cap * sizeof *keep), *all = NULL;
    uint32_t *clean = malloc(g_hdr.words * 4u + 4u);
    uint8_t *captured = NULL, *start = malloc(KZODG_VRAM_SIZE);
    if (!keep || !clean || !start) goto end;
    memcpy(clean, list, g_hdr.words * 4u);
    if (kzp_plan(clean, g_hdr.words, g_hdr.address, (const KzpWrite *)writes, g_hdr.writes, keep, cap, &plan)) { rc = -41; goto end; }
    captured = malloc(plan.capture_bytes + 1u);
    all = malloc((plan.writes + plan.captures + 1u) * sizeof *all);
    if (!captured || !all) goto end;
    memset(g_vram, 0, KZODG_VRAM_SIZE);
    if (g_hdr.writes) apply_gep_writes_to_vram(writes, g_hdr.writes, blobs, g_hdr.blobs);
    memcpy(start, g_vram, KZODG_VRAM_SIZE);

    if ((rc = p3_ctx_open(&ctx, 1, 16u * 1024u * 1024u)) < 0) goto end;
    g_cur_mem = g_guest_mem; g_cur_mem_len = g_guest_len;
    ge_reset(ctx.ge);
    ge_gxm_forget(ctx.backend);
    ge_quick(ctx.ge, 0);
    ge_gxm_set_quick(ctx.backend, 0);
    ge_gxm_set_ahead(ctx.backend, 1);
    g_scene_count = 0; g_log_scenes = 0;
    rc = ge_start(ctx.ge, P3_RAM_BASE);
    if (!rc) rc = ge_gxm_begin(ctx.backend, 1u);
    for (unsigned turns = 0; !rc; ++turns) {
        const uint32_t stall = done < plan.captures ? P3_RAM_BASE + plan.capture[done].word * 4u : 0u;
        rc = ge_gxm_run_memory(ctx.backend, ctx.ge, stall, 1u << 20, p3_read, p3_write, NULL);
        if (rc <= 0) break;
        if (turns > 2u * KZP_CAPTURES) { rc = -43; break; }
        if (rc != 1) { rc = 0; continue; } /* only its budget is used up */
        if (done == plan.captures) { rc = 0; break; }
        if ((rc = ge_gxm_sync(ctx.backend, ctx.ge, P3_VRAM_BASE, KZODG_VRAM_SIZE, 0, p3_read, p3_write, NULL)) != 0) break;
        for (const uint32_t word = plan.capture[done].word; done < plan.captures && plan.capture[done].word == word; ++done) {
            memcpy(captured + used, g_vram + plan.capture[done].to, plan.capture[done].bytes);
            used += plan.capture[done].bytes;
        }
    }
    const int end_rc = ge_gxm_end(ctx.backend);
    if (!rc) rc = end_rc;
    if (!rc) rc = ge_gxm_sync(ctx.backend, ctx.ge, P3_VRAM_BASE, KZODG_VRAM_SIZE, 0, p3_read, p3_write, NULL);
    if (!rc) p3_capture_display(picture, &crc, &nonblack);
    if (!rc && done != plan.captures) rc = -42; /* a jump in the list went past one */
    if (!rc) {
        P3GepHeader kzm = g_hdr;
        kzm.magic = 0x314d5a4bu; /* "KZM1" */
        kzm.writes = kzp_merge(&plan, g_hdr.blobs, all);
        kzm.blobs = g_hdr.blobs + used;
        SceUID to = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        const struct { const void *from; uint32_t bytes; } parts[] = {
            { &kzm, sizeof kzm }, { clean, g_hdr.words * 4u }, { g_guest_mem + g_hdr.words * 4u, g_guest_len - g_hdr.words * 4u },
            { all, kzm.writes * (uint32_t)sizeof *all }, { blobs, g_hdr.blobs }, { captured, used }, { start, KZODG_VRAM_SIZE }, { picture, 480u * 272u * 4u },
        };
        int ok = to >= 0;
        for (unsigned i = 0; ok && i < sizeof parts / sizeof parts[0]; ++i)
            ok = !parts[i].bytes || sceIoWrite(to, parts[i].from, parts[i].bytes) == (int)parts[i].bytes;
        if (to >= 0) sceIoClose(to);
        rc = ok ? 0 : -39;
    }
end:
    probe_log("PREPARED tag=%s ok=%d rc=%d captures=%u capture_bytes=%u copies=%u stale_rows=%u writes=%u of %u crc=%08x nonblack=%u\n", tag, !rc, rc, (unsigned)plan.captures,
        (unsigned)plan.capture_bytes, (unsigned)plan.copies, (unsigned)plan.stale_rows, (unsigned)plan.writes, (unsigned)g_hdr.writes, (unsigned)crc, (unsigned)nonblack);
    p3_ctx_close(&ctx);
    free(keep); free(all); free(clean); free(captured); free(start);
    return rc;
}
