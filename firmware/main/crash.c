/* What a crash looked like, kept across the restart that follows it.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ESP-IDF prints a crash to the serial port, and in a car nobody is listening. This notes the same in RTC
 * memory, which a restart leaves alone: what went wrong, in which task, the way there (the stack), and the
 * newest lines of debug mode's record if it was on. The next start writes it to storage, and the support
 * bundle and the phone's report carry it. tools/crash_lines.py turns the addresses into functions and lines.
 *
 * The hook runs inside the panic handler: interrupts are off, the other core stands still and may hold any
 * lock, and the memory may be damaged. So nothing here takes a lock, allocates or loops without an end. The
 * hardware's own watchdog is running by then and restarts the chip within ten seconds whatever happens here. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_cpu_utils.h"
#include "esp_debug_helpers.h"
#include "esp_memory_utils.h"
#include "esp_private/freertos_debug.h"
#include "esp_private/panic_internal.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xtensa_context.h"

#include "app.h"
#include "crash.h"

#define MAGIC 0xC4A5C4A5u
#define FRAMES 24
#define TAIL 1400

typedef struct {
    uint32_t magic, sum;
    uint32_t again;     /* how many more since the last one that was written down */
    uint32_t uptime_ms;
    int64_t wall;       /* 0 when the time wasn't known */
    uint32_t core, cause, vaddr, fault; /* vaddr means something only when the processor itself objected (fault) */
    char task[16], fw[16], build[12], why[160];
    uint32_t n, pcs[FRAMES];
    uint32_t stuck_n, stuck_pcs[FRAMES]; /* where the task stands that the watchdog waited for */
    uint32_t tail_len;
    char tail[TAIL];
} record;

static RTC_NOINIT_ATTR record s_rec;
static int64_t s_wall_base; /* the wall clock at start-up; asking for it takes a lock */
static char s_stuck[64];    /* the tasks the watchdog waited for */
static TaskHandle_t s_watched;

extern bool g_panic_abort;
extern char *g_panic_abort_details;

