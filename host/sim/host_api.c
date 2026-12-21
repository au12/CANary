/* The simulator's own API routes (cn_platform.api): what the firmware serves outside the core, made up
 * where there is no hardware, so the pages can be tried in full. SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_platform.h"

#include "cJSON.h"

#include <stdlib.h>
#include <string.h>

static void reply(cn_api_resp *r, int status, const char *json)
{
    r->status = status;
    r->content_type = "application/json";
    cn_buf_puts(&r->body, json);
}

/* A pretend release on GitHub: the version after this one, unless CANARY_SIM_LATEST names another
 * ("none" for no newer release). Installing it only shows progress: the simulator never restarts. */
static const char *sim_latest(void)
{
    static char v[24];
    const char *env = getenv("CANARY_SIM_LATEST");
    if (env && *env) return env;
    int a = 0, b = 0, c = 0;
    sscanf(CN_FW_VERSION, "%d.%d.%d", &a, &b, &c);
    snprintf(v, sizeof(v), "%d.%d.%d", a, b, c + 1);
    return v;
}

static void update_json(host_platform *h, cn_engine *e, cn_api_resp *r)
{
    int64_t now = h->pf.mono_ms(h);
    if (h->upd_state == 1 && now - h->upd_t0 > 1200) {
        h->upd_state = 0;
        h->upd_checked = h->pf.wall_s(h);
        cn_strlcpy(h->upd_latest, sim_latest(), sizeof(h->upd_latest));
    }
    if (h->upd_state == 2) {
        h->upd_done = (long)((now - h->upd_t0) * 120); /* 1.8 MB in about 15 seconds */
        if (h->upd_done >= h->upd_total) {
            h->upd_done = h->upd_total;
            h->upd_state = 4;
            h->upd_t0 = now;
        }
    }
    if (h->upd_state == 4 && now - h->upd_t0 > 4000) {
        h->upd_state = 5;
        cn_strlcpy(h->upd_error, "The simulator does not install firmware; on a device CANary would now restart with it.", sizeof(h->upd_error));
    }
    static const char *const states[] = {"idle", "checking", "downloading", "receiving", "restarting", "failed"};
    cn_jw w;
    cn_jw_init(&w, &r->body);
    cn_jw_obj(&w);
    cn_jw_kstr(&w, "current", CN_FW_VERSION);
    cn_jw_kstr(&w, "repo", "au12/CANary");
    cn_jw_kstr(&w, "state", states[h->upd_state]);
    cn_jw_kstr(&w, "error", h->upd_error);
    cn_jw_kbool(&w, "online", e->net.connected && !e->net.via_phone);
    cn_jw_kbool(&w, "parked", e->vs != CN_VS_RUN);
    cn_jw_kbool(&w, "auto", e->cfg.update_check);
    cn_jw_kint(&w, "checked_at", h->upd_checked);
    cn_jw_kint(&w, "done", h->upd_done);
    cn_jw_kint(&w, "total", h->upd_total);
    cn_jw_kint(&w, "chunk", 24576);
    if (h->upd_latest[0] && strcmp(h->upd_latest, "none") != 0) {
        cn_jw_key(&w, "latest");
        cn_jw_obj(&w);
        char name[48], page[120];
        snprintf(name, sizeof(name), "CANary %s", h->upd_latest);
        snprintf(page, sizeof(page), "https://github.com/au12/CANary/releases/tag/v%s", h->upd_latest);
        cn_jw_kstr(&w, "version", h->upd_latest);
        cn_jw_kstr(&w, "name", name);
        cn_jw_kstr(&w, "published", "2026-12-22T15:00:00Z");
        cn_jw_kint(&w, "size", 1884160);
        cn_jw_kstr(&w, "notes", "A pretend release, made up by the simulator.\n\n### Fixed\n- **Something small.** So the page has notes to show.");
        cn_jw_kstr(&w, "page", page);
        cn_jw_end_obj(&w);
        cn_jw_kbool(&w, "newer", cn_version_cmp(h->upd_latest, CN_FW_VERSION) > 0);
    } else {
        cn_jw_key(&w, "latest");
        cn_jw_null(&w);
        cn_jw_kbool(&w, "newer", false);
    }
    cn_jw_end_obj(&w);
}

