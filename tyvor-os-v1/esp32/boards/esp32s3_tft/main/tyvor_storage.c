#include "tyvor_storage.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "esp_littlefs.h"
#include "esp_log.h"

static const char *TAG = "TYVOR-LFS";

#define TYVOR_LFS_MOUNT       "/tyvor"
#define TYVOR_LFS_MODELS_PATH "/tyvor/models.bin"
#define TYVOR_LFS_TMP_PATH    "/tyvor/models.tmp"
#define TYVOR_MODELS_MAGIC    0x54594D32u /* "TYM2" */

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t count;
    uint32_t struct_size;
} tyvor_models_file_hdr_t;

const tyvor_os_model_profile_t k_os_models_default[4] = {
    {"CRU",   "CRU Cruiser",    "CRUISE", "19.00 V", "4CH ACRO",   400, 250, 0x3B82C4, 0xEAB308, 0, 1, 2, {TYVOR_WIDGET_VOLT, TYVOR_WIDGET_MODE, TYVOR_WIDGET_SAT, TYVOR_WIDGET_AUX58, TYVOR_WIDGET_ARM, TYVOR_WIDGET_TIMER, TYVOR_WIDGET_L_STICK, TYVOR_WIDGET_CH14, TYVOR_WIDGET_R_STICK}, {0, 0, 1, 0, 0, 1, 0, 3, 2}, 1, 0, 0},
    {"QUAD",  "QUAD Freestyle", "ANGLE",  "0.00V",   "4CH EXPO",   250, 500, 0x0284C7, 0xF59E0B, 1, 1, 2, {TYVOR_WIDGET_VOLT, TYVOR_WIDGET_MODE, TYVOR_WIDGET_SAT, TYVOR_WIDGET_AUX58, TYVOR_WIDGET_ARM, TYVOR_WIDGET_TIMER, TYVOR_WIDGET_L_STICK, TYVOR_WIDGET_CH14, TYVOR_WIDGET_R_STICK}, {0, 0, 1, 0, 0, 1, 0, 3, 2}, 1, 0, 0},
    {"FIXED", "FIXED Wing",     "STAB",   "0.00V",   "ELEVON MIX", 100, 150, 0x10B981, 0xF59E0B, 2, 1, 2, {TYVOR_WIDGET_VOLT, TYVOR_WIDGET_MODE, TYVOR_WIDGET_SAT, TYVOR_WIDGET_AUX58, TYVOR_WIDGET_ARM, TYVOR_WIDGET_TIMER, TYVOR_WIDGET_L_STICK, TYVOR_WIDGET_CH14, TYVOR_WIDGET_R_STICK}, {0, 0, 1, 0, 0, 1, 0, 3, 2}, 1, 0, 1},
    {"VTAIL", "VTAIL Glider",   "GLIDE",  "0.00V",   "V-TAIL MIX", 100, 250, 0x8B5CF6, 0xF59E0B, 3, 1, 2, {TYVOR_WIDGET_L_STICK, TYVOR_WIDGET_VOLT, TYVOR_WIDGET_AUX58, TYVOR_WIDGET_SAT, TYVOR_WIDGET_R_STICK, TYVOR_WIDGET_ALT, TYVOR_WIDGET_MODE, TYVOR_WIDGET_ARM, TYVOR_WIDGET_TIMER}, {0, 0, 0, 1, 2, 2, 3, 0, 1}, 1, 0, 4},
};

tyvor_os_model_profile_t k_os_models[TYVOR_MAX_MODELS];
int os_model_count   = 4;
int os_active_model  = 0;
int os_viewed_model  = 0;
int os_pending_model = 0;

static int lfs_mounted = 0;

void tyvor_models_reset_defaults(void) {
    memset(k_os_models, 0, sizeof(k_os_models));
    memcpy(k_os_models, k_os_models_default, sizeof(k_os_models_default));
    os_model_count   = 4;
    os_active_model  = 0;
    os_viewed_model  = 0;
    os_pending_model = 0;
}

int tyvor_storage_init(void) {
    tyvor_models_reset_defaults();

    esp_vfs_littlefs_conf_t conf = {
        .base_path = TYVOR_LFS_MOUNT,
        .partition_label = "ui_assets",
        .format_if_mount_failed = true,
        .dont_mount = false,
    };
    esp_err_t ret = esp_vfs_littlefs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS mount failed (%s) — running with RAM defaults", esp_err_to_name(ret));
        lfs_mounted = 0;
        return -1;
    }
    lfs_mounted = 1;

    size_t total = 0, used = 0;
    if (esp_littlefs_info("ui_assets", &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS ready at %s: %u KB used / %u KB total",
                 TYVOR_LFS_MOUNT, (unsigned)(used / 1024u), (unsigned)(total / 1024u));
    }

    if (tyvor_models_load() != 0) {
        ESP_LOGI(TAG, "Seeding 4 default models into LittleFS");
        (void)tyvor_models_save();
    }
    return 0;
}

