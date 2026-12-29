/* SPDX-License-Identifier: GPL-3.0-or-later */
/* PC host tests for probe_pipe.h. Optional arguments: GEPF files, for which
 * every triangle is checked against the PRIMs read one by one. */
#include "pass_filter.h"
#include "probe_pipe.h"
#include <stdio.h>
#undef NDEBUG
#include <assert.h>

#define RAM 0x08000000u
enum { GROUPS = 16384, INDICES = 1u << 20, POOL = 1u << 22 };
static KzpGroup groups[GROUPS];
static uint16_t indices[INDICES];
static uint32_t pool[POOL];
static KzpWork work;
static const KzpOut out = {groups, GROUPS, indices, INDICES, pool, POOL};

/* The three corners' addresses of every triangle, the plain way. The
 * reference keeps nothing between PRIMs but the registers. */
static uint64_t mix(uint64_t h, uint32_t v) { return (h ^ v) * 1099511628211ull; }
static uint64_t plain(const uint32_t *list, uint32_t words, const uint8_t *mem, uint32_t target, uint32_t *tris) {
    KzodgCpuState st;
    memset(&st, 0, sizeof st);
    uint64_t h = 14695981039346656037ull;
    *tris = 0;
    for (uint32_t i = 0; i < words; ++i) {
        uint32_t op = list[i] >> 24, val = list[i] & 0xffffffu;
        if (op != 4u) { kzodg_cpu_step_reg(&st, op, val, NULL); if (op == 0x13u) st.offset = val << 8; continue; }
        uint32_t it, size = kzodg_cpu_vtype_size(st.regs[0x12], &it), type = val >> 16 & 7u, n = val & 0xffffu, va = st.vaddr, ia = st.iaddr;
        if (it) st.iaddr += n * it; else st.vaddr += n * size;
        if ((st.regs[0x9c] & 0x1ffff0u) != target || type < 3u || type > 5u) continue;
        uint32_t t = type == 3u ? n / 3u : n > 2u ? n - 2u : 0u;
        for (uint32_t k = 0; k < t; ++k) {
            uint32_t c[3] = {type == 3u ? 3u*k : type == 4u ? k : 0u, type == 3u ? 3u*k + 1u : type == 4u ? k + 1u + (k & 1u) : k + 1u,
                type == 3u ? 3u*k + 2u : type == 4u ? k + 2u - (k & 1u) : k + 2u};
            for (int j = 0; j < 3; ++j) {
                uint32_t v = c[j];
                if (it == 1u) v = mem[ia - RAM + v];
                if (it == 2u) v = mem[ia - RAM + 2u*v] | (uint32_t)mem[ia - RAM + 2u*v + 1u] << 8;
                h = mix(h, va + v * size);
            }
            /* What it is drawn with. */
            h = mix(h, st.regs[0x12]); h = mix(h, st.regs[0xa0]); h = mix(h, st.regs[0xde]); h = mix(h, st.regs[0xdf]);
            for (int j = 0; j < 12; ++j) { h = mix(h, st.world[j]); h = mix(h, st.view[j]); h = mix(h, st.tgen[j]); }
            for (int j = 0; j < 16; ++j) h = mix(h, st.proj[j]);
            uint32_t bones = st.regs[0x12] >> 9 & 3u ? (st.regs[0x12] >> 14 & 7u) + 1u : 0u;
            for (uint32_t j = 0; j < bones * 12u; ++j) h = mix(h, st.bone[j]);
        }
        *tris += t;
    }
    return h;
}
static uint64_t grouped(const KzpStats *s) {
    uint64_t h = 14695981039346656037ull;
    for (uint32_t i = 0; i < s->groups; ++i) {
        const KzpGroup *g = &groups[i];
        if (g->kind != KZP_TRIANGLES) continue;
        const uint32_t *r = pool + g->state, *m = pool + g->matrices, *b = pool + g->bone;
        for (uint32_t k = 0; k < g->count; k += 3u) {
            for (uint32_t j = 0; j < 3u; ++j) h = mix(h, g->base + (uint32_t)indices[g->first + k + j] * g->step);
            h = mix(h, r[0x12]); h = mix(h, r[0xa0]); h = mix(h, r[0xde]); h = mix(h, r[0xdf]);
            for (int j = 0; j < 12; ++j) { h = mix(h, m[j]); h = mix(h, m[12 + j]); h = mix(h, m[40 + j]); }
            for (int j = 0; j < 16; ++j) h = mix(h, m[24 + j]);
            for (uint32_t j = 0; j < g->bones * 12u; ++j) h = mix(h, b[j]);
        }
    }
    return h;
}
static KzpStats both(const char *name, const uint32_t *list, uint32_t words, const uint8_t *mem, uint32_t bytes, uint32_t target) {
    KzpStats s = {0};
    uint32_t tris;
    uint64_t want = plain(list, words, mem, target & 0x1ffff0u, &tris);
    for (int small = 0; small < 2; ++small) {
        kzp_group(list, words, mem, bytes, RAM, target, small, &work, &out, &s);
        if (name) printf("%s small_step=%d prims=%u groups=%u tris=%u sprites=%u other=%u split(state=%u matrix=%u vertex=%u barrier=%u only_vertex=%u) sets(state=%u matrix=%u bone=%u) pool=%u bad=%u ovf=%u\n",
            name, small, s.prims, s.groups, s.tris, s.sprites, s.other, s.split_state, s.split_matrix, s.split_vertex, s.split_barrier,
            s.vertex_only, s.state_sets, s.matrix_sets, s.bone_sets, s.pool_words, s.bad_index, s.overflow);
        assert(!s.overflow && !s.bad_index);
        assert(grouped(&s) == want);
        assert(s.tris == tris + 2u * s.sprites);
    }
    return s;
}

