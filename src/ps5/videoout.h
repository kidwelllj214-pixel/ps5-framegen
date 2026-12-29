/*
 * videoout.h - standalone PS5 VideoOut presenter for the frame-gen demo.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#pragma once

#include <stdint.h>

int fg_video_open(uint32_t width, uint32_t height);
/*
 * Convert linear frame via the tiled PS5 layout, submit a flip on slot
 * (0 or 1) and wait for the flip event.
 */
int fg_video_present(const uint32_t *linear, uint32_t width, uint32_t stride,
                     int slot, int64_t flip_arg);
void fg_video_close(void);
uint32_t fg_video_width(void);
uint32_t fg_video_height(void);
