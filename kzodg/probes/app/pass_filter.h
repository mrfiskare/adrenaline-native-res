/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Universal GE display-list pass analyzer and rewriter for M0 Probe 3.
 * Pure C (no PSP2/GXM dependencies) so it is unit-tested on the PC host.
 *
 * Classifies contiguous draw runs into MAIN (draws to main_fb_addr) vs EFFECT
 * (all other targets), detects VRAM effect textures overwritten by later effect
 * passes before the end of the frame, allocates non-overlapping snapshot slots
 * inside unused 4 KiB pages of the 2 MiB VRAM window, and builds:
 *   - main_only:   first MAIN pass alone (1 scene, effects pre-baked)
 *   - main_merged: all MAIN passes merged into 1 scene with snapshot relocation
 */
#ifndef KZODG_PASS_FILTER_H
#define KZODG_PASS_FILTER_H

#include <stdint.h>
#include <string.h>

enum {
    KZODG_VRAM_SIZE      = 2u * 1024u * 1024u,
    KZODG_PAGE_SHIFT     = 12u, /* 4 KiB */
    KZODG_MAX_PASSES     = 64u,
    KZODG_MAX_TEX_USE    = 128u,
    KZODG_MAX_SNAPSHOTS  = 32u,
    KZODG_MAX_STALLS     = 16u,
    KZODG_MAX_TRANSFERS  = 512u,
};

typedef struct {
    uint32_t cmd_idx;
    uint32_t dst_addr;
    uint32_t dst_bytes;
} KzodgTransfer;

typedef struct {
    uint32_t taddr;   /* 0..2 MiB VRAM offset */
    uint32_t tstride; /* pixels */
    uint32_t tfmt;    /* 0..15 GE texture format */
    uint32_t tw;      /* pixels */
    uint32_t th;      /* pixels */
    uint32_t bpp;     /* 2 or 4 bytes per pixel */
} KzodgTexUse;

typedef struct {
    uint32_t is_main;
    uint32_t fb_addr;
    uint32_t fb_stride;
    uint32_t fb_fmt;
    uint32_t fb_height;
    uint32_t zb_addr;
    uint32_t zb_stride;
    uint32_t start_cmd;
    uint32_t end_cmd;
    uint32_t prev_end_cmd; /* word index immediately after previous pass's last draw */
    uint32_t prims;
    uint32_t tex_first;
    uint32_t tex_count;
} KzodgPass;

typedef struct {
    uint32_t pass_idx;       /* MAIN pass index that reads this snapshot */
    uint32_t stall_word_idx; /* word index in original list where snapshot is taken */
    uint32_t src_addr;       /* original VRAM offset */
    uint32_t src_stride;     /* original pixel stride */
    uint32_t tfmt;
    uint32_t tw;
    uint32_t th;
    uint32_t bpp;
    uint32_t dst_addr;       /* relocated VRAM offset in free 4 KiB pages */
    uint32_t dst_stride;     /* compacted pixel stride (multiple of 16) */
    uint32_t dst_bytes;
} KzodgSnapshot;

typedef struct {
    uint32_t main_fb_addr;
    uint32_t main_fb_stride;
    uint32_t main_fb_fmt;
    uint32_t main_zb_addr;
    uint32_t main_zb_stride;
    uint32_t num_passes;
    uint32_t num_main_passes;
    uint32_t num_effect_passes;
    int32_t  first_main_pass;
    uint32_t num_tex_uses;
    uint32_t num_transfers;
    uint32_t num_snapshots;
    uint32_t num_stalls;
    uint32_t stall_words[KZODG_MAX_STALLS];
    uint64_t used_pages[8]; /* 512 x 4 KiB pages */
    uint32_t snapshot_bytes_total;
    int overflow;
    KzodgPass passes[KZODG_MAX_PASSES];
    KzodgTexUse tex_uses[KZODG_MAX_TEX_USE];
    KzodgTransfer transfers[KZODG_MAX_TRANSFERS];
    KzodgSnapshot snapshots[KZODG_MAX_SNAPSHOTS];
} KzodgPassPlan;

static inline uint32_t kzodg_ge_bpp(uint32_t fmt) {
    return (fmt == 3u) ? 4u : 2u;
}