int main(int argc, char **argv) {
    /* Vertices of 24 bytes (0x1be); strips at multiples of 16. */
    static uint32_t mem[4096];
    const uint32_t target = 0x0408c000u;
    uint32_t n = 0;
#define W(x) mem[n++] = (x)
    W(0x9c08c000u); W(0x9d040200u); W(0x120001beu); W(0x10080000u);
    W(0x01002000u); W(0x04040005u);                  /* 5 vertices: 120 bytes, the next at 128 */
    W(0xdf000032u); W(0xdf000032u);                  /* changes once */
    W(0x01002080u); W(0x04040004u);                  /* 1: new state */
    W(0xdf000032u); W(0x01002100u); W(0x04040004u);  /* the same value: joins with the small step */
    W(0xdf000001u); W(0xdf000032u); W(0x04030006u);  /* there and back: joins, a list behind a strip */
    W(0x3a000000u); W(0x3b3f8000u); W(0x01002200u); W(0x04050006u); /* 2: a world matrix */
    W(0x2a000000u); W(0x2b3f8000u); W(0x04040003u);  /* bones the format does not use: joins */
    W(0x9c161800u); W(0x04040003u); W(0x9c08c000u); W(0x04040003u); /* 3: another target between */
    W(0xea000001u); W(0x04040003u);                  /* 4: a transfer between */
    W(0x120009beu); W(0x02003000u); W(0x01002000u); W(0x04040006u); /* 5: 8 bit indices */
    W(0x120011beu); W(0x02003010u); W(0x01002010u); W(0x04030006u); /* 6: 16 bit indices, their own format */
    W(0x120007beu); W(0x01002000u); W(0x04040003u); /* 7: a weight */
    W(0x2a000000u); W(0x2b400000u); W(0x04040003u); /* 8: its bone changes */
    W(0x0f000000u); W(0x0c000000u);
    static const uint8_t bytes[6] = {0, 3, 1, 2, 5, 4};
    static const uint16_t shorts[6] = {7, 2, 1, 0, 300, 4};
    memcpy((uint8_t *)mem + 0x3000, bytes, sizeof bytes);
    memcpy((uint8_t *)mem + 0x3010, shorts, sizeof shorts);
    KzpStats s = both(NULL, mem, n, (const uint8_t *)mem, sizeof mem, target);
    assert(s.groups == 9u);
    kzp_group(mem, n, (const uint8_t *)mem, sizeof mem, RAM, target, 0, &work, &out, &s);
    assert(s.groups > 9u);

    for (int i = 1; i < argc; ++i) {
        FILE *f = fopen(argv[i], "rb");
        uint32_t h[8];
        assert(f && fread(h, 4, 8, f) == 8 && h[0] == 0x46504547u);
        uint8_t *m = malloc(h[1]);
        assert(m && fread(m, 1, h[1], f) == h[1]);
        fclose(f);
        const char *slash = strrchr(argv[i], '/');
        both(slash ? slash + 1 : argv[i], (const uint32_t *)(const void *)m, h[3], m, h[1], h[6]);
        free(m);
    }
    puts("kzodg_probe pipe tests: PASS");
    return 0;
}
