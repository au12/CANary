/* Modelled car: a 2.0 turbo petrol engine with an 8-speed automatic, answering
 * OBD-II and (optionally) Volkswagen-style UDS requests over ISO-TP.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "simcar.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define QCAP 96
#define DT 0.1
#define BARO 98.0

typedef struct {
    bool active;
    uint32_t resp_id, fc_id;
    bool ea; /* extended addressing: each frame led by the tester's address */
    bool ext;
    uint8_t data[512];
    int len, sent;
    uint8_t seq;
} pending_t;

struct simcar {
    simcar_cfg cfg;
    simcar_seg *segs;
    int nsegs;
    bool loop;
    double script_len;
    double phase; /* script time at t = 0 */
    int seg_i;        /* segment the script is in, and when it began (script time) */
    double seg_t0;
    int vin_asked;
    bool natural;     /* everyday driving: speed wanders, the weather changes, the tank gets refilled */
    double t;
    uint32_t rng;
    /* state */
    bool ign, running;
    double speed, rpm, pedal, load, boost_target, boost_actual, coolant, oil, iat, vbat, off_for;
    double rail_target, rail_actual, lp_fuel, stft, ltft, advance, knock[4], misfire[4], misfire_acc;
    double misfire_life[4]; /* the engine's lifetime misfire counters, by cylinder */
    double soc, oil_wear, pump_duty, fuel_in_oil; /* battery monitor, cluster oil counter, fuel pump drive, fuel washed into the oil */
    bool oil_reset_done;
    double cam_in_t, cam_in_a, cam_ex_t, cam_ex_a, odo, fuel_level, run_time, wastegate, fuel_rate;
    double preign[4], preign_acc;
    int gear;
    /* bus */
    cn_can_frame q[QCAP];
    int qh, qn;
    pending_t pend[4];
    unsigned frames_seen;
    unsigned clears; /* service 04 requests that cleared codes */
};

