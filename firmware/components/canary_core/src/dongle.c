/* Recognising an OBD dongle, and a test that says what one can do.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The report is meant to be sent by people with a dongle nobody here has: it holds what is needed to support
 * it, and nothing that says whose it is. Bluetooth addresses are never handed to it, and the last six
 * characters of the car's VIN are taken out of every answer. */
#include "canary/core.h"

#include "cJSON.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ───────────── recognising ───────────── */

static bool like(const char *pattern, const char *text)
{
    char p[64], t[64];
    size_t i;
    for (i = 0; pattern[i] && i < sizeof(p) - 1; i++) p[i] = (char)tolower((unsigned char)pattern[i]);
    p[i] = 0;
    for (i = 0; text[i] && i < sizeof(t) - 1; i++) t[i] = (char)tolower((unsigned char)text[i]);
    t[i] = 0;
    return cn_glob(p, t);
}

/* "0000FFF0-0000-1000-8000-00805F9B34FB" and "fff0" are the same: the short form when there is one, in capitals. */
static void short_uuid(const char *in, char out[40])
{
    size_t n = 0;
    for (; *in && n < 39; in++) out[n++] = (char)toupper((unsigned char)*in);
    out[n] = 0;
    if (n == 36 && !strcmp(out + 8, "-0000-1000-8000-00805F9B34FB")) {
        const char *s = !strncmp(out, "0000", 4) ? out + 4 : out;
        size_t k = (size_t)(out + 8 - s);
        memmove(out, s, k);
        out[k] = 0;
    }
}

static const char *str(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static const cJSON *find_known(const cJSON *doc, const char *name)
{
    const cJSON *d, *n;
    if (!name || !*name) return NULL;
    cJSON_ArrayForEach(d, cJSON_GetObjectItemCaseSensitive(doc, "dongles"))
        cJSON_ArrayForEach(n, cJSON_GetObjectItemCaseSensitive(d, "names"))
            if (cJSON_IsString(n) && like(n->valuestring, name)) return d;
    return NULL;
}

static int service_rank(const cJSON *doc, const char *uuid)
{
    const cJSON *s;
    int i = 0;
    cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(doc, "services"))
    {
        if (cJSON_IsString(s) && !strcasecmp(s->valuestring, uuid)) return i;
        i++;
    }
    return -1;
}

int cn_dongle_likely(const char *known, const char *name, const char *services, char *label, size_t label_len)
{
    cJSON *doc = cJSON_Parse(known ? known : "");
    const cJSON *d = find_known(doc, name);
    int score = 0;
    cn_strlcpy(label, name && *name ? name : "Unnamed device", label_len);
    if (d) {
        bool clone = !strcmp(str(d, "id"), "elm-clone");
        score = clone ? 2 : 3;
        if (!clone) cn_strlcpy(label, str(d, "name"), label_len);
    } else if (services) {
        char u[40];
        for (const char *s = services; *s && !score;) {
            size_t k = strcspn(s, ", ");
            char one[40];
            snprintf(one, sizeof(one), "%.*s", (int)(k < 39 ? k : 39), s);
            short_uuid(one, u);
            if (*u && service_rank(doc, u) >= 0) score = 1;
            s += k;
            while (*s == ',' || *s == ' ') s++;
        }
    }
    cJSON_Delete(doc);
    return score;
}

static bool has_prop(const cJSON *ch, const char *what)
{
    const cJSON *p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(ch, "props"))
        if (cJSON_IsString(p) && !strcmp(p->valuestring, what)) return true;
    return false;
}