static inline uint32_t kzodg_tex_bpp(uint32_t tfmt) {
    if (tfmt == 3u) return 4u;
    if (tfmt == 4u) return 1u; /* conservative floor for P4 */
    if (tfmt == 5u) return 1u;
    return 2u;
}

static inline uint32_t kzodg_fb_addr_from_regs(const uint32_t regs[256]) {
    return ((regs[0x9c] & 0x1ffff0u) | ((regs[0x9d] & 0xff0000u) << 8)) & 0x1fffffu;
}

static inline uint32_t kzodg_zb_addr_from_regs(const uint32_t regs[256]) {
    return ((regs[0x9e] & 0x1ffff0u) | ((regs[0x9f] & 0xff0000u) << 8)) & 0x1fffffu;
}

static inline uint32_t kzodg_tex_addr_from_regs(const uint32_t regs[256]) {
    return (regs[0xa0] & 0xffffffu) | ((regs[0xa8] & 0xff0000u) << 8);
}

static inline void kzodg_mark_pages(uint64_t bm[8], uint32_t start, uint32_t bytes) {
    if (!bytes || start >= KZODG_VRAM_SIZE) return;
    if (bytes > KZODG_VRAM_SIZE - start) bytes = KZODG_VRAM_SIZE - start;
    uint32_t p0 = start >> KZODG_PAGE_SHIFT;
    uint32_t p1 = (start + bytes - 1u) >> KZODG_PAGE_SHIFT;
    if (p1 > 511u) p1 = 511u;
    for (uint32_t p = p0; p <= p1; ++p)
        bm[p >> 6] |= 1ull << (p & 63u);
}

static inline int kzodg_alloc_pages(uint64_t bm[8], uint32_t bytes, uint32_t *out_addr) {
    uint32_t need = (bytes + ((1u << KZODG_PAGE_SHIFT) - 1u)) >> KZODG_PAGE_SHIFT;
    if (!need || need > 512u) return -1;
    uint32_t run = 0, run_start = 0;
    for (uint32_t p = 0; p < 512u; ++p) {
        if ((bm[p >> 6] & (1ull << (p & 63u))) == 0) {
            if (!run) run_start = p;
            if (++run == need) {
                for (uint32_t k = run_start; k < run_start + need; ++k)
                    bm[k >> 6] |= 1ull << (k & 63u);
                *out_addr = run_start << KZODG_PAGE_SHIFT;
                return 0;
            }
        } else {
            run = 0;
        }
    }
    return -1;
}

static inline int kzodg_span_overlaps(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen) {
    if (!alen || !blen) return 0;
    uint64_t a1 = (uint64_t)a + alen;
    uint64_t b1 = (uint64_t)b + blen;
    return (uint64_t)a < b1 && (uint64_t)b < a1;
}

static inline uint32_t kzodg_pass_write_bytes(const KzodgPass *ps) {
    uint32_t bpp = kzodg_ge_bpp(ps->fb_fmt);
    uint64_t span = (uint64_t)ps->fb_height * ps->fb_stride * bpp;
    if (ps->fb_addr >= KZODG_VRAM_SIZE) return 0;
    if (span > KZODG_VRAM_SIZE - ps->fb_addr) span = KZODG_VRAM_SIZE - ps->fb_addr;
    return (uint32_t)span;
}

static inline uint32_t kzodg_tex_span_bytes(const KzodgTexUse *tu) {
    uint64_t span = (uint64_t)tu->th * tu->tstride * tu->bpp;
    if (tu->taddr >= KZODG_VRAM_SIZE) return 0;
    if (span > KZODG_VRAM_SIZE - tu->taddr) span = KZODG_VRAM_SIZE - tu->taddr;
    return (uint32_t)span;
}

static inline int kzodg_find_snapshot(const KzodgPassPlan *plan, uint32_t pass_idx,
                                      uint32_t taddr, uint32_t tstride, uint32_t tfmt,
                                      uint32_t tw, uint32_t th) {
    for (uint32_t i = 0; i < plan->num_snapshots; ++i) {
        const KzodgSnapshot *s = &plan->snapshots[i];
        if (s->pass_idx == pass_idx && s->src_addr == taddr &&
            s->src_stride == tstride && s->tfmt == tfmt &&
            s->tw == tw && s->th == th)
            return (int)i;
    }
    return -1;
}

