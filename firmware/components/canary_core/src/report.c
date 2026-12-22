/* The vehicle report: everything a car answers, for writing or fixing its profile ("Test this car").
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * With the ignition on and the engine off, one request per step, so live polling still notices an engine
 * start in between:
 *   1. Standard OBD-II: which units answer, the readings each supports and what they read now, the vehicle
 *      information (calibration IDs, unit names; the VIN without its serial part), the car's own self-tests
 *      and its stored, pending and permanent codes.
 *   2. Which control units are on the diagnostic bus: every physical address is asked for the VIN (22 F190);
 *      any answer, a refusal included, means a unit is there and says where its replies come from.
 *   3. What each unit says about itself: identifiers F100 to F1FF (part numbers, software versions, ODX file
 *      names). Serial numbers, workshop codes and the VIN's serial part are left out.
 *   4. Which identifiers each unit answers (service 22), the likeliest ranges first, until the plan's time is up.
 * Every request is a read: services 01, 03, 06, 07, 09, 0A and 22, through the same allow-list as the rest. */
#include "canary/core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int64_t now_ms(cn_engine *e) { return e->pf.mono_ms(e->pf.ctx); }
static void lock(cn_engine *e) { if (e->pf.lock) e->pf.lock(e->pf.ctx); }
static void unlock(cn_engine *e) { if (e->pf.unlock) e->pf.unlock(e->pf.ctx); }

enum { PH_PIDMAP = 0, PH_PIDS, PH_INFOMAP, PH_INFO, PH_MONMAP, PH_MONS, PH_CODES, PH_UNITS, PH_UNITS_EA, PH_IDENT, PH_SWEEP, PH_DONE };
enum { RK_PID = 1, RK_INFO, RK_MON, RK_DTC, RK_DID, RK_NRC, RK_IDENT };

#define ARENA_MAX (2u * 1024 * 1024) /* answers kept at most; a full search of a modern car stays well under */
#define KEEP_BYTES 255              /* of each answer; its full length is noted */
#define QUIET_LIMIT 40              /* a unit that leaves this many requests in a row unanswered has gone quiet */
#define BATTERY_STOP_V 11.8f        /* below this the test stops, so the car still starts */
#define BATTERY_START_V 12.0f

static const char *const k_plans[] = {"quick", "standard", "thorough", "everything"};
static const int64_t k_budget_ms[] = {0, 20 * 60 * 1000LL, 60 * 60 * 1000LL, 0};

/* Identifier ranges in the order they are searched, by role: most of a car's readings sit in the first
 * few. Each list covers 0000 to FFFF once, except F100–F1FF, which every unit gets as its identification. */
#define NRANGES CN_RPT_RANGES
static const uint16_t k_ranges[3][NRANGES][2] = {
    {{0x1000, 0x1FFF}, {0x2000, 0x2FFF}, {0x4000, 0x4FFF}, {0x0000, 0x0FFF}, {0x5000, 0x5FFF}, {0x3000, 0x3FFF},
     {0xD000, 0xDFFF}, {0x7000, 0x7FFF}, {0x6000, 0x6FFF}, {0x8000, 0x8FFF}, {0x9000, 0x9FFF}, {0xA000, 0xAFFF},
     {0xB000, 0xBFFF}, {0xC000, 0xCFFF}, {0xE000, 0xEFFF}, {0xF000, 0xF0FF}, {0xF200, 0xFFFF}},
    {{0x1000, 0x1FFF}, {0x7000, 0x7FFF}, {0x2000, 0x2FFF}, {0x0000, 0x0FFF}, {0x4000, 0x4FFF}, {0x3000, 0x3FFF},
     {0xD000, 0xDFFF}, {0x5000, 0x5FFF}, {0x6000, 0x6FFF}, {0x8000, 0x8FFF}, {0x9000, 0x9FFF}, {0xA000, 0xAFFF},
     {0xB000, 0xBFFF}, {0xC000, 0xCFFF}, {0xE000, 0xEFFF}, {0xF000, 0xF0FF}, {0xF200, 0xFFFF}},
    {{0x2000, 0x2FFF}, {0x0000, 0x0FFF}, {0x1000, 0x1FFF}, {0xD000, 0xDFFF}, {0x4000, 0x4FFF}, {0x3000, 0x3FFF},
     {0x5000, 0x5FFF}, {0x6000, 0x6FFF}, {0x7000, 0x7FFF}, {0x8000, 0x8FFF}, {0x9000, 0x9FFF}, {0xA000, 0xAFFF},
     {0xB000, 0xBFFF}, {0xC000, 0xCFFF}, {0xE000, 0xEFFF}, {0xF000, 0xF0FF}, {0xF200, 0xFFFF}},
};

/* Identification that names this particular unit or the workshop that worked on it, not the model: kept
 * out of the report (its length is noted). F17C is Volkswagen's FAZIT, a per-unit identity. */
static bool private_did(uint16_t did)
{
    switch (did) {
    case 0xF17C: case 0xF183: case 0xF184: case 0xF185: case 0xF18C: case 0xF198: case 0xF19A:
        return true;
    }
    return false;
}

static int role_of(uint16_t r) { return r == 1 ? 0 : r == 2 ? 1 : 2; }

static void set_doing(cn_engine *e, cn_report *r, const char *text)
{
    lock(e);
    cn_strlcpy(r->doing, text, sizeof(r->doing));
    unlock(e);
}

/* ───────────── asking a unit whose reply address is not known ───────────── */

static bool answers_req(const uint8_t *req, int req_len, const uint8_t *p, int n)
{
    if (n >= 3 && p[0] == 0x7F && p[1] == req[0]) return true;
    if (n < 1 || p[0] != (uint8_t)(req[0] + 0x40)) return false;
    switch (req[0]) {
    case 0x22: return req_len >= 3 && n >= 3 && p[1] == req[1] && p[2] == req[2];
    case 0x01: case 0x02: case 0x06: case 0x09: case 0x19: return req_len >= 2 && n >= 2 && p[1] == req[1];
    default: return true;
    }
}