char *cn_dongle_pick(const char *known, const char *name, const char *services)
{
    typedef struct { const char *svc, *no, *wr; bool resp; int rank; const char *why; } cand;
    cJSON *doc = cJSON_Parse(known ? known : ""), *sv = cJSON_Parse(services ? services : "");
    const cJSON *d = find_known(doc, name), *link = cJSON_GetObjectItemCaseSensitive(d, "link");
    cand c[24];
    int n = 0;
    const cJSON *s, *a, *b;
    cJSON_ArrayForEach(s, sv)
    {
        char su[40];
        short_uuid(str(s, "uuid"), su);
        /* the standard services (battery, device information...) carry no commands; 18F0 only looks like one */
        if (strlen(su) == 4 && !strncmp(su, "18", 2) && strcmp(su, "18F0") != 0) continue;
        const cJSON *chars = cJSON_GetObjectItemCaseSensitive(s, "chars");
        cJSON_ArrayForEach(a, chars)
        {
            if (!has_prop(a, "notify") && !has_prop(a, "indicate")) continue;
            cJSON_ArrayForEach(b, chars)
            {
                if (!has_prop(b, "write") && !has_prop(b, "writeNoResponse")) continue;
                if (n == (int)(sizeof(c) / sizeof(c[0]))) break;
                char au[40], bu[40];
                short_uuid(str(a, "uuid"), au);
                short_uuid(str(b, "uuid"), bu);
                cand *k = &c[n++];
                k->svc = str(s, "uuid");
                k->no = str(a, "uuid");
                k->wr = str(b, "uuid");
                k->resp = has_prop(b, "write");
                int r = service_rank(doc, su);
                k->rank = r >= 0 ? 10 + r : 100;
                k->why = r >= 0 ? "a service OBD dongles use" : "it can send and be written to";
                char x[40];
                short_uuid(str(link, "service"), x);
                if (link && !strcmp(x, su)) {
                    short_uuid(str(link, "notify"), x);
                    bool same = !strcmp(x, au);
                    short_uuid(str(link, "write"), x);
                    if (same && !strcmp(x, bu)) {
                        k->rank = 0;
                        k->why = "how this dongle is known to work";
                    }
                }
                /* one characteristic for both directions, when there are others, is usually the one for settings */
                if (k->rank && !strcmp(au, bu) && cJSON_GetArraySize(chars) > 1) k->rank += 40;
                if (k->rank && !has_prop(a, "notify")) k->rank += 5;
            }
        }
    }
    cn_buf out;
    cn_jw w;
    cn_buf_init(&out);
    cn_jw_init(&w, &out);
    cn_jw_arr(&w);
    for (int round = 0; round < n; round++) {
        int best = -1;
        for (int i = 0; i < n; i++)
            if (c[i].rank >= 0 && (best < 0 || c[i].rank < c[best].rank)) best = i;
        cn_jw_obj(&w);
        cn_jw_kstr(&w, "service", c[best].svc);
        cn_jw_kstr(&w, "notify", c[best].no);
        cn_jw_kstr(&w, "write", c[best].wr);
        cn_jw_kbool(&w, "response", c[best].resp);
        cn_jw_kstr(&w, "why", c[best].why);
        cn_jw_end_obj(&w);
        c[best].rank = -1;
    }
    cn_jw_end_arr(&w);
    cJSON_Delete(doc);
    cJSON_Delete(sv);
    return cn_buf_take(&out);
}

/* ───────────── the test ───────────── */

typedef struct {
    char cmd[24];
    int64_t at;
    int ms;
    char *reply;
} line_t;

enum { T_CONTACT = 0, T_ASK, T_KNOWS, T_PACE, T_CLEAN, T_BUS, T_CAR, T_CARPACE, T_BATCH, T_UNITS, T_DONE };

typedef struct {
    int n;
    float v[24];
} times_t;

struct cn_dongle_test {
    cn_elm d;
    bool car, stopped;
    int phase, i;
    char doing[96];
    char *connection, *app;
    int64_t t0;
    line_t *lines;
    int nlines, cap;
    /* what came out */
    bool answers, elm, gone;
    char vin[18];
    uint32_t knows;  /* bit per entry of k_knows */
    int proto, search_ms;
    bool volt, bus, vin_ok, long_ok, count_ok, multi2, multi6, own_addr, uds, ea_ok, any_filter;
    int units;
    times_t at, one, counted;
};

