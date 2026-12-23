/* Server sync: odometer on every Wi-Fi connection, then trip logs.
 * Speaks to Glovebox with CANary support (/api/canary/…) and falls back to
 * the plain LubeLogger odometer API when that is all the server offers.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"

#include "cJSON.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CHUNK (128 * 1024)      /* over Wi-Fi: every request is a new https connection, so few and large */
#define CHUNK_PHONE (16 * 1024) /* through a phone: small enough to be over in a second, and to lose little */
#define PACK_FROM (32 * 1024)   /* a shorter drive goes as it was recorded */
#define HELD_SKIP_S (30 * 60)   /* a drive a phone has just taken is its to deliver; after this it goes over Wi-Fi too */
#define KM_PER_MILE 1.609344

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

static void set_error(cn_engine *e, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void set_error(cn_engine *e, const char *fmt, ...)
{
    char msg[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    lock(e);
    bool changed = strcmp(e->sync.last_error, msg) != 0;
    cn_strlcpy(e->sync.last_error, msg, sizeof(e->sync.last_error));
    unlock(e);
    if (changed) cn_log(e, 'w', "Sync: %s", msg);
    else cn_trace(e, "sync", "%s", msg);
}

static int request(cn_engine *e, const char *method, const char *path, const char *ctype, const void *body, size_t len,
                   cn_http_resp *resp)
{
    char url[400];
    snprintf(url, sizeof(url), "%s%s", e->cfg.gb_url, path);
    cn_http_req req = {.method = method, .url = url, .api_key = e->cfg.gb_api_key, .content_type = ctype, .body = body,
                       .body_len = len, .timeout_ms = 20000};
    memset(resp, 0, sizeof(*resp));
    int64_t t0 = now_ms(e);
    int rc = e->pf.http ? e->pf.http(e->pf.ctx, &req, resp) : -1;
    e->sync.last_activity_ms = now_ms(e);
    cn_trace(e, "http", "%s %.110s body=%u -> %d in %lldms%s", method, path, (unsigned)len, rc == 0 ? resp->status : -1,
             (long long)(now_ms(e) - t0), e->net.via_phone ? " (phone)" : "");
    if (rc != 0) {
        resp->status = -1;
        return -1;
    }
    /* Any contact with the server is a chance to set the clock (and to date drives recorded without it). */
    if (resp->server_time > 0) cn_engine_set_clock(e, resp->server_time, "the server");
    return resp->status;
}

static bool looks_like_html(const cn_http_resp *r)
{
    const char *p = r->body ? r->body : "";
    while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
    return *p == '<';
}

static bool is_redirect(int status) { return status == 301 || status == 302 || status == 303 || status == 307 || status == 308; }

/* Glovebox and LubeLogger answer a missing or wrong key by sending the caller to their login page. */
static bool sent_to_login(int status, const cn_http_resp *r)
{
    if (is_redirect(status)) return !r->location[0] || strstr(r->location, "ogin") != NULL;
    return status == 200 && looks_like_html(r);
}

static const char *explain(const cn_engine *e, int status, const cn_http_resp *r)
{
    if (status < 0) return "server not reachable";
    if (status == 401 || status == 403) return "API key rejected (needs the Editor role)";
    if (sent_to_login(status, r)) return e->cfg.gb_api_key[0] ? "the server asked for a login: the API key was not accepted" : "the server asked for a login: it needs an API key";
    if (is_redirect(status)) return !strncmp(r->location, "https://", 8) ? "the server moved to https: start the address with https://" : "the server redirects elsewhere: check the address";
    if (status == 404) return "not found (check the server address and vehicle)";
    return "unexpected reply";
}

static long json_long(const char *body, const char *key, long dflt);

/* Decide what the server speaks. */
static int detect_mode(cn_engine *e)
{
    cn_http_resp r;
    int st = request(e, "GET", "/api/canary/hello", NULL, NULL, 0, &r);
    int mode = CN_SYNC_NONE;
    if (st == 200 && !looks_like_html(&r) && r.body && strstr(r.body, "canary_api")) {
        mode = CN_SYNC_CANARY;
        /* from Glovebox 0.14 the VIN says which car it is; before, the vehicle's number has to */
        if (e->cfg.gb_vehicle_id <= 0 && json_long(r.body, "routes_by_vin", 0) <= 0) {
            set_error(e, "this Glovebox needs the vehicle's number");
            mode = CN_SYNC_NONE;
        }
    } else if (st < 0) {
        set_error(e, "%s", explain(e, st, &r));
    } else if (st == 401 || st == 403 || is_redirect(st) || sent_to_login(st, &r)) {
        set_error(e, "%s", explain(e, st, &r));
    } else if (e->cfg.gb_vehicle_id <= 0) {
        set_error(e, "this server needs the vehicle's number");
    } else {
        /* no CANary endpoints: is it at least a LubeLogger-compatible server? */
        free(r.body);
        char path[96];
        snprintf(path, sizeof(path), "/api/vehicle/odometerrecords/latest?vehicleId=%d", e->cfg.gb_vehicle_id);
        st = request(e, "GET", path, NULL, NULL, 0, &r);
        if (st == 200 && !looks_like_html(&r))
            mode = CN_SYNC_LUBELOGGER;
        else
            set_error(e, "%s", explain(e, st, &r));
    }
    free(r.body);
    return mode;
}

/* LubeLogger knows a car by its number only, so the number has to be this car's: CANary may have been moved. */
static bool number_fits(cn_engine *e)
{
    const char *vin = cn_car_vin(e);
    if (e->cfg.gb_vin[0]) return !strcmp(e->cfg.gb_vin, vin);
    if (!vin[0]) return true;
    lock(e);
    cn_strlcpy(e->cfg.gb_vin, vin, sizeof(e->cfg.gb_vin));
    unlock(e);
    cn_engine_save_config(e);
    return true;
}

static bool odometer_lubelogger(cn_engine *e, double odo_km)
{
    if (!number_fits(e)) {
        set_error(e, "odometer: this is another car than the one set up for Glovebox. Pick its vehicle under Settings, Glovebox");
        return false;
    }
    bool miles = strcmp(e->cfg.odo_unit, "km") != 0;
    /* whole units, never rounded up: the way an odometer reads, and the way Glovebox records it */
    long value = (long)floor((miles ? odo_km / KM_PER_MILE : odo_km) + 1e-6) + e->cfg.odo_offset;
    char path[112];
    cn_http_resp r;
    snprintf(path, sizeof(path), "/api/vehicle/odometerrecords/latest?vehicleId=%d", e->cfg.gb_vehicle_id);
    int st = request(e, "GET", path, NULL, NULL, 0, &r);
    if (st != 200 || looks_like_html(&r)) {
        set_error(e, "odometer: %s", explain(e, st, &r));
        free(r.body);
        return false;
    }
    const char *p = r.body ? r.body : "0";
    while (*p == '"' || *p == ' ') p++;
    double latest = strtod(p, NULL);
    free(r.body);
    if ((double)value <= latest) return true; /* never write a lower or duplicate reading */

    int64_t wall = e->pf.wall_s(e->pf.ctx);
    char iso[24] = "";
    if (wall > 1700000000) cn_iso8601(wall + (int64_t)e->cfg.tz_offset_min * 60, iso);
    iso[10] = 0; /* yyyy-MM-dd in local time */
    if (!iso[0]) {
        /* never file a reading under 1970: wait until the clock is set (by the server, Wi-Fi time or the page) */
        set_error(e, "odometer: the device does not know today's date yet");
        return false;
    }
    char body[200];
    int n = snprintf(body, sizeof(body), "{\"date\":\"%s\",\"odometer\":\"%ld\",\"notes\":\"Synced by CANary\",\"tags\":\"canary\"}",
                     iso, value);
    snprintf(path, sizeof(path), "/api/vehicle/odometerrecords/add?vehicleId=%d", e->cfg.gb_vehicle_id);
    st = request(e, "POST", path, "application/json", body, (size_t)n, &r);
    bool ok = st == 200 && !looks_like_html(&r) && !(r.body && strstr(r.body, "\"success\":false"));
    if (!ok) set_error(e, "odometer: %s", explain(e, st, &r));
    free(r.body);
    if (ok) cn_log(e, 'i', "Odometer sent: %ld %s", value, miles ? "mi" : "km");
    return ok;
}

char *cn_sync_checkin_json(cn_engine *e)
{
    int waiting = cn_outbox_undelivered(e);
    cn_buf b;
    cn_buf_init(&b);
    cn_jw w;
    cn_jw_init(&w, &b);
    lock(e);
    cn_profile *p = e->profile;
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "device", e->device_id);
    cn_jw_kstr(&w, "name", e->cfg.device_name);
    cn_jw_kstr(&w, "fw", CN_FW_VERSION);
    cn_jw_kstr(&w, "board", e->board);
    cn_json_dongle(e, &w);
    cn_jw_kstr(&w, "vin", cn_car_vin(e));
    if (cn_car_unsure(e)) cn_jw_kbool(&w, "unsure", true); /* it was unplugged and may be in another car than before */
    cn_jw_key(&w, "profile");
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "id", p->id);
    cn_jw_kstr(&w, "name", p->name);
    cn_jw_kstr(&w, "hash", p->hash);
    cn_jw_end_obj(&w);
    double odo = cn_car_odo_km(e);
    if (e->cfg.send_odometer) {
        cn_jw_knum(&w, "odometer_km", odo, 1);
        cn_jw_kint(&w, "odometer_time", odo > 0 ? e->last_odo_wall : 0);
    }
    cn_jw_knum(&w, "battery_v", e->vbat, 2);
    cn_jw_kstr(&w, "state", cn_vs_name(e->vs));
    cn_jw_kint(&w, "time", e->pf.wall_s(e->pf.ctx));
    cn_jw_kint(&w, "tz_offset_min", e->cfg.tz_offset_min);
    cn_jw_kint(&w, "pending_trips", waiting);
    uint64_t total = 0, freeb = 0;
    if (e->pf.storage_info && e->pf.storage_info(e->pf.ctx, &total, &freeb) == 0) {
        cn_jw_key(&w, "storage");
        cn_jw_obj(&w);
        cn_jw_kint(&w, "total", (long long)total);
        cn_jw_kint(&w, "free", (long long)freeb);
        cn_jw_end_obj(&w);
    }
    cn_jw_kstr(&w, "worst", cn_sev_name(cn_worst_severity(e, NULL)));
    cn_jw_kbool(&w, "mil", e->mil);
    cn_jw_key(&w, "findings");
    cn_json_findings(e, &w);
    cn_jw_key(&w, "dtcs");
    cn_json_dtcs(e, &w);
    if (e->nselftests) {
        cn_jw_kint(&w, "selftests_time", e->selftests_wall);
        cn_jw_key(&w, "selftests");
        cn_json_selftests(e, &w);
    }
    if (!isnan(e->bat_rest_v) || !isnan(e->bat_crank_v)) {
        cn_jw_key(&w, "battery");
        cn_jw_obj(&w);
        if (!isnan(e->bat_rest_v)) cn_jw_knum(&w, "rest_v", e->bat_rest_v, 2);
        if (!isnan(e->bat_crank_v)) cn_jw_knum(&w, "crank_v", e->bat_crank_v, 2);
        if (!isnan(e->bat_off_h)) cn_jw_knum(&w, "off_h", e->bat_off_h, 1);
        cn_jw_end_obj(&w);
    }
    cn_jw_key(&w, "service");
    cn_json_service(e, &w);
    /* CANary in a phone app, reading the car through a dongle: this phone is what the drives come with */
    if (e->seat.local && e->seat.phone[0]) cn_jw_kstr(&w, "phone", e->seat.phone);
    /* lets the person's Glovebox phone app pair with this device without typing the code */
    if (e->link_code[0]) cn_jw_kstr(&w, "link_code", e->link_code); /* none where there is no Bluetooth link (the phone engine) */
    cn_jw_end_obj(&w);
    unlock(e);
    return cn_buf_take(&b);
}

