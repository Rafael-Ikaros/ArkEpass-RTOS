/*
 * GalLauncher - an XP3 visual-novel launcher for ArkEPass-RTOS.
 *
 * Screens:
 *   1. File browser (directories + *.xp3) on /sd or /mnt/epass-data.
 *   2. Game screen: background, character sprites, message box, choices,
 *      served by the headless KAG engine (gal_engine.c).
 *
 * Keys: 1=up, 2=down, 3=OK/advance, 4=back/menu.
 * Audio events are not played (the firmware has no audio output driver yet).
 */
/* Injected by rebuild_launcher.py --version; shown at the bottom of the file
 * browser.  Keep this macro so every future build displays its own version. */
#ifndef GAL_LAUNCHER_VERSION
#define GAL_LAUNCHER_VERSION "dev"
#endif

#include <lvgl.h>
#include <src/misc/cache/instance/lv_image_cache.h>

#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gal_fs.h"
#include "hal_input.h"
#include "hal_run.h"

#include "gal_engine.h"
#include "gal_vfs.h"
#include "ui/font_registry.h"

extern bool hal_freertos_stop_requested(void);
extern void bsp_disp_get_safe_size(uint32_t *out_w, uint32_t *out_h);
extern void ui_host_set_landscape(bool landscape);
#if defined(EPASS_SIMULATOR) || (defined(EPASS_PLATFORM_F1C) && defined(__arm__))
extern uint64_t bsp_timer_get_us64(void);
static uint32_t gal_now(void)
{
    return (uint32_t)(bsp_timer_get_us64() / 1000ULL);
}
#else
static uint32_t gal_now(void)
{
    return 0;
}
#endif

#define BR_MAX_ENTRIES 48
#define BR_MAX_ROWS    16
#define GAL_SAVE_SLOTS 50
#define GAL_SAVE_PAGE_SLOTS 5
#define GAL_SAVE_PAGES ((GAL_SAVE_SLOTS + GAL_SAVE_PAGE_SLOTS - 1) / GAL_SAVE_PAGE_SLOTS)
#define GAL_MENU_MAX_ITEMS 8
#define GAL_TITLE_ITEMS 8
#define GAL_TITLE_ART_ITEMS 5
#define GAL_AFTER_ITEMS 5
#define GAL_AFTER_MAX_ENTRIES 8
#define GAL_GALLERY_MAX 160
#define GAL_HISTORY_VISIBLE 5
#define GAL_HISTORY_VISIBLE_LANDSCAPE 3
#define GAL_SAVE_MAGIC "GALSV002"
#define GAL_SAVE_VERSION 2U
#define GAL_AUTO_DELAY_DEFAULT 1500U
#define GAL_SKIP_DELAY_DEFAULT 35U

_Static_assert(GAL_SAVE_SLOTS % GAL_SAVE_PAGE_SLOTS == 0,
               "save pages must contain full rows");
_Static_assert(GAL_SAVE_PAGE_SLOTS + 3 <= GAL_MENU_MAX_ITEMS,
               "save page rows, page controls and return must fit the menu");

typedef struct {
    char name[256];
    bool is_dir;
    bool is_game;
} br_entry_t;

typedef struct {
    char     magic[8];
    uint32_t version;
    uint32_t page_index;
    uint32_t checksum;
    char     game[480];
    char     scenario[GAL_STORAGE_MAX];
    char     speaker[GAL_NAME_MAX];
    char     preview[128];
} gal_save_header_t;

typedef struct {
    bool exists;
    char preview[192];
} gal_slot_info_t;

typedef enum {
    GAL_MENU_NONE = 0,
    GAL_MENU_TITLE,
    GAL_MENU_MAIN,
    GAL_MENU_SAVE,
    GAL_MENU_LOAD,
    GAL_MENU_HISTORY,
    GAL_MENU_SETTINGS,
    GAL_MENU_AFTER,
    GAL_MENU_GALLERY
} gal_menu_page_t;

typedef struct {
    int W, H;
    int safe_w, safe_h;
    bool landscape;
    int mode; /* 0=browser, 1=game */
    bool should_exit;
    bool ui_hidden; /* KEY1 toggles dialogue/choice UI */

    hal_input_t input;
    uint32_t    input_guard_until_ms;

    const lv_font_t *font_body;
    const lv_font_t *font_small;
    const lv_font_t *font_big;
    const lv_font_t *font_menu;
    const lv_font_t *font_body_full;
    const lv_font_t *font_small_full;
    const lv_font_t *font_big_full;
    const lv_font_t *font_menu_full;
    int font_body_extra;
    int font_small_extra;
    int font_big_extra;
    int font_menu_extra;

    /* browser */
    char cwd[300];
    char return_dir[300];
    br_entry_t entries[BR_MAX_ENTRIES];
    int entry_count;
    int sel;
    lv_obj_t *br_title;
    lv_obj_t *br_hint;
    lv_obj_t *br_empty;
    lv_obj_t *br_rows[BR_MAX_ROWS];
    int br_row_count;
    int br_row_entry[BR_MAX_ROWS];
    bool br_row_selected[BR_MAX_ROWS];

    /* game */
    gal_vfs_t vfs;
    gal_engine_t eng;
    bool eng_ready;
    char fatal[256];
    char tempdir[240];
    unsigned temp_seq;
    lv_obj_t *g_bg;
    lv_obj_t *g_chara[GAL_MAX_CHARAS];
    lv_obj_t *g_panel;
    lv_obj_t *g_speaker;
    lv_obj_t *g_msg;
    lv_obj_t *g_choices;
    lv_obj_t *g_choice_lbl[GAL_MAX_CHOICES];
    int g_choice_panel_h;
    lv_obj_t *g_menu;
    lv_obj_t *g_menu_bg;
    char menu_bg_key[32];
    char menu_bg_src[336];
    lv_obj_t *g_menu_title;
    lv_obj_t *g_menu_hint;
    lv_obj_t *g_menu_lbl[GAL_MENU_MAX_ITEMS];
    int menu_sel;
    int save_page;
    gal_menu_page_t menu_page;
    gal_menu_page_t submenu_parent;
    bool has_autosave;
    bool autosave_pending;
    int title_art_count;
    char title_art_prefix[24];
    /* Separate-button title menu: one background + per-option sprites with
     * original highlight states.  Selection swaps two small images instead
     * of re-decoding a full-screen JPEG per cursor move. */
    int title_btn_count; /* 5, 4, or 0 = unavailable */
    char title_btn_base[32];
    lv_obj_t *g_title_btn[GAL_TITLE_ITEMS];
    char title_btn_src[GAL_TITLE_ITEMS][48];
    char title_btn_path[GAL_TITLE_ITEMS][336];
    int title_btn_pos[GAL_TITLE_ITEMS][2];
    int title_nosave_pos[GAL_TITLE_ITEMS][2];
    int after_btn_count;
    int after_btn_pos[GAL_AFTER_ITEMS][2];
    uint32_t autosave_last_ms;
    int menu_rendered_page;
    int menu_rendered_sel;
    uint32_t menu_text_hash[GAL_MENU_MAX_ITEMS];
    uint32_t menu_title_hash;
    uint32_t menu_hint_hash;
    char menu_note[128];
    int history_start;

    /* saves, reading modes */
    char save_dir[520];
    char entry_scenario[GAL_STORAGE_MAX];
    char main_scenario[GAL_STORAGE_MAX];
    gal_slot_info_t slots[GAL_SAVE_SLOTS];
    bool auto_mode;
    bool skip_mode;
    bool auto_waiting;
    uint32_t auto_deadline;
    uint32_t auto_delay_ms;
    uint32_t skip_delay_ms;
    uint8_t  ui_opacity;

    char bg_src[336];
    bool bg_loaded;
    unsigned bg_seen;
    char bg_name[GAL_STORAGE_MAX];

    char chara_src[GAL_MAX_CHARAS][336];
    bool chara_loaded[GAL_MAX_CHARAS];
    unsigned chara_seen[GAL_MAX_CHARAS];
    int chara_w[GAL_MAX_CHARAS];
    int chara_h[GAL_MAX_CHARAS];

    int choice_sel;
    int scene_w, scene_h;
} gal_app_t;

static gal_app_t g;

/* Drain pending hal_input events and arm a short guard window so a launch key
 * (e.g. browser KEY3 -> game) does not bleed into the first dialogue advance. */
static void key_scan_reset(void)
{
    hal_input_event_t ev;
    while (hal_input_next_event(&g.input, &ev)) {
    }
    g.input_guard_until_ms = gal_now() + 180U;
}

/* Lists loaded from the package root (gallery.txt / after.txt).  Kept in
 * file scope so the 16 KB text buffer does not sit on the device stack. */
static char s_gallery_keys[GAL_GALLERY_MAX][48];
static char s_gallery_titles[GAL_GALLERY_MAX][48];
static int s_gallery_count;
static char s_after_scripts[GAL_AFTER_MAX_ENTRIES][48];
static char s_after_titles[GAL_AFTER_MAX_ENTRIES][48];
static int s_after_count;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int scaled(int base)
{
    int span = g.landscape ? g.H : g.W;
    int v = base * span / 360;
    return v > 0 ? v : 1;
}

static int history_visible(void)
{
    return g.landscape ? GAL_HISTORY_VISIBLE_LANDSCAPE : GAL_HISTORY_VISIBLE;
}

static char lower_c(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool launcher_ends_with_ci(const char *s, const char *suffix)
{
    size_t ls = strlen(s), lf = strlen(suffix);
    if (lf > ls) return false;
    for (size_t i = 0; i < lf; i++) {
        if (lower_c(s[ls - lf + i]) != lower_c(suffix[i])) return false;
    }
    return true;
}

static int ci_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = lower_c(*a++), cb = lower_c(*b++);
        if (ca != cb) return (unsigned char)ca - (unsigned char)cb;
    }
    return (unsigned char)lower_c(*a) - (unsigned char)lower_c(*b);
}

static void parent_path(const char *path, char *out, size_t cap)
{
    snprintf(out, cap, "%s", path);
    size_t n = strlen(out);
    while (n > 1 && out[n - 1] == '/') out[--n] = '\0';
    char *slash = strrchr(out, '/');
    if (!slash) {
        snprintf(out, cap, "/");
    } else if (slash == out) {
        out[1] = '\0';
    } else {
        *slash = '\0';
    }
}

static bool path_is_dir(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return false;
    closedir(d);
    return true;
}

static void ui_opacity_load(void)
{
    g.ui_opacity = 128; /* default: 50% opacity */
    static const char *const paths[] = {
        "/sd/.gal_ui.cfg", "/mnt/epass-data/.gal_ui.cfg"
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        FILE *fp = fopen(paths[i], "rb");
        if (!fp) continue;
        unsigned char v = 0;
        bool ok = fread(&v, 1, 1, fp) == 1 && v > 0;
        fclose(fp);
        if (ok) {
            g.ui_opacity = v;
            printf("[gal] ui cfg read value=%u path=%s\n",
                   (unsigned)v, paths[i]);
            return;
        }
    }
}

static void ui_opacity_save(void)
{
    unsigned char v = g.ui_opacity;
    static const char *const paths[] = {
        "/sd/.gal_ui.cfg", "/mnt/epass-data/.gal_ui.cfg"
    };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (gal_fs_write(paths[i], &v, 1)) {
            printf("[gal] ui cfg write=1 value=%u path=%s\n",
                   (unsigned)v, paths[i]);
            return;
        }
    }
    printf("[gal] ui cfg write=0 value=%u\n", (unsigned)v);
}

static void ui_apply_opacity(void)
{
    if (g.g_panel) lv_obj_set_style_bg_opa(g.g_panel, g.ui_opacity, 0);
    if (g.g_choices) lv_obj_set_style_bg_opa(g.g_choices, g.ui_opacity, 0);
}

/* Our own full-coverage font lives next to app.epapp, outside the system
 * font package.  The launcher prefers it and falls back to the firmware's
 * shared registry only when the file is absent.  This does not modify or
 * replace any system font, and keeps app.epapp below the loader's 2 MB limit. */
#define GAL_OWN_FONT_PATH        "A:/sd/apps/gal_launcher/gal_font.otf"
#define GAL_OWN_FONT_PATH_ALT    "A:/mnt/epass-data/apps/gal_launcher/gal_font.otf"
#define GAL_OWN_FONT_PATH_LEGACY "A:/sd/epgal_fonts/SourceHanSansSC-Regular.otf"
#define GAL_OWN_FONT_SLOTS 8

static lv_font_t *s_own_fonts[GAL_OWN_FONT_SLOTS];
static int s_own_font_px[GAL_OWN_FONT_SLOTS];
static bool s_own_font_probed;
static bool s_own_font_ok;

static lv_font_t *own_font_create(int base_px)
{
    if (s_own_font_probed && !s_own_font_ok) return NULL;
    /* Call the firmware registry first so FreeType is initialized, and keep
     * its body font as the fallback for any glyph absent from our subset. */
    const lv_font_t *fallback = font_get(FONT_BODY, base_px);
    int scale = g.safe_w / 360;
    if (scale < 1) scale = 1;
    uint32_t px = (uint32_t)(base_px * scale);
    const char *paths[3] = { GAL_OWN_FONT_PATH, GAL_OWN_FONT_PATH_ALT,
                             GAL_OWN_FONT_PATH_LEGACY };
    lv_font_t *font = NULL;
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        font = lv_freetype_font_create(paths[i],
                                       LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                       px, LV_FREETYPE_FONT_STYLE_NORMAL);
        if (font) break;
    }
    s_own_font_probed = true;
    s_own_font_ok = font != NULL;
    if (!font) return NULL;
    /* Match font_registry's FONT_BODY line-height factor (110%). */
    font->line_height = (int32_t)((px * 110U) / 100U);
    font->fallback = fallback;
    return font;
}

static const lv_font_t *load_font(int base_px)
{
    for (int i = 0; i < GAL_OWN_FONT_SLOTS; i++) {
        if (s_own_font_px[i] == base_px) {
            if (s_own_fonts[i]) return s_own_fonts[i];
            break;
        }
        if (s_own_font_px[i] == 0) {
            s_own_font_px[i] = base_px;
            lv_font_t *font = own_font_create(base_px);
            if (font) {
                s_own_fonts[i] = font;
                return font;
            }
            break;
        }
    }
    return font_get(FONT_BODY, base_px);
}

static void own_font_cleanup(void)
{
    for (int i = 0; i < GAL_OWN_FONT_SLOTS; i++) {
        if (s_own_fonts[i]) {
            lv_freetype_font_delete(s_own_fonts[i]);
            s_own_fonts[i] = NULL;
        }
        s_own_font_px[i] = 0;
    }
    s_own_font_probed = false;
    s_own_font_ok = false;
}

static lv_font_t s_full_body;
static lv_font_t s_full_small;
static lv_font_t s_full_big;
static lv_font_t s_full_menu;

/*
 * drm_app_neo's font_registry tightens FreeType line_height to 110% for
 * compact single-line UI.  That saves vertical space but makes Chinese
 * glyph tops fall outside the short line box and get clipped by LVGL.
 * Recreate the natural full-height line box on a local copy and compensate
 * the multiline step with negative text_line_space (the same technique as
 * upstream hf_label_unclipped).  The app cannot call font_natural_metrics
 * because this firmware does not export it to .epapp modules.
 */
