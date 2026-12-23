/* JSON API behind the on-device web interface. Platform independent: the
 * firmware and the desktop simulator both route HTTP requests through
 * cn_api_handle. SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"

#include "cJSON.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

static void fail(cn_api_resp *r, int status, const char *msg)
{
    r->status = status;
    r->body.len = 0;
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "ok", false);
    cn_jw_kstr(&w, "error", msg);
    cn_jw_end_obj(&w);
}

static void ok_only(cn_api_resp *r) { cn_buf_puts(&r->body, "{\"ok\":true}"); }

static const char *src_text(cn_engine *e, const cn_signal *s, char *buf, size_t n)
{
    if (s->active < 0) return "none";
    const cn_source *src = &s->src[s->active];
    switch (src->kind) {
    case CN_SRC_OBD: snprintf(buf, n, "OBD-II PID %02X", src->code); break;
    case CN_SRC_UDS: snprintf(buf, n, "%s %04X", e->profile->ecus[src->ecu].name, src->code); break;
    case CN_SRC_DEVICE: snprintf(buf, n, "Measured by CANary"); break;
    default: snprintf(buf, n, "Calculated");
    }
    return buf;
}

/* redact: for a file someone may share (support): no network names, addresses or the VIN's serial part */
static void status_json(cn_engine *e, cn_jw *w, bool redact);
static void link_json(cn_engine *e, cn_jw *w);

static void api_status(cn_engine *e, cn_api_resp *r)
{
    cn_jw w;
    cn_jw_init(&w, &r->body);
    status_json(e, &w, false);
}

static void status_json(cn_engine *e, cn_jw *wp, bool redact)
{
    int64_t now = now_ms(e), wall = e->pf.wall_s(e->pf.ctx);
    char why[48];
    bool can_sleep = cn_power_can_sleep(e, why, sizeof(why));
    uint64_t total = 0, freeb = 0;
    bool storage = e->pf.data_dir && e->pf.data_dir(e->pf.ctx) && e->pf.storage_info &&
                   e->pf.storage_info(e->pf.ctx, &total, &freeb) == 0;
    cn_jw w = *wp;
    lock(e);
    cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_key(&w, "device");
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "id", e->device_id);
    cn_jw_kstr(&w, "name", e->cfg.device_name);
    cn_jw_kstr(&w, "fw", CN_FW_VERSION);
    cn_jw_kstr(&w, "board", e->board);
    cn_jw_kint(&w, "uptime_s", (now - e->boot_mono) / 1000);
    cn_jw_kint(&w, "time", wall);
    cn_jw_kbool(&w, "time_set", wall > 1700000000);
    cn_jw_kint(&w, "tz_offset_min", e->cfg.tz_offset_min);
    cn_jw_end_obj(&w);

    int supported = 0;
    for (int i = 0; i < p->nrequests; i++)
        if (p->requests[i].sup == CN_SUP_OK) supported++;
    int live = 0;
    for (int i = 0; i < p->nsignals; i++)
        if (cn_signal_available(e, i)) live++;
    cn_jw_key(&w, "vehicle");
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "state", cn_vs_name(e->vs));
    cn_jw_kint(&w, "state_for_s", (now - e->vs_since_ms) / 1000);
    if (redact) {
        char model[12];
        snprintf(model, sizeof(model), "%.11s", e->vin);
        cn_jw_kstr(&w, "vin_model", model);
    } else {
        cn_jw_kstr(&w, "vin", cn_car_vin(e));
    }
    if (cn_car_unsure(e)) cn_jw_kbool(&w, "unsure", true); /* unplugged since it was last in a car that said its VIN */
    cn_jw_key(&w, "profile");
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "id", p->id);
    cn_jw_kstr(&w, "name", p->name);
    cn_jw_kstr(&w, "hash", p->hash);
    cn_jw_end_obj(&w);
    cn_jw_kint(&w, "can_bitrate", e->can_bitrate);
    cn_jw_kint(&w, "can_id_bits", e->can_ext ? 29 : 11);
    cn_jw_kint(&w, "learning", e->probe_pending);
    cn_jw_kint(&w, "requests_supported", supported);
    cn_jw_kint(&w, "requests_total", p->nrequests);
    cn_jw_kint(&w, "signals_live", live);
    cn_jw_kint(&w, "signals_total", p->nsignals);
    cn_jw_kint(&w, "bus_tx", e->bus_tx);
    cn_jw_kint(&w, "bus_rx", e->bus_rx);
    cn_jw_kint(&w, "bus_err", e->bus_err);
    cn_jw_end_obj(&w);

    cn_json_dongle(e, &w);
    cn_jw_knum(&w, "battery_v", e->vbat, 2);
    cn_jw_knum(&w, "odometer_km", cn_car_odo_km(e) > 0 ? cn_car_odo_km(e) : NAN, 1);
    cn_jw_kint(&w, "odometer_time", e->last_odo_wall);
    cn_jw_kbool(&w, "units_imperial", e->cfg.units_imperial);

    cn_jw_key(&w, "trip");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "active", e->trip.active);
    if (e->trip.active) {
        cn_jw_kstr(&w, "id", e->trip.id);
        cn_jw_kint(&w, "duration_s", (now - e->trip.start_mono) / 1000);
        cn_jw_knum(&w, "distance_km", e->trip.distance_km, 2);
        cn_jw_kint(&w, "samples", e->trip.samples);
        cn_jw_kint(&w, "bytes", (long long)e->trip.bytes);
        cn_jw_kbool(&w, "recording", e->trip.f != NULL);
    }
    cn_jw_kstr(&w, "last_id", e->last_trip_id);
    cn_jw_kint(&w, "count", e->ntrips);
    cn_jw_end_obj(&w);

    int above = 0;
    int worst = cn_worst_severity(e, &above);
    int assessed = 0;
    int available = 0;
    for (int i = 0; i < p->nmonitors; i++) {
        if (p->monitors[i].watch) continue; /* followed, not judged */
        if (p->monitors[i].enabled && p->monitors[i].status != CN_SEV_NODATA) assessed++;
        if (p->monitors[i].enabled && !p->monitors[i].unavailable) available++;
    }
    cn_jw_key(&w, "health");
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "worst", cn_sev_name(worst));
    cn_jw_kint(&w, "attention", above);
    cn_jw_kint(&w, "assessed", assessed);
    cn_jw_kint(&w, "monitors", available);
    cn_jw_kbool(&w, "mil", e->mil);
    cn_jw_kint(&w, "dtc_count", e->ndtcs);
    cn_jw_kint(&w, "dtc_read", e->dtc_read_wall);
    cn_jw_end_obj(&w);

    cn_jw_key(&w, "net");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "connected", e->net.connected);
    cn_jw_kbool(&w, "via_phone", e->net.connected && e->net.via_phone);
    if (!redact) {
        cn_jw_kstr(&w, "ssid", e->net.ssid);
        cn_jw_kstr(&w, "ip", e->net.ip);
    }
    cn_jw_kint(&w, "rssi", e->net.rssi);
    cn_jw_kbool(&w, "ap_active", e->net.ap_active);
    if (!redact) cn_jw_kstr(&w, "ap_ssid", e->net.ap_ssid);
    cn_jw_end_obj(&w);

    static const char *const modes[] = {"none", "lubelogger", "canary"};
    cn_jw_key(&w, "sync");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "configured", e->cfg.gb_url[0] != 0);
    cn_jw_kstr(&w, "mode", modes[e->sync.mode]);
    cn_jw_kbool(&w, "busy", e->sync.busy);
    cn_jw_kint(&w, "last_ok", e->sync.last_ok_wall);
    cn_jw_kstr(&w, "last_error", e->sync.last_error);
    cn_jw_kint(&w, "pending_trips", e->sync.pending_trips);
    cn_jw_kstr(&w, "uploading", e->sync.uploading);
    cn_jw_kint(&w, "up_done", (long long)e->sync.up_done);
    cn_jw_kint(&w, "up_total", (long long)e->sync.up_total);
    cn_jw_knum(&w, "odometer_sent_km", e->sync.last_odo_sent_km > 0 ? e->sync.last_odo_sent_km : NAN, 1);
    cn_jw_kint(&w, "odometer_sent_at", e->sync.last_odo_sent_wall);
    cn_jw_end_obj(&w);

    cn_jw_key(&w, "storage");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "present", storage);
    cn_jw_kstr(&w, "kind", storage && e->pf.storage_kind ? e->pf.storage_kind(e->pf.ctx) : "sd");
    cn_jw_kint(&w, "total", (long long)total);
    cn_jw_kint(&w, "free", (long long)freeb);
    cn_jw_kbool(&w, "logging", e->cfg.log_enabled);
    cn_jw_kint(&w, "retention_days", e->cfg.retention_days);
    cn_jw_end_obj(&w);

    cn_jw_key(&w, "power");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "sleep_enabled", e->cfg.sleep_enabled);
    cn_jw_kbool(&w, "can_sleep", can_sleep);
    cn_jw_kstr(&w, "why", why);
    cn_jw_end_obj(&w);
    cn_jw_key(&w, "report");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "running", e->report && e->report->running);
    cn_jw_kbool(&w, "ready", e->report && e->report->done && (e->report->file[0] || e->report->mem));
    cn_jw_end_obj(&w);
    cn_jw_kint(&w, "phones", cn_link_phone_count(e));
    cn_jw_key(&w, "phone");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "collecting", e->outbox.phones > 0);
    cn_jw_kstr(&w, "name", e->outbox.phone);
    cn_jw_kint(&w, "waiting", cn_outbox_waiting(e));
    cn_jw_end_obj(&w);
    cn_jw_key(&w, "debug");
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "on", e->cfg.debug);
    cn_jw_kint(&w, "until", e->cfg.debug_until);
    cn_jw_end_obj(&w);
    cn_jw_kbool(&w, "update_check", e->cfg.update_check);
    cn_jw_end_obj(&w);
    unlock(e);
    *wp = w;
}

