/*
 * sysprobe.c - read-only GTA VI / PS5 runtime inspection.
 *
 * What it does on the console (no writes to the game):
 *   1. Enumerates processes via sysctl(KERN_PROC_PROC) and reads title IDs
 *      with sceKernelGetAppInfo().
 *   2. For a GTA VI process it logs the eboot .text VMA protection and tries
 *      to read 16 bytes there (XOM evidence).
 *   3. Resolves libSceVideoOut.sprx's map base and sceVideoOutSubmitFlip /
 *      sceVideoOutSubmitEopFlip through kernel_dynlib_* and scans the
 *      process's readable VMAs (small VMAs first, then larger ones within a
 *      byte budget) for 8-byte pointers to them and to the libSceGnmDriver
 *      flip/command-buffer functions (GOT/import-table candidates for a
 *      data-only hook). Execute-only VMAs (no read permission) cannot be read
 *      via mdbg_copyout and are skipped.
 *
 * Everything here is read-only; it deliberately does not patch the game.
 * Optional /data/ps5-framegen/probe.cfg keys:
 *   budget_mb=<1..12288>     scan budget (default 2048 MiB)
 *   small_vma_mb=<1..256>    "small VMA" pass threshold (default 32 MiB)
 *   scan_ro=<0|1>            also scan read-only VMAs (default 1; 0 = RW only)
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "sysprobe.h"

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include "framegen.h"
#include "log.h"

#define GTA6_TID_COUNT 3
#define PROBE_CFG_FILE "/data/ps5-framegen/probe.cfg"
#define PROBE_SUMMARY_FILE "/data/ps5-framegen/summary.txt"
#define SCAN_BUDGET_DEFAULT_MIB 2048u
#define SCAN_BUDGET_MAX_MIB 12288u
#define SCAN_SMALL_VMA_DEFAULT_MIB 32u
#define SCAN_SMALL_VMA_MAX_MIB 256u
#define SCAN_HIT_LOG_CAP 48
#define SCAN_HIT_RECORDS 16
#define SCAN_WX_LOG_CAP 8
#define SCAN_PROGRESS_STEP (512ull * 1024ull * 1024ull)

static const char *const g_gta6_tids[GTA6_TID_COUNT] = {
    "PPSA01547",
    "PPSA38500",
    "PPSA29660"
};

static FILE *g_summary;

static void summaryf(const char *fmt, ...) {
    va_list ap;

    if (!g_summary)
        return;
    va_start(ap, fmt);
    vfprintf(g_summary, fmt, ap);
    va_end(ap);
    fputc('\n', g_summary);
    fflush(g_summary);
}

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
    char pad[0xb0];
} app_info_t;

int sceKernelGetAppInfo(pid_t pid, void *info);

static uint64_t probe_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int is_gta6_tid(const char *tid) {
    int i;
    for (i = 0; i < GTA6_TID_COUNT; i++) {
        if (strcmp(tid, g_gta6_tids[i]) == 0)
            return 1;
    }
    return 0;
}

static void find_tid(const uint8_t *info, size_t len, char out[16]) {
    size_t i, k;
    for (i = 0; i + 9 <= len; i++) {
        for (k = 0; k < 9; k++) {
            uint8_t c = info[i + k];
            if (k < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9'))
                break;
        }
        if (k == 9 && (i + 9 == len || info[i + 9] < '0' || info[i + 9] > '9')) {
            memcpy(out, info + i, 9);
            out[9] = 0;
            return;
        }
    }
    snprintf(out, 16, "?");
}

static void log_fw(void) {
    uint32_t v = kernel_get_fw_version();
    fg_logf("INFO", "SDK firmware profile: 0x%08x (%02x.%02x)", v,
            (v >> 24) & 0xffu, (v >> 16) & 0xffu);
}

typedef struct probe_target {
    uint64_t addr;
    const char *name;
    int hits;
} probe_target_t;

typedef struct probe_cfg {
    uint64_t budget_bytes;
    uint64_t small_vma_bytes;
    int scan_ro;
} probe_cfg_t;

typedef struct probe_hit {
    uint64_t slot;
    uint64_t value;
    uint64_t vma_start;
    uint64_t vma_end;
    uint32_t prot;
    int target;
    char path[64];
} probe_hit_t;

typedef struct probe_scan {
    pid_t pid;
    probe_target_t *tg;
    int ntg;
    int scan_ro;
    uint64_t budget;
    uint64_t scanned;
    uint64_t skipped_bytes;
    uint64_t next_progress;
    uint64_t t0;
    uint8_t *buf;
    int scanned_vmas;
    int skipped_vmas;
    int copy_fail;
    int hits;
    int hit_lines;
    int n_rec;
    probe_hit_t rec[SCAN_HIT_RECORDS];
} probe_scan_t;

static void trim_line(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' ||
                     s[n - 1] == '\t')) {
        s[--n] = 0;
    }
}

static void load_probe_cfg(probe_cfg_t *cfg) {
    FILE *f;
    char line[128];

    cfg->budget_bytes = (uint64_t)SCAN_BUDGET_DEFAULT_MIB * 1024ull * 1024ull;
    cfg->small_vma_bytes = (uint64_t)SCAN_SMALL_VMA_DEFAULT_MIB * 1024ull * 1024ull;
    cfg->scan_ro = 1;
    f = fopen(PROBE_CFG_FILE, "r");
    if (!f)
        return;
    while (fgets(line, sizeof(line), f)) {
        char *eq;
        trim_line(line);
        eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        if (strcmp(line, "budget_mb") == 0) {
            long v = strtol(eq + 1, NULL, 10);
            if (v >= 1 && v <= (long)SCAN_BUDGET_MAX_MIB)
                cfg->budget_bytes = (uint64_t)v * 1024ull * 1024ull;
        } else if (strcmp(line, "small_vma_mb") == 0) {
            long v = strtol(eq + 1, NULL, 10);
            if (v >= 1 && v <= (long)SCAN_SMALL_VMA_MAX_MIB)
                cfg->small_vma_bytes = (uint64_t)v * 1024ull * 1024ull;
        } else if (strcmp(line, "scan_ro") == 0) {
            cfg->scan_ro = atoi(eq + 1) != 0;
        }
    }
    fclose(f);
}

static void copy_vma_path(const struct kinfo_vmentry *kv, char *out, size_t out_sz) {
    size_t i, n = sizeof(kv->kve_path);
    if (n > out_sz - 1)
        n = out_sz - 1;
    for (i = 0; i < n && kv->kve_path[i]; i++)
        out[i] = kv->kve_path[i];
    out[i] = 0;
}

/* Scan one readable VMA range for 8-byte pointers equal to any target. */
static void scan_vma_for_ptrs(probe_scan_t *ps, uint64_t start, uint64_t end,
                              uint64_t vma_start, uint64_t vma_end,
                              uint32_t prot, const char *path) {
    const size_t chunk = 1u << 20; /* 1 MiB */
    uint64_t pos = start & ~7ull;

    while (pos < end) {
        uint32_t len = (uint32_t)((end - pos) > chunk ? chunk : (end - pos));
        size_t i;
        if (len < 8)
            break;
        if (mdbg_copyout(ps->pid, (intptr_t)pos, ps->buf, len) == 0) {
            for (i = 0; i + 8 <= len; i += 8) {
                uint64_t val;
                int t;
                memcpy(&val, ps->buf + i, 8);
                for (t = 0; t < ps->ntg; t++) {
                    if (ps->tg[t].addr && val == ps->tg[t].addr) {
                        uint64_t slot = pos + i;
                        if (ps->hit_lines < SCAN_HIT_LOG_CAP) {
                            fg_logf("INFO", "probe: GOT? pid=%d prot=0x%x addr=0x%llx value=0x%llx (%s)",
                                    (int)ps->pid, (unsigned)prot,
                                    (unsigned long long)slot,
                                    (unsigned long long)val, ps->tg[t].name);
                            ps->hit_lines++;
                        }
                        if (ps->n_rec < SCAN_HIT_RECORDS) {
                            probe_hit_t *r = &ps->rec[ps->n_rec++];
                            memset(r, 0, sizeof(*r));
                            r->slot = slot;
                            r->value = val;
                            r->vma_start = vma_start;
                            r->vma_end = vma_end;
                            r->prot = prot;
                            r->target = t;
                            snprintf(r->path, sizeof(r->path), "%s", path);
                        }
                        ps->tg[t].hits++;
                        ps->hits++;
                    }
                }
            }
            ps->scanned += len;
            if (ps->scanned >= ps->next_progress) {
                fg_logf("INFO", "probe: scan progress scanned_mib=%llu vmas=%d hits=%d elapsed_ms=%llu",
                        (unsigned long long)(ps->scanned >> 20), ps->scanned_vmas,
                        ps->hits,
                        (unsigned long long)((probe_now_ns() - ps->t0) / 1000000ull));
                ps->next_progress += SCAN_PROGRESS_STEP;
            }
        } else {
            ps->copy_fail++;
            ps->skipped_bytes += len;
        }
        if (len <= 8)
            break;
        pos += (uint64_t)(len - 8);
    }
}

