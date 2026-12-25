/* ============================================================================
 * PAGE 6: TYVOR QUICKSET MENU + 5 FIGMA SUB-PAGES + 2-WAY STM32 UART SYNC
 * ========================================================================== */
static void esp_send_quickset_cmd(uint8_t cmd) {
    os_qs_local_grace_ms = millis() + 450;
    int ret = -1;
    if (ui_endpoint.link.ready) {
        ret = tyvor_ui_endpoint_request(&ui_endpoint, TYVOR_REQ_QUICKSET, cmd);
        /* Immediately flush tx_queue into ESP-IDF UART1 hardware TX ring buffer so
         * LVGL redraw latency (>20ms) can NEVER expire QuickSet/Bind/Cal/Rev frames! */
        uint64_t t_flush = millis();
        tyvor_async_tx_poll(&tx_queue, t_flush);
        tyvor_async_tx_poll(&tx_queue, t_flush);
        tyvor_async_tx_poll(&tx_queue, t_flush);
        ui_endpoint.next_read_ms = t_flush + 25u;
    }
    ESP_LOGI(TAG, "QS cmd=0x%02X ready=%u ret=%d", cmd, ui_endpoint.link.ready, ret);
}

typedef struct {
    uint32_t magic;
    uint8_t active_model;
    uint8_t power_idx;
    uint8_t elrs_rate_idx;
    uint8_t telem_ratio_idx;
    uint8_t model_match;
    uint8_t rf_output_on;
    uint8_t rf_external;
    uint8_t lang_vi;
    uint8_t stick_mode;
    uint8_t thr_lock_on;
    uint8_t brightness_pct;
    uint8_t volume_pct;
    uint8_t bt_enabled;
    uint32_t sleep_timeout_sec;
    int32_t gimbal_min_cal[4];
    int32_t gimbal_max_cal[4];
} tyvor_os_nvs_cfg_t;

#define TYVOR_NVS_MAGIC 0x54595631u /* "TYV1" */
#define TYVOR_MOD_MAGIC 0x4D4F4438u /* "MOD8" */

typedef struct {
    uint32_t magic;
    tyvor_os_model_profile_t models[4];
} tyvor_os_nvs_models_t;

static void os_models_save(void) {
    (void)tyvor_models_save();
}

static void os_models_load(void) {
    (void)tyvor_models_load();
}

static void os_config_save(void) {
    nvs_handle_t h = 0;
    if (nvs_open("tyvor_os", NVS_READWRITE, &h) != ESP_OK) return;
    tyvor_os_nvs_cfg_t cfg = {
        .magic = TYVOR_NVS_MAGIC,
        .active_model = (uint8_t)os_active_model,
        .power_idx = (uint8_t)os_power_idx,
        .elrs_rate_idx = (uint8_t)os_elrs_rate_idx,
        .telem_ratio_idx = (uint8_t)os_telem_ratio_idx,
        .model_match = (uint8_t)os_model_match,
        .rf_output_on = (uint8_t)os_rf_output_on,
        .rf_external = (uint8_t)os_rf_external,
        .lang_vi = (uint8_t)os_lang_vi,
        .stick_mode = (uint8_t)os_stick_mode,
        .thr_lock_on = (uint8_t)os_thr_lock_on,
        .brightness_pct = (uint8_t)os_brightness_pct,
        .volume_pct = (uint8_t)os_volume_pct,
        .bt_enabled = (uint8_t)os_bt_enabled,
        .sleep_timeout_sec = os_sleep_timeout_sec,
    };
    for (int i = 0; i < 4; ++i) {
        cfg.gimbal_min_cal[i] = gimbal_min_cal[i];
        cfg.gimbal_max_cal[i] = gimbal_max_cal[i];
    }
    if (nvs_set_blob(h, "cfg_v1", &cfg, sizeof(cfg)) == ESP_OK) {
        (void)nvs_set_u8(h, "ch_rev_v1", os_ch_rev_mask);
        (void)nvs_set_blob(h, "ch_cfg_v1", os_ch_cfg, sizeof(os_ch_cfg));
        (void)nvs_commit(h);
    }
    nvs_close(h);
}

