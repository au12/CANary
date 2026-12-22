/* Where CANary's own memory comes from. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The chip has some 300 KB of internal memory and 8 MB of PSRAM. The radios, the tasks' stacks and the drivers can
 * only use the internal kind, and in the car about 45 KB of it is left. ESP-IDF's malloc puts every block of up to
 * 2 KB there until none is left. Reading a vehicle profile makes tens of thousands of such blocks: in 0.8.0 every
 * request for the settings took the internal memory down to nothing, Bluetooth failed and CANary restarted.
 *
 * So what CANary allocates comes from PSRAM, whatever its size, and from internal memory only when there is no
 * PSRAM. This header is put in front of every file of canary_core and main (cn_use_big_memory in CMakeLists.txt);
 * cJSON gets the same through cn_mem_init. free() takes either kind. What has to be internal asks for it by name
 * (heap_caps_malloc). tools/memory-rig checks it on the emulated chip. */
#pragma once
#ifndef __ASSEMBLER__
#include <stdlib.h>
#include <string.h>

void *cn_malloc(size_t n);
void *cn_calloc(size_t n, size_t size);
void *cn_realloc(void *p, size_t n);
char *cn_strdup(const char *s);
void cn_mem_init(void); /* before anything is parsed */

#ifndef CN_MEM_PLAIN
#undef strdup
#define malloc(n) cn_malloc(n)
#define calloc(n, size) cn_calloc(n, size)
#define realloc(p, n) cn_realloc(p, n)
#define strdup(s) cn_strdup(s)
#endif
#endif
