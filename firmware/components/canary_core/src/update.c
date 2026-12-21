/* Firmware updates from GitHub: reading a release and comparing versions. Downloading and flashing are
 * the platform's (firmware/main/update.c); these parts run in the tests too.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "canary/core.h"

#include "cJSON.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* 1.2.3, 1.2.3-rc1, v1.2.3: numbers compared as numbers; a version with a suffix comes before the same
 * version without one; suffixes are compared as text. */
int cn_version_cmp(const char *a, const char *b)
{
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;
    for (int part = 0; part < 3; part++) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    bool sa = *a == '-', sb = *b == '-';
    if (sa != sb) return sa ? -1 : 1;
    if (!sa) return 0;
    int c = strcmp(a, b);
    return c < 0 ? -1 : c > 0 ? 1 : 0;
}

static void str_of(const cJSON *o, const char *k, char *out, size_t n)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    out[0] = 0;
    if (cJSON_IsString(v)) {
        cn_strlcpy(out, v->valuestring, n);
        cn_utf8_clean(out);
    }
}

bool cn_release_parse(const char *json, const char *asset_prefix, cn_release *out, char *why, size_t why_len)
{
    memset(out, 0, sizeof(*out));
    cJSON *d = cJSON_Parse(json ? json : "");
    if (!cJSON_IsObject(d)) {
        cJSON_Delete(d);
        snprintf(why, why_len, "GitHub's answer could not be read.");
        return false;
    }
    char tag[32];
    str_of(d, "tag_name", tag, sizeof(tag));
    const char *v = tag[0] == 'v' || tag[0] == 'V' ? tag + 1 : tag;
    bool ok = isdigit((unsigned char)v[0]) != 0;
    for (const char *c = v; ok && *c; c++) ok = isalnum((unsigned char)*c) || *c == '.' || *c == '-';
    if (!ok) {
        cJSON_Delete(d);
        snprintf(why, why_len, "The newest release has no version number CANary understands (\"%s\").", tag);
        return false;
    }
    cn_strlcpy(out->version, v, sizeof(out->version));
    str_of(d, "name", out->name, sizeof(out->name));
    if (!out->name[0]) snprintf(out->name, sizeof(out->name), "CANary %s", out->version);
    str_of(d, "published_at", out->published, sizeof(out->published));
    str_of(d, "html_url", out->page_url, sizeof(out->page_url));
    out->prerelease = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "prerelease"));
    const cJSON *body = cJSON_GetObjectItemCaseSensitive(d, "body");
    if (cJSON_IsString(body)) {
        size_t n = strlen(body->valuestring);
        if (n > 12000) n = 12000; /* the notes of one release; a long list is cut */
        out->notes = malloc(n + 1);
        if (out->notes) {
            memcpy(out->notes, body->valuestring, n);
            out->notes[n] = 0;
            cn_utf8_clean(out->notes);
        }
    }
    char want[96];
    snprintf(want, sizeof(want), "%s%s.bin", asset_prefix, out->version);
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(d, "assets"), *a;
    cJSON_ArrayForEach(a, assets)
    {
        char name[96], url[256];
        str_of(a, "name", name, sizeof(name));
        str_of(a, "browser_download_url", url, sizeof(url));
        if (!url[0] || strncmp(url, "https://", 8) != 0) continue;
        if (!strcmp(name, want)) {
            cn_strlcpy(out->asset_url, url, sizeof(out->asset_url));
            const cJSON *size = cJSON_GetObjectItemCaseSensitive(a, "size");
            out->asset_size = cJSON_IsNumber(size) ? (long)size->valuedouble : 0;
        } else if (!strcmp(name, "SHA256SUMS")) {
            cn_strlcpy(out->sums_url, url, sizeof(out->sums_url));
        }
    }
    cJSON_Delete(d);
    if (!out->asset_url[0]) {
        snprintf(why, why_len, "Release %s has no firmware file for this device (%s).", out->version, want);
        return false;
    }
    if (!out->sums_url[0]) {
        snprintf(why, why_len, "Release %s has no checksum file, so its firmware cannot be checked.", out->version);
        return false;
    }
    return true;
}

bool cn_sums_find(const char *sums, const char *name, char hex[65])
{
    size_t nl = strlen(name);
    for (const char *line = sums; line && *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        /* "<64 hex>  <name>" or "<64 hex> *<name>" (binary mode) */
        if (len >= 66 + nl) {
            bool ok = true;
            for (int i = 0; i < 64 && ok; i++) ok = isxdigit((unsigned char)line[i]) != 0;
            const char *n = line + 64;
            while (ok && (*n == ' ' || *n == '*') && n < line + len) n++;
            size_t rest = (size_t)(line + len - n);
            while (rest && (n[rest - 1] == '\r' || n[rest - 1] == ' ')) rest--;
            if (ok && rest == nl && !memcmp(n, name, nl)) {
                for (int i = 0; i < 64; i++) hex[i] = (char)tolower((unsigned char)line[i]);
                hex[64] = 0;
                return true;
            }
        }
        line = end ? end + 1 : NULL;
    }
    return false;
}