int cn_request_any(cn_engine *e, const cn_addr *a, const uint8_t *req, int req_len, uint8_t *resp, int resp_cap, int timeout_ms,
                   uint32_t *from)
{
    const cn_platform *pf = &e->pf;
    *from = 0;
    if (req_len < 1 || req_len > 7 || !cn_diag_sid_allowed(req[0])) return CN_ERR_DENIED;
    if (pf->elm) { /* a dongle lets every reply through and says who sent it */
        cn_addr any = *a;
        any.rx = 0;
        e->bus_tx++;
        int n = cn_elm_request(pf->elm, &any, req, req_len, resp, resp_cap, timeout_ms, from);
        if (n > 0 || CN_IS_NRC(n)) e->bus_rx++;
        return n;
    }
    if (pf->request || !pf->can_send || !pf->can_recv) return CN_ERR_PROTO; /* an adapter that frames for us */
    cn_can_frame f;
    for (int i = 0; i < 64 && pf->can_recv(pf->ctx, &f, 0) == 1; i++) {}
    cn_can_frame out = {.id = a->tx, .ext = a->ext, .dlc = 8};
    memset(out.data, 0x55, 8);
    out.data[0] = (uint8_t)req_len;
    memcpy(out.data + 1, req, (size_t)req_len);
    e->bus_tx++;
    if (pf->can_send(pf->ctx, &out) != 0) return CN_ERR_BUS;
    int64_t deadline = pf->mono_ms(pf->ctx) + timeout_ms;
    for (;;) {
        int left = (int)(deadline - pf->mono_ms(pf->ctx));
        if (left <= 0) return CN_ERR_TIMEOUT;
        int r = pf->can_recv(pf->ctx, &f, left);
        if (r < 0) return CN_ERR_BUS;
        if (r == 0) return CN_ERR_TIMEOUT;
        if (f.ext != a->ext || f.id == a->tx || f.dlc < 2) continue;
        if (!a->ext && (f.id < 0x600 || f.id > 0x7FF)) continue;
        if (a->ext && (f.id & 0xFFFFFF00u) != 0x18DAF100u) continue;
        uint8_t pci = f.data[0] >> 4;
        if (pci == 0) {
            int n = f.data[0] & 0x0F;
            if (n < 1 || n > 7 || n > f.dlc - 1 || !answers_req(req, req_len, f.data + 1, n)) continue;
            if (n >= 3 && f.data[1] == 0x7F && f.data[3] == 0x78) { /* response pending: the same unit answers later */
                deadline = pf->mono_ms(pf->ctx) + 3000;
                continue;
            }
            *from = f.id;
            e->bus_rx++;
            if (f.data[1] == 0x7F) return CN_ERR_NRC(f.data[3]);
            if (n > resp_cap) return CN_ERR_OVERFLOW;
            memcpy(resp, f.data + 1, (size_t)n);
            return n;
        }
        if (pci != 1) continue;
        int total = ((f.data[0] & 0x0F) << 8) | f.data[1];
        if (total < 7 || f.dlc < 8 || !answers_req(req, req_len, f.data + 2, 6)) continue;
        *from = f.id;
        if (total > resp_cap) total = resp_cap; /* keep what fits; the rest is read and dropped */
        int got = 6;
        memcpy(resp, f.data + 2, 6);
        cn_can_frame fc = {.id = a->tx, .ext = a->ext, .dlc = 8};
        memset(fc.data, 0x55, 8);
        fc.data[0] = 0x30;
        fc.data[1] = 0x00;
        fc.data[2] = 0x00;
        if (pf->can_send(pf->ctx, &fc) != 0) return CN_ERR_BUS;
        uint8_t seq = 1;
        int want = ((f.data[0] & 0x0F) << 8) | f.data[1];
        int seen = 6;
        int64_t gap = pf->mono_ms(pf->ctx) + 1000;
        while (seen < want) {
            int wait = (int)(gap - pf->mono_ms(pf->ctx));
            if (wait <= 0) return CN_ERR_TIMEOUT;
            r = pf->can_recv(pf->ctx, &f, wait);
            if (r < 0) return CN_ERR_BUS;
            if (r == 0) return CN_ERR_TIMEOUT;
            if (f.id != *from || f.ext != a->ext || (f.data[0] >> 4) != 2) continue;
            if ((f.data[0] & 0x0F) != (seq & 0x0F)) return CN_ERR_PROTO;
            seq++;
            int n = want - seen < 7 ? want - seen : 7;
            for (int k = 0; k < n && got < total; k++) resp[got++] = f.data[1 + k];
            seen += n;
            gap = pf->mono_ms(pf->ctx) + 1000;
        }
        e->bus_rx++;
        return got;
    }
}

/* ───────────── keeping the answers ───────────── */

/* Keeps an answer: len is its full length, of which at most keep_max bytes are kept. */
static void rec_keep(cn_report *r, uint8_t kind, uint8_t idx, uint16_t id, const uint8_t *data, int len, int keep_max)
{
    if (len < 0) len = 0;
    if (len > 0xFFFF) len = 0xFFFF;
    int keep = len > keep_max ? keep_max : len;
    size_t need = r->arena_len + 7 + (size_t)keep;
    if (need > r->arena_cap) {
        size_t cap = r->arena_cap ? r->arena_cap * 2 : 16384;
        while (cap < need) cap *= 2;
        if (cap > ARENA_MAX) cap = ARENA_MAX;
        uint8_t *n = need <= cap ? realloc(r->arena, cap) : NULL;
        if (!n) {
            r->full = true;
            return;
        }
        r->arena = n;
        r->arena_cap = cap;
    }
    uint8_t *p = r->arena + r->arena_len;
    p[0] = kind;
    p[1] = idx;
    p[2] = (uint8_t)(id >> 8);
    p[3] = (uint8_t)id;
    p[4] = (uint8_t)(len >> 8);
    p[5] = (uint8_t)len;
    p[6] = (uint8_t)keep;
    if (keep) memcpy(p + 7, data, (size_t)keep);
    r->arena_len = need;
}

static void rec_add(cn_report *r, uint8_t kind, uint8_t idx, uint16_t id, const uint8_t *data, int len)
{
    rec_keep(r, kind, idx, id, data, len, KEEP_BYTES);
}

/* ───────────── units ───────────── */

static cn_addr unit_addr(const cn_rpt_unit *u)
{
    cn_addr a = {.tx = u->tx, .rx = u->rx, .ext = u->ext, .ea = u->ea, .ta = u->ta};
    return a;
}

static void unit_name(cn_engine *e, const cn_rpt_unit *u, char *out, size_t n)
{
    if (u->pecu > 0 && e->profile && u->pecu < e->profile->necus) {
        snprintf(out, n, "%s", e->profile->ecus[u->pecu].name);
        return;
    }
    if (!u->ext && !u->ea && u->tx == 0x7E0) snprintf(out, n, "Engine");
    else if (!u->ext && !u->ea && u->tx == 0x7E1) snprintf(out, n, "Transmission");
    else if (u->ea) snprintf(out, n, "Unit %02X", u->ta);
    else snprintf(out, n, "Unit %X", (unsigned)u->tx);
}

static void addr_text(const cn_rpt_unit *u, char *out, size_t n)
{
    if (u->ea) snprintf(out, n, "%X/%02X", (unsigned)u->tx, u->ta);
    else snprintf(out, n, "%X", (unsigned)u->tx);
}

static int add_unit(cn_engine *e, cn_report *r, uint32_t tx, uint32_t rx, bool ext, bool ea, uint8_t ta)
{
    for (int i = 0; i < r->nunits; i++) {
        cn_rpt_unit *u = &r->units[i];
        if (u->ea == ea && (ea ? u->ta == ta : u->tx == tx)) {
            if (!u->rx) u->rx = rx;
            return i;
        }
    }
    if (r->nunits >= CN_RPT_UNITS) return -1;
    cn_rpt_unit *u = &r->units[r->nunits];
    memset(u, 0, sizeof(*u));
    u->tx = tx;
    u->rx = rx;
    u->ext = ext;
    u->ea = ea;
    u->ta = ta;
    u->pecu = -1;
    const cn_profile *p = e->profile;
    for (int i = 1; p && i < p->necus; i++) {
        const cn_ecu *c = &p->ecus[i];
        if (c->ea != ea || (ea ? c->ta != ta : c->tx != tx)) continue;
        u->pecu = (int8_t)i;
        if (!strcmp(c->id, "engine")) u->role = 1;
        else if (!strcmp(c->id, "trans")) u->role = 2;
        break;
    }
    if (u->pecu < 0 && !ext && !ea) {
        if (tx == 0x7E0) u->role = 1;
        else if (tx == 0x7E1) u->role = 2;
    }
    if (u->pecu < 0 && ext && ((tx >> 8) & 0xFF) == 0x10) u->role = 1; /* 18DA10F1: the engine's standard 29-bit address */
    if (u->pecu < 0 && ext && ((tx >> 8) & 0xFF) == 0x18) u->role = 2;
    return r->nunits++;
}