/* Returns false on failure. *have_profile tells whether the server already holds our profile. */
static bool checkin(cn_engine *e, bool *have_profile)
{
    char *body = cn_sync_checkin_json(e);
    if (!body) return false;
    char path[96];
    snprintf(path, sizeof(path), "/api/canary/checkin?vehicleId=%d", e->cfg.gb_vehicle_id);
    cn_http_resp r;
    int st = request(e, "POST", path, "application/json", body, strlen(body), &r);
    free(body);
    bool ok = st == 200 && !looks_like_html(&r);
    if (ok) {
        cJSON *d = cJSON_Parse(r.body ? r.body : "");
        *have_profile = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "have_profile"));
        const cJSON *packs = cJSON_GetObjectItemCaseSensitive(d, "packed_uploads");
        e->sync.server_packs = cJSON_IsNumber(packs) && packs->valuedouble >= 1;
        if (e->sync.server_packs) cn_outbox_want(e);
        const cJSON *odo = cJSON_GetObjectItemCaseSensitive(d, "odometer");
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(odo, "recorded"))) {
            const cJSON *v = cJSON_GetObjectItemCaseSensitive(odo, "value"), *u = cJSON_GetObjectItemCaseSensitive(odo, "unit");
            cn_log(e, 'i', "Odometer recorded by the server: %.0f %s", cJSON_IsNumber(v) ? v->valuedouble : 0,
                   cJSON_IsString(u) ? u->valuestring : "");
        }
        /* The server goes by the VIN and says which car that is there: after a move the device follows by itself. */
        const cJSON *vid = cJSON_GetObjectItemCaseSensitive(d, "vehicle_id");
        const char *vin = cn_car_vin(e);
        int number = cJSON_IsNumber(vid) && vid->valuedouble > 0 && vid->valuedouble <= 1000000 && !cn_car_unsure(e) ? (int)vid->valuedouble : 0;
        if (number && (number != e->cfg.gb_vehicle_id || (vin[0] && strcmp(e->cfg.gb_vin, vin) != 0))) {
            lock(e);
            int before = e->cfg.gb_vehicle_id;
            e->cfg.gb_vehicle_id = number;
            cn_strlcpy(e->cfg.gb_vin, vin, sizeof(e->cfg.gb_vin));
            unlock(e);
            const cJSON *vname = cJSON_GetObjectItemCaseSensitive(d, "vehicle");
            if (before != number)
                cn_log(e, 'i', "Glovebox knows this car as %s (vehicle %d, was %d)", cJSON_IsString(vname) ? vname->valuestring : "another one", number, before);
            cn_engine_save_config(e);
        }
        /* A server that knows its time zone says what the offset is today, which keeps the device
         * right across daylight saving changes without anyone opening its page. */
        const cJSON *tz = cJSON_GetObjectItemCaseSensitive(d, "tz_offset_min");
        bool tz_changed = false;
        if (cJSON_IsNumber(tz) && fabs(tz->valuedouble) <= 900) {
            lock(e);
            tz_changed = e->cfg.tz_offset_min != (int)tz->valuedouble;
            e->cfg.tz_offset_min = (int)tz->valuedouble;
            unlock(e);
        }
        cJSON_Delete(d);
        if (tz_changed) {
            cn_log(e, 'i', "Time zone offset is now %d min (from the server)", e->cfg.tz_offset_min);
            cn_engine_save_config(e);
        }
    } else {
        set_error(e, "check-in: %s", explain(e, st, &r));
    }
    free(r.body);
    return ok;
}

