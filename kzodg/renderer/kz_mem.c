/* SPDX-License-Identifier: GPL-3.0-or-later */
/* memcpy, memmove and memset for the plugin. Without these it gets the ones of Rust's
 * compiler-builtins, which go word by word (weak, so ours take their place). Much of what we
 * copy is not in the cache or never was: the PSP's memory isn't cached at all, where a burst
 * of 64 bytes costs about as much as a word, and the Vita's own prefetching is switched off
 * for the rest, so it is asked for here. */
#include <stddef.h>
#include <stdint.h>

#if defined(__arm__) && defined(__ARM_NEON)
#define KZ_PLAIN __attribute__((used, optimize("no-tree-loop-distribute-patterns")))

KZ_PLAIN void *memcpy(void *restrict to, const void *restrict from, size_t n) {
    uint8_t *d = to;
    const uint8_t *s = from;
    if (n >= 16u) {
        while ((uintptr_t)d & 7u) { *d++ = *s++; --n; }
        if (n >= 64u) {
            uint32_t blocks = n / 64u;
            n &= 63u;
            if (!((uintptr_t)s & 7u))
                __asm__ volatile("1: pld [%1, #192]\n\tpld [%1, #224]\n\tvldmia %1!, {d0-d7}\n\tsubs %2, %2, #1\n\tvstmia %0!, {d0-d7}\n\tbne 1b"
                                 : "+r"(d), "+r"(s), "+r"(blocks) : : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory");
            else
                __asm__ volatile("1: pld [%1, #192]\n\tpld [%1, #224]\n\tvld1.8 {d0-d3}, [%1]!\n\tvld1.8 {d4-d7}, [%1]!\n\tsubs %2, %2, #1\n\tvstmia %0!, {d0-d7}\n\tbne 1b"
                                 : "+r"(d), "+r"(s), "+r"(blocks) : : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory");
        }
        for (; n >= 8u; n -= 8u)
            __asm__ volatile("vld1.8 {d0}, [%1]!\n\tvst1.8 {d0}, [%0]!" : "+r"(d), "+r"(s) : : "d0", "memory");
    }
    if (!(((uintptr_t)d | (uintptr_t)s) & 3u))
        for (; n >= 4u; n -= 4u, d += 4, s += 4) *(volatile uint32_t *)(void *)d = *(const volatile uint32_t *)(const void *)s;
    while (n--) *d++ = *s++;
    return to;
}

KZ_PLAIN void *memmove(void *to, const void *from, size_t n) {
    /* What is read is read before anything is written behind it: forwards is right wherever `to` isn't inside. */
    if ((uintptr_t)to - (uintptr_t)from >= n) return memcpy(to, from, n);
    uint8_t *d = (uint8_t *)to + n;
    const uint8_t *s = (const uint8_t *)from + n;
    for (; n >= 8u; n -= 8u) {
        d -= 8; s -= 8;
        __asm__ volatile("vld1.8 {d0}, [%1]\n\tvst1.8 {d0}, [%0]" : : "r"(d), "r"(s) : "d0", "memory");
    }
    while (n--) *--d = *--s;
    return to;
}

KZ_PLAIN void *memset(void *to, int value, size_t n) {
    uint8_t *d = to;
    const uint8_t v = (uint8_t)value;
    if (n >= 16u) {
        while ((uintptr_t)d & 7u) { *d++ = v; --n; }
        uint32_t blocks = n / 64u;
        if (blocks)
            __asm__ volatile("vdup.8 q0, %2\n\tvmov q1, q0\n\tvmov q2, q0\n\tvmov q3, q0\n1: subs %1, %1, #1\n\tvstmia %0!, {d0-d7}\n\tbne 1b"
                             : "+r"(d), "+r"(blocks) : "r"(v) : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "cc", "memory");
        const uint32_t word = v * 0x01010101u;
        for (n &= 63u; n >= 4u; n -= 4u, d += 4) *(volatile uint32_t *)(void *)d = word;
    }
    while (n--) *d++ = v;
    return to;
}
#endif
