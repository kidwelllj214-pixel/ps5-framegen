/*
 * videoout.c - standalone PS5 VideoOut presenter for the frame-gen demo.
 *
 * API sequence follows the proven PS5 SDL driver (ps5-payload-dev/SDL,
 * src/video/ps5/SDL_ps5video.c, zlib licence): open VideoOut on user 0xff,
 * allocate main direct memory, map it, register two tiled buffers and flip
 * through an equate. Running this opens our own display output; it does not
 * attach to a running game.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "videoout.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/event.h>

#include "log.h"
#include "tilemap.h"

typedef struct fg_vout_buf {
    void *data;
    uint64_t reserved[3];
} fg_vout_buf_t;

typedef struct fg_vout_attr {
    uint8_t opaque[80];
} fg_vout_attr_t;

int sceSystemServiceHideSplashScreen(void);

int sceKernelAllocateMainDirectMemory(size_t size, size_t align, int type,
                                      intptr_t *paddr);
int sceKernelMapDirectMemory(void **vaddr, size_t size, int prot, int flags,
                             intptr_t paddr, size_t align);
int sceKernelReleaseDirectMemory(intptr_t paddr, size_t size);
int sceKernelCreateEqueue(struct kevent **eq, const char *name);
int sceKernelWaitEqueue(struct kevent *eq, struct kevent *ev, int num,
                        int *out, unsigned int *usec);
int sceKernelDeleteEqueue(struct kevent *eq);

int sceVideoOutOpen(int user_id, int bus_type, int mode, const void *param);
void sceVideoOutClose(int handle);
int sceVideoOutAddFlipEvent(struct kevent *eq, int handle, void *data);
int sceVideoOutDeleteFlipEvent(struct kevent *eq, int handle);
int sceVideoOutSetFlipRate(int handle, int rate);
int sceVideoOutSubmitFlip(int handle, int buffer_index, uint32_t mode,
                          int64_t flip_arg);
void sceVideoOutSetBufferAttribute2(fg_vout_attr_t *attr, uint64_t format,
                                    uint32_t aspect, uint32_t width,
                                    uint32_t height, uint64_t pitch,
                                    uint32_t option, uint64_t reserved);
int sceVideoOutRegisterBuffers2(int handle, int start, int reserved,
                                fg_vout_buf_t *buffers, int count,
                                fg_vout_attr_t *attr, int unk, void *out);

static int g_handle = -1;
static struct kevent *g_equeue;
static int g_equeue_created;
static intptr_t g_paddr;
static size_t g_memsize;
static void *g_vaddr;
static fg_vout_buf_t g_vbuf[2];
static fg_vout_attr_t g_attr;
static fg_tilemap_t g_tmap;
static int g_tmap_ready;
static int g_single_buffer;
static uint32_t g_width, g_height;
static uint64_t g_last_err_log_ms;
static int g_err_logged;

uint32_t fg_video_width(void) { return g_width; }
uint32_t fg_video_height(void) { return g_height; }

int fg_video_open(uint32_t width, uint32_t height) {
    int rc;
    size_t need, slot;

    if (width == 0 || height == 0 || (width & 3u) != 0)
        return -1;
    if (fg_tilemap_init(&g_tmap, width, height) != 0) {
        fg_logf("ERROR", "tilemap init failed");
        return -1;
    }
    g_tmap_ready = 1;
    g_width = width;
    g_height = height;

    /* Two tiled buffers, rounded up to the 128 KiB direct-memory granularity. */
    need = fg_tilemap_buffer_bytes(width, height);
    slot = ((need + 0x20000u - 1u) & ~(size_t)0x1ffffu) + 0x20000u;
    g_memsize = slot * 2u;

    sceSystemServiceHideSplashScreen();

    g_handle = sceVideoOutOpen(0xff, 0, 0, NULL);
    if (g_handle < 0) {
        fg_logf("ERROR", "sceVideoOutOpen failed (handle=%d rc=0x%08x errno=%d)",
                g_handle, (unsigned)g_handle, errno);
        goto fail;
    }

    g_single_buffer = 0;
    rc = sceKernelAllocateMainDirectMemory(g_memsize, 0x20000, 3, &g_paddr);
    if (rc != 0) {
        fg_logf("WARN", "AllocateMainDirectMemory(%zu bytes, 2 buffers) failed rc=0x%08x errno=%d; retrying 1 buffer (%zu bytes)",
                g_memsize, (unsigned)rc, errno, slot);
        g_paddr = 0;
        g_single_buffer = 1;
        g_memsize = slot;
        rc = sceKernelAllocateMainDirectMemory(g_memsize, 0x20000, 3, &g_paddr);
    }
    if (rc != 0) {
        fg_logf("ERROR", "AllocateMainDirectMemory failed rc=0x%08x errno=%d",
                (unsigned)rc, errno);
        goto fail;
    }
    rc = sceKernelMapDirectMemory(&g_vaddr, g_memsize, 0x33, 0, g_paddr, 0x20000);
    if (rc != 0 || !g_vaddr) {
        fg_logf("ERROR", "MapDirectMemory failed rc=0x%08x errno=%d", (unsigned)rc, errno);
        goto fail;
    }
    memset(g_vbuf, 0, sizeof(g_vbuf));
    g_vbuf[0].data = g_vaddr;
    g_vbuf[1].data = g_single_buffer ? g_vaddr : (uint8_t *)g_vaddr + (g_memsize / 2u);

    rc = sceKernelCreateEqueue(&g_equeue, "framegen flip queue");
    if (rc != 0) {
        fg_logf("ERROR", "CreateEqueue failed rc=0x%08x errno=%d", (unsigned)rc, errno);
        goto fail;
    }
    g_equeue_created = 1;

    rc = sceVideoOutAddFlipEvent(g_equeue, g_handle, NULL);
    if (rc != 0) {
        fg_logf("ERROR", "VideoOutAddFlipEvent failed rc=0x%08x errno=%d", (unsigned)rc, errno);
        goto fail;
    }
    rc = sceVideoOutSetFlipRate(g_handle, 0);
    if (rc != 0) {
        fg_logf("WARN", "VideoOutSetFlipRate(0) rc=0x%08x errno=%d", (unsigned)rc, errno);
    }

    memset(&g_attr, 0, sizeof(g_attr));
    sceVideoOutSetBufferAttribute2(&g_attr, 0x8000000022000000ULL, 0,
                                   width, height, 0, 0, 0);
    rc = sceVideoOutRegisterBuffers2(g_handle, 0, 0, g_vbuf,
                                     g_single_buffer ? 1 : 2, &g_attr, 0, NULL);
    if (rc != 0) {
        fg_logf("ERROR", "VideoOutRegisterBuffers2 failed rc=0x%08x errno=%d", (unsigned)rc, errno);
        goto fail;
    }

    fg_logf("INFO", "VideoOut opened: %ux%u handle=%d direct=%zu bytes (slot=%zu, buffers=%d)",
            width, height, g_handle, g_memsize, g_memsize / (g_single_buffer ? 1u : 2u),
            g_single_buffer ? 1 : 2);
    return 0;

