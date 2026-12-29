/*
 * test_main.c - host-side tests and benchmarks for the ps5-framegen core.
 *
 * Build: cc -O2 -std=c11 -Wall -Wextra -Werror -Isrc -Isrc/core \
 *            tests/test_main.c src/core/framegen.c src/core/pacing.c \
 *            src/core/perf.c src/core/scene.c src/core/tilemap.c -lm \
 *            -o build/test_framegen
 */
#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "framegen.h"
#include "pacing.h"
#include "perf.h"
#include "scene.h"
#include "tilemap.h"

static int g_failures = 0;

#define CHECK(cond, name, ...)                                                \
    do {                                                                      \
        if (cond) {                                                           \
            printf("PASS  %s\n", (name));                                     \
        } else {                                                              \
            printf("FAIL  %s: ", (name));                                     \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            g_failures++;                                                     \
        }                                                                     \
    } while (0)

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static double mse_to_psnr(double mse) {
    if (mse <= 0.0)
        return 99.0;
    return 10.0 * log10((255.0 * 255.0) / mse);
}

static void test_blend(void) {
    uint32_t a[8], b[8], o[8];
    fg_frame_t fa, fb, fo;
    uint32_t i;

    for (i = 0; i < 8; i++) {
        a[i] = 0x10203040u;
        b[i] = 0x50607080u;
    }
    fg_frame_init(&fa, a, 8, 1);
    fg_frame_init(&fb, b, 8, 1);
    fg_frame_init(&fo, o, 8, 1);

    CHECK(fg_generate(&fa, &fb, &fo, 0.5f, NULL, NULL) == 0, "blend generate", "rc");
    CHECK(o[0] == 0x30405060u, "blend midpoint average", "got 0x%08x expected 0x30405060", o[0]);
    CHECK(fg_generate(&fa, &fb, &fo, 0.0f, NULL, NULL) == 0 && o[3] == a[3],
          "blend t=0 equals prev", "got 0x%08x", o[3]);
    CHECK(fg_generate(&fa, &fb, &fo, 1.0f, NULL, NULL) == 0 && o[3] == b[3],
          "blend t=1 equals cur", "got 0x%08x", o[3]);
    CHECK(fg_mse(&fa, &fa) == 0.0, "mse identical is zero", "not zero");
}

static void test_motion_quality(void) {
    const uint32_t w = 320, h = 180;
    uint32_t *pb = (uint32_t *)malloc((size_t)w * h * 4);
    uint32_t *cb = (uint32_t *)malloc((size_t)w * h * 4);
    uint32_t *ib = (uint32_t *)malloc((size_t)w * h * 4);
    uint32_t *ob = (uint32_t *)malloc((size_t)w * h * 4);
    fg_frame_t prev, cur, ideal, out;
    fg_params_t params;
    fg_stats_t stats;
    double blend_mse, motion_mse;

    if (!pb || !cb || !ib || !ob) {
        printf("FAIL  motion quality: allocation failed\n");
        g_failures++;
        free(pb); free(cb); free(ib); free(ob);
        return;
    }
    fg_scene_motion_pair(pb, cb, ib, w, h);
    fg_frame_init(&prev, pb, w, h);
    fg_frame_init(&cur, cb, w, h);
    fg_frame_init(&ideal, ib, w, h);
    fg_frame_init(&out, ob, w, h);

    fg_default_params(&params);
    params.mode = FG_MODE_BLEND;
    fg_generate(&prev, &cur, &out, 0.5f, &params, NULL);
    blend_mse = fg_mse(&out, &ideal);

    params.mode = FG_MODE_MOTION;
    memset(&stats, 0, sizeof(stats));
    fg_generate(&prev, &cur, &out, 0.5f, &params, &stats);
    motion_mse = fg_mse(&out, &ideal);

    printf("INFO  synthetic motion: blend MSE=%.3f (PSNR %.2f dB), motion MSE=%.3f (PSNR %.2f dB), moving blocks=%llu/%llu\n",
           blend_mse, mse_to_psnr(blend_mse), motion_mse, mse_to_psnr(motion_mse),
           (unsigned long long)stats.blocks_motion,
           (unsigned long long)stats.blocks_total);
    CHECK(blend_mse > 1.0, "blend shows ghosting on moving square", "blend mse %.3f", blend_mse);
    CHECK(motion_mse * 4.0 < blend_mse, "motion compensation beats blend by >4x MSE",
          "motion %.3f blend %.3f", motion_mse, blend_mse);
    CHECK(motion_mse < 200.0, "motion frame PSNR is reasonable (>26 dB)",
          "mse %.3f", motion_mse);
    CHECK(stats.blocks_motion > 0 && stats.blocks_motion <= stats.blocks_total,
          "motion stats sane", "moving=%llu total=%llu",
          (unsigned long long)stats.blocks_motion,
          (unsigned long long)stats.blocks_total);

    free(pb); free(cb); free(ib); free(ob);
}