static void api_signals(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    char tmp[8];
    bool hist = cn_query_get(req->query, "hist", tmp, sizeof(tmp)) && tmp[0] == '1';
    /* available=1: only what this car reports, which is a fraction of a big profile (the phone link is slow) */
    bool only_available = cn_query_get(req->query, "available", tmp, sizeof(tmp)) && tmp[0] == '1';
    int64_t now = now_ms(e);
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "profile", p->id);
    cn_jw_kint(&w, "hist_step_ms", CN_HIST_STEP_MS);
    cn_jw_key(&w, "signals");
    cn_jw_arr(&w);
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        char src[48];
        int stale = cn_hold_ms(e, s->rate);
        bool fresh = s->valid && (stale == 0 || now - s->t_ms <= stale);
        if (only_available && !cn_signal_available(e, i)) continue;
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "id", s->id);
        cn_jw_kstr(&w, "name", s->name);
        cn_jw_kstr(&w, "unit", s->unit);
        cn_jw_kstr(&w, "group", s->group);
        if (s->extended) cn_jw_kbool(&w, "extended", true);
        if (s->verified) cn_jw_kbool(&w, "verified", true);
        if (s->service[0]) cn_jw_kstr(&w, "service", s->service);
        cn_jw_kint(&w, "dec", s->dec);
        cn_jw_kstr(&w, "rate", cn_rate_name(s->rate));
        cn_jw_kstr(&w, "source", src_text(e, s, src, sizeof(src)));
        cn_jw_kbool(&w, "available", cn_signal_available(e, i));
        cn_jw_knum(&w, "v", fresh ? s->value : NAN, s->dec + 1);
        if (s->n) {
            cn_jw_knum(&w, "min", s->vmin, s->dec + 1);
            cn_jw_knum(&w, "max", s->vmax, s->dec + 1);
            cn_jw_knum(&w, "avg", s->sum / s->n, s->dec + 1);
        }
        if (hist) {
            cn_jw_key(&w, "hist");
            cn_jw_arr(&w);
            for (int k = 0; k < s->hist_n; k++) {
                int idx = (s->hist_head - s->hist_n + k + CN_HIST * 2) % CN_HIST;
                cn_jw_num(&w, s->hist[idx], s->dec + 1);
            }
            cn_jw_end_arr(&w);
        }
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    cn_jw_end_obj(&w);
    unlock(e);
}

static void api_live(cn_engine *e, cn_api_resp *r)
{
    int64_t now = now_ms(e);
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "state", cn_vs_name(e->vs));
    cn_jw_kstr(&w, "profile", p->hash);
    cn_jw_key(&w, "v");
    cn_jw_obj(&w);
    for (int i = 0; i < p->nsignals; i++) {
        cn_signal *s = &p->signals[i];
        int stale = cn_hold_ms(e, s->rate);
        if (!s->valid || (stale && now - s->t_ms > stale)) continue;
        cn_jw_knum(&w, s->id, s->value, s->dec + 1);
    }
    cn_jw_end_obj(&w);
    cn_jw_end_obj(&w);
    unlock(e);
}

static void api_findings(cn_engine *e, cn_api_resp *r)
{
    static const char *const ops[] = {"gt", "ge", "lt", "le"};
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "trip_active", e->trip.active);
    cn_jw_kstr(&w, "trip", e->trip.active ? e->trip.id : e->last_trip_id);
    cn_jw_kstr(&w, "worst", cn_sev_name(cn_worst_severity(e, NULL)));
    cn_jw_key(&w, "monitors");
    cn_jw_arr(&w);
    for (int i = 0; i < p->nmonitors; i++) {
        cn_monitor *m = &p->monitors[i];
        char text[220];
        cn_monitor_text(m, text, sizeof(text));
        /* waiting only because a reading it measures has sat on one figure for the whole drive so far */
        bool stuck = m->enabled && m->status == CN_SEV_NODATA && m->stuck_sig >= 0 && m->stuck_sig < p->nsignals &&
                     m->stuck_s >= m->min_time_s;
        if (stuck)
            snprintf(text, sizeof(text), "Not judged: %s has not changed at all this drive, which a working sensor would.",
                     p->signals[m->stuck_sig].name);
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "id", m->id);
        cn_jw_kstr(&w, "title", m->title);
        cn_jw_kstr(&w, "headline", cn_monitor_headline(m));
        cn_jw_kstr(&w, "category", m->category);
        if (m->watch) cn_jw_kbool(&w, "watch", true);
        bool off = !m->enabled || (m->unavailable && m->status == CN_SEV_NODATA);
        cn_jw_kstr(&w, "status", off ? "unavailable" : cn_sev_name(m->status));
        cn_jw_knum(&w, "value", m->has_result ? m->result : NAN, m->dec + 1);
        cn_jw_kint(&w, "dec", m->dec);
        cn_jw_kstr(&w, "unit", m->unit);
        cn_jw_kstr(&w, "text", text);
        if (cn_monitor_template(m)) cn_jw_kstr(&w, "tpl", cn_monitor_template(m));
        cn_jw_kstr(&w, "stat", cn_stat_name(m->stat));
        cn_jw_knum(&w, "seen_s", m->n * 0.5, 0);
        cn_jw_knum(&w, "need_s", m->min_time_s, 0);
        if (cn_monitor_detail(m)) cn_jw_kstr(&w, "detail", cn_monitor_detail(m));
        if (m->needs) cn_jw_kstr(&w, "needs", m->needs);
        if (!m->enabled)
            cn_jw_kstr(&w, "why", m->why_disabled);
        else if (m->unavailable)
            cn_jw_kstr(&w, "why", m->missing);
        if (stuck) cn_jw_kstr(&w, "stuck", p->signals[m->stuck_sig].id);
        cn_jw_key(&w, "causes");
        cn_jw_arr(&w);
        char *const *causes;
        int ncauses = cn_monitor_causes(m, &causes);
        for (int c = 0; c < ncauses; c++) cn_jw_str(&w, causes[c]);
        cn_jw_end_arr(&w);
        cn_jw_key(&w, "levels");
        cn_jw_arr(&w);
        for (int l = 0; l < m->nlevels; l++) {
            cn_jw_obj(&w);
            cn_jw_kstr(&w, "severity", cn_sev_name(m->levels[l].sev));
            cn_jw_kstr(&w, "op", ops[m->levels[l].op]);
            cn_jw_knum(&w, "value", m->levels[l].thr, -1);
            cn_jw_end_obj(&w);
        }
        cn_jw_end_arr(&w);
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    cn_jw_end_obj(&w);
    unlock(e);
}

static void api_dtcs(cn_engine *e, cn_api_resp *r)
{
    static const char *const kinds[] = {"", "stored", "pending", "permanent"};
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_kint(&w, "read_at", e->dtc_read_wall);
    cn_jw_kbool(&w, "mil", e->mil);
    cn_jw_kstr(&w, "severity", cn_sev_name(cn_dtc_severity(e)));
    cn_jw_key(&w, "codes");
    cn_jw_arr(&w);
    for (int i = 0; i < e->ndtcs; i++) {
        const cn_dtc *d = &e->dtcs[i];
        char src[16];
        snprintf(src, sizeof(src), "%X", (unsigned)d->src);
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "code", d->code);
        cn_jw_kstr(&w, "kind", kinds[d->kind <= 3 ? d->kind : 0]);
        cn_jw_kstr(&w, "ecu", d->ecu != 0xFF && d->ecu < p->necus ? p->ecus[d->ecu].name : "Engine (OBD-II)");
        cn_jw_kstr(&w, "src", src);
        cn_jw_kint(&w, "ftb", d->ftb);
        cn_jw_kint(&w, "status", d->status);
        if (e->frame.n && !strcmp(e->frame.code, d->code) && d->kind == CN_DTC_STORED) {
            cn_jw_key(&w, "frame");
            cn_json_frame(&e->frame, &w);
        }
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    cn_jw_key(&w, "modules");
    cn_jw_arr(&w);
    cn_jw_str(&w, "Engine (OBD-II)");
    for (int i = 1; i < p->necus; i++)
        if (p->ecus[i].dtc) cn_jw_str(&w, p->ecus[i].name);
    cn_jw_end_arr(&w);
    cn_jw_end_obj(&w);
    unlock(e);
}

