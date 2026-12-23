/* The vehicle side of the engine: protocol detection, identification, the
 * polling scheduler, trip detection and trouble-code sweeps.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Bus etiquette, in order of importance:
 *   1. Read-only services only (enforced in isotp.c / diag.c).
 *   2. When the car stops answering, stop transmitting. A sleeping car is
 *      only probed again when the supply voltage says the engine is running.
 *   3. With the ignition on but the engine off, polling winds down to a slow
 *      heartbeat and then stops, so CANary never keeps control units awake.
 */
#include "canary/core.h"

#include "cJSON.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void fuel_watch(cn_engine *e, cn_trip *t);

#define REQ_TIMEOUT_MS 160
#define PROBE_TIMEOUT_MS 240
#define TICK_MS 500
#define KOEO_FULL_MS (3 * 60 * 1000)   /* full polling with the engine off */
#define KOEO_MAX_MS (15 * 60 * 1000)   /* then heartbeat only, then silence */
#define STOP_GRACE_MS (5 * 60 * 1000)  /* engine stopped but ECU alive (start/stop systems) */
#define DTC_INTERVAL_MS (10 * 60 * 1000)
#define EXT_GAP_MS 400                    /* at most one request for readings no check uses, every 0.4 s */
#define SELFTEST_AFTER_MS (3 * 60 * 1000) /* read the car's own self-tests this far into a drive */

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

const char *cn_vs_name(int vs)
{
    static const char *const n[] = {"starting", "detecting", "identifying", "running", "ignition_on", "off"};
    return vs >= 0 && vs <= CN_VS_OFF ? n[vs] : "?";
}

void cn_log(cn_engine *e, char level, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    lock(e);
    cn_event *ev = &e->events[e->ev_head];
    e->ev_head = (e->ev_head + 1) % CN_EVENTS;
    if (e->ev_count < CN_EVENTS) e->ev_count++;
    ev->t_wall = e->pf.wall_s(e->pf.ctx);
    ev->t_mono = now_ms(e);
    ev->level = level;
    vsnprintf(ev->text, sizeof(ev->text), fmt, ap);
    cn_event copy = *ev;
    unlock(e);
    va_end(ap);
    cn_trace(e, "log", "%c %s", level, copy.text);
    fprintf(stderr, "[canary %c] %s\n", level, copy.text);
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    if (dir) {
        lock(e); /* two tasks logging at once must not both rotate the file */
        char path[180];
        snprintf(path, sizeof(path), "%s/device.log", dir);
        FILE *f = fopen(path, "a");
        if (f) {
            char ts[24] = "-";
            if (copy.t_wall > 0) cn_iso8601(copy.t_wall, ts);
            fprintf(f, "%s +%llds %c %s\n", ts, (long long)(copy.t_mono / 1000), level, copy.text);
            long size = ftell(f);
            fclose(f);
            if (size > 512 * 1024) { /* keep one generation */
                char old[190];
                snprintf(old, sizeof(old), "%s/device.log.1", dir);
                remove(old);
                rename(path, old);
            }
        }
        unlock(e);
    }
}

/* ───────────── persisted state ───────────── */

static void load_state(cn_engine *e)
{
    char *text = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, "state") : NULL;
    cJSON *d = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!d) return;
    const cJSON *v;
#define NUM(key, lhs, type) \
    if (cJSON_IsNumber(v = cJSON_GetObjectItemCaseSensitive(d, key))) lhs = (type)v->valuedouble
    NUM("odo_km", e->last_odo_km, double);
    NUM("odo_wall", e->last_odo_wall, int64_t);
    NUM("odo_sent_km", e->sync.last_odo_sent_km, double);
    NUM("odo_sent_wall", e->sync.last_odo_sent_wall, int64_t);
    NUM("can_bitrate", e->can_bitrate, int);
    NUM("boot_count", e->boot_count, uint32_t);
#undef NUM
    e->can_ext = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "can_ext"));
    e->unplugged = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "unplugged"));
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(d, "vin"))) cn_strlcpy(e->vin, v->valuestring, sizeof(e->vin));
    if (cJSON_IsString(v = cJSON_GetObjectItemCaseSensitive(d, "profile")))
        cn_strlcpy(e->state_profile, v->valuestring, sizeof(e->state_profile));
    cJSON_Delete(d);
}

static void save_state(cn_engine *e)
{
    if (!e->pf.kv_save) return;
    cn_buf b;
    cn_buf_init(&b);
    cn_jw w;
    cn_jw_init(&w, &b);
    cn_jw_obj(&w);
    cn_jw_knum(&w, "odo_km", e->last_odo_km, 1);
    cn_jw_kint(&w, "odo_wall", e->last_odo_wall);
    cn_jw_knum(&w, "odo_sent_km", e->sync.last_odo_sent_km, 1);
    cn_jw_kint(&w, "can_bitrate", e->can_bitrate);
    cn_jw_kbool(&w, "can_ext", e->can_ext);
    cn_jw_kint(&w, "boot_count", e->boot_count);
    cn_jw_kstr(&w, "vin", e->vin);
    if (e->unplugged) cn_jw_kbool(&w, "unplugged", true);
    cn_jw_kstr(&w, "profile", e->profile ? e->profile->id : "");
    /* Flash wears with every write, and this runs every ten minutes: write only when something
     * that matters changed. The time of the last odometer report changes with every sync, so it
     * comes last and is left out of the comparison; it is saved along with the next real change. */
    uint32_t sig = b.p ? cn_crc32(0, b.p, b.len) : 0;
    cn_jw_kint(&w, "odo_sent_wall", e->sync.last_odo_sent_wall);
    cn_jw_end_obj(&w);
    char *s = cn_buf_take(&b);
    if (s && sig != e->state_sig) {
        if (e->pf.kv_save(e->pf.ctx, "state", s) == 0) e->state_sig = sig;
    }
    free(s);
    e->last_state_save_ms = now_ms(e);
}

void cn_engine_save_config(cn_engine *e)
{
    char *s = cn_config_to_json(&e->cfg, false);
    if (s && e->pf.kv_save) e->pf.kv_save(e->pf.ctx, "config", s);
    free(s);
}

/* ───────────── profile handling ───────────── */

typedef struct {
    cn_engine *e;
    int found;
    int depth;
} dead_ctx;

static bool signal_dead(cn_engine *e, int idx, int depth);

static void dead_visit(void *ctx, int var)
{
    dead_ctx *dc = ctx;
    if (dc->found < 0 && signal_dead(dc->e, var, dc->depth + 1)) dc->found = var;
}

/* True when a signal can never produce a value on this car: every source was tried and refused. */
static bool signal_dead(cn_engine *e, int idx, int depth)
{
    cn_signal *s = &e->profile->signals[idx];
    if (depth > 4) return false;
    if (s->active >= 0) {
        cn_source *src = &s->src[s->active];
        if (src->kind != CN_SRC_CALC) return false;
        dead_ctx dc = {e, -1, depth};
        cn_expr_vars(src->calc, dead_visit, &dc);
        return dc.found >= 0;
    }
    for (int k = 0; k < s->nsrc; k++) {
        cn_source *src = &s->src[k];
        if (src->req >= 0 && e->profile->requests[src->req].sup == CN_SUP_UNKNOWN) return false; /* still to be tried */
    }
    return true;
}

bool cn_signal_available(cn_engine *e, int idx)
{
    if (idx < 0 || idx >= e->profile->nsignals) return false;
    return e->profile->signals[idx].active >= 0 && !signal_dead(e, idx, 0);
}

static void recompute_needed(cn_engine *e)
{
    cn_profile *p = e->profile;
    int pending = 0;
    for (int i = 0; i < p->nrequests; i++) {
        p->requests[i].needed = false;
        p->requests[i].ext = true;
    }
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        s->active = -1;
        bool probing = false;
        if (s->extended && cn_adapter(e)) continue; /* readings no check uses would take the time of those they do */
        for (int k = 0; k < s->nsrc; k++)
            if (s->src[k].req >= 0 && !s->extended) p->requests[s->src[k].req].ext = false;
        for (int k = 0; k < s->nsrc && s->active < 0; k++) {
            cn_source *src = &s->src[k];
            if (src->rejected) continue;
            if (src->kind == CN_SRC_CALC) {
                s->active = (int8_t)k;
            } else if (src->kind == CN_SRC_DEVICE) {
                if (src->code == CN_DEV_TRIP_TIME || e->has_vbat) s->active = (int8_t)k;
            } else {
                cn_request *r = &p->requests[src->req];
                if (r->sup == CN_SUP_OK) {
                    s->active = (int8_t)k;
                    r->needed = true;
                } else if (r->sup == CN_SUP_UNKNOWN && !probing) {
                    /* worth probing; a later source can stand in meanwhile */
                    r->needed = true;
                    probing = true;
                }
            }
        }
    }
    for (int i = 0; i < p->nrequests; i++)
        if (p->requests[i].needed && p->requests[i].sup == CN_SUP_UNKNOWN) pending++;
    e->probe_pending = pending;
    e->slow.groups_stale = true;
    /* monitors whose inputs this car will never provide say so instead of waiting forever */
    for (int i = 0; i < p->nmonitors; i++) {
        cn_monitor *m = &p->monitors[i];
        if (!m->enabled) continue;
        dead_ctx dc = {e, -1, 0};
        if (m->when) cn_expr_vars(m->when, dead_visit, &dc);
        if (m->value) cn_expr_vars(m->value, dead_visit, &dc);
        m->unavailable = dc.found >= 0;
        cn_strlcpy(m->missing, dc.found >= 0 ? p->signals[dc.found].name : "", sizeof(m->missing));
    }
}

static void apply_pid_support(cn_engine *e)
{
    cn_profile *p = e->profile;
    if (!e->pid_support_known) return;
    for (int i = 0; i < p->nrequests; i++) {
        cn_request *r = &p->requests[i];
        if (r->ecu != 0 || r->mode != 0x01 || r->code == 0 || r->code > 0xE0) continue;
        int idx = (r->code - 1) / 32, bit = 31 - ((r->code - 1) % 32);
        r->sup = (e->pid_support[idx] >> bit) & 1u ? CN_SUP_OK : CN_SUP_NO;
    }
}

static char *support_file(cn_engine *e, const char *kind)
{
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    if (!dir || !e->vin[0] || cn_car_unsure(e) || !e->profile) return NULL; /* what another car answers says nothing about this one */
    cn_buf b;
    cn_buf_init(&b);
    cn_buf_printf(&b, "%s/%s-%s-%s.json", dir, kind, e->vin, e->profile->hash);
    return cn_buf_take(&b);
}
static char *support_path(cn_engine *e) { return support_file(e, "support"); }

static uint32_t request_key(const cn_request *r) { return ((uint32_t)r->ecu << 24) | ((uint32_t)r->mode << 16) | r->code; }

/* Drives in a row each "moves" reading's identifier answered one exact figure: {"<key>": drives}. */
static void load_frozen(cn_engine *e)
{
    char *path = support_file(e, "frozen");
    char *text = path ? cn_read_file(path, NULL) : NULL;
    free(path);
    cJSON *d = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!cJSON_IsObject(d)) {
        cJSON_Delete(d);
        return;
    }
    cn_profile *p = e->profile;
    const cJSON *it;
    cJSON_ArrayForEach(it, d)
    {
        if (!cJSON_IsNumber(it) || !it->string) continue;
        uint32_t key = (uint32_t)strtoul(it->string, NULL, 16);
        for (int i = 0; i < p->nrequests; i++)
            if (request_key(&p->requests[i]) == key) p->requests[i].frozen = (uint8_t)cn_clamp_int(it->valuedouble, 0, 255);
    }
    cJSON_Delete(d);
}

static void save_frozen(cn_engine *e)
{
    char *path = support_file(e, "frozen");
    if (!path) return;
    cn_profile *p = e->profile;
    cn_buf b;
    cn_buf_init(&b);
    cn_buf_puts(&b, "{");
    bool first = true;
    for (int i = 0; i < p->nrequests; i++) {
        if (!p->requests[i].frozen) continue;
        cn_buf_printf(&b, "%s\"%08X\":%d", first ? "" : ",", (unsigned)request_key(&p->requests[i]), p->requests[i].frozen);
        first = false;
    }
    cn_buf_puts(&b, "}");
    if (b.p) cn_write_file(path, b.p, b.len);
    cn_buf_free(&b);
    free(path);
}

