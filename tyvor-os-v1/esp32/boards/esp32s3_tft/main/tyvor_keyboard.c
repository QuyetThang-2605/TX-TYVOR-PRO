#include "tyvor_keyboard.h"

#include <stdio.h>
#include <string.h>
#include "lvgl.h"

static lv_obj_t *kb_overlay = NULL;
static lv_obj_t *kb_preview_lbl = NULL;
static char kb_buf[24];
static int kb_len = 0;
static int kb_max_len = 10;
static tyvor_kb_done_cb_t kb_done_cb = NULL;
static void *kb_user_data = NULL;

static const char *k_kb_rows[4] = {
    "1234567890",
    "QWERTYUIOP",
    "ASDFGHJKL-",
    "ZXCVBNM_<"
};

#define KB_SX(x) (((int)(x) * 462 + 160) / 320)
#define KB_SY(y) (((int)(y) * 346 + 120) / 240)

static const lv_font_t *kb_native_font(const lv_font_t *f) {
    if (f == &lv_font_montserrat_12) return &lv_font_montserrat_18;
    if (f == &lv_font_montserrat_14) return &lv_font_montserrat_20;
    return f;
}

static lv_obj_t *kb_rect(lv_obj_t *parent, int x, int y, int w, int h,
                         uint32_t bg, int rad, int bw, uint32_t bc) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, KB_SX(x), KB_SY(y));
    lv_obj_set_size(o, KB_SX(w), KB_SY(h));
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, (rad > 0) ? KB_SX(rad) : 0, 0);
    if (bw > 0) {
        lv_obj_set_style_border_width(o, (bw == 1) ? 2 : KB_SX(bw), 0);
        lv_obj_set_style_border_color(o, lv_color_hex(bc), 0);
    }
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static lv_obj_t *kb_label(lv_obj_t *parent, int x, int y, int w, const char *txt,
                          const lv_font_t *font, uint32_t col, lv_text_align_t align) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_pos(l, KB_SX(x), KB_SY(y));
    lv_obj_set_width(l, KB_SX(w));
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, kb_native_font(font), 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

static void kb_refresh_preview(void) {
    if (!kb_preview_lbl) return;
    char disp[32];
    snprintf(disp, sizeof(disp), "%s_", kb_buf);
    lv_label_set_text(kb_preview_lbl, disp);
}

int tyvor_keyboard_is_open(void) {
    return kb_overlay != NULL;
}

void tyvor_keyboard_close(void) {
    if (kb_overlay) {
        lv_obj_del(kb_overlay);
        kb_overlay = NULL;
        kb_preview_lbl = NULL;
    }
    kb_done_cb = NULL;
    kb_user_data = NULL;
}