static void trip_info_json(cn_jw *w, const cn_trip_info *ti)
{
    cn_jw_obj(w);
    cn_jw_kstr(w, "id", ti->id);
    cn_jw_kint(w, "start", ti->start_wall);
    cn_jw_kint(w, "duration_s", ti->duration_s);
    cn_jw_knum(w, "distance_km", ti->distance_km, 2);
    cn_jw_knum(w, "max_speed", ti->max_speed, 0);
    cn_jw_knum(w, "odo_end_km", ti->odo_end_km, 1);
    cn_jw_kint(w, "samples", ti->samples);
    cn_jw_kint(w, "bytes", (long long)ti->bytes);
    cn_jw_kint(w, "uploaded_bytes", (long long)ti->uploaded_bytes);
    cn_jw_kint(w, "uploaded_at", ti->uploaded_at);
    cn_jw_kbool(w, "raw", !ti->raw_deleted && ti->bytes > 0);
    cn_jw_kstr(w, "worst", cn_sev_name(ti->worst));
    cn_jw_kint(w, "findings", ti->nfindings);
    if (ti->held_at && !ti->uploaded_at) cn_jw_kstr(w, "held_by", ti->held_by); /* on its way: a phone has it */
    cn_jw_end_obj(w);
}

static void api_trips(cn_engine *e, cn_api_resp *r)
{
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "active", e->trip.active ? e->trip.id : "");
    cn_jw_kint(&w, "retention_days", e->cfg.retention_days);
    cn_jw_key(&w, "trips");
    cn_jw_arr(&w);
    for (int i = 0; i < e->ntrips; i++) trip_info_json(&w, &e->trips[i]);
    cn_jw_end_arr(&w);
    cn_jw_end_obj(&w);
    unlock(e);
}

/* Downsampled series straight from the raw log, so charts never need the whole file in the browser. */
#define MAX_SERIES 6
static void api_series(cn_engine *e, const char *id, const cn_api_req *req, cn_api_resp *r)
{
    char sigs[160] = "", tmp[16];
    cn_query_get(req->query, "sig", sigs, sizeof(sigs));
    int points = 300;
    if (cn_query_get(req->query, "points", tmp, sizeof(tmp))) points = atoi(tmp);
    if (points < 20) points = 20;
    if (points > 800) points = 800;
    char *want[MAX_SERIES];
    int nwant = 0;
    for (char *tok = strtok(sigs, ","); tok && nwant < MAX_SERIES; tok = strtok(NULL, ",")) want[nwant++] = tok;
    if (!nwant) {
        fail(r, 400, "no signals requested");
        return;
    }
    double dur_s = 0;
    lock(e);
    if (e->trip.active && !strcmp(e->trip.id, id)) {
        dur_s = (now_ms(e) - e->trip.start_mono) / 1000.0;
        if (e->trip.f) fflush(e->trip.f);
    }
    for (int i = 0; i < e->ntrips && dur_s == 0; i++)
        if (!strcmp(e->trips[i].id, id)) dur_s = e->trips[i].duration_s;
    unlock(e);
    char *path = cn_trip_path(e, id, "cnl");
    FILE *f = path ? fopen(path, "r") : NULL;
    free(path);
    if (!f) {
        fail(r, 404, "raw data for this trip is not on the device");
        return;
    }
    if (dur_s < 1) dur_s = 1;
    double bucket_ms = dur_s * 1000.0 / points;
    typedef struct {
        float sum, lo, hi;
        uint16_t n;
    } cell;
    cell *cells = calloc((size_t)nwant * (size_t)points, sizeof(cell));
    int idx_of[MAX_SERIES];
    char units[MAX_SERIES][12], names[MAX_SERIES][52];
    for (int i = 0; i < MAX_SERIES; i++) {
        idx_of[i] = -1;
        units[i][0] = names[i][0] = 0;
    }
    if (!cells) {
        fclose(f);
        fail(r, 500, "out of memory");
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#') {
            int idx;
            char sid[CN_ID_LEN], unit[12], rate[12];
            int consumed = 0;
            if (sscanf(line, "#sig %d %27s %11s %11s %n", &idx, sid, unit, rate, &consumed) >= 4) {
                for (int k = 0; k < nwant; k++)
                    if (!strcmp(want[k], sid)) {
                        idx_of[k] = idx;
                        cn_strlcpy(units[k], strcmp(unit, "-") ? unit : "", sizeof(units[k]));
                        char *nm = line + consumed;
                        nm[strcspn(nm, "\r\n")] = 0;
                        cn_strlcpy(names[k], nm, sizeof(names[k]));
                    }
            }
            continue;
        }
        if (line[0] == '!' || line[0] < '0' || line[0] > '9') continue;
        char *end;
        long t = strtol(line, &end, 10);
        long idx = strtol(end, &end, 10);
        for (int k = 0; k < nwant; k++) {
            if (idx_of[k] != idx) continue;
            double v = strtod(end, NULL);
            if (!(fabs(v) <= 1e12) || t < 0) continue; /* a damaged line (also NaN) */
            int b = cn_clamp_int(t / bucket_ms, 0, points - 1);
            cell *c = &cells[k * points + b];
            if (!c->n || v < c->lo) c->lo = (float)v;
            if (!c->n || v > c->hi) c->hi = (float)v;
            c->sum += (float)v;
            if (c->n < 65535) c->n++;
        }
    }
    fclose(f);
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "id", id);
    cn_jw_knum(&w, "duration_s", dur_s, 0);
    cn_jw_key(&w, "series");
    cn_jw_arr(&w);
    for (int k = 0; k < nwant; k++) {
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "id", want[k]);
        cn_jw_kstr(&w, "name", names[k][0] ? names[k] : want[k]);
        cn_jw_kstr(&w, "unit", units[k]);
        cn_jw_kbool(&w, "found", idx_of[k] >= 0);
        static const char *const keys[] = {"t", "v", "lo", "hi"};
        for (int part = 0; part < 4; part++) {
            cn_jw_key(&w, keys[part]);
            cn_jw_arr(&w);
            for (int b = 0; b < points; b++) {
                cell *c = &cells[k * points + b];
                if (!c->n) continue;
                if (part == 0)
                    cn_jw_num(&w, (b + 0.5) * bucket_ms / 1000.0, 1);
                else
                    cn_jw_num(&w, part == 1 ? c->sum / c->n : part == 2 ? c->lo : c->hi, -1);
            }
            cn_jw_end_arr(&w);
        }
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    cn_jw_end_obj(&w);
    free(cells);
}

static void api_config_get(cn_engine *e, cn_api_resp *r)
{
    lock(e);
    char *cfg = cn_config_to_json(&e->cfg, true);
    unlock(e);
    char *index = e->loader(e->loader_ctx, CN_PROFILE_INDEX);
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    cn_jw_key(&w, "config");
    cn_jw_raw(&w, cfg);
    cn_jw_key(&w, "profiles");
    cn_jw_raw(&w, index ? index : "[]");
    cn_jw_kstr(&w, "active_profile", e->profile->id);
    cn_jw_end_obj(&w);
    free(cfg);
    free(index);
}

static void api_config_post(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    if (!req->body) {
        fail(r, 400, "empty request");
        return;
    }
    lock(e);
    char old_profile[40];
    cn_strlcpy(old_profile, e->cfg.profile, sizeof(old_profile));
    bool old_tuned = e->cfg.tuned;
    bool ok = cn_config_from_json(&e->cfg, req->body);
    if (ok) {
        /* whoever fills in Glovebox's number for the car means the one CANary is in now */
        cJSON *d = cJSON_Parse(req->body);
        if (cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(d, "glovebox"), "vehicle_id")))
            cn_strlcpy(e->cfg.gb_vin, cn_car_vin(e), sizeof(e->cfg.gb_vin));
        cJSON_Delete(d);
        e->cfg_gen++;
        e->sync.force = true;
        e->sync.did_connect_sync = false;
        e->sync.last_error[0] = 0;
    }
    bool profile_changed = strcmp(old_profile, e->cfg.profile) != 0 || old_tuned != e->cfg.tuned;
    unlock(e);
    if (!ok) {
        fail(r, 400, "settings could not be read");
        return;
    }
    cn_engine_save_config(e);
    cn_trace_apply(e);
    if (profile_changed) e->profile_change_pending = true; /* applied by the vehicle task */
    cn_log(e, 'i', "Settings saved");
    api_config_get(e, r);
}

