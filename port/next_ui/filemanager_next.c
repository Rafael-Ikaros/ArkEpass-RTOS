/*
 * FreeRTOS File Manager backend for ArkEPass Next (ui/filemanager.h).
 * Lists mounted EPASS-NAND (/mnt/epass-data) or SD (/sd) plus ROMFS fallback,
 * sorted folders-first, and launches associated native apps on selection.
 */

#include "ui/filemanager.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bsp_mmc.h"
#include "epass_apps/epass_apps_rtos.h"
#include "ui_screens/ui_services.h"

#define FM_MAX_ENTRIES 128

typedef struct {
    char name[128];
    bool directory;
} fm_entry_t;

static fm_entry_t s_entries[FM_MAX_ENTRIES];
static int  s_count = 0;
static int  s_selected = 0;
static char s_root[128] = "/mnt/epass-data";
static char s_current[256] = "/mnt/epass-data";
static char s_status[64] = "";

static int cmp_entry(const void *a, const void *b)
{
    const fm_entry_t *ea = (const fm_entry_t *)a;
    const fm_entry_t *eb = (const fm_entry_t *)b;
    if (ea->directory != eb->directory) {
        return ea->directory ? -1 : 1;
    }
    int c = strcasecmp(ea->name, eb->name);
    return c ? c : strcmp(ea->name, eb->name);
}

static void scan_dir(const char *path)
{
    s_count = 0;
    s_status[0] = '\0';

    /* Entry 0 is always "返回上级" / "返回主菜单" */
    snprintf(s_entries[0].name, sizeof(s_entries[0].name),
             (strcmp(path, s_root) == 0) ? "返回主菜单" : ".. (返回上级)");
    s_entries[0].directory = true;
    s_count = 1;

    DIR *d = opendir(path);
    if (!d) {
        snprintf(s_status, sizeof(s_status), "无法打开目录");
        s_selected = 0;
        return;
    }

    struct dirent *ent;
    while (s_count < FM_MAX_ENTRIES && (ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' &&
            (ent->d_name[1] == '\0' || (ent->d_name[1] == '.' && ent->d_name[2] == '\0'))) {
            continue;
        }
        if (strncmp(ent->d_name, "epass_cfg_", 10) == 0) {
            continue;
        }
        snprintf(s_entries[s_count].name, sizeof(s_entries[0].name), "%s", ent->d_name);
        s_entries[s_count].directory = (ent->d_type == DT_DIR);
        s_count++;
    }
    closedir(d);

    if (s_count > 2) {
        qsort(&s_entries[1], (size_t)(s_count - 1), sizeof(fm_entry_t), cmp_entry);
    }
    if (s_selected >= s_count) {
        s_selected = s_count > 0 ? s_count - 1 : 0;
    }
}

void filemanager_init(apps_t *apps)
{
    (void)apps;
}

void filemanager_enter(void)
{
    const char *base = "/root/res/fallback";
    const mmc_card_info_t *sd = bsp_mmc_get_info();
    DIR *probe = NULL;
    if (sd && sd->sector_count > 0U && (probe = opendir("/sd")) != NULL) {
        closedir(probe);
        base = "/sd";
    } else if ((probe = opendir("/mnt/epass-data")) != NULL) {
        closedir(probe);
        base = "/mnt/epass-data";
    }
    snprintf(s_root, sizeof(s_root), "%s", base);
    snprintf(s_current, sizeof(s_current), "%s", base);
    s_selected = 0;
    scan_dir(s_current);
}

void filemanager_leave(void)
{
}

bool filemanager_poll(void)
{
    return false;
}

void filemanager_move(int delta)
{
    if (s_count <= 0) return;
    int next = s_selected + delta;
    if (next < 0) next = 0;
    if (next >= s_count) next = s_count - 1;
    s_selected = next;
}

bool filemanager_open(void)
{
    if (s_selected < 0 || s_selected >= s_count) {
        return true;
    }
    if (s_selected == 0) {
        if (strcmp(s_current, s_root) == 0) {
            return false; /* Back to Main Menu */
        }
        char *slash = strrchr(s_current, '/');
        if (slash && slash > s_current) {
            *slash = '\0';
        } else {
            snprintf(s_current, sizeof(s_current), "%s", s_root);
        }
        s_selected = 0;
        scan_dir(s_current);
        return true;
    }

    const fm_entry_t *e = &s_entries[s_selected];
    if (e->directory) {
        char next[256];
        snprintf(next, sizeof(next), "%s/%s", s_current, e->name);
        snprintf(s_current, sizeof(s_current), "%s", next);
        s_selected = 0;
        scan_dir(s_current);
        return true;
    }

    if (epass_apps_try_launch_by_file(s_current, e->name) == 0) {
        snprintf(s_status, sizeof(s_status), "正在打开...");
    } else {
        snprintf(s_status, sizeof(s_status), "暂不支持该文件");
    }
    return true;
}

int filemanager_count(void) { return s_count; }
int filemanager_index(void) { return s_selected; }

const char *filemanager_name(int index, bool *directory)
{
    if (index < 0 || index >= s_count) {
        if (directory) *directory = false;
        return "";
    }
    if (directory) *directory = s_entries[index].directory;
    return s_entries[index].name;
}

const char *filemanager_path(void)   { return s_current; }
const char *filemanager_status(void) { return s_status; }