/* ───────────── the plan for the identifier search ───────────── */

/* Tasks are (unit, rank) pairs: every unit's likeliest range before anyone's second, the engine's ranges
 * weighted ahead of the others'. */
static int task_key(const cn_rpt_unit *u, int rank)
{
    int w = u->role == 1 ? 2 : u->role == 2 ? 3 : 4;
    return rank * w + (u->role == 1 ? 0 : u->role == 2 ? 1 : 2);
}

/* The order is worked out once, when the search starts: (unit << 8 | rank) by key, then unit. */
static void plan_tasks(cn_report *r)
{
    r->ntasks = 0;
    for (int key = 0; key < NRANGES * 4 + 3; key++)
        for (int u = 0; u < r->nunits; u++)
            for (int rk = 0; rk < NRANGES; rk++)
                if (task_key(&r->units[u], rk) == key && r->ntasks < CN_RPT_UNITS * CN_RPT_RANGES)
                    r->tasks[r->ntasks++] = (uint16_t)(u << 8 | rk);
}

static bool task_at(const cn_report *r, int k, int *unit, int *rank)
{
    if (k < 0 || k >= r->ntasks) return false;
    *unit = r->tasks[k] >> 8;
    *rank = r->tasks[k] & 0xFF;
    return true;
}

/* ───────────── starting and stopping ───────────── */

const char *cn_report_blocked(cn_engine *e)
{
    if (e->report && e->report->running) return "A test is already running.";
    if (e->discover.running) return "An identifier search is running. Let it finish first.";
    if (e->vs == CN_VS_RUN) return "Switch the engine off and leave the ignition on.";
    if (e->vs != CN_VS_KOEO) return "Switch the ignition on, with the engine off.";
    if (!isnan(e->vbat) && e->vbat > 6 && e->vbat < BATTERY_START_V) return "The battery is low. Charge it, or connect a charger, first.";
    return NULL;
}

static void free_results(cn_report *r)
{
    free(r->arena);
    free(r->mem);
    r->arena = NULL;
    r->mem = NULL;
    r->arena_len = r->arena_cap = 0;
}

const char *cn_report_start(cn_engine *e, int plan)
{
    const char *why = cn_report_blocked(e);
    if (why) return why;
    if (plan < 0 || plan > CN_RPT_EVERYTHING) return "Unknown plan.";
    if (!e->report) e->report = calloc(1, sizeof(cn_report));
    if (!e->report) return "Not enough memory.";
    lock(e);
    cn_report *r = e->report;
    char old_file[160];
    cn_strlcpy(old_file, r->file, sizeof(old_file));
    free_results(r);
    memset(r, 0, sizeof(*r));
    r->plan = plan;
    r->running = true;
    r->phase = PH_PIDMAP;
    r->started_ms = now_ms(e);
    r->started_wall = e->pf.wall_s(e->pf.ctx);
    r->budget_ms = k_budget_ms[plan];
    cn_strlcpy(r->doing, "Asking which standard readings the car has", sizeof(r->doing));
    unlock(e);
    if (old_file[0]) remove(old_file);
    cn_log(e, 'i', "Vehicle report started (%s)", k_plans[plan]);
    return NULL;
}

static void build(cn_engine *e);

static void finish(cn_engine *e, const char *stopped)
{
    cn_report *r = e->report;
    lock(e);
    if (!r->running) {
        unlock(e);
        return;
    }
    if (stopped && stopped[0]) cn_strlcpy(r->stopped, stopped, sizeof(r->stopped));
    r->complete = !(stopped && stopped[0]);
    r->running = false;
    r->phase = PH_DONE;
    r->finished_ms = now_ms(e);
    r->finished_wall = e->pf.wall_s(e->pf.ctx);
    cn_strlcpy(r->doing, "Writing the report", sizeof(r->doing));
    unlock(e);
    build(e);
    lock(e);
    r->done = true;
    r->doing[0] = 0;
    unlock(e);
    cn_log(e, 'i', "Vehicle report %s: %d units, %u identifiers answered, %u standard readings (%zu bytes)",
           r->complete ? "finished" : "stopped", r->nunits, (unsigned)r->ndids, (unsigned)r->nreadings, r->size);
}

void cn_report_stop(cn_engine *e, const char *why)
{
    if (!e->report || !e->report->running) return;
    finish(e, why && why[0] ? why : "Stopped before the end.");
}

/* ───────────── standard OBD-II ───────────── */

static int obd_index(cn_report *r, uint32_t rx)
{
    for (int i = 0; i < r->nobd; i++)
        if (r->obd_rx[i] == rx) return i;
    if (r->nobd >= CN_RPT_OBD) return -1;
    r->obd_rx[r->nobd] = rx;
    return r->nobd++;
}

static cn_addr obd_phys(cn_engine *e, uint32_t rx)
{
    cn_addr a = {.rx = rx, .ext = e->can_ext};
    a.tx = e->can_ext ? (0x18DA00F1u | ((rx & 0xFF) << 8)) : rx - 8;
    return a;
}

static bool bit_set(const uint32_t *map, int id)
{
    if (id <= 0 || id % 0x20 == 0) return false;
    int block = (id - 1) / 0x20, bit = 31 - ((id - 1) % 0x20);
    return block < 8 && ((map[block] >> bit) & 1u);
}

/* The next id after cur (exclusive) set in any responder's map, scanning responders from ci on. */
static bool next_in_maps(cn_report *r, const uint32_t (*maps)[8], int *ci, uint32_t *cur, int max_id)
{
    while (*ci < r->nobd) {
        for (int id = (int)*cur + 1; id <= max_id; id++)
            if (bit_set(maps[*ci], id)) {
                *cur = (uint32_t)id;
                return true;
            }
        (*ci)++;
        *cur = 0;
    }
    return false;
}

