/* ============================================================================
 * PAGE 1: TYVOR MODELS (Figma 2007:1491 + Switch Model Modal 2007:1579)
 * ========================================================================== */
static lv_obj_t *f_render_mini_widget_slot(lv_obj_t *p, int x, int y, int w, int h,
                                           uint8_t widget_id, uint8_t color_id, int model_idx) {
    const tyvor_os_model_profile_t *m = &k_os_models[f_clamp_model_idx(model_idx)];
    static const uint32_t aux_cols[4] = {0xF97316, 0x38BDF8, 0xEF4444, 0x818CF8};
    static const uint32_t pal_cols[4] = {0xEAB308, 0x38BDF8, 0xD946EF, 0xF8FAFC};
    uint32_t accent = pal_cols[color_id & 3u];
    uint32_t bg_col = (color_id == 3u && (widget_id == TYVOR_WIDGET_VOLT || widget_id == TYVOR_WIDGET_MODE))
                      ? 0xFEE2E2 : 0xFFFFFF;
    lv_obj_t *mc = f_rect(p, x, y, w, h, bg_col, LV_OPA_COVER, 7, 1, 0x3B82F6);

    switch (widget_id) {
    case TYVOR_WIDGET_VOLT: {
        uint32_t vc = (color_id == 0u) ? 0x16A34A : ((color_id == 1u) ? 0x0284C7 : 0xDC2626);
        int bw = w - 10;
        if (bw < 14) bw = 14;
        if (h < 36) {
            /* Compact modal mini-card: clean voltage + progress bar, zero overlap */
            lv_obj_t *vl = f_label(mc, 1, 2, w - 2, m->volt_str, &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);
            lv_label_set_long_mode(vl, LV_LABEL_LONG_CLIP);
            lv_obj_t *trk = f_rect(mc, (w - bw) / 2, h - 7, bw, 4, 0xCBD5E1, LV_OPA_COVER, 2, 0, 0);
            (void)f_rect(trk, 0, 0, (bw * 36) / 100, 4, vc, LV_OPA_COVER, 2, 0, 0);
        } else {
            f_label(mc, 0, 2, w, m->volt_str, &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);
            lv_obj_t *trk = f_rect(mc, (w - bw) / 2, 18, bw, 4, 0xCBD5E1, LV_OPA_COVER, 2, 0, 0);
            (void)f_rect(trk, 0, 0, (bw * 36) / 100, 4, vc, LV_OPA_COVER, 2, 0, 0);
            int bx = (w - 14) / 2;
            int by = h - 11;
            (void)f_rect(mc, bx + 2, by - 2, 3, 2, vc, LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(mc, bx + 9, by - 2, 3, 2, vc, LV_OPA_COVER, 1, 0, 0);
            lv_obj_t *bb = f_rect(mc, bx, by, 14, 8, vc, LV_OPA_COVER, 2, 0, 0);
            (void)f_rect(bb, 4, 2, 6, 4, 0xFFFFFF, LV_OPA_COVER, 1, 0, 0);
        }
        break;
    }
    case TYVOR_WIDGET_ALT: {
        f_label(mc, 0, 2, w, os_lang_vi ? "CAO" : "ALT", &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);
        f_label(mc, 0, h - 15, w, "--m", &lv_font_montserrat_12, 0x0284C7, LV_TEXT_ALIGN_CENTER);
        break;
    }
    case TYVOR_WIDGET_SAT: {
        int rsz = (h < w ? h : w) - 6;
        if (rsz > 32) rsz = 32;
        if (rsz < 20) rsz = 20;
        lv_obj_t *ring = f_rect(mc, (w - rsz) / 2, (h - rsz) / 2, rsz, rsz, 0xEFF6FF, LV_OPA_COVER, rsz / 2, 2, 0x0284C7);
        f_label(ring, 0, (rsz - 16) / 2, rsz - 4, "0", &lv_font_montserrat_12, 0xDC2626, LV_TEXT_ALIGN_CENTER);
        break;
    }
    case TYVOR_WIDGET_AUX58:
    case TYVOR_WIDGET_CH14: {
        int col_s = (w - 6) / 4;
        if (col_s < 5) col_s = 5;
        int x0 = (w - col_s * 3) / 2;
        int th = h - 12;
        if (th < 12) th = 12;
        for (int i = 0; i < 4; ++i) {
            int cx = x0 + i * col_s;
            lv_obj_t *tr = f_rect(mc, cx - 1, 6, 3, th, 0xCBD5E1, LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(tr, 0, th - 6, 3, 6, aux_cols[i], LV_OPA_COVER, 1, 0, 0);
        }
        break;
    }
    case TYVOR_WIDGET_L_STICK:
    case TYVOR_WIDGET_R_STICK: {
        int is_r = (widget_id == TYVOR_WIDGET_R_STICK);
        uint32_t dc = is_r ? 0xD946EF : 0xD97706;
        int rsz = (h < w ? h : w) - 6;
        if (rsz > 28) rsz = 28;
        if (rsz < 18) rsz = 18;
        int rx = (w - rsz) / 2;
        int ry = (h - rsz) / 2;
        lv_obj_t *ring = f_rect(mc, rx, ry, rsz, rsz, 0xEFF6FF, LV_OPA_COVER, rsz / 2, 1, 0x3B82F6);
        (void)f_rect(ring, rsz / 2 - 1, 1, 1, rsz - 2, 0xCBD5E1, LV_OPA_COVER, 0, 0, 0);
        (void)f_rect(ring, 1, rsz / 2 - 1, rsz - 2, 1, 0xCBD5E1, LV_OPA_COVER, 0, 0, 0);
        (void)f_rect(ring, (rsz - 6) / 2, (rsz - 6) / 2, 6, 6, dc, LV_OPA_COVER, 3, 0, 0);
        break;
    }
    case TYVOR_WIDGET_MODE: {
        uint32_t mc_col = ((model_idx & 3) == 0) ? 0xD97706 : 0x0284C7;
        int iy;
        if (h < 36) {
            /* Compact modal mini-card: centered crisp vehicle icon only (prevents text/icon collision) */
            iy = (h - 16) / 2;
            if (iy < 3) iy = 3;
        } else {
            f_label(mc, 0, 2, w, m->mode_name, &lv_font_montserrat_12, mc_col, LV_TEXT_ALIGN_CENTER);
            iy = h - 19;
        }
        if ((model_idx & 3) == 0) {
            f_draw_cru_rover_icon(mc, w / 2, iy, 0x0F2D5C);
        } else if ((model_idx & 3) == 1) {
            f_draw_quad_drone_icon(mc, w / 2, iy, 0x0284C7);
        } else {
            f_draw_figma_plane_icon(mc, w / 2, iy, 0x0284C7);
        }
        break;
    }
    case TYVOR_WIDGET_TIMER: {
        uint32_t rc = (color_id == 0u) ? 0xEA580C : ((color_id == 2u) ? 0x9333EA : 0x0284C7);
        int rsz = (h < w ? h : w) - 4;
        if (rsz > 30) rsz = 30;
        if (rsz < 20) rsz = 20;
        (void)f_rect(mc, (w - rsz) / 2, (h - rsz) / 2, rsz, rsz, 0xEFF6FF, LV_OPA_COVER, rsz / 2, 2, rc);
        f_label(mc, 0, (h - 14) / 2, w, "00", &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);
        break;
    }
    case TYVOR_WIDGET_ATTITUDE: {
        (void)f_rect(mc, 6, 4, w - 12, 10, 0xEFF6FF, LV_OPA_COVER, 4, 1, 0x3B82F6);
        (void)f_rect(mc, w / 2 - 2, 5, 4, 4, 0xDC2626, LV_OPA_COVER, 2, 0, 0);
        int hy = 16 + (h - 18) / 2;
        (void)f_rect(mc, w / 2 - (w / 3), hy, (w * 2) / 3, 2, 0xDC2626, LV_OPA_COVER, 1, 0, 0);
        (void)f_rect(mc, w / 2 - 4, hy - 3, 8, 8, 0xDC2626, LV_OPA_TRANSP, 4, 2, 0xDC2626);
        break;
    }
    case TYVOR_WIDGET_CH16: {
        int cw = (w - 14) / 2;
        int rh = (h - 6) / 3;
        for (int i = 0; i < 6; ++i) {
            int cc = i % 2;
            int rr = i / 2;
            lv_obj_t *tr = f_rect(mc, 5 + cc * (cw + 4), 4 + rr * rh, cw, 4, 0xCBD5E1, LV_OPA_COVER, 2, 0, 0);
            (void)f_rect(tr, 0, 0, cw * 2 / 3, 4, aux_cols[i & 3], LV_OPA_COVER, 2, 0, 0);
        }
        break;
    }
    case TYVOR_WIDGET_ARM:
    default: {
        lv_obj_t *ok = f_rect(mc, (w - 16) / 2, (h - 16) / 2, 16, 16, 0x22C55E, LV_OPA_COVER, 8, 0, 0);
        f_icon_centered(ok, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
        break;
    }
    }
    return mc;
}

static void f_populate_home_preview_inside_card(lv_obj_t *card, int cw, int ch, int model_idx, int is_center) {
    const tyvor_os_model_profile_t *m = &k_os_models[f_clamp_model_idx(model_idx)];
    int is_act = (model_idx == os_active_model);

    /* Mini Top Status Bar: TYVOR Logo + Power mW + Signal Bars + Green Battery (Synced Ice Blue Light) */
    f_tyvor_logo(card, 10, 4, 0x0F2D5C);
    char pwr_buf[20];
    snprintf(pwr_buf, sizeof(pwr_buf), "%umW", (unsigned)m->default_power_mw);
    f_label(card, cw - 98, 4, 52, pwr_buf, &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_RIGHT);
    for (int i = 0; i < 4; ++i) {
        int bh = 3 + i * 2;
        (void)f_rect(card, cw - 40 + i * 3, 14 - bh, 2, bh, 0x94A3B8, LV_OPA_COVER, 1, 0, 0);
    }
    lv_obj_t *mbat = f_rect(card, cw - 24, 5, 15, 9, 0xFFFFFF, LV_OPA_COVER, 2, 1, 0x334155);
    (void)f_rect(mbat, 1, 1, 10, 5, 0x16A34A, LV_OPA_COVER, 1, 0, 0);

    /* Mini Trim Bars (Left, Right, Bottom-Left, Bottom-Right) synced with Home */
    (void)f_rect(card, 4, 28, 1, 38, 0x94A3B8, LV_OPA_COVER, 0, 0, 0);
    (void)f_rect(card, 2, 46, 5, 2, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(card, cw - 5, 28, 1, 38, 0x94A3B8, LV_OPA_COVER, 0, 0, 0);
    (void)f_rect(card, cw - 7, 46, 5, 2, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(card, 18, ch - 6, (cw / 2) - 28, 1, 0x94A3B8, LV_OPA_COVER, 0, 0, 0);
    (void)f_rect(card, 18 + ((cw / 2) - 28) / 2, ch - 8, 2, 5, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);
    (void)f_rect(card, (cw / 2) + 10, ch - 6, (cw / 2) - 28, 1, 0x94A3B8, LV_OPA_COVER, 0, 0, 0);
    (void)f_rect(card, (cw / 2) + 10 + ((cw / 2) - 28) / 2, ch - 8, 2, 5, 0x0F2D5C, LV_OPA_COVER, 1, 0, 0);

    uint8_t ls_card = m->layout_style;
    uint8_t hs_card = m->hud_style;
    uint32_t mhud_bg  = (hs_card == 1u) ? 0xFEE2E2 : ((hs_card == 2u) ? 0xDCFCE7 : 0xFFFFFF);
    uint32_t mhud_bdr = (hs_card == 1u) ? 0xDC2626 : ((hs_card == 2u) ? 0x16A34A : 0x3B82F6);
    int inner_w = cw - 20;
    int hud_h = (ch >= 130) ? 54 : 42;
    int bot_y = 20 + hud_h + 4;
    int bot_h = ch - bot_y - 9;

    if (ls_card == 3u) {
        int gw = (inner_w - 8) / 3;
        int gh = (ch - 32) / 3;
        for (int i = 0; i < 9; ++i) {
            int gc = i % 3;
            int gr = i / 3;
            (void)f_render_mini_widget_slot(card, 10 + gc * (gw + 4), 20 + gr * (gh + 2), gw, gh,
                                            m->slot_widget[i], m->slot_color[i], model_idx);
        }
        return;
    }
    if (ls_card == 2u) {
        lv_obj_t *mini_full = f_rect(card, 10, 20, inner_w, ch - 30, mhud_bg, LV_OPA_COVER, 9, 1, mhud_bdr);
        f_label(mini_full, 0, (ch - 54) / 2, inner_w, "00:00", &lv_font_montserrat_20, 0x0F172A, LV_TEXT_ALIGN_CENTER);
        return;
    }

    if (hs_card == 3u || hs_card == 4u) {
        (void)f_render_mini_widget_slot(card, 10, 20, inner_w, hud_h,
                                        (hs_card == 3u) ? TYVOR_WIDGET_ATTITUDE : TYVOR_WIDGET_CH16,
                                        1, model_idx);
    } else {
        lv_obj_t *mini_main = f_rect(card, 10, 20, inner_w, hud_h, mhud_bg, LV_OPA_COVER, 9, 1, mhud_bdr);

        /* Top Recess Notch */
        int nw = 72;
        lv_obj_t *m_top = f_rect(mini_main, (inner_w - nw) / 2, -1, nw, 13, 0xB4D4F7, LV_OPA_COVER, 5, 0, 0);
        (void)f_rect(m_top, 4, 3, 7, 7, 0xDC2626, LV_OPA_COVER, 3, 0, 0);
        f_label(m_top, 14, 0, nw - 16, "No Arm", &lv_font_montserrat_12, 0xDC2626, LV_TEXT_ALIGN_LEFT);

        /* Center 00:00 Timer */
        f_label(mini_main, 28, (hud_h - 22) / 2, inner_w - 56, "00:00",
                (ch >= 130) ? &lv_font_montserrat_20 : &lv_font_montserrat_14,
                0x0F172A, LV_TEXT_ALIGN_CENTER);

        /* Bottom Recess Cutout */
        int bw = 82;
        lv_obj_t *m_bot = f_rect(mini_main, (inner_w - bw) / 2, hud_h - 12, bw, 13, 0xB4D4F7, LV_OPA_COVER, 5, 0, 0);
        f_label(m_bot, 0, 0, bw, "No Signal", &lv_font_montserrat_12, 0xEA580C, LV_TEXT_ALIGN_CENTER);

        if (m->show_actions) {
            int bw_m = (ch >= 120) ? 24 : 20;
            int bh_m = (ch >= 120) ? 22 : 18;
            int by_m = (ch >= 120) ? 8 : 11;
            /* Left Mini Find Box + Crisp LV_SYMBOL_GPS (synced with Home) */
            lv_obj_t *ms = f_rect(mini_main, 6, by_m, bw_m, bh_m, 0x1D4ED8, LV_OPA_COVER, 6, 0, 0);
            f_icon_centered(ms, LV_SYMBOL_GPS, &lv_font_montserrat_12, 0xFFFFFF);
            if (ch >= 120) {
                f_label(mini_main, 2, 32, 32, os_lang_vi ? "Tim" : "Find", &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);
            }

            /* Right Mini Bind Box + Fast Flat )) (( Dual-Wave Glyph (15x faster than lv_arc during slide) */
            lv_obj_t *mb = f_rect(mini_main, inner_w - bw_m - 6, by_m, bw_m, bh_m, 0x1D4ED8, LV_OPA_COVER, 6, 0, 0);
            int my_c = bh_m / 2;
            (void)f_rect(mb, 4, my_c - 5, 2, 10, 0xFFFFFF, LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(mb, 7, my_c - 3, 2,  6, 0xFFFFFF, LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(mb, bw_m - 9, my_c - 3, 2,  6, 0xFFFFFF, LV_OPA_COVER, 1, 0, 0);
            (void)f_rect(mb, bw_m - 6, my_c - 5, 2, 10, 0xFFFFFF, LV_OPA_COVER, 1, 0, 0);
            if (ch >= 120) {
                f_label(mini_main, inner_w - 34, 32, 32, "Bind", &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);
            }
        }
    }

    if (ls_card == 4u) {
        int sw = (inner_w - 16) / 5;
        int step = (inner_w - sw) / 4;
        for (int i = 0; i < 5; ++i) {
            (void)f_render_mini_widget_slot(card, 10 + i * step, bot_y, sw, bot_h,
                                            m->slot_widget[i], m->slot_color[i], model_idx);
        }
    } else if (ls_card == 1u) {
        int sw = (inner_w - 12) / 4;
        int step = (inner_w - sw) / 3;
        for (int i = 0; i < 4; ++i) {
            (void)f_render_mini_widget_slot(card, 10 + i * step, bot_y, sw, bot_h,
                                            m->slot_widget[i], m->slot_color[i], model_idx);
        }
    } else if (m->slot_widget[0] == TYVOR_WIDGET_ATTITUDE || m->slot_widget[0] == TYVOR_WIDGET_CH16) {
        (void)f_render_mini_widget_slot(card, 10, bot_y, inner_w, bot_h,
                                        m->slot_widget[0], m->slot_color[0], model_idx);
    } else {
        int sw = (inner_w - 12) / 3;
        int step = (inner_w - sw) / 2;
        for (int i = 0; i < 3; ++i) {
            (void)f_render_mini_widget_slot(card, 10 + i * step, bot_y, sw, bot_h,
                                            m->slot_widget[i], m->slot_color[i], model_idx);
        }
    }
    (void)is_act;
    (void)is_center;
}

static void f_populate_modal_mini_preview(lv_obj_t *card, int model_idx) {
    if (!card) return;
    lv_obj_clean(card);
    f_populate_home_preview_inside_card(card, 200, 108, model_idx, 0);
}

static lv_obj_t *f_build_model_card(lv_obj_t *parent, int model_idx, int x, int is_center) {
    int is_act = (model_idx == os_active_model);
    uint32_t bdr_c = is_center ? (is_act ? 0x1D4ED8 : 0x0284C7) : 0x3B82F6;
    lv_obj_t *card = f_rect(parent, x, 2, 206, 136, 0xB4D4F7, LV_OPA_COVER, 12,
                            is_center ? 2 : 1, bdr_c);
    f_populate_home_preview_inside_card(card, 206, 136, model_idx, is_center);
    return card;
}

static void f_build_models_page(lv_obj_t *p) {
    /* Ice Blue Light Solid Background (#DCE9F8, fast flat fill) */
    lv_obj_set_style_bg_color(p, lv_color_hex(0xB4D4F7), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);

    os_viewed_model = f_clamp_model_idx(os_viewed_model);
    const tyvor_os_model_profile_t *m = &k_os_models[os_viewed_model];

    /* Top Bar: "<NAME> (i/N)" | (+) Add | (REN) Rename | (DEL) Delete */
    char title_buf[48];
    snprintf(title_buf, sizeof(title_buf), "%.11s (%d/%d)", m->tab_name, os_viewed_model + 1, os_model_count);
    w_mod_title_lbl = f_label(p, 14, 8, 156, title_buf,
                              &lv_font_montserrat_14,
                              0x0F2D5C, LV_TEXT_ALIGN_LEFT);

    /* Subtle low-emphasis secondary action chips (+, REN, DEL) so focus stays on model cards */
    int can_add = (os_model_count < TYVOR_MAX_MODELS);
    int can_del = (os_model_count > 1);

    lv_obj_t *add_btn = f_rect(p, 176, 7, 30, 20,
                               0xC8E0FA, LV_OPA_COVER, 7, 1, 0x8CB9EE);
    f_label(add_btn, 0, 1, 30, "+", &lv_font_montserrat_14,
            can_add ? 0x475569 : 0x94A3B8, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *ren_btn = f_rect(p, 210, 7, 48, 20,
                               0xC8E0FA, LV_OPA_COVER, 7, 1, 0x8CB9EE);
    f_label(ren_btn, 0, 2, 48, "REN", &lv_font_montserrat_12,
            0x475569, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *del_btn = f_rect(p, 262, 7, 48, 20,
                               0xC8E0FA, LV_OPA_COVER, 7, 1,
                               can_del ? 0xB89EB2 : 0x8CB9EE);
    f_label(del_btn, 0, 2, 48, "DEL", &lv_font_montserrat_12,
            can_del ? 0x9F4A56 : 0x94A3B8, LV_TEXT_ALIGN_CENTER);

    /* Dynamic 4-Slot Sliding Tab Bar (supports 1..16 LittleFS models) */
    int win_s = f_mod_tab_win_start();
    int shown = (os_model_count < 4) ? os_model_count : 4;
    for (int i = 0; i < 4; ++i) {
        int midx = win_s + i;
        int sel = (i < shown && midx == os_viewed_model);
        w_mod_tabs[i] = f_rect(p, 14 + i * 74, 31, 70, 16,
                               sel ? 0x1D4ED8 : 0xFFFFFF,
                               LV_OPA_COVER, 5,
                               1,
                               sel ? 0x1D4ED8 : 0x3B82F6);
        w_mod_tab_lbls[i] = f_label(w_mod_tabs[i], 0, 1, 70,
                                    (i < shown && midx < os_model_count) ? k_os_models[midx].tab_name : "",
                                    &lv_font_montserrat_12, sel ? 0xFFFFFF : 0x334155, LV_TEXT_ALIGN_CENTER);
        if (i >= shown) lv_obj_add_flag(w_mod_tabs[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* Persistent Dynamic Carousel Track (1..16 cards, 1:1 finger-follow, zero rebuild on swipe) */
    int init_tx = f_mod_track_target_x(os_viewed_model);
    int track_w = os_model_count * MOD_CARD_STRIDE + SX(80);
    w_mod_track = lv_obj_create(p);
    lv_obj_remove_style_all(w_mod_track);
    lv_obj_set_pos(w_mod_track, init_tx, SY(50));
    lv_obj_set_size(w_mod_track, track_w, SY(140));
    lv_obj_remove_flag(w_mod_track, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < os_model_count && i < TYVOR_MAX_MODELS; ++i) {
        w_mod_cards[i] = f_build_model_card(w_mod_track, i, i * 220, i == os_viewed_model);
    }
    f_mod_cull_cards(init_tx);

    /* Bottom Action Buttons: Edit | Model Setup (Ice Blue Light) */
    lv_obj_t *b_edit = f_rect(p, 14, 196, 142, 34, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0x3B82F6);
    f_label(b_edit, 0, 9, 142, os_lang_vi ? "Sua" : "Edit", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(b_edit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b_edit, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_MODEL_EDIT);

    lv_obj_t *b_setup = f_rect(p, 164, 196, 142, 34, 0x1D4ED8, LV_OPA_COVER, 10, 0, 0);
    f_label(b_setup, 0, 9, 142, os_lang_vi ? "Cai dat mau" : "Model Setup", &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(b_setup, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b_setup, on_nav_btn_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)FIGMA_PAGE_MODEL_LAYOUT);

    /* ========================================================================
     * SWITCH MODEL CONFIRMATION MODAL (Figma 2007:1579)
     * ====================================================================== */
    w_mod_confirm_overlay = f_rect(p, 0, 0, 320, 240, 0x0F172A, 160, 0, 0, 0);
    lv_obj_add_flag(w_mod_confirm_overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(w_mod_confirm_overlay, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *dlg = f_rect(w_mod_confirm_overlay, 32, 10, 256, 220, 0xFFFFFF, LV_OPA_COVER, 14, 2, 0x3B82F6);
    lv_obj_remove_flag(dlg, LV_OBJ_FLAG_CLICKABLE);
    char sw_hdr[40];
    snprintf(sw_hdr, sizeof(sw_hdr), "%s %.16s", os_lang_vi ? "Chuyen sang" : "Switch to", m->tab_name);
    w_mod_modal_name = f_label(dlg, 0, 7, 256, sw_hdr, &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_CENTER);

    /* Full Figma Mini Home Preview inside Confirmation Modal (expanded 200x108 for crisp zero-overlap preview) */
    w_mod_modal_card = f_rect(dlg, 28, 28, 200, 108, 0xEFF6FF, LV_OPA_COVER, 10, 2, 0x1D4ED8);

    /* 4 SwitchModelPills (CRU, QUAD, FIXED, V-TAIL) */
    static const uint32_t pill_colors[4] = {0x1D4ED8, 0x047857, 0x0369A1, 0x6D28D9};
    static const char *pill_names[4] = {"CRU", "QUAD", "FIXED", "V-TAIL"};
    for (int i = 0; i < 4; ++i) {
        w_mod_modal_pills[i] = f_rect(dlg, 16 + i * 58, 144, 52, 20,
                                      pill_colors[i], LV_OPA_COVER, 10, 0, 0xFFFFFF);
        f_label(w_mod_modal_pills[i], 0, 3, 52, pill_names[i],
                &lv_font_montserrat_12, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
        lv_obj_add_flag(w_mod_modal_pills[i], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(w_mod_modal_pills[i], on_model_pill_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    /* Cancel & Switch Buttons (Figma 2007:1579) */
    lv_obj_t *btn_cancel = f_rect(dlg, 14, 173, 108, 36, 0xE2E8F0, LV_OPA_COVER, 10, 1, 0x94A3B8);
    f_label(btn_cancel, 0, 10, 108, os_lang_vi ? "Huy" : "Cancel", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(btn_cancel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(btn_cancel, 12);
    lv_obj_add_event_cb(btn_cancel, on_model_confirm_cancel_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_switch = f_rect(dlg, 134, 173, 108, 36, 0x1D4ED8, LV_OPA_COVER, 10, 0, 0);
    f_label(btn_switch, 0, 10, 108, os_lang_vi ? "Chuyen" : "Switch", &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(btn_switch, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(btn_switch, 12);
    lv_obj_add_event_cb(btn_switch, on_model_confirm_switch_cb, LV_EVENT_CLICKED, NULL);
}

/* ============================================================================
 * PAGE 1B: MODEL LAYOUT & MIXER MAP (Airframe Output & Channel Assignment)
 * ========================================================================== */
/* ============================================================================
 * PAGE 1B: MODEL SETUP WIZARD (Step 0: Sel Model -> Step 1: Sel Layout)
 * ========================================================================== */
static void f_init_model_setup_state(void) {
    os_setup_step = 0;
    os_setup_model_opt = os_viewed_model & 3;
    os_setup_layout_opt = k_os_models[os_viewed_model].layout_style & 3u;
}

static void on_setup_back_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    if (os_setup_step > 0) {
        os_setup_step = 0;
        f_invalidate_page(FIGMA_PAGE_MODEL_LAYOUT);
        f_open_page(FIGMA_PAGE_MODEL_LAYOUT);
    } else {
        f_navigate_back();
    }
}

static void on_setup_next_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    if (os_setup_step == 0) {
        os_setup_step = 1;
        f_invalidate_page(FIGMA_PAGE_MODEL_LAYOUT);
        f_open_page(FIGMA_PAGE_MODEL_LAYOUT);
    } else {
        os_viewed_model = os_setup_model_opt & 3;
        tyvor_os_model_profile_t *m = &k_os_models[os_viewed_model];
        m->layout_style = (uint8_t)(os_setup_layout_opt & 3);
        if (m->layout_style == 0u) m->show_actions = 1u;
        os_active_model = os_viewed_model;
        apply_model_profile(os_active_model);
        os_models_save();
        os_config_save();
        os_setup_step = 0;
        active_non_sleep_page = FIGMA_PAGE_HOME;
        f_invalidate_all_pages();
        f_open_page(FIGMA_PAGE_HOME);
    }
}

static void on_setup_pick_model_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    os_setup_model_opt = (int)(intptr_t)lv_event_get_user_data(e) & 3;
    os_viewed_model = os_setup_model_opt;
    os_setup_layout_opt = k_os_models[os_viewed_model].layout_style & 3u;
    f_invalidate_page(FIGMA_PAGE_MODEL_LAYOUT);
    f_open_page(FIGMA_PAGE_MODEL_LAYOUT);
}

static void on_setup_pick_layout_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    os_setup_layout_opt = (int)(intptr_t)lv_event_get_user_data(e) & 3;
    f_invalidate_page(FIGMA_PAGE_MODEL_LAYOUT);
    f_open_page(FIGMA_PAGE_MODEL_LAYOUT);
}

static void f_build_model_layout_page(lv_obj_t *p) {
    /* Header: <  |  Sel Model / Sel Layout  |  Next */
    lv_obj_t *back = f_rect(p, 4, 2, 38, 24, 0xFFFFFF, LV_OPA_COVER, 7, 1, 0x3B82F6);
    f_icon_centered(back, LV_SYMBOL_LEFT, &lv_font_montserrat_14, 0x0F2D5C);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 10);
    lv_obj_add_event_cb(back, on_setup_back_cb, LV_EVENT_CLICKED, NULL);

    f_label(p, 52, 6, 186,
            os_setup_step == 0 ? (os_lang_vi ? "Chon mau" : "Sel Model")
                               : (os_lang_vi ? "Chon bo cuc" : "Sel Layout"),
            &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *nxt = f_rect(p, 244, 3, 64, 24, 0x1D4ED8, LV_OPA_COVER, 12, 0, 0);
    f_label(nxt, 0, 4, 64,
            (os_setup_step == 0) ? (os_lang_vi ? "Tiep" : "Next")
                                 : (os_lang_vi ? "Luu" : "Next"),
            &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(nxt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(nxt, 8);
    lv_obj_add_event_cb(nxt, on_setup_next_cb, LV_EVENT_CLICKED, NULL);

    if (os_setup_step == 0) {
        /* Step 0: Sel Model synced with user's 4 models (0=CRU, 1=QUAD, 2=FIXED, 3=VTAIL) */
        static lv_point_precise_t q_arm1[2] = {{14, 11}, {34, 31}};
        static lv_point_precise_t q_arm2[2] = {{34, 11}, {14, 31}};
        static lv_point_precise_t p_fuse[2] = {{24, 8}, {24, 34}};
        static lv_point_precise_t p_wing_l[2] = {{24, 16}, {10, 23}};
        static lv_point_precise_t p_wing_r[2] = {{24, 16}, {38, 23}};
        static lv_point_precise_t p_tail_l[2] = {{24, 30}, {17, 34}};
        static lv_point_precise_t p_tail_r[2] = {{24, 30}, {31, 34}};
        static lv_point_precise_t v_fuse[2] = {{24, 8}, {24, 28}};
        static lv_point_precise_t v_wing[2] = {{8, 17}, {40, 17}};
        static lv_point_precise_t v_tail_l[2] = {{24, 28}, {15, 36}};
        static lv_point_precise_t v_tail_r[2] = {{24, 28}, {33, 36}};

        for (int i = 0; i < 4; ++i) {
            const tyvor_os_model_profile_t *mi = &k_os_models[i];
            int sel = (os_setup_model_opt == i);
            int y = 38 + i * 49;
            uint32_t badge_col = (i == 1) ? 0x0EA5E9
                               : ((i == 0) ? 0xF59E0B
                               : ((i == 2) ? 0x22C55E : 0x8B5CF6));

            lv_obj_t *row = f_rect(p, 14, y, 292, 42, sel ? 0xEFF6FF : 0xFFFFFF, LV_OPA_COVER, 21,
                                   sel ? 2 : 1, sel ? 0x1D4ED8 : 0xBFDBFE);
            lv_obj_t *badge = f_rect(row, 0, 0, 48, 42, badge_col, LV_OPA_COVER, 20, 0, 0);

            if (i == 1) {
                /* Quadcopter icon: diagonal X arms + 4 rotor rings + center hub */
                lv_obj_t *l1 = lv_line_create(badge);
                lv_line_set_points(l1, q_arm1, 2);
                lv_obj_set_style_line_width(l1, 3, 0);
                lv_obj_set_style_line_color(l1, lv_color_hex(0xFFFFFF), 0);
                lv_obj_set_style_line_rounded(l1, true, 0);

                lv_obj_t *l2 = lv_line_create(badge);
                lv_line_set_points(l2, q_arm2, 2);
                lv_obj_set_style_line_width(l2, 3, 0);
                lv_obj_set_style_line_color(l2, lv_color_hex(0xFFFFFF), 0);
                lv_obj_set_style_line_rounded(l2, true, 0);

                (void)f_rect(badge, 9, 6, 11, 11, 0xFFFFFF, LV_OPA_TRANSP, 6, 2, 0xFFFFFF);
                (void)f_rect(badge, 28, 6, 11, 11, 0xFFFFFF, LV_OPA_TRANSP, 6, 2, 0xFFFFFF);
                (void)f_rect(badge, 9, 25, 11, 11, 0xFFFFFF, LV_OPA_TRANSP, 6, 2, 0xFFFFFF);
                (void)f_rect(badge, 28, 25, 11, 11, 0xFFFFFF, LV_OPA_TRANSP, 6, 2, 0xFFFFFF);
                (void)f_rect(badge, 19, 15, 10, 12, 0xFFFFFF, LV_OPA_COVER, 4, 0, 0);
            } else if (i == 0) {
                /* CRU Cruiser icon: top-down rover/car chassis + windshield + 4 wheels */
                (void)f_rect(badge, 16, 8, 16, 26, 0xFFFFFF, LV_OPA_COVER, 6, 0, 0);
                (void)f_rect(badge, 19, 13, 10, 6, badge_col, LV_OPA_COVER, 2, 0, 0);
                (void)f_rect(badge, 11, 11, 4, 7, 0xFFFFFF, LV_OPA_COVER, 2, 0, 0);
                (void)f_rect(badge, 33, 11, 4, 7, 0xFFFFFF, LV_OPA_COVER, 2, 0, 0);
                (void)f_rect(badge, 11, 24, 4, 7, 0xFFFFFF, LV_OPA_COVER, 2, 0, 0);
                (void)f_rect(badge, 33, 24, 4, 7, 0xFFFFFF, LV_OPA_COVER, 2, 0, 0);
            } else if (i == 2) {
                /* Fixed-Wing Airplane icon pointing UP */
                const lv_point_precise_t *pts[5] = {p_fuse, p_wing_l, p_wing_r, p_tail_l, p_tail_r};
                const int widths[5] = {4, 5, 5, 3, 3};
                for (int k = 0; k < 5; ++k) {
                    lv_obj_t *ln = lv_line_create(badge);
                    lv_line_set_points(ln, pts[k], 2);
                    lv_obj_set_style_line_width(ln, widths[k], 0);
                    lv_obj_set_style_line_color(ln, lv_color_hex(0xFFFFFF), 0);
                    lv_obj_set_style_line_rounded(ln, true, 0);
                }
            } else {
                /* V-Tail Glider icon pointing UP: slender wings + open V-tail */
                const lv_point_precise_t *vpts[4] = {v_fuse, v_wing, v_tail_l, v_tail_r};
                const int vwidths[4] = {4, 4, 4, 4};
                for (int k = 0; k < 4; ++k) {
                    lv_obj_t *ln = lv_line_create(badge);
                    lv_line_set_points(ln, vpts[k], 2);
                    lv_obj_set_style_line_width(ln, vwidths[k], 0);
                    lv_obj_set_style_line_color(ln, lv_color_hex(0xFFFFFF), 0);
                    lv_obj_set_style_line_rounded(ln, true, 0);
                }
            }

            f_label(row, 58, 12, 188, mi->full_title, &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);

            lv_obj_t *chk = f_rect(row, 258, 9, 24, 24,
                                   sel ? 0x16A34A : 0xE2E8F0, LV_OPA_COVER, 12, 0, 0);
            if (sel) {
                f_icon_centered(chk, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
            }

            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(row, on_setup_pick_model_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    } else {
        /* Step 1: Sel Layout (scrollable 4 cards matching reference) */
        lv_obj_t *vp = lv_obj_create(p);
        lv_obj_set_pos(vp, 0, SY(34));
        lv_obj_set_size(vp, UI_W, SY(206));
        lv_obj_set_style_bg_opa(vp, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(vp, 0, 0);
        lv_obj_set_style_pad_all(vp, 0, 0);
        lv_obj_set_style_pad_bottom(vp, 12, 0);
        lv_obj_add_flag(vp, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_clear_flag(vp, LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_set_scroll_dir(vp, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(vp, LV_SCROLLBAR_MODE_AUTO);

        static const char *l_titles[4] = {
            "Style 1", "Style 2", "Full Screen", "Grid 3x3"
        };
        const char *l_subs[4] = {
            os_lang_vi ? "Cho da so nguoi dung" : "For most users",
            os_lang_vi ? "Cho da so nguoi dung" : "For most users",
            os_lang_vi ? "Cho phi cong\nchuyen nghiep" : "For dedicated\nflyers",
            os_lang_vi ? "Tu tuy chinh\n9 widget" : "For DIY users.\nCustomize 9\nwidgets"
        };
        for (int i = 0; i < 4; ++i) {
            int sel = (os_setup_layout_opt == i);
            int y = 4 + i * 96;
            lv_obj_t *card = f_rect(vp, 14, y, 292, 88, sel ? 0xEFF6FF : 0xFFFFFF, LV_OPA_COVER, 14,
                                    sel ? 2 : 1, sel ? 0x1D4ED8 : 0xBFDBFE);
            f_label(card, 14, 14, 126, l_titles[i], &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
            f_label(card, 14, 36, 134, l_subs[i], &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_LEFT);

            lv_obj_t *chk = f_rect(card, 146, 10, 24, 24,
                                   sel ? 0x16A34A : 0xE2E8F0, LV_OPA_COVER, 12, 0, 0);
            if (sel) {
                f_icon_centered(chk, LV_SYMBOL_OK, &lv_font_montserrat_12, 0xFFFFFF);
            }

            /* Right Miniature Layout Preview Diagram */
            if (i == 0) {
                lv_obj_t *hud = f_rect(card, 186, 12, 90, 38, 0x475569, 200, 6, 2, 0x38BDF8);
                f_label(hud, 0, 10, 86, "00:00", &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
                static const uint32_t c3[3] = {0xEF4444, 0x22C55E, 0xEAB308};
                for (int k = 0; k < 3; ++k) {
                    (void)f_rect(card, 186 + k * 31, 54, 27, 22, 0x475569, 200, 5, 2, c3[k]);
                }
            } else if (i == 1) {
                lv_obj_t *hud = f_rect(card, 186, 12, 90, 38, 0x475569, 200, 6, 2, 0x38BDF8);
                f_label(hud, 0, 10, 86, "00:00", &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
                static const uint32_t c4[4] = {0xEF4444, 0x22C55E, 0xEAB308, 0xA855F7};
                for (int k = 0; k < 4; ++k) {
                    (void)f_rect(card, 186 + k * 23, 54, 20, 22, 0x475569, 200, 5, 2, c4[k]);
                }
            } else if (i == 2) {
                lv_obj_t *hud = f_rect(card, 186, 12, 90, 64, 0x475569, 200, 8, 2, 0x38BDF8);
                f_label(hud, 0, 22, 86, "00:00", &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
            } else {
                static const uint32_t c9[9] = {
                    0xEF4444, 0xF97316, 0xEAB308,
                    0x22C55E, 0x1E293B, 0x38BDF8,
                    0x3B82F6, 0xD946EF, 0xF8FAFC
                };
                for (int k = 0; k < 9; ++k) {
                    int gc = k % 3;
                    int gr = k / 3;
                    (void)f_rect(card, 188 + gc * 30, 13 + gr * 22, 26, 19,
                                 0x475569, 200, 5, 2, c9[k]);
                }
            }

            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, on_setup_pick_layout_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    }
}

/* ============================================================================
 * PAGE 1C: INTERACTIVE MODEL PAGE EDITOR (Red-Border Slot Editor + Widget Picker)
 * ========================================================================== */
static void on_model_edit_slot_open_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    int slot = (int)(intptr_t)lv_event_get_user_data(e);
    if (slot >= 0 && slot <= 8) {
        os_edit_slot_idx = slot;
        f_invalidate_page(FIGMA_PAGE_MODEL_EDIT);
        f_open_page(FIGMA_PAGE_MODEL_EDIT);
    }
}

static void on_model_edit_pick_widget_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    uint32_t packed = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    int wid = (int)(packed & 0xFFu);
    int cid = (int)((packed >> 8) & 0xFFu);
    if (os_edit_slot_idx >= 0 && os_edit_slot_idx <= 8 &&
        wid >= 0 && wid < TYVOR_WIDGET_COUNT) {
        int target_slot = ((k_os_models[os_viewed_model].layout_style & 3u) == 0u &&
                           (wid == TYVOR_WIDGET_ATTITUDE || wid == TYVOR_WIDGET_CH16))
                          ? 0 : os_edit_slot_idx;
        if ((k_os_models[os_viewed_model].layout_style & 3u) == 0u &&
            (k_os_models[os_viewed_model].slot_widget[0] == TYVOR_WIDGET_ATTITUDE ||
             k_os_models[os_viewed_model].slot_widget[0] == TYVOR_WIDGET_CH16)) {
            if (target_slot != 0) {
                k_os_models[os_viewed_model].slot_widget[0] = TYVOR_WIDGET_VOLT;
            }
        }
        k_os_models[os_viewed_model].slot_widget[target_slot] = (uint8_t)wid;
        k_os_models[os_viewed_model].slot_color[target_slot] = (uint8_t)(cid & 3u);
        os_models_save();
        os_edit_slot_idx = -1;
        f_invalidate_all_pages();
        f_open_page(FIGMA_PAGE_MODEL_EDIT);
    }
}

static void on_model_edit_toggle_actions_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    k_os_models[os_viewed_model].show_actions = k_os_models[os_viewed_model].show_actions ? 0u : 1u;
    os_models_save();
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_MODEL_EDIT);
}

static void on_model_edit_cycle_mode_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    os_edit_slot_idx = 99; /* Open Top Band HUD / Flight / Attitude / Channel Picker */
    f_invalidate_page(FIGMA_PAGE_MODEL_EDIT);
    f_open_page(FIGMA_PAGE_MODEL_EDIT);
}

static void on_model_edit_pick_top_cb(lv_event_t *e) {
    if (!click_allowed()) return;
    int hs = (int)(intptr_t)lv_event_get_user_data(e);
    if (hs >= 0 && hs <= 4) {
        k_os_models[os_viewed_model].hud_style = (uint8_t)hs;
        os_models_save();
        os_edit_slot_idx = -1;
        f_invalidate_all_pages();
        f_open_page(FIGMA_PAGE_MODEL_EDIT);
    }
}

static void on_model_edit_cycle_volt_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    tyvor_os_model_profile_t *m = &k_os_models[os_viewed_model];
    static const char *volts[6] = {"8.4V", "12.6V", "16.8V", "19.0V", "21.0V", "25.2V"};
    int cur = 2;
    for (int i = 0; i < 6; ++i) {
        if (strcmp(m->volt_str, volts[i]) == 0) { cur = i; break; }
    }
    snprintf(m->volt_str, sizeof(m->volt_str), "%s", volts[(cur + 1) % 6]);
    os_models_save();
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_MODEL_EDIT);
}

static void on_model_edit_cycle_mode_name_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    tyvor_os_model_profile_t *m = &k_os_models[os_viewed_model];
    static const char *modes[7] = {"ACRO", "QUAD", "STAB", "ANGLE", "WING", "VTAIL", "CRU"};
    int cur = 0;
    for (int i = 0; i < 7; ++i) {
        if (strcmp(m->mode_name, modes[i]) == 0) { cur = i; break; }
    }
    snprintf(m->mode_name, sizeof(m->mode_name), "%s", modes[(cur + 1) % 7]);
    os_models_save();
    f_invalidate_all_pages();
    f_open_page(FIGMA_PAGE_MODEL_EDIT);
}

static void on_model_edit_done_cb(lv_event_t *e) {
    (void)e;
    if (!click_allowed()) return;
    os_edit_slot_idx = -1;
    os_models_save();
    if (os_viewed_model == os_active_model) {
        apply_model_profile(os_active_model);
    } else {
        f_invalidate_all_pages();
    }
    f_open_page(FIGMA_PAGE_MODELS);
}

static void f_build_model_edit_page(lv_obj_t *p) {
    const tyvor_os_model_profile_t *m = &k_os_models[os_viewed_model];
    int is_cur = (os_viewed_model == os_active_model);

    /* Top Editor Bar: < | Model | Pin Drone | Mode | Blue "Done" Pill */
    lv_obj_t *back = f_rect(p, 8, 4, 32, 22, 0xFFFFFF, LV_OPA_COVER, 8, 1, 0x3B82F6);
    f_icon_centered(back, LV_SYMBOL_LEFT, &lv_font_montserrat_14, 0x0F2D5C);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(back, 10);
    lv_obj_add_event_cb(back, on_back_btn_cb, LV_EVENT_CLICKED, NULL);

    if (os_edit_slot_idx == 99) {
        f_label(p, 46, 6, 184, os_lang_vi ? "Chon HUD Tren" : "Top HUD Setup",
                &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_CENTER);
    } else if (os_edit_slot_idx >= 0) {
        char hdr[32];
        snprintf(hdr, sizeof(hdr), os_lang_vi ? "Chon Widget %d" : "Pick Slot %d", os_edit_slot_idx + 1);
        f_label(p, 46, 6, 184, hdr, &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_CENTER);
    } else {
        f_label(p, 44, 6, 56, m->tab_name, &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);

        char vbtn[20];
        snprintf(vbtn, sizeof(vbtn), "Pin %s", m->volt_str);
        lv_obj_t *pin_btn = f_rect(p, 102, 4, 76, 22, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0x16A34A);
        f_label(pin_btn, 0, 4, 76, vbtn, &lv_font_montserrat_12, 0x15803D, LV_TEXT_ALIGN_CENTER);
        lv_obj_add_flag(pin_btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(pin_btn, on_model_edit_cycle_volt_cb, LV_EVENT_CLICKED, NULL);

        lv_obj_t *mod_btn = f_rect(p, 182, 4, 54, 22, 0xFFFFFF, LV_OPA_COVER, 10, 1, 0x1D4ED8);
        f_label(mod_btn, 0, 4, 54, m->mode_name, &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_CENTER);
        lv_obj_add_flag(mod_btn, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(mod_btn, on_model_edit_cycle_mode_name_cb, LV_EVENT_CLICKED, NULL);
    }

    lv_obj_t *done_btn = f_rect(p, 240, 4, 68, 22, 0x1D4ED8, LV_OPA_COVER, 11, 0, 0);
    f_label(done_btn, 0, 4, 68, os_lang_vi ? "Xong" : "Done", &lv_font_montserrat_12, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(done_btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(done_btn, 8);
    lv_obj_add_event_cb(done_btn, on_model_edit_done_cb, LV_EVENT_CLICKED, NULL);

    /* If Top Band (99) is selected -> Show Scrollable Flight / Attitude / Channel Picker */
    if (os_edit_slot_idx == 99) {
        lv_obj_t *vp = lv_obj_create(p);
        lv_obj_set_pos(vp, 0, SY(30));
        lv_obj_set_size(vp, UI_W, SY(210));
        lv_obj_set_style_bg_color(vp, lv_color_hex(0xB4D4F7), 0);
        lv_obj_set_style_bg_opa(vp, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(vp, 0, 0);
        lv_obj_set_style_pad_all(vp, 0, 0);
        lv_obj_set_style_pad_bottom(vp, 14, 0);
        lv_obj_add_flag(vp, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_clear_flag(vp, LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_set_scroll_dir(vp, LV_DIR_VER);

        int y = 4;
        f_label(vp, 14, y, 292, "Flight", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        y += 20;

        static const uint8_t f_styles[3] = {1u, 0u, 2u}; /* Red Alert, Cyan Navy, Emerald */
        static const uint32_t f_bdrs[3] = {0xDC2626, 0x1D4ED8, 0x16A34A};
        for (int k = 0; k < 3; ++k) {
            uint8_t hs_opt = f_styles[k];
            int sel = (m->hud_style == hs_opt);
            lv_obj_t *fc = f_render_flight_hud_card(vp, 14, y, 292, 82, os_viewed_model, hs_opt, 0,
                                                    sel ? 0xDC2626 : f_bdrs[k], sel ? 2 : 1);
            lv_obj_add_flag(fc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(fc, LV_OBJ_FLAG_GESTURE_BUBBLE);
            lv_obj_add_event_cb(fc, on_model_edit_pick_top_cb, LV_EVENT_CLICKED, (void *)(intptr_t)hs_opt);
            y += 90;
        }

        f_label(vp, 14, y, 292, "Attitude", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        y += 20;
        int sel_att = (m->hud_style == 3u);
        lv_obj_t *watt = f_render_home_widget_slot(vp, 14, y, 292, 72, TYVOR_WIDGET_ATTITUDE, 0,
                                                   os_viewed_model, 0, sel_att ? 0xDC2626 : 0x3B82F6, sel_att ? 2 : 1);
        lv_obj_add_flag(watt, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(watt, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_add_event_cb(watt, on_model_edit_pick_top_cb, LV_EVENT_CLICKED, (void *)(intptr_t)3);
        y += 80;

        f_label(vp, 14, y, 292, "Channel", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
        y += 20;
        int sel_ch = (m->hud_style == 4u);
        lv_obj_t *wch = f_render_home_widget_slot(vp, 14, y, 292, 72, TYVOR_WIDGET_CH16, 0,
                                                  os_viewed_model, 0, sel_ch ? 0xDC2626 : 0x3B82F6, sel_ch ? 2 : 1);
        lv_obj_add_flag(wch, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(wch, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_add_event_cb(wch, on_model_edit_pick_top_cb, LV_EVENT_CLICKED, (void *)(intptr_t)4);
        return;
    }

    /* If a slot (0..8) is selected -> Show Scrollable Widget Catalog */
    if (os_edit_slot_idx >= 0 && os_edit_slot_idx <= 8) {
        uint8_t cur_w = m->slot_widget[os_edit_slot_idx];
        uint8_t cur_c = m->slot_color[os_edit_slot_idx];
        lv_obj_t *vp = lv_obj_create(p);
        lv_obj_set_pos(vp, 0, SY(30));
        lv_obj_set_size(vp, UI_W, SY(210));
        lv_obj_set_style_bg_color(vp, lv_color_hex(0xB4D4F7), 0);
        lv_obj_set_style_bg_opa(vp, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(vp, 0, 0);
        lv_obj_set_style_pad_all(vp, 0, 0);
        lv_obj_set_style_pad_bottom(vp, 14, 0);
        lv_obj_add_flag(vp, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
        lv_obj_clear_flag(vp, LV_OBJ_FLAG_SCROLL_ELASTIC);
        lv_obj_set_scroll_dir(vp, LV_DIR_VER);

        typedef struct { const char *grp; uint8_t wid; uint8_t cid; } w_cat_t;
        static const w_cat_t k_wcat[21] = {
            {"Voltage",     TYVOR_WIDGET_VOLT,    0},
            {NULL,          TYVOR_WIDGET_VOLT,    1},
            {NULL,          TYVOR_WIDGET_VOLT,    3},
            {"GPS / SAT",   TYVOR_WIDGET_SAT,     1},
            {NULL,          TYVOR_WIDGET_SAT,     2},
            {NULL,          TYVOR_WIDGET_SAT,     3},
            {"Flight Mode", TYVOR_WIDGET_MODE,    0},
            {NULL,          TYVOR_WIDGET_MODE,    1},
            {NULL,          TYVOR_WIDGET_MODE,    3},
            {"Channel",     TYVOR_WIDGET_AUX58,   0},
            {NULL,          TYVOR_WIDGET_CH14,    0},
            {NULL,          TYVOR_WIDGET_ALT,     1},
            {"Timer",       TYVOR_WIDGET_TIMER,   0},
            {NULL,          TYVOR_WIDGET_TIMER,   2},
            {NULL,          TYVOR_WIDGET_TIMER,   1},
            {"L-Stick",     TYVOR_WIDGET_L_STICK, 0},
            {NULL,          TYVOR_WIDGET_L_STICK, 1},
            {NULL,          TYVOR_WIDGET_L_STICK, 2},
            {"R-Stick",     TYVOR_WIDGET_R_STICK, 2},
            {NULL,          TYVOR_WIDGET_R_STICK, 0},
            {NULL,          TYVOR_WIDGET_ARM,     0}
        };
        int y = 4, col = 0;
        if ((m->layout_style & 3u) == 0u) {
            /* Full-width widgets first (Style 1 only): Attitude & Channel 1-6 */
            f_label(vp, 14, y, 292, "Attitude (Full Width)", &lv_font_montserrat_12, 0xF8FAFC, LV_TEXT_ALIGN_LEFT);
            y += 18;
            int sel_att = (cur_w == TYVOR_WIDGET_ATTITUDE);
            lv_obj_t *watt = f_render_home_widget_slot(vp, 14, y, 292, 68, TYVOR_WIDGET_ATTITUDE, 0,
                                                       os_viewed_model, 0, sel_att ? 0xEF4444 : 0x355C8C, sel_att ? 2 : 1);
            lv_obj_add_flag(watt, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(watt, LV_OBJ_FLAG_GESTURE_BUBBLE);
            lv_obj_add_event_cb(watt, on_model_edit_pick_widget_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)TYVOR_WIDGET_ATTITUDE);
            y += 74;

            f_label(vp, 14, y, 292, "Channel 1-6 (Full Width)", &lv_font_montserrat_12, 0xF8FAFC, LV_TEXT_ALIGN_LEFT);
            y += 18;
            int sel_c16 = (cur_w == TYVOR_WIDGET_CH16);
            lv_obj_t *wc16 = f_render_home_widget_slot(vp, 14, y, 292, 68, TYVOR_WIDGET_CH16, 0,
                                                       os_viewed_model, 0, sel_c16 ? 0xEF4444 : 0x355C8C, sel_c16 ? 2 : 1);
            lv_obj_add_flag(wc16, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(wc16, LV_OBJ_FLAG_GESTURE_BUBBLE);
            lv_obj_add_event_cb(wc16, on_model_edit_pick_widget_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)TYVOR_WIDGET_CH16);
            y += 74;
        }

        for (int i = 0; i < 21; ++i) {
            if (k_wcat[i].grp) {
                if (col != 0) { y += 74; col = 0; }
                f_label(vp, 14, y, 292, k_wcat[i].grp, &lv_font_montserrat_12, 0xF8FAFC, LV_TEXT_ALIGN_LEFT);
                y += 18;
            }
            int sel = (k_wcat[i].wid == cur_w && k_wcat[i].cid == cur_c);
            lv_obj_t *wc = f_render_home_widget_slot(vp, 14 + col * 100, y, 92, 68,
                                                     k_wcat[i].wid, k_wcat[i].cid, os_viewed_model,
                                                     0, sel ? 0xEF4444 : 0x355C8C, sel ? 2 : 1);
            lv_obj_add_flag(wc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(wc, LV_OBJ_FLAG_GESTURE_BUBBLE);
            uintptr_t packed = (uintptr_t)((uint32_t)k_wcat[i].wid | ((uint32_t)k_wcat[i].cid << 8));
            lv_obj_add_event_cb(wc, on_model_edit_pick_widget_cb, LV_EVENT_CLICKED, (void *)packed);
            col++;
            if (col >= 3) { col = 0; y += 74; }
        }
        return;
    }

    /* Overview Mode: Red-bordered editable Home layout matching model's layout_style */
    uint8_t ls = m->layout_style;

    if (ls == 3u) {
        /* Grid 3x3: 9 red-bordered widget slots */
        for (int i = 0; i < 9; ++i) {
            int gc = i % 3;
            int gr = i / 3;
            uint8_t wid = m->slot_widget[i];
            if (wid == TYVOR_WIDGET_ATTITUDE || wid == TYVOR_WIDGET_CH16) wid = TYVOR_WIDGET_VOLT;
            lv_obj_t *sc = f_render_home_widget_slot(p, 14 + gc * 100, 32 + gr * 66, 92, 60,
                                                     wid, m->slot_color[i],
                                                     os_viewed_model, 0, 0xEF4444, 2);
            lv_obj_add_flag(sc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(sc, on_model_edit_slot_open_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
        return;
    }

    if (ls == 2u) {
        /* Full Screen: large red-bordered HUD (tap to open Top HUD Setup) */
        lv_obj_t *hud = f_render_flight_hud_card(p, 14, 32, 292, 194, os_viewed_model, m->hud_style, 0, 0xEF4444, 2);
        lv_obj_add_flag(hud, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(hud, on_model_edit_cycle_mode_cb, LV_EVENT_CLICKED, NULL);
        return;
    }

    /* Style 1 (3 slots), Style 2 (4 slots), or V-Tail (5 slots) */
    if (m->hud_style == 3u || m->hud_style == 4u) {
        lv_obj_t *thud = f_render_home_widget_slot(p, 14, 30, 292, 86,
                                                   (m->hud_style == 3u) ? TYVOR_WIDGET_ATTITUDE : TYVOR_WIDGET_CH16,
                                                   0, os_viewed_model, 0, 0xEF4444, 2);
        lv_obj_add_flag(thud, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(thud, on_model_edit_cycle_mode_cb, LV_EVENT_CLICKED, NULL);
    } else {
        lv_obj_t *hud = f_render_flight_hud_card(p, 14, 30, 292, 86, os_viewed_model, m->hud_style, 0, 0xEF4444, 2);
        lv_obj_add_flag(hud, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(hud, on_model_edit_cycle_mode_cb, LV_EVENT_CLICKED, NULL);
    }

    /* Band 2: Red-bordered Widget Slots */
    int slot_y = 122;
    int slot_h = 88;
    if (ls == 4u) {
        static const int vx[5] = {15, 73, 132, 191, 249};
        for (int i = 0; i < 5; ++i) {
            uint8_t wid = m->slot_widget[i];
            if (wid == TYVOR_WIDGET_ATTITUDE || wid == TYVOR_WIDGET_CH16) wid = TYVOR_WIDGET_VOLT;
            lv_obj_t *sc = f_render_home_widget_slot(p, vx[i], slot_y, 55, slot_h,
                                                     wid, m->slot_color[i],
                                                     os_viewed_model, 0, 0xEF4444, 2);
            lv_obj_add_flag(sc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(sc, on_model_edit_slot_open_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    } else if (ls == 1u) {
        for (int i = 0; i < 4; ++i) {
            uint8_t wid = m->slot_widget[i];
            if (wid == TYVOR_WIDGET_ATTITUDE || wid == TYVOR_WIDGET_CH16) wid = TYVOR_WIDGET_VOLT;
            lv_obj_t *sc = f_render_home_widget_slot(p, 14 + i * 74, slot_y, 70, slot_h,
                                                     wid, m->slot_color[i],
                                                     os_viewed_model, 0, 0xEF4444, 2);
            lv_obj_add_flag(sc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(sc, on_model_edit_slot_open_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    } else if (m->slot_widget[0] == TYVOR_WIDGET_ATTITUDE || m->slot_widget[0] == TYVOR_WIDGET_CH16) {
        lv_obj_t *sc = f_render_home_widget_slot(p, 14, slot_y, 292, slot_h,
                                                 m->slot_widget[0], m->slot_color[0],
                                                 os_viewed_model, 0, 0xEF4444, 2);
        lv_obj_add_flag(sc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(sc, on_model_edit_slot_open_cb, LV_EVENT_CLICKED, (void *)(intptr_t)0);
    } else {
        static const int sx[3] = {20, 118, 216};
        for (int i = 0; i < 3; ++i) {
            lv_obj_t *sc = f_render_home_widget_slot(p, sx[i], slot_y, 84, slot_h,
                                                     m->slot_widget[i], m->slot_color[i],
                                                     os_viewed_model, 0, 0xEF4444, 2);
            lv_obj_add_flag(sc, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(sc, on_model_edit_slot_open_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        }
    }

    /* Compact Bottom Toggle for Search/Bind icons inside Top Flight HUD */
    lv_obj_t *act = f_rect(p, 14, 214, 292, 20, 0x061326, LV_OPA_COVER, 8, 1, 0xEF4444);
    f_label(act, 0, 2, 292,
            m->show_actions
                ? (os_lang_vi ? "An nut Search / Bind tren HUD" : "Hide Search / Bind on HUD")
                : (os_lang_vi ? "+ Hien nut Search / Bind tren HUD" : "+ Show Search / Bind on HUD"),
            &lv_font_montserrat_12, 0xEF4444, LV_TEXT_ALIGN_CENTER);
    lv_obj_add_flag(act, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(act, on_model_edit_toggle_actions_cb, LV_EVENT_CLICKED, NULL);
}