static int font_extra_for_top(const lv_font_t *f)
{
    static const uint32_t samples[] = {
        0x4E2DU, 0x6587U, 0x4E0AU, 0x4E0BU, 0x56FDU,
        0x9F99U, 0x6C38U, 0x0041U, 0x0067U
    };
    int need = 0;
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        lv_font_glyph_dsc_t gd;
        memset(&gd, 0, sizeof(gd));
        if (!lv_font_get_glyph_dsc(f, &gd, samples[i], 0U) || gd.box_h == 0U)
            continue;
        int top = (int)f->line_height - (int)f->base_line
                - (int)gd.ofs_y - (int)gd.box_h;
        if (top < 0 && -top > need) need = -top;
    }
    return need;
}

static const lv_font_t *font_make_full(const lv_font_t *compact,
                                       lv_font_t *storage, int *extra_out)
{
    int extra = font_extra_for_top(compact);
    *storage = *compact;
    storage->line_height += extra;
    *extra_out = extra;
    return storage;
}

static void label_use_full_font(lv_obj_t *label, const lv_font_t *font, int extra)
{
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_line_space(label, -extra, 0);
}

static lv_obj_t *make_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    if (font) lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    return l;
}

/* ------------------------------------------------------------------ */
/* image cache -> temporary files for LVGL decoders                    */
/* ------------------------------------------------------------------ */

static void gal_temp_unlink_lvgl(const char *lvgl_src)
{
    if (!lvgl_src || !lvgl_src[0]) return;
    if (!gal_vfs_is_plain(&g.vfs) &&
        lvgl_src[0] == 'A' && lvgl_src[1] == ':' &&
        strstr(lvgl_src, "/.galcache/") != NULL) {
        gal_fs_unlink(lvgl_src + 2);
    }
}

static void tempdir_cleanup(void)
{
    DIR *d = opendir(g.tempdir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char p[400];
        snprintf(p, sizeof(p), "%s/%s", g.tempdir, e->d_name);
        gal_fs_unlink(p);
    }
    closedir(d);
}

static void tempdir_pick(void)
{
    g.tempdir[0] = '\0';
    const char *base = path_is_dir("/sd") ? "/sd" : "/mnt/epass-data";
    snprintf(g.tempdir, sizeof(g.tempdir), "%s/.galcache", base);
    gal_fs_mkdir(g.tempdir);
    if (!path_is_dir(g.tempdir)) {
        /* second attempt with the other volume */
        base = path_is_dir("/mnt/epass-data") ? "/mnt/epass-data" : "/sd";
        snprintf(g.tempdir, sizeof(g.tempdir), "%s/.galcache", base);
        gal_fs_mkdir(g.tempdir);
    }
    tempdir_cleanup();
}

/* Extract image bytes from the archive into a temporary file and return an
 * LVGL path ("A:/sd/.galcache/..."). Returns false on any failure. */
static bool extract_image_to_temp(const char *storage, char *out, size_t cap)
{
    if (gal_vfs_is_plain(&g.vfs)) {
        char rel[512];
        if (!gal_vfs_plain_resolve(&g.vfs, storage, GAL_IMAGE_EXTS,
                                   GAL_IMAGE_EXT_COUNT, rel, sizeof(rel)))
            return false;
        int n = snprintf(out, cap, "A:%s/%s", g.vfs.dir, rel);
        return n > 0 && (size_t)n < cap;
    }
    char chosen[256] = "";
    xp3_archive_t *owner = NULL;
    const xp3_entry_t *e = gal_vfs_find_asset(&g.vfs, storage, GAL_IMAGE_EXTS,
                                              GAL_IMAGE_EXT_COUNT, chosen,
                                              sizeof(chosen), &owner);
    if (!e || !owner || xp3_entry_is_encrypted(e)) return false;
    if (e->orig_size == 0 || e->orig_size > 8U * 1024U * 1024U) return false;
    uint8_t *data = NULL;
    int64_t n = xp3_entry_read_alloc(owner, e, &data, 8U * 1024U * 1024U);
    if (n <= 0 || !data) { free(data); return false; }

    const char *dot = strrchr(chosen, '.');
    if (!dot || strlen(dot) > 6) dot = ".img";
    char tmp[400];
    snprintf(tmp, sizeof(tmp), "%s/img_%u%s", g.tempdir, ++g.temp_seq, dot);
    bool wrote = gal_fs_write(tmp, data, (size_t)n);
    free(data);
    if (!wrote) { gal_fs_unlink(tmp); return false; }
    snprintf(out, cap, "A:%s", tmp);
    return true;
}

static bool image_asset_exists(const char *storage)
{
    if (!storage || !storage[0]) return false;
    if (gal_vfs_is_plain(&g.vfs)) {
        char rel[512];
        return gal_vfs_plain_resolve(&g.vfs, storage, GAL_IMAGE_EXTS,
                                     GAL_IMAGE_EXT_COUNT, rel, sizeof(rel));
    }
    char chosen[256];
    xp3_archive_t *owner = NULL;
    return gal_vfs_find_asset(&g.vfs, storage, GAL_IMAGE_EXTS,
                              GAL_IMAGE_EXT_COUNT, chosen, sizeof(chosen),
                              &owner) != NULL;
}

/* ------------------------------------------------------------------ */
/* file browser                                                        */
/* ------------------------------------------------------------------ */

static int br_cmp(const void *pa, const void *pb)
{
    const br_entry_t *a = (const br_entry_t *)pa;
    const br_entry_t *b = (const br_entry_t *)pb;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    return ci_cmp(a->name, b->name);
}

static void browser_build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0b1016), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(0xf2f4f7), 0);
    g.br_row_count = 0;
    for (int i = 0; i < BR_MAX_ROWS; i++) {
        g.br_rows[i] = NULL;
        g.br_row_entry[i] = -1;
        g.br_row_selected[i] = false;
    }

    g.br_title = make_label(scr, g.font_big, 0x7fd4ff);
    lv_obj_set_pos(g.br_title, scaled(8), scaled(6));
    lv_obj_set_width(g.br_title, g.W - scaled(16));
    lv_label_set_long_mode(g.br_title, LV_LABEL_LONG_DOT);

    g.br_empty = make_label(scr, g.font_body, 0x9aa4b2);
    lv_label_set_text(g.br_empty, "此目录没有子文件夹或 .xp3 文件");
    lv_obj_align(g.br_empty, LV_ALIGN_TOP_MID, 0, g.H / 3);
    lv_obj_set_hidden(g.br_empty, true);

    g.br_hint = make_label(scr, g.font_small, 0xd0d6df);
    lv_obj_set_style_bg_color(g.br_hint, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g.br_hint, LV_OPA_50, 0);
    lv_obj_set_style_pad_all(g.br_hint, scaled(4), 0);
    lv_obj_set_width(g.br_hint, g.W);
    lv_obj_align(g.br_hint, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_label_set_text_fmt(g.br_hint,
                          "[1/2] 选择   [3] 打开   [4] 返回/退出   v%s",
                          GAL_LAUNCHER_VERSION);

    /* Reusable list rows: moving the cursor only changes text/highlight,
     * never deletes and recreates sixteen labels per key press. */
    int row_h = scaled(34);
    int top = scaled(40);
    for (int i = 0; i < BR_MAX_ROWS; i++) {
        lv_obj_t *lbl = make_label(scr, g.font_body, 0xe8edf3);
        lv_obj_set_pos(lbl, scaled(8), top + i * row_h);
        lv_obj_set_width(lbl, g.W - scaled(16));
        lv_obj_set_style_pad_all(lbl, scaled(4), 0);
        lv_obj_set_style_radius(lbl, scaled(4), 0);
        lv_obj_set_style_bg_color(lbl, lv_color_hex(0x1d4e78), 0);
        lv_obj_set_style_bg_opa(lbl, LV_OPA_TRANSP, 0);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        lv_obj_set_hidden(lbl, true);
        g.br_rows[i] = lbl;
    }
}

static void browser_render_list(void)
{
    lv_label_set_text_fmt(g.br_title, "gal启动器  %s", g.cwd);
    lv_obj_set_width(g.br_title, g.W - scaled(16));
    if (g.entry_count == 0) {
        lv_obj_set_hidden(g.br_empty, false);
        for (int i = 0; i < BR_MAX_ROWS; i++) {
            lv_obj_set_hidden(g.br_rows[i], true);
            g.br_row_entry[i] = -1;
            g.br_row_selected[i] = false;
        }
        g.br_row_count = 0;
        return;
    }
    lv_obj_set_hidden(g.br_empty, true);

    int row_h = scaled(34);
    int top = scaled(40);
    int bottom = scaled(36);
    int visible = (g.H - top - bottom) / row_h;
    if (visible < 1) visible = 1;
    if (visible > BR_MAX_ROWS) visible = BR_MAX_ROWS;
    int start = g.sel - visible / 2;
    if (start < 0) start = 0;
    if (start > g.entry_count - visible) start = g.entry_count - visible;
    if (start < 0) start = 0;

    int used = 0;
    for (int row = 0; row < visible && start + row < g.entry_count; row++) {
        int idx = start + row;
        const br_entry_t *e = &g.entries[idx];
        lv_obj_t *lbl = g.br_rows[row];
        if (g.br_row_entry[row] != idx) {
            const char *tag = e->is_dir ? (e->is_game ? "[GAME]" : "[DIR]")
                                        : "      ";
            lv_label_set_text_fmt(lbl, "%s %s", tag, e->name);
            lv_obj_set_hidden(lbl, false);
            g.br_row_entry[row] = idx;
        }
        bool selected = (idx == g.sel);
        if (g.br_row_selected[row] != selected) {
            lv_obj_set_style_bg_opa(lbl, selected ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            g.br_row_selected[row] = selected;
        }
        used = row + 1;
    }
    for (int row = used; row < BR_MAX_ROWS; row++) {
        lv_obj_set_hidden(g.br_rows[row], true);
        g.br_row_entry[row] = -1;
        g.br_row_selected[row] = false;
    }
    g.br_row_count = used;
}

static int browser_open_dir(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return -1;
    g.entry_count = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && g.entry_count < BR_MAX_ENTRIES) {
        if (e->d_name[0] == '.') continue;
        char full[800];
        if (strcmp(path, "/") == 0)
            snprintf(full, sizeof(full), "/%s", e->d_name);
        else
            snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        bool is_dir = (e->d_type == DT_DIR);
        if (!is_dir && (e->d_type == DT_UNKNOWN || e->d_type == 0))
            is_dir = path_is_dir(full);
        if (!is_dir && !launcher_ends_with_ci(e->d_name, ".xp3")) continue;
        br_entry_t *en = &g.entries[g.entry_count++];
        snprintf(en->name, sizeof(en->name), "%s", e->d_name);
        en->is_dir = is_dir;
        en->is_game = false;
        if (is_dir) {
            char marker[900];
            snprintf(marker, sizeof(marker), "%s/story.json", full);
            FILE *mf = fopen(marker, "rb");
            if (mf) {
                fclose(mf);
                en->is_game = true;
            }
        }
    }
    closedir(d);
    qsort(g.entries, (size_t)g.entry_count, sizeof(g.entries[0]), br_cmp);
    snprintf(g.cwd, sizeof(g.cwd), "%s", path);
    g.sel = 0;
    /* Directory changed: entry index alone is not a content identity. */
    for (int i = 0; i < BR_MAX_ROWS; i++) g.br_row_entry[i] = -1;
    browser_render_list();
    return 0;
}

/* ------------------------------------------------------------------ */
/* game screen                                                         */
/* ------------------------------------------------------------------ */

static void game_cleanup(void);
static void launch_game(const char *path);
static void render_menu(void);

