/*
 * framegen.c - screen-space frame interpolation (CPU prototype).
 *
 * Two paths:
 *   FG_MODE_BLEND  - per-pixel temporal blend between prev and cur.
 *   FG_MODE_MOTION - block matching on a 1/4-resolution luma grid, then
 *                    motion-compensated blend toward the midpoint.
 *
 * The motion path deliberately avoids reading game code or GPU resources;
 * it only touches pixel buffers handed to it. That makes it usable with
 * execute-only (XOM) retail games if a frame source is ever attached.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "framegen.h"

#include <stdlib.h>
#include <string.h>

static inline uint32_t blend_px(uint32_t a, uint32_t b, uint32_t w) {
    uint32_t rb, ga;
    /* w = weight of b in 0..256, applied per channel */
    rb = (((a & 0x00ff00ffu) * (256u - w) + (b & 0x00ff00ffu) * w + 0x00800080u) >> 8)
         & 0x00ff00ffu;
    ga = ((((a >> 8) & 0x00ff00ffu) * (256u - w) + ((b >> 8) & 0x00ff00ffu) * w + 0x00800080u) >> 8)
         & 0x00ff00ffu;
    return rb | (ga << 8);
}

static uint32_t weight_from_t(float t) {
    uint32_t w;
    if (t <= 0.0f)
        return 0;
    if (t >= 1.0f)
        return 256;
    w = (uint32_t)(t * 256.0f + 0.5f);
    if (w > 256)
        w = 256;
    return w;
}

static int round_off(float v) {
    return (int)(v + (v >= 0.0f ? 0.5f : -0.5f));
}

static int check_frames(const fg_frame_t *prev, const fg_frame_t *cur,
                        const fg_frame_t *out) {
    if (!prev || !cur || !out)
        return -1;
    if (!prev->pixels || !cur->pixels || !out->pixels)
        return -1;
    if (prev->width == 0 || prev->height == 0 || prev->width != cur->width ||
        prev->height != cur->height || out->width != prev->width ||
        out->height != prev->height)
        return -1;
    if (prev->stride < prev->width || cur->stride < cur->width ||
        out->stride < out->width)
        return -1;
    return 0;
}

static void blend_frames(const fg_frame_t *prev, const fg_frame_t *cur,
                         fg_frame_t *out, float t) {
    uint32_t wq = weight_from_t(t);
    uint32_t w = prev->width;
    uint32_t h = prev->height;
    uint32_t y, x;

    for (y = 0; y < h; y++) {
        const uint32_t *a = prev->pixels + (size_t)y * prev->stride;
        const uint32_t *b = cur->pixels + (size_t)y * cur->stride;
        uint32_t *o = out->pixels + (size_t)y * out->stride;

        if (wq == 0) {
            memcpy(o, a, (size_t)w * sizeof(uint32_t));
        } else if (wq == 256) {
            memcpy(o, b, (size_t)w * sizeof(uint32_t));
        } else {
            for (x = 0; x < w; x++)
                o[x] = blend_px(a[x], b[x], wq);
        }
    }
}

typedef struct fg_mv {
    int16_t dx, dy;   /* quarter-resolution offset of prev vs cur */
} fg_mv_t;

static uint8_t luma_of(uint32_t px) {
    uint32_t r = px & 0xffu;
    uint32_t g = (px >> 8) & 0xffu;
    uint32_t b = (px >> 16) & 0xffu;
    return (uint8_t)((r * 77u + g * 150u + b * 29u) >> 8);
}

static void luma_quarter(const fg_frame_t *f, uint8_t *dst,
                         uint32_t qw, uint32_t qh) {
    uint32_t qy, qx;
    for (qy = 0; qy < qh; qy++) {
        uint32_t y = qy * 4u;
        const uint32_t *row;
        if (y >= f->height)
            y = f->height - 1u;
        row = f->pixels + (size_t)y * f->stride;
        for (qx = 0; qx < qw; qx++) {
            uint32_t x = qx * 4u;
            if (x >= f->width)
                x = f->width - 1u;
            dst[(size_t)qy * qw + qx] = luma_of(row[x]);
        }
    }
}