/* A reading marked "moves" whose identifier answered one exact figure through FROZEN_DRIVES drives in a
 * row, with at least FROZEN_MIN_S of it on each, is not a working sensor on this car: the Tiguan has no
 * low-side fuel pressure sensor, and its identifier answers 0. It is remembered as not reported, so the
 * reading's next source is used, or the checks that need it say the car does not report it, instead of
 * "not judged" after every drive. A reading that changes even once starts the count again.
 * Manufacturer identifiers only: standard OBD-II readings follow the car's own support list. */
#define FROZEN_DRIVES 3
#define FROZEN_MIN_S 600
void cn_frozen_note(cn_engine *e)
{
    cn_profile *p = e->profile;
    if (!p) return;
    bool dropped = false;
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        if (!s->moves || s->active < 0 || s->mv_run_s < FROZEN_MIN_S) continue;
        const cn_source *src = &s->src[s->active];
        if (src->kind != CN_SRC_UDS || src->req < 0) continue;
        cn_request *r = &p->requests[src->req];
        uint8_t before = r->frozen;
        r->frozen = s->mv_moved ? 0 : (uint8_t)(r->frozen < 255 ? r->frozen + 1 : 255);
        if (r->frozen != before) e->frozen_dirty = true;
        if (r->frozen >= FROZEN_DRIVES && r->sup == CN_SUP_OK) {
            r->sup = CN_SUP_NO;
            e->support_dirty = dropped = true;
            cn_log(e, 'w', "%s read %.6g on %d drives in a row without ever changing: taken as not reported by this car (%s %04X)",
                   s->name, s->mv_first, r->frozen, p->ecus[r->ecu].name, r->code);
        }
    }
    if (dropped) recompute_needed(e);
}

/* Which manufacturer requests this car answers is remembered per VIN and profile version. */
static void load_support(cn_engine *e)
{
    char *path = support_path(e);
    if (!path) return;
    char *text = cn_read_file(path, NULL);
    free(path);
    cJSON *d = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!d) return;
    cn_profile *p = e->profile;
    const cJSON *it;
    int n = 0;
    cJSON_ArrayForEach(it, d)
    {
        if (!cJSON_IsNumber(it)) continue;
        uint32_t key = (uint32_t)it->valuedouble; /* ecu<<24 | mode<<16 | code, bit 31 = supported */
        for (int i = 0; i < p->nrequests; i++) {
            cn_request *r = &p->requests[i];
            if ((((uint32_t)r->ecu << 24) | ((uint32_t)r->mode << 16) | r->code) == (key & 0x7FFFFFFFu) && r->mode != 0x01) {
                r->sup = (key & 0x80000000u) ? CN_SUP_OK : CN_SUP_NO;
                n++;
            }
        }
    }
    cJSON_Delete(d);
    if (n && n != e->support_logged) cn_log(e, 'i', "Loaded what this car supports from the last drive (%d requests)", n);
    if (n) e->support_logged = n; /* read again after the car answers: said once */
    load_frozen(e);
}

static void save_support(cn_engine *e)
{
    char *path = support_path(e);
    if (!path) return;
    cn_profile *p = e->profile;
    cn_buf b;
    cn_buf_init(&b);
    cn_buf_puts(&b, "[");
    bool first = true;
    for (int i = 0; i < p->nrequests; i++) {
        cn_request *r = &p->requests[i];
        if (r->sup == CN_SUP_UNKNOWN || r->mode == 0x01) continue;
        uint32_t key = ((uint32_t)r->ecu << 24) | ((uint32_t)r->mode << 16) | r->code | (r->sup == CN_SUP_OK ? 0x80000000u : 0);
        cn_buf_printf(&b, "%s%u", first ? "" : ",", (unsigned)key);
        first = false;
    }
    cn_buf_puts(&b, "]");
    if (b.p) cn_write_file(path, b.p, b.len);
    cn_buf_free(&b);
    free(path);
    if (e->frozen_dirty) {
        save_frozen(e);
        e->frozen_dirty = false;
    }
}

static bool load_profile(cn_engine *e, const char *id)
{
    char err[160] = "";
    cn_profile *p = cn_profile_load_ex(id, e->loader, e->loader_ctx, e->cfg.tuned, err, sizeof(err));
    if (!p) {
        cn_log(e, 'e', "Profile %s failed to load: %s", id, err);
        return false;
    }
    double *vars = calloc((size_t)(p->nsignals ? p->nsignals : 1), sizeof(double));
    if (!vars) {
        cn_profile_free(p);
        return false;
    }
    lock(e);
    cn_profile *old = e->profile;
    free(e->vars);
    e->vars = vars;
    e->profile = p;
    e->rpm_sig = cn_profile_signal_index(p, "rpm");
    e->speed_sig = cn_profile_signal_index(p, "speed");
    e->odo_sig = cn_profile_signal_index(p, "odometer");
    e->fuel_rate_sig = cn_profile_signal_index(p, "fuel_rate");
    e->fuel_level_sig = cn_profile_signal_index(p, "fuel_level");
    e->mil_sig = cn_profile_signal_index(p, "mil");
    e->rr_cursor = 0;
    e->slow.group = -1;
    e->slow.nvals = 0;
    e->slow.no_batch = 0;
    memset(e->slow.batch_fails, 0, sizeof(e->slow.batch_fails));
    for (int i = 0; i < p->nrequests; i++) p->requests[i].group = -1;
    for (int i = 0; i < p->nsignals; i++) vars[i] = NAN;
    cn_monitors_reset(p);
    apply_pid_support(e);
    load_support(e);
    recompute_needed(e);
    unlock(e);
    cn_profile_free(old);
    int disabled = 0;
    for (int i = 0; i < p->nmonitors; i++)
        if (!p->monitors[i].enabled) disabled++;
    cn_log(e, 'i', "Profile %s (%s): %d signals, %d requests, %d monitors%s", p->id, p->hash, p->nsignals, p->nrequests,
           p->nmonitors, disabled ? " (some unavailable)" : "");
    return true;
}

/* Choose the best profile for a VIN from everything the loader offers. */
static void pick_profile_for_vin(cn_engine *e, char *out, size_t n)
{
    cn_strlcpy(out, "generic-obd2", n);
    char *index = e->loader(e->loader_ctx, CN_PROFILE_MATCHES);
    bool brief = index != NULL; /* it says itself which car each is for */
    if (!brief) index = e->loader(e->loader_ctx, CN_PROFILE_INDEX);
    cJSON *d = index ? cJSON_Parse(index) : NULL;
    free(index);
    int best = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, d)
    {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(it, "id");
        if (!cJSON_IsString(id)) continue;
        char *doc = brief ? NULL : e->loader(e->loader_ctx, id->valuestring);
        if (!brief && !doc) continue;
        int score = brief ? cn_profile_match(it, e->vin) : cn_profile_match_vin(doc, e->vin);
        free(doc);
        if (score > best) {
            best = score;
            cn_strlcpy(out, id->valuestring, n);
        }
    }
    cJSON_Delete(d);
}

void cn_engine_reload_profile(cn_engine *e)
{
    char id[40];
    if (cn_car_unsure(e) && e->vin_tries) /* unplugged, and this car doesn't say it is the one before: it may be any */
        cn_strlcpy(id, "generic-obd2", sizeof(id));
    else if (strcmp(e->cfg.profile, "auto") != 0)
        cn_strlcpy(id, e->cfg.profile, sizeof(id));
    else if (e->vin[0])
        pick_profile_for_vin(e, id, sizeof(id));
    else if (e->state_profile[0])
        cn_strlcpy(id, e->state_profile, sizeof(id));
    else
        cn_strlcpy(id, "generic-obd2", sizeof(id));
    if (e->profile && !strcmp(e->profile->id, id) && !e->profile_stale) return;
    if (e->trip.active) cn_trip_end(e, "profile changed");
    e->profile_stale = false;
    if (!load_profile(e, id) && strcmp(id, "generic-obd2") != 0) load_profile(e, "generic-obd2");
}

/* ───────────── engine lifecycle ───────────── */

/* Debug mode's record of the talk with a dongle, without what identifies the car. */
static void elm_tap(void *ctx, const char *cmd, const char *reply, int ms)
{
    cn_engine *e = ctx;
    if (!e->trace.on) return;
    char one[120];
    if (!strncmp(cmd, "0902", 4) || !strncmp(cmd, "22F1", 4)) {
        snprintf(one, sizeof(one), "(%d characters, identifies the car)", (int)strlen(reply));
    } else {
        cn_strlcpy(one, reply, sizeof(one));
        for (char *c = one; *c; c++)
            if (*c == '\n') *c = '|';
    }
    cn_trace(e, "elm", "%s = %s, %d ms", cmd, one, ms);
}

void cn_engine_now(cn_engine *e, cn_now *out)
{
    memset(out, 0, sizeof(*out));
    lock(e);
    int64_t now = now_ms(e);
    const cn_signal *r = e->rpm_sig >= 0 ? &e->profile->signals[e->rpm_sig] : NULL;
    out->state = e->vs;
    out->driving = e->trip.active;
    out->rpm = r && r->valid && now - r->t_ms < cn_hold_ms(e, CN_RATE_FAST) ? r->value : NAN;
    out->odo_km = cn_car_odo_km(e);
    out->odo_wall = out->odo_km > 0 ? e->last_odo_wall : 0;
    out->has_odo = e->odo_sig >= 0 && cn_signal_available(e, e->odo_sig) && e->profile->signals[e->odo_sig].active >= 0;
    out->vbat = e->vbat;
    out->distance_km = e->trip.active ? e->trip.distance_km : 0;
    unlock(e);
}

void cn_engine_want_odometer(cn_engine *e)
{
    lock(e);
    e->slow.odo_now = true;
    unlock(e);
}

void cn_engine_wake(cn_engine *e)
{
    lock(e);
    e->wake_request = true;
    unlock(e);
}

cn_engine *cn_engine_create(const cn_platform *pf, cn_profile_loader loader, void *loader_ctx, const char *device_id,
                            const char *board)
{
    cn_engine *e = calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->pf = *pf;
    e->loader = loader;
    e->loader_ctx = loader_ctx;
    cn_strlcpy(e->device_id, device_id, sizeof(e->device_id));
    cn_strlcpy(e->board, board, sizeof(e->board));
    e->boot_mono = now_ms(e);
    e->vbat = NAN;
    e->vbat_min_off = NAN;
    e->dtc_phase = -1;
    e->st_phase = -1;
    e->ff_phase = -1;
    e->bat_rest_v = NAN;
    e->bat_crank_v = NAN;
    e->bat_off_h = NAN;
    e->rpm_sig = e->speed_sig = e->odo_sig = e->fuel_rate_sig = e->fuel_level_sig = e->mil_sig = -1;
    e->last_ui_ms = -1000000;
    e->slow.group = -1;
    if (e->pf.elm) {
        char *v = pf->kv_load ? pf->kv_load(pf->ctx, "elm_proto") : NULL;
        e->slow.saved_proto = v ? atoi(v) : 0;
        if (e->slow.saved_proto >= CN_ELM_J1850_PWM && e->slow.saved_proto <= CN_ELM_CAN29_250) e->pf.elm->proto = e->slow.saved_proto;
        free(v);
    }
    if (e->pf.elm && !e->pf.elm->tap) {
        e->pf.elm->tap = elm_tap;
        e->pf.elm->tap_ctx = e;
    }
    cn_slow_holds(e);
    cn_config_defaults(&e->cfg);
    char *cfg = pf->kv_load ? pf->kv_load(pf->ctx, "config") : NULL;
    if (cfg) cn_config_from_json(&e->cfg, cfg);
    free(cfg);
    load_state(e);
    if (pf->lost_power && pf->lost_power(pf->ctx)) e->unplugged = true;
    e->odo_here = !e->unplugged && e->last_odo_km > 0;
    cn_link_load_code(e);
    e->fuel_last = NAN;
    char *packs = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, "packs") : NULL;
    e->outbox.wanted = packs && *packs == '1';
    free(packs);
    e->outbox.rev = 1;
    char *fl = e->pf.kv_load ? e->pf.kv_load(e->pf.ctx, "fuel_last") : NULL;
    if (fl && *fl) e->fuel_last = atof(fl);
    free(fl);
    e->boot_count++;
    float v = pf->vbat ? pf->vbat(pf->ctx) : NAN;
    e->has_vbat = !isnan(v);
    cn_trace_apply(e);
    cn_log(e, 'i', "CANary %s on %s (%s), boot %u", CN_FW_VERSION, board, device_id, (unsigned)e->boot_count);
    cn_engine_reload_profile(e);
    if (!e->profile) {
        cn_log(e, 'e', "No usable profile; cannot continue");
        free(e);
        return NULL;
    }
    cn_trips_scan(e);
    cn_report_scan(e);
    save_state(e);
    return e;
}