/*
 * One pass over the VMA list. pass 0 scans readable VMAs up to small_max
 * (module/GOT-sized segments first), pass 1 scans the rest within the budget.
 */
static void scan_pass(probe_scan_t *ps, const uint8_t *vm_buf, size_t vm_sz,
                      int pass, uint64_t small_max) {
    const uint8_t *ptr = vm_buf;

    while (ptr + offsetof(struct kinfo_vmentry, kve_path) <= vm_buf + vm_sz) {
        const struct kinfo_vmentry *kv = (const struct kinfo_vmentry *)ptr;
        char path[96];
        uint64_t start, end, size, e;
        uint32_t prot;
        int is_small;

        if (kv->kve_structsize <= 0 ||
            ptr + (size_t)kv->kve_structsize > vm_buf + vm_sz)
            break;
        ptr += (size_t)kv->kve_structsize;
        start = (uint64_t)kv->kve_start;
        end = (uint64_t)kv->kve_end;
        if (end <= start)
            continue;
        prot = (uint32_t)kv->kve_protection;
        if ((prot & 1u) == 0)
            continue; /* execute-only (XOM) or inaccessible: cannot read */
        if (!ps->scan_ro && (prot & 3u) != 3u)
            continue;
        size = end - start;
        is_small = size <= small_max;
        if ((pass == 0) != is_small)
            continue;
        if (start < 0x10000ull)
            start = 0x10000ull;
        if (end <= start)
            continue;
        copy_vma_path(kv, path, sizeof(path));
        if (ps->scanned >= ps->budget) {
            ps->skipped_vmas++;
            ps->skipped_bytes += end - start;
            continue;
        }
        e = end;
        if (e - start > ps->budget - ps->scanned)
            e = start + (ps->budget - ps->scanned);
        ps->scanned_vmas++;
        scan_vma_for_ptrs(ps, start, e, (uint64_t)kv->kve_start,
                          (uint64_t)kv->kve_end, prot, path);
        if (e < end) {
            ps->skipped_vmas++;
            ps->skipped_bytes += end - e;
        }
    }
}

