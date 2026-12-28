#define _GNU_SOURCE
#include "bsp_disp.h"
#include "bsp_timer.h"
#include "sim_internal.h"
#include "ui/ui_theme.h"

#include <SDL2/SDL.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define SIM_W 360U
#define SIM_H 640U

typedef struct {
    bool          enabled;
    int           zpos;
    disp_pixfmt_t fmt;
    int32_t       x;
    int32_t       y;
    uint32_t      w;
    uint32_t      h;
    uint32_t      pitch_bytes;
    const void   *dma_buf;
    uint8_t       global_alpha;
    bool          use_global_alpha;
} sim_layer_t;

static pthread_mutex_t s_disp_mtx = PTHREAD_MUTEX_INITIALIZER;
static sim_layer_t     s_layers[4];
static uint32_t        s_palette[256];
static bool            s_video_enabled = false;
static bool            s_video_has_frame = false;
static uint8_t         s_video_rgba[SIM_W * SIM_H * 4U];
static uint8_t         s_comp_rgb24[SIM_W * SIM_H * 3U];
static uint32_t        s_comp_argb[SIM_W * SIM_H];
static atomic_uint     s_vsync_count = 0;

static bool            s_headless = false;
static bool            s_has_presented_frame = false;
static SDL_Window     *s_win = NULL;
static SDL_Renderer   *s_ren = NULL;
static SDL_Texture    *s_tex = NULL;
static FILE           *s_rec_pipe = NULL;
static int             s_shot_idx = 0;
static char            s_last_title_theme_id[24] = "";

/* ---- Layer compositor helpers ---- */

static inline void blend_pixel(uint8_t *dst_r, uint8_t *dst_g, uint8_t *dst_b,
                               uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa)
{
    if (sa == 0U) return;
    if (sa == 255U) {
        *dst_r = sr;
        *dst_g = sg;
        *dst_b = sb;
        return;
    }
    uint32_t inv = 255U - (uint32_t)sa;
    *dst_r = (uint8_t)(((uint32_t)sr * sa + (uint32_t)(*dst_r) * inv + 127U) / 255U);
    *dst_g = (uint8_t)(((uint32_t)sg * sa + (uint32_t)(*dst_g) * inv + 127U) / 255U);
    *dst_b = (uint8_t)(((uint32_t)sb * sa + (uint32_t)(*dst_b) * inv + 127U) / 255U);
}

static void composite_layer_locked(const sim_layer_t *L)
{
    if (!L->enabled || !L->dma_buf || L->w == 0U || L->h == 0U) return;
    uint8_t g_alpha = L->use_global_alpha ? L->global_alpha : 255U;
    if (g_alpha == 0U) return;

    int32_t x0 = L->x;
    int32_t y0 = L->y;
    for (uint32_t sy = 0; sy < L->h; sy++) {
        int32_t dy = y0 + (int32_t)sy;
        if (dy < 0 || dy >= (int32_t)SIM_H) continue;
        const uint8_t *srow = (const uint8_t *)L->dma_buf + (size_t)sy * L->pitch_bytes;
        uint8_t *drow = s_comp_rgb24 + ((size_t)dy * SIM_W) * 3U;

        for (uint32_t sx = 0; sx < L->w; sx++) {
            int32_t dx = x0 + (int32_t)sx;
            if (dx < 0 || dx >= (int32_t)SIM_W) continue;
            uint8_t r = 0, g = 0, b = 0, a = 255U;
            if (L->fmt == DISP_FMT_RGB565) {
                uint16_t p = ((const uint16_t *)srow)[sx];
                uint32_t r5 = (p >> 11) & 0x1FU;
                uint32_t g6 = (p >> 5) & 0x3FU;
                uint32_t b5 = p & 0x1FU;
                r = (uint8_t)((r5 << 3) | (r5 >> 2));
                g = (uint8_t)((g6 << 2) | (g6 >> 4));
                b = (uint8_t)((b5 << 3) | (b5 >> 2));
                a = g_alpha;
            } else if (L->fmt == DISP_FMT_ARGB8888) {
                /* Little-endian ARGB8888 in memory: B, G, R, A */
                const uint8_t *px = srow + sx * 4U;
                b = px[0];
                g = px[1];
                r = px[2];
                a = px[3];
                if (g_alpha != 255U) {
                    a = (uint8_t)(((uint32_t)a * g_alpha + 127U) / 255U);
                }
            } else if (L->fmt == DISP_FMT_XRGB8888) {
                const uint8_t *px = srow + sx * 4U;
                b = px[0];
                g = px[1];
                r = px[2];
                a = g_alpha;
            } else if (L->fmt == DISP_FMT_C8) {
                uint32_t c = s_palette[srow[sx]];
                b = (uint8_t)(c & 0xFFU);
                g = (uint8_t)((c >> 8) & 0xFFU);
                r = (uint8_t)((c >> 16) & 0xFFU);
                a = (uint8_t)((c >> 24) & 0xFFU);
                if (g_alpha != 255U) {
                    a = (uint8_t)(((uint32_t)a * g_alpha + 127U) / 255U);
                }
            }
            uint8_t *dp = drow + (size_t)dx * 3U;
            blend_pixel(&dp[0], &dp[1], &dp[2], r, g, b, a);
        }
    }
}

