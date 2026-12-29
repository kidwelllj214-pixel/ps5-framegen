/*
 * tilemap.c - PS5 VideoOut tiled framebuffer layout.
 *
 * Reference: ps5-payload-dev/SDL, src/video/ps5/SDL_ps5tilemap.c (zlib).
 * The layout places 512x128 pixel tiles in a swizzled order within 8-row
 * bands; each tile is 64 KiB. The scanout engine reads this layout directly.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "tilemap.h"

#include <stdlib.h>
#include <string.h>

uint32_t fg_tile_offset(uint32_t x, uint32_t y) {
    return (((x) & 1u) << 0 |
            ((x >> 1) & 1u) << 1 |
            ((y >> 0) & 1u) << 2 |
            ((y >> 1) & 1u) << 3 |
            ((y >> 2) & 1u) << 4 |
            ((x >> 2) & 1u) << 5 |
            (((x >> 3) ^ (y >> 3)) & 1u) << 6 |
            (((x >> 4) ^ (y >> 4)) & 1u) << 7 |
            (((x >> 6) ^ (y >> 5)) & 1u) << 8 |
            (((x >> 5) ^ (y >> 6)) & 1u) << 9 |
            ((y >> 3) & 1u) << 10 |
            ((x >> 4) & 1u) << 11 |
            ((y >> 6) & 1u) << 12 |
            ((x >> 6) & 1u) << 13 |
            ((x >> 7) & 1u) << 14 |
            ((x >> 8) & 1u) << 15);
}

size_t fg_tilemap_buffer_bytes(uint32_t width, uint32_t height) {
    uint32_t last_band = ((height - 1u) / FG_TILE_HEIGHT) * (FG_TILE_HEIGHT * width);
    uint32_t last_tile = ((width - 1u) / FG_TILE_WIDTH) * FG_TILE_PIXELS;
    return ((size_t)last_band + last_tile + FG_TILE_PIXELS) * sizeof(uint32_t);
}

int fg_tilemap_init(fg_tilemap_t *t, uint32_t width, uint32_t height) {
    uint32_t x, y;

    if (!t || width == 0 || height == 0 || (width & 3u) != 0)
        return -1;
    memset(t, 0, sizeof(*t));
    t->colx = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(width / 4u));
    if (!t->colx)
        return -1;
    t->width = width;
    t->height = height;
    for (x = 0; x < width; x += 4u)
        t->colx[x / 4u] = (x / FG_TILE_WIDTH) * FG_TILE_PIXELS +
                          fg_tile_offset(x % FG_TILE_WIDTH, 0);
    for (y = 0; y < FG_TILE_HEIGHT; y++)
        t->yoff[y] = fg_tile_offset(0, y);
    return 0;
}

void fg_tilemap_free(fg_tilemap_t *t) {
    if (!t)
        return;
    free(t->colx);
    t->colx = NULL;
}

uint32_t fg_tile_index(const fg_tilemap_t *t, uint32_t x, uint32_t y) {
    return ((x / FG_TILE_WIDTH) * FG_TILE_PIXELS +
            (y / FG_TILE_HEIGHT) * (FG_TILE_HEIGHT * t->width) +
            (fg_tile_offset(x % FG_TILE_WIDTH, 0) ^
             fg_tile_offset(0, y % FG_TILE_HEIGHT)));
}

void fg_tilemap_blit(fg_tilemap_t *t, const uint32_t *src, uint32_t stride,
                     uint32_t *dst) {
    uint32_t width = t->width;
    uint32_t height = t->height;
    uint32_t quads = width / 4u;
    uint32_t y, g;

    for (y = 0; y < height; y += 8u) {
        uint32_t rows = height - y;
        uint32_t band_base = (y / FG_TILE_HEIGHT) * (FG_TILE_HEIGHT * width);
        uint32_t yo = t->yoff[y % FG_TILE_HEIGHT];

        if (rows > 8u)
            rows = 8u;
        for (g = 0; g < quads; g++) {
            uint32_t *o = dst + band_base + (t->colx[g] ^ yo);
            const uint32_t *s = src + (size_t)y * stride + (size_t)g * 4u;
            uint32_t k = 0;
            for (; k + 1u < rows; k += 2u) {
                memcpy(o + (k * 4u), s + (size_t)k * stride, 16);
                memcpy(o + (k * 4u) + 4u, s + (size_t)(k + 1u) * stride, 16);
            }
            if (k < rows)
                memcpy(o + (k * 4u), s + (size_t)k * stride, 16);
        }
    }
}