/* Log the VMA protection and first bytes of a resolved module function. */
static void log_target_vma(pid_t pid, uint64_t addr, const char *name,
                           const uint8_t *vm_buf, size_t vm_sz) {
    const uint8_t *ptr = vm_buf;

    while (ptr + offsetof(struct kinfo_vmentry, kve_path) <= vm_buf + vm_sz) {
        const struct kinfo_vmentry *kv = (const struct kinfo_vmentry *)ptr;
        uint64_t start, end;
        uint32_t prot;

        if (kv->kve_structsize <= 0 ||
            ptr + (size_t)kv->kve_structsize > vm_buf + vm_sz)
            break;
        ptr += (size_t)kv->kve_structsize;
        start = (uint64_t)kv->kve_start;
        end = (uint64_t)kv->kve_end;
        if (addr >= start && addr < end) {
            uint8_t bytes[16];
            int rc;
            prot = (uint32_t)kv->kve_protection;
            memset(bytes, 0, sizeof(bytes));
            rc = mdbg_copyout(pid, (intptr_t)addr, bytes, sizeof(bytes));
            fg_logf("INFO", "probe: code %s VMA [0x%llx..0x%llx] prot=0x%x read_rc=%d bytes=%02x%02x%02x%02x%02x%02x%02x%02x... (%s)",
                    name, (unsigned long long)start, (unsigned long long)end, prot, rc,
                    bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5],
                    bytes[6], bytes[7],
                    (prot & 1u) == 0 ? "execute-only VMA" :
                    (bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0) ?
                    "read returns zeros" : "readable");
            return;
        }
    }
    fg_logf("WARN", "probe: code %s addr=0x%llx not inside any VMA", name,
            (unsigned long long)addr);
}