void cn_engine_destroy(cn_engine *e)
{
    if (!e) return;
    free(e->discover.found);
    if (e->report) {
        free(e->report->arena);
        free(e->report->mem);
        free(e->report);
    }
    for (int i = 0; i < CN_PARTS_KEPT; i++) free(e->parts[i].body);
    if (e->trip.active) cn_trip_end(e, "shutdown");
    cn_outbox_free(e);
    cn_trace_free(e);
    if (e->can_open && e->pf.can_close) e->pf.can_close(e->pf.ctx);
    cn_profile_free(e->profile);
    free(e->vars);
    free(e);
}

void cn_net_update(cn_engine *e, const cn_net_status *st)
{
    lock(e);
    bool was = e->net.connected, was_phone = e->net.connected && e->net.via_phone;
    e->net = *st;
    if (st->connected && !was) {
        e->sync.connected_since_ms = now_ms(e);
        e->sync.did_connect_sync = false;
        /* a new connection starts with a clean slate: what failed on the last one says nothing about this one */
        e->sync.failures = 0;
        e->sync.last_attempt_ms = 0;
    }
    unlock(e);
    if (st->connected && (!was || st->via_phone != was_phone)) {
        if (st->via_phone) cn_log(e, 'i', "Phone app connected over Bluetooth; drives can upload through it");
        else cn_log(e, 'i', "Wi-Fi connected to %s (%s)", st->ssid, st->ip);
    }
    if (!st->connected && was) cn_log(e, 'i', was_phone ? "Phone app disconnected" : "Wi-Fi disconnected");
}

/* ───────────── signals ───────────── */

void cn_signal_update(cn_engine *e, int idx, double value, int64_t now)
{
    cn_signal *s = &e->profile->signals[idx];
    if (isnan(value) || isinf(value)) return;
    if (s->has_range && (value < s->lo || value > s->hi)) return;
    s->value = value;
    s->valid = true;
    s->t_ms = now;
    if (e->trip.active && !s->twin) {
        s->n++;
        s->sum += value;
        if (value < s->vmin) s->vmin = value;
        if (value > s->vmax) s->vmax = value;
    }
    if (s->log && !s->twin) {
        /* A reading that has not changed is written again only often enough to show it is still alive:
         * whoever reads the log holds each value until it goes stale (cn_rate_stale_ms). This roughly
         * halves the size of a recording without losing anything. */
        int stale = cn_hold_ms(e, s->rate);
        int repeat = stale ? stale * 2 / 5 : 60000;
        /* through a dongle readings are few, and when each was taken matters to the checks: all are written */
        bool every = cn_adapter(e) && s->active >= 0 && s->src[s->active].kind != CN_SRC_DEVICE;
        if (!s->logged || every || value != s->log_value || now - s->log_t >= repeat) {
            cn_trip_sample(e, idx, value, now);
            s->logged = true;
            s->log_value = value;
            s->log_t = now;
        }
    }
    if (idx == e->odo_sig && value > 0) {
        e->last_odo_km = value;
        e->last_odo_wall = e->pf.wall_s(e->pf.ctx);
        e->odo_here = true;
        if (e->trip.active && e->trip.odo_start_km <= 0) e->trip.odo_start_km = value;
    }
}

static void build_vars(cn_engine *e, int64_t now)
{
    cn_profile *p = e->profile;
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        int stale = cn_hold_ms(e, s->rate);
        e->vars[i] = (s->valid && (stale == 0 || now - s->t_ms <= stale)) ? s->value : NAN;
    }
}

typedef struct {
    const cn_profile *p;
    int64_t newest;
} newest_ctx;

static void newest_visit(void *ctx, int var)
{
    newest_ctx *c = ctx;
    if (c->p->signals[var].valid && c->p->signals[var].t_ms > c->newest) c->newest = c->p->signals[var].t_ms;
}

/* Calculated signals through a dongle: worked out when something they are made of was read, and as old as that. */
static void update_calculated(cn_engine *e, int64_t now)
{
    cn_profile *p = e->profile;
    build_vars(e, now);
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        if (s->active < 0 || s->src[s->active].kind != CN_SRC_CALC) continue;
        newest_ctx c = {p, -1};
        cn_expr_vars(s->src[s->active].calc, newest_visit, &c);
        if (c.newest >= 0 && s->valid && c.newest <= s->t_ms) continue;
        cn_signal_update(e, i, cn_expr_eval(s->src[s->active].calc, e->vars), now);
        if (s->valid && s->t_ms == now) e->vars[i] = s->value;
    }
    e->slow.news = false;
}

/* Device-side and calculated signals, once a second. */
static void update_derived(cn_engine *e, int64_t now)
{
    cn_profile *p = e->profile;
    build_vars(e, now);
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        if (s->active < 0) continue;
        cn_source *src = &s->src[s->active];
        if (src->kind == CN_SRC_CALC) {
            if (!cn_adapter(e)) cn_signal_update(e, i, cn_expr_eval(src->calc, e->vars), now);
        } else if (src->kind == CN_SRC_DEVICE) {
            if (src->code == CN_DEV_VBAT)
                cn_signal_update(e, i, e->vbat, now);
            else if (src->code == CN_DEV_REST_V && !isnan(e->bat_rest_v))
                cn_signal_update(e, i, e->bat_rest_v, now);
            else if (src->code == CN_DEV_CRANK_V && !isnan(e->bat_crank_v))
                cn_signal_update(e, i, e->bat_crank_v, now);
            else if (src->code == CN_DEV_TRIP_TIME && e->trip.active)
                cn_signal_update(e, i, (now - e->trip.start_mono) / 1000.0, now);
        }
    }
}

int cn_hold_ms(const cn_engine *e, int rate) { return e->slow.hold_ms[rate]; }

/* Through a dongle a reading comes round every few seconds instead of many times a second, so it has to
 * count for longer. How long depends on the dongle; the drive's header says it, and Glovebox judges the
 * recording with the same figures. */
void cn_slow_holds(cn_engine *e)
{
    static const int quick[CN_RATE__N] = {5000, 9000, 40000, 240000, 0}, usual[CN_RATE__N] = {8000, 16000, 60000, 300000, 0},
                     slow[CN_RATE__N] = {12000, 24000, 90000, 360000, 0};
    const int *h = cn_rate_stale_ms;
    if (cn_adapter(e)) {
        float ms = e->pf.elm ? e->pf.elm->ms : 0;
        h = ms <= 0 ? usual : ms < 90 ? quick : ms < 220 ? usual : slow;
    }
    memcpy(e->slow.hold_ms, h, sizeof(e->slow.hold_ms));
}

/* "dongle": what the car is read through, when that is not a CAN controller of our own. */
void cn_json_dongle(cn_engine *e, cn_jw *w)
{
    const cn_elm *d = e->pf.elm;
    if (!d) return;
    cn_jw_key(w, "dongle");
    cn_jw_obj(w);
    cn_jw_kstr(w, "id", d->id);
    cn_jw_kbool(w, "ready", d->started);
    cn_jw_kint(w, "protocol", d->proto);
    cn_jw_kstr(w, "protocol_name", cn_elm_proto_name(d->proto));
    cn_jw_knum(w, "ms", d->paced ? d->ms : NAN, 0);
    cn_jw_kint(w, "requests", d->requests);
    cn_jw_kint(w, "no_data", d->no_data);
    cn_jw_kint(w, "errors", d->errors);
    cn_jw_kint(w, "timeouts", d->timeouts);
    cn_jw_kint(w, "combined", e->slow.batches);
    cn_jw_kint(w, "too_slow", e->slow.skewed);
    cn_jw_end_obj(w);
}

int cn_dtc_severity(const cn_engine *e)
{
    int sev = CN_SEV_OK;
    for (int i = 0; i < e->ndtcs; i++) {
        const cn_dtc *d = &e->dtcs[i];
        int s;
        bool powertrain = true;
        if (d->ecu != 0xFF && e->profile && d->ecu < e->profile->necus) {
            const char *id = e->profile->ecus[d->ecu].id;
            powertrain = !strcmp(id, "engine") || !strcmp(id, "trans") || !strcmp(id, "obd");
        }
        if (d->kind == CN_DTC_PERMANENT)
            s = CN_SEV_ADVISORY;
        else if (!powertrain)
            s = CN_SEV_ADVISORY;
        else if (d->kind == CN_DTC_STORED && e->mil)
            s = CN_SEV_CRITICAL;
        else
            s = CN_SEV_WARNING;
        if (s > sev) sev = s;
    }
    return sev;
}

int cn_worst_severity(const cn_engine *e, int *count_above_ok)
{
    int worst = cn_dtc_severity(e), count = worst > CN_SEV_OK ? 1 : 0;
    for (int i = 0; e->profile && i < e->profile->nmonitors; i++) {
        const cn_monitor *m = &e->profile->monitors[i];
        if (!m->enabled || m->status == CN_SEV_NODATA || m->status == CN_SEV_OK) continue;
        count++;
        if (m->status > worst) worst = m->status;
    }
    if (count_above_ok) *count_above_ok = count;
    return worst;
}

/* ───────────── bus access ───────────── */

static cn_addr addr_for(cn_engine *e, int ecu)
{
    cn_ecu *c = &e->profile->ecus[ecu];
    cn_addr a;
    if (ecu == 0) {
        a = e->obd;
        /* the unit whose support bitmaps were used answers the standard readings */
        if (e->obd_rx) a.rx = e->obd_rx;
        else if (c->rx && c->ext == a.ext) a.rx = c->rx;
    } else {
        a.tx = c->tx;
        a.rx = c->rx;
        a.ext = c->ext;
        a.ea = c->ea;
        a.ta = c->ta;
    }
    return a;
}

static bool open_can(cn_engine *e, int bitrate)
{
    if (e->can_open && e->can_bitrate == bitrate) return true;
    if (e->can_open) {
        e->pf.can_close(e->pf.ctx);
        e->can_open = false;
    }
    if (e->pf.can_open(e->pf.ctx, bitrate) != 0) {
        int64_t now = now_ms(e);
        if (now - e->last_can_open_ms > 60000 || !e->last_can_open_ms) cn_log(e, 'e', "CAN interface failed to start at %d bit/s", bitrate);
        e->last_can_open_ms = now;
        return false;
    }
    e->can_open = true;
    e->can_bitrate = bitrate;
    return true;
}

/* Several control units answer a functional "01 xx": the engine, and on many cars the transmission
 * too, whichever is quicker first. Standard readings are asked of one unit, so its own support bitmaps
 * must decide which exist. On a 2018 Tiguan the transmission answered first, and ignition timing,
 * intake temperature, fuel trims, fuel level and a dozen more were never asked for.
 * The unit wanted is the profile's "obd" unit when it names one, else the engine's standard address. */
static uint32_t obd_wanted_rx(cn_engine *e, bool ext)
{
    const cn_profile *p = e->profile;
    if (p && p->necus > 0 && p->ecus[0].rx && p->ecus[0].ext == ext) return p->ecus[0].rx;
    return ext ? 0x18DAF110u : 0x7E8;
}