static void step_obd(cn_engine *e, cn_report *r)
{
    static cn_isotp_msg msgs[CN_RPT_OBD];
    static uint8_t resp[CN_ISOTP_MAX];
    switch (r->phase) {
    case PH_PIDMAP:
    case PH_MONMAP: {
        bool mon = r->phase == PH_MONMAP;
        uint8_t req[2] = {mon ? 0x06 : 0x01, (uint8_t)(r->ci * 0x20)};
        e->bus_tx++;
        int n = cn_isotp_request_multi(&e->pf, &e->obd, req, 2, msgs, CN_RPT_OBD, 300);
        bool more = false;
        for (int i = 0; i < n; i++) {
            if (msgs[i].len < 6 || msgs[i].data[1] != req[1]) continue;
            int k = obd_index(r, msgs[i].id);
            if (k < 0) continue;
            e->bus_rx++;
            uint32_t bits = (uint32_t)msgs[i].data[2] << 24 | (uint32_t)msgs[i].data[3] << 16 | (uint32_t)msgs[i].data[4] << 8 | msgs[i].data[5];
            if (mon) r->mon_bits[k][r->ci] = bits;
            else r->pid_bits[k][r->ci] = bits;
            if (bits & 1u) more = true;
        }
        if (more && r->ci < 7) {
            r->ci++;
        } else {
            r->phase = mon ? PH_MONS : PH_PIDS;
            r->ci = 0;
            r->cur = 0;
            set_doing(e, r, mon ? "Reading the car's own self-tests" : "Reading the standard readings");
        }
        return;
    }
    case PH_PIDS:
    case PH_MONS: {
        bool mon = r->phase == PH_MONS;
        if (!next_in_maps(r, mon ? (const uint32_t (*)[8])r->mon_bits : (const uint32_t (*)[8])r->pid_bits, &r->ci, &r->cur, mon ? 0xFF : 0xFF)) {
            r->phase = mon ? PH_CODES : PH_INFOMAP;
            r->ci = 0;
            r->cur = 0;
            set_doing(e, r, mon ? "Reading the trouble codes" : "Reading the vehicle information");
            return;
        }
        cn_addr a = obd_phys(e, r->obd_rx[r->ci]);
        uint8_t req[2] = {mon ? 0x06 : 0x01, (uint8_t)r->cur};
        e->bus_tx++;
        int n = cn_isotp_request(&e->pf, &a, req, 2, resp, sizeof(resp), 200, NULL);
        if (n >= 2 && resp[1] == req[1]) {
            e->bus_rx++;
            /* a reading keeps its data bytes; a self-test reply its results, each led by its MID */
            if (mon) rec_add(r, RK_MON, (uint8_t)r->ci, (uint16_t)r->cur, resp + 1, n - 1);
            else rec_add(r, RK_PID, (uint8_t)r->ci, (uint16_t)r->cur, resp + 2, n - 2);
            if (!mon) r->nreadings++;
        }
        return;
    }
    case PH_INFOMAP: {
        uint8_t req[2] = {0x09, 0x00};
        e->bus_tx++;
        int n = cn_isotp_request_multi(&e->pf, &e->obd, req, 2, msgs, CN_RPT_OBD, 300);
        for (int i = 0; i < n; i++) {
            if (msgs[i].len < 6 || msgs[i].data[1] != 0x00) continue;
            int k = obd_index(r, msgs[i].id);
            if (k < 0) continue;
            e->bus_rx++;
            r->info_bits[k] = (uint32_t)msgs[i].data[2] << 24 | (uint32_t)msgs[i].data[3] << 16 | (uint32_t)msgs[i].data[4] << 8 | msgs[i].data[5];
        }
        r->phase = PH_INFO;
        r->ci = 0;
        r->cur = 0;
        return;
    }
    case PH_INFO: {
        uint32_t maps[CN_RPT_OBD][8];
        memset(maps, 0, sizeof(maps));
        for (int i = 0; i < r->nobd; i++) maps[i][0] = r->info_bits[i];
        if (!next_in_maps(r, (const uint32_t (*)[8])maps, &r->ci, &r->cur, 0x20)) {
            r->phase = PH_MONMAP;
            r->ci = 0;
            r->cur = 0;
            set_doing(e, r, "Asking which self-tests the car has");
            return;
        }
        cn_addr a = obd_phys(e, r->obd_rx[r->ci]);
        uint8_t req[2] = {0x09, (uint8_t)r->cur};
        e->bus_tx++;
        int n = cn_isotp_request(&e->pf, &a, req, 2, resp, sizeof(resp), 300, NULL);
        if (n >= 2 && resp[1] == req[1]) {
            e->bus_rx++;
            rec_add(r, RK_INFO, (uint8_t)r->ci, (uint16_t)r->cur, resp + 2, n - 2);
        }
        return;
    }
    case PH_CODES: {
        static const uint8_t modes[3] = {0x03, 0x07, 0x0A};
        if (r->ci >= 3) {
            r->phase = PH_UNITS;
            r->ci = 0;
            r->cur = e->can_ext ? 0 : 0x600;
            /* the units that answered the standard requests are units too */
            for (int i = 0; i < r->nobd; i++) {
                cn_addr a = obd_phys(e, r->obd_rx[i]);
                add_unit(e, r, a.tx, a.rx, a.ext, false, 0);
            }
            set_doing(e, r, "Looking for control units");
            return;
        }
        uint8_t req[1] = {modes[r->ci]};
        e->bus_tx++;
        int n = cn_isotp_request_multi(&e->pf, &e->obd, req, 1, msgs, CN_RPT_OBD, 300);
        for (int i = 0; i < n; i++) {
            if (msgs[i].len < 2) continue;
            int k = obd_index(r, msgs[i].id);
            if (k < 0) continue;
            e->bus_rx++;
            rec_add(r, RK_DTC, (uint8_t)k, modes[r->ci], msgs[i].data + 1, msgs[i].len - 1);
        }
        r->ci++;
        return;
    }
    }
}

/* ───────────── finding the control units ───────────── */

static bool profile_uses_ea(cn_engine *e)
{
    for (int i = 1; e->profile && i < e->profile->necus; i++)
        if (e->profile->ecus[i].ea) return true;
    return false;
}

static void units_done(cn_engine *e, cn_report *r)
{
    r->phase = PH_IDENT;
    r->ci = 0;
    r->cur = 0xF0FF;
    char line[160];
    snprintf(line, sizeof(line), "Found %d control unit%s; asking each what it is", r->nunits, r->nunits == 1 ? "" : "s");
    set_doing(e, r, line);
}

static void step_units(cn_engine *e, cn_report *r)
{
    static uint8_t resp[64];
    static const uint8_t vin[3] = {0x22, 0xF1, 0x90};
    if (r->phase == PH_UNITS_EA) {
        if (r->cur > 0xFF) {
            units_done(e, r);
            return;
        }
        uint8_t ta = (uint8_t)r->cur++;
        if (ta == 0xF1 || ta == 0xDF || ta == 0xEF) return; /* the tester's and the functional addresses */
        cn_addr a = {.tx = 0x6F1, .rx = 0x600u + ta, .ea = true, .ta = ta};
        e->bus_tx++;
        int n = cn_isotp_request(&e->pf, &a, vin, 3, resp, sizeof(resp), 60, NULL);
        if (n > 0 || CN_IS_NRC(n)) {
            e->bus_rx++;
            add_unit(e, r, a.tx, a.rx, false, true, ta);
        }
        return;
    }
    /* adapters that frame for us cannot all listen to every address: then the standard ones and the profile's */
    bool raw = e->pf.elm ? !e->pf.elm->no_filter : !e->pf.request && e->pf.can_send && e->pf.can_recv;
    if (e->can_ext) {
        if (r->cur > 0xFF) {
            units_done(e, r);
            return;
        }
        uint8_t ta = (uint8_t)r->cur++;
        if (ta == 0xF1 || ta == 0x33) return;
        cn_addr a = {.tx = 0x18DA00F1u | ((uint32_t)ta << 8), .rx = 0x18DAF100u | ta, .ext = true};
        e->bus_tx++;
        int n = cn_isotp_request(&e->pf, &a, vin, 3, resp, sizeof(resp), 60, NULL);
        if (n > 0 || CN_IS_NRC(n)) {
            e->bus_rx++;
            add_unit(e, r, a.tx, a.rx, true, false, 0);
        }
        return;
    }
    if (!raw) {
        /* 7E0 to 7E7 with their standard replies, then the profile's units */
        int k = (int)r->cur - 0x600;
        if (k < 8) {
            r->cur++;
            cn_addr a = {.tx = 0x7E0u + (uint32_t)k, .rx = 0x7E8u + (uint32_t)k};
            e->bus_tx++;
            int n = cn_isotp_request(&e->pf, &a, vin, 3, resp, sizeof(resp), 120, NULL);
            if (n > 0 || CN_IS_NRC(n)) add_unit(e, r, a.tx, a.rx, false, false, 0);
            return;
        }
        int pi = k - 8 + 1;
        if (e->profile && pi < e->profile->necus) {
            r->cur++;
            const cn_ecu *c = &e->profile->ecus[pi];
            if (!c->tx || c->ext) return;
            cn_addr a = {.tx = c->tx, .rx = c->rx, .ea = c->ea, .ta = c->ta};
            e->bus_tx++;
            int n = cn_isotp_request(&e->pf, &a, vin, 3, resp, sizeof(resp), 150, NULL);
            if (n > 0 || CN_IS_NRC(n)) add_unit(e, r, a.tx, a.rx, false, c->ea, c->ta);
            return;
        }
        units_done(e, r);
        return;
    }
    if (r->cur > 0x7F7) {
        if (profile_uses_ea(e)) {
            r->phase = PH_UNITS_EA;
            r->cur = 0;
            set_doing(e, r, "Looking for control units behind the gateway (extended addressing)");
        } else {
            units_done(e, r);
        }
        return;
    }
    uint32_t tx = r->cur++;
    /* the functional address, the standard reply addresses and BMW's tester address are not units */
    if (tx == 0x7DF || (tx >= 0x7E8 && tx <= 0x7EF) || tx == 0x6F1) return;
    if (r->cur % 32 == 0) {
        char line[160];
        snprintf(line, sizeof(line), "Looking for control units: %X of 7F7, %d found", (unsigned)tx, r->nunits);
        set_doing(e, r, line);
    }
    cn_addr a = {.tx = tx};
    uint32_t from = 0;
    int n = cn_request_any(e, &a, vin, 3, resp, sizeof(resp), 50, &from);
    if ((n > 0 || CN_IS_NRC(n)) && from) add_unit(e, r, tx, from, false, false, 0);
}

