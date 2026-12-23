/* Unit and end-to-end tests for the CANary core, run on the host with a
 * modelled car and a fake Glovebox. SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"
#include "cJSON.h"
#include "host_platform.h"
#include "simcar.h"
#include "simelm.h"

#include <dirent.h>
#include <math.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks, g_fails;
static const char *g_test = "";

#define CHECK(cond)                                                                    \
    do {                                                                               \
        g_checks++;                                                                    \
        if (!(cond)) {                                                                 \
            g_fails++;                                                                 \
            fprintf(stdout, "  FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, g_test, #cond); \
        }                                                                              \
    } while (0)
#define CHECK_NEAR(a, b, tol)                                                                            \
    do {                                                                                                 \
        g_checks++;                                                                                      \
        double _a = (a), _b = (b);                                                                       \
        if (!(fabs(_a - _b) <= (tol))) {                                                                 \
            g_fails++;                                                                                   \
            fprintf(stdout, "  FAIL %s:%d [%s] %s = %g, expected %g\n", __FILE__, __LINE__, g_test, #a, _a, _b); \
        }                                                                                                \
    } while (0)

#define PROFILES REPO_ROOT "/profiles"

/* ───────────── small pieces ───────────── */

static void test_util(void)
{
    g_test = "util";
    CHECK(cn_crc32(0, "123456789", 9) == 0xCBF43926u);
    uint8_t b[8];
    CHECK(cn_parse_hex("22 F4 0c", b, 8) == 3 && b[0] == 0x22 && b[2] == 0x0C);
    CHECK(cn_parse_hex("2", b, 8) < 0);
    /* text the device sends is always valid UTF-8 */
    char small[8];
    cn_strlcpy(small, "Car \xF0\x9F\x9A\x97", sizeof(small)); /* "Car " + an emoji that does not fit */
    CHECK(!strcmp(small, "Car "));
    cn_strlcpy(small, "Caf\xC3\xA9!", sizeof(small));
    CHECK(!strcmp(small, "Caf\xC3\xA9!"));
    cn_buf jb;
    cn_buf_init(&jb);
    cn_jw jw;
    cn_jw_init(&jw, &jb);
    cn_jw_str(&jw, "WVG\xFF\x80" "AB\xC3\xA9\xED\xA0\x80\xF0\x9F\x9A\x97");
    CHECK(jb.p && !strcmp(jb.p, "\"WVG\xEF\xBF\xBD\xEF\xBF\xBD" "AB\xC3\xA9\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xF0\x9F\x9A\x97\""));
    cn_buf_free(&jb);
    {
        /* deeply nested JSON is refused, not parsed by recursion until the task's stack runs out */
        char deep[200];
        memset(deep, '[', 100);
        memset(deep + 100, ']', 99);
        deep[199] = 0;
        cJSON *j = cJSON_Parse(deep);
        CHECK(j == NULL);
        cJSON_Delete(j);
        cn_config c;
        cn_config_defaults(&c);
        CHECK(!cn_config_from_json(&c, deep));
    }
    CHECK(cn_clamp_int(1e300, 0, 10) == 10 && cn_clamp_int(-1e300, -5, 5) == -5 && cn_clamp_int(NAN, 3, 9) == 3 && cn_clamp_int(7.9, 0, 10) == 7);
    CHECK(cn_glob("3VV??7AX*", "3VV2B7AX5JM012345"));
    CHECK(!cn_glob("3VV??7AX*", "3VW2B7AX5JM012345"));
    CHECK(cn_glob("*", "") && cn_glob("WVG*", "WVGZZZ5NZJW000001"));
    char iso[24];
    cn_iso8601(1795478400, iso);
    CHECK(!strcmp(iso, "2026-11-24T00:00:00Z"));
    cn_iso8601(951782400, iso); /* leap day */
    CHECK(!strcmp(iso, "2000-02-29T00:00:00Z"));
    char v[32];
    CHECK(cn_query_get("a=1&sig=rpm%2Cboost&points=50", "sig", v, sizeof(v)) && !strcmp(v, "rpm,boost"));
    CHECK(!cn_query_get("a=1", "b", v, sizeof(v)));
    cn_buf buf;
    cn_buf_init(&buf);
    cn_jw w;
    cn_jw_init(&w, &buf);
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "a", "x\"y\n");
    cn_jw_key(&w, "list");
    cn_jw_arr(&w);
    cn_jw_int(&w, 1);
    cn_jw_num(&w, NAN, 2);
    cn_jw_obj(&w);
    cn_jw_kbool(&w, "t", true);
    cn_jw_end_obj(&w);
    cn_jw_end_arr(&w);
    cn_jw_knum(&w, "n", -0.004, 2);
    cn_jw_end_obj(&w);
    CHECK(!strcmp(buf.p, "{\"a\":\"x\\\"y\\n\",\"list\":[1,null,{\"t\":true}],\"n\":0.00}"));
    cJSON *parsed = cJSON_Parse(buf.p);
    CHECK(parsed != NULL);
    cJSON_Delete(parsed);
    cn_buf_free(&buf);
}

static void test_bits_and_dtcs(void)
{
    g_test = "bits";
    double v;
    /* real captures from a 2018 Tiguan (OBDb): instrument cluster odometer */
    uint8_t odo[] = {0x62, 0x22, 0x03, 0x02, 0x87, 0x86};
    CHECK(cn_extract_bits(odo + 3, 3, 0, 24, false, false, &v) && v == 165766);
    uint8_t odo_hr[] = {0x62, 0x22, 0xB8, 0x09, 0xE1, 0x70, 0x9E};
    CHECK(cn_extract_bits(odo_hr + 3, 4, 0, 32, false, false, &v));
    CHECK_NEAR(v / 1000.0, 165769.374, 0.0005);
    uint8_t odo_ecm[] = {0x62, 0x10, 0xE0, 0x00, 0x01, 0x58, 0x4D};
    CHECK(cn_extract_bits(odo_ecm + 3, 4, 0, 32, false, false, &v) && v == 88141);
    /* BMW cluster capture used by OdoSync: 0x00015294 km */
    uint8_t bmw[] = {0x00, 0x01, 0x52, 0x94, 0x00, 0x01, 0x52, 0x94};
    CHECK(cn_extract_bits(bmw, 8, 32, 32, false, false, &v) && v == 86676);
    uint8_t s[] = {0xFF, 0x38, 0x80};
    CHECK(cn_extract_bits(s, 3, 0, 16, true, false, &v) && v == -200);
    CHECK(cn_extract_bits(s, 3, 0, 16, false, true, &v) && v == 0x38FF);
    CHECK(cn_extract_bits(s, 3, 16, 1, false, false, &v) && v == 1);
    CHECK(cn_extract_bits(s, 3, 17, 7, false, false, &v) && v == 0);
    CHECK(!cn_extract_bits(s, 3, 20, 8, false, false, &v));

    g_test = "dtc";
    cn_dtc d[8];
    uint8_t m03[] = {0x43, 0x02, 0x02, 0x99, 0x01, 0x71};
    CHECK(cn_dtc_parse_obd(m03, sizeof(m03), CN_DTC_STORED, 0x7E8, d, 8) == 2);
    CHECK(!strcmp(d[0].code, "P0299") && !strcmp(d[1].code, "P0171") && d[0].kind == CN_DTC_STORED);
    uint8_t none[] = {0x43, 0x00};
    CHECK(cn_dtc_parse_obd(none, 2, CN_DTC_STORED, 0x7E8, d, 8) == 0);
    uint8_t u19[] = {0x59, 0x02, 0xFF, 0x02, 0x99, 0x00, 0x09, 0xC1, 0x23, 0x4A, 0x04, 0x42, 0x00, 0x11, 0x08};
    CHECK(cn_dtc_parse_uds(u19, sizeof(u19), 0x77D, 3, d, 8) == 3);
    CHECK(!strcmp(d[0].code, "P0299") && d[0].kind == CN_DTC_STORED);
    CHECK(!strcmp(d[1].code, "U0123") && d[1].ftb == 0x4A && d[1].kind == CN_DTC_PENDING);
    CHECK(!strcmp(d[2].code, "C0200") && d[2].ftb == 0x11);
    char code[8];
    cn_dtc_format(0x80 | 0x16, 0x34, code);
    CHECK(!strcmp(code, "B1634"));

    g_test = "read-only";
    CHECK(cn_diag_sid_allowed(0x01) && cn_diag_sid_allowed(0x22) && cn_diag_sid_allowed(0x19) && cn_diag_sid_allowed(0x09));
    static const uint8_t writes[] = {0x04, 0x08, 0x10, 0x11, 0x14, 0x27, 0x28, 0x2C, 0x2E, 0x2F, 0x31, 0x34, 0x36, 0x3D, 0x3E, 0x85};
    for (size_t i = 0; i < sizeof(writes); i++) CHECK(!cn_diag_sid_allowed(writes[i]));
}

static const char *const k_vars[] = {"a", "b", "c", "rpm", "boost_target", "boost_actual"};
static int resolve_var(void *ctx, const char *name)
{
    (void)ctx;
    for (int i = 0; i < 6; i++)
        if (!strcmp(k_vars[i], name)) return i;
    return -1;
}

static void test_expr(void)
{
    g_test = "expr";
    char *text = cn_read_file(PROFILES "/tests/expr_vectors.json", NULL);
    CHECK(text != NULL);
    cJSON *doc = cJSON_Parse(text ? text : "{}");
    free(text);
    const cJSON *c;
    int n = 0;
    cJSON_ArrayForEach(c, cJSON_GetObjectItem(doc, "cases"))
    {
        const char *src = cJSON_GetObjectItem(c, "expr")->valuestring;
        char err[96];
        cn_expr *e = cn_expr_compile(src, resolve_var, NULL, err, sizeof(err));
        n++;
        if (cJSON_IsTrue(cJSON_GetObjectItem(c, "error"))) {
            if (e) printf("  expected a compile error: %s\n", src);
            CHECK(e == NULL);
            cn_expr_free(e);
            continue;
        }
        if (!e) printf("  compile failed: %s (%s)\n", src, err);
        CHECK(e != NULL);
        if (!e) continue;
        double vars[6];
        for (int i = 0; i < 6; i++) {
            const cJSON *v = cJSON_GetObjectItem(cJSON_GetObjectItem(c, "vars"), k_vars[i]);
            vars[i] = cJSON_IsNumber(v) ? v->valuedouble : NAN;
        }
        double got = cn_expr_eval(e, vars);
        const cJSON *want = cJSON_GetObjectItem(c, "expect");
        if (cJSON_IsNull(want)) {
            if (!isnan(got)) printf("  %s = %g, expected not-available\n", src, got);
            CHECK(isnan(got));
        } else {
            if (fabs(got - want->valuedouble) > 1e-9) printf("  %s = %g, expected %g\n", src, got, want->valuedouble);
            CHECK(fabs(got - want->valuedouble) <= 1e-9);
        }
        cn_expr_free(e);
    }
    CHECK(n > 30);
    cJSON_Delete(doc);
}

static void test_profiles(void)
{
    g_test = "profiles";
    char err[160] = "";
    cn_profile *g = cn_profile_load("generic-obd2", host_profile_loader, PROFILES, err, sizeof(err));
    if (!g) printf("  %s\n", err);
    CHECK(g != NULL);
    cn_profile *t = cn_profile_load("vw-tiguan-mk2", host_profile_loader, PROFILES, err, sizeof(err));
    if (!t) printf("  %s\n", err);
    CHECK(t != NULL);
    if (!g || !t) return;
    CHECK(g->nsignals >= 35 && g->nmonitors >= 12);
    CHECK(t->nsignals > g->nsignals && t->nmonitors > g->nmonitors);
    CHECK(t->can_bitrate == 500000 && t->can_id_bits == 11 && g->can_bitrate == 0);
    CHECK(t->ecus[0].rx == 0x7E8 && g->ecus[0].rx == 0);
    int odo = cn_profile_signal_index(t, "odometer");
    CHECK(odo >= 0);
    cn_signal *s = &t->signals[odo];
    /* cluster first, engine fallbacks, then the generic PID */
    CHECK(s->nsrc == 5 && s->src[0].kind == CN_SRC_UDS && s->src[0].code == 0x22B8 && s->src[1].code == 0x2203 && s->src[4].kind == CN_SRC_OBD && s->src[4].code == 0xA6);
    CHECK(!strcmp(t->ecus[s->src[0].ecu].id, "cluster") && t->ecus[s->src[0].ecu].tx == 0x714 && t->ecus[s->src[0].ecu].rx == 0x77E);
    int ba = cn_profile_signal_index(t, "boost_actual");
    /* manifold pressure first (what a Gen 3B answers), then the Gen 3 identifiers */
    CHECK(ba >= 0 && t->signals[ba].src[0].code == 0x11DA && t->signals[ba].src[1].code == 0x202A &&
          !strcmp(t->signals[ba].name, "Boost pressure (actual, absolute)"));
    CHECK(t->signals[ba].moves && !t->signals[cn_profile_signal_index(t, "coolant_temp")].moves);
    /* a check measuring moving readings knows which ones */
    for (int i = 0; i < t->nmonitors; i++) {
        cn_monitor *m = &t->monitors[i];
        if (!strcmp(m->id, "lp_fuel_low")) CHECK(m->nmv == 1 && !strcmp(t->signals[m->mv[0]].id, "lp_fuel_pressure"));
        if (!strcmp(m->id, "boost_under_target")) CHECK(m->nmv == 1 && !strcmp(t->signals[m->mv[0]].id, "boost_actual"));
        if (!strcmp(m->id, "coolant_overheat")) CHECK(m->nmv == 0);
        if (!strcmp(m->id, "trans_temp_high")) CHECK(m->nmv == 1);
    }
    int tt = cn_profile_signal_index(t, "trans_temp");
    CHECK(tt >= 0 && t->signals[tt].nsrc == 2 && t->signals[tt].src[0].code == 0x704E); /* 704F is a stored maximum */
    for (int i = 0; i < t->nmonitors; i++) {
        if (!t->monitors[i].enabled) printf("  monitor %s disabled: %s\n", t->monitors[i].id, t->monitors[i].why_disabled);
        CHECK(t->monitors[i].enabled);
        CHECK(t->monitors[i].watch ? t->monitors[i].nlevels == 0 : t->monitors[i].nlevels > 0); /* a watched figure is never judged */
    }
    for (int i = 0; i < g->nmonitors; i++) CHECK(g->monitors[i].enabled);
    CHECK(strlen(t->hash) == 8 && strcmp(t->hash, g->hash) != 0);
    cn_profile *t2 = cn_profile_load("vw-tiguan-mk2", host_profile_loader, PROFILES, err, sizeof(err));
    CHECK(t2 && !strcmp(t2->hash, t->hash));
    cn_profile_free(t2);
    CHECK(cn_profile_load("does-not-exist", host_profile_loader, PROFILES, err, sizeof(err)) == NULL);

    char *doc = host_profile_loader(PROFILES, "vw-tiguan-mk2"), *mqb = host_profile_loader(PROFILES, "vw-mqb");
    CHECK(cn_profile_match_vin(doc, "3VV2B7AX5JM012345") == 20);
    CHECK(cn_profile_match_vin(doc, "1HGCM82633A004352") == 0);
    CHECK(cn_profile_match_vin(mqb, "3VV2B7AX5JM012345") == 5);
    CHECK(cn_profile_match_vin(mqb, "WVWZZZAUZJW000001") == 5);
    free(doc);
    free(mqb);
    char *index = host_profile_loader(PROFILES, CN_PROFILE_INDEX);
    CHECK(index && strstr(index, "\"vw-tiguan-mk2\"") && strstr(index, "Generic OBD-II"));
    free(index);
    index = host_profile_loader(PROFILES, CN_PROFILE_MATCHES);
    CHECK(index && strstr(index, "\"vw-tiguan-mk2\"") && strstr(index, "\"vin\"") && strlen(index) < 4096);
    free(index);

    /* every profile that ships must load on its own, with every check it defines able to run */
    DIR *dir = opendir(PROFILES);
    struct dirent *de;
    int shipped = 0;
    while (dir && (de = readdir(dir))) {
        size_t n = strlen(de->d_name);
        if (n < 6 || strcmp(de->d_name + n - 5, ".json") != 0) continue;
        char id[64];
        snprintf(id, sizeof(id), "%.*s", (int)(n - 5), de->d_name);
        cn_profile *q = cn_profile_load(id, host_profile_loader, PROFILES, err, sizeof(err));
        if (!q) printf("  profile %s: %s\n", id, err);
        CHECK(q != NULL);
        for (int i = 0; q && i < q->nmonitors; i++) {
            if (!q->monitors[i].enabled) printf("  profile %s, check %s: %s\n", id, q->monitors[i].id, q->monitors[i].why_disabled);
            CHECK(q->monitors[i].enabled && (q->monitors[i].watch || q->monitors[i].nlevels > 0) && q->monitors[i].title[0]);
        }
        cn_profile_free(q);
        shipped++;
    }
    if (dir) closedir(dir);
    CHECK(shipped >= 4);
    cn_profile_free(g);
    cn_profile_free(t);
}

static void test_monitor_math(void)
{
    g_test = "monitors";
    cn_profile *p = cn_profile_load("generic-obd2", host_profile_loader, PROFILES, NULL, 0);
    CHECK(p != NULL);
    if (!p) return;
    double *v = calloc((size_t)p->nsignals, sizeof(double));
    for (int i = 0; i < p->nsignals; i++) v[i] = NAN;
#define SET(id, val) v[cn_profile_signal_index(p, id)] = (val)
    cn_monitors_reset(p);
    SET("rpm", 3000);
    SET("accel_pedal", 90);
    SET("baro", 98);
    SET("coolant_temp", 60);
    SET("speed", 80);
    SET("vbat", 14.2);
    /* 20 s of full throttle with boost 25 kPa short, then 20 s on target (the first 2 s settle) */
    for (int i = 0; i < 84; i++) {
        SET("boost_target", 220);
        SET("boost_actual", i < 4 ? 150 : i < 44 ? 195 : 219);
        if (i == 60) SET("coolant_temp", 80);
        cn_monitors_tick(p, v, i * 0.5, 0.5);
    }
    cn_monitors_evaluate(p, 42);
    cn_monitor *under = NULL, *warm = NULL, *lean = NULL, *chg = NULL;
    for (int i = 0; i < p->nmonitors; i++) {
        cn_monitor *m = &p->monitors[i];
        if (!strcmp(m->id, "boost_under_target")) under = m;
        if (!strcmp(m->id, "warmup_slow")) warm = m;
        if (!strcmp(m->id, "fuel_trim_idle")) lean = m;
        if (!strcmp(m->id, "charging_low")) chg = m;
    }
    CHECK(under && warm && lean && chg);
    /* boost_actual "moves": nothing counts until it first changes (tick 4); then the 2 s settle runs (ticks 4-7) */
    CHECK(under->n == 76 && under->has_result);
    CHECK_NEAR(under->result, 25, 0.01); /* p90 of thirty-six 25s and forty 1s */
    CHECK(under->status == CN_SEV_WARNING);
    char text[200];
    cn_monitor_text(under, text, sizeof(text));
    CHECK(strstr(text, "25.0 kPa short") != NULL);
    /* time_to: reached at t=30 s, but not enough gated time for a verdict yet */
    CHECK(warm->reached && fabs(warm->time_to_s - 30) < 0.01 && warm->status == CN_SEV_NODATA);
    /* signals never seen: no verdict, not a false alarm */
    CHECK(lean->status == CN_SEV_NODATA && lean->n == 0);
    CHECK(chg->status == CN_SEV_NODATA); /* needs 120 s */
    for (int i = 0; i < 300; i++) cn_monitors_tick(p, v, 42 + i * 0.5, 0.5);
    cn_monitors_evaluate(p, 190);
    CHECK(chg->status == CN_SEV_OK);
    CHECK_NEAR(chg->result, 14.2, 1e-6);
    SET("vbat", 12.9);
    cn_monitors_reset(p);
    for (int i = 0; i < 300; i++) cn_monitors_tick(p, v, i * 0.5, 0.5);
    cn_monitors_evaluate(p, 150);
    CHECK(chg->status == CN_SEV_WARNING);
    CHECK(!strcmp(cn_monitor_headline(chg), "Charging voltage low") && !strcmp(chg->title, "Charging voltage"));

    /* a two-sided check: one definition, a different story for each direction */
    cn_monitors_reset(p);
    SET("rpm", 800);
    SET("speed", 0);
    SET("coolant_temp", 90);
    SET("fuel_trim_b1", 12);
    for (int i = 0; i < 120; i++) cn_monitors_tick(p, v, i * 0.5, 0.5);
    cn_monitors_evaluate(p, 60);
    char *const *causes;
    CHECK(lean->two_sided && lean->status == CN_SEV_ADVISORY && lean->side == 0);
    CHECK(!strcmp(cn_monitor_headline(lean), "Running lean at idle"));
    CHECK(cn_monitor_causes(lean, &causes) == 4 && strstr(causes[0], "Vacuum") != NULL);
    cn_monitors_reset(p);
    SET("fuel_trim_b1", -17);
    for (int i = 0; i < 120; i++) cn_monitors_tick(p, v, i * 0.5, 0.5);
    cn_monitors_evaluate(p, 60);
    CHECK(lean->status == CN_SEV_WARNING && lean->side == 1);
    CHECK(!strcmp(cn_monitor_headline(lean), "Running rich at idle"));
    cn_monitor_text(lean, text, sizeof(text));
    CHECK(strstr(text, "-17.0%") != NULL && strstr(text, "taking fuel out") != NULL);
    CHECK(cn_monitor_causes(lean, &causes) == 4 && strstr(causes[0], "injector") != NULL);
    cn_monitors_reset(p);
    SET("fuel_trim_b1", 2);
    for (int i = 0; i < 120; i++) cn_monitors_tick(p, v, i * 0.5, 0.5);
    cn_monitors_evaluate(p, 60);
    CHECK(lean->status == CN_SEV_OK && !strcmp(cn_monitor_headline(lean), "Fuel mixture at idle"));
    /* an engine that is already warm when the trip begins says nothing about warm-up time */
    CHECK(warm->skip && warm->n == 0 && warm->status == CN_SEV_NODATA);
#undef SET
    free(v);
    cn_profile_free(p);
}

/* ───────────── fake Glovebox ───────────── */

typedef struct {
    bool canary_api, reject_key;
    bool login_redirect; /* answer a bad key the way Glovebox does: with a redirect to its login page */
    const char *redirect_to;
    double latest_mi;
    int odo_posts, checkins, profile_puts, chunk_posts;
    double last_checkin_km;
    bool have_profile;
    char trip_id[40];
    cn_buf trip_data;
    int fail_chunk_at; /* drop the connection on this chunk (1-based), once */
    bool crc_ok;
    int64_t server_time;
    int requests;
    bool packs;       /* says it takes packed drives */
    bool got_packed;  /* a chunk came with enc=cnz */
    int profile_fails; /* 1: the profile is turned down, 2: whoever carries it throws it away and says nothing */
    long raw_size;    /* from the packed upload's query */
    char last_chunk_url[500];
    int vehicle_id;   /* the check-in's answer names this car; 0 = says nothing, like a server from before 0.14 */
    bool by_vin;      /* says it goes by the VIN (Glovebox 0.14) */
    char away_id[40]; /* this drive is turned away: someone else is sending it, or it is of someone else's car */
    int away_status, away_from; /* 409 or 403; from this many bytes on */
    int away_asked;
} fake_gb;

static void reply(cn_http_resp *r, int status, const char *body)
{
    r->status = status;
    r->body = strdup(body);
    r->body_len = strlen(body);
}