static int popcount32(uint32_t v)
{
    int n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

/* From the replies to "01 <pid>", the wanted unit's bitmap, else the fullest one (the engine supports
 * the most standard readings). Returns false when no reply is a bitmap. */
static bool pick_bitmap(const cn_isotp_msg *msgs, int n, uint8_t pid, uint32_t want, uint32_t *bits, uint32_t *from)
{
    int best = -1, best_count = -1;
    for (int i = 0; i < n; i++) {
        const uint8_t *d = msgs[i].data;
        if (msgs[i].len < 6 || d[0] != 0x41 || d[1] != pid) continue;
        uint32_t b = ((uint32_t)d[2] << 24) | ((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 8) | d[5];
        if (want && msgs[i].id == want) {
            best = i;
            break;
        }
        if (popcount32(b) > best_count) {
            best = i;
            best_count = popcount32(b);
        }
    }
    if (best < 0) return false;
    const uint8_t *d = msgs[best].data;
    *bits = ((uint32_t)d[2] << 24) | ((uint32_t)d[3] << 16) | ((uint32_t)d[4] << 8) | d[5];
    *from = msgs[best].id;
    return true;
}

/* Says which units answer standard requests, and which one CANary asks, when that changes. */
static void note_obd_units(cn_engine *e, const cn_isotp_msg *msgs, int n)
{
    uint32_t seen[4];
    int ns = 0;
    for (int i = 0; i < n && ns < 4; i++) {
        if (msgs[i].len < 2 || msgs[i].data[0] != 0x41) continue;
        bool dup = false;
        for (int k = 0; k < ns; k++) dup |= seen[k] == msgs[i].id;
        if (!dup) seen[ns++] = msgs[i].id;
    }
    bool same = ns == e->obd_nseen;
    for (int k = 0; same && k < ns; k++) same = seen[k] == e->obd_seen[k];
    if (same) return;
    memcpy(e->obd_seen, seen, sizeof(seen));
    e->obd_nseen = ns;
    if (ns <= 1) return; /* one unit: nothing to choose, nothing worth saying */
    char list[64] = "";
    size_t o = 0;
    for (int k = 0; k < ns && o < sizeof(list); k++)
        o += (size_t)snprintf(list + o, sizeof(list) - o, "%s%X", k ? ", " : "", (unsigned)seen[k]);
    cn_log(e, 'i', "Standard OBD-II requests answered by %s; readings come from %X", list, (unsigned)e->obd_rx);
}

/* 0 = no answer, 1 = protocol found, -1 = nobody acknowledged (wrong bit rate or bus asleep) */
static int try_protocol(cn_engine *e, int bitrate, bool ext)
{
    if (e->pf.elm) e->can_bitrate = bitrate;
    else if (!open_can(e, bitrate)) return -1;
    static cn_isotp_msg msgs[6]; /* only the vehicle task detects */
    cn_addr a = {.tx = ext ? 0x18DB33F1u : 0x7DF, .rx = 0, .ext = ext};
    uint8_t req[2] = {0x01, 0x00};
    e->bus_tx++;
    int n = cn_isotp_request_multi(&e->pf, &a, req, 2, msgs, 6, 300);
    uint32_t bits = 0, from = 0;
    if (n > 0 && pick_bitmap(msgs, n, 0x00, obd_wanted_rx(e, ext), &bits, &from)) {
        e->bus_rx++;
        e->obd = a;
        e->can_ext = ext;
        e->pid_support[0] = bits;
        e->obd_rx = from;
        note_obd_units(e, msgs, n);
        return 1;
    }
    return n == CN_ERR_BUS ? -1 : 0;
}

static bool detect(cn_engine *e)
{
    cn_profile *p = e->profile;
    if (e->pf.elm) {
        /* the dongle finds the bus itself, older ones included */
        int proto = cn_elm_find_bus(e->pf.elm);
        if (proto <= 0) return false;
        int rate = cn_elm_bitrate(proto);
        if (try_protocol(e, rate ? rate : 500000, cn_elm_is_29bit(proto)) != 1) return false;
        if (proto != e->slow.saved_proto && e->pf.kv_save) { /* next time it need not search, which takes up to 20 seconds */
            char v[16];
            snprintf(v, sizeof(v), "%d", proto);
            e->pf.kv_save(e->pf.ctx, "elm_proto", v);
            e->slow.saved_proto = proto;
        }
        cn_log(e, 'i', "Found through the dongle: %s", cn_elm_proto_name(proto));
        return true;
    }
    int pinned_rate = p->can_bitrate, pinned_bits = p->can_id_bits;
    int rates[2] = {e->can_bitrate ? e->can_bitrate : 500000, 0};
    rates[1] = rates[0] == 500000 ? 250000 : 500000;
    if (e->unplugged) pinned_rate = pinned_bits = 0; /* those are the car's before: this one may speak otherwise */
    if (pinned_rate) {
        rates[0] = pinned_rate;
        rates[1] = 0;
    }
    for (int r = 0; r < 2 && rates[r]; r++) {
        bool first_ext = pinned_bits ? pinned_bits == 29 : e->can_ext;
        int rc = try_protocol(e, rates[r], first_ext);
        if (rc == 1) return true;
        if (rc == 0 && !pinned_bits) {
            /* someone acknowledged at this bit rate, so only the identifier length is in question */
            if (try_protocol(e, rates[r], !first_ext) == 1) return true;
            return false;
        }
        if (rc == 0) return false;
    }
    return false;
}

static void read_pid_support(cn_engine *e)
{
    static cn_isotp_msg msgs[6];
    if (e->unplugged) memset(&e->pid_support[1], 0, sizeof(e->pid_support) - sizeof(e->pid_support[0]));
    for (int i = 1; i < 7; i++) {
        if (!(e->pid_support[i - 1] & 1u)) break; /* bit for PID (i*0x20) */
        uint8_t req[2] = {0x01, (uint8_t)(i * 0x20)};
        e->bus_tx++;
        int n = cn_isotp_request_multi(&e->pf, &e->obd, req, 2, msgs, 6, 300);
        uint32_t bits = 0, from = 0;
        if (n <= 0 || !pick_bitmap(msgs, n, req[1], e->obd_rx, &bits, &from)) break;
        if (e->obd_rx && from != e->obd_rx) break; /* another unit's bitmap describes that unit, not ours */
        e->bus_rx++;
        e->pid_support[i] = bits;
    }
    e->pid_support_known = true;
}

/* ───────────── which car this is ─────────────
 *
 * CANary stays in its car, mostly. When it is moved, nothing may end up with the wrong one: no drive, no odometer
 * reading, no trouble code. So the VIN is read every time the car comes on, every drive carries the one it was
 * recorded with, and what was remembered of the car before is forgotten as soon as another one answers.
 *
 * On the way from one car to the next the device has no power, or the dongle's connection ends. From then on until
 * a car has said its VIN (e->unplugged) this may be another one, and drives and check-ins say so instead of naming
 * the car before. A car that says none stays "not sure"; Glovebox then goes by the odometer and by what it was told. */

#define VIN_TRIES 5
#define VIN_AGAIN_MS 20000

bool cn_vin_ok(const char *vin)
{
    uint64_t seen = 0;
    int distinct = 0;
    for (int i = 0; i < 17; i++) {
        char c = vin[i];
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z')) || c == 'I' || c == 'O' || c == 'Q') return false;
        uint64_t bit = 1ull << (c - '0');
        if (!(seen & bit)) distinct++;
        seen |= bit;
    }
    return !vin[17] && distinct >= 5;
}

const char *cn_car_vin(const cn_engine *e) { return e->unplugged ? "" : e->vin; }
bool cn_car_unsure(const cn_engine *e) { return e->unplugged && e->vin[0]; }
double cn_car_odo_km(const cn_engine *e) { return e->odo_here && !cn_car_unsure(e) ? e->last_odo_km : 0; }

void cn_engine_unplugged(cn_engine *e)
{
    lock(e);
    e->unplugged = true;
    e->odo_here = false;
    e->vin_read = false;
    e->vin_tries = 0;
    e->vin_next_ms = 0;
    unlock(e);
}

/* What the owner set for one car (its profile, whether it is tuned, the odometer's correction) stays with that car. */
static char *car_file(cn_engine *e, const char *vin)
{
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    if (!dir) return NULL;
    cn_buf b;
    cn_buf_init(&b);
    cn_buf_printf(&b, "%s/car-%s.json", dir, vin);
    return cn_buf_take(&b);
}

static void swap_car_settings(cn_engine *e, const char *to)
{
    char *path = car_file(e, e->vin);
    cn_buf b;
    cn_buf_init(&b);
    cn_jw w;
    cn_jw_init(&w, &b);
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "profile", e->cfg.profile);
    cn_jw_kbool(&w, "tuned", e->cfg.tuned);
    cn_jw_knum(&w, "odometer_offset", e->cfg.odo_offset, 1);
    if (!e->cfg.gb_vin[0] || !strcmp(e->cfg.gb_vin, e->vin)) cn_jw_kint(&w, "vehicle_id", e->cfg.gb_vehicle_id);
    cn_jw_end_obj(&w);
    if (path && b.p) cn_write_file(path, b.p, b.len);
    cn_buf_free(&b);
    free(path);
    path = car_file(e, to);
    char *text = path ? cn_read_file(path, NULL) : NULL;
    free(path);
    cJSON *d = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!e->cfg.gb_vin[0]) cn_strlcpy(e->cfg.gb_vin, e->vin, sizeof(e->cfg.gb_vin)); /* the number was the car's before */
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(d, "vehicle_id");
    if (cJSON_IsNumber(id) && id->valuedouble > 0 && id->valuedouble <= 1000000) {
        e->cfg.gb_vehicle_id = (int)id->valuedouble;
        cn_strlcpy(e->cfg.gb_vin, to, sizeof(e->cfg.gb_vin));
    }
    const cJSON *pr = cJSON_GetObjectItemCaseSensitive(d, "profile"), *of = cJSON_GetObjectItemCaseSensitive(d, "odometer_offset");
    cn_strlcpy(e->cfg.profile, cJSON_IsString(pr) && pr->valuestring[0] ? pr->valuestring : "auto", sizeof(e->cfg.profile));
    e->cfg.tuned = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "tuned"));
    e->cfg.odo_offset = cJSON_IsNumber(of) ? of->valuedouble : 0;
    cJSON_Delete(d);
    cn_engine_save_config(e);
}

/* The device sits in another car than before. */
static void other_car(cn_engine *e, const char *vin)
{
    lock(e);
    bool had_one = e->vin[0] != 0;
    if (had_one) swap_car_settings(e, vin);
    cn_strlcpy(e->vin, vin, sizeof(e->vin));
    e->unplugged = false;
    if (e->trip.active) cn_trip_end(e, "another car"); /* the VIN came late: what was recorded so far is this car's */
    e->last_odo_km = 0;
    e->last_odo_wall = 0;
    e->odo_here = false;
    e->sync.last_odo_sent_km = 0;
    e->sync.last_odo_sent_wall = 0;
    e->fuel_last = NAN;
    if (e->pf.kv_save) e->pf.kv_save(e->pf.ctx, "fuel_last", "");
    e->ndtcs = 0;
    e->dtc_sig = 0;
    e->dtc_read_wall = 0;
    e->last_dtc_ms = 0;
    e->codes_cleared_wall = 0;
    e->mil = false;
    memset(&e->frame, 0, sizeof(e->frame));
    e->ff_phase = -1;
    e->nselftests = 0;
    e->selftests_wall = 0;
    e->st_phase = -1;
    e->st_read_this_drive = false;
    e->bat_rest_v = e->bat_crank_v = e->bat_off_h = NAN;
    e->support_logged = 0;
    e->profile_stale = true;
    unlock(e);
    if (had_one) cn_log(e, 'w', "This is another car, VIN %s. Its drives, codes and odometer are kept apart from the one before", vin);
    else cn_log(e, 'i', "VIN %s", vin);
}

/* The car said its VIN. True when that makes it another car than the one remembered. */
static bool take_vin(cn_engine *e, const char *vin)
{
    e->vin_read = true;
    if (!strcmp(e->vin, vin)) {
        if (e->unplugged) {
            lock(e);
            e->unplugged = false;
            e->odo_here = e->last_odo_km > 0;
            unlock(e);
            if (!cn_adapter(e)) cn_log(e, 'i', "CANary had been unplugged; it is still in the same car");
        }
        cn_trip_car(e);
        return false;
    }
    if (!e->vin[0] && !e->unplugged) { /* the same car, which had not said it before */
        lock(e);
        cn_strlcpy(e->vin, vin, sizeof(e->vin));
        unlock(e);
        cn_log(e, 'i', "VIN %s", vin);
        cn_trip_car(e);
        return true;
    }
    other_car(e, vin);
    return true;
}

/* One question for the VIN: the answer of the engine if there is one, else of the first unit that gives one.
 * from: the unit whose word counts. */
