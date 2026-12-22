/* Vehicle profiles: built into the firmware, with optional extras and
 * overrides from the SD card (/sdcard/canary/profiles/<id>.json).
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "app.h"

#include "cJSON.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *id;
    const char *json;
    const char *about; /* its entry in the list of profiles */
    const char *match; /* and in the list of which car it is for */
} fw_profile;
extern const fw_profile g_fw_profiles[];
extern const int g_fw_profile_count;

#define SD_DIR "/sdcard/canary/profiles"

static bool valid_id(const char *id)
{
    if (!*id || strlen(id) > 39) return false;
    for (const char *c = id; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' || *c == '_')) return false;
    return true;
}

/* A profile from the card has to be read for its entry; the built-in ones come with theirs (tools/gen_assets.py). */
static void entry_from(cn_jw *w, const char *id, const char *json, bool matches)
{
    cJSON *d = cJSON_Parse(json);
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(d, "name"), *desc = cJSON_GetObjectItemCaseSensitive(d, "description");
    cn_jw_obj(w);
    cn_jw_kstr(w, "id", id);
    if (matches) {
        char *m = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(d, "match"));
        cn_jw_key(w, "match");
        cn_jw_raw(w, m ? m : "{}");
        free(m);
    } else {
        cn_jw_kstr(w, "name", cJSON_IsString(name) ? name->valuestring : id);
        cn_jw_kstr(w, "description", cJSON_IsString(desc) ? desc->valuestring : "");
        cn_jw_kbool(w, "user", true);
    }
    cn_jw_end_obj(w);
    cJSON_Delete(d);
}

static char *from_card(const char *id)
{
    if (!sd_mounted()) return NULL;
    char path[120];
    snprintf(path, sizeof(path), SD_DIR "/%s.json", id);
    return cn_read_file(path, NULL);
}

/* The list of profiles, or (matches) which car each is for. */
static char *list(bool matches)
{
    cn_buf b;
    cn_buf_init(&b);
    cn_jw w;
    cn_jw_init(&w, &b);
    cn_jw_arr(&w);
    for (int i = 0; i < g_fw_profile_count; i++) {
        /* a copy on the card takes a built-in profile's place, with what it says about the car; it keeps its name in the list */
        char *json = matches ? from_card(g_fw_profiles[i].id) : NULL;
        if (json) entry_from(&w, g_fw_profiles[i].id, json, matches);
        else cn_jw_raw(&w, matches ? g_fw_profiles[i].match : g_fw_profiles[i].about);
        free(json);
    }
    DIR *d = sd_mounted() ? opendir(SD_DIR) : NULL;
    struct dirent *de;
    while (d && (de = readdir(d))) {
        char pid[40];
        size_t n = strlen(de->d_name);
        if (n < 6 || n - 5 >= sizeof(pid) || strcmp(de->d_name + n - 5, ".json") != 0) continue;
        memcpy(pid, de->d_name, n - 5);
        pid[n - 5] = 0;
        bool builtin = false;
        for (int i = 0; i < g_fw_profile_count; i++)
            if (!strcmp(g_fw_profiles[i].id, pid)) builtin = true;
        if (builtin || !valid_id(pid)) continue;
        char *json = from_card(pid);
        if (json) entry_from(&w, pid, json, matches);
        free(json);
    }
    if (d) closedir(d);
    cn_jw_end_arr(&w);
    return cn_buf_take(&b);
}

char *fw_profile_loader(void *ctx, const char *id)
{
    (void)ctx;
    if (!strcmp(id, CN_PROFILE_INDEX)) return list(false);
    if (!strcmp(id, CN_PROFILE_MATCHES)) return list(true);
    if (!valid_id(id)) return NULL;
    char *json = from_card(id);
    if (json) return json;
    for (int i = 0; i < g_fw_profile_count; i++)
        if (!strcmp(g_fw_profiles[i].id, id)) return strdup(g_fw_profiles[i].json);
    return NULL;
}