static bool upload_profile(cn_engine *e)
{
    lock(e);
    char *json = strdup(e->profile->resolved_json);
    char hash[12];
    cn_strlcpy(hash, e->profile->hash, sizeof(hash));
    unlock(e);
    if (!json) return false;
    if (e->net.via_phone && strlen(json) > 60 * 1024) {
        /* an app from before 0.12 throws a message this size away and says nothing. A newer one fetches the profile itself. */
        if (!e->sync.profile_skipped) cn_log(e, 'i', "The vehicle profile is too big for this phone app; it goes over Wi-Fi, or with a newer app");
        e->sync.profile_skipped = true;
        free(json);
        return true;
    }
    char path[96];
    snprintf(path, sizeof(path), "/api/canary/profile?hash=%s", hash);
    cn_http_resp r;
    int st = request(e, "PUT", path, "application/json", json, strlen(json), &r);
    free(json);
    free(r.body);
    if (st != 200) {
        set_error(e, "profile upload failed (%d)", st);
        return false;
    }
    return true;
}

static long json_long(const char *body, const char *key, long dflt)
{
    cJSON *d = cJSON_Parse(body ? body : "");
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(d, key);
    long out = cJSON_IsNumber(v) && fabs(v->valuedouble) < 4e15 ? (long)v->valuedouble : dflt;
    cJSON_Delete(d);
    return out;
}

