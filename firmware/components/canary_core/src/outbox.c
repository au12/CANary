/* The outbox: what a phone collects from CANary and delivers to Glovebox by itself.
 *
 * Making the phone carry each upload through to the server while the car is running needs the Bluetooth
 * link and the phone's internet to be there at the same moment, for minutes. Collecting does not: the
 * phone copies the drives over whenever it is near, in small pieces it can go on from after any drop, and
 * delivers them from its own storage whenever it has internet. The drive stays on the device until the
 * phone (or a server) says it arrived.
 *
 *   GET  /api/outbox                          the drives still here, newest first, and how far each is packed
 *   GET  /api/outbox/file?id=ID&from=N&max=M  bytes of a packed drive (binary); "by" says which phone asks
 *   POST /api/outbox/ack                      {"by":"<phone>","drives":[{"id":"...","state":"held"|"delivered"}]}
 *   GET  /api/checkin                         the check-in, as CANary itself would send it to Glovebox
 *
 * A drive goes packed (pack.c). The one being recorded is packed as it grows and offered with "final":
 * false, so a phone in the car has nearly all of it already when the engine stops.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"

#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

#define LIVE_EVERY_MS 15000          /* how often the growing recording is looked at */
#define SLICE_LIVE (96 * 1024)
#define SLICE_BACK (64 * 1024)       /* a second or less on the device */
#define PART_MAX (32 * 1024)
#define LIST_MAX 40
#define HELD_FOR_S (7 * 86400)       /* a phone that never delivered: after a week the drive is offered again */

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

void cn_outbox_changed(cn_engine *e) { e->outbox.rev++; }

void cn_outbox_want(cn_engine *e)
{
    if (e->outbox.wanted) return;
    e->outbox.wanted = true;
    if (e->pf.kv_save) e->pf.kv_save(e->pf.ctx, "packs", "1");
}

static bool held(cn_engine *e, const cn_trip_info *ti)
{
    if (!ti->held_at) return false;
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    return ti->held_at <= 1 || wall <= 0 || wall - ti->held_at < HELD_FOR_S;
}

static bool here(const cn_trip_info *ti) { return !ti->uploaded_at && !ti->raw_deleted && ti->bytes > 0; }

int cn_outbox_waiting(cn_engine *e)
{
    int n = 0;
    if (!e->cfg.gb_upload_logs) return 0;
    lock(e);
    for (int i = 0; i < e->ntrips; i++)
        if (here(&e->trips[i]) && !held(e, &e->trips[i])) n++;
    unlock(e);
    return n;
}

/* Drives Glovebox does not have yet, whoever holds them: the "waiting" a check-in reports. */
int cn_outbox_undelivered(cn_engine *e)
{
    int n = 0;
    lock(e);
    for (int i = 0; i < e->ntrips; i++) n += here(&e->trips[i]);
    unlock(e);
    return n;
}

static cn_trip_info *find(cn_engine *e, const char *id)
{
    for (int i = 0; i < e->ntrips; i++)
        if (!strcmp(e->trips[i].id, id)) return &e->trips[i];
    return NULL;
}

/* ───────────── packing ahead ───────────── */

/* "<raw size> <raw crc> <packed size> <packed crc>", written once the packed copy is complete. Firmware
 * before 0.8 wrote the first two; the packed file is read once then. */
static bool read_note(cn_engine *e, cn_trip_info *ti)
{
    char *note = cn_trip_path(e, ti->id, "cns"), *z = cn_trip_path(e, ti->id, "cnz");
    char *text = note ? cn_read_file(note, NULL) : NULL;
    long raw = 0, zsize = 0;
    unsigned long crc = 0, zcrc = 0;
    int got = text ? sscanf(text, "%ld %lx %ld %lx", &raw, &crc, &zsize, &zcrc) : 0;
    long have = z && got >= 2 ? cn_file_size(z) : -1;
    bool ok = got >= 2 && have > 0 && raw == (long)ti->bytes;
    if (ok && got < 4) {
        FILE *f = fopen(z, "rb");
        uint8_t *buf = f ? malloc(8192) : NULL;
        uint32_t c = 0;
        size_t n;
        while (buf && (n = fread(buf, 1, 8192, f)) > 0) c = cn_crc32(c, buf, n);
        ok = buf != NULL;
        free(buf);
        if (f) fclose(f);
        zcrc = c;
        zsize = have;
    }
    ok = ok && zsize == have;
    if (ok) {
        ti->pack = CN_PACK_READY;
        ti->raw_crc = (uint32_t)crc;
        ti->z_size = (uint32_t)zsize;
        ti->z_crc = (uint32_t)zcrc;
    }
    free(text);
    free(note);
    free(z);
    return ok;
}

