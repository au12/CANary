/* A modelled turbo petrol car on a fake CAN bus, for the desktop simulator and
 * the unit tests. SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "canary/core.h"

typedef struct {
    /* fault injection; all zero = a healthy car */
    double boost_leak;      /* fraction of requested boost that never arrives (0.18 = worn diverter valve) */
    double chain_stretch;   /* degrees of learned intake cam offset (what a stretched chain shows as on older engines) */
    double idle_lean;       /* extra fuel trim at idle, percent (vacuum leak) */
    double knock_cyl3;      /* extra knock retard on cylinder 3, degrees */
    double misfire_rate;    /* misfires per minute on cylinder 2 */
    bool thermostat_open;   /* coolant never gets fully warm */
    double charge_voltage;  /* 0 = healthy 14.2 V */
    const char *stored_dtcs;  /* e.g. "P0299 P0171" */
    const char *pending_dtcs;
    const char *abs_dtcs;     /* codes held by the brake module (UDS only) */
    bool mil;
    double ambient_c;       /* default 12 */
    double odometer_km;     /* default 165766 */
    const char *vin;        /* default 3VV2B7AX5JM012345 */
    bool ext_ids;           /* answer on 29-bit identifiers instead (generic car) */
    bool no_uds;            /* behave like a car with standard OBD-II only */
    bool bmw;               /* a BMW F-series instead: control units behind 6F1 with extended addressing */
    double cat_wear;        /* the catalyst self-test result creeps toward its limit by this much (0..0.6) */
    double weak_battery;    /* extra volts the battery sags while cranking (1.2 = a tired battery) */
    double wear_per_day;    /* faults grow by this fraction per simulated day (0.03 = 3 % a day) */
    bool tcm_first;         /* the transmission answers standard requests before the engine (a 2018 Tiguan's did) */
    bool lp_sensor_dead;    /* the low-side fuel pressure identifier answers a constant 0 */
    bool filler_dtc;        /* the instrument cluster lists FFFF3C as a code on every sweep (it read U3FFF) */
    double preign_per_hour; /* pre-ignition events per hour of hard driving at low engine speed, cylinder 4 */
    double oil_margin_mm;   /* how far the oil sits above the engine's minimum (default 20; below 0 = low on oil) */
    double battery_soc;     /* the battery monitor's charge at the first start, percent (default 78) */
    double oil_wear_km;     /* the cluster's oil wear counter at the start (default 120) */
    double oil_reset_km;    /* odometer reading at which the oil service is reset on the dash (0 = never) */
    bool no_multi;          /* answers one identifier per request only, as some control units do */
    double pump_effort;     /* extra fuel pump drive under load, percent (a weak pump, 25 = near its limit) */
    bool no_vin;            /* gives no VIN at all (many cars from before 2008) */
    int vin_after;          /* the first so many questions for the VIN stay unanswered */
    const char *tcm_vin;    /* the transmission gives a VIN too, ahead of the engine: another one when it came from a scrapyard */
} simcar_cfg;

typedef struct simcar simcar;

simcar *simcar_create(const simcar_cfg *cfg);
void simcar_free(simcar *c);
/* Script: a list of segments. Each holds a target speed (km/h) for a duration; ignition and engine follow. */
typedef struct {
    double seconds;
    double speed; /* target km/h; <0 = ignition off */
    double pedal; /* 0 = automatic; otherwise forces the accelerator (WOT pulls) */
    bool engine_off_ign_on;
} simcar_seg;
void simcar_script(simcar *c, const simcar_seg *segs, int n, bool loop);
/* Built-in scripts */
void simcar_script_commute(simcar *c, int minutes, bool loop);
/* A looping fortnight of ordinary use: weekday commutes, errands, a motorway trip at the weekend.
 * local_unix_s is the local time at t = 0 (seconds since 1970), which decides the weekday. */
void simcar_script_daily(simcar *c, double local_unix_s);

/* advance the model to absolute time t (seconds) */
void simcar_advance(simcar *c, double t);
/* tester -> car */
void simcar_rx(simcar *c, const cn_can_frame *f);
/* car -> tester: pops one frame, returns false when none is waiting */
bool simcar_tx(simcar *c, cn_can_frame *f);
double simcar_voltage(simcar *c);
double simcar_odometer(simcar *c);
bool simcar_ignition(simcar *c);
unsigned simcar_frames_seen(simcar *c);
unsigned simcar_clears(simcar *c);