static int motion_field(const fg_frame_t *prev, const fg_frame_t *cur,
                        const fg_params_t *p, fg_mv_t **out_mv,
                        uint32_t *out_bw, uint32_t *out_bh,
                        uint32_t *out_bs) {
    uint32_t w = prev->width;
    uint32_t h = prev->height;
    uint32_t qw = (w + 3u) / 4u;
    uint32_t qh = (h + 3u) / 4u;
    uint32_t bs = p->block_size;
    uint32_t qb, bw, bh, bx, by;
    int radius;
    uint8_t *lq_prev = NULL, *lq_cur = NULL;
    fg_mv_t *mv = NULL;
    int pass;

    if (bs < 4u)
        bs = 4u;
    bs &= ~3u;
    if (bs < 4u)
        bs = 4u;
    qb = bs / 4u;
    bw = (w + bs - 1u) / bs;
    bh = (h + bs - 1u) / bs;
    radius = p->search_radius / 4;
    if (radius < 0)
        radius = 0;
    if (radius > 8)
        radius = 8;

    lq_prev = (uint8_t *)malloc((size_t)qw * qh);
    lq_cur = (uint8_t *)malloc((size_t)qw * qh);
    mv = (fg_mv_t *)calloc((size_t)bw * bh, sizeof(*mv));
    if (!lq_prev || !lq_cur || !mv) {
        free(lq_prev);
        free(lq_cur);
        free(mv);
        return -1;
    }

    luma_quarter(prev, lq_prev, qw, qh);
    luma_quarter(cur, lq_cur, qw, qh);

    for (by = 0; by < bh; by++) {
        for (bx = 0; bx < bw; bx++) {
            uint32_t qx0 = bx * qb;
            uint32_t qy0 = by * qb;
            uint32_t qx1 = qx0 + qb;
            uint32_t qy1 = qy0 + qb;
            uint32_t area;
            uint32_t best_sad = 0xffffffffu;
            uint32_t static_sad = 0xffffffffu;
            int best_dx = 0, best_dy = 0;
            int dx, dy;

            if (qx1 > qw)
                qx1 = qw;
            if (qy1 > qh)
                qy1 = qh;
            area = (qx1 - qx0) * (qy1 - qy0);
            if (area == 0)
                continue;

            for (dy = -radius; dy <= radius; dy++) {
                int py0 = (int)qy0 + dy;
                int py1 = (int)qy1 + dy;
                if (py0 < 0 || py1 > (int)qh)
                    continue;
                for (dx = -radius; dx <= radius; dx++) {
                    int px0 = (int)qx0 + dx;
                    int px1 = (int)qx1 + dx;
                    uint32_t sad = 0, yy, xx;

                    if (px0 < 0 || px1 > (int)qw)
                        continue;
                    for (yy = 0; yy < qy1 - qy0; yy++) {
                        const uint8_t *crow = lq_cur + (size_t)(qy0 + yy) * qw + qx0;
                        const uint8_t *prow = lq_prev + (size_t)(py0 + (int)yy) * qw +
                                              (size_t)px0;
                        for (xx = 0; xx < qx1 - qx0; xx++) {
                            int d = (int)crow[xx] - (int)prow[xx];
                            sad += (uint32_t)(d < 0 ? -d : d);
                        }
                    }
                    if (dx == 0 && dy == 0)
                        static_sad = sad;
                    if (sad < best_sad) {
                        best_sad = sad;
                        best_dx = dx;
                        best_dy = dy;
                    }
                }
            }

            if ((best_dx != 0 || best_dy != 0) && static_sad != 0xffffffffu &&
                static_sad > best_sad &&
                (static_sad - best_sad) > p->sad_threshold * area) {
                mv[(size_t)by * bw + bx].dx = (int16_t)best_dx;
                mv[(size_t)by * bw + bx].dy = (int16_t)best_dy;
            }
        }
    }

    /* Motion propagation: fill flat/unmatched blocks from agreeing neighbours. */
    for (pass = 0; pass < 2; pass++) {
        for (by = 0; by < bh; by++) {
            for (bx = 0; bx < bw; bx++) {
                fg_mv_t *m = &mv[(size_t)by * bw + bx];
                fg_mv_t n[4];
                int nn = 0, i, j;
                if (m->dx != 0 || m->dy != 0)
                    continue;
                if (bx > 0) n[nn++] = mv[(size_t)by * bw + (bx - 1)];
                if (bx + 1 < bw) n[nn++] = mv[(size_t)by * bw + (bx + 1)];
                if (by > 0) n[nn++] = mv[(size_t)(by - 1) * bw + bx];
                if (by + 1 < bh) n[nn++] = mv[(size_t)(by + 1) * bw + bx];
                for (i = 0; i < nn; i++) {
                    int agree = 0;
                    if (n[i].dx == 0 && n[i].dy == 0)
                        continue;
                    for (j = 0; j < nn; j++) {
                        if (n[j].dx == n[i].dx && n[j].dy == n[i].dy)
                            agree++;
                    }
                    if (agree >= 2) {
                        m->dx = n[i].dx;
                        m->dy = n[i].dy;
                        break;
                    }
                }
            }
        }
    }

    free(lq_prev);
    free(lq_cur);
    *out_mv = mv;
    *out_bw = bw;
    *out_bh = bh;
    *out_bs = bs;
    return 0;
}