/* Every setting the driver would like to use, asked for by setting it. All of them last until the next reset only. */
static const struct { const char *cmd, *name; } k_knows[] = {
    {"ATE0", "echo"},          {"ATL0", "linefeeds"},      {"ATS0", "spaces"},          {"ATH1", "headers"},
    {"ATAT1", "adaptive_1"},   {"ATAT2", "adaptive_2"},    {"ATST32", "timeout"},       {"ATCAF1", "can_format"},
    {"ATAL", "long_messages"}, {"ATSH7E0", "header"},      {"ATCP18", "priority"},      {"ATCRA7E8", "reply_filter"},
    {"ATCF600", "filter"},     {"ATCM600", "mask"},        {"ATAR", "filter_auto"},     {"ATCEA60", "extended_address"},
    {"ATCEA", "extended_off"}, {"ATFCSH7E0", "flow_id"},   {"ATFCSD300000", "flow_data"}, {"ATFCSM1", "flow_own"},
    {"ATFCSM0", "flow_auto"},  {"ATPBC101", "own_protocol"}, {"ATSP0", "search"},       {"ATD", "defaults"},
};
#define NKNOWS ((int)(sizeof(k_knows) / sizeof(k_knows[0])))
static const char *const k_ask[] = {"ATI", "AT@1", "ATRV", "ATDP", "ATDPN", "ATIGN", "ATPPS", "STI", "STDI", "STDIX", "VTVERS"};
#define NASK ((int)(sizeof(k_ask) / sizeof(k_ask[0])))
static const char *const k_car[] = {"0100", "0120", "0140", "0160", "0101", "010C", "010D", "0105", "0142", "01A6", "0900", "0902", "0904", "03"};
#define NCAR ((int)(sizeof(k_car) / sizeof(k_car[0])))

static void note(void *ctx, const char *cmd, const char *reply, int ms)
{
    cn_dongle_test *t = ctx;
    if (t->nlines == t->cap) {
        int cap = t->cap ? t->cap * 2 : 64;
        line_t *l = cap > 2000 ? NULL : realloc(t->lines, sizeof(line_t) * (size_t)cap);
        if (!l) return;
        t->lines = l;
        t->cap = cap;
    }
    line_t *l = &t->lines[t->nlines++];
    cn_strlcpy(l->cmd, cmd, sizeof(l->cmd));
    l->at = t->d.io.mono_ms(t->d.io.ctx) - t->t0 - ms;
    l->ms = ms;
    l->reply = strdup(reply);
}

cn_dongle_test *cn_dongle_test_new(const cn_serial *io, const char *connection, const char *app, bool car)
{
    cn_dongle_test *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    cn_elm_init(&t->d, io);
    t->d.tap = note;
    t->d.tap_ctx = t;
    t->car = car;
    t->connection = strdup(connection && *connection ? connection : "null");
    t->app = strdup(app ? app : "");
    t->t0 = io->mono_ms(io->ctx);
    cn_strlcpy(t->doing, "Saying hello", sizeof(t->doing));
    return t;
}

void cn_dongle_test_free(cn_dongle_test *t)
{
    if (!t) return;
    for (int i = 0; i < t->nlines; i++) free(t->lines[i].reply);
    free(t->lines);
    free(t->connection);
    free(t->app);
    free(t);
}

static void next(cn_dongle_test *t, int phase, const char *doing)
{
    t->phase = phase;
    t->i = 0;
    cn_strlcpy(t->doing, doing, sizeof(t->doing));
}

static void add(times_t *x, int ms)
{
    if (x->n < (int)(sizeof(x->v) / sizeof(x->v[0]))) x->v[x->n++] = (float)ms;
}

static int cmp(const void *a, const void *b) { return *(const float *)a > *(const float *)b ? 1 : *(const float *)a < *(const float *)b ? -1 : 0; }
static float median(const times_t *x)
{
    float v[24];
    if (!x->n) return NAN;
    memcpy(v, x->v, sizeof(float) * (size_t)x->n);
    qsort(v, (size_t)x->n, sizeof(float), cmp);
    return v[x->n / 2];
}

