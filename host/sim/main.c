/* Desktop simulator: the real CANary core, the real web UI and a modelled car.
 *
 *   canary-sim [--port 8088] [--speed 1] [--scenario healthy|worn|generic|bmw]
 *              [--state DIR] [--profiles DIR] [--web DIR] [--minutes 12] [--koeo 1]
 *   --koeo 1 leaves the ignition on with the engine off (for trying "Test this car for a profile").
 *              [--wifi home|always|never] [--fast-forward SECONDS]
 *              [--days N [--parked 1]] [--tz MINUTES] [--wear PERCENT_PER_DAY]
 *              [--glovebox URL --vehicle N [--key KEY]]
 *              [--device ID] [--vin VIN|none] [--odometer KM] [--unplugged 1]
 *              [--link PORT [--link-mtu 247] [--link-kbps N] [--link-latency MS] [--link-drop SECONDS] [--link-stall MS]]
 *   --link serves the phone link on a TCP port, as slow and as unreliable as asked (link_server.c).
 *
 * --fast-forward runs that much history flat out before serving, ending at the present moment.
 * --device ID is another CANary than the usual one, with drives of its own.
 * --vin, --odometer and --unplugged 1 move the device: started again with the same --state, it was unplugged
 * and is in another car now, or in the same one.
 * --days N does the same for N days of ordinary use (weekday commutes, errands, a motorway trip
 * at the weekend), with the car's faults growing by --wear percent a day. The car keeps to the clock, so at
 * ten past five on a weekday it is on its way home; with --parked 1 it is the middle of its night instead,
 * whatever the time, and it stays parked for hours.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_platform.h"
#include "simelm.h"
#include "link_server.h"

#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int http_serve(cn_engine *e, const char *web_dir, int port);

static host_platform *g_h;
static cn_engine *g_e;
static const char *g_wifi = "home";

static bool was_unplugged(void *ctx)
{
    (void)ctx;
    return true;
}

static void *vehicle_thread(void *arg)
{
    (void)arg;
    for (;;) cn_vehicle_step(g_e);
    return NULL;
}

static void *sync_thread(void *arg)
{
    (void)arg;
    for (;;) {
        cn_net_status st;
        memset(&st, 0, sizeof(st));
        pthread_mutex_lock(&g_h->mu);
        bool parked = !simcar_ignition(g_h->car);
        pthread_mutex_unlock(&g_h->mu);
        st.connected = !strcmp(g_wifi, "always") || (!strcmp(g_wifi, "home") && parked);
        cn_strlcpy(st.ssid, "HomeNet", sizeof(st.ssid));
        cn_strlcpy(st.ip, "10.0.10.50", sizeof(st.ip));
        st.rssi = -52;
        if (!st.connected && link_relay()) { /* as on the device: no Wi-Fi, but a phone that carries uploads */
            st.connected = st.via_phone = true;
            cn_strlcpy(st.ssid, "phone", sizeof(st.ssid));
            st.ip[0] = 0;
        }
        cn_net_update(g_e, &st);
        cn_sync_step(g_e);
        if (g_e->format_requested) {
            g_e->format_requested = false;
            char cmd[300];
            snprintf(cmd, sizeof(cmd), "rm -rf '%s/logs'", g_h->sd_dir);
            if (system(cmd) == 0) cn_trips_scan(g_e);
            cn_log(g_e, 'i', "SD card formatted");
        }
        if (g_e->reboot_requested) {
            g_e->reboot_requested = false;
            cn_log(g_e, 'i', "Restart requested (ignored in the simulator)");
        }
        usleep(300000);
    }
    return NULL;
}

