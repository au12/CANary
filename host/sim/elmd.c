/* canary-elm: the simulated car behind a simulated OBD dongle, on a TCP port, the way Wi-Fi dongles are reached.
 * For trying the phone apps' dongle code without a car: on a phone, by hand (telnet, nc), and in the tests.
 *   canary-elm --port 35000 --scenario bmw --latency 60 --minutes 12 [--bus 1..5] [--clone 1] [--parked 1] [--speed 4] [--vin VIN]
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "simelm.h"

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    int port = 35000, minutes = 12, parked = 0, clone = 0;
    double speed = 1;
    const char *scenario = "worn", *vin = NULL;
    simelm_cfg ec = {0};
    simcar_cfg cfg = {0};
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (!strcmp(k, "--port")) port = atoi(v);
        else if (!strcmp(k, "--scenario")) scenario = v;
        else if (!strcmp(k, "--latency")) ec.latency_ms = atoi(v);
        else if (!strcmp(k, "--minutes")) minutes = atoi(v);
        else if (!strcmp(k, "--bus")) ec.legacy = atoi(v);
        else if (!strcmp(k, "--clone")) clone = atoi(v);
        else if (!strcmp(k, "--parked")) parked = atoi(v);
        else if (!strcmp(k, "--speed")) speed = atof(v);
        else if (!strcmp(k, "--vin")) vin = v;
    }
    if (clone) {
        ec.id = "ELM327 v2.1";
        ec.no_cea = ec.no_fc = ec.no_count = true;
    }
    if (!strcmp(scenario, "bmw")) {
        cfg.bmw = true;
        cfg.vin = "WBA4B3C50GG123456";
        cfg.odometer_km = 139500;
    } else if (!strcmp(scenario, "generic")) {
        cfg.ext_ids = cfg.no_uds = true;
        cfg.vin = "1HGCM82633A004352";
    } else {
        cfg.boost_leak = 0.21;
        cfg.pending_dtcs = "P0299";
    }
    if (ec.legacy) {
        cfg.no_uds = true;
        cfg.vin = "1D4GP00R55B112345";
    }
    if (vin) cfg.vin = vin;
    simcar *car = simcar_create(&cfg);
    static const simcar_seg on[] = {{1, -1, 0, false}, {7 * 86400, 0, 0, true}};
    if (parked)
        simcar_script(car, on, 2, false);
    else
        simcar_script_commute(car, minutes, true);
    host_platform *h = host_platform_create(car, "/tmp", false);
    h->speed = speed;
    int ls = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 1) != 0) {
        perror("canary-elm");
        return 1;
    }
    printf("Simulated dongle on port %d (%s)\n", port, scenario);
    fflush(stdout);
    for (;;) {
        int s = accept(ls, NULL, NULL);
        if (s < 0) continue;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        simelm *elm = simelm_create(h, &ec);
        cn_serial io = simelm_serial(elm);
        for (;;) {
            struct pollfd p = {.fd = s, .events = POLLIN};
            char buf[256];
            if (poll(&p, 1, 2) > 0) {
                ssize_t n = recv(s, buf, sizeof(buf), 0);
                if (n <= 0) break;
                io.write(io.ctx, buf, (int)n);
            }
            int n = io.read(io.ctx, buf, sizeof(buf), 2);
            if (n > 0 && send(s, buf, (size_t)n, 0) != n) break;
        }
        close(s);
        simelm_free(elm);
    }
}
