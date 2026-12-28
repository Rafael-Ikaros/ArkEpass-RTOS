#include <stdbool.h>
#include <string.h>
#include "romfs_assets.h"

#define DECL_BLOB(name) \
    extern const uint8_t name##_start[]; \
    extern const uint8_t name##_end[];

DECL_BLOB(blob_defaulticon)
#ifndef EPASS_BIGSCREEN_LITE
DECL_BLOB(blob_prts_64_inv)
DECL_BLOB(blob_ak_bar)
DECL_BLOB(blob_btm_left_bar)
DECL_BLOB(blob_top_left_rect)
DECL_BLOB(blob_top_left_rhodes)
DECL_BLOB(blob_top_right_arrow)
DECL_BLOB(blob_top_right_bar)
DECL_BLOB(blob_fb_prts_epconfig)
DECL_BLOB(blob_fb_prts_intro_jpg)
DECL_BLOB(blob_fb_prts_glitch_jpg)
DECL_BLOB(blob_fb_prts_intro_mp4)
DECL_BLOB(blob_fb_prts_quick_intro_mp4)
DECL_BLOB(blob_fb_prts_loop_mp4)
DECL_BLOB(blob_font_bebas)
#endif
DECL_BLOB(blob_font_fa)
#ifdef EPASS_EMBED_CJK_FONTS
DECL_BLOB(blob_font_sans)
#ifndef EPASS_BIGSCREEN_LITE
DECL_BLOB(blob_font_serif)
#endif
#endif
DECL_BLOB(blob_app_icon_sm)
#ifdef EPASS_BIGSCREEN_LITE
DECL_BLOB(blob_app_icon_bambu)
DECL_BLOB(blob_app_icon_cast)
#else
DECL_BLOB(blob_app_icon_qs)
DECL_BLOB(blob_app_icon_fido)
DECL_BLOB(blob_app_icon_nfc)
#endif
DECL_BLOB(blob_next_logo_1x)
DECL_BLOB(blob_next_sable_tile_1x)
DECL_BLOB(blob_next_lone_tile_1x)
DECL_BLOB(blob_xr819_boot)
DECL_BLOB(blob_xr819_fw)
DECL_BLOB(blob_xr819_sdd)

typedef struct {
    const char    *path;
    const uint8_t *start;
    const uint8_t *end;
} romfs_desc_t;

static const romfs_desc_t s_descs[] = {
    { "/root/res/defaulticon.png",     blob_defaulticon_start,     blob_defaulticon_end },
#ifndef EPASS_BIGSCREEN_LITE
    { "/root/res/prts_64_inv.png",     blob_prts_64_inv_start,     blob_prts_64_inv_end },
    { "/root/res/ak_bar.png",          blob_ak_bar_start,          blob_ak_bar_end },
    { "/root/res/btm_left_bar.png",    blob_btm_left_bar_start,    blob_btm_left_bar_end },
    { "/root/res/top_left_rect.png",   blob_top_left_rect_start,   blob_top_left_rect_end },
    { "/root/res/top_left_rhodes.png", blob_top_left_rhodes_start, blob_top_left_rhodes_end },
    { "/root/res/top_right_arrow.png", blob_top_right_arrow_start, blob_top_right_arrow_end },
    { "/root/res/top_right_bar.png",   blob_top_right_bar_start,   blob_top_right_bar_end },
    /* Built-in lightweight default fallback pack (PRTS) */
    { "/root/res/fallback_prts/epconfig.json",     blob_fb_prts_epconfig_start,     blob_fb_prts_epconfig_end },
    { "/root/res/fallback_prts/intro.jpg",         blob_fb_prts_intro_jpg_start,    blob_fb_prts_intro_jpg_end },
    { "/root/res/fallback_prts/pr_glitch.jpg",     blob_fb_prts_glitch_jpg_start,   blob_fb_prts_glitch_jpg_end },
    { "/root/res/fallback_prts/intro.mp4",         blob_fb_prts_intro_mp4_start,    blob_fb_prts_intro_mp4_end },
    { "/root/res/fallback_prts/quick_intro.mp4",   blob_fb_prts_quick_intro_mp4_start, blob_fb_prts_quick_intro_mp4_end },
    { "/root/res/fallback_prts/loop.mp4",          blob_fb_prts_loop_mp4_start,     blob_fb_prts_loop_mp4_end },
    { "/root/res/fallback/epconfig.json",          blob_fb_prts_epconfig_start,     blob_fb_prts_epconfig_end },
    { "/root/res/fallback/intro.jpg",              blob_fb_prts_intro_jpg_start,    blob_fb_prts_intro_jpg_end },
    { "/root/res/fallback/pr_glitch.jpg",          blob_fb_prts_glitch_jpg_start,   blob_fb_prts_glitch_jpg_end },
    { "/root/res/fallback/intro.mp4",              blob_fb_prts_intro_mp4_start,    blob_fb_prts_intro_mp4_end },
    { "/root/res/fallback/quick_intro.mp4",        blob_fb_prts_quick_intro_mp4_start, blob_fb_prts_quick_intro_mp4_end },
    { "/root/res/fallback/loop.mp4",               blob_fb_prts_loop_mp4_start,     blob_fb_prts_loop_mp4_end },
    { "/usr/share/fonts/epass/BebasNeue.otf",                      blob_font_bebas_start, blob_font_bebas_end },
#endif
    { "/usr/share/fonts/epass/Font-Awesome-7-Free-Solid-900.otf",  blob_font_fa_start,    blob_font_fa_end },
#ifdef EPASS_EMBED_CJK_FONTS
    { "/usr/share/fonts/epass/SourceHanSansSC-Regular.otf",        blob_font_sans_start,  blob_font_sans_end },
#ifndef EPASS_BIGSCREEN_LITE
    { "/usr/share/fonts/epass/SourceHanSerifSC-Heavy.otf",         blob_font_serif_start, blob_font_serif_end },
#endif
#endif
    { "/root/apps/system_maintenance/icon.png",                    blob_app_icon_sm_start,       blob_app_icon_sm_end },
#ifdef EPASS_BIGSCREEN_LITE
    { "/root/apps/bambu_panel/icon.png",                           blob_app_icon_bambu_start,    blob_app_icon_bambu_end },
    { "/root/apps/usb_cast/icon.png",                              blob_app_icon_cast_start,     blob_app_icon_cast_end },
#else
    { "/root/apps/quick_start/icon.png",                           blob_app_icon_qs_start,       blob_app_icon_qs_end },
    { "/root/apps/fido_key/icon.png",                              blob_app_icon_fido_start,     blob_app_icon_fido_end },
    { "/root/apps/nfc_wallet/icon.png",                            blob_app_icon_nfc_start,      blob_app_icon_nfc_end },
#endif
    { "/root/res/epass-logo-1x.png",                               blob_next_logo_1x_start,      blob_next_logo_1x_end },
    { "/root/res/sable-tile-1x.png",                               blob_next_sable_tile_1x_start, blob_next_sable_tile_1x_end },
    { "/root/res/lone-tile-1x.png",                                blob_next_lone_tile_1x_start, blob_next_lone_tile_1x_end },
    { "/lib/firmware/xr819/boot_xr819.bin",                        blob_xr819_boot_start,         blob_xr819_boot_end },
    { "/lib/firmware/xr819/fw_xr819.bin",                          blob_xr819_fw_start,           blob_xr819_fw_end },
    { "/lib/firmware/xr819/sdd_xr819.bin",                         blob_xr819_sdd_start,          blob_xr819_sdd_end },
};

