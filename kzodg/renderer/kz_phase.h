/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What each of our threads is doing right now, one byte each: a store costs nothing, and
 * somebody who looks a thousand times a second learns where the time goes, waits for memory
 * included, which no count of instructions shows. Only with KZ_PHASES, else nothing. */
#ifndef KZODG_PHASE_H
#define KZODG_PHASE_H
#include <stdint.h>
enum { KZ_AT_CAPTURE, KZ_AT_GROUP, KZ_AT_CULL, KZ_AT_DRAW, KZ_THREADS };
enum { KZ_PHASE_KINDS = 10 }; /* 0: it waits for work */
#ifdef KZ_PHASES
extern volatile uint8_t kz_phase_now[KZ_THREADS];
#define KZ_PHASE(thread, n) ((void)(kz_phase_now[thread] = (n)))
#else
#define KZ_PHASE(thread, n) ((void)0)
#endif
#endif
