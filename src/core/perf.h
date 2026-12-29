/*
 * perf.h - lightweight timing statistics.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#pragma once

#include <stdint.h>

typedef struct fg_perf {
    uint64_t samples;
    uint64_t total_ns;
    uint64_t max_ns;
    uint64_t min_ns;
    double ema_ns;
} fg_perf_t;

void fg_perf_init(fg_perf_t *p);
void fg_perf_add(fg_perf_t *p, uint64_t duration_ns);
double fg_perf_avg_ms(const fg_perf_t *p);
double fg_perf_max_ms(const fg_perf_t *p);
double fg_perf_ema_ms(const fg_perf_t *p);
