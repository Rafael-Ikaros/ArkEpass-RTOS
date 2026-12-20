#pragma once

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils/cJSON.h"

/*
 * Pure, host-testable Bilibili API/HTTP/Danmaku parsing helpers for the
 * on-device mbedTLS QR-login Bilibili client.
 */

#define BILI_MAX_ITEMS 16
#define BILI_MAX_DM    200

typedef struct {
    char     bvid[24];
    uint64_t cid;
    char     title[96];
    char     author[48];
    char     pic[192];
    uint32_t duration_s;
    uint32_t views;
    uint32_t likes;
} bili_video_item_t;

typedef struct {
    char     bvid[24];
    uint64_t cid;
    char     title[128];
    char     author[48];
    char     pic[192];
    char     desc[256];
    uint32_t duration_s;
    uint32_t views;
    uint32_t likes;
    uint32_t coins;
    uint32_t favs;
    uint32_t danmaku;
} bili_video_detail_t;

typedef struct {
    bool     is_login;
    char     uname[48];
    uint64_t mid;
    int      level;
    int      vip_status;
    int      money_x10;
} bili_nav_info_t;

typedef struct {
    uint32_t time_ms;
    uint32_t color;
    uint8_t  mode;
    char     text[64];
} bili_dm_item_t;

typedef struct {
    bool     is_https;
    char     host[128];
    uint16_t port;
    char     path[512];
} bili_url_t;

static inline void bili_fmt_count(uint32_t n, char *buf, size_t sz)
{
    if (!buf || sz == 0U) return;
    if (n >= 100000000U) {
        snprintf(buf, sz, "%lu.%lu亿",
                 (unsigned long)(n / 100000000U),
                 (unsigned long)((n % 100000000U) / 10000000U));
    } else if (n >= 10000U) {
        snprintf(buf, sz, "%lu.%lu万",
                 (unsigned long)(n / 10000U),
                 (unsigned long)((n % 10000U) / 1000U));
    } else {
        snprintf(buf, sz, "%lu", (unsigned long)n);
    }
}

static inline uint32_t bili_parse_duration_text(const char *s)
{
    if (!s || !s[0]) return 0U;
    uint32_t parts[3] = {0, 0, 0};
    int cnt = 0;
    const char *p = s;
    while (*p && cnt < 3) {
        while (*p && !isdigit((unsigned char)*p)) p++;
        if (!*p) break;
        parts[cnt++] = (uint32_t)strtoul(p, (char **)&p, 10);
        if (*p == ':') p++;
    }
    if (cnt == 3) return parts[0] * 3600U + parts[1] * 60U + parts[2];
    if (cnt == 2) return parts[0] * 60U + parts[1];
    if (cnt == 1) return parts[0];
    return 0U;
}

static inline uint32_t bili_parse_cn_count(const char *s)
{
    if (!s || !s[0]) return 0U;
    char *end = NULL;
    double v = strtod(s, &end);
    if (v < 0.0) v = 0.0;
    if (end && strstr(end, "万") != NULL) {
        return (uint32_t)(v * 10000.0);
    }
    if (end && strstr(end, "亿") != NULL) {
        return (uint32_t)(v * 100000000.0);
    }
    return (uint32_t)v;
}

static inline bool bili_parse_url(const char *url, bili_url_t *out)
{
    if (!url || !out) return false;
    memset(out, 0, sizeof(*out));

    const char *p = url;
    if (strncmp(p, "https://", 8) == 0) {
        out->is_https = true;
        out->port = 443U;
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        out->is_https = false;
        out->port = 80U;
        p += 7;
    } else {
        return false;
    }

    const char *slash = strchr(p, '/');
    size_t host_len = slash ? (size_t)(slash - p) : strlen(p);
    if (host_len == 0U || host_len >= sizeof(out->host)) {
        return false;
    }

    const char *colon = (const char *)memchr(p, ':', host_len);
    if (colon) {
        size_t hlen = (size_t)(colon - p);
        if (hlen == 0U || hlen >= sizeof(out->host)) return false;
        memcpy(out->host, p, hlen);
        out->host[hlen] = '\0';
        int pt = atoi(colon + 1);
        if (pt <= 0 || pt > 65535) return false;
        out->port = (uint16_t)pt;
    } else {
        memcpy(out->host, p, host_len);
        out->host[host_len] = '\0';
    }

    if (slash) {
        snprintf(out->path, sizeof(out->path), "%s", slash);
    } else {
        snprintf(out->path, sizeof(out->path), "/");
    }
    return true;
}