/* The answers to "0902" are several frames; the VIN is needed to take it out of the report again. */
static void read_vin(cn_dongle_test *t)
{
    static const uint8_t q[2] = {0x09, 0x02};
    cn_addr a = {.tx = cn_elm_is_29bit(t->proto) ? 0x18DB33F1u : 0x7DF, .ext = cn_elm_is_29bit(t->proto)};
    cn_isotp_msg *m = malloc(sizeof(*m) * 3);
    if (!m) return;
    int n = cn_elm_parse(t->d.buf, t->proto, &a, q, m, 3, NULL);
    for (int i = 0; i < n; i++) {
        if (m[i].len < 19 || m[i].data[0] != 0x49) continue;
        memcpy(t->vin, m[i].data + m[i].len - 17, 17);
        t->vin[17] = 0;
        t->long_ok = true;
        t->vin_ok = true;
        for (int k = 0; k < 17; k++)
            if (!isalnum((unsigned char)t->vin[k])) t->vin_ok = false;
        break;
    }
    free(m);
}

static bool good(const cn_dongle_test *t, const char *want) { return t->d.len > 0 && !cn_elm_error(t->d.buf) && (!want || strstr(t->d.buf, want)); }

bool cn_dongle_test_step(cn_dongle_test *t)
{
    cn_elm *d = &t->d;
    int rc = 0;
    char cmd[24];
    if (t->stopped || t->phase == T_DONE) return false;
    switch (t->phase) {
    case T_CONTACT:
        rc = cn_elm_cmd(d, t->i == 0 ? "ATZ" : "ATI", t->i == 0 ? 6000 : 3000);
        if (rc > 0 && (strstr(d->buf, "ELM") || strstr(d->buf, "OBD") || t->i)) {
            t->answers = true;
            t->elm = strstr(d->buf, "ELM") != NULL;
            next(t, T_ASK, "Asking what it is");
        } else if (++t->i > 2) {
            next(t, T_DONE, "It does not answer");
        }
        break;
    case T_ASK:
        rc = cn_elm_cmd(d, k_ask[t->i], 3000);
        if (t->i == 0 && rc > 0) {
            snprintf(d->id, sizeof(d->id), "%.39s", d->buf);
            t->elm |= strstr(d->buf, "ELM") != NULL;
        }
        if (t->i == 2 && rc > 0) t->volt = isdigit((unsigned char)d->buf[0]) && atof(d->buf) > 3;
        if (++t->i >= NASK) next(t, T_KNOWS, "Trying its settings");
        break;
    case T_KNOWS:
        rc = cn_elm_cmd(d, k_knows[t->i].cmd, 3000);
        if (rc > 0 && strstr(d->buf, "OK")) t->knows |= 1u << t->i;
        if (++t->i >= NKNOWS) next(t, T_PACE, "Measuring the connection");
        break;
    case T_PACE:
        rc = cn_elm_cmd(d, "ATI", 3000);
        if (rc > 0) add(&t->at, d->last_ms);
        if (++t->i >= 15) {
            if (t->car)
                next(t, T_CLEAN, "Looking for the car");
            else
                next(t, T_DONE, "Done");
        }
        break;
    case T_CLEAN: {
        static const char *const base[] = {"ATZ", "ATE0", "ATL0", "ATS0", "ATH1", "ATAT1", "ATSP0"};
        rc = cn_elm_cmd(d, base[t->i], 6000);
        if (++t->i >= (int)(sizeof(base) / sizeof(base[0]))) next(t, T_BUS, "Looking for the car's bus (up to 20 seconds)");
        break;
    }
    case T_BUS:
        if (t->i == 0) {
            rc = cn_elm_cmd(d, "0100", 25000);
            t->search_ms = d->last_ms;
            t->bus = good(t, "41");
            t->i = 1;
            if (!t->bus) next(t, T_DONE, "Done, without a car: nobody answered");
        } else {
            rc = cn_elm_cmd(d, "ATDPN", 3000);
            const char *p = d->buf;
            if (*p == 'A') p++;
            t->proto = isxdigit((unsigned char)*p) ? (int)strtol(p, NULL, 16) : 0;
            if (t->proto < 1 || t->proto > CN_ELM_CAN29_250) t->proto = CN_ELM_CAN11_500;
            next(t, T_CAR, "Reading what the car says");
        }
        break;
    case T_CAR:
        rc = cn_elm_cmd(d, k_car[t->i], 9000);
        if (!strcmp(k_car[t->i], "0902") && rc > 0) read_vin(t);
        if (++t->i >= NCAR) next(t, T_CARPACE, "Measuring how quickly it reads");
        break;
    case T_CARPACE: /* the same reading, once waiting for more replies and once told there is one */
        rc = cn_elm_cmd(d, t->i % 2 ? "010C1" : "010C", 5000);
        if (good(t, "410C")) {
            add(t->i % 2 ? &t->counted : &t->one, d->last_ms);
            if (t->i % 2) t->count_ok = true;
        }
        if (++t->i >= 24) {
            if (cn_elm_is_can(t->proto))
                next(t, T_BATCH, "Trying several readings in one request");
            else
                next(t, T_DONE, "Done");
        }
        break;
    case T_BATCH: {
        const bool ext = cn_elm_is_29bit(t->proto);
        switch (t->i++) {
        case 0: rc = cn_elm_cmd(d, "010C0D", 5000); t->multi2 = good(t, "410C"); break;
        case 1: rc = cn_elm_cmd(d, "01040C0D05110F", 5000); t->multi6 = good(t, NULL) && strchr(d->buf, '\n'); break;
        case 2: rc = cn_elm_cmd(d, ext ? "ATSHDA10F1" : "ATSH7E0", 3000); break;
        case 3: rc = cn_elm_cmd(d, "010C", 5000); t->own_addr = good(t, "410C"); break;
        case 4: rc = cn_elm_cmd(d, "22F190", 5000); t->uds = d->len > 0 && (strstr(d->buf, "62F190") || strstr(d->buf, "7F22")); break;
        case 5: rc = cn_elm_cmd(d, "22F187", 5000); break;
        default: next(t, T_UNITS, "Trying other control units"); break;
        }
        break;
    }
    case T_UNITS: {
        /* one Volkswagen, one BMW and one plain address, to see whether the dongle can reach past the engine */
        static const char *const steps[] = {"ATCF600", "ATCM600", "ATFCSH714", "ATFCSD300000", "ATFCSM1", "ATSH714", "22F190", "ATSH760", "22F190",
                                            "ATSH720", "22F190", "ATSH726", "22F190", "ATSH6F1", "ATCEA60", "ATFCSH6F1", "ATFCSD60300000", "ATCRA660", "22D10D", "ATCEA", "ATZ"};
        if (cn_elm_is_29bit(t->proto)) {
            next(t, T_DONE, "Done");
            break;
        }
        cn_strlcpy(cmd, steps[t->i], sizeof(cmd));
        rc = cn_elm_cmd(d, cmd, 5000);
        if (cmd[0] == '2' && d->len > 0 && !cn_elm_error(d->buf)) {
            t->units++;
            t->any_filter = true;
            if (!strcmp(cmd, "22D10D")) t->ea_ok = true;
        }
        if (++t->i >= (int)(sizeof(steps) / sizeof(steps[0]))) next(t, T_DONE, "Done");
        break;
    }
    default:
        break;
    }
    if (rc == CN_ERR_BUS) {
        t->gone = true;
        next(t, T_DONE, "The connection was lost");
    }
    return t->phase != T_DONE;
}