static bool ask_vin(cn_engine *e, const cn_addr *a, const uint8_t *req, int rl, char *vin, bool *engine)
{
    static cn_isotp_msg msgs[4]; /* only the vehicle task asks */
    e->bus_tx++;
    int n = cn_isotp_request_multi(&e->pf, a, req, rl, msgs, 4, 400);
    bool got = false;
    *engine = false;
    for (int i = 0; i < n && !*engine; i++) {
        const uint8_t *d = msgs[i].data;
        if (msgs[i].len < 17 + rl || d[0] != req[0] + 0x40 || d[1] != req[1]) continue;
        char one[18];
        memcpy(one, d + msgs[i].len - 17, 17);
        one[17] = 0;
        if (!cn_vin_ok(one)) continue;
        bool from_engine = !e->obd_rx || msgs[i].id == e->obd_rx;
        if (got && !from_engine) continue;
        memcpy(vin, one, sizeof(one));
        got = true;
        *engine = from_engine;
    }
    if (got) e->bus_rx++;
    return got;
}

/* The address requests to the engine alone go to, from the one it answers with. */
static bool engine_addr(const cn_engine *e, cn_addr *a)
{
    uint32_t rx = e->obd_rx;
    memset(a, 0, sizeof(*a));
    a->rx = rx;
    a->ext = e->can_ext;
    if (!e->can_ext && rx >= 0x7E8 && rx <= 0x7EF) a->tx = rx - 8;
    else if (e->can_ext && (rx & 0xFFFFFF00u) == 0x18DAF100u) a->tx = 0x18DA00F1u | ((rx & 0xFFu) << 8);
    else return false;
    return true;
}

/* Reads the VIN from the car. True when the car turned out to be another one. */
static bool read_vin(cn_engine *e)
{
    static const uint8_t obd[2] = {0x09, 0x02}, uds[3] = {0x22, 0xF1, 0x90};
    char vin[18] = "", again[18];
    bool engine = false, same;
    cn_addr alone;
    e->vin_tries++;
    e->vin_next_ms = now_ms(e) + VIN_AGAIN_MS;
    bool got = ask_vin(e, &e->obd, obd, 2, vin, &engine);
    /* the engine's own word counts: a transmission from a scrapyard may still name the car it came from */
    if ((!got || !engine) && engine_addr(e, &alone)) {
        char own[18];
        if (ask_vin(e, &alone, obd, 2, own, &same) || ask_vin(e, &alone, uds, 3, own, &same)) {
            memcpy(vin, own, sizeof(vin));
            got = engine = true;
        }
    }
    if (!got) return false;
    if (e->vin[0] && strcmp(vin, e->vin) != 0) {
        /* Another car is a big thing to say: only when the engine says it, or the device was unplugged, and twice the same. */
        if (!engine && !e->unplugged) return false;
        bool who;
        if (!(ask_vin(e, &e->obd, obd, 2, again, &who) && !strcmp(again, vin)) &&
            !(engine_addr(e, &alone) && (ask_vin(e, &alone, obd, 2, again, &who) || ask_vin(e, &alone, uds, 3, again, &who)) && !strcmp(again, vin)))
            return false;
    }
    return take_vin(e, vin);
}

/* ───────────── trouble codes ───────────── */

static void dtc_add(cn_engine *e, const cn_dtc *d)
{
    for (int i = 0; i < e->ndtc_tmp; i++) {
        cn_dtc *x = &e->dtc_tmp[i];
        if (!strcmp(x->code, d->code) && x->kind == d->kind && x->src == d->src && x->ftb == d->ftb) return;
    }
    if (e->ndtc_tmp < CN_MAX_DTCS) e->dtc_tmp[e->ndtc_tmp++] = *d;
}

/* Every trip log carries the trouble codes present during it. */
static void log_dtc_event(cn_engine *e)
{
    /* the same shape as in a trip summary and a check-in, so every reader handles codes one way */
    cn_buf b;
    cn_buf_init(&b);
    cn_jw w;
    cn_jw_init(&w, &b);
    cn_jw_obj(&w);
    cn_jw_key(&w, "codes");
    cn_json_dtcs(e, &w);
    cn_jw_end_obj(&w);
    if (b.p) cn_trip_event(e, "dtc", b.p);
    cn_buf_free(&b);
    e->trip.dtc_logged = true;
}

/* One step of the sweep per call so live polling keeps flowing in between. */
static void dtc_step(cn_engine *e)
{
    static cn_isotp_msg msgs[4];
    cn_profile *p = e->profile;
    cn_dtc found[16];
    int phase = e->dtc_phase;
    if (phase == 0) e->ndtc_tmp = 0;
    if (phase < 3) {
        static const uint8_t modes[3] = {0x03, 0x07, 0x0A};
        static const uint8_t kinds[3] = {CN_DTC_STORED, CN_DTC_PENDING, CN_DTC_PERMANENT};
        uint8_t req[1] = {modes[phase]};
        e->bus_tx++;
        int n = cn_isotp_request_multi(&e->pf, &e->obd, req, 1, msgs, 4, 300);
        for (int i = 0; i < n; i++) {
            e->bus_rx++;
            int k = cn_dtc_parse_obd(msgs[i].data, msgs[i].len, kinds[phase], msgs[i].id, found, 16);
            for (int j = 0; j < k; j++) dtc_add(e, &found[j]);
        }
        e->dtc_phase++;
        return;
    }
    int ecu = phase - 3 + 1; /* skip ecu 0 (functional) */
    while (ecu < p->necus && !p->ecus[ecu].dtc) ecu++;
    if (ecu < p->necus) {
        cn_addr a = addr_for(e, ecu);
        uint8_t req[3] = {0x19, 0x02, 0x0C}; /* confirmed or pending */
        static uint8_t resp[CN_ISOTP_MAX];
        e->bus_tx++;
        int n = cn_isotp_request(&e->pf, &a, req, 3, resp, sizeof(resp), 300, NULL);
        if (n > 0) {
            e->bus_rx++;
            int k = cn_dtc_parse_uds(resp, n, a.rx, (uint8_t)ecu, found, 16);
            for (int j = 0; j < k; j++) {
                /* the engine ECU reports the same codes through OBD-II modes; keep one copy */
                bool dup = false;
                for (int x = 0; x < e->ndtc_tmp; x++)
                    if (!strcmp(e->dtc_tmp[x].code, found[j].code) && e->dtc_tmp[x].src == found[j].src &&
                        e->dtc_tmp[x].kind == found[j].kind)
                        dup = true;
                if (!dup) dtc_add(e, &found[j]);
            }
        }
        e->dtc_phase = ecu + 3;
        return;
    }
    /* sweep complete */
    uint32_t sig = 2166136261u;
    for (int i = 0; i < e->ndtc_tmp; i++) sig = cn_fnv1a(&e->dtc_tmp[i], offsetof(cn_dtc, ecu), sig);
    lock(e);
    memcpy(e->dtcs, e->dtc_tmp, sizeof(cn_dtc) * (size_t)e->ndtc_tmp);
    e->ndtcs = e->ndtc_tmp;
    e->dtc_read_wall = e->pf.wall_s(e->pf.ctx);
    bool changed = sig != e->dtc_sig;
    e->dtc_sig = sig;
    unlock(e);
    e->dtc_phase = -1;
    e->last_dtc_ms = now_ms(e);
    for (int i = 0; i < e->ndtcs; i++)
        if (e->dtcs[i].kind == CN_DTC_STORED && e->dtcs[i].ecu == 0xFF && strcmp(e->frame.code, e->dtcs[i].code) != 0 && e->ff_phase < 0) {
            e->ff_phase = 0; /* read the conditions saved with it */
            break;
        }
    if (changed) {
        cn_buf b;
        cn_buf_init(&b);
        for (int i = 0; i < e->ndtcs; i++) cn_buf_printf(&b, "%s%s", i ? " " : "", e->dtcs[i].code);
        cn_log(e, e->ndtcs ? 'w' : 'i', e->ndtcs ? "Trouble codes: %s" : "No trouble codes%s", e->ndtcs ? b.p : "");
        cn_buf_free(&b);
    }
    if (e->trip.active && (changed || !e->trip.dtc_logged)) log_dtc_event(e);
}

/* ───────────── polling ───────────── */

static int choose_request(cn_engine *e, int64_t now, bool heartbeat_only)
{
    cn_profile *p = e->profile;
    if (heartbeat_only) {
        if (e->rpm_sig < 0) return -1;
        cn_signal *s = &p->signals[e->rpm_sig];
        if (s->active < 0 || s->src[s->active].req < 0) return -1;
        int ri = s->src[s->active].req;
        return now >= p->requests[ri].next_ms ? ri : -1;
    }
    e->pick_count++;
    int best = -1, probe = -1;
    int64_t best_late = -1;
    bool ext_ok = now - e->last_ext_ms >= EXT_GAP_MS;
    for (int i = 0; i < p->nrequests; i++) {
        cn_request *r = &p->requests[i];
        if (!r->needed || now < r->next_ms) continue;
        if (r->ext && !ext_ok) continue; /* readings no check uses share a small part of the bus */
        if (r->sup == CN_SUP_UNKNOWN) {
            if (probe < 0) probe = i;
            continue;
        }
        if (r->rate == CN_RATE_FAST) continue;
        int64_t late = now - r->next_ms;
        if (late > best_late) {
            best_late = late;
            best = i;
        }
    }
    /* probes take every third slot so live data keeps flowing while a new car is being learned */
    if (probe >= 0 && (e->pick_count % 3 == 0 || best < 0)) return probe;
    if (best >= 0) return best;
    for (int k = 1; k <= p->nrequests; k++) {
        int i = (e->rr_cursor + k) % p->nrequests;
        cn_request *r = &p->requests[i];
        if (r->needed && r->sup == CN_SUP_OK && r->rate == CN_RATE_FAST) {
            e->rr_cursor = i;
            return i;
        }
    }
    return probe;
}

/* Two readings decoded the same way from the same part of the same reply are the same figure. */
static bool same_decoding(const cn_source *a, const cn_source *b)
{
    if (a->bit != b->bit || a->len != b->len || a->sign != b->sign || a->lsb != b->lsb) return false;
    double sa = a->mul / a->div, sb = b->mul / b->div;
    return fabs(sa - sb) <= 1e-12 * fmax(fabs(sa), fabs(sb)) && fabs(a->add - b->add) <= 1e-9;
}

static void decode(cn_engine *e, int ri, const uint8_t *resp, int len, int64_t now)
{
    cn_profile *p = e->profile;
    cn_request *r = &p->requests[ri];
    int skip = r->mode == 0x22 ? 3 : 2;
    if (len < skip) return;
    int done[8], ndone = 0; /* readings already taken from this reply */
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        if (s->active < 0) continue;
        cn_source *src = &s->src[s->active];
        if (src->req != ri) continue;
        if (s->extended && !s->twin) {
            for (int k = 0; k < ndone; k++)
                if (same_decoding(src, &p->signals[done[k]].src[p->signals[done[k]].active])) s->twin = true;
        }
        if (ndone < 8) done[ndone++] = i;
        double raw;
        if (!cn_extract_bits(resp + skip, len - skip, src->bit, src->len, src->sign, src->lsb, &raw)) continue;
        if (!src->full && cn_raw_unavailable(raw, src->len, src->sign)) continue; /* the unit's "no value" marker */
        double v = raw * src->mul / src->div + src->add;
        /* colder than any car can be: a raw 0 read through a kelvin offset (-273 °C), not a temperature */
        if (v < -70 && !strcmp(s->unit, "\xC2\xB0" "C")) continue;
        if (src->has_range && (v < src->lo || v > src->hi)) {
            /* A source that answers with values its range rules out is another encoding of the
             * reading (or another reading): after three such replies, before it ever gave a good
             * one, try the next source instead. */
            if (s->n == 0 && ++src->bad >= 3) {
                src->rejected = true;
                cn_log(e, 'i', "%s: source %d answers outside its range; trying the next one", s->name, s->active + 1);
                recompute_needed(e);
            }
            continue;
        }
        if (e->slow.group >= 0 && r->group == e->slow.group) {
            /* compared with others of its group: they count together, once all are in */
            if (e->slow.nvals < (int)(sizeof(e->slow.vals) / sizeof(e->slow.vals[0]))) {
                e->slow.vals[e->slow.nvals].sig = (int16_t)i;
                e->slow.vals[e->slow.nvals++].v = v;
            }
            continue;
        }
        cn_signal_update(e, i, v, now);
        e->slow.news = true;
    }
}

