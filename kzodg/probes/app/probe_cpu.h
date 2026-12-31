/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Pure C11 GE command walker, PRIM grouper/index writer, and byte-by-byte
 * frame comparator for M0.6 Part B (shared between host tests and Vita). */
#ifndef KZODG_PROBE_CPU_H
#define KZODG_PROBE_CPU_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t words_read;
    uint32_t prims;
    uint32_t verts;
    uint32_t tris;
    uint32_t checksum;
} KzodgCpuB1Result;

typedef struct {
    uint32_t words_read;
    uint32_t draws;
    uint32_t prims;
    uint32_t verts;
    uint32_t tris;
    uint32_t indices;
    uint32_t overflow;
    uint32_t checksum;
} KzodgCpuB2Result;

typedef struct {
    uint32_t words_read;
    uint32_t prims;
    uint32_t list_bytes;
    uint32_t vdata_bytes;
    uint32_t total_bytes;
    uint32_t ranges;
    uint32_t diffs;
} KzodgCpuB3Result;

static inline uint32_t kzodg_cpu_align(uint32_t off, uint32_t a) {
    return (off + a - 1u) & ~(a - 1u);
}

static inline uint32_t kzodg_cpu_vtype_size(uint32_t vt, uint32_t *it_out) {
    uint32_t tt = vt & 3u;
    uint32_t ct = (vt >> 2) & 7u;
    uint32_t nt = (vt >> 5) & 3u;
    uint32_t pt = (vt >> 7) & 3u;
    uint32_t wt = (vt >> 9) & 3u;
    uint32_t it = (vt >> 11) & 3u;
    uint32_t wc = ((vt >> 14) & 7u) + 1u;
    uint32_t mc = ((vt >> 18) & 7u) + 1u;
    static const uint32_t k_asz[4] = { 0u, 1u, 2u, 4u };
    uint32_t sz = 0, max_a = 1u;
    if (wt) { uint32_t a = k_asz[wt]; if (a > max_a) max_a = a; sz = kzodg_cpu_align(sz, a) + a * wc; }
    if (tt) { uint32_t a = k_asz[tt]; if (a > max_a) max_a = a; sz = kzodg_cpu_align(sz, a) + a * 2u; }
    if (ct) { uint32_t a = (ct == 7u) ? 4u : 2u; if (a > max_a) max_a = a; sz = kzodg_cpu_align(sz, a) + a; }
    if (nt) { uint32_t a = k_asz[nt]; if (a > max_a) max_a = a; sz = kzodg_cpu_align(sz, a) + a * 3u; }
    if (pt) { uint32_t a = k_asz[pt]; if (a > max_a) max_a = a; sz = kzodg_cpu_align(sz, a) + a * 3u; }
    sz = kzodg_cpu_align(sz, max_a);
    if (it_out) *it_out = it;
    return sz * mc;
}

static inline uint32_t kzodg_cpu_prim_tris(uint32_t ptype, uint32_t cnt) {
    if (ptype == 3u) return cnt / 3u;
    if (ptype == 4u || ptype == 5u) return (cnt >= 3u) ? (cnt - 2u) : 0u;
    if (ptype == 6u) return (cnt / 2u) * 2u;
    return 0u;
}

static inline int kzodg_cpu_reg_affects_draw(uint32_t op) {
    /* Registers whose change breaks batching between consecutive PRIMs. */
    if (op <= 0x0au) return 0; /* NOP, VADDR, IADDR, PRIM, BEZIER, SPLINE, BBOX, JUMP, BJUMP, CALL, RET */
    if (op == 0x10u) return 0; /* BASE (only combined with VADDR/IADDR) */
    if (op >= 0x12u && op <= 0x62u) return 1; /* VTYPE, modes, lights, matrices, viewport */
    if (op >= 0x80u && op <= 0x9fu) return 1; /* light colors, FBP, FBW, ZBP, ZBW */
    if (op >= 0xa0u && op <= 0xdfu) return 1; /* textures, CLUT, scissor, blend, depth, stencil, test */
    if (op >= 0xe0u && op <= 0xe9u) return 1; /* logic op, masks, dither */
    return 0;
}

