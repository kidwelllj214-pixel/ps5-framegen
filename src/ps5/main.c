/*
 * main.c - ps5-framegen payload entry point.
 *
 * Modes (argv[1] or the first line of /data/ps5-framegen/mode):
 *   selftest : run the interpolation engine benchmark + synthetic quality test
 *   probe    : read-only inspection of a running GTA VI process
 *   demo     : standalone VideoOut demo that renders 30 fps source frames and
 *              presents 60 fps using generated in-between frames
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <ps5/kernel.h>

#include "framegen.h"
#include "pacing.h"
#include "perf.h"
#include "scene.h"
#include "log.h"
#include "sysprobe.h"
#include "videoout.h"

#define MODE_FILE "/data/ps5-framegen/mode"
#define CFG_FILE  "/data/ps5-framegen/demo.cfg"

#ifndef FG_DEFAULT_MODE
#define FG_DEFAULT_MODE "selftest"
#endif

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void trim_line(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' ||
                     s[n - 1] == '\t')) {
        s[--n] = 0;
    }
}

static int read_mode_file(char *out, size_t out_sz) {
    FILE *f = fopen(MODE_FILE, "r");
    if (!f)
        return -1;
    if (!fgets(out, (int)out_sz, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    trim_line(out);
    return out[0] ? 0 : -1;
}

static void run_selftest(void) {
    static const uint32_t sizes[2][2] = {{1280, 720}, {1920, 1080}};
    int si;

    fg_logf("INFO", "selftest: synthetic motion quality (320x180)");
    {
        const uint32_t w = 320, h = 180;
        size_t bytes = (size_t)w * h * sizeof(uint32_t);
        uint32_t *pb = (uint32_t *)malloc(bytes);
        uint32_t *cb = (uint32_t *)malloc(bytes);
        uint32_t *ib = (uint32_t *)malloc(bytes);
        uint32_t *ob = (uint32_t *)malloc(bytes);
        fg_frame_t prev, cur, ideal, out;
        fg_params_t params;
        fg_stats_t stats;

        if (pb && cb && ib && ob) {
            fg_scene_motion_pair(pb, cb, ib, w, h);
            fg_frame_init(&prev, pb, w, h);
            fg_frame_init(&cur, cb, w, h);
            fg_frame_init(&ideal, ib, w, h);
            fg_frame_init(&out, ob, w, h);
            fg_default_params(&params);

            params.mode = FG_MODE_BLEND;
            fg_generate(&prev, &cur, &out, 0.5f, &params, NULL);
            fg_logf("INFO", "selftest: blend  MSE=%.3f", fg_mse(&out, &ideal));

            params.mode = FG_MODE_MOTION;
            memset(&stats, 0, sizeof(stats));
            fg_generate(&prev, &cur, &out, 0.5f, &params, &stats);
            fg_logf("INFO", "selftest: motion MSE=%.3f moving_blocks=%llu/%llu",
                    fg_mse(&out, &ideal),
                    (unsigned long long)stats.blocks_motion,
                    (unsigned long long)stats.blocks_total);
        } else {
            fg_logf("ERROR", "selftest: allocation failed for quality test");
        }
        free(pb); free(cb); free(ib); free(ob);
    }

    for (si = 0; si < 2; si++) {
        uint32_t w = sizes[si][0], h = sizes[si][1];
        size_t bytes = (size_t)w * h * sizeof(uint32_t);
        uint32_t *pb = (uint32_t *)malloc(bytes);
        uint32_t *cb = (uint32_t *)malloc(bytes);
        uint32_t *ob = (uint32_t *)malloc(bytes);
        fg_frame_t prev, cur, out;
        fg_params_t params;
        int mode;

        if (!pb || !cb || !ob) {
            fg_logf("ERROR", "selftest: allocation failed for %ux%u", w, h);
            free(pb); free(cb); free(ob);
            continue;
        }
        fg_scene_render(pb, w, h, w, 0);
        fg_scene_render(cb, w, h, w, 1);
        fg_frame_init(&prev, pb, w, h);
        fg_frame_init(&cur, cb, w, h);
        fg_frame_init(&out, ob, w, h);
        fg_default_params(&params);

        for (mode = 0; mode < 2; mode++) {
            const char *name = mode == 0 ? "blend" : "motion";
            fg_stats_t stats;
            uint64_t t0, t1, avg_ns;
            int i, runs = 3;

            params.mode = mode == 0 ? FG_MODE_BLEND : FG_MODE_MOTION;
            memset(&stats, 0, sizeof(stats));
            fg_generate(&prev, &cur, &out, 0.5f, &params, &stats); /* warm-up */
            t0 = now_ns();
            for (i = 0; i < runs; i++)
                fg_generate(&prev, &cur, &out, 0.5f, &params, &stats);
            t1 = now_ns();
            avg_ns = (t1 - t0) / (uint64_t)runs;
            fg_logf("INFO", "selftest: %ux%u mode=%s avg=%.2f ms/frame (on-device), moving_blocks=%llu/%llu",
                    w, h, name, (double)avg_ns / 1e6,
                    (unsigned long long)stats.blocks_motion,
                    (unsigned long long)stats.blocks_total);
        }
        free(pb); free(cb); free(ob);
    }

    fg_notify("selftest done, see framegen.log");
}