static void compose_frame_locked(void)
{
    /* Layer 0: Hardware video layer (DEFE) */
    if (s_video_enabled && s_video_has_frame) {
        const uint8_t *src = s_video_rgba;
        uint8_t *dst = s_comp_rgb24;
        for (uint32_t i = 0; i < SIM_W * SIM_H; i++) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];
            src += 4;
            dst += 3;
        }
    } else {
        memset(s_comp_rgb24, 0, sizeof(s_comp_rgb24));
    }

    /* Layer 1: Overlay layer, then Layer 2: UI / Boot Splash layer */
    composite_layer_locked(&s_layers[1]);
    composite_layer_locked(&s_layers[2]);
}

/* ---- Simulator control API ---- */

static void update_window_title(void)
{
    if (!s_win) return;
    int th = ui_theme_current();
    const char *tid = ui_theme_active_id();
    if (strcmp(tid, s_last_title_theme_id) == 0) return;
    snprintf(s_last_title_theme_id, sizeof(s_last_title_theme_id), "%s", tid);
    char title[256];
    snprintf(title, sizeof(title),
             "ArkEPass-RTOS Sim [%s]  |  1/Up=KEY1  2/Dn=KEY2  3/Enter=KEY3  4/Esc=KEY4  0/P=KEY0  F5=Reboot  F6=FirstBoot  F12=Shot",
             ui_theme_name(th));
    SDL_SetWindowTitle(s_win, title);
}

int sim_disp_start(bool headless, const char *record_path)
{
    s_headless = headless;
    s_has_presented_frame = false;
    memset(s_layers, 0, sizeof(s_layers));
    memset(s_video_rgba, 0, sizeof(s_video_rgba));
    memset(s_comp_rgb24, 0, sizeof(s_comp_rgb24));

    if (!s_headless) {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
            fprintf(stderr, "[sim] SDL_Init failed: %s (falling back to headless)\n", SDL_GetError());
            s_headless = true;
        } else {
            s_win = SDL_CreateWindow(
                "ArkEPass-RTOS Sim  |  1/Up=KEY1  2/Dn=KEY2  3/Enter=KEY3  4/Esc=KEY4  0/P=KEY0  F5=Reboot  F6=FirstBoot  F12=Shot",
                SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                (int)(SIM_W * 2U), (int)(SIM_H * 2U),
                SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
            if (!s_win) {
                fprintf(stderr, "[sim] SDL_CreateWindow failed: %s\n", SDL_GetError());
                return -1;
            }
            s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
            if (!s_ren) {
                s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_SOFTWARE);
            }
            SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
            s_tex = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_STREAMING, (int)SIM_W, (int)SIM_H);
            if (!s_tex) {
                fprintf(stderr, "[sim] SDL_CreateTexture failed: %s\n", SDL_GetError());
                return -1;
            }
        }
    }

    if (record_path && record_path[0]) {
        signal(SIGPIPE, SIG_IGN);
        char cmd[2048];
        snprintf(cmd, sizeof(cmd),
                 "if command -v ffmpeg >/dev/null 2>&1; then "
                 "exec ffmpeg -y -loglevel error -f rawvideo -pix_fmt rgb24 -s 360x640 -r 30 -i - "
                 "-vf scale=720:1280:flags=lanczos -c:v libx264 -pix_fmt yuv420p -crf 19 "
                 "-movflags +faststart '%s'; "
                 "elif command -v ffmpeg.exe >/dev/null 2>&1; then "
                 "OUT=$(wslpath -w '%s' 2>/dev/null || printf '%%s' '%s'); "
                 "exec ffmpeg.exe -y -loglevel error -f rawvideo -pix_fmt rgb24 -s 360x640 -r 30 -i - "
                 "-vf scale=720:1280:flags=lanczos -c:v libx264 -pix_fmt yuv420p -crf 19 "
                 "-movflags +faststart \"$OUT\"; "
                 "else echo '[sim] Neither ffmpeg nor ffmpeg.exe found' >&2; exit 127; fi",
                 record_path, record_path, record_path);
        s_rec_pipe = popen(cmd, "w");
        if (!s_rec_pipe) {
            fprintf(stderr, "[sim] Failed to start ffmpeg recorder: %s\n", record_path);
            return -1;
        }
        printf("[sim] Recording 720x1280 @ 30fps to %s\n", record_path);
    }
    return 0;
}