static void api_events(cn_engine *e, cn_api_resp *r)
{
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_jw_obj(&w);
    cn_jw_key(&w, "events");
    cn_jw_arr(&w);
    for (int k = 0; k < e->ev_count; k++) {
        const cn_event *ev = &e->events[(e->ev_head - 1 - k + CN_EVENTS * 2) % CN_EVENTS];
        char lvl[2] = {ev->level, 0};
        cn_jw_obj(&w);
        cn_jw_kint(&w, "t", ev->t_wall);
        cn_jw_kint(&w, "up", ev->t_mono / 1000);
        cn_jw_kstr(&w, "level", lvl);
        cn_jw_kstr(&w, "text", ev->text);
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    cn_jw_end_obj(&w);
    unlock(e);
}

static void support_requests(cn_engine *e, cn_jw *w);

static void api_support(cn_engine *e, cn_api_resp *r)
{
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "about", "Which of the vehicle profile's requests this car answered (CANary's \"What this car answers\").");
    /* enough to tell which car and which firmware this came from, without the serial part of the VIN */
    char model[12];
    snprintf(model, sizeof(model), "%.11s", e->vin);
    cn_jw_kstr(&w, "fw", CN_FW_VERSION);
    cn_jw_kstr(&w, "board", e->board);
    cn_jw_kstr(&w, "vin_model", model);
    cn_jw_kstr(&w, "profile", p->id);
    cn_jw_kstr(&w, "profile_hash", p->hash);
    cn_jw_kint(&w, "can_bitrate", e->can_bitrate);
    cn_jw_kint(&w, "can_id_bits", e->can_ext ? 29 : 11);
    cn_jw_kint(&w, "learning", e->probe_pending);
    cn_jw_key(&w, "requests");
    support_requests(e, &w);
    cn_jw_end_obj(&w);
    unlock(e);
    snprintf(r->download_name, sizeof(r->download_name), "canary-answers-%s.json", model[0] ? model : "car");
}

/* Every request of the profile and how this car took it (engine lock held). */
static void support_requests(cn_engine *e, cn_jw *wp)
{
    static const char *const sup[] = {"unknown", "yes", "no"};
    cn_profile *p = e->profile;
    cn_jw w = *wp;
    cn_jw_arr(&w);
    for (int i = 0; i < p->nrequests; i++) {
        cn_request *q = &p->requests[i];
        char code[12];
        snprintf(code, sizeof(code), q->mode == 0x22 ? "%04X" : "%02X", q->code);
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "ecu", p->ecus[q->ecu].name);
        cn_jw_kstr(&w, "service", q->mode == 0x22 ? "UDS 22" : "OBD 01");
        cn_jw_kstr(&w, "code", code);
        cn_jw_kstr(&w, "rate", cn_rate_name(q->rate));
        cn_jw_kstr(&w, "supported", sup[q->sup]);
        cn_jw_kbool(&w, "in_use", q->needed && q->sup == CN_SUP_OK);
        cn_jw_kint(&w, "ok", q->ok_count);
        cn_jw_kint(&w, "errors", q->err_count);
        if (q->frozen) cn_jw_kint(&w, "frozen_drives", q->frozen);
        cn_jw_key(&w, "signals");
        cn_jw_arr(&w);
        for (int s = 0; s < p->nsignals; s++)
            for (int k = 0; k < p->signals[s].nsrc; k++)
                if (p->signals[s].src[k].req == i) cn_jw_str(&w, p->signals[s].id);
        cn_jw_end_arr(&w);
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    *wp = w;
}

/* Send one read-only request typed by the user: a tool for building profiles for new cars. */
static void api_diag(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    cJSON *d = cJSON_Parse(req->body ? req->body : "");
    const cJSON *tx = cJSON_GetObjectItemCaseSensitive(d, "tx"), *rx = cJSON_GetObjectItemCaseSensitive(d, "rx"),
                *data = cJSON_GetObjectItemCaseSensitive(d, "data"), *unit = cJSON_GetObjectItemCaseSensitive(d, "unit");
    cn_adhoc a;
    memset(&a, 0, sizeof(a));
    char name[48], why[120] = "";
    const char *who = cJSON_IsString(unit) && unit->valuestring[0] ? unit->valuestring : cJSON_IsString(tx) ? tx->valuestring : "";
    bool found = who[0] && cn_unit_lookup(e, who, cJSON_IsString(rx) ? rx->valuestring : "", &a.addr, name, sizeof(name), why, sizeof(why));
    a.req_len = cJSON_IsString(data) ? cn_parse_hex(data->valuestring, a.req, 7) : -1;
    bool named = who[0] != 0; /* who points into d: read it before d is freed */
    cJSON_Delete(d);
    if (!named) {
        fail(r, 400, "Choose a control unit, or type its address in hex (like 7E0).");
        return;
    }
    if (!found) {
        fail(r, 400, why);
        return;
    }
    if (a.req_len < 1) {
        fail(r, 400, "Type the request as 1 to 7 bytes in hex, like 22 F1 90.");
        return;
    }
    if (!cn_diag_sid_allowed(a.req[0])) {
        fail(r, 403, "CANary only reads: that service could change something in the car, so it is never sent.");
        return;
    }
    if (a.addr.ea && a.req_len > 6) {
        fail(r, 400, "With extended addressing a request fits 6 bytes.");
        return;
    }
    if (!a.addr.rx) {
        if (e->pf.request && !e->pf.elm) {
            fail(r, 400, "Type the address the unit answers from too (Reply from).");
            return;
        }
        a.any_rx = true;
    }
    a.pending = true;
    lock(e);
    bool busy = e->adhoc.pending;
    if (!busy) e->adhoc = a;
    unlock(e);
    if (busy) {
        fail(r, 409, "Another request is on its way. Try again in a moment.");
        return;
    }
    for (int i = 0; i < 300; i++) { /* the vehicle task picks it up */
        e->pf.delay_ms(e->pf.ctx, 10);
        lock(e);
        bool done = e->adhoc.done;
        if (done) a = e->adhoc;
        unlock(e);
        if (done) break;
    }
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    if (!a.done) {
        lock(e);
        e->adhoc.pending = false;
        unlock(e);
        cn_jw_kbool(&w, "ok", false);
        cn_jw_kstr(&w, "error", "CANary was busy with the car and did not get to it. Try again.");
    } else if (a.result > 0) {
        cn_buf hex;
        cn_buf_init(&hex);
        for (int i = 0; i < a.result; i++) cn_buf_printf(&hex, "%02X", a.resp[i]);
        char id[12];
        snprintf(id, sizeof(id), "%X", (unsigned)a.resp_id);
        cn_jw_kbool(&w, "ok", true);
        cn_jw_kstr(&w, "unit", name);
        cn_jw_kstr(&w, "from", id);
        cn_jw_kstr(&w, "data", hex.p ? hex.p : "");
        cn_jw_kint(&w, "ms", a.elapsed_ms);
        cn_buf_free(&hex);
    } else {
        char msg[200];
        if (CN_IS_NRC(a.result)) {
            int nrc = CN_NRC_OF(a.result);
            const char *say = nrc == 0x31 ? "it does not have that identifier (request out of range)"
                              : nrc == 0x11 ? "it does not offer that service"
                              : nrc == 0x12 ? "it does not offer that sub-function"
                              : nrc == 0x13 ? "the request has the wrong length or format"
                              : nrc == 0x22 ? "not now: conditions are not right (try with the engine off, or running)"
                              : nrc == 0x33 ? "it is locked behind security access, which CANary never asks for"
                              : nrc == 0x7F ? "not in the default diagnostic session, which is the only one CANary uses"
                              : nrc == 0x14 ? "the answer would be too long"
                                            : "it refused";
            snprintf(msg, sizeof(msg), "%s refused: %s (code %02X).", name, say, nrc);
        } else if (a.result == CN_ERR_TIMEOUT) {
            snprintf(msg, sizeof(msg), "%s did not answer. Is the ignition on, and is that the right address?", name);
        } else if (a.result == CN_ERR_BUS) {
            snprintf(msg, sizeof(msg), "The car's network did not take the request (CAN bus error). Is the ignition on?");
        } else {
            snprintf(msg, sizeof(msg), "%s answered with something that is not a reply to this request.", name);
        }
        cn_jw_kbool(&w, "ok", false);
        cn_jw_kstr(&w, "error", msg);
        cn_jw_kint(&w, "ms", a.elapsed_ms);
    }
    cn_jw_end_obj(&w);
}

/* Which identifiers a control unit answers: start a search, or see how it is going. */
static void api_discover_get(cn_engine *e, cn_api_resp *r)
{
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    cn_discover *d = &e->discover;
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "running", d->running);
    cn_jw_kbool(&w, "done", d->done);
    if (d->running || d->done) {
        char hex[8];
        cn_jw_kstr(&w, "unit", d->unit);
        cn_jw_kint(&w, "refused", d->refused);
        cn_jw_kint(&w, "no_answer", d->timeouts);
        snprintf(hex, sizeof(hex), "%04X", d->from);
        cn_jw_kstr(&w, "from", hex);
        snprintf(hex, sizeof(hex), "%04X", d->to);
        cn_jw_kstr(&w, "to", hex);
        snprintf(hex, sizeof(hex), "%04X", d->cur);
        cn_jw_kstr(&w, "at", hex);
        cn_jw_kint(&w, "progress", d->to > d->from ? (long long)(d->cur - d->from) * 100 / (d->to - d->from) : 100);
        if (d->stopped[0]) cn_jw_kstr(&w, "stopped", d->stopped);
        cn_jw_key(&w, "found");
        cn_jw_arr(&w);
        for (int i = 0; d->found && i < d->nfound; i++) {
            char did[8], data[52];
            snprintf(did, sizeof(did), "%04X", d->found[i].did);
            int n = d->found[i].len < 24 ? d->found[i].len : 24;
            for (int k = 0; k < n; k++) snprintf(data + k * 2, 3, "%02X", d->found[i].data[k]);
            data[n * 2] = 0;
            cn_jw_obj(&w);
            cn_jw_kstr(&w, "did", did);
            cn_jw_kint(&w, "len", d->found[i].len);
            cn_jw_kstr(&w, "data", data);
            cn_jw_end_obj(&w);
        }
        cn_jw_end_arr(&w);
    }
    cn_jw_end_obj(&w);
    unlock(e);
}

