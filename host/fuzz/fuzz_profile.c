/* Vehicle profiles: any JSON as a profile (inheriting from the real ones), then a few
 * ticks of the checks with odd values. */
#include "fuzz_common.h"

#include <stdio.h>

static const char *g_doc;

static char *loader(void *ctx, const char *id)
{
    if (!strcmp(id, "fuzz")) return strdup(g_doc);
    char path[256];
    snprintf(path, sizeof(path), "%s/%s.json", PROFILES_DIR, id);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = malloc((size_t)len + 1);
    s[fread(s, 1, (size_t)len, f)] = 0;
    fclose(f);
    return s;
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    fz_in in = {d, n};
    uint8_t seed = fz_u8(&in);
    char *doc = fz_part(&in);
    g_doc = doc;
    char err[160];
    (void)cn_profile_match_vin(doc, "WVGBV7AX5JK000001");
    cn_profile *p = cn_profile_load("fuzz", loader, NULL, err, sizeof(err));
    if (p) {
        int nv = p->nsignals > 0 ? p->nsignals : 1;
        double *vars = calloc((size_t)nv, sizeof(double));
        cn_monitors_reset(p);
        for (int t = 0; t < 6; t++) {
            for (int i = 0; i < p->nsignals; i++) vars[i] = (seed & 1) ? fz_dbl(&in) : 20 + i + t;
            cn_monitors_tick(p, vars, t * 0.5, 0.5);
        }
        cn_monitors_evaluate(p, 3);
        for (int i = 0; i < p->nmonitors; i++) {
            char text[200];
            cn_monitor_text(&p->monitors[i], text, sizeof(text));
            (void)cn_monitor_headline(&p->monitors[i]);
        }
        (void)cn_profile_signal_index(p, "rpm");
        free(vars);
        cn_profile_free(p);
    }
    free(doc);
    return 0;
}