static inline void bili_extract_cookie_kv(const char *headers, const char *key,
                                          char *out_val, size_t out_sz)
{
    if (!headers || !key || !out_val || out_sz == 0U) return;
    size_t klen = strlen(key);
    const char *p = headers;
    while (*p) {
        const char *line_end = strstr(p, "\r\n");
        size_t llen = line_end ? (size_t)(line_end - p) : strlen(p);
        if (llen > 12U &&
            (tolower((unsigned char)p[0]) == 's') &&
            (tolower((unsigned char)p[1]) == 'e') &&
            (tolower((unsigned char)p[2]) == 't') &&
            (p[3] == '-') &&
            (tolower((unsigned char)p[4]) == 'c')) {
            const char *colon = (const char *)memchr(p, ':', llen);
            if (colon) {
                const char *v = colon + 1;
                while (v < p + llen && (*v == ' ' || *v == '\t')) v++;
                if ((size_t)((p + llen) - v) > klen + 1U &&
                    strncmp(v, key, klen) == 0 && v[klen] == '=') {
                    v += klen + 1U;
                    const char *semi = (const char *)memchr(v, ';', (size_t)((p + llen) - v));
                    size_t vlen = semi ? (size_t)(semi - v) : (size_t)((p + llen) - v);
                    if (vlen >= out_sz) vlen = out_sz - 1U;
                    memcpy(out_val, v, vlen);
                    out_val[vlen] = '\0';
                    return;
                }
            }
        }
        if (!line_end) break;
        p = line_end + 2;
    }
}

static inline bool bili_extract_cookie_from_hdr(const char *cookie_hdr, const char *key,
                                                char *out_val, size_t out_sz)
{
    if (!cookie_hdr || !key || !out_val || out_sz == 0U) return false;
    out_val[0] = '\0';
    size_t klen = strlen(key);
    const char *p = cookie_hdr;
    while (*p) {
        while (*p == ' ' || *p == ';') p++;
        if (!*p) break;
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1U;
            const char *semi = strchr(v, ';');
            size_t vlen = semi ? (size_t)(semi - v) : strlen(v);
            if (vlen >= out_sz) vlen = out_sz - 1U;
            memcpy(out_val, v, vlen);
            out_val[vlen] = '\0';
            return out_val[0] != '\0';
        }
        const char *semi = strchr(p, ';');
        if (!semi) break;
        p = semi + 1;
    }
    return false;
}

static inline bool bili_parse_qr_generate(const char *json,
                                          char *out_url, size_t url_sz,
                                          char *out_key, size_t key_sz)
{
    if (!json || !out_url || !out_key) return false;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    bool ok = false;
    cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsNumber(code) && code->valueint == 0 && cJSON_IsObject(data)) {
        cJSON *u = cJSON_GetObjectItemCaseSensitive(data, "url");
        cJSON *k = cJSON_GetObjectItemCaseSensitive(data, "qrcode_key");
        if (cJSON_IsString(u) && u->valuestring &&
            cJSON_IsString(k) && k->valuestring) {
            snprintf(out_url, url_sz, "%s", u->valuestring);
            snprintf(out_key, key_sz, "%s", k->valuestring);
            ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}

/* Returns poll status code: 0=confirmed, 86101=unscanned, 86090=scanned, 86038=expired, -1=err */
static inline int bili_parse_qr_poll(const char *json, char *out_msg, size_t msg_sz)
{
    if (!json) return -1;
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    int status = -1;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(data)) {
        cJSON *sc = cJSON_GetObjectItemCaseSensitive(data, "code");
        cJSON *sm = cJSON_GetObjectItemCaseSensitive(data, "message");
        if (cJSON_IsNumber(sc)) {
            status = sc->valueint;
        }
        if (out_msg && msg_sz > 0U) {
            snprintf(out_msg, msg_sz, "%s",
                     (cJSON_IsString(sm) && sm->valuestring) ? sm->valuestring : "");
        }
    }
    cJSON_Delete(root);
    return status;
}