static double frand(simcar *c)
{
    c->rng = c->rng * 1664525u + 1013904223u;
    return ((c->rng >> 8) & 0xFFFF) / 65535.0;
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Faults that get worse as the simulated days go by, so trends have something to show. */
static double worn(simcar *c, double fault) { return fault * (1 + c->cfg.wear_per_day * c->t / 86400.0); }

simcar *simcar_create(const simcar_cfg *cfg)
{
    simcar *c = calloc(1, sizeof(*c));
    if (cfg) c->cfg = *cfg;
    if (!c->cfg.vin) c->cfg.vin = "3VV2B7AX5JM012345";
    if (c->cfg.ambient_c == 0) c->cfg.ambient_c = 12;
    if (c->cfg.odometer_km == 0) c->cfg.odometer_km = 165766;
    if (c->cfg.oil_margin_mm == 0) c->cfg.oil_margin_mm = 20;
    c->soc = c->cfg.battery_soc > 0 ? c->cfg.battery_soc : 78;
    c->oil_wear = c->cfg.oil_wear_km > 0 ? c->cfg.oil_wear_km : 120;
    c->rng = 12345;
    c->odo = c->cfg.odometer_km;
    c->coolant = c->oil = c->iat = c->cfg.ambient_c;
    c->vbat = 12.5;
    c->off_for = 3600;
    c->fuel_level = 63;
    c->boost_actual = BARO;
    c->boost_target = BARO;
    c->lp_fuel = 520;
    c->gear = 1;
    simcar_script_commute(c, 12, true);
    return c;
}

void simcar_free(simcar *c)
{
    if (!c) return;
    free(c->segs);
    free(c);
}

void simcar_script(simcar *c, const simcar_seg *segs, int n, bool loop)
{
    free(c->segs);
    c->segs = malloc(sizeof(simcar_seg) * (size_t)n);
    memcpy(c->segs, segs, sizeof(simcar_seg) * (size_t)n);
    c->nsegs = n;
    c->loop = loop;
    c->script_len = 0;
    c->seg_i = 0;
    c->seg_t0 = 0;
    c->natural = false;
    for (int i = 0; i < n; i++) c->script_len += segs[i].seconds;
}

enum { DRIVE_COMMUTE, DRIVE_TOWN, DRIVE_MOTORWAY };

/* One drive, key-on to key-off; returns the number of segments written. `v` (-1..1) moves speeds
 * and waits a little, so that no two days look alike. */
static int drive_segments(simcar_seg *out, int minutes, int kind, double v)
{
    int n = 0;
#define SEG(sec, kmh, ped) out[n++] = (simcar_seg){(sec), (kmh), (ped), false}
    out[n++] = (simcar_seg){4, 0, 0, true}; /* key on */
    if (kind == DRIVE_TOWN) {
        double body = fmax(60, minutes * 60.0 - 150);
        SEG(22 + 6 * v, 0, 0);          /* idle */
        SEG(40, 42 + 4 * v, 0);
        SEG(16, 0, 0);                  /* lights */
        SEG(body * 0.4, 55 + 5 * v, 0);
        SEG(12 + 6 * v, 0, 0);          /* junction */
        SEG(8, 78, 72);                 /* brisk pull onto the main road */
        SEG(body * 0.6, 62 - 4 * v, 0);
        SEG(20, 30, 0);                 /* car park */
        SEG(28, 0, 0);                  /* arrive, idle */
    } else if (kind == DRIVE_MOTORWAY) {
        double cruise = fmax(120, minutes * 60.0 - 372);
        SEG(28, 0, 0);
        SEG(45, 48, 0);
        SEG(20, 0, 0);                  /* lights */
        SEG(60, 64, 0);
        SEG(9, 122, 100);               /* on-ramp, full throttle */
        SEG(cruise * 0.30, 116 + 5 * v, 0);
        SEG(7, 132 + 6 * v, 100);       /* overtake */
        SEG(cruise * 0.25, 120 + 4 * v, 0);
        SEG(40, 88, 0);                 /* traffic */
        SEG(8, 124, 92);
        SEG(cruise * 0.30, 118 - 3 * v, 0);
        SEG(9, 134 + 4 * v, 80);        /* pass a truck */
        SEG(cruise * 0.15, 112, 0);
        SEG(30, 60, 0);                 /* exit */
        SEG(22, 0, 0);                  /* lights */
        SEG(50, 48, 0);
        SEG(40, 0, 0);                  /* arrive, idle */
    } else {
        double cruise = fmax(60, minutes * 60.0 - 432);
        SEG(30 + 8 * v, 0, 0);          /* idle */
        SEG(45, 48 + 3 * v, 0);         /* pull away */
        SEG(18 - 6 * v, 0, 0);          /* lights */
        SEG(70, 62 - 4 * v, 0);
        SEG(14, 0, 0);
        SEG(9, 120, 100);               /* on-ramp, full throttle */
        SEG(cruise * 0.45, 108 + 5 * v, 0);
        SEG(16 + 10 * v, 0, 0);         /* roadworks, stopped */
        SEG(26, 0, 0);
        SEG(9, 118, 90);
        SEG(7, 126 + 8 * v, 100);       /* overtake */
        SEG(cruise * 0.55, 110 - 4 * v, 0);
        SEG(9, 128 + 4 * v, 78);        /* pass a truck */
        SEG(25, 100, 0);
        SEG(30, 55, 0);
        SEG(10, 95, 85);                /* brisk pull */
        SEG(60, 45, 0);
        SEG(50 - 10 * v, 0, 0);         /* arrive, idle */
    }
#undef SEG
    return n;
}

static double segments_len(const simcar_seg *s, int n)
{
    double t = 0;
    for (int i = 0; i < n; i++) t += s[i].seconds;
    return t;
}

/* A fortnight of ordinary use, looping: the weekday commute (never quite at the same minute), a
 * lunchtime errand midweek, a longer Friday, a motorway trip on Saturday and a short run to the shops on Sunday. */
void simcar_script_daily(simcar *c, double local_unix_s)
{
    enum { DAYS = 14 };
    typedef struct { int hour, minute, minutes, kind; } outing;
    simcar_seg *s = malloc(sizeof(simcar_seg) * (DAYS * 4 * 20 + 2));
    int n = 0;
    double used = 0;
    for (int d = 0; d < DAYS; d++) {
        int wd = d % 7; /* 0 = Monday */
        outing plan[4];
        int np = 0;
        if (wd <= 4) {
            plan[np++] = (outing){7, 38, 12, DRIVE_COMMUTE};
            if (wd == 2) {
                plan[np++] = (outing){12, 24, 7, DRIVE_TOWN};
                plan[np++] = (outing){12, 58, 8, DRIVE_TOWN};
            }
            plan[np++] = (outing){17, 12, wd == 4 ? 23 : 15, DRIVE_COMMUTE};
        } else if (wd == 5) {
            plan[np++] = (outing){10, 15, 41, DRIVE_MOTORWAY};
            plan[np++] = (outing){15, 48, 38, DRIVE_MOTORWAY};
        } else {
            plan[np++] = (outing){11, 5, 8, DRIVE_TOWN};
            plan[np++] = (outing){11, 52, 9, DRIVE_TOWN};
        }
        for (int i = 0; i < np; i++) {
            double k = d * 4 + i;
            double v = sin(k * 2.399 + 0.7);
            double start = d * 86400.0 + plan[i].hour * 3600 + plan[i].minute * 60 + lround(8 * sin(k * 1.37 + 2)) * 60;
            int minutes = plan[i].minutes + (plan[i].kind == DRIVE_TOWN ? 0 : (int)lround(2 * sin(k * 1.93)));
            s[n++] = (simcar_seg){start - used, -1, 0, false};
            int m = drive_segments(s + n, minutes, plan[i].kind, v);
            used = start + segments_len(s + n, m);
            n += m;
        }
    }
    s[n++] = (simcar_seg){DAYS * 86400.0 - used, -1, 0, false};
    simcar_script(c, s, n, true);
    free(s);
    c->natural = true;
    /* 1 January 1970 was a Thursday: three days on, the count of days is a multiple of seven on Mondays */
    c->phase = fmod(local_unix_s + 3 * 86400.0, DAYS * 86400.0);
    if (c->phase < 0) c->phase += DAYS * 86400.0;
}

void simcar_script_commute(simcar *c, int minutes, bool loop)
{
    double cruise = minutes * 60.0 - 430;
    if (cruise < 60) cruise = 60;
    c->phase = 0;
    simcar_seg s[] = {
        {15, -1, 0, false},            /* parked */
        {4, 0, 0, true},               /* key on */
        {35, 0, 0, false},             /* idle */
        {45, 48, 0, false},            /* pull away */
        {18, 0, 0, false},             /* lights */
        {70, 62, 0, false},
        {14, 0, 0, false},
        {9, 120, 100, false},          /* on-ramp, full throttle */
        {cruise * 0.45, 108, 0, false},
        {16, 0, 0, false},             /* roadworks, stopped */
        {26, 0, 0, false},
        {9, 118, 90, false},
        {7, 135, 100, false},          /* overtake */
        {cruise * 0.55, 110, 0, false},
        {9, 132, 78, false},           /* pass a truck */
        {25, 100, 0, false},
        {30, 55, 0, false},
        {10, 95, 85, false},           /* brisk pull */
        {60, 45, 0, false},
        {50, 0, 0, false},             /* arrive, idle */
        {420, -1, 0, false},           /* parked */
    };
    simcar_script(c, s, (int)(sizeof(s) / sizeof(s[0])), loop);
}

static const simcar_seg *segment_at(simcar *c, double t)
{
    static const simcar_seg off = {1e9, -1, 0, false};
    if (!c->nsegs) return &off;
    t += c->phase;
    if (c->loop)
        t = fmod(t, c->script_len);
    else if (t >= c->script_len)
        return &off;
    /* time only moves forward, so carry on from the segment found last time */
    if (t < c->seg_t0) {
        c->seg_i = 0;
        c->seg_t0 = 0;
    }
    while (c->seg_i < c->nsegs - 1 && t >= c->seg_t0 + c->segs[c->seg_i].seconds) {
        c->seg_t0 += c->segs[c->seg_i].seconds;
        c->seg_i++;
    }
    return &c->segs[c->seg_i];
}

/* Outside temperature: constant in a scripted test, a daily swing and changing weather in everyday use. */
static double ambient(simcar *c)
{
    if (!c->natural) return c->cfg.ambient_c;
    double local = c->t + c->phase;
    return c->cfg.ambient_c + 4.5 * sin((fmod(local, 86400.0) / 3600.0 - 9) / 24.0 * 2 * 3.14159265358979) + 2.5 * sin(floor(local / 86400.0) * 1.3);
}

static void step(simcar *c)
{
    const simcar_seg *sg = segment_at(c, c->t);
    bool was_running = c->running;
    c->ign = sg->speed >= 0;
    c->running = c->ign && !sg->engine_off_ign_on;
    double amb = ambient(c);
    if (c->running && !was_running) {
        c->run_time = 0;
        memset(c->misfire, 0, sizeof(c->misfire));
        c->vbat -= 2.4 + c->cfg.weak_battery; /* the starter's pull; the alternator brings it back */
    }
    if (!c->running) {
        c->speed = fmax(0, c->speed - 8 * DT);
        c->rpm = 0;
        c->pedal = 0;
        c->load = 0;
        c->boost_actual += (BARO - c->boost_actual) * DT / 0.5;
        c->boost_target = BARO;
        c->coolant += (amb - c->coolant) * DT / 3000;
        c->oil += (amb - c->oil) * DT / 3600;
        c->iat += (amb - c->iat) * DT / 600;
        c->off_for += DT;
        double rest = 12.45 + 0.45 * exp(-c->off_for / 90.0);
        c->vbat += ((c->ign ? rest - 0.25 : rest) - c->vbat) * DT / 2.0;
        c->fuel_rate = 0;
        if (c->natural && !c->ign && c->fuel_level < 12) c->fuel_level = 96; /* someone filled up */
        return;
    }
    c->off_for = 0;
    c->run_time += DT;
    /* longitudinal */
    double target = sg->speed, acc;
    if (c->natural && sg->pedal <= 0 && target > 25) target += 2.0 * sin(c->t / 17.0) + 1.2 * sin(c->t / 5.3 + 1.0); /* nobody holds a speed exactly */
    if (sg->pedal > 0) {
        c->pedal = c->speed < target ? sg->pedal : 20;
        acc = c->speed < target ? 3.0 * sg->pedal / 100.0 : 0;
    } else {
        acc = clampd((target - c->speed) * 0.25, -2.6, 1.9);
        c->pedal = acc > 0.05 ? clampd(10 + acc * 24 + c->speed * 0.13, 0, 70) : (c->speed > 5 && acc > -0.3 ? 6 + c->speed * 0.12 : 0);
    }
    c->speed = fmax(0, c->speed + acc * 3.6 * DT);
    /* drivetrain */
    static const double kmh_per_1000[8] = {8, 13, 20, 28, 37, 47, 58, 70};
    double idle = 750 + fmax(0, 55 - c->coolant) * 7;
    if (c->speed < 4) {
        c->gear = 1;
        c->rpm += (idle + c->pedal * 20 - c->rpm) * DT / 0.3;
    } else {
        double shift = 1900 + c->pedal * 36;
        int g = 0;
        while (g < 7 && c->speed / kmh_per_1000[g] * 1000 > shift) g++;
        while (g > 0 && c->speed / kmh_per_1000[g] * 1000 < 1150) g--;
        c->gear = g + 1;
        double rpm = fmax(idle, c->speed / kmh_per_1000[g] * 1000);
        c->rpm += (rpm - c->rpm) * DT / 0.25;
    }
    c->load = c->speed < 4 && c->pedal < 2 ? 24 + frand(c) * 2 : clampd(20 + c->pedal * 0.82, 15, 100);
    /* boost */
    double gauge = 0, target_abs;
    if (c->pedal > 35 && c->rpm > 1500) {
        gauge = fmin(132, (c->pedal - 35) / 65.0 * 136) * fmin(1, (c->rpm - 1300) / 1400.0);
        target_abs = BARO + gauge;
    } else {
        target_abs = c->speed < 4 && c->pedal < 2 ? 34 : 36 + c->pedal * 1.7;
    }
    double reach = target_abs <= BARO ? target_abs : BARO + (target_abs - BARO) * (1 - clampd(worn(c, c->cfg.boost_leak), 0, 0.6));
    c->boost_target = target_abs;
    c->boost_actual += (reach - c->boost_actual) * DT / 0.45;
    c->wastegate = clampd(gauge / 136 * 82 + worn(c, c->cfg.boost_leak) * 140 * (gauge > 5), 0, 100);
    /* ignition */
    bool loaded = c->pedal > 45 && c->rpm > 1800;
    for (int i = 0; i < 4; i++) {
        double k = loaded ? frand(c) * 1.6 : frand(c) * 0.3;
        if (i == 2 && loaded) k += c->cfg.knock_cyl3 * (0.75 + frand(c) * 0.5);
        c->knock[i] += (-k - c->knock[i]) * 0.5;
    }
    double worst = 0;
    for (int i = 0; i < 4; i++) worst = fmin(worst, c->knock[i]);
    c->advance = 30 - c->load * 0.24 + worst;
    if (c->cfg.preign_per_hour > 0 && c->pedal > 50 && c->rpm < 3500) { /* heavy throttle, low engine speed: where pre-ignition happens */
        c->preign_acc += c->cfg.preign_per_hour / 3600.0 * DT * 20;
        if (c->preign_acc >= 1) {
            c->preign[3] += 1;
            c->preign_acc -= 1;
        }
    }
    if (c->cfg.misfire_rate > 0) {
        c->misfire_acc += c->cfg.misfire_rate / 60.0 * DT;
        if (c->misfire_acc >= 1) {
            c->misfire[1] += 1;
            c->misfire_life[1] += 1;
            c->misfire_acc -= 1;
        }
    }
    /* the in-tank pump runs harder with load; the battery charges while the engine runs */
    c->pump_duty = 42 + c->load * 0.33 + (c->load > 50 ? c->cfg.pump_effort : 0);
    if (c->pump_duty > 99.998) c->pump_duty = 99.998;
    if (c->rpm > 400 && c->soc < 86) c->soc += DT * 0.0025;
    /* cold starts wash fuel into the oil; hot oil boils it off */
    if (c->rpm > 400) c->fuel_in_oil += c->oil < 60 ? DT * 0.0004 : -DT * 0.0015;
    if (c->fuel_in_oil < 0) c->fuel_in_oil = 0;
    /* fuelling */
    bool at_idle = c->speed < 3 && c->rpm < 1100;
    c->ltft = 1.8 + c->cfg.idle_lean * (at_idle ? 0.7 : 0.12);
    c->stft += ((frand(c) - 0.5) * 4 + c->cfg.idle_lean * (at_idle ? 0.3 : 0.03) - c->stft) * 0.3;
    c->rail_target = at_idle ? 5200 : 6500 + c->load * 150;
    c->rail_actual = c->rail_target * (0.985 + frand(c) * 0.03);
    c->lp_fuel = 505 + frand(c) * 30;
    /* fuel follows the work done: rolling and air drag for a 1750 kg SUV, plus whatever the acceleration costs */
    double mps = c->speed / 3.6;
    double wheel_kw = ((190 + 0.51 * mps * mps) * mps + (acc > 0 ? 1750 * acc * mps : 0)) / 1000.0;
    bool overrun = c->pedal < 1 && c->speed > 15; /* fuel is cut while coasting in gear */
    double cold = 1 + clampd((70 - c->coolant) / 70.0, 0, 1) * 0.55; /* a cold engine runs rich and drags */
    c->fuel_rate = overrun ? 0 : (0.75 + clampd(wheel_kw / 0.9 + 1.5, 0, 137) * 0.33) * cold;
    c->fuel_level = fmax(2, c->fuel_level - c->fuel_rate * DT / 3600.0 / 58.0 * 100.0);
    /* valve timing */
    c->cam_in_t = clampd(c->load * 0.32, 0, 30);
    c->cam_in_a += (c->cam_in_t - c->cam_in_a) * DT / 0.3;
    c->cam_ex_t = clampd(c->load * 0.18, 0, 18);
    c->cam_ex_a += (c->cam_ex_t - c->cam_ex_a) * DT / 0.3;
    /* heat */
    double warm = c->cfg.thermostat_open ? amb + 46 + c->load * 0.1 - c->speed * 0.08 : 91 + (c->load - 30) * 0.09;
    c->coolant += (warm - c->coolant) * DT / (c->cfg.thermostat_open ? 420 : 210);
    c->oil += (c->coolant + 5 + c->load * 0.1 - c->oil) * DT / 380;
    double iat = amb + 5 + fmax(0, c->boost_actual - BARO) * 0.13 + (c->speed < 20 ? 11 : 0);
    c->iat += (iat - c->iat) * DT / 35;
    /* electrical */
    double v = c->cfg.charge_voltage > 0 ? c->cfg.charge_voltage : 14.25;
    c->vbat += (v - (at_idle ? 0.12 : 0) + (frand(c) - 0.5) * 0.06 - c->vbat) * DT / 1.5;
    c->odo += c->speed * DT / 3600.0;
    c->oil_wear += c->speed * DT / 3600.0 * (c->oil > 100 ? 0.03 : 0.018);
    if (c->cfg.oil_reset_km > 0 && !c->oil_reset_done && c->odo >= c->cfg.oil_reset_km) {
        c->oil_wear = 0; /* the oil service reset on the dash */
        c->oil_reset_done = true;
    }
}

void simcar_advance(simcar *c, double t)
{
    while (c->t + DT <= t) {
        step(c);
        c->t += DT;
    }
}

double simcar_voltage(simcar *c) { return c->vbat; }
double simcar_odometer(simcar *c) { return c->odo; }
bool simcar_ignition(simcar *c) { return c->ign; }
unsigned simcar_clears(simcar *c) { return c->clears; }

unsigned simcar_frames_seen(simcar *c) { return c->frames_seen; }

/* ───────────── bus ───────────── */

static void push(simcar *c, uint32_t id, bool ext, const uint8_t *d, int n)
{
    if (c->qn >= QCAP) return;
    cn_can_frame *f = &c->q[(c->qh + c->qn) % QCAP];
    f->id = id;
    f->ext = ext;
    f->dlc = 8;
    memset(f->data, 0xAA, 8);
    memcpy(f->data, d, (size_t)n);
    c->qn++;
}

bool simcar_tx(simcar *c, cn_can_frame *f)
{
    if (!c->qn) return false;
    *f = c->q[c->qh];
    c->qh = (c->qh + 1) % QCAP;
    c->qn--;
    return true;
}

static void respond(simcar *c, uint32_t resp_id, uint32_t fc_id, bool ext, const uint8_t *data, int len)
{
    uint8_t d[8];
    if (len <= 7) {
        d[0] = (uint8_t)len;
        memcpy(d + 1, data, (size_t)len);
        push(c, resp_id, ext, d, len + 1);
        return;
    }
    pending_t *p = NULL;
    for (int i = 0; i < 4; i++)
        if (!c->pend[i].active || c->pend[i].resp_id == resp_id) {
            p = &c->pend[i];
            break;
        }
    if (!p) return;
    p->active = true;
    p->ea = false;
    p->resp_id = resp_id;
    p->fc_id = fc_id;
    p->ext = ext;
    p->len = len;
    memcpy(p->data, data, (size_t)len);
    p->sent = 6;
    p->seq = 1;
    d[0] = (uint8_t)(0x10 | (len >> 8));
    d[1] = (uint8_t)len;
    memcpy(d + 2, data, 6);
    push(c, resp_id, ext, d, 8);
}

static void flow_control(simcar *c, uint32_t id)
{
    for (int i = 0; i < 4; i++) {
        pending_t *p = &c->pend[i];
        if (!p->active || p->fc_id != id) continue;
        const int o = p->ea ? 1 : 0;
        while (p->sent < p->len) {
            uint8_t d[8];
            int n = p->len - p->sent > 7 - o ? 7 - o : p->len - p->sent;
            d[0] = CN_TESTER_ADDRESS;
            d[o] = (uint8_t)(0x20 | (p->seq++ & 0x0F));
            memcpy(d + o + 1, p->data + p->sent, (size_t)n);
            push(c, p->resp_id, p->ext, d, n + 1 + o);
            p->sent += n;
        }
        p->active = false;
    }
}

/* The same as respond(), for a BMW control unit: every frame starts with the tester's address.
 * Flow control is matched on the unit's own address, kept in fc_id. */
static void respond_ea(simcar *c, uint8_t unit, const uint8_t *data, int len)
{
    uint8_t d[8] = {CN_TESTER_ADDRESS};
    uint32_t resp_id = 0x600u + unit;
    if (len <= 6) {
        d[1] = (uint8_t)len;
        memcpy(d + 2, data, (size_t)len);
        push(c, resp_id, false, d, len + 2);
        return;
    }
    pending_t *p = NULL;
    for (int i = 0; i < 4; i++)
        if (!c->pend[i].active || c->pend[i].resp_id == resp_id) {
            p = &c->pend[i];
            break;
        }
    if (!p) return;
    p->active = true;
    p->ea = true;
    p->resp_id = resp_id;
    p->fc_id = 0xEA00u | unit;
    p->ext = false;
    p->len = len;
    memcpy(p->data, data, (size_t)len);
    p->sent = 5;
    p->seq = 1;
    d[1] = (uint8_t)(0x10 | (len >> 8));
    d[2] = (uint8_t)len;
    memcpy(d + 3, data, 5);
    push(c, resp_id, false, d, 8);
}

static int dtc_bytes(const char *list, uint8_t *out, int cap, bool uds, uint8_t status)
{
    int n = 0;
    if (!list) return 0;
    while (*list) {
        while (*list == ' ') list++;
        if (strlen(list) < 5) break;
        const char *letters = "PCBU", *l = strchr(letters, list[0]);
        if (!l) break;
        char mid[3] = {list[3], list[4], 0}, one[2] = {list[2], 0};
        unsigned d1 = (unsigned)(list[1] - '0') & 3;
        unsigned n2 = (unsigned)strtoul(one, NULL, 16);
        unsigned lo = (unsigned)strtoul(mid, NULL, 16);
        if (n + (uds ? 4 : 2) > cap) break;
        out[n++] = (uint8_t)(((unsigned)(l - letters) << 6) | (d1 << 4) | n2);
        out[n++] = (uint8_t)lo;
        if (uds) {
            out[n++] = 0x00;
            out[n++] = status;
        }
        list += 5;
    }
    return n;
}

static const uint8_t k_pids[] = {0x01, 0x04, 0x05, 0x06, 0x07, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x11, 0x1F, 0x21,
                                 0x2F, 0x30, 0x31, 0x33, 0x42, 0x44, 0x46, 0x49, 0x5C, 0x5E};

static bool pid_supported(simcar *c, uint8_t pid)
{
    for (size_t i = 0; i < sizeof(k_pids); i++)
        if (k_pids[i] == pid) return true;
    if (c->cfg.no_uds && (pid == 0x70 || pid == 0xA6)) return true;
    return false;
}

static int u16(uint8_t *o, double v)
{
    long x = lround(v);
    if (x < 0) x += 65536;
    o[0] = (uint8_t)(x >> 8);
    o[1] = (uint8_t)x;
    return 2;
}

static int obd_pid(simcar *c, uint8_t pid, uint8_t *o)
{
    if (pid % 0x20 == 0 && pid <= 0xA0) { /* support bitmap */
        uint32_t bits = 0;
        for (int i = 1; i <= 0x20; i++)
            if (pid_supported(c, (uint8_t)(pid + i))) bits |= 1u << (32 - i);
        bool more = false;
        for (int p = pid + 0x21; p <= 0xC0; p++)
            if (pid_supported(c, (uint8_t)p)) more = true;
        if (more) bits |= 1;
        o[0] = (uint8_t)(bits >> 24);
        o[1] = (uint8_t)(bits >> 16);
        o[2] = (uint8_t)(bits >> 8);
        o[3] = (uint8_t)bits;
        return 4;
    }
    if (!pid_supported(c, pid)) return -1;
    switch (pid) {
    case 0x01: {
        uint8_t tmp[32];
        int n = dtc_bytes(c->cfg.stored_dtcs, tmp, sizeof(tmp), false, 0) / 2;
        o[0] = (uint8_t)((c->cfg.mil ? 0x80 : 0) | n);
        o[1] = 0x07;
        o[2] = 0xE5;
        o[3] = 0x00;
        return 4;
    }
    case 0x04: o[0] = (uint8_t)lround(c->load * 2.55); return 1;
    case 0x05: o[0] = (uint8_t)lround(c->coolant + 40); return 1;
    case 0x06: o[0] = (uint8_t)lround((c->stft + 100) * 1.28); return 1;
    case 0x07: o[0] = (uint8_t)lround((c->ltft + 100) * 1.28); return 1;
    case 0x0B: o[0] = (uint8_t)clampd(lround(c->boost_actual), 0, 255); return 1;
    case 0x0C: return u16(o, c->rpm * 4);
    case 0x0D: o[0] = (uint8_t)lround(c->speed); return 1;
    case 0x0E: o[0] = (uint8_t)lround((c->advance + 64) * 2); return 1;
    case 0x0F: o[0] = (uint8_t)lround(c->iat + 40); return 1;
    case 0x11: o[0] = (uint8_t)lround(clampd(12 + c->pedal * 0.8, 0, 100) * 2.55); return 1;
    case 0x1F: return u16(o, c->run_time);
    case 0x21: return u16(o, c->cfg.mil ? 212 : 0);
    case 0x2F: o[0] = (uint8_t)lround(c->fuel_level * 2.55); return 1;
    case 0x30: o[0] = 141; return 1;
    case 0x31: return u16(o, 8420);
    case 0x33: o[0] = (uint8_t)BARO; return 1;
    case 0x42: return u16(o, c->vbat * 1000);
    case 0x44: return u16(o, 32768);
    case 0x46: o[0] = (uint8_t)lround(ambient(c) + 40); return 1;
    case 0x49: o[0] = (uint8_t)lround(c->pedal * 2.55); return 1;
    case 0x5C: o[0] = (uint8_t)lround(c->oil + 40); return 1;
    case 0x5E: return u16(o, c->fuel_rate * 20);
    case 0x70:
        o[0] = 0x03;
        u16(o + 1, c->boost_target * 32);
        u16(o + 3, c->boost_actual * 32);
        memset(o + 5, 0, 5);
        return 10;
    case 0xA6: {
        uint32_t v = (uint32_t)(c->odo * 10);
        o[0] = (uint8_t)(v >> 24);
        o[1] = (uint8_t)(v >> 16);
        o[2] = (uint8_t)(v >> 8);
        o[3] = (uint8_t)v;
        return 4;
    }
    }
    return -1;
}

static int knock_raw(double deg) { return (int)lround((deg + 48) / 0.375); }

/* Engine DIDs this particular car answers. Others get "request out of range". */
/* Identification as a Volkswagen engine computer gives it: text identifiers, padded with spaces. */
static int text_did(uint8_t *o, const char *t)
{
    size_t n = strlen(t);
    memcpy(o, t, n);
    return (int)n;
}

static int engine_did(simcar *c, uint16_t did, uint8_t *o)
{
    switch (did) {
    case 0xF187: return text_did(o, "04L906056KF ");
    case 0xF189: return text_did(o, "0003");
    case 0xF18C: return text_did(o, "SN8833112211");   /* this unit's serial number: a report leaves it out */
    case 0xF190: return c->cfg.no_vin || c->vin_asked++ < c->cfg.vin_after ? -1 : text_did(o, c->cfg.vin);
    case 0xF191: return text_did(o, "04L907309B ");
    case 0xF197: return text_did(o, "R4 2.0l TFSI");
    case 0xF19E: return text_did(o, "EV_ECM20TFS0114L906259AH");
    case 0x2029: return u16(o, c->boost_target / 0.008);
    case 0x202A: return u16(o, c->boost_actual / 0.008);
    case 0x16EE: return u16(o, c->wastegate / 0.0122068184);
    case 0x149E: o[0] = (uint8_t)lround((c->iat + 48) / 0.75); return 1;
    case 0x202F: return u16(o, (c->oil + 273.1) * 10);
    case 0x200A: o[0] = (uint8_t)knock_raw(c->knock[0]); return 1;
    case 0x200B: o[0] = (uint8_t)knock_raw(c->knock[1]); return 1;
    case 0x200C: o[0] = (uint8_t)knock_raw(c->knock[2]); return 1;
    case 0x200D: o[0] = (uint8_t)knock_raw(c->knock[3]); return 1;
    case 0x291D: return u16(o, c->misfire[0]);
    case 0x2920: return u16(o, c->misfire[1]);
    case 0x291E: return u16(o, c->misfire[2]);
    case 0x291F: return u16(o, c->misfire[3]);
    case 0x2904: return u16(o, c->misfire[0] + c->misfire[1] + c->misfire[2] + c->misfire[3]);
    case 0x201E: return u16(o, c->cam_in_a * 10);
    case 0x201D: return u16(o, c->cam_in_t * 10);
    case 0x201A: return u16(o, c->cam_ex_a * 10);
    case 0x2019: return u16(o, c->cam_ex_t * 10);
    case 0x2021: return u16(o, -worn(c, c->cfg.chain_stretch) * 10);
    case 0x2023: return u16(o, -worn(c, c->cfg.chain_stretch) * 0.6 * 10);
    case 0x2027: return u16(o, c->rail_actual / 10);
    case 0x116A: return u16(o, c->rail_target / 10);
    case 0x2025: return u16(o, c->cfg.lp_sensor_dead ? 0 : c->lp_fuel * 10);
    /* the identifiers a 2018 Tiguan (EA888 Gen 3B) answers, with the scalings of vw-ea888-gen3 */
    case 0x11DA: return u16(o, c->boost_actual * 128);       /* manifold pressure, hPa / (5/64) */
    case 0x11DD: return u16(o, c->boost_target * 128);
    case 0x11BD: return u16(o, (c->oil + 273.1) * 10);
    case 0x113F: return u16(o, c->fuel_rate * 100);           /* L/h */
    case 0x1715: return u16(o, 36 + c->preign[0]);            /* pre-ignition counters, lifetime */
    case 0x1718: return u16(o, 37 + c->preign[1]);
    case 0x1716: return u16(o, 24 + c->preign[2]);
    case 0x1717: return u16(o, 39 + c->preign[3]);
    case 0xF42F: o[0] = (uint8_t)lround(c->fuel_level * 2.55); return 1;
    case 0x1147: return u16(o, c->misfire[0]);                /* misfires per 1000 revolutions, firing order 1-3-4-2 */
    case 0x1148: return u16(o, c->misfire[2]);
    case 0x1149: return u16(o, c->misfire[3]);
    case 0x114A: return u16(o, c->misfire[1]);
    case 0x114F: return u16(o, 7800 + c->misfire_life[0]);    /* misfires since new */
    case 0x1150: return u16(o, 9773 + c->misfire_life[2]);
    case 0x1151: return u16(o, 6650 + c->misfire_life[3]);
    case 0x1152: return u16(o, 8529 + c->misfire_life[1]);
    case 0x11BA: return u16(o, (63 + c->cfg.oil_margin_mm + (frand(c) - 0.5) * 6) * 250); /* oil level, mm */
    case 0x11BB: return u16(o, 63 * 250);                     /* the engine's minimum */
    case 0x11A4: return u16(o, c->pump_duty / 0.0015258743);
    case 0x1713: return u16(o, c->fuel_in_oil / 0.021333);
    case 0x1047: return u16(o, c->load * 3.5 * 10);
    case 0x105E: return u16(o, c->vbat * 50);
    case 0x10E0: {
        uint32_t v = (uint32_t)c->odo;
        o[0] = (uint8_t)(v >> 24);
        o[1] = (uint8_t)(v >> 16);
        o[2] = (uint8_t)(v >> 8);
        o[3] = (uint8_t)v;
        return 4;
    }
    }
    return -1;
}

static void negative(simcar *c, uint32_t resp_id, bool ext, uint8_t sid, uint8_t nrc)
{
    uint8_t d[3] = {0x7F, sid, nrc};
    respond(c, resp_id, 0, ext, d, 3);
}

/* req = service bytes, functional = sent to the broadcast address */
static void engine_request(simcar *c, const uint8_t *req, int len, bool functional, uint32_t resp_id, uint32_t fc_id, bool ext)
{
    uint8_t out[128];
    int n;
    switch (req[0]) {
    case 0x01:
        if (len < 2) return;
        if (len > 2) { /* up to six readings in one request: those it has, one after the other */
            int o = 1;
            if (c->cfg.no_multi) {
                if (!functional) negative(c, resp_id, ext, 0x01, 0x13);
                return;
            }
            out[0] = 0x41;
            for (int i = 1; i < len; i++) {
                n = obd_pid(c, req[i], out + o + 1);
                if (n < 0) continue;
                out[o] = req[i];
                o += n + 1;
            }
            if (o > 1) respond(c, resp_id, fc_id, ext, out, o);
            return;
        }
        n = obd_pid(c, req[1], out + 2);
        if (n < 0) {
            if (!functional) negative(c, resp_id, ext, 0x01, 0x12);
            return; /* silent on functional requests, as real ECUs are */
        }
        out[0] = 0x41;
        out[1] = req[1];
        respond(c, resp_id, fc_id, ext, out, n + 2);
        return;
    case 0x04:
        /* clearing codes works only with the engine stopped, as on most cars */
        if (c->running) {
            negative(c, resp_id, ext, 0x04, 0x22);
            return;
        }
        c->cfg.stored_dtcs = "";
        c->cfg.pending_dtcs = "";
        c->cfg.mil = false;
        c->clears++;
        out[0] = 0x44;
        respond(c, resp_id, fc_id, ext, out, 1);
        return;
    case 0x03:
    case 0x07:
    case 0x0A: {
        const char *list = req[0] == 0x03 ? c->cfg.stored_dtcs : req[0] == 0x07 ? c->cfg.pending_dtcs : (c->cfg.mil ? c->cfg.stored_dtcs : NULL);
        n = dtc_bytes(list, out + 2, 60, false, 0);
        out[0] = (uint8_t)(req[0] + 0x40);
        out[1] = (uint8_t)(n / 2);
        respond(c, resp_id, fc_id, ext, out, n + 2);
        return;
    }
    case 0x06: { /* the car's own self-tests */
        if (len < 2 || c->cfg.ext_ids) return;
        uint8_t mid = req[1];
        if (mid % 0x20 == 0) {
            static const uint32_t blocks[8] = {0xC0000001u, 0x80004001u, 0x80000000u, 0, 0, 0x80000000u, 0, 0};
            if (mid > 0xE0 || !blocks[mid / 0x20]) return;
            uint32_t b = blocks[mid / 0x20];
            uint8_t o[6] = {0x46, mid, (uint8_t)(b >> 24), (uint8_t)(b >> 16), (uint8_t)(b >> 8), (uint8_t)b};
            respond(c, resp_id, fc_id, ext, o, 6);
            return;
        }
        /* MID TID UAS value min max */
        double cat = 0.18 + worn(c, c->cfg.cat_wear);
        struct { uint8_t mid, tid, uas; double v, lo, hi, scale; } t[] = {
            {0x01, 0x01, 0x0A, 0.455, 0.40, 0.50, 0.000122}, {0x01, 0x05, 0x10, 62, 0, 120, 1},
            {0x02, 0x01, 0x0A, 0.45, 0.40, 0.50, 0.000122},  {0x21, 0x80, 0x1E, cat, 0, 0.75, 0.0000305},
            {0x32, 0x80, 0x1C, 1.2, 0, 4.0, 0.01},           {0x3C, 0x80, 0x29, 30, 0, 160, 0.25},
            {0xA1, 0x0B, 0x24, c->misfire[1], 0, 48, 1},
        };
        uint8_t o[64];
        int n = 0;
        o[n++] = 0x46;
        for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
            if (t[i].mid != mid) continue;
            uint16_t v = (uint16_t)lround(t[i].v / t[i].scale), lo = (uint16_t)lround(t[i].lo / t[i].scale), hi = (uint16_t)lround(t[i].hi / t[i].scale);
            uint8_t r[9] = {mid, t[i].tid, t[i].uas, (uint8_t)(v >> 8), (uint8_t)v, (uint8_t)(lo >> 8), (uint8_t)lo, (uint8_t)(hi >> 8), (uint8_t)hi};
            memcpy(o + n, r, 9);
            n += 9;
        }
        if (n > 1) respond(c, resp_id, fc_id, ext, o, n);
        else if (!functional) negative(c, resp_id, ext, 0x06, 0x12);
        return;
    }
    case 0x02: { /* freeze frame 0: the conditions when the first stored code was set */
        if (len < 3 || req[2] != 0) return;
        uint8_t o[16] = {0x42, req[1], 0x00};
        if (req[1] == 0x02) {
            uint8_t code[2] = {0, 0};
            if (c->cfg.stored_dtcs && c->cfg.stored_dtcs[0]) dtc_bytes(c->cfg.stored_dtcs, code, 2, false, 0);
            o[3] = code[0];
            o[4] = code[1];
            respond(c, resp_id, fc_id, ext, o, 5);
            return;
        }
        if (!c->cfg.stored_dtcs || !c->cfg.stored_dtcs[0]) return;
        n = obd_pid(c, req[1], o + 3);
        if (n < 0) return;
        respond(c, resp_id, fc_id, ext, o, n + 3);
        return;
    }
    case 0x09:
        if (len >= 2 && req[1] == 0x02) {
            if (c->cfg.no_vin || c->vin_asked++ < c->cfg.vin_after) {
                if (!functional) negative(c, resp_id, ext, 0x09, 0x12);
                return;
            }
            out[0] = 0x49;
            out[1] = 0x02;
            out[2] = 0x01;
            memcpy(out + 3, c->cfg.vin, 17);
            respond(c, resp_id, fc_id, ext, out, 20);
        } else if (len >= 2 && req[1] == 0x00) {
            uint8_t o[6] = {0x49, 0x00, 0x54, 0x40, 0x00, 0x00}; /* 02, 04, 06, 0A */
            respond(c, resp_id, fc_id, ext, o, 6);
        } else if (len >= 2 && req[1] == 0x04) {
            static const char cal[] = "SC1-ECM-20J1500\0SC2-TCM-1B44\0\0\0\0";
            out[0] = 0x49;
            out[1] = 0x04;
            out[2] = 0x02;
            memcpy(out + 3, cal, 32);
            respond(c, resp_id, fc_id, ext, out, 35);
        } else if (len >= 2 && req[1] == 0x06) {
            uint8_t o[7] = {0x49, 0x06, 0x01, 0x1A, 0x2B, 0x3C, 0x4D};
            respond(c, resp_id, fc_id, ext, o, 7);
        } else if (len >= 2 && req[1] == 0x0A) {
            static const char name[20] = "ECM\0-EngineControl";
            out[0] = 0x49;
            out[1] = 0x0A;
            out[2] = 0x01;
            memcpy(out + 3, name, 20);
            respond(c, resp_id, fc_id, ext, out, 23);
        } else if (!functional) {
            negative(c, resp_id, ext, 0x09, 0x12);
        }
        return;
    case 0x22: {
        if (functional || c->cfg.no_uds || len < 3) {
            if (!functional) negative(c, resp_id, ext, 0x22, 0x11);
            return;
        }
        uint16_t did = (uint16_t)((req[1] << 8) | req[2]);
        if (len > 3) { /* several identifiers at once */
            int o = 1;
            if (c->cfg.no_multi || len % 2 == 0) {
                negative(c, resp_id, ext, 0x22, 0x13);
                return;
            }
            out[0] = 0x62;
            for (int i = 1; i + 1 < len && o < 90; i += 2) {
                n = engine_did(c, (uint16_t)((req[i] << 8) | req[i + 1]), out + o + 2);
                if (n < 0) continue;
                out[o] = req[i];
                out[o + 1] = req[i + 1];
                o += n + 2;
            }
            if (o > 1)
                respond(c, resp_id, fc_id, ext, out, o);
            else
                negative(c, resp_id, ext, 0x22, 0x31);
            return;
        }
        n = engine_did(c, did, out + 3);
        if (n < 0) {
            negative(c, resp_id, ext, 0x22, 0x31);
            return;
        }
        out[0] = 0x62;
        out[1] = req[1];
        out[2] = req[2];
        respond(c, resp_id, fc_id, ext, out, n + 3);
        return;
    }
    case 0x19:
        if (functional || c->cfg.no_uds || len < 3 || req[1] != 0x02) return;
        out[0] = 0x59;
        out[1] = 0x02;
        out[2] = 0xFF;
        n = dtc_bytes(c->cfg.stored_dtcs, out + 3, 60, true, 0x09);
        n += dtc_bytes(c->cfg.pending_dtcs, out + 3 + n, 60, true, 0x04);
        respond(c, resp_id, fc_id, ext, out, n + 3);
        return;
    default:
        if (!functional) negative(c, resp_id, ext, req[0], 0x11);
    }
}