/* Log the VMA holding a module map base. */
static void log_module_base_vma(uint64_t base, const char *mod,
                                const uint8_t *vm_buf, size_t vm_sz) {
    const uint8_t *ptr = vm_buf;

    while (ptr + offsetof(struct kinfo_vmentry, kve_path) <= vm_buf + vm_sz) {
        const struct kinfo_vmentry *kv = (const struct kinfo_vmentry *)ptr;
        uint64_t start, end;

        if (kv->kve_structsize <= 0 ||
            ptr + (size_t)kv->kve_structsize > vm_buf + vm_sz)
            break;
        ptr += (size_t)kv->kve_structsize;
        start = (uint64_t)kv->kve_start;
        end = (uint64_t)kv->kve_end;
        if (base >= start && base < end) {
            char path[96];
            copy_vma_path(kv, path, sizeof(path));
            fg_logf("INFO", "probe: module %s base=0x%llx VMA [0x%llx..0x%llx] prot=0x%x path=%s",
                    mod, (unsigned long long)base, (unsigned long long)start,
                    (unsigned long long)end, (unsigned)kv->kve_protection, path);
            return;
        }
    }
}

/* Test write paths on our own pages (read-only page self-test only). */
static void test_mdbg_ro_write(void) {
    long ps = sysconf(_SC_PAGESIZE);
    size_t sz = ps > 0 ? (size_t)ps : 4096u;
    uint8_t *p = (uint8_t *)mmap(NULL, sz, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    uint64_t marker = 0x1122334455667788ull;
    uint64_t repl_rw = 0x1111111122222222ull;
    uint64_t repl_ro = 0x3333333344444444ull;
    uint64_t repl_mp = 0x5555555566666666ull;
    uint64_t after_rw = 0, after_ro = 0, after_mp = 0;
    int rc_rw, rc_ro, rc_mp, rc_wr, rc_restore, mp_before;
    int ok_rw, ok_ro, ok_mp;

    if (p == MAP_FAILED) {
        fg_logf("WARN", "probe: RO write test mmap failed (errno=%d)", errno);
        summaryf("ro_write mmap_failed");
        return;
    }

    /* path 1: plain writable page via mdbg_copyin */
    memcpy(p, &marker, sizeof(marker));
    rc_rw = mdbg_copyin(getpid(), &repl_rw, (intptr_t)p, sizeof(repl_rw));
    memcpy(&after_rw, p, sizeof(after_rw));
    ok_rw = (rc_rw == 0 && after_rw == repl_rw);

    /* path 2: read-only page via mdbg_copyin */
    memcpy(p, &marker, sizeof(marker));
    (void)mprotect(p, sz, PROT_READ);
    rc_ro = mdbg_copyin(getpid(), &repl_ro, (intptr_t)p, sizeof(repl_ro));
    memcpy(&after_ro, p, sizeof(after_ro));
    ok_ro = (rc_ro == 0 && after_ro == repl_ro);

    /* path 3: kernel_mprotect to RW, mdbg_copyin, then restore RO */
    mp_before = kernel_get_vmem_protection(getpid(), (intptr_t)p, sz);
    rc_mp = kernel_mprotect(getpid(), (intptr_t)p, sz, 3);
    rc_wr = mdbg_copyin(getpid(), &repl_mp, (intptr_t)p, sizeof(repl_mp));
    memcpy(&after_mp, p, sizeof(after_mp));
    ok_mp = (rc_mp == 0 && rc_wr == 0 && after_mp == repl_mp);
    rc_restore = kernel_mprotect(getpid(), (intptr_t)p, sz, 1);

    fg_logf("INFO", "probe: RO write test rw_page=%s ro_page=%s mprotect_write=%s (mp_before=0x%x mp_rc=%d wr_rc=%d restore_rc=%d)",
            ok_rw ? "works" : "blocked", ok_ro ? "works" : "blocked",
            ok_mp ? "works" : "blocked", mp_before, rc_mp, rc_wr, rc_restore);
    summaryf("ro_write rw=%s ro=%s mprotect=%s mp_before=0x%x mp_rc=%d wr_rc=%d restore_rc=%d",
             ok_rw ? "works" : "blocked", ok_ro ? "works" : "blocked",
             ok_mp ? "works" : "blocked", mp_before, rc_mp, rc_wr, rc_restore);
    munmap(p, sz);
}

static void probe_game_process(pid_t pid, const char *tid) {
    unsigned int vh = 0, gh = 0;
    intptr_t vbase = 0, gbase = 0, agcbase = 0;
    intptr_t submit = 0, eop = 0, gsub = 0, gflip = 0;
    intptr_t ebase = 0;
    unsigned int eh = 0;
    probe_target_t tg[4];
    probe_cfg_t cfg;
    probe_scan_t ps;
    int ntg = 0, t;
    uint64_t read_total_bytes = 0;
    int read_vmas = 0, rw_vmas = 0, total_vmas = 0;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, (int)pid};
    size_t vm_sz = 0;
    uint8_t *vm_buf = NULL;

    memset(tg, 0, sizeof(tg));
    fg_logf("INFO", "probe: GTA VI candidate pid=%d title=%s", (int)pid, tid);
    summaryf("pid=%d tid=%s", (int)pid, tid);
    log_fw();
    if (!kernel_get_proc(pid))
        fg_logf("WARN", "probe: kernel_get_proc failed (kernel R/W unavailable?)");

    if (kernel_dynlib_handle(pid, "eboot.bin", &eh) == 0) {
        ebase = kernel_dynlib_mapbase_addr(pid, eh);
        fg_logf("INFO", "probe: eboot.bin handle=%u mapbase=0x%llx", eh,
                (unsigned long long)ebase);
    } else {
        fg_logf("WARN", "probe: eboot.bin not found in dynlib list");
    }

    if (kernel_dynlib_handle(pid, "libSceVideoOut.sprx", &vh) == 0) {
        vbase = kernel_dynlib_mapbase_addr(pid, vh);
        submit = kernel_dynlib_dlsym(pid, vh, "sceVideoOutSubmitFlip");
        eop = kernel_dynlib_dlsym(pid, vh, "sceVideoOutSubmitEopFlip");
        fg_logf("INFO", "probe: libSceVideoOut base=0x%llx SubmitFlip=0x%llx SubmitEopFlip=0x%llx",
                (unsigned long long)vbase, (unsigned long long)submit,
                (unsigned long long)eop);
        if (submit) {
            tg[ntg].addr = (uint64_t)submit;
            tg[ntg].name = "sceVideoOutSubmitFlip";
            ntg++;
        }
        if (eop) {
            tg[ntg].addr = (uint64_t)eop;
            tg[ntg].name = "sceVideoOutSubmitEopFlip";
            ntg++;
        }
    } else {
        fg_logf("WARN", "probe: libSceVideoOut.sprx not found in pid %d", (int)pid);
    }

    if (kernel_dynlib_handle(pid, "libSceAgc.sprx", &vh) == 0) {
        agcbase = kernel_dynlib_mapbase_addr(pid, vh);
        fg_logf("INFO", "probe: libSceAgc base=0x%llx", (unsigned long long)agcbase);
    }
    if (kernel_dynlib_handle(pid, "libSceGnmDriver.sprx", &gh) == 0) {
        gbase = kernel_dynlib_mapbase_addr(pid, gh);
        gsub = kernel_dynlib_dlsym(pid, gh, "sceGnmSubmitCommandBuffers");
        gflip = kernel_dynlib_dlsym(pid, gh, "sceGnmSubmitAndFlipCommandBuffers");
        fg_logf("INFO", "probe: libSceGnmDriver base=0x%llx SubmitCommandBuffers=0x%llx SubmitAndFlip=0x%llx",
                (unsigned long long)gbase, (unsigned long long)gsub,
                (unsigned long long)gflip);
        if (gsub) {
            tg[ntg].addr = (uint64_t)gsub;
            tg[ntg].name = "sceGnmSubmitCommandBuffers";
            ntg++;
        }
        if (gflip) {
            tg[ntg].addr = (uint64_t)gflip;
            tg[ntg].name = "sceGnmSubmitAndFlipCommandBuffers";
            ntg++;
        }
    }

    summaryf("VideoOut base=0x%llx submit=0x%llx eop=0x%llx",
             (unsigned long long)vbase, (unsigned long long)submit,
             (unsigned long long)eop);
    summaryf("Agc base=0x%llx", (unsigned long long)agcbase);
    summaryf("GnmDriver base=0x%llx gsub=0x%llx gflip=0x%llx",
             (unsigned long long)gbase, (unsigned long long)gsub,
             (unsigned long long)gflip);

    if (sysctl(mib, 4, NULL, &vm_sz, NULL, 0) != 0 || vm_sz == 0) {
        fg_logf("WARN", "probe: KERN_PROC_VMMAP size query failed (errno=%d)", errno);
        return;
    }
    vm_sz += vm_sz / 4u + 4096u;
    vm_buf = (uint8_t *)malloc(vm_sz);
    if (!vm_buf) {
        fg_logf("WARN", "probe: out of memory for VMMAP");
        return;
    }
    if (sysctl(mib, 4, vm_buf, &vm_sz, NULL, 0) != 0) {
        fg_logf("WARN", "probe: KERN_PROC_VMMAP failed (errno=%d)", errno);
        free(vm_buf);
        return;
    }

    {
        const uint8_t *ptr = vm_buf;
        int logged_text = 0;
        int wx_vmas = 0, rx_vmas = 0, xo_vmas = 0, wx_logged = 0;
        uint64_t wx_bytes = 0, rx_bytes = 0, xo_bytes = 0;

        while (ptr + offsetof(struct kinfo_vmentry, kve_path) <= vm_buf + vm_sz) {
            const struct kinfo_vmentry *kv = (const struct kinfo_vmentry *)ptr;
            uint32_t prot;
            uint64_t start, end;

            if (kv->kve_structsize <= 0 ||
                ptr + (size_t)kv->kve_structsize > vm_buf + vm_sz)
                break;
            ptr += (size_t)kv->kve_structsize;
            total_vmas++;
            start = (uint64_t)kv->kve_start;
            end = (uint64_t)kv->kve_end;
            if (end <= start)
                continue;
            prot = (uint32_t)kv->kve_protection;
            if ((prot & 3u) == 3u)
                rw_vmas++;
            if (prot & 1u) {
                read_vmas++;
                read_total_bytes += end - start;
            }
            if (prot & 4u) {
                if (prot & 2u) {
                    wx_vmas++;
                    wx_bytes += end - start;
                    if (wx_logged < SCAN_WX_LOG_CAP) {
                        char path[96];
                        copy_vma_path(kv, path, sizeof(path));
                        fg_logf("INFO", "probe: WX VMA [0x%llx..0x%llx] prot=0x%x path=%s",
                                (unsigned long long)start, (unsigned long long)end,
                                (unsigned)prot, path);
                        summaryf("wx[%d] 0x%llx-0x%llx prot=0x%x", wx_logged,
                                 (unsigned long long)start, (unsigned long long)end,
                                 (unsigned)prot);
                        wx_logged++;
                    }
                } else if (prot & 1u) {
                    rx_vmas++;
                    rx_bytes += end - start;
                } else {
                    xo_vmas++;
                    xo_bytes += end - start;
                }
            }

            if (ebase && !logged_text && (uint64_t)(ebase + 0x1000) >= start &&
                (uint64_t)(ebase + 0x1000) < end) {
                uint8_t bytes[16];
                int rc;
                logged_text = 1;
                memset(bytes, 0, sizeof(bytes));
                rc = mdbg_copyout(pid, ebase + 0x1000, bytes, sizeof(bytes));
                fg_logf("INFO", "probe: eboot .text VMA [0x%llx..0x%llx] prot=0x%x read_rc=%d bytes=%02x%02x%02x%02x%02x%02x%02x%02x... (%s)",
                        (unsigned long long)start, (unsigned long long)end, prot, rc,
                        bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5],
                        bytes[6], bytes[7],
                        (prot & 1u) == 0 ? "execute-only VMA" :
                        (bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == 0) ?
                        "read returns zeros" : "readable");
                summaryf("eboot.text prot=0x%x read_rc=%d xom=%s", prot, rc,
                         (prot & 1u) == 0 ? "yes" : "no");
            }
        }
        fg_logf("INFO", "probe: VMAs total=%d rw=%d readable=%d readable_bytes=%llu",
                total_vmas, rw_vmas, read_vmas,
                (unsigned long long)read_total_bytes);
        fg_logf("INFO", "probe: exec VMAs wx=%d wx_bytes=%llu rx=%d rx_bytes=%llu xo=%d xo_bytes=%llu",
                wx_vmas, (unsigned long long)wx_bytes, rx_vmas,
                (unsigned long long)rx_bytes, xo_vmas,
                (unsigned long long)xo_bytes);
        summaryf("vmas total=%d rw=%d readable=%d readable_bytes=%llu", total_vmas, rw_vmas,
                 read_vmas, (unsigned long long)read_total_bytes);
        summaryf("exec wx=%d wx_bytes=%llu rx=%d rx_bytes=%llu xo=%d xo_bytes=%llu", wx_vmas,
                 (unsigned long long)wx_bytes, rx_vmas, (unsigned long long)rx_bytes,
                 xo_vmas, (unsigned long long)xo_bytes);
        if (!logged_text)
            fg_logf("WARN", "probe: could not identify eboot .text VMA");
    }

    if (vbase)
        log_module_base_vma((uint64_t)vbase, "libSceVideoOut", vm_buf, vm_sz);
    if (agcbase)
        log_module_base_vma((uint64_t)agcbase, "libSceAgc", vm_buf, vm_sz);
    if (gbase)
        log_module_base_vma((uint64_t)gbase, "libSceGnmDriver", vm_buf, vm_sz);

    for (t = 0; t < ntg; t++) {
        if (tg[t].addr)
            log_target_vma(pid, tg[t].addr, tg[t].name, vm_buf, vm_sz);
    }

    load_probe_cfg(&cfg);
    fg_logf("INFO", "probe: scan cfg budget_mib=%llu small_vma_mib=%llu scan_ro=%d",
            (unsigned long long)(cfg.budget_bytes >> 20),
            (unsigned long long)(cfg.small_vma_bytes >> 20), cfg.scan_ro);

    memset(&ps, 0, sizeof(ps));
    ps.pid = pid;
    ps.tg = tg;
    ps.ntg = ntg;
    ps.scan_ro = cfg.scan_ro;
    ps.budget = cfg.budget_bytes;
    ps.next_progress = SCAN_PROGRESS_STEP;
    ps.t0 = probe_now_ns();
    ps.buf = (uint8_t *)malloc(1u << 20);
    if (ps.buf && ntg > 0) {
        scan_pass(&ps, vm_buf, vm_sz, 0, cfg.small_vma_bytes);
        scan_pass(&ps, vm_buf, vm_sz, 1, cfg.small_vma_bytes);
    } else if (!ps.buf) {
        fg_logf("WARN", "probe: out of memory for scan buffer");
    }
    fg_logf("INFO", "probe: scan done vmas_scanned=%d scanned_bytes=%llu skipped_vmas=%d skipped_bytes=%llu copy_fail=%d hits=%d budget_bytes=%llu elapsed_ms=%llu",
            ps.scanned_vmas, (unsigned long long)ps.scanned, ps.skipped_vmas,
            (unsigned long long)ps.skipped_bytes, ps.copy_fail, ps.hits,
            (unsigned long long)ps.budget,
            (unsigned long long)((probe_now_ns() - ps.t0) / 1000000ull));
    summaryf("scan vmas=%d scanned=%llu skipped=%d skipped_bytes=%llu copy_fail=%d hits=%d elapsed_ms=%llu budget=%llu",
             ps.scanned_vmas, (unsigned long long)ps.scanned, ps.skipped_vmas,
             (unsigned long long)ps.skipped_bytes, ps.copy_fail, ps.hits,
             (unsigned long long)((probe_now_ns() - ps.t0) / 1000000ull),
             (unsigned long long)ps.budget);
    for (t = 0; t < ntg; t++) {
        fg_logf("INFO", "probe: target %s addr=0x%llx hits=%d", tg[t].name,
                (unsigned long long)tg[t].addr, tg[t].hits);
        summaryf("target %s addr=0x%llx hits=%d", tg[t].name,
                 (unsigned long long)tg[t].addr, tg[t].hits);
    }
    for (t = 0; t < ps.n_rec; t++) {
        const probe_hit_t *r = &ps.rec[t];
        fg_logf("INFO", "probe: hit[%d] target=%s slot=0x%llx value=0x%llx vma=[0x%llx..0x%llx] prot=0x%x path=%s",
                t, tg[r->target].name, (unsigned long long)r->slot,
                (unsigned long long)r->value, (unsigned long long)r->vma_start,
                (unsigned long long)r->vma_end, (unsigned)r->prot, r->path);
        summaryf("hit[%d] %s slot=0x%llx value=0x%llx vma=0x%llx-0x%llx prot=0x%x",
                 t, tg[r->target].name, (unsigned long long)r->slot,
                 (unsigned long long)r->value, (unsigned long long)r->vma_start,
                 (unsigned long long)r->vma_end, (unsigned)r->prot);
        if (r->slot >= 16) {
            uint64_t q[5];
            if (mdbg_copyout(pid, (intptr_t)(r->slot - 16), q, sizeof(q)) == 0) {
                fg_logf("INFO", "probe: hit[%d] around=%016llx %016llx [%016llx] %016llx %016llx",
                        t, (unsigned long long)q[0], (unsigned long long)q[1],
                        (unsigned long long)q[2], (unsigned long long)q[3],
                        (unsigned long long)q[4]);
                summaryf("around[%d] %016llx %016llx [%016llx] %016llx %016llx", t,
                         (unsigned long long)q[0], (unsigned long long)q[1],
                         (unsigned long long)q[2], (unsigned long long)q[3],
                         (unsigned long long)q[4]);
            }
        }
    }
    if (ps.hits > 0) {
        fg_logf("INFO", "probe: data-only hook surface PRESENT (%d pointer(s) in readable memory)",
                ps.hits);
        summaryf("verdict=PRESENT hits=%d", ps.hits);
    } else if (ntg > 0) {
        fg_logf("INFO", "probe: no import pointer found in scanned readable memory (scanned_bytes=%llu of readable_bytes=%llu, budget_exhausted=%s)",
                (unsigned long long)ps.scanned,
                (unsigned long long)read_total_bytes,
                ps.skipped_vmas > 0 ? "yes" : "no");
        summaryf("verdict=NONE scanned=%llu readable=%llu budget_exhausted=%s",
                 (unsigned long long)ps.scanned,
                 (unsigned long long)read_total_bytes,
                 ps.skipped_vmas > 0 ? "yes" : "no");
    }
    free(ps.buf);
    free(vm_buf);
}