void sim_disp_stop(void)
{
    if (s_rec_pipe) {
        fflush(s_rec_pipe);
        int rc = pclose(s_rec_pipe);
        s_rec_pipe = NULL;
        printf("[sim] FFmpeg recorder closed (rc=%d)\n", rc);
    }
    if (s_tex) { SDL_DestroyTexture(s_tex); s_tex = NULL; }
    if (s_ren) { SDL_DestroyRenderer(s_ren); s_ren = NULL; }
    if (s_win) { SDL_DestroyWindow(s_win); s_win = NULL; }
    if (!s_headless) {
        SDL_Quit();
    }
}

void sim_disp_present_video_rgba(const uint8_t *rgba, uint32_t w, uint32_t h)
{
    if (!rgba || w == 0U || h == 0U) return;
    pthread_mutex_lock(&s_disp_mtx);
    if (w == SIM_W && h == SIM_H) {
        memcpy(s_video_rgba, rgba, sizeof(s_video_rgba));
    } else {
        uint32_t cw = (w < SIM_W) ? w : SIM_W;
        uint32_t ch = (h < SIM_H) ? h : SIM_H;
        memset(s_video_rgba, 0, sizeof(s_video_rgba));
        for (uint32_t y = 0; y < ch; y++) {
            memcpy(s_video_rgba + (size_t)y * SIM_W * 4U,
                   rgba + (size_t)y * w * 4U, (size_t)cw * 4U);
        }
    }
    s_video_has_frame = true;
    pthread_mutex_unlock(&s_disp_mtx);
}

bool sim_disp_save_screenshot(const char *out_path)
{
    pthread_mutex_lock(&s_disp_mtx);
    compose_frame_locked();
    FILE *fp = fopen(out_path, "wb");
    if (!fp) {
        pthread_mutex_unlock(&s_disp_mtx);
        return false;
    }
    fprintf(fp, "P6\n%u %u\n255\n", SIM_W, SIM_H);
    fwrite(s_comp_rgb24, 1, sizeof(s_comp_rgb24), fp);
    fclose(fp);
    pthread_mutex_unlock(&s_disp_mtx);
    printf("[sim] Screenshot saved: %s\n", out_path);
    return true;
}

void sim_disp_compose_and_present(void)
{
    pthread_mutex_lock(&s_disp_mtx);
    compose_frame_locked();
    if (!s_has_presented_frame) {
        for (size_t i = 0; i < sizeof(s_comp_rgb24); i += 64U) {
            if (s_comp_rgb24[i] != 0U) {
                s_has_presented_frame = true;
                break;
            }
        }
    }
    if (s_rec_pipe && s_has_presented_frame) {
        (void)fwrite(s_comp_rgb24, 1, sizeof(s_comp_rgb24), s_rec_pipe);
    }
    if (!s_headless && s_tex && s_ren) {
        const uint8_t *src = s_comp_rgb24;
        for (uint32_t i = 0; i < SIM_W * SIM_H; i++) {
            s_comp_argb[i] = 0xFF000000U | ((uint32_t)src[0] << 16) |
                             ((uint32_t)src[1] << 8) | (uint32_t)src[2];
            src += 3;
        }
    }
    pthread_mutex_unlock(&s_disp_mtx);

    atomic_fetch_add(&s_vsync_count, 1U);

    if (!s_headless && s_tex && s_ren) {
        update_window_title();
        SDL_UpdateTexture(s_tex, NULL, s_comp_argb, (int)(SIM_W * 4U));
        SDL_RenderClear(s_ren);
        SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
        SDL_RenderPresent(s_ren);
    }
}