#define ROMFS_NUM_ENTRIES (sizeof(s_descs) / sizeof(s_descs[0]))
static romfs_entry_t s_entries[ROMFS_NUM_ENTRIES];
static bool s_inited = false;

const romfs_entry_t *romfs_assets_find(const char *path)
{
    if (!path) {
        return NULL;
    }
    if (!s_inited) {
        for (size_t i = 0; i < ROMFS_NUM_ENTRIES; i++) {
            s_entries[i].path = s_descs[i].path;
            s_entries[i].data = s_descs[i].start;
            s_entries[i].size = (size_t)(s_descs[i].end - s_descs[i].start);
        }
        s_inited = true;
    }
    if (path[0] == 'A' && path[1] == ':') {
        path += 2;
    }
    for (size_t i = 0; i < ROMFS_NUM_ENTRIES; i++) {
        if (strcmp(path, s_entries[i].path) == 0) {
            return &s_entries[i];
        }
    }
    return NULL;
}

bool romfs_assets_has_dir(const char *path)
{
    if (!path) {
        return false;
    }
    (void)romfs_assets_find("/root/res/defaulticon.png"); /* ensure s_entries initialized */
    if (path[0] == 'A' && path[1] == ':') {
        path += 2;
    }
    size_t len = strlen(path);
    while (len > 1U && path[len - 1U] == '/') {
        len--;
    }
    for (size_t i = 0; i < ROMFS_NUM_ENTRIES; i++) {
        if (strncmp(s_entries[i].path, path, len) == 0 &&
            (s_entries[i].path[len] == '/' || (len == 1U && path[0] == '/'))) {
            return true;
        }
    }
    return false;
}

bool romfs_assets_list_dir(const char *dir_path, size_t *cursor,
                           char *name_out, size_t name_cap, bool *is_dir_out)
{
    if (!dir_path || !cursor || !name_out || name_cap == 0U) {
        return false;
    }
    (void)romfs_assets_find("/root/res/defaulticon.png");
    if (dir_path[0] == 'A' && dir_path[1] == ':') {
        dir_path += 2;
    }
    size_t dlen = strlen(dir_path);
    while (dlen > 1U && dir_path[dlen - 1U] == '/') {
        dlen--;
    }

    while (*cursor < ROMFS_NUM_ENTRIES) {
        size_t idx = (*cursor)++;
        const char *p = s_entries[idx].path;
        const char *child = NULL;
        if (dlen == 1U && dir_path[0] == '/') {
            if (p[0] == '/') child = p + 1;
        } else if (strncmp(p, dir_path, dlen) == 0 && p[dlen] == '/') {
            child = p + dlen + 1;
        }
        if (!child || !child[0]) {
            continue;
        }
        const char *slash = strchr(child, '/');
        size_t clen = slash ? (size_t)(slash - child) : strlen(child);
        if (clen == 0U || clen >= name_cap) {
            continue;
        }
        /* Deduplicate subdirectory names across earlier entries */
        if (slash != NULL) {
            bool dup = false;
            for (size_t j = 0; j < idx; j++) {
                const char *pj = s_entries[j].path;
                const char *cj = NULL;
                if (dlen == 1U && dir_path[0] == '/') {
                    if (pj[0] == '/') cj = pj + 1;
                } else if (strncmp(pj, dir_path, dlen) == 0 && pj[dlen] == '/') {
                    cj = pj + dlen + 1;
                }
                if (cj && strncmp(cj, child, clen) == 0 && cj[clen] == '/') {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
        }
        memcpy(name_out, child, clen);
        name_out[clen] = '\0';
        if (is_dir_out) {
            *is_dir_out = (slash != NULL);
        }
        return true;
    }
    return false;
}