static int fake_http(void *ctx, const cn_http_req *req, cn_http_resp *r)
{
    fake_gb *g = ctx;
    memset(r, 0, sizeof(*r));
    g->requests++;
    const char *path = strstr(req->url, "/api/");
    if (!path) return -1;
    r->server_time = g->server_time;
    if (g->reject_key || !req->api_key || strcmp(req->api_key, "secret") != 0) {
        if (g->login_redirect) {
            reply(r, 302, "");
            cn_strlcpy(r->location, g->redirect_to ? g->redirect_to : "/Login/Index", sizeof(r->location));
        } else
            reply(r, 401, "{\"success\":false}");
        return 0;
    }
    char q[64];
    const char *query = strchr(path, '?');
    if (!strncmp(path, "/api/canary/", 12) && !g->canary_api) {
        reply(r, 404, "<html>not found</html>");
    } else if (!strncmp(path, "/api/canary/hello", 17)) {
        reply(r, 200, g->by_vin ? "{\"server\":\"glovebox\",\"canary_api\":1,\"routes_by_vin\":1}" : "{\"server\":\"glovebox\",\"canary_api\":1}");
    } else if (!strncmp(path, "/api/canary/checkin", 19)) {
        g->checkins++;
        cJSON *d = cJSON_Parse(req->body);
        g->last_checkin_km = cJSON_GetObjectItem(d, "odometer_km")->valuedouble;
        cJSON_Delete(d);
        double mi = round(g->last_checkin_km / 1.609344);
        bool rec = mi > g->latest_mi;
        if (rec) g->latest_mi = mi;
        char body[260], car[60] = "";
        if (g->vehicle_id) snprintf(car, sizeof(car), ",\"vehicle_id\":%d,\"vehicle\":\"2016 BMW 435i\"", g->vehicle_id);
        snprintf(body, sizeof(body), "{\"ok\":true,\"have_profile\":%s,\"odometer\":{\"recorded\":%s,\"value\":%.0f,\"unit\":\"mi\"}%s%s}",
                 g->have_profile ? "true" : "false", rec ? "true" : "false", mi, g->packs ? ",\"packed_uploads\":1" : "", car);
        reply(r, 200, body);
    } else if (!strncmp(path, "/api/canary/profile", 19)) {
        g->profile_puts++;
        if (g->profile_fails == 2) return -1;
        if (g->profile_fails) {
            reply(r, 500, "{\"ok\":false}");
            return 0;
        }
        g->have_profile = strstr(req->body, "\"monitors\"") != NULL;
        reply(r, 200, "{\"ok\":true}");
    } else if (!strncmp(path, "/api/canary/trips/", 18)) {
        const char *id = path + 18, *slash = strchr(id, '/');
        char tid[40];
        snprintf(tid, sizeof(tid), "%.*s", (int)(slash - id), id);
        if (strcmp(tid, g->trip_id) != 0) {
            cn_strlcpy(g->trip_id, tid, sizeof(g->trip_id));
            g->trip_data.len = 0;
        }
        char body[160];
        bool status_only = !strncmp(slash, "/status", 7);
        if (g->away_status && !strcmp(tid, g->away_id) && (long)g->trip_data.len >= g->away_from && (g->away_from == 0 || !status_only)) {
            g->away_asked++;
            if (g->away_status == 409)
                snprintf(body, sizeof(body), "{\"ok\":false,\"code\":\"busy\",\"by\":\"Pixel 1a2b\",\"retry_s\":70,\"received\":%zu}", g->trip_data.len);
            else
                snprintf(body, sizeof(body), "{\"ok\":false,\"code\":\"not_yours\",\"error\":\"That car is someone else's.\"}");
            reply(r, g->away_status, body);
        } else if (status_only) {
            snprintf(body, sizeof(body), "{\"received\":%zu,\"complete\":false}", g->trip_data.len);
            reply(r, 200, body);
        } else {
            g->chunk_posts++;
            cn_strlcpy(g->last_chunk_url, req->url, sizeof(g->last_chunk_url));
            if (g->fail_chunk_at && g->chunk_posts == g->fail_chunk_at) {
                g->fail_chunk_at = 0;
                return -1;
            }
            if (cn_query_get(query + 1, "enc", q, sizeof(q)) && !strcmp(q, "cnz")) {
                g->got_packed = true;
                g->raw_size = cn_query_get(query + 1, "rawsize", q, sizeof(q)) ? atol(q) : -1;
            }
            long offset = cn_query_get(query + 1, "offset", q, sizeof(q)) ? atol(q) : -1;
            long total = cn_query_get(query + 1, "total", q, sizeof(q)) ? atol(q) : -1;
            cn_query_get(query + 1, "crc", q, sizeof(q));
            if (strtoul(q, NULL, 16) != cn_crc32(0, req->body, req->body_len)) g->crc_ok = false;
            if (offset == (long)g->trip_data.len) cn_buf_put(&g->trip_data, req->body, req->body_len);
            snprintf(body, sizeof(body), "{\"ok\":true,\"received\":%zu,\"complete\":%s}", g->trip_data.len,
                     (long)g->trip_data.len >= total ? "true" : "false");
            reply(r, 200, body);
        }
    } else if (!strncmp(path, "/api/vehicle/odometerrecords/latest", 35)) {
        char body[32];
        snprintf(body, sizeof(body), "%.0f", g->latest_mi);
        reply(r, 200, body);
    } else if (!strncmp(path, "/api/vehicle/odometerrecords/add", 32)) {
        g->odo_posts++;
        cJSON *d = cJSON_Parse(req->body);
        g->latest_mi = atof(cJSON_GetObjectItem(d, "odometer")->valuestring);
        CHECK(strlen(cJSON_GetObjectItem(d, "date")->valuestring) == 10);
        cJSON_Delete(d);
        reply(r, 200, "{\"success\":true,\"message\":\"Odometer Record Added\"}");
    } else {
        reply(r, 404, "{}");
    }
    return 0;
}

/* ───────────── end-to-end drives ───────────── */

static bool logged(cn_engine *e, const char *text);

typedef struct {
    simcar *car;
    host_platform *h;
    cn_engine *e;
    fake_gb gb;
    char dir[128];
} rig;

static void rig_start(rig *r, const char *name, const simcar_cfg *cfg, int minutes, bool configure_gb)
{
    memset(r, 0, sizeof(*r));
    snprintf(r->dir, sizeof(r->dir), "/tmp/canary-test-%d-%s", (int)getpid(), name);
    char cmd[200];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", r->dir);
    if (system(cmd) != 0) abort();
    cn_mkdirs(r->dir);
    r->car = simcar_create(cfg);
    simcar_script_commute(r->car, minutes, false);
    r->h = host_platform_create(r->car, r->dir, true);
    r->gb.canary_api = true;
    r->gb.crc_ok = true;
    r->gb.latest_mi = 102990;
    r->h->http_hook = fake_http;
    r->h->http_ctx = &r->gb;
    if (configure_gb) {
        const char *cfgjson = "{\"glovebox\":{\"url\":\"http://gb.test\",\"api_key\":\"secret\",\"vehicle_id\":1,\"odometer_unit\":\"mi\"},"
                              "\"tz_offset_min\":-300}";
        r->h->pf.kv_save(r->h, "config", cfgjson);
    }
    r->e = cn_engine_create(&r->h->pf, host_profile_loader, PROFILES, "canary-test01", "sim");
    if (r->e) r->h->engine = r->e;
}

/* Run the engine until virtual time `until_s`; Wi-Fi is "home": up only while the car is parked. */
static void rig_run(rig *r, double until_s, bool wifi)
{
    int64_t last_sync = -10000;
    while (r->h->vt_ms < (int64_t)(until_s * 1000)) {
        cn_vehicle_step(r->e);
        if (r->h->vt_ms - last_sync >= 1000) {
            last_sync = r->h->vt_ms;
            r->gb.server_time = r->h->wall_base ? r->h->wall_base + r->h->vt_ms / 1000 : 1795478400 + r->h->vt_ms / 1000;
            cn_net_status st = {0};
            st.connected = wifi && !simcar_ignition(r->car);
            cn_strlcpy(st.ssid, "home", sizeof(st.ssid));
            cn_strlcpy(st.ip, "10.0.10.50", sizeof(st.ip));
            cn_net_update(r->e, &st);
            cn_sync_step(r->e);
        }
    }
}

static void rig_stop(rig *r)
{
    cn_engine_destroy(r->e);
    host_platform_free(r->h);
    simcar_free(r->car);
    cn_buf_free(&r->gb.trip_data);
    char cmd[200];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", r->dir);
    if (system(cmd) != 0) abort();
}

static cn_monitor *mon(cn_engine *e, const char *id)
{
    for (int i = 0; i < e->profile->nmonitors; i++)
        if (!strcmp(e->profile->monitors[i].id, id)) return &e->profile->monitors[i];
    return NULL;
}

static cn_signal *sig(cn_engine *e, const char *id)
{
    int i = cn_profile_signal_index(e->profile, id);
    return i < 0 ? NULL : &e->profile->signals[i];
}

static const char *kind_internal(void *ctx)
{
    (void)ctx;
    return "internal";
}

static void test_healthy_drive(void)
{
    g_test = "healthy drive";
    rig r;
    rig_start(&r, "healthy", NULL, 12, true);
    CHECK(r.e != NULL);
    if (!r.e) return;
    double odo0 = simcar_odometer(r.car);
    r.e->fuel_last = 20; /* the last drive ended with 20 % in the tank; this one starts with 63 %: a fill-up */

    /* parked for the first 15 s: one probe, then silence */
    rig_run(&r, 12, true);
    CHECK(r.e->vs == CN_VS_OFF);
    unsigned probes = simcar_frames_seen(r.car);
    CHECK(probes >= 1 && probes <= 2);

    /* drive: engine starts at t=19 s */
    rig_run(&r, 120, true);
    CHECK(r.e->vs == CN_VS_RUN && r.e->trip.active);
    CHECK(!strcmp(r.e->vin, "3VV2B7AX5JM012345"));
    CHECK(!strcmp(r.e->profile->id, "vw-tiguan-mk2"));
    CHECK(r.e->can_bitrate == 500000 && !r.e->can_ext);
    char why[48];
    CHECK(!cn_power_can_sleep(r.e, why, sizeof(why)));

    /* "mark this moment", with a note */
    cn_api_req mark = {.method = "POST", .path = "/api/mark", .body = "{\"note\":\"rattle over bumps\"}", .body_len = 28};
    cn_api_resp mresp;
    memset(&mresp, 0, sizeof mresp);
    CHECK(cn_api_handle(r.e, &mark, &mresp) && mresp.status == 200 && mresp.body.p && strstr(mresp.body.p, "\"at_s\""));
    cn_buf_free(&mresp.body);

    rig_run(&r, 12 * 60 - 425, true); /* just before the engine is switched off */
    CHECK(r.e->probe_pending == 0);
    cn_signal *ba = sig(r.e, "boost_actual"), *odo = sig(r.e, "odometer"), *oil = sig(r.e, "oil_temp"), *kn = sig(r.e, "knock_retard_worst");
    CHECK(ba && ba->active == 0 && ba->valid);                       /* Volkswagen DID 202A answered */
    CHECK(odo && odo->active == 0 && odo->valid);                    /* instrument cluster */
    CHECK_NEAR(odo->value, simcar_odometer(r.car), 1.5);
    CHECK(oil && oil->active == 0 && oil->valid && oil->value > 20);
    CHECK(kn && kn->valid);
    cn_signal *bt = sig(r.e, "boost_target");
    CHECK(bt && bt->valid && bt->n > 100);
    CHECK(sig(r.e, "cat_temp")->active < 0);                         /* PID 3C: this car does not have it */
    CHECK(sig(r.e, "maf")->active < 0);
    CHECK(sig(r.e, "vbat")->valid && sig(r.e, "vbat")->value > 13.8);

    /* engine off, then parked with Wi-Fi in range */
    rig_run(&r, 12 * 60 + 240, true);
    CHECK(r.e->vs == CN_VS_OFF && !r.e->trip.active);
    CHECK(r.e->ntrips == 1);
    cn_trip_info *ti = &r.e->trips[0];
    double driven = simcar_odometer(r.car) - odo0;
    CHECK(driven > 8 && driven < 30);
    CHECK_NEAR(ti->distance_km, driven, driven * 0.04);
    CHECK(ti->duration_s > 600 && ti->duration_s < 760);
    CHECK(ti->samples > 5000);
    CHECK(ti->worst == CN_SEV_OK);
    for (int i = 0; i < r.e->profile->nmonitors; i++) {
        cn_monitor *m = &r.e->profile->monitors[i];
        if (m->status != CN_SEV_NODATA && m->status != CN_SEV_OK) printf("  healthy car flagged by %s (%g)\n", m->id, m->result);
        CHECK(m->status == CN_SEV_NODATA || m->status == CN_SEV_OK);
    }
    CHECK(mon(r.e, "boost_under_target")->status == CN_SEV_OK);
    CHECK(mon(r.e, "cam_adaptation_intake")->status == CN_SEV_OK);
    if (mon(r.e, "knock_retard")->status != CN_SEV_OK) printf("  knock n=%u result=%g\n", (unsigned)mon(r.e, "knock_retard")->n, mon(r.e, "knock_retard")->result);
    CHECK(mon(r.e, "knock_retard")->status == CN_SEV_OK);
    CHECK(mon(r.e, "charging_low")->status == CN_SEV_OK);
    CHECK(r.e->ndtcs == 0 && !r.e->mil);
    CHECK(mon(r.e, "catalyst_overheat")->unavailable && mon(r.e, "fuel_trim_bank_split")->unavailable);
    CHECK(!mon(r.e, "boost_under_target")->unavailable && !mon(r.e, "knock_retard")->unavailable);

    /* the raw log is well formed */
    char *path = cn_trip_path(r.e, ti->id, "cnl");
    size_t len = 0;
    char *log = cn_read_file(path, &len);
    CHECK(log && !strncmp(log, "#CNL 1\n#device canary-test01\n", 29));
    CHECK(log && strstr(log, "#vin 3VV2B7AX5JM012345\n") && strstr(log, "#profile vw-tiguan-mk2 "));
    CHECK(log && strstr(log, " rpm rpm fast Engine speed\n") && strstr(log, "\n!") && strstr(log, " end {\"id\":\""));
    CHECK(log && strstr(log, " mark {\"n\":1,\"note\":\"rattle over bumps\""));
    CHECK(log && strstr(log, " fillup {\"from\":20,\"to\":6"));
    CHECK(r.e->fuel_last > 55 && r.e->fuel_last < 64); /* kept for the next drive */
    CHECK(len == ti->bytes && len > 100000);
    free(path);

    /* sync happened once the car was parked on Wi-Fi */
    CHECK(r.gb.checkins >= 1);
    CHECK_NEAR(r.gb.last_checkin_km, simcar_odometer(r.car), 1.5);
    CHECK_NEAR(r.gb.latest_mi, round(simcar_odometer(r.car) / 1.609344), 1);
    CHECK(r.gb.profile_puts == 1 && r.gb.have_profile);
    CHECK(r.gb.crc_ok);
    CHECK(r.gb.trip_data.len == len && log && !memcmp(r.gb.trip_data.p, log, len));
    CHECK(ti->uploaded_at > 0 && ti->uploaded_bytes == len);
    CHECK(r.e->sync.mode == CN_SYNC_CANARY && r.e->sync.pending_trips == 0 && !r.e->sync.last_error[0]);
    free(log);

    /* summary on disk survives a rescan */
    cn_trips_scan(r.e);
    CHECK(r.e->ntrips == 1 && r.e->trips[0].uploaded_at > 0 && r.e->trips[0].samples == ti->samples);

    /* bus etiquette: once off, nothing more is transmitted while the battery just rests */
    unsigned before = simcar_frames_seen(r.car);
    CHECK(cn_power_can_sleep(r.e, why, sizeof(why)) == false || r.h->vt_ms > 0); /* delay not yet over is fine */
    rig_run(&r, 12 * 60 + 400, true);
    CHECK(simcar_frames_seen(r.car) == before);
    CHECK(cn_power_can_sleep(r.e, why, sizeof(why)));

    /* raw data goes away a week after upload, the summary stays */
    r.h->wall_base += 6 * 86400;
    cn_trips_retention(r.e);
    path = cn_trip_path(r.e, r.e->trips[0].id, "cnl");
    CHECK(access(path, F_OK) == 0 && !r.e->trips[0].raw_deleted);
    r.h->wall_base += 2 * 86400;
    cn_trips_retention(r.e);
    CHECK(access(path, F_OK) != 0 && r.e->trips[0].raw_deleted);
    free(path);
    path = cn_trip_path(r.e, r.e->trips[0].id, "json");
    CHECK(access(path, F_OK) == 0);
    free(path);

    /* in the device's own flash (no card), raw data goes as soon as Glovebox has it */
    path = cn_trip_path(r.e, r.e->trips[0].id, "cnl");
    FILE *f = fopen(path, "w");
    if (f) { fputs("#CNL 1\n", f); fclose(f); }
    r.e->trips[0].raw_deleted = false;
    r.e->trips[0].uploaded_at = r.e->pf.wall_s(r.e->pf.ctx) - 5;
    cn_trips_retention(r.e);
    CHECK(access(path, F_OK) == 0); /* on a card it waits retention_days */
    r.e->pf.storage_kind = kind_internal;
    cn_trips_retention(r.e);
    CHECK(access(path, F_OK) != 0 && r.e->trips[0].raw_deleted);
    r.e->pf.storage_kind = NULL;
    free(path);
    rig_stop(&r);
}

/* Up to 0.7 a vehicle profile that could not be sent held back every drive behind it, and one bigger than a
 * phone's messages never could be sent through the phone: CANary checked in and no drive ever arrived. */
static void test_profile_never_blocks(void)
{
    g_test = "a profile never holds up the drives";
    for (int how = 1; how <= 3; how++) {
        rig r;
        rig_start(&r, "noprofile", NULL, 12, true);
        if (!r.e) return;
        r.gb.profile_fails = how == 1 ? 1 : 2;
        rig_run(&r, 12 * 60 + 60, false);
        CHECK(r.e->ntrips == 1 && r.e->sync.pending_trips == 1 && strlen(r.e->profile->resolved_json) > 65 * 1024);
        for (int i = 0; i < 400 && !r.e->trips[0].uploaded_at; i++) {
            cn_net_status st = {.connected = true, .via_phone = how == 3};
            cn_strlcpy(st.ssid, how == 3 ? "phone" : "home", sizeof(st.ssid));
            cn_net_update(r.e, &st);
            cn_sync_step(r.e);
            r.h->vt_ms += 1000;
        }
        CHECK(r.gb.checkins >= 1 && !r.gb.have_profile);
        CHECK(r.e->trips[0].uploaded_at > 0 && r.gb.trip_data.len == r.e->trips[0].bytes && r.gb.crc_ok);
        if (how < 3) CHECK(r.gb.profile_puts >= 1 && strstr(r.e->sync.last_error, "profile")); /* said, and tried again */
        else CHECK(r.gb.profile_puts == 0 && !r.e->sync.last_error[0] && logged(r.e, "too big for this phone app")); /* not sent for nothing */
        rig_stop(&r);
    }
}

/* Two that have the same drive: one sends it, the other goes on with the rest and looks again later. And one drive
 * that this key may not send (it is of someone else's car on the server) doesn't hold up the others either. */
static void test_drive_turned_away(void)
{
    g_test = "a drive someone else is sending";
    for (int how = 0; how < 3; how++) {
        rig r;
        rig_start(&r, "away", NULL, 6, true);
        if (!r.e) return;
        r.gb.by_vin = true;
        simcar_seg s[] = {{15, -1, 0, false}, {4, 0, 0, true}, {300, 50, 0, false}, {36, 0, 0, false}, {600, -1, 0, false},
                          {4, 0, 0, true}, {300, 50, 0, false}, {36, 0, 0, false}, {3600, -1, 0, false}};
        simcar_script(r.car, s, 9, false);
        rig_run(&r, 1500, false);
        CHECK(r.e->ntrips == 2);
        if (r.e->ntrips != 2) return;
        cn_strlcpy(r.gb.away_id, r.e->trips[0].id, sizeof(r.gb.away_id)); /* the newest, so the first to go */
        r.gb.away_status = how == 1 ? 403 : 409;
        r.gb.away_from = how == 2 ? 1 : 0; /* 2: it was ours at first, then someone else had it */
        double from = r.h->vt_ms / 1000.0;
        rig_run(&r, from + 30, true);
        CHECK(!r.e->trips[0].uploaded_at && r.e->trips[1].uploaded_at > 0 && r.gb.away_asked == 1);
        CHECK(!r.e->sync.last_error[0] && r.e->sync.pending_trips == 1);
        CHECK(logged(r.e, how == 1 ? "of a car this key may not change" : "being sent by Pixel 1a2b already"));
        r.gb.away_status = 0; /* the other one went away without finishing */
        rig_run(&r, from + 65, true);
        CHECK(!r.e->trips[0].uploaded_at); /* not before the time the server named */
        rig_run(&r, from + 240, true);
        CHECK((r.e->trips[0].uploaded_at > 0) == (how != 1)); /* the one that isn't ours is asked about once an hour */
        if (how == 1) {
            rig_run(&r, from + 3700 + 900, true);
            CHECK(r.e->trips[0].uploaded_at > 0);
        }
        CHECK(r.gb.crc_ok);
        rig_stop(&r);
    }
    /* no vehicle number: Glovebox goes by the VIN; one from before 0.14 and LubeLogger can't */
    for (int how = 0; how < 3; how++) {
        rig r;
        rig_start(&r, "nonumber", NULL, 6, false);
        if (!r.e) return;
        r.gb.by_vin = how == 0;
        r.gb.canary_api = how < 2;
        cn_api_req post = {.method = "POST", .path = "/api/config", .body = "{\"glovebox\":{\"url\":\"http://gb.test\",\"api_key\":\"secret\"}}"};
        cn_api_resp resp;
        memset(&resp, 0, sizeof resp);
        CHECK(cn_api_handle(r.e, &post, &resp) && resp.status == 200);
        cn_buf_free(&resp.body);
        rig_run(&r, 6 * 60 + 200, true);
        CHECK(r.e->ntrips == 1);
        if (how == 0) CHECK(r.e->trips[0].uploaded_at > 0 && strstr(r.gb.last_chunk_url, "vehicleId=0&") && strstr(r.gb.last_chunk_url, "&vin=3VV2B7AX5JM012345"));
        else CHECK(!r.e->trips[0].uploaded_at && strstr(r.e->sync.last_error, "needs the vehicle's number") && r.gb.odo_posts == 0);
        rig_stop(&r);
    }
}

static void test_faulty_drive(void)
{
    g_test = "faulty drive";
    simcar_cfg cfg = {.boost_leak = 0.22, .chain_stretch = 4.6, .idle_lean = 16, .knock_cyl3 = 5.5, .misfire_rate = 5,
                      .stored_dtcs = "P0299", .pending_dtcs = "P0171", .abs_dtcs = "C10B8", .mil = true};
    rig r;
    rig_start(&r, "faulty", &cfg, 12, true);
    r.gb.fail_chunk_at = 2; /* Wi-Fi drops mid-upload */
    rig_run(&r, 12 * 60 + 60, true);
    CHECK(r.e->ntrips == 1);
    cn_monitor *m;
    m = mon(r.e, "boost_under_target");
    CHECK(m->status >= CN_SEV_WARNING && m->result > 20);
    m = mon(r.e, "cam_adaptation_intake");
    CHECK(m->status == CN_SEV_ADVISORY); /* 4.6 degrees: past the advisory mark, short of the 5 degree warning */
    CHECK_NEAR(m->result, 4.6, 0.05);
    m = mon(r.e, "fuel_trim_idle");
    CHECK(m->status >= CN_SEV_ADVISORY && m->result > 9);
    CHECK(!strcmp(cn_monitor_headline(m), "Running lean at idle"));
    m = mon(r.e, "knock_one_cylinder");
    CHECK(m->status >= CN_SEV_ADVISORY);
    m = mon(r.e, "knock_retard");
    CHECK(m->status >= CN_SEV_ADVISORY);
    m = mon(r.e, "misfires");
    CHECK(m->status >= CN_SEV_WARNING && m->result >= 30);
    CHECK(mon(r.e, "charging_low")->status == CN_SEV_OK);
    CHECK(mon(r.e, "rail_pressure_low")->status == CN_SEV_OK);
    /* trouble codes from OBD-II modes and from the brake module, without duplicates */
    bool p0299 = false, p0171 = false, c10b8 = false;
    int n299 = 0;
    for (int i = 0; i < r.e->ndtcs; i++) {
        cn_dtc *d = &r.e->dtcs[i];
        if (!strcmp(d->code, "P0299") && d->kind == CN_DTC_STORED) p0299 = true, n299++;
        if (!strcmp(d->code, "P0171") && d->kind == CN_DTC_PENDING) p0171 = true;
        if (!strcmp(d->code, "C10B8") && d->ecu != 0xFF && !strcmp(r.e->profile->ecus[d->ecu].id, "abs")) c10b8 = true;
    }
    CHECK(p0299 && p0171 && c10b8);
    CHECK(r.e->mil);
    CHECK(cn_dtc_severity(r.e) == CN_SEV_CRITICAL);
    if (r.e->trips[0].worst != CN_SEV_CRITICAL || r.e->trips[0].nfindings < 5) printf("  worst=%d findings=%d mil=%d\n", r.e->trips[0].worst, r.e->trips[0].nfindings, r.e->mil);
    CHECK(r.e->trips[0].worst == CN_SEV_CRITICAL && r.e->trips[0].nfindings >= 5);
    /* upload was interrupted and then resumed without duplicating data */
    rig_run(&r, 12 * 60 + 300, true);
    char *path = cn_trip_path(r.e, r.e->trips[0].id, "cnl");
    size_t len = 0;
    char *log = cn_read_file(path, &len);
    CHECK(r.gb.trip_data.len == len && log && !memcmp(r.gb.trip_data.p, log, len));
    CHECK(r.e->trips[0].uploaded_at > 0 && r.gb.crc_ok);
    CHECK(log && strstr(log, " dtc {\"codes\":[{\"code\":\"P0299\""));
    /* the log names the kind and the control unit in words, exactly as the API does */
    CHECK(log && strstr(log, "\"kind\":\"stored\"") && strstr(log, "\"ecu\":\"abs\",\"module\":\"Brakes / ABS\""));
    free(log);
    free(path);

    /* API smoke test on real state */
    cn_api_req req = {.method = "GET", .path = "/api/findings"};
    cn_api_resp resp;
    memset(&resp, 0, sizeof(resp));
    CHECK(cn_api_handle(r.e, &req, &resp) && resp.status == 200);
    cJSON *d = cJSON_Parse(resp.body.p);
    CHECK(d && cJSON_GetArraySize(cJSON_GetObjectItem(d, "monitors")) == r.e->profile->nmonitors);
    cJSON_Delete(d);
    cn_buf_free(&resp.body);
    static const char *const gets[] = {"/api/status", "/api/live", "/api/signals", "/api/dtcs", "/api/trips", "/api/config", "/api/events", "/api/support"};
    for (size_t i = 0; i < sizeof(gets) / sizeof(gets[0]); i++) {
        req.path = gets[i];
        req.query = "hist=1";
        memset(&resp, 0, sizeof(resp));
        CHECK(cn_api_handle(r.e, &req, &resp) && resp.status == 200);
        d = cJSON_Parse(resp.body.p ? resp.body.p : "");
        if (!d) printf("  %s returned invalid JSON\n", gets[i]);
        CHECK(d != NULL);
        cJSON_Delete(d);
        cn_buf_free(&resp.body);
    }
    char series_path[80];
    snprintf(series_path, sizeof(series_path), "/api/trips/%s/series", r.e->trips[0].id);
    req.path = series_path;
    req.query = "sig=rpm,boost_actual,nope&points=100";
    memset(&resp, 0, sizeof(resp));
    CHECK(cn_api_handle(r.e, &req, &resp) && resp.status == 200);
    d = cJSON_Parse(resp.body.p);
    const cJSON *ser = cJSON_GetObjectItem(d, "series");
    CHECK(cJSON_GetArraySize(ser) == 3);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetArrayItem(ser, 0), "v")) > 80);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(cJSON_GetArrayItem(ser, 2), "found")));
    cJSON_Delete(d);
    cn_buf_free(&resp.body);
    /* secrets never leave through the API */
    req.path = "/api/config";
    req.query = NULL;
    memset(&resp, 0, sizeof(resp));
    cn_api_handle(r.e, &req, &resp);
    CHECK(resp.body.p && !strstr(resp.body.p, "secret") && strstr(resp.body.p, "\"api_key_set\":true"));
    cn_buf_free(&resp.body);
    /* a write service is refused before it reaches the bus */
    unsigned tx = r.h->tx_frames;
    cn_api_req post = {.method = "POST", .path = "/api/diag/request", .body = "{\"tx\":\"7E0\",\"rx\":\"7E8\",\"data\":\"14FFFFFF\"}"};
    memset(&resp, 0, sizeof(resp));
    CHECK(cn_api_handle(r.e, &post, &resp) && resp.status == 403 && r.h->tx_frames == tx);
    cn_buf_free(&resp.body);
    uint8_t clear[] = {0x04}, out[8];
    cn_addr a = {.tx = 0x7DF};
    CHECK(cn_isotp_request(&r.h->pf, &a, clear, 1, out, sizeof(out), 100, NULL) == CN_ERR_DENIED && r.h->tx_frames == tx);
    rig_stop(&r);
}