static epass_key_t sdl_sym_to_key(SDL_Keycode sym)
{
    switch (sym) {
    case SDLK_1: case SDLK_UP:    case SDLK_LEFT:   return EPASS_KEY_1;
    case SDLK_2: case SDLK_DOWN:  case SDLK_RIGHT:  return EPASS_KEY_2;
    case SDLK_3: case SDLK_RETURN:case SDLK_SPACE:  return EPASS_KEY_3;
    case SDLK_4: case SDLK_ESCAPE:case SDLK_BACKSPACE: return EPASS_KEY_4;
    case SDLK_0: case SDLK_p:                       return EPASS_KEY_0;
    default: return EPASS_KEY_NONE;
    }
}

void sim_disp_poll_events(void)
{
    if (s_headless) return;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            sim_request_quit();
        } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat) {
            if (ev.key.keysym.sym == SDLK_F12) {
                char path[128];
                snprintf(path, sizeof(path), "/tmp/arkepass_sim_shot_%03d.ppm", ++s_shot_idx);
                sim_disp_save_screenshot(path);
            } else if (ev.key.keysym.sym == SDLK_F5 || ev.key.keysym.sym == SDLK_F6) {
                printf("[sim] %s pressed -> requesting simulator exit/restart\n",
                       ev.key.keysym.sym == SDLK_F6 ? "F6 (FEL First Boot)" : "F5 (Reboot)");
                sim_request_quit();
            } else {
                epass_key_t k = sdl_sym_to_key(ev.key.keysym.sym);
                if (k != EPASS_KEY_NONE) sim_key_set_held(k, true);
            }
        } else if (ev.type == SDL_KEYUP) {
            epass_key_t k = sdl_sym_to_key(ev.key.keysym.sym);
            if (k != EPASS_KEY_NONE) sim_key_set_held(k, false);
        }
    }
}

/* ---- bsp_disp.h implementation ---- */

int bsp_disp_init(uint32_t board_rev, uint32_t screen_type, bool swap_br)
{
    (void)board_rev; (void)screen_type; (void)swap_br;
    return 0;
}
bool bsp_disp_probe_ssd2828(void) { return false; }
void bsp_disp_set_swap_br(bool swap_br) { (void)swap_br; }
void bsp_disp_set_io_pol(uint32_t io_pol) { (void)io_pol; }
uint32_t bsp_disp_get_io_pol(void) { return 0U; }
void bsp_disp_set_lcd_drv(uint32_t level) { (void)level; }
void bsp_disp_hg4274_send_cmd(uint32_t board_rev, uint8_t cmd, const uint8_t *data, size_t len)
{
    (void)board_rev; (void)cmd; (void)data; (void)len;
}
void bsp_disp_set_yflip(bool enable) { (void)enable; }
bool bsp_disp_get_yflip(void) { return false; }
void bsp_disp_get_panel_size(uint32_t *out_w, uint32_t *out_h)
{
    if (out_w) *out_w = SIM_W;
    if (out_h) *out_h = SIM_H;
}
void bsp_disp_get_safe_size(uint32_t *out_w, uint32_t *out_h)
{
    if (out_w) *out_w = SIM_W;
    if (out_h) *out_h = SIM_H;
}
uint32_t bsp_disp_get_safe_offset_x(void) { return 0U; }

void bsp_disp_layer_config(int layer, int zpos, disp_pixfmt_t fmt,
                           uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                           uint32_t pitch_bytes, const void *dma_buf,
                           uint8_t global_alpha, bool use_global_alpha)
{
    if (layer < 0 || layer >= 4) return;
    pthread_mutex_lock(&s_disp_mtx);
    s_layers[layer].zpos = zpos;
    s_layers[layer].fmt = fmt;
    s_layers[layer].x = (int32_t)x;
    s_layers[layer].y = (int32_t)y;
    s_layers[layer].w = w;
    s_layers[layer].h = h;
    s_layers[layer].pitch_bytes = pitch_bytes;
    s_layers[layer].dma_buf = dma_buf;
    s_layers[layer].global_alpha = global_alpha;
    s_layers[layer].use_global_alpha = use_global_alpha;
    pthread_mutex_unlock(&s_disp_mtx);
}