typedef struct {
    uint32_t regs[256];
    uint32_t base, offset, vaddr, iaddr, fbp, zbp;
    uint32_t tbp[8];
    uint32_t bone_idx, world_idx, view_idx, proj_idx, tgen_idx;
    uint32_t bone[8u * 12u];
    uint32_t world[12];
    uint32_t view[12];
    uint32_t proj[16];
    uint32_t tgen[12];
    uint32_t call_stack[64];
    uint32_t call_sp;
} KzodgCpuState;

static inline void kzodg_cpu_step_reg(KzodgCpuState *st, uint32_t op, uint32_t val, int *dirty) {
    st->regs[op] = val;
    if (dirty && kzodg_cpu_reg_affects_draw(op)) *dirty = 1;
    switch (op) {
    case 0x10u: st->base = (val & 0x0f0000u) << 8; break;
    case 0x0eu: st->offset = (val & 0xffffffu) << 8; break;
    case 0x01u: st->vaddr = (st->base | val) + st->offset; break;
    case 0x02u: st->iaddr = (st->base | val) + st->offset; break;
    case 0x2au: st->bone_idx = val & 127u; break;
    case 0x2bu: if (st->bone_idx < 96u) st->bone[st->bone_idx++] = val; break;
    case 0x3au: st->world_idx = val & 15u; break;
    case 0x3bu: if (st->world_idx < 12u) st->world[st->world_idx++] = val; break;
    case 0x3cu: st->view_idx = val & 15u; break;
    case 0x3du: if (st->view_idx < 12u) st->view[st->view_idx++] = val; break;
    case 0x3eu: st->proj_idx = val & 31u; break;
    case 0x3fu: if (st->proj_idx < 16u) st->proj[st->proj_idx++] = val; break;
    case 0x40u: st->tgen_idx = val & 15u; break;
    case 0x41u: if (st->tgen_idx < 12u) st->tgen[st->tgen_idx++] = val; break;
    case 0x9cu: st->fbp = (st->fbp & 0xff000000u) | val; break;
    case 0x9du: st->fbp = (st->fbp & 0x00ffffffu) | ((val & 0xff0000u) << 8); break;
    case 0x9eu: st->zbp = (st->zbp & 0xff000000u) | val; break;
    case 0x9fu: st->zbp = (st->zbp & 0x00ffffffu) | ((val & 0xff0000u) << 8); break;
    default:
        if (op >= 0xa0u && op <= 0xa7u)
            st->tbp[op - 0xa0u] = (st->tbp[op - 0xa0u] & 0xff000000u) | val;
        else if (op >= 0xa8u && op <= 0xafu)
            st->tbp[op - 0xa8u] = (st->tbp[op - 0xa8u] & 0x00ffffffu) | ((val & 0xff0000u) << 8);
        break;
    }
}

/* Part B1: Read every command word once and track GE state. */
static inline void kzodg_cpu_b1_walk(const uint32_t *list, uint32_t words, KzodgCpuB1Result *out) {
    KzodgCpuState st;
    memset(&st, 0, sizeof(st));
    uint32_t prims = 0, verts = 0, tris = 0, chk = 2166136261u;
    uint32_t words_read = 0;

    for (uint32_t i = 0; i < words; ++i) {
        uint32_t w = list[i];
        words_read++;
        uint32_t op = w >> 24;
        uint32_t val = w & 0xffffffu;
        chk = (chk ^ w) * 16777619u;
        if (op == 0x04u) {
            uint32_t ptype = (val >> 16) & 7u;
            uint32_t cnt = val & 0xffffu;
            uint32_t it = 0;
            uint32_t vsz = kzodg_cpu_vtype_size(st.regs[0x12], &it);
            prims++;
            verts += cnt;
            tris += kzodg_cpu_prim_tris(ptype, cnt);
            if (it == 0u) st.vaddr += cnt * vsz;
            else st.iaddr += cnt * (it == 1u ? 1u : 2u);
        } else {
            kzodg_cpu_step_reg(&st, op, val, NULL);
        }
    }
    chk ^= st.fbp ^ st.zbp ^ st.vaddr ^ st.iaddr ^ st.bone[0] ^ st.proj[0];
    out->words_read = words_read;
    out->prims = prims;
    out->verts = verts;
    out->tris = tris;
    out->checksum = chk;
}