static void os_config_load(void) {
    nvs_handle_t h = 0;
    if (nvs_open("tyvor_os", NVS_READONLY, &h) != ESP_OK) return;
    size_t ch_sz = sizeof(os_ch_cfg);
    if (nvs_get_blob(h, "ch_cfg_v1", os_ch_cfg, &ch_sz) == ESP_OK && ch_sz == sizeof(os_ch_cfg)) {
        for (int i = 0; i < 10; ++i) {
            if (os_ch_cfg[i].min_pct < 50u || os_ch_cfg[i].min_pct > 100u) os_ch_cfg[i].min_pct = 100u;
            if (os_ch_cfg[i].max_pct < 50u || os_ch_cfg[i].max_pct > 100u) os_ch_cfg[i].max_pct = 100u;
            if (os_ch_cfg[i].subtrim < -50 || os_ch_cfg[i].subtrim > 50) os_ch_cfg[i].subtrim = 0;
        }
    }
    uint8_t rev_v = 0;
    if (nvs_get_u8(h, "ch_rev_v1", &rev_v) == ESP_OK) {
        os_ch_rev_mask = rev_v & 0x1Fu;
        for (int i = 0; i < 5; ++i) os_ch_cfg[i].rev = (os_ch_rev_mask & (1u << i)) ? 1u : 0u;
    }
    tyvor_os_nvs_cfg_t cfg;
    size_t sz = sizeof(cfg);
    if (nvs_get_blob(h, "cfg_v1", &cfg, &sz) == ESP_OK &&
        sz == sizeof(cfg) && cfg.magic == TYVOR_NVS_MAGIC) {
        if (cfg.active_model < os_model_count) {
            os_active_model = cfg.active_model;
            os_viewed_model = cfg.active_model;
        }
        if (cfg.power_idx < 5) os_power_idx = cfg.power_idx;
        if (cfg.elrs_rate_idx < 4) os_elrs_rate_idx = cfg.elrs_rate_idx;
        if (cfg.telem_ratio_idx < 4) os_telem_ratio_idx = cfg.telem_ratio_idx;
        os_model_match = 0; /* Default Model Match OFF so any ELRS RX can bind & link without ID mismatch */
        os_rf_output_on = 1; /* Internal RadioMaster ELRS TX module active by default */
        os_rf_external = cfg.rf_external ? 1 : 0;
        os_lang_vi = cfg.lang_vi ? 1 : 0;
        os_stick_mode = (cfg.stick_mode == 1) ? 1 : 2;
        os_thr_lock_on = cfg.thr_lock_on ? 1 : 0;
        if (cfg.brightness_pct >= 10 && cfg.brightness_pct <= 100) {
            /* Upgrade legacy 75% default to full 100% brightness so screen is never dimmed */
            os_brightness_pct = (cfg.brightness_pct == 75) ? 100 : cfg.brightness_pct;
        }
        if (cfg.volume_pct <= 100) os_volume_pct = cfg.volume_pct;
        os_bt_enabled = cfg.bt_enabled ? 1 : 0;
        os_sleep_timeout_sec = (cfg.sleep_timeout_sec == 0 || cfg.sleep_timeout_sec == 15 ||
                                cfg.sleep_timeout_sec == 30 || cfg.sleep_timeout_sec == 60 ||
                                cfg.sleep_timeout_sec == 120)
                               ? cfg.sleep_timeout_sec : 60u;
        for (int i = 0; i < 4; ++i) {
            if (cfg.gimbal_max_cal[i] - cfg.gimbal_min_cal[i] > 300) {
                gimbal_min_cal[i] = cfg.gimbal_min_cal[i];
                gimbal_max_cal[i] = cfg.gimbal_max_cal[i];
            }
        }
        ESP_LOGI(TAG, "Loaded persistent TYVOR OS config from NVS (model=%d pwr=%umW rate=%uHz)",
                 os_active_model, (unsigned)k_power_mw_table[os_power_idx],
                 (unsigned)k_elrs_rate_table[os_elrs_rate_idx]);
    }
    nvs_close(h);
    os_models_load();
}

static int os_boot_sync_step = -1;
static uint64_t os_boot_sync_next_ms = 0;

static void os_sync_all_to_stm32(void) {
    if (!ui_endpoint.link.ready) return;
    os_boot_sync_step = 0;
    os_boot_sync_next_ms = millis();
}

static void esp_send_ext_ch_cfg(int ch) {
    if (ch < 0 || ch >= 10 || !ui_endpoint.link.ready) return;
    uint8_t pkt[8];
    size_t n = tyvor_ext_encode_ch_cfg((uint8_t)ch, os_ch_cfg[ch].rev, os_ch_cfg[ch].subtrim,
                                       os_ch_cfg[ch].min_pct, os_ch_cfg[ch].max_pct, pkt);
    if (n > 0u) {
        (void)tyvor_ui_endpoint_send_ext(&ui_endpoint, pkt, (uint8_t)n);
    }
}

