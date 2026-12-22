/* Bringing the other tasks to a stop, before the card is let go of. SPDX-License-Identifier: GPL-3.0-or-later */
#include "app.h"

static volatile bool s_rest;
static uint32_t s_resting; /* app_task bits */

void app_rest_point(app_task who)
{
    if (!s_rest) return;
    __atomic_fetch_or(&s_resting, (uint32_t)who, __ATOMIC_SEQ_CST);
    while (s_rest) vTaskDelay(pdMS_TO_TICKS(20));
    __atomic_fetch_and(&s_resting, ~(uint32_t)who, __ATOMIC_SEQ_CST);
}

uint32_t app_rest(uint32_t who, int max_ms, void (*tick)(void))
{
    s_rest = true;
    uint32_t busy = 0;
    for (int waited = 0; waited <= max_ms; waited += 20) {
        busy = who & ~__atomic_load_n(&s_resting, __ATOMIC_SEQ_CST);
        if (!busy) break;
        if (tick) tick();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    return busy;
}

void app_resume(void)
{
    s_rest = false;
    /* a stop asked for right after this one must not take the last one's answers for its own */
    for (int i = 0; i < 50 && __atomic_load_n(&s_resting, __ATOMIC_SEQ_CST); i++) vTaskDelay(pdMS_TO_TICKS(20));
}