static void test_generic_car(void)
{
    g_test = "generic 29-bit car";
    simcar_cfg cfg = {.ext_ids = true, .no_uds = true, .vin = "1HGCM82633A004352", .boost_leak = 0.25, .thermostat_open = true};
    rig r;
    rig_start(&r, "generic", &cfg, 30, false);
    r.gb.canary_api = false; /* a plain LubeLogger server */
    r.gb.latest_mi = 200000; /* someone typed a higher reading: never go below it */
    const char *cfgjson = "{\"glovebox\":{\"url\":\"http://gb.test\",\"api_key\":\"secret\",\"vehicle_id\":3,\"odometer_unit\":\"km\"}}";
    cn_config_from_json(&r.e->cfg, cfgjson);
    rig_run(&r, 30 * 60 + 200, true);
    CHECK(!strcmp(r.e->profile->id, "generic-obd2"));
    CHECK(r.e->can_ext && r.e->can_bitrate == 500000 && r.e->obd.tx == 0x18DB33F1u);
    CHECK(!strcmp(r.e->vin, "1HGCM82633A004352"));
    CHECK(r.e->ntrips == 1);
    CHECK(sig(r.e, "odometer")->active >= 0); /* PID A6 */
    CHECK(mon(r.e, "boost_under_target")->status >= CN_SEV_WARNING); /* via standard PID 70 */
    cn_monitor *w = mon(r.e, "warmup_slow");
    CHECK(w->status >= CN_SEV_ADVISORY && !w->reached);
    CHECK(r.e->sync.mode == CN_SYNC_LUBELOGGER);
    CHECK(r.gb.odo_posts == 0 && r.gb.latest_mi == 200000);
    r.gb.latest_mi = 1000;
    r.e->sync.force = true;
    rig_run(&r, 30 * 60 + 260, true);
    CHECK(r.gb.odo_posts == 1);
    CHECK_NEAR(r.gb.latest_mi, simcar_odometer(r.car), 1.0); /* km, as configured */
    CHECK(r.e->trips[0].uploaded_at == 0); /* raw logs need the CANary API */
    rig_stop(&r);
}

/* A BMW: control units behind 6F1 with extended addressing, six cylinders, the cluster's odometer in a
 * reply that needs several frames. */
static void test_bmw(void)
{
    g_test = "BMW, extended addressing";
    simcar_cfg cfg = {.bmw = true, .vin = "WBA4B3C50GG123456", .knock_cyl3 = 7.0, .odometer_km = 139500};
    rig r;
    rig_start(&r, "bmw", &cfg, 12, true);
    rig_run(&r, 12 * 60 + 200, true);
    CHECK(!strcmp(r.e->profile->id, "bmw-435i-f3x"));
    cn_signal *odo = sig(r.e, "odometer");
    CHECK(odo->active == 0 && odo->n > 0); /* the cluster's own figure, first in the list */
    CHECK_NEAR(odo->vmax, simcar_odometer(r.car), 2.0);
    CHECK(sig(r.e, "oil_temp")->n > 0 && sig(r.e, "oil_temp")->vmax > 40 && sig(r.e, "oil_temp")->vmax < 140);
    CHECK(sig(r.e, "boost_actual")->n > 0 && sig(r.e, "boost_target")->n > 0);
    CHECK(sig(r.e, "timing_c6")->n > 0 && sig(r.e, "timing_spread")->n > 0);
    CHECK(sig(r.e, "rail_pressure")->n > 0 && sig(r.e, "rail_pressure")->vmax > 3000); /* bar × 100 → kPa */
    CHECK(mon(r.e, "timing_one_cylinder")->status >= CN_SEV_ADVISORY); /* cylinder 3 is held back */
    CHECK(mon(r.e, "misfires")->status == CN_SEV_OK);
    CHECK(r.e->ntrips == 1);
    /* a reading the car does not have is dropped, not guessed */
    CHECK(sig(r.e, "oil_pressure")->n == 0 && mon(r.e, "oil_pressure_low")->status == CN_SEV_NODATA);
    rig_stop(&r);

    /* a request too long for one frame goes out as a first frame and consecutive frames, each led
       by the unit's address; the simulated car ignores it, which is enough to see the framing */
    cn_addr a = {.tx = 0x6F1, .rx = 0x612, .ea = true, .ta = 0x12};
    uint8_t one[] = {0x22, 0x44, 0x08}, out[64];
    simcar_cfg quiet = {.bmw = true};
    rig q;
    rig_start(&q, "bmw-frames", &quiet, 2, false);
    rig_run(&q, 40, false);
    int n = cn_isotp_request(&q.h->pf, &a, one, 3, out, sizeof(out), 300, NULL);
    CHECK(n == 5 && out[0] == 0x62 && out[1] == 0x44 && out[2] == 0x08);
    cn_addr kombi = {.tx = 0x6F1, .rx = 0x660, .ea = true, .ta = 0x60};
    uint8_t d10d[] = {0x22, 0xD1, 0x0D};
    n = cn_isotp_request(&q.h->pf, &kombi, d10d, 3, out, sizeof(out), 300, NULL);
    CHECK(n == 11 && out[0] == 0x62 && out[3] == out[7] && out[6] == out[10]); /* reassembled from two frames */
    cn_addr nobody = {.tx = 0x6F1, .rx = 0x619, .ea = true, .ta = 0x19};
    CHECK(cn_isotp_request(&q.h->pf, &nobody, one, 3, out, sizeof(out), 150, NULL) == CN_ERR_TIMEOUT);
    rig_stop(&q);
}

/* What CANary reads besides live readings: the car's self-tests, the conditions saved with a code,
 * battery health around the start, a tuned engine's limits, and discovery. */
static void test_extras(void)
{
    g_test = "self-tests, freeze frame, battery, tuned, discovery";
    simcar_cfg cfg = {.stored_dtcs = "P0301", .mil = true, .cat_wear = 0.3, .weak_battery = 1.2};
    rig r;
    rig_start(&r, "extras", &cfg, 12, true);
    /* stand for five hours first, so the battery's resting voltage counts */
    simcar_seg segs[] = {{5 * 3600, -1, 0, false}, {4, 0, 0, true}, {60, 0, 0, false}, {420, 60, 0, false}, {300, 100, 0, false}, {600, -1, 0, false}};
    simcar_script(r.car, segs, 6, false);
    rig_run(&r, 5 * 3600 + 1100, true);
    CHECK(r.e->nselftests >= 5);
    bool cat = false;
    for (int i = 0; i < r.e->nselftests; i++)
        if (r.e->selftests[i].mid == 0x21) cat = r.e->selftests[i].value > 0.4 && r.e->selftests[i].value < 0.6 && r.e->selftests[i].max > 0.7;
    CHECK(cat); /* catalyst result 0.18 + wear, limit 0.75 */
    char name[56];
    CHECK(!strcmp(cn_mid_name(0x21, name, sizeof(name)), "Catalytic converter, bank 1"));
    CHECK(!strcmp(r.e->frame.code, "P0301") && r.e->frame.n >= 8);
    CHECK(!isnan(r.e->bat_crank_v) && r.e->bat_crank_v < 10.5 && r.e->bat_crank_v > 8);
    CHECK(!isnan(r.e->bat_rest_v) && r.e->bat_rest_v > 12.2 && r.e->bat_rest_v < 13.0);
    CHECK(sig(r.e, "battery_crank")->n > 0 && mon(r.e, "battery_crank_low")->status >= CN_SEV_ADVISORY);
    /* the check-in carries all of it */
    char *body = cn_sync_checkin_json(r.e);
    CHECK(body && strstr(body, "\"selftests\":[") && strstr(body, "\"crank_v\":") && strstr(body, "\"frame\":{"));
    free(body);
    rig_stop(&r);

    /* a tuned engine: checks take their "tuned" limits, and the resolved profile says so */
    char err[160] = "";
    cn_profile *p = cn_profile_load_ex("bmw-435i-f3x", host_profile_loader, (void *)PROFILES, true, err, sizeof(err));
    CHECK(p && strstr(p->resolved_json, "\"tuned\":true"));
    int ti = -1;
    for (int i = 0; p && i < p->nmonitors; i++)
        if (!strcmp(p->monitors[i].id, "timing_one_cylinder")) ti = i;
    CHECK(ti >= 0 && p->monitors[ti].levels[0].thr == 7);
    cn_profile *q = cn_profile_load("bmw-435i-f3x", host_profile_loader, (void *)PROFILES, err, sizeof(err));
    CHECK(q && !strstr(q->resolved_json, "\"tuned\"") && strcmp(p->hash, q->hash) != 0);
    cn_profile_free(p);
    cn_profile_free(q);

    /* BMW: the car's own oil service counter, and discovery with the engine off */
    simcar_cfg bmw = {.bmw = true, .vin = "WBA4B3C50GG123456"};
    rig_start(&r, "extras-bmw", &bmw, 12, true);
    simcar_seg koeo[] = {{15, -1, 0, false}, {900, 0, 0, true}};
    simcar_script(r.car, koeo, 2, false);
    rig_run(&r, 20, false);
    r.e->wake_request = true; /* someone opened the device page */
    rig_run(&r, 60, false);
    CHECK(r.e->vs == CN_VS_KOEO);
    cn_addr ua;
    char uname[48], uwhy[120];
    CHECK(!cn_unit_lookup(r.e, "nonesuch", "", &ua, uname, sizeof(uname), uwhy, sizeof(uwhy)) && strstr(uwhy, "nonesuch"));
    CHECK(cn_unit_lookup(r.e, "engine", "", &ua, uname, sizeof(uname), uwhy, sizeof(uwhy)) && ua.ea && ua.ta == 0x12 && strstr(uname, "Engine"));
    CHECK(cn_discover_start(r.e, &ua, uname, 0x4420, 0x4400) != NULL); /* backwards */
    CHECK(cn_discover_start(r.e, &ua, uname, 0x4400, 0x4420) == NULL);
    r.e->last_ui_ms = r.h->vt_ms;
    rig_run(&r, 200, false);
    CHECK(r.e->discover.done && !r.e->discover.stopped[0]);
    bool f4408 = false, f4411 = false;
    for (int i = 0; i < r.e->discover.nfound; i++) {
        if (r.e->discover.found[i].did == 0x4408) f4408 = true;
        if (r.e->discover.found[i].did == 0x4411) f4411 = true;
    }
    CHECK(f4408 && f4411 && r.e->discover.nfound == 2);
    rig_stop(&r);
    rig_start(&r, "extras-bmw2", &bmw, 12, true);
    rig_run(&r, 12 * 60 + 100, true);
    cn_signal *oil = sig(r.e, "svc_oil_km");
    CHECK(oil->n > 0 && fabs(oil->vmax - 5400) < 1);
    body = cn_sync_checkin_json(r.e);
    CHECK(body && strstr(body, "\"item\":\"oil\"") && strstr(body, "\"km\":5400"));
    free(body);
    /* where the phone app already records the odometer, the check-in leaves it out */
    r.e->cfg.send_odometer = false;
    body = cn_sync_checkin_json(r.e);
    CHECK(body && !strstr(body, "odometer_km"));
    free(body);
    r.e->cfg.send_odometer = true;
    rig_stop(&r);
}

/* An adapter that does ISO-TP itself (the phone's ELM327): requests go to it, after the read-only check. */
static int s_dlg_calls;
static int dlg_request(void *ctx, const void *addr, const uint8_t *req, int req_len, uint8_t *resp, int cap, int timeout_ms, uint32_t *rid)
{
    (void)ctx; (void)timeout_ms; (void)cap;
    const cn_addr *a = addr;
    s_dlg_calls++;
    if (rid) *rid = a->rx ? a->rx : 0x7E8;
    if (req[0] == 0x22 && req_len == 3 && req[1] == 0xD1 && req[2] == 0x0D && a->ea && a->ta == 0x60) {
        const uint8_t r[] = {0x62, 0xD1, 0x0D, 0x00, 0x01, 0x8B, 0x7E};
        memcpy(resp, r, sizeof r);
        return sizeof r;
    }
    const uint8_t nrc[] = {0x7F, req[0], 0x31};
    memcpy(resp, nrc, sizeof nrc);
    return sizeof nrc;
}
static int dlg_multi(void *ctx, const void *addr, const uint8_t *req, int req_len, void *out, int max, int timeout_ms)
{
    (void)ctx; (void)addr; (void)req_len; (void)timeout_ms;
    s_dlg_calls++;
    if (max < 1 || req[0] != 0x01) return 0;
    cn_isotp_msg *m = out;
    m->id = 0x7E8;
    m->len = 6;
    const uint8_t r[] = {0x41, 0x00, 0xBE, 0x1F, 0xA8, 0x13};
    memcpy(m->data, r, sizeof r);
    return 1;
}

static void test_adapter_requests(void)
{
    g_test = "adapter that does ISO-TP itself";
    cn_platform pf = {.request = dlg_request, .request_multi = dlg_multi};
    uint8_t resp[64];
    cn_addr kombi = {.tx = 0x6F1, .rx = 0x660, .ea = true, .ta = 0x60};
    const uint8_t rd[] = {0x22, 0xD1, 0x0D};
    s_dlg_calls = 0;
    CHECK(cn_isotp_request(&pf, &kombi, rd, 3, resp, sizeof resp, 300, NULL) == 7 && resp[0] == 0x62 && resp[5] == 0x8B);
    const uint8_t other[] = {0x22, 0x12, 0x34};
    CHECK(cn_isotp_request(&pf, &kombi, other, 3, resp, sizeof resp, 300, NULL) == CN_ERR_NRC(0x31));
    cn_isotp_msg msgs[2];
    cn_addr obd = {.tx = 0x7DF};
    const uint8_t pids[] = {0x01, 0x00};
    CHECK(cn_isotp_request_multi(&pf, &obd, pids, 2, msgs, 2, 300) == 1 && msgs[0].id == 0x7E8);
    int before = s_dlg_calls;
    /* writes never reach the adapter */
    const uint8_t clear[] = {0x04};
    const uint8_t write[] = {0x2E, 0xD1, 0x0D, 0x00};
    const uint8_t reset[] = {0x11, 0x01};
    CHECK(cn_isotp_request(&pf, &kombi, write, 4, resp, sizeof resp, 300, NULL) == CN_ERR_DENIED);
    CHECK(cn_isotp_request(&pf, &kombi, reset, 2, resp, sizeof resp, 300, NULL) == CN_ERR_DENIED);
    CHECK(cn_isotp_request_multi(&pf, &obd, clear, 1, msgs, 2, 300) == CN_ERR_DENIED);
    CHECK(s_dlg_calls == before);
}

/* ───── OBD dongles (elm.c) and the pace that goes with them ───── */

static cn_elm s_elm;

/* The same rig with a dongle in front of the car instead of a CAN controller. */
static void rig_dongle(rig *r, simelm **s, const char *name, const simcar_cfg *cfg, const simelm_cfg *ec, int minutes, bool gb)
{
    rig_start(r, name, cfg, minutes, gb);
    cn_engine_destroy(r->e);
    *s = simelm_create(r->h, ec);
    cn_serial io = simelm_serial(*s);
    cn_elm_init(&s_elm, &io);
    cn_platform pf = r->h->pf;
    pf.elm = &s_elm;
    pf.vbat = NULL;
    r->e = cn_engine_create(&pf, host_profile_loader, PROFILES, "phone-test01", "dongle");
    r->h->engine = r->e;
}

/* pf.vbat of an app: what the dongle measures. */
static float dongle_volts(void *ctx) { (void)ctx; return cn_elm_voltage(&s_elm, 10000); }

static int judged(cn_engine *e, int *found)
{
    int n = 0;
    *found = 0;
    for (int i = 0; i < e->profile->nmonitors; i++) {
        cn_monitor *m = &e->profile->monitors[i];
        if (m->status == CN_SEV_NODATA) continue;
        n++;
        if (m->status != CN_SEV_OK) (*found)++;
    }
    return n;
}

static void test_dongle_parse(void)
{
    g_test = "dongle: reading its answers";
    cn_isotp_msg m[4];
    int lines;
    uint8_t q01[] = {0x01, 0x00}, q03[] = {0x03}, q09[] = {0x09, 0x02};
    cn_addr f = {.tx = 0x7DF}, f29 = {.tx = 0x18DB33F1u, .ext = true}, kombi = {.tx = 0x6F1, .rx = 0x660, .ea = true, .ta = 0x60};
    CHECK(cn_elm_parse("7E8064100BE3FA813\n7E906410018188001", 6, &f, q01, m, 4, &lines) == 2 && lines == 2);
    CHECK(m[0].id == 0x7E8 && m[0].len == 6 && m[0].data[0] == 0x41 && m[0].data[5] == 0x13 && m[1].id == 0x7E9);
    CHECK(cn_elm_parse("7E8 06 41 00 BE 3F A8 13 \n", 6, &f, q01, m, 4, NULL) == 1); /* spaces left on */
    CHECK(cn_elm_parse("18DAF110064100BE3FA813AA", 7, &f29, q01, m, 4, NULL) == 1 && m[0].id == 0x18DAF110u);
    /* a VIN in three frames, with another unit's reply in between */
    CHECK(cn_elm_parse("7E81014490201335656\n7E90649000102030400\n7E8213242374158354A\n7E8224D303132333435", 6, &f, q09, m, 4, NULL) == 2);
    CHECK(m[1].id == 0x7E8 && m[1].len == 20 && !memcmp(m[1].data + 3, "3VV2B7AX5JM012345", 17));
    /* a frame lost on the way: no half answers */
    CHECK(cn_elm_parse("7E81014490201335656\n7E8224D303132333435", 6, &f, q09, m, 4, NULL) == 0);
    /* BMW: the tester's address in front */
    CHECK(cn_elm_parse("660F1100B62D10D0001\n660F121887E0001887E", 6, &kombi, q01, m, 4, NULL) == 1);
    CHECK(m[0].len == 11 && m[0].data[0] == 0x62 && m[0].data[3] == 0x00 && m[0].data[5] == 0x88 && m[0].data[6] == 0x7E && m[0].data[10] == 0x7E);
    /* the older buses: codes and the VIN put together from several messages */
    CHECK(cn_elm_parse("486B104301710299000012", 3, &f, q03, m, 4, NULL) == 1);
    CHECK(m[0].id == 0x7E8 && m[0].len == 6 && m[0].data[0] == 0x43 && m[0].data[1] == 2 && m[0].data[2] == 0x01 && m[0].data[5] == 0x99);
    CHECK(cn_elm_parse("486B1043000000000000AB", 3, &f, q03, m, 4, NULL) == 1 && m[0].len == 2 && m[0].data[1] == 0);
    CHECK(cn_elm_parse("87F1104902010000003112\n87F11049020244344750AA\n87F1104902033030523512\n87F1104902043542313112\n87F1104902053233343512", 5, &f, q09, m, 4, NULL) == 1);
    CHECK(m[0].len == 20 && !memcmp(m[0].data + 3, "1D4GP00R55B112345", 17));
    CHECK(!strcmp(cn_elm_error("SEARCHING...\nUNABLE TO CONNECT"), "UNABLE TO CONNECT") && !strcmp(cn_elm_error("NO DATA"), "NO DATA"));
    CHECK(!strcmp(cn_elm_error("SEARCHING...UNABLE TO CONNECT"), "UNABLE TO CONNECT") && !strcmp(cn_elm_error("?"), "?"));
    CHECK(!strcmp(cn_elm_error("BUS INIT: ...ERROR"), "ERROR") && !cn_elm_error("7E8064100BE3FA813") && !cn_elm_error("BUS INIT: OK\n486B104100BE3EB811CC"));
    CHECK(cn_elm_parse("garbage\n\n7E8\n7E80\nZZZ", 6, &f, q01, m, 4, NULL) == 0);
}