static void api_discover_post(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    cJSON *d = cJSON_Parse(req->body ? req->body : "");
    const cJSON *unit = cJSON_GetObjectItemCaseSensitive(d, "unit"), *ecu = cJSON_GetObjectItemCaseSensitive(d, "ecu"),
                *rx = cJSON_GetObjectItemCaseSensitive(d, "rx"), *from = cJSON_GetObjectItemCaseSensitive(d, "from"),
                *to = cJSON_GetObjectItemCaseSensitive(d, "to");
    const char *who = cJSON_IsString(unit) ? unit->valuestring : cJSON_IsString(ecu) ? ecu->valuestring : "";
    bool ok1 = cJSON_IsString(from), ok2 = cJSON_IsString(to);
    uint32_t f = ok1 ? cn_parse_u32(from->valuestring, 16, &ok1) : 0, t = ok2 ? cn_parse_u32(to->valuestring, 16, &ok2) : 0;
    cn_addr a;
    char name[48], why[120] = "";
    if (!who[0]) {
        fail(r, 400, "Choose a control unit, or type its address in hex (like 7E0).");
    } else if (!ok1 || !ok2 || f > 0xFFFF || t > 0xFFFF) {
        fail(r, 400, "Type the range as two identifiers in hex, like 1000 and 1FFF.");
    } else if (!cn_unit_lookup(e, who, cJSON_IsString(rx) ? rx->valuestring : "", &a, name, sizeof(name), why, sizeof(why))) {
        fail(r, 400, why);
    } else {
        const char *no = cn_discover_start(e, &a, name, (uint16_t)f, (uint16_t)t);
        if (no) fail(r, 409, no);
        else ok_only(r);
    }
    cJSON_Delete(d);
}

/* The control units the pages offer: the profile's, and any the vehicle report found. */
static void api_units(cn_engine *e, cn_api_resp *r)
{
    cn_jw w;
    cn_jw_init(&w, &r->body);
    lock(e);
    const cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_key(&w, "units");
    cn_jw_arr(&w);
    char at[16];
    for (int i = 1; p && i < p->necus; i++) {
        const cn_ecu *c = &p->ecus[i];
        if (!c->tx) continue;
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "id", c->id);
        cn_jw_kstr(&w, "name", c->name);
        if (c->ea) snprintf(at, sizeof(at), "%X/%02X", (unsigned)c->tx, c->ta);
        else snprintf(at, sizeof(at), "%X", (unsigned)c->tx);
        cn_jw_kstr(&w, "address", at);
        snprintf(at, sizeof(at), "%X", (unsigned)c->rx);
        cn_jw_kstr(&w, "reply", at);
        cn_jw_kstr(&w, "from", "profile");
        cn_jw_end_obj(&w);
    }
    for (int i = 0; e->report && i < e->report->nunits; i++) {
        const cn_rpt_unit *u = &e->report->units[i];
        if (u->pecu > 0 || u->ea) continue; /* already listed, or not reachable by address alone */
        snprintf(at, sizeof(at), "%X", (unsigned)u->tx);
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "id", at);
        char nm[40];
        if (u->tx == 0x7E0) cn_strlcpy(nm, "Engine", sizeof(nm));
        else if (u->tx == 0x7E1) cn_strlcpy(nm, "Transmission", sizeof(nm));
        else snprintf(nm, sizeof(nm), "Unit %X", (unsigned)u->tx);
        cn_jw_kstr(&w, "name", nm);
        cn_jw_kstr(&w, "address", at);
        snprintf(at, sizeof(at), "%X", (unsigned)u->rx);
        cn_jw_kstr(&w, "reply", at);
        cn_jw_kstr(&w, "from", "report");
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    cn_jw_kbool(&w, "raw_can", !cn_adapter(e));
    cn_jw_end_obj(&w);
    unlock(e);
}

/* ───────────── files for a problem report ───────────── */

static void today(cn_engine *e, char out[12])
{
    char iso[24];
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    if (wall <= 0) {
        cn_strlcpy(out, "undated", 12);
        return;
    }
    cn_iso8601(wall, iso);
    snprintf(out, 12, "%.4s%.2s%.2s", iso, iso + 5, iso + 8);
}

/* The settings, as a support file shows them: whether things are set, never what they are. */
static void settings_json(cn_engine *e, cn_jw *wp)
{
    const cn_config *c = &e->cfg;
    cn_jw w = *wp;
    cn_jw_obj(&w);
    cn_jw_kint(&w, "wifi_networks", c->nwifi);
    cn_jw_kint(&w, "own_network", c->ap_mode);
    cn_jw_kbool(&w, "own_network_password_changed", strcmp(c->ap_pass, "canary-setup") != 0);
    cn_jw_kbool(&w, "glovebox_set", c->gb_url[0] != 0);
    cn_jw_kbool(&w, "glovebox_https", !strncmp(c->gb_url, "https://", 8));
    cn_jw_kbool(&w, "glovebox_key_set", c->gb_api_key[0] != 0);
    cn_jw_kbool(&w, "vehicle_number_set", c->gb_vehicle_id > 0);
    cn_jw_kbool(&w, "upload_drives", c->gb_upload_logs);
    cn_jw_kstr(&w, "odometer_unit", c->odo_unit);
    cn_jw_knum(&w, "odometer_offset", c->odo_offset, 1);
    cn_jw_kstr(&w, "profile", c->profile);
    cn_jw_kbool(&w, "tuned", c->tuned);
    cn_jw_kbool(&w, "units_imperial", c->units_imperial);
    cn_jw_kbool(&w, "send_odometer", c->send_odometer);
    cn_jw_kbool(&w, "sleep", c->sleep_enabled);
    cn_jw_knum(&w, "wake_voltage", c->wake_voltage, 1);
    cn_jw_kint(&w, "sleep_delay_s", c->sleep_delay_s);
    cn_jw_kbool(&w, "record_drives", c->log_enabled);
    cn_jw_kint(&w, "retention_days", c->retention_days);
    cn_jw_kint(&w, "tz_offset_min", c->tz_offset_min);
    cn_jw_kbool(&w, "update_check", c->update_check);
    cn_jw_kbool(&w, "page_password_set", c->ui_password[0] != 0);
    cn_jw_kbool(&w, "detailed_logging", c->debug);
    cn_jw_end_obj(&w);
    *wp = w;
}

/* What the platform says about itself (memory, storage, reset reason), when it serves /api/system. */
static void system_json(cn_engine *e, cn_jw *w)
{
    cn_api_req sreq = {.method = "GET", .path = "/api/system"};
    cn_api_resp sr;
    memset(&sr, 0, sizeof(sr));
    sr.status = 200;
    if (e->pf.api && e->pf.api(e->pf.ctx, &sreq, &sr) && sr.status == 200 && sr.body.p && sr.body.p[0] == '{') cn_jw_raw(w, sr.body.p);
    else cn_jw_null(w);
    cn_buf_free(&sr.body);
}

