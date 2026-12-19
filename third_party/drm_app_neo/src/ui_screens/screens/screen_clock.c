#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#include "screen_clock.h"

#include "screen_manager.h"
#include "screen_common.h"
#include "ui_metrics.h"
#include "ui_screens/handoff.h"
#include "soft_clock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int64_t days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153U * (unsigned)(m + (m > 2 ? -3 : 9)) + 2U) / 5U + (unsigned)d - 1U;
    unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return (int64_t)era * 146097LL + (int64_t)doe - 719468LL;
}

static int days_in_month(int year, int mon1)
{
    static const int md[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (mon1 < 1 || mon1 > 12) return 30;
    int d = md[mon1 - 1];
    if (mon1 == 2 && ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0))) d = 29;
    return d;
}

static void civil_from_days(int64_t z, int *y_out, int *m_out, int *d_out)
{
    z += 719468LL;
    int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    unsigned doe = (unsigned)(z - era * 146097LL);
    unsigned yoe = (doe - doe / 1460U + doe / 36524U - doe / 146096U) / 365U;
    int64_t y = (int64_t)yoe + era * 400LL;
    unsigned doy = doe - (365U * yoe + yoe / 4U - yoe / 100U);
    unsigned mp = (5U * doy + 2U) / 153U;
    unsigned d = doy - (153U * mp + 2U) / 5U + 1U;
    unsigned m = mp + (mp < 10U ? 3U : (unsigned)-9);
    y += (m <= 2U);
    *y_out = (int)y;
    *m_out = (int)m;
    *d_out = (int)d;
}

enum { BACK, AUTO, YEAR, MONTH, DAY, HOUR, MINUTE, SAVE, ROWS };
static const char *const names[] = {
    "返回设置", "自动校时", "年", "月", "日", "时", "分", "保存日期和时间",
};
static struct {
    lv_obj_t *row[ROWS], *value[ROWS], *note;
    int focus, offset;
    bool editing, valid;
    struct tm draft;
    uint32_t checked;
} view;

static bool read_settings(int *automatic, int *offset)
{
    *automatic = 1;
    *offset = (int)soft_clock_get_tz() * 60;
    return soft_clock_is_set();
}

static bool read_clock(struct tm *local, int *automatic, int *offset)
{
    bool valid = read_settings(automatic, offset);
    if (!valid) return false;
    int64_t loc = (int64_t)soft_clock_now_epoch() + (int64_t)(*offset) * 60LL;
    int64_t days = (loc >= 0) ? (loc / 86400LL) : ((loc - 86399LL) / 86400LL);
    int64_t sod = loc - days * 86400LL;
    int y = 2026, m = 1, d = 1;
    civil_from_days(days, &y, &m, &d);
    memset(local, 0, sizeof(*local));
    local->tm_year = y - 1900;
    local->tm_mon = m - 1;
    local->tm_mday = d;
    local->tm_hour = (int)(sod / 3600LL);
    local->tm_min = (int)((sod % 3600LL) / 60LL);
    local->tm_sec = (int)(sod % 60LL);
    return local->tm_year >= 120 && local->tm_year < 200;
}

void screen_clock_timestamp(uint32_t ts, char text[16])
{
    int64_t loc = (int64_t)ts + (int64_t)soft_clock_get_tz() * 3600LL;
    int64_t days = loc / 86400LL;
    int64_t sod = loc - days * 86400LL;
    int y = 2026, m = 1, d = 1;
    civil_from_days(days, &y, &m, &d);
    if (y < 2020) strcpy(text, "时间未知");
    else snprintf(text, 16, "%02d-%02d %02d:%02d", m, d, (int)(sod / 3600LL), (int)((sod % 3600LL) / 60LL));
}

void screen_clock_text(char text[6])
{
    char hm[16];
    soft_clock_format_hm(hm, sizeof(hm));
    memcpy(text, hm, 5);
    text[5] = '\0';
}

static bool control(const char *command)
{
    (void)command;
    return true;
}

static void field_value(int item, int value)
{
    char text[24];
    snprintf(text, sizeof(text), "%02d", value);
    if (strcmp(lv_label_get_text(view.value[item]), text)) lv_label_set_text(view.value[item], text);
}

static void render(void)
{
    for (int item = 0; item < ROWS; ++item) hf_row_selected(view.row[item], item == view.focus);
    if (!view.valid && !view.editing) {
        for (int item = YEAR; item <= MINUTE; ++item) {
            if (strcmp(lv_label_get_text(view.value[item]), "--")) lv_label_set_text(view.value[item], "--");
        }
        return;
    }
    field_value(YEAR, view.draft.tm_year + 1900);
    field_value(MONTH, view.draft.tm_mon + 1);
    field_value(DAY, view.draft.tm_mday);
    field_value(HOUR, view.draft.tm_hour);
    field_value(MINUTE, view.draft.tm_min);
}

