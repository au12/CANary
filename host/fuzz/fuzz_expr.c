/* Expressions: compile anything, evaluate with odd inputs. */
#include "fuzz_common.h"

static int resolve(void *ctx, const char *name)
{
    if (!name[0] || strlen(name) > 24) return -1;
    return (int)((unsigned char)name[0] % 8);
}
static void touch(void *ctx, int var)
{
    if (var < 0 || var >= 8) abort();
}

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    fz_in in = {d, n};
    double vars[8];
    for (int i = 0; i < 8; i++) vars[i] = fz_dbl(&in);
    char *src = fz_str(in.d, in.n);
    char err[96];
    cn_expr *e = cn_expr_compile(src, resolve, NULL, err, sizeof(err));
    if (e) {
        (void)cn_expr_eval(e, vars);
        cn_expr_vars(e, touch, NULL);
        cn_expr_free(e);
    } else if (!memchr(err, 0, sizeof(err))) {
        abort();
    }
    free(src);
    return 0;
}
