/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Which surfaces lie at a pixel of a frame? For a frame that the plugin wrote on the Vita
 * (kz_live_dump) or a recording for the test app (.kzm): every draw that covers the pixel, in
 * drawing order, with its depth, and whether the depth test lets it through. Numbers only.
 * A dump holds a game's own data: it stays where it was made, only this text may leave.
 * gcc -std=gnu11 -O1 -static -I. dump_spot.c -o dump_spot -lm; dump_spot FILE X Y [X Y ...]   (X 0..959, Y 0..543) */
#include "kz_keep.h"
#include "kz_list.h"
#include "kz_state.h"
#include "kz_cull.h"
#include <stdio.h>
#include <stdlib.h>

enum { RAM = 64 * 1024 * 1024, ROOM = 1 << 20, KEPT = 1 << 20 };
static uint8_t *ram, *kept, vram[2 << 20], corner[1 << 23];
static uint32_t ram_bytes, kept_bytes, pool[1u << 22], *list, words, target;
static uint16_t index_[ROOM], all[ROOM];
static uint32_t was[16384];
static KzGroup groups[16384];
static KzTransfer transfers[4096];
static KzWork work;
static KzPlan plan;
static KzUploads uploads;
static KzClears clears;
static KzMeshes meshes;
static int yes(uint32_t a) { (void)a; return 1; }

static int read_file(const char *path) {
    uint32_t h[16];
    FILE *f = fopen(path, "rb");
    if (!f || fread(h, 32, 1, f) != 1) return 0;
    if (posix_memalign((void **)&ram, 64, RAM + 256)) return 0;
    memset(ram, 0, RAM + 256);
    if (h[0] == 0x314d5a4bu) { /* a recording: its list has to be followed first, as the plugin does */
        static KzKeep k; static KzGe ge; KzFlat to = { 0 }; KzList l;
        if (h[1] > RAM || fread(ram, 1, h[1], f) != h[1]) return 0;
        if (posix_memalign((void **)&kept, 64, KEPT) || !(list = malloc(4 << 20))) return 0;
        ram_bytes = h[1]; kept_bytes = KEPT; target = h[6];
        k.vram = vram; k.vram_ready = yes; to.ge = &ge; to.keep = &k;
        kz_keep_frame(&k, kept, KEPT);
        kz_flat_start(&to, list, 1 << 20);
        kz_ge_words(&ge, &to);
        kz_list_start(&l, 0x08000000u, 0x08000000u + h[3] * 4u);
        kz_walk(&l, &to, ram, 0x08000000u, h[1], 4000000u);
        kz_keep_over(&k, ram, 0x08000000u);
        words = to.words;
    } else if (h[0] == 0x32445a4bu && fread(h + 8, 32, 1, f) == 1 && h[1] <= RAM && h[11] == sizeof(KzGroup)) {
        uint32_t *marks = calloc(1, h[13]);
        if (!marks || fread(marks, 1, h[13], f) != h[13]) return 0;
        for (uint32_t p = 0; p < h[13] * 8u; ++p) if ((marks[p >> 5] >> (p & 31u) & 1u) && fread(ram + p * h[12], 1, h[12], f) != h[12]) return 0;
        list = malloc(h[2] * 4u);
        if (!list || fread(list, 4, h[2], f) != h[2]) return 0;
        fseek(f, (long)(h[4] * h[11] + sizeof(KzClears) + h[5] * 4u + h[6] * 2u + h[7]), SEEK_CUR); /* the Vita's own result: dump_check compares that */
        if (posix_memalign((void **)&kept, 64, h[8]) || fread(kept, 1, h[8], f) != h[8]) return 0;
        ram_bytes = h[1]; kept_bytes = h[8]; words = h[2]; target = h[3];
    } else return 0;
    fclose(f);
    return 1;
}