bool cn_outbox_packed(cn_engine *e, const char *id, cn_trip_info *out)
{
    lock(e);
    cn_trip_info *ti = find(e, id);
    bool ok = ti && (ti->pack == CN_PACK_READY || (ti->pack == CN_PACK_UNKNOWN && read_note(e, ti)));
    if (ok && out) *out = *ti;
    unlock(e);
    return ok;
}

static struct cn_packer *open_packer(cn_engine *e, const char *id)
{
    char *raw = cn_trip_path(e, id, "cnl"), *z = cn_trip_path(e, id, "cnz"), *note = cn_trip_path(e, id, "cns");
    if (note) remove(note); /* whatever was packed before is being made again */
    struct cn_packer *k = raw && z ? cn_pack_open(raw, z) : NULL;
    free(raw);
    free(z);
    free(note);
    return k;
}

/* The list and the file routes look at the packers from the phone's task, under the engine's lock: one is
 * taken out of its place under the lock before it is closed. */
static struct cn_packer *take(cn_engine *e, struct cn_packer **slot)
{
    lock(e);
    struct cn_packer *k = *slot;
    *slot = NULL;
    unlock(e);
    return k;
}

static void drop(cn_engine *e, struct cn_packer **slot) { cn_pack_close(take(e, slot), true); }

/* The recording is complete and all of it has been taken: finish the packed copy and note its figures. */
static void finish(cn_engine *e, struct cn_packer **slot, const char *id)
{
    uint32_t crc = 0, zcrc = 0;
    long raw = 0, zsize = 0;
    bool ok = cn_pack_finish(take(e, slot), &crc, &raw, &zcrc, &zsize);
    lock(e);
    cn_trip_info *ti = find(e, id);
    if (ti && ok) {
        ti->bytes = (uint64_t)raw; /* the file is the authority */
        char line[64];
        int n = snprintf(line, sizeof(line), "%ld %08lx %ld %08lx\n", raw, (unsigned long)crc, zsize, (unsigned long)zcrc);
        char *note = cn_trip_path(e, id, "cns");
        ok = note && cn_write_file(note, line, (size_t)n) == 0;
        free(note);
        if (ok) {
            ti->pack = CN_PACK_READY;
            ti->raw_crc = crc;
            ti->z_size = (uint32_t)zsize;
            ti->z_crc = zcrc;
        }
    } else if (ti && !ok) {
        ti->pack = CN_PACK_PLAIN;
    }
    bool gone = !ti;
    unlock(e);
    if (gone) { /* removed while it was being packed */
        char *z = cn_trip_path(e, id, "cnz");
        if (z) remove(z);
        free(z);
    }
    cn_trace(e, "outbox", "packed %s raw=%ld packed=%ld ok=%d", id, raw, zsize, ok);
    if (!ok && !gone) cn_log(e, 'w', "Could not pack drive %s; it goes as it was recorded", id);
    e->sync.force = true; /* something is ready to go */
    cn_outbox_changed(e);
}

/* The drive being recorded. */
static void live_step(cn_engine *e)
{
    cn_outbox *o = &e->outbox;
    int64_t now = now_ms(e);
    char id[36] = "";
    bool recording = false;
    lock(e);
    if (e->trip.active && e->trip.f) {
        cn_strlcpy(id, e->trip.id, sizeof(id));
        recording = true;
    }
    bool ended = o->live && strcmp(id, o->live_id) != 0, kept = ended && find(e, o->live_id) != NULL;
    unlock(e);
    if (ended) {
        /* that drive is over: take the rest and finish, or let go of one too short to keep */
        int n = kept ? cn_pack_step(o->live, SLICE_LIVE) : -1;
        if (n < 0) drop(e, &o->live); /* the ordinary packing tries it again, and says so if it cannot */
        else if (n < SLICE_LIVE) finish(e, &o->live, o->live_id);
        return;
    }
    if (!recording) return;
    if (!o->live) {
        if (o->live_failed && !strcmp(id, o->live_id)) return;
        cn_strlcpy(o->live_id, id, sizeof(o->live_id));
        struct cn_packer *k = open_packer(e, id);
        lock(e);
        o->live = k;
        unlock(e);
        o->live_failed = !k;
        o->live_step_ms = 0;
        return;
    }
    if (o->live_step_ms && now - o->live_step_ms < LIVE_EVERY_MS) return;
    long before = cn_pack_made(o->live);
    int n = cn_pack_step(o->live, SLICE_LIVE);
    o->live_step_ms = n < SLICE_LIVE ? now : 0; /* behind (switched on in the middle of a long drive): go straight on */
    if (n < 0) {
        drop(e, &o->live);
        o->live_failed = true;
    } else if (cn_pack_made(o->live) != before) {
        cn_trace(e, "outbox", "live %s taken=%ld packed=%ld", id, cn_pack_taken(o->live), cn_pack_made(o->live));
        cn_outbox_changed(e);
    }
}

