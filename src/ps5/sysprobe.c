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
 *      process's readable+writable VMAs for 8-byte pointers to them
 *      (GOT/import-table candidates for a data-only hook).
 *
 * Everything here is read-only; it deliberately does not patch the game.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "sysprobe.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#include "log.h"

#define GTA6_TID_COUNT 3

static const char *const g_gta6_tids[GTA6_TID_COUNT] = {
    "PPSA01547",
    "PPSA38500",
    "PPSA29660"
};

typedef struct app_info {
    uint32_t app_id;
    uint64_t unknown1;
    uint32_t app_type;
    char title_id[10];
    char unknown2[0x3c];
    char pad[0xb0];
} app_info_t;

int sceKernelGetAppInfo(pid_t pid, void *info);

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

/* Scan one RW VMA for pointers equal to any target. */
static void scan_vma_for_ptrs(pid_t pid, uint64_t start, uint64_t end,
                              probe_target_t *tg, int ntg,
                              uint64_t *scanned, int *hits_total) {
    const size_t chunk = 1u << 20; /* 1 MiB */
    uint8_t *buf = (uint8_t *)malloc(chunk);
    uint64_t pos = start & ~7ull;

    if (!buf)
        return;
    while (pos < end) {
        uint32_t len = (uint32_t)((end - pos) > chunk ? chunk : (end - pos));
        size_t i;
        if (len < 8)
            break;
        if (mdbg_copyout(pid, (intptr_t)pos, buf, len) == 0) {
            for (i = 0; i + 8 <= len; i += 8) {
                uint64_t val;
                int t;
                memcpy(&val, buf + i, 8);
                for (t = 0; t < ntg; t++) {
                    if (tg[t].addr && val == tg[t].addr) {
                        if (*hits_total < 24) {
                            fg_logf("INFO", "probe: GOT? pid=%d addr=0x%llx value=0x%llx (%s)",
                                    (int)pid, (unsigned long long)(pos + i),
                                    (unsigned long long)val, tg[t].name);
                        }
                        tg[t].hits++;
                        (*hits_total)++;
                    }
                }
            }
            *scanned += len;
        }
        if (len <= 8)
            break;
        pos += (uint64_t)(len - 8);
    }
    free(buf);
}

static void probe_game_process(pid_t pid, const char *tid) {
    unsigned int vh = 0, gh = 0;
    intptr_t vbase = 0, gbase = 0;
    intptr_t submit = 0, eop = 0, gsub = 0, gflip = 0;
    intptr_t ebase = 0;
    unsigned int eh = 0;
    probe_target_t tg[4];
    int ntg = 0, t;
    uint64_t scan_budget = 512ull * 1024ull * 1024ull;
    uint64_t scanned = 0;
    int hits = 0;
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, (int)pid};
    size_t vm_sz = 0;
    uint8_t *vm_buf = NULL;

    memset(tg, 0, sizeof(tg));
    fg_logf("INFO", "probe: GTA VI candidate pid=%d title=%s", (int)pid, tid);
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
        vbase = kernel_dynlib_mapbase_addr(pid, vh);
        fg_logf("INFO", "probe: libSceAgc base=0x%llx", (unsigned long long)vbase);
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
        uint8_t *ptr = vm_buf;
        int logged_text = 0;
        int rw_vmas = 0, total_vmas = 0;
        while (ptr + offsetof(struct kinfo_vmentry, kve_path) <= vm_buf + vm_sz) {
            struct kinfo_vmentry *kv = (struct kinfo_vmentry *)ptr;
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
            }

            if ((prot & 3u) == 3u) {
                rw_vmas++;
                if (ntg > 0 && scanned < scan_budget) {
                    uint64_t budget_end = start + (scan_budget - scanned);
                    uint64_t s = start;
                    uint64_t e = end;
                    if (s < 0x10000ull)
                        s = 0x10000ull;
                    if (e > budget_end)
                        e = budget_end;
                    if (e > s)
                        scan_vma_for_ptrs(pid, s, e, tg, ntg, &scanned, &hits);
                }
            }
        }
        fg_logf("INFO", "probe: VMAs total=%d rw=%d scanned_bytes=%llu GOT_hits=%d (cap 512 MiB)",
                total_vmas, rw_vmas, (unsigned long long)scanned, hits);
        for (t = 0; t < ntg; t++)
            fg_logf("INFO", "probe: target %s addr=0x%llx hits=%d", tg[t].name,
                    (unsigned long long)tg[t].addr, tg[t].hits);
        if (hits > 0)
            fg_logf("INFO", "probe: data-only hook surface PRESENT (pointer to an import in writable memory)");
        else if (ntg > 0)
            fg_logf("INFO", "probe: no import pointer found in RW memory within budget (may be resolved indirectly or scan incomplete)");
        if (!logged_text)
            fg_logf("WARN", "probe: could not identify eboot .text VMA");
    }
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
    return 0;
}