static inline bool bili_parse_nav(const char *json, bili_nav_info_t *out)
{
    if (!json || !out) return false;
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    bool ok = false;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(data)) {
        cJSON *is_login = cJSON_GetObjectItemCaseSensitive(data, "isLogin");
        out->is_login = cJSON_IsTrue(is_login);
        if (out->is_login) {
            cJSON *uname = cJSON_GetObjectItemCaseSensitive(data, "uname");
            cJSON *mid   = cJSON_GetObjectItemCaseSensitive(data, "mid");
            cJSON *money = cJSON_GetObjectItemCaseSensitive(data, "money");
            cJSON *vip   = cJSON_GetObjectItemCaseSensitive(data, "vipStatus");
            cJSON *lvobj = cJSON_GetObjectItemCaseSensitive(data, "level_info");
            if (cJSON_IsString(uname) && uname->valuestring) {
                snprintf(out->uname, sizeof(out->uname), "%s", uname->valuestring);
            }
            if (cJSON_IsNumber(mid)) out->mid = (uint64_t)mid->valuedouble;
            if (cJSON_IsNumber(money)) out->money_x10 = (int)(money->valuedouble * 10.0 + 0.5);
            if (cJSON_IsNumber(vip)) out->vip_status = vip->valueint;
            if (cJSON_IsObject(lvobj)) {
                cJSON *cl = cJSON_GetObjectItemCaseSensitive(lvobj, "current_level");
                if (cJSON_IsNumber(cl)) out->level = cl->valueint;
            }
        }
        ok = true;
    }
    cJSON_Delete(root);
    return ok;
}

static inline bool bili_parse_spi_buvid3(const char *json, char *out_b3, size_t sz)
{
    if (!json || !out_b3 || sz == 0U) return false;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    bool ok = false;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *b3 = data ? cJSON_GetObjectItemCaseSensitive(data, "b_3") : NULL;
    if (cJSON_IsString(b3) && b3->valuestring && b3->valuestring[0]) {
        snprintf(out_b3, sz, "%s", b3->valuestring);
        ok = true;
    }
    cJSON_Delete(root);
    return ok;
}

static inline int bili_parse_api_code(const char *json, char *out_msg, size_t msg_sz)
{
    if (!json) return -999;
    cJSON *root = cJSON_Parse(json);
    if (!root) return -999;
    int rc = -999;
    cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    cJSON *msg  = cJSON_GetObjectItemCaseSensitive(root, "message");
    if (cJSON_IsNumber(code)) rc = code->valueint;
    if (out_msg && msg_sz > 0U) {
        snprintf(out_msg, msg_sz, "%s",
                 (cJSON_IsString(msg) && msg->valuestring) ? msg->valuestring : "");
    }
    cJSON_Delete(root);
    return rc;
}

static inline void bili_copy_pic_url(const cJSON *obj, char *out, size_t out_sz)
{
    if (!obj || !out || out_sz < 16U) return;
    out[0] = '\0';
    cJSON *p = cJSON_GetObjectItemCaseSensitive(obj, "pic");
    if (!cJSON_IsString(p) || !p->valuestring || !p->valuestring[0]) {
        p = cJSON_GetObjectItemCaseSensitive(obj, "cover");
    }
    if (!cJSON_IsString(p) || !p->valuestring || !p->valuestring[0]) return;
    const char *s = p->valuestring;
    if (strncmp(s, "//", 2) == 0) {
        snprintf(out, out_sz, "https:%s", s);
    } else if (strncmp(s, "http://", 7) == 0) {
        snprintf(out, out_sz, "https://%s", s + 7);
    } else {
        snprintf(out, out_sz, "%s", s);
    }
}