static void debug_json(cn_engine *e, cn_jw *w)
{
    char when[24] = "";
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    if (wall > 0) cn_iso8601(wall, when);
    cn_jw_obj(w);
    cn_jw_kstr(w, "kind", "canary-debug");
    cn_jw_kstr(w, "about", "Settings (whether each is set, not what), firmware, hardware and how this car is read. No passwords, "
                           "keys, network names, addresses or the VIN's serial part.");
    cn_jw_kstr(w, "made", when);
    cn_jw_kstr(w, "firmware", CN_FW_VERSION);
    cn_jw_kstr(w, "board", e->board);
    cn_jw_kint(w, "boots", e->boot_count);
    cn_jw_key(w, "system");
    system_json(e, w);
    cn_jw_key(w, "status");
    status_json(e, w, true);
    cn_jw_key(w, "phone_link");
    cn_jw_obj(w);
    link_json(e, w);
    cn_jw_end_obj(w);
    lock(e);
    cn_jw_key(w, "settings");
    settings_json(e, w);
    cn_jw_key(w, "car");
    cn_jw_obj(w);
    char model[12], hex[12];
    snprintf(model, sizeof(model), "%.11s", e->vin);
    cn_jw_kstr(w, "vin_model", model);
    cn_jw_kstr(w, "profile", e->profile->id);
    cn_jw_kstr(w, "profile_hash", e->profile->hash);
    cn_jw_kint(w, "can_bitrate", e->can_bitrate);
    cn_jw_kint(w, "can_id_bits", e->can_ext ? 29 : 11);
    snprintf(hex, sizeof(hex), "%X", (unsigned)e->obd_rx);
    cn_jw_kstr(w, "standard_readings_from", hex);
    cn_jw_key(w, "standard_units");
    cn_jw_arr(w);
    for (int i = 0; i < e->obd_nseen; i++) {
        snprintf(hex, sizeof(hex), "%X", (unsigned)e->obd_seen[i]);
        cn_jw_str(w, hex);
    }
    cn_jw_end_arr(w);
    cn_jw_key(w, "pid_support");
    cn_jw_arr(w);
    for (int i = 0; i < 7; i++) {
        snprintf(hex, sizeof(hex), "%08X", (unsigned)e->pid_support[i]);
        cn_jw_str(w, hex);
    }
    cn_jw_end_arr(w);
    cn_jw_end_obj(w);
    cn_jw_key(w, "requests");
    support_requests(e, w);
    cn_buf ev_text;
    cn_buf_init(&ev_text);
    for (int k = 0; k < e->ev_count; k++) {
        const cn_event *ev = &e->events[(e->ev_head - 1 - k + CN_EVENTS * 2) % CN_EVENTS];
        char ts[24] = "-";
        if (ev->t_wall > 0) cn_iso8601(ev->t_wall, ts);
        cn_buf_printf(&ev_text, "%s +%llds %c %s\n", ts, (long long)(ev->t_mono / 1000), ev->level, ev->text);
    }
    unlock(e);
    cn_redact_text(e, &ev_text);
    cn_jw_key(w, "events");
    cn_jw_arr(w);
    for (char *line = ev_text.p; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        cn_jw_str(w, line);
        line = nl ? nl + 1 : NULL;
    }
    cn_jw_end_arr(w);
    cn_buf_free(&ev_text);
    cn_jw_end_obj(w);
}

static void snapshot_json(cn_engine *e, cn_jw *w)
{
    char when[24] = "";
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    if (wall > 0) cn_iso8601(wall, when);
    cn_api_resp tmp;
    cn_jw_obj(w);
    cn_jw_kstr(w, "kind", "canary-snapshot");
    cn_jw_kstr(w, "about", "Every reading, check and code at this moment (best taken with the engine running), with the car's "
                           "self-tests, battery and service counters. Values are metric.");
    cn_jw_kstr(w, "made", when);
    cn_jw_kstr(w, "firmware", CN_FW_VERSION);
    cn_jw_key(w, "status");
    status_json(e, w, true);
    static void (*const parts[])(cn_engine *, cn_api_resp *) = {api_findings, api_dtcs};
    static const char *const names[] = {"findings", "codes"};
    for (int i = 0; i < 2; i++) {
        memset(&tmp, 0, sizeof(tmp));
        parts[i](e, &tmp);
        cn_jw_key(w, names[i]);
        if (tmp.body.p) cn_jw_raw(w, tmp.body.p);
        else cn_jw_null(w);
        cn_buf_free(&tmp.body);
    }
    memset(&tmp, 0, sizeof(tmp));
    cn_api_req sreq = {.method = "GET", .path = "/api/signals", .query = "available=1"};
    api_signals(e, &sreq, &tmp);
    cn_jw_key(w, "readings");
    if (tmp.body.p) cn_jw_raw(w, tmp.body.p);
    else cn_jw_null(w);
    cn_buf_free(&tmp.body);
    lock(e);
    cn_jw_key(w, "self_tests");
    cn_json_selftests(e, w);
    cn_jw_key(w, "battery");
    cn_jw_obj(w);
    cn_jw_knum(w, "rest_v", e->bat_rest_v, 2);
    cn_jw_knum(w, "crank_v", e->bat_crank_v, 2);
    cn_jw_knum(w, "off_h", e->bat_off_h, 1);
    cn_jw_end_obj(w);
    cn_jw_key(w, "service");
    cn_json_service(e, w);
    unlock(e);
    cn_jw_end_obj(w);
}

/* A text as an array of its lines: the newest `most` of them, or those in its last `bytes`; 0 = no such limit. */
static void jw_lines(cn_jw *w, cn_buf *text, int most, size_t bytes)
{
    size_t start = bytes && text->len > bytes ? text->len - bytes : 0;
    while (start && start < text->len && text->p[start - 1] != '\n') start++;
    int lines = 0;
    for (size_t i = start; i < text->len; i++)
        if (text->p[i] == '\n') lines++;
    int skip = most && lines > most ? lines - most : 0;
    cn_jw_arr(w);
    char *line = text->p ? text->p + start : NULL;
    while (line && *line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (skip > 0) skip--;
        else if (*line) cn_jw_str(w, line);
        line = nl ? nl + 1 : NULL;
    }
    cn_jw_end_arr(w);
}

static void api_support_file(cn_engine *e, const char *what, cn_api_resp *r)
{
    char day[12];
    today(e, day);
    cn_jw w;
    cn_jw_init(&w, &r->body);
    if (!strcmp(what, "debug")) {
        debug_json(e, &w);
        snprintf(r->download_name, sizeof(r->download_name), "canary-debug-%s.json", day);
    } else if (!strcmp(what, "snapshot")) {
        snapshot_json(e, &w);
        snprintf(r->download_name, sizeof(r->download_name), "canary-snapshot-%s.json", day);
    } else if (!strcmp(what, "log")) {
        cn_support_log(e, &r->body);
        r->content_type = "text/plain; charset=utf-8";
        snprintf(r->download_name, sizeof(r->download_name), "canary-log-%s.txt", day);
    } else if (!strcmp(what, "trace")) {
        cn_trace_save(e, true);
        cn_trace_text(e, &r->body);
        if (!r->body.len) cn_buf_puts(&r->body, "Debug mode is off and nothing was recorded. Switch it on under Settings > Help and support, "
                                                "repeat what goes wrong, and download this again.\n");
        r->content_type = "text/plain; charset=utf-8";
        snprintf(r->download_name, sizeof(r->download_name), "canary-trace-%s.txt", day);
    } else {
        /* everything above in one file, the log as lines: the one thing to attach to a problem report */
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "kind", "canary-support");
        cn_jw_kstr(&w, "firmware", CN_FW_VERSION);
        cn_buf text;
        cn_buf_init(&text);
        cn_crash_text(e, &text); /* the last two crashes; nothing when there were none */
        if (text.len) {
            cn_jw_key(&w, "crash");
            jw_lines(&w, &text, 0, 0);
        }
        cn_buf_free(&text);
        cn_jw_key(&w, "debug");
        debug_json(e, &w);
        cn_jw_key(&w, "snapshot");
        snapshot_json(e, &w);
        cn_buf_init(&text);
        cn_support_log(e, &text);
        cn_jw_key(&w, "log");
        jw_lines(&w, &text, 3000, 0); /* plenty; the log on its own has all of them */
        cn_buf_free(&text);
        /* and the end of debug mode's record, when it was on */
        cn_trace_save(e, true);
        cn_buf_init(&text);
        cn_trace_text(e, &text);
        cn_jw_key(&w, "trace");
        jw_lines(&w, &text, 0, 400 * 1024);
        cn_buf_free(&text);
        cn_jw_end_obj(&w);
        snprintf(r->download_name, sizeof(r->download_name), "canary-support-%s.json", day);
    }
}

static void api_report_file(cn_engine *e, cn_api_resp *r)
{
    lock(e);
    cn_report *rp = e->report;
    if (!rp || !rp->done || (!rp->file[0] && !rp->mem)) {
        unlock(e);
        fail(r, 404, "There is no vehicle report yet. Run the test first.");
        return;
    }
    cn_strlcpy(r->download_name, rp->name, sizeof(r->download_name));
    if (rp->file[0]) cn_strlcpy(r->send_file, rp->file, sizeof(r->send_file));
    else cn_buf_put(&r->body, rp->mem, rp->size);
    unlock(e);
}

static void api_report_start(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    cJSON *d = cJSON_Parse(req->body ? req->body : "");
    const cJSON *plan = cJSON_GetObjectItemCaseSensitive(d, "plan");
    static const char *const names[] = {"quick", "standard", "thorough", "everything"};
    int which = CN_RPT_STANDARD;
    for (int i = 0; i < 4 && cJSON_IsString(plan); i++)
        if (!strcmp(plan->valuestring, names[i])) which = i;
    cJSON_Delete(d);
    const char *why = cn_report_start(e, which);
    if (why) fail(r, 409, why);
    else ok_only(r);
}

static void api_time(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    cJSON *d = cJSON_Parse(req->body ? req->body : "");
    const cJSON *u = cJSON_GetObjectItemCaseSensitive(d, "unix"), *tz = cJSON_GetObjectItemCaseSensitive(d, "tz_offset_min");
    bool tz_changed = false;
    if (cJSON_IsNumber(tz) && fabs(tz->valuedouble) <= 900) {
        lock(e);
        tz_changed = e->cfg.tz_offset_min != (int)tz->valuedouble;
        e->cfg.tz_offset_min = (int)tz->valuedouble;
        unlock(e);
    }
    if (cJSON_IsNumber(u) && u->valuedouble > 1700000000 && u->valuedouble < 4e9 && e->pf.set_wall_s) {
        /* a browser or phone clock is good enough to start with; a server clock will refine it */
        if (e->pf.wall_s(e->pf.ctx) <= 0) cn_engine_set_clock(e, (int64_t)u->valuedouble, req->phone_app ? "the phone" : "the browser");
    }
    cJSON_Delete(d);
    if (tz_changed) cn_engine_save_config(e);
    ok_only(r);
}

