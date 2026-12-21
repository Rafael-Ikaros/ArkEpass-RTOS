#pragma once

#include <stdint.h>

typedef struct {
    uint32_t cp;
    uint32_t data_off;
    uint8_t  w;
    uint8_t  h;
    int8_t   xoff;
    int8_t   yoff;
    uint8_t  adv;
    uint8_t  pad;
} bl_glyph_t;

typedef struct {
    uint8_t           px_size;
    uint8_t           line_h;
    uint8_t           ascent;
    uint16_t          glyph_count;
    uint32_t          bitmap_len;
    const bl_glyph_t *glyphs;
    const uint8_t    *bitmap;
} bl_font_t;

extern const bl_font_t g_bl_font_body;
extern const bl_font_t g_bl_font_title;
extern const bl_font_t g_bl_font_body_2x;
extern const bl_font_t g_bl_font_title_2x;