static void motion_frames(const fg_frame_t *prev, const fg_frame_t *cur,
                          fg_frame_t *out, float t, const fg_params_t *p,
                          fg_stats_t *stats) {
    fg_mv_t *mv = NULL;
    uint32_t bw = 0, bh = 0, bs = 0;
    uint32_t w = prev->width;
    uint32_t h = prev->height;
    uint32_t wq = weight_from_t(t);
    uint32_t by, bx;
    uint64_t moving = 0;

    if (motion_field(prev, cur, p, &mv, &bw, &bh, &bs) != 0) {
        blend_frames(prev, cur, out, t);
        if (stats) {
            stats->blocks_total = 0;
            stats->blocks_motion = 0;
        }
        return;
    }

    for (by = 0; by < bh; by++) {
        uint32_t y0 = by * bs;
        uint32_t y1 = y0 + bs;
        if (y1 > h)
            y1 = h;
        for (bx = 0; bx < bw; bx++) {
            uint32_t x0 = bx * bs;
            uint32_t x1 = x0 + bs;
            fg_mv_t m = mv[(size_t)by * bw + bx];
            uint32_t y;

            if (x1 > w)
                x1 = w;
            if (m.dx != 0 || m.dy != 0) {
                int d_full_x = -(int)m.dx * 4;
                int d_full_y = -(int)m.dy * 4;
                int poffx = round_off(-t * (float)d_full_x);
                int poffy = round_off(-t * (float)d_full_y);
                int coffx = round_off((1.0f - t) * (float)d_full_x);
                int coffy = round_off((1.0f - t) * (float)d_full_y);
                moving++;
                for (y = y0; y < y1; y++) {
                    int py = (int)y + poffy;
                    int cy = (int)y + coffy;
                    const uint32_t *prow;
                    const uint32_t *crow;
                    uint32_t *orow = out->pixels + (size_t)y * out->stride;
                    uint32_t x;
                    if (py < 0) py = 0;
                    if (py >= (int)h) py = (int)h - 1;
                    if (cy < 0) cy = 0;
                    if (cy >= (int)h) cy = (int)h - 1;
                    prow = prev->pixels + (size_t)py * prev->stride;
                    crow = cur->pixels + (size_t)cy * cur->stride;
                    for (x = x0; x < x1; x++) {
                        int px = (int)x + poffx;
                        int cx = (int)x + coffx;
                        if (px < 0) px = 0;
                        if (px >= (int)w) px = (int)w - 1;
                        if (cx < 0) cx = 0;
                        if (cx >= (int)w) cx = (int)w - 1;
                        orow[x] = blend_px(prow[px], crow[cx], wq);
                    }
                }
            } else {
                for (y = y0; y < y1; y++) {
                    const uint32_t *a = prev->pixels + (size_t)y * prev->stride;
                    const uint32_t *b = cur->pixels + (size_t)y * cur->stride;
                    uint32_t *o = out->pixels + (size_t)y * out->stride;
                    uint32_t x;
                    for (x = x0; x < x1; x++)
                        o[x] = blend_px(a[x], b[x], wq);
                }
            }
        }
    }

    if (stats) {
        stats->blocks_total = (uint64_t)bw * bh;
        stats->blocks_motion = moving;
    }
    free(mv);
}

void fg_frame_init(fg_frame_t *f, uint32_t *buf, uint32_t w, uint32_t h) {
    if (!f)
        return;
    f->pixels = buf;
    f->width = w;
    f->height = h;
    f->stride = w;
}

void fg_default_params(fg_params_t *p) {
    if (!p)
        return;
    p->mode = FG_MODE_BLEND;
    p->block_size = 32;
    p->search_radius = 8;
    p->sad_threshold = 2;
}

int fg_generate(const fg_frame_t *prev, const fg_frame_t *cur, fg_frame_t *out,
                float t, const fg_params_t *params, fg_stats_t *stats) {
    fg_params_t defaults;

    if (check_frames(prev, cur, out) != 0)
        return -1;
    if (!params) {
        fg_default_params(&defaults);
        params = &defaults;
    }
    if (stats) {
        stats->blocks_total = 0;
        stats->blocks_motion = 0;
    }
    if (t <= 0.0f) {
        blend_frames(prev, cur, out, 0.0f);
        return 0;
    }
    if (t >= 1.0f) {
        blend_frames(prev, cur, out, 1.0f);
        return 0;
    }
    if (params->mode == FG_MODE_MOTION)
        motion_frames(prev, cur, out, t, params, stats);
    else
        blend_frames(prev, cur, out, t);
    return 0;
}

double fg_mse(const fg_frame_t *a, const fg_frame_t *b) {
    uint32_t w, h, y, x;
    double sum = 0.0;

    if (check_frames(a, b, a) != 0) {
        /* check_frames requires out==a with matching dimensions; it is fine */
    }
    if (!a || !b || !a->pixels || !b->pixels || a->width != b->width ||
        a->height != b->height)
        return -1.0;
    w = a->width;
    h = a->height;
    for (y = 0; y < h; y++) {
        const uint32_t *pa = a->pixels + (size_t)y * a->stride;
        const uint32_t *pb = b->pixels + (size_t)y * b->stride;
        for (x = 0; x < w; x++) {
            uint32_t va = pa[x], vb = pb[x];
            int dr = (int)(va & 0xffu) - (int)(vb & 0xffu);
            int dg = (int)((va >> 8) & 0xffu) - (int)((vb >> 8) & 0xffu);
            int db = (int)((va >> 16) & 0xffu) - (int)((vb >> 16) & 0xffu);
            sum += (double)dr * dr + (double)dg * dg + (double)db * db;
        }
    }
    return sum / (3.0 * (double)w * (double)h);
}
