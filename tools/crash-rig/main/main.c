/* One way to crash after the other, each told by the start that follows it. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app.h"
#include "crash.h"

cn_engine *g_engine;
static RTC_NOINIT_ATTR uint32_t s_magic, s_round;

static int *volatile s_nowhere = (int *)0x18;
static __attribute__((noinline)) int read_a_pointer(void) { return *s_nowhere + 1; }
static __attribute__((noinline, noclone, optimize("O0"))) int look_at_a_drive(int depth) { return depth ? look_at_a_drive(depth - 1) + 1 : read_a_pointer(); }

static void null_pointer(void *arg) { printf("%d\n", look_at_a_drive(3)); vTaskDelete(NULL); }
static void aborts(void *arg) { esp_system_abort("drive list out of order\nsecond line"); }
static __attribute__((noinline)) void wait_for_the_card(void) { vTaskDelay(portMAX_DELAY); }
static void hangs(void *arg)
{
    esp_task_wdt_add(NULL);
    crash_watched(xTaskGetCurrentTaskHandle());
    wait_for_the_card();
    vTaskDelete(NULL);
}
static __attribute__((noinline)) void count_forever(void) { for (volatile int i = 0;; i++) {} }
static void spins(void *arg) { count_forever(); vTaskDelete(NULL); }
static __attribute__((noinline)) void eat(int n)
{
    volatile char big[512];
    memset((void *)big, n, sizeof(big));
    if (n) eat(n - 1);
    big[1]++;
}
static void overflows(void *arg) { eat(40); vTaskDelete(NULL); }
static void (*volatile s_no_function)(void) = (void (*)(void))0x4;
static void nowhere(void *arg) { s_no_function(); }

void app_main(void)
{
    if (s_magic != 0x51CE55ED) {
        s_magic = 0x51CE55ED;
        s_round = 0;
        crash_clear();
    }
    char *was = crash_text();
    printf("RIG round=%u reset=%d\n%s\nRIG end\n", (unsigned)s_round, (int)esp_reset_reason(), was ? was : "no crash");
    free(was);
    if (s_round != 2) crash_clear(); /* one is left lying, as when there is no storage: the next says so */

    static char ring[4096];
    static cn_engine e;
    e.trace.on = true;
    e.trace.ring = ring;
    e.trace.cap = sizeof(ring);
    for (int i = 0; i < 300; i++) {
        char line[64];
        int n = snprintf(line, sizeof(line), "+%d car line number %d of round %u\n", i * 10, i, (unsigned)s_round);
        for (int k = 0; k < n; k++) ring[e.trace.total++ % sizeof(ring)] = line[k];
    }
    g_engine = &e;
    crash_clock(1798000000);

    if (s_round == 0) {
        /* a restart on purpose: where a waiting task stands, and one that goes in circles */
        TaskHandle_t waiting, turning;
        xTaskCreatePinnedToCore(hangs, "sync", 3072, NULL, 3, &waiting, 1);
        vTaskDelay(100);
        esp_task_wdt_delete(waiting);
        xTaskCreatePinnedToCore(spins, "vehicle", 3072, NULL, 3, &turning, 1);
        vTaskDelay(100);
        char *a = crash_stopped_text("the network task stopped responding", waiting), *b = crash_stopped_text("the vehicle task stopped responding", turning);
        printf("RIG round=on-purpose\n%s%sRIG end\n", a, b);
        vTaskDelete(waiting);
        vTaskDelete(turning);
    }

    static void (*const ways[])(void *) = {null_pointer, aborts, hangs, overflows, nowhere};
    static const char *const names[] = {"vehicle", "sync", "house", "link", "nimble_host"};
    if (s_round >= sizeof(ways) / sizeof(ways[0])) {
        printf("RIG done\n");
        s_magic = 0;
        fflush(stdout);
        for (;;) vTaskDelay(1000);
    }
    uint32_t round = s_round++;
    xTaskCreate(ways[round], names[round], 3072, NULL, 6, NULL);
    vTaskDelay(pdMS_TO_TICKS(20000));
    printf("RIG round %u did not crash\n", (unsigned)round);
    esp_restart();
}