/* Parses data.list[] used by popular, ranking/v2, and history/toview */
static inline int bili_parse_popular_list(const char *json,
                                          bili_video_item_t *items, int max_items)
{
    if (!json || !items || max_items <= 0) return -1;
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    int count = 0;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *list = data ? cJSON_GetObjectItemCaseSensitive(data, "list") : NULL;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (count >= max_items) break;
        if (!cJSON_IsObject(it)) continue;
        cJSON *bvid  = cJSON_GetObjectItemCaseSensitive(it, "bvid");
        cJSON *cid   = cJSON_GetObjectItemCaseSensitive(it, "cid");
        cJSON *title = cJSON_GetObjectItemCaseSensitive(it, "title");
        cJSON *dur   = cJSON_GetObjectItemCaseSensitive(it, "duration");
        cJSON *owner = cJSON_GetObjectItemCaseSensitive(it, "owner");
        cJSON *stat  = cJSON_GetObjectItemCaseSensitive(it, "stat");
        if (!cJSON_IsString(bvid) || !bvid->valuestring || !bvid->valuestring[0]) {
            continue;
        }
        bili_video_item_t *v = &items[count];
        memset(v, 0, sizeof(*v));
        snprintf(v->bvid, sizeof(v->bvid), "%s", bvid->valuestring);
        v->cid = cJSON_IsNumber(cid) ? (uint64_t)cid->valuedouble : 0ULL;
        snprintf(v->title, sizeof(v->title), "%s",
                 (cJSON_IsString(title) && title->valuestring) ? title->valuestring : v->bvid);
        bili_copy_pic_url(it, v->pic, sizeof(v->pic));
        v->duration_s = cJSON_IsNumber(dur) ? (uint32_t)dur->valueint : 0U;
        if (cJSON_IsObject(owner)) {
            cJSON *nm = cJSON_GetObjectItemCaseSensitive(owner, "name");
            snprintf(v->author, sizeof(v->author), "%s",
                     (cJSON_IsString(nm) && nm->valuestring) ? nm->valuestring : "UP");
        }
        if (cJSON_IsObject(stat)) {
            cJSON *vw = cJSON_GetObjectItemCaseSensitive(stat, "view");
            cJSON *lk = cJSON_GetObjectItemCaseSensitive(stat, "like");
            v->views = cJSON_IsNumber(vw) ? (uint32_t)vw->valuedouble : 0U;
            v->likes = cJSON_IsNumber(lk) ? (uint32_t)lk->valuedouble : 0U;
        }
        count++;
    }
    cJSON_Delete(root);
    return count;
}

/* Parses /x/web-interface/index/top/rcmd -> data.item[] */
static inline int bili_parse_rcmd_list(const char *json,
                                       bili_video_item_t *items, int max_items)
{
    if (!json || !items || max_items <= 0) return -1;
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    int count = 0;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *list = data ? cJSON_GetObjectItemCaseSensitive(data, "item") : NULL;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (count >= max_items) break;
        if (!cJSON_IsObject(it)) continue;
        cJSON *bvid  = cJSON_GetObjectItemCaseSensitive(it, "bvid");
        cJSON *cid   = cJSON_GetObjectItemCaseSensitive(it, "cid");
        cJSON *title = cJSON_GetObjectItemCaseSensitive(it, "title");
        cJSON *dur   = cJSON_GetObjectItemCaseSensitive(it, "duration");
        cJSON *owner = cJSON_GetObjectItemCaseSensitive(it, "owner");
        cJSON *stat  = cJSON_GetObjectItemCaseSensitive(it, "stat");
        if (!cJSON_IsString(bvid) || !bvid->valuestring || !bvid->valuestring[0]) {
            continue;
        }
        bili_video_item_t *v = &items[count];
        memset(v, 0, sizeof(*v));
        snprintf(v->bvid, sizeof(v->bvid), "%s", bvid->valuestring);
        v->cid = cJSON_IsNumber(cid) ? (uint64_t)cid->valuedouble : 0ULL;
        snprintf(v->title, sizeof(v->title), "%s",
                 (cJSON_IsString(title) && title->valuestring) ? title->valuestring : v->bvid);
        bili_copy_pic_url(it, v->pic, sizeof(v->pic));
        v->duration_s = cJSON_IsNumber(dur) ? (uint32_t)dur->valueint : 0U;
        if (cJSON_IsObject(owner)) {
            cJSON *nm = cJSON_GetObjectItemCaseSensitive(owner, "name");
            snprintf(v->author, sizeof(v->author), "%s",
                     (cJSON_IsString(nm) && nm->valuestring) ? nm->valuestring : "UP");
        }
        if (cJSON_IsObject(stat)) {
            cJSON *vw = cJSON_GetObjectItemCaseSensitive(stat, "view");
            cJSON *lk = cJSON_GetObjectItemCaseSensitive(stat, "like");
            v->views = cJSON_IsNumber(vw) ? (uint32_t)vw->valuedouble : 0U;
            v->likes = cJSON_IsNumber(lk) ? (uint32_t)lk->valuedouble : 0U;
        }
        count++;
    }
    cJSON_Delete(root);
    return count;
}