fail:
    fg_video_close();
    return -1;
}

int fg_video_present(const uint32_t *linear, uint32_t width, uint32_t stride,
                     int slot, int64_t flip_arg) {
    struct kevent ev;
    int junk = 0;
    int rc;

    if (g_handle < 0 || !g_tmap_ready || (slot != 0 && slot != 1))
        return -1;
    if (width != g_width)
        return -1;
    if (g_single_buffer)
        slot = 0;

    fg_tilemap_blit(&g_tmap, linear, stride, (uint32_t *)g_vbuf[slot].data);

    rc = sceVideoOutSubmitFlip(g_handle, slot, 1, flip_arg);
    if (rc != 0)
        return -1;
    rc = sceKernelWaitEqueue(g_equeue, &ev, 1, &junk, NULL);
    if (rc != 0)
        return -1;
    return 0;
}

void fg_video_close(void) {
    if (g_handle >= 0) {
        if (g_equeue_created)
            sceVideoOutDeleteFlipEvent(g_equeue, g_handle);
        sceVideoOutClose(g_handle);
        g_handle = -1;
    }
    if (g_equeue_created) {
        sceKernelDeleteEqueue(g_equeue);
        g_equeue = NULL;
        g_equeue_created = 0;
    }
    if (g_paddr) {
        sceKernelReleaseDirectMemory(g_paddr, g_memsize);
        g_paddr = 0;
    }
    g_vaddr = NULL;
    g_single_buffer = 0;
    if (g_tmap_ready) {
        fg_tilemap_free(&g_tmap);
        g_tmap_ready = 0;
    }
    (void)g_last_err_log_ms;
    (void)g_err_logged;
}