/* What came back for one request: the reading, or what its silence says about it. */
static void take_answer(cn_engine *e, int ri, const uint8_t *req, int rl, const uint8_t *resp, int n, int64_t now, bool heartbeat_only)
{
    cn_request *r = &e->profile->requests[ri];
    bool was_unknown = r->sup == CN_SUP_UNKNOWN;
    int period = cn_rate_period_ms[r->rate];
    lock(e);
    bool echo_ok = n > rl - 1 && (r->mode == 0x22 ? (resp[1] == req[1] && resp[2] == req[2]) : resp[1] == req[1]);
    if (n > 0 && echo_ok) {
        e->bus_rx++;
        e->last_response_ms = now;
        e->consecutive_timeouts = 0;
        r->fails = 0;
        r->ok_count++;
        r->last_ok_ms = now;
        r->last_err = 0;
        if (cn_adapter(e)) {
            int skip = r->mode == 0x22 ? 3 : 2, dl = n - skip;
            r->dlen = dl < 1 || dl > 254 || (r->dlen && r->dlen != dl) ? 255 : (uint8_t)dl;
        }
        if (was_unknown) {
            r->sup = CN_SUP_OK;
            e->support_dirty = true;
            recompute_needed(e);
        }
        decode(e, ri, resp, n, now);
        r->next_ms = heartbeat_only ? now + 2000 : period < 0 ? INT64_MAX : now + period;
    } else {
        r->err_count++;
        r->last_err = (int16_t)(n > 0 ? CN_ERR_PROTO : n);
        bool alive = now - e->last_response_ms < (cn_adapter(e) ? 6000 : 1500);
        if (CN_IS_NRC(n)) {
            int nrc = CN_NRC_OF(n);
            e->last_response_ms = now; /* a refusal still proves the control unit is awake */
            e->consecutive_timeouts = 0;
            bool hard = nrc == 0x31 || nrc == 0x11 || nrc == 0x12 || nrc == 0x13 || nrc == 0x33 || nrc == 0x7F || nrc == 0x7E;
            r->fails++;
            if ((was_unknown && (hard || r->fails >= 4)) || r->fails >= 10) {
                r->sup = CN_SUP_NO;
                e->support_dirty = true;
                recompute_needed(e);
            }
        } else if (n == CN_ERR_BUS) {
            e->bus_err++;
            e->consecutive_timeouts++;
        } else {
            if (!was_unknown || r->ecu == 0) e->consecutive_timeouts++;
            if (was_unknown && alive) {
                /* the car is talking but this request is ignored: not supported */
                if (++r->fails >= 2) {
                    r->sup = CN_SUP_NO;
                    e->support_dirty = true;
                    recompute_needed(e);
                }
            } else if (!was_unknown && alive && ++r->fails >= 25) {
                r->sup = CN_SUP_NO; /* answered once, then went quiet for good */
                recompute_needed(e);
            }
        }
        r->next_ms = now + (was_unknown ? 1500 : heartbeat_only ? 2000 : period > 0 ? period : 250);
    }
    unlock(e);
}

static int build_request(const cn_request *r, uint8_t *req)
{
    if (r->mode == 0x22) {
        req[0] = 0x22;
        req[1] = (uint8_t)(r->code >> 8);
        req[2] = (uint8_t)r->code;
        return 3;
    }
    req[0] = r->mode;
    req[1] = (uint8_t)r->code;
    return 2;
}

static void ask_one(cn_engine *e, int ri, bool heartbeat_only)
{
    cn_request *r = &e->profile->requests[ri];
    cn_addr a = addr_for(e, r->ecu);
    uint8_t req[3], resp[128];
    int rl = build_request(r, req);
    e->bus_tx++;
    int n = cn_isotp_request(&e->pf, &a, req, rl, resp, sizeof(resp), r->sup == CN_SUP_UNKNOWN ? PROBE_TIMEOUT_MS : REQ_TIMEOUT_MS, NULL);
    take_answer(e, ri, req, rl, resp, n, now_ms(e), heartbeat_only);
}

/* ───────────── polling through a dongle ─────────────
 *
 * A dongle brings 3 to 20 answers a second, not a hundred. Three things make that enough for the checks:
 *   - Everything has its turn: what is latest for its own pace goes first, so quick readings are not
 *     pushed aside by slower ones that are always overdue.
 *   - Several readings go into one request where the control unit answers that (up to 6 standard ones, 3
 *     manufacturer ones). It is tried once their lengths are known, and dropped for a unit that refuses.
 *   - Readings that a check compares (boost wanted and boost delivered, one cylinder with the others) are
 *     read one right after the other and count from the same moment. Taken seconds apart, a car that is
 *     merely accelerating looks like one with a boost leak. If they take too long, they are thrown away. */

#define SKEW_MAX_MS 500 /* host/tests: a healthy car gets no finding from any dongle, however slow; at 1500 it did */
#define SKEW_GIVE_UP 12
#define BATCH_MAX 6
#define GROUP_MAX 14
static const int k_slow_period[CN_RATE__N] = {1500, 6000, 25000, 90000, 1};

typedef struct {
    cn_engine *e;
    int16_t *parent;
    int first, depth;
} group_ctx;

static int group_root(int16_t *parent, int i)
{
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
}

static void group_visit(void *ctx, int var)
{
    group_ctx *g = ctx;
    cn_signal *s = &g->e->profile->signals[var];
    if (s->active < 0 || g->depth > 4) return;
    cn_source *src = &s->src[s->active];
    if (src->kind == CN_SRC_CALC) {
        g->depth++;
        cn_expr_vars(src->calc, group_visit, g);
        g->depth--;
        return;
    }
    if (src->req < 0 || g->e->profile->requests[src->req].rate > CN_RATE_MED) return;
    if (g->first < 0) {
        g->first = src->req;
        return;
    }
    int a = group_root(g->parent, g->first), b = group_root(g->parent, src->req);
    if (a != b) g->parent[b] = (int16_t)a;
}

/* Which requests have to be read together: those that end up in the same check's value. */
static void build_groups(cn_engine *e)
{
    cn_profile *p = e->profile;
    e->slow.groups_stale = false;
    e->slow.group = -1;
    e->slow.nvals = 0;
    int16_t *parent = malloc(sizeof(int16_t) * 2 * (size_t)(p->nrequests ? p->nrequests : 1));
    if (!parent) return;
    int16_t *count = parent + p->nrequests;
    for (int i = 0; i < p->nrequests; i++) {
        parent[i] = (int16_t)i;
        count[i] = 0;
    }
    for (int i = 0; i < p->nmonitors; i++) {
        cn_monitor *m = &p->monitors[i];
        if (!m->enabled || m->unavailable || !m->value) continue;
        group_ctx g = {e, parent, -1, 0};
        cn_expr_vars(m->value, group_visit, &g);
    }
    for (int i = 0; i < p->nrequests; i++) count[group_root(parent, i)]++;
    for (int i = 0; i < p->nrequests; i++) {
        int root = group_root(parent, i);
        p->requests[i].group = count[root] > 1 && count[root] <= GROUP_MAX ? (int16_t)root : -1;
        p->requests[i].round = 0;
        p->requests[i].odo = false;
    }
    free(parent);
    if (e->odo_sig >= 0 && p->signals[e->odo_sig].active >= 0) {
        int ri = p->signals[e->odo_sig].src[p->signals[e->odo_sig].active].req;
        if (ri >= 0) p->requests[ri].odo = true;
    }
}

/* The address a control unit's requests go to: standard and manufacturer readings of the engine share one. */
static uint32_t unit_tx(cn_engine *e, int ecu)
{
    cn_addr a = addr_for(e, ecu);
    if (ecu == 0 && a.rx) return a.ext ? 0x18DA00F1u | (a.rx & 0xFF) << 8 : a.rx - 8;
    return a.tx | (uint32_t)a.ta << 12;
}

static double lateness(const cn_request *r, int64_t now)
{
    if (r->rate == CN_RATE_ONCE) return r->ok_count ? 0 : 1.5;
    if (!r->last_ok_ms || !r->next_ms) return 3; /* never read, or wanted now (the drive begins or the engine has stopped) */
    return (double)(now - r->last_ok_ms) / k_slow_period[r->rate];
}

static int no_batch_bit(const cn_request *r) { return r->mode == 0x22 ? r->ecu % 15 : 15; }
static uint8_t *batch_fails(cn_engine *e, const cn_request *r) { return &e->slow.batch_fails[r->mode == 0x22 ? r->ecu : CN_MAX_ECUS]; }

static bool can_batch(cn_engine *e, const cn_request *r)
{
    return (r->mode == 0x01 || r->mode == 0x22) && r->sup == CN_SUP_OK && r->dlen && r->dlen <= 24 && !(e->slow.no_batch >> no_batch_bit(r) & 1);
}

/* Several readings of one unit in one request. What it leaves out is asked for on its own. */
static void ask_batch(cn_engine *e, const int *idx, int k)
{
    cn_profile *p = e->profile;
    if (k == 1) {
        ask_one(e, idx[0], false);
        return;
    }
    cn_request *r0 = &p->requests[idx[0]];
    const int w = r0->mode == 0x22 ? 2 : 1;
    cn_addr a = addr_for(e, r0->ecu);
    uint8_t req[8], resp[160];
    int rl = 0;
    req[rl++] = r0->mode;
    for (int i = 0; i < k; i++) {
        uint16_t code = p->requests[idx[i]].code;
        if (w == 2) req[rl++] = (uint8_t)(code >> 8);
        req[rl++] = (uint8_t)code;
    }
    e->bus_tx++;
    int n = cn_isotp_request(&e->pf, &a, req, rl, resp, sizeof(resp), REQ_TIMEOUT_MS, NULL);
    int64_t now = now_ms(e);
    bool taken[BATCH_MAX] = {false};
    int got = 0;
    for (int pos = 1; n > 0 && pos + w < n;) {
        uint16_t code = w == 2 ? (uint16_t)(resp[pos] << 8 | resp[pos + 1]) : resp[pos];
        int i = 0;
        while (i < k && (taken[i] || p->requests[idx[i]].code != code)) i++;
        if (i == k) break;
        int dl = p->requests[idx[i]].dlen;
        if (pos + w + dl > n) break;
        uint8_t one[32], ask[3];
        one[0] = r0->mode + 0x40;
        memcpy(one + 1, resp + pos, (size_t)(w + dl));
        take_answer(e, idx[i], ask, build_request(&p->requests[idx[i]], ask), one, 1 + w + dl, now, false);
        taken[i] = true;
        got++;
        pos += w + dl;
    }
    uint8_t *fails = batch_fails(e, r0);
    if (got == k) {
        *fails = 0;
        e->slow.batches++;
        return;
    }
    if (n == CN_ERR_BUS) { /* the connection or the car, not the request */
        e->bus_err++;
        e->consecutive_timeouts++;
        return;
    }
    int first = 0;
    while (taken[first]) first++;
    if (n == CN_ERR_TIMEOUT) { /* does it ignore such requests, or has the car gone to sleep? */
        int64_t heard = e->last_response_ms;
        ask_one(e, idx[first], false);
        if (e->last_response_ms == heard) return;
        taken[first] = true;
    }
    if (++*fails >= 3) {
        e->slow.no_batch |= (uint16_t)(1u << no_batch_bit(r0));
        cn_log(e, 'i', "%s answers one %s at a time", r0->mode == 0x22 ? p->ecus[r0->ecu].name : "The engine", r0->mode == 0x22 ? "identifier" : "standard reading");
    }
    for (int i = 0; i < k; i++)
        if (!taken[i]) ask_one(e, idx[i], false);
}

static int batch_limit(cn_engine *e, const cn_request *r)
{
    if (r->mode == 0x01) return cn_elm_is_can(e->pf.elm ? e->pf.elm->proto : CN_ELM_CAN11_500) ? BATCH_MAX : 1;
    return addr_for(e, r->ecu).ea ? 2 : 3;
}

