/*
 * pacing.c - source-frame / display-tick scheduler.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "pacing.h"

void fg_pacing_init(fg_pacing_t *p, uint64_t source_interval_ns, uint64_t start_ns) {
    if (!p)
        return;
    p->source_interval_ns = source_interval_ns;
    p->last_source_ns = start_ns;
    p->have_source = 0;
    p->real_count = 0;
    p->generated_count = 0;
    p->hold_count = 0;
}

fg_pace_action_t fg_pacing_tick(fg_pacing_t *p, uint64_t now_ns,
                                int source_ready, float *alpha) {
    uint64_t elapsed;

    if (!p)
        return FG_PACE_HOLD;
    if (source_ready) {
        p->last_source_ns = now_ns;
        p->have_source = 1;
        p->real_count++;
        if (alpha)
            *alpha = 0.0f;
        return FG_PACE_REAL;
    }
    if (!p->have_source || p->source_interval_ns == 0) {
        p->hold_count++;
        if (alpha)
            *alpha = 0.0f;
        return FG_PACE_HOLD;
    }
    elapsed = now_ns - p->last_source_ns;
    if (elapsed >= (p->source_interval_ns * 3u) / 2u) {
        p->hold_count++;
        if (alpha)
            *alpha = 0.0f;
        return FG_PACE_HOLD;
    }
    {
        double a = (double)elapsed / (double)p->source_interval_ns;
        if (a < 0.02)
            a = 0.02;
        if (a > 0.98)
            a = 0.98;
        if (alpha)
            *alpha = (float)a;
    }
    p->generated_count++;
    return FG_PACE_GENERATED;
}