/* Parses /x/polymer/web-dynamic/v1/feed/all?type=video -> data.items[] */
static inline int bili_parse_dynamic_list(const char *json,
                                          bili_video_item_t *items, int max_items)
{
    if (!json || !items || max_items <= 0) return -1;
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    int count = 0;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *list = data ? cJSON_GetObjectItemCaseSensitive(data, "items") : NULL;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (count >= max_items) break;
        cJSON *mods = cJSON_GetObjectItemCaseSensitive(it, "modules");
        cJSON *auth = mods ? cJSON_GetObjectItemCaseSensitive(mods, "module_author") : NULL;
        cJSON *mdyn = mods ? cJSON_GetObjectItemCaseSensitive(mods, "module_dynamic") : NULL;
        cJSON *maj  = mdyn ? cJSON_GetObjectItemCaseSensitive(mdyn, "major") : NULL;
        cJSON *arc  = maj  ? cJSON_GetObjectItemCaseSensitive(maj, "archive") : NULL;
        if (!cJSON_IsObject(arc)) continue;
        cJSON *bvid  = cJSON_GetObjectItemCaseSensitive(arc, "bvid");
        cJSON *title = cJSON_GetObjectItemCaseSensitive(arc, "title");
        cJSON *dtxt  = cJSON_GetObjectItemCaseSensitive(arc, "duration_text");
        cJSON *stat  = cJSON_GetObjectItemCaseSensitive(arc, "stat");
        if (!cJSON_IsString(bvid) || !bvid->valuestring || !bvid->valuestring[0]) continue;

        bili_video_item_t *v = &items[count];
        memset(v, 0, sizeof(*v));
        snprintf(v->bvid, sizeof(v->bvid), "%s", bvid->valuestring);
        snprintf(v->title, sizeof(v->title), "%s",
                 (cJSON_IsString(title) && title->valuestring) ? title->valuestring : v->bvid);
        bili_copy_pic_url(arc, v->pic, sizeof(v->pic));
        if (cJSON_IsString(dtxt) && dtxt->valuestring) {
            v->duration_s = bili_parse_duration_text(dtxt->valuestring);
        }
        if (cJSON_IsObject(auth)) {
            cJSON *nm = cJSON_GetObjectItemCaseSensitive(auth, "name");
            snprintf(v->author, sizeof(v->author), "%s",
                     (cJSON_IsString(nm) && nm->valuestring) ? nm->valuestring : "UP");
        }
        if (cJSON_IsObject(stat)) {
            cJSON *pl = cJSON_GetObjectItemCaseSensitive(stat, "play");
            if (cJSON_IsString(pl) && pl->valuestring) {
                v->views = bili_parse_cn_count(pl->valuestring);
            }
        }
        count++;
    }
    cJSON_Delete(root);
    return count;
}