/* The next part of the group being read; at its end, all of its values at once. */
static void group_step(cn_engine *e)
{
    cn_profile *p = e->profile;
    int idx[BATCH_MAX], k = 0, limit = 1;
    for (int i = 0; i < p->nrequests && k < limit; i++) {
        cn_request *r = &p->requests[i];
        if (r->group != e->slow.group || !r->needed || r->sup != CN_SUP_OK || r->round == e->slow.round) continue;
        if (k == 0) {
            limit = can_batch(e, r) ? batch_limit(e, r) : 1;
        } else if (r->ecu != p->requests[idx[0]].ecu || r->mode != p->requests[idx[0]].mode || !can_batch(e, r)) {
            continue;
        }
        r->round = e->slow.round;
        idx[k++] = i;
    }
    if (k) {
        e->slow.last_tx = unit_tx(e, p->requests[idx[0]].ecu);
        int64_t before = now_ms(e);
        ask_batch(e, idx, k);
        if (!e->slow.t0) e->slow.t0 = before + (now_ms(e) - before) / 2;
        return;
    }
    int64_t now = now_ms(e);
    lock(e);
    bool whole = true; /* one that did not answer leaves the others nothing to be compared with */
    for (int i = 0; i < p->nrequests && whole; i++) {
        cn_request *r = &p->requests[i];
        if (r->group == e->slow.group && r->needed && r->sup == CN_SUP_OK && r->last_ok_ms < e->slow.started) whole = false;
    }
    if (whole && e->slow.nvals && now - e->slow.t0 > SKEW_MAX_MS) {
        e->slow.skewed++;
        cn_request *root = &p->requests[e->slow.group];
        if (root->skews < 255) root->skews++;
        if (e->slow.skewed == 20) cn_log(e, 'w', "This dongle is too slow for readings that are compared with each other; some checks go without");
    } else if (whole) {
        p->requests[e->slow.group].skews = 0;
        for (int i = 0; i < e->slow.nvals; i++) cn_signal_update(e, e->slow.vals[i].sig, e->slow.vals[i].v, now);
        e->slow.news = true;
    }
    e->slow.nvals = 0;
    e->slow.group = -1;
    unlock(e);
}

static void slow_poll(cn_engine *e, int64_t now)
{
    cn_profile *p = e->profile;
    if (e->slow.groups_stale && e->slow.group < 0) build_groups(e);
    if (e->slow.group >= 0) {
        group_step(e);
        return;
    }
    if (e->slow.odo_now) {
        /* the engine has just stopped and the car goes to sleep in a moment: the drive's last odometer reading first */
        e->slow.odo_now = false;
        cn_source *o = e->odo_sig >= 0 && p->signals[e->odo_sig].active >= 0 ? &p->signals[e->odo_sig].src[p->signals[e->odo_sig].active] : NULL;
        if (o && o->req >= 0) {
            ask_one(e, o->req, false);
            return;
        }
    }
    int best = -1, unknown = -1;
    double best_score = 0;
    e->pick_count++;
    for (int i = 0; i < p->nrequests; i++) {
        cn_request *r = &p->requests[i];
        if (!r->needed || r->ext || r->sup == CN_SUP_NO) continue;
        bool near = unit_tx(e, r->ecu) == e->slow.last_tx;
        if (r->sup == CN_SUP_UNKNOWN) {
            if (now >= r->next_ms && (unknown < 0 || (near && unit_tx(e, p->requests[unknown].ecu) != e->slow.last_tx))) unknown = i;
            continue;
        }
        double late = lateness(r, now);
        if (r->group >= 0 && p->requests[r->group].skews > SKEW_GIVE_UP) late *= 0.05; /* never quick enough: now and then is plenty */
        if (r->odo) late *= 2.5; /* the car may go to sleep without a word: the last reading should be a recent one */
        if (late < (r->rate == CN_RATE_FAST ? 0.3 : 0.6)) continue;
        if (!r->last_err && now < r->next_ms && r->rate == CN_RATE_ONCE) continue;
        if (r->last_err && now < r->next_ms) continue;
        if (near && e->slow.run < 16) late += 1; /* turning to another unit costs several commands */
        if (late > best_score) {
            best_score = late;
            best = i;
        }
    }
    if (unknown >= 0 && (best < 0 || e->pick_count % 2 == 0)) {
        /* what a new car answers is found out in between, so the drive's first minutes are not lost to it */
        uint32_t tx = unit_tx(e, p->requests[unknown].ecu);
        e->slow.run = tx == e->slow.last_tx ? e->slow.run + 1 : 0;
        e->slow.last_tx = tx;
        ask_one(e, unknown, false);
        return;
    }
    if (best < 0) {
        e->pf.delay_ms(e->pf.ctx, 50);
        return;
    }
    cn_request *r = &p->requests[best];
    uint32_t tx = unit_tx(e, r->ecu);
    e->slow.run = tx == e->slow.last_tx ? e->slow.run + 1 : 0;
    e->slow.last_tx = tx;
    if (r->group >= 0) {
        e->slow.group = r->group;
        e->slow.round++;
        e->slow.started = now;
        e->slow.t0 = 0;
        e->slow.nvals = 0;
        group_step(e);
        return;
    }
    int idx[BATCH_MAX] = {best}, k = 1, limit = can_batch(e, r) ? batch_limit(e, r) : 1, bytes = r->dlen;
    for (int i = 0; i < p->nrequests && k < limit; i++) {
        cn_request *q = &p->requests[i];
        if (i == best || q->ecu != r->ecu || q->mode != r->mode || q->group >= 0 || !q->needed || q->ext || !can_batch(e, q)) continue;
        if (lateness(q, now) < (q->rate == CN_RATE_FAST ? 0.3 : 0.5) || (q->rate == CN_RATE_ONCE && q->ok_count) || bytes + q->dlen > 110) continue;
        bytes += q->dlen;
        idx[k++] = i;
    }
    ask_batch(e, idx, k);
}

static void poll_one(cn_engine *e, int64_t now, bool heartbeat_only)
{
    if (cn_adapter(e) && !heartbeat_only) {
        slow_poll(e, now);
        if (e->slow.news && e->slow.group < 0) {
            lock(e);
            update_calculated(e, now_ms(e));
            unlock(e);
        }
        return;
    }
    int ri = choose_request(e, now, heartbeat_only);
    if (ri < 0) {
        e->pf.delay_ms(e->pf.ctx, heartbeat_only ? 100 : 20);
        return;
    }
    if (e->profile->requests[ri].ext) e->last_ext_ms = now;
    ask_one(e, ri, heartbeat_only);
}

static void run_adhoc(cn_engine *e)
{
    cn_adhoc req;
    lock(e);
    req = e->adhoc;
    unlock(e);
    int64_t t0 = now_ms(e);
    int result = CN_ERR_BUS;
    uint32_t id = 0;
    static uint8_t resp[256];
    if (e->pf.elm || e->can_open || open_can(e, e->can_bitrate ? e->can_bitrate : 500000)) {
        if (req.any_rx) {
            /* the reply address is not known: the first answer to this request from any diagnostic address */
            result = cn_request_any(e, &req.addr, req.req, req.req_len, resp, sizeof(resp), 1000, &id);
        } else {
            e->bus_tx++;
            result = cn_isotp_request(&e->pf, &req.addr, req.req, req.req_len, resp, sizeof(resp), 1000, &id);
        }
    }
    lock(e);
    e->adhoc.result = result;
    e->adhoc.resp_id = id;
    if (result > 0) memcpy(e->adhoc.resp, resp, (size_t)result);
    e->adhoc.elapsed_ms = (int)(now_ms(e) - t0);
    e->adhoc.pending = false;
    e->adhoc.done = true;
    if (result > 0 || CN_IS_NRC(result)) e->last_response_ms = now_ms(e);
    unlock(e);
}

static void set_state(cn_engine *e, int vs)
{
    if (e->vs == vs) return;
    cn_trace(e, "car", "%s -> %s after %llds, battery %.2f V", cn_vs_name(e->vs), cn_vs_name(vs), (long long)((now_ms(e) - e->vs_since_ms) / 1000), (double)e->vbat);
    e->vs = vs;
    e->vs_since_ms = now_ms(e);
}

static void go_off(cn_engine *e, const char *why)
{
    if (e->trip.active) cn_trip_end(e, why);
    if (e->report && e->report->running) cn_report_stop(e, "The car stopped answering (ignition switched off?).");
    int64_t now = now_ms(e);
    lock(e);
    set_state(e, CN_VS_OFF);
    e->off_since_ms = now;
    e->vbat_min_off = e->vbat;
    e->wake_armed = isnan(e->vbat) || e->vbat < e->cfg.wake_voltage - 0.15;
    e->consecutive_timeouts = 0;
    e->dtc_phase = -1;
    e->heartbeat_logged = false;
    /* stale readings must not look live in the UI */
    for (int i = 0; e->profile && i < e->profile->nsignals; i++) {
        cn_source *src = e->profile->signals[i].active >= 0 ? &e->profile->signals[i].src[e->profile->signals[i].active] : NULL;
        if (src && (src->kind == CN_SRC_OBD || src->kind == CN_SRC_UDS)) e->profile->signals[i].valid = false;
    }
    unlock(e);
    if (e->support_dirty) {
        save_support(e);
        e->support_dirty = false;
    }
    save_state(e);
    cn_log(e, 'i', "Vehicle is off (%s); no more requests until the engine runs again", why);
}

bool cn_power_should_wake(const cn_config *cfg, float vbat, float vbat_min_asleep)
{
    if (isnan(vbat)) return false;
    if (!isnan(vbat_min_asleep)) {
        if (vbat >= cfg->wake_voltage && vbat_min_asleep < cfg->wake_voltage - 0.15) return true;
        if (vbat >= vbat_min_asleep + 0.6 && vbat > 12.9) return true; /* alternator came on */
        return false;
    }
    return vbat >= cfg->wake_voltage;
}

bool cn_power_can_sleep(cn_engine *e, char *why, size_t why_len)
{
    int64_t now = now_ms(e);
    const char *reason = NULL;
    bool ok = false;
    lock(e);
    int64_t off_for = now - e->off_since_ms;
    if (!e->cfg.sleep_enabled)
        reason = "sleep is turned off";
    else if (!e->has_vbat || isnan(e->vbat))
        reason = "this board cannot measure battery voltage";
    else if (e->vbat < 6.0)
        reason = "running from USB power";
    else if (e->vs != CN_VS_OFF)
        reason = "vehicle is awake";
    else if (now < e->busy_until_ms)
        reason = e->busy_why[0] ? e->busy_why : "busy";
    else if (off_for < 30000)
        reason = "vehicle just turned off";
    else if (e->vbat < 11.6) {
        reason = "battery is low";
        ok = true;
    } else if (off_for < (int64_t)e->cfg.sleep_delay_s * 1000)
        reason = "waiting before sleep";
    else if (e->outbox.live && !e->trip.active && off_for < (int64_t)e->cfg.sleep_delay_s * 1000 + 3 * 60 * 1000)
        reason = "getting the last drive ready";
    else if (e->outbox.phones > 0 && cn_outbox_waiting(e) > 0 && off_for < (int64_t)e->cfg.sleep_delay_s * 1000 + 15 * 60 * 1000)
        reason = "a phone is collecting drives";
    else if ((e->sync.busy || (e->sync.pending_trips > 0 && e->net.connected)) &&
             off_for < (int64_t)e->cfg.sleep_delay_s * 1000 + 15 * 60 * 1000)
        reason = "upload in progress";
    else if (now - e->last_ui_ms < 3 * 60 * 1000 && off_for < 60 * 60 * 1000)
        reason = "web interface in use";
    else {
        reason = "vehicle off";
        ok = true;
    }
    unlock(e);
    if (why && why_len) cn_strlcpy(why, reason, why_len);
    return ok;
}