/* How the phone link has been doing: counts since the start, and the last connections with why each ended. */
static void link_json(cn_engine *e, cn_jw *wp)
{
    lock(e);
    cn_jw w = *wp;
    const cn_link_stats *st = &e->link;
    int64_t now = now_ms(e);
    cn_jw_kint(&w, "collecting", e->outbox.phones);
    cn_jw_kstr(&w, "phone", e->outbox.phone);
    /* the one phone that has CANary */
    cn_jw_key(&w, "seat");
    cn_jw_obj(&w);
    bool taken = cn_seat_taken(e);
    cn_jw_kbool(&w, "taken", taken);
    if (taken) {
        cn_jw_kstr(&w, "phone", e->seat.phone);
        cn_jw_kbool(&w, "connected", e->seat.link != NULL || e->seat.local);
        cn_jw_kint(&w, "since_s", (now - e->seat.since_ms) / 1000);
    }
    cn_jw_kint(&w, "changes", e->seat.changes);
    cn_jw_kint(&w, "turned_away", e->seat.turned);
    cn_jw_end_obj(&w);
    cn_jw_kint(&w, "connects", st->connects);
    cn_jw_kint(&w, "sign_ins", st->signins);
    cn_jw_kint(&w, "refused", st->refused);
    cn_jw_kint(&w, "send_failures", st->tx_fails);
    cn_jw_kint(&w, "uploads_through_phone", st->relays);
    cn_jw_kint(&w, "uploads_failed", st->relay_fails);
    cn_jw_key(&w, "sessions");
    cn_jw_arr(&w);
    for (int k = 0; k < st->count; k++) {
        const cn_link_session *s = &st->s[(st->head - 1 - k + CN_LINK_SESSIONS * 2) % CN_LINK_SESSIONS];
        cn_jw_obj(&w);
        cn_jw_kint(&w, "at", s->wall);
        cn_jw_kint(&w, "uptime_s", (s->mono - e->boot_mono) / 1000);
        cn_jw_kint(&w, "secs", s->reason ? s->secs : (uint32_t)((now - s->mono) / 1000));
        cn_jw_kint(&w, "reason", s->reason);
        cn_jw_kint(&w, "stage", s->stage);
        cn_jw_kint(&w, "rx", s->rx);
        cn_jw_kint(&w, "tx", s->tx);
        cn_jw_kint(&w, "requests", s->reqs);
        cn_jw_kstr(&w, "phone", s->phone);
        cn_jw_end_obj(&w);
    }
    cn_jw_end_arr(&w);
    *wp = w;
    unlock(e);
}

static bool route(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    const char *p = req->path + 5;
    bool get = !strcmp(req->method, "GET"), post = !strcmp(req->method, "POST");

    if (cn_outbox_api(e, req, r) || cn_trace_api(e, req, r)) {
        /* what a phone does in the background */
    } else if (get && !strcmp(p, "status")) {
        api_status(e, r);
    } else if (get && !strcmp(p, "live")) {
        api_live(e, r);
    } else if (get && !strcmp(p, "signals")) {
        api_signals(e, req, r);
    } else if (get && !strcmp(p, "findings")) {
        api_findings(e, r);
    } else if (get && !strcmp(p, "dtcs")) {
        api_dtcs(e, r);
    } else if (get && !strcmp(p, "trips")) {
        api_trips(e, r);
    } else if (get && !strncmp(p, "trips/", 6)) {
        char id[40];
        const char *rest = strchr(p + 6, '/');
        size_t n = rest ? (size_t)(rest - (p + 6)) : strlen(p + 6);
        if (n >= sizeof(id)) n = sizeof(id) - 1;
        memcpy(id, p + 6, n);
        id[n] = 0;
        if (rest && !strcmp(rest, "/series")) {
            api_series(e, id, req, r);
        } else {
            bool raw = rest && !strcmp(rest, "/log");
            char *path = cn_trip_path(e, id, raw ? "cnl" : "json");
            if (!path || (rest && !raw)) {
                fail(r, 404, "That drive is not on the device.");
            } else {
                cn_strlcpy(r->send_file, path, sizeof(r->send_file));
                r->redact_vin = true; /* a recording names the car in its header; a shared copy keeps only the model part */
                if (raw) {
                    r->content_type = "text/plain";
                    snprintf(r->download_name, sizeof(r->download_name), "canary-drive-%s.cnl", id);
                    lock(e);
                    if (e->trip.active && e->trip.f && !strcmp(e->trip.id, id)) fflush(e->trip.f);
                    unlock(e);
                }
            }
            free(path);
        }
    } else if (get && !strcmp(p, "config")) {
        api_config_get(e, r);
    } else if (post && !strcmp(p, "config")) {
        api_config_post(e, req, r);
    } else if (get && !strcmp(p, "profile")) {
        /* the vehicle profile in use, with inheritance resolved: what Glovebox receives, and a help when writing one */
        lock(e);
        cn_buf_puts(&r->body, e->profile->resolved_json ? e->profile->resolved_json : "{}");
        snprintf(r->download_name, sizeof(r->download_name), "canary-profile-%s.json", e->profile->id);
        unlock(e);
    } else if (get && !strcmp(p, "units")) {
        api_units(e, r);
    } else if (get && (!strcmp(p, "support/debug") || !strcmp(p, "support/snapshot") || !strcmp(p, "support/log") ||
                       !strcmp(p, "support/trace") || !strcmp(p, "support/bundle"))) {
        api_support_file(e, p + 8, r);
    } else if (get && !strcmp(p, "report")) {
        cn_jw w;
        cn_jw_init(&w, &r->body);
        cn_json_report_status(e, &w);
    } else if (get && !strcmp(p, "report/file")) {
        api_report_file(e, r);
    } else if (post && !strcmp(p, "report/start")) {
        api_report_start(e, req, r);
    } else if (post && !strcmp(p, "report/stop")) {
        cn_report_stop(e, "Stopped from the page.");
        ok_only(r);
    } else if (get && !strcmp(p, "events")) {
        api_events(e, r);
    } else if (get && !strcmp(p, "support")) {
        api_support(e, r);
    } else if (get && !strcmp(p, "devicelog")) {
        /* the whole log, as a person shares it: without the VIN's serial part, network names or the server */
        api_support_file(e, "log", r);
    } else if (post && !strcmp(p, "sync")) {
        lock(e);
        e->sync.force = true;
        e->sync.last_error[0] = 0;
        unlock(e);
        ok_only(r);
    } else if (post && !strcmp(p, "wake")) {
        e->wake_request = true;
        ok_only(r);
    } else if (post && !strcmp(p, "reboot")) {
        e->reboot_requested = true;
        ok_only(r);
    } else if (post && !strcmp(p, "storage/format")) {
        if (e->trip.active) {
            fail(r, 409, "a trip is being recorded");
        } else {
            e->format_requested = true;
            ok_only(r);
        }
    } else if (get && !strcmp(p, "link")) {
        /* pairing a phone over Bluetooth */
        cn_jw w;
        cn_jw_init(&w, &r->body);
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "code", e->link_code);
        int phones = cn_link_phone_count(e);
        cn_jw_kint(&w, "phones", phones);
        /* the first phone pairs without the code */
        cn_jw_kbool(&w, "open_setup", phones == 0 && !e->phones_forgotten);
        cn_jw_kint(&w, "v", 2);
        link_json(e, &w);
        cn_jw_end_obj(&w);
    } else if (post && !strcmp(p, "link/new-code") && !req->phone_app) {
        cn_link_forget_phones(e);
        cn_link_new_code(e);
        ok_only(r);
    } else if (post && !strcmp(p, "mark")) {
        /* "Mark this moment": a marker in the drive being recorded, with an optional note */
        cJSON *d = cJSON_Parse(req->body ? req->body : "");
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(d, "note");
        char note[120] = "";
        if (cJSON_IsString(n)) cn_strlcpy(note, n->valuestring, sizeof(note));
        cJSON_Delete(d);
        double at = cn_trip_mark(e, note);
        cn_trace(e, "mark", "%s", note[0] ? note : "moment marked");
        if (at < 0 && e->trace.on) {
            cn_buf_puts(&r->body, "{\"ok\":true,\"at_s\":null}"); /* no drive, but it is in debug mode's record */
        } else if (at < 0) {
            fail(r, 409, "No drive is being recorded right now.");
        } else {
            char buf[64];
            snprintf(buf, sizeof(buf), "{\"ok\":true,\"at_s\":%.0f}", at);
            cn_buf_puts(&r->body, buf);
        }
    } else if (post && !strcmp(p, "codes/clear")) {
        cJSON *d = cJSON_Parse(req->body ? req->body : "");
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(d, "confirm");
        bool confirmed = cJSON_IsString(c) && !strcmp(c->valuestring, "clear");
        cJSON_Delete(d);
        if (!req->phone_app) {
            fail(r, 403, "Trouble codes can only be cleared from the Glovebox phone app.");
        } else if (!confirmed) {
            fail(r, 400, "Send {\"confirm\":\"clear\"} after the person has confirmed.");
        } else {
            char why[160] = "";
            cn_buf cleared;
            cn_buf_init(&cleared);
            if (cn_clear_codes(e, why, sizeof(why), &cleared) != 0) {
                fail(r, 409, why);
            } else {
                cn_buf_puts(&r->body, "{\"ok\":true,\"cleared\":");
                cn_buf_put(&r->body, cleared.p ? cleared.p : "[]", cleared.len);
                cn_buf_puts(&r->body, "}");
            }
            cn_buf_free(&cleared);
        }
    } else if (post && !strcmp(p, "time")) {
        api_time(e, req, r);
    } else if (post && !strcmp(p, "diag/request")) {
        api_diag(e, req, r);
    } else if (get && !strcmp(p, "selftests")) {
        cn_jw w;
        cn_jw_init(&w, &r->body);
        lock(e);
        cn_jw_obj(&w);
        cn_jw_kint(&w, "read_at", e->selftests_wall);
        cn_jw_key(&w, "tests");
        cn_json_selftests(e, &w);
        cn_jw_key(&w, "battery");
        cn_jw_obj(&w);
        cn_jw_knum(&w, "rest_v", e->bat_rest_v, 2);
        cn_jw_knum(&w, "crank_v", e->bat_crank_v, 2);
        cn_jw_knum(&w, "off_h", e->bat_off_h, 1);
        cn_jw_end_obj(&w);
        cn_jw_key(&w, "service");
        cn_json_service(e, &w);
        cn_jw_end_obj(&w);
        unlock(e);
    } else if (get && !strcmp(p, "discover")) {
        api_discover_get(e, r);
    } else if (post && !strcmp(p, "discover")) {
        api_discover_post(e, req, r);
    } else {
        return false; /* let the platform try (Wi-Fi scan, firmware update) before answering 404 */
    }
    return true;
}

