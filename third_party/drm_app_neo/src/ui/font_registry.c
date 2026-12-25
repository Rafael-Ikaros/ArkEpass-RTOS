#include "font_registry.h"
#include "ui_metrics.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "utils/log.h"

// 字体文件路径解析（两种后端，只影响"文件名 -> 路径"这一层）：
//   - FONT_REGISTRY_DIR 编译期给定字体目录: 设备侧 = pkg-config(epass-fonts) 的
//     /usr/share/fonts/epass。
//   - 未定义 (PC Target / 纯本地 dev 构建): 回退可执行文件同级 res/fonts (respath)，
//     仓库四款字体随构建拷入。
// FreeType 关了 LVGL port (PORT=0) ⇒ 直接走 stdio 文件路径，无 lv_fs 盘符。
#ifndef FONT_REGISTRY_DIR
#include "config.h"
#include "utils/respath.h"
#endif

// FreeType 字形缓存条目数 (弱端取较小值，跑起来盯 RAM 再调)
#ifndef FONT_REGISTRY_GLYPH_CACHE_CNT
#define FONT_REGISTRY_GLYPH_CACHE_CNT 256
#endif

// 每个角色对应的字体文件名与默认 style。
// lh_pct: 行高占字号的百分比, 用来覆写 FreeType 默认行高 (中文字体 hhea/typo metrics
//   常带较大 line gap, 单行文字上下留白多)。0 = 保持字体默认 (多行正文要靠它撑行距)。
typedef struct {
    const char *filename;
    lv_freetype_font_style_t style;
    int lh_pct;
} font_face_desc_t;

static const font_face_desc_t s_faces[FONT_ROLE_COUNT] = {
    [FONT_BODY]    = { "SourceHanSansSC-Regular.otf",       LV_FREETYPE_FONT_STYLE_NORMAL, 110 },
#ifdef EPASS_BIGSCREEN_LITE
    [FONT_TITLE]   = { "SourceHanSansSC-Regular.otf",       LV_FREETYPE_FONT_STYLE_NORMAL, 115 },
    [FONT_DISPLAY] = { "SourceHanSansSC-Regular.otf",       LV_FREETYPE_FONT_STYLE_NORMAL, 115 },
#else
    [FONT_TITLE]   = { "SourceHanSerifSC-Heavy.otf",        LV_FREETYPE_FONT_STYLE_NORMAL, 115 },
    [FONT_DISPLAY] = { "BebasNeue.otf",                     LV_FREETYPE_FONT_STYLE_NORMAL, 115 },
#endif
    [FONT_ICON]    = { "Font-Awesome-7-Free-Solid-900.otf", LV_FREETYPE_FONT_STYLE_NORMAL, 0   },
};

// 解析角色字体的文件路径（支持 /mnt/epass-data/fonts/ 外置完整字体优先覆盖）
static void resolve_font_path(const font_face_desc_t *face, char *out, size_t out_sz)
{
#ifdef FONT_REGISTRY_DIR
    char ext_path[256];
    struct stat st;
    snprintf(ext_path, sizeof(ext_path), "/mnt/epass-data/fonts/%s", face->filename);
    if (stat(ext_path, &st) == 0 && st.st_size > 1024) {
        snprintf(out, out_sz, "A:%s", ext_path);
        return;
    }
    snprintf(out, out_sz, "%s/%s", FONT_REGISTRY_DIR, face->filename);
#else
    snprintf(out, out_sz, "%s/%s/%s", respath_dir(), RES_FONTS_SUBDIR, face->filename);
#endif
}

// (role, px) -> lv_font_t* 缓存。组合很少，线性查找即可。
#define FONT_CACHE_MAX 64
typedef struct {
    font_role_t role;
    int px;            // 实际像素 (已套 S())
    lv_font_t *font;
    lv_font_t natural;
} font_cache_entry_t;

static struct {
    bool inited;
    font_cache_entry_t entries[FONT_CACHE_MAX];
    int count;
} s_reg;