/* ───────────── asking each unit ───────────── */

static void note_answer(cn_report *r, cn_rpt_unit *u, int ui, uint16_t did, int n, const uint8_t *resp, bool ident)
{
    u->asked++;
    if (n >= 3 && resp[0] == 0x62 && resp[1] == (uint8_t)(did >> 8) && resp[2] == (uint8_t)did) {
        u->answered++;
        u->quiet = 0;
        /* a unit's own serial number or a workshop's code: only its length is kept */
        rec_keep(r, ident ? RK_IDENT : RK_DID, (uint8_t)ui, did, resp + 3, n - 3, ident && private_did(did) ? 0 : KEEP_BYTES);
        if (!ident) r->ndids++;
        return;
    }
    if (CN_IS_NRC(n)) {
        u->quiet = 0;
        int nrc = CN_NRC_OF(n);
        if (nrc == 0x31) {
            u->nrc31++;
        } else {
            u->nrc_other++;
            if (r->nnrc < 4096) {
                uint8_t b = (uint8_t)nrc;
                rec_add(r, RK_NRC, (uint8_t)ui, did, &b, 1);
                r->nnrc++;
            }
        }
        return;
    }
    if (n == CN_ERR_TIMEOUT && ++u->quiet >= QUIET_LIMIT) u->silent = true;
}

static void step_ident(cn_engine *e, cn_report *r)
{
    static uint8_t resp[CN_ISOTP_MAX];
    while (r->ci < r->nunits && (r->cur >= 0xF1FF || r->units[r->ci].silent)) {
        if (r->cur >= 0xF1FF && !r->units[r->ci].silent && r->units[r->ci].asked) r->units[r->ci].searched |= 1u << 15;
        r->ci++;
        r->cur = 0xF0FF;
    }
    if (r->ci >= r->nunits) {
        r->phase = r->plan == CN_RPT_QUICK ? PH_DONE : PH_SWEEP;
        r->task = 0;
        r->ci = -1;
        plan_tasks(r);
        set_doing(e, r, "Searching for the identifiers each unit answers");
        return;
    }
    cn_rpt_unit *u = &r->units[r->ci];
    uint16_t did = (uint16_t)++r->cur;
    if (did == 0xF100) {
        char nm[48], line[160];
        unit_name(e, u, nm, sizeof(nm));
        snprintf(line, sizeof(line), "Asking %s what it is", nm);
        set_doing(e, r, line);
    }
    cn_addr a = unit_addr(u);
    uint8_t req[3] = {0x22, (uint8_t)(did >> 8), (uint8_t)did};
    e->bus_tx++;
    int n = cn_isotp_request(&e->pf, &a, req, 3, resp, sizeof(resp), u->ea ? 100 : 80, NULL);
    if (n > 0) e->bus_rx++;
    note_answer(r, u, r->ci, did, n, resp, true);
}

static void step_sweep(cn_engine *e, cn_report *r)
{
    static uint8_t resp[CN_ISOTP_MAX];
    int64_t t0 = now_ms(e);
    if (r->budget_ms && t0 - r->started_ms >= r->budget_ms) {
        lock(e);
        r->phase = PH_DONE;
        unlock(e);
        return;
    }
    int ui, rank;
    for (;;) {
        if (r->ci < 0) {
            if (!task_at(r, r->task, &ui, &rank)) {
                r->phase = PH_DONE;
                return;
            }
            if (r->units[ui].silent) {
                r->task++;
                continue;
            }
            r->ci = ui;
            r->cj = rank;
            int role = role_of(r->units[ui].role);
            r->cur = k_ranges[role][rank][0];
            char nm[48], line[160];
            unit_name(e, &r->units[ui], nm, sizeof(nm));
            char at[16];
            addr_text(&r->units[ui], at, sizeof(at));
            snprintf(line, sizeof(line), "Searching %s (%s): identifiers %04X to %04X", nm, at, k_ranges[role][rank][0], k_ranges[role][rank][1]);
            set_doing(e, r, line);
        }
        cn_rpt_unit *u = &r->units[r->ci];
        int role = role_of(u->role);
        if (u->silent || r->cur > k_ranges[role][r->cj][1]) {
            if (!u->silent) {
                uint16_t lo = k_ranges[role][r->cj][0], hi = k_ranges[role][r->cj][1];
                if ((lo & 0x0FFF) == 0 && (hi & 0x0FFF) == 0x0FFF) u->searched |= 1u << (lo >> 12);
                else if (lo == 0xF000) u->searched |= 1u << 16;
                else if (lo == 0xF200) u->searched |= 1u << 17;
            }
            r->ci = -1;
            r->task++;
            continue;
        }
        break;
    }
    cn_rpt_unit *u = &r->units[r->ci];
    uint16_t did = (uint16_t)r->cur++;
    cn_addr a = unit_addr(u);
    uint8_t req[3] = {0x22, (uint8_t)(did >> 8), (uint8_t)did};
    e->bus_tx++;
    int n = cn_isotp_request(&e->pf, &a, req, 3, resp, sizeof(resp), u->ea ? 80 : 60, NULL);
    if (n > 0) e->bus_rx++;
    note_answer(r, u, r->ci, did, n, resp, false);
    r->swept++;
    r->sweep_ms += now_ms(e) - t0;
}