static void module_request(simcar *c, uint32_t tx, const uint8_t *req, int len)
{
    uint32_t rx = tx + 0x6A;
    uint8_t out[64];
    if (req[0] == 0x19 && len >= 3 && req[1] == 0x02) {
        if (tx == 0x70E || tx == 0x746) return; /* modules that stay silent */
        out[0] = 0x59;
        out[1] = 0x02;
        out[2] = 0xFF;
        int n = tx == 0x713 ? dtc_bytes(c->cfg.abs_dtcs, out + 3, 40, true, 0x09) : 0;
        if (tx == 0x714 && c->cfg.filler_dtc) {
            static const uint8_t filler[4] = {0xFF, 0xFF, 0x3C, 0x08};
            memcpy(out + 3 + n, filler, 4);
            n += 4;
        }
        respond(c, rx, tx, false, out, n + 3);
        return;
    }
    if (req[0] == 0x22 && len >= 3 && tx == 0x714) {
        uint16_t did = (uint16_t)((req[1] << 8) | req[2]);
        out[0] = 0x62;
        out[1] = req[1];
        out[2] = req[2];
        uint32_t km = (uint32_t)c->odo;
        if (did == 0xF187 || did == 0xF190) {
            const char *t = did == 0xF187 ? "5NA920791B " : c->cfg.vin;
            size_t n = strlen(t);
            memcpy(out + 3, t, n);
            respond(c, rx, tx, false, out, (int)n + 3);
            return;
        }
        if (did == 0x2203) {
            out[3] = (uint8_t)(km >> 16);
            out[4] = (uint8_t)(km >> 8);
            out[5] = (uint8_t)km;
            respond(c, rx, tx, false, out, 6);
            return;
        }
        if (did == 0x224B) { /* oil wear since the oil service */
            uint32_t w = (uint32_t)lround(c->oil_wear);
            out[3] = (uint8_t)(w >> 8);
            out[4] = (uint8_t)w;
            respond(c, rx, tx, false, out, 5);
            return;
        }
        if (did == 0x22B8) {
            uint32_t m = (uint32_t)(c->odo * 1000);
            out[3] = (uint8_t)(m >> 24);
            out[4] = (uint8_t)(m >> 16);
            out[5] = (uint8_t)(m >> 8);
            out[6] = (uint8_t)m;
            respond(c, rx, tx, false, out, 7);
            return;
        }
    }
    if (req[0] == 0x22 && len >= 3 && tx == 0x710) { /* the gateway's battery monitor */
        uint16_t did = (uint16_t)((req[1] << 8) | req[2]);
        out[0] = 0x62;
        out[1] = req[1];
        out[2] = req[2];
        if (did == 0x2A0C) {
            out[3] = (uint8_t)lround(c->soc);
            respond(c, rx, tx, false, out, 4);
            return;
        }
        if (did == 0x2A0E) {
            out[3] = 27 + (c->cfg.weak_battery > 0 ? 15 : 0); /* 5.4 mOhm, worse for a tired battery */
            respond(c, rx, tx, false, out, 4);
            return;
        }
    }
    if (tx != 0x70E && tx != 0x746) negative(c, rx, false, req[0], req[0] == 0x22 ? 0x31 : 0x11);
}