static void test_dongle_drives(void)
{
    g_test = "dongle: drives on every kind of car";
    simelm *s;
    rig r;
    int found;
    /* a BMW through a good dongle on a slow Bluetooth connection, and through a clone that cannot count frames */
    for (int how = 0; how < 3; how++) {
        simcar_cfg bmw = {.bmw = true, .vin = "WBA4B3C50GG123456", .knock_cyl3 = 7.0, .odometer_km = 139500};
        simelm_cfg ec = {.latency_ms = how == 2 ? 200 : 60, .no_count = how == 1, .fixed_wait_ms = how == 1 ? 60 : 0, .nuls = how == 1, .keep_spaces = how == 1, .id = how == 1 ? "ELM327 v2.1" : "ELM327 v1.4b"};
        rig_dongle(&r, &s, "d-bmw", &bmw, &ec, 25, true);
        r.e->pf.vbat = dongle_volts;
        rig_run(&r, 25 * 60 + 200, true);
        CHECK(!strcmp(r.e->profile->id, "bmw-435i-f3x") && !strcmp(r.e->vin, "WBA4B3C50GG123456"));
        CHECK(r.e->ntrips == 1);
        CHECK_NEAR(sig(r.e, "odometer")->vmax, simcar_odometer(r.car), 1.5);
        CHECK(sig(r.e, "rpm")->n > 200 && sig(r.e, "boost_actual")->n > 100 && sig(r.e, "coolant_temp")->n > 20);
        int n = judged(r.e, &found);
        /* the six cylinders' timing has to be read within half a second: no verdict on a slower one, not a wrong one */
        bool quick = s_elm.ms < 85;
        CHECK(n >= (how == 2 ? 8 : how == 1 ? 11 : 13) && (!quick || mon(r.e, "timing_one_cylinder")->status >= CN_SEV_ADVISORY));
        CHECK(found == (mon(r.e, "timing_one_cylinder")->status == CN_SEV_NODATA ? 0 : 1)); /* nothing that is not there */
        CHECK(mon(r.e, "charging_low")->status == CN_SEV_OK); /* the voltage is the dongle's own */
        CHECK(!simelm_sent(s, 0x04) && !simelm_sent(s, 0x2E) && !simelm_sent(s, 0x31) && !simelm_sent(s, 0x10) && !simelm_sent(s, 0x27));
        CHECK(!r.gb.trip_data.p || strstr(r.gb.trip_data.p, "#hold fast="));
        rig_stop(&r);
        simelm_free(s);
    }
    /* a Volkswagen: a faulty one through a dongle finds what a WiCAN finds; a healthy one finds nothing */
    for (int how = 0; how < 4; how++) {
        simcar_cfg bad = {.boost_leak = 0.22, .chain_stretch = 4.6, .idle_lean = 16, .knock_cyl3 = 5.5, .misfire_rate = 5, .stored_dtcs = "P0299", .pending_dtcs = "P0171", .abs_dtcs = "C10B8", .mil = true};
        simcar_cfg good = {0};
        good.no_multi = bad.no_multi = how >= 2; /* one identifier at a time */
        simelm_cfg ec = {.latency_ms = how >= 2 ? 120 : 60, .stn = how == 0};
        rig_dongle(&r, &s, "d-vw", how % 2 ? &good : &bad, &ec, 25, true);
        r.e->pf.vbat = dongle_volts;
        rig_run(&r, 25 * 60 + 200, true);
        CHECK(!strcmp(r.e->profile->id, "vw-tiguan-mk2") && r.e->ntrips == 1);
        int n = judged(r.e, &found);
        CHECK(n >= (how >= 2 ? 24 : 27));
        CHECK(how % 2 ? found == 0 : found >= 5);
        if (how % 2 == 0) CHECK(r.e->mil && r.e->ndtcs >= 3);
        CHECK((r.e->slow.no_batch >> 15 & 1) == (how >= 2) && (r.e->slow.batches > 500) == (how < 2));
        CHECK(sig(r.e, "odometer")->n > 0);
        rig_stop(&r);
        simelm_free(s);
    }
    /* healthy cars through dongles of every pace: never a finding, because readings that are compared count only
     * when they were taken close together and under the conditions of the check */
    for (int how = 0; how < 8; how++) {
        static const int lat[4] = {20, 100, 150, 300};
        simcar_cfg cfg = {.bmw = how >= 4, .vin = how >= 4 ? "WBA4B3C50GG123456" : NULL, .no_multi = how % 2};
        simelm_cfg ec = {.latency_ms = lat[how % 4]};
        rig_dongle(&r, &s, "d-ok", &cfg, &ec, 30, false);
        r.e->pf.vbat = dongle_volts;
        rig_run(&r, 30 * 60 + 200, false);
        CHECK(judged(r.e, &found) >= 7 && found == 0);
        rig_stop(&r);
        simelm_free(s);
    }
    /* standard OBD-II on 29-bit addresses, through a clone without half of the commands */
    {
        simcar_cfg cfg = {.ext_ids = true, .no_uds = true, .vin = "1HGCM82633A004352"};
        simelm_cfg ec = {.latency_ms = 60, .no_cea = true, .no_fc = true, .no_volt = true, .id = "ELM327 v1.5"};
        rig_dongle(&r, &s, "d-29", &cfg, &ec, 20, false);
        rig_run(&r, 20 * 60 + 400, false);
        CHECK(!strcmp(r.e->profile->id, "generic-obd2") && r.e->can_ext && r.e->ntrips == 1 && !strcmp(r.e->vin, "1HGCM82633A004352"));
        CHECK(sig(r.e, "rpm")->n > 200 && s_elm.proto == 7);
        rig_stop(&r);
        simelm_free(s);
    }
    /* the older buses */
    for (int bus = CN_ELM_J1850_PWM; bus <= CN_ELM_KWP_FAST; bus++) {
        simcar_cfg cfg = {.no_uds = true, .vin = "1D4GP00R55B112345", .stored_dtcs = "P0420 P0171 P0299 P0300", .mil = true};
        simelm_cfg ec = {.latency_ms = 60, .legacy = bus, .think_ms = 60};
        rig_dongle(&r, &s, "d-old", &cfg, &ec, 15, false);
        r.e->pf.vbat = dongle_volts;
        rig_run(&r, 15 * 60 + 200, false);
        CHECK(s_elm.proto == bus && r.e->ntrips == 1 && !strcmp(r.e->vin, "1D4GP00R55B112345"));
        CHECK(sig(r.e, "rpm")->n > 100 && sig(r.e, "coolant_temp")->n > 10 && r.e->mil);
        int stored = 0;
        for (int i = 0; i < r.e->ndtcs; i++) stored += r.e->dtcs[i].kind == CN_DTC_STORED;
        CHECK(stored == 4);
        rig_stop(&r);
        simelm_free(s);
    }
}

/* The connection drops in the middle of a drive and comes back; a parked car is left alone. */
static void test_dongle_manners(void)
{
    g_test = "dongle: drops, and a parked car";
    simelm *s;
    rig r;
    simcar_cfg cfg = {0};
    simelm_cfg ec = {.latency_ms = 60};
    rig_dongle(&r, &s, "d-drop", &cfg, &ec, 20, false);
    r.e->pf.vbat = dongle_volts;
    rig_run(&r, 6 * 60, false);
    CHECK(r.e->trip.active);
    simelm_unplug(s, true);
    CHECK(cn_elm_cmd(&s_elm, "ATI", 500) == CN_ERR_BUS);
    simelm_unplug(s, false);
    cn_elm_connected(&s_elm);
    uint32_t n0 = sig(r.e, "rpm")->n;
    rig_run(&r, 7 * 60, false);
    CHECK(r.e->trip.active && sig(r.e, "rpm")->n > n0 + 5); /* the same drive goes on */
    rig_run(&r, 20 * 60 + 400, false);
    CHECK(r.e->ntrips == 1 && r.e->vs == CN_VS_OFF);
    unsigned frames = simcar_frames_seen(r.car);
    rig_run(&r, 60 * 60, false);
    CHECK(simcar_frames_seen(r.car) - frames <= 12); /* nothing is said to a sleeping car */
    rig_stop(&r);
    simelm_free(s);
    /* something that is no OBD dongle at all */
    simelm_cfg dead = {.latency_ms = 10, .id = ""};
    rig_dongle(&r, &s, "d-none", &cfg, &dead, 5, false);
    simelm_unplug(s, true);
    rig_run(&r, 60, false);
    CHECK(r.e->vs == CN_VS_OFF);
    rig_stop(&r);
    simelm_free(s);
}

static char *test_dongle(simelm_cfg ec, simcar_cfg *cfg, bool car, bool drive, simelm **keep, host_platform **hk)
{
    static const simcar_seg on[] = {{2, -1, 0, false}, {600, 0, 0, true}}, off[] = {{600, -1, 0, false}};
    simcar *c = simcar_create(cfg);
    simcar_script(c, drive ? on : off, drive ? 2 : 1, false);
    host_platform *h = host_platform_create(c, "/tmp", true);
    h->vt_ms = 5000;
    h->pf.vbat(h);
    simelm *s = simelm_create(h, &ec);
    cn_serial io = simelm_serial(s);
    cn_dongle_test *t = cn_dongle_test_new(&io, "{\"kind\":\"ble\",\"name\":\"OBDII\"}", "Glovebox test", car);
    int last = -1, pc = 0, steps = 0;
    char doing[96];
    while (cn_dongle_test_step(t) && steps++ < 400) {
        cn_dongle_test_status(t, doing, sizeof(doing), &pc);
        CHECK(pc >= last && pc <= 100 && doing[0]);
        last = pc;
    }
    cn_dongle_test_status(t, doing, sizeof(doing), &pc);
    CHECK(pc == 100 && steps < 400);
    char *r = cn_dongle_test_report(t);
    cn_dongle_test_free(t);
    *keep = s;
    *hk = h;
    return r;
}

static void test_dongle_reports(void)
{
    g_test = "dongle: recognising and testing one";
    char *known = cn_read_file(REPO_ROOT "/dongles/known.json", NULL);
    char label[64];
    CHECK(known != NULL);
    CHECK(cn_dongle_likely(known, "VEEPEAK", NULL, label, sizeof label) == 3 && !strcmp(label, "Veepeak OBDCheck BLE"));
    CHECK(cn_dongle_likely(known, "obdlink cx 1234", NULL, label, sizeof label) == 3 && cn_dongle_likely(known, "OBDII", NULL, label, sizeof label) == 2 && !strcmp(label, "OBDII"));
    CHECK(cn_dongle_likely(known, "", "0000fff0-0000-1000-8000-00805f9b34fb", label, sizeof label) == 1);
    CHECK(cn_dongle_likely(known, "Adam's Watch", "180D,180F", label, sizeof label) == 0 && cn_dongle_likely(known, NULL, NULL, label, sizeof label) == 0);
    char *p = cn_dongle_pick(known, "VEEPEAK", "[{\"uuid\":\"1800\",\"chars\":[{\"uuid\":\"2A00\",\"props\":[\"write\",\"notify\"]}]},"
                             "{\"uuid\":\"0000FFF0-0000-1000-8000-00805F9B34FB\",\"chars\":[{\"uuid\":\"FFF1\",\"props\":[\"notify\",\"write\"]},{\"uuid\":\"FFF2\",\"props\":[\"writeNoResponse\"]}]}]");
    CHECK(p && strstr(p, "known to work") && strstr(p, "FFF1\",\"write\":\"FFF2\",\"response\":false") && !strstr(p, "2A00"));
    CHECK(p && strstr(p, "FFF2") < strstr(p, "\"write\":\"FFF1\""));
    free(p);
    p = cn_dongle_pick(known, "Something", "[{\"uuid\":\"ABCD\",\"chars\":[{\"uuid\":\"0001\",\"props\":[\"indicate\"]},{\"uuid\":\"0002\",\"props\":[\"write\"]}]},{\"uuid\":\"FFE0\",\"chars\":[{\"uuid\":\"FFE1\",\"props\":[\"notify\",\"writeNoResponse\"]}]}]");
    CHECK(p && strstr(p, "FFE1") && strstr(p, "ABCD") > strstr(p, "FFE1"));
    free(p);
    p = cn_dongle_pick(NULL, NULL, "nonsense");
    CHECK(p && !strcmp(p, "[]"));
    free(p);
    free(known);

    simelm *s;
    host_platform *h;
    simcar_cfg vw = {.stored_dtcs = "P0299"};
    for (int how = 0; how < 6; how++) {
        simcar_cfg bmw = {.bmw = true, .vin = "WBA4B3C50GG123456"}, old = {.no_uds = true, .vin = "1D4GP00R55B112345"}, ext = {.ext_ids = true, .vin = "1HGCM82633A004352"};
        simelm_cfg good = {.latency_ms = 50}, poor = {.latency_ms = 80, .no_cea = true, .no_fc = true, .no_count = true, .no_volt = true, .keep_spaces = true, .id = "ELM327 v2.1"},
                   legacy = {.latency_ms = 50, .legacy = CN_ELM_J1850_VPW};
        simelm_cfg ec = how == 1 ? poor : how == 3 ? legacy : good;
        char *r = test_dongle(ec, how == 2 ? &bmw : how == 3 ? &old : how == 5 ? &ext : &vw, how != 4, true, &s, &h);
        cJSON *d = cJSON_Parse(r);
        CHECK(d != NULL);
        const cJSON *car = cJSON_GetObjectItem(d, "car"), *dg = cJSON_GetObjectItem(d, "dongle");
        CHECK(!strcmp(cJSON_GetObjectItem(d, "verdict")->valuestring, how == 1 ? "good" : "full"));
        CHECK(!strcmp(cJSON_GetObjectItem(dg, "id")->valuestring, how == 1 ? "ELM327 v2.1" : "ELM327 v1.5"));
        CHECK(cJSON_IsNull(car) == (how == 4));
        if (how != 4) {
            CHECK(cJSON_GetObjectItem(car, "protocol")->valueint == (how == 3 ? CN_ELM_J1850_VPW : how == 5 ? 7 : 6));
            CHECK(cJSON_IsTrue(cJSON_GetObjectItem(car, "counts_replies")) == (how != 1));
            CHECK(cJSON_IsTrue(cJSON_GetObjectItem(car, "bmw_addressing")) == (how == 2));
            CHECK(cJSON_IsTrue(cJSON_GetObjectItem(car, "long_answers")));
            const char *vin = cJSON_GetObjectItem(car, "vin")->valuestring;
            CHECK(strlen(vin) == 17 && !strcmp(vin + 11, "******") && vin[0] != '*');
        }
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(d, "talk")) > 50);
        /* the VIN's end is in there neither as text nor as the digits it came in, with or without spaces */
        static const char *const ends[] = {"012345", "3132333435", "31 32 33 34 35", "123456", "3233343536", "32 33 34 35 36", "004352", "3034333532", "112345"};
        for (size_t i = 0; i < sizeof(ends) / sizeof(ends[0]); i++) CHECK(!strstr(r, ends[i]));
        CHECK(!simelm_sent(s, 0x04) && !simelm_sent(s, 0x2E) && !simelm_sent(s, 0x10) && !simelm_sent(s, 0x3E));
        cJSON_Delete(d);
        free(r);
        simcar *c = h->car;
        simelm_free(s);
        host_platform_free(h);
        simcar_free(c);
    }
    /* no ignition: it says so */
    simelm_cfg good = {.latency_ms = 20};
    char *r = test_dongle(good, &vw, true, false, &s, &h);
    CHECK(strstr(r, "was the ignition on?") && strstr(r, "\"car\":null"));
    free(r);
    simcar *c = h->car;
    /* and a connection that goes away in the middle ends the test with a report */
    cn_serial io = simelm_serial(s);
    cn_dongle_test *t = cn_dongle_test_new(&io, NULL, NULL, true);
    for (int i = 0; i < 20; i++) cn_dongle_test_step(t);
    simelm_unplug(s, true);
    int more = 0;
    while (cn_dongle_test_step(t)) more++;
    r = cn_dongle_test_report(t);
    CHECK(more <= 1 && strstr(r, "\"verdict\":\"lost\"") && strstr(r, "\"connection\":null"));
    free(r);
    cn_dongle_test_free(t);
    simelm_free(s);
    host_platform_free(h);
    simcar_free(c);
}

/* ───── the phone link ───── */

typedef struct {
    cn_link *l;
    uint8_t buf[70000];
    size_t len, want;
    char kind;
    int msgs;
    bool answer_relay; /* play the phone: answer 'H' with a canned Glovebox reply */
    char last_relay_url[200];
} fake_phone;

/* The device sends pieces; the fake phone puts messages back together. */
static int phone_rx(void *ctx, const uint8_t *d, int n)
{
    fake_phone *ph = ctx;
    if (d[0] & 0x80) ph->len = 0, ph->want = 0;
    for (int i = 1; i < n; i++) ph->buf[ph->len++] = d[i];
    if (ph->len >= 5) {
        ph->want = ((size_t)ph->buf[1] << 24) | ((size_t)ph->buf[2] << 16) | ((size_t)ph->buf[3] << 8) | ph->buf[4];
        if (ph->len == ph->want + 5) {
            ph->kind = (char)ph->buf[0];
            ph->buf[ph->len] = 0;
            ph->msgs++;
            if (ph->kind == 'H' && ph->answer_relay) {
                char *url = (char *)ph->buf + 5;
                url = strchr(url, '\n') + 1;
                size_t ul = strcspn(url, "\n");
                memcpy(ph->last_relay_url, url, ul < 199 ? ul : 199);
                ph->last_relay_url[ul < 199 ? ul : 199] = 0;
                const char *reply = "200\n1795500000\n\n\n{\"ok\":true,\"via\":\"phone\"}";
                uint8_t msg[256];
                size_t rl = strlen(reply);
                msg[0] = 0x80;
                msg[1] = 'h';
                msg[2] = 0; msg[3] = 0; msg[4] = (uint8_t)(rl >> 8); msg[5] = (uint8_t)rl;
                memcpy(msg + 6, reply, rl);
                /* in two pieces, as a small MTU would */
                cn_link_feed(ph->l, msg, 20);
                uint8_t rest[256];
                rest[0] = 0;
                memcpy(rest + 1, msg + 20, rl + 6 - 20);
                cn_link_feed(ph->l, rest, (int)(rl + 6 - 20 + 1));
            }
        }
    }
    return 0;
}

/* Sends one message from the phone in small pieces. */
static void phone_send(cn_link *l, char kind, const char *payload, size_t len)
{
    uint8_t msg[4096];
    msg[0] = (uint8_t)kind;
    msg[1] = (uint8_t)(len >> 24); msg[2] = (uint8_t)(len >> 16); msg[3] = (uint8_t)(len >> 8); msg[4] = (uint8_t)len;
    memcpy(msg + 5, payload, len);
    for (size_t off = 0; off < len + 5; off += 17) {
        uint8_t piece[18];
        size_t n = len + 5 - off < 17 ? len + 5 - off : 17;
        piece[0] = off == 0 ? 0x80 : 0;
        memcpy(piece + 1, msg + off, n);
        cn_link_feed(l, piece, (int)n + 1);
    }
}

static void test_link(void)
{
    g_test = "phone link over Bluetooth";
    simcar_cfg cfg = {.stored_dtcs = "P0301", .mil = true};
    rig r;
    rig_start(&r, "link", &cfg, 12, true);
    CHECK(strlen(r.e->link_code) == 6);
    static fake_phone ph;
    memset(&ph, 0, sizeof(ph));
    cn_link l;
    cn_link_init(&l, r.e, phone_rx, &ph);
    ph.l = &l;
    cn_link_connected(&l, 23);

    /* nothing but pairing before the phone signs in */
    phone_send(&l, 'A', "GET\n/api/status\n\n\n", 19);
    CHECK(ph.kind == 'p' && strstr((char *)ph.buf + 5, "no "));
    /* a wrong code, five times, then even the right one waits a minute */
    for (int i = 0; i < 5; i++) phone_send(&l, 'P', "code 000000\nabcdefabcdefabcdef12", 32);
    CHECK(strstr((char *)ph.buf + 5, "no wrong pairing code") != NULL);
    char pair[80];
    snprintf(pair, sizeof pair, "code %s\nabcdefabcdefabcdef12", r.e->link_code);
    phone_send(&l, 'P', pair, strlen(pair));
    CHECK(strstr((char *)ph.buf + 5, "too many") != NULL);
    l.code_fail_ms -= 61000;
    phone_send(&l, 'P', pair, strlen(pair));
    CHECK(!strncmp((char *)ph.buf + 5, "ok ", 3) && l.authed);
    CHECK(cn_link_phone_count(r.e) == 1);

    /* the API, its reply split across many small pieces */
    phone_send(&l, 'A', "GET\n/api/status\n\n\n", 19);
    CHECK(ph.kind == 'a' && !strncmp((char *)ph.buf + 5, "200\napplication/json\n\n{", 23));

    /* a second connection signs in with the key the phone was given */
    cn_link_disconnected(&l, 0);
    cn_link_connected(&l, 185);
    phone_send(&l, 'P', "key abcdefabcdefabcdef12", 24);
    CHECK(l.authed);
    phone_send(&l, 'P', "key abcdefabcdefabcdef99", 24);
    CHECK(!l.authed);
    phone_send(&l, 'P', "key abcdefabcdefabcdef12", 24);

    /* a finding that turns critical during a drive is pushed to the phone, once */
    bool was_active = r.e->trip.active;
    char was_id[sizeof r.e->trip.id];
    memcpy(was_id, r.e->trip.id, sizeof was_id);
    int was_status = r.e->profile->monitors[0].status;
    r.e->trip.active = true;
    snprintf(r.e->trip.id, sizeof r.e->trip.id, "%s", "T-alert");
    r.e->profile->monitors[0].status = CN_SEV_CRITICAL;
    ph.kind = 0;
    cn_link_poll(&l);
    CHECK(ph.kind == 'N' && strstr((char *)ph.buf + 5, r.e->profile->monitors[0].id) && strstr((char *)ph.buf + 5, "\"trip\":\"T-alert\""));
    ph.kind = 0;
    cn_link_poll(&l);
    CHECK(ph.kind == 0);
    snprintf(r.e->trip.id, sizeof r.e->trip.id, "%s", "T-next"); /* a new drive alerts again */
    cn_link_poll(&l);
    CHECK(ph.kind == 'N');
    r.e->profile->monitors[0].status = was_status;
    r.e->trip.active = was_active;
    memcpy(r.e->trip.id, was_id, sizeof was_id);

    /* the device's uploads go through the phone */
    ph.answer_relay = true;
    cn_http_req hr = {.method = "POST", .url = "http://glovebox.local/api/canary/checkin?vehicleId=1", .api_key = "k",
                      .content_type = "application/json", .body = "{}", .body_len = 2, .timeout_ms = 1000};
    cn_http_resp hresp;
    CHECK(cn_link_can_relay(&l));
    CHECK(cn_link_http(&l, &hr, &hresp) == 0 && hresp.status == 200 && hresp.server_time == 1795500000 && hresp.body && strstr(hresp.body, "phone"));
    CHECK(!strcmp(ph.last_relay_url, hr.url));
    free(hresp.body);

    /* clearing codes: only from the phone app, only with the engine off, only once confirmed */
    cn_api_req web = {.method = "POST", .path = "/api/codes/clear", .body = "{\"confirm\":\"clear\"}", .body_len = 19};
    cn_api_resp resp;
    memset(&resp, 0, sizeof resp);
    CHECK(cn_api_handle(r.e, &web, &resp) && resp.status == 403);
    cn_buf_free(&resp.body);
    unsigned clears = simcar_clears(r.car);
    phone_send(&l, 'A', "POST\n/api/codes/clear\n\n\n{}", 27);
    CHECK(strstr((char *)ph.buf + 5, "400\n") == (char *)ph.buf + 5);
    r.e->vs = CN_VS_RUN;
    phone_send(&l, 'A', "POST\n/api/codes/clear\n\n\n{\"confirm\":\"clear\"}", 44);
    CHECK(strstr((char *)ph.buf + 5, "409\n") == (char *)ph.buf + 5);
    CHECK(simcar_clears(r.car) == clears);
    rig_stop(&r);
    cn_link_free(&l);

    /* first-time setup: the first phone pairs without the code, soon after start-up only */
    simcar_cfg c3 = {.stored_dtcs = ""};
    rig_start(&r, "link-setup", &c3, 12, true);
    cn_link_init(&l, r.e, phone_rx, &ph);
    ph.l = &l;
    cn_link_connected(&l, 185);
    phone_send(&l, 'P', "setup\nshort", 11);
    CHECK(!l.authed && strstr((char *)ph.buf + 5, "bad key"));
    phone_send(&l, 'P', "setup\nfirstphonefirstphone1", 27);
    CHECK(l.authed && cn_link_phone_count(r.e) == 1);
    cn_link_disconnected(&l, 0);
    cn_link_connected(&l, 185);
    phone_send(&l, 'P', "setup\nsecondphonesecondph2", 27);
    CHECK(!l.authed && strstr((char *)ph.buf + 5, "already paired") && strstr((char *)ph.buf + 5, "code"));
    phone_send(&l, 'P', "key firstphonefirstphone1", 25);
    CHECK(l.authed);
    {
        cn_api_req q = {.method = "GET", .path = "/api/link"};
        cn_api_resp a;
        memset(&a, 0, sizeof a);
        CHECK(cn_api_handle(r.e, &q, &a) && a.status == 200 && strstr(a.body.p, "\"open_setup\":false"));
        cn_buf_free(&a.body);
    }
    /* phones forgotten on purpose: no pairing without the code until the next start */
    cn_link_forget_phones(r.e);
    cn_link_disconnected(&l, 0);
    cn_link_connected(&l, 185);
    phone_send(&l, 'P', "setup\nlatephonelatephone3", 26);
    CHECK(!l.authed && strstr((char *)ph.buf + 5, "just forgotten") && cn_link_phone_count(r.e) == 0);
    /* but no time limit otherwise: an owner who opens the app an hour into a drive pairs just the same */
    r.e->phones_forgotten = false;
    rig_run(&r, 65 * 60, false);
    phone_send(&l, 'P', "setup\nlatephonelatephone3", 26);
    CHECK(l.authed && cn_link_phone_count(r.e) == 1);
    rig_stop(&r);
    cn_link_free(&l);

    /* with the ignition on and the engine stopped, the car clears them */
    simcar_cfg c2 = {.stored_dtcs = "P0301", .mil = true};
    rig_start(&r, "link-clear", &c2, 12, true);
    simcar_seg koeo[] = {{15, -1, 0, false}, {900, 0, 0, true}};
    simcar_script(r.car, koeo, 2, false);
    rig_run(&r, 20, false);
    r.e->wake_request = true;
    rig_run(&r, 60, false);
    CHECK(r.e->vs == CN_VS_KOEO);
    cn_api_req app = {.method = "POST", .path = "/api/codes/clear", .body = "{\"confirm\":\"clear\"}", .body_len = 19, .phone_app = true};
    memset(&resp, 0, sizeof resp);
    CHECK(cn_api_handle(r.e, &app, &resp) && resp.status == 200 && resp.body.p && strstr(resp.body.p, "P0301"));
    cn_buf_free(&resp.body);
    CHECK(simcar_clears(r.car) == 1 && r.e->codes_cleared_wall > 0);
    r.e->last_ui_ms = r.h->vt_ms;
    rig_run(&r, 90, false);
    int stored = 0;
    for (int i = 0; i < r.e->ndtcs; i++) stored += r.e->dtcs[i].kind == CN_DTC_STORED;
    CHECK(stored == 0);
    /* a new pairing code forgets every phone, and is refused from the phone itself */
    cn_api_req fromapp = {.method = "POST", .path = "/api/link/new-code", .phone_app = true};
    memset(&resp, 0, sizeof resp);
    CHECK(!cn_api_handle(r.e, &fromapp, &resp) || resp.status == 404);
    cn_buf_free(&resp.body);
    rig_stop(&r);
}

/* ───────────── a phone collects the drives (outbox.c, protocol 2) ───────────── */

static int g_qid;