int font_registry_init(void)
{
    if (s_reg.inited) {
        return 0;
    }
#if defined(LV_USE_FREETYPE) && LV_USE_FREETYPE && (LVGL_VERSION_MAJOR >= 9)
    // LVGL 9.x lv_init() 已按 LV_FREETYPE_CACHE_FT_GLYPH_CNT 自动初始化 FreeType，避免重复调用触发警告。
    int glyph_cache = LV_FREETYPE_CACHE_FT_GLYPH_CNT;
#else
    int glyph_cache = FONT_REGISTRY_GLYPH_CACHE_CNT;
    // FreeType 可能已被 LVGL 其它模块初始化过 (返回非 OK 即 "already initialized")，
    // 这种情况视为成功，继续按角色建字体即可。
    if (lv_freetype_init(FONT_REGISTRY_GLYPH_CACHE_CNT) != LV_RESULT_OK) {
        log_warn("font_registry: lv_freetype_init returned non-OK (likely already initialized), continuing");
    }
#endif
    s_reg.count = 0;
    s_reg.inited = true;
#if defined(FONT_REGISTRY_DIR)
    log_info("font_registry: initialized (dir=%s, glyph_cache=%d)",
             FONT_REGISTRY_DIR, glyph_cache);
#else
    log_info("font_registry: initialized (dir=%s/%s, glyph_cache=%d)",
             respath_dir(), RES_FONTS_SUBDIR, glyph_cache);
#endif
    return 0;
}

void font_registry_deinit(void)
{
    if (!s_reg.inited) {
        return;
    }
    for (int i = 0; i < s_reg.count; i++) {
        if (s_reg.entries[i].font) {
            lv_freetype_font_delete(s_reg.entries[i].font);
            s_reg.entries[i].font = NULL;
        }
    }
    s_reg.count = 0;
#if !(defined(LV_USE_FREETYPE) && LV_USE_FREETYPE && (LVGL_VERSION_MAJOR >= 9))
    lv_freetype_uninit();
#endif
    s_reg.inited = false;
}

const lv_font_t *font_get(font_role_t role, int base_px)
{
    if (role < 0 || role >= FONT_ROLE_COUNT) {
        log_error("font_registry: invalid role %d", (int)role);
        return LV_FONT_DEFAULT;
    }
#ifdef EPASS_BIGSCREEN_LITE
    /* Share Sans face & glyph cache for TITLE/DISPLAY in big-screen lite firmware */
    if (role == FONT_TITLE || role == FONT_DISPLAY) {
        role = FONT_BODY;
    }
#endif
    if (!s_reg.inited && font_registry_init() != 0) {
        return LV_FONT_DEFAULT;
    }

    int px = S(base_px);

    // 命中缓存
    for (int i = 0; i < s_reg.count; i++) {
        if (s_reg.entries[i].role == role && s_reg.entries[i].px == px) {
            return s_reg.entries[i].font;
        }
    }

    if (s_reg.count >= FONT_CACHE_MAX) {
        log_error("font_registry: cache full (%d), reusing default", FONT_CACHE_MAX);
        return LV_FONT_DEFAULT;
    }

    char path[256];
    resolve_font_path(&s_faces[role], path, sizeof(path));

    lv_font_t *font = lv_freetype_font_create(
        path,
        LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
        (uint32_t)px,
        s_faces[role].style);

    if (!font) {
        log_error("font_registry: failed to load %s @ %dpx", path, px);
        return LV_FONT_DEFAULT;
    }
    font_cache_entry_t *entry = &s_reg.entries[s_reg.count++];
    entry->role = role;
    entry->px = px;
    entry->font = font;
    int natural_height = font->line_height;

    // 收紧单行字体行高 (减少上下留白, 便于垂直居中)。多行角色 lh_pct=0 保持默认。
    if (s_faces[role].lh_pct > 0) {
        font->line_height = (px * s_faces[role].lh_pct) / 100;
    }

    // Tier 2B fallback 链：
    //   FONT_TITLE (宋体子集) -> FONT_BODY (完整黑体) -> FONT_ICON (FontAwesome)
    // 确保标题中若出现极生僻字/繁体/日文汉字，自动无缝回落至完整思源黑体而不出豆腐块。
    if (role == FONT_TITLE) {
        font->fallback = font_get(FONT_BODY, base_px);
    } else if (role != FONT_ICON) {
        font->fallback = font_get(FONT_ICON, base_px);
    }

    entry->natural = *font;
    entry->natural.line_height = natural_height;

    log_info("font_registry: loaded role=%d %s @ %dpx", (int)role, s_faces[role].filename, px);
    return font;
}

const lv_font_t *font_natural_metrics(const lv_font_t *font)
{
    for (int i = 0; i < s_reg.count; ++i)
        if (s_reg.entries[i].font == font) return &s_reg.entries[i].natural;
    return font;
}