bool cn_report_step(cn_engine *e)
{
    cn_report *r = e->report;
    if (!r || !r->running) return false;
    if (e->vs != CN_VS_KOEO) {
        finish(e, e->vs == CN_VS_RUN ? "The engine was started." : "The car stopped answering (ignition switched off?).");
        return false;
    }
    if (!isnan(e->vbat) && e->vbat > 6 && e->vbat < BATTERY_STOP_V) {
        char why[100];
        snprintf(why, sizeof(why), "The battery fell to %.1f V; stopped so the car still starts.", (double)e->vbat);
        finish(e, why);
        return false;
    }
    if (r->phase <= PH_CODES) step_obd(e, r);
    else if (r->phase <= PH_UNITS_EA) step_units(e, r);
    else if (r->phase == PH_IDENT) step_ident(e, r);
    else if (r->phase == PH_SWEEP) step_sweep(e, r);
    if (r->phase == PH_DONE) finish(e, r->full ? "The report is full: it holds as much as CANary can keep." : NULL);
    return true;
}

/* ───────────── what the page shows while it runs ───────────── */

/* Identifiers the plan still has to ask, as far as its time allows. */
static uint32_t planned_left(const cn_report *r)
{
    uint32_t left = 0;
    int ui, rank;
    for (int k = r->task; task_at(r, k, &ui, &rank); k++) {
        const cn_rpt_unit *u = &r->units[ui];
        if (u->silent) continue;
        int role = role_of(u->role);
        uint32_t lo = k_ranges[role][rank][0], hi = k_ranges[role][rank][1];
        if (k == r->task && r->ci == ui && r->cj == rank) lo = r->cur;
        if (hi >= lo) left += hi - lo + 1;
    }
    return left;
}

void cn_json_report_status(cn_engine *e, cn_jw *w)
{
    lock(e);
    cn_report *r = e->report;
    const char *blocked = cn_report_blocked(e);
    cn_jw_obj(w);
    cn_jw_kbool(w, "running", r && r->running);
    cn_jw_kbool(w, "done", r && r->done);
    cn_jw_kbool(w, "can_start", !blocked);
    cn_jw_kstr(w, "why_not", blocked ? blocked : "");
    cn_jw_knum(w, "battery_v", e->vbat, 1);
    if (r && (r->running || r->done)) {
        int64_t now = now_ms(e);
        int64_t elapsed = (r->running ? now : r->finished_ms) - r->started_ms;
        cn_jw_kstr(w, "plan", k_plans[r->plan]);
        cn_jw_kstr(w, "doing", r->doing);
        cn_jw_kstr(w, "stopped", r->stopped);
        cn_jw_kbool(w, "complete", r->complete);
        cn_jw_kint(w, "elapsed_s", elapsed / 1000);
        cn_jw_kint(w, "started_at", r->started_wall);
        cn_jw_kint(w, "finished_at", r->finished_wall);
        cn_jw_kint(w, "units", r->nunits);
        cn_jw_kint(w, "identifiers", r->ndids);
        cn_jw_kint(w, "readings", r->nreadings);
        cn_jw_kint(w, "refused", r->nnrc);
        /* How far along: the standard part and the search for units are about two minutes; the search
         * for identifiers then fills the plan's time, or for "everything", what is left to ask. */
        int pct = 0;
        long left_s = -1;
        double per = r->swept > 50 ? (double)r->sweep_ms / r->swept : 25.0;
        if (r->running) {
            if (r->phase <= PH_CODES) pct = 2 + r->phase;
            else if (r->phase <= PH_UNITS_EA) pct = 10 + (int)((r->cur > 0x600 ? r->cur - 0x600 : r->cur) * 10 / 0x200);
            else if (r->phase == PH_IDENT) pct = 20 + (r->nunits ? r->ci * 10 / r->nunits : 0);
            else {
                double left_ms = planned_left(r) * per;
                if (r->budget_ms) {
                    double budget_left = (double)(r->budget_ms - elapsed);
                    if (budget_left < left_ms) left_ms = budget_left;
                }
                if (left_ms < 0) left_ms = 0;
                left_s = (long)(left_ms / 1000);
                pct = 30 + (int)(70.0 * (elapsed / (elapsed + left_ms + 1)));
            }
            if (r->phase < PH_SWEEP && r->plan != CN_RPT_QUICK) {
                /* before the search starts, its share is the plan's time */
                left_s = r->budget_ms ? (long)((r->budget_ms - elapsed) / 1000) : -1;
            }
            if (pct > 99) pct = 99;
        } else {
            pct = 100;
        }
        cn_jw_kint(w, "progress", pct);
        if (left_s >= 0) cn_jw_kint(w, "left_s", left_s);
        cn_jw_kint(w, "size", (long long)r->size);
        cn_jw_kstr(w, "name", r->name);
        cn_jw_key(w, "found");
        cn_jw_arr(w);
        for (int i = 0; i < r->nunits; i++) {
            const cn_rpt_unit *u = &r->units[i];
            char nm[48], at[16];
            unit_name(e, u, nm, sizeof(nm));
            addr_text(u, at, sizeof(at));
            cn_jw_obj(w);
            cn_jw_kstr(w, "name", nm);
            cn_jw_kstr(w, "address", at);
            char rx[12];
            snprintf(rx, sizeof(rx), "%X", (unsigned)u->rx);
            cn_jw_kstr(w, "reply", rx);
            cn_jw_kint(w, "answered", u->answered);
            cn_jw_kint(w, "asked", u->asked);
            cn_jw_kbool(w, "quiet", u->silent);
            cn_jw_end_obj(w);
        }
        cn_jw_end_arr(w);
    }
    cn_jw_end_obj(w);
    unlock(e);
}

/* ───────────── the report itself ───────────── */

static void jw_hex(cn_jw *w, const char *key, const uint8_t *d, int n)
{
    char buf[2 * KEEP_BYTES + 1];
    if (n > KEEP_BYTES) n = KEEP_BYTES;
    for (int i = 0; i < n; i++) snprintf(buf + i * 2, 3, "%02X", d[i]);
    buf[n * 2] = 0;
    cn_jw_kstr(w, key, buf);
}

/* An answer that reads as text (part numbers, software versions, names) gets a "text" too. */
static void jw_text(cn_jw *w, const uint8_t *d, int n)
{
    if (n < 3) return;
    int printable = 0;
    for (int i = 0; i < n; i++)
        if ((d[i] >= 0x20 && d[i] < 0x7F) || d[i] == 0) printable++;
    if (printable * 10 < n * 9) return;
    char buf[KEEP_BYTES + 1];
    int o = 0;
    for (int i = 0; i < n && o < KEEP_BYTES; i++) {
        if (d[i] == 0) { /* padding: one gap between the items it separates */
            if (o && buf[o - 1] != ' ') buf[o++] = ' ';
            continue;
        }
        buf[o++] = d[i] >= 0x20 && d[i] < 0x7F ? (char)d[i] : '.';
    }
    while (o && buf[o - 1] == ' ') o--;
    buf[o] = 0;
    if (o >= 3) cn_jw_kstr(w, "text", buf);
}

/* A standard reading decoded the way the profile in use decodes it, when it knows that reading. */
static void jw_pid_value(cn_engine *e, cn_jw *w, uint8_t pid, const uint8_t *d, int n)
{
    const cn_profile *p = e->profile;
    for (int i = 0; p && i < p->nsignals; i++) {
        const cn_signal *s = &p->signals[i];
        for (int k = 0; k < s->nsrc; k++) {
            const cn_source *src = &s->src[k];
            if (src->kind != CN_SRC_OBD || src->ecu != 0 || src->mode != 0x01 || src->code != pid) continue;
            double raw;
            if (!cn_extract_bits(d, n, src->bit, src->len, src->sign, src->lsb, &raw)) continue;
            cn_jw_kstr(w, "name", s->name);
            cn_jw_knum(w, "value", raw * src->mul / src->div + src->add, s->dec + 1);
            cn_jw_kstr(w, "unit", s->unit);
            cn_jw_kstr(w, "reading", s->id);
            return;
        }
    }
}

