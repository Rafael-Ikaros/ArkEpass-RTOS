#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool     is_animated;
    uint16_t width;
    uint16_t height;
    uint16_t frame_count;
    uint16_t delay_ms;
    size_t   data_offset;
    size_t   frame_bytes;
} boot_splash_header_t;

/* Pure/host-testable helpers */
bool boot_splash_parse_header(const uint8_t *buf, size_t len, boot_splash_header_t *out);
void boot_splash_blit_rgb565_centered(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                      const uint16_t *img, uint32_t img_w, uint32_t img_h);
void blit_rgba_alpha_blend_centered(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                    const uint8_t *rgba, uint32_t img_w, uint32_t img_h,
                                    uint16_t bg565);
void boot_splash_draw_text_centered(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                    int cy, const char *text, uint16_t color565);
int  boot_splash_logo_text_y(uint32_t fb_w, uint32_t fb_h, uint8_t boot_style);
void boot_splash_draw_bios_chrome(uint16_t *fb, uint32_t fb_w, uint32_t fb_h,
                                  uint32_t stage, uint32_t max_stage,
                                  const char *hw_line, const char *status_text);

#ifndef EPASS_HOST_TEST
/* Renders centered Buildroot logo.bmp onto rgb565_fb (360x640) immediately after LCD init. */
bool boot_splash_show_logo(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h);

/* Dual boot style renderer: style 0 = clean logo, style 1 = srgnboot BIOS header + logo + progress bar. */
bool boot_splash_show_logo_styled(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                                  uint8_t boot_style, uint32_t stage, const char *status_text);
void boot_splash_update_progress(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                                 uint32_t stage, const char *status_text);

/* Next-style smooth DEBE global alpha fade-out (default 18 VSync frames ~= 260 ms) over live video. */
void boot_splash_alpha_fade_out(int layer, uint32_t frames);

/* Plays user-customized (/mnt/epass-data/boot-animation/) or built-in ESPL boot animation
 * with centered bottom text ("Power By Ikaros" or splash.txt), synced to VSync. */
bool boot_splash_play_animation(uint16_t *rgb565_fb, uint32_t fb_w, uint32_t fb_h,
                                uint32_t default_loops);

/* Ensures 1:/boot-animation/README.txt exists (matching epass-boot-splash-sync.sh). */
void boot_splash_ensure_readme(const char *drive_prefix);
#endif