static void esp_send_ext_model_cfg(int model_idx) {
    if (!ui_endpoint.link.ready) return;
    int idx = f_clamp_model_idx(model_idx);
    uint8_t pkt[5];
    size_t n = tyvor_ext_encode_model_cfg((uint8_t)idx, (uint8_t)(idx & 3), pkt);
    if (n > 0u) {
        (void)tyvor_ui_endpoint_send_ext(&ui_endpoint, pkt, (uint8_t)n);
    }
}

static void os_sync_poll(uint64_t now) {
    if (os_boot_sync_step < 0 || !ui_endpoint.link.ready || now < os_boot_sync_next_ms) return;
    if (os_boot_sync_step < 11) {
        const uint8_t cmds[11] = {
            (uint8_t)(os_rf_output_on ? 0x31u : 0x30u),
            (uint8_t)(0x00u + (uint8_t)os_power_idx),
            (uint8_t)(0x10u + (uint8_t)os_elrs_rate_idx),
            (uint8_t)(0x50u + (uint8_t)os_telem_ratio_idx),
            (uint8_t)(os_model_match ? 0x61u : 0x60u),
            (uint8_t)(os_rf_external ? 0x71u : 0x70u),
            (uint8_t)(os_thr_lock_on ? 0x81u : 0x80u),
            (uint8_t)((os_stick_mode == 2) ? 0x91u : 0x90u),
            (uint8_t)(0xA0u + ((uint8_t)os_active_model & 0x03u)),
            (uint8_t)(0xD0u | (os_ch_rev_mask & 0x0Fu)),
            (uint8_t)(0xE0u | ((os_ch_rev_mask >> 4) & 0x01u))
        };
        esp_send_quickset_cmd(cmds[os_boot_sync_step]);
    } else if (os_boot_sync_step < 21) {
        esp_send_ext_ch_cfg(os_boot_sync_step - 11);
    } else {
        esp_send_ext_model_cfg(os_active_model);
    }
    os_boot_sync_step++;
    os_boot_sync_next_ms = now + 35u;
    if (os_boot_sync_step >= 22) {
        os_boot_sync_step = -1;
    }
}

static void f_quickset_handle_card(int idx) {
    nav_return_page = FIGMA_PAGE_QUICKSET_MENU;
    unsigned target = FIGMA_PAGE_QUICKSET_MENU;
    /* Clean 2x3 Layout (CH View first):
     * Row 1: [0] CH View   | [1] TX Power
     * Row 2: [2] ELRS Set  | [3] RF Output
     * Row 3: [4] Bind RX   | [5] Finder */
    if (idx == 0) target = FIGMA_PAGE_CH_VIEW;
    else if (idx == 1) target = FIGMA_PAGE_TX_POWER;
    else if (idx == 2) target = FIGMA_PAGE_ELRS_SET;
    else if (idx == 3) target = FIGMA_PAGE_RF_OUTPUT;
    else if (idx == 4) target = FIGMA_PAGE_BIND;
    else if (idx == 5) target = FIGMA_PAGE_FIND;

    active_non_sleep_page = target;
    f_invalidate_page(target);
    f_open_page(target);
}

static void on_quickset_card_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    f_quickset_handle_card(idx);
}