/* Parses /x/web-interface/history/cursor?type=archive -> data.list[] */
static inline int bili_parse_history_list(const char *json,
                                          bili_video_item_t *items, int max_items)
{
    if (!json || !items || max_items <= 0) return -1;
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    int count = 0;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *list = data ? cJSON_GetObjectItemCaseSensitive(data, "list") : NULL;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (count >= max_items) break;
        cJSON *hist = cJSON_GetObjectItemCaseSensitive(it, "history");
        cJSON *bvid = hist ? cJSON_GetObjectItemCaseSensitive(hist, "bvid") : NULL;
        cJSON *cid  = hist ? cJSON_GetObjectItemCaseSensitive(hist, "cid") : NULL;
        if (!cJSON_IsString(bvid) || !bvid->valuestring || !bvid->valuestring[0]) continue;

        bili_video_item_t *v = &items[count];
        memset(v, 0, sizeof(*v));
        snprintf(v->bvid, sizeof(v->bvid), "%s", bvid->valuestring);
        v->cid = cJSON_IsNumber(cid) ? (uint64_t)cid->valuedouble : 0ULL;
        cJSON *title = cJSON_GetObjectItemCaseSensitive(it, "title");
        cJSON *auth  = cJSON_GetObjectItemCaseSensitive(it, "author_name");
        cJSON *dur   = cJSON_GetObjectItemCaseSensitive(it, "duration");
        snprintf(v->title, sizeof(v->title), "%s",
                 (cJSON_IsString(title) && title->valuestring) ? title->valuestring : v->bvid);
        snprintf(v->author, sizeof(v->author), "%s",
                 (cJSON_IsString(auth) && auth->valuestring) ? auth->valuestring : "UP");
        bili_copy_pic_url(it, v->pic, sizeof(v->pic));
        v->duration_s = cJSON_IsNumber(dur) ? (uint32_t)dur->valueint : 0U;
        count++;
    }
    cJSON_Delete(root);
    return count;
}

