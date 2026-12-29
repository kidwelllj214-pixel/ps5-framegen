/*
 * scene.c - deterministic synthetic frames for benchmarks and demos.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#include "scene.h"

#include <string.h>

static uint32_t px_rgb(uint32_t r, uint32_t g, uint32_t b) {
    return 0xff000000u | ((b & 0xffu) << 16) | ((g & 0xffu) << 8) | (r & 0xffu);
}

static void fill_rect(uint32_t *pixels, uint32_t width, uint32_t height,
                      uint32_t stride, int x0, int y0, int w, int h,
                      uint32_t color) {
    int y;
    for (y = y0; y < y0 + h; y++) {
        int x;
        if (y < 0 || y >= (int)height)
            continue;
        for (x = x0; x < x0 + w; x++) {
            if (x >= 0 && x < (int)width)
                pixels[(size_t)y * stride + x] = color;
        }
    }
}

static void fill_background(uint32_t *pixels, uint32_t width, uint32_t height,
                            uint32_t stride) {
    uint32_t y, x;
    for (y = 0; y < height; y++) {
        uint32_t *row = pixels + (size_t)y * stride;
        uint32_t r = 8u + (y * 24u) / height;
        uint32_t g = 12u + (y * 28u) / height;
        uint32_t b = 32u + (y * 64u) / height;
        uint32_t base = px_rgb(r, g, b);
        for (x = 0; x < width; x++)
            row[x] = base;
    }
}

static void draw_textured_square(uint32_t *pixels, uint32_t width, uint32_t height,
                                 uint32_t stride, uint32_t x0, uint32_t y0,
                                 uint32_t size) {
    uint32_t y, x;
    for (y = 0; y < size; y++) {
        uint32_t py = y0 + y;
        if (py >= height)
            break;
        for (x = 0; x < size; x++) {
            uint32_t pxx = x0 + x;
            if (pxx >= width)
                break;
            {
                uint32_t r = 150u + ((x * 13u + y * 7u) & 63u);
                uint32_t g = 170u + ((x * 5u + y * 11u) & 31u);
                uint32_t b = 40u + ((x * 3u + y * 5u) & 63u);
                pixels[(size_t)py * stride + pxx] = px_rgb(r, g, b);
            }
        }
    }
    /* bright border helps motion matching */
    for (x = 0; x < size; x++) {
        if (y0 < height && x0 + x < width)
            pixels[(size_t)y0 * stride + x0 + x] = px_rgb(255, 255, 255);
        if (y0 + size - 1u < height && x0 + x < width)
            pixels[(size_t)(y0 + size - 1u) * stride + x0 + x] = px_rgb(255, 255, 255);
    }
    for (y = 0; y < size; y++) {
        if (y0 + y < height && x0 < width)
            pixels[(size_t)(y0 + y) * stride + x0] = px_rgb(255, 255, 255);
        if (y0 + y < height && x0 + size - 1u < width)
            pixels[(size_t)(y0 + y) * stride + x0 + size - 1u] = px_rgb(255, 255, 255);
    }
}

void fg_scene_motion_pair(uint32_t *prev, uint32_t *cur, uint32_t *ideal,
                          uint32_t width, uint32_t height) {
    uint32_t size = 48u;
    uint32_t base_x = width / 4u;
    uint32_t base_y = (height - size) / 2u;

    fill_background(prev, width, height, width);
    fill_background(cur, width, height, width);
    fill_background(ideal, width, height, width);
    draw_textured_square(prev, width, height, width, base_x, base_y, size);
    draw_textured_square(cur, width, height, width, base_x + 8u, base_y, size);
    draw_textured_square(ideal, width, height, width, base_x + 4u, base_y, size);
}

void fg_scene_render(uint32_t *pixels, uint32_t width, uint32_t height,
                     uint32_t stride, uint32_t tick) {
    uint32_t y;
    uint32_t t = tick;

    for (y = 0; y < height; y++) {
        uint32_t *row = pixels + (size_t)y * stride;
        uint32_t r = 10u + ((y + t * 2u) * 20u) / height;
        uint32_t g = 16u + (y * 30u) / height;
        uint32_t b = 40u + ((y + t * 3u) * 50u) / height;
        uint32_t base = px_rgb(r, g, b);
        uint32_t x;
        for (x = 0; x < width; x++)
            row[x] = base;
    }

    /* moving bright blocks, deterministic positions */
    {
        int x0 = (int)((t * 9u) % (width - 180u)) + 20;
        int y0 = (int)((t * 4u) % (height - 200u)) + 40;
        int x1 = (int)((width - 260u) - ((t * 7u) % (width - 300u)));
        int y1 = (int)((height - 260u) - ((t * 5u) % (height - 300u)));
        int x2 = (int)((t * 13u) % (width - 120u)) + 30;
        int y2 = (int)((height - 120u) - ((t * 6u) % (height - 140u)));

        fill_rect(pixels, width, height, stride, x0, y0, 140, 96, px_rgb(235, 90, 60));
        fill_rect(pixels, width, height, stride, x0 + 20, y0 + 18, 48, 40, px_rgb(255, 210, 70));
        fill_rect(pixels, width, height, stride, x1, y1, 110, 110, px_rgb(60, 200, 235));
        fill_rect(pixels, width, height, stride, x1 + 16, y1 + 16, 36, 36, px_rgb(250, 250, 250));
        fill_rect(pixels, width, height, stride, x2, y2, 76, 76, px_rgb(120, 230, 110));
        fill_rect(pixels, width, height, stride, x2 + 12, y2 + 12, 24, 24, px_rgb(30, 40, 80));
    }

    /* HUD-like bar at the top */
    fill_rect(pixels, width, height, stride, 24, 20, 180, 14, px_rgb(230, 230, 230));
    fill_rect(pixels, width, height, stride, 24, 20, 40 + (int)((t % 60u) * 2u), 14, px_rgb(255, 120, 40));
}
