/* ============================================================================
 * PAGE 7: TYVOR SETTINGS MENU (Swipe Right from QuickSet; Swipe Right -> About)
 * ========================================================================== */
static void f_stick_cal_toggle(void) {
    if (!os_stick_cal_active) {
        os_stick_cal_active = 1;
        for (int i = 0; i < 4; ++i) {
            int32_t v = gimbal_adc_filt[i];
            os_cal_live_min[i] = v;
            os_cal_live_max[i] = v;
        }
        esp_send_quickset_cmd(0xC1u); /* Start Stick Cal on STM32 ADC1 */
    } else {
        os_stick_cal_active = 0;
        for (int i = 0; i < 4; ++i) {
            if (os_cal_live_max[i] - os_cal_live_min[i] > 300) {
                gimbal_min_cal[i] = os_cal_live_min[i];
                gimbal_max_cal[i] = os_cal_live_max[i];
            }
        }
        esp_send_quickset_cmd(0xC2u); /* Save Stick Cal on STM32 ADC1 */
        os_cal_done_flash = 1;
        os_config_save();
    }
    f_invalidate_page(FIGMA_PAGE_STICK_CAL);
    f_invalidate_page(FIGMA_PAGE_SETTINGS_MENU);
    f_open_page(FIGMA_PAGE_STICK_CAL);
}

static void f_stick_cal_reset(void) {
    os_stick_cal_active = 0;
    for (int i = 0; i < 4; ++i) {
        gimbal_min_cal[i] = 350;
        gimbal_max_cal[i] = 3745;
        os_cal_live_min[i] = 350;
        os_cal_live_max[i] = 3745;
    }
    esp_send_quickset_cmd(0xC0u); /* Reset Stick Cal on STM32 ADC1 */
    os_cal_done_flash = 1;
    os_config_save();
    f_invalidate_page(FIGMA_PAGE_STICK_CAL);
    f_invalidate_page(FIGMA_PAGE_SETTINGS_MENU);
    f_open_page(FIGMA_PAGE_STICK_CAL);
}

static void on_stick_cal_btn_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    int act = (int)(intptr_t)lv_event_get_user_data(e);
    if (act == 0) f_stick_cal_toggle();
    else f_stick_cal_reset();
}

static void f_stick_rev_toggle(int ch_idx) {
    if (ch_idx < 0 || ch_idx > 4) return;
    os_ch_rev_mask ^= (uint8_t)(1u << ch_idx);
    if (ch_idx < 4) {
        esp_send_quickset_cmd((uint8_t)(0xD0u | (os_ch_rev_mask & 0x0Fu)));
    } else {
        esp_send_quickset_cmd((uint8_t)(0xE0u | ((os_ch_rev_mask >> 4) & 0x01u)));
    }
    os_config_save();
    f_invalidate_page(FIGMA_PAGE_STICK_CAL);
    f_open_page(FIGMA_PAGE_STICK_CAL);
}

static void on_stick_rev_btn_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    f_stick_rev_toggle((int)(intptr_t)lv_event_get_user_data(e));
}

