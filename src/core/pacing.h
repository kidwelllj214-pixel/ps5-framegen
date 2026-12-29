/*
 * pacing.h - source-frame / display-tick scheduler for frame generation.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#pragma once

#include <stdint.h>

typedef enum fg_pace_action {
    FG_PACE_HOLD = 0,       /* reuse last output frame (source is late or none) */
    FG_PACE_REAL = 1,       /* a new source frame is available */
    FG_PACE_GENERATED = 2   /* synthesize an in-between frame */
} fg_pace_action_t;

typedef struct fg_pacing {
    uint64_t source_interval_ns;
    uint64_t last_source_ns;
    int have_source;
    uint64_t real_count;
    uint64_t generated_count;
    uint64_t hold_count;
} fg_pacing_t;

void fg_pacing_init(fg_pacing_t *p, uint64_t source_interval_ns, uint64_t start_ns);

/*
 * Call once per display (output) tick.
 * source_ready != 0 means the application has produced a new frame.
 * For FG_PACE_GENERATED, *alpha receives the interpolation position in (0,1).
 */
fg_pace_action_t fg_pacing_tick(fg_pacing_t *p, uint64_t now_ns,
                                int source_ready, float *alpha);
