#pragma once
#include <stdbool.h>
#include <stdint.h>

/* No-op row cache stubs: FreeRTOS Layer 2 uses direct 32-bit ARGB8888 scanout */
static inline void menu_row_cache_bind(void *root, void *window, void *track,
                                       void *rows, unsigned count,
                                       const int *selected, const int32_t *focus_y,
                                       unsigned border, lv_color_t ink)
{
    (void)root; (void)window; (void)track; (void)rows; (void)count;
    (void)selected; (void)focus_y; (void)border; (void)ink;
}
static inline void menu_row_cache_selection_changed(int old_i, int new_i) { (void)old_i; (void)new_i; }
static inline void menu_row_cache_content_changed(void *row) { (void)row; }
static inline bool menu_row_cache_draws_focus(void *window) { (void)window; return false; }