static void periodic(cn_engine *e, int64_t now)
{
    cn_profile *p = e->profile;
    /* battery voltage and derived signals: 1 Hz */
    if (now - e->last_derived_ms >= 1000) {
        e->last_derived_ms = now;
        float v = e->pf.vbat ? e->pf.vbat(e->pf.ctx) : NAN;
        lock(e);
        e->vbat = v;
        e->vbat_ms = now;
        if (!isnan(v) && !e->has_vbat) { /* a dongle measures it only once it is connected */
            e->has_vbat = true;
            recompute_needed(e);
        }
        if (e->vs == CN_VS_OFF && !isnan(v)) {
            if (isnan(e->vbat_min_off) || v < e->vbat_min_off) e->vbat_min_off = v;
            if (v < e->cfg.wake_voltage - 0.15) e->wake_armed = true;
        }
        update_derived(e, now);
        if (e->mil_sig >= 0 && p->signals[e->mil_sig].valid) e->mil = p->signals[e->mil_sig].value > 0;
        /* Recent history for the live view: every signal on the same clock, so all the small charts
         * cover the same few minutes whatever their polling rate. A signal that goes quiet starts over. */
        if (now - e->last_hist_ms >= CN_HIST_STEP_MS) {
            e->last_hist_ms = now;
            for (int i = 0; i < p->nsignals; i++) {
                cn_signal *s = &p->signals[i];
                int stale = cn_hold_ms(e, s->rate);
                if (!s->valid || (stale && now - s->t_ms > stale)) {
                    s->hist_n = 0;
                    continue;
                }
                s->hist[s->hist_head] = (float)s->value;
                s->hist_head = (uint8_t)((s->hist_head + 1) % CN_HIST);
                if (s->hist_n < CN_HIST) s->hist_n++;
            }
        }
        unlock(e);
        /* powered over USB: it is out of the socket, and may go into another car's next */
        if (!cn_adapter(e) && v < 6.0f && !e->unplugged) cn_engine_unplugged(e);
    }
    /* trip tick: 2 Hz */
    cn_trip *t = &e->trip;
    if (t->active && now - t->last_tick_ms >= TICK_MS) {
        double dt = (now - t->last_tick_ms) / 1000.0;
        t->last_tick_ms = now;
        lock(e);
        build_vars(e, now);
        double tt = (now - t->start_mono) / 1000.0;
        p->slow = cn_adapter(e);
        p->tick_ms = now;
        cn_monitors_tick(p, e->vars, tt, dt);
        if (e->speed_sig >= 0 && !isnan(e->vars[e->speed_sig])) {
            double sp = e->vars[e->speed_sig];
            t->distance_km += sp * dt / 3600.0;
            if (sp > t->max_speed) t->max_speed = sp;
        }
        if (e->fuel_rate_sig >= 0 && !isnan(e->vars[e->fuel_rate_sig])) t->fuel_l += e->vars[e->fuel_rate_sig] * dt / 3600.0;
        fuel_watch(e, t);
        if (now - e->last_eval_ms >= 5000) {
            e->last_eval_ms = now;
            cn_monitors_evaluate(p, tt);
        }
        unlock(e);
    }
    if (now - e->last_retention_ms > 30 * 60 * 1000 || !e->last_retention_ms) {
        e->last_retention_ms = now ? now : 1;
        cn_trips_retention(e);
    }
    if (now - e->last_state_save_ms > 10 * 60 * 1000) save_state(e);
}

/* Fill-up detection: the first fuel level of a drive against the last one of the drive before.
 * A rise of 15 points or more means the tank was filled while parked. The drive gets a "fillup"
 * event, which Glovebox turns into a reminder to add the fuel record. */
#define FILLUP_RISE 15.0
static void fuel_watch(cn_engine *e, cn_trip *t)
{
    if (e->fuel_level_sig < 0) return;
    double fl = e->vars[e->fuel_level_sig];
    if (isnan(fl) || fl < 0 || fl > 100) return;
    t->fuel_now = fl;
    if (t->fuel_checked) return;
    if (cn_car_unsure(e)) { /* compared with another car's tank it would look like a fill-up */
        t->fuel_checked = e->vin_tries >= VIN_TRIES;
        return;
    }
    t->fuel_checked = true;
    if (!isnan(e->fuel_last) && fl - e->fuel_last >= FILLUP_RISE) {
        char json[120];
        snprintf(json, sizeof(json), "{\"from\":%.0f,\"to\":%.0f,\"odo_km\":%.1f}", e->fuel_last, fl, e->last_odo_km);
        cn_trip_event(e, "fillup", json);
        cn_log(e, 'i', "Fill-up: fuel %.0f%% -> %.0f%%", e->fuel_last, fl);
    }
}

void cn_vehicle_step(cn_engine *e)
{
    int64_t now = now_ms(e);
    cn_profile *p = e->profile;
    periodic(e, now);
    if (e->profile_change_pending) {
        e->profile_change_pending = false;
        cn_engine_reload_profile(e);
        p = e->profile;
        if (e->vs == CN_VS_RUN || e->vs == CN_VS_KOEO) set_state(e, CN_VS_IDENT);
        return;
    }
    if (e->adhoc.pending) {
        run_adhoc(e);
        return;
    }
    switch (e->vs) {
    case CN_VS_INIT:
        set_state(e, CN_VS_DETECT);
        break;

    case CN_VS_DETECT:
        e->last_probe_ms = now;
        if (detect(e)) {
            if (!e->pf.elm) cn_log(e, 'i', "Vehicle answered: CAN %d kbit/s, %d-bit identifiers", e->can_bitrate / 1000, e->can_ext ? 29 : 11);
            e->detect_fails = 0;
            e->last_response_ms = now_ms(e);
            e->vin_read = false; /* read again each time the car comes on */
            e->vin_tries = 0;
            set_state(e, CN_VS_IDENT);
        } else {
            e->detect_fails++;
            if (e->detect_fails == 1) cn_log(e, 'i', "No answer from the vehicle (ignition off?)");
            go_off(e, "no answer");
        }
        break;

    case CN_VS_IDENT:
        read_pid_support(e);
        /* one try, or three when much depends on it: it was unplugged, and the car before did say its VIN */
        for (int k = cn_car_unsure(e) ? 3 : 1; k > 0 && !e->vin_read && e->vin_tries < VIN_TRIES; k--) read_vin(e);
        cn_engine_reload_profile(e);
        p = e->profile;
        lock(e);
        apply_pid_support(e);
        load_support(e);
        recompute_needed(e);
        for (int i = 0; i < p->nrequests; i++) p->requests[i].next_ms = 0;
        unlock(e);
        if (p->can_bitrate && p->can_bitrate != e->can_bitrate && !e->pf.elm && !e->unplugged) {
            /* the selected profile pins a different bit rate than detection found: detect again */
            set_state(e, CN_VS_DETECT);
            break;
        }
        e->last_dtc_ms = 0;
        e->dtc_phase = 0;
        save_state(e);
        set_state(e, CN_VS_KOEO);
        break;

    case CN_VS_RUN:
    case CN_VS_KOEO: {
        bool ui_active = now - e->last_ui_ms < 60000;
        bool testing = e->report && e->report->running;
        bool heartbeat_only = e->vs == CN_VS_KOEO && !ui_active && !testing && now - e->vs_since_ms > KOEO_FULL_MS;
        if (heartbeat_only && !e->heartbeat_logged) {
            e->heartbeat_logged = true;
            cn_log(e, 'i', "Ignition on, engine off: polling reduced to a heartbeat");
        }
        if (testing && e->vs == CN_VS_KOEO && (e->extra_tick++ % 16) != 0)
            cn_report_step(e); /* every sixteenth step still polls, so an engine start is noticed */
        else if (e->discover.running && e->vs == CN_VS_KOEO && (e->extra_tick++ % 8) != 0)
            cn_discover_step(e); /* every eighth step still polls, so an engine start is noticed */
        else if (e->dtc_phase >= 0 && !heartbeat_only)
            dtc_step(e);
        else if (!e->vin_read && e->vin_tries < VIN_TRIES && now >= e->vin_next_ms && !heartbeat_only) {
            if (read_vin(e)) e->profile_change_pending = true;
        }
        else if (e->vs == CN_VS_RUN && e->ff_phase >= 0 && (e->extra_tick++ % 3) == 0)
            cn_freeze_step(e);
        else if (e->vs == CN_VS_RUN && e->st_phase >= 0 && (e->extra_tick++ % 3) == 0)
            cn_selftest_step(e);
        else
            poll_one(e, now, heartbeat_only);
        if (e->vs == CN_VS_KOEO) cn_battery_sample_off(e, e->pf.vbat ? e->pf.vbat(e->pf.ctx) : NAN, now);
        if (e->vs == CN_VS_RUN && e->trip.active && !e->st_read_this_drive && e->st_phase < 0 && now - e->trip.start_mono > SELFTEST_AFTER_MS)
            e->st_phase = 0; /* the car's own self-tests, once per drive, after a few minutes */
        now = now_ms(e);
        if (e->dtc_phase < 0 && !heartbeat_only && now - e->last_dtc_ms > DTC_INTERVAL_MS) e->dtc_phase = 0;

        /* has the car gone quiet? */
        if (e->consecutive_timeouts >= 6 && now - e->last_response_ms > 3000) {
            go_off(e, "ignition off");
            break;
        }
        double rpm = NAN;
        if (e->rpm_sig >= 0) {
            cn_signal *s = &p->signals[e->rpm_sig];
            if (s->valid && now - s->t_ms < (cn_adapter(e) ? cn_hold_ms(e, CN_RATE_FAST) : 3000)) rpm = s->value;
        }
        if (e->vs == CN_VS_KOEO) {
            if (rpm > 300) {
                cn_battery_on_wake(e, now); /* the start happened while CANary was already awake */
                e->st_read_this_drive = false;
                set_state(e, CN_VS_RUN);
                e->heartbeat_logged = false;
                lock(e);
                for (int i = 0; i < p->nrequests; i++)
                    if (p->requests[i].rate >= CN_RATE_RARE) p->requests[i].next_ms = 0;
                unlock(e);
                cn_trip_begin(e);
                e->trip.rpm_zero_since = 0;
                if (e->dtc_read_wall || e->last_dtc_ms) log_dtc_event(e);
                e->last_dtc_ms = now - DTC_INTERVAL_MS + 45000; /* re-read codes once the engine has settled */
            } else if (!ui_active && !e->discover.running && !testing && now - e->vs_since_ms > KOEO_MAX_MS) {
                go_off(e, "ignition left on");
            }
        } else {
            cn_trip *t = &e->trip;
            if (rpm < 50) {
                if (!t->rpm_zero_since) {
                    t->rpm_zero_since = now;
                    e->slow.odo_now = true;
                    /* engine just stopped: grab the slow values (odometer, fuel level) while the car still answers */
                    lock(e);
                    for (int i = 0; i < p->nrequests; i++)
                        if (p->requests[i].rate >= CN_RATE_RARE && p->requests[i].rate != CN_RATE_ONCE) p->requests[i].next_ms = 0;
                    unlock(e);
                } else if (now - t->rpm_zero_since > STOP_GRACE_MS) {
                    cn_trip_end(e, "engine off");
                    set_state(e, CN_VS_KOEO);
                }
            } else if (!isnan(rpm)) {
                t->rpm_zero_since = 0;
            }
        }
        if (e->support_dirty && e->probe_pending == 0) {
            save_support(e);
            e->support_dirty = false;
            int ok = 0;
            for (int i = 0; i < p->nrequests; i++)
                if (p->requests[i].sup == CN_SUP_OK) ok++;
            cn_log(e, 'i', "Finished learning this car: %d of %d requests answered", ok, p->nrequests);
        }
        break;
    }

    case CN_VS_OFF:
    default: {
        e->pf.delay_ms(e->pf.ctx, 200);
        now = now_ms(e);
        if (e->pf.vbat) cn_battery_sample_off(e, e->pf.vbat(e->pf.ctx), now);
        bool wake = e->wake_request;
        if (!wake && now - e->last_probe_ms > 20000) {
            if (e->has_vbat) {
                if (e->wake_armed && cn_power_should_wake(&e->cfg, e->vbat, e->vbat_min_off)) wake = true;
                /* voltage says "charging" but the car did not answer last time: try again, rarely */
                if (!wake && !isnan(e->vbat) && e->vbat >= e->cfg.wake_voltage && now - e->last_probe_ms > 4 * 60 * 1000) wake = true;
            } else if (now - e->last_probe_ms > 30000) {
                wake = true; /* no voltage sensing on this board: look for the car now and then */
            }
        }
        if (wake) {
            e->wake_request = false;
            e->wake_armed = false;
            cn_battery_on_wake(e, now);
            e->st_read_this_drive = false;
            set_state(e, CN_VS_DETECT);
        }
        break;
    }
    }
}