static inline void kzodg_add_stall(KzodgPassPlan *plan, uint32_t word_idx) {
    for (uint32_t i = 0; i < plan->num_stalls; ++i)
        if (plan->stall_words[i] == word_idx) return;
    if (plan->num_stalls >= KZODG_MAX_STALLS) { plan->overflow = 1; return; }
    /* Keep sorted ascending */
    uint32_t pos = plan->num_stalls++;
    while (pos > 0 && plan->stall_words[pos - 1] > word_idx) {
        plan->stall_words[pos] = plan->stall_words[pos - 1];
        --pos;
    }
    plan->stall_words[pos] = word_idx;
}

static inline int kzodg_analyze_passes(const uint32_t *cmds, uint32_t words,
                                       uint32_t main_fb_addr, KzodgPassPlan *plan) {
    memset(plan, 0, sizeof(*plan));
    plan->main_fb_addr = main_fb_addr & 0x1fffffu;
    plan->first_main_pass = -1;

    uint32_t regs[256];
    memset(regs, 0, sizeof(regs));
    int32_t cur_pass = -1;
    uint32_t last_draw_end = 0;

    for (uint32_t i = 0; i < words; ++i) {
        uint32_t w = cmds[i];
        uint32_t op = w >> 24;
        regs[op] = w;
        if (op == 0xeau) {
            /* Track TRXKICK block transfers into VRAM (e.g. texture uploads in kept passes). */
            uint32_t dst = (regs[0xb4] & 0xffffffu) | ((regs[0xb5] & 0xff0000u) << 8);
            if ((dst >> 24) == 4u) {
                uint32_t dst_off = dst & 0x1fffffu;
                uint32_t dw = regs[0xb5] & 0xffffu;
                uint32_t sh = ((regs[0xee] >> 10) & 0x3ffu) + 1u;
                uint32_t bpp = (w & 1u) ? 4u : 2u;
                uint64_t span = (uint64_t)sh * dw * bpp;
                if (span > KZODG_VRAM_SIZE - dst_off) span = KZODG_VRAM_SIZE - dst_off;
                if (plan->num_transfers < KZODG_MAX_TRANSFERS) {
                    KzodgTransfer *tr = &plan->transfers[plan->num_transfers++];
                    tr->cmd_idx = i;
                    tr->dst_addr = dst_off;
                    tr->dst_bytes = (uint32_t)span;
                } else {
                    plan->overflow = 1;
                }
            }
        }
        if (op == 0x04u || op == 0x05u || op == 0x06u) {
            uint32_t fb_addr = kzodg_fb_addr_from_regs(regs);
            uint32_t fb_stride = regs[0x9d] & 0x7fcu;
            uint32_t fb_fmt = regs[0xd2] & 3u;
            uint32_t zb_addr = kzodg_zb_addr_from_regs(regs);
            uint32_t zb_stride = regs[0x9f] & 0x7fcu;
            uint32_t sh = ((regs[0xd5] >> 10) & 1023u) + 1u;
            if (sh > 272u) sh = 272u;

            int need_new = (cur_pass < 0);
            if (!need_new) {
                const KzodgPass *cp = &plan->passes[cur_pass];
                need_new = (cp->fb_addr != fb_addr || cp->fb_stride != fb_stride || cp->fb_fmt != fb_fmt);
            }
            if (need_new) {
                if (plan->num_passes >= KZODG_MAX_PASSES) { plan->overflow = 1; break; }
                cur_pass = (int32_t)plan->num_passes++;
                KzodgPass *ps = &plan->passes[cur_pass];
                ps->is_main = (fb_addr == plan->main_fb_addr) ? 1u : 0u;
                ps->fb_addr = fb_addr;
                ps->fb_stride = fb_stride;
                ps->fb_fmt = fb_fmt;
                ps->fb_height = sh;
                ps->zb_addr = zb_addr;
                ps->zb_stride = zb_stride;
                ps->start_cmd = i;
                ps->end_cmd = i;
                ps->prev_end_cmd = last_draw_end;
                ps->tex_first = plan->num_tex_uses;
                ps->tex_count = 0;
                if (ps->is_main) {
                    if (plan->first_main_pass < 0) {
                        plan->first_main_pass = cur_pass;
                        plan->main_fb_stride = fb_stride;
                        plan->main_fb_fmt = fb_fmt;
                        plan->main_zb_addr = zb_addr;
                        plan->main_zb_stride = zb_stride;
                    }
                    plan->num_main_passes++;
                } else {
                    plan->num_effect_passes++;
                }
            }
            KzodgPass *ps = &plan->passes[cur_pass];
            ps->end_cmd = i;
            ps->prims++;
            if (sh > ps->fb_height) ps->fb_height = sh;
            last_draw_end = i + 1u;

            if (regs[0x1e] & 1u) {
                uint32_t ta = kzodg_tex_addr_from_regs(regs);
                if ((ta >> 24) == 4u) {
                    uint32_t taddr = ta & 0x1fffffu;
                    uint32_t tstride = regs[0xa8] & 0xffffu;
                    uint32_t tfmt = regs[0xc3] & 15u;
                    uint32_t tw = 1u << (regs[0xb8] & 15u);
                    uint32_t th = 1u << ((regs[0xb8] >> 8) & 15u);
                    uint32_t bpp = kzodg_tex_bpp(tfmt);
                    int found = 0;
                    for (uint32_t k = 0; k < ps->tex_count; ++k) {
                        const KzodgTexUse *tu = &plan->tex_uses[ps->tex_first + k];
                        if (tu->taddr == taddr && tu->tstride == tstride &&
                            tu->tfmt == tfmt && tu->tw == tw && tu->th == th) {
                            found = 1;
                            break;
                        }
                    }
                    if (!found) {
                        if (plan->num_tex_uses < KZODG_MAX_TEX_USE) {
                            KzodgTexUse *tu = &plan->tex_uses[plan->num_tex_uses++];
                            tu->taddr = taddr;
                            tu->tstride = tstride;
                            tu->tfmt = tfmt;
                            tu->tw = tw;
                            tu->th = th;
                            tu->bpp = bpp;
                            ps->tex_count++;
                        } else {
                            plan->overflow = 1;
                        }
                    }
                }
            }
        }
    }

    if (plan->first_main_pass < 0) return -1;

    /* Reserve MAIN color and depth buffers in the 2 MiB VRAM page bitmap. */
    for (uint32_t i = 0; i < plan->num_passes; ++i) {
        const KzodgPass *ps = &plan->passes[i];
        if (!ps->is_main) continue;
        kzodg_mark_pages(plan->used_pages, ps->fb_addr, kzodg_pass_write_bytes(ps));
        if (ps->zb_stride) {
            uint32_t zbytes = ps->zb_stride * 272u * 2u;
            kzodg_mark_pages(plan->used_pages, ps->zb_addr, zbytes);
        }
    }

    /* Mark non-relocated textures first, and decide which MAIN textures must be snapshotted. */
    uint8_t needs_snap[KZODG_MAX_TEX_USE];
    memset(needs_snap, 0, sizeof(needs_snap));

    for (uint32_t m = 0; m < plan->num_passes; ++m) {
        const KzodgPass *mp = &plan->passes[m];
        if (!mp->is_main) continue;
        for (uint32_t k = 0; k < mp->tex_count; ++k) {
            uint32_t tidx = mp->tex_first + k;
            const KzodgTexUse *tu = &plan->tex_uses[tidx];
            uint32_t tspan = kzodg_tex_span_bytes(tu);

            int written_before = 0;
            for (uint32_t e = 0; e < m; ++e) {
                const KzodgPass *ep = &plan->passes[e];
                if (ep->is_main) continue;
                if (kzodg_span_overlaps(tu->taddr, tspan, ep->fb_addr, kzodg_pass_write_bytes(ep))) {
                    written_before = 1;
                    break;
                }
            }
            int overwritten_later = 0;
            for (uint32_t e = m + 1u; e < plan->num_passes; ++e) {
                const KzodgPass *ep = &plan->passes[e];
                if (ep->is_main) continue;
                if (kzodg_span_overlaps(tu->taddr, tspan, ep->fb_addr, kzodg_pass_write_bytes(ep))) {
                    overwritten_later = 1;
                    break;
                }
            }
            /* Also snapshot if a kept 0xea VRAM block transfer executed earlier in the frame
             * overlaps this effect texture (e.g. P09 uploads clobbering P17's effect buffer). */
            int clobbered_by_transfer = 0;
            for (uint32_t t = 0; t < plan->num_transfers; ++t) {
                const KzodgTransfer *tr = &plan->transfers[t];
                if (tr->cmd_idx >= mp->start_cmd) break;
                if (kzodg_span_overlaps(tu->taddr, tspan, tr->dst_addr, tr->dst_bytes)) {
                    clobbered_by_transfer = 1;
                    break;
                }
            }
            if (written_before && (overwritten_later || clobbered_by_transfer)) {
                needs_snap[tidx] = 1u;
            } else {
                kzodg_mark_pages(plan->used_pages, tu->taddr, tspan);
            }
        }
    }

    /* Allocate compacted non-overlapping VRAM snapshot slots for overwritten textures. */
    for (uint32_t m = 0; m < plan->num_passes; ++m) {
        const KzodgPass *mp = &plan->passes[m];
        if (!mp->is_main) continue;
        for (uint32_t k = 0; k < mp->tex_count; ++k) {
            uint32_t tidx = mp->tex_first + k;
            if (!needs_snap[tidx]) continue;
            const KzodgTexUse *tu = &plan->tex_uses[tidx];
            if (plan->num_snapshots >= KZODG_MAX_SNAPSHOTS) { plan->overflow = 1; return -2; }

            uint32_t dst_stride = (tu->tw + 15u) & ~15u;
            if (dst_stride < 16u) dst_stride = 16u;
            if (dst_stride > tu->tstride && tu->tstride > 0) dst_stride = tu->tstride;
            uint32_t dst_bytes = tu->th * dst_stride * tu->bpp;
            uint32_t dst_addr = 0;
            if (kzodg_alloc_pages(plan->used_pages, dst_bytes, &dst_addr) < 0) {
                plan->overflow = 1;
                return -3;
            }
            KzodgSnapshot *sn = &plan->snapshots[plan->num_snapshots++];
            sn->pass_idx = m;
            sn->stall_word_idx = mp->prev_end_cmd;
            sn->src_addr = tu->taddr;
            sn->src_stride = tu->tstride;
            sn->tfmt = tu->tfmt;
            sn->tw = tu->tw;
            sn->th = tu->th;
            sn->bpp = tu->bpp;
            sn->dst_addr = dst_addr;
            sn->dst_stride = dst_stride;
            sn->dst_bytes = dst_bytes;
            plan->snapshot_bytes_total += dst_bytes;
            kzodg_add_stall(plan, sn->stall_word_idx);
        }
    }

    return plan->overflow ? -4 : 0;
}