/* Drives from before, newest first. */
static void back_step(cn_engine *e)
{
    cn_outbox *o = &e->outbox;
    if (o->back) {
        lock(e);
        const cn_trip_info *ti = find(e, o->back_id);
        bool gone = !ti || !here(ti);
        unlock(e);
        int n = gone ? 0 : cn_pack_step(o->back, SLICE_BACK);
        if (gone) {
            drop(e, &o->back);
        } else if (n < 0) {
            drop(e, &o->back);
            lock(e);
            cn_trip_info *t = find(e, o->back_id);
            if (t) t->pack = CN_PACK_PLAIN;
            unlock(e);
            cn_log(e, 'w', "Could not pack drive %s; it goes as it was recorded", o->back_id);
            cn_outbox_changed(e);
        } else if (n < SLICE_BACK) {
            finish(e, &o->back, o->back_id);
        }
        return;
    }
    uint64_t total = 0, freeb = 0;
    bool room = !e->pf.storage_info || e->pf.storage_info(e->pf.ctx, &total, &freeb) != 0 || !total || freeb > total / 12;
    lock(e);
    for (int i = 0; i < e->ntrips; i++) {
        cn_trip_info *ti = &e->trips[i];
        if (!here(ti) || ti->pack != CN_PACK_UNKNOWN || (o->live && !strcmp(o->live_id, ti->id))) continue;
        if (read_note(e, ti)) continue;
        if (!room) { /* no space for a second copy: the recording itself goes */
            ti->pack = CN_PACK_PLAIN;
            continue;
        }
        cn_strlcpy(o->back_id, ti->id, sizeof(o->back_id));
        break;
    }
    const cn_trip_info *next = find(e, o->back_id);
    bool go = next && next->pack == CN_PACK_UNKNOWN && here(next);
    unlock(e);
    if (!go) return;
    struct cn_packer *k = open_packer(e, o->back_id);
    lock(e);
    o->back = k;
    cn_trip_info *t = find(e, o->back_id);
    if (!k && t) t->pack = CN_PACK_PLAIN;
    unlock(e);
}

void cn_outbox_step(cn_engine *e)
{
    if (!e->outbox.wanted) return;
    /* a few slices at a time: long enough to get through a backlog, short enough for Wi-Fi to be looked after */
    int64_t t0 = now_ms(e);
    do {
        live_step(e);
        back_step(e);
        e->sync.last_activity_ms = now_ms(e);
    } while (e->outbox.back && now_ms(e) - t0 < 600);
}

bool cn_outbox_release(cn_engine *e, const char *id)
{
    cn_outbox *o = &e->outbox;
    if (!strcmp(o->reading, id) && now_ms(e) - o->reading_ms < 20000) return false;
    /* the packers run in the sync task and see for themselves that a drive is gone; files they have open are
     * not deleted under them */
    if ((o->back && !strcmp(o->back_id, id)) || (o->live && !strcmp(o->live_id, id))) return false;
    return true;
}

void cn_outbox_free(cn_engine *e)
{
    drop(e, &e->outbox.live);
    drop(e, &e->outbox.back);
}

/* ───────────── the list ───────────── */

/* Notes that a phone is copying a drive. One at a time each. */
static void note_copying(cn_outbox *o, const char *id, const char *by, int64_t now)
{
    int at = 0;
    for (int i = 0; i < (int)(sizeof(o->copying) / sizeof(o->copying[0])); i++) {
        if (!strcmp(o->copying[i].by, by)) {
            at = i;
            break;
        }
        if (o->copying[i].ms < o->copying[at].ms) at = i;
    }
    cn_strlcpy(o->copying[at].id, id, sizeof(o->copying[at].id));
    cn_strlcpy(o->copying[at].by, by, sizeof(o->copying[at].by));
    o->copying[at].ms = now;
}

