/*
 * log.h - logging and user notifications for the PS5 payload.
 *
 * Part of ps5-framegen. Distributed under GPL-3.0-or-later.
 */
#pragma once

void fg_log_open(const char *mode);
void fg_log_close(void);
void fg_logf(const char *level, const char *fmt, ...);
void fg_notify(const char *fmt, ...);
