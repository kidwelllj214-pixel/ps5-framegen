/*
 * log.c - logging to /dev/klog and a file, plus PS5 notifications.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ps5/klog.h>

#include "framegen.h"

#define LOG_DIR  "/data/ps5-framegen"
#define LOG_FILE "/data/ps5-framegen/framegen.log"

typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;

int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static FILE *g_log;

void fg_log_open(const char *mode) {
    mkdir(LOG_DIR, 0777);
    g_log = fopen(LOG_FILE, "w");
    if (!g_log)
        g_log = fopen("/tmp/framegen.log", "w");
    fg_logf("INFO", "ps5-framegen v%s starting (mode=%s, pid=%d, log=%s)",
            FG_VERSION, mode ? mode : "?", (int)getpid(),
            g_log ? "file" : "klog-only");
}

void fg_log_close(void) {
    fg_logf("INFO", "shutdown");
    if (g_log) {
        fflush(g_log);
        fclose(g_log);
        g_log = NULL;
    }
}

void fg_logf(const char *level, const char *fmt, ...) {
    char msg[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    klog_printf("[framegen] %s %s\n", level ? level : "INFO", msg);
    if (g_log) {
        fprintf(g_log, "%-4s %s\n", level ? level : "INFO", msg);
        fflush(g_log);
    }
}

void fg_notify(const char *fmt, ...) {
    notify_request_t req;
    char body[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);
    memset(&req, 0, sizeof(req));
    snprintf(req.message, sizeof(req.message), "FrameGen: %s", body);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}