/* "copying_by": a phone that asked for a piece of this drive a moment ago (of one still being recorded: a while ago). */
static void copying_json(cn_engine *e, cn_jw *w, const char *id, bool growing)
{
    const cn_outbox *o = &e->outbox;
    int64_t now = now_ms(e);
    for (int i = 0; i < (int)(sizeof(o->copying) / sizeof(o->copying[0])); i++) {
        if (o->copying[i].by[0] && !strcmp(o->copying[i].id, id) && now - o->copying[i].ms < (growing ? 90000 : 15000)) {
            cn_jw_kstr(w, "copying_by", o->copying[i].by);
            return;
        }
    }
}

static void drive_json(cn_engine *e, cn_jw *w, const cn_trip_info *ti)
{
    const cn_outbox *o = &e->outbox;
    bool live = o->live && !strcmp(o->live_id, ti->id), back = o->back && !strcmp(o->back_id, ti->id);
    cn_jw_obj(w);
    cn_jw_kstr(w, "id", ti->id);
    cn_jw_kint(w, "start", ti->start_wall);
    cn_jw_kint(w, "duration_s", ti->duration_s);
    cn_jw_knum(w, "distance_km", ti->distance_km, 1);
    cn_jw_kstr(w, "vin", ti->vin); /* the car it was recorded in, which need not be the one the device is in now */
    if (ti->unsure) cn_jw_kbool(w, "unsure", true);
    cn_jw_kint(w, "raw", (long long)ti->bytes);
    if (ti->pack == CN_PACK_READY) {
        cn_jw_kstr(w, "state", "ready");
        cn_jw_kstr(w, "enc", "cnz");
        cn_jw_kint(w, "size", ti->z_size);
        cn_jw_kbool(w, "final", true);
        char crc[12];
        snprintf(crc, sizeof(crc), "%08x", (unsigned)ti->z_crc);
        cn_jw_kstr(w, "crc", crc);
        snprintf(crc, sizeof(crc), "%08x", (unsigned)ti->raw_crc);
        cn_jw_kstr(w, "rawcrc", crc);
    } else if (ti->pack == CN_PACK_PLAIN) {
        cn_jw_kstr(w, "state", "ready");
        cn_jw_kstr(w, "enc", "");
        cn_jw_kint(w, "size", (long long)ti->bytes);
        cn_jw_kbool(w, "final", true);
    } else {
        cn_jw_kstr(w, "state", "packing");
        cn_jw_kstr(w, "enc", "cnz");
        /* what is packed already is final byte for byte, so it can be fetched while the rest is made */
        const struct cn_packer *k = live ? o->live : back ? o->back : NULL;
        cn_jw_kint(w, "size", cn_pack_made(k));
        cn_jw_kbool(w, "final", false);
        cn_jw_kint(w, "pct", k && ti->bytes ? (long long)(cn_pack_taken(k) * 100 / (long)ti->bytes) : 0);
    }
    if (held(e, ti)) {
        cn_jw_kstr(w, "held_by", ti->held_by);
        cn_jw_kint(w, "held_at", ti->held_at);
    }
    copying_json(e, w, ti->id, false);
    if (!strcmp(e->sync.uploading, ti->id)) cn_jw_kbool(w, "uploading", true); /* over Wi-Fi, right now */
    cn_jw_end_obj(w);
}

