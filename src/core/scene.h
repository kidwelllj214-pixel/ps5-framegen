/*
 * scene.h - deterministic synthetic frames for benchmarks and demos.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#pragma once

#include <stdint.h>

/* Animated scene for the VideoOut demo / timing benchmarks. */
void fg_scene_render(uint32_t *pixels, uint32_t width, uint32_t height,
                     uint32_t stride, uint32_t tick);

/*
 * Synthetic two-frame motion test: a textured square moves +8 px between
 * prev and cur; ideal is the true intermediate frame (+4 px).
 */
void fg_scene_motion_pair(uint32_t *prev, uint32_t *cur, uint32_t *ideal,
                          uint32_t width, uint32_t height);