static void f_build_quickset_menu_page(lv_obj_t *p) {
    f_build_menu_row_header(p, FIGMA_PAGE_QUICKSET_MENU);

    const char *qs_titles[6] = {
        os_lang_vi ? "Xem kenh" : "CH View",
        os_lang_vi ? "Cong suat" : "TX Power",
        os_lang_vi ? "Cai ELRS" : "ELRS Set",
        os_lang_vi ? "Phat song" : "RF Output",
        os_lang_vi ? "Ket noi RX" : "Bind RX",
        os_lang_vi ? "Tim may" : "Finder"
    };
    char pwr_sub[20], rate_sub[20];
    snprintf(pwr_sub, sizeof(pwr_sub), "%u mW", (unsigned)k_power_mw_table[os_power_idx]);
    snprintf(rate_sub, sizeof(rate_sub), "%u Hz", (unsigned)k_elrs_rate_table[os_elrs_rate_idx]);

    const tyvor_core_snapshot_t *snap = &ui_endpoint.state.snapshot;
    int link_ok = ui_endpoint.link.ready && ui_endpoint.state.valid;
    int rx_bound = link_ok && ((strcmp(snap->model_name, "FM:RX BOUND") == 0) ||
                               ((snap->telemetry.valid & (TYVOR_T_LQ | TYVOR_T_RSSI)) && snap->telemetry.lq > 0));
    int elrs_ok  = link_ok && (strncmp(snap->model_name, "FM:", 3) == 0);
    const char *bind_sub = os_bind_active ? (os_lang_vi ? "DANG BIND..." : "BINDING...") :
                           rx_bound       ? (os_lang_vi ? "DA KET NOI" : "RX BOUND") :
                           elrs_ok        ? (os_lang_vi ? "ELRS San sang" : "ELRS Ready") : "CRSFv2";

    const char *qs_subs[6] = {
        os_lang_vi ? "10 Kenh" : "10 CH Live",
        pwr_sub,
        rate_sub,
        os_rf_output_on ? (os_rf_external ? (os_lang_vi ? "TX NGOAI BAT" : "EXT TX ON")
                                          : (os_lang_vi ? "2.4G TRONG" : "INT 2.4G ON"))
                        : (os_lang_vi ? "TAT SONG" : "RF OFF"),
        bind_sub,
        os_finder_active ? (os_lang_vi ? "DANG KEU!" : "BEEPING!") : (os_lang_vi ? "San sang" : "Ready")
    };
    static const uint32_t qs_badge_bg[6] = {
        0xE0F2FE, 0xDCFCE7, 0xF3E8FF, 0xEFF6FF, 0xFFEDD5, 0xFEF3C7
    };
    static const uint32_t qs_badge_fg[6] = {
        0x0284C7, 0x16A34A, 0x7C3AED, 0x1D4ED8, 0xEA580C, 0xD97706
    };
    static const char *qs_glyph[6] = {
        NULL,
        LV_SYMBOL_CHARGE,
        LV_SYMBOL_SETTINGS,
        LV_SYMBOL_WIFI,
        LV_SYMBOL_LOOP,
        LV_SYMBOL_VOLUME_MAX
    };

    for (int i = 0; i < 6; ++i) {
        int col = i % 2;
        int row = i / 2;
        int x = 12 + col * 152;
        int y = 36 + row * 65;

        int highlight = (i == 3 && os_rf_output_on) ||
                        (i == 4 && (os_bind_active || rx_bound || elrs_ok)) ||
                        (i == 5 && os_finder_active);
        uint32_t bdr_col = (i == 4 && os_bind_active) ? 0xEA580C :
                           (i == 3 && !os_rf_output_on) ? 0xDC2626 :
                           (highlight ? 0x1D4ED8 : 0xBFDBFE);
        lv_obj_t *card = f_rect(p, x, y, 144, 56, 0xFFFFFF, LV_OPA_COVER, 14, 1, bdr_col);
        lv_obj_t *circle = f_rect(card, 10, 12, 32, 32, qs_badge_bg[i], LV_OPA_COVER, 16,
                                  1, qs_badge_fg[i]);
        if (i == 0) {
            /* Symmetric 3-bar channel meter icon inside 30x30 inner box */
            (void)f_rect(circle, 6, 13, 4, 10, qs_badge_fg[0], LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(circle, 13, 7, 4, 16, qs_badge_fg[0], LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(circle, 20, 10, 4, 13, qs_badge_fg[0], LV_OPA_COVER, 1, 0, 0);
        } else {
            f_icon_centered(circle, qs_glyph[i], &lv_font_montserrat_14, qs_badge_fg[i]);
        }

        f_label(card, 48, 10, 90, qs_titles[i], &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        uint32_t sub_col = (i == 0 && os_bind_active) ? 0xEA580C :
                           (i == 1 && !os_rf_output_on) ? 0xDC2626 :
                           (highlight ? 0x15803D : 0x475569);
        f_label(card, 48, 30, 90, qs_subs[i], &lv_font_montserrat_12, sub_col, LV_TEXT_ALIGN_LEFT);

        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, on_quickset_card_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

/* --- Sub-Page 6A: TX Power (Figma 2053:137) --- */
static void f_tx_power_select(int row) {
    if (row < 0 || row > 4) return;
    os_power_idx = row; /* 0=50mW, 1=100mW, 2=200mW, 3=400mW, 4=500mW */
    esp_send_quickset_cmd((uint8_t)(0x00u + (uint8_t)row));
    os_config_save();
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_TX_POWER);
}

static void on_tx_power_row_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    f_tx_power_select((int)(intptr_t)lv_event_get_user_data(e));
}

static void f_build_tx_power_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Cong suat TX" : "TX Power");
    for (int i = 0; i < 5; ++i) {
        int sel = (os_power_idx == i);
        int y = 38 + i * 39;
        lv_obj_t *row = f_rect(p, 24, y, 272, 32,
                               sel ? 0xEFF6FF : 0xFFFFFF, LV_OPA_COVER, 14,
                               sel ? 2 : 1, sel ? 0x1D4ED8 : 0xBFDBFE);
        lv_obj_t *chk = f_rect(row, 14, 7, 18, 18,
                               sel ? 0x16A34A : 0xE2E8F0, LV_OPA_COVER, 9, 0, 0);
        if (sel) {
            f_icon_centered(chk, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
        }
        char buf[20];
        snprintf(buf, sizeof(buf), "%umW", (unsigned)k_power_mw_table[i]);
        f_label(row, 44, 6, 184, buf, &lv_font_montserrat_14,
                sel ? 0x1D4ED8 : 0x0F172A, LV_TEXT_ALIGN_CENTER);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, on_tx_power_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

/* --- Sub-Page 6B: ELRS Settings (Figma 2053:164) --- */
static int os_tx_wifi_on = 0;

static void f_elrs_handle_row(int row) {
    if (row == 0) {
        os_elrs_rate_idx = (os_elrs_rate_idx + 1) % 4;
        esp_send_quickset_cmd((uint8_t)(0x10u + (uint8_t)os_elrs_rate_idx));
    } else if (row == 1) {
        os_telem_ratio_idx = (os_telem_ratio_idx + 1) % 4;
        esp_send_quickset_cmd((uint8_t)(0x50u + (uint8_t)os_telem_ratio_idx));
    } else if (row == 2) {
        os_model_match = !os_model_match;
        esp_send_quickset_cmd((uint8_t)(os_model_match ? 0x61u : 0x60u));
    }
    os_config_save();
    f_invalidate_page(FIGMA_PAGE_QUICKSET_MENU);
    f_invalidate_page(FIGMA_PAGE_ELRS_SET);
    f_open_page(FIGMA_PAGE_ELRS_SET);
}

static void on_elrs_row_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    f_elrs_handle_row((int)(intptr_t)lv_event_get_user_data(e));
}

static void f_build_elrs_set_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Cai dat ELRS" : "ELRS Settings");

    char rate_buf[28];
    snprintf(rate_buf, sizeof(rate_buf), "%uHz  >", (unsigned)k_elrs_rate_table[os_elrs_rate_idx]);
    lv_obj_t *r0 = f_rect(p, 18, 48, 284, 48, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(r0, 18, 14, 120, os_lang_vi ? "Toc do goi" : "Packet Rate", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(r0, 146, 14, 120, rate_buf, &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_RIGHT);
    lv_obj_add_flag(r0, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r0, on_elrs_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)0);

    char tel_buf[20];
    snprintf(tel_buf, sizeof(tel_buf), "%s  >", k_telem_ratio_table[os_telem_ratio_idx]);
    lv_obj_t *r1 = f_rect(p, 18, 106, 284, 48, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(r1, 18, 14, 120, os_lang_vi ? "Ty le Tele" : "Telem Ratio", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(r1, 146, 14, 120, tel_buf, &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_RIGHT);
    lv_obj_add_flag(r1, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r1, on_elrs_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);

    lv_obj_t *r2 = f_rect(p, 18, 164, 284, 48, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(r2, 18, 14, 140, os_lang_vi ? "Khop mau" : "Model Match", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *sw_bg = f_rect(r2, 224, 12, 42, 24, os_model_match ? 0x1D4ED8 : 0xCBD5E1, LV_OPA_COVER, 12, 0, 0);
    (void)f_rect(sw_bg, os_model_match ? 20 : 2, 2, 20, 20, 0xFFFFFF, LV_OPA_COVER, 10, 0, 0);
    lv_obj_add_flag(r2, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r2, on_elrs_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)2);
}

/* --- Sub-Page 6C: RF Output (Figma 2070:5) --- */
static void f_rf_output_handle_row(int row) {
    if (row == 0) {
        os_rf_external = 0;
        esp_send_quickset_cmd(0x70u);
    } else if (row == 1) {
        os_rf_external = 1;
        esp_send_quickset_cmd(0x71u);
    } else if (row == 2) {
        os_rf_output_on = !os_rf_output_on;
        esp_send_quickset_cmd((uint8_t)(os_rf_output_on ? 0x31u : 0x30u));
    }
    os_config_save();
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_RF_OUTPUT);
}

static void on_rf_output_row_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    f_rf_output_handle_row((int)(intptr_t)lv_event_get_user_data(e));
}

static void f_build_rf_output_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Cong ra RF" : "RF Output");

    int sel_int = !os_rf_external;
    lv_obj_t *r0 = f_rect(p, 22, 48, 276, 48, sel_int ? 0xEFF6FF : 0xFFFFFF, LV_OPA_COVER, 14,
                          sel_int ? 2 : 1, sel_int ? 0x1D4ED8 : 0xBFDBFE);
    lv_obj_t *c0 = f_rect(r0, 14, 14, 20, 20, sel_int ? 0x16A34A : 0xE2E8F0, LV_OPA_COVER, 10, 0, 0);
    if (sel_int) f_icon_centered(c0, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
    f_label(r0, 44, 14, 200, os_lang_vi ? "Mach TX trong" : "Internal TX", &lv_font_montserrat_14, sel_int ? 0x0F172A : 0x64748B, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(r0, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r0, on_rf_output_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)0);

    int sel_ext = os_rf_external;
    lv_obj_t *r1 = f_rect(p, 22, 104, 276, 48, sel_ext ? 0xEFF6FF : 0xFFFFFF, LV_OPA_COVER, 14,
                          sel_ext ? 2 : 1, sel_ext ? 0x1D4ED8 : 0xBFDBFE);
    lv_obj_t *c1 = f_rect(r1, 14, 14, 20, 20, sel_ext ? 0x16A34A : 0xE2E8F0, LV_OPA_COVER, 10, 0, 0);
    if (sel_ext) f_icon_centered(c1, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
    f_label(r1, 44, 14, 200, os_lang_vi ? "Mach TX ngoai" : "External TX", &lv_font_montserrat_14, sel_ext ? 0x0F172A : 0x64748B, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(r1, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r1, on_rf_output_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);

    lv_obj_t *r2 = f_rect(p, 22, 162, 276, 48, 0xFFFFFF, LV_OPA_COVER, 14,
                          1, os_rf_output_on ? 0x16A34A : 0xDC2626);
    f_label(r2, 20, 14, 140, os_lang_vi ? "Phat song RF" : "RF Power Out", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(r2, 166, 14, 48,
            os_lang_vi ? (os_rf_output_on ? "BAT" : "TAT") : (os_rf_output_on ? "ON" : "OFF"),
            &lv_font_montserrat_14, os_rf_output_on ? 0x15803D : 0xDC2626, LV_TEXT_ALIGN_RIGHT);
    lv_obj_t *sw = f_rect(r2, 222, 12, 42, 24, os_rf_output_on ? 0x1D4ED8 : 0xCBD5E1, LV_OPA_COVER, 12, 0, 0);
    (void)f_rect(sw, os_rf_output_on ? 20 : 2, 2, 20, 20, 0xFFFFFF, LV_OPA_COVER, 10, 0, 0);
    lv_obj_add_flag(r2, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(r2, on_rf_output_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)2);
}

/* --- Sub-Page 6D: Find Device (Figma 2041:337) --- */
static void f_find_toggle(void) {
    os_finder_active = !os_finder_active;
    esp_send_quickset_cmd((uint8_t)(os_finder_active ? 0x21u : 0x20u));
    f_invalidate_page(FIGMA_PAGE_HOME);
    f_invalidate_page(FIGMA_PAGE_QUICKSET_MENU);
    f_invalidate_page(FIGMA_PAGE_FIND);
    f_open_page(FIGMA_PAGE_FIND);
}

static void on_find_toggle_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    f_find_toggle();
}

static void f_build_modern_wave_arcs(lv_obj_t *parent, int cx, int cy,
                                     lv_obj_t *out_arcs[4], uint32_t col_in, uint32_t col_out) {
    /* 4 crisp curved RF/Sonar wave arcs flanking the center orb: ((  O  )) */
    static const int sz[4]       = {132, 98, 98, 132};
    static const uint16_t st[4]  = {142, 138, 318, 322};
    static const uint16_t en[4]  = {218, 222,  42,  38};
    for (int i = 0; i < 4; ++i) {
        lv_obj_t *a = lv_arc_create(parent);
        lv_obj_set_size(a, SX(sz[i]), SY(sz[i]));
        lv_obj_set_pos(a, SX(cx - sz[i] / 2), SY(cy - sz[i] / 2));
        lv_arc_set_bg_angles(a, st[i], en[i]);
        lv_arc_set_angles(a, st[i], en[i]);
        lv_obj_remove_style(a, NULL, LV_PART_KNOB);
        lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE);
        int is_inner = (i == 1 || i == 2);
        uint32_t c = is_inner ? col_in : col_out;
        lv_obj_set_style_arc_width(a, is_inner ? 6 : 4, LV_PART_MAIN);
        lv_obj_set_style_arc_width(a, is_inner ? 6 : 4, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(a, lv_color_hex(c), LV_PART_MAIN);
        lv_obj_set_style_arc_color(a, lv_color_hex(c), LV_PART_INDICATOR);
        out_arcs[i] = a;
    }
}

static void f_build_find_page(lv_obj_t *p) {
    f_build_top_header(p, 0, os_lang_vi ? "Tim" : "Find");

    /* Modern Floating Sonar Stage directly on Ice Blue canvas (Apple Find My / DJI style) */
    int cx = 160, cy = 94;
    w_find_waves[0] = f_rect(p, cx - 58, cy - 58, 116, 116,
                             os_finder_active ? 0xDCFCE7 : 0xCEE2FB, LV_OPA_COVER, 58, 0, 0);
    w_find_waves[1] = f_rect(p, cx - 40, cy - 40, 80, 80,
                             os_finder_active ? 0xBBF7D0 : 0xFFFFFF, LV_OPA_COVER, 40,
                             2, os_finder_active ? 0x4ADE80 : 0x3B82F6);

    f_build_modern_wave_arcs(p, cx, cy, w_find_arcs,
                             os_finder_active ? 0x16A34A : 0x60A5FA,
                             os_finder_active ? 0x86EFAC : 0xBFDBFE);

    /* Glowing Center Core Orb (tappable) */
    uint32_t core_bg = os_finder_active ? 0x16A34A : 0x1D4ED8;
    w_find_ring = f_rect(p, cx - 26, cy - 26, 52, 52, core_bg, LV_OPA_COVER, 26, 3, 0xFFFFFF);
    lv_obj_add_flag(w_find_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(w_find_ring, 32);
    lv_obj_add_event_cb(w_find_ring, on_find_toggle_cb, LV_EVENT_CLICKED, NULL);
    w_find_ring_lbl = f_icon_centered(w_find_ring,
                                      os_finder_active ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_GPS,
                                      &lv_font_montserrat_20, 0xFFFFFF);

    /* Sleek Floating Status Pill */
    lv_obj_t *pill = f_rect(p, 100, 158, 120, 22, 0xFFFFFF, LV_OPA_COVER, 11, 1,
                            os_finder_active ? 0x4ADE80 : 0xBFDBFE);
    w_find_dot = f_rect(pill, 12, 7, 8, 8, os_finder_active ? 0x16A34A : 0x94A3B8, LV_OPA_COVER, 4, 0, 0);
    w_find_status_lbl = f_label(pill, 24, 3, 86,
                                os_finder_active ? (os_lang_vi ? "DANG KEU" : "PINGING") : "READY",
                                &lv_font_montserrat_12, os_finder_active ? 0x15803D : 0x475569,
                                LV_TEXT_ALIGN_CENTER);

    /* Modern Rounded Capsule CTA Button */
    lv_obj_t *btn = f_rect(p, 52, 190, 216, 40,
                           os_finder_active ? 0xDC2626 : 0x1D4ED8, LV_OPA_COVER, 20, 0, 0);
    f_icon_centered(btn,
                    os_finder_active ? (os_lang_vi ? LV_SYMBOL_CLOSE "  Dung" : LV_SYMBOL_CLOSE "  Stop")
                                     : (os_lang_vi ? LV_SYMBOL_GPS "  Tim Drone" : LV_SYMBOL_GPS "  Find"),
                    &lv_font_montserrat_14, 0xFFFFFF);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(btn, on_find_toggle_cb, LV_EVENT_CLICKED, NULL);
}

/* --- Sub-Page 6E: Bind Receiver (Figma 2041:764) --- */
static uint64_t os_bind_started_ms = 0;
static int os_bind_saw_wifi_on = 0;

static void f_bind_toggle(void) {
    os_bind_active = !os_bind_active;
    if (os_bind_active) {
        os_rf_output_on = 1;
        os_model_match = 0;
        os_tx_wifi_on = 1;
        os_bind_started_ms = millis();
        os_bind_saw_wifi_on = 0;
        os_bind_until_ms = 0u;
        os_bind_sent_once = 1;
        esp_send_quickset_cmd(0xB1u); /* Auto-enable ExpressLRS TX WiFi AP ("ExpressLRS TX") */
    } else {
        os_tx_wifi_on = 0;
        os_bind_started_ms = 0u;
        os_bind_saw_wifi_on = 0;
        os_bind_until_ms = 0u;
        esp_send_quickset_cmd(0xB0u); /* Exit WiFi AP back to RF */
    }
    f_invalidate_page(FIGMA_PAGE_HOME);
    f_invalidate_page(FIGMA_PAGE_QUICKSET_MENU);
    f_invalidate_page(FIGMA_PAGE_RF_OUTPUT);
    f_invalidate_page(FIGMA_PAGE_ELRS_SET);
    f_invalidate_page(FIGMA_PAGE_BIND);
    f_open_page(FIGMA_PAGE_BIND);
}

static void on_bind_toggle_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    f_bind_toggle();
}

static void f_build_bind_page(lv_obj_t *p) {
    f_build_top_header(p, 0, "Bind");

    const tyvor_core_snapshot_t *snap = &ui_endpoint.state.snapshot;
    int link_ok = ui_endpoint.link.ready && ui_endpoint.state.valid;
    int rx_bound = link_ok && ((strcmp(snap->model_name, "FM:RX BOUND") == 0) ||
                               ((snap->telemetry.valid & (TYVOR_T_LQ | TYVOR_T_RSSI)) && snap->telemetry.lq > 0));
    int wifi_on  = os_bind_active || os_tx_wifi_on || (link_ok && strcmp(snap->model_name, "FM:WIFI ON") == 0);

    w_bind_sub_lbl = NULL;

    /* Modern Floating RF Pairing Stage directly on Ice Blue canvas */
    int cx = 160, cy = 94;
    w_bind_waves[0] = f_rect(p, cx - 58, cy - 58, 116, 116,
                             rx_bound ? 0xDCFCE7 : 0xCEE2FB, LV_OPA_COVER, 58, 0, 0);
    w_bind_waves[1] = f_rect(p, cx - 40, cy - 40, 80, 80,
                             rx_bound ? 0xBBF7D0 : 0xFFFFFF, LV_OPA_COVER, 40,
                             2, rx_bound ? 0x4ADE80 : 0x3B82F6);
    w_bind_waves[2] = NULL;
    w_bind_waves[3] = NULL;

    f_build_modern_wave_arcs(p, cx, cy, w_bind_arcs,
                             rx_bound ? 0x16A34A : (wifi_on ? 0x1D4ED8 : 0x60A5FA),
                             rx_bound ? 0x86EFAC : (wifi_on ? 0x60A5FA : 0xBFDBFE));

    /* Glowing Center Signal Core Orb (tappable) */
    uint32_t core_bg = rx_bound ? 0x16A34A : 0x1D4ED8;
    w_bind_ring = f_rect(p, cx - 26, cy - 26, 52, 52, core_bg, LV_OPA_COVER, 26, 3, 0xFFFFFF);
    lv_obj_add_flag(w_bind_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(w_bind_ring, 32);
    lv_obj_add_event_cb(w_bind_ring, on_bind_toggle_cb, LV_EVENT_CLICKED, NULL);
    w_bind_ring_lbl = f_icon_centered(w_bind_ring, rx_bound ? LV_SYMBOL_OK : LV_SYMBOL_WIFI,
                                      &lv_font_montserrat_20, 0xFFFFFF);

    /* Sleek Floating Status Pill */
    lv_obj_t *pill = f_rect(p, 96, 158, 128, 22, 0xFFFFFF, LV_OPA_COVER, 11, 1,
                            rx_bound ? 0x4ADE80 : (wifi_on ? 0x60A5FA : 0xBFDBFE));
    w_bind_dot = f_rect(pill, 12, 7, 8, 8,
                        rx_bound ? 0x16A34A : (wifi_on ? 0x1D4ED8 : 0x94A3B8),
                        LV_OPA_COVER, 4, 0, 0);
    w_bind_status_lbl = f_label(pill, 24, 3, 94,
                                rx_bound ? "LINKED" : (wifi_on ? "BINDING" : "READY"),
                                &lv_font_montserrat_12,
                                rx_bound ? 0x15803D : (wifi_on ? 0x1D4ED8 : 0x475569),
                                LV_TEXT_ALIGN_CENTER);

    /* Modern Rounded Capsule CTA Button */
    w_bind_btn = f_rect(p, 52, 190, 216, 40,
                        os_bind_active ? 0xDC2626 : 0x1D4ED8, LV_OPA_COVER, 20, 0, 0);
    w_bind_btn_lbl = f_icon_centered(w_bind_btn,
                                     os_bind_active ? (os_lang_vi ? LV_SYMBOL_CLOSE "  Dung" : LV_SYMBOL_CLOSE "  Stop")
                                                    : LV_SYMBOL_WIFI "  Bind",
                                     &lv_font_montserrat_14, 0xFFFFFF);
    lv_obj_add_flag(w_bind_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(w_bind_btn, on_bind_toggle_cb, LV_EVENT_CLICKED, NULL);
}