/* Parses /x/v3/fav/folder/created/list-all -> data.list[0].id */
static inline bool bili_parse_fav_folder_id(const char *json, uint64_t *out_media_id)
{
    if (!json || !out_media_id) return false;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    bool ok = false;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *list = data ? cJSON_GetObjectItemCaseSensitive(data, "list") : NULL;
    if (cJSON_IsArray(list) && cJSON_GetArraySize(list) > 0) {
        cJSON *first = cJSON_GetArrayItem(list, 0);
        cJSON *id = first ? cJSON_GetObjectItemCaseSensitive(first, "id") : NULL;
        if (cJSON_IsNumber(id) && id->valuedouble > 0.0) {
            *out_media_id = (uint64_t)id->valuedouble;
            ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}

/* Parses /x/v3/fav/resource/list -> data.medias[] */
static inline int bili_parse_fav_list(const char *json,
                                      bili_video_item_t *items, int max_items)
{
    if (!json || !items || max_items <= 0) return -1;
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    int count = 0;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *list = data ? cJSON_GetObjectItemCaseSensitive(data, "medias") : NULL;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (count >= max_items) break;
        cJSON *bvid  = cJSON_GetObjectItemCaseSensitive(it, "bvid");
        cJSON *title = cJSON_GetObjectItemCaseSensitive(it, "title");
        cJSON *dur   = cJSON_GetObjectItemCaseSensitive(it, "duration");
        cJSON *upper = cJSON_GetObjectItemCaseSensitive(it, "upper");
        cJSON *cnt   = cJSON_GetObjectItemCaseSensitive(it, "cnt_info");
        if (!cJSON_IsString(bvid) || !bvid->valuestring || !bvid->valuestring[0]) continue;

        bili_video_item_t *v = &items[count];
        memset(v, 0, sizeof(*v));
        snprintf(v->bvid, sizeof(v->bvid), "%s", bvid->valuestring);
        snprintf(v->title, sizeof(v->title), "%s",
                 (cJSON_IsString(title) && title->valuestring) ? title->valuestring : v->bvid);
        bili_copy_pic_url(it, v->pic, sizeof(v->pic));
        v->duration_s = cJSON_IsNumber(dur) ? (uint32_t)dur->valueint : 0U;
        if (cJSON_IsObject(upper)) {
            cJSON *nm = cJSON_GetObjectItemCaseSensitive(upper, "name");
            snprintf(v->author, sizeof(v->author), "%s",
                     (cJSON_IsString(nm) && nm->valuestring) ? nm->valuestring : "UP");
        }
        if (cJSON_IsObject(cnt)) {
            cJSON *pl = cJSON_GetObjectItemCaseSensitive(cnt, "play");
            v->views = cJSON_IsNumber(pl) ? (uint32_t)pl->valuedouble : 0U;
        }
        count++;
    }
    cJSON_Delete(root);
    return count;
}

/* Parses /x/web-interface/view?bvid=... -> full metadata + cid */
static inline bool bili_parse_video_view(const char *json, bili_video_detail_t *out)
{
    if (!json || !out) return false;
    memset(out, 0, sizeof(*out));
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    bool ok = false;
    cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsNumber(code) && code->valueint == 0 && cJSON_IsObject(data)) {
        cJSON *bvid  = cJSON_GetObjectItemCaseSensitive(data, "bvid");
        cJSON *cid   = cJSON_GetObjectItemCaseSensitive(data, "cid");
        cJSON *title = cJSON_GetObjectItemCaseSensitive(data, "title");
        cJSON *desc  = cJSON_GetObjectItemCaseSensitive(data, "desc");
        cJSON *dur   = cJSON_GetObjectItemCaseSensitive(data, "duration");
        cJSON *owner = cJSON_GetObjectItemCaseSensitive(data, "owner");
        cJSON *stat  = cJSON_GetObjectItemCaseSensitive(data, "stat");
        if (cJSON_IsString(bvid) && bvid->valuestring) {
            snprintf(out->bvid, sizeof(out->bvid), "%s", bvid->valuestring);
        }
        if (cJSON_IsNumber(cid)) out->cid = (uint64_t)cid->valuedouble;
        if (cJSON_IsString(title) && title->valuestring) {
            snprintf(out->title, sizeof(out->title), "%s", title->valuestring);
        }
        bili_copy_pic_url(data, out->pic, sizeof(out->pic));
        if (cJSON_IsString(desc) && desc->valuestring) {
            snprintf(out->desc, sizeof(out->desc), "%s", desc->valuestring);
        }
        if (cJSON_IsNumber(dur)) out->duration_s = (uint32_t)dur->valueint;
        if (cJSON_IsObject(owner)) {
            cJSON *nm = cJSON_GetObjectItemCaseSensitive(owner, "name");
            if (cJSON_IsString(nm) && nm->valuestring) {
                snprintf(out->author, sizeof(out->author), "%s", nm->valuestring);
            }
        }
        if (cJSON_IsObject(stat)) {
            cJSON *vw = cJSON_GetObjectItemCaseSensitive(stat, "view");
            cJSON *lk = cJSON_GetObjectItemCaseSensitive(stat, "like");
            cJSON *cn = cJSON_GetObjectItemCaseSensitive(stat, "coin");
            cJSON *fv = cJSON_GetObjectItemCaseSensitive(stat, "favorite");
            cJSON *dm = cJSON_GetObjectItemCaseSensitive(stat, "danmaku");
            if (cJSON_IsNumber(vw)) out->views   = (uint32_t)vw->valuedouble;
            if (cJSON_IsNumber(lk)) out->likes   = (uint32_t)lk->valuedouble;
            if (cJSON_IsNumber(cn)) out->coins   = (uint32_t)cn->valuedouble;
            if (cJSON_IsNumber(fv)) out->favs    = (uint32_t)fv->valuedouble;
            if (cJSON_IsNumber(dm)) out->danmaku = (uint32_t)dm->valuedouble;
        }
        ok = (out->cid != 0ULL);
    }
    cJSON_Delete(root);
    return ok;
}

static inline bool bili_parse_playurl_mp4(const char *json, char *out_url, size_t url_sz)
{
    if (!json || !out_url || url_sz == 0U) return false;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    bool ok = false;
    cJSON *data = cJSON_GetObjectItemCaseSensitive(root, "data");
    cJSON *durl = data ? cJSON_GetObjectItemCaseSensitive(data, "durl") : NULL;
    if (cJSON_IsArray(durl)) {
        cJSON *first = cJSON_GetArrayItem(durl, 0);
        cJSON *u = first ? cJSON_GetObjectItemCaseSensitive(first, "url") : NULL;
        if (cJSON_IsString(u) && u->valuestring && u->valuestring[0]) {
            snprintf(out_url, url_sz, "%s", u->valuestring);
            ok = true;
        }
    }
    cJSON_Delete(root);
    return ok;
}