static void change_field(int step)
{
    struct tm *d = &view.draft;
    switch (view.focus) {
    case YEAR: d->tm_year = LV_CLAMP(120, d->tm_year + step, 199); break;
    case MONTH: d->tm_mon = LV_CLAMP(0, d->tm_mon + step, 11); break;
    case DAY: d->tm_mday = LV_CLAMP(1, d->tm_mday + step, 31); break;
    case HOUR: d->tm_hour = (d->tm_hour + step + 24) % 24; break;
    case MINUTE: d->tm_min = (d->tm_min + step + 60) % 60; break;
    }
    int max_d = days_in_month(d->tm_year + 1900, d->tm_mon + 1);
    d->tm_mday = LV_MIN(max_d, d->tm_mday);
}

static void refresh(void)
{
    struct tm local;
    int automatic, offset;
    view.valid = read_clock(&local, &automatic, &offset);
    const char *policy = automatic < 0 ? "—" : automatic ? "开" : "关";
    if (strcmp(lv_label_get_text(view.value[AUTO]), policy)) lv_label_set_text(view.value[AUTO], policy);
    if (!view.editing && view.valid) {
        view.draft = local;
        view.offset = offset;
    }
    if (!view.editing) render();
}

static void enter(lv_event_t *event)
{
    (void)event;
    int automatic;
    view.editing = false;
    if (!read_clock(&view.draft, &automatic, &view.offset))
        view.draft = (struct tm){.tm_year = atoi(&__DATE__[7]) - 1900, .tm_mday = 1};
    lv_label_set_text(view.note, "开启后，连接 App 或管理网页时自动校时。");
    view.focus = AUTO;
    refresh();
    render();
}

lv_obj_t *screen_clock_create(void)
{
    lv_obj_t *root = ui_screen_root();
    lv_obj_t *panel = hf_panel(root, 17, 70, 326, 500, LV_OPA_COVER);
    hf_label_unclipped(panel, 14, 12, 292, UI_FONT_TITLE, "日期和时间");
    for (int i = 0; i < ROWS; ++i) {
        view.row[i] = hf_row(panel, 9, 53 + i * 42, 308, 42);
        hf_center_label(hf_label_unclipped(view.row[i], 10, 0, 190, UI_FONT_BODY, names[i]), 10, 21);
        view.value[i] = hf_label_unclipped(view.row[i], 196, 0, 98, UI_FONT_BODY, "");
        lv_obj_set_style_text_align(view.value[i], LV_TEXT_ALIGN_RIGHT, 0);
        hf_center_label(view.value[i], 196, 21);
    }
    view.note = hf_label(panel, 14, 409, 292, UI_FONT_META, "");
    lv_obj_add_event_cb(root, enter, LV_EVENT_SCREEN_LOAD_START, NULL);
    return root;
}

bool screen_clock_key(uint32_t key)
{
    if (key == LV_KEY_ESC) {
        if (!view.editing) screen_show(SCREEN_SETTINGS);
        else enter(NULL);
        return true;
    }
    if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT) {
        int step = key == LV_KEY_LEFT ? -1 : 1;
        if (view.editing && view.focus >= YEAR && view.focus <= MINUTE) change_field(step);
        else view.focus = LV_CLAMP(BACK, view.focus + step, SAVE);
    } else if (key == LV_KEY_ENTER) {
        if (view.focus == BACK) { screen_show(SCREEN_SETTINGS); return true; }
        if (view.focus == AUTO) {
            if (!control("time-policy toggle"))
                lv_label_set_text(view.note, "无法修改自动校时，请重试。");
            else lv_label_set_text(view.note, "开启后，连接 App 或管理网页时自动校时。");
        } else if (view.focus < SAVE) {
            if (view.editing) ++view.focus;
            else {
                view.editing = true;
                int offset = view.offset;
                int absolute = abs(offset);
                lv_label_set_text_fmt(view.note, "UTC%c%02d:%02d　滑动调整，轻触下一项，长按取消。",
                                      offset < 0 ? '-' : '+', absolute / 60, absolute % 60);
            }
        } else if (view.editing) {
            int64_t days = days_from_civil(view.draft.tm_year + 1900, view.draft.tm_mon + 1, view.draft.tm_mday);
            int64_t local_sec = days * 86400LL + (int64_t)view.draft.tm_hour * 3600LL + (int64_t)view.draft.tm_min * 60LL;
            int64_t epoch = local_sec - (int64_t)view.offset * 60LL;
            if (epoch > 0) {
                soft_clock_set((uint64_t)epoch, (int8_t)(view.offset / 60));
                view.editing = false;
                lv_label_set_text(view.note, "日期和时间已保存。");
            } else {
                lv_label_set_text(view.note, "无法保存时间，请重试。");
            }
        } else lv_label_set_text(view.note, "请先选择年、月、日或时间进行设置。");
    } else return false;
    render();
    return true;
}

void screen_clock_tick(void)
{
    if (lv_tick_elaps(view.checked) < 500) return;
    view.checked = lv_tick_get();
    refresh();
}