/* ───────────── answers in parts ───────────── */

typedef struct {
    long offset, length;
    char key[200];
} part_t;

/* "offset" and "length" on a GET: which part of the answer is wanted. The key names the answer without them. */
static bool part_parse(const cn_api_req *req, part_t *pt)
{
    char v[24];
    bool asked = false;
    memset(pt, 0, sizeof(*pt));
    if (strcmp(req->method, "GET") != 0 || !req->query) return false;
    if (cn_query_get(req->query, "offset", v, sizeof(v))) {
        pt->offset = atol(v);
        asked = true;
    }
    if (cn_query_get(req->query, "length", v, sizeof(v))) {
        pt->length = atol(v);
        asked = true;
    }
    if (!asked) return false;
    if (pt->offset < 0) pt->offset = 0;
    if (pt->length <= 0 || pt->length > CN_API_PART) pt->length = CN_API_PART;
    size_t o = (size_t)snprintf(pt->key, sizeof(pt->key), "%s?", req->path);
    const char *q = req->query;
    while (*q && o < sizeof(pt->key) - 1) {
        const char *amp = strchr(q, '&');
        size_t seg = amp ? (size_t)(amp - q) : strlen(q);
        if (strncmp(q, "offset=", 7) != 0 && strncmp(q, "length=", 7) != 0 && seg + 1 < sizeof(pt->key) - o) {
            memcpy(pt->key + o, q, seg);
            o += seg;
            pt->key[o++] = '&';
            pt->key[o] = 0;
        }
        if (!amp) break;
        q = amp + 1;
    }
    return true;
}

static void part_of(cn_api_resp *r, const char *body, size_t len, const part_t *pt)
{
    size_t from = (size_t)pt->offset < len ? (size_t)pt->offset : len;
    size_t n = len - from < (size_t)pt->length ? len - from : (size_t)pt->length;
    cn_buf_put(&r->body, body + from, n);
    r->total = (long)len;
}

/* A later part of an answer made a moment ago comes from the copy kept then: its parts have to fit together. A copy
 * goes two minutes after it was last asked for, so a slow link or a drop on the way does not mix two versions. */
static bool part_from_copy(cn_engine *e, const part_t *pt, cn_api_resp *r)
{
    bool hit = false;
    lock(e);
    for (int i = 0; i < CN_PARTS_KEPT && !hit; i++) {
        cn_kept_answer *k = &e->parts[i];
        if (!k->body || strcmp(k->key, pt->key) != 0 || now_ms(e) - k->ms >= CN_PARTS_KEPT_MS) continue;
        r->status = 200;
        r->content_type = "application/octet-stream";
        part_of(r, k->body, k->len, pt);
        k->ms = now_ms(e);
        hit = true;
    }
    unlock(e);
    return hit;
}

static void part_apply(cn_engine *e, const part_t *pt, cn_api_resp *r)
{
    if (r->send_file[0]) {
        long size = cn_file_size(r->send_file);
        r->file_offset = pt->offset;
        r->file_length = size >= 0 && pt->offset >= size ? -1 : pt->length; /* -1: past the end, nothing */
        r->total = size;
        return;
    }
    size_t len = r->body.len;
    char *whole = cn_buf_take(&r->body);
    cn_buf_init(&r->body);
    part_of(r, whole ? whole : "", len, pt);
    lock(e);
    /* kept for the parts that follow: in the place of an earlier copy of the same, a free one, or the oldest */
    cn_kept_answer *k = NULL;
    for (int i = 0; i < CN_PARTS_KEPT; i++) {
        cn_kept_answer *c = &e->parts[i];
        if (c->body && now_ms(e) - c->ms >= CN_PARTS_KEPT_MS) {
            free(c->body);
            memset(c, 0, sizeof(*c));
        }
        if (c->body && !strcmp(c->key, pt->key)) {
            k = c;
            break;
        }
        if (!k || (k->body && (!c->body || c->ms < k->ms))) k = c;
    }
    free(k->body);
    k->body = whole;
    k->len = len;
    cn_strlcpy(k->key, pt->key, sizeof(k->key));
    k->ms = now_ms(e);
    unlock(e);
}

/* What a phone does by itself in the background. It is no sign that someone is looking: it must not keep
 * the car's bus polled with the engine off, or the device awake. */
static bool background(const char *path)
{
    static const char *const paths[] = {"/api/outbox", "/api/outbox/file", "/api/outbox/ack", "/api/checkin", "/api/trace", "/api/time", "/api/link", "/api/profile"};
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++)
        if (!strcmp(path, paths[i])) return true;
    return false;
}

bool cn_api_handle(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    if (strncmp(req->path, "/api/", 5) != 0) return false;
    part_t pt;
    bool part = part_parse(req, &pt);
    if (!background(req->path)) e->last_ui_ms = now_ms(e);
    if (part && pt.offset > 0 && part_from_copy(e, &pt, r)) return true;
    r->status = 200;
    r->content_type = "application/json";
    if (!route(e, req, r)) {
        /* the platform's own routes: system details, Wi-Fi scan, firmware updates */
        r->status = 200;
        r->content_type = "application/json";
        if (!e->pf.api || !e->pf.api(e->pf.ctx, req, r)) return false;
    }
    if (r->body.oom) {
        cn_buf_free(&r->body);
        fail(r, 500, "CANary ran out of memory making that answer.");
    }
    if (part && r->status == 200) part_apply(e, &pt, r);
    return true;
}

long cn_file_size(const char *path)
{
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (!f) return -1;
    long n = -1;
    if (fseek(f, 0, SEEK_END) == 0) n = ftell(f);
    fclose(f);
    return n;
}

static bool vin_char(char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z' && c != 'I' && c != 'O' && c != 'Q'); }

void cn_redact_vin(char *buf, size_t n, const char *vin)
{
    if (!buf) return;
    /* this car's VIN wherever it appears, and anything else shaped like one (17 VIN characters in a row) */
    size_t run = 0;
    for (size_t i = 0; i < n; i++) {
        run = vin_char(buf[i]) ? run + 1 : 0;
        if (run == 17 && (i + 1 == n || !vin_char(buf[i + 1]))) memset(buf + i - 5, '*', 6);
    }
    size_t vl = vin ? strlen(vin) : 0;
    if (vl != 17) return;
    for (size_t i = 0; i + 17 <= n; i++)
        if (!memcmp(buf + i, vin, 11) && !memcmp(buf + i + 11, vin + 11, 6)) memset(buf + i + 11, '*', 6);
}

char *cn_file_window(FILE *f, long off, size_t len, char *buf, size_t *got, const char *vin)
{
    *got = 0;
    long from = off > CN_REDACT_MARGIN ? off - CN_REDACT_MARGIN : 0;
    size_t lead = (size_t)(off - from);
    if (!f || fseek(f, from, SEEK_SET) != 0) return buf + lead;
    size_t n = fread(buf, 1, lead + len + CN_REDACT_MARGIN, f);
    cn_redact_vin(buf, n, vin);
    if (n > lead) *got = n - lead > len ? len : n - lead;
    return buf + lead;
}
