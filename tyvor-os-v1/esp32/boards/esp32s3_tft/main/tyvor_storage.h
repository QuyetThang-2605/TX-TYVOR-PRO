#pragma once

#include <stdint.h>
#include <stddef.h>

#define TYVOR_MAX_MODELS 16

enum {
    TYVOR_WIDGET_VOLT = 0,
    TYVOR_WIDGET_ALT,
    TYVOR_WIDGET_SAT,
    TYVOR_WIDGET_AUX58,
    TYVOR_WIDGET_CH14,
    TYVOR_WIDGET_L_STICK,
    TYVOR_WIDGET_R_STICK,
    TYVOR_WIDGET_MODE,
    TYVOR_WIDGET_ARM,
    TYVOR_WIDGET_TIMER,
    TYVOR_WIDGET_ATTITUDE,
    TYVOR_WIDGET_CH16,
    TYVOR_WIDGET_COUNT
};

typedef struct {
    char tab_name[12];
    char full_title[24];
    char mode_name[12];
    char volt_str[12];
    char mix_type_str[16];
    uint16_t default_power_mw;
    uint16_t default_rate_hz;
    uint32_t theme_hex;
    uint32_t badge_hex;
    uint8_t airframe_type; /* 0=Cruiser, 1=Quad, 2=Fixed, 3=VTail */
    uint8_t thr_lock;      /* 1=Safety Throttle Lock ON, 0=OFF */
    uint8_t stick_mode;    /* 1=Mode 1, 2=Mode 2 */
    uint8_t slot_widget[9];
    uint8_t slot_color[9];
    uint8_t show_actions;  /* 1=Show Find/Bind row, 0=Hidden */
    uint8_t hud_style;     /* 0=Cyan/Navy HUD, 1=Red Alert HUD, 2=Emerald HUD */
    uint8_t layout_style;  /* 0=Style 1, 1=Style 2, 2=Full Screen, 3=Grid 3x3, 4=VTail 5-card */
} tyvor_os_model_profile_t;

extern const tyvor_os_model_profile_t k_os_models_default[4];
extern tyvor_os_model_profile_t k_os_models[TYVOR_MAX_MODELS];
extern int os_model_count;
extern int os_active_model;
extern int os_viewed_model;
extern int os_pending_model;

/* Mount LittleFS on 'ui_assets' (4 MB) at /tyvor and load dynamic models */
int tyvor_storage_init(void);

/* Atomic save/load of all dynamic models (1..16) to /tyvor/models.bin */
int tyvor_models_save(void);
int tyvor_models_load(void);
void tyvor_models_reset_defaults(void);

/* Dynamic Model Operations (returns new model index or -1 on error) */
int tyvor_model_add_from_template(int template_idx);
int tyvor_model_duplicate(int src_idx);
int tyvor_model_delete(int idx);
int tyvor_model_rename(int idx, const char *new_name);

/* Query LittleFS space in KB */
void tyvor_storage_get_info(uint32_t *total_kb, uint32_t *used_kb);