static void unpack_files(cn_engine *e, const char *id)
{
    char *z = cn_trip_path(e, id, "cnz"), *sum = cn_trip_path(e, id, "cns");
    if (z) remove(z);
    if (sum) remove(sum);
    free(z);
    free(sum);
}

/* Not this drive, not now: someone else is sending it (409: two phones had it copied, or a phone and CANary's own
 * Wi-Fi), or it is of a car this key may not change (403: one of someone else's on the same server). Nothing is wrong
 * with the others, so they go on, and this one is asked about again later. */
static bool turned_away(cn_engine *e, const cn_trip_info *ti, int st, const cn_http_resp *r)
{
    if (st != 409 && st != 403) return false;
    cJSON *d = cJSON_Parse(r->body ? r->body : "");
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(d, "code"), *by = cJSON_GetObjectItemCaseSensitive(d, "by");
    bool busy = st == 409 && cJSON_IsString(code) && !strcmp(code->valuestring, "busy");
    bool not_yours = st == 403 && cJSON_IsString(code) && !strcmp(code->valuestring, "not_yours");
    long wait = busy ? json_long(r->body, "retry_s", 90) : 3600;
    if (wait < 5 || wait > 3600) wait = 90;
    if (busy)
        cn_log(e, 'i', "Drive %s is being sent by %s already; looking again in %ld s", ti->id, cJSON_IsString(by) && by->valuestring[0] ? by->valuestring : "a phone", wait);
    else if (not_yours)
        cn_log(e, 'w', "Drive %s is of a car this key may not change; the server keeps it from being sent", ti->id);
    cJSON_Delete(d);
    if (!busy && !not_yours) return false;
    int64_t until = now_ms(e) + (int64_t)wait * 1000;
    lock(e);
    for (int i = 0; i < e->ntrips; i++)
        if (!strcmp(e->trips[i].id, ti->id)) e->trips[i].busy_ms = until;
    unlock(e);
    return true;
}

