#pragma once

typedef void (*tyvor_kb_done_cb_t)(const char *text, void *user_data);

/* Open reusable Ice Blue Light QWERTY touch keyboard modal on lv_layer_top() */
void tyvor_keyboard_open(const char *title, const char *initial_text, int max_len,
                         tyvor_kb_done_cb_t on_done, void *user_data);

/* Close keyboard modal without saving */
void tyvor_keyboard_close(void);

/* Returns 1 if keyboard modal is currently open */
int tyvor_keyboard_is_open(void);

/* Handle direct resistive tap (tx, ty) while keyboard is open */
void tyvor_keyboard_handle_tap(int tx, int ty);