/* Builds a filtered command list keeping either only the first MAIN pass
 * (`only_first_main != 0`) or all MAIN passes merged into 1 single GXM scene
 * (`only_first_main == 0`). `out_cap` should be at least `words + 256`.
 * Returns output word count, or negative error on insufficient capacity. */
static inline int kzodg_build_filtered_list(const uint32_t *orig, uint32_t words,
                                            const KzodgPassPlan *plan,
                                            int only_first_main,
                                            uint32_t *out, uint32_t out_cap) {
    if (plan->first_main_pass < 0 || !out || out_cap < 16u) return -1;

    uint32_t regs[256];
    memset(regs, 0, sizeof(regs));
    uint32_t out_len = 0;
    uint32_t emitted_fb_setup = 0;
    uint32_t cur_pass = 0;

    /* Track what TBP0/TBW0 the output stream currently holds so we only emit
     * relocation writes when a draw switches into or out of a snapshot. */
    uint32_t out_tbp = 0, out_tbw = 0;
    int out_tex_relocated = 0;

    uint32_t stop_after = only_first_main
        ? plan->passes[plan->first_main_pass].end_cmd
        : (words ? words - 1u : 0u);

    for (uint32_t i = 0; i < words; ++i) {
        if (only_first_main && i > stop_after) break;

        uint32_t w = orig[i];
        uint32_t op = w >> 24;
        regs[op] = w;

        /* Advance current pass index based on draw command ranges. */
        while (cur_pass + 1u < plan->num_passes && i > plan->passes[cur_pass].end_cmd)
            ++cur_pass;

        int in_main = (cur_pass < plan->num_passes) && plan->passes[cur_pass].is_main;
        int is_draw = (op == 0x04u || op == 0x05u || op == 0x06u);

        if (is_draw) {
            uint32_t fb_addr = kzodg_fb_addr_from_regs(regs);
            if (fb_addr != plan->main_fb_addr) {
                /* Drop EFFECT draws completely. */
                continue;
            }
            if (!emitted_fb_setup) {
                if (out_len + 8u > out_cap) return -2;
                out[out_len++] = (0xd2u << 24) | (plan->main_fb_fmt & 3u);
                out[out_len++] = (0x9cu << 24) | (plan->main_fb_addr & 0x1ffff0u);
                out[out_len++] = (0x9du << 24) | 0x040000u | (plan->main_fb_stride & 0x7fcu);
                if (plan->main_zb_stride) {
                    out[out_len++] = (0x9eu << 24) | (plan->main_zb_addr & 0x1ffff0u);
                    out[out_len++] = (0x9fu << 24) | 0x040000u | (plan->main_zb_stride & 0x7fcu);
                }
                emitted_fb_setup = 1u;
            }

            /* Check whether this MAIN draw samples a relocated snapshot texture. */
            int snap_idx = -1;
            uint32_t live_taddr = kzodg_tex_addr_from_regs(regs);
            uint32_t live_tstride = regs[0xa8] & 0xffffu;
            uint32_t live_tfmt = regs[0xc3] & 15u;
            uint32_t live_tw = 1u << (regs[0xb8] & 15u);
            uint32_t live_th = 1u << ((regs[0xb8] >> 8) & 15u);
            if ((regs[0x1eu] & 1u) && (live_taddr >> 24) == 4u) {
                snap_idx = kzodg_find_snapshot(plan, cur_pass,
                                               live_taddr & 0x1fffffu, live_tstride,
                                               live_tfmt, live_tw, live_th);
            }
            if (snap_idx >= 0) {
                const KzodgSnapshot *sn = &plan->snapshots[snap_idx];
                uint32_t want_tbp = (0xa0u << 24) | (sn->dst_addr & 0xffffffu);
                uint32_t want_tbw = (0xa8u << 24) | 0x040000u | (sn->dst_stride & 0xffffu);
                if (!out_tex_relocated || out_tbp != want_tbp || out_tbw != want_tbw) {
                    if (out_len + 4u > out_cap) return -2;
                    out[out_len++] = want_tbw;
                    out[out_len++] = want_tbp;
                    out_tbp = want_tbp;
                    out_tbw = want_tbw;
                    out_tex_relocated = 1;
                }
            } else if (out_tex_relocated) {
                /* Restore the live texture address/stride if we previously redirected. */
                if (out_len + 4u > out_cap) return -2;
                out[out_len++] = regs[0xa8];
                out[out_len++] = regs[0xa0];
                out_tbp = regs[0xa0];
                out_tbw = regs[0xa8];
                out_tex_relocated = 0;
            }
            if (out_len + 2u > out_cap) return -2;
            out[out_len++] = w;
            continue;
        }

        /* Never emit non-main target/depth register changes (prevents scene splits). */
        if (op == 0x9cu || op == 0x9du || op == 0xd2u || op == 0x9eu || op == 0x9fu) {
            continue;
        }

        /* Track TBP0/TBW0 written directly to output so relocation stays in sync. */
        if (op == 0xa0u) {
            out_tbp = w;
            out_tex_relocated = 0;
        } else if (op == 0xa8u) {
            out_tbw = w;
            out_tex_relocated = 0;
        }

        /* Keep FINISH/END for the full merged list only at the end. */
        if (op == 0x0fu || op == 0x0cu) {
            if (!only_first_main) {
                if (out_len + 1u > out_cap) return -2;
                out[out_len++] = w;
            }
            continue;
        }

        (void)in_main;
        if (out_len + 1u > out_cap) return -2;
        out[out_len++] = w;
    }

    if (only_first_main) {
        if (out_len + 2u > out_cap) return -2;
        out[out_len++] = 0x0f000000u; /* FINISH */
        out[out_len++] = 0x0c000000u; /* END */
    }
    return (int)out_len;
}

#endif