/* One numbered request from the fake phone; its reply's status, with the body in *body. */
static int ask(cn_link *l, fake_phone *ph, const char *method, const char *path, const char *query, const char *payload, const char **body, size_t *len)
{
    char req[3000];
    int n = snprintf(req, sizeof(req), "%d\n%s\n%s\n%s\n\n%s", ++g_qid, method, path, query ? query : "", payload ? payload : "");
    ph->kind = 0;
    phone_send(l, 'Q', req, (size_t)n);
    if (ph->kind != 'q') return -1;
    char *p = (char *)ph->buf + 5;
    if (atoi(p) != g_qid) return -2;
    p = strchr(p, '\n') + 1;
    int status = atoi(p);
    p = strstr(p, "\n\n") + 2;
    if (body) *body = p;
    if (len) *len = ph->want + 5 - (size_t)(p - (char *)ph->buf);
    return status;
}

static cJSON *outbox(cn_link *l, fake_phone *ph)
{
    const char *b = NULL;
    return ask(l, ph, "GET", "/api/outbox", NULL, NULL, &b, NULL) == 200 ? cJSON_Parse(b) : NULL;
}

static const char *str_of(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : "";
}

static long num_of(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? (long)v->valuedouble : -1;
}

/* Fetches from where *got stands to the drive's size, the way the app does. */
static bool fetch_drive(cn_link *l, fake_phone *ph, const char *id, long size, cn_buf *got)
{
    while ((long)got->len < size) {
        char q[120];
        snprintf(q, sizeof(q), "id=%s&from=%zu&max=16384", id, got->len);
        const char *b;
        size_t n = 0;
        if (ask(l, ph, "GET", "/api/outbox/file", q, NULL, &b, &n) != 200 || n == 0) return false;
        cn_buf_put(got, b, n);
    }
    return true;
}

static void test_collecting(void)
{
    g_test = "a phone collects the drives";
    static fake_phone ph;
    memset(&ph, 0, sizeof(ph));
    rig r;
    simcar_cfg cfg = {.stored_dtcs = ""};
    rig_start(&r, "collect", &cfg, 14, false); /* nothing about a server is set up on the device */
    cn_link l;
    cn_link_init(&l, r.e, phone_rx, &ph);
    ph.l = &l;
    cn_link_connected(&l, 247);
    phone_send(&l, 'P', "setup\nphonekeyphonekey01", 25);
    CHECK(l.authed && !l.v2 && cn_link_can_relay(&l));
    const char *b = NULL;
    size_t n = 0;
    CHECK(ask(&l, &ph, "POST", "/api/link/hello", NULL, "{\"phone\":\"Pixel\",\"app\":\"0.12.0\",\"os\":\"android\",\"courier\":true}", &b, &n) == 200);
    CHECK(strstr(b, "\"courier\"") && strstr(b, "\"v\":2") && l.v2 && l.courier && r.e->outbox.phones == 1 && r.e->outbox.wanted);
    CHECK(!cn_link_can_relay(&l)); /* a phone that collects makes no uploads for the device */

    /* while driving: the recording is on offer as it grows, and the phone is told when there is more */
    ph.kind = 0;
    cn_link_poll(&l);
    CHECK(ph.kind == 'E' && strstr((char *)ph.buf + 5, "\"ev\":\"changed\""));
    ph.kind = 0;
    cn_link_poll(&l);
    CHECK(ph.kind == 0); /* once */
    int64_t ui = r.e->last_ui_ms;
    rig_run(&r, 8 * 60, false);
    cJSON *o = outbox(&l, &ph), *d = cJSON_GetArrayItem(cJSON_GetObjectItem(o, "drives"), 0);
    CHECK(d && !strcmp(str_of(d, "state"), "recording") && num_of(d, "size") > 4000 && cJSON_IsFalse(cJSON_GetObjectItem(d, "final")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(o, "driving")) && !strcmp(str_of(o, "vin"), r.e->vin));
    char id[40];
    cn_strlcpy(id, str_of(d, "id"), sizeof(id));
    cn_buf got;
    cn_buf_init(&got);
    CHECK(fetch_drive(&l, &ph, id, num_of(d, "size"), &got));
    long early = (long)got.len;
    cJSON_Delete(o);
    CHECK(r.e->last_ui_ms == ui); /* none of this is someone looking at the page */
    cn_link_poll(&l);

    /* the drive ends: the rest is there within a moment, and all of it adds up */
    ph.kind = 0;
    for (double t = 9 * 60; r.e->ntrips < 1 && t < 40 * 60; t += 5) rig_run(&r, t, false);
    rig_run(&r, r.h->vt_ms / 1000.0 + 4, false);
    cn_link_poll(&l);
    CHECK(ph.kind == 'E');
    o = outbox(&l, &ph);
    d = cJSON_GetArrayItem(cJSON_GetObjectItem(o, "drives"), 0);
    CHECK(d && !strcmp(str_of(d, "id"), id) && !strcmp(str_of(d, "state"), "ready") && cJSON_IsTrue(cJSON_GetObjectItem(d, "final")));
    CHECK(num_of(d, "size") > early && fetch_drive(&l, &ph, id, num_of(d, "size"), &got));
    CHECK(strtoul(str_of(d, "crc"), NULL, 16) == cn_crc32(0, got.p, got.len));
    char *raw = cn_trip_path(r.e, id, "cnl");
    size_t rawlen = 0;
    char *rawb = cn_read_file(raw, &rawlen);
    CHECK(rawb && num_of(d, "raw") == (long)rawlen && strtoul(str_of(d, "rawcrc"), NULL, 16) == cn_crc32(0, rawb, rawlen));
    free(rawb);
    free(raw);
    /* who is copying it is said for a while, so a second phone takes another one */
    {
        char q[96];
        snprintf(q, sizeof(q), "id=%s&from=0&max=1000&by=Anna%%27s%%20iPhone", id);
        CHECK(ask(&l, &ph, "GET", "/api/outbox/file", q, NULL, &b, &n) == 200);
        cJSON *o2 = outbox(&l, &ph);
        CHECK(!strcmp(str_of(cJSON_GetArrayItem(cJSON_GetObjectItem(o2, "drives"), 0), "copying_by"), "Anna's iPhone"));
        cJSON_Delete(o2);
        rig_run(&r, r.h->vt_ms / 1000.0 + 20, false);
        o2 = outbox(&l, &ph);
        CHECK(!cJSON_HasObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(o2, "drives"), 0), "copying_by"));
        cJSON_Delete(o2);
    }
    /* the same bytes as packing it in one go */
    {
        char *path = cn_trip_path(r.e, id, "cnl");
        CHECK(cn_pack_recording(path, "/tmp/canary-pack-test-whole.cnz", NULL, NULL, NULL, NULL));
        size_t wl = 0;
        char *w = cn_read_file("/tmp/canary-pack-test-whole.cnz", &wl);
        CHECK(w && wl == got.len && !memcmp(w, got.p, wl));
        free(w);
        free(path);
        remove("/tmp/canary-pack-test-whole.cnz");
    }
    cJSON_Delete(o);
    cn_buf_free(&got);

    /* the phone has it: still kept here, no longer waiting, also after a restart */
    char ackj[160];
    CHECK(cn_outbox_waiting(r.e) == 1);
    snprintf(ackj, sizeof(ackj), "{\"by\":\"Pixel\",\"drives\":[{\"id\":\"%s\",\"state\":\"held\"},{\"id\":\"nope\",\"state\":\"held\"}]}", id);
    CHECK(ask(&l, &ph, "POST", "/api/outbox/ack", NULL, ackj, &b, &n) == 200 && strstr(b, "\"waiting\":0"));
    cn_trips_scan(r.e);
    CHECK(r.e->ntrips == 1 && r.e->trips[0].held_at > 0 && !strcmp(r.e->trips[0].held_by, "Pixel") && cn_outbox_waiting(r.e) == 0);
    cn_outbox_step(r.e); /* finds the packed copy from before */
    o = outbox(&l, &ph);
    d = cJSON_GetArrayItem(cJSON_GetObjectItem(o, "drives"), 0);
    CHECK(d && !strcmp(str_of(d, "held_by"), "Pixel") && !strcmp(str_of(d, "state"), "ready")); /* and offered: another phone may take it */
    cJSON_Delete(o);
    /* a phone that never delivered: offered as waiting again after a week */
    r.e->trips[0].held_at -= 8 * 86400;
    CHECK(cn_outbox_waiting(r.e) == 1);
    /* delivered: done with it */
    snprintf(ackj, sizeof(ackj), "{\"by\":\"Pixel\",\"drives\":[{\"id\":\"%s\",\"state\":\"delivered\"}]}", id);
    CHECK(ask(&l, &ph, "POST", "/api/outbox/ack", NULL, ackj, &b, &n) == 200 && r.e->trips[0].uploaded_at > 0);
    o = outbox(&l, &ph);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(o, "drives")) == 0);
    cJSON_Delete(o);
    CHECK(ask(&l, &ph, "POST", "/api/outbox/ack", NULL, "{}", &b, &n) == 400);
    CHECK(ask(&l, &ph, "GET", "/api/outbox/file", "id=nope", NULL, &b, &n) == 404);
    CHECK(ask(&l, &ph, "GET", "/api/checkin", NULL, NULL, &b, &n) == 200 && strstr(b, "\"odometer_km\"") && strstr(b, "\"device\":\"canary-test01\""));
    CHECK(ask(&l, &ph, "GET", "/api/link", NULL, NULL, &b, &n) == 200 && strstr(b, "\"phone\":\"Pixel\"") && strstr(b, "\"stage\":3"));

    /* a drive nobody has yet keeps the device awake while a phone is collecting, but not for ever */
    r.e->trips[0].uploaded_at = 0;
    r.e->trips[0].held_at = 0;
    rig_run(&r, r.h->vt_ms / 1000.0 + 60, false);
    r.e->vs = CN_VS_OFF;
    char why[48];
    int64_t vt = r.h->vt_ms;
    r.e->off_since_ms = vt - 400 * 1000;
    r.e->last_ui_ms = -1000000;
    r.e->vbat = 12.5f;
    CHECK(!cn_power_can_sleep(r.e, why, sizeof(why)) && strstr(why, "phone is collecting"));
    r.e->off_since_ms = vt - 25 * 60 * 1000;
    CHECK(cn_power_can_sleep(r.e, why, sizeof(why)));
    cn_link_disconnected(&l, 0x08);
    CHECK(r.e->outbox.phones == 0 && r.e->link.connects == 1 && r.e->link.s[0].reason == 0x08);
    rig_stop(&r);
    cn_link_free(&l);

    g_test = "old apps and old firmware's notes";
    rig_start(&r, "collect-old", &cfg, 14, true);
    r.gb.packs = false;
    cn_link_init(&l, r.e, phone_rx, &ph);
    ph.l = &l;
    cn_link_connected(&l, 185);
    phone_send(&l, 'P', "setup\nphonekeyphonekey01", 25);
    CHECK(l.authed && cn_link_can_relay(&l)); /* an app that says no hello still makes the uploads */
    ph.kind = 0;
    cn_link_poll(&l);
    CHECK(ph.kind == 0); /* and hears nothing it would not understand */
    phone_send(&l, 'Q', "junk\nGET\n/api/status\n\n\n", 24); /* no number: not answered */
    CHECK(ph.kind == 0);
    for (double t = 9 * 60; r.e->ntrips < 1 && t < 40 * 60; t += 5) rig_run(&r, t, false);
    CHECK(r.e->ntrips == 1 && !r.e->outbox.wanted && !cn_outbox_packed(r.e, r.e->trips[0].id, NULL)); /* nobody to pack for */
    /* a packed copy made by firmware 0.7, whose note has only the recording's own figures */
    {
        char *src = cn_trip_path(r.e, r.e->trips[0].id, "cnl"), *z = cn_trip_path(r.e, r.e->trips[0].id, "cnz"), *note = cn_trip_path(r.e, r.e->trips[0].id, "cns");
        uint32_t crc = 0;
        long size = 0;
        CHECK(cn_pack_recording(src, z, &crc, &size, NULL, NULL));
        char line[40];
        int k = snprintf(line, sizeof(line), "%ld %08lx\n", size, (unsigned long)crc);
        cn_write_file(note, line, (size_t)k);
        cn_trip_info ti;
        size_t zl = 0;
        char *zb = cn_read_file(z, &zl);
        CHECK(cn_outbox_packed(r.e, r.e->trips[0].id, &ti) && ti.z_size == zl && ti.z_crc == cn_crc32(0, zb, zl) && ti.raw_crc == crc);
        free(zb);
        free(src);
        free(z);
        free(note);
    }
    rig_stop(&r);
    cn_link_free(&l);
}

/* ───────────── one phone at a time (link.c) ───────────── */

typedef struct {
    cn_link l;
    fake_phone ph;
} phone_t;

static void phone_up(phone_t *p, cn_engine *e, const char *key, bool first)
{
    memset(&p->ph, 0, sizeof(p->ph));
    cn_link_init(&p->l, e, phone_rx, &p->ph);
    p->ph.l = &p->l;
    cn_link_connected(&p->l, 247);
    char msg[80];
    if (first) snprintf(msg, sizeof(msg), "code %s\n%s", e->link_code, key);
    else snprintf(msg, sizeof(msg), "key %s", key);
    phone_send(&p->l, 'P', msg, strlen(msg));
}

/* Its hello; the answer's "seat". Free with cJSON_Delete(*doc). */
static cJSON *say_hello(phone_t *p, const char *name, bool take, cJSON **doc)
{
    char body[200];
    const char *b = NULL;
    snprintf(body, sizeof(body), "{\"phone\":\"%s\",\"app\":\"0.14.0\",\"os\":\"android\",\"courier\":true%s}", name, take ? ",\"take\":true" : "");
    *doc = ask(&p->l, &p->ph, "POST", "/api/link/hello", NULL, body, &b, NULL) == 200 ? cJSON_Parse(b) : NULL;
    return cJSON_GetObjectItem(*doc, "seat");
}

static void wait_ms(rig *r, int ms) { r->h->vt_ms += ms; }

static void test_one_phone(void)
{
    g_test = "one phone at a time";
    rig r;
    simcar_cfg cfg = {.stored_dtcs = ""};
    rig_start(&r, "seat", &cfg, 14, false);
    static phone_t a, b, c;
    cJSON *doc, *seat;
    const char *body = NULL;

    /* the first to connect has it */
    phone_up(&a, r.e, "aaaaaaaaaaaaaaaaaaaa", true);
    seat = say_hello(&a, "Pixel 1a2b", false, &doc);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(seat, "yours")) && cn_seat_taken(r.e) && r.e->outbox.phones == 1);
    CHECK(strstr((char *)a.ph.buf + 5, "\"one-phone\""));
    cJSON_Delete(doc);

    /* the second is told who has it, gets nothing else, and is hung up on if it stays */
    phone_up(&b, r.e, "bbbbbbbbbbbbbbbbbbbb", true);
    CHECK(b.l.authed && !cn_link_can_relay(&b.l));
    seat = say_hello(&b, "iPhone 3c4d", false, &doc);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(seat, "yours")) && !strcmp(str_of(seat, "phone"), "Pixel 1a2b") && cJSON_IsTrue(cJSON_GetObjectItem(seat, "here")) &&
          num_of(seat, "wait_s") == 120);
    cJSON_Delete(doc);
    CHECK(r.e->outbox.phones == 1 && !b.l.courier && !strcmp(r.e->outbox.phone, "Pixel 1a2b"));
    CHECK(ask(&b.l, &b.ph, "GET", "/api/outbox", NULL, NULL, &body, NULL) == 423 && strstr(body, "\"code\":\"taken\"") && strstr(body, "Pixel 1a2b"));
    CHECK(ask(&b.l, &b.ph, "GET", "/api/status", NULL, NULL, &body, NULL) == 423);
    CHECK(ask(&a.l, &a.ph, "GET", "/api/outbox", NULL, NULL, &body, NULL) == 200);
    CHECK(!cn_link_unwanted(&b.l) && !cn_link_unwanted(&a.l));
    cn_link_poll(&b.l);
    CHECK(b.ph.kind == 'E' && strstr((char *)b.ph.buf + 5, "{\"ev\":\"bye\",\"why\":\"taken\",\"by\":\"Pixel 1a2b\"}"));
    b.ph.kind = 0;
    cn_link_poll(&b.l);
    CHECK(b.ph.kind == 0); /* once */
    wait_ms(&r, 3100);
    CHECK(cn_link_unwanted(&b.l) && !cn_link_unwanted(&a.l));
    cn_link_disconnected(&b.l, 0x16);

    /* what the page and a report say about it */
    {
        cn_api_req q = {.method = "GET", .path = "/api/link"};
        cn_api_resp resp;
        memset(&resp, 0, sizeof resp);
        CHECK(cn_api_handle(r.e, &q, &resp) && strstr(resp.body.p, "\"seat\":{\"taken\":true,\"phone\":\"Pixel 1a2b\",\"connected\":true") && strstr(resp.body.p, "\"turned_away\":1"));
        cn_buf_free(&resp.body);
    }

    /* the first one drops out: its place is kept for a minute, and it finds it again */
    cn_link_disconnected(&a.l, 0x08);
    phone_up(&b, r.e, "bbbbbbbbbbbbbbbbbbbb", false);
    wait_ms(&r, 20000);
    seat = say_hello(&b, "iPhone 3c4d", false, &doc);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(seat, "yours")) && cJSON_IsFalse(cJSON_GetObjectItem(seat, "here")) && num_of(seat, "wait_s") <= 40 && num_of(seat, "wait_s") >= 39);
    cJSON_Delete(doc);
    cn_link_disconnected(&b.l, 0x13);
    phone_up(&a, r.e, "aaaaaaaaaaaaaaaaaaaa", false);
    seat = say_hello(&a, "Pixel 1a2b", false, &doc);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(seat, "yours")) && r.e->seat.changes == 0);
    cJSON_Delete(doc);

    /* gone for more than a minute: the other one steps in, and the first is the one turned away now */
    cn_link_disconnected(&a.l, 0x08);
    wait_ms(&r, 61000);
    phone_up(&b, r.e, "bbbbbbbbbbbbbbbbbbbb", false);
    seat = say_hello(&b, "iPhone 3c4d", false, &doc);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(seat, "yours")) && r.e->seat.changes == 1);
    cJSON_Delete(doc);
    phone_up(&a, r.e, "aaaaaaaaaaaaaaaaaaaa", false);
    seat = say_hello(&a, "Pixel 1a2b", false, &doc);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItem(seat, "yours")) && !strcmp(str_of(seat, "phone"), "iPhone 3c4d"));
    cJSON_Delete(doc);

    /* "Use this phone instead": it changes hands at once, and the other one is told by whom */
    seat = say_hello(&a, "Pixel 1a2b", true, &doc);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(seat, "yours")) && r.e->seat.changes == 2);
    cJSON_Delete(doc);
    CHECK(ask(&b.l, &b.ph, "GET", "/api/outbox", NULL, NULL, &body, NULL) == 423);
    b.ph.kind = 0;
    cn_link_poll(&b.l);
    CHECK(b.ph.kind == 'E' && strstr((char *)b.ph.buf + 5, "\"why\":\"taken\",\"by\":\"Pixel 1a2b\""));
    wait_ms(&r, 3100);
    CHECK(cn_link_unwanted(&b.l) && !cn_link_unwanted(&a.l) && r.e->outbox.phones == 1);
    CHECK(ask(&a.l, &a.ph, "GET", "/api/outbox", NULL, NULL, &body, NULL) == 200);
    cn_link_disconnected(&b.l, 0x16);
    CHECK(r.e->outbox.phones == 1);

    /* it lets go on purpose: nobody has to wait a minute */
    CHECK(ask(&a.l, &a.ph, "POST", "/api/link/leave", NULL, NULL, &body, NULL) == 200 && !cn_seat_taken(r.e) && r.e->outbox.phones == 0);
    phone_up(&b, r.e, "bbbbbbbbbbbbbbbbbbbb", false);
    seat = say_hello(&b, "iPhone 3c4d", false, &doc);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(seat, "yours")));
    cJSON_Delete(doc);
    cn_link_disconnected(&a.l, 0x13);

    /* the same phone on a new connection while the old one is not noticed as gone: no "taken" for itself */
    phone_up(&c, r.e, "bbbbbbbbbbbbbbbbbbbb", false);
    seat = say_hello(&c, "iPhone 3c4d", false, &doc);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(seat, "yours")) && r.e->seat.link == &c.l);
    cJSON_Delete(doc);
    b.ph.kind = 0;
    cn_link_poll(&b.l);
    CHECK(b.ph.kind == 0 && r.e->outbox.phones == 1);
    wait_ms(&r, 3100);
    CHECK(cn_link_unwanted(&b.l));
    cn_link_disconnected(&b.l, 0x08);
    CHECK(r.e->seat.link == &c.l && r.e->outbox.phones == 1);
    cn_link_disconnected(&c.l, 0x13);
    wait_ms(&r, 61000);

    /* apps from before protocol 2 say no hello: the first one signed in makes the uploads, the other gets nothing */
    phone_up(&a, r.e, "aaaaaaaaaaaaaaaaaaaa", false);
    phone_up(&b, r.e, "bbbbbbbbbbbbbbbbbbbb", false);
    CHECK(cn_link_can_relay(&a.l) && !cn_link_can_relay(&b.l));
    phone_send(&b.l, 'A', "GET\n/api/status\n\n\n", 19);
    CHECK(b.ph.kind == 'a' && !strncmp((char *)b.ph.buf + 5, "423\n", 4));
    phone_send(&a.l, 'A', "GET\n/api/status\n\n\n", 19);
    CHECK(!strncmp((char *)a.ph.buf + 5, "200\n", 4));
    wait_ms(&r, 3100);
    CHECK(cn_link_unwanted(&b.l) && !cn_link_unwanted(&a.l));
    cn_link_disconnected(&a.l, 0x13);
    cn_link_disconnected(&b.l, 0x16);

    /* phones that are forgotten keep nobody's place */
    cn_link_forget_phones(r.e);
    CHECK(!cn_seat_taken(r.e));
    r.e->phones_forgotten = false;

    /* the eight used last are remembered */
    char key[24];
    for (int i = 0; i < 9; i++) {
        snprintf(key, sizeof(key), "phonenumber%dphonenumber", i);
        phone_up(&a, r.e, key, true);
        CHECK(a.l.authed);
        cn_link_disconnected(&a.l, 0x13);
        phone_up(&a, r.e, "phonenumber0phonenumber", false); /* this one is in the car every day */
        CHECK(a.l.authed);
        cn_link_disconnected(&a.l, 0x13);
    }
    CHECK(cn_link_phone_count(r.e) == 8);
    phone_up(&a, r.e, "phonenumber1phonenumber", false);
    CHECK(!a.l.authed);
    cn_link_free(&a.l);
    cn_link_free(&b.l);
    cn_link_free(&c.l);
    rig_stop(&r);

    /* the recording says whose phone was along; the drive is that of the one that was there longest */
    rig_start(&r, "seat-drive", &cfg, 14, false);
    phone_up(&a, r.e, "aaaaaaaaaaaaaaaaaaaa", true);
    doc = NULL;
    say_hello(&a, "Pixel 1a2b", false, &doc);
    cJSON_Delete(doc);
    rig_run(&r, 3 * 60, false);
    CHECK(r.e->trip.active && !strcmp(r.e->trip.phone, "Pixel 1a2b"));
    phone_up(&b, r.e, "bbbbbbbbbbbbbbbbbbbb", true);
    say_hello(&b, "iPhone \\\"3c4d\\\"", true, &doc);
    cJSON_Delete(doc);
    for (double t = 4 * 60; r.e->ntrips < 1 && t < 40 * 60; t += 5) rig_run(&r, t, false);
    CHECK(r.e->ntrips == 1 && !strncmp(r.e->trips[0].phone, "iPhone", 6));
    char *path = cn_trip_path(r.e, r.e->trips[0].id, "cnl");
    char *log = cn_read_file(path, NULL);
    CHECK(log && strstr(log, " phone {\"name\":\"Pixel 1a2b\"}\n") && strstr(log, " phone {\"name\":\"iPhone") && strstr(log, "\"phone\":\"iPhone"));
    free(log);
    free(path);
    cn_link_free(&a.l);
    cn_link_free(&b.l);
    rig_stop(&r);

    /* CANary inside a phone app: that phone is the one, in the check-in and on the drive */
    rig_start(&r, "seat-local", &cfg, 14, false);
    char *text = cn_sync_checkin_json(r.e);
    CHECK(text && !strstr(text, "\"phone\""));
    free(text);
    cn_seat_local(r.e, "Pixel 5e6f");
    text = cn_sync_checkin_json(r.e);
    CHECK(text && strstr(text, "\"phone\":\"Pixel 5e6f\""));
    free(text);
    for (double t = 60; r.e->ntrips < 1 && t < 40 * 60; t += 5) rig_run(&r, t, false);
    CHECK(r.e->ntrips == 1 && !strcmp(r.e->trips[0].phone, "Pixel 5e6f"));
    rig_stop(&r);
}

/* ───────────── which car this is (vehicle.c) ───────────── */

static bool lost_power_yes(void *ctx) { (void)ctx; return true; }

/* One drive of so many minutes, parked until then. */
static void drive_at(simcar *car, double start_s, double minutes)
{
    simcar_seg s[] = {{start_s, -1, 0, false}, {4, 0, 0, true}, {35, 0, 0, false}, {40, 50, 0, false}, {minutes * 60 - 140, 95, 0, false},
                      {25, 0, 0, false}, {36, 0, 0, false}, {900, -1, 0, false}};
    simcar_script(car, s, 8, false);
}

