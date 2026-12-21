/* POSIX implementation of cn_platform for the simulator and tests.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "canary/core.h"
#include "simcar.h"

#include <pthread.h>
#include <time.h>

typedef int (*host_http_hook)(void *ctx, const cn_http_req *req, cn_http_resp *resp);

typedef struct host_platform {
    cn_platform pf;
    simcar *car;
    bool stepped;        /* virtual clock: time only passes when the core waits */
    bool hold_clock;     /* ignore attempts to set the time: used while replaying history, where a real server's clock would be wrong */
    double speed;        /* real-time factor when not stepped */
    int64_t vt_ms;
    struct timespec t0;
    int64_t wall_base;   /* unix seconds at start; 0 = clock not set */
    int64_t rel_base;    /* the board clock's reading at start (cn_platform.rel_s); 0 = the board has none */
    char state_dir[200];
    char sd_dir[220];
    bool has_storage;
    uint64_t sd_total, sd_free;
    pthread_mutex_t mu;
    host_http_hook http_hook;
    void *http_ctx;
    uint32_t rng;
    bool no_vbat;
    unsigned tx_frames;
    /* the simulator's own API routes (host_api.c) and their made-up firmware update */
    cn_engine *engine;
    int upd_state;
    int64_t upd_t0, upd_checked;
    long upd_done, upd_total;
    char upd_latest[24], upd_error[120];
} host_platform;

/* cn_platform.api for the simulator: system details, a Wi-Fi scan, and a pretend firmware update. */
bool host_api(void *ctx, const cn_api_req *req, cn_api_resp *resp);

host_platform *host_platform_create(simcar *car, const char *state_dir, bool stepped);
void host_platform_free(host_platform *h);
/* Profiles from a directory of <id>.json files. ctx = directory path. */
char *host_profile_loader(void *ctx, const char *id);
/* Plain HTTP/1.1 client over a socket (no TLS). */
int host_http_request(void *ctx, const cn_http_req *req, cn_http_resp *resp);