void bsp_disp_layer_set_addr(int layer, const void *dma_buf)
{
    if (layer < 0 || layer >= 4) return;
    pthread_mutex_lock(&s_disp_mtx);
    s_layers[layer].dma_buf = dma_buf;
    pthread_mutex_unlock(&s_disp_mtx);
}

void bsp_disp_layer_set_pos(int layer, int32_t x, int32_t y)
{
    if (layer < 0 || layer >= 4) return;
    pthread_mutex_lock(&s_disp_mtx);
    s_layers[layer].x = x;
    s_layers[layer].y = y;
    pthread_mutex_unlock(&s_disp_mtx);
}

void bsp_disp_layer_set_alpha(int layer, uint8_t alpha)
{
    if (layer < 0 || layer >= 4) return;
    pthread_mutex_lock(&s_disp_mtx);
    s_layers[layer].global_alpha = alpha;
    s_layers[layer].use_global_alpha = (alpha != 255U);
    pthread_mutex_unlock(&s_disp_mtx);
}

void bsp_disp_layer_enable(int layer, bool enable)
{
    if (layer < 0 || layer >= 4) return;
    pthread_mutex_lock(&s_disp_mtx);
    s_layers[layer].enabled = enable;
    pthread_mutex_unlock(&s_disp_mtx);
}

bool bsp_disp_layer_get_snapshot(int layer, disp_layer_snapshot_t *out)
{
    if (layer < 0 || layer >= 4 || !out) return false;
    pthread_mutex_lock(&s_disp_mtx);
    out->enabled          = s_layers[layer].enabled;
    out->zpos             = s_layers[layer].zpos;
    out->fmt              = s_layers[layer].fmt;
    out->x                = s_layers[layer].x;
    out->y                = s_layers[layer].y;
    out->w                = s_layers[layer].w;
    out->h                = s_layers[layer].h;
    out->pitch_bytes      = s_layers[layer].pitch_bytes;
    out->dma_buf          = s_layers[layer].dma_buf;
    out->global_alpha     = s_layers[layer].global_alpha;
    out->use_global_alpha = s_layers[layer].use_global_alpha;
    pthread_mutex_unlock(&s_disp_mtx);
    return true;
}

void bsp_disp_commit(void) {}

bool bsp_disp_wait_vsync(uint32_t timeout_ms)
{
    uint32_t start = atomic_load(&s_vsync_count);
    uint64_t t0 = bsp_timer_get_us64();
    uint64_t limit = (uint64_t)(timeout_ms ? timeout_ms : 20U) * 1000ULL;
    while (atomic_load(&s_vsync_count) == start) {
        if (bsp_timer_get_us64() - t0 >= limit) break;
        struct timespec ts = { 0, 2000000L };
        nanosleep(&ts, NULL);
    }
    return true;
}

uint32_t bsp_disp_get_vsync_count(void) { return atomic_load(&s_vsync_count); }

void bsp_disp_draw_test_pattern(uint16_t *rgb565_fb, uint32_t w, uint32_t h)
{
    if (!rgb565_fb) return;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            rgb565_fb[y * w + x] = (uint16_t)(((x * 31U / w) << 11) | ((y * 63U / h) << 5));
        }
    }
}

void bsp_disp_set_palette(const uint32_t argb[256])
{
    if (!argb) return;
    pthread_mutex_lock(&s_disp_mtx);
    memcpy(s_palette, argb, sizeof(s_palette));
    pthread_mutex_unlock(&s_disp_mtx);
}

void bsp_disp_get_palette(uint32_t out_argb[256])
{
    if (!out_argb) return;
    pthread_mutex_lock(&s_disp_mtx);
    memcpy(out_argb, s_palette, sizeof(s_palette));
    pthread_mutex_unlock(&s_disp_mtx);
}

