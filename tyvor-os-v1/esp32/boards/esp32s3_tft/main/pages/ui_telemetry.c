/* ============================================================================
 * PAGE 4: TYVOR TELEMETRY (Left of HOME — Swipe Right from HOME)
 * ========================================================================== */
static void f_build_telemetry_page(lv_obj_t *p) {
    f_build_top_header(p, 0, os_lang_vi ? "Thong so bay" : "Telemetry");

    /* Vertical scrollable viewport (opaque solid bg + clean flat cards for smooth SPI scroll) */
    lv_obj_t *vp = lv_obj_create(p);
    w_tel_vp = vp;
    lv_obj_set_pos(vp, 0, SY(32));
    lv_obj_set_size(vp, UI_W, SY(208));
    lv_obj_set_style_bg_color(vp, lv_color_hex(0xB4D4F7), 0);
    lv_obj_set_style_bg_opa(vp, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(vp, 0, 0);
    lv_obj_set_style_pad_all(vp, 0, 0);
    lv_obj_set_style_pad_bottom(vp, 12, 0);
    lv_obj_add_flag(vp, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(vp, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(vp, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(vp, LV_SCROLLBAR_MODE_AUTO);

    typedef struct {
        const char *name;
        int group_idx;
        int full_width;
    } tel_field_def_t;

    static const tel_field_def_t k_tel_fields[23] = {
        /* Group 0: RF Link */
        {"1RSS", 0, 0}, {"2RSS", 0, 0},
        {"RQLY", 0, 0}, {"RSNR", 0, 0},
        {"ANT",  0, 0}, {"RFMD", 0, 0},
        /* Group 1: TX & Power */
        {"TPWR", 1, 0}, {"TRSS", 1, 0},
        {"TQly", 1, 0}, {"TSNR", 1, 0},
        {"RxBT", 1, 0}, {"Curr", 1, 0},
        /* Group 2: Battery & Attitude */
        {"Capa", 2, 0}, {"Bat%", 2, 0},
        {"Ptch", 2, 0}, {"Roll", 2, 0},
        {"Yaw",  2, 0}, {"FM",   2, 0},
        /* Group 3: GPS */
        {"GPS",  3, 1},
        {"GSpd", 3, 0}, {"Hdg",  3, 0},
        {"Alt",  3, 0}, {"Sats", 3, 0},
    };
    int y = 4;
    int last_grp = -1;
    int col = 0;
    for (int i = 0; i < 23; ++i) {
        if (k_tel_fields[i].group_idx != last_grp) {
            if (col == 1) {
                y += 48;
                col = 0;
            }
            if (last_grp != -1) y += 4;
            last_grp = k_tel_fields[i].group_idx;
        }

        int full = k_tel_fields[i].full_width;
        if (full && col == 1) {
            y += 48;
            col = 0;
        }
        int x = full ? 14 : (14 + col * 150);
        int w = full ? 292 : 142;

        lv_obj_t *card = f_rect(vp, x, y, w, 42, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0xBFDBFE);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(card, LV_OBJ_FLAG_GESTURE_BUBBLE);

        lv_obj_t *name_lbl = f_label(card, 12, 13, full ? 60 : 54, k_tel_fields[i].name,
                &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);
        lv_obj_clear_flag(name_lbl, LV_OBJ_FLAG_CLICKABLE);
        w_tel_val[i] = f_label(card, full ? 72 : 62, 12, full ? 208 : 68, "---",
                               &lv_font_montserrat_14, 0xDC2626, LV_TEXT_ALIGN_RIGHT);
        lv_obj_clear_flag(w_tel_val[i], LV_OBJ_FLAG_CLICKABLE);

        if (full) {
            y += 48;
            col = 0;
        } else {
            col++;
            if (col >= 2) {
                col = 0;
                y += 48;
            }
        }
    }
}

/* ============================================================================
 * PAGE 5: TYVOR QUICK SETTINGS SHADE (Swipe DOWN from HOME)
 * ========================================================================== */
static void on_qshade_action_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    int act = (int)(intptr_t)lv_event_get_user_data(e);
    if (act == 0) {
        os_brightness_pct += 25;
        if (os_brightness_pct > 100) os_brightness_pct = 25;
    } else if (act == 1) {
        os_volume_pct += 25;
        if (os_volume_pct > 100) os_volume_pct = 0;
    } else if (act == 2) {
        os_bt_enabled = !os_bt_enabled;
        f_invalidate_all_pages();
    } else if (act == 3) {
        os_touch_locked = !os_touch_locked;
    }
    os_config_save();
    f_invalidate_page(FIGMA_PAGE_QUICK_SETTINGS);
    f_open_page(FIGMA_PAGE_QUICK_SETTINGS);
}

static void f_build_quick_settings_page(lv_obj_t *p) {
    (void)on_qshade_action_cb;
    f_build_top_header(p, 0, NULL);

    /* Card 1: Brightness (Do sang) — cleanly centered below top header, no title or X button */
    char br_buf[16];
    snprintf(br_buf, sizeof(br_buf), "%d%%", os_brightness_pct);
    lv_obj_t *br_card = f_rect(p, 16, 44, 288, 78, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(br_card, 14, 13, 18, LV_SYMBOL_EYE_OPEN, &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_LEFT);
    f_label(br_card, 36, 13, 150, os_lang_vi ? "Do sang" : "Brightness",
            &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    w_qs_br_lbl = f_label(br_card, 214, 13, 60, br_buf, &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_RIGHT);
    lv_obj_t *br_tr = f_rect(br_card, 14, 48, 260, 10, 0xE2EEFC, LV_OPA_COVER, 5, 0, 0);
    int bw = (260 * os_brightness_pct) / 100;
    if (bw < 8) bw = 8;
    w_qs_br_fill = f_rect(br_tr, 0, 0, bw, 10, 0x1D4ED8, LV_OPA_COVER, 5, 0, 0);
    w_qs_br_knob = f_rect(br_card, 14 + bw - 9, 44, 18, 18, 0xFFFFFF, LV_OPA_COVER, 9, 2, 0x1D4ED8);

    /* Card 2: Volume (Am luong) */
    char vol_buf[16];
    snprintf(vol_buf, sizeof(vol_buf), "%d%%", os_volume_pct);
    lv_obj_t *vol_card = f_rect(p, 16, 136, 288, 78, 0xFFFFFF, LV_OPA_COVER, 14, 1, 0xBFDBFE);
    f_label(vol_card, 14, 13, 18, (os_volume_pct == 0) ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX,
            &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_LEFT);
    f_label(vol_card, 36, 13, 150, os_lang_vi ? "Am luong" : "Volume",
            &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    w_qs_vol_lbl = f_label(vol_card, 214, 13, 60, vol_buf, &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_RIGHT);
    lv_obj_t *vol_tr = f_rect(vol_card, 14, 48, 260, 10, 0xE2EEFC, LV_OPA_COVER, 5, 0, 0);
    int vw = (260 * os_volume_pct) / 100;
    if (vw < 6) vw = 6;
    w_qs_vol_fill = f_rect(vol_tr, 0, 0, vw, 10, 0x1D4ED8, LV_OPA_COVER, 5, 0, 0);
    w_qs_vol_knob = f_rect(vol_card, 14 + vw - 9, 44, 18, 18, 0xFFFFFF, LV_OPA_COVER, 9, 2, 0x1D4ED8);
}

/* ============================================================================
 * USB MODE SELECTOR MODAL (Simulator USB-HID Joystick vs Charge / Normal)
 * ========================================================================== */
static void f_usb_modal_close(void) {
    if (w_usb_modal_overlay) {
        lv_obj_del(w_usb_modal_overlay);
        w_usb_modal_overlay = NULL;
    }
}

static void f_usb_sync_sim_pill(void) {
    if (os_usb_mode == TYVOR_USB_MODE_SIM) {
        if (!w_usb_sim_pill) {
            w_usb_sim_pill = f_rect(lv_layer_top(), 128, 2, 64, 18,
                                    0x1D4ED8, LV_OPA_COVER, 9, 1, 0x3B82F6);
            f_label(w_usb_sim_pill, 0, 1, 64, "USB SIM",
                    &lv_font_montserrat_12, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
        }
    } else if (w_usb_sim_pill) {
        lv_obj_del(w_usb_sim_pill);
        w_usb_sim_pill = NULL;
    }
}

static void f_usb_select_mode(tyvor_usb_mode_t mode) {
    tyvor_usb_mode_t prev = os_usb_mode;
    f_usb_modal_close();
    os_usb_mode = mode;

    if (mode == TYVOR_USB_MODE_SIM && prev != TYVOR_USB_MODE_SIM) {
        os_usb_rf_was_on = os_rf_output_on;
        if (os_rf_output_on) {
            os_rf_output_on = 0;
            esp_send_quickset_cmd(0x30u); /* Turn OFF ELRS RF while flying Simulator */
        }
        ESP_LOGI(TAG, "USB Mode -> SIMULATOR (USB-HID Joystick active, RF paused)");
    } else if (mode != TYVOR_USB_MODE_SIM && prev == TYVOR_USB_MODE_SIM) {
        if (os_usb_rf_was_on && !os_rf_output_on) {
            os_rf_output_on = 1;
            esp_send_quickset_cmd(0x31u); /* Restore ELRS RF */
        }
        ESP_LOGI(TAG, "USB Mode -> %s (RF restored=%d)",
                 (mode == TYVOR_USB_MODE_CHARGE) ? "CHARGE/NORMAL" : "DISCONNECTED",
                 os_rf_output_on);
    } else {
        ESP_LOGI(TAG, "USB Mode -> %d", (int)mode);
    }

    f_usb_sync_sim_pill();
    if (figma_page == FIGMA_PAGE_QUICK_SETTINGS) {
        f_invalidate_page(FIGMA_PAGE_QUICK_SETTINGS);
        f_open_page(FIGMA_PAGE_QUICK_SETTINGS);
    }
}

static void f_usb_modal_open(void) {
    f_usb_modal_close();

    w_usb_modal_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(w_usb_modal_overlay);
    lv_obj_set_pos(w_usb_modal_overlay, 0, 0);
    lv_obj_set_size(w_usb_modal_overlay, UI_W, UI_H);
    lv_obj_set_style_bg_color(w_usb_modal_overlay, lv_color_hex(0x0F172A), 0);
    lv_obj_set_style_bg_opa(w_usb_modal_overlay, 168, 0);
    lv_obj_clear_flag(w_usb_modal_overlay, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *card = f_rect(w_usb_modal_overlay, 22, 28, 276, 184,
                            0xFFFFFF, LV_OPA_COVER, 16, 2, 0x1D4ED8);

    /* Header badge + title */
    lv_obj_t *badge = f_rect(card, 14, 12, 34, 34, 0xEFF6FF, LV_OPA_COVER, 10, 1, 0x3B82F6);
    f_icon_centered(badge, LV_SYMBOL_USB, &lv_font_montserrat_14, 0x1D4ED8);

    f_label(card, 56, 12, 206,
            os_lang_vi ? "Da cam cap USB" : "USB Connected",
            &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(card, 56, 32, 206,
            os_lang_vi ? "Chon che do hoat dong:" : "Select USB mode:",
            &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);

    /* Option 1: Simulator (USB-HID Joystick) */
    int sim_sel = (os_usb_mode == TYVOR_USB_MODE_SIM);
    lv_obj_t *b_sim = f_rect(card, 14, 60, 248, 52,
                             0x1D4ED8, LV_OPA_COVER, 12,
                             sim_sel ? 2 : 0, 0x3B82F6);
    f_label(b_sim, 14, 8, 220,
            os_lang_vi ? "Tap bay Simulator (USB)" : "USB Joystick (Simulator)",
            &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_LEFT);
    f_label(b_sim, 14, 29, 220,
            os_lang_vi ? "Liftoff / Velocidrone (Tam tat RF)" : "Liftoff / Velocidrone (RF paused)",
            &lv_font_montserrat_12, 0xDBEAFE, LV_TEXT_ALIGN_LEFT);

    /* Option 2: Charge Only / Normal RF Flight */
    int chg_sel = (os_usb_mode == TYVOR_USB_MODE_CHARGE);
    lv_obj_t *b_chg = f_rect(card, 14, 120, 248, 52,
                             chg_sel ? 0xEFF6FF : 0xF8FAFC, LV_OPA_COVER, 12,
                             chg_sel ? 2 : 1, chg_sel ? 0x1D4ED8 : 0x3B82F6);
    f_label(b_chg, 14, 8, 220,
            os_lang_vi ? "Chi sac / Bay thuong" : "Charge Only / Normal",
            &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    f_label(b_chg, 14, 29, 220,
            os_lang_vi ? "Giu nguyen che do bay RF" : "Keep normal RF flight mode",
            &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);
}