void tyvor_keyboard_open(const char *title, const char *initial_text, int max_len,
                         tyvor_kb_done_cb_t on_done, void *user_data) {
    tyvor_keyboard_close();

    kb_max_len = (max_len > 0 && max_len < (int)sizeof(kb_buf) - 1) ? max_len : 10;
    memset(kb_buf, 0, sizeof(kb_buf));
    if (initial_text) {
        snprintf(kb_buf, (size_t)(kb_max_len + 1), "%s", initial_text);
    }
    kb_len = (int)strlen(kb_buf);
    kb_done_cb = on_done;
    kb_user_data = user_data;

    kb_overlay = kb_rect(lv_layer_top(), 0, 0, 320, 240, 0xDCE9F8, 0, 0, 0);

    /* Top bar: Title + Live Input Box */
    kb_label(kb_overlay, 10, 6, 118, title ? title : "Rename",
             &lv_font_montserrat_12, 0x1D4ED8, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *ibox = kb_rect(kb_overlay, 10, 22, 300, 28, 0xFFFFFF, 8, 2, 0x1D4ED8);
    kb_preview_lbl = kb_label(ibox, 10, 5, 280, "", &lv_font_montserrat_14, 0x0F172A, LV_TEXT_ALIGN_LEFT);
    kb_refresh_preview();

    /* 4 QWERTY Rows (y = 56, 92, 128, 164; h = 32) */
    for (int r = 0; r < 4; ++r) {
        int n = (int)strlen(k_kb_rows[r]);
        int kw = (r < 3) ? 29 : 32;
        int gap = 2;
        int total_w = n * kw + (n - 1) * gap;
        int x0 = (320 - total_w) / 2;
        int y = 56 + r * 36;
        for (int c = 0; c < n; ++c) {
            char ch = k_kb_rows[r][c];
            int is_del = (ch == '<');
            lv_obj_t *k = kb_rect(kb_overlay, x0 + c * (kw + gap), y, kw, 32,
                                  is_del ? 0xFEE2E2 : 0xFFFFFF, 7, 1,
                                  is_del ? 0xDC2626 : 0x93C5FD);
            char ks[4] = {ch, '\0', '\0', '\0'};
            kb_label(k, 0, 7, kw, is_del ? LV_SYMBOL_BACKSPACE : ks,
                     &lv_font_montserrat_14, is_del ? 0xDC2626 : 0x0F172A, LV_TEXT_ALIGN_CENTER);
        }
    }

    /* Bottom Action Row (y = 202, h = 32): Cancel | Space | Clear | OK */
    lv_obj_t *b_can = kb_rect(kb_overlay, 10, 202, 72, 32, 0xFFFFFF, 8, 1, 0x94A3B8);
    kb_label(b_can, 0, 8, 72, "Cancel", &lv_font_montserrat_12, 0x475569, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *b_spc = kb_rect(kb_overlay, 88, 202, 86, 32, 0xFFFFFF, 8, 1, 0x93C5FD);
    kb_label(b_spc, 0, 8, 86, "SPACE", &lv_font_montserrat_12, 0x0F172A, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *b_clr = kb_rect(kb_overlay, 180, 202, 54, 32, 0xFEF2F2, 8, 1, 0xFCA5A5);
    kb_label(b_clr, 0, 8, 54, "CLR", &lv_font_montserrat_12, 0xDC2626, LV_TEXT_ALIGN_CENTER);

    lv_obj_t *b_ok  = kb_rect(kb_overlay, 240, 202, 70, 32, 0x1D4ED8, 8, 0, 0);
    kb_label(b_ok, 0, 7, 70, "OK", &lv_font_montserrat_14, 0xFFFFFF, LV_TEXT_ALIGN_CENTER);
}

void tyvor_keyboard_handle_tap(int tx, int ty) {
    if (!kb_overlay) return;

    if (ty >= 54 && ty < 198) {
        int r = (ty - 54) / 36;
        if (r >= 0 && r < 4) {
            int n = (int)strlen(k_kb_rows[r]);
            int kw = (r < 3) ? 29 : 32;
            int gap = 2;
            int total_w = n * kw + (n - 1) * gap;
            int x0 = (320 - total_w) / 2;
            int c = (tx - x0) / (kw + gap);
            if (c >= 0 && c < n) {
                char ch = k_kb_rows[r][c];
                if (ch == '<') {
                    if (kb_len > 0) {
                        kb_buf[--kb_len] = '\0';
                        kb_refresh_preview();
                    }
                } else if (kb_len < kb_max_len) {
                    kb_buf[kb_len++] = ch;
                    kb_buf[kb_len] = '\0';
                    kb_refresh_preview();
                }
            }
        }
        return;
    }

    if (ty >= 198 && ty <= 238) {
        if (tx < 85) {
            tyvor_keyboard_close();
        } else if (tx < 177) {
            if (kb_len > 0 && kb_len < kb_max_len) {
                kb_buf[kb_len++] = ' ';
                kb_buf[kb_len] = '\0';
                kb_refresh_preview();
            }
        } else if (tx < 237) {
            kb_len = 0;
            kb_buf[0] = '\0';
            kb_refresh_preview();
        } else {
            char result[24];
            snprintf(result, sizeof(result), "%s", kb_buf);
            tyvor_kb_done_cb_t cb = kb_done_cb;
            void *ud = kb_user_data;
            tyvor_keyboard_close();
            if (cb && result[0] != '\0') {
                cb(result, ud);
            }
        }
    }
}