static void f_build_stick_cal_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Chinh can" : "Stick Cal");
    w_cal_arm_badge = NULL;
    w_cal_arm_lbl = NULL;
    w_cal_ch6_lbl = NULL;

    /* Left Gimbal Card: Clean & Visual (146x128) */
    lv_obj_t *card_l = f_rect(p, 10, 32, 146, 128, 0xFFFFFF, LV_OPA_COVER, 12,
                              os_stick_cal_active ? 2 : 1,
                              os_stick_cal_active ? 0xF59E0B : 0xBFDBFE);
    f_label(card_l, 8, 5, 130, os_lang_vi ? "CAN TRAI (L)" : "LEFT STICK",
            &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *pad_l = f_rect(card_l, 33, 22, 80, 80, 0xF1F5F9, LV_OPA_COVER, 12, 1, 0xCBD5E1);
    (void)f_rect(pad_l, 39, 6, 2, 68, 0xCBD5E1, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(pad_l, 6, 39, 68, 2, 0xCBD5E1, LV_OPA_COVER, 1, 0, 0);
    w_cal_dot_l = f_rect(pad_l, 33, 33, 14, 14,
                         os_stick_cal_active ? 0xEF4444 : 0x1D4ED8, LV_OPA_COVER, 7, 2, 0xFFFFFF);

    w_cal_pct[2] = f_label(card_l, 6, 106, 66, "T:0%", &lv_font_montserrat_12, 0xDC2626, LV_TEXT_ALIGN_LEFT);
    w_cal_pct[3] = f_label(card_l, 74, 106, 66, "Y:0%", &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_RIGHT);

    /* Right Gimbal Card: Clean & Visual (146x128) */
    lv_obj_t *card_r = f_rect(p, 164, 32, 146, 128, 0xFFFFFF, LV_OPA_COVER, 12,
                              os_stick_cal_active ? 2 : 1,
                              os_stick_cal_active ? 0xF59E0B : 0xBFDBFE);
    f_label(card_r, 8, 5, 130, os_lang_vi ? "CAN PHAI (R)" : "RIGHT STICK",
            &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *pad_r = f_rect(card_r, 33, 22, 80, 80, 0xF1F5F9, LV_OPA_COVER, 12, 1, 0xCBD5E1);
    (void)f_rect(pad_r, 39, 6, 2, 68, 0xCBD5E1, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(pad_r, 6, 39, 68, 2, 0xCBD5E1, LV_OPA_COVER, 1, 0, 0);
    w_cal_dot_r = f_rect(pad_r, 33, 33, 14, 14,
                         os_stick_cal_active ? 0xEF4444 : 0x0284C7, LV_OPA_COVER, 7, 2, 0xFFFFFF);

    w_cal_pct[1] = f_label(card_r, 6, 106, 66, "P:0%", &lv_font_montserrat_12, 0x0284C7, LV_TEXT_ALIGN_LEFT);
    w_cal_pct[0] = f_label(card_r, 74, 106, 66, "R:0%", &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_RIGHT);

    /* Clear 1-line Visual Hint Strip */
    lv_obj_t *hint = f_rect(p, 10, 165, 300, 24,
                            os_stick_cal_active ? 0xFEF3C7 : 0xFFFFFF, LV_OPA_COVER, 8, 1,
                            os_stick_cal_active ? 0xF59E0B : 0xBFDBFE);
    f_label(hint, 6, 4, 288,
            os_stick_cal_active
                ? (os_lang_vi ? "Xoay tron 2 can het bien -> bam Luu" : "Rotate both sticks full range -> Save")
                : (os_lang_vi ? "Bam Bat dau de hieu chuan 2 can" : "Tap Start to calibrate both sticks"),
            &lv_font_montserrat_12, os_stick_cal_active ? 0xB45309 : 0x475569, LV_TEXT_ALIGN_CENTER);

    /* Big Easy-to-Tap Bottom Buttons */
    lv_obj_t *btn_start = f_rect(p, 10, 194, 146, 36,
                                 os_stick_cal_active ? 0x16A34A : 0x1D4ED8,
                                 LV_OPA_COVER, 10, 0, 0);
    f_label(btn_start, 0, 10, 146,
            os_stick_cal_active ? (os_lang_vi ? "Luu Cal" : "Save Cal")
                                : (os_lang_vi ? "Bat dau" : "Start Cal"),
            &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *btn_rst = f_rect(p, 164, 194, 146, 36, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0x94A3B8);
    f_label(btn_rst, 0, 10, 146, os_lang_vi ? "Mac dinh" : "Reset",
            &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_CENTER);
}

static void f_scr_saver_select(int idx) {
    if (idx >= 0 && idx < 5) {
        os_sleep_timeout_sec = k_sleep_timeout_table[idx];
        ESP_LOGI("SLEEP", "User selected auto-sleep=%us", (unsigned)os_sleep_timeout_sec);
        os_config_save();
        f_invalidate_page(FIGMA_PAGE_SETTINGS_MENU);
        f_invalidate_page(FIGMA_PAGE_SCR_SAVER);
        f_open_page(FIGMA_PAGE_SCR_SAVER);
    } else if (idx == 5) {
        sleep_active = 1;
        f_open_page(FIGMA_PAGE_SLEEP_SAVER);
    }
}

static void on_scr_saver_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    f_scr_saver_select((int)(intptr_t)lv_event_get_user_data(e));
}

static void f_build_scr_saver_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Man hinh cho" : "Scr Saver");

    static const char *t_labels[5] = {"15s", "30s", "60s", "120s", "OFF"};
    for (int i = 0; i < 5; ++i) {
        int sel = (os_sleep_timeout_sec == k_sleep_timeout_table[i]);
        int x = 16 + i * 58;
        lv_obj_t *pill = f_rect(p, x, 46, 54, 48,
                                sel ? 0x1D4ED8 : 0xFFFFFF, LV_OPA_COVER, 12,
                                sel ? 2 : 1, sel ? 0x1D4ED8 : 0xBFDBFE);
        f_icon_centered(pill, t_labels[i], &lv_font_montserrat_14, sel ? 0xFFFFFF : 0x0F172A);
    }

    lv_obj_t *info = f_rect(p, 16, 108, 288, 52, 0xFFFFFF, LV_OPA_COVER, 12, 1, 0xBFDBFE);
    lv_obj_t *ico = f_rect(info, 12, 10, 32, 32, 0xEFF6FF, LV_OPA_COVER, 10, 0, 0);
    f_icon_centered(ico, LV_SYMBOL_EYE_OPEN, &lv_font_montserrat_14, 0x1D4ED8);
    char ibuf[48];
    if (os_sleep_timeout_sec == 0) {
        snprintf(ibuf, sizeof(ibuf), os_lang_vi ? "Tu dong nghi: TAT" : "Auto-Sleep: OFF");
    } else {
        snprintf(ibuf, sizeof(ibuf), os_lang_vi ? "Nghi sau %us khong dung" : "Sleep after %us idle",
                 (unsigned)os_sleep_timeout_sec);
    }
    f_label(info, 54, 9, 224, ibuf, &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(info, 54, 29, 224,
            os_lang_vi ? "Hien mat Cu TYVOR" : "TYVOR Owl eye saver",
            &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);

    lv_obj_t *test_btn = f_rect(p, 16, 174, 288, 46, 0x1D4ED8, LV_OPA_COVER, 12, 0, 0);
    f_icon_centered(test_btn, os_lang_vi ? "Xem truoc ngay" : "Preview Now",
                    &lv_font_montserrat_14, 0xFFFFFF);
}

static void f_stick_mode_select(int mode) {
    os_stick_mode = (mode == 2) ? 2 : 1;
    esp_send_quickset_cmd((os_stick_mode == 2) ? 0x91u : 0x90u);
    os_config_save();
    f_invalidate_page(FIGMA_PAGE_SETTINGS_MENU);
    f_invalidate_page(FIGMA_PAGE_STICK_MODE);
    f_open_page(FIGMA_PAGE_STICK_MODE);
}

static void on_stick_mode_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    f_stick_mode_select((int)(intptr_t)lv_event_get_user_data(e));
}

static void f_build_stick_mode_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Che do can" : "Stick Mode");

    for (int m = 1; m <= 2; ++m) {
        int active = (os_stick_mode == m);
        int x = (m == 1) ? 14 : 166;
        lv_obj_t *card = f_rect(p, x, 38, 140, 182,
                                active ? 0xEFF6FF : 0xFFFFFF, LV_OPA_COVER, 14,
                                active ? 2 : 1,
                                active ? 0x1D4ED8 : 0xBFDBFE);
        char title[20];
        snprintf(title, sizeof(title), "MODE %d", m);
        f_label(card, 8, 10, 124, title, &lv_font_montserrat_14,
                active ? 0x1D4ED8 : 0x0F172A, LV_TEXT_ALIGN_CENTER);

        /* Highlight Throttle Stick in RED so user sees THR side instantly! */
        for (int g = 0; g < 2; ++g) {
            int is_thr_side = ((m == 1 && g == 1) || (m == 2 && g == 0));
            int gx = (g == 0) ? 14 : 78;
            lv_obj_t *ring = f_rect(card, gx, 38, 48, 48,
                                    is_thr_side ? 0xFEF2F2 : 0xF1F5F9, LV_OPA_COVER, 24,
                                    is_thr_side ? 2 : 1,
                                    is_thr_side ? 0xDC2626 : 0xCBD5E1);
            (void)f_rect(ring, 23, 8, 2, 32, 0xCBD5E1, LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(ring, 8, 23, 32, 2, 0xCBD5E1, LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(ring, 20, 20, 8, 8,
                         is_thr_side ? 0xDC2626 : (active ? 0x1D4ED8 : 0x64748B),
                         LV_OPA_COVER, 4, 0, 0);
        }

        f_label(card, 6, 94, 128,
                (m == 1) ? (os_lang_vi ? "GA BEN PHAI" : "THR RIGHT")
                         : (os_lang_vi ? "GA BEN TRAI" : "THR LEFT"),
                &lv_font_montserrat_12, 0xDC2626, LV_TEXT_ALIGN_CENTER);
        f_label(card, 6, 114, 128,
                (m == 1) ? (os_lang_vi ? "L: Yaw/Pit  R: Ga" : "L: Y/P   R: THR")
                         : (os_lang_vi ? "L: Ga   R: Rol/Pit" : "L: THR   R: R/P"),
                &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);

        lv_obj_t *badge = f_rect(card, 20, 142, 100, 26,
                                 active ? 0x1D4ED8 : 0xE2E8F0, LV_OPA_COVER, 9, 0, 0);
        f_label(badge, 0, 6, 100,
                os_lang_vi ? (active ? "DANG DUNG" : "CHON") : (active ? "ACTIVE" : "SELECT"),
                &lv_font_montserrat_12, active ? 0xFFFFFF : 0x475569, LV_TEXT_ALIGN_CENTER);

        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, on_stick_mode_cb, LV_EVENT_CLICKED, (void *)(intptr_t)m);
    }
}

static void f_thr_lock_toggle(void) {
    os_thr_lock_on = !os_thr_lock_on;
    os_qs_local_grace_ms = millis() + 2500;
    esp_send_quickset_cmd(os_thr_lock_on ? 0x81u : 0x80u);
    os_config_save();
    f_invalidate_page(FIGMA_PAGE_SETTINGS_MENU);
    f_invalidate_page(FIGMA_PAGE_THR_LOCK);
    f_open_page(FIGMA_PAGE_THR_LOCK);
}

static void f_build_thr_lock_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Khoa ga" : "THR Lock");

    lv_obj_t *card = f_rect(p, 16, 40, 288, 122, 0xFFFFFF, LV_OPA_COVER, 14, 2,
                            os_thr_lock_on ? 0xDC2626 : 0x16A34A);
    lv_obj_t *ico = f_rect(card, 120, 12, 48, 48,
                           os_thr_lock_on ? 0xFEE2E2 : 0xDCFCE7, LV_OPA_COVER, 24, 0, 0);
    f_icon_centered(ico, os_thr_lock_on ? LV_SYMBOL_WARNING : LV_SYMBOL_OK,
                    &lv_font_montserrat_20, os_thr_lock_on ? 0xDC2626 : 0x16A34A);

    f_label(card, 12, 68, 264,
            os_thr_lock_on ? (os_lang_vi ? "KHOA GA: DANG BAT" : "THR LOCK: ACTIVE")
                           : (os_lang_vi ? "KHOA GA: DANG TAT" : "THR LOCK: OFF"),
            &lv_font_montserrat_14, os_thr_lock_on ? 0xDC2626 : 0x15803D, LV_TEXT_ALIGN_CENTER);
    f_label(card, 12, 92, 264,
            os_lang_vi ? "Canh bao neu can ga cao khi bat may" : "Warns if throttle is high at startup",
            &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *btn = f_rect(p, 16, 176, 288, 46,
                           os_thr_lock_on ? 0x16A34A : 0xDC2626, LV_OPA_COVER, 12, 0, 0);
    f_icon_centered(btn,
                    os_thr_lock_on ? (os_lang_vi ? "Mo khoa ga" : "Unlock Throttle")
                                   : (os_lang_vi ? "Bat khoa ga an toan" : "Enable Safety Lock"),
                    &lv_font_montserrat_14, 0xFFFFFF);
}

static void f_language_select(int vi_on) {
    int nv = vi_on ? 1 : 0;
    if (os_lang_vi != nv) {
        os_lang_vi = nv;
        os_config_save();
        ESP_LOGI("LANG", "Language selected -> %s", os_lang_vi ? "VI" : "EN");
        f_invalidate_all_pages();
        f_open_page(FIGMA_PAGE_LANGUAGE);
    }
}

static void f_build_language_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Ngon ngu" : "Language");

    const char *codes[2]  = {"EN", "VI"};
    const char *titles[2] = {"English", "Tieng Viet"};
    const char *subs[2]   = {"English (International)", "Tieng Viet (Viet Nam)"};

    for (int i = 0; i < 2; ++i) {
        int sel = (i == (os_lang_vi ? 1 : 0));
        int y = 52 + i * 82;
        lv_obj_t *card = f_rect(p, 16, y, 288, 70,
                                sel ? 0xEFF6FF : 0xFFFFFF, LV_OPA_COVER, 14,
                                sel ? 2 : 1, sel ? 0x1D4ED8 : 0xBFDBFE);

        lv_obj_t *badge = f_rect(card, 14, 15, 40, 40,
                                 sel ? 0x1D4ED8 : 0xEFF6FF, LV_OPA_COVER, 12,
                                 sel ? 0 : 1, 0x3B82F6);
        f_label(badge, 0, 12, 40, codes[i], &lv_font_montserrat_14,
                sel ? 0xFFFFFF : 0x1D4ED8, LV_TEXT_ALIGN_CENTER);

        f_label(card, 66, 14, 170, titles[i], &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        f_label(card, 66, 36, 170, subs[i], &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);

        lv_obj_t *chk = f_rect(card, 246, 21, 28, 28,
                               sel ? 0x16A34A : 0xE2E8F0, LV_OPA_COVER, 14, 0, 0);
        if (sel) {
            f_icon_centered(chk, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
        }
    }

    f_label(p, 16, 214, 288,
            os_lang_vi ? "Tu dong luu & ap dung toan he thong" : "Auto-saved & applied across all screens",
            &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
}

static void f_settings_handle_card(int idx) {
    if (idx == 0) {
        nav_return_page = FIGMA_PAGE_SETTINGS_MENU;
        active_non_sleep_page = FIGMA_PAGE_CHANNELS;
        tyvor_trans_start_animated(FIGMA_PAGE_CHANNELS, TYVOR_SWIPE_RIGHT);
        return;
    } else if (idx == 1) {
        active_non_sleep_page = FIGMA_PAGE_LANGUAGE;
        f_invalidate_page(FIGMA_PAGE_LANGUAGE);
        f_open_page(FIGMA_PAGE_LANGUAGE);
        return;
    } else if (idx == 2) {
        active_non_sleep_page = FIGMA_PAGE_STICK_CAL;
        f_invalidate_page(FIGMA_PAGE_STICK_CAL);
        f_open_page(FIGMA_PAGE_STICK_CAL);
        return;
    } else if (idx == 3) {
        active_non_sleep_page = FIGMA_PAGE_STICK_MODE;
        f_invalidate_page(FIGMA_PAGE_STICK_MODE);
        f_open_page(FIGMA_PAGE_STICK_MODE);
        return;
    } else if (idx == 4) {
        active_non_sleep_page = FIGMA_PAGE_SCR_SAVER;
        f_invalidate_page(FIGMA_PAGE_SCR_SAVER);
        f_open_page(FIGMA_PAGE_SCR_SAVER);
        return;
    } else if (idx == 5) {
        active_non_sleep_page = FIGMA_PAGE_THR_LOCK;
        f_invalidate_page(FIGMA_PAGE_THR_LOCK);
        f_open_page(FIGMA_PAGE_THR_LOCK);
        return;
    }
    os_config_save();
    f_invalidate_page(FIGMA_PAGE_SETTINGS_MENU);
    f_open_page(FIGMA_PAGE_SETTINGS_MENU);
}

static int os_factory_reset_confirm = 0;

static void f_factory_reset_all(void) {
    tyvor_models_reset_defaults();
    os_models_save();
    os_active_model = 0;
    os_viewed_model = 0;
    os_telem_ratio_idx = 2;
    os_model_match = 0;
    os_rf_output_on = 1;
    os_rf_external = 0;
    os_lang_vi = 0;
    os_stick_mode = 2;
    os_thr_lock_on = 1;
    os_brightness_pct = 100;
    os_volume_pct = 45;
    os_bt_enabled = 1;
    os_sleep_timeout_sec = 120;
    os_cal_done_flash = 0;
    os_edit_slot_idx = -1;
    for (int i = 0; i < 4; ++i) {
        gimbal_min_cal[i] = 350;
        gimbal_max_cal[i] = 3745;
    }
    if (ui_endpoint.link.ready) {
        esp_send_quickset_cmd(0xC0u); /* Reset STM32 Stick Cal */
    }
    apply_model_profile(0);
    os_config_save();
    os_factory_reset_confirm = 0;
    active_non_sleep_page = FIGMA_PAGE_HOME;
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_HOME);
}

static void f_reset_settings_only(void) {
    os_lang_vi = 0;
    os_stick_mode = 2;
    os_thr_lock_on = 1;
    os_brightness_pct = 100;
    os_volume_pct = 45;
    os_bt_enabled = 1;
    os_sleep_timeout_sec = 120;
    os_config_save();
    active_non_sleep_page = FIGMA_PAGE_SETTINGS_MENU;
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_SETTINGS_MENU);
}

static void f_reset_handle_tap(int tx, int ty) {
    if (ty >= 40 && ty <= 102 && tx >= 14 && tx <= 306) {
        os_reset_scope = 0;
        f_invalidate_page(FIGMA_PAGE_RESET);
        f_open_page(FIGMA_PAGE_RESET);
    } else if (ty >= 106 && ty <= 168 && tx >= 14 && tx <= 306) {
        os_reset_scope = 1;
        f_invalidate_page(FIGMA_PAGE_RESET);
        f_open_page(FIGMA_PAGE_RESET);
    } else if (ty >= 174 && ty <= 228) {
        if (tx < 160) {
            f_navigate_back();
        } else {
            if (os_reset_scope == 0) f_reset_settings_only();
            else f_factory_reset_all();
        }
    }
}

static void f_build_reset_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Khoi phuc goc" : "Factory Reset");

    const char *r_titles[2] = {
        os_lang_vi ? "Reset Cai dat" : "Reset Settings",
        os_lang_vi ? "Reset Toan bo" : "Factory Reset All"
    };
    const char *r_subs[2] = {
        os_lang_vi ? "Giu 4 mau may bay, dat lai cai dat" : "Keep models, reset system settings",
        os_lang_vi ? "Xoa het mau, kenh & hieu chuan can" : "Erase models, channels & stick cal"
    };

    for (int i = 0; i < 2; ++i) {
        int sel = (os_reset_scope == i);
        int y = 42 + i * 64;
        lv_obj_t *card = f_rect(p, 16, y, 288, 56,
                                sel ? (i == 1 ? 0xFEF2F2 : 0xEFF6FF) : 0xFFFFFF,
                                LV_OPA_COVER, 12, sel ? 2 : 1,
                                sel ? (i == 1 ? 0xDC2626 : 0x1D4ED8) : 0xBFDBFE);
        f_label(card, 14, 9, 224, r_titles[i], &lv_font_montserrat_14,
                (i == 1 && sel) ? 0xDC2626 : 0x0F172A, LV_TEXT_ALIGN_LEFT);
        f_label(card, 14, 30, 224, r_subs[i], &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);

        lv_obj_t *chk = f_rect(card, 248, 15, 26, 26,
                               sel ? (i == 1 ? 0xDC2626 : 0x1D4ED8) : 0xE2E8F0,
                               LV_OPA_COVER, 13, 0, 0);
        if (sel) {
            f_icon_centered(chk, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
        }
    }

    /* Bottom Confirm Bar: Cancel | Confirm Reset */
    lv_obj_t *b_cancel = f_rect(p, 16, 178, 138, 44, 0xFFFFFF, LV_OPA_COVER, 12, 1, 0x94A3B8);
    f_icon_centered(b_cancel, os_lang_vi ? "Huy" : "Cancel", &lv_font_montserrat_14, 0x0F172A);

    lv_obj_t *b_ok = f_rect(p, 166, 178, 138, 44, 0xDC2626, LV_OPA_COVER, 12, 0, 0);
    f_icon_centered(b_ok, os_lang_vi ? "Xac nhan" : "Confirm", &lv_font_montserrat_14, 0xFFFFFF);
}

static void on_settings_reset_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    os_reset_scope = 1;
    active_non_sleep_page = FIGMA_PAGE_RESET;
    f_invalidate_page(FIGMA_PAGE_RESET);
    f_open_page(FIGMA_PAGE_RESET);
}

static void on_settings_card_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    os_factory_reset_confirm = 0;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    f_settings_handle_card(idx);
}