static void list_json(cn_engine *e, cn_jw *wp)
{
    int64_t now = now_ms(e), wall = e->pf.wall_s(e->pf.ctx);
    char why[48];
    bool can_sleep = cn_power_can_sleep(e, why, sizeof(why));
    lock(e);
    cn_jw w = *wp;
    const cn_outbox *o = &e->outbox;
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "device", e->device_id);
    cn_jw_kstr(&w, "fw", CN_FW_VERSION);
    cn_jw_kint(&w, "boot", e->boot_count);
    cn_jw_kint(&w, "uptime_s", (now - e->boot_mono) / 1000);
    cn_jw_kint(&w, "time", wall);
    cn_jw_kint(&w, "rev", o->rev);
    cn_jw_kstr(&w, "vin", cn_car_vin(e));
    if (cn_car_unsure(e)) cn_jw_kbool(&w, "unsure", true);
    cn_jw_kstr(&w, "car", cn_vs_name(e->vs));
    cn_jw_kbool(&w, "driving", e->trip.active);
    cn_jw_kbool(&w, "can_sleep", can_sleep);
    cn_jw_kstr(&w, "awake_because", why);
    cn_jw_kbool(&w, "wifi", e->net.connected && !e->net.via_phone);
    cn_jw_kstr(&w, "profile", e->profile ? e->profile->hash : "");
    cn_jw_kbool(&w, "debug", e->cfg.debug);
    /* "Upload recorded drives" switched off: the check-in and the odometer still go, the drives stay here */
    bool share = e->cfg.gb_upload_logs;
    cn_jw_kbool(&w, "share", share);
    cn_jw_key(&w, "drives");
    cn_jw_arr(&w);
    int listed = 0, more = 0;
    if (share && e->trip.active && e->trip.f && o->live && !strcmp(o->live_id, e->trip.id) && cn_pack_made(o->live) > 0) {
        /* the one being recorded: what there is of it so far */
        cn_trip_info ti;
        memset(&ti, 0, sizeof(ti));
        cn_strlcpy(ti.id, e->trip.id, sizeof(ti.id));
        ti.start_wall = e->trip.start_wall;
        ti.duration_s = (int)((now - e->trip.start_mono) / 1000);
        ti.distance_km = e->trip.distance_km;
        ti.bytes = e->trip.bytes;
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "id", ti.id);
        cn_jw_kint(&w, "start", ti.start_wall);
        cn_jw_kint(&w, "duration_s", ti.duration_s);
        cn_jw_knum(&w, "distance_km", ti.distance_km, 1);
        cn_jw_kstr(&w, "vin", e->trip.vin);
        cn_jw_kint(&w, "raw", (long long)ti.bytes);
        cn_jw_kstr(&w, "state", "recording");
        cn_jw_kstr(&w, "enc", "cnz");
        cn_jw_kint(&w, "size", cn_pack_made(o->live));
        cn_jw_kbool(&w, "final", false);
        copying_json(e, &w, ti.id, true);
        cn_jw_end_obj(&w);
        listed++;
    }
    for (int i = 0; i < e->ntrips; i++) {
        if (!share || !here(&e->trips[i])) continue;
        if (listed >= LIST_MAX) {
            more++;
            continue;
        }
        drive_json(e, &w, &e->trips[i]);
        listed++;
    }
    cn_jw_end_arr(&w);
    cn_jw_kint(&w, "more", more);
    cn_jw_end_obj(&w);
    *wp = w;
    unlock(e);
}

/* ───────────── routes ───────────── */

static void fail(cn_api_resp *r, int status, const char *msg)
{
    r->status = status;
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "ok", false);
    cn_jw_kstr(&w, "error", msg);
    cn_jw_end_obj(&w);
}

static void file_part(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    char id[40] = "", v[24];
    cn_query_get(req->query, "id", id, sizeof(id));
    long from = cn_query_get(req->query, "from", v, sizeof(v)) ? atol(v) : 0;
    long max = cn_query_get(req->query, "max", v, sizeof(v)) ? atol(v) : 16 * 1024;
    if (from < 0) from = 0;
    if (max < 512) max = 512;
    if (max > PART_MAX) max = PART_MAX;
    cn_outbox *o = &e->outbox;
    long size = -1;
    bool final = false, plain = false;
    lock(e);
    cn_trip_info *ti = find(e, id);
    if (ti && here(ti)) {
        if (ti->pack == CN_PACK_UNKNOWN) read_note(e, ti);
        plain = ti->pack == CN_PACK_PLAIN;
        final = plain || ti->pack == CN_PACK_READY;
        if (plain) {
            char *raw = cn_trip_path(e, id, "cnl");
            size = raw ? cn_file_size(raw) : -1;
            free(raw);
        } else if (final) size = ti->z_size;
    }
    if (size < 0 && o->live && !strcmp(o->live_id, id)) size = cn_pack_made(o->live);
    if (size < 0 && o->back && !strcmp(o->back_id, id)) size = cn_pack_made(o->back);
    if (size < 0 && ti && here(ti)) size = 0; /* its turn to be packed has not come */
    if (size >= 0) {
        cn_strlcpy(o->reading, id, sizeof(o->reading));
        o->reading_ms = now_ms(e);
        char by[24] = "";
        if (cn_query_get(req->query, "by", by, sizeof(by)) && by[0]) {
            cn_utf8_clean(by);
            note_copying(o, id, by, now_ms(e));
        }
    }
    unlock(e);
    if (size < 0) {
        fail(r, 404, "That drive is not waiting on the device any more.");
        return;
    }
    if (from > size) from = size;
    if (max > size - from) max = size - from;
    static const char *const types[2][2] = {{"application/octet-stream; enc=cnz; final=0", "application/octet-stream; enc=cnz; final=1"},
                                            {"application/octet-stream; enc=; final=0", "application/octet-stream; enc=; final=1"}};
    r->content_type = types[plain][final];
    r->total = size;
    if (max <= 0) return;
    char *path = cn_trip_path(e, id, plain ? "cnl" : "cnz");
    char *buf = malloc((size_t)max);
    FILE *f = path && buf ? fopen(path, "rb") : NULL;
    size_t got = 0;
    if (f && fseek(f, from, SEEK_SET) == 0) got = fread(buf, 1, (size_t)max, f);
    if (f) fclose(f);
    if (got) {
        cn_buf_put(&r->body, buf, got);
    } else {
        r->content_type = "application/json";
        r->total = 0;
        fail(r, 503, "The drive could not be read from storage.");
    }
    free(buf);
    free(path);
}