static const uint8_t *rec_next(const cn_report *r, size_t *off, uint8_t *kind, uint8_t *idx, uint16_t *id, int *len, int *kept)
{
    if (*off + 7 > r->arena_len) return NULL;
    const uint8_t *p = r->arena + *off;
    *kind = p[0];
    *idx = p[1];
    *id = (uint16_t)(p[2] << 8 | p[3]);
    *len = p[4] << 8 | p[5];
    *kept = p[6];
    *off += 7 + (size_t)*kept;
    return p + 7;
}

static void jw_codes(cn_jw *w, const uint8_t *d, int n, uint8_t kind)
{
    cn_dtc codes[24];
    /* d is the reply without its service byte: count, then two bytes a code */
    uint8_t buf[2 + 64];
    int m = n + 1 < (int)sizeof(buf) ? n + 1 : (int)sizeof(buf);
    buf[0] = 0;
    memcpy(buf + 1, d, (size_t)(m - 1));
    int k = cn_dtc_parse_obd(buf, m, kind, 0, codes, 24);
    for (int i = 0; i < k; i++) cn_jw_str(w, codes[i].code);
}

static void build_obd(cn_engine *e, cn_report *r, cn_jw *w)
{
    cn_jw_key(w, "obd");
    cn_jw_arr(w);
    for (int u = 0; u < r->nobd; u++) {
        char id[12];
        cn_jw_obj(w);
        snprintf(id, sizeof(id), "%X", (unsigned)r->obd_rx[u]);
        cn_jw_kstr(w, "reply", id);
        cn_addr a = obd_phys(e, r->obd_rx[u]);
        snprintf(id, sizeof(id), "%X", (unsigned)a.tx);
        cn_jw_kstr(w, "address", id);
        cn_jw_key(w, "pids");
        cn_jw_arr(w);
        for (int pid = 1; pid <= 0xFF; pid++)
            if (bit_set(r->pid_bits[u], pid)) {
                snprintf(id, sizeof(id), "%02X", pid);
                cn_jw_str(w, id);
            }
        cn_jw_end_arr(w);
        for (int part = 0; part < 4; part++) {
            static const char *const keys[] = {"readings", "info", "self_tests", "codes"};
            static const uint8_t kinds[] = {RK_PID, RK_INFO, RK_MON, RK_DTC};
            cn_jw_key(w, keys[part]);
            if (part == 3) cn_jw_obj(w);
            else cn_jw_arr(w);
            size_t off = 0;
            uint8_t kind, idx;
            uint16_t rid;
            int len, kept;
            const uint8_t *d;
            while ((d = rec_next(r, &off, &kind, &idx, &rid, &len, &kept))) {
                if (kind != kinds[part] || idx != u) continue;
                if (part == 3) {
                    static const char *const names[] = {"stored", "pending", "permanent"};
                    int which = rid == 0x03 ? 0 : rid == 0x07 ? 1 : 2;
                    cn_jw_key(w, names[which]);
                    cn_jw_arr(w);
                    jw_codes(w, d, kept, (uint8_t)(which + 1));
                    cn_jw_end_arr(w);
                    continue;
                }
                if (part == 2) {
                    /* each result: MID TID UASID value(2) min(2) max(2) */
                    for (int i = 0; i + 8 < kept; i += 9) {
                        const uint8_t *t = d + i;
                        if (t[0] == 0) continue;
                        double v, lo, hi;
                        const char *unit = "";
                        char nm[56];
                        cn_jw_obj(w);
                        snprintf(id, sizeof(id), "%02X", t[0]);
                        cn_jw_kstr(w, "mid", id);
                        snprintf(id, sizeof(id), "%02X", t[1]);
                        cn_jw_kstr(w, "tid", id);
                        snprintf(id, sizeof(id), "%02X", t[2]);
                        cn_jw_kstr(w, "uas", id);
                        cn_jw_kstr(w, "name", cn_mid_name(t[0], nm, sizeof(nm)));
                        if (cn_uas_scale(t[2], (uint16_t)(t[3] << 8 | t[4]), &v, &unit) && cn_uas_scale(t[2], (uint16_t)(t[5] << 8 | t[6]), &lo, &unit) &&
                            cn_uas_scale(t[2], (uint16_t)(t[7] << 8 | t[8]), &hi, &unit)) {
                            cn_jw_knum(w, "value", v, 4);
                            cn_jw_knum(w, "min", lo, 4);
                            cn_jw_knum(w, "max", hi, 4);
                            cn_jw_kstr(w, "unit", unit);
                        }
                        jw_hex(w, "hex", t, 9);
                        cn_jw_end_obj(w);
                    }
                    continue;
                }
                cn_jw_obj(w);
                snprintf(id, sizeof(id), "%02X", rid);
                cn_jw_kstr(w, part == 0 ? "pid" : "type", id);
                uint8_t tmp[KEEP_BYTES];
                memcpy(tmp, d, (size_t)kept);
                if (part == 1) cn_redact_vin((char *)tmp, (size_t)kept, e->vin);
                jw_hex(w, "hex", tmp, kept);
                if (part == 0) jw_pid_value(e, w, (uint8_t)rid, tmp, kept);
                else if (kept > 1) jw_text(w, tmp + 1, kept - 1); /* after the count of items */
                cn_jw_end_obj(w);
            }
            if (part == 3) cn_jw_end_obj(w);
            else cn_jw_end_arr(w);
        }
        cn_jw_end_obj(w);
    }
    cn_jw_end_arr(w);
}

