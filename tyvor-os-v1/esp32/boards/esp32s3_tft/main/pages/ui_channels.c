/* ============================================================================
 * PAGE 2: TYVOR CH VIEW (Figma Node 2053:80 — Live 10CH Gimbal Monitor)
 * ========================================================================== */
static void f_build_ch_view_page(lv_obj_t *p) {
    f_build_top_header(p, 1, os_lang_vi ? "Xem 10 Kenh" : "CH View");

    static const char *ch_names[10] = {
        "CH1(Roll)", "CH2(Pitch)", "CH3(Thr)",  "CH4(Yaw)", "CH5(ARM)",
        "CH6(Pot)",  "CH7(SB)",    "CH8(SC)",   "CH9(S2)",  "CH10(SD)"
    };
    static const uint32_t ch_colors[10] = {
        0x1D4ED8, 0x0284C7, 0xEF4444, 0x1D4ED8, 0x16A34A,
        0x9333EA, 0x6366F1, 0x6366F1, 0xA855F7, 0x6366F1
    };

    for (int i = 0; i < 10; ++i) {
        int col = i / 5;
        int row = i % 5;
        int x = (col == 0) ? 14 : 166;
        int y = 34 + row * 40;

        f_label(p, x, y, 88, ch_names[i], &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        w_chv_pct[i] = f_label(p, x + 88, y, 52, "0%",
                               &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_RIGHT);

        lv_obj_t *track = f_rect(p, x, y + 17, 140, 12, 0xCBD5E1, LV_OPA_COVER, 6, 0, 0);
        w_chv_fill[i] = f_rect(track, 0, 0, 70, 12, ch_colors[i], LV_OPA_COVER, 6, 0, 0);
        w_chv_tick[i] = f_rect(track, 69, 0, 2, 12, 0x0F172A, LV_OPA_COVER, 0, 0, 0);
    }
}

/* ============================================================================
 * PAGE 3: TYVOR CHANNELS (Complete 10-CH Overview + Interactive Per-CH Setup)
 * ========================================================================== */
static void f_channels_sync_rev_to_stm32(int ch) {
    if (ch >= 0 && ch < 5) {
        if (os_ch_cfg[ch].rev) os_ch_rev_mask |= (uint8_t)(1u << ch);
        else os_ch_rev_mask &= (uint8_t)~(1u << ch);
        if (ch < 4) esp_send_quickset_cmd((uint8_t)(0xD0u | (os_ch_rev_mask & 0x0Fu)));
        else esp_send_quickset_cmd((uint8_t)(0xE0u | ((os_ch_rev_mask >> 4) & 0x01u)));
    }
}

static void f_channels_handle_tap(int tx, int ty) {
    if (os_ch_edit_idx < 0) {
        /* 10-CH Overview Grid: 2 cols x 5 rows (y=32..232, row_h=40) */
        if (ty >= 32 && ty <= 234) {
            int row = (ty - 32) / 40;
            int col = (tx >= 160) ? 1 : 0;
            int idx = col * 5 + row;
            if (row >= 0 && row < 5 && idx >= 0 && idx < 10) {
                os_ch_edit_idx = idx;
                f_invalidate_page(FIGMA_PAGE_CHANNELS);
                f_open_page(FIGMA_PAGE_CHANNELS);
            }
        }
        return;
    }

    int ch = os_ch_edit_idx;
    if (ch < 0 || ch > 9) { os_ch_edit_idx = -1; return; }

    int changed = 0;
    if (ty >= 68 && ty <= 104) {
        /* Row 1: Direction NOR | REV */
        uint8_t new_rev = (tx >= 224) ? 1u : 0u;
        if (tx >= 140 && os_ch_cfg[ch].rev != new_rev) {
            os_ch_cfg[ch].rev = new_rev;
            f_channels_sync_rev_to_stm32(ch);
            changed = 1;
        }
    } else if (ty >= 108 && ty <= 144) {
        /* Row 2: Subtrim (-) | 0% | (+) */
        if (tx >= 140 && tx < 196) {
            if (os_ch_cfg[ch].subtrim > -50) { os_ch_cfg[ch].subtrim -= 2; changed = 1; }
        } else if (tx >= 196 && tx < 252) {
            if (os_ch_cfg[ch].subtrim != 0) { os_ch_cfg[ch].subtrim = 0; changed = 1; }
        } else if (tx >= 252 && tx <= 308) {
            if (os_ch_cfg[ch].subtrim < 50) { os_ch_cfg[ch].subtrim += 2; changed = 1; }
        }
    } else if (ty >= 148 && ty <= 184) {
        /* Row 3: Endpoint Min (-/+) | Max (-/+) */
        if (tx >= 12 && tx < 84) {
            if (os_ch_cfg[ch].min_pct > 50) { os_ch_cfg[ch].min_pct -= 5; changed = 1; }
        } else if (tx >= 84 && tx < 156) {
            if (os_ch_cfg[ch].min_pct < 100) { os_ch_cfg[ch].min_pct += 5; changed = 1; }
        } else if (tx >= 164 && tx < 236) {
            if (os_ch_cfg[ch].max_pct > 50) { os_ch_cfg[ch].max_pct -= 5; changed = 1; }
        } else if (tx >= 236 && tx <= 308) {
            if (os_ch_cfg[ch].max_pct < 100) { os_ch_cfg[ch].max_pct += 5; changed = 1; }
        }
    } else if (ty >= 192 && ty <= 234) {
        /* Bottom Row: Reset CH | Done (< 10 CH) */
        if (tx < 160) {
            os_ch_cfg[ch].subtrim = 0;
            os_ch_cfg[ch].min_pct = 100;
            os_ch_cfg[ch].max_pct = 100;
            os_ch_cfg[ch].rev = 0;
            f_channels_sync_rev_to_stm32(ch);
            changed = 1;
        } else {
            os_config_save();
            os_ch_edit_idx = -1;
            f_invalidate_page(FIGMA_PAGE_CHANNELS);
            f_open_page(FIGMA_PAGE_CHANNELS);
            return;
        }
    }

    if (changed) {
        esp_send_ext_ch_cfg(ch);
        os_config_save();
        f_invalidate_page(FIGMA_PAGE_CHANNELS);
        f_open_page(FIGMA_PAGE_CHANNELS);
    }
}

static void f_build_channels_page(lv_obj_t *p) {
    static const char *k_ch_names[10] = {
        "Roll", "Pitch", "Thr", "Yaw", "ARM",
        "Pot S1", "SW SB", "SW SC", "Pot S2", "SW SD"
    };
    static const uint32_t k_bar_col[10] = {
        0x1D4ED8, 0x0284C7, 0xEF4444, 0x1D4ED8, 0x16A34A,
        0x9333EA, 0x6366F1, 0x6366F1, 0xA855F7, 0x6366F1
    };

    /* Keep CH1..CH5 reverse synced with os_ch_rev_mask */
    for (int i = 0; i < 5; ++i) {
        os_ch_cfg[i].rev = (os_ch_rev_mask & (1u << i)) ? 1u : 0u;
    }

    if (os_ch_edit_idx >= 0 && os_ch_edit_idx < 10) {
        int ch = os_ch_edit_idx;
        const tyvor_ch_cfg_t *c = &os_ch_cfg[ch];
        char hdr[28];
        snprintf(hdr, sizeof(hdr), "CH%d %s", ch + 1, k_ch_names[ch]);
        f_build_top_header(p, 1, hdr);

        /* Live Output Preview Bar (y=32..62) */
        lv_obj_t *top = f_rect(p, 12, 32, 296, 30, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0x3B82F6);
        w_chc_detail_val = f_label(top, 8, 7, 118, "0% (1500us)",
                                   &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        lv_obj_t *trk = f_rect(top, 130, 10, 156, 10, 0xE2E8F0, LV_OPA_COVER, 5, 0, 0);
        w_chc_detail_bar = f_rect(trk, 0, 0, 78, 10, k_bar_col[ch], LV_OPA_COVER, 5, 0, 0);
        (void)f_rect(trk, 77, 0, 2, 10, 0x0F172A, LV_OPA_COVER, 0, 0, 0);

        /* Row 1: Direction NOR | REV (y=68..102) */
        lv_obj_t *r1 = f_rect(p, 12, 68, 296, 34, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0xBFDBFE);
        f_label(r1, 10, 9, 120, os_lang_vi ? "Chieu kenh" : "Direction",
                &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);
        lv_obj_t *b_nor = f_rect(r1, 136, 5, 74, 24,
                                 !c->rev ? 0x1D4ED8 : 0xF1F5F9, LV_OPA_COVER, 8, 1,
                                 !c->rev ? 0x1D4ED8 : 0xCBD5E1);
        f_label(b_nor, 0, 4, 74, "NOR", &lv_font_montserrat_12,
                !c->rev ? 0xFFFFFF : 0x475569, LV_TEXT_ALIGN_CENTER);
        lv_obj_t *b_rev = f_rect(r1, 214, 5, 74, 24,
                                 c->rev ? 0xDC2626 : 0xF1F5F9, LV_OPA_COVER, 8, 1,
                                 c->rev ? 0xDC2626 : 0xCBD5E1);
        f_label(b_rev, 0, 4, 74, "REV", &lv_font_montserrat_12,
                c->rev ? 0xFFFFFF : 0x475569, LV_TEXT_ALIGN_CENTER);

        /* Row 2: Subtrim (-) | val | (+) (y=108..142) */
        lv_obj_t *r2 = f_rect(p, 12, 108, 296, 34, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0xBFDBFE);
        f_label(r2, 10, 9, 120, os_lang_vi ? "Can tam (Trim)" : "Subtrim",
                &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);
        lv_obj_t *st_m = f_rect(r2, 136, 5, 44, 24, 0xEFF6FF, LV_OPA_COVER, 8, 1, 0x3B82F6);
        f_label(st_m, 0, 4, 44, "-", &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_CENTER);
        char st_buf[16];
        snprintf(st_buf, sizeof(st_buf), "%+d%%", (int)c->subtrim);
        f_label(r2, 182, 9, 58, st_buf, &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);
        lv_obj_t *st_p = f_rect(r2, 244, 5, 44, 24, 0xEFF6FF, LV_OPA_COVER, 8, 1, 0x3B82F6);
        f_label(st_p, 0, 4, 44, "+", &lv_font_montserrat_14, 0x1D4ED8, LV_TEXT_ALIGN_CENTER);

        /* Row 3: Min Endpoint (-/+) | Max Endpoint (-/+) (y=148..182) */
        lv_obj_t *r3l = f_rect(p, 12, 148, 144, 34, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0xBFDBFE);
        char min_buf[16];
        snprintf(min_buf, sizeof(min_buf), "Min -%u%% +", (unsigned)c->min_pct);
        f_label(r3l, 4, 9, 136, min_buf, &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_CENTER);

        lv_obj_t *r3r = f_rect(p, 164, 148, 144, 34, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0xBFDBFE);
        char max_buf[16];
        snprintf(max_buf, sizeof(max_buf), "Max -%u%% +", (unsigned)c->max_pct);
        f_label(r3r, 4, 9, 136, max_buf, &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_CENTER);

        /* Bottom Action Buttons: Reset CH | Done (y=194..228) */
        lv_obj_t *b_rst = f_rect(p, 12, 194, 144, 34, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0xFCA5A5);
        f_label(b_rst, 0, 9, 144, os_lang_vi ? "Mac dinh" : "Reset CH",
                &lv_font_montserrat_14, 0xDC2626, LV_TEXT_ALIGN_CENTER);

        lv_obj_t *b_ok = f_rect(p, 164, 194, 144, 34, 0x1D4ED8, LV_OPA_COVER, 10, 0, 0);
        f_label(b_ok, 0, 9, 144, os_lang_vi ? "Luu & Xong" : "Save & Done",
                &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
        return;
    }

    /* 10-CH Overview Mode: 2 Columns x 5 Rows (CH1..CH5 Left, CH6..CH10 Right) */
    f_build_top_header(p, 1, os_lang_vi ? "Kenh 10CH" : "10 Channels");

    for (int i = 0; i < 10; ++i) {
        int col = i / 5;
        int row = i % 5;
        int x = (col == 0) ? 8 : 164;
        int y = 32 + row * 40;

        lv_obj_t *card = f_rect(p, x, y, 148, 36, 0xFFFFFF, LV_OPA_COVER, 8, 1, 0xBFDBFE);
        char b_txt[8];
        snprintf(b_txt, sizeof(b_txt), "CH%d", i + 1);
        lv_obj_t *badge = f_rect(card, 5, 4, 34, 15,
                                 os_ch_cfg[i].rev ? 0xFEE2E2 : 0xEFF6FF,
                                 LV_OPA_COVER, 4, 0, 0);
        f_label(badge, 0, 0, 34, b_txt, &lv_font_montserrat_12,
                os_ch_cfg[i].rev ? 0xDC2626 : 0x1D4ED8, LV_TEXT_ALIGN_CENTER);

        f_label(card, 42, 4, 54, k_ch_names[i], &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        w_chc_pct[i] = f_label(card, 94, 4, 48, "0%",
                               &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_RIGHT);

        lv_obj_t *track = f_rect(card, 6, 23, 136, 7, 0xE2E8F0, LV_OPA_COVER, 3, 0, 0);
        w_chc_fill[i] = f_rect(track, 0, 0, 68, 7, k_bar_col[i], LV_OPA_COVER, 3, 0, 0);
        (void)f_rect(track, 67, 0, 2, 7, 0x0F172A, LV_OPA_COVER, 0, 0, 0);
    }
}