void cn_dongle_test_status(const cn_dongle_test *t, char *doing, size_t n, int *percent)
{
    static const int start[] = {0, 3, 14, 34, 46, 52, 60, 72, 86, 91, 100}, len[] = {3, NASK, NKNOWS, 15, 7, 2, NCAR, 24, 7, 21, 1};
    cn_strlcpy(doing, t->doing, n);
    int p = t->phase, a = start[p], b = p < T_DONE ? start[p + 1] : 100;
    int at = p == T_DONE ? 100 : a + (b - a) * (t->i < len[p] ? t->i : len[p]) / len[p];
    if (!t->car && p < T_DONE) at = at * 100 / 46;
    *percent = at > 100 ? 100 : at;
}

/* The VIN's last six characters, as text and as the hexadecimal they arrive in, across frames. */
static void mask(const cn_dongle_test *t, const line_t *l, char *s)
{
    if (t->vin[0]) cn_redact_vin(s, strlen(s), t->vin);
    if (strncmp(l->cmd, "0902", 4) && strncmp(l->cmd, "22F1", 4)) return;
    /* frame by frame: the first two hold the make, model and year, the ones after them who it is */
    for (char *line = s; *line;) {
        char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        char *at[96];
        int n = 0;
        for (size_t i = 0; i < len && n < 96; i++)
            if (isxdigit((unsigned char)line[i])) at[n++] = &line[i];
        int from = 12; /* a line that fits nothing known: only its beginning stays */
        if (cn_elm_is_can(t->proto)) {
            int p = cn_elm_is_29bit(t->proto) ? 8 : 3;
            if (n > p + 3 && toupper((unsigned char)*at[p]) == 'F') p += 2; /* BMW's extra address byte */
            if (n > p + 1 && *at[p] == '1') from = n;
            if (n > p + 1 && *at[p] == '2') from = *at[p + 1] == '1' ? n : p + 2;
            if (n > p + 1 && *at[p] == '0') from = n < p + 12 ? n : p + 12; /* a short answer: a refusal, or a part number */
        } else if (n > 12) {
            from = *at[11] <= '3' ? n : 12;
        }
        for (int i = from; i < n; i++) *at[i] = '*';
        if (!end) break;
        line = end + 1;
    }
}