int main(int n, char **a) {
    static const uint8_t names[] = { 0x1e, 0xa0, 0xa8, 0xb8, 0xc2, 0xc3, 0xc6, 0xc7, 0xc9, 0x1d, 0x21, 0xdf, 0x22, 0xdb, 0x23, 0xde, 0xe7, 0x1f, 0x1c, 0x17, 0x9c, 0x9d, 0xd2, 0xd3, 0x44, 0x47, 0xd6, 0xd7 };
    if (n < 4 || !read_file(a[1])) { printf("dump_spot FILE X Y [X Y ...]; or not a frame of this build\n"); return 1; }
    KzOut o = { transfers, 4096, groups, 16384, index_, ROOM, pool, 1u << 22, corner, sizeof corner, NULL, kept, kept_bytes, &plan, &clears };
    KzStats s; KzCull c = { 0 };
    const KzVertices memory = { ram, kept, 0x08000000u, ram_bytes, KZ_OWN_BASE, kept_bytes };
    kz_plan(&plan, &uploads, list, words, target, &memory, NULL);
    kz_group(list, words, ram, ram_bytes, 0x08000000u, target, 1, &work, &o, &s);
    for (uint32_t i = 0; i < s.groups; ++i) was[i] = groups[i].count;
    memcpy(all, index_, sizeof all);
    kz_cull(&o, &s, ram, ram_bytes, 0x08000000u, &meshes, &c);
    printf("list %u, groups %u, left out %u of %u\n", words, s.groups, c.left_out, c.looked);
    for (int at = 2; at + 1 < n; at += 2) {
        const double px = (atof(a[at]) + 0.5) / 2.0, py = (atof(a[at + 1]) + 0.5) / 2.0;
        double z_there = -1.0;
        printf("\nPIXEL %s %s\n", a[at], a[at + 1]);
        for (uint32_t i = 0; i < s.groups; ++i) {
            const KzGroup *g = &groups[i];
            const uint32_t *const r = pool + g->state;
            uint32_t room = (uint32_t)sizeof corner - g->base, hits = 0;
            const uint8_t *const base = g->kind == KZ_TRIANGLES ? kz_there(&o, ram, ram_bytes, 0x08000000u, g->base, &room) : corner + g->base;
            const int through = (int)(g->vtype >> 23 & 1u), lines = g->kind == KZ_LINES;
            KzFormat f; kz_format(g->vtype, &f);
            KzCullView v;
            if (!through) kz_cull_view(r, pool + g->matrices, pool + g->bone, g->vtype, &v);
            const double ox = (r[0x4c] & 0xffffffu) / 16.0, oy = (r[0x4d] & 0xffffffu) / 16.0;
            if (!base || (r[0xd3] & 1u && !through)) continue;
            /* Lines are kept as six corners each: the first is one end, the last the other. */
            for (uint32_t k = 0; k + (lines ? 6u : 3u) <= was[i]; k += lines ? 6u : 3u) {
                double x[3], y[3], z[3], w[3], t[3][2] = { { 0 } };
                int bad = 0, near = 0;
                for (uint32_t j = 0; j < 3u; ++j) {
                    const uint32_t q = (uint32_t)all[g->first + k + (lines && j ? 5u : j)] * g->step;
                    if (q + g->size > room) { bad = 1; break; }
                    const uint8_t *const p = base + q;
                    if (through) {
                        float l[3] = { 0 };
                        for (uint32_t m = 0; m < 3u; ++m) {
                            if (f.unit[3] == 4u) memcpy(&l[m], p + f.position + m * 4u, 4);
                            else if (f.unit[3] == 2u) { int16_t e; memcpy(&e, p + f.position + m * 2u, 2); l[m] = m == 2u ? (float)(uint16_t)e : e; }
                        }
                        x[j] = l[0]; y[j] = l[1]; z[j] = l[2]; w[j] = 1.0;
                    } else {
                        const KzCullCorner e = kz_cull_corner(&v, p);
                        x[j] = e.x - ox * e.w; y[j] = e.y - oy * e.w; z[j] = e.z; w[j] = e.w;
                        near += e.near < 0.0f;
                    }
                    if (f.texcoord != 0xffffu) for (uint32_t m = 0; m < 2u; ++m) {
                        const uint8_t *const u = p + f.texcoord + m * f.unit[1];
                        if (f.unit[1] == 4u) { float e; memcpy(&e, u, 4); t[j][m] = e; }
                        else if (f.unit[1] == 2u) { int16_t e; memcpy(&e, u, 2); t[j][m] = e; }
                        else t[j][m] = *u;
                    }
                }
                if (bad) continue;
                double e[3], sum, depth, u = 0, tv = 0;
                if (lines) { /* a and b are the ends: within one and a half PSP pixels of it? */
                    if (w[0] <= 0 || w[1] <= 0) continue;
                    const double ax = x[0] / w[0], ay = y[0] / w[0], bx = x[1] / w[1] - ax, by = y[1] / w[1] - ay, l2 = bx * bx + by * by;
                    double m = l2 > 0 ? ((px - ax) * bx + (py - ay) * by) / l2 : 0;
                    m = m < 0 ? 0 : m > 1 ? 1 : m;
                    const double dx = ax + m * bx - px, dy = ay + m * by - py;
                    if (dx * dx + dy * dy > 2.25) continue;
                    depth = (1 - m) * z[0] / w[0] + m * z[1] / w[1]; sum = 1;
                } else {
                    for (int j = 0; j < 3; ++j) {
                        const int p = (j + 1) % 3, q = (j + 2) % 3;
                        const double x1 = x[p] - px * w[p], y1 = y[p] - py * w[p], x2 = x[q] - px * w[q], y2 = y[q] - py * w[q];
                        e[j] = x1 * y2 - x2 * y1;
                    }
                    sum = e[0] + e[1] + e[2];
                    if (sum == 0 || !((e[0] >= 0 && e[1] >= 0 && e[2] >= 0) || (e[0] <= 0 && e[1] <= 0 && e[2] <= 0))) continue;
                    const double ww = e[0] * w[0] + e[1] * w[1] + e[2] * w[2];
                    if (ww * sum <= 0) continue; /* behind the eye */
                    depth = (e[0] * z[0] + e[1] * z[1] + e[2] * z[2]) / ww;
                    for (int j = 0; j < 3; ++j) { u += e[j] * t[j][0] / sum; tv += e[j] * t[j][1] / sum; }
                }
                static KzPixel p; memset(&p, 0, sizeof p); kz_pixel(r, g->kind, &p);
                /* Is it still in the list after the triangles that can't be seen are left out? They keep their order. */
                int drawn = 0;
                for (uint32_t m = 0; m + 3u <= g->count && !drawn; m += 3u) drawn = !memcmp(index_ + g->first + m, all + g->first + k, 6);
                const double unit = floor(depth);
                const int passes = z_there < 0 ? 1 : p.depth_func == 0 ? 0 : p.depth_func == 1 ? 1 : p.depth_func == 2 ? unit == z_there : p.depth_func == 3 ? unit != z_there
                    : p.depth_func == 4 ? unit < z_there : p.depth_func == 5 ? unit <= z_there : p.depth_func == 6 ? unit > z_there : unit >= z_there;
                printf("group %u at %u kind %u%s vtype %06x tri %u of %u%s side %c near %d | depth %.3f there %.0f func %u %s write %u cull %u test %u op %u src %u dst %u | uv %.4f %.4f", i, g->at, g->kind, through ? " flat" : "", g->vtype, k / 3u, was[i] / 3u,
                    drawn ? "" : " LEFT OUT", sum > 0 ? '+' : '-', near, depth, z_there, p.depth_func, passes ? "PASSES" : "hidden", p.depth_write, p.cull, p.test, p.op, p.src, p.dst, u, tv);
                if (!lines) printf(" | corners %.2f,%.2f %.2f,%.2f %.2f,%.2f", x[0] / w[0], y[0] / w[0], x[1] / w[1], y[1] / w[1], x[2] / w[2], y[2] / w[2]);
                printf("\n");
                if (!hits++) { printf("   "); for (uint32_t m = 0; m < sizeof names; ++m) printf(" %02x=%06x", names[m], r[names[m]]); printf("\n"); }
                if (drawn && passes && p.depth_write) z_there = unit;
                if (hits >= 12u) { printf("    and more of this group\n"); break; }
            }
        }
    }
    return 0;
}