static void game_build_ui(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(0xf2f4f7), 0);

    g.g_bg = lv_image_create(scr);
    lv_obj_set_pos(g.g_bg, 0, 0);
    lv_obj_set_size(g.g_bg, g.W, g.H);
    lv_image_set_inner_align(g.g_bg, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_set_hidden(g.g_bg, true);

    for (int i = 0; i < GAL_MAX_CHARAS; i++) {
        g.g_chara[i] = lv_image_create(scr);
        lv_image_set_inner_align(g.g_chara[i], LV_IMAGE_ALIGN_CONTAIN);
        lv_obj_set_hidden(g.g_chara[i], true);
    }

    g.g_choices = lv_obj_create(scr);
    lv_obj_remove_style_all(g.g_choices);
    lv_obj_set_scrollable(g.g_choices, false);
    lv_obj_set_style_bg_color(g.g_choices, lv_color_hex(0x0b1016), 0);
    /* Dialogue/choice panel opacity is user-selectable (default 50%). */
    lv_obj_set_style_bg_opa(g.g_choices, g.ui_opacity, 0);
    lv_obj_set_style_border_width(g.g_choices, 0, 0);
    lv_obj_set_style_radius(g.g_choices, scaled(8), 0);
    lv_obj_set_style_pad_all(g.g_choices, scaled(8), 0);
    lv_obj_set_style_pad_row(g.g_choices, scaled(4), 0);
    lv_obj_set_style_border_color(g.g_choices, lv_color_hex(0x7fd4ff), 0);
    lv_obj_set_style_border_width(g.g_choices, 1, 0);
    lv_obj_set_hidden(g.g_choices, true);
    for (int i = 0; i < GAL_MAX_CHOICES; i++) {
        g.g_choice_lbl[i] = make_label(g.g_choices, g.font_body_full, 0xe8edf3);
        lv_obj_set_style_text_line_space(g.g_choice_lbl[i],
                                         -g.font_body_extra, 0);
        lv_obj_set_width(g.g_choice_lbl[i], g.W * 7 / 10);
        lv_label_set_long_mode(g.g_choice_lbl[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_pad_all(g.g_choice_lbl[i], scaled(4), 0);
        lv_obj_set_style_radius(g.g_choice_lbl[i], scaled(4), 0);
        lv_obj_set_style_bg_opa(g.g_choice_lbl[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(g.g_choice_lbl[i], lv_color_hex(0x1d4e78), 0);
        lv_obj_set_hidden(g.g_choice_lbl[i], true);
    }

    g.g_panel = lv_obj_create(scr);
    lv_obj_remove_style_all(g.g_panel);
    lv_obj_set_scrollable(g.g_panel, false);
    lv_obj_set_style_bg_color(g.g_panel, lv_color_hex(0x0b1016), 0);
    lv_obj_set_style_bg_opa(g.g_panel, g.ui_opacity, 0);
    lv_obj_set_style_border_width(g.g_panel, 0, 0);
    lv_obj_set_style_radius(g.g_panel, scaled(8), 0);
    lv_obj_set_style_pad_all(g.g_panel, scaled(8), 0);
    lv_obj_set_width(g.g_panel, g.W - scaled(16));
    int ph = g.H * 42 / 100;
    lv_obj_set_height(g.g_panel, ph);
    lv_obj_align(g.g_panel, LV_ALIGN_BOTTOM_MID, 0, -scaled(8));
    lv_obj_set_hidden(g.g_panel, true);

    g.g_speaker = make_label(g.g_panel, g.font_body_full, 0x7fd4ff);
    lv_obj_set_style_text_line_space(g.g_speaker, -g.font_body_extra, 0);
    lv_obj_set_pos(g.g_speaker, 0, 0);
    lv_obj_set_width(g.g_speaker, g.W - scaled(32));
    lv_obj_set_style_pad_all(g.g_speaker, scaled(2), 0);
    lv_label_set_long_mode(g.g_speaker, LV_LABEL_LONG_DOT);

    g.g_msg = make_label(g.g_panel, g.font_body_full, 0xf2f4f7);
    lv_obj_set_style_text_line_space(g.g_msg, -g.font_body_extra, 0);
    lv_obj_set_pos(g.g_msg, 0, scaled(36));
    lv_obj_set_width(g.g_msg, g.W - scaled(32));
    lv_obj_set_style_pad_all(g.g_msg, scaled(4), 0);
    lv_obj_set_height(g.g_msg, ph - scaled(52));
    lv_label_set_long_mode(g.g_msg, LV_LABEL_LONG_WRAP);

    g.g_menu = lv_obj_create(scr);
    lv_obj_remove_style_all(g.g_menu);
    lv_obj_set_scrollable(g.g_menu, false);
    lv_obj_set_size(g.g_menu, g.W, g.H);
    lv_obj_set_pos(g.g_menu, 0, 0);
    lv_obj_set_style_bg_color(g.g_menu, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g.g_menu, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(g.g_menu, 0, 0);
    lv_obj_set_style_pad_all(g.g_menu, 0, 0);
    lv_obj_set_hidden(g.g_menu, true);
    g.g_menu_bg = lv_image_create(g.g_menu);
    lv_obj_set_pos(g.g_menu_bg, 0, 0);
    lv_obj_set_size(g.g_menu_bg, g.W, g.H);
    lv_image_set_inner_align(g.g_menu_bg, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_set_hidden(g.g_menu_bg, true);
    g.menu_bg_key[0] = '\0';
    g.menu_bg_src[0] = '\0';
    g.g_menu_title = make_label(g.g_menu, g.font_big_full, 0x7fd4ff);
    lv_obj_set_style_text_line_space(g.g_menu_title, -g.font_big_extra, 0);
    lv_obj_set_width(g.g_menu_title, g.W - scaled(24));
    lv_obj_set_style_text_align(g.g_menu_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(g.g_menu_title, LV_LABEL_LONG_DOT);
    lv_label_set_text(g.g_menu_title, "菜单");
    lv_obj_set_pos(g.g_menu_title, scaled(12), scaled(42));
    for (int i = 0; i < GAL_MENU_MAX_ITEMS; i++) {
        g.g_menu_lbl[i] = make_label(g.g_menu, g.font_body, 0xe8edf3);
        lv_obj_set_style_pad_all(g.g_menu_lbl[i], scaled(6), 0);
        lv_obj_set_style_bg_opa(g.g_menu_lbl[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(g.g_menu_lbl[i], lv_color_hex(0x1d4e78), 0);
        lv_obj_set_width(g.g_menu_lbl[i], g.W - scaled(48));
        lv_obj_set_pos(g.g_menu_lbl[i], scaled(24), scaled(94) + i * scaled(40));
        lv_label_set_long_mode(g.g_menu_lbl[i], LV_LABEL_LONG_DOT);
        lv_obj_set_hidden(g.g_menu_lbl[i], true);
    }
    g.g_menu_hint = make_label(g.g_menu, g.font_small_full, 0xd0d6df);
    lv_obj_set_style_text_line_space(g.g_menu_hint, -g.font_small_extra, 0);
    lv_obj_set_style_text_align(g.g_menu_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(g.g_menu_hint, g.W - scaled(24));
    lv_obj_set_pos(g.g_menu_hint, scaled(12), g.H - scaled(38));
    lv_label_set_text(g.g_menu_hint, "[1/2] 选择   [3] 确认   [4] 返回");

    for (int i = 0; i < GAL_TITLE_ITEMS; i++) {
        g.g_title_btn[i] = lv_image_create(scr);
        lv_image_set_inner_align(g.g_title_btn[i], LV_IMAGE_ALIGN_CONTAIN);
        lv_obj_set_hidden(g.g_title_btn[i], true);
        g.title_btn_src[i][0] = '\0';
        g.title_btn_path[i][0] = '\0';
    }
    g.title_btn_count = 0;
    g.title_btn_base[0] = '\0';
    g.after_btn_count = 0;

    g.bg_src[0] = '\0';
    g.bg_loaded = false;
    g.bg_seen = 0xFFFFFFFFu;
    g.bg_name[0] = '\0';
    for (int i = 0; i < GAL_MAX_CHARAS; i++) {
        g.chara_src[i][0] = '\0';
        g.chara_loaded[i] = false;
        g.chara_seen[i] = 0xFFFFFFFFu;
    }
    g.scene_w = 800;
    g.scene_h = 600;
    g.choice_sel = 0;
    g.ui_hidden = false;
    g.menu_page = GAL_MENU_NONE;
    g.submenu_parent = GAL_MENU_MAIN;
    g.menu_rendered_page = -1;
    g.menu_rendered_sel = -1;
    g.menu_note[0] = '\0';
    g.menu_sel = 0;
    g.save_page = 0;
    g.history_start = 0;
    g.auto_mode = false;
    g.skip_mode = false;
    g.auto_waiting = false;
    g.auto_deadline = 0;
    g.has_autosave = false;
    g.autosave_pending = false;
    g.title_art_count = 0;
    g.title_art_prefix[0] = '\0';
    g.autosave_last_ms = 0;
    g.save_dir[0] = '\0';
    g.entry_scenario[0] = '\0';
    g.main_scenario[0] = '\0';
}

static void update_bg_image(void)
{
    if (!g.eng_ready) return;
    if (g.bg_seen == g.eng.bg_serial && strcmp(g.bg_name, g.eng.bg) == 0) return;
    g.bg_seen = g.eng.bg_serial;
    snprintf(g.bg_name, sizeof(g.bg_name), "%s", g.eng.bg);

    if (g.bg_loaded && g.bg_src[0]) {
        lv_image_cache_drop(g.bg_src);
        gal_temp_unlink_lvgl(g.bg_src);
        lv_image_set_src(g.g_bg, "");
        g.bg_loaded = false;
    }
    lv_obj_set_hidden(g.g_bg, true);
    g.bg_src[0] = '\0';
    g.scene_w = 800;
    g.scene_h = 600;
    if (!g.eng.bg[0]) return;

    char src[336];
    if (!extract_image_to_temp(g.eng.bg, src, sizeof(src))) return;
    lv_image_header_t hdr;
    if (lv_image_decoder_get_info(src, &hdr) != LV_RESULT_OK) {
        gal_temp_unlink_lvgl(src);
        return;
    }
    lv_image_set_src(g.g_bg, src);
    lv_obj_set_hidden(g.g_bg, false);
    lv_obj_set_size(g.g_bg, g.W, g.H);
    lv_obj_set_pos(g.g_bg, 0, 0);
    lv_image_set_inner_align(g.g_bg, LV_IMAGE_ALIGN_CONTAIN);
    snprintf(g.bg_src, sizeof(g.bg_src), "%s", src);
    g.bg_loaded = true;
    g.scene_w = (int)hdr.w > 0 ? (int)hdr.w : 800;
    g.scene_h = (int)hdr.h > 0 ? (int)hdr.h : 600;
}

static void update_chara_images(void)
{
    if (!g.eng_ready) return;
    for (int i = 0; i < GAL_MAX_CHARAS; i++) {
        gal_chara_t *c = &g.eng.charas[i];
        lv_obj_t *img = g.g_chara[i];
        if (!c->used || !c->visible || !c->storage[0]) {
            lv_obj_set_hidden(img, true);
            if (g.chara_loaded[i] && g.chara_src[i][0]) {
                lv_image_cache_drop(g.chara_src[i]);
                gal_temp_unlink_lvgl(g.chara_src[i]);
                lv_image_set_src(img, "");
            }
            g.chara_loaded[i] = false;
            g.chara_src[i][0] = '\0';
            g.chara_seen[i] = c->serial;
            continue;
        }
        if (!g.chara_loaded[i] || g.chara_seen[i] != c->serial) {
            g.chara_seen[i] = c->serial;
            char src[336];
            if (!extract_image_to_temp(c->storage, src, sizeof(src))) {
                if (g.chara_loaded[i] && g.chara_src[i][0]) {
                    lv_image_cache_drop(g.chara_src[i]);
                    gal_temp_unlink_lvgl(g.chara_src[i]);
                    lv_image_set_src(img, "");
                }
                lv_obj_set_hidden(img, true);
                g.chara_loaded[i] = false;
                g.chara_src[i][0] = '\0';
                continue;
            }
            lv_image_header_t hdr;
            if (lv_image_decoder_get_info(src, &hdr) != LV_RESULT_OK) {
                gal_temp_unlink_lvgl(src);
                if (g.chara_loaded[i] && g.chara_src[i][0]) {
                    lv_image_cache_drop(g.chara_src[i]);
                    gal_temp_unlink_lvgl(g.chara_src[i]);
                    lv_image_set_src(img, "");
                }
                lv_obj_set_hidden(img, true);
                g.chara_loaded[i] = false;
                g.chara_src[i][0] = '\0';
                continue;
            }
            if (g.chara_loaded[i] && g.chara_src[i][0]) {
                lv_image_cache_drop(g.chara_src[i]);
                gal_temp_unlink_lvgl(g.chara_src[i]);
            }
            lv_image_set_src(img, src);
            lv_obj_set_hidden(img, false);
            g.chara_w[i] = (int)hdr.w;
            g.chara_h[i] = (int)hdr.h;
            snprintf(g.chara_src[i], sizeof(g.chara_src[i]), "%s", src);
            g.chara_loaded[i] = true;
        }
        if (!g.chara_loaded[i] || g.chara_w[i] <= 0 || g.chara_h[i] <= 0) continue;

        int sw = g.scene_w > 0 ? g.scene_w : 800;
        int sh = g.scene_h > 0 ? g.scene_h : 600;
        /* contain-fit scale as rational: target = native * min(W/sw, H/sh) */
        int s_num, s_den;
        if ((long long)g.W * sh <= (long long)g.H * sw) {
            s_num = g.W; s_den = sw;
        } else {
            s_num = g.H; s_den = sh;
        }
        int disp_w = (int)((long long)sw * s_num / s_den);
        int disp_h = (int)((long long)sh * s_num / s_den);
        int off_x = (g.W - disp_w) / 2;
        int off_y = (g.H - disp_h) / 2;
        /* -1 is the engine's "unspecified" sentinel.  Other negative values
           are real coordinates used by edge-clipped sprites (imported
           chapters compute them from the original 1280x720 projection). */
        int cx = c->x == -1 ? (sw - g.chara_w[i]) / 2 : c->x;
        int cy = c->y == -1 ? (sh - g.chara_h[i]) : c->y;
        int tw = (int)((long long)g.chara_w[i] * s_num / s_den);
        int th = (int)((long long)g.chara_h[i] * s_num / s_den);
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
        int px = off_x + (int)((long long)cx * s_num / s_den);
        int py = off_y + (int)((long long)cy * s_num / s_den);
        lv_obj_set_size(img, tw, th);
        lv_obj_set_pos(img, px, py);
        lv_obj_set_hidden(img, false);
    }
}

static void render_choices(void)
{
    int count = g.eng.choice_count;
    if (count > GAL_MAX_CHOICES) count = GAL_MAX_CHOICES;
    int row_h = scaled(42);
    int pad = scaled(8);
    int pw = g.W * 86 / 100;
    int ph = count * row_h + pad * 2;
    lv_obj_set_size(g.g_choices, pw, ph);
    lv_obj_align(g.g_choices, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_pad_all(g.g_choices, pad, 0);
    lv_obj_set_style_pad_row(g.g_choices, scaled(4), 0);
    for (int i = 0; i < GAL_MAX_CHOICES; i++) {
        if (i < count) {
            lv_obj_set_hidden(g.g_choice_lbl[i], false);
            /* No layout on this container: position every row explicitly. */
            lv_obj_set_pos(g.g_choice_lbl[i], 0, i * row_h);
            lv_obj_set_height(g.g_choice_lbl[i], row_h - scaled(4));
            lv_obj_set_width(g.g_choice_lbl[i], pw - pad * 2 - scaled(8));
            lv_obj_set_style_bg_opa(g.g_choice_lbl[i],
                                    i == g.choice_sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            lv_label_set_text_fmt(g.g_choice_lbl[i], "%s%s",
                                  i == g.choice_sel ? "> " : "  ",
                                  g.eng.choices[i].text);
        } else {
            lv_obj_set_hidden(g.g_choice_lbl[i], true);
        }
    }
}

static void render_panel(void)
{
    bool choices = (g.eng.state == GAL_ST_WAIT_CHOICE && g.eng.choice_count > 0);
    if (g.ui_hidden) {
        if (choices) {
            /* Never hide a choice prompt: KEY1/2 are needed to select it. */
            g.ui_hidden = false;
        } else {
            lv_obj_set_hidden(g.g_choices, true);
            lv_obj_set_hidden(g.g_panel, true);
            return;
        }
    }
    if (choices) {
        lv_obj_set_hidden(g.g_panel, true);
        lv_obj_set_hidden(g.g_choices, false);
        render_choices();
    } else {
        lv_obj_set_hidden(g.g_choices, true);
        const char *msg = g.eng.msg;
        if (g.eng.state == GAL_ST_ERROR && g.eng.error[0]) msg = g.eng.error;
        if (g.eng.state == GAL_ST_DONE && !msg[0]) msg = "(完)";
        if (msg[0] || g.eng.speaker[0]) {
            lv_obj_set_hidden(g.g_panel, false);
            if (g.eng.speaker[0]) {
                lv_obj_set_hidden(g.g_speaker, false);
                lv_label_set_text(g.g_speaker, g.eng.speaker);
                lv_obj_set_pos(g.g_msg, 0, scaled(36));
            } else {
                lv_obj_set_hidden(g.g_speaker, true);
                lv_obj_set_pos(g.g_msg, 0, 0);
            }
            lv_label_set_text(g.g_msg, msg);
        } else {
            lv_obj_set_hidden(g.g_panel, true);
        }
    }
}

static void render_game(void)
{
    if (g.mode != 1) return;
    if (!g.eng_ready) {
        lv_obj_set_hidden(g.g_choices, true);
        lv_obj_set_hidden(g.g_panel, false);
        lv_obj_set_hidden(g.g_speaker, true);
        lv_label_set_text(g.g_msg, g.fatal[0] ? g.fatal : "打开失败");
        lv_obj_set_pos(g.g_msg, 0, 0);
        return;
    }
    update_bg_image();
    update_chara_images();
    render_panel();
    /* Menu overlays and opacity changes can leave a stale full-screen area on
       the single framebuffer.  Force the whole scene to be committed. */
    lv_obj_invalidate(lv_screen_active());
}

/* Force update_bg_image/update_chara_images to decode and show the current
 * scene again.  Used after closing the opaque menu so a background/character
 * that was lost while the menu was open cannot remain black. */
static void game_force_scene_reload(void)
{
    g.bg_seen = 0xFFFFFFFFu;
    g.bg_name[0] = '\0';
    for (int i = 0; i < GAL_MAX_CHARAS; i++)
        g.chara_seen[i] = 0xFFFFFFFFu;
}

/* Closing the menu only hides its opaque overlay.  The scene underneath is
   still decoded/visible; invalidating it avoids a black frame without
   re-reading the background and every standing sprite from storage. */
static void game_resume_from_menu(void)
{
    g.menu_page = GAL_MENU_NONE;
    g.auto_waiting = false;
    g.menu_note[0] = '\0';
    render_menu();
    if (g.eng_ready) render_game();
    lv_obj_invalidate(lv_screen_active());
}

/* ------------------------------------------------------------------ */
/* save slots, history and in-game menu                                */
/* ------------------------------------------------------------------ */

static uint32_t save_crc(const void *data, size_t len)
{
    const unsigned char *p = (const unsigned char *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

/* Save/load runs in the LVGL UI callback.  Keep the header, path buffers and
   flattening scratch out of its stack frame; the UI is single-threaded here. */
static gal_save_header_t s_save_header;
static char s_save_path[600];
static char s_auto_path[600];
static char s_legacy_dir[520];
static char s_legacy_path[600];
static gal_save_header_t s_auto_best_header;
static char s_preview_flat[512];

static uint32_t save_header_crc(gal_save_header_t *h)
{
    uint32_t stored = h->checksum;
    h->checksum = 0;
    uint32_t crc = save_crc(h, sizeof(*h));
    h->checksum = stored;
    return crc;
}

static bool save_header_valid(gal_save_header_t *h)
{
    uint32_t stored = h->checksum;
    return save_header_crc(h) == stored;
}

static bool save_belongs_to_current_game(const char *game)
{
    if (!game || !game[0]) return true;
    if (strcmp(game, g.vfs.dir) == 0) return true;
    return g.vfs.title[0] && strcmp(game, g.vfs.title) == 0;
}

static bool read_save_header(const char *path, gal_save_header_t *h)
{
    size_t n = 0;
    if (!path || !path[0] || !h) return false;
    if (!gal_fs_read_at(path, 0, h, sizeof(*h), &n) || n != sizeof(*h))
        return false;
    if (memcmp(h->magic, GAL_SAVE_MAGIC, 8) != 0 ||
        h->version != GAL_SAVE_VERSION || !save_header_valid(h))
        return false;
    h->game[sizeof(h->game) - 1] = '\0';
    h->scenario[sizeof(h->scenario) - 1] = '\0';
    h->speaker[sizeof(h->speaker) - 1] = '\0';
    h->preview[sizeof(h->preview) - 1] = '\0';
    if (!h->scenario[0]) return false;
    if (!save_belongs_to_current_game(h->game)) return false;
    return true;
}

static void preview_truncate(char *s, size_t cap)
{
    if (!s || cap == 0) return;
    size_t n = strlen(s);
    if (n < cap) return;
    n = cap - 1;
    while (n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u) n--;
    s[n] = '\0';
}

static void make_save_preview(char *out, size_t cap)
{
    char *flat = s_preview_flat;
    flat[0] = '\0';
    if (g.eng.speaker[0])
        snprintf(flat, sizeof(s_preview_flat), "%s：%s", g.eng.speaker,
                 g.eng.msg[0] ? g.eng.msg : "(无文本)");
    else
        snprintf(flat, sizeof(s_preview_flat), "%s",
                 g.eng.msg[0] ? g.eng.msg : "(无文本)");
    for (char *p = flat; *p; p++) {
        if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' ';
    }
    preview_truncate(flat, cap);
    snprintf(out, cap, "%s", flat);
}

static void slot_path(int slot, char *out, size_t cap)
{
    snprintf(out, cap, "%s/slot%d.sav", g.save_dir, slot + 1);
}

static bool auto_save_path(char *out, size_t cap)
{
    if (!g.save_dir[0] || !out || cap == 0) return false;
    int n = snprintf(out, cap, "%s/auto.sav", g.save_dir);
    return n > 0 && (size_t)n < cap;
}

static void save_dir_setup(void)
{
    g.save_dir[0] = '\0';
    if (!g.vfs.dir[0] || strcmp(g.vfs.dir, ".") == 0) return;
    if (snprintf(g.save_dir, sizeof(g.save_dir), "%s", g.vfs.dir) >=
        (int)sizeof(g.save_dir)) {
        g.save_dir[0] = '\0';
        return;
    }
}

static bool save_file_present(const char *path)
{
    size_t n = 0;
    return gal_fs_read_at(path, 0, &s_save_header, sizeof(s_save_header), &n) &&
           n > 0;
}

static void copy_legacy_save(const char *old_path, const char *new_path)
{
    if (!old_path || !new_path || save_file_present(new_path)) return;
    if (!read_save_header(old_path, &s_save_header)) return;
    if (gal_fs_write(new_path, &s_save_header, sizeof(s_save_header)))
        printf("[gal] save migrated: %s\n", new_path);
}

static void migrate_legacy_saves(void)
{
    if (!g.save_dir[0]) return;
    /* Once a root auto.sav exists the game has already been used after the
       upgrade; avoid opening legacy paths on every launch. */
    if (auto_save_path(s_auto_path, sizeof(s_auto_path)) &&
        save_file_present(s_auto_path))
        return;
    if (snprintf(s_legacy_dir, sizeof(s_legacy_dir), "%s/.gal_save",
                 g.save_dir) >= (int)sizeof(s_legacy_dir))
        return;
    for (int i = 0; i < GAL_SAVE_SLOTS; i++) {
        snprintf(s_legacy_path, sizeof(s_legacy_path), "%s/slot%d.sav",
                 s_legacy_dir, i + 1);
        slot_path(i, s_save_path, sizeof(s_save_path));
        copy_legacy_save(s_legacy_path, s_save_path);
    }
    snprintf(s_legacy_path, sizeof(s_legacy_path), "%s/auto.sav",
             s_legacy_dir);
    if (auto_save_path(s_auto_path, sizeof(s_auto_path)))
        copy_legacy_save(s_legacy_path, s_auto_path);
}

static int save_page_count(void)
{
    return GAL_SAVE_PAGES;
}

/* Only the five visible headers are read from storage.  Flipping a page
   refreshes that page instead of opening all 50 files on every visit. */
static void save_slots_refresh_page(int page)
{
    if (page < 0 || page >= save_page_count()) return;
    int first = page * GAL_SAVE_PAGE_SLOTS;
    int last = first + GAL_SAVE_PAGE_SLOTS;
    if (last > GAL_SAVE_SLOTS) last = GAL_SAVE_SLOTS;
    for (int i = first; i < last; i++) {
        g.slots[i].exists = false;
        g.slots[i].preview[0] = '\0';
        if (!g.save_dir[0]) continue;
        slot_path(i, s_save_path, sizeof(s_save_path));
        if (!read_save_header(s_save_path, &s_save_header)) continue;
        g.slots[i].exists = true;
        snprintf(g.slots[i].preview, sizeof(g.slots[i].preview), "%s",
                 s_save_header.preview);
    }
}

static bool build_save_header(void)
{
    if (!g.eng_ready || !g.save_dir[0] ||
        gal_engine_state(&g.eng) != GAL_ST_WAIT_CLICK)
        return false;
    gal_save_header_t *h = &s_save_header;
    memset(h, 0, sizeof(*h));
    memcpy(h->magic, GAL_SAVE_MAGIC, 8);
    h->version = GAL_SAVE_VERSION;
    h->page_index = gal_engine_page_index(&g.eng);
    snprintf(h->game, sizeof(h->game), "%s", g.vfs.dir);
    snprintf(h->scenario, sizeof(h->scenario), "%s",
             g.entry_scenario[0] ? g.entry_scenario
                                 : gal_engine_current_scenario(&g.eng));
    snprintf(h->speaker, sizeof(h->speaker), "%s", g.eng.speaker);
    make_save_preview(h->preview, sizeof(h->preview));
    h->checksum = save_header_crc(h);
    return true;
}

static bool save_auto_silent(void)
{
    if (!g.eng_ready || !g.save_dir[0] ||
        gal_engine_state(&g.eng) != GAL_ST_WAIT_CLICK)
        return false;
    if (!auto_save_path(s_auto_path, sizeof(s_auto_path))) return false;
    if (!build_save_header()) return false;
    gal_save_header_t *h = &s_save_header;
    printf("[gal] autosave begin page=%lu size=%lu\n",
           (unsigned long)h->page_index, (unsigned long)sizeof(*h));
    bool ok = gal_fs_write(s_auto_path, h, sizeof(*h));
    if (ok) {
        g.has_autosave = true;
        g.autosave_last_ms = gal_now();
    }
    printf("[gal] autosave page=%lu write=%d\n",
           (unsigned long)h->page_index, ok ? 1 : 0);
    return ok;
}

static void autosave_refresh(void)
{
    g.has_autosave = false;
    if (!auto_save_path(s_auto_path, sizeof(s_auto_path))) return;
    if (read_save_header(s_auto_path, &s_save_header)) {
        g.has_autosave = true;
        return;
    }
    /* First run after upgrading: pick the furthest manual bookmark, so the
       title Continue option is useful even before the next page is saved.
       (Do not add a filesystem stat dependency: the stock epapp export table
       does not expose f_stat.) */
    int best = -1;
    uint32_t best_page = 0;
    for (int i = 0; i < GAL_SAVE_SLOTS; i++) {
        slot_path(i, s_save_path, sizeof(s_save_path));
        if (!read_save_header(s_save_path, &s_save_header)) continue;
        if (best < 0 || s_save_header.page_index >= best_page) {
            best = i;
            best_page = s_save_header.page_index;
            s_auto_best_header = s_save_header;
        }
    }
    if (best >= 0 &&
        gal_fs_write(s_auto_path, &s_auto_best_header,
                     sizeof(s_auto_best_header))) {
        g.has_autosave = true;
        printf("[gal] continue migrated slot=%d\n", best + 1);
    }
}

static bool save_to_slot(int slot)
{
    if (!g.eng_ready || slot < 0 || slot >= GAL_SAVE_SLOTS || !g.save_dir[0]) {
        snprintf(g.menu_note, sizeof(g.menu_note), "当前存储不可写");
        return false;
    }
    if (gal_engine_state(&g.eng) != GAL_ST_WAIT_CLICK) {
        snprintf(g.menu_note, sizeof(g.menu_note), "当前页面暂不支持简化存档");
        return false;
    }
    if (!build_save_header()) {
        snprintf(g.menu_note, sizeof(g.menu_note), "当前页面暂不支持简化存档");
        return false;
    }
    gal_save_header_t *h = &s_save_header;

    slot_path(slot, s_save_path, sizeof(s_save_path));
    printf("[gal] save begin slot=%d page=%lu size=%lu\n", slot + 1,
           (unsigned long)h->page_index, (unsigned long)sizeof(*h));
    bool ok = gal_fs_write(s_save_path, h, sizeof(*h));
    printf("[gal] save write=%d\n", ok ? 1 : 0);
    if (ok) {
        g.slots[slot].exists = true;
        snprintf(g.slots[slot].preview, sizeof(g.slots[slot].preview), "%s",
                 h->preview);
        g.autosave_pending = false;
        snprintf(g.menu_note, sizeof(g.menu_note), "已保存到存档 %d", slot + 1);
    } else {
        snprintf(g.menu_note, sizeof(g.menu_note), "保存失败：无法创建存档");
    }
    return ok;
}

static bool replay_bookmark(const char *scenario, uint32_t target_page,
                            char *err, size_t err_cap)
{
    if (err && err_cap) err[0] = '\0';
    gal_engine_t *tmp = (gal_engine_t *)calloc(1, sizeof(*tmp));
    if (!tmp) {
        if (err && err_cap) snprintf(err, err_cap, "out of memory");
        return false;
    }
    char init_err[160] = "";
    if (gal_engine_init(tmp, &g.vfs, scenario, init_err, sizeof(init_err)) != 0 ||
        tmp->state == GAL_ST_ERROR) {
        if (err && err_cap) snprintf(err, err_cap, "%s",
                                     init_err[0] ? init_err : "cannot load scenario");
        gal_engine_destroy(tmp);
        free(tmp);
        return false;
    }
    int guard = 0;
    while (gal_engine_page_index(tmp) < target_page) {
        gal_state_t st = gal_engine_state(tmp);
        if (st == GAL_ST_WAIT_TIMER) {
            uint32_t remain = tmp->wait_until_ms - tmp->clock_ms;
            gal_engine_tick(tmp, tmp->clock_ms + remain);
        } else if (st == GAL_ST_WAIT_CLICK) {
            if (gal_engine_advance(tmp) != 0 || tmp->state == GAL_ST_ERROR) {
                if (err && err_cap) snprintf(err, err_cap, "%s",
                                             tmp->error[0] ? tmp->error : "replay failed");
                gal_engine_destroy(tmp);
                free(tmp);
                return false;
            }
        } else if (st == GAL_ST_WAIT_CHOICE) {
            if (err && err_cap)
                snprintf(err, err_cap, "选项分支页暂不支持简化读档");
            gal_engine_destroy(tmp);
            free(tmp);
            return false;
        } else {
            break;
        }
        if (++guard > 200000) {
            if (err && err_cap) snprintf(err, err_cap, "replay limit exceeded");
            gal_engine_destroy(tmp);
            free(tmp);
            return false;
        }
    }
    if (gal_engine_page_index(tmp) != target_page ||
        gal_engine_state(tmp) != GAL_ST_WAIT_CLICK) {
        if (err && err_cap) snprintf(err, err_cap, "存档位置无法重放");
        gal_engine_destroy(tmp);
        free(tmp);
        return false;
    }
    gal_engine_destroy(&g.eng);
    g.eng = *tmp;
    free(tmp);
    return true;
}

static bool load_from_save_path(const char *path, int slot, bool is_auto)
{
    if (!g.eng_ready || !g.save_dir[0] || !path || !path[0]) {
        snprintf(g.menu_note, sizeof(g.menu_note), "当前无法读取存档");
        return false;
    }
    if (is_auto) printf("[gal] load begin autosave\n");
    else printf("[gal] load begin slot=%d\n", slot + 1);
    size_t hn = 0;
    gal_save_header_t *h = &s_save_header;
    if (!gal_fs_read_at(path, 0, h, sizeof(*h), &hn)) {
        snprintf(g.menu_note, sizeof(g.menu_note), "%s",
                 is_auto ? "自动存档不可用" : "当前无法读取存档");
        if (!is_auto)
            snprintf(g.menu_note, sizeof(g.menu_note), "存档 %d 为空", slot + 1);
        return false;
    }
    if (hn != sizeof(*h) || memcmp(h->magic, GAL_SAVE_MAGIC, 8) != 0 ||
        h->version != GAL_SAVE_VERSION || !save_header_valid(h)) {
        snprintf(g.menu_note, sizeof(g.menu_note), "%s",
                 is_auto ? "自动存档不兼容或已损坏" : "存档不兼容或已损坏");
        return false;
    }
    h->game[sizeof(h->game) - 1] = '\0';
    h->scenario[sizeof(h->scenario) - 1] = '\0';
    h->speaker[sizeof(h->speaker) - 1] = '\0';
    h->preview[sizeof(h->preview) - 1] = '\0';
    if (!save_belongs_to_current_game(h->game)) {
        snprintf(g.menu_note, sizeof(g.menu_note), "该存档属于其他游戏");
        return false;
    }
    if (!h->scenario[0]) {
        snprintf(g.menu_note, sizeof(g.menu_note), "存档缺少章节信息");
        return false;
    }

    char scenario[GAL_STORAGE_MAX];
    snprintf(scenario, sizeof(scenario), "%s", h->scenario);
    if (is_auto)
        printf("[gal] load autosave page=%lu size=%lu replay=1\n",
               (unsigned long)h->page_index, (unsigned long)sizeof(*h));
    else
        printf("[gal] load slot %d page=%lu size=%lu replay=1\n", slot + 1,
               (unsigned long)h->page_index, (unsigned long)sizeof(*h));
    char err[160] = "";
    bool ok = replay_bookmark(scenario, h->page_index, err, sizeof(err));
    if (!ok) {
        snprintf(g.menu_note, sizeof(g.menu_note), "%s",
                 err[0] ? err : "读取存档失败");
        printf("[gal] load replay failed: %s\n", err[0] ? err : "unknown");
        return false;
    }

    g.choice_sel = 0;
    g.auto_mode = false;
    g.skip_mode = false;
    g.auto_waiting = false;
    g.autosave_pending = !is_auto;
    if (is_auto) g.has_autosave = true;
    g.bg_seen = 0xFFFFFFFFu;
    for (int i = 0; i < GAL_MAX_CHARAS; i++) g.chara_seen[i] = 0xFFFFFFFFu;
    g.menu_page = GAL_MENU_NONE;
    g.menu_note[0] = '\0';
    render_menu();
    render_game();
    return true;
}

static bool load_from_slot(int slot)
{
    if (!g.eng_ready || slot < 0 || slot >= GAL_SAVE_SLOTS || !g.save_dir[0]) {
        snprintf(g.menu_note, sizeof(g.menu_note), "当前无法读取存档");
        return false;
    }
    slot_path(slot, s_save_path, sizeof(s_save_path));
    return load_from_save_path(s_save_path, slot, false);
}

static bool load_from_auto_save(void)
{
    if (!g.eng_ready || !auto_save_path(s_auto_path, sizeof(s_auto_path))) {
        snprintf(g.menu_note, sizeof(g.menu_note), "当前无法读取自动存档");
        return false;
    }
    return load_from_save_path(s_auto_path, -1, true);
}

static void history_clamp_start(void)
{
    int count = g.eng_ready ? g.eng.history_count : 0;
    int visible = history_visible();
    int max_start = count > visible ? count - visible : 0;
    if (g.history_start < 0) g.history_start = 0;
    if (g.history_start > max_start) g.history_start = max_start;
}

static void menu_open_page(gal_menu_page_t page)
{
    g.menu_page = page;
    g.menu_sel = 0;
    g.menu_note[0] = '\0';
    g.auto_waiting = false;
    if (page == GAL_MENU_SAVE || page == GAL_MENU_LOAD) {
        g.save_page = 0;
        save_slots_refresh_page(g.save_page);
    }
    if (page == GAL_MENU_HISTORY) {
        int count = g.eng_ready ? g.eng.history_count : 0;
        int visible = history_visible();
        g.history_start = count > visible ? count - visible : 0;
    }
    render_menu();
}

static void menu_bg_hide(void)
{
    if (g.g_menu_bg) lv_obj_set_hidden(g.g_menu_bg, true);
}

static bool menu_bg_show(const char *key)
{
    if (!g.g_menu_bg || !key || !key[0]) return false;
    if (strcmp(g.menu_bg_key, key) != 0) {
        char src[336];
        if (!extract_image_to_temp(key, src, sizeof(src))) {
            if (g.menu_bg_src[0]) {
                lv_image_cache_drop(g.menu_bg_src);
                gal_temp_unlink_lvgl(g.menu_bg_src);
                g.menu_bg_src[0] = '\0';
            }
            lv_image_set_src(g.g_menu_bg, "");
            menu_bg_hide();
            g.menu_bg_key[0] = '\0';
            return false;
        }
        if (g.menu_bg_src[0]) {
            lv_image_cache_drop(g.menu_bg_src);
            gal_temp_unlink_lvgl(g.menu_bg_src);
            g.menu_bg_src[0] = '\0';
        }
        lv_image_set_src(g.g_menu_bg, src);
        snprintf(g.menu_bg_src, sizeof(g.menu_bg_src), "%s", src);
        snprintf(g.menu_bg_key, sizeof(g.menu_bg_key), "%s", key);
    }
    lv_obj_set_hidden(g.g_menu_bg, false);
    return true;
}

static void menu_row_reset(int i)
{
    lv_obj_t *l = g.g_menu_lbl[i];
    label_use_full_font(l, g.font_menu_full, g.font_menu_extra);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_style_pad_all(l, g.landscape ? scaled(2) : scaled(4), 0);
    lv_obj_set_pos(l, scaled(24),
                   (g.landscape ? scaled(48) : scaled(94)) +
                   i * (g.landscape ? scaled(34) : scaled(40)));
    lv_obj_set_size(l, g.W - scaled(48),
                    g.landscape ? scaled(34) : scaled(36));
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_style_bg_opa(l, LV_OPA_TRANSP, 0);
    lv_obj_set_hidden(l, true);
}

static uint32_t menu_text_hash_calc(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

static void menu_text_set(lv_obj_t *label, uint32_t *cache, const char *text)
{
    uint32_t h = menu_text_hash_calc(text);
    if (*cache == h) return;
    lv_label_set_text(label, text);
    *cache = h;
}

/*
 * Only touch the old and new selected rows.  Re-setting the opacity of all
 * eight rows on every cursor move invalidates most of a 640x360 screen.
 */
static void menu_selection_apply(int count)
{
    if (g.menu_rendered_sel == g.menu_sel) return;
    if (g.menu_rendered_sel >= 0 && g.menu_rendered_sel < count) {
        lv_obj_set_style_bg_opa(g.g_menu_lbl[g.menu_rendered_sel],
                                LV_OPA_TRANSP, 0);
    }
    if (g.menu_sel >= 0 && g.menu_sel < count) {
        lv_obj_set_style_bg_opa(g.g_menu_lbl[g.menu_sel], LV_OPA_COVER, 0);
    }
    g.menu_rendered_sel = g.menu_sel;
}

static bool title_shows_continue(void)
{
    return g.has_autosave && g.title_art_count != 4;
}

typedef enum {
    GAL_TITLE_ACT_CONTINUE = 0,
    GAL_TITLE_ACT_START,
    GAL_TITLE_ACT_LOAD,
    GAL_TITLE_ACT_GALLERY,
    GAL_TITLE_ACT_AFTER,
    GAL_TITLE_ACT_SETTINGS,
    GAL_TITLE_ACT_EXIT
} gal_title_action_t;

static int title_action_count(void)
{
    if (g.title_btn_count >= 4) return g.title_btn_count;
    return title_shows_continue() ? GAL_TITLE_ART_ITEMS : 4;
}

static int title_action_at(int index)
{
    static const int legacy5[] = {
        GAL_TITLE_ACT_CONTINUE, GAL_TITLE_ACT_START, GAL_TITLE_ACT_LOAD,
        GAL_TITLE_ACT_SETTINGS, GAL_TITLE_ACT_EXIT
    };
    static const int legacy4[] = {
        GAL_TITLE_ACT_START, GAL_TITLE_ACT_LOAD, GAL_TITLE_ACT_SETTINGS,
        GAL_TITLE_ACT_EXIT
    };
    static const int full7[] = {
        GAL_TITLE_ACT_START, GAL_TITLE_ACT_LOAD, GAL_TITLE_ACT_CONTINUE,
        GAL_TITLE_ACT_GALLERY, GAL_TITLE_ACT_AFTER, GAL_TITLE_ACT_SETTINGS,
        GAL_TITLE_ACT_EXIT
    };
    static const int nosave6[] = {
        GAL_TITLE_ACT_START, GAL_TITLE_ACT_LOAD, GAL_TITLE_ACT_GALLERY,
        GAL_TITLE_ACT_AFTER, GAL_TITLE_ACT_SETTINGS, GAL_TITLE_ACT_EXIT
    };
    static const int full8[] = {
        GAL_TITLE_ACT_START, GAL_TITLE_ACT_START, GAL_TITLE_ACT_LOAD,
        GAL_TITLE_ACT_CONTINUE, GAL_TITLE_ACT_GALLERY, GAL_TITLE_ACT_AFTER,
        GAL_TITLE_ACT_SETTINGS, GAL_TITLE_ACT_EXIT
    };
    int count = g.title_btn_count;
    if (count == 8 && index >= 0 && index < 8) return full8[index];
    if (count == 7 && index >= 0 && index < 7) return full7[index];
    if (count == 6 && index >= 0 && index < 6) return nosave6[index];
    if (count == 5 && index >= 0 && index < 5) return legacy5[index];
    if (count == 4 && index >= 0 && index < 4) return legacy4[index];
    const int *table = title_shows_continue() ? legacy5 : legacy4;
    int fallback_count = title_shows_continue() ? 5 : 4;
    if (index < 0 || index >= fallback_count) return GAL_TITLE_ACT_EXIT;
    return table[index];
}

static int title_item_count(void)
{
    return title_action_count();
}

/* ------------------------------------------------------------------ */
/* separate-button title menu                                          */
/* ------------------------------------------------------------------ */

static bool read_text_asset(const char *filename, char *buf, size_t cap)
{
    if (!filename || !filename[0] || !buf || cap == 0) return false;
    buf[0] = '\0';
    size_t len = 0;
    char chosen[GAL_STORAGE_MAX] = "";
    uint8_t *data = gal_vfs_read_asset(&g.vfs, filename, NULL, 0, &len,
                                       1U << 20, chosen, sizeof(chosen));
    if (!data) return false;
    size_t copy = len < cap - 1 ? len : cap - 1;
    memcpy(buf, data, copy);
    buf[copy] = '\0';
    free(data);
    return true;
}

static char *trim_text(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' ||
                     s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
    return s;
}

/* Read root-level tab-separated data files:
 *   gallery.txt: <image key>\t<caption>
 *   after.txt:   <scenario storage>\t<menu title>
 * Missing files simply leave empty lists (older packages). */
static void load_package_lists(void)
{
    s_gallery_count = 0;
    s_after_count = 0;
    static char buf[16384];

    if (read_text_asset("gallery.txt", buf, sizeof(buf))) {
        char *p = buf;
        while (*p && s_gallery_count < GAL_GALLERY_MAX) {
            char *line = p;
            while (*p && *p != '\n') p++;
            if (*p) *p++ = '\0';
            line = trim_text(line);
            if (!*line || *line == '#') continue;
            char *sep = strchr(line, '\t');
            if (!sep) sep = strchr(line, '|');
            if (!sep) continue;
            *sep++ = '\0';
            char *title = trim_text(sep);
            line = trim_text(line);
            if (!*line) continue;
            snprintf(s_gallery_keys[s_gallery_count],
                     sizeof(s_gallery_keys[s_gallery_count]), "%s", line);
            snprintf(s_gallery_titles[s_gallery_count],
                     sizeof(s_gallery_titles[s_gallery_count]), "%s",
                     *title ? title : line);
            s_gallery_count++;
        }
    }

    if (read_text_asset("after.txt", buf, sizeof(buf))) {
        char *p = buf;
        while (*p && s_after_count < GAL_AFTER_MAX_ENTRIES) {
            char *line = p;
            while (*p && *p != '\n') p++;
            if (*p) *p++ = '\0';
            line = trim_text(line);
            if (!*line || *line == '#') continue;
            char *sep = strchr(line, '\t');
            if (!sep) sep = strchr(line, '|');
            if (!sep) continue;
            *sep++ = '\0';
            char *title = trim_text(sep);
            line = trim_text(line);
            if (!*line) continue;
            snprintf(s_after_scripts[s_after_count],
                     sizeof(s_after_scripts[s_after_count]), "%s", line);
            snprintf(s_after_titles[s_after_count],
                     sizeof(s_after_titles[s_after_count]), "%s",
                     *title ? title : line);
            s_after_count++;
        }
    }
}

/* Layout lines: "<index> <x> <y>" or "<index>,<x>,<y>" in 640x360 asset
 * pixels; '#' comments.  Indices must be contiguous from 0.  Parsed with
 * atoi (already imported) so the epapp gains no new firmware symbols. */
static int parse_button_layout(const char *filename, int pos[][2], int max_items)
{
    char buf[512];
    if (!read_text_asset(filename, buf, sizeof(buf))) return 0;
    int filled = 0;
    char *p = buf;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n') p++;
        if (*p) *p++ = '\0';
        int vals[3];
        int count = 0;
        char *cursor = line;
        while (*cursor && count < 3) {
            while (*cursor && (*cursor == ' ' || *cursor == '\t' ||
                               *cursor == ',' || *cursor == '\r')) cursor++;
            if (*cursor == '#' || !*cursor) break;
            if (*cursor == '-' || *cursor == '+' || (*cursor >= '0' &&
                                                     *cursor <= '9')) {
                vals[count++] = atoi(cursor);
                while (*cursor == '-' || *cursor == '+' ||
                       (*cursor >= '0' && *cursor <= '9')) cursor++;
            } else {
                cursor++;
            }
        }
        if (count < 3) continue;
        int idx = vals[0], x = vals[1], y = vals[2];
        if (idx >= 0 && idx < max_items && x >= 0 && y >= 0) {
            pos[idx][0] = x;
            pos[idx][1] = y;
            filled |= (1 << idx);
        }
    }
    int count = 0;
    while (count < max_items && (filled & (1 << count))) count++;
    return count >= 4 ? count : 0;
}

/* Shared original-button menu renderer (title 5/7 + 4/6 no-save, after 5). */
static void title_buttons_hide(void);

static bool button_menu_render(const char *bg_key, const char *base,
                               int count, const int pos[][2])
{
    if (count < 4 || !base || !base[0]) return false;
    if (!menu_bg_show(bg_key)) return false;
    lv_obj_set_hidden(g.g_menu_title, true);
    lv_obj_set_hidden(g.g_menu_hint, true);
    for (int i = 0; i < GAL_MENU_MAX_ITEMS; i++)
        lv_obj_set_hidden(g.g_menu_lbl[i], true);
    for (int i = 0; i < count; i++) {
        char key[48];
        snprintf(key, sizeof(key), "%s%s_%d", base,
                 i == g.menu_sel ? "_on" : "", i);
        lv_obj_t *img = g.g_title_btn[i];
        if (strcmp(g.title_btn_src[i], key) != 0) {
            char src[336];
            if (!extract_image_to_temp(key, src, sizeof(src))) {
                if (g.title_btn_path[i][0]) {
                    lv_image_cache_drop(g.title_btn_path[i]);
                    gal_temp_unlink_lvgl(g.title_btn_path[i]);
                    g.title_btn_path[i][0] = '\0';
                }
                lv_image_set_src(img, "");
                lv_obj_set_hidden(img, true);
                g.title_btn_src[i][0] = '\0';
                continue;
            }
            if (g.title_btn_path[i][0]) {
                lv_image_cache_drop(g.title_btn_path[i]);
                gal_temp_unlink_lvgl(g.title_btn_path[i]);
                g.title_btn_path[i][0] = '\0';
            }
            lv_image_set_src(img, src);
            snprintf(g.title_btn_path[i], sizeof(g.title_btn_path[i]),
                     "%s", src);
            snprintf(g.title_btn_src[i], sizeof(g.title_btn_src[i]),
                     "%s", key);
        }
        lv_obj_set_pos(img,
                       pos[i][0] * g.W / 640,
                       pos[i][1] * g.H / 360);
        lv_obj_set_hidden(img, false);
    }
    for (int i = count; i < GAL_TITLE_ITEMS; i++)
        lv_obj_set_hidden(g.g_title_btn[i], true);
    menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                  "[1/2] 选择   [3] 确认   [4] 退出");
    lv_obj_set_hidden(g.g_menu_hint, true);
    return true;
}

static void title_buttons_render(void)
{
    int count = g.title_btn_count;
    if (!button_menu_render("menu_title_bg", g.title_btn_base, count,
                            g.title_btn_pos)) {
        /* Background vanished (unlikely): fall back to the legacy art. */
        g.title_btn_count = 0;
        g.title_btn_base[0] = '\0';
        g.title_art_count = 0;
        g.menu_sel = 0;
        title_buttons_hide();
    }
}

static void after_buttons_render(void)
{
    if (!button_menu_render("menu_after_bg", "menu_after_btn",
                            g.after_btn_count, g.after_btn_pos)) {
        g.after_btn_count = 0;
        if (g.menu_sel >= s_after_count) g.menu_sel = 0;
    }
}

static void title_buttons_hide(void)
{
    for (int i = 0; i < GAL_TITLE_ITEMS; i++)
        lv_obj_set_hidden(g.g_title_btn[i], true);
}

static void render_menu(void)
{
    if (g.menu_page == GAL_MENU_NONE) {
        lv_obj_set_hidden(g.g_menu, true);
        menu_bg_hide();
        title_buttons_hide();
        g.menu_rendered_page = -1;
        g.menu_rendered_sel = -1;
        return;
    }
    lv_obj_set_hidden(g.g_menu, false);
    menu_bg_hide();
    if (g.menu_page != GAL_MENU_TITLE && g.menu_page != GAL_MENU_AFTER) {
        title_buttons_hide();
    }
    lv_obj_set_hidden(g.g_menu_title, false);
    lv_obj_set_hidden(g.g_menu_hint, false);
    bool changed = (g.menu_rendered_page != (int)g.menu_page);
    if (changed) {
        for (int i = 0; i < GAL_MENU_MAX_ITEMS; i++) {
            menu_row_reset(i);
            g.menu_text_hash[i] = 0;
        }
        g.menu_rendered_page = (int)g.menu_page;
        g.menu_rendered_sel = -1;
        g.menu_title_hash = 0;
        g.menu_hint_hash = 0;
        lv_obj_set_style_bg_opa(g.g_menu_title, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(g.g_menu_hint, LV_OPA_TRANSP, 0);
    }

    if (g.menu_page == GAL_MENU_TITLE) {
        if (g.title_btn_count >= 4) {
            title_buttons_render();
            return;
        }
        if (g.title_art_count >= 4) {
            char key[48];
            snprintf(key, sizeof(key), "%s%d", g.title_art_prefix, g.menu_sel);
            if (menu_bg_show(key)) {
                lv_obj_set_hidden(g.g_menu_title, true);
                lv_obj_set_hidden(g.g_menu_hint, true);
                for (int i = 0; i < GAL_MENU_MAX_ITEMS; i++)
                    lv_obj_set_hidden(g.g_menu_lbl[i], true);
                return;
            }
            g.title_art_count = 0;
            g.title_art_prefix[0] = '\0';
            g.menu_sel = 0;
        }
        int count = title_item_count();
        for (int i = 0; i < count; i++)
            lv_obj_set_hidden(g.g_menu_lbl[i], false);
        for (int i = count; i < GAL_MENU_MAX_ITEMS; i++)
            lv_obj_set_hidden(g.g_menu_lbl[i], true);
        if (changed) {
            lv_obj_set_style_text_font(g.g_menu_title, g.font_big_full, 0);
            lv_obj_set_pos(g.g_menu_title, scaled(12),
                           g.landscape ? scaled(8) : scaled(42));
        }
        menu_text_set(g.g_menu_title, &g.menu_title_hash, "开始菜单");
        static const char *const items[] = {
            "继续游戏", "开始游戏", "读取存档", "设置", "退出到启动器"
        };
        const char *const *start = title_shows_continue() ? items : items + 1;
        for (int i = 0; i < count; i++)
            menu_text_set(g.g_menu_lbl[i], &g.menu_text_hash[i], start[i]);
        menu_selection_apply(count);
        menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                      "[1/2] 选择   [3] 确认   [4] 退出");
        return;
    }

    if (g.menu_page == GAL_MENU_AFTER) {
        if (g.after_btn_count >= 4 && s_after_count > 0 &&
            g.after_btn_count == s_after_count) {
            after_buttons_render();
            if (g.after_btn_count >= 4) return;
        }
        title_buttons_hide();
        int count = s_after_count < GAL_MENU_MAX_ITEMS
                        ? s_after_count : GAL_MENU_MAX_ITEMS;
        for (int i = 0; i < count; i++)
            lv_obj_set_hidden(g.g_menu_lbl[i], false);
        for (int i = count; i < GAL_MENU_MAX_ITEMS; i++)
            lv_obj_set_hidden(g.g_menu_lbl[i], true);
        if (changed) {
            lv_obj_set_style_text_font(g.g_menu_title, g.font_big_full, 0);
            lv_obj_set_pos(g.g_menu_title, scaled(12),
                           g.landscape ? scaled(4) : scaled(42));
        }
        menu_text_set(g.g_menu_title, &g.menu_title_hash, "后日谈");
        if (count == 0) {
            menu_selection_apply(0);
            menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                          "该游戏没有后日谈内容   [4] 返回");
            return;
        }
        for (int i = 0; i < count; i++)
            menu_text_set(g.g_menu_lbl[i], &g.menu_text_hash[i],
                          s_after_titles[i]);
        menu_selection_apply(count);
        menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                      "[1/2] 选择   [3] 开始   [4] 返回");
        return;
    }

    if (g.menu_page == GAL_MENU_GALLERY) {
        for (int i = 0; i < GAL_MENU_MAX_ITEMS; i++)
            lv_obj_set_hidden(g.g_menu_lbl[i], true);
        if (changed) {
            lv_obj_set_style_text_font(g.g_menu_title, g.font_big_full, 0);
            lv_obj_set_pos(g.g_menu_title, scaled(12),
                           g.landscape ? scaled(4) : scaled(42));
            lv_obj_set_style_bg_color(g.g_menu_title, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(g.g_menu_title, LV_OPA_60, 0);
            lv_obj_set_style_bg_color(g.g_menu_hint, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(g.g_menu_hint, LV_OPA_60, 0);
        }
        if (s_gallery_count <= 0) {
            menu_text_set(g.g_menu_title, &g.menu_title_hash, "鉴赏模式");
            menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                          "没有可鉴赏的 CG   [4] 返回");
            menu_selection_apply(0);
            return;
        }
        if (g.menu_sel < 0 || g.menu_sel >= s_gallery_count) g.menu_sel = 0;
        char title[128];
        snprintf(title, sizeof(title), "鉴赏模式  %d/%d  %s",
                 g.menu_sel + 1, s_gallery_count,
                 s_gallery_titles[g.menu_sel]);
        menu_text_set(g.g_menu_title, &g.menu_title_hash, title);
        menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                      "[1/2] 上一张/下一张   [3] 下一张   [4] 返回");
        if (!menu_bg_show(s_gallery_keys[g.menu_sel])) {
            menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                          "该 CG 图片缺失   [1/2] 切换   [4] 返回");
        }
        menu_selection_apply(0);
        return;
    }

    if (g.menu_page == GAL_MENU_MAIN) {
        if (changed) {
            lv_obj_set_style_text_font(g.g_menu_title, g.font_big_full, 0);
            lv_obj_set_pos(g.g_menu_title, scaled(12),
                           g.landscape ? scaled(4) : scaled(42));
            for (int i = 0; i < 8; i++) lv_obj_set_hidden(g.g_menu_lbl[i], false);
        }
        menu_text_set(g.g_menu_title, &g.menu_title_hash, "菜单");
        for (int i = 0; i < 8; i++) {
            char text[128];
            if (i == 0) snprintf(text, sizeof(text), "继续游戏");
            else if (i == 1) snprintf(text, sizeof(text), "存档（%d 个槽位）",
                                       GAL_SAVE_SLOTS);
            else if (i == 2) snprintf(text, sizeof(text), "读取存档");
            else if (i == 3) snprintf(text, sizeof(text), "自动播放：%s",
                                      g.auto_mode ? "开" : "关");
            else if (i == 4) snprintf(text, sizeof(text), "快进跳过：%s",
                                      g.skip_mode ? "开" : "关");
            else if (i == 5) snprintf(text, sizeof(text), "对话记录（%d）",
                                      g.eng_ready ? g.eng.history_count : 0);
            else if (i == 6) snprintf(text, sizeof(text), "设置");
            else snprintf(text, sizeof(text), "退出到启动器");
            menu_text_set(g.g_menu_lbl[i], &g.menu_text_hash[i], text);
        }
        menu_selection_apply(8);
        menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                      "[1/2] 选择   [3] 确认   [4] 继续游戏");
        return;
    }

    if (g.menu_page == GAL_MENU_SAVE || g.menu_page == GAL_MENU_LOAD) {
        bool is_save = g.menu_page == GAL_MENU_SAVE;
        int pages = save_page_count();
        if (g.save_page < 0 || g.save_page >= pages) g.save_page = 0;
        int first_slot = g.save_page * GAL_SAVE_PAGE_SLOTS;
        char base[128], title[256];
        snprintf(base, sizeof(base), "%s %d/%d（槽位 %d-%d）",
                 is_save ? "存档" : "读取存档", g.save_page + 1, pages,
                 first_slot + 1, first_slot + GAL_SAVE_PAGE_SLOTS);
        if (g.menu_note[0])
            snprintf(title, sizeof(title), "%s · %s", base, g.menu_note);
        else
            snprintf(title, sizeof(title), "%s", base);
        if (changed) {
            lv_obj_set_style_text_font(g.g_menu_title, g.font_big_full, 0);
            lv_obj_set_pos(g.g_menu_title, scaled(12),
                           g.landscape ? scaled(4) : scaled(42));
            for (int i = 0; i < GAL_MENU_MAX_ITEMS; i++)
                lv_obj_set_hidden(g.g_menu_lbl[i], false);
        }
        menu_text_set(g.g_menu_title, &g.menu_title_hash, title);

        for (int i = 0; i < GAL_SAVE_PAGE_SLOTS; i++) {
            char text[320];
            int slot = first_slot + i;
            if (g.slots[slot].exists)
                snprintf(text, sizeof(text), "%d. %s", slot + 1, g.slots[slot].preview);
            else
                snprintf(text, sizeof(text), "%d. 空存档", slot + 1);
            menu_text_set(g.g_menu_lbl[i], &g.menu_text_hash[i], text);
        }
        menu_text_set(g.g_menu_lbl[GAL_SAVE_PAGE_SLOTS],
                      &g.menu_text_hash[GAL_SAVE_PAGE_SLOTS], "上一页");
        menu_text_set(g.g_menu_lbl[GAL_SAVE_PAGE_SLOTS + 1],
                      &g.menu_text_hash[GAL_SAVE_PAGE_SLOTS + 1], "下一页");
        menu_text_set(g.g_menu_lbl[GAL_SAVE_PAGE_SLOTS + 2],
                      &g.menu_text_hash[GAL_SAVE_PAGE_SLOTS + 2], "返回");
        menu_selection_apply(GAL_SAVE_PAGE_SLOTS + 3);
        menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                      "[1/2] 选择   [3] 确认/翻页   [4] 返回");
        return;
    }

    if (g.menu_page == GAL_MENU_SETTINGS) {
        bool game_bg = menu_bg_show("menu_config_bg");
        if (changed) {
            lv_obj_set_style_text_font(g.g_menu_title, g.font_big_full, 0);
            lv_obj_set_pos(g.g_menu_title, scaled(12),
                           g.landscape ? scaled(4) : scaled(42));
            for (int i = 0; i < 4; i++) lv_obj_set_hidden(g.g_menu_lbl[i], false);
        }
        if (game_bg) lv_obj_set_hidden(g.g_menu_title, true);
        menu_text_set(g.g_menu_title, &g.menu_title_hash, "设置");
        char text[128];
        snprintf(text, sizeof(text), "自动播放间隔：%u.%u 秒",
                 (unsigned)(g.auto_delay_ms / 1000U),
                 (unsigned)((g.auto_delay_ms % 1000U) / 100U));
        menu_text_set(g.g_menu_lbl[0], &g.menu_text_hash[0], text);
        snprintf(text, sizeof(text), "快进间隔：%u ms",
                 (unsigned)g.skip_delay_ms);
        menu_text_set(g.g_menu_lbl[1], &g.menu_text_hash[1], text);
        snprintf(text, sizeof(text), "面板不透明度：%u%%",
                 (unsigned)((g.ui_opacity * 100U + 127U) / 255U));
        menu_text_set(g.g_menu_lbl[2], &g.menu_text_hash[2], text);
        menu_text_set(g.g_menu_lbl[3], &g.menu_text_hash[3], "返回");
        menu_selection_apply(4);
        menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                      "[1/2] 选择   [3] 调整/确认   [4] 返回");
        return;
    }

    /* Dialogue screen history */
    history_clamp_start();
    int count = g.eng_ready ? g.eng.history_count : 0;
    char title[128];
    if (count > 0) {
        int visible = history_visible();
        int last = g.history_start + visible;
        if (last > count) last = count;
        snprintf(title, sizeof(title), "对话记录  %d-%d / %d",
                 g.history_start + 1, last, count);
    } else {
        snprintf(title, sizeof(title), "对话记录");
    }
    if (changed) {
        lv_obj_set_style_text_font(g.g_menu_title, g.font_big_full, 0);
        lv_obj_set_pos(g.g_menu_title, scaled(12),
                       g.landscape ? scaled(4) : scaled(30));
    }
    menu_text_set(g.g_menu_title, &g.menu_title_hash, title);
    if (count == 0) {
        if (changed) {
            lv_obj_set_pos(g.g_menu_lbl[0], scaled(24), scaled(100));
            lv_obj_set_hidden(g.g_menu_lbl[0], false);
        }
        menu_text_set(g.g_menu_lbl[0], &g.menu_text_hash[0],
                      "还没有可查看的对话记录");
        menu_text_set(g.g_menu_hint, &g.menu_hint_hash, "[4] 返回");
        return;
    }

    int visible = history_visible();
    int row_step = g.landscape ? scaled(72) : scaled(94);
    int row_height = g.landscape ? scaled(64) : scaled(84);
    int row_y = g.landscape ? scaled(44) : scaled(78);
    if (changed) {
        for (int i = 0; i < visible && g.history_start + i < count; i++) {
            lv_obj_t *l = g.g_menu_lbl[i];
            label_use_full_font(l, g.font_small_full, g.font_small_extra);
            lv_obj_set_style_pad_all(l, scaled(4), 0);
            lv_obj_set_pos(l, scaled(16), row_y + i * row_step);
            lv_obj_set_size(l, g.W - scaled(32), row_height);
            lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
            lv_obj_set_hidden(l, false);
        }
    }
    for (int i = 0; i < visible && g.history_start + i < count; i++) {
        lv_obj_t *l = g.g_menu_lbl[i];
        const gal_history_entry_t *h = &g.eng.history[g.history_start + i];
        char text[320];
        if (h->speaker[0])
            snprintf(text, sizeof(text), "%s：%s", h->speaker, h->text);
        else
            snprintf(text, sizeof(text), "%s", h->text);
        menu_text_set(l, &g.menu_text_hash[i], text);
    }
    menu_text_set(g.g_menu_hint, &g.menu_hint_hash,
                  "[1/2] 翻看记录   [4] 返回");
}

static void show_fatal_game(const char *msg)
{
    snprintf(g.fatal, sizeof(g.fatal), "%s", msg && msg[0] ? msg : "打开游戏包失败");
    g.eng_ready = false;
    if (g.mode == 1) render_game();
}

/*
 * Paint a text-only status page before doing archive/script work.  Besides
 * giving feedback on slow SD cards, this forces one full LVGL refresh after
 * the portrait -> landscape resolution switch, so a black frame can never be
 * mistaken for "still loading".
 */
static void show_loading_game(const char *msg)
{
    snprintf(g.fatal, sizeof(g.fatal), "%s", msg && msg[0] ? msg : "正在加载");
    g.eng_ready = false;
    if (g.mode != 1) return;
    render_game();
    lv_obj_invalidate(lv_screen_active());
    (void)lv_timer_handler();
}

/* Replace the running scenario (after-story / back to the main script). */
static bool engine_load_scenario(const char *scenario, char *err, size_t cap)
{
    if (!scenario || !scenario[0]) return false;
    if (g.eng_ready) gal_engine_destroy(&g.eng);
    g.eng_ready = false;
    char local[160] = "";
    if (gal_engine_init(&g.eng, &g.vfs, scenario, local, sizeof(local)) != 0 ||
        g.eng.state == GAL_ST_ERROR) {
        if (err && cap) snprintf(err, cap, "%s",
                                 local[0] ? local : "无法加载剧本");
        return false;
    }
    g.eng_ready = true;
    snprintf(g.entry_scenario, sizeof(g.entry_scenario), "%s",
             gal_engine_current_scenario(&g.eng));
    return true;
}

static void start_after_story(int index)
{
    if (index < 0 || index >= s_after_count) return;
    char err[160] = "";
    if (engine_load_scenario(s_after_scripts[index], err, sizeof(err))) {
        g.menu_page = GAL_MENU_NONE;
        g.auto_mode = false;
        g.skip_mode = false;
        g.auto_waiting = false;
        g.autosave_pending = false;
        g.menu_note[0] = '\0';
        g.ui_hidden = false;
        render_menu();
        render_game();
        lv_obj_invalidate(lv_screen_active());
        return;
    }
    /* Keep the launcher usable if the after script is missing/broken. */
    char main_err[160] = "";
    if (g.main_scenario[0] &&
        engine_load_scenario(g.main_scenario, main_err, sizeof(main_err))) {
        g.menu_page = GAL_MENU_TITLE;
        g.menu_sel = 0;
        render_menu();
        render_game();
        snprintf(g.menu_note, sizeof(g.menu_note), "%s",
                 err[0] ? err : "无法加载后日谈");
        return;
    }
    show_fatal_game(err[0] ? err : "无法加载后日谈");
}

static void start_main_story(void)
{
    if (g.main_scenario[0] &&
        (!g.eng_ready ||
         strcmp(gal_engine_current_scenario(&g.eng), g.main_scenario) != 0)) {
        char err[160] = "";
        if (!engine_load_scenario(g.main_scenario, err, sizeof(err))) {
            show_fatal_game(err[0] ? err : "无法加载主剧本");
            return;
        }
    }
    g.auto_mode = false;
    g.skip_mode = false;
    game_resume_from_menu();
    g.autosave_pending = true;
}

static void launch_game(const char *path)
{
    game_cleanup();
    g.mode = 1;
    snprintf(g.return_dir, sizeof(g.return_dir), "%s", g.cwd[0] ? g.cwd : "/sd");

    /* The VN UI is authored for 640x360 landscape (panel rotated 90 degrees).
     * Keep incremental invalidation on the menu/browser so only changed rows
     * go through the firmware's software rotation on each key press. */
    g.landscape = true;
    g.W = g.safe_h;
    g.H = g.safe_w;
    ui_host_set_landscape(true);

    tempdir_pick();
    game_build_ui();
    lv_obj_invalidate(lv_screen_active());
    key_scan_reset();
    g.fatal[0] = '\0';
    g.eng_ready = false;
    show_loading_game("正在加载");

    char err[256] = "";
    if (gal_vfs_open(&g.vfs, path, err, sizeof(err)) != 0) {
        show_fatal_game(err[0] ? err : "无法打开 XP3 文件");
        return;
    }
    save_dir_setup();
    migrate_legacy_saves();
    if (gal_engine_init(&g.eng, &g.vfs, NULL, err, sizeof(err)) != 0 ||
        g.eng.state == GAL_ST_ERROR) {
        show_fatal_game(err[0] ? err : (g.eng.error[0] ? g.eng.error : "找不到可执行的 KAG 脚本"));
        return;
    }
    g.eng_ready = true;
    snprintf(g.entry_scenario, sizeof(g.entry_scenario), "%s",
             gal_engine_current_scenario(&g.eng));
    snprintf(g.main_scenario, sizeof(g.main_scenario), "%s",
             g.entry_scenario);
    autosave_refresh();
    load_package_lists();
    bool has5 = true;
    for (int i = 0; i < GAL_TITLE_ART_ITEMS; i++) {
        char key[32];
        snprintf(key, sizeof(key), "menu_title_%d", i);
        if (!image_asset_exists(key)) {
            has5 = false;
            break;
        }
    }
    bool has4_nosave = true;
    for (int i = 0; i < 4; i++) {
        char key[40];
        snprintf(key, sizeof(key), "menu_title_nosave_%d", i);
        if (!image_asset_exists(key)) {
            has4_nosave = false;
            break;
        }
    }
    bool has4_old = true;
    for (int i = 0; i < 4; i++) {
        char key[32];
        snprintf(key, sizeof(key), "menu_title_%d", i);
        if (!image_asset_exists(key)) {
            has4_old = false;
            break;
        }
    }
    g.title_art_count = 0;
    g.title_art_prefix[0] = '\0';
    if (g.has_autosave) {
        if (has5) {
            g.title_art_count = GAL_TITLE_ART_ITEMS;
            snprintf(g.title_art_prefix, sizeof(g.title_art_prefix),
                     "menu_title_");
        }
    } else if (has4_nosave) {
        g.title_art_count = 4;
        snprintf(g.title_art_prefix, sizeof(g.title_art_prefix),
                 "menu_title_nosave_");
    } else if (!has5 && has4_old) {
        g.title_art_count = 4;
        snprintf(g.title_art_prefix, sizeof(g.title_art_prefix),
                 "menu_title_");
    }

    /* Prefer the separate-button title menu: one background plus per-option
     * sprites.  Selection only swaps two small images, and the original
     * highlight sprite makes the current option obvious. */
    g.title_btn_count = 0;
    g.title_btn_base[0] = '\0';
    if (image_asset_exists("menu_title_bg")) {
        /* v1.6.9 extended 7/6 menu: separate asset names keep older launchers
         * on their original 5/4 resources instead of mis-mapping actions. */
        int ext_full = parse_button_layout("menu_title_ext_layout.txt",
                                           g.title_btn_pos, GAL_TITLE_ITEMS);
        bool ok_ext_full = ext_full >= 4;
        for (int i = 0; ok_ext_full && i < ext_full; i++) {
            char key[48];
            snprintf(key, sizeof(key), "menu_title_ext_btn_%d", i);
            ok_ext_full = image_asset_exists(key);
            if (ok_ext_full) {
                snprintf(key, sizeof(key), "menu_title_ext_btn_on_%d", i);
                ok_ext_full = image_asset_exists(key);
            }
        }
        int ext_nosave = parse_button_layout("menu_title_ext_nosave_layout.txt",
                                             g.title_nosave_pos, GAL_TITLE_ITEMS);
        bool ok_ext_nosave = ext_nosave >= 4;
        for (int i = 0; ok_ext_nosave && i < ext_nosave; i++) {
            char key[56];
            snprintf(key, sizeof(key), "menu_title_ext_nosave_btn_%d", i);
            ok_ext_nosave = image_asset_exists(key);
            if (ok_ext_nosave) {
                snprintf(key, sizeof(key), "menu_title_ext_nosave_btn_on_%d", i);
                ok_ext_nosave = image_asset_exists(key);
            }
        }
        if (g.has_autosave && ok_ext_full) {
            g.title_btn_count = ext_full;
            snprintf(g.title_btn_base, sizeof(g.title_btn_base),
                     "menu_title_ext_btn");
        } else if (ok_ext_nosave) {
            g.title_btn_count = ext_nosave;
            snprintf(g.title_btn_base, sizeof(g.title_btn_base),
                     "menu_title_ext_nosave_btn");
            memcpy(g.title_btn_pos, g.title_nosave_pos,
                   sizeof(g.title_btn_pos));
        } else {
            /* Older 5/4 resource names. */
            int full = parse_button_layout("menu_title_layout.txt",
                                           g.title_btn_pos, GAL_TITLE_ITEMS);
            bool ok_full = full >= 4;
            for (int i = 0; ok_full && i < full; i++) {
                char key[40];
                snprintf(key, sizeof(key), "menu_title_btn_%d", i);
                ok_full = image_asset_exists(key);
                if (ok_full) {
                    snprintf(key, sizeof(key), "menu_title_btn_on_%d", i);
                    ok_full = image_asset_exists(key);
                }
            }
            int nosave = parse_button_layout("menu_title_nosave_layout.txt",
                                             g.title_nosave_pos, GAL_TITLE_ITEMS);
            bool ok_nosave = nosave >= 4;
            for (int i = 0; ok_nosave && i < nosave; i++) {
                char key[48];
                snprintf(key, sizeof(key), "menu_title_nosave_btn_%d", i);
                ok_nosave = image_asset_exists(key);
                if (ok_nosave) {
                    snprintf(key, sizeof(key), "menu_title_nosave_btn_on_%d", i);
                    ok_nosave = image_asset_exists(key);
                }
            }
            if (g.has_autosave && ok_full) {
                g.title_btn_count = full;
                snprintf(g.title_btn_base, sizeof(g.title_btn_base),
                         "menu_title_btn");
            } else if (ok_nosave) {
                g.title_btn_count = nosave;
                snprintf(g.title_btn_base, sizeof(g.title_btn_base),
                         "menu_title_nosave_btn");
                memcpy(g.title_btn_pos, g.title_nosave_pos,
                       sizeof(g.title_btn_pos));
            }
        }
    }

    /* Original after-story character-select screen (Sanoba Witch style). */
    g.after_btn_count = 0;
    if (image_asset_exists("menu_after_bg")) {
        int after = parse_button_layout("menu_after_layout.txt",
                                        g.after_btn_pos, GAL_AFTER_ITEMS);
        bool ok_after = after >= 4;
        for (int i = 0; ok_after && i < after; i++) {
            char key[48];
            snprintf(key, sizeof(key), "menu_after_btn_%d", i);
            ok_after = image_asset_exists(key);
            if (ok_after) {
                snprintf(key, sizeof(key), "menu_after_btn_on_%d", i);
                ok_after = image_asset_exists(key);
            }
        }
        if (ok_after) g.after_btn_count = after;
    }
    g.menu_page = GAL_MENU_TITLE;
    g.menu_sel = 0;
    g.submenu_parent = GAL_MENU_MAIN;
    render_menu();
}

static void game_cleanup(void)
{
    if (g.mode == 1) {
        for (int i = 0; i < GAL_MAX_CHARAS; i++) {
            if (g.chara_loaded[i] && g.chara_src[i][0]) {
                lv_image_cache_drop(g.chara_src[i]);
                gal_temp_unlink_lvgl(g.chara_src[i]);
            }
            g.chara_loaded[i] = false;
            g.chara_src[i][0] = '\0';
        }
        if (g.bg_loaded && g.bg_src[0]) {
            lv_image_cache_drop(g.bg_src);
            gal_temp_unlink_lvgl(g.bg_src);
        }
        g.bg_loaded = false;
        g.bg_src[0] = '\0';
        if (g.menu_bg_src[0]) {
            lv_image_cache_drop(g.menu_bg_src);
            gal_temp_unlink_lvgl(g.menu_bg_src);
            g.menu_bg_src[0] = '\0';
        }
        g.menu_bg_key[0] = '\0';
        for (int i = 0; i < GAL_TITLE_ITEMS; i++) {
            if (g.title_btn_path[i][0]) {
                lv_image_cache_drop(g.title_btn_path[i]);
                gal_temp_unlink_lvgl(g.title_btn_path[i]);
                g.title_btn_path[i][0] = '\0';
            }
            g.title_btn_src[i][0] = '\0';
        }
        if (g.eng_ready) {
            gal_engine_destroy(&g.eng);
            gal_vfs_close(&g.vfs);
        } else {
            /* engine may still hold scenario/vars after a failed init */
            gal_engine_destroy(&g.eng);
            gal_vfs_close(&g.vfs);
        }
        g.eng_ready = false;
        if (g.tempdir[0]) {
            tempdir_cleanup();
            g.tempdir[0] = '\0';
        }
    }
}

static void leave_to_browser(void)
{
    if (g.autosave_pending) {
        g.autosave_pending = false;
        (void)save_auto_silent();
    }
    game_cleanup();
    g.mode = 0;
    g.menu_page = GAL_MENU_NONE;
    if (g.landscape) {
        g.landscape = false;
        g.W = g.safe_w;
        g.H = g.safe_h;
        ui_host_set_landscape(false);
    }
    browser_build_ui();
    char dir[300];
    snprintf(dir, sizeof(dir), "%s", g.return_dir[0] ? g.return_dir : g.cwd);
    if (!path_is_dir(dir)) snprintf(dir, sizeof(dir), "%s", g.cwd[0] ? g.cwd : "/sd");
    if (browser_open_dir(dir) != 0) {
        (void)browser_open_dir(path_is_dir("/sd") ? "/sd" : "/mnt/epass-data");
    }
    lv_obj_invalidate(lv_screen_active());
    key_scan_reset();
}

/* ------------------------------------------------------------------ */
/* input handling                                                      */
/* ------------------------------------------------------------------ */

static void browser_key(hal_key_t key)
{
    if (g.entry_count > 0) {
        if (key == HAL_KEY_1) {
            g.sel = (g.sel - 1 + g.entry_count) % g.entry_count;
            browser_render_list();
            return;
        }
        if (key == HAL_KEY_2) {
            g.sel = (g.sel + 1) % g.entry_count;
            browser_render_list();
            return;
        }
    }
    if (key == HAL_KEY_3) {
        if (g.entry_count <= 0) return;
        br_entry_t e = g.entries[g.sel];
        char full[800];
        if (strcmp(g.cwd, "/") == 0)
            snprintf(full, sizeof(full), "/%s", e.name);
        else
            snprintf(full, sizeof(full), "%s/%s", g.cwd, e.name);
        if (e.is_dir) {
            if (e.is_game) launch_game(full);
            else (void)browser_open_dir(full);
        } else {
            launch_game(full);
        }
        return;
    }
    if (key == HAL_KEY_4) {
        if (strcmp(g.cwd, "/") == 0) {
            g.should_exit = true;
        } else {
            char parent[300];
            parent_path(g.cwd, parent, sizeof(parent));
            if (browser_open_dir(parent) != 0) g.should_exit = true;
        }
    }
}

static void title_move_selection(int step)
{
    int count = title_item_count();
    g.menu_sel = (g.menu_sel + step + count) % count;
}

static void menu_key(hal_key_t key)
{
    if (g.menu_page == GAL_MENU_TITLE) {
        if (key == HAL_KEY_1 || key == HAL_KEY_2) {
            int step = key == HAL_KEY_1 ? -1 : 1;
            title_move_selection(step);
            render_menu();
        } else if (key == HAL_KEY_4) {
            g.menu_page = GAL_MENU_NONE;
            render_menu();
            leave_to_browser();
        } else if (key == HAL_KEY_3) {
            int action = title_action_at(g.menu_sel);
            if (action == GAL_TITLE_ACT_CONTINUE) {
                if (g.has_autosave) (void)load_from_auto_save();
            } else if (action == GAL_TITLE_ACT_START) {
                start_main_story();
            } else if (action == GAL_TITLE_ACT_LOAD) {
                g.submenu_parent = GAL_MENU_TITLE;
                menu_open_page(GAL_MENU_LOAD);
            } else if (action == GAL_TITLE_ACT_GALLERY) {
                g.submenu_parent = GAL_MENU_TITLE;
                menu_open_page(GAL_MENU_GALLERY);
            } else if (action == GAL_TITLE_ACT_AFTER) {
                g.submenu_parent = GAL_MENU_TITLE;
                menu_open_page(GAL_MENU_AFTER);
            } else if (action == GAL_TITLE_ACT_SETTINGS) {
                g.submenu_parent = GAL_MENU_TITLE;
                menu_open_page(GAL_MENU_SETTINGS);
            } else {
                g.menu_page = GAL_MENU_NONE;
                render_menu();
                leave_to_browser();
            }
        }
        return;
    }

    if (g.menu_page == GAL_MENU_AFTER) {
        int count = s_after_count;
        if (key == HAL_KEY_1 || key == HAL_KEY_2) {
            if (count > 0) {
                int step = key == HAL_KEY_1 ? -1 : 1;
                g.menu_sel = (g.menu_sel + step + count) % count;
                render_menu();
            }
        } else if (key == HAL_KEY_3) {
            if (count > 0 && g.menu_sel >= 0 && g.menu_sel < count)
                start_after_story(g.menu_sel);
        } else if (key == HAL_KEY_4) {
            menu_open_page(GAL_MENU_TITLE);
        }
        return;
    }

    if (g.menu_page == GAL_MENU_GALLERY) {
        int count = s_gallery_count;
        if (key == HAL_KEY_1 || key == HAL_KEY_2 || key == HAL_KEY_3) {
            if (count > 0) {
                int step = key == HAL_KEY_1 ? -1 : 1;
                g.menu_sel = (g.menu_sel + step + count) % count;
                render_menu();
            }
        } else if (key == HAL_KEY_4) {
            menu_open_page(GAL_MENU_TITLE);
        }
        return;
    }

    if (g.menu_page == GAL_MENU_HISTORY) {
        int count = g.eng_ready ? g.eng.history_count : 0;
        int visible = history_visible();
        int max_start = count > visible ? count - visible : 0;
        if (key == HAL_KEY_1) {
            if (g.history_start > 0) g.history_start--;
            history_clamp_start();
            render_menu();
        } else if (key == HAL_KEY_2) {
            if (g.history_start < max_start) g.history_start++;
            history_clamp_start();
            render_menu();
        } else if (key == HAL_KEY_4) {
            menu_open_page(GAL_MENU_MAIN);
        }
        return;
    }

    if (g.menu_page == GAL_MENU_SAVE || g.menu_page == GAL_MENU_LOAD) {
        const int count = GAL_SAVE_PAGE_SLOTS + 3;
        if (key == HAL_KEY_1 || key == HAL_KEY_2) {
            int step = key == HAL_KEY_1 ? -1 : 1;
            g.menu_sel = (g.menu_sel + step + count) % count;
            render_menu();
        } else if (key == HAL_KEY_3) {
            if (g.menu_sel < GAL_SAVE_PAGE_SLOTS) {
                int slot = g.save_page * GAL_SAVE_PAGE_SLOTS + g.menu_sel;
                if (g.menu_page == GAL_MENU_SAVE) {
                    if (save_to_slot(slot)) {
                        /* Return to the game instead of rebuilding the save
                           list with the new long preview text.  The slot is
                           refreshed from disk the next time the menu opens. */
                        game_resume_from_menu();
                        printf("[gal] save ok return-game\n");
                        return;
                    }
                    render_menu();
                } else {
                    (void)load_from_slot(slot);
                    render_menu();
                }
            } else if (g.menu_sel == GAL_SAVE_PAGE_SLOTS ||
                       g.menu_sel == GAL_SAVE_PAGE_SLOTS + 1) {
                int step = (g.menu_sel == GAL_SAVE_PAGE_SLOTS) ? -1 : 1;
                int pages = save_page_count();
                g.save_page = (g.save_page + step + pages) % pages;
                g.menu_note[0] = '\0';
                save_slots_refresh_page(g.save_page);
                render_menu();
            } else {
                menu_open_page(g.submenu_parent);
            }
        } else if (key == HAL_KEY_4) {
            menu_open_page(g.submenu_parent);
        }
        return;
    }

    if (g.menu_page == GAL_MENU_SETTINGS) {
        const int count = 4;
        if (key == HAL_KEY_1 || key == HAL_KEY_2) {
            int step = key == HAL_KEY_1 ? -1 : 1;
            g.menu_sel = (g.menu_sel + step + count) % count;
            render_menu();
        } else if (key == HAL_KEY_3) {
            if (g.menu_sel == 0) {
                static const uint32_t vals[] = { 1000U, 1500U, 2500U, 4000U };
                size_t n = sizeof(vals) / sizeof(vals[0]);
                size_t k = 0;
                while (k + 1 < n && vals[k] != g.auto_delay_ms) k++;
                g.auto_delay_ms = vals[(k + 1) % n];
                g.auto_waiting = false;
                render_menu();
            } else if (g.menu_sel == 1) {
                static const uint32_t vals[] = { 20U, 35U, 60U, 100U };
                size_t n = sizeof(vals) / sizeof(vals[0]);
                size_t k = 0;
                while (k + 1 < n && vals[k] != g.skip_delay_ms) k++;
                g.skip_delay_ms = vals[(k + 1) % n];
                g.auto_waiting = false;
                render_menu();
            } else if (g.menu_sel == 2) {
                static const uint8_t vals[] = { 64U, 128U, 192U, 255U };
                size_t n = sizeof(vals) / sizeof(vals[0]);
                size_t k = 0;
                while (k + 1 < n && vals[k] != g.ui_opacity) k++;
                g.ui_opacity = vals[(k + 1) % n];
                ui_apply_opacity();
                ui_opacity_save();
                render_menu();
            } else {
                menu_open_page(g.submenu_parent);
            }
        } else if (key == HAL_KEY_4) {
            menu_open_page(g.submenu_parent);
        }
        return;
    }

    if (g.menu_page != GAL_MENU_MAIN) return;
    const int count = 8;
    if (key == HAL_KEY_1 || key == HAL_KEY_2) {
        int step = key == HAL_KEY_1 ? -1 : 1;
        g.menu_sel = (g.menu_sel + step + count) % count;
        render_menu();
        return;
    }
    if (key == HAL_KEY_4) {
        game_resume_from_menu();
        return;
    }
    if (key != HAL_KEY_3) return;
    switch (g.menu_sel) {
    case 0:
        game_resume_from_menu();
        break;
    case 1:
        g.submenu_parent = GAL_MENU_MAIN;
        menu_open_page(GAL_MENU_SAVE);
        break;
    case 2:
        g.submenu_parent = GAL_MENU_MAIN;
        menu_open_page(GAL_MENU_LOAD);
        break;
    case 3:
        g.auto_mode = !g.auto_mode;
        if (g.auto_mode) g.skip_mode = false;
        g.auto_waiting = false;
        render_menu();
        break;
    case 4:
        g.skip_mode = !g.skip_mode;
        if (g.skip_mode) g.auto_mode = false;
        g.auto_waiting = false;
        render_menu();
        break;
    case 5:
        menu_open_page(GAL_MENU_HISTORY);
        break;
    case 6:
        g.submenu_parent = GAL_MENU_MAIN;
        menu_open_page(GAL_MENU_SETTINGS);
        break;
    case 7:
        g.menu_page = GAL_MENU_NONE;
        g.auto_waiting = false;
        render_menu();
        leave_to_browser();
        break;
    default:
        break;
    }
}

static bool game_previous_page(void)
{
    uint32_t page = gal_engine_page_index(&g.eng);
    if (page <= 1) return false;
    char scenario[GAL_STORAGE_MAX];
    snprintf(scenario, sizeof(scenario), "%s",
             g.entry_scenario[0] ? g.entry_scenario
                                 : gal_engine_current_scenario(&g.eng));
    char err[160] = "";
    if (!replay_bookmark(scenario, page - 1, err, sizeof(err))) {
        printf("[gal] previous page failed: %s\n", err[0] ? err : "unknown");
        return false;
    }
    g.choice_sel = 0;
    g.auto_mode = false;
    g.skip_mode = false;
    g.auto_waiting = false;
    game_force_scene_reload();
    render_game();
    return true;
}

static void game_key(hal_key_t key)
{
    if (!g.eng_ready) {
        if (key == HAL_KEY_3 || key == HAL_KEY_4) leave_to_browser();
        return;
    }
    if (g.menu_page != GAL_MENU_NONE) {
        menu_key(key);
        return;
    }

    gal_state_t st = g.eng.state;
    if (st == GAL_ST_ERROR) {
        if (key == HAL_KEY_3) leave_to_browser();
        else if (key == HAL_KEY_4) menu_open_page(GAL_MENU_MAIN);
        return;
    }
    if (st == GAL_ST_DONE) {
        if (key == HAL_KEY_3) leave_to_browser();
        else if (key == HAL_KEY_4) menu_open_page(GAL_MENU_MAIN);
        return;
    }
    if (st == GAL_ST_WAIT_TIMER) {
        /* @wait is not skippable by repeated KEY3 presses. */
        if (key == HAL_KEY_4) menu_open_page(GAL_MENU_MAIN);
        return;
    }
    if (key == HAL_KEY_4) {
        menu_open_page(GAL_MENU_MAIN);
        return;
    }
    if (key == HAL_KEY_1 || key == HAL_KEY_2) {
        if (st == GAL_ST_WAIT_CHOICE && g.eng.choice_count > 0) {
            int n = g.eng.choice_count;
            if (key == HAL_KEY_1) g.choice_sel = (g.choice_sel - 1 + n) % n;
            else g.choice_sel = (g.choice_sel + 1) % n;
            render_choices();
        } else if (key == HAL_KEY_1) {
            g.ui_hidden = !g.ui_hidden;
            render_game();
        } else {
            (void)game_previous_page();
        }
        return;
    }
    if (key == HAL_KEY_3) {
        g.auto_waiting = false;
        if (st == GAL_ST_WAIT_CHOICE) {
            (void)gal_engine_choose(&g.eng, g.choice_sel);
            if (g.eng.state != GAL_ST_WAIT_CHOICE) g.choice_sel = 0;
            if (g.eng.state == GAL_ST_WAIT_CLICK) g.autosave_pending = true;
            render_game();
        } else {
            (void)gal_engine_advance(&g.eng);
            if (g.eng.state == GAL_ST_WAIT_CLICK) g.autosave_pending = true;
            render_game();
        }
    }
}

static bool app_tick(void *userdata)
{
    (void)userdata;
    if (g.should_exit || hal_freertos_stop_requested()) return false;

    hal_input_event_t ev;
    uint32_t input_now = gal_now();
    bool in_guard = (int32_t)(input_now - g.input_guard_until_ms) < 0;
    while (hal_input_next_event(&g.input, &ev)) {
        if (!ev.pressed) continue;
        if (in_guard) continue;
        if (g.mode == 0) browser_key(ev.key);
        /* In-game keys are strictly single-step. Holding KEY3 must not skip
         * dialogue and holding KEY4 must not open then immediately close the
         * menu. Button-repeat stays enabled only for browser scrolling. */
        else if (!ev.repeat) game_key(ev.key);
        if (g.should_exit) return false;
    }

    if (g.mode == 1 && g.eng_ready) {
        uint32_t now = gal_now();
        gal_state_t before = g.eng.state;
        gal_engine_tick(&g.eng, now);
        if (g.eng.state != before) {
            g.auto_waiting = false;
            if (g.eng.state == GAL_ST_WAIT_CLICK) g.autosave_pending = true;
            render_game();
        }
        if (g.menu_page == GAL_MENU_NONE) {
            if (g.eng.state == GAL_ST_DONE || g.eng.state == GAL_ST_ERROR) {
                g.auto_mode = false;
                g.skip_mode = false;
                g.auto_waiting = false;
            }
            if (g.skip_mode && g.eng.state == GAL_ST_WAIT_CHOICE) {
                g.skip_mode = false;
                g.auto_waiting = false;
                render_game();
            }
            if ((g.auto_mode || g.skip_mode) &&
                g.eng.state == GAL_ST_WAIT_CLICK) {
                uint32_t delay = g.skip_mode ? g.skip_delay_ms : g.auto_delay_ms;
                if (!g.auto_waiting) {
                    g.auto_waiting = true;
                    g.auto_deadline = now + delay;
                } else if ((int32_t)(now - g.auto_deadline) >= 0) {
                    g.auto_waiting = false;
                    (void)gal_engine_advance(&g.eng);
                    if (g.eng.state == GAL_ST_WAIT_CLICK) g.autosave_pending = true;
                    render_game();
                }
            } else {
                g.auto_waiting = false;
            }
        }
    }

    uint32_t wait = lv_timer_handler();
    if (wait < 2) wait = 2;
    if (wait > 20) wait = 20;
    if (g.autosave_pending && g.mode == 1 && g.eng_ready &&
        g.menu_page == GAL_MENU_NONE &&
        gal_engine_state(&g.eng) == GAL_ST_WAIT_CLICK) {
        uint32_t now = gal_now();
        if ((uint32_t)(now - g.autosave_last_ms) >= 5000U) {
            g.autosave_pending = false;
            (void)save_auto_silent();
        }
    }
    hal_idle(wait);
    return true;
}

/* ------------------------------------------------------------------ */
/* entry                                                               */
/* ------------------------------------------------------------------ */

int app_gal_launcher_main(int argc, char **argv)
{
    memset(&g, 0, sizeof(g));
    uint32_t disp_w = 0, disp_h = 0;
    bsp_disp_get_safe_size(&disp_w, &disp_h);
    g.safe_w = (int)disp_w;
    g.safe_h = (int)disp_h;
    g.W = g.safe_w;
    g.H = g.safe_h;
    g.auto_delay_ms = GAL_AUTO_DELAY_DEFAULT;
    g.skip_delay_ms = GAL_SKIP_DELAY_DEFAULT;
    if (g.W <= 0 || g.H <= 0) return 1;
    ui_opacity_load();

    g.font_body = load_font(18);
    g.font_small = load_font(14);
    g.font_big = load_font(24);
    g.font_menu = load_font(16);
    g.font_body_full = font_make_full(g.font_body, &s_full_body,
                                      &g.font_body_extra);
    g.font_small_full = font_make_full(g.font_small, &s_full_small,
                                       &g.font_small_extra);
    g.font_big_full = font_make_full(g.font_big, &s_full_big,
                                     &g.font_big_extra);
    g.font_menu_full = font_make_full(g.font_menu, &s_full_menu,
                                      &g.font_menu_extra);

    (void)hal_input_init(&g.input);

    const char *arg = (argc >= 2 && argv && argv[1] && argv[1][0]) ? argv[1] : NULL;
    if (arg && launcher_ends_with_ci(arg, ".xp3")) {
        snprintf(g.cwd, sizeof(g.cwd), "%s", path_is_dir("/sd") ? "/sd" : "/mnt/epass-data");
        launch_game(arg);
    } else {
        g.mode = 0;
        g.cwd[0] = '\0';
        browser_build_ui();
        if (arg && path_is_dir(arg)) {
            (void)browser_open_dir(arg);
        } else if (path_is_dir("/sd")) {
            (void)browser_open_dir("/sd");
        } else if (path_is_dir("/mnt/epass-data")) {
            (void)browser_open_dir("/mnt/epass-data");
        } else {
            (void)browser_open_dir("/");
        }
    }

    key_scan_reset();
    hal_run(app_tick, &g);

    if (g.mode == 1) game_cleanup();
    if (g.landscape) ui_host_set_landscape(false);
    lv_obj_clean(lv_screen_active());
    own_font_cleanup();
    hal_input_destroy(&g.input);
    return 0;
}