char *cn_dongle_test_report(cn_dongle_test *t)
{
    cn_buf b, say;
    cn_jw w;
    cn_buf_init(&b);
    cn_buf_init(&say);
    const float link = median(&t->at), one = median(&t->one), counted = median(&t->counted);
    const float best = !isnan(counted) ? counted : one;
    bool head = false, filt = false, ea = false, flow = false, prio = false;
    for (int i = 0; i < NKNOWS; i++) {
        bool y = t->knows >> i & 1;
        if (!strcmp(k_knows[i].name, "header")) head = y;
        if (!strcmp(k_knows[i].name, "reply_filter")) filt = y;
        if (!strcmp(k_knows[i].name, "extended_address")) ea = y;
        if (!strcmp(k_knows[i].name, "flow_own")) flow = y;
        if (!strcmp(k_knows[i].name, "priority")) prio = y;
    }
    const char *verdict = !t->answers ? "no_answer" : !t->elm && !head ? "not_elm" : t->gone ? "lost" : head && filt && flow && ea ? "full" : head && filt ? "good" : "basic";
    if (!t->answers)
        cn_buf_puts(&say, "It connects but does not answer ELM327 commands. It may need its maker's own app.");
    else if (!strcmp(verdict, "not_elm"))
        cn_buf_puts(&say, "It answers, but not like an ELM327.");
    else {
        cn_buf_printf(&say, "It answers as %s.", t->d.id[0] ? t->d.id : "an ELM327");
        cn_buf_puts(&say, !strcmp(verdict, "full") ? " It knows every command CANary uses, BMW's addressing included." :
                    !strcmp(verdict, "good") ? (ea ? " It knows what most cars need." : " It knows what most cars need, but not BMW's addressing.") :
                                               " It knows only the basics: standard readings work, a manufacturer's own do not.");
        if (!isnan(link)) cn_buf_printf(&say, " The connection takes %.0f ms for one command.", link);
        if (t->gone) cn_buf_puts(&say, " The connection was lost during the test.");
    }
    if (t->car && t->answers) {
        if (t->bus) {
            cn_buf_printf(&say, " The car is on %s.", cn_elm_proto_name(t->proto));
            if (!isnan(best)) cn_buf_printf(&say, " One reading takes %.0f ms%s%s.", best, t->count_ok ? "" : " (it cannot be told how many replies to wait for)", t->multi6 ? ", and six fit into one request" : "");
        } else if (!t->gone) {
            cn_buf_puts(&say, " No car answered: was the ignition on?");
        }
    }
    cn_jw_init(&w, &b);
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "format", "canary-dongle");
    cn_jw_kint(&w, "version", 1);
    cn_jw_kstr(&w, "summary", say.p ? say.p : "");
    cn_jw_kstr(&w, "verdict", verdict);
    cn_jw_kstr(&w, "app", t->app);
    cn_jw_kstr(&w, "engine", CN_FW_VERSION);
    cn_jw_key(&w, "connection");
    cn_jw_raw(&w, t->connection);
    cn_jw_key(&w, "dongle");
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "id", t->d.id);
    cn_jw_kbool(&w, "voltage", t->volt);
    cn_jw_key(&w, "knows");
    cn_jw_obj(&w);
    for (int i = 0; i < NKNOWS; i++) cn_jw_kbool(&w, k_knows[i].name, t->knows >> i & 1);
    cn_jw_end_obj(&w);
    cn_jw_knum(&w, "command_ms", link, 0);
    cn_jw_end_obj(&w);
    cn_jw_key(&w, "car");
    if (!t->car || !t->bus) {
        cn_jw_null(&w);
    } else {
        cn_jw_obj(&w);
        cn_jw_kint(&w, "protocol", t->proto);
        cn_jw_kstr(&w, "protocol_name", cn_elm_proto_name(t->proto));
        cn_jw_kint(&w, "search_ms", t->search_ms);
        char v[18];
        cn_strlcpy(v, t->vin_ok ? t->vin : "", sizeof(v));
        if (v[0]) memset(v + 11, '*', 6);
        cn_jw_kstr(&w, "vin", v);
        cn_jw_knum(&w, "reading_ms", one, 0);
        cn_jw_knum(&w, "reading_counted_ms", counted, 0);
        cn_jw_kbool(&w, "counts_replies", t->count_ok);
        cn_jw_kbool(&w, "long_answers", t->long_ok);
        cn_jw_kbool(&w, "two_in_one", t->multi2);
        cn_jw_kbool(&w, "six_in_one", t->multi6);
        cn_jw_kbool(&w, "engine_address", t->own_addr);
        cn_jw_kbool(&w, "manufacturer_requests", t->uds);
        cn_jw_kint(&w, "other_units", t->units);
        cn_jw_kbool(&w, "bmw_addressing", t->ea_ok);
        cn_jw_end_obj(&w);
    }
    /* what an entry in dongles/known.json would say */
    cn_jw_key(&w, "limits");
    cn_jw_arr(&w);
    if (t->answers) {
        if (!ea) cn_jw_str(&w, "no_extended_address");
        if (!flow) cn_jw_str(&w, "no_flow_control");
        if (!filt) cn_jw_str(&w, "no_reply_filter");
        if (!prio) cn_jw_str(&w, "no_priority");
        if (!t->volt) cn_jw_str(&w, "no_voltage");
        if (t->bus && !t->count_ok) cn_jw_str(&w, "no_reply_count");
    }
    cn_jw_end_arr(&w);
    cn_jw_key(&w, "talk");
    cn_jw_arr(&w);
    for (int i = 0; i < t->nlines; i++) {
        char *r = strdup(t->lines[i].reply ? t->lines[i].reply : "");
        if (!r) continue;
        mask(t, &t->lines[i], r);
        cn_utf8_clean(r);
        cn_jw_arr(&w);
        cn_jw_int(&w, t->lines[i].at);
        cn_jw_str(&w, t->lines[i].cmd);
        cn_jw_str(&w, r);
        cn_jw_int(&w, t->lines[i].ms);
        cn_jw_end_arr(&w);
        free(r);
    }
    cn_jw_end_arr(&w);
    cn_jw_end_obj(&w);
    cn_buf_free(&say);
    return cn_buf_take(&b);
}