static bool upload_trip(cn_engine *e, const cn_trip_info *ti)
{
    char *file = cn_trip_path(e, ti->id, "cnl");
    if (!file) return false;
    FILE *f = fopen(file, "rb");
    if (!f) {
        /* the raw file is gone; nothing to send, stop asking */
        free(file);
        unpack_files(e, ti->id);
        cn_trip_mark_uploaded(e, ti->id, 0, true);
        return true;
    }
    fseek(f, 0, SEEK_END);
    long total = ftell(f);
    /* A server that takes packed drives gets a long one packed: about a sixth of the bytes, which over the
     * phone's Bluetooth link is the difference between minutes and most of an hour. */
    char enc[96] = "";
    long raw_size = total;
    cn_trip_info pk;
    if (e->sync.server_packs && !e->sync.pack_refused && total > PACK_FROM && cn_outbox_packed(e, ti->id, &pk)) {
        char *cnz = cn_trip_path(e, ti->id, "cnz");
        FILE *zf = cnz ? fopen(cnz, "rb") : NULL;
        if (zf) {
            fclose(f);
            f = zf;
            total = (long)pk.z_size;
            snprintf(enc, sizeof(enc), "&enc=cnz&rawsize=%ld&rawcrc=%08lx", raw_size, (unsigned long)pk.raw_crc);
        }
        free(cnz);
    }
    free(file);
    char path[300];
    cn_http_resp r;
    /* which car the drive belongs to is in its VIN; a server from before 0.14 goes by the vehicle's number alone */
    char car[64];
    snprintf(car, sizeof(car), "&device=%s&vin=%s", e->device_id, ti->vin[0] ? ti->vin : ti->unsure ? "?" : "-");
    snprintf(path, sizeof(path), "/api/canary/trips/%s/status?vehicleId=%d%s%s", ti->id, e->cfg.gb_vehicle_id, car, enc);
    int st = request(e, "GET", path, NULL, NULL, 0, &r);
    if (turned_away(e, ti, st, &r)) {
        free(r.body);
        fclose(f);
        return true;
    }
    long offset = st == 200 && !looks_like_html(&r) ? json_long(r.body, "received", 0) : -1;
    if (offset < 0) set_error(e, "trip upload: %s", explain(e, st, &r));
    bool already = false;
    if (offset >= 0) {
        cJSON *d = cJSON_Parse(r.body ? r.body : "");
        already = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "complete"));
        cJSON_Delete(d);
    }
    free(r.body);
    if (offset < 0) {
        fclose(f);
        return false;
    }
    if (already) { /* the server has all of it already (an earlier attempt finished there) */
        fclose(f);
        unpack_files(e, ti->id);
        cn_trip_mark_uploaded(e, ti->id, (uint64_t)total, true);
        return true;
    }
    if (offset > total) offset = 0;
    size_t chunk = e->net.via_phone ? CHUNK_PHONE : CHUNK;
    uint8_t *buf = malloc(chunk);
    if (!buf) {
        fclose(f);
        return false;
    }
    lock(e);
    cn_strlcpy(e->sync.uploading, ti->id, sizeof(e->sync.uploading));
    e->sync.up_total = (uint64_t)total;
    e->sync.up_done = (uint64_t)offset;
    unlock(e);
    bool ok = true, complete = false, away = false;
    int tries = 0;
    while (ok && !complete) {
        if (!e->net.connected) {
            ok = false;
            break;
        }
        fseek(f, offset, SEEK_SET);
        size_t n = fread(buf, 1, chunk, f);
        long long start = ti->start_wall;
        lock(e);
        for (int i = 0; i < e->ntrips; i++) /* the clock may have been set since this copy was taken */
            if (!strcmp(e->trips[i].id, ti->id)) start = e->trips[i].start_wall;
        unlock(e);
        snprintf(path, sizeof(path), "/api/canary/trips/%s/chunk?vehicleId=%d&offset=%ld&total=%ld&crc=%08x&start=%lld%s%s", ti->id,
                 e->cfg.gb_vehicle_id, offset, total, (unsigned)cn_crc32(0, buf, n), start, car, enc);
        st = request(e, "POST", path, "application/octet-stream", buf, n, &r);
        if ((st < 0 || st == 502 || st == 503 || st == 504) && ++tries <= 3) {
            /* a hiccup on the way (a dead spot, a server restarting) is no reason to put the whole drive off for
             * minutes: the same piece again, a little later. The server says how far it got, so nothing doubles. */
            free(r.body);
            e->pf.delay_ms(e->pf.ctx, 1500 * tries);
            continue;
        }
        if (st == 200) tries = 0;
        if (turned_away(e, ti, st, &r)) {
            free(r.body);
            away = true;
            break;
        }
        if (st != 200 || looks_like_html(&r)) {
            if (enc[0] && st == 422) {
                /* the packed drive did not unpack to the recording there: send drives as they are */
                e->sync.pack_refused = true;
                unpack_files(e, ti->id);
                cn_log(e, 'w', "The server could not unpack drive %s; sending drives unpacked until restart", ti->id);
            }
            set_error(e, "trip upload: %s", explain(e, st, &r));
            ok = false;
        } else {
            long received = json_long(r.body, "received", -1);
            cJSON *d = cJSON_Parse(r.body ? r.body : "");
            complete = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "complete"));
            cJSON_Delete(d);
            if (received < 0 || (!complete && received <= offset && n > 0)) {
                set_error(e, "trip upload: server did not accept the data");
                ok = false;
            } else {
                offset = received;
                lock(e);
                e->sync.up_done = (uint64_t)offset;
                unlock(e);
                cn_trip_mark_uploaded(e, ti->id, (uint64_t)offset, complete);
            }
        }
        free(r.body);
    }
    free(buf);
    fclose(f);
    lock(e);
    e->sync.uploading[0] = 0;
    unlock(e);
    if (complete) {
        if (enc[0]) {
            unpack_files(e, ti->id);
            cn_log(e, 'i', "Trip %s uploaded (%ld kB, packed from %ld kB)", ti->id, total / 1024, raw_size / 1024);
        } else {
            cn_log(e, 'i', "Trip %s uploaded (%ld kB)", ti->id, total / 1024);
        }
    }
    return ok && (complete || away);
}