static void f_build_settings_menu_page(lv_obj_t *p) {
    f_build_menu_row_header(p, FIGMA_PAGE_SETTINGS_MENU);

    lv_obj_t *vp = lv_obj_create(p);
    w_settings_vp = vp;
    lv_obj_set_pos(vp, 0, SY(32));
    lv_obj_set_size(vp, UI_W, SY(208));
    lv_obj_set_style_bg_opa(vp, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(vp, 0, 0);
    lv_obj_set_style_pad_all(vp, 0, 0);
    lv_obj_set_style_pad_bottom(vp, 12, 0);
    lv_obj_add_flag(vp, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(vp, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(vp, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(vp, LV_SCROLLBAR_MODE_AUTO);

    const char *st_titles[6] = {
        os_lang_vi ? "Kenh TX" : "Channels",
        os_lang_vi ? "Ngon ngu" : "Language",
        os_lang_vi ? "Chinh can" : "Stick Cal",
        os_lang_vi ? "Che do can" : "Stick Mode",
        os_lang_vi ? "Man hinh cho" : "Scr Saver",
        os_lang_vi ? "Khoa ga" : "THR Lock"
    };
    char scr_sub[24];
    if (os_sleep_timeout_sec == 0) snprintf(scr_sub, sizeof(scr_sub), os_lang_vi ? "TAT" : "OFF");
    else snprintf(scr_sub, sizeof(scr_sub), os_lang_vi ? "%us Cho" : "%us Sleep", (unsigned)os_sleep_timeout_sec);

    const char *st_subs[6] = {
        os_lang_vi ? "10 Kenh" : "10 CH Setup",
        os_lang_vi ? "Tieng Viet" : "English",
        os_cal_done_flash ? (os_lang_vi ? "Da luu OK!" : "Saved OK!")
                          : (os_lang_vi ? "Chinh Min/Max" : "Calibrate"),
        (os_stick_mode == 2) ? (os_lang_vi ? "Che do 2 (Ga-T)" : "Mode 2 (THR-L)")
                             : (os_lang_vi ? "Che do 1 (Ga-P)" : "Mode 1 (THR-R)"),
        scr_sub,
        os_thr_lock_on ? (os_lang_vi ? "Dang Khoa" : "Active")
                       : (os_lang_vi ? "Da Mo" : "Unlocked")
    };
    static const uint32_t st_bg[6] = {
        0xEFF6FF, 0xEEF2FF, 0xDCFCE7, 0xFEF3C7, 0xF3E8FF, 0xFEE2E2
    };
    static const uint32_t st_fg[6] = {
        0x1D4ED8, 0x4F46E5, 0x16A34A, 0xD97706, 0x7C3AED, 0xDC2626
    };
    static const char *st_glyph[6] = {
        NULL,
        LV_SYMBOL_KEYBOARD,
        NULL,
        LV_SYMBOL_SHUFFLE,
        LV_SYMBOL_EYE_OPEN,
        LV_SYMBOL_WARNING
    };

    for (int i = 0; i < 6; ++i) {
        int col = i % 2;
        int row = i / 2;
        int x = 14 + col * 150;
        int y = 4 + row * 66;

        int highlight = (i == 5 && os_thr_lock_on);
        lv_obj_t *card = f_rect(vp, x, y, 142, 58, 0xFFFFFF, LV_OPA_COVER, 12, 1,
                                highlight ? 0xDC2626 : 0xBFDBFE);
        lv_obj_t *circle = f_rect(card, 8, 13, 32, 32, st_bg[i], LV_OPA_COVER, 16, 1, st_fg[i]);
        if (i == 0) {
            /* Symmetric 3-bar channel meter icon inside 30x30 inner box */
            (void)f_rect(circle, 6, 13, 4, 10, st_fg[0], LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(circle, 13, 7, 4, 16, st_fg[0], LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(circle, 20, 10, 4, 13, st_fg[0], LV_OPA_COVER, 1, 0, 0);
        } else if (i == 2) {
            /* Symmetric gimbal crosshair target icon inside 30x30 inner box */
            lv_obj_t *ring = f_rect(circle, 7, 7, 16, 16, st_bg[2], LV_OPA_TRANSP, 8, 1, st_fg[2]);
            (void)f_rect(ring, 5, 5, 4, 4, st_fg[2], LV_OPA_COVER, 2, 0, 0);
            (void)f_rect(circle, 14, 2, 2, 4, st_fg[2], LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(circle, 14, 24, 2, 4, st_fg[2], LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(circle, 2, 14, 4, 2, st_fg[2], LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(circle, 24, 14, 4, 2, st_fg[2], LV_OPA_COVER, 1, 0, 0);
        } else {
            f_icon_centered(circle, st_glyph[i], &lv_font_montserrat_14, st_fg[i]);
        }

        f_label(card, 46, 10, 90, st_titles[i], &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        f_label(card, 46, 30, 90, st_subs[i], &lv_font_montserrat_12,
                highlight ? 0xDC2626 : 0x475569, LV_TEXT_ALIGN_LEFT);

        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, on_settings_card_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    /* Factory Reset Card (scrollable below main cards, styled like settings cards, 2-tap confirm) */
    lv_obj_t *rst_card = f_rect(vp, 14, 202, 292, 58,
                                os_factory_reset_confirm ? 0xFEE2E2 : 0xFFFFFF, LV_OPA_COVER, 12, 1,
                                os_factory_reset_confirm ? 0xDC2626 : 0xBFDBFE);
    lv_obj_t *rst_circle = f_rect(rst_card, 8, 13, 32, 32, 0xFEE2E2, LV_OPA_COVER, 16, 1, 0xDC2626);
    f_icon_centered(rst_circle, LV_SYMBOL_REFRESH, &lv_font_montserrat_14, 0xDC2626);
    f_label(rst_card, 46, 10, 236,
            os_lang_vi ? "Khoi phuc goc" : "Factory Reset",
            &lv_font_montserrat_14, os_factory_reset_confirm ? 0xB91C1C : 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(rst_card, 46, 30, 236,
            os_factory_reset_confirm
                ? (os_lang_vi ? "Bam lan nua de xac nhan!" : "Tap again to confirm reset!")
                : (os_lang_vi ? "Dat lai tat ca ve mac dinh" : "Reset all settings & models"),
            &lv_font_montserrat_12, os_factory_reset_confirm ? 0xDC2626 : 0x475569, LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(rst_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(rst_card, on_settings_reset_cb, LV_EVENT_CLICKED, NULL);

    if (os_factory_reset_confirm) {
        lv_obj_scroll_to_y(vp, 999, LV_ANIM_OFF);
    }
}

/* ============================================================================
 * PAGE 8: TYVOR ABOUT PAGE (Swipe Right from Settings — Figma Node 2070:287)
 * ========================================================================== */
static void f_about_format_vals(char *elrs_info, size_t elrs_sz,
                                char *mod_info, size_t mod_sz,
                                char *adc_info, size_t adc_sz,
                                char *link_info, size_t link_sz) {
    const tyvor_core_snapshot_t *snap = &ui_endpoint.state.snapshot;
    int link_ok = ui_endpoint.link.ready && ui_endpoint.state.valid;
    snprintf(elrs_info, elrs_sz, "%umW | %uHz",
             (unsigned)k_power_mw_table[os_power_idx],
             (unsigned)k_elrs_rate_table[os_elrs_rate_idx]);
    snprintf(mod_info, mod_sz, "%s (%s)",
             k_os_models[os_active_model].tab_name,
             get_drone_flight_mode_name(snap, link_ok, os_active_model));
    int n_conn = (int)gimbal_connected[0] + (int)gimbal_connected[1] +
                 (int)gimbal_connected[2] + (int)gimbal_connected[3];
    if (n_conn > 0) {
        snprintf(adc_info, adc_sz, "%d/4 ADC1 (M%d)", n_conn, os_stick_mode);
    } else if (link_ok && snap->input_valid) {
        snprintf(adc_info, adc_sz, "4/4 STM32 (M%d)", os_stick_mode);
    } else {
        snprintf(adc_info, adc_sz, "0/4 (M%d)", os_stick_mode);
    }
    snprintf(link_info, link_sz, "%s (%" PRIu32 "f)",
             ui_endpoint.link.ready ? "100Hz OK" : (os_lang_vi ? "Doc lap" : "Standalone"),
             ui_endpoint.link.parser.stats.frames);
}

static void f_build_about_page(lv_obj_t *p) {
    f_build_menu_row_header(p, FIGMA_PAGE_ABOUT);

    /* Single clean TYVOR brand row (NO duplicate owl logo!) */
    f_tyvor_logo(p, 22, 37, 0x0F2D5C);
    lv_obj_t *ver_pill = f_rect(p, 186, 36, 114, 20, 0xEFF6FF, LV_OPA_COVER, 10, 1, 0x3B82F6);
    f_label(ver_pill, 0, 3, 114, "TYVOR OS v1.0", &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_CENTER);

    char elrs_info[32], mod_info[32], adc_info[32], link_info[32];
    f_about_format_vals(elrs_info, sizeof(elrs_info),
                        mod_info, sizeof(mod_info),
                        adc_info, sizeof(adc_info),
                        link_info, sizeof(link_info));

    memset(w_about_vals, 0, sizeof(w_about_vals));

    /* 4 Figma-style Horizontal Capsules (Figma 2070:287 adapted to 320x240 Ice Blue Light) */
    /* Capsule 1: RC FW */
    lv_obj_t *c1 = f_rect(p, 20, 62, 280, 38, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(c1, 16, 10, 110, "RC FW", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(c1, 130, 11, 134, "1.0.0 (F407+S3)", &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_RIGHT);

    /* Capsule 2: ELRS FW (live updated via w_about_vals[0]) */
    lv_obj_t *c2 = f_rect(p, 20, 106, 280, 38, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(c2, 16, 10, 110, "ELRS FW", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    w_about_vals[0] = f_label(c2, 126, 11, 138, elrs_info, &lv_font_montserrat_12, 0x15803D, LV_TEXT_ALIGN_RIGHT);

    /* Capsule 3: MCU Link (live updated via w_about_vals[3]) */
    lv_obj_t *c3 = f_rect(p, 20, 150, 280, 38, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(c3, 16, 10, 110, os_lang_vi ? "Ket noi MCU" : "MCU Link", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    w_about_vals[3] = f_label(c3, 126, 11, 138, link_info, &lv_font_montserrat_12, 0x15803D, LV_TEXT_ALIGN_RIGHT);

    /* Capsule 4: FW Update (with right chevron matching Figma 2070:287) */
    lv_obj_t *c4 = f_rect(p, 20, 194, 280, 38, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(c4, 16, 10, 130, os_lang_vi ? "Cap nhat FW" : "FW Update", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(c4, 152, 11, 96, "USB / WiFi", &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_RIGHT);
    f_label(c4, 254, 11, 14, LV_SYMBOL_RIGHT, &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_CENTER);
}

/* ============================================================================
 * PAGE 9 (AND IDLE SLEEP MODE): OFFICIAL TYVOR LOGO & PREDATORY OWL FACE
 * ========================================================================== */
static void f_build_sleep_saver_page(lv_obj_t *p) {
    /* Seamless deep-night background matching tyvor_boot_logo_base (0x07101E) */
    w_sleep_card = f_rect(p, 0, 0, 320, 240, 0x07101E, LV_OPA_COVER, 0, 0, 0);

    /* Centered Official TYVOR Owl Face + Logo (220x153 RGB565 with multi-mood eyes) */
    set_boot_eye_blink_stage(0);
    last_sleep_blink_stage = 0;
    last_sleep_zzz_step = -1;
    w_sleep_owl_img = lv_image_create(w_sleep_card);
    lv_obj_remove_style_all(w_sleep_owl_img);
    lv_image_set_src(w_sleep_owl_img, &tyvor_boot_logo_dsc);
    lv_obj_set_pos(w_sleep_owl_img, (UI_W - TYVOR_BOOT_LOGO_W) / 2, (UI_H - TYVOR_BOOT_LOGO_H) / 2);
    lv_obj_set_size(w_sleep_owl_img, TYVOR_BOOT_LOGO_W, TYVOR_BOOT_LOGO_H);

    /* Floating "z z Z" sleep indicators (visible during sleep stage) */
    w_sleep_zzz[0] = f_label(w_sleep_card, 212, 77, 20, "z", &lv_font_montserrat_12, 0x38BDF8, LV_TEXT_ALIGN_CENTER);
    w_sleep_zzz[1] = f_label(w_sleep_card, 224, 63, 20, "z", &lv_font_montserrat_14, 0x7DD3FC, LV_TEXT_ALIGN_CENTER);
    w_sleep_zzz[2] = f_label(w_sleep_card, 238, 47, 24, "Z", &lv_font_montserrat_14, 0xE0F2FE, LV_TEXT_ALIGN_CENTER);
    for (int i = 0; i < 3; ++i) lv_obj_add_flag(w_sleep_zzz[i], LV_OBJ_FLAG_HIDDEN);

    /* Happy sparkles (outer empty dark margins, zero logo overlap) */
    w_sleep_happy[0] = f_label(w_sleep_card, 26, 71, 20, "+", &lv_font_montserrat_14, 0x38BDF8, LV_TEXT_ALIGN_CENTER);
    w_sleep_happy[1] = f_label(w_sleep_card, 268, 59, 20, "*", &lv_font_montserrat_14, 0xFDE047, LV_TEXT_ALIGN_CENTER);
    w_sleep_happy[2] = f_label(w_sleep_card, 276, 85, 16, "+", &lv_font_montserrat_12, 0x7DD3FC, LV_TEXT_ALIGN_CENTER);
    for (int i = 0; i < 3; ++i) lv_obj_add_flag(w_sleep_happy[i], LV_OBJ_FLAG_HIDDEN);

    /* Sad falling cyan tear droplets (outer left margin) */
    w_sleep_sad[0] = f_rect(w_sleep_card, 38, 89, 4, 6, 0x38BDF8, LV_OPA_COVER, 2, 0, 0);
    w_sleep_sad[1] = f_rect(w_sleep_card, 44, 101, 3, 5, 0x7DD3FC, LV_OPA_COVER, 2, 0, 0);
    for (int i = 0; i < 2; ++i) lv_obj_add_flag(w_sleep_sad[i], LV_OBJ_FLAG_HIDDEN);

    /* Angry pulsing 4-bar spark mark (upper-right empty margin) */
    w_sleep_angry[0] = f_rect(w_sleep_card, 250, 57, 8, 3, 0xEF4444, LV_OPA_COVER, 1, 0, 0);
    w_sleep_angry[1] = f_rect(w_sleep_card, 260, 63, 3, 8, 0xF59E0B, LV_OPA_COVER, 1, 0, 0);
    w_sleep_angry[2] = f_rect(w_sleep_card, 246, 63, 3, 8, 0xF59E0B, LV_OPA_COVER, 1, 0, 0);
    w_sleep_angry[3] = f_rect(w_sleep_card, 250, 73, 8, 3, 0xEF4444, LV_OPA_COVER, 1, 0, 0);
    for (int i = 0; i < 4; ++i) lv_obj_add_flag(w_sleep_angry[i], LV_OBJ_FLAG_HIDDEN);
    last_sleep_mood_tick = -1;
}

static void f_clean_invalidated_pages(void) {
    if (in_lvgl_handler) {
        deferred_clean_invalidated = 1;
        return;
    }
    deferred_clean_invalidated = 0;
    for (unsigned i = 0; i < FIGMA_PAGE_COUNT; ++i) {
        if (!page_built[i] && i != figma_page && page_containers[i]) {
            lv_anim_delete(page_containers[i], f_page_anim_x_cb);
            lv_anim_delete(page_containers[i], f_page_anim_y_cb);
            if (i == FIGMA_PAGE_MODELS && w_mod_track) {
                lv_anim_delete(w_mod_track, f_mod_track_anim_x_cb);
            }
            lv_obj_clean(page_containers[i]);
            reset_page_widgets(i);
        }
    }
}