static void test_pacing(void) {
    fg_pacing_t p;
    uint64_t interval = 33333333ull;
    uint64_t tick_ns = 16666667ull;
    float alpha = 0.0f;
    int i;

    fg_pacing_init(&p, interval, 0);
    for (i = 0; i < 60; i++) {
        fg_pace_action_t a = fg_pacing_tick(&p, (uint64_t)i * tick_ns, (i % 2) == 0, &alpha);
        if ((i % 2) == 0 && a != FG_PACE_REAL) {
            printf("FAIL  pacing real at tick %d (action %d)\n", i, (int)a);
            g_failures++;
            return;
        }
        if ((i % 2) == 1 && a != FG_PACE_GENERATED) {
            printf("FAIL  pacing generated at tick %d (action %d)\n", i, (int)a);
            g_failures++;
            return;
        }
        if (a == FG_PACE_GENERATED && (alpha < 0.45f || alpha > 0.55f)) {
            printf("FAIL  pacing alpha %.3f not near 0.5\n", alpha);
            g_failures++;
            return;
        }
    }
    CHECK(p.real_count == 30 && p.generated_count == 30 && p.hold_count == 0,
          "pacing 30->60 split", "real=%llu gen=%llu hold=%llu",
          (unsigned long long)p.real_count,
          (unsigned long long)p.generated_count,
          (unsigned long long)p.hold_count);

    fg_pacing_init(&p, interval, 0);
    (void)fg_pacing_tick(&p, 0, 1, &alpha);
    CHECK(fg_pacing_tick(&p, 60000000ull, 0, &alpha) == FG_PACE_HOLD,
          "pacing holds when source is late", "expected HOLD");
    CHECK(p.hold_count == 1, "pacing late-source hold counted", "hold=%llu",
          (unsigned long long)p.hold_count);
}

static void test_perf(void) {
    fg_perf_t p;
    fg_perf_init(&p);
    fg_perf_add(&p, 1000);
    fg_perf_add(&p, 3000);
    CHECK(p.samples == 2, "perf samples", "samples=%llu", (unsigned long long)p.samples);
    CHECK(fg_perf_avg_ms(&p) > 0.00199 && fg_perf_avg_ms(&p) < 0.00201,
          "perf avg", "avg=%.6f", fg_perf_avg_ms(&p));
    CHECK(fg_perf_max_ms(&p) > 0.00299 && fg_perf_max_ms(&p) < 0.00301,
          "perf max", "max=%.6f", fg_perf_max_ms(&p));
}

static void test_tilemap(void) {
    const uint32_t w = 128, h = 32;
    uint32_t *src = (uint32_t *)malloc((size_t)w * h * sizeof(uint32_t));
    size_t bytes = fg_tilemap_buffer_bytes(w, h);
    uint32_t *dst = (uint32_t *)calloc(bytes / sizeof(uint32_t), sizeof(uint32_t));
    fg_tilemap_t t;
    uint32_t x, y;
    int ok_match = 1, ok_unique = 1;
    unsigned char *seen;

    if (!src || !dst || fg_tilemap_init(&t, w, h) != 0) {
        printf("FAIL  tilemap init/allocation failed\n");
        g_failures++;
        free(src); free(dst);
        return;
    }
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            src[(size_t)y * w + x] = 0x01000000u | (y << 12) | x;

    fg_tilemap_blit(&t, src, w, dst);

    for (y = 0; y < h && ok_match; y++) {
        for (x = 0; x < w; x++) {
            uint32_t idx = fg_tile_index(&t, x, y);
            if (idx >= bytes / sizeof(uint32_t) || dst[idx] != src[(size_t)y * w + x]) {
                ok_match = 0;
                printf("FAIL  tilemap pixel %u,%u idx=%u got=0x%08x want=0x%08x\n",
                       x, y, idx, (idx < bytes / 4) ? dst[idx] : 0,
                       src[(size_t)y * w + x]);
                break;
            }
        }
    }
    seen = (unsigned char *)calloc(bytes / sizeof(uint32_t), 1);
    if (!seen) {
        ok_unique = 0;
    } else {
        for (y = 0; y < h && ok_unique; y++) {
            for (x = 0; x < w; x++) {
                uint32_t idx = fg_tile_index(&t, x, y);
                if (idx >= bytes / sizeof(uint32_t) || seen[idx]) {
                    ok_unique = 0;
                    break;
                }
                seen[idx] = 1;
            }
        }
        free(seen);
    }
    CHECK(ok_match, "tilemap blit matches tile index mapping", "mismatch");
    CHECK(ok_unique, "tilemap indices are unique for a frame", "collision");
    CHECK(fg_tilemap_buffer_bytes(1920, 1080) <= 32u * 1024u * 1024u,
          "1080p tiled buffer fits 32 MiB slot", "size=%zu",
          fg_tilemap_buffer_bytes(1920, 1080));

    fg_tilemap_free(&t);
    free(src);
    free(dst);
}