/* ───── a BMW F-series: engine computer (12) and instrument cluster (60) behind 6F1 ───── */

static int s16be(uint8_t *o, double v)
{
    int r = (int)lround(v);
    o[0] = (uint8_t)(r >> 8);
    o[1] = (uint8_t)r;
    return 2;
}

/* Readings of a six-cylinder MEVD17 engine computer, with the identifiers and scalings of the
 * bmw-n55 profile. Cylinders 5 and 6 mirror 1 and 2 of the four-cylinder model. */
static int bmw_dme_did(simcar *c, uint16_t did, uint8_t *o)
{
    static const int cyl[6] = {0, 1, 2, 3, 0, 1};
    switch (did) {
    case 0x4205: return u16(o, c->boost_actual * 128);
    case 0x4AB0: return u16(o, c->boost_target * 256);
    case 0x4201: return u16(o, 99.0 * 256);
    case 0x580F: o[0] = (uint8_t)lround((c->iat + 48) / 0.75); return 1;
    case 0x4408: return u16(o, (c->oil + 273.15) * 10);
    case 0x5805: return u16(o, (c->coolant + 273.15) * 10);
    case 0x4A49: return s16be(o, (c->advance + c->knock[cyl[0]]) * 10);
    case 0x4A4A: return s16be(o, (c->advance + c->knock[cyl[1]]) * 10);
    case 0x4A4C: return s16be(o, (c->advance + c->knock[cyl[2]]) * 10);
    case 0x4A4D: return s16be(o, (c->advance + c->knock[cyl[3]]) * 10);
    case 0x4A4E: return s16be(o, (c->advance + c->knock[cyl[4]]) * 10);
    case 0x4A4F: return s16be(o, (c->advance + c->knock[cyl[5]]) * 10);
    case 0x56D7: return u16(o, c->rail_actual / 100.0 * 50);  /* kPa → bar × 50 */
    case 0x58F3: return u16(o, c->lp_fuel / 100.0 * 1000);    /* kPa → bar × 1000 */
    case 0x4AB1: return u16(o, c->speed * 100);
    case 0x4B23: return u16(o, c->misfire[cyl[0]]);
    case 0x4B24: return u16(o, c->misfire[cyl[1]]);
    case 0x4B25: return u16(o, c->misfire[cyl[2]]);
    case 0x4B30: return u16(o, c->misfire[cyl[3]]);
    case 0x4411: return s16be(o, 5400 / 10.0); /* oil service due in 5,400 km */
    case 0x4B31: return u16(o, 0);
    case 0x4B32: return u16(o, 0);
    }
    return -1;
}

