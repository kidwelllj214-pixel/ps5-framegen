/*
 * framegen.h - screen-space frame interpolation core (CPU prototype)
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#define FG_VERSION "0.2.0"

typedef struct fg_frame {
    uint32_t *pixels;   /* packed 0xAABBGGRR (little-endian RGBA bytes) */
    uint32_t width;
    uint32_t height;
    uint32_t stride;    /* in pixels */
} fg_frame_t;

typedef enum fg_mode {
    FG_MODE_BLEND = 0,   /* per-pixel temporal blend, cheapest */
    FG_MODE_MOTION = 1   /* block-matching motion compensation + blend */
} fg_mode_t;

typedef struct fg_params {
    fg_mode_t mode;
    uint32_t block_size;      /* full-res pixels, multiple of 4 (default 32) */
    int32_t search_radius;    /* full-res pixels, multiple of 4 (default 8) */
    uint32_t sad_threshold;   /* required per-sample SAD improvement (default 2) */
} fg_params_t;

typedef struct fg_stats {
    uint64_t blocks_total;
    uint64_t blocks_motion;
} fg_stats_t;

void fg_frame_init(fg_frame_t *f, uint32_t *buf, uint32_t w, uint32_t h);
void fg_default_params(fg_params_t *p);

/*
 * Generate one intermediate frame between prev (t=0) and cur (t=1).
 * Returns 0 on success, -1 on bad arguments / allocation failure.
 */
int fg_generate(const fg_frame_t *prev, const fg_frame_t *cur, fg_frame_t *out,
                float t, const fg_params_t *params, fg_stats_t *stats);

/* Mean squared error over R,G,B channels (alpha ignored). */
double fg_mse(const fg_frame_t *a, const fg_frame_t *b);
