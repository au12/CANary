/* Settings: any JSON in; what comes out must read back to the same settings. */
#include "fuzz_common.h"

#include <stdio.h>

int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
    char *s = fz_str(d, n);
    cn_config a, b;
    cn_config_defaults(&a);
    cn_config_from_json(&a, s);
    char *out = cn_config_to_json(&a, false);
    if (!out) abort();
    if (!fz_utf8_ok((const unsigned char *)out, strlen(out))) abort();
    cn_config_defaults(&b);
    if (!cn_config_from_json(&b, out)) abort();
    char *again = cn_config_to_json(&b, false);
    if (strcmp(out, again) != 0) {
        fprintf(stderr, "not stable:\n%s\n%s\n", out, again);
        abort();
    }
    free(cn_config_to_json(&a, true));
    free(out);
    free(again);
    free(s);
    return 0;
}