bool host_api(void *ctx, const cn_api_req *req, cn_api_resp *r)
{
    host_platform *h = ctx;
    cn_engine *e = h->engine;
    bool post = !strcmp(req->method, "POST");
    const char *p = req->path;
    if (!post && !strcmp(p, "/api/system")) {
        char sys[600];
        snprintf(sys, sizeof(sys),
                 "{\"fw\":\"%s\",\"build\":\"simulator\",\"idf\":\"host\",\"board\":\"%s\",\"device\":\"%s\",\"recovery\":false,"
                 "\"reset_reason\":\"power on\",\"partition\":\"ota_0\",\"heap_free\":182344,\"heap_min\":141200,\"psram_free\":7912448,"
                 "\"obd_chip\":\"MIC3624 v2.3.19\",\"sd_card\":\"SD32G 29.7 GB\",\"sd_mounted\":true,\"uptime_s\":%lld}",
                 CN_FW_VERSION, e ? e->board : "simulator", e ? e->device_id : "", e ? (long long)((h->pf.mono_ms(h) - e->boot_mono) / 1000) : 0LL);
        reply(r, 200, sys);
        return true;
    }
    if (!post && !strcmp(p, "/api/wifi/scan")) {
        reply(r, 200, "{\"networks\":[{\"ssid\":\"HomeNet\",\"rssi\":-48,\"secure\":true},{\"ssid\":\"HomeNet-Guest\",\"rssi\":-55,\"secure\":true},"
                      "{\"ssid\":\"Garage\",\"rssi\":-71,\"secure\":true},{\"ssid\":\"xfinitywifi\",\"rssi\":-83,\"secure\":false}]}");
        return true;
    }
    if (post && !strcmp(p, "/api/ap")) {
        reply(r, 200, "{\"ok\":true}");
        return true;
    }
    if (!e || strncmp(p, "/api/update", 11) != 0) return false;
    int64_t now = h->pf.mono_ms(h);
    if (!post && !strcmp(p, "/api/update")) {
        update_json(h, e, r);
    } else if (post && !strcmp(p, "/api/update/check")) {
        if (!e->net.connected || e->net.via_phone) {
            reply(r, 409, "{\"ok\":false,\"error\":\"CANary is not on Wi-Fi with internet, so it cannot reach GitHub.\"}");
        } else {
            h->upd_state = 1;
            h->upd_t0 = now;
            h->upd_error[0] = 0;
            reply(r, 200, "{\"ok\":true}");
        }
    } else if (post && !strcmp(p, "/api/update/install")) {
        if (e->vs == CN_VS_RUN) {
            reply(r, 409, "{\"ok\":false,\"error\":\"Install it when the car is parked: CANary restarts to finish.\"}");
        } else if (!h->upd_latest[0] || cn_version_cmp(h->upd_latest, CN_FW_VERSION) <= 0) {
            reply(r, 409, "{\"ok\":false,\"error\":\"There is no newer version to install. Check again first.\"}");
        } else {
            h->upd_state = 2;
            h->upd_t0 = now;
            h->upd_done = 0;
            h->upd_total = 1884160;
            h->upd_error[0] = 0;
            reply(r, 200, "{\"ok\":true}");
        }
    } else if (post && !strcmp(p, "/api/update/begin")) {
        cJSON *d = cJSON_Parse(req->body ? req->body : "");
        const cJSON *sz = cJSON_GetObjectItemCaseSensitive(d, "size");
        h->upd_total = cJSON_IsNumber(sz) ? (long)sz->valuedouble : 0;
        cJSON_Delete(d);
        if (h->upd_total < 65536) {
            reply(r, 400, "{\"ok\":false,\"error\":\"That is too small to be firmware.\"}");
        } else {
            h->upd_state = 3;
            h->upd_done = 0;
            h->upd_error[0] = 0;
            reply(r, 200, "{\"ok\":true,\"chunk\":24576}");
        }
    } else if (post && !strcmp(p, "/api/update/chunk")) {
        char off[24] = "0";
        cn_query_get(req->query, "offset", off, sizeof(off));
        if (h->upd_state != 3 || atol(off) != h->upd_done) {
            reply(r, 409, "{\"ok\":false,\"error\":\"That piece is out of order; start the update again.\"}");
        } else {
            size_t n = req->body_len * 3 / 4; /* base64 */
            h->upd_done += (long)n;
            char buf[64];
            snprintf(buf, sizeof(buf), "{\"ok\":true,\"next\":%ld}", h->upd_done);
            reply(r, 200, buf);
        }
    } else if (post && !strcmp(p, "/api/update/finish")) {
        h->upd_state = 4;
        h->upd_t0 = now;
        reply(r, 200, "{\"ok\":true}");
    } else if (post && !strcmp(p, "/api/update/abort")) {
        h->upd_state = 0;
        h->upd_done = h->upd_total = 0;
        reply(r, 200, "{\"ok\":true}");
    } else {
        return false;
    }
    return true;
}