/* The device is pulled out of one car and plugged into another; everything but its settings and card is gone. */
static void move_to(rig *r, const simcar_cfg *cfg, double minutes)
{
    cn_engine_destroy(r->e);
    simcar *next = simcar_create(cfg);
    drive_at(next, r->h->vt_ms / 1000.0 + 60, minutes);
    simcar_free(r->car);
    r->car = r->h->car = next;
    r->h->pf.lost_power = lost_power_yes;
    r->e = cn_engine_create(&r->h->pf, host_profile_loader, PROFILES, "canary-test01", "sim");
    r->h->pf.lost_power = NULL;
    r->h->engine = r->e;
}

/* Runs until the next drive is over. */
static void run_drive(rig *r, bool wifi)
{
    int had = r->e->ntrips;
    double from = r->h->vt_ms / 1000.0;
    for (double t = from + 60; r->e->ntrips == had && t < from + 60 * 60; t += 5) rig_run(r, t, wifi);
    rig_run(r, r->h->vt_ms / 1000.0 + 90, wifi);
}

static cJSON *checkin_doc(rig *r)
{
    char *text = cn_sync_checkin_json(r->e);
    cJSON *d = cJSON_Parse(text);
    free(text);
    return d;
}

static void test_moved(void)
{
    g_test = "moved to another car";
    static const char TIGUAN[] = "3VV2B7AX5JM012345", BMW[] = "WBA4B3C50GG123456";
    char odd[18];
    CHECK(cn_vin_ok(TIGUAN) && cn_vin_ok(BMW) && cn_vin_ok("1HGCM82633A004352"));
    CHECK(!cn_vin_ok("11111111111111111") && !cn_vin_ok("00000000000000000") && !cn_vin_ok("3VV2B7AX5JM01234") && !cn_vin_ok("3VV2B7AX5JM0123456") &&
          !cn_vin_ok("3VV2B7AX5JMO12345") && !cn_vin_ok("3vv2b7ax5jm012345") && !cn_vin_ok(""));
    rig r;
    simcar_cfg vw = {.stored_dtcs = "P0301", .mil = true, .odometer_km = 165000};
    rig_start(&r, "moved", &vw, 14, true);
    drive_at(r.car, 15, 14);
    run_drive(&r, true);
    CHECK(r.e->ntrips == 1 && !strcmp(cn_car_vin(r.e), TIGUAN) && !strcmp(r.e->trips[0].vin, TIGUAN) && !cn_car_unsure(r.e));
    CHECK(cn_car_odo_km(r.e) > 165000 && r.e->ndtcs > 0 && !strcmp(r.e->profile->id, "vw-tiguan-mk2"));
    CHECK(strstr(r.gb.last_chunk_url, "&vin=3VV2B7AX5JM012345") && strstr(r.gb.last_chunk_url, "&device=canary-test01"));
    /* what the owner set for this car */
    cn_api_req post = {.method = "POST", .path = "/api/config", .body = "{\"tuned\":true,\"glovebox\":{\"odometer_offset\":12}}"};
    cn_api_resp resp;
    memset(&resp, 0, sizeof resp);
    CHECK(cn_api_handle(r.e, &post, &resp) && resp.status == 200);
    cn_buf_free(&resp.body);
    char *support = NULL;
    size_t support_len = 0;
    {
        char path[300];
        snprintf(path, sizeof(path), "%s/support-%s-%s.json", r.h->pf.data_dir(r.h), TIGUAN, r.e->profile->hash);
        rig_run(&r, r.h->vt_ms / 1000.0 + 30, true);
        support = cn_read_file(path, &support_len);
    }

    /* into the BMW. Until its ignition comes on nobody can know, and nothing is claimed */
    simcar_cfg bmw = {.bmw = true, .vin = BMW, .odometer_km = 139500};
    move_to(&r, &bmw, 14);
    CHECK(cn_car_unsure(r.e) && !cn_car_vin(r.e)[0] && cn_car_odo_km(r.e) == 0);
    cJSON *d = checkin_doc(&r);
    CHECK(!str_of(d, "vin")[0] && cJSON_IsTrue(cJSON_GetObjectItem(d, "unsure")) && num_of(d, "odometer_km") == 0 && num_of(d, "odometer_time") == 0);
    cJSON_Delete(d);
    r.gb.vehicle_id = 7; /* the server goes by the VIN */
    run_drive(&r, true);
    CHECK(r.e->ntrips == 2 && !strcmp(cn_car_vin(r.e), BMW) && !strcmp(r.e->profile->id, "bmw-435i-f3x"));
    CHECK(!strcmp(r.e->trips[0].vin, BMW) && !strcmp(r.e->trips[1].vin, TIGUAN) && !r.e->trips[0].unsure);
    CHECK(cn_car_odo_km(r.e) > 139500 && cn_car_odo_km(r.e) < 139600);
    CHECK(r.e->trips[0].odo_start_km > 139499 && r.e->trips[0].odo_start_km < 139520 && r.e->trips[0].odo_end_km < 139600);
    CHECK(!r.e->cfg.tuned && r.e->cfg.odo_offset == 0 && !strcmp(r.e->cfg.profile, "auto"));
    CHECK(logged(r.e, "This is another car"));
    CHECK(r.e->cfg.gb_vehicle_id == 7 && !strcmp(r.e->cfg.gb_vin, BMW));
    for (int i = 0; i < r.e->ndtcs; i++) CHECK(strcmp(r.e->dtcs[i].code, "P0301") != 0); /* the Tiguan's */
    char *path = cn_trip_path(r.e, r.e->trips[0].id, "cnl");
    char *log = cn_read_file(path, NULL);
    CHECK(log && strstr(log, "#vin WBA4B3C50GG123456\n") && !strstr(log, TIGUAN) && !strstr(log, " fillup "));
    free(log);
    free(path);
    d = checkin_doc(&r);
    CHECK(!strcmp(str_of(d, "vin"), BMW) && !cJSON_GetObjectItem(d, "unsure") && num_of(d, "odometer_km") > 139500);
    cJSON_Delete(d);

    /* back in the Tiguan: its settings are back too, the number Glovebox knows it by among them */
    vw.odometer_km = 165100;
    r.gb.vehicle_id = 0;
    move_to(&r, &vw, 12);
    run_drive(&r, true);
    CHECK(!strcmp(cn_car_vin(r.e), TIGUAN) && r.e->cfg.tuned && r.e->cfg.odo_offset == 12 && r.e->cfg.gb_vehicle_id == 1 && !strcmp(r.e->cfg.gb_vin, TIGUAN));
    CHECK(r.e->profile && !strcmp(r.e->profile->id, "vw-tiguan-mk2"));

    /* an old car that gives no VIN: "not sure", never the Tiguan's */
    simcar_cfg old = {.no_uds = true, .no_vin = true, .odometer_km = 90000};
    move_to(&r, &old, 12);
    run_drive(&r, true);
    CHECK(r.e->ntrips == 4 && !r.e->trips[0].vin[0] && r.e->trips[0].unsure && cn_car_unsure(r.e) && !strcmp(r.e->profile->id, "generic-obd2"));
    CHECK(strstr(r.gb.last_chunk_url, "&vin=?"));
    d = checkin_doc(&r);
    CHECK(!str_of(d, "vin")[0] && cJSON_IsTrue(cJSON_GetObjectItem(d, "unsure")) && num_of(d, "odometer_km") == 0);
    cJSON_Delete(d);
    path = cn_trip_path(r.e, r.e->trips[0].id, "cnl");
    log = cn_read_file(path, NULL);
    CHECK(log && strstr(log, "#vin -\n") && strstr(log, "\"unsure\":true") && !strstr(log, TIGUAN));
    free(log);
    free(path);
    {
        char p2[300];
        cn_profile *vwp = cn_profile_load("vw-tiguan-mk2", host_profile_loader, PROFILES, odd, sizeof(odd));
        snprintf(p2, sizeof(p2), "%s/support-%s-%s.json", r.h->pf.data_dir(r.h), TIGUAN, vwp ? vwp->hash : "");
        cn_profile_free(vwp);
        size_t n = 0;
        char *now = cn_read_file(p2, &n);
        CHECK(support && now && n == support_len && !memcmp(now, support, n)); /* what the old car didn't answer says nothing about the Tiguan */
        free(now);
    }
    free(support);
    /* a restart (it slept) does not make it the Tiguan again */
    cn_engine_destroy(r.e);
    r.e = r.h->engine = cn_engine_create(&r.h->pf, host_profile_loader, PROFILES, "canary-test01", "sim");
    CHECK(cn_car_unsure(r.e) && !cn_car_vin(r.e)[0] && r.e->trips[0].unsure && !strcmp(r.e->trips[1].vin, TIGUAN));

    /* pulled out for a moment and put back: nothing is lost */
    vw.odometer_km = 165200;
    vw.stored_dtcs = "";
    vw.mil = false;
    move_to(&r, &vw, 12);
    run_drive(&r, true);
    CHECK(!strcmp(cn_car_vin(r.e), TIGUAN) && !cn_car_unsure(r.e) && cn_car_odo_km(r.e) > 165200 && r.e->cfg.tuned);
    move_to(&r, &vw, 12);
    rig_run(&r, r.h->vt_ms / 1000.0 + 90, true);
    CHECK(!strcmp(cn_car_vin(r.e), TIGUAN) && logged(r.e, "still in the same car") && !logged(r.e, "another car, VIN"));
    rig_stop(&r);

    /* a VIN that comes late: the drive begins without one, and says it as soon as it is known */
    simcar_cfg late = {.vin_after = 6};
    rig_start(&r, "latevin", &late, 14, true);
    drive_at(r.car, 15, 14);
    rig_run(&r, 60, false);
    CHECK(r.e->trip.active && !r.e->trip.vin[0]);
    run_drive(&r, true);
    CHECK(!strcmp(r.e->trips[0].vin, TIGUAN) && !strcmp(cn_car_vin(r.e), TIGUAN));
    int with = 0;
    for (int i = 0; i < r.e->ntrips; i++) with += !strcmp(r.e->trips[i].vin, TIGUAN);
    CHECK(with == r.e->ntrips);
    rig_stop(&r);

    /* moved, and the new car's VIN comes late: the drive so far is the new car's as well */
    rig_start(&r, "latemove", &vw, 14, true);
    drive_at(r.car, 15, 12);
    run_drive(&r, true);
    simcar_cfg other = {.vin = "WVGZZZ5NZJW000001", .vin_after = 11, .odometer_km = 50000};
    move_to(&r, &other, 14);
    run_drive(&r, true);
    CHECK(!strcmp(cn_car_vin(r.e), "WVGZZZ5NZJW000001"));
    for (int i = 0; i < r.e->ntrips - 1; i++) CHECK(!strcmp(r.e->trips[i].vin, "WVGZZZ5NZJW000001"));
    CHECK(!strcmp(r.e->trips[r.e->ntrips - 1].vin, TIGUAN) && r.e->trips[0].odo_end_km < 50100);
    rig_stop(&r);

    /* a gearbox from a scrapyard still names its first car: the engine's word counts */
    simcar_cfg box = {.tcm_vin = "WVWZZZAUZJW000001"};
    rig_start(&r, "gearbox", &box, 12, true);
    drive_at(r.car, 15, 12);
    run_drive(&r, true);
    CHECK(!strcmp(cn_car_vin(r.e), TIGUAN) && !strcmp(r.e->trips[0].vin, TIGUAN));
    /* and when the engine doesn't say it one day, the gearbox alone doesn't make it another car */
    simcar_free(r.car);
    box.no_vin = true;
    r.car = r.h->car = simcar_create(&box);
    drive_at(r.car, r.h->vt_ms / 1000.0 + 60, 12);
    run_drive(&r, true);
    CHECK(r.e->ntrips == 2 && !strcmp(r.e->trips[0].vin, TIGUAN) && !logged(r.e, "another car, VIN"));
    rig_stop(&r);

    /* LubeLogger knows the car by its number alone: another car's odometer never goes there */
    rig_start(&r, "movedll", &vw, 12, true);
    r.gb.canary_api = false;
    r.gb.latest_mi = 100;
    drive_at(r.car, 15, 12);
    run_drive(&r, true);
    CHECK(r.gb.odo_posts == 1 && !strcmp(r.e->cfg.gb_vin, TIGUAN));
    bmw.odometer_km = 239500;
    move_to(&r, &bmw, 12);
    run_drive(&r, true);
    CHECK(r.gb.odo_posts == 1 && strstr(r.e->sync.last_error, "another car"));
    post.body = "{\"glovebox\":{\"vehicle_id\":3}}";
    memset(&resp, 0, sizeof resp);
    CHECK(cn_api_handle(r.e, &post, &resp) && resp.status == 200 && !strcmp(r.e->cfg.gb_vin, BMW));
    cn_buf_free(&resp.body);
    rig_run(&r, r.h->vt_ms / 1000.0 + 120, true);
    CHECK(r.gb.odo_posts == 2);
    rig_stop(&r);
}


static void test_trace(void)
{
    g_test = "debug mode";
    rig r;
    rig_start(&r, "trace", NULL, 12, true);
    cn_api_resp a;
    cn_api_req q = {.method = "GET", .path = "/api/trace"};
    CHECK(!r.e->trace.on && !r.e->trace.ring); /* off: nothing allocated */
    cn_trace(r.e, "test", "nobody hears this");
    memset(&a, 0, sizeof a);
    CHECK(cn_api_handle(r.e, &q, &a) && a.status == 200 && strstr(a.body.p, "on=0"));
    cn_buf_free(&a.body);
    rig_run(&r, 60, false);
    char post[200];
    int64_t until = r.h->pf.wall_s(r.h) + 600;
    snprintf(post, sizeof(post), "{\"debug\":{\"on\":true,\"until\":%lld},\"wifi\":{\"networks\":[{\"ssid\":\"MyHomeNet\",\"pass\":\"hunter22\"}]}}", (long long)until);
    cn_api_req sw = {.method = "POST", .path = "/api/config", .body = post, .body_len = strlen(post)};
    memset(&a, 0, sizeof a);
    CHECK(cn_api_handle(r.e, &sw, &a) && a.status == 200 && r.e->trace.on);
    cn_buf_free(&a.body);
    cn_trace(r.e, "test", "joined %s with vin %s\nline two", "MyHomeNet", r.e->vin);
    rig_run(&r, 200, true);
    memset(&a, 0, sizeof a);
    CHECK(cn_api_handle(r.e, &q, &a) && a.status == 200 && strstr(a.body.p, "# canary-trace boot="));
    CHECK(strstr(a.body.p, "joined [network]") && !strstr(a.body.p, "MyHomeNet") && !strstr(a.body.p, r.e->vin) && strstr(a.body.p, "with vin") && strstr(a.body.p, " line two"));
    CHECK(strstr(a.body.p, " log i Settings saved") || strstr(a.body.p, " log "));
    unsigned long long from = 0, next = 0, total = 0;
    CHECK(sscanf(a.body.p, "# from=%llu next=%llu total=%llu", &from, &next, &total) == 3 && from == 0 && next > 0 && next <= total);
    cn_buf_free(&a.body);
    /* the next request goes on from there, and never starts or ends in the middle of a line */
    char qs[60];
    int whole = 1;
    unsigned long long at = 0;
    for (int i = 0; i < 200 && at < total; i++) {
        snprintf(qs, sizeof(qs), "from=%llu&max=1024", at);
        cn_api_req q2 = {.method = "GET", .path = "/api/trace", .query = qs};
        memset(&a, 0, sizeof a);
        cn_api_handle(r.e, &q2, &a);
        sscanf(a.body.p, "# from=%llu next=%llu", &from, &next);
        char *body = strchr(a.body.p, '\n') + 1;
        if (from != at || (*body && *body != '+' && *body != '#') || (a.body.len && a.body.p[a.body.len - 1] != '\n')) whole = 0;
        cn_buf_free(&a.body);
        if (next <= at) break;
        at = next;
    }
    CHECK(whole && at >= total);
    /* on storage, and in the support bundle */
    cn_trace_save(r.e, true);
    char path[200];
    snprintf(path, sizeof(path), "%s/trace.log", r.h->pf.data_dir(r.h));
    CHECK(access(path, F_OK) == 0);
    cn_api_req sb = {.method = "GET", .path = "/api/support/bundle"};
    memset(&a, 0, sizeof a);
    CHECK(cn_api_handle(r.e, &sb, &a) && a.status == 200);
    cJSON *j = cJSON_Parse(a.body.p);
    CHECK(j && cJSON_GetArraySize(cJSON_GetObjectItem(j, "trace")) >= 3 && cJSON_GetObjectItem(cJSON_GetObjectItem(j, "debug"), "phone_link"));
    CHECK(!strstr(a.body.p, "MyHomeNet") && !strstr(a.body.p, "hunter22"));
    cJSON_Delete(j);
    cn_buf_free(&a.body);
    /* the ring comes round without losing its place, and it switches itself off when its time is up */
    for (int i = 0; i < 9000; i++) cn_trace(r.e, "fill", "line %d of many, long enough to go round the ring a few times over", i);
    snprintf(qs, sizeof(qs), "from=10&max=2000");
    cn_api_req q3 = {.method = "GET", .path = "/api/trace", .query = qs};
    memset(&a, 0, sizeof a);
    cn_api_handle(r.e, &q3, &a);
    char *body = strchr(a.body.p, '\n') + 1;
    CHECK(!strncmp(body, "+", 1) && strstr(body, "fill line"));
    cn_buf_free(&a.body);
    rig_run(&r, 60 + 700, false);
    CHECK(!r.e->trace.on && !r.e->cfg.debug && logged(r.e, "Debug mode switched itself off"));
    /* switched on without saying until when: a week */
    r.e->cfg.debug = true;
    r.e->cfg.debug_until = 0;
    rig_run(&r, 60 + 730, false);
    int64_t left = r.e->cfg.debug_until - r.e->pf.wall_s(r.e->pf.ctx);
    CHECK(r.e->trace.on && left > 7 * 86400 - 60 && left <= 7 * 86400);
    rig_stop(&r);
}

static void test_clock_and_errors(void)
{
    g_test = "clock unknown";
    rig r;
    rig_start(&r, "clock", NULL, 12, true);
    r.h->wall_base = 0; /* first boot, no RTC time */
    r.gb.reject_key = true;
    rig_run(&r, 60, false); /* drive away with no Wi-Fi contact yet */
    rig_run(&r, 12 * 60 + 100, true);
    CHECK(r.e->ntrips == 1);
    CHECK(r.e->sync.last_error[0] != 0 && strstr(r.e->sync.last_error, "API key"));
    CHECK(r.e->trips[0].uploaded_at == 0);
    /* a server that answers with its login page instead of a refusal gets the same plain explanation */
    r.gb.login_redirect = true;
    r.e->sync.last_error[0] = 0;
    rig_run(&r, 12 * 60 + 160, true);
    CHECK(strstr(r.e->sync.last_error, "asked for a login") && strstr(r.e->sync.last_error, "API key"));
    CHECK(r.e->trips[0].uploaded_at == 0);
    /* and a reverse proxy that insists on https is named for what it is */
    r.gb.redirect_to = "https://gb.test/api/canary/hello";
    r.e->sync.last_error[0] = 0;
    rig_run(&r, 12 * 60 + 200, true);
    CHECK(strstr(r.e->sync.last_error, "https://"));
    r.gb.login_redirect = false;
    /* the server's Date header still set the clock, so the trip got a real start time */
    CHECK(r.h->wall_base != 0);
    r.gb.reject_key = false;
    rig_run(&r, 12 * 60 + 240, true);
    CHECK(!r.e->sync.last_error[0] && r.e->trips[0].uploaded_at > 1700000000);
    char *path = cn_trip_path(r.e, r.e->trips[0].id, "json");
    char *sum = cn_read_file(path, NULL);
    cJSON *d = cJSON_Parse(sum ? sum : "");
    CHECK(d && cJSON_GetObjectItem(d, "start")->valuedouble > 1700000000);
    cJSON_Delete(d);
    free(sum);
    free(path);
    CHECK(!strncmp(r.e->trips[0].id, "nt-", 3));
    rig_stop(&r);

    g_test = "power";
    cn_config c;
    cn_config_defaults(&c);
    CHECK(!cn_power_should_wake(&c, 12.5f, 12.4f));
    CHECK(cn_power_should_wake(&c, 13.6f, 12.4f));
    CHECK(!cn_power_should_wake(&c, 13.6f, 13.5f)); /* charger connected the whole time */
    CHECK(cn_power_should_wake(&c, 13.05f, 12.4f)); /* weak alternator: the jump is enough */
    CHECK(!cn_power_should_wake(&c, NAN, 12.4f));

    g_test = "config";
    cn_config_from_json(&c, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\",\"pass\":\"hunter22\"}]},\"glovebox\":{\"url\":\"http://x/\",\"api_key\":\"k\"}}");
    CHECK(c.nwifi == 1 && !strcmp(c.wifi[0].pass, "hunter22") && !strcmp(c.gb_url, "http://x"));
    cn_config_from_json(&c, "{\"wifi\":{\"networks\":[{\"ssid\":\"home\"},{\"ssid\":\"shop\",\"pass\":\"abc\"}]},\"power\":{\"sleep_voltage\":99,\"wake_voltage\":20}}");
    CHECK(c.nwifi == 2 && !strcmp(c.wifi[0].pass, "hunter22") && !strcmp(c.wifi[1].pass, "abc"));
    CHECK(c.sleep_voltage == 14.5 && c.wake_voltage == 14.4);
    char *red = cn_config_to_json(&c, true), *full = cn_config_to_json(&c, false);
    CHECK(!strstr(red, "hunter22") && strstr(full, "hunter22") && strstr(red, "\"pass_set\":true"));
    cn_config c2;
    cn_config_defaults(&c2);
    CHECK(cn_config_from_json(&c2, full) && c2.nwifi == 2 && !strcmp(c2.gb_api_key, "k"));
    CHECK(!cn_config_from_json(&c2, "not json"));
    free(red);
    free(full);
}

/* ───────────── what the first real drives taught (a 2018 Tiguan, December 2026) ───────────── */

static bool logged(cn_engine *e, const char *text)
{
    for (int i = 0; i < e->ev_count; i++) {
        int k = (e->ev_head - 1 - i + CN_EVENTS) % CN_EVENTS;
        if (strstr(e->events[k].text, text)) return true;
    }
    return false;
}

