/*
 * perf.c - lightweight timing statistics.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "perf.h"

void fg_perf_init(fg_perf_t *p) {
    if (!p)
        return;
    p->samples = 0;
    p->total_ns = 0;
    p->max_ns = 0;
    p->min_ns = 0;
    p->ema_ns = 0.0;
}

void fg_perf_add(fg_perf_t *p, uint64_t duration_ns) {
    if (!p)
        return;
    if (p->samples == 0 || duration_ns < p->min_ns)
        p->min_ns = duration_ns;
    if (duration_ns > p->max_ns)
        p->max_ns = duration_ns;
    p->total_ns += duration_ns;
    p->samples++;
    if (p->samples == 1)
        p->ema_ns = (double)duration_ns;
    else
        p->ema_ns = p->ema_ns * 0.9 + (double)duration_ns * 0.1;
}

double fg_perf_avg_ms(const fg_perf_t *p) {
    if (!p || p->samples == 0)
        return 0.0;
    return (double)p->total_ns / (double)p->samples / 1e6;
}

double fg_perf_max_ms(const fg_perf_t *p) {
    if (!p)
        return 0.0;
    return (double)p->max_ns / 1e6;
}

double fg_perf_ema_ms(const fg_perf_t *p) {
    if (!p)
        return 0.0;
    return p->ema_ns / 1e6;
}