static void load_demo_cfg(fg_params_t *params, int *seconds) {
    FILE *f;
    char line[128];

    params->mode = FG_MODE_BLEND;
    *seconds = 20;
    f = fopen(CFG_FILE, "r");
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        char *eq;
        trim_line(line);
        eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        if (strcmp(line, "mode") == 0) {
            if (strcmp(eq + 1, "motion") == 0)
                params->mode = FG_MODE_MOTION;
            else
                params->mode = FG_MODE_BLEND;
        } else if (strcmp(line, "seconds") == 0) {
            int v = atoi(eq + 1);
            if (v > 0 && v <= 300)
                *seconds = v;
        }
    }
    fclose(f);
}

static void run_demo(void) {
    const uint32_t w = 1920, h = 1080;
    const uint32_t source_fps = 30, target_fps = 60;
    const uint64_t interval_ns = 1000000000ull / source_fps;
    size_t bytes = (size_t)w * h * sizeof(uint32_t);
    uint32_t *buf_a = (uint32_t *)malloc(bytes);
    uint32_t *buf_b = (uint32_t *)malloc(bytes);
    uint32_t *buf_o = (uint32_t *)malloc(bytes);
    fg_frame_t fa, fb, fo;
    fg_params_t params;
    fg_pacing_t pacing;
    fg_perf_t gen_perf, present_perf;
    fg_stats_t stats_total;
    uint64_t t_start, t_end, last_log_ns;
    int seconds;
    uint32_t tick = 0;
    int64_t frame = 0;
    int64_t max_frames;

    if (!buf_a || !buf_b || !buf_o) {
        fg_logf("ERROR", "demo: allocation failed");
        free(buf_a); free(buf_b); free(buf_o);
        return;
    }
    fg_default_params(&params);
    load_demo_cfg(&params, &seconds);
    fg_logf("INFO", "demo: %ux%u source=%u fps target=%u fps mode=%s seconds=%d",
            w, h, source_fps, target_fps,
            params.mode == FG_MODE_MOTION ? "motion" : "blend", seconds);

    fg_frame_init(&fa, buf_a, w, h);
    fg_frame_init(&fb, buf_b, w, h);
    fg_frame_init(&fo, buf_o, w, h);

    if (fg_video_open(w, h) != 0) {
        fg_logf("ERROR", "demo: VideoOut init failed; cannot run demo");
        fg_notify("demo: VideoOut init failed (see log)");
        free(buf_a); free(buf_b); free(buf_o);
        return;
    }

    fg_perf_init(&gen_perf);
    fg_perf_init(&present_perf);
    memset(&stats_total, 0, sizeof(stats_total));

    /* initial source frame at tick 0: prev and cur both hold frame 0 */
    fg_scene_render(buf_b, w, h, w, tick++);
    memcpy(buf_a, buf_b, bytes);
    t_start = now_ns();
    fg_pacing_init(&pacing, interval_ns, t_start);

    {
        uint64_t p0 = now_ns();
        if (fg_video_present(buf_b, w, w, 0, frame) != 0) {
            fg_logf("WARN", "demo: first flip failed");
        }
        fg_perf_add(&present_perf, now_ns() - p0);
    }
    frame++;
    (void)fg_pacing_tick(&pacing, now_ns(), 1, NULL);
    last_log_ns = t_start;
    max_frames = (int64_t)seconds * (int64_t)target_fps + 120;
    t_end = t_start + (uint64_t)seconds * 1000000000ull;

    while (now_ns() < t_end && frame < max_frames) {
        uint64_t now = now_ns();
        int source_ready = (now - pacing.last_source_ns) >= interval_ns;
        float alpha = 0.0f;
        fg_pace_action_t act = fg_pacing_tick(&pacing, now, source_ready, &alpha);
        const uint32_t *present_buf;
        int slot = (int)(frame & 1);
        uint64_t g0, p0;

        if (act == FG_PACE_REAL) {
            /* fb (old cur) becomes prev; fa receives the new frame. */
            fg_frame_t tmp = fa;
            fa = fb;
            fb = tmp;
            fg_scene_render(fb.pixels, w, h, w, tick++);
            present_buf = fb.pixels;
        } else if (act == FG_PACE_GENERATED) {
            g0 = now_ns();
            if (fg_generate(&fa, &fb, &fo, alpha, &params, &stats_total) != 0) {
                fg_logf("WARN", "demo: fg_generate failed");
                present_buf = fb.pixels;
            } else {
                fg_perf_add(&gen_perf, now_ns() - g0);
                present_buf = fo.pixels;
            }
        } else {
            present_buf = fb.pixels;
        }

        p0 = now_ns();
        if (fg_video_present(present_buf, w, w, slot, frame) != 0) {
            fg_logf("ERROR", "demo: present failed at frame %lld", (long long)frame);
            break;
        }
        fg_perf_add(&present_perf, now_ns() - p0);
        frame++;

        if (now_ns() - last_log_ns >= 5000000000ull) {
            fg_logf("INFO", "demo: t=%.1fs frames=%lld real=%llu generated=%llu hold=%llu gen_avg=%.2f ms present_avg=%.2f ms",
                    (double)(now_ns() - t_start) / 1e9, (long long)frame,
                    (unsigned long long)pacing.real_count,
                    (unsigned long long)pacing.generated_count,
                    (unsigned long long)pacing.hold_count,
                    fg_perf_avg_ms(&gen_perf), fg_perf_avg_ms(&present_perf));
            last_log_ns = now_ns();
        }
    }

    {
        uint64_t elapsed = now_ns() - t_start;
        double fps = elapsed > 0 ? (double)frame * 1e9 / (double)elapsed : 0.0;
        fg_logf("INFO", "demo: DONE frames=%lld real=%llu generated=%llu hold=%llu elapsed=%.2fs out_fps=%.1f gen_avg=%.2f ms gen_max=%.2f ms present_avg=%.2f ms present_max=%.2f ms blocks=%llu/%llu",
                (long long)frame,
                (unsigned long long)pacing.real_count,
                (unsigned long long)pacing.generated_count,
                (unsigned long long)pacing.hold_count,
                (double)elapsed / 1e9, fps,
                fg_perf_avg_ms(&gen_perf), fg_perf_max_ms(&gen_perf),
                fg_perf_avg_ms(&present_perf), fg_perf_max_ms(&present_perf),
                (unsigned long long)stats_total.blocks_motion,
                (unsigned long long)stats_total.blocks_total);
        fg_notify("demo done: %lld frames, %llu generated, %.1f fps",
                  (long long)frame, (unsigned long long)pacing.generated_count, fps);
    }

    fg_video_close();
    free(buf_a); free(buf_b); free(buf_o);
}

int main(int argc, char **argv) {
    char mode[32];
    int rc = 0;

    mode[0] = 0;
    if (argc > 1 && argv[1] && argv[1][0]) {
        snprintf(mode, sizeof(mode), "%s", argv[1]);
    } else if (read_mode_file(mode, sizeof(mode)) != 0) {
        snprintf(mode, sizeof(mode), "%s", FG_DEFAULT_MODE);
    }
    trim_line(mode);

    fg_log_open(mode);
    fg_logf("INFO", "kernel args: fw=0x%08x", kernel_get_fw_version());
    fg_notify("starting %s", mode);

    if (strcmp(mode, "hook") == 0) {
        rc = fg_hook_run();
        fg_notify("hook done, see hook.txt");
    } else if (strcmp(mode, "probe") == 0) {
        rc = fg_probe_run();
        fg_notify("probe done, see framegen.log");
    } else if (strcmp(mode, "demo") == 0) {
        run_demo();
    } else {
        run_selftest();
    }

    fg_log_close();
    return rc;
}