void bsp_hwc_battery_render_bitmap(uint32_t pat[DISP_HWC_WORDS], int percent, bool charging,
                                   bool show_percent, bool yflip)
{
    (void)percent; (void)charging; (void)show_percent; (void)yflip;
    if (pat) memset(pat, 0, DISP_HWC_WORDS * sizeof(uint32_t));
}
void bsp_disp_hwc_battery_set(bool enable, int percent, bool charging, bool show_percent, uint32_t argb_color)
{
    (void)enable; (void)percent; (void)charging; (void)show_percent; (void)argb_color;
}
void bsp_disp_hwc_battery_get(bool *enabled, int *percent, bool *charging, bool *show_percent, uint32_t *argb_color)
{
    if (enabled) *enabled = false;
    if (percent) *percent = 88;
    if (charging) *charging = true;
    if (show_percent) *show_percent = false;
    if (argb_color) *argb_color = 0xFFFFFFFFU;
}
void bsp_disp_panic_screen(const char *title, const char *detail)
{
    fprintf(stderr, "[SIM PANIC] %s: %s\n", title ? title : "", detail ? detail : "");
}
void bsp_disp_panic_preview(uint32_t duration_ms) { (void)duration_ms; }

uint32_t bsp_disp_detect_st12_right_bar(const uint8_t *y_plane, uint32_t src_w, uint32_t src_h, uint32_t tiled_stride)
{
    (void)y_plane; (void)src_h; (void)tiled_stride;
    return src_w;
}

void bsp_disp_calc_cover_crop(uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h,
                              uint32_t *out_cx, uint32_t *out_cy, uint32_t *out_cw, uint32_t *out_ch)
{
    if (out_cx) *out_cx = 0U;
    if (out_cy) *out_cy = 0U;
    if (out_cw) *out_cw = src_w;
    if (out_ch) *out_ch = src_h;
    (void)dst_w; (void)dst_h;
}

int bsp_disp_video_set_fb(uint32_t src_w, uint32_t src_h, uint32_t dst_x, uint32_t dst_y,
                          uint32_t dst_w, uint32_t dst_h, uint32_t tiled_stride,
                          const void *y_dma, const void *uv_dma)
{
    (void)src_w; (void)src_h; (void)dst_x; (void)dst_y; (void)dst_w; (void)dst_h;
    (void)tiled_stride; (void)y_dma; (void)uv_dma;
    pthread_mutex_lock(&s_disp_mtx);
    s_video_enabled = true;
    pthread_mutex_unlock(&s_disp_mtx);
    return 0;
}

int bsp_disp_video_set_fb_crop(uint32_t buf_w, uint32_t buf_h, uint32_t crop_x, uint32_t crop_y,
                               uint32_t crop_w, uint32_t crop_h, uint32_t dst_x, uint32_t dst_y,
                               uint32_t dst_w, uint32_t dst_h, uint32_t tiled_stride,
                               const void *y_dma, const void *uv_dma)
{
    return bsp_disp_video_set_fb(crop_w, crop_h, dst_x, dst_y, dst_w, dst_h, tiled_stride, y_dma, uv_dma);
    (void)buf_w; (void)buf_h; (void)crop_x; (void)crop_y;
}

void bsp_disp_video_enable(bool enable)
{
    pthread_mutex_lock(&s_disp_mtx);
    s_video_enabled = enable;
    pthread_mutex_unlock(&s_disp_mtx);
}

void bsp_disp_video_release_scratch(void) {}

bool bsp_disp_video_get_state(uint32_t *src_w, uint32_t *src_h, uint32_t *dst_x, uint32_t *dst_y,
                              uint32_t *dst_w, uint32_t *dst_h, uint32_t *tiled_stride,
                              const void **y_dma, const void **uv_dma)
{
    if (src_w) *src_w = SIM_W;
    if (src_h) *src_h = SIM_H;
    if (dst_x) *dst_x = 0U;
    if (dst_y) *dst_y = 0U;
    if (dst_w) *dst_w = SIM_W;
    if (dst_h) *dst_h = SIM_H;
    if (tiled_stride) *tiled_stride = SIM_W;
    if (y_dma) *y_dma = s_video_rgba;
    if (uv_dma) *uv_dma = NULL;
    return s_video_enabled;
}

void bsp_disp_fill_tiled_nv12_black(void *buf, uint32_t tiled_stride, uint32_t uv_offset, uint32_t total_bytes)
{
    if (!buf || total_bytes == 0U) return;
    (void)tiled_stride;
    if (uv_offset < total_bytes) {
        memset(buf, 16, uv_offset);
        memset((uint8_t *)buf + uv_offset, 128, total_bytes - uv_offset);
    } else {
        memset(buf, 0, total_bytes);
    }
}