static bool pending(cn_engine *e, const cn_trip_info *ti)
{
    if (ti->uploaded_at || ti->raw_deleted || ti->bytes == 0) return false;
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    return !ti->held_at || (ti->held_at > 1 && wall > 0 && wall - ti->held_at > HELD_SKIP_S);
}

static int count_pending(cn_engine *e)
{
    int n = 0;
    for (int i = 0; i < e->ntrips; i++)
        if (pending(e, &e->trips[i])) n++;
    return n;
}

/* The next drive to send: the newest that is ready. A person looks for the drive they just made, and the
 * server puts them in order itself. One whose packed copy is still being made waits its turn (it asks for
 * another sync when it is done) instead of holding up the others. */
static bool next_drive(cn_engine *e, cn_trip_info *out)
{
    bool packs = e->sync.server_packs && !e->sync.pack_refused, found = false;
    int64_t now = now_ms(e);
    lock(e);
    for (int i = 0; i < e->ntrips && !found; i++) {
        const cn_trip_info *ti = &e->trips[i];
        if (!pending(e, ti) || ti->busy_ms > now) continue;
        if (packs && ti->bytes > PACK_FROM && ti->pack != CN_PACK_PLAIN && !cn_outbox_packed(e, ti->id, NULL)) continue;
        *out = *ti;
        found = true;
    }
    unlock(e);
    return found;
}