static void bmw_negative(simcar *c, uint8_t unit, uint8_t sid, uint8_t nrc)
{
    uint8_t d[3] = {0x7F, sid, nrc};
    respond_ea(c, unit, d, 3);
}

static void bmw_request(simcar *c, uint8_t unit, const uint8_t *req, int len)
{
    uint8_t out[64];
    if (unit != 0x12 && unit != 0x60) return; /* nobody at that address */
    if (req[0] == 0x19 && len >= 2) { /* no stored codes anywhere */
        out[0] = 0x59;
        out[1] = req[1];
        out[2] = 0xFF;
        respond_ea(c, unit, out, 3);
        return;
    }
    if (req[0] != 0x22 || len < 3) {
        bmw_negative(c, unit, req[0], 0x11);
        return;
    }
    uint16_t did = (uint16_t)((req[1] << 8) | req[2]);
    out[0] = 0x62;
    out[1] = req[1];
    out[2] = req[2];
    int n = -1;
    if (unit == 0x12) {
        n = bmw_dme_did(c, did, out + 3);
    } else if (did == 0xD10D) { /* the dash odometer, twice, in whole kilometres */
        uint32_t km = (uint32_t)c->odo;
        for (int k = 0; k < 2; k++) {
            out[3 + k * 4] = (uint8_t)(km >> 24);
            out[4 + k * 4] = (uint8_t)(km >> 16);
            out[5 + k * 4] = (uint8_t)(km >> 8);
            out[6 + k * 4] = (uint8_t)km;
        }
        n = 8;
    }
    if (n < 0)
        bmw_negative(c, unit, 0x22, 0x31);
    else
        respond_ea(c, unit, out, 3 + n);
}