static void build_units(cn_engine *e, cn_report *r, cn_jw *w)
{
    cn_jw_key(w, "units");
    cn_jw_arr(w);
    for (int u = 0; u < r->nunits; u++) {
        const cn_rpt_unit *un = &r->units[u];
        char nm[48], id[16];
        cn_jw_obj(w);
        unit_name(e, un, nm, sizeof(nm));
        cn_jw_kstr(w, "name", nm);
        snprintf(id, sizeof(id), "%X", (unsigned)un->tx);
        cn_jw_kstr(w, "address", id);
        snprintf(id, sizeof(id), "%X", (unsigned)un->rx);
        cn_jw_kstr(w, "reply", id);
        if (un->ea) {
            snprintf(id, sizeof(id), "%02X", un->ta);
            cn_jw_kstr(w, "extended_address", id);
        }
        if (un->ext) cn_jw_kint(w, "id_bits", 29);
        if (un->pecu > 0 && e->profile) cn_jw_kstr(w, "profile_unit", e->profile->ecus[un->pecu].id);
        cn_jw_kstr(w, "role", un->role == 1 ? "engine" : un->role == 2 ? "transmission" : "other");
        cn_jw_kint(w, "asked", un->asked);
        cn_jw_kint(w, "answered", un->answered);
        cn_jw_kint(w, "out_of_range", un->nrc31);
        if (un->silent) cn_jw_kbool(w, "went_quiet", true);
        cn_jw_key(w, "searched");
        cn_jw_arr(w);
        for (int b = 0; b < 15; b++)
            if (un->searched & (1u << b)) {
                snprintf(id, sizeof(id), "%X000-%XFFF", b, b);
                cn_jw_str(w, id);
            }
        if (un->searched & (1u << 16)) cn_jw_str(w, "F000-F0FF");
        if (un->searched & (1u << 15)) cn_jw_str(w, "F100-F1FF");
        if (un->searched & (1u << 17)) cn_jw_str(w, "F200-FFFF");
        cn_jw_end_arr(w);
        static const char *const keys[] = {"identification", "identifiers", "refused"};
        static const uint8_t kinds[] = {RK_IDENT, RK_DID, RK_NRC};
        for (int part = 0; part < 3; part++) {
            cn_jw_key(w, keys[part]);
            cn_jw_arr(w);
            size_t off = 0;
            uint8_t kind, idx;
            uint16_t did;
            int len, kept;
            const uint8_t *d;
            while ((d = rec_next(r, &off, &kind, &idx, &did, &len, &kept))) {
                if (kind != kinds[part] || idx != u) continue;
                cn_jw_obj(w);
                snprintf(id, sizeof(id), "%04X", did);
                cn_jw_kstr(w, "did", id);
                if (part == 2) {
                    snprintf(id, sizeof(id), "%02X", kept ? d[0] : 0);
                    cn_jw_kstr(w, "nrc", id);
                    cn_jw_end_obj(w);
                    continue;
                }
                cn_jw_kint(w, "len", len);
                if (part == 0 && private_did(did)) {
                    cn_jw_kstr(w, "left_out", "identifies this unit or a workshop, not the model");
                    cn_jw_end_obj(w);
                    continue;
                }
                uint8_t tmp[KEEP_BYTES];
                memcpy(tmp, d, (size_t)kept);
                cn_redact_vin((char *)tmp, (size_t)kept, e->vin);
                jw_hex(w, "hex", tmp, kept);
                jw_text(w, tmp, kept);
                cn_jw_end_obj(w);
            }
            cn_jw_end_arr(w);
        }
        cn_jw_end_obj(w);
    }
    cn_jw_end_arr(w);
    /* units the profile expects that did not answer */
    cn_jw_key(w, "not_found");
    cn_jw_arr(w);
    for (int i = 1; e->profile && i < e->profile->necus; i++) {
        const cn_ecu *c = &e->profile->ecus[i];
        if (!c->tx) continue;
        bool seen = false;
        for (int u = 0; u < r->nunits; u++)
            if (r->units[u].pecu == i) seen = true;
        if (seen) continue;
        char id[12];
        cn_jw_obj(w);
        cn_jw_kstr(w, "profile_unit", c->id);
        cn_jw_kstr(w, "name", c->name);
        snprintf(id, sizeof(id), "%X", (unsigned)c->tx);
        cn_jw_kstr(w, "address", id);
        cn_jw_end_obj(w);
    }
    cn_jw_end_arr(w);
}

static void build(cn_engine *e)
{
    cn_report *r = e->report;
    cn_buf b;
    cn_buf_init(&b);
    cn_jw w;
    cn_jw_init(&w, &b);
    char when[24] = "", day[20] = "undated", model[12];
    int64_t wall = e->pf.wall_s(e->pf.ctx);
    if (wall > 0) {
        cn_iso8601(wall, when);
        snprintf(day, sizeof(day), "%.4s%.2s%.2s", when, when + 5, when + 8);
    }
    snprintf(model, sizeof(model), "%.11s", e->vin);
    lock(e);
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "format", "canary-vehicle-report");
    cn_jw_kint(&w, "format_version", 1);
    cn_jw_kstr(&w, "about", "What this car answers over OBD-II and UDS, made by CANary's \"Test this car\" for writing or fixing its "
                            "profile. Read-only requests. The VIN's serial part, unit serial numbers and workshop codes are left out. "
                            "Format: docs/vehicle-report.md in github.com/au12/CANary.");
    cn_jw_kstr(&w, "firmware", CN_FW_VERSION);
    cn_jw_kstr(&w, "board", e->board);
    cn_jw_kstr(&w, "made", when);
    cn_jw_kstr(&w, "plan", k_plans[r->plan]);
    cn_jw_kbool(&w, "complete", r->complete);
    if (r->stopped[0]) cn_jw_kstr(&w, "stopped", r->stopped);
    cn_jw_kint(&w, "took_s", (r->finished_ms - r->started_ms) / 1000);
    cn_jw_kint(&w, "identifiers_asked", r->swept);
    if (r->swept) cn_jw_knum(&w, "ms_per_request", (double)r->sweep_ms / r->swept, 1);
    cn_jw_key(&w, "car");
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "vin_model", model);
    cn_jw_kstr(&w, "profile", e->profile->id);
    cn_jw_kstr(&w, "profile_name", e->profile->name);
    cn_jw_kstr(&w, "profile_hash", e->profile->hash);
    cn_jw_kbool(&w, "tuned", e->cfg.tuned);
    cn_jw_knum(&w, "odometer_km", e->last_odo_km > 0 ? e->last_odo_km : NAN, 0);
    cn_jw_knum(&w, "battery_v", e->vbat, 2);
    cn_jw_end_obj(&w);
    cn_jw_key(&w, "bus");
    cn_jw_obj(&w);
    cn_jw_kint(&w, "bitrate", e->can_bitrate);
    cn_jw_kint(&w, "id_bits", e->can_ext ? 29 : 11);
    cn_jw_kbool(&w, "adapter", cn_adapter(e));
    if (e->pf.elm) {
        cn_jw_kstr(&w, "dongle", e->pf.elm->id);
        cn_jw_kstr(&w, "protocol", cn_elm_proto_name(e->pf.elm->proto));
        cn_jw_knum(&w, "ms_per_request", e->pf.elm->ms, 0);
    }
    cn_jw_end_obj(&w);
    unlock(e);
    build_obd(e, r, &w);
    build_units(e, r, &w);
    cn_jw_end_obj(&w);

    char *dir_path = NULL;
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    lock(e);
    snprintf(r->name, sizeof(r->name), "canary-report-%s-%s.json", model[0] ? model : "car", day);
    r->size = b.len;
    free(r->mem);
    r->mem = NULL;
    r->file[0] = 0;
    unlock(e);
    if (dir && b.p) {
        cn_buf pb;
        cn_buf_init(&pb);
        cn_buf_printf(&pb, "%s/report.json", dir);
        dir_path = cn_buf_take(&pb);
    }
    if (dir_path && cn_write_file(dir_path, b.p, b.len) == 0) {
        lock(e);
        cn_strlcpy(r->file, dir_path, sizeof(r->file));
        unlock(e);
        cn_buf_free(&b);
    } else {
        char *mem = cn_buf_take(&b);
        lock(e);
        r->mem = mem;
        unlock(e);
    }
    free(dir_path);
    /* the raw answers are in the report now */
    lock(e);
    free(r->arena);
    r->arena = NULL;
    r->arena_len = r->arena_cap = 0;
    unlock(e);
}

/* A report from before a restart is on storage: offer it again. */
void cn_report_scan(cn_engine *e)
{
    const char *dir = e->pf.data_dir ? e->pf.data_dir(e->pf.ctx) : NULL;
    if (!dir) return;
    char path[180];
    snprintf(path, sizeof(path), "%s/report.json", dir);
    long size = cn_file_size(path);
    if (size <= 0) return;
    if (!e->report) e->report = calloc(1, sizeof(cn_report));
    if (!e->report || e->report->running) return;
    cn_report *r = e->report;
    lock(e);
    cn_strlcpy(r->file, path, sizeof(r->file));
    r->size = (size_t)size;
    r->done = true;
    r->complete = true;
    snprintf(r->name, sizeof(r->name), "canary-report.json");
    unlock(e);
}
