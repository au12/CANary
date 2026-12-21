/* Runs a profile's checks over a recorded drive, with the engine's own check and expression code:
 * "what would these checks have said about that drive?". For working on profiles with real recordings.
 *
 *   canary-replay LOG.cnl [--profiles DIR] [--profile ID] [--tuned] [--alias NEW=OLD[*FACTOR]]... [--json]
 *
 * The profile defaults to the one named in the recording. A reading the profile has under a new id can
 * be taken from the recording's old one with --alias (fuel_rate=fuel_cons, boost_target=map_cmd*0.1).
 * Readings are held until they go stale, as the device and Glovebox do; calculated readings are worked
 * out again every half second from the rest.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "host_platform.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_COLS 2048
#define MAX_ALIAS 32

typedef struct {
    char to[CN_ID_LEN], from[CN_ID_LEN];
    double factor;
} alias_t;

int main(int argc, char **argv)
{
    const char *log = NULL, *profiles = "profiles", *profile_id = NULL;
    bool tuned = false, json = false;
    alias_t alias[MAX_ALIAS];
    int nalias = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--profiles") && i + 1 < argc) profiles = argv[++i];
        else if (!strcmp(argv[i], "--profile") && i + 1 < argc) profile_id = argv[++i];
        else if (!strcmp(argv[i], "--tuned")) tuned = true;
        else if (!strcmp(argv[i], "--json")) json = true;
        else if (!strcmp(argv[i], "--alias") && i + 1 < argc && nalias < MAX_ALIAS) {
            char buf[80];
            cn_strlcpy(buf, argv[++i], sizeof(buf));
            char *eq = strchr(buf, '='), *star = eq ? strchr(eq, '*') : NULL;
            if (!eq) continue;
            *eq = 0;
            if (star) *star = 0;
            cn_strlcpy(alias[nalias].to, buf, sizeof(alias[nalias].to));
            cn_strlcpy(alias[nalias].from, eq + 1, sizeof(alias[nalias].from));
            alias[nalias].factor = star ? atof(star + 1) : 1.0;
            nalias++;
        } else if (argv[i][0] != '-') log = argv[i];
    }
    if (!log) {
        fprintf(stderr, "usage: canary-replay LOG.cnl [--profiles DIR] [--profile ID] [--tuned] [--alias NEW=OLD[*FACTOR]] [--json]\n");
        return 2;
    }
    FILE *f = fopen(log, "r");
    if (!f) {
        perror(log);
        return 1;
    }
    static char line[8192];
    char logged_profile[48] = "";
    static char col_id[MAX_COLS][CN_ID_LEN];
    int ncols = 0;
    long data_start = 0;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] != '#') break;
        data_start = ftell(f);
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, "#profile ", 9)) sscanf(line + 9, "%47s", logged_profile);
        else if (!strncmp(line, "#sig ", 5)) {
            int n;
            char id[CN_ID_LEN];
            if (sscanf(line + 5, "%d %27s", &n, id) == 2 && n >= 0 && n < MAX_COLS) {
                cn_strlcpy(col_id[n], id, sizeof(col_id[n]));
                if (n >= ncols) ncols = n + 1;
            }
        }
    }
    char err[160] = "";
    cn_profile *p = cn_profile_load_ex(profile_id ? profile_id : logged_profile, host_profile_loader, (void *)profiles, tuned, err, sizeof(err));
    if (!p) {
        fprintf(stderr, "profile: %s\n", err);
        return 1;
    }
    /* recording column -> profile signal, with factors for aliased ones */
    static int map[MAX_COLS];
    static double factor[MAX_COLS];
    for (int c = 0; c < ncols; c++) {
        map[c] = cn_profile_signal_index(p, col_id[c]);
        factor[c] = 1.0;
        for (int a = 0; a < nalias; a++) {
            if (strcmp(alias[a].from, col_id[c]) != 0) continue;
            int to = cn_profile_signal_index(p, alias[a].to);
            if (to >= 0) {
                map[c] = to;
                factor[c] = alias[a].factor;
            }
        }
    }
    int ns = p->nsignals;
    double *held = malloc(sizeof(double) * (size_t)ns), *vars = malloc(sizeof(double) * (size_t)ns);
    int64_t *at = malloc(sizeof(int64_t) * (size_t)ns);
    bool *calc = calloc((size_t)ns, sizeof(bool)), *seen = calloc((size_t)ns, sizeof(bool));
    for (int i = 0; i < ns; i++) {
        held[i] = NAN;
        at[i] = INT64_MIN / 2;
        /* a reading with a calculation among its sources is worked out here, unless the recording has it */
        for (int k = 0; k < p->signals[i].nsrc; k++)
            if (p->signals[i].src[k].kind == CN_SRC_CALC) calc[i] = true;
    }
    for (int c = 0; c < ncols; c++)
        if (map[c] >= 0) calc[map[c]] = false;
    cn_monitors_reset(p);
    fseek(f, data_start, SEEK_SET);
    int64_t next_tick = 500, last_t = 0;
    long samples = 0;
    for (;;) {
        bool more = fgets(line, sizeof(line), f) != NULL;
        int64_t t = 0;
        int col = -1;
        double v = NAN;
        if (more && line[0] >= '0' && line[0] <= '9') {
            long long tt;
            if (sscanf(line, "%lld %d %lf", &tt, &col, &v) != 3) continue;
            t = tt;
        } else if (more) {
            continue; /* events */
        } else {
            t = last_t + 1;
        }
        while (next_tick <= t) {
            for (int i = 0; i < ns; i++) {
                int stale = cn_rate_stale_ms[p->signals[i].rate];
                vars[i] = (!isnan(held[i]) && (stale == 0 || next_tick - at[i] <= stale)) ? held[i] : NAN;
            }
            for (int i = 0; i < ns; i++) {
                if (!calc[i]) continue;
                for (int k = 0; k < p->signals[i].nsrc; k++) {
                    cn_source *s = &p->signals[i].src[k];
                    if (s->kind != CN_SRC_CALC) continue;
                    double r = cn_expr_eval(s->calc, vars);
                    if (!isnan(r)) {
                        vars[i] = r;
                        break;
                    }
                }
            }
            cn_monitors_tick(p, vars, next_tick / 1000.0, 0.5);
            next_tick += 500;
        }
        if (!more) break;
        last_t = t;
        if (col < 0 || col >= ncols || map[col] < 0) continue;
        int i = map[col];
        cn_signal *s = &p->signals[i];
        v *= factor[col];
        if (s->has_range && (v < s->lo || v > s->hi)) continue;
        held[i] = v;
        at[i] = t;
        seen[i] = true;
        samples++;
    }
    fclose(f);
    double dur = last_t / 1000.0;
    cn_monitors_evaluate(p, dur);
    if (json) printf("{\"log\":\"%s\",\"profile\":\"%s\",\"duration_s\":%.0f,\"checks\":[", log, p->id, dur);
    else printf("%s: %.0f min, %ld readings, profile %s%s\n", log, dur / 60, samples, p->id, tuned ? " (tuned)" : "");
    int shown = 0;
    for (int m = 0; m < p->nmonitors; m++) {
        cn_monitor *mo = &p->monitors[m];
        char text[220];
        cn_monitor_text(mo, text, sizeof(text));
        const char *status = cn_sev_name(mo->status);
        bool stuck = mo->status == CN_SEV_NODATA && mo->stuck_sig >= 0 && mo->stuck_s >= mo->min_time_s;
        if (stuck) {
            status = "stuck";
            snprintf(text, sizeof(text), "Not judged: %s never changed", p->signals[mo->stuck_sig].name);
        } else if (mo->status == CN_SEV_NODATA && mo->n == 0) {
            status = "nodata";
            snprintf(text, sizeof(text), "never counted");
        }
        if (json)
            printf("%s{\"id\":\"%s\",\"status\":\"%s\",\"value\":%s%.4g,\"n\":%u}", shown++ ? "," : "", mo->id, status,
                   mo->has_result ? "" : "null,\"x\":", mo->has_result ? mo->result : 0.0, (unsigned)mo->n);
        else
            printf("  %-9s %-26s %s\n", status, mo->id, text);
    }
    if (json) printf("]}\n");
    free(held);
    free(vars);
    free(at);
    free(calc);
    free(seen);
    cn_profile_free(p);
    return 0;
}