static inline int bili_dm_cmp(const void *a, const void *b)
{
    const bili_dm_item_t *da = (const bili_dm_item_t *)a;
    const bili_dm_item_t *db = (const bili_dm_item_t *)b;
    if (da->time_ms < db->time_ms) return -1;
    if (da->time_ms > db->time_ms) return 1;
    return 0;
}

static inline void bili_xml_unescape(const char *src, size_t len, char *dst, size_t dst_sz)
{
    size_t i = 0, o = 0;
    while (i < len && o + 1U < dst_sz) {
        if (src[i] == '&') {
            if (i + 4U <= len && strncmp(src + i, "&lt;", 4) == 0) {
                dst[o++] = '<'; i += 4U; continue;
            }
            if (i + 4U <= len && strncmp(src + i, "&gt;", 4) == 0) {
                dst[o++] = '>'; i += 4U; continue;
            }
            if (i + 5U <= len && strncmp(src + i, "&amp;", 5) == 0) {
                dst[o++] = '&'; i += 5U; continue;
            }
            if (i + 6U <= len && strncmp(src + i, "&quot;", 6) == 0) {
                dst[o++] = '"'; i += 6U; continue;
            }
            if (i + 6U <= len && strncmp(src + i, "&apos;", 6) == 0) {
                dst[o++] = '\''; i += 6U; continue;
            }
        }
        unsigned char ch = (unsigned char)src[i++];
        if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
        dst[o++] = (char)ch;
    }
    dst[o] = '\0';
}

/* Parses inflated Bilibili XML danmaku (<d p="sec,mode,size,color,...">text</d>) and sorts by time_ms */
static inline int bili_parse_danmaku_xml(const char *xml, bili_dm_item_t *out, int max_items)
{
    if (!xml || !out || max_items <= 0) return 0;
    int count = 0;
    const char *p = xml;
    while (count < max_items) {
        const char *tag = strstr(p, "<d p=\"");
        if (!tag) break;
        const char *attr = tag + 6;
        const char *attr_end = strchr(attr, '"');
        if (!attr_end) break;
        const char *gt = strchr(attr_end, '>');
        if (!gt) break;
        const char *txt = gt + 1;
        const char *close = strstr(txt, "</d>");
        if (!close) break;

        /* Parse p="time_sec,mode,size,color,..." */
        double sec = strtod(attr, NULL);
        int mode = 1;
        uint32_t color = 0xFFFFFFU;
        const char *c1 = (const char *)memchr(attr, ',', (size_t)(attr_end - attr));
        if (c1 && c1 + 1 < attr_end) {
            mode = atoi(c1 + 1);
            const char *c2 = (const char *)memchr(c1 + 1, ',', (size_t)(attr_end - (c1 + 1)));
            if (c2 && c2 + 1 < attr_end) {
                const char *c3 = (const char *)memchr(c2 + 1, ',', (size_t)(attr_end - (c2 + 1)));
                if (c3 && c3 + 1 < attr_end) {
                    color = (uint32_t)strtoul(c3 + 1, NULL, 10) & 0xFFFFFFU;
                }
            }
        }

        size_t tlen = (size_t)(close - txt);
        if (tlen > 0U && sec >= 0.0) {
            bili_dm_item_t *dm = &out[count];
            dm->time_ms = (uint32_t)(sec * 1000.0);
            dm->mode = (uint8_t)mode;
            dm->color = color ? color : 0xFFFFFFU;
            bili_xml_unescape(txt, tlen, dm->text, sizeof(dm->text));
            if (dm->text[0]) {
                count++;
            }
        }
        p = close + 4;
    }
    if (count > 1) {
        qsort(out, (size_t)count, sizeof(out[0]), bili_dm_cmp);
    }
    return count;
}