static void test_ea888_more(void)
{
    g_test = "oil, battery and fuel pump";
    rig r;
    rig_start(&r, "ea888ok", NULL, 12, true);
    rig_run(&r, 12 * 60 - 20, true);
    cn_monitor *ol = mon(r.e, "oil_level_low"), *bc = mon(r.e, "battery_charge_low"), *fp = mon(r.e, "fuel_pump_effort");
    cn_monitor *ow = mon(r.e, "oil_wear_trend"), *m2 = mon(r.e, "misfires_counted_c2");
    CHECK(bc->status == CN_SEV_OK && bc->result >= 75);
    CHECK(ol->status == CN_SEV_OK && ol->result > 10 && ol->n > 240); /* the median over steady, warm driving */
    CHECK(fp->status == CN_SEV_OK && fp->result < 90);
    CHECK(ow->watch && ow->has_result && ow->result >= 120 && m2->watch && m2->nlevels == 0);
    CHECK(sig(r.e, "misfire_c3")->valid && sig(r.e, "misfire_life_c4")->valid && sig(r.e, "battery_soc")->valid);
    cn_buf sb;
    cn_buf_init(&sb);
    cn_jw sw;
    cn_jw_init(&sw, &sb);
    cn_json_service(r.e, &sw);
    CHECK(sb.p && !strstr(sb.p, "\"oil\"")); /* a counter since the service is not a countdown for Glovebox's reminder */
    cn_buf_free(&sb);
    rig_stop(&r);

    simcar_cfg c1 = {.oil_margin_mm = -6, .battery_soc = 46, .pump_effort = 45, .misfire_rate = 3};
    rig_start(&r, "ea888bad", &c1, 12, true);
    rig_run(&r, 12 * 60 - 20, true);
    ol = mon(r.e, "oil_level_low"), bc = mon(r.e, "battery_charge_low"), fp = mon(r.e, "fuel_pump_effort"), m2 = mon(r.e, "misfires_counted_c2");
    CHECK(bc->status == CN_SEV_WARNING);
    CHECK(ol->status == CN_SEV_WARNING && ol->result < 0); /* below the engine's own minimum */
    CHECK(fp->status == CN_SEV_ADVISORY && fp->result > 99); /* a pump driven flat out reads as such, not as "no value" */
    CHECK(m2->status == CN_SEV_OK && m2->result >= 5);
    rig_stop(&r);

    g_test = "a reading frozen drive after drive";
    simcar_cfg c2 = {.lp_sensor_dead = true};
    rig_start(&r, "frozen", &c2, 12, true);
    simcar_script_commute(r.car, 12, true); /* the same commute, again and again */
    for (double t = 600; r.e->ntrips < 2 && t < 6 * 3600; t += 300) rig_run(&r, t, true);
    cn_signal *lps = sig(r.e, "lp_fuel_pressure"); /* looked up once the car's own profile is loaded */
    CHECK(r.e->ntrips == 2 && lps->active >= 0 && r.e->profile->requests[lps->src[lps->active].req].frozen == 2);
    CHECK(!mon(r.e, "lp_fuel_low")->unavailable);
    for (double t = r.h->vt_ms / 1000.0 + 300; r.e->ntrips < 3 && t < 9 * 3600; t += 300) rig_run(&r, t, true);
    CHECK(r.e->ntrips == 3 && logged(r.e, "Low-side fuel pressure read 0 on 3 drives in a row without ever changing"));
    /* the next drive asks the next source, which this car does not answer either: the check says so */
    for (double t = r.h->vt_ms / 1000.0 + 300; r.e->ntrips < 4 && t < 12 * 3600; t += 300) rig_run(&r, t, true);
    cn_monitor *lpm = mon(r.e, "lp_fuel_low");
    lps = sig(r.e, "lp_fuel_pressure");
    if (!lpm->unavailable) printf("  lp_fuel_low status %d unavailable %d active %d\n", lpm->status, lpm->unavailable, lps->active);
    CHECK(lpm->unavailable);
    char *fz = NULL;
    {
        char path[300];
        snprintf(path, sizeof(path), "%s/frozen-%s-%s.json", r.h->pf.data_dir(r.h), r.e->vin, r.e->profile->hash);
        fz = cn_read_file(path, NULL);
    }
    CHECK(fz && strstr(fz, ":3"));
    free(fz);
    rig_stop(&r);

    g_test = "packed uploads";
    /* a recording with a last line cut short, packed and unpacked again */
    const char *dir = "/tmp/canary-pack-test";
    if (system("rm -rf /tmp/canary-pack-test && mkdir -p /tmp/canary-pack-test") != 0) abort();
    {
        FILE *f = fopen("/tmp/canary-pack-test/a.cnl", "wb");
        fputs("#CNL 1\n#trip x\n#sig 0 rpm rpm fast Engine speed\n", f);
        for (int i = 0; i < 20000; i++) fprintf(f, "%d %d %.6g\n", 618 + i * 50, i % 7, 800 + (i % 400) * 3.25);
        fputs("!31000 mark {\"n\": 1, \"note\": \"rattle 2 3\"}\n1001234 3 14.6", f);
        fclose(f);
    }
    uint32_t pcrc = 0;
    long psize = 0;
    CHECK(cn_pack_recording("/tmp/canary-pack-test/a.cnl", "/tmp/canary-pack-test/a.cnz", &pcrc, &psize, NULL, NULL));
    size_t olen = 0, zlen = 0, ulen = 0;
    char *orig = cn_read_file("/tmp/canary-pack-test/a.cnl", &olen);
    char *zz = cn_read_file("/tmp/canary-pack-test/a.cnz", &zlen);
    CHECK(orig && zz && psize == (long)olen && pcrc == cn_crc32(0, orig, olen) && zlen * 3 < olen);
    CHECK(system("gzip -dc /tmp/canary-pack-test/a.cnz > /tmp/canary-pack-test/a.txt") == 0);
    char *steps = cn_read_file("/tmp/canary-pack-test/a.txt", &ulen);
    /* undo the steps: what Glovebox does, done here to check the bytes */
    cn_buf back;
    cn_buf_init(&back);
    long long prev = 0;
    for (size_t i = 0; steps && i < ulen;) {
        size_t j = i;
        while (j < ulen && steps[j] != '\n') j++;
        char line[256];
        snprintf(line, sizeof(line), "%.*s", (int)(j - i), steps + i);
        char *sp = strchr(line, ' ');
        if ((isdigit((unsigned char)line[0]) || line[0] == '-') && sp && strchr(sp + 1, ' ')) {
            prev += atoll(line);
            cn_buf_printf(&back, "%lld%s", prev, sp);
        } else {
            cn_buf_puts(&back, line);
        }
        if (j < ulen) cn_buf_puts(&back, "\n");
        i = j + 1;
    }
    CHECK(back.p && back.len == olen && !memcmp(back.p, orig, olen));
    cn_buf_free(&back);
    free(steps);
    free(zz);
    free(orig);
    {
        FILE *f = fopen("/tmp/canary-pack-test/b.cnl", "wb");
        fputs("#CNL 1\n618 0 800\n620 0\n", f); /* a data line that is not "time reading value" */
        fclose(f);
    }
    CHECK(!cn_pack_recording("/tmp/canary-pack-test/b.cnl", "/tmp/canary-pack-test/b.cnz", NULL, NULL, NULL, NULL));
    CHECK(access("/tmp/canary-pack-test/b.cnz", F_OK) != 0 && access("/tmp/canary-pack-test/b.cnz.tmp", F_OK) != 0);
    (void)dir;

    /* a server that takes packed drives gets one; one that does not, the recording as it is */
    rig_start(&r, "packed", NULL, 12, true);
    r.gb.packs = true;
    rig_run(&r, 12 * 60 + 240, true);
    CHECK(r.e->ntrips == 1 && r.e->trips[0].uploaded_at > 0 && r.gb.got_packed && r.gb.crc_ok);
    char *raw1 = cn_trip_path(r.e, r.e->trips[0].id, "cnl"), *z1 = cn_trip_path(r.e, r.e->trips[0].id, "cnz");
    size_t rawlen = 0;
    char *rawb = cn_read_file(raw1, &rawlen);
    CHECK(rawb && r.gb.raw_size == (long)rawlen && r.gb.trip_data.len * 3 < rawlen && access(z1, F_OK) != 0);
    CHECK(logged(r.e, "packed from"));
    free(rawb);
    free(raw1);
    free(z1);
    rig_stop(&r);
}

static void test_real_car_lessons(void)
{
    g_test = "no-value markers";
    CHECK(cn_raw_unavailable(255, 8, false) && cn_raw_unavailable(65535, 16, false) && cn_raw_unavailable(4294967295.0, 32, false));
    CHECK(cn_raw_unavailable(32767, 16, true) && cn_raw_unavailable(-32768, 16, true) && cn_raw_unavailable(127, 8, true));
    CHECK(!cn_raw_unavailable(254, 8, false) && !cn_raw_unavailable(65534, 16, false) && !cn_raw_unavailable(-200, 16, true));
    CHECK(!cn_raw_unavailable(1, 1, false) && !cn_raw_unavailable(15, 4, false)); /* flags and small fields keep every value */

    g_test = "filler codes";
    cn_dtc d[8];
    /* the Tiguan's instrument cluster: FF FF 3C, status 08, next to a real code */
    uint8_t cl[] = {0x59, 0x02, 0xFF, 0xFF, 0xFF, 0x3C, 0x08, 0xC1, 0x23, 0x4A, 0x09};
    CHECK(cn_dtc_parse_uds(cl, sizeof(cl), 0x77E, 6, d, 8) == 1 && !strcmp(d[0].code, "U0123"));
    uint8_t m03[] = {0x43, 0x02, 0xFF, 0xFF, 0x01, 0x71};
    CHECK(cn_dtc_parse_obd(m03, sizeof(m03), CN_DTC_STORED, 0x7E8, d, 8) == 1 && !strcmp(d[0].code, "P0171"));

    g_test = "self-test limits";
    /* results as the Tiguan's engine computer reported them, in one list: pairs are judged together */
    struct { uint8_t mid, uas; const char *unit; double v, lo, hi; int real; bool close; } st[] = {
        {0xA2, 0x24, "", 1, 0, 65535, 0, false},              /* misfire count, "allowed 0 to 65535": no limit at all */
        {0x01, 0x10, "ms", 20, 0, 500, 2, false},             /* oxygen sensor response time: only the upper limit counts */
        {0x02, 0x0A, "V", 0.2916, 0, 0.3001, 2, true},        /* rear oxygen sensor lean voltage, just under its limit */
        {0x02, 0x0A, "V", 0.8528, 0.8491, 1.2493, 3, true},   /* and its rich voltage, just over */
        {0x21, 0x2F, "%", 262.79, 100, 655.35, 1, false},     /* catalyst: well above the minimum */
        {0x41, 0x16, "°C", 785.7, 725.1, 6513.5, 1, true},    /* heater temperature, 8 % above its only limit */
        {0x35, 0x9C, "°", -22.72, -22.91, -17.91, 3, true},   /* cam timing at a stop, 0.19 deg inside a 5 deg window */
        {0x35, 0x9C, "°", -23.3, -31.25, -15.25, 3, false},
        {0x3C, 0x3E, "mm²", 0, 0, 0.17, 2, false},             /* evaporative leak: none */
        /* fuel system: one figure checked against 1.1194 above and 0.8695 below, as two results; within the
           window they make it is well clear of both (each alone is within 10 % of its own limit's size) */
        {0x81, 0x05, "", 1.0223, 0, 1.1194, 2, false},
        {0x81, 0x05, "", 1.0223, 0.8695, 65535 * 0.0000305, 1, false},
        /* oxygen sensor: the same split, on a signed scaling */
        {0x01, 0x85, "", -0.0074, -32768 * 0.0000305, 0.07, 2, false},
        {0x01, 0x85, "", -0.0074, -0.0701, 32767 * 0.0000305, 1, false},
        {0x2F, 0x2F, "%", 0.71, 0, 0.75, 2, true},            /* a ratio 5 % under its maximum, nothing to pair with */
    };
    enum { NST = sizeof(st) / sizeof(st[0]) };
    cn_selftest all[NST];
    memset(all, 0, sizeof(all));
    for (int i = 0; i < NST; i++) {
        all[i].mid = st[i].mid;
        all[i].uas = st[i].uas;
        cn_strlcpy(all[i].unit, st[i].unit, sizeof(all[i].unit));
        all[i].value = st[i].v;
        all[i].min = st[i].lo;
        all[i].max = st[i].hi;
    }
    for (int i = 0; i < NST; i++) {
        bool near;
        int real = cn_selftest_limits(all, NST, i, &near);
        if (real != st[i].real || near != st[i].close) printf("  self-test %d: limits %d close %d\n", i, real, near);
        CHECK(real == st[i].real && near == st[i].close);
    }

    g_test = "standard readings from the engine";
    simcar_cfg c1 = {.tcm_first = true};
    rig r;
    rig_start(&r, "tcmfirst", &c1, 12, true);
    rig_run(&r, 200, true);
    CHECK(r.e->vs == CN_VS_RUN && r.e->obd_rx == 0x7E8);
    CHECK(r.e->pid_support[0] & (1u << (32 - 0x0E))); /* the engine's bitmap: timing advance is there */
    CHECK(sig(r.e, "timing_advance")->valid && sig(r.e, "intake_air_temp")->valid && sig(r.e, "fuel_level")->valid);
    CHECK(logged(r.e, "answered by 7E9, 7E8; readings come from 7E8"));
    rig_stop(&r);

    g_test = "a reading that never moves";
    simcar_cfg c2 = {.lp_sensor_dead = true, .filler_dtc = true};
    rig_start(&r, "lpdead", &c2, 12, true);
    rig_run(&r, 12 * 60 - 425, true);
    cn_monitor *lp = mon(r.e, "lp_fuel_low");
    CHECK(sig(r.e, "lp_fuel_pressure")->valid && sig(r.e, "lp_fuel_pressure")->value == 0);
    CHECK(lp->status == CN_SEV_NODATA && lp->n == 0 && lp->stuck_s > 60);
    CHECK(lp->stuck_sig == cn_profile_signal_index(r.e->profile, "lp_fuel_pressure"));
    cn_api_req fr = {.method = "GET", .path = "/api/findings"};
    cn_api_resp fresp;
    memset(&fresp, 0, sizeof fresp);
    CHECK(cn_api_handle(r.e, &fr, &fresp) && fresp.body.p && strstr(fresp.body.p, "\"stuck\":\"lp_fuel_pressure\"") &&
          strstr(fresp.body.p, "Not judged: Low-side fuel pressure has not changed"));
    cn_buf_free(&fresp.body);
    CHECK(r.e->ndtcs == 0); /* the cluster's filler is not a code */
    rig_run(&r, 12 * 60 + 240, true);
    CHECK(r.e->ntrips == 1 && r.e->trips[0].worst < CN_SEV_WARNING);
    rig_stop(&r);

    g_test = "pre-ignition";
    simcar_cfg c3 = {.preign_per_hour = 30};
    rig_start(&r, "preign", &c3, 12, true);
    rig_run(&r, 12 * 60 + 240, true);
    cn_monitor *pi = mon(r.e, "preignition");
    if (pi && !(pi->has_result && pi->result >= 1)) printf("  preignition n=%u result=%g c4 valid=%d v=%g\n", (unsigned)pi->n, pi->result, sig(r.e, "preign_c4")->valid, sig(r.e, "preign_c4")->value);
    CHECK(pi && pi->has_result && pi->result >= 1 && pi->status >= CN_SEV_ADVISORY);
    rig_stop(&r);
    rig_start(&r, "nopreign", NULL, 12, true);
    rig_run(&r, 12 * 60 - 425, true);
    pi = mon(r.e, "preignition");
    CHECK(pi && pi->has_result && pi->result == 0 && pi->status == CN_SEV_OK);
    CHECK(sig(r.e, "fuel_rate")->active == 0 && sig(r.e, "fuel_rate")->valid); /* the engine's own fuel rate (113F) */
    rig_run(&r, 12 * 60 + 240, true);
    CHECK(r.e->ntrips == 1 && r.e->trips[0].fuel_l > 0.3);

    g_test = "the same figure twice in one reply";
    /* the imported "eot_ecm" is 11BD with the same scaling as oil_temp: shown live, recorded once */
    cn_signal *eot = sig(r.e, "eot_ecm"), *oil = sig(r.e, "oil_temp");
    CHECK(eot && oil && eot->twin && !oil->twin && eot->n == 0);
    char *lp2 = cn_trip_path(r.e, r.e->trips[0].id, "cnl");
    char *body = cn_read_file(lp2, NULL);
    char col_eot[16], col_oil[16];
    snprintf(col_eot, sizeof(col_eot), " %d ", cn_profile_signal_index(r.e->profile, "eot_ecm"));
    snprintf(col_oil, sizeof(col_oil), " %d ", cn_profile_signal_index(r.e->profile, "oil_temp"));
    int n_eot = 0, n_oil = 0;
    for (char *line = body; line && *line;) {
        char *nl = strchr(line, '\n');
        if (line[0] >= '0' && line[0] <= '9') {
            char *sp = strchr(line, ' ');
            if (sp && !strncmp(sp, col_eot, strlen(col_eot))) n_eot++;
            if (sp && !strncmp(sp, col_oil, strlen(col_oil))) n_oil++;
        }
        line = nl ? nl + 1 : NULL;
    }
    CHECK(n_oil > 10 && n_eot == 0);
    free(body);
    free(lp2);
    rig_stop(&r);

    g_test = "a clock that lost its power";
    rig_start(&r, "rtc2110", NULL, 12, true);
    r.h->wall_base = 0;            /* the time is not known... */
    r.h->rel_base = 4423230000LL;  /* ...but the clock chip counts on from a date in 2110 */
    rig_run(&r, 60, false);
    CHECK(r.e->trip.active && !strncmp(r.e->trip.id, "nt-", 3) && r.e->trip.start_rel > 4423230000LL);
    int64_t vt_start = r.e->trip.start_rel - 4423230000LL;
    rig_run(&r, 12 * 60 + 30, false);
    CHECK(r.e->ntrips == 1 && r.e->trips[0].start_wall == 0 && r.e->trips[0].start_rel == 4423230000LL + vt_start);
    char *sp = cn_trip_path(r.e, r.e->trips[0].id, "json");
    char *sj = cn_read_file(sp, NULL);
    CHECK(sj && strstr(sj, "\"start\":0,\"start_rel\":"));
    free(sj);
    /* a drive left by older firmware with the 2110 date as its start: undated, not believed */
    char *old = cn_trip_path(r.e, "21100302T191347Z-fd73", "json");
    char legacy[200];
    snprintf(legacy, sizeof(legacy), "{\"id\":\"21100302T191347Z-fd73\",\"start\":%lld,\"duration_s\":300,\"samples\":900,\"bytes\":9000}",
             4423230000LL + 30);
    cn_write_file(old, legacy, strlen(legacy));
    cn_trips_scan(r.e);
    CHECK(r.e->ntrips == 2);
    cn_trip_info *leg = NULL;
    for (int i = 0; i < r.e->ntrips; i++)
        if (!strcmp(r.e->trips[i].id, "21100302T191347Z-fd73")) leg = &r.e->trips[i];
    CHECK(leg && leg->start_wall == 0 && leg->start_rel == 4423230030LL);
    /* home: the server's clock arrives and both drives get their real dates */
    rig_run(&r, 12 * 60 + 200, true);
    CHECK(r.h->wall_base != 0);
    int64_t real0 = 1795478400; /* the fake server's clock at virtual time 0 */
    for (int i = 0; i < r.e->ntrips; i++) {
        cn_trip_info *ti = &r.e->trips[i];
        if (!strcmp(ti->id, "21100302T191347Z-fd73")) CHECK_NEAR((double)ti->start_wall, (double)(real0 + 30), 2);
        else CHECK_NEAR((double)ti->start_wall, (double)(real0 + vt_start), 2);
        CHECK(ti->start_rel == 0);
    }
    CHECK(logged(r.e, "Dated 2 drives recorded before the clock was set"));
    sj = cn_read_file(old, NULL);
    CHECK(sj && strstr(sj, "\"start\":1795478430") && !strstr(sj, "start_rel"));
    free(sj);
    free(old);
    free(sp);
    /* the newest drive is first again */
    CHECK(r.e->trips[0].start_wall >= r.e->trips[1].start_wall);
    rig_stop(&r);

    g_test = "phone link wording";
    rig_start(&r, "phonelink", NULL, 12, false);
    cn_net_status ns = {.connected = true, .via_phone = true};
    cn_strlcpy(ns.ssid, "phone", sizeof(ns.ssid));
    cn_net_update(r.e, &ns);
    CHECK(logged(r.e, "Phone app connected over Bluetooth") && !logged(r.e, "Wi-Fi connected to phone"));
    memset(&ns, 0, sizeof ns);
    cn_net_update(r.e, &ns);
    CHECK(logged(r.e, "Phone app disconnected"));
    rig_stop(&r);
}

static void test_power_loss(void)
{
    g_test = "power loss";
    rig r;
    rig_start(&r, "powerloss", NULL, 12, true);
    if (!r.e) return;
    rig_run(&r, 6 * 60, true);
    CHECK(r.e->trip.active && r.e->trip.f && r.e->ntrips == 0);
    char id[40];
    cn_strlcpy(id, r.e->trip.id, sizeof(id));
    /* the power goes: the file stops mid-line and nothing in memory survives */
    fflush(r.e->trip.f);
    fclose(r.e->trip.f);
    r.e->trip.f = NULL;
    r.e->trip.active = false;
    char *raw = cn_trip_path(r.e, id, "cnl");
    FILE *f = fopen(raw, "ab");
    fputs("312345 3 1.", f);
    fclose(f);
    /* a drive too short to keep is just removed */
    char *tiny = cn_trip_path(r.e, "20260101T000000Z-beef", "cnl");
    f = fopen(tiny, "wb");
    fputs("#CNL 1\n#trip 20260101T000000Z-beef\n#start 1767225600\n0 0 800\n500 0 810\n", f);
    fclose(f);

    cn_trips_scan(r.e);
    CHECK(access(tiny, F_OK) != 0);
    CHECK(r.e->ntrips == 1 && !strcmp(r.e->trips[0].id, id));
    const cn_trip_info *ti = &r.e->trips[0];
    CHECK(ti->duration_s > 200 && ti->duration_s < 6 * 60 && ti->samples > 1000 && ti->start_wall > 1700000000);
    CHECK(!ti->uploaded_at && !ti->raw_deleted);
    size_t len = 0;
    char *log = cn_read_file(raw, &len);
    CHECK(log && len == ti->bytes);
    CHECK(log && strstr(log, "312345 3 1.\n!") && strstr(log, "\"reason\":\"power lost\"}\n"));
    free(log);
    /* scanning again changes nothing */
    cn_trips_scan(r.e);
    CHECK(r.e->ntrips == 1 && r.e->trips[0].bytes == len);

    /* past the limit on remembered trips, the oldest are removed rather than left on the card */
    for (int i = 0; i < CN_TRIP_CACHE + 2; i++) {
        char tid[40], json[200];
        snprintf(tid, sizeof(tid), "20250101T0000%02dZ-%04x", i % 60, i);
        snprintf(json, sizeof(json), "{\"id\":\"%s\",\"start\":%d,\"duration_s\":600,\"bytes\":10,\"uploaded_at\":1735700000,\"raw_deleted\":true}",
                 tid, 1735689600 + i * 3600);
        char *p = cn_trip_path(r.e, tid, "json");
        cn_write_file(p, json, strlen(json));
        free(p);
    }
    cn_trips_scan(r.e);
    CHECK(r.e->ntrips == CN_TRIP_CACHE && !strcmp(r.e->trips[0].id, id));
    char *oldest = cn_trip_path(r.e, "20250101T000000Z-0000", "json"), *kept = cn_trip_path(r.e, "20250101T000003Z-0003", "json");
    CHECK(access(oldest, F_OK) != 0 && access(kept, F_OK) == 0);
    free(oldest);
    free(kept);
    free(raw);
    free(tiny);
    rig_stop(&r);
}


/* ───────────── testing a car for a profile ───────────── */

static char *api_get(cn_engine *e, const char *path, const char *query, int *status, long *total)
{
    cn_api_req req = {.method = "GET", .path = path, .query = query};
    cn_api_resp resp;
    memset(&resp, 0, sizeof resp);
    if (!cn_api_handle(e, &req, &resp)) {
        *status = 404;
        return NULL;
    }
    *status = resp.status;
    if (total) *total = resp.total;
    if (resp.send_file[0]) {
        cn_buf_free(&resp.body);
        size_t n = 0;
        char *all = cn_read_file(resp.send_file, &n);
        if (resp.file_length && all) {
            long from = resp.file_offset < (long)n ? resp.file_offset : (long)n;
            long len = resp.file_length < 0 ? 0 : (resp.file_length < (long)n - from ? resp.file_length : (long)n - from);
            memmove(all, all + from, (size_t)len);
            all[len] = 0;
        }
        if (all && resp.redact_vin) cn_redact_vin(all, strlen(all), e->vin);
        return all;
    }
    return cn_buf_take(&resp.body);
}

static char *api_post(cn_engine *e, const char *path, const char *body, int *status)
{
    cn_api_req req = {.method = "POST", .path = path, .body = body, .body_len = body ? strlen(body) : 0};
    cn_api_resp resp;
    memset(&resp, 0, sizeof resp);
    if (!cn_api_handle(e, &req, &resp)) {
        *status = 404;
        return NULL;
    }
    *status = resp.status;
    return cn_buf_take(&resp.body);
}

/* The car with its ignition on and the engine off, for as long as a test takes. */
static void rig_koeo(rig *r, const char *name, simcar_cfg *cfg)
{
    rig_start(r, name, cfg, 12, false);
    simcar_seg koeo[] = {{15, -1, 0, false}, {20000, 0, 0, true}};
    simcar_script(r->car, koeo, 2, false);
    rig_run(r, 20, false);
    r->e->wake_request = true; /* someone opened the page */
    rig_run(r, 60, false);
}

