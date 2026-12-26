#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Sable Ops Bootloader RGB565 Palette */
#define BL_COL_BG          0x0842U /* #090D14 deep tactical navy */
#define BL_COL_CARD        0x10A4U /* #101622 elevated panel */
#define BL_COL_CARD_SEL    0x1947U /* #182A3B selected row */
#define BL_COL_BORDER      0x29A8U /* #283644 subtle border */
#define BL_COL_CYAN        0x3DDFU /* #38BDF8 primary accent */
#define BL_COL_AMBER       0xFD03U /* #FFA11F warning / Sable Ops amber */
#define BL_COL_GREEN       0x268AU /* #22D356 healthy / ok */
#define BL_COL_RED         0xF9C6U /* #FA3B30 error / danger */
#define BL_COL_WHITE       0xFFFFU /* primary text */
#define BL_COL_MUTED       0x94B2U /* secondary text */
#define BL_COL_DARKTEXT    0x0841U /* text on bright accent */

void bl_ui_init(uint32_t board_rev, uint32_t screen_type, bool swap_br);
void bl_ui_reinit_display(uint32_t board_rev, uint32_t screen_type, bool swap_br);
void bl_ui_set_swap_br(bool swap_br);
int  bl_ui_width(void);
int  bl_ui_height(void);
int  bl_ui_scale(void);
const uint16_t *bl_ui_get_fb(int *out_w, int *out_h);

void bl_ui_clear(uint16_t color);
void bl_ui_fill_rect(int x, int y, int w, int h, uint16_t color);
void bl_ui_draw_rect(int x, int y, int w, int h, uint16_t color);
void bl_ui_draw_card(int x, int y, int w, int h, uint16_t bg, uint16_t border);
void bl_ui_draw_text(int x, int y, const char *s, uint16_t fg, uint16_t bg, int scale);
void bl_ui_draw_text_trans(int x, int y, const char *s, uint16_t fg, int scale);
void bl_ui_draw_text_trans_clip(int x, int y, int max_w, const char *s, uint16_t fg, int scale);
int  bl_ui_measure_text(const char *s, int scale);
void bl_ui_draw_header(const char *title, const char *badge);
void bl_ui_draw_footer(const char *hint);
void bl_ui_draw_progress(const char *title, const char *subtitle, int pct, const char *detail);
void bl_ui_draw_message(const char *title, const char *line1, const char *line2, uint16_t accent);
void bl_ui_draw_message_ex(const char *title, const char *line1, const char *line2,
                           const char *footer, uint16_t accent);
void bl_ui_present(void);