void simcar_rx(simcar *c, const cn_can_frame *f)
{
    c->frames_seen++;
    if (!c->ign) return; /* asleep: nobody answers */
    if (c->cfg.bmw && !f->ext && f->id == 0x6F1) {
        /* extended addressing: the unit's address first, then the ISO-TP bytes */
        uint8_t unit = f->data[0], type = f->data[1] >> 4;
        if (type == 3)
            flow_control(c, 0xEA00u | unit);
        else if (type == 0 && (f->data[1] & 0x0F) >= 1 && (f->data[1] & 0x0F) <= 6)
            bmw_request(c, unit, f->data + 2, f->data[1] & 0x0F);
        return;
    }
    uint8_t pci = f->data[0] >> 4;
    if (pci == 3) {
        flow_control(c, f->id);
        return;
    }
    if (pci != 0) return; /* the tester only ever sends single frames */
    int len = f->data[0] & 0x0F;
    if (len < 1 || len > 7) return;
    const uint8_t *req = f->data + 1;
    if (c->cfg.ext_ids) {
        if (!f->ext) return;
        if (f->id == 0x18DB33F1u)
            engine_request(c, req, len, true, 0x18DAF110u, 0x18DA10F1u, true);
        else if (f->id == 0x18DA10F1u)
            engine_request(c, req, len, false, 0x18DAF110u, 0x18DA10F1u, true);
        return;
    }
    if (f->ext) return;
    if (f->id == 0x7DF) {
        /* the transmission also answers a few functional requests: usually a little later, but on
           some cars (tcm_first) ahead of the engine, with a support bitmap of its own */
        bool tcm = !c->cfg.no_uds && req[0] == 0x01 && len >= 2 && (req[1] == 0x00 || req[1] == 0x20 || req[1] == 0x0D);
        uint8_t tout[6] = {0x41, req[1], 0, 0, 0, 0};
        int tlen = 6;
        if (req[1] == 0x00) {
            tout[2] = 0x18; /* PIDs 04, 05 */
            tout[3] = 0x18; /* PIDs 0C, 0D */
            tout[4] = 0x80; /* PID 11 */
            tout[5] = 0x01; /* more at 20 */
        } else if (req[1] == 0x20) {
            tout[5] = 0x00; /* nothing from 21 to 40 */
        } else {
            tout[2] = (uint8_t)lround(c->speed);
            tlen = 3;
        }
        if (tcm && c->cfg.tcm_first) respond(c, 0x7E9, 0x7E1, false, tout, tlen);
        if (c->cfg.tcm_vin && req[0] == 0x09 && len >= 2 && req[1] == 0x02) {
            uint8_t v[20] = {0x49, 0x02, 0x01};
            memcpy(v + 3, c->cfg.tcm_vin, 17);
            respond(c, 0x7E9, 0x7E1, false, v, 20);
        }
        engine_request(c, req, len, true, 0x7E8, 0x7E0, false);
        if (tcm && !c->cfg.tcm_first && (req[1] == 0x00 || req[1] == 0x0D)) {
            if (req[1] == 0x00) {
                tout[2] = 0x00;
                tout[3] = 0x18; /* PIDs 0C, 0D */
                tout[4] = 0x00;
                tout[5] = 0x00;
            }
            respond(c, 0x7E9, 0x7E1, false, tout, tlen);
        }
    } else if (f->id == 0x7E0) {
        engine_request(c, req, len, false, 0x7E8, 0x7E0, false);
    } else if (!c->cfg.no_uds && (f->id == 0x7E1 || f->id == 0x710 || f->id == 0x712 || f->id == 0x713 || f->id == 0x714 ||
                                  f->id == 0x715 || f->id == 0x70E || f->id == 0x746)) {
        if (f->id == 0x7E1) {
            uint8_t out[3] = {0x59, 0x02, 0xFF};
            if (req[0] == 0x19)
                respond(c, 0x7E9, 0x7E1, false, out, 3);
            else
                negative(c, 0x7E9, false, req[0], 0x31);
        } else {
            module_request(c, f->id, req, len);
        }
    }
}
