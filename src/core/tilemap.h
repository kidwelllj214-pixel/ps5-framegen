/*
 * tilemap.h - PS5 VideoOut tiled framebuffer layout.
 *
 * The tiling bit-mix is derived from the PS5 SDL video driver
 * (ps5-payload-dev/SDL, src/video/ps5/SDL_ps5tilemap.c, zlib licence).
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#define FG_TILE_WIDTH  512u
#define FG_TILE_HEIGHT 128u
#define FG_TILE_PIXELS (FG_TILE_WIDTH * FG_TILE_HEIGHT)

typedef struct fg_tilemap {
    uint32_t width;
    uint32_t height;
    uint32_t *colx;      /* width/4 entries */
    uint32_t yoff[FG_TILE_HEIGHT];
} fg_tilemap_t;

uint32_t fg_tile_offset(uint32_t x, uint32_t y);
size_t fg_tilemap_buffer_bytes(uint32_t width, uint32_t height);
int fg_tilemap_init(fg_tilemap_t *t, uint32_t width, uint32_t height);
void fg_tilemap_free(fg_tilemap_t *t);
/* Tiled index (in uint32 pixels) for source pixel (x,y). */
uint32_t fg_tile_index(const fg_tilemap_t *t, uint32_t x, uint32_t y);
/* Convert a full linear frame into the tiled layout. */
void fg_tilemap_blit(fg_tilemap_t *t, const uint32_t *src, uint32_t stride,
                     uint32_t *dst);