/* As plat.c on the device: through the phone when there is no Wi-Fi. */
static int sim_http(void *ctx, const cn_http_req *req, cn_http_resp *resp)
{
    cn_link *l = g_e && g_e->net.via_phone ? link_relay() : NULL;
    if (l) return cn_link_http(l, req, resp);
    if (g_e && !g_e->net.connected) {
        memset(resp, 0, sizeof(*resp));
        return -1;
    }
    return host_http_request(ctx, req, resp);
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN); /* a server that hangs up mid-upload must not end the simulator */
    const char *state = "/tmp/canary-sim", *profiles = "profiles", *web = "firmware/web", *scenario = "worn";
    int port = 8088, minutes = 12, tz_min = 0, vehicle = 0, koeo = 0, parked = 0;
    const char *glovebox = NULL, *key = NULL, *vin = NULL, *device = "canary-51m0a7";
    double speed = 1, ff = 0, days = 0, wear = 0, odometer = 0;
    bool unplugged = false;
    uint32_t seed = 0;
    link_opts lo = {.mtu = 247};
    int dongle = -1; /* read the car through a simulated ELM327 dongle this many ms away, like the phone apps do */
    static simelm_cfg ec;
    static cn_elm elm;
    for (int i = 1; i + 1 < argc; i += 2) {
        const char *k = argv[i], *v = argv[i + 1];
        if (!strcmp(k, "--port")) port = atoi(v);
        else if (!strcmp(k, "--speed")) speed = atof(v);
        else if (!strcmp(k, "--state")) state = v;
        else if (!strcmp(k, "--profiles")) profiles = v;
        else if (!strcmp(k, "--web")) web = v;
        else if (!strcmp(k, "--scenario")) scenario = v;
        else if (!strcmp(k, "--minutes")) minutes = atoi(v);
        else if (!strcmp(k, "--wifi")) g_wifi = v;
        else if (!strcmp(k, "--fast-forward")) ff = atof(v);
        else if (!strcmp(k, "--days")) days = atof(v);
        else if (!strcmp(k, "--tz")) tz_min = atoi(v);
        else if (!strcmp(k, "--wear")) wear = atof(v);
        else if (!strcmp(k, "--glovebox")) glovebox = v;
        else if (!strcmp(k, "--vehicle")) vehicle = atoi(v);
        else if (!strcmp(k, "--key")) key = v;
        else if (!strcmp(k, "--device")) {
            device = v;
            for (const char *c = v; *c; c++) seed = seed * 31 + (unsigned char)*c;
        }
        else if (!strcmp(k, "--vin")) vin = v;
        else if (!strcmp(k, "--odometer")) odometer = atof(v);
        else if (!strcmp(k, "--unplugged")) unplugged = atoi(v) != 0;
        else if (!strcmp(k, "--koeo")) koeo = atoi(v);
        else if (!strcmp(k, "--parked")) parked = atoi(v);
        else if (!strcmp(k, "--dongle")) dongle = atoi(v);
        else if (!strcmp(k, "--bus")) ec.legacy = atoi(v);
        else if (!strcmp(k, "--link")) lo.port = atoi(v);
        else if (!strcmp(k, "--link-mtu")) lo.mtu = atoi(v);
        else if (!strcmp(k, "--link-kbps")) lo.kbps = atof(v);
        else if (!strcmp(k, "--link-latency")) lo.latency_ms = atoi(v);
        else if (!strcmp(k, "--link-drop")) lo.drop_s = atof(v);
        else if (!strcmp(k, "--link-stall")) lo.stall_ms = atoi(v);
    }
    if (days > 0) ff = days * 86400;
    simcar_cfg cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (!strcmp(scenario, "worn")) {
        cfg.boost_leak = 0.21;
        cfg.chain_stretch = 4.3;
        cfg.idle_lean = 11;
        cfg.knock_cyl3 = 4.2;
        cfg.pending_dtcs = "P0299";
        cfg.cat_wear = 0.35;
        cfg.weak_battery = 0.9;
        cfg.abs_dtcs = "C10B8";
        cfg.oil_margin_mm = 3;          /* oil close to the engine's minimum */
        cfg.battery_soc = 57;           /* starts drives low on charge */
        cfg.pump_effort = 32;           /* a tiring fuel pump */
        cfg.misfire_rate = 0.4;         /* the odd misfire on cylinder 2 */
        cfg.oil_reset_km = 165766 + 60; /* the oil service reset on the dash a few drives in */
    } else if (!strcmp(scenario, "bmw")) {
        cfg.bmw = true;
        cfg.vin = "WBA4B3C50GG123456";
        cfg.odometer_km = 139500;
        cfg.knock_cyl3 = 3.5;
    } else if (!strcmp(scenario, "generic")) {
        cfg.ext_ids = true;
        cfg.no_uds = true;
        cfg.vin = "1HGCM82633A004352";
    }
    if (vin && !strcmp(vin, "none")) cfg.no_vin = true;
    else if (vin) cfg.vin = vin;
    if (odometer > 0) cfg.odometer_km = odometer;
    cfg.wear_per_day = wear / 100.0;
    cn_mkdirs(state);
    simcar *car = simcar_create(&cfg);
    int64_t start_wall = (int64_t)time(NULL) - (int64_t)ff;
    if (koeo) {
        static const simcar_seg parked_on[] = {{5, -1, 0, false}, {7 * 86400, 0, 0, true}};
        simcar_script(car, parked_on, 2, false);
    } else if (days > 0) {
        double local = (double)(start_wall + tz_min * 60);
        if (parked) local += 2 * 3600 - fmod(local + ff, 86400); /* two at night when the history is done */
        simcar_script_daily(car, local);
    } else
        simcar_script_commute(car, minutes, true);
    g_h = host_platform_create(car, state, ff > 0);
    if (ff > 0) {
        g_h->wall_base = start_wall; /* history ends now */
        g_h->hold_clock = true;      /* a real server would otherwise pull the replayed past into the present */
    }
    if (dongle >= 0) {
        ec.latency_ms = dongle;
        cn_serial io = simelm_serial(simelm_create(g_h, &ec));
        cn_elm_init(&elm, &io);
        g_h->pf.elm = &elm;
    }
    g_h->rng += seed;
    if (unplugged) g_h->pf.lost_power = was_unplugged;
    g_e = cn_engine_create(&g_h->pf, host_profile_loader, (void *)profiles, device, "simulator");
    if (!g_e) return 1;
    g_h->engine = g_e;
    if (tz_min) g_e->cfg.tz_offset_min = tz_min;
    if (glovebox) {
        cn_strlcpy(g_e->cfg.gb_url, glovebox, sizeof(g_e->cfg.gb_url));
        cn_strlcpy(g_e->cfg.gb_api_key, key ? key : "", sizeof(g_e->cfg.gb_api_key));
        g_e->cfg.gb_vehicle_id = vehicle;
    }
    if (ff > 0) {
        /* run a stretch of virtual time flat out (to pre-fill trips), then carry on in real time */
        int64_t last = -1000;
        while (g_h->vt_ms < (int64_t)(ff * 1000)) {
            cn_vehicle_step(g_e);
            if (g_h->vt_ms - last >= 1000) {
                last = g_h->vt_ms;
                cn_net_status st;
                memset(&st, 0, sizeof(st));
                st.connected = !strcmp(g_wifi, "always") || (!strcmp(g_wifi, "home") && !simcar_ignition(car));
                cn_strlcpy(st.ssid, "HomeNet", sizeof(st.ssid));
                cn_strlcpy(st.ip, "10.0.10.50", sizeof(st.ip));
                st.rssi = -52;
                cn_net_update(g_e, &st);
                cn_sync_step(g_e);
            }
        }
        /* switch to the wall clock, keeping virtual time continuous */
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        double back = g_h->vt_ms / speed;
        g_h->t0.tv_sec = now.tv_sec - (time_t)(back / 1000);
        g_h->t0.tv_nsec = now.tv_nsec;
        g_h->hold_clock = false;
        g_h->wall_base = (int64_t)time(NULL) - g_h->vt_ms / 1000;
        g_h->stepped = false;
    }
    g_h->speed = speed;
    g_h->http_hook = sim_http;
    g_h->http_ctx = g_h;
    if (lo.port && link_serve(g_e, &lo) != 0) {
        fprintf(stderr, "could not serve the phone link on port %d\n", lo.port);
        return 1;
    }
    pthread_t a, b;
    pthread_create(&a, NULL, vehicle_thread, NULL);
    pthread_create(&b, NULL, sync_thread, NULL);
    return http_serve(g_e, web, port);
}