static void test_vehicle_report(void)
{
    g_test = "vehicle report";
    simcar_cfg cfg = {.stored_dtcs = "P0301", .mil = true};
    rig r;
    rig_koeo(&r, "report", &cfg);
    CHECK(r.e->vs == CN_VS_KOEO);
    int st = 0;
    char *b = api_get(r.e, "/api/report", NULL, &st, NULL);
    CHECK(st == 200 && b && strstr(b, "\"can_start\":true") && strstr(b, "\"running\":false"));
    free(b);
    /* a unit by its name or its address: the name was once read after the request holding it was freed,
     * which ASan catches here and a busy device turned into "Choose a control unit" */
    b = api_post(r.e, "/api/diag/request", "{\"unit\":\"engine\",\"data\":\"2EF19000\"}", &st);
    CHECK(st == 403 && b && strstr(b, "only reads"));
    free(b);
    b = api_post(r.e, "/api/diag/request", "{\"unit\":\"714/77E\",\"data\":\"2EF18700\"}", &st);
    CHECK(st == 403 && b && strstr(b, "only reads"));
    free(b);
    b = api_post(r.e, "/api/diag/request", "{\"tx\":\"nonesuch\",\"data\":\"22F190\"}", &st);
    CHECK(st == 400 && b && strstr(b, "\\\"nonesuch\\\" is neither"));
    free(b);
    /* the quick test: standard OBD-II, the units on the bus and what each says about itself */
    b = api_post(r.e, "/api/report/start", "{\"plan\":\"quick\"}", &st);
    CHECK(st == 200);
    free(b);
    b = api_post(r.e, "/api/report/start", "{\"plan\":\"quick\"}", &st);
    CHECK(st == 409 && b && strstr(b, "already running"));
    free(b);
    CHECK(cn_report_blocked(r.e) != NULL);
    for (int i = 0; i < 600 && r.e->report->running; i++) {
        r.e->last_ui_ms = r.h->vt_ms;
        rig_run(&r, r.h->vt_ms / 1000.0 + 5, false);
    }
    cn_report *rp = r.e->report;
    CHECK(rp->done && rp->complete && !rp->stopped[0]);
    /* every unit that answers, at its own reply address; the silent ones are not there */
    static const uint32_t want[][2] = {{0x7E0, 0x7E8}, {0x7E1, 0x7E9}, {0x710, 0x77A}, {0x712, 0x77C}, {0x713, 0x77D}, {0x714, 0x77E}, {0x715, 0x77F}};
    for (size_t k = 0; k < sizeof want / sizeof want[0]; k++) {
        bool seen = false;
        for (int i = 0; i < rp->nunits; i++)
            if (rp->units[i].tx == want[k][0] && rp->units[i].rx == want[k][1]) seen = true;
        CHECK(seen);
    }
    for (int i = 0; i < rp->nunits; i++) CHECK(rp->units[i].tx != 0x70E && rp->units[i].tx != 0x746);
    CHECK(rp->nunits == 7);
    long total = 0;
    char *rep = api_get(r.e, "/api/report/file", NULL, &st, &total);
    CHECK(st == 200 && rep && strstr(rep, "\"format\":\"canary-vehicle-report\""));
    CHECK(rep && strstr(rep, "\"vin_model\":\"3VV2B7AX5JM\"") && !strstr(rep, "3VV2B7AX5JM012345"));
    CHECK(rep && strstr(rep, "3VV2B7AX5JM******"));         /* the VIN, read back from the car, without its serial part */
    CHECK(rep && strstr(rep, "\"text\":\"04L906056KF\""));     /* the engine's part number */
    CHECK(rep && strstr(rep, "\"text\":\"EV_ECM20TFS0114L906259AH\"")); /* its ODX file */
    CHECK(rep && strstr(rep, "\"text\":\"5NA920791B\""));      /* the cluster's */
    CHECK(rep && !strstr(rep, "SN8833112211") && strstr(rep, "\"did\":\"F18C\",\"len\":12,\"left_out\""));
    CHECK(rep && strstr(rep, "\"text\":\"SC1-ECM-20J1500 SC2-TCM-1B44\"")); /* calibration IDs (09 04) */
    CHECK(rep && strstr(rep, "\"name\":\"Engine speed\"") && strstr(rep, "\"name\":\"Coolant temperature\""));
    CHECK(rep && strstr(rep, "\"stored\":[\"P0301\"]"));
    CHECK(rep && strstr(rep, "\"mid\":\"21\"") && strstr(rep, "Catalytic converter"));
    CHECK(rep && strstr(rep, "\"profile_unit\":\"cluster\"") && strstr(rep, "\"not_found\":[{\"profile_unit\":\"bcm\""));
    cJSON *doc = rep ? cJSON_Parse(rep) : NULL;
    CHECK(doc != NULL); /* well-formed */
    cJSON_Delete(doc);
    free(rep);

    /* the standard test also searches identifiers, the engine's likeliest range first; the answers are
       the readings the profiles use */
    b = api_post(r.e, "/api/report/start", "{\"plan\":\"standard\"}", &st);
    CHECK(st == 200);
    free(b);
    rp->budget_ms = 150000; /* a few minutes of searching is enough here */
    bool progressed = false;
    for (int i = 0; i < 2000 && rp->running; i++) {
        r.e->last_ui_ms = r.h->vt_ms;
        rig_run(&r, r.h->vt_ms / 1000.0 + 5, false);
        if (rp->running && rp->phase == 10 /* the search */) {
            char *sb = api_get(r.e, "/api/report", NULL, &st, NULL);
            if (sb && strstr(sb, "\"left_s\":") && strstr(sb, "Searching Engine")) progressed = true;
            free(sb);
        }
    }
    CHECK(progressed);
    CHECK(rp->done && rp->complete && rp->ndids >= 20);
    rep = api_get(r.e, "/api/report/file", NULL, &st, NULL);
    CHECK(rep && strstr(rep, "\"did\":\"11BA\"") && strstr(rep, "\"did\":\"1047\"") && strstr(rep, "\"searched\":[\"1000-1FFF\""));
    free(rep);

    /* the page's control units: the profile's and any the report found */
    b = api_get(r.e, "/api/units", NULL, &st, NULL);
    CHECK(st == 200 && b && strstr(b, "\"id\":\"cluster\"") && strstr(b, "\"address\":\"714\"") && strstr(b, "\"raw_can\":true"));
    free(b);

    /* an engine start ends a test early; what it found is kept */
    b = api_post(r.e, "/api/report/start", "{\"plan\":\"thorough\"}", &st);
    CHECK(st == 200);
    free(b);
    rig_run(&r, r.h->vt_ms / 1000.0 + 20, false);
    r.e->vs = CN_VS_RUN;
    cn_report_step(r.e);
    CHECK(!rp->running && rp->done && !rp->complete && strstr(rp->stopped, "engine was started"));
    b = api_get(r.e, "/api/report", NULL, &st, NULL);
    CHECK(b && strstr(b, "\"complete\":false") && strstr(b, "Switch the engine off"));
    free(b);
    rig_stop(&r);

    /* finding where an unknown unit answers from, and asking it directly */
    rig_koeo(&r, "report-any", &cfg);
    uint8_t resp[64];
    uint32_t from = 0;
    cn_addr a = {.tx = 0x714};
    uint8_t req[3] = {0x22, 0xF1, 0x87};
    int n = cn_request_any(r.e, &a, req, 3, resp, sizeof resp, 200, &from);
    CHECK(n == 14 && from == 0x77E && !memcmp(resp + 3, "5NA920791B", 10));
    uint8_t vreq[3] = {0x22, 0xF1, 0x90}; /* a reply over several frames */
    n = cn_request_any(r.e, &a, vreq, 3, resp, sizeof resp, 200, &from);
    CHECK(n == 20 && from == 0x77E && !memcmp(resp + 3, "3VV2B7AX5JM012345", 17));
    a.tx = 0x70E; /* silent */
    CHECK(cn_request_any(r.e, &a, vreq, 3, resp, sizeof resp, 100, &from) == CN_ERR_TIMEOUT && from == 0);
    uint8_t clr[1] = {0x04}; /* never a write */
    CHECK(cn_request_any(r.e, &a, clr, 1, resp, sizeof resp, 100, &from) == CN_ERR_DENIED);
    /* a search of a unit whose reply address nobody gave */
    cn_addr ua;
    char uname[48], uwhy[120];
    CHECK(cn_unit_lookup(r.e, "7E0", "", &ua, uname, sizeof uname, uwhy, sizeof uwhy) && ua.rx == 0x7E8 && strstr(uname, "Engine"));
    CHECK(cn_unit_lookup(r.e, "714/77e", "", &ua, uname, sizeof uname, uwhy, sizeof uwhy) && ua.tx == 0x714 && ua.rx == 0x77E);
    CHECK(cn_unit_lookup(r.e, "cluster", "", &ua, uname, sizeof uname, uwhy, sizeof uwhy) && ua.rx == 0x77E && strstr(uname, "cluster"));
    CHECK(cn_unit_lookup(r.e, "18DA10F1", "", &ua, uname, sizeof uname, uwhy, sizeof uwhy) && ua.ext && ua.rx == 0x18DAF110u);
    CHECK(!cn_unit_lookup(r.e, "7G0", "", &ua, uname, sizeof uname, uwhy, sizeof uwhy) && strstr(uwhy, "7G0"));
    simcar_cfg gen = {.stored_dtcs = ""};
    rig_stop(&r);
    gen.vin = "1HGCM82633A004352"; /* a car without a profile: its units are known by address only */
    rig_koeo(&r, "report-gen", &gen);
    CHECK(!strcmp(r.e->profile->id, "generic-obd2"));
    CHECK(cn_unit_lookup(r.e, "714", "", &ua, uname, sizeof uname, uwhy, sizeof uwhy) && ua.rx == 0);
    CHECK(cn_discover_start(r.e, &ua, uname, 0x2200, 0x2210) == NULL);
    for (int i = 0; i < 100 && r.e->discover.running; i++) {
        r.e->last_ui_ms = r.h->vt_ms;
        rig_run(&r, r.h->vt_ms / 1000.0 + 2, false);
    }
    CHECK(r.e->discover.done && r.e->discover.addr.rx == 0x77E && r.e->discover.nfound == 1 && r.e->discover.found[0].did == 0x2203);
    CHECK(strstr(r.e->discover.unit, "answers from 77E") != NULL);
    rig_stop(&r);
}

/* ───────────── big answers in parts, and files to send with a problem ───────────── */

static void test_parts_and_support(void)
{
    g_test = "answers in parts, support files";
    simcar_cfg cfg = {.stored_dtcs = "P0301", .mil = true};
    rig r;
    rig_start(&r, "parts", &cfg, 12, true);
    cn_strlcpy(r.e->cfg.wifi[0].ssid, "Maple Street 5G", sizeof r.e->cfg.wifi[0].ssid);
    r.e->cfg.nwifi = 1;
    rig_run(&r, 15 * 60, true); /* a drive, and its upload */
    cn_net_status st = {.connected = true};
    cn_strlcpy(st.ssid, "Maple Street 5G", sizeof st.ssid);
    cn_strlcpy(st.ip, "10.0.10.50", sizeof st.ip);
    cn_net_update(r.e, &st);
    int status = 0;
    long total = 0;
    /* the support table is bigger than one Bluetooth message: asked for in parts, the parts fit together */
    char *whole = api_get(r.e, "/api/support", NULL, &status, NULL);
    CHECK(whole && strlen(whole) > CN_API_PART);
    cn_buf joined;
    cn_buf_init(&joined);
    for (long off = 0;; off += CN_API_PART) {
        char q[64];
        snprintf(q, sizeof q, "offset=%ld&length=%d", off, CN_API_PART);
        char *part = api_get(r.e, "/api/support", q, &status, &total);
        CHECK(status == 200 && part);
        size_t n = part ? strlen(part) : 0;
        cn_buf_put(&joined, part ? part : "", n);
        free(part);
        if (n < CN_API_PART) break;
    }
    CHECK(whole && joined.p && total == (long)strlen(whole) && !strcmp(joined.p, whole));
    cn_buf_free(&joined);
    free(whole);
    /* a later part comes from the copy made for the first, even after the readings changed */
    char *p0 = api_get(r.e, "/api/signals", "offset=0&length=1000", &status, &total);
    rig_run(&r, 15 * 60 + 30, true);
    char *p1 = api_get(r.e, "/api/signals", "offset=1000&length=1000", &status, NULL);
    CHECK(p0 && p1 && strlen(p0) == 1000 && strlen(p1) == 1000 && total > 2000);
    /* asking for other answers in parts meanwhile (the phone app does) leaves this one alone, and on a slow link it
     * is kept for as long as its parts are being fetched */
    long total2 = 0, total3 = 0;
    free(api_get(r.e, "/api/profile", "offset=0&length=1000", &status, NULL));
    free(api_get(r.e, "/api/support", "offset=0&length=1000", &status, NULL));
    for (int i = 0; i < 3; i++) {
        rig_run(&r, 15 * 60 + 30 + (i + 1) * 90, true);
        free(api_get(r.e, "/api/signals", "offset=1000&length=1000", &status, &total2));
        CHECK(total2 == total);
    }
    char *p2 = api_get(r.e, "/api/signals", "offset=1000&length=1000", &status, NULL);
    CHECK(p1 && p2 && !strcmp(p1, p2));
    char *w1 = api_get(r.e, "/api/signals", "offset=1000&length=30000", &status, NULL);
    rig_run(&r, 15 * 60 + 30 + 270 + 130, true);
    char *p3 = api_get(r.e, "/api/signals", "offset=1000&length=30000", &status, &total3);
    CHECK(p3 && w1 && total3 > 2000 && strcmp(p3, w1) != 0); /* two quiet minutes later it is made anew */
    free(w1);
    free(p0);
    free(p1);
    free(p2);
    free(p3);
    /* what the car reports, without everything the profile knows */
    char *all = api_get(r.e, "/api/signals", NULL, &status, NULL), *avail = api_get(r.e, "/api/signals", "available=1", &status, NULL);
    CHECK(all && avail && strlen(avail) < strlen(all) && !strstr(avail, "\"available\":false"));
    free(all);
    free(avail);

    /* the device log, as a person shares it: no VIN serial, no network name, no server */
    char *log = api_get(r.e, "/api/support/log", NULL, &status, NULL);
    CHECK(status == 200 && log && strstr(log, "Trip ") && !strstr(log, "3VV2B7AX5JM012345") && strstr(log, "3VV2B7AX5JM******"));
    CHECK(log && !strstr(log, "Maple Street 5G") && strstr(log, "Wi-Fi connected to [network]") && !strstr(log, "gb.test"));
    free(log);
    char *dbg = api_get(r.e, "/api/support/debug", NULL, &status, NULL);
    CHECK(status == 200 && dbg && strstr(dbg, "\"kind\":\"canary-debug\"") && strstr(dbg, "\"glovebox_set\":true") && strstr(dbg, "\"reset_reason\":\"power on\""));
    CHECK(dbg && !strstr(dbg, "secret") && !strstr(dbg, "gb.test") && !strstr(dbg, "Maple Street") && !strstr(dbg, "10.0.10.50") && !strstr(dbg, "012345"));
    cJSON *d = dbg ? cJSON_Parse(dbg) : NULL;
    CHECK(d != NULL);
    cJSON_Delete(d);
    free(dbg);
    char *snap = api_get(r.e, "/api/support/snapshot", NULL, &status, NULL);
    CHECK(status == 200 && snap && strstr(snap, "\"kind\":\"canary-snapshot\"") && strstr(snap, "\"findings\":{") && strstr(snap, "\"readings\":{"));
    d = snap ? cJSON_Parse(snap) : NULL;
    CHECK(d != NULL);
    cJSON_Delete(d);
    free(snap);
    char *bundle = api_get(r.e, "/api/support/bundle", NULL, &status, NULL);
    d = bundle ? cJSON_Parse(bundle) : NULL;
    CHECK(d && cJSON_IsObject(cJSON_GetObjectItem(d, "debug")) && cJSON_IsArray(cJSON_GetObjectItem(d, "log")));
    CHECK(bundle && !strstr(bundle, "Maple Street") && !strstr(bundle, "3VV2B7AX5JM012345"));
    CHECK(d && !cJSON_GetObjectItem(d, "crash")); /* nothing said about crashes when there were none */
    cJSON_Delete(d);
    free(bundle);
    /* a crash: the log says it, the bundle has the last two, newest first, and nothing personal */
    cn_crash_keep(r.e, "CANary 0.8.0 crashed after 12 s: LoadProhibited (task \"vehicle\", core 0)\nbuild 8ce548285\nstack 0x42007788 0x42007774\n");
    cn_crash_keep(r.e, "CANary 0.8.0 restarted itself after 99 s: the network task stopped responding\nbuild 8ce548285\nbefore it:\n+1 log i Wi-Fi connected to Maple Street (10.0.10.50)\n+2 car VIN 3VV2B7AX5JM012345");
    CHECK(logged(r.e, "crashed after 12 s: LoadProhibited") && logged(r.e, "restarted itself after 99 s"));
    bundle = api_get(r.e, "/api/support/bundle", NULL, &status, NULL);
    d = bundle ? cJSON_Parse(bundle) : NULL;
    const cJSON *crash = cJSON_GetObjectItem(d, "crash");
    CHECK(cJSON_GetArraySize(crash) == 8 && strstr(cJSON_GetArrayItem(crash, 0)->valuestring, "restarted itself") &&
          strstr(cJSON_GetArrayItem(crash, 5)->valuestring, "LoadProhibited") && !strcmp(cJSON_GetArrayItem(crash, 7)->valuestring, "stack 0x42007788 0x42007774"));
    CHECK(bundle && !strstr(bundle, "Maple Street") && !strstr(bundle, "10.0.10.50") && !strstr(bundle, "012345"));
    cn_crash_keep(r.e, NULL);
    cn_crash_keep(r.e, "");
    cJSON_Delete(d);
    free(bundle);
    /* a drive's recording names only the model */
    char id[40];
    cn_strlcpy(id, r.e->trips[0].id, sizeof id);
    char path[80];
    snprintf(path, sizeof path, "/api/trips/%s/log", id);
    char *rec = api_get(r.e, path, NULL, &status, NULL);
    CHECK(status == 200 && rec && strstr(rec, "#vin 3VV2B7AX5JM******") && !strstr(rec, "012345"));
    free(rec);
    char *rec_part = api_get(r.e, path, "offset=0&length=200", &status, &total);
    CHECK(rec_part && strlen(rec_part) == 200 && total > 200 && !strstr(rec_part, "012345"));
    free(rec_part);

    /* over the phone link: a part of a file, said how big the whole is; too big without parts is refused plainly */
    static fake_phone ph;
    memset(&ph, 0, sizeof ph);
    cn_link l;
    cn_link_init(&l, r.e, phone_rx, &ph);
    ph.l = &l;
    cn_link_connected(&l, 247);
    char pair[80];
    snprintf(pair, sizeof pair, "code %s\nabcdefabcdefabcdef12", r.e->link_code);
    phone_send(&l, 'P', pair, strlen(pair));
    CHECK(l.authed);
    phone_send(&l, 'A', "GET\n/api/support\n\n\n", 20);
    CHECK(ph.kind == 'a' && !strncmp((char *)ph.buf + 5, "413\n", 4) && strstr((char *)ph.buf + 5, "in parts"));
    phone_send(&l, 'A', "GET\n/api/support\noffset=0&length=49152\n\n", 40);
    CHECK(ph.kind == 'a' && !strncmp((char *)ph.buf + 5, "200\napplication/json; total=", 28) && ph.want == 49152 + strlen("200\napplication/json; total=") + 7);
    char lq[200];
    int lql = snprintf(lq, sizeof lq, "GET\n%s\noffset=0&length=100\n\n", path);
    phone_send(&l, 'A', lq, (size_t)lql);
    CHECK(ph.kind == 'a' && !strncmp((char *)ph.buf + 5, "200\ntext/plain; total=", 22) && strstr((char *)ph.buf + 5, "#CNL 1"));
    /* the platform's own routes answer over the link too */
    phone_send(&l, 'A', "GET\n/api/system\n\n\n", 19);
    CHECK(ph.kind == 'a' && !strncmp((char *)ph.buf + 5, "200\n", 4) && strstr((char *)ph.buf + 5, "\"reset_reason\""));
    phone_send(&l, 'A', "GET\n/api/update\n\n\n", 19);
    CHECK(ph.kind == 'a' && strstr((char *)ph.buf + 5, "\"current\":\"" CN_FW_VERSION "\""));
    phone_send(&l, 'A', "GET\n/api/nonesuch\n\n\n", 21);
    CHECK(ph.kind == 'a' && !strncmp((char *)ph.buf + 5, "404\n", 4) && strstr((char *)ph.buf + 5, "older than the app"));
    cn_link_free(&l);

    /* VIN masking on its own */
    char t1[] = "#vin 3VV2B7AX5JM012345\nVIN WAUZZZ8V5KA123456 and 20261221T074211Z-a550 ABCDEFGHJKLMNPRSTUV";
    cn_redact_vin(t1, strlen(t1), "3VV2B7AX5JM012345");
    CHECK(strstr(t1, "#vin 3VV2B7AX5JM******") && strstr(t1, "WAUZZZ8V5KA******") && strstr(t1, "20261221T074211Z-a550") && strstr(t1, "ABCDEFGHJKLMNPRSTUV"));

    /* ...and in a file read in windows: the VIN at the end (a drive's summary line) and across a window's edge */
    char wpath[300];
    snprintf(wpath, sizeof(wpath), "%s/window.txt", r.dir);
    FILE *wf = fopen(wpath, "wb");
    for (int i = 0; i < 300; i++) fprintf(wf, "%d 7 %d\n", i * 20, i % 50);
    long edge = ftell(wf);
    fputs("!651710 end {\"vin\":\"3VV2B7AX5JM012345\",\"profile\":\"vw\"}\n", wf);
    fclose(wf);
    wf = fopen(wpath, "rb");
    char wbuf[64 + 2 * CN_REDACT_MARGIN], wtext[8192];
    size_t wgot, wall = 0;
    for (long at = 0;; at += 64) { /* 64-byte windows: one of them cuts the VIN in two */
        char *w = cn_file_window(wf, at, 64, wbuf, &wgot, "3VV2B7AX5JM012345");
        if (!wgot) break;
        memcpy(wtext + wall, w, wgot);
        wall += wgot;
    }
    wtext[wall] = 0;
    fclose(wf);
    CHECK(wall == (size_t)edge + strlen("!651710 end {\"vin\":\"3VV2B7AX5JM012345\",\"profile\":\"vw\"}\n"));
    CHECK(!strstr(wtext, "3VV2B7AX5JM012345") && strstr(wtext, "\"vin\":\"3VV2B7AX5JM******\"") && strstr(wtext, "0 7 0\n20 7 1\n"));
    rig_stop(&r);
}

/* ───────────── firmware updates ───────────── */

static void test_updates(void)
{
    g_test = "firmware updates";
    CHECK(cn_version_cmp("0.7.0", "0.6.0") > 0);
    CHECK(cn_version_cmp("0.10.0", "0.9.9") > 0);
    CHECK(cn_version_cmp("v1.0.0", "1.0.0") == 0);
    CHECK(cn_version_cmp("0.7.0-rc1", "0.7.0") < 0);
    CHECK(cn_version_cmp("0.7.0", "0.7.0-rc2") > 0);
    CHECK(cn_version_cmp("0.7.0-rc2", "0.7.0-rc1") > 0);
    CHECK(cn_version_cmp("0.6.9", "0.7") < 0);
    const char *json =
        "{\"tag_name\":\"v0.7.1\",\"name\":\"CANary 0.7.1\",\"html_url\":\"https://github.com/au12/CANary/releases/tag/v0.7.1\","
        "\"published_at\":\"2026-12-22T15:00:00Z\",\"prerelease\":false,\"body\":\"Notes\\n\\n### Fixed\\n- **A thing.** Fixed.\","
        "\"assets\":[{\"name\":\"canary-wican-pro-0.7.1-usb.bin\",\"size\":3000000,\"browser_download_url\":\"https://github.com/au12/CANary/releases/download/v0.7.1/canary-wican-pro-0.7.1-usb.bin\"},"
        "{\"name\":\"canary-wican-pro-0.7.1.bin\",\"size\":1884160,\"browser_download_url\":\"https://github.com/au12/CANary/releases/download/v0.7.1/canary-wican-pro-0.7.1.bin\"},"
        "{\"name\":\"SHA256SUMS\",\"size\":200,\"browser_download_url\":\"https://github.com/au12/CANary/releases/download/v0.7.1/SHA256SUMS\"}]}";
    cn_release rel;
    char why[160];
    CHECK(cn_release_parse(json, "canary-wican-pro-", &rel, why, sizeof why));
    CHECK(!strcmp(rel.version, "0.7.1") && rel.asset_size == 1884160 && strstr(rel.asset_url, "/canary-wican-pro-0.7.1.bin") && strstr(rel.sums_url, "SHA256SUMS"));
    CHECK(rel.notes && strstr(rel.notes, "### Fixed") && !strcmp(rel.published, "2026-12-22T15:00:00Z") && strstr(rel.page_url, "tag/v0.7.1"));
    free(rel.notes);
    CHECK(!cn_release_parse("{\"tag_name\":\"v0.7.1\",\"assets\":[]}", "canary-wican-pro-", &rel, why, sizeof why) && strstr(why, "no firmware file"));
    free(rel.notes);
    CHECK(!cn_release_parse("{\"tag_name\":\"nightly\"}", "canary-wican-pro-", &rel, why, sizeof why) && strstr(why, "nightly"));
    free(rel.notes);
    CHECK(!cn_release_parse("<html>", "canary-wican-pro-", &rel, why, sizeof why));
    free(rel.notes);
    const char *sums = "1111111111111111111111111111111111111111111111111111111111111111  canary-wican-pro-0.7.1-usb.bin\n"
                       "ABCDEF0123456789abcdef0123456789ABCDEF0123456789abcdef0123456789 *canary-wican-pro-0.7.1.bin\r\n";
    char hex[65];
    CHECK(cn_sums_find(sums, "canary-wican-pro-0.7.1.bin", hex) && !strcmp(hex, "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"));
    CHECK(cn_sums_find(sums, "canary-wican-pro-0.7.1-usb.bin", hex) && hex[0] == '1');
    CHECK(!cn_sums_find(sums, "canary-wican-pro-0.7.bin", hex));
    /* the setting round-trips, off unless switched on */
    cn_config c;
    cn_config_defaults(&c);
    CHECK(!c.update_check);
    CHECK(cn_config_from_json(&c, "{\"update_check\":true}") && c.update_check);
    char *js = cn_config_to_json(&c, true);
    CHECK(js && strstr(js, "\"update_check\":true"));
    free(js);
}

int main(void)
{
    static void (*const tests[])(void) = {test_util, test_bits_and_dtcs, test_expr, test_profiles, test_monitor_math,
                                          test_healthy_drive, test_profile_never_blocks, test_drive_turned_away, test_faulty_drive, test_generic_car, test_bmw, test_extras, test_adapter_requests, test_dongle_parse, test_dongle_drives, test_dongle_manners, test_dongle_reports, test_link, test_collecting, test_one_phone, test_moved, test_trace, test_clock_and_errors,
                                          test_real_car_lessons, test_ea888_more, test_power_loss, test_vehicle_report,
                                          test_parts_and_support, test_updates};
    FILE *quiet = freopen("/dev/null", "w", stderr); /* engine log chatter */
    (void)quiet;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int before = g_fails;
        tests[i]();
        printf("%s %s\n", g_fails == before ? "ok  " : "FAIL", g_test);
    }
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
