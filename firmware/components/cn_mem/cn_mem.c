/* See cn_mem.h. SPDX-License-Identifier: GPL-3.0-or-later */
#define CN_MEM_PLAIN
#include "cn_mem.h"

#include "cJSON.h"
#include "esp_heap_caps.h"

#define BIG (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define ANY MALLOC_CAP_DEFAULT

void *cn_malloc(size_t n) { return heap_caps_malloc_prefer(n, 2, BIG, ANY); }
void *cn_calloc(size_t n, size_t size) { return heap_caps_calloc_prefer(n, size, 2, BIG, ANY); }
void *cn_realloc(void *p, size_t n) { return heap_caps_realloc_prefer(p, n, 2, BIG, ANY); }

char *cn_strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = cn_malloc(n);
    return p ? memcpy(p, s, n) : NULL;
}

void cn_mem_init(void)
{
    cJSON_Hooks hooks = {.malloc_fn = cn_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
}
