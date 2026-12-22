/* What a crash looked like, kept across the restart that follows it (crash.c).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* The time now, told every so often: a crash can't ask for it. */
void crash_clock(int64_t wall_s);
/* The last crash in words, or NULL. The caller frees it, and clears it once it is written down. */
char *crash_text(void);
void crash_clear(void);
/* The task on the hardware watchdog, so that a crash can say where it stood. */
void crash_watched(TaskHandle_t t);
/* The same words for a restart on purpose, with where a task that stopped going round stands. The caller frees it. */
char *crash_stopped_text(const char *why, TaskHandle_t task);