static void ack(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    cJSON *d = cJSON_Parse(req->body ? req->body : "");
    const cJSON *by = cJSON_GetObjectItemCaseSensitive(d, "by"), *list = cJSON_GetObjectItemCaseSensitive(d, "drives"), *x;
    char who[24] = "a phone";
    if (cJSON_IsString(by)) cn_strlcpy(who, by->valuestring, sizeof(who));
    cn_utf8_clean(who);
    int delivered = 0, kept = 0;
    cJSON_ArrayForEach(x, list)
    {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(x, "id"), *st = cJSON_GetObjectItemCaseSensitive(x, "state");
        if (!cJSON_IsString(id) || !cJSON_IsString(st)) continue;
        lock(e);
        const cn_trip_info *ti = find(e, id->valuestring);
        bool known = ti && here(ti);
        uint64_t size = ti ? ti->bytes : 0;
        unlock(e);
        if (!known) continue;
        if (!strcmp(st->valuestring, "delivered")) {
            if (cn_trip_mark_uploaded(e, id->valuestring, size, true) == 0) delivered++;
        } else if (!strcmp(st->valuestring, "held")) {
            if (cn_trip_mark_held(e, id->valuestring, who) == 0) kept++;
        }
    }
    bool valid = cJSON_IsArray(list);
    cJSON_Delete(d);
    if (!valid) {
        fail(r, 400, "Send {\"drives\":[{\"id\":\"...\",\"state\":\"held\"}]}.");
        return;
    }
    if (delivered) {
        int64_t wall = e->pf.wall_s(e->pf.ctx);
        lock(e);
        e->sync.last_ok_wall = wall;
        e->sync.last_error[0] = 0;
        unlock(e);
        cn_log(e, 'i', "%s delivered %d drive%s to Glovebox", who, delivered, delivered == 1 ? "" : "s");
        cn_trips_retention(e);
    }
    if (kept) cn_log(e, 'i', "%s has %d drive%s to deliver", who, kept, kept == 1 ? "" : "s");
    if (delivered || kept) cn_outbox_changed(e);
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "ok", true);
    cn_jw_kint(&w, "waiting", cn_outbox_waiting(e));
    cn_jw_end_obj(&w);
}

bool cn_outbox_api(cn_engine *e, const cn_api_req *req, cn_api_resp *r)
{
    const char *p = req->path;
    bool get = !strcmp(req->method, "GET"), post = !strcmp(req->method, "POST");
    if (get && !strcmp(p, "/api/outbox")) {
        cn_jw w;
        cn_jw_init(&w, &r->body);
        list_json(e, &w);
    } else if (get && !strcmp(p, "/api/outbox/file")) {
        file_part(e, req, r);
    } else if (post && !strcmp(p, "/api/outbox/ack")) {
        ack(e, req, r);
    } else if (get && !strcmp(p, "/api/checkin")) {
        char *json = cn_sync_checkin_json(e);
        if (json) cn_buf_puts(&r->body, json);
        else fail(r, 500, "CANary ran out of memory making that answer.");
        free(json);
    } else {
        return false;
    }
    return true;
}