/* Part B2: As B1, plus group PRIMs into draws and write uint16_t triangle indices.
 * Vertices stay in place (zero vertex conversion). */
static inline void kzodg_cpu_b2_group(const uint32_t *list, uint32_t words,
                                      const uint8_t *mem, uint32_t mem_len, uint32_t ram_base,
                                      uint16_t *idx_buf, uint32_t idx_cap,
                                      KzodgCpuB2Result *out) {
    KzodgCpuState st;
    memset(&st, 0, sizeof(st));
    uint32_t draws = 0, prims = 0, verts = 0, tris = 0, indices = 0, overflow = 0;
    uint32_t words_read = 0, chk = 2166136261u;

    int dirty = 1;
    uint32_t batch_ptype = 0xffffffffu;
    uint32_t batch_vbase = 0;
    uint32_t batch_vsz = 0;
    uint32_t batch_vcount = 0;
    uint32_t batch_it = 0;

    for (uint32_t i = 0; i < words; ++i) {
        uint32_t w = list[i];
        words_read++;
        uint32_t op = w >> 24;
        uint32_t val = w & 0xffffffu;
        chk = (chk ^ w) * 16777619u;
        if (op == 0x04u) {
            uint32_t ptype = (val >> 16) & 7u;
            uint32_t cnt = val & 0xffffu;
            uint32_t it = 0;
            uint32_t vsz = kzodg_cpu_vtype_size(st.regs[0x12], &it);
            uint32_t cur_vaddr = st.vaddr;
            uint32_t cur_iaddr = st.iaddr;
            prims++;
            verts += cnt;

            if (dirty || ptype != batch_ptype || it != batch_it || vsz != batch_vsz ||
                (it == 0u && (cur_vaddr != batch_vbase + batch_vcount * vsz || batch_vcount + cnt > 65535u)) ||
                (it != 0u && cur_vaddr != batch_vbase)) {
                draws++;
                dirty = 0;
                batch_ptype = ptype;
                batch_it = it;
                batch_vsz = vsz;
                batch_vbase = cur_vaddr;
                batch_vcount = 0;
            }

            uint32_t base_idx = (it == 0u) ? batch_vcount : 0u;
            const uint8_t *ip = NULL;
            if (it != 0u && mem) {
                uint32_t ib = (it == 1u) ? 1u : 2u;
                uint32_t off = cur_iaddr - ram_base;
                if (cur_iaddr >= ram_base && off <= mem_len && cnt * ib <= mem_len - off)
                    ip = mem + off;
            }

            /* Emit triangle indices into idx_buf without converting vertices. */
            if (ptype == 3u) {
                uint32_t t = cnt / 3u;
                tris += t;
                for (uint32_t k = 0; k < t; ++k) {
                    if (indices + 3u > idx_cap) { overflow = 1; break; }
                    uint32_t k0 = k * 3u, k1 = k0 + 1u, k2 = k0 + 2u;
                    uint16_t a, b, c;
                    if (ip && it == 1u) { a = ip[k0]; b = ip[k1]; c = ip[k2]; }
                    else if (ip && it == 2u) {
                        uint16_t tmp[3];
                        memcpy(tmp, ip + k0 * 2u, 6u);
                        a = tmp[0]; b = tmp[1]; c = tmp[2];
                    } else {
                        a = (uint16_t)(base_idx + k0);
                        b = (uint16_t)(base_idx + k1);
                        c = (uint16_t)(base_idx + k2);
                    }
                    idx_buf[indices++] = a;
                    idx_buf[indices++] = b;
                    idx_buf[indices++] = c;
                }
            } else if (ptype == 4u && cnt >= 3u) {
                uint32_t t = cnt - 2u;
                tris += t;
                for (uint32_t k = 0; k < t; ++k) {
                    if (indices + 3u > idx_cap) { overflow = 1; break; }
                    uint32_t k0 = k, k1 = (k & 1u) ? (k + 2u) : (k + 1u), k2 = (k & 1u) ? (k + 1u) : (k + 2u);
                    uint16_t a, b, c;
                    if (ip && it == 1u) { a = ip[k0]; b = ip[k1]; c = ip[k2]; }
                    else if (ip && it == 2u) {
                        const uint16_t *p16 = (const uint16_t *)ip;
                        a = p16[k0]; b = p16[k1]; c = p16[k2];
                    } else {
                        a = (uint16_t)(base_idx + k0);
                        b = (uint16_t)(base_idx + k1);
                        c = (uint16_t)(base_idx + k2);
                    }
                    idx_buf[indices++] = a;
                    idx_buf[indices++] = b;
                    idx_buf[indices++] = c;
                }
            } else if (ptype == 5u && cnt >= 3u) {
                uint32_t t = cnt - 2u;
                tris += t;
                for (uint32_t k = 0; k < t; ++k) {
                    if (indices + 3u > idx_cap) { overflow = 1; break; }
                    uint16_t a, b, c;
                    if (ip && it == 1u) { a = ip[0]; b = ip[k + 1u]; c = ip[k + 2u]; }
                    else if (ip && it == 2u) {
                        const uint16_t *p16 = (const uint16_t *)ip;
                        a = p16[0]; b = p16[k + 1u]; c = p16[k + 2u];
                    } else {
                        a = (uint16_t)base_idx;
                        b = (uint16_t)(base_idx + k + 1u);
                        c = (uint16_t)(base_idx + k + 2u);
                    }
                    idx_buf[indices++] = a;
                    idx_buf[indices++] = b;
                    idx_buf[indices++] = c;
                }
            } else if (ptype == 6u && cnt >= 2u) {
                uint32_t q = cnt / 2u;
                tris += q * 2u;
                for (uint32_t k = 0; k < q; ++k) {
                    if (indices + 6u > idx_cap) { overflow = 1; break; }
                    uint16_t v0 = (uint16_t)(base_idx + k * 2u);
                    uint16_t v1 = (uint16_t)(base_idx + k * 2u + 1u);
                    idx_buf[indices++] = v0; idx_buf[indices++] = v1; idx_buf[indices++] = v1;
                    idx_buf[indices++] = v0; idx_buf[indices++] = v1; idx_buf[indices++] = v0;
                }
            }

            if (it == 0u) {
                batch_vcount += cnt;
                st.vaddr += cnt * vsz;
            } else {
                st.iaddr += cnt * (it == 1u ? 1u : 2u);
            }
        } else {
            kzodg_cpu_step_reg(&st, op, val, &dirty);
        }
    }
    if (indices) chk ^= (uint32_t)idx_buf[0] ^ ((uint32_t)idx_buf[indices - 1u] << 16);
    chk ^= draws ^ (tris << 8) ^ st.fbp ^ st.vaddr;
    out->words_read = words_read;
    out->draws = draws;
    out->prims = prims;
    out->verts = verts;
    out->tris = tris;
    out->indices = indices;
    out->overflow = overflow;
    out->checksum = chk;
}