static void bench_size(uint32_t w, uint32_t h) {
    uint32_t *pb = (uint32_t *)malloc((size_t)w * h * 4);
    uint32_t *cb = (uint32_t *)malloc((size_t)w * h * 4);
    uint32_t *ob = (uint32_t *)malloc((size_t)w * h * 4);
    fg_frame_t prev, cur, out;
    fg_params_t params;
    fg_stats_t stats;
    int m;

    if (!pb || !cb || !ob) {
        printf("BENCH %ux%u: allocation failed\n", w, h);
        free(pb); free(cb); free(ob);
        return;
    }
    fg_scene_render(pb, w, h, w, 0);
    fg_scene_render(cb, w, h, w, 1);
    fg_frame_init(&prev, pb, w, h);
    fg_frame_init(&cur, cb, w, h);
    fg_frame_init(&out, ob, w, h);

    for (m = 0; m < 2; m++) {
        const char *name = m == 0 ? "blend" : "motion";
        double t0, t1, best = 0.0;
        int i, runs = 3;
        fg_default_params(&params);
        params.mode = m == 0 ? FG_MODE_BLEND : FG_MODE_MOTION;
        memset(&stats, 0, sizeof(stats));
        fg_generate(&prev, &cur, &out, 0.5f, &params, &stats); /* warm-up */
        t0 = now_ms();
        for (i = 0; i < runs; i++)
            fg_generate(&prev, &cur, &out, 0.5f, &params, &stats);
        t1 = now_ms();
        best = (t1 - t0) / runs;
        printf("BENCH %ux%u mode=%s avg=%.2f ms/frame (host), moving blocks=%llu/%llu\n",
               w, h, name, best, (unsigned long long)stats.blocks_motion,
               (unsigned long long)stats.blocks_total);
    }
    free(pb); free(cb); free(ob);
}

static void simulate_pacing(const char *name, int src_fps, int disp_hz,
                            int seconds, uint64_t want_real, uint64_t want_gen) {
    fg_pacing_t p;
    uint64_t src_period = 1000000000ull / (uint64_t)src_fps;
    uint64_t disp_period = 1000000000ull / (uint64_t)disp_hz;
    uint64_t next_src = 0;
    uint64_t ticks = (uint64_t)disp_hz * (uint64_t)seconds;
    uint64_t i;
    uint64_t real = 0, gen = 0, hold = 0;

    fg_pacing_init(&p, src_period, 0);
    for (i = 0; i < ticks; i++) {
        uint64_t t = i * disp_period;
        int ready = 0;
        float alpha = 0.0f;
        while (next_src * src_period <= t) {
            if (next_src > 0)
                ready = 1;
            next_src++;
        }
        if (i == 0)
            ready = 1;
        switch (fg_pacing_tick(&p, t, ready, &alpha)) {
        case FG_PACE_REAL: real++; break;
        case FG_PACE_GENERATED: gen++; break;
        default: hold++; break;
        }
    }
    printf("INFO  pacing %s: ticks=%llu real=%llu generated=%llu hold=%llu\n",
           name, (unsigned long long)ticks, (unsigned long long)real,
           (unsigned long long)gen, (unsigned long long)hold);
    CHECK(real == want_real && gen == want_gen && hold == 0, name,
          "real=%llu (want %llu) gen=%llu (want %llu) hold=%llu",
          (unsigned long long)real, (unsigned long long)want_real,
          (unsigned long long)gen, (unsigned long long)want_gen,
          (unsigned long long)hold);
}

static void test_pacing_scenarios(void) {
    simulate_pacing("pacing 30->60 over 2s", 30, 60, 2, 60, 60);
    simulate_pacing("pacing 40->60 over 2s", 40, 60, 2, 80, 40);
    simulate_pacing("pacing 60->120 over 2s", 60, 120, 2, 120, 120);
}

int main(void) {
    printf("ps5-framegen core tests (v%s)\n", FG_VERSION);
    test_blend();
    test_motion_quality();
    test_pacing();
    test_pacing_scenarios();
    test_perf();
    test_tilemap();

    bench_size(1280, 720);
    bench_size(1920, 1080);

    if (g_failures) {
        printf("RESULT: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("RESULT: all tests passed\n");
    return 0;
}