int tyvor_models_save(void) {
    if (!lfs_mounted) return -1;
    if (os_model_count < 1) os_model_count = 1;
    if (os_model_count > TYVOR_MAX_MODELS) os_model_count = TYVOR_MAX_MODELS;

    FILE *f = fopen(TYVOR_LFS_TMP_PATH, "wb");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open %s for write", TYVOR_LFS_TMP_PATH);
        return -1;
    }
    tyvor_models_file_hdr_t hdr = {
        .magic       = TYVOR_MODELS_MAGIC,
        .version     = 2u,
        .count       = (uint16_t)os_model_count,
        .struct_size = (uint32_t)sizeof(tyvor_os_model_profile_t),
    };
    size_t w1 = fwrite(&hdr, sizeof(hdr), 1, f);
    size_t w2 = fwrite(k_os_models, sizeof(tyvor_os_model_profile_t), (size_t)os_model_count, f);
    fflush(f);
    fclose(f);

    if (w1 != 1 || w2 != (size_t)os_model_count) {
        unlink(TYVOR_LFS_TMP_PATH);
        return -1;
    }
    unlink(TYVOR_LFS_MODELS_PATH);
    if (rename(TYVOR_LFS_TMP_PATH, TYVOR_LFS_MODELS_PATH) != 0) {
        ESP_LOGE(TAG, "Atomic rename failed");
        return -1;
    }
    ESP_LOGI(TAG, "Saved %d dynamic models to LittleFS", os_model_count);
    return 0;
}

int tyvor_models_load(void) {
    if (!lfs_mounted) return -1;
    FILE *f = fopen(TYVOR_LFS_MODELS_PATH, "rb");
    if (!f) return -1;

    tyvor_models_file_hdr_t hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1 ||
        hdr.magic != TYVOR_MODELS_MAGIC ||
        hdr.struct_size != (uint32_t)sizeof(tyvor_os_model_profile_t) ||
        hdr.count < 1u || hdr.count > TYVOR_MAX_MODELS) {
        fclose(f);
        return -1;
    }
    tyvor_os_model_profile_t tmp[TYVOR_MAX_MODELS];
    memset(tmp, 0, sizeof(tmp));
    if (fread(tmp, sizeof(tyvor_os_model_profile_t), hdr.count, f) != hdr.count) {
        fclose(f);
        return -1;
    }
    fclose(f);

    memcpy(k_os_models, tmp, sizeof(tmp));
    os_model_count = (int)hdr.count;
    if (os_active_model >= os_model_count) os_active_model = 0;
    if (os_viewed_model >= os_model_count) os_viewed_model = os_active_model;
    ESP_LOGI(TAG, "Loaded %d dynamic models from LittleFS", os_model_count);
    return 0;
}

int tyvor_model_add_from_template(int template_idx) {
    if (os_model_count >= TYVOR_MAX_MODELS) return -1;
    int t = template_idx & 3;
    int idx = os_model_count;
    unsigned num = (unsigned)((idx + 1) & 0x1F);
    k_os_models[idx] = k_os_models_default[t];
    char bname[12];
    snprintf(bname, sizeof(bname), "%.7s", k_os_models_default[t].tab_name);
    snprintf(k_os_models[idx].tab_name, sizeof(k_os_models[idx].tab_name), "%.7s%u", bname, num);
    snprintf(k_os_models[idx].full_title, sizeof(k_os_models[idx].full_title), "%.16s #%u", bname, num);
    os_model_count++;
    (void)tyvor_models_save();
    return idx;
}

int tyvor_model_duplicate(int src_idx) {
    if (os_model_count >= TYVOR_MAX_MODELS) return -1;
    if (src_idx < 0 || src_idx >= os_model_count) return -1;
    int idx = os_model_count;
    unsigned num = (unsigned)((idx + 1) & 0x1F);
    k_os_models[idx] = k_os_models[src_idx];
    char bname[12];
    snprintf(bname, sizeof(bname), "%.7s", k_os_models[src_idx].tab_name);
    snprintf(k_os_models[idx].tab_name, sizeof(k_os_models[idx].tab_name), "%.7s%u", bname, num);
    snprintf(k_os_models[idx].full_title, sizeof(k_os_models[idx].full_title), "%.16s #%u", bname, num);
    os_model_count++;
    (void)tyvor_models_save();
    return idx;
}

int tyvor_model_delete(int idx) {
    if (os_model_count <= 1) return -1; /* Always keep at least 1 model */
    if (idx < 0 || idx >= os_model_count) return -1;

    for (int i = idx; i < os_model_count - 1; ++i) {
        k_os_models[i] = k_os_models[i + 1];
    }
    os_model_count--;
    if (os_active_model >= os_model_count) os_active_model = os_model_count - 1;
    else if (os_active_model > idx) os_active_model--;
    if (os_viewed_model >= os_model_count) os_viewed_model = os_model_count - 1;
    (void)tyvor_models_save();
    return os_viewed_model;
}

int tyvor_model_rename(int idx, const char *new_name) {
    if (idx < 0 || idx >= os_model_count || !new_name || !new_name[0]) return -1;
    snprintf(k_os_models[idx].tab_name, sizeof(k_os_models[idx].tab_name), "%.11s", new_name);
    snprintf(k_os_models[idx].full_title, sizeof(k_os_models[idx].full_title), "%.23s", new_name);
    (void)tyvor_models_save();
    return 0;
}

void tyvor_storage_get_info(uint32_t *total_kb, uint32_t *used_kb) {
    size_t t = 0, u = 0;
    if (lfs_mounted && esp_littlefs_info("ui_assets", &t, &u) == ESP_OK) {
        if (total_kb) *total_kb = (uint32_t)(t / 1024u);
        if (used_kb)  *used_kb  = (uint32_t)(u / 1024u);
    } else {
        if (total_kb) *total_kb = 0u;
        if (used_kb)  *used_kb  = 0u;
    }
}
