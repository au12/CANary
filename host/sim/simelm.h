/* A simulated OBD dongle with an ELM327 command set, in front of the simulated car. It knows what real ones get
 * wrong: clones that refuse commands, answers in crumbs, an echo that stays on. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "host_platform.h"

typedef struct {
    const char *id;      /* AT I; default "ELM327 v1.5" */
    int latency_ms;      /* what the connection adds to every command (Bluetooth LE at its slowest: about 150) */
    int think_ms;        /* what the dongle itself takes for one; default 5 */
    int chunk;           /* bytes per notification; default 20 */
    bool no_count;       /* does not know the number of frames behind a request */
    bool no_cea;         /* no extended addressing (ELM327 before 1.4) */
    bool no_fc;          /* no flow control commands */
    bool no_volt;        /* AT RV is refused */
    bool keep_spaces;    /* AT S0 is refused */
    bool nuls;           /* zeros between the characters */
    bool stn;            /* an OBDLink: answers ST I */
    int fixed_wait_ms;   /* waits this long after the last frame whatever AT ST says (0 = follow it) */
    int legacy;          /* the car is on one of the older buses: CN_ELM_J1850_PWM..CN_ELM_KWP_FAST */
    bool drop_every;     /* loses the connection now and then */
} simelm_cfg;

typedef struct simelm simelm;
simelm *simelm_create(host_platform *h, const simelm_cfg *cfg);
void simelm_free(simelm *s);
cn_serial simelm_serial(simelm *s);
void simelm_unplug(simelm *s, bool gone);     /* the connection drops, or comes back */
unsigned simelm_commands(const simelm *s);
/* Every service that went out to the car, as a bitmap of its first byte: must never hold a writing one. */
bool simelm_sent(const simelm *s, uint8_t sid);
const char *simelm_last_unknown(const simelm *s);