typedef struct { uint32_t start, end; } KzodgByteRange;

static inline int kzodg_range_cmp(const void *pa, const void *pb) {
    const KzodgByteRange *a = (const KzodgByteRange *)pa;
    const KzodgByteRange *b = (const KzodgByteRange *)pb;
    if (a->start != b->start) return (a->start < b->start) ? -1 : 1;
    if (a->end != b->end) return (a->end < b->end) ? -1 : 1;
    return 0;
}

/* Part B3: Compare command list and all used vertex/index data byte by byte
 * against a previous-frame copy. */
static inline void kzodg_cpu_b3_diff(const uint32_t *list, uint32_t words,
                                     const uint8_t *mem, const uint8_t *prev_mem,
                                     uint32_t mem_len, uint32_t ram_base,
                                     KzodgByteRange *ranges_scratch, uint32_t ranges_cap,
                                     int deduplicate, KzodgCpuB3Result *out) {
    uint32_t list_bytes = words * 4u;
    uint32_t diffs = 0, prims = 0, n_ranges = 0, vdata_bytes = 0;
    if (memcmp(list, prev_mem, list_bytes) != 0) diffs++;

    KzodgCpuState st;
    memset(&st, 0, sizeof(st));

    for (uint32_t i = 0; i < words; ++i) {
        uint32_t w = list[i];
        uint32_t op = w >> 24;
        uint32_t val = w & 0xffffffu;
        if (op == 0x04u) {
            uint32_t cnt = val & 0xffffu;
            uint32_t it = 0;
            uint32_t vsz = kzodg_cpu_vtype_size(st.regs[0x12], &it);
            prims++;
            if (it == 0u) {
                uint32_t off = st.vaddr - ram_base;
                uint32_t len = cnt * vsz;
                if (st.vaddr >= ram_base && off <= mem_len && len <= mem_len - off) {
                    if (deduplicate && ranges_scratch && n_ranges < ranges_cap) {
                        ranges_scratch[n_ranges++] = (KzodgByteRange){ off, off + len };
                    } else {
                        vdata_bytes += len;
                        n_ranges++;
                        if (memcmp(mem + off, prev_mem + off, len) != 0) diffs++;
                    }
                }
                st.vaddr += len;
            } else {
                uint32_t ib = (it == 1u) ? 1u : 2u;
                uint32_t ioff = st.iaddr - ram_base;
                uint32_t ilen = cnt * ib;
                if (st.iaddr >= ram_base && ioff <= mem_len && ilen <= mem_len - ioff) {
                    uint32_t mx = 0;
                    if (it == 1u) {
                        for (uint32_t k = 0; k < cnt; ++k) if (mem[ioff + k] > mx) mx = mem[ioff + k];
                    } else {
                        const uint16_t *p16 = (const uint16_t *)(mem + ioff);
                        for (uint32_t k = 0; k < cnt; ++k) if (p16[k] > mx) mx = p16[k];
                    }
                    uint32_t voff = st.vaddr - ram_base;
                    uint32_t vlen = (mx + 1u) * vsz;
                    if (deduplicate && ranges_scratch && n_ranges + 1u < ranges_cap) {
                        ranges_scratch[n_ranges++] = (KzodgByteRange){ ioff, ioff + ilen };
                        if (st.vaddr >= ram_base && voff <= mem_len && vlen <= mem_len - voff)
                            ranges_scratch[n_ranges++] = (KzodgByteRange){ voff, voff + vlen };
                    } else {
                        vdata_bytes += ilen;
                        n_ranges++;
                        if (memcmp(mem + ioff, prev_mem + ioff, ilen) != 0) diffs++;
                        if (st.vaddr >= ram_base && voff <= mem_len && vlen <= mem_len - voff) {
                            vdata_bytes += vlen;
                            n_ranges++;
                            if (memcmp(mem + voff, prev_mem + voff, vlen) != 0) diffs++;
                        }
                    }
                }
                st.iaddr += ilen;
            }
        } else {
            kzodg_cpu_step_reg(&st, op, val, NULL);
        }
    }

    if (deduplicate && ranges_scratch && n_ranges > 0) {
        qsort(ranges_scratch, n_ranges, sizeof(KzodgByteRange), kzodg_range_cmp);
        uint32_t out_n = 0;
        uint32_t cur_s = ranges_scratch[0].start;
        uint32_t cur_e = ranges_scratch[0].end;
        for (uint32_t k = 1; k < n_ranges; ++k) {
            if (ranges_scratch[k].start <= cur_e) {
                if (ranges_scratch[k].end > cur_e) cur_e = ranges_scratch[k].end;
            } else {
                uint32_t len = cur_e - cur_s;
                vdata_bytes += len;
                if (memcmp(mem + cur_s, prev_mem + cur_s, len) != 0) diffs++;
                out_n++;
                cur_s = ranges_scratch[k].start;
                cur_e = ranges_scratch[k].end;
            }
        }
        uint32_t len = cur_e - cur_s;
        vdata_bytes += len;
        if (memcmp(mem + cur_s, prev_mem + cur_s, len) != 0) diffs++;
        out_n++;
        n_ranges = out_n;
    }

    out->words_read = words;
    out->prims = prims;
    out->list_bytes = list_bytes;
    out->vdata_bytes = vdata_bytes;
    out->total_bytes = list_bytes + vdata_bytes;
    out->ranges = n_ranges;
    out->diffs = diffs;
}

#endif