static uint32_t sum(const record *r)
{
    const uint8_t *p = (const uint8_t *)&r->again;
    uint32_t h = 2166136261u;
    for (size_t i = 0, n = sizeof(*r) - offsetof(record, again); i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

static bool valid(const record *r)
{
    return r->magic == MAGIC && r->n <= FRAMES && r->stuck_n <= FRAMES && r->tail_len <= TAIL && r->sum == sum(r);
}

static void seal(record *r)
{
    r->sum = sum(r);
    r->magic = MAGIC;
}

static void add(char *out, size_t n, const char *s)
{
    size_t at = strnlen(out, n - 1);
    while (s && *s && at < n - 1) {
        char c = *s++;
        out[at++] = c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
    }
    out[at] = 0;
}

static uint32_t code(uint32_t pc) { return esp_cpu_process_stack_pc(pc); }

/* From a frame to its callers. As ESP-IDF prints it: up to and including the first step that makes no sense any more. */
static uint32_t walk(esp_backtrace_frame_t *bt, uint32_t *pcs, uint32_t n)
{
    for (bool sane = esp_stack_ptr_is_sane(bt->sp); sane && bt->next_pc && n < FRAMES;) {
        sane = esp_backtrace_get_next_frame(bt);
        pcs[n++] = code(bt->pc);
    }
    return n;
}

/* Where a task stands that isn't running: from what it left on its stack when it last gave way. */
static uint32_t stack_of(TaskHandle_t t, uint32_t *pcs)
{
    TaskSnapshot_t s;
    for (int c = 0; c < portNUM_PROCESSORS; c++)
        if (xTaskGetCurrentTaskHandleForCore(c) == t) return 0;
    if (!t || !vTaskGetSnapshot(t, &s) || !esp_stack_ptr_is_sane((uint32_t)s.pxTopOfStack)) return 0;
    const XtExcFrame *f = (const XtExcFrame *)s.pxTopOfStack;
    if (f->exit) { /* interrupted: everything was saved */
        esp_backtrace_frame_t bt = {.pc = (uint32_t)f->pc, .sp = (uint32_t)f->a1, .next_pc = (uint32_t)f->a0};
        pcs[0] = code(bt.pc);
        return walk(&bt, pcs, 1);
    }
    /* it waits for something: the frame is the scheduler's own, called from where it waits */
    esp_backtrace_frame_t bt = {.sp = (uint32_t)f, .next_pc = (uint32_t)((const XtSolFrame *)f)->pc};
    return walk(&bt, pcs, 0);
}

static void note(const panic_info_t *info)
{
    static bool noting;
    if (noting) return; /* a crash while noting a crash: what there is has to do */
    noting = true;
    record *r = &s_rec;
    uint32_t again = valid(r) ? r->again + 1 : 0;
    memset(r, 0, sizeof(*r));
    r->again = again;
    int64_t up = esp_timer_get_time();
    r->uptime_ms = (uint32_t)(up / 1000);
    r->wall = s_wall_base ? s_wall_base + up / 1000000 : 0;
    r->core = (uint32_t)info->core;
    add(r->fw, sizeof(r->fw), CN_FW_VERSION);
    add(r->build, sizeof(r->build), esp_app_get_elf_sha256_str());
    if (s_stuck[0]) {
        add(r->why, sizeof(r->why), "nothing heard from ");
        add(r->why, sizeof(r->why), s_stuck);
        add(r->why, sizeof(r->why), " for too long");
    } else {
        add(r->why, sizeof(r->why), g_panic_abort && g_panic_abort_details ? g_panic_abort_details : info->reason ? info->reason : "unknown");
    }
    const XtExcFrame *f = info->frame;
    if (f) {
        r->cause = (uint32_t)f->exccause;
        r->fault = !g_panic_abort && !info->pseudo_excause;
        r->vaddr = (uint32_t)f->excvaddr;
        esp_backtrace_frame_t bt = {.pc = (uint32_t)f->pc, .sp = (uint32_t)f->a1, .next_pc = (uint32_t)f->a0, .exc_frame = f};
        r->pcs[r->n++] = code(bt.pc);
        /* a call through a bad pointer: where it came from is still in the register the call put it in */
        if (r->fault && !esp_ptr_executable((void *)code(bt.pc)) && esp_ptr_executable((void *)code((uint32_t)f->a8))) r->pcs[r->n++] = code((uint32_t)f->a8);
        r->n = walk(&bt, r->pcs, r->n);
    }
    seal(r); /* the rest reads memory that may be damaged: what is certain comes first */
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(info->core);
    if (t) add(r->task, sizeof(r->task), pcTaskGetName(t));
    seal(r);
    if (s_stuck[0]) {
        r->stuck_n = stack_of(s_watched, r->stuck_pcs);
        seal(r);
    }
    if (g_engine && g_engine->trace.on && g_engine->trace.ring && g_engine->trace.cap) {
        const cn_trace_state *tr = &g_engine->trace;
        size_t n = tr->total < TAIL ? (size_t)tr->total : TAIL;
        for (size_t i = 0; i < n; i++) r->tail[i] = tr->ring[(size_t)((tr->total - n + i) % tr->cap)];
        r->tail_len = (uint32_t)n;
        seal(r);
    }
}

void __real_esp_panic_handler(panic_info_t *info);
void __wrap_esp_panic_handler(panic_info_t *info);

/* Linked in place of ESP-IDF's (main/CMakeLists.txt), which it calls when it is done. */
void __wrap_esp_panic_handler(panic_info_t *info)
{
    note(info);
    __real_esp_panic_handler(info);
}

static void stuck_task(void *ctx, const char *s)
{
    (void)ctx;
    /* a caption, then for each task a dash, its name and the cores it may run on */
    if (!strncmp(s, "\n - ", 4)) add(s_stuck, sizeof(s_stuck), s_stuck[0] ? ", " : "");
    else if (strncmp(s, "Task watchdog", 13) != 0 && strncmp(s, " (CPU", 5) != 0) add(s_stuck, sizeof(s_stuck), s);
}

/* ESP-IDF calls this when the watchdog runs out, just before it brings the chip down. */
void esp_task_wdt_isr_user_handler(void) { esp_task_wdt_print_triggered_tasks(stuck_task, NULL, NULL); }

void crash_watched(TaskHandle_t t) { s_watched = t; }

void crash_clock(int64_t wall_s) { s_wall_base = wall_s > 0 ? wall_s - esp_timer_get_time() / 1000000 : 0; }

typedef struct {
    char *p;
    size_t n, cap;
} text;

static void say(text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(text *t, const char *fmt, ...)
{
    if (!t->p || t->n >= t->cap - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->p + t->n, t->cap - t->n, fmt, ap);
    va_end(ap);
    if (n > 0) t->n = t->n + (size_t)n < t->cap ? t->n + (size_t)n : t->cap - 1;
}

static void say_stack(text *t, const char *whose, const uint32_t *pcs, uint32_t n)
{
    if (!n) return;
    say(t, "stack%s%s", whose[0] ? " of " : "", whose);
    for (uint32_t i = 0; i < n; i++) say(t, " 0x%08x", (unsigned)pcs[i]);
    say(t, "\n");
}

/* The last crash in words, or NULL when there was none since it was last written down. The caller frees it. */
char *crash_text(void)
{
    const record *r = &s_rec;
    if (!valid(r)) return NULL;
    text t = {.cap = 800 + 2 * FRAMES * 11 + TAIL};
    t.p = malloc(t.cap);
    char when[24] = "";
    if (r->wall > 0) cn_iso8601(r->wall, when);
    say(&t, "CANary %.15s crashed after %u s%s%s: %.159s (task \"%.15s\", core %u)\n", r->fw, (unsigned)(r->uptime_ms / 1000), when[0] ? ", at " : "", when, r->why,
        r->task[0] ? r->task : "?", (unsigned)r->core);
    if (r->again) say(&t, "and %u more before that since the last start that could write it down\n", (unsigned)r->again);
    if (r->fault) say(&t, "cause %u at address 0x%08x\n", (unsigned)r->cause, (unsigned)r->vaddr);
    say(&t, "build %.11s\n", r->build);
    say_stack(&t, "", r->pcs, r->n);
    say_stack(&t, "the task that stopped", r->stuck_pcs, r->stuck_n);
    if (r->tail_len) {
        /* from the start of a line on */
        const char *nl = memchr(r->tail, '\n', r->tail_len), *from = nl ? nl + 1 : r->tail;
        say(&t, "before it:\n%.*s", (int)(r->tail_len - (uint32_t)(from - r->tail)), from);
    }
    return t.p;
}

void crash_clear(void) { s_rec.magic = 0; }

/* For a restart on purpose because a task stopped going round: the same words, with where that task stands.
 * The caller frees it. */
char *crash_stopped_text(const char *why, TaskHandle_t task)
{
    text t = {.cap = 400 + FRAMES * 11};
    t.p = malloc(t.cap);
    say(&t, "CANary %s restarted itself after %u s: %s\nbuild %s\n", CN_FW_VERSION, (unsigned)(esp_timer_get_time() / 1000000), why, esp_app_get_elf_sha256_str());
    if (task) {
        uint32_t pcs[FRAMES];
        bool spins = eTaskGetState(task) == eRunning; /* going in circles on the other core: stopped for a look */
        if (spins) {
            vTaskSuspend(task);
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        say_stack(&t, spins ? "the task that spins" : "the task that stopped", pcs, stack_of(task, pcs));
        if (spins) vTaskResume(task);
    }
    return t.p;
}