void cn_sync_step(cn_engine *e)
{
    cn_trace_apply(e);
    cn_trace_save(e, false);
    cn_outbox_step(e);
    int64_t now = now_ms(e);
    lock(e);
    /* The key is optional: a server without login needs none. So is the vehicle's number: Glovebox goes by the VIN. */
    bool configured = e->cfg.gb_url[0] != 0;
    e->sync.pending_trips = e->cfg.gb_upload_logs && configured ? count_pending(e) : 0;
    bool connected = e->net.connected;
    bool settled = now - e->sync.connected_since_ms > 3000;
    bool first = !e->sync.did_connect_sync;
    int64_t since = e->sync.last_attempt_ms ? now - e->sync.last_attempt_ms : INT64_MAX;
    bool failing = e->sync.last_error[0] != 0;
    /* a server that is down gets asked again after 1, 2, 4, 8, then every 15 minutes, not every minute for days */
    int64_t backoff = failing ? (int64_t)60000 << (e->sync.failures < 4 ? e->sync.failures : 4) : 60000;
    if (backoff > 15 * 60 * 1000) backoff = 15 * 60 * 1000;
    if (e->net.via_phone && backoff > 30000) backoff = 30000; /* a phone is there now and gone in minutes: keep trying */
    bool retry = since > (failing ? backoff : 15 * 60 * 1000);
    bool pending_retry = e->sync.pending_trips > 0 && since > backoff;
    bool due = e->sync.force || (first && (!failing || since > 30000)) || retry || pending_retry;
    if (!configured) e->sync.mode = CN_SYNC_NONE;
    unlock(e);
    if (!configured || !connected || !settled || !due) return;

    lock(e);
    e->sync.busy = true;
    e->sync.force = false;
    e->sync.last_attempt_ms = now;
    unlock(e);

    bool ok = true;
    int mode = detect_mode(e);
    lock(e);
    e->sync.mode = mode;
    double odo = e->cfg.send_odometer ? cn_car_odo_km(e) : 0;
    unlock(e);
    if (mode == CN_SYNC_NONE) {
        ok = false;
    } else if (mode == CN_SYNC_LUBELOGGER) {
        if (odo > 0) ok = odometer_lubelogger(e, odo);
    } else {
        bool have_profile = true;
        ok = checkin(e, &have_profile);
        /* The drives never wait for the profile: Glovebox keeps them and works them out once it comes. Until 0.8
         * a profile that could not be sent stopped every drive behind it, and one bigger than a phone's messages
         * (the Tiguan's is 146 KB) never could be: CANary checked in for weeks and no drive ever arrived. */
        bool profile_ok = !ok || have_profile || upload_profile(e);
        if (ok && e->cfg.gb_upload_logs) {
            cn_trip_info ti;
            for (int guard = 0; guard < CN_TRIP_CACHE && ok && next_drive(e, &ti); guard++) ok = upload_trip(e, &ti);
        }
        ok = ok && profile_ok;
    }
    lock(e);
    e->sync.failures = ok ? 0 : e->sync.failures + 1;
    if (ok) {
        e->sync.did_connect_sync = true;
        e->sync.last_ok_wall = e->pf.wall_s(e->pf.ctx);
        e->sync.last_error[0] = 0;
        if (odo > 0) {
            e->sync.last_odo_sent_km = odo;
            e->sync.last_odo_sent_wall = e->sync.last_ok_wall;
        }
        e->sync.pending_trips = e->cfg.gb_upload_logs ? count_pending(e) : 0;
    }
    else if (!e->sync.last_error[0])
        cn_strlcpy(e->sync.last_error, "sync did not complete", sizeof(e->sync.last_error));
    e->sync.busy = false;
    unlock(e);
    if (ok) cn_trips_retention(e);
}
