/* The phone link over TCP, for tests. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "canary/core.h"

typedef struct {
    int port;        /* 0 = off */
    int mtu;         /* 247 as on a phone */
    double kbps;     /* kB per second the "radio" carries, 0 = as fast as it goes */
    int latency_ms;  /* before each piece from the phone is seen */
    double drop_s;   /* connections are cut after about this long, 0 = never */
    int stall_ms;    /* now and then a piece is held up for as long as this */
} link_opts;

int link_serve(cn_engine *e, const link_opts *opt);
/* A signed-in phone that makes the device's uploads for it (protocol 1), or NULL. */
cn_link *link_relay(void);