int fg_probe_run(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t size = 0;
    uint8_t *buf, *p;
    int found = 0;
    int listed = 0;

    fg_logf("INFO", "probe: read-only GTA VI inspection starting");
    log_fw();
    g_summary = fopen(PROBE_SUMMARY_FILE, "w");
    summaryf("ps5-framegen v%s probe summary", FG_VERSION);
    summaryf("fw=0x%08x", kernel_get_fw_version());
    test_mdbg_ro_write();
    if (!kernel_get_proc(getpid()))
        fg_logf("WARN", "probe: kernel R/W not available in this payload context");

    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) {
        fg_logf("ERROR", "probe: sysctl KERN_PROC_PROC size failed (errno=%d)", errno);
        return -1;
    }
    buf = (uint8_t *)malloc(size);
    if (!buf) {
        fg_logf("ERROR", "probe: malloc failed");
        return -1;
    }
    if (sysctl(mib, 4, buf, &size, NULL, 0) != 0) {
        fg_logf("ERROR", "probe: sysctl KERN_PROC_PROC failed (errno=%d)", errno);
        free(buf);
        return -1;
    }

    for (p = buf; p + offsetof(struct kinfo_proc, ki_comm) <= buf + size;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        uint8_t info[0x100];
        char tid[16];
        pid_t pid;

        if (ki->ki_structsize <= 0)
            break;
        p += ki->ki_structsize;
        pid = ki->ki_pid;
        if (pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9) != 0)
            continue;
        memset(info, 0, sizeof(info));
        if (sceKernelGetAppInfo(pid, info) != 0)
            continue;
        find_tid(info, sizeof(info), tid);
        if (listed < 16) {
            fg_logf("INFO", "probe: eboot pid=%d tid=%s comm=%s", (int)pid, tid, ki->ki_comm);
            listed++;
        }
        if (is_gta6_tid(tid)) {
            found++;
            probe_game_process(pid, tid);
        }
    }
    free(buf);

    if (found == 0)
        fg_logf("INFO", "probe: no GTA VI process (PPSA01547/38500/29660) found; start GTA VI and rerun probe");
    else
        fg_logf("INFO", "probe: done, GTA VI processes=%d", found);
    summaryf("done found=%d", found);
    if (g_summary) {
        fclose(g_summary);
        g_summary = NULL;
    }
    return 0;
}
