#include "bambu_proto.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "utils/cJSON.h"

static void trim_inplace(char *s)
{
    if (!s) return;
    char *p = s;
    while (*p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    if (p != s) memmove(s, p, strlen(p) + 1U);
    size_t n = strlen(s);
    while (n > 0U && (s[n - 1U] == ' ' || s[n - 1U] == '\t' ||
                      s[n - 1U] == '\r' || s[n - 1U] == '\n')) {
        s[--n] = '\0';
    }
    /* Strip matching surrounding quotes if user quoted a value */
    if (n >= 2U && ((s[0] == '"' && s[n - 1U] == '"') ||
                    (s[0] == '\'' && s[n - 1U] == '\''))) {
        memmove(s, s + 1, n - 2U);
        s[n - 2U] = '\0';
    }
}

void bambu_cfg_defaults(bambu_cfg_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    cfg->mode = BAMBU_MODE_MOCK;
    snprintf(cfg->printer_name, sizeof(cfg->printer_name), "Bambu Lab A1");
    snprintf(cfg->printer_model, sizeof(cfg->printer_model), "A1");
    snprintf(cfg->cloud_host, sizeof(cfg->cloud_host), "cn.mqtt.bambulab.com");
    cfg->camera = true;
    cfg->camera_proto = BAMBU_CAM_PROTO_AUTO;
    cfg->camera_port = BAMBU_CAM_PORT;
    snprintf(cfg->rtsp_path, sizeof(cfg->rtsp_path), "%s", BAMBU_RTSP_DEFAULT_PATH);
    cfg->rotation = 90;
    cfg->hud_corner = 0;
}

void bambu_cfg_parse_text(bambu_cfg_t *cfg, const char *text)
{
    if (!cfg) return;
    bambu_cfg_defaults(cfg);
    if (!text) return;

    bool mode_explicit = false;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[384];
        if (len >= sizeof(line)) len = sizeof(line) - 1U;
        memcpy(line, p, len);
        line[len] = '\0';
        p = nl ? (nl + 1) : (p + len);

        /* Strip UTF-8 BOM if present on first line */
        if ((unsigned char)line[0] == 0xEF &&
            (unsigned char)line[1] == 0xBB &&
            (unsigned char)line[2] == 0xBF) {
            memmove(line, line + 3, strlen(line + 3) + 1U);
        }

        trim_inplace(line);
        if (line[0] == '\0' || line[0] == '#' || line[0] == ';') continue;

        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        trim_inplace(key);
        trim_inplace(val);

        if (strcasecmp(key, "mode") == 0) {
            mode_explicit = true;
            if (strcasecmp(val, "lan") == 0) cfg->mode = BAMBU_MODE_LAN;
            else if (strcasecmp(val, "cloud") == 0) cfg->mode = BAMBU_MODE_CLOUD;
            else cfg->mode = BAMBU_MODE_MOCK;
        } else if (strcasecmp(key, "printer_ip") == 0) {
            snprintf(cfg->printer_ip, sizeof(cfg->printer_ip), "%s", val);
        } else if (strcasecmp(key, "printer_serial") == 0 || strcasecmp(key, "serial") == 0) {
            snprintf(cfg->printer_serial, sizeof(cfg->printer_serial), "%s", val);
        } else if (strcasecmp(key, "access_code") == 0) {
            snprintf(cfg->access_code, sizeof(cfg->access_code), "%s", val);
        } else if (strcasecmp(key, "printer_name") == 0) {
            if (val[0]) snprintf(cfg->printer_name, sizeof(cfg->printer_name), "%s", val);
        } else if (strcasecmp(key, "printer_model") == 0) {
            if (val[0]) snprintf(cfg->printer_model, sizeof(cfg->printer_model), "%s", val);
        } else if (strcasecmp(key, "camera") == 0) {
            cfg->camera = !(strcmp(val, "0") == 0 || strcasecmp(val, "false") == 0 ||
                            strcasecmp(val, "off") == 0 || strcasecmp(val, "no") == 0);
        } else if (strcasecmp(key, "camera_proto") == 0 || strcasecmp(key, "cam_proto") == 0) {
            if (strcasecmp(val, "rtsps") == 0 || strcasecmp(val, "rtsp") == 0 ||
                strcasecmp(val, "h264") == 0) {
                cfg->camera_proto = BAMBU_CAM_PROTO_RTSPS;
            } else if (strcasecmp(val, "jpeg") == 0 || strcasecmp(val, "jpg") == 0 ||
                       strcasecmp(val, "mjpeg") == 0 || strcmp(val, "6000") == 0) {
                cfg->camera_proto = BAMBU_CAM_PROTO_JPEG;
            } else {
                cfg->camera_proto = BAMBU_CAM_PROTO_AUTO;
            }
        } else if (strcasecmp(key, "rtsp_path") == 0 || strcasecmp(key, "camera_path") == 0) {
            if (val[0]) {
                if (val[0] == '/') {
                    snprintf(cfg->rtsp_path, sizeof(cfg->rtsp_path), "%s", val);
                } else {
                    snprintf(cfg->rtsp_path, sizeof(cfg->rtsp_path), "/%s", val);
                }
            }
        } else if (strcasecmp(key, "camera_host") == 0 || strcasecmp(key, "camera_ip") == 0 ||
                   strcasecmp(key, "cam_bridge") == 0) {
            /* Accept either "192.168.0.254" or "192.168.0.254:6000" */
            char *colon = strrchr(val, ':');
            if (colon && colon > val && strchr(val, ':') == colon) {
                int pnum = atoi(colon + 1);
                if (pnum > 0 && pnum <= 65535) {
                    cfg->camera_port = (uint16_t)pnum;
                    *colon = '\0';
                    trim_inplace(val);
                }
            }
            snprintf(cfg->camera_host, sizeof(cfg->camera_host), "%s", val);
        } else if (strcasecmp(key, "camera_port") == 0) {
            int pnum = atoi(val);
            if (pnum > 0 && pnum <= 65535) {
                cfg->camera_port = (uint16_t)pnum;
            }
        } else if (strcasecmp(key, "rotation") == 0) {
            int r = atoi(val);
            cfg->rotation = (r == 90 || r == 270) ? 90 : 0;
        } else if (strcasecmp(key, "window_corner") == 0) {
            if (strcasecmp(val, "tl") == 0) cfg->hud_corner = 1;
            else if (strcasecmp(val, "br") == 0) cfg->hud_corner = 2;
            else if (strcasecmp(val, "bl") == 0) cfg->hud_corner = 3;
            else cfg->hud_corner = 0;
        } else if (strcasecmp(key, "cloud_host") == 0) {
            if (val[0]) snprintf(cfg->cloud_host, sizeof(cfg->cloud_host), "%s", val);
        } else if (strcasecmp(key, "cloud_account") == 0) {
            snprintf(cfg->cloud_account, sizeof(cfg->cloud_account), "%s", val);
        } else if (strcasecmp(key, "cloud_token") == 0) {
            snprintf(cfg->cloud_token, sizeof(cfg->cloud_token), "%s", val);
        } else if (strcasecmp(key, "cloud_serial") == 0) {
            snprintf(cfg->cloud_serial, sizeof(cfg->cloud_serial), "%s", val);
        }
    }

    if (!mode_explicit) {
        if (bambu_cfg_has_lan(cfg)) {
            cfg->mode = BAMBU_MODE_LAN;
        } else if (bambu_cfg_has_cloud(cfg)) {
            cfg->mode = BAMBU_MODE_CLOUD;
        } else {
            cfg->mode = BAMBU_MODE_MOCK;
        }
    }
}

const char *bambu_cfg_default_template(void)
{
    return
        "# ArkEPass Bambu Lab 拓竹打印机副屏配置 (兼容 buildroot-epass-b01)\n"
        "# mode 可选: mock (演示模式) / lan (局域网直连) / cloud (拓竹云)\n"
        "# 也可在电脑端「ArkEPass 桌面工具箱 -> 应用商店 -> 拓竹配置」一键写入！\n"
        "mode=mock\n"
        "printer_name=Bambu Lab A1\n"
        "printer_model=A1\n"
        "printer_ip=\n"
        "printer_serial=\n"
        "access_code=\n"
        "camera=1\n"
        "# 可选：X2D/H2D/X1C 脱离 USB 走板载 Wi-Fi 时填写电脑端工具箱局域网 :6000 桥接地址\n"
        "# camera_host=192.168.0.254\n"
        "# camera_port=6000\n"
        "rotation=90\n"
        "window_corner=tr\n"
        "# 局域网断线自动切云端备用配置 (可选)\n"
        "cloud_host=cn.mqtt.bambulab.com\n"
        "cloud_account=\n"
        "cloud_token=\n"
        "cloud_serial=\n";
}

bool bambu_cfg_has_lan(const bambu_cfg_t *cfg)
{
    if (!cfg) return false;
    return cfg->printer_ip[0] != '\0' &&
           cfg->printer_serial[0] != '\0' &&
           cfg->access_code[0] != '\0';
}

bool bambu_cfg_has_cloud(const bambu_cfg_t *cfg)
{
    if (!cfg) return false;
    const char *ser = cfg->cloud_serial[0] ? cfg->cloud_serial : cfg->printer_serial;
    return cfg->cloud_host[0] != '\0' &&
           cfg->cloud_account[0] != '\0' &&
           cfg->cloud_token[0] != '\0' &&
           ser[0] != '\0';
}

const char *bambu_cfg_effective_serial(const bambu_cfg_t *cfg, bool for_cloud)
{
    if (!cfg) return "";
    if (for_cloud && cfg->cloud_serial[0]) return cfg->cloud_serial;
    return cfg->printer_serial;
}

const char *bambu_cfg_effective_cam_host(const bambu_cfg_t *cfg)
{
    if (!cfg) return "";
    return cfg->camera_host[0] ? cfg->camera_host : cfg->printer_ip;
}

uint16_t bambu_cfg_effective_cam_port(const bambu_cfg_t *cfg)
{
    if (!cfg || cfg->camera_port == 0U) return BAMBU_CAM_PORT;
    return cfg->camera_port;
}

bool bambu_cfg_prefers_rtsps(const bambu_cfg_t *cfg)
{
    if (!cfg) return false;
    if (cfg->camera_proto == BAMBU_CAM_PROTO_RTSPS) return true;
    if (cfg->camera_proto == BAMBU_CAM_PROTO_JPEG) return false;
    if (cfg->camera_port == BAMBU_RTSPS_PORT) return true;
    if (cfg->camera_host[0] != '\0') return false;
    if (strncasecmp(cfg->printer_model, "X1", 2) == 0 ||
        strncasecmp(cfg->printer_model, "X2", 2) == 0 ||
        strncasecmp(cfg->printer_model, "H2", 2) == 0) {
        return true;
    }
    return false;
}

uint16_t bambu_cfg_effective_rtsp_port(const bambu_cfg_t *cfg)
{
    if (!cfg || cfg->camera_port == 0U || cfg->camera_port == BAMBU_CAM_PORT) {
        return BAMBU_RTSPS_PORT;
    }
    return cfg->camera_port;
}

const char *bambu_cfg_effective_rtsp_path(const bambu_cfg_t *cfg)
{
    if (!cfg || !cfg->rtsp_path[0]) return BAMBU_RTSP_DEFAULT_PATH;
    return cfg->rtsp_path;
}

void bambu_state_init(bambu_state_t *st)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    snprintf(st->gcode_state, sizeof(st->gcode_state), "OFFLINE");
    st->spd_lvl = 2;
}

const char *bambu_state_label_zh(const char *gcode_state)
{
    if (!gcode_state || !gcode_state[0]) return "离线";
    if (strcasecmp(gcode_state, "RUNNING") == 0)  return "打印中";
    if (strcasecmp(gcode_state, "PAUSE") == 0)    return "已暂停";
    if (strcasecmp(gcode_state, "FINISH") == 0)   return "已完成";
    if (strcasecmp(gcode_state, "FAILED") == 0)   return "已中止";
    if (strcasecmp(gcode_state, "PREPARE") == 0)  return "准备中";
    if (strcasecmp(gcode_state, "IDLE") == 0)     return "待机中";
    if (strcasecmp(gcode_state, "SLICING") == 0)  return "切片中";
    if (strcasecmp(gcode_state, "INIT") == 0)     return "初始化";
    return "离线";
}

const char *bambu_speed_label_zh(int spd_lvl)
{
    switch (spd_lvl) {
    case 1:  return "静音 50%";
    case 2:  return "标准 100%";
    case 3:  return "运动 124%";
    case 4:  return "狂暴 166%";
    default: return "标准 100%";
    }
}

static int parse_fan_pct(const cJSON *item)
{
    if (!item) return -1;
    int raw = -1;
    if (cJSON_IsNumber(item)) {
        raw = item->valueint;
    } else if (cJSON_IsString(item) && item->valuestring) {
        raw = atoi(item->valuestring);
    }
    if (raw < 0) return -1;
    if (raw <= 15) return (raw * 100 + 7) / 15;
    if (raw > 100) return 100;
    return raw;
}

static int parse_temp_x10(const cJSON *item, int fallback)
{
    if (!item || !cJSON_IsNumber(item)) return fallback;
    double v = item->valuedouble;
    if (v < -50.0) v = -50.0;
    if (v > 500.0) v = 500.0;
    return (int)(v * 10.0 + (v >= 0.0 ? 0.5 : -0.5));
}

bool bambu_parse_report_json(const char *json, size_t len, bambu_state_t *st)
{
    if (!json || len == 0U || !st) return false;

    /* Ensure NUL-termination without relying on caller */
    char *copy = (char *)malloc(len + 1U);
    if (!copy) return false;
    memcpy(copy, json, len);
    copy[len] = '\0';

    cJSON *root = cJSON_Parse(copy);
    free(copy);
    if (!root) return false;

    cJSON *pr = cJSON_GetObjectItemCaseSensitive(root, "print");
    if (!pr || !cJSON_IsObject(pr)) {
        cJSON_Delete(root);
        return false;
    }

    st->online = true;

    cJSON *it = cJSON_GetObjectItemCaseSensitive(pr, "gcode_state");
    if (cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
        snprintf(st->gcode_state, sizeof(st->gcode_state), "%s", it->valuestring);
    }

    it = cJSON_GetObjectItemCaseSensitive(pr, "subtask_name");
    if (cJSON_IsString(it) && it->valuestring) {
        snprintf(st->subtask_name, sizeof(st->subtask_name), "%s", it->valuestring);
    } else if (!st->subtask_name[0]) {
        cJSON *gf = cJSON_GetObjectItemCaseSensitive(pr, "gcode_file");
        if (cJSON_IsString(gf) && gf->valuestring && gf->valuestring[0]) {
            const char *slash = strrchr(gf->valuestring, '/');
            snprintf(st->subtask_name, sizeof(st->subtask_name), "%s",
                     slash ? (slash + 1) : gf->valuestring);
        }
    }

    it = cJSON_GetObjectItemCaseSensitive(pr, "mc_percent");
    if (cJSON_IsNumber(it)) {
        int p = it->valueint;
        if (p < 0) p = 0;
        if (p > 100) p = 100;
        st->progress = p;
    }
    it = cJSON_GetObjectItemCaseSensitive(pr, "mc_remaining_time");
    if (cJSON_IsNumber(it)) {
        st->remaining_min = (it->valueint >= 0) ? it->valueint : 0;
    }
    it = cJSON_GetObjectItemCaseSensitive(pr, "layer_num");
    if (cJSON_IsNumber(it)) st->layer_num = it->valueint;
    it = cJSON_GetObjectItemCaseSensitive(pr, "total_layer_num");
    if (cJSON_IsNumber(it)) st->total_layer_num = it->valueint;

    it = cJSON_GetObjectItemCaseSensitive(pr, "nozzle_temper");
    if (cJSON_IsNumber(it)) st->nozzle_temp_x10 = parse_temp_x10(it, st->nozzle_temp_x10);
    it = cJSON_GetObjectItemCaseSensitive(pr, "nozzle_target_temper");
    if (cJSON_IsNumber(it)) st->nozzle_target_x10 = parse_temp_x10(it, st->nozzle_target_x10);
    it = cJSON_GetObjectItemCaseSensitive(pr, "bed_temper");
    if (cJSON_IsNumber(it)) st->bed_temp_x10 = parse_temp_x10(it, st->bed_temp_x10);
    it = cJSON_GetObjectItemCaseSensitive(pr, "bed_target_temper");
    if (cJSON_IsNumber(it)) st->bed_target_x10 = parse_temp_x10(it, st->bed_target_x10);
    it = cJSON_GetObjectItemCaseSensitive(pr, "chamber_temper");
    if (cJSON_IsNumber(it)) st->chamber_temp_x10 = parse_temp_x10(it, st->chamber_temp_x10);

    int fp = parse_fan_pct(cJSON_GetObjectItemCaseSensitive(pr, "cooling_fan_speed"));
    if (fp >= 0) st->fan_cooling_pct = fp;
    fp = parse_fan_pct(cJSON_GetObjectItemCaseSensitive(pr, "big_fan1_speed"));
    if (fp >= 0) st->fan_aux_pct = fp;
    fp = parse_fan_pct(cJSON_GetObjectItemCaseSensitive(pr, "big_fan2_speed"));
    if (fp >= 0) st->fan_chamber_pct = fp;

    it = cJSON_GetObjectItemCaseSensitive(pr, "spd_lvl");
    if (cJSON_IsNumber(it) && it->valueint >= 1 && it->valueint <= 4) {
        st->spd_lvl = it->valueint;
    }

    it = cJSON_GetObjectItemCaseSensitive(pr, "wifi_signal");
    if (cJSON_IsString(it) && it->valuestring) {
        snprintf(st->wifi_signal, sizeof(st->wifi_signal), "%s", it->valuestring);
    }

    it = cJSON_GetObjectItemCaseSensitive(pr, "print_error");
    if (cJSON_IsNumber(it)) {
        st->print_error = (uint32_t)it->valuedouble;
    }

    /* Chamber light status inside lights_report array */
    cJSON *lights = cJSON_GetObjectItemCaseSensitive(pr, "lights_report");
    if (cJSON_IsArray(lights)) {
        cJSON *litem = NULL;
        cJSON_ArrayForEach(litem, lights) {
            cJSON *node = cJSON_GetObjectItemCaseSensitive(litem, "node");
            cJSON *mode = cJSON_GetObjectItemCaseSensitive(litem, "mode");
            if (cJSON_IsString(node) && node->valuestring &&
                strcmp(node->valuestring, "chamber_light") == 0 &&
                cJSON_IsString(mode) && mode->valuestring) {
                st->chamber_light = (strcasecmp(mode->valuestring, "on") == 0);
            }
        }
    }

    /* First AMS unit trays (up to 4 slots) */
    cJSON *ams = cJSON_GetObjectItemCaseSensitive(pr, "ams");
    if (cJSON_IsObject(ams)) {
        cJSON *units = cJSON_GetObjectItemCaseSensitive(ams, "ams");
        if (cJSON_IsArray(units) && cJSON_GetArraySize(units) > 0) {
            cJSON *u0 = cJSON_GetArrayItem(units, 0);
            cJSON *trays = u0 ? cJSON_GetObjectItemCaseSensitive(u0, "tray") : NULL;
            if (cJSON_IsArray(trays)) {
                int cnt = 0;
                cJSON *tr = NULL;
                cJSON_ArrayForEach(tr, trays) {
                    if (cnt >= BAMBU_MAX_AMS_TRAYS) break;
                    cJSON *tt = cJSON_GetObjectItemCaseSensitive(tr, "tray_type");
                    cJSON *tc = cJSON_GetObjectItemCaseSensitive(tr, "tray_color");
                    cJSON *trm = cJSON_GetObjectItemCaseSensitive(tr, "remain");
                    snprintf(st->ams_type[cnt], sizeof(st->ams_type[cnt]), "%s",
                             (cJSON_IsString(tt) && tt->valuestring && tt->valuestring[0])
                             ? tt->valuestring : "EMPTY");
                    uint32_t rgb = 0x64748BU;
                    if (cJSON_IsString(tc) && tc->valuestring && strlen(tc->valuestring) >= 6U) {
                        char hex6[7];
                        memcpy(hex6, tc->valuestring, 6U);
                        hex6[6] = '\0';
                        rgb = (uint32_t)strtoul(hex6, NULL, 16);
                    }
                    st->ams_color[cnt] = rgb;
                    st->ams_remain[cnt] = cJSON_IsNumber(trm) ? trm->valueint : -1;
                    cnt++;
                }
                if (cnt > 0) st->ams_count = cnt;
            }
        }
    }

    cJSON_Delete(root);
    return true;
}

size_t bambu_build_pushall_json(char *out, size_t cap, uint32_t seq)
{
    if (!out || cap == 0U) return 0U;
    int n = snprintf(out, cap,
                     "{\"pushing\":{\"sequence_id\":\"%lu\",\"command\":\"pushall\",\"version\":1,\"push_target\":1}}",
                     (unsigned long)seq);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0U;
}

size_t bambu_build_print_cmd_json(char *out, size_t cap, uint32_t seq, const char *cmd)
{
    if (!out || cap == 0U || !cmd) return 0U;
    int n = snprintf(out, cap,
                     "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"%s\"}}",
                     (unsigned long)seq, cmd);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0U;
}

size_t bambu_build_light_cmd_json(char *out, size_t cap, uint32_t seq, bool on)
{
    if (!out || cap == 0U) return 0U;
    int n = snprintf(out, cap,
                     "{\"system\":{\"sequence_id\":\"%lu\",\"command\":\"ledctrl\","
                     "\"led_node\":\"chamber_light\",\"led_mode\":\"%s\","
                     "\"led_on_time\":500,\"led_off_time\":500,\"loop_times\":0,\"interval_time\":0}}",
                     (unsigned long)seq, on ? "on" : "off");
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0U;
}

size_t bambu_build_speed_cmd_json(char *out, size_t cap, uint32_t seq, int spd_lvl)
{
    if (!out || cap == 0U) return 0U;
    if (spd_lvl < 1) spd_lvl = 1;
    if (spd_lvl > 4) spd_lvl = 4;
    int n = snprintf(out, cap,
                     "{\"print\":{\"sequence_id\":\"%lu\",\"command\":\"print_speed\",\"param\":\"%d\"}}",
                     (unsigned long)seq, spd_lvl);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0U;
}

/* ============================================================================
 * Minimal Self-Contained MQTT 3.1.1 Codec
 * ============================================================================ */

size_t bambu_mqtt_encode_varint(uint8_t out[4], uint32_t val)
{
    size_t n = 0U;
    do {
        uint8_t b = (uint8_t)(val & 0x7FU);
        val >>= 7;
        if (val > 0U) b |= 0x80U;
        out[n++] = b;
    } while (val > 0U && n < 4U);
    return n;
}

int bambu_mqtt_decode_varint(const uint8_t *buf, size_t len, uint32_t *val_out, size_t *hdr_bytes_out)
{
    if (!buf || !val_out || !hdr_bytes_out) return -1;
    uint32_t mult = 1U;
    uint32_t val = 0U;
    for (size_t i = 0; i < 4U; i++) {
        if (i >= len) return 0; /* Need more bytes */
        uint8_t b = buf[i];
        val += (uint32_t)(b & 0x7FU) * mult;
        if ((b & 0x80U) == 0U) {
            *val_out = val;
            *hdr_bytes_out = i + 1U;
            return 1;
        }
        mult *= 128U;
    }
    return -1; /* Malformed >4 bytes */
}

static size_t put_mqtt_str(uint8_t *dst, const char *s)
{
    size_t l = s ? strlen(s) : 0U;
    dst[0] = (uint8_t)((l >> 8) & 0xFFU);
    dst[1] = (uint8_t)(l & 0xFFU);
    if (l > 0U) memcpy(dst + 2, s, l);
    return 2U + l;
}

size_t bambu_mqtt_build_connect(uint8_t *out, size_t cap,
                                const char *client_id,
                                const char *username,
                                const char *password,
                                uint16_t keepalive_s)
{
    if (!out || !client_id) return 0U;
    bool has_user = (username && username[0] != '\0');
    bool has_pass = (password && password[0] != '\0');

    uint32_t rem = 10U /* var header: 2+4 MQTT + lvl + flags + 2 keepalive */
                   + 2U + (uint32_t)strlen(client_id)
                   + (has_user ? (2U + (uint32_t)strlen(username)) : 0U)
                   + (has_pass ? (2U + (uint32_t)strlen(password)) : 0U);

    uint8_t vlen[4];
    size_t vn = bambu_mqtt_encode_varint(vlen, rem);
    if (1U + vn + rem > cap) return 0U;

    size_t pos = 0U;
    out[pos++] = 0x10U; /* CONNECT */
    memcpy(out + pos, vlen, vn); pos += vn;

    /* Variable header: Protocol Name "MQTT", Level 4 (3.1.1) */
    pos += put_mqtt_str(out + pos, "MQTT");
    out[pos++] = 0x04U;
    uint8_t flags = 0x02U; /* CleanSession */
    if (has_user) flags |= 0x80U;
    if (has_pass) flags |= 0x40U;
    out[pos++] = flags;
    out[pos++] = (uint8_t)((keepalive_s >> 8) & 0xFFU);
    out[pos++] = (uint8_t)(keepalive_s & 0xFFU);

    /* Payload */
    pos += put_mqtt_str(out + pos, client_id);
    if (has_user) pos += put_mqtt_str(out + pos, username);
    if (has_pass) pos += put_mqtt_str(out + pos, password);
    return pos;
}

size_t bambu_mqtt_build_subscribe(uint8_t *out, size_t cap, uint16_t packet_id, const char *topic)
{
    if (!out || !topic || !topic[0]) return 0U;
    uint32_t rem = 2U + 2U + (uint32_t)strlen(topic) + 1U;
    uint8_t vlen[4];
    size_t vn = bambu_mqtt_encode_varint(vlen, rem);
    if (1U + vn + rem > cap) return 0U;

    size_t pos = 0U;
    out[pos++] = 0x82U; /* SUBSCRIBE with required QoS 1 flag bits */
    memcpy(out + pos, vlen, vn); pos += vn;
    out[pos++] = (uint8_t)((packet_id >> 8) & 0xFFU);
    out[pos++] = (uint8_t)(packet_id & 0xFFU);
    pos += put_mqtt_str(out + pos, topic);
    out[pos++] = 0x00U; /* Requested QoS 0 */
    return pos;
}

size_t bambu_mqtt_build_publish(uint8_t *out, size_t cap, const char *topic,
                                const uint8_t *payload, size_t payload_len)
{
    if (!out || !topic || !topic[0]) return 0U;
    uint32_t rem = 2U + (uint32_t)strlen(topic) + (uint32_t)payload_len;
    uint8_t vlen[4];
    size_t vn = bambu_mqtt_encode_varint(vlen, rem);
    if (1U + vn + rem > cap) return 0U;

    size_t pos = 0U;
    out[pos++] = 0x30U; /* PUBLISH QoS 0 */
    memcpy(out + pos, vlen, vn); pos += vn;
    pos += put_mqtt_str(out + pos, topic);
    if (payload && payload_len > 0U) {
        memcpy(out + pos, payload, payload_len);
        pos += payload_len;
    }
    return pos;
}

size_t bambu_mqtt_build_pingreq(uint8_t *out, size_t cap)
{
    if (!out || cap < 2U) return 0U;
    out[0] = 0xC0U;
    out[1] = 0x00U;
    return 2U;
}

bool bambu_mqtt_parse_publish(const uint8_t *body, size_t body_len, uint8_t flags,
                              char *topic_out, size_t topic_cap,
                              const uint8_t **payload_out, size_t *payload_len_out)
{
    if (!body || body_len < 2U) return false;
    uint16_t tlen = (uint16_t)(((uint16_t)body[0] << 8) | (uint16_t)body[1]);
    size_t off = 2U + (size_t)tlen;
    uint8_t qos = (flags >> 1) & 0x03U;
    if (qos > 0U) off += 2U; /* Skip 2-byte Packet Identifier */
    if (off > body_len) return false;

    if (topic_out && topic_cap > 0U) {
        size_t cp = (tlen < topic_cap - 1U) ? (size_t)tlen : (topic_cap - 1U);
        memcpy(topic_out, body + 2U, cp);
        topic_out[cp] = '\0';
    }
    if (payload_out) *payload_out = body + off;
    if (payload_len_out) *payload_len_out = body_len - off;
    return true;
}

/* ============================================================================
 * A1 / A1 mini / P1P / P1S TLS:6000 Camera Protocol
 * ============================================================================ */

void bambu_cam_build_auth(uint8_t out[BAMBU_CAM_AUTH_LEN], const char *access_code)
{
    memset(out, 0, BAMBU_CAM_AUTH_LEN);
    /* [0..3] payload size = 0x40, [4..7] type = 0x3000 (LE) */
    out[0] = 0x40U;
    out[4] = 0x00U;
    out[5] = 0x30U;
    memcpy(out + 16, "bblp", 4U);
    if (access_code && access_code[0]) {
        size_t n = strlen(access_code);
        if (n > 31U) n = 31U;
        memcpy(out + 48, access_code, n);
    }
}

bool bambu_cam_parse_hdr(const uint8_t hdr[BAMBU_CAM_HDR_LEN], uint32_t *out_len)
{
    if (!hdr || !out_len) return false;
    uint32_t len = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) |
                   ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
    if (len < 4U || len > (512U * 1024U)) return false;
    *out_len = len;
    return true;
}

/* ============================================================================
 * Self-Contained RFC 1321 MD5 & Base64 (zero external dependencies)
 * ============================================================================ */

static inline uint32_t md5_rotl(uint32_t x, uint32_t n)
{
    return (x << n) | (x >> (32U - n));
}

static void md5_transform(uint32_t st[4], const uint8_t blk[64])
{
    static const uint32_t k_tbl[64] = {
        0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
        0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
        0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
        0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
        0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
        0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
        0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
        0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
        0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
        0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
        0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
        0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
        0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
        0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
        0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
        0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U
    };
    static const uint8_t s_tbl[64] = {
        7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,  7, 12, 17, 22,
        5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,  5,  9, 14, 20,
        4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,  4, 11, 16, 23,
        6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21,  6, 10, 15, 21
    };

    uint32_t m[16];
    for (uint32_t i = 0; i < 16U; i++) {
        m[i] = (uint32_t)blk[i * 4U] |
               ((uint32_t)blk[i * 4U + 1U] << 8) |
               ((uint32_t)blk[i * 4U + 2U] << 16) |
               ((uint32_t)blk[i * 4U + 3U] << 24);
    }

    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    for (uint32_t i = 0; i < 64U; i++) {
        uint32_t f, g;
        if (i < 16U) {
            f = (b & c) | ((~b) & d);
            g = i;
        } else if (i < 32U) {
            f = (d & b) | ((~d) & c);
            g = (5U * i + 1U) & 15U;
        } else if (i < 48U) {
            f = b ^ c ^ d;
            g = (3U * i + 5U) & 15U;
        } else {
            f = c ^ (b | (~d));
            g = (7U * i) & 15U;
        }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + md5_rotl(a + f + k_tbl[i] + m[g], s_tbl[i]);
        a = tmp;
    }

    st[0] += a;
    st[1] += b;
    st[2] += c;
    st[3] += d;
}

void bambu_md5_hex(const uint8_t *data, size_t len, char out_hex[33])
{
    static const char k_hex[] = "0123456789abcdef";
    uint32_t st[4] = { 0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U };
    uint8_t blk[64];
    size_t pos = 0U;

    if (data) {
        while (pos + 64U <= len) {
            md5_transform(st, data + pos);
            pos += 64U;
        }
    }

    size_t rem = (data && len > pos) ? (len - pos) : 0U;
    memset(blk, 0, sizeof(blk));
    if (rem > 0U) {
        memcpy(blk, data + pos, rem);
    }
    blk[rem] = 0x80U;
    if (rem >= 56U) {
        md5_transform(st, blk);
        memset(blk, 0, sizeof(blk));
    }

    uint64_t bit_len = (uint64_t)len * 8ULL;
    for (int i = 0; i < 8; i++) {
        blk[56 + i] = (uint8_t)((bit_len >> (i * 8)) & 0xFFU);
    }
    md5_transform(st, blk);

    uint8_t dig[16];
    for (int i = 0; i < 4; i++) {
        dig[i * 4 + 0] = (uint8_t)(st[i] & 0xFFU);
        dig[i * 4 + 1] = (uint8_t)((st[i] >> 8) & 0xFFU);
        dig[i * 4 + 2] = (uint8_t)((st[i] >> 16) & 0xFFU);
        dig[i * 4 + 3] = (uint8_t)((st[i] >> 24) & 0xFFU);
    }
    for (int i = 0; i < 16; i++) {
        out_hex[i * 2 + 0] = k_hex[(dig[i] >> 4) & 0x0FU];
        out_hex[i * 2 + 1] = k_hex[dig[i] & 0x0FU];
    }
    out_hex[32] = '\0';
}

size_t bambu_b64_encode(const uint8_t *src, size_t len, char *out, size_t cap)
{
    static const char k_b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!out || cap == 0U) return 0U;
    size_t pos = 0U;
    for (size_t i = 0; i < len; i += 3U) {
        if (pos + 5U > cap) break;
        uint32_t v = ((uint32_t)src[i] << 16);
        if (i + 1U < len) v |= ((uint32_t)src[i + 1U] << 8);
        if (i + 2U < len) v |= (uint32_t)src[i + 2U];
        out[pos++] = k_b64[(v >> 18) & 0x3FU];
        out[pos++] = k_b64[(v >> 12) & 0x3FU];
        out[pos++] = (i + 1U < len) ? k_b64[(v >> 6) & 0x3FU] : '=';
        out[pos++] = (i + 2U < len) ? k_b64[v & 0x3FU] : '=';
    }
    out[pos] = '\0';
    return pos;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
    if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

size_t bambu_b64_decode(const char *src, size_t len, uint8_t *out, size_t cap)
{
    if (!src || !out || cap == 0U) return 0U;
    size_t pos = 0U;
    int vals[4];
    int n = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '=' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (c == '=') break;
            continue;
        }
        int v = b64_val(c);
        if (v < 0) return 0U;
        vals[n++] = v;
        if (n == 4) {
            if (pos + 3U > cap) return pos;
            out[pos++] = (uint8_t)((vals[0] << 2) | (vals[1] >> 4));
            out[pos++] = (uint8_t)(((vals[1] & 0x0F) << 4) | (vals[2] >> 2));
            out[pos++] = (uint8_t)(((vals[2] & 0x03) << 6) | vals[3]);
            n = 0;
        }
    }
    if (n >= 2 && pos < cap) {
        out[pos++] = (uint8_t)((vals[0] << 2) | (vals[1] >> 4));
    }
    if (n >= 3 && pos < cap) {
        out[pos++] = (uint8_t)(((vals[1] & 0x0F) << 4) | (vals[2] >> 2));
    }
    return pos;
}

/* ============================================================================
 * RTSP Header / Digest Auth / SDP Helpers
 * ============================================================================ */

static const char *ci_find(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return NULL;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return p;
    }
    return NULL;
}

bool bambu_rtsp_parse_header_value(const char *hdr_block, const char *name,
                                   char *out, size_t cap)
{
    if (!hdr_block || !name || !name[0] || !out || cap == 0U) return false;
    size_t nlen = strlen(name);
    const char *p = hdr_block;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        if (llen > nlen && strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char *v = p + nlen + 1U;
            size_t vlen = llen - nlen - 1U;
            while (vlen > 0U && (*v == ' ' || *v == '\t')) { v++; vlen--; }
            while (vlen > 0U && (v[vlen - 1U] == '\r' || v[vlen - 1U] == ' ' ||
                                 v[vlen - 1U] == '\t')) {
                vlen--;
            }
            if (vlen >= cap) vlen = cap - 1U;
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            return true;
        }
        p = nl ? (nl + 1) : (p + llen);
    }
    out[0] = '\0';
    return false;
}

bool bambu_rtsp_parse_session(const char *hdr_block, char *sid_out, size_t sid_cap,
                              uint32_t *timeout_s_out)
{
    char val[160];
    if (!bambu_rtsp_parse_header_value(hdr_block, "Session", val, sizeof(val))) {
        return false;
    }
    if (timeout_s_out) *timeout_s_out = 60U;
    char *semi = strchr(val, ';');
    if (semi) {
        *semi = '\0';
        const char *tp = ci_find(semi + 1, "timeout=");
        if (tp && timeout_s_out) {
            int t = atoi(tp + 8);
            if (t >= 10 && t <= 600) *timeout_s_out = (uint32_t)t;
        }
    }
    trim_inplace(val);
    if (!val[0]) return false;
    if (sid_out && sid_cap > 0U) {
        snprintf(sid_out, sid_cap, "%s", val);
    }
    return true;
}

bool bambu_rtsp_parse_interleaved(const char *hdr_block, uint8_t *rtp_ch_out,
                                  uint8_t *rtcp_ch_out)
{
    char val[256];
    if (!bambu_rtsp_parse_header_value(hdr_block, "Transport", val, sizeof(val))) {
        return false;
    }
    const char *p = ci_find(val, "interleaved=");
    if (!p) return false;
    p += 12;
    char *endp = NULL;
    long rtp = strtol(p, &endp, 10);
    if (!endp || endp == p || rtp < 0 || rtp > 255) return false;
    long rtcp = (rtp < 255) ? (rtp + 1) : rtp;
    if (*endp == '-') {
        long v2 = strtol(endp + 1, NULL, 10);
        if (v2 >= 0 && v2 <= 255) rtcp = v2;
    }
    if (rtp_ch_out) *rtp_ch_out = (uint8_t)rtp;
    if (rtcp_ch_out) *rtcp_ch_out = (uint8_t)rtcp;
    return true;
}

static bool extract_digest_param(const char *src, const char *key, char *out, size_t cap)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "%s=", key);
    const char *p = ci_find(src, pat);
    if (!p) return false;
    p += strlen(pat);
    if (*p == '"') {
        p++;
        const char *q = strchr(p, '"');
        if (!q) return false;
        size_t n = (size_t)(q - p);
        if (n >= cap) n = cap - 1U;
        memcpy(out, p, n);
        out[n] = '\0';
        return true;
    }
    size_t n = 0U;
    while (p[n] && p[n] != ',' && p[n] != ' ' && p[n] != '\r' && p[n] != '\n') n++;
    if (n == 0U) return false;
    if (n >= cap) n = cap - 1U;
    memcpy(out, p, n);
    out[n] = '\0';
    return true;
}

void bambu_rtsp_auth_init(bambu_rtsp_auth_t *auth, const char *user, const char *pass)
{
    if (!auth) return;
    memset(auth, 0, sizeof(*auth));
    snprintf(auth->user, sizeof(auth->user), "%s", (user && user[0]) ? user : "bblp");
    snprintf(auth->pass, sizeof(auth->pass), "%s", pass ? pass : "");
}

bool bambu_rtsp_auth_parse_challenge(bambu_rtsp_auth_t *auth, const char *hdr_block)
{
    if (!auth || !hdr_block) return false;
    /* Scan all WWW-Authenticate lines in case server sends both Basic and Digest */
    const char *p = hdr_block;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        if (llen > 17U && strncasecmp(p, "WWW-Authenticate:", 17) == 0) {
            char line[384];
            size_t cp = (llen < sizeof(line) - 1U) ? llen : (sizeof(line) - 1U);
            memcpy(line, p, cp);
            line[cp] = '\0';
            if (ci_find(line, "Digest")) {
                char realm[96] = {0}, nonce[128] = {0};
                if (extract_digest_param(line, "realm", realm, sizeof(realm)) &&
                    extract_digest_param(line, "nonce", nonce, sizeof(nonce))) {
                    snprintf(auth->realm, sizeof(auth->realm), "%s", realm);
                    snprintf(auth->nonce, sizeof(auth->nonce), "%s", nonce);
                    auth->opaque[0] = '\0';
                    (void)extract_digest_param(line, "opaque", auth->opaque, sizeof(auth->opaque));
                    char qop[48] = {0};
                    auth->has_qop_auth = extract_digest_param(line, "qop", qop, sizeof(qop)) &&
                                         (ci_find(qop, "auth") != NULL);
                    auth->is_digest = true;
                    auth->nc = 0U;
                    return true;
                }
            }
        }
        p = nl ? (nl + 1) : (p + llen);
    }
    return false;
}

size_t bambu_rtsp_auth_build_header(bambu_rtsp_auth_t *auth,
                                    const char *method, const char *uri,
                                    char *out, size_t cap)
{
    if (!auth || !method || !uri || !out || cap == 0U) return 0U;
    if (auth->is_digest && auth->realm[0] && auth->nonce[0]) {
        char buf[384];
        char ha1[33], ha2[33], resp[33];

        int n1 = snprintf(buf, sizeof(buf), "%s:%s:%s", auth->user, auth->realm, auth->pass);
        if (n1 < 0 || (size_t)n1 >= sizeof(buf)) return 0U;
        bambu_md5_hex((const uint8_t *)buf, (size_t)n1, ha1);

        int n2 = snprintf(buf, sizeof(buf), "%s:%s", method, uri);
        if (n2 < 0 || (size_t)n2 >= sizeof(buf)) return 0U;
        bambu_md5_hex((const uint8_t *)buf, (size_t)n2, ha2);

        int n = 0;
        if (auth->has_qop_auth) {
            auth->nc++;
            char nc_str[16];
            const char *cnonce = "0a4f113b";
            snprintf(nc_str, sizeof(nc_str), "%08lx", (unsigned long)auth->nc);
            int n3 = snprintf(buf, sizeof(buf), "%s:%s:%s:%s:auth:%s",
                              ha1, auth->nonce, nc_str, cnonce, ha2);
            if (n3 < 0 || (size_t)n3 >= sizeof(buf)) return 0U;
            bambu_md5_hex((const uint8_t *)buf, (size_t)n3, resp);
            n = snprintf(out, cap,
                         "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", "
                         "uri=\"%s\", qop=auth, nc=%s, cnonce=\"%s\", response=\"%s\"%s%s%s\r\n",
                         auth->user, auth->realm, auth->nonce, uri, nc_str, cnonce, resp,
                         auth->opaque[0] ? ", opaque=\"" : "",
                         auth->opaque[0] ? auth->opaque : "",
                         auth->opaque[0] ? "\"" : "");
        } else {
            int n3 = snprintf(buf, sizeof(buf), "%s:%s:%s", ha1, auth->nonce, ha2);
            if (n3 < 0 || (size_t)n3 >= sizeof(buf)) return 0U;
            bambu_md5_hex((const uint8_t *)buf, (size_t)n3, resp);
            n = snprintf(out, cap,
                         "Authorization: Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", "
                         "uri=\"%s\", response=\"%s\"%s%s%s\r\n",
                         auth->user, auth->realm, auth->nonce, uri, resp,
                         auth->opaque[0] ? ", opaque=\"" : "",
                         auth->opaque[0] ? auth->opaque : "",
                         auth->opaque[0] ? "\"" : "");
        }
        return (n > 0 && (size_t)n < cap) ? (size_t)n : 0U;
    }

    char raw[128], b64[180];
    int rn = snprintf(raw, sizeof(raw), "%s:%s", auth->user, auth->pass);
    if (rn < 0 || (size_t)rn >= sizeof(raw)) return 0U;
    if (bambu_b64_encode((const uint8_t *)raw, (size_t)rn, b64, sizeof(b64)) == 0U) return 0U;
    int n = snprintf(out, cap, "Authorization: Basic %s\r\n", b64);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0U;
}

bool bambu_rtsp_parse_sdp(const char *sdp, const char *base_url, bambu_sdp_info_t *out)
{
    if (!sdp || !base_url || !out) return false;
    memset(out, 0, sizeof(*out));
    out->video_pt = -1;

    bool in_video = false;
    char control[192] = {0};

    const char *p = sdp;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        size_t cp = (llen < sizeof(line) - 1U) ? llen : (sizeof(line) - 1U);
        memcpy(line, p, cp);
        line[cp] = '\0';
        p = nl ? (nl + 1) : (p + llen);

        trim_inplace(line);
        if (strncmp(line, "m=", 2) == 0) {
            in_video = (strncmp(line, "m=video", 7) == 0);
            if (in_video) {
                out->has_video = true;
                /* m=video <port> <proto> <fmt> ... */
                const char *sp = strchr(line, ' ');
                if (sp) sp = strchr(sp + 1, ' ');
                if (sp) sp = strchr(sp + 1, ' ');
                if (sp) {
                    int pt = atoi(sp + 1);
                    if (pt >= 0 && pt <= 127) out->video_pt = pt;
                }
            }
            continue;
        }
        if (!in_video) continue;

        if (strncmp(line, "a=control:", 10) == 0) {
            snprintf(control, sizeof(control), "%s", line + 10);
            trim_inplace(control);
        } else if (strncmp(line, "a=rtpmap:", 9) == 0) {
            if (ci_find(line + 9, "H264")) {
                int pt = atoi(line + 9);
                if (pt >= 0 && pt <= 127) out->video_pt = pt;
            }
        } else {
            const char *sp = ci_find(line, "sprop-parameter-sets=");
            if (sp) {
                sp += 21;
                const char *semi = strchr(sp, ';');
                size_t slen = semi ? (size_t)(semi - sp) : strlen(sp);
                size_t cur = 0U;
                while (cur < slen) {
                    const char *comma = (const char *)memchr(sp + cur, ',', slen - cur);
                    size_t tlen = comma ? (size_t)(comma - (sp + cur)) : (slen - cur);
                    uint8_t dec[256];
                    size_t dlen = bambu_b64_decode(sp + cur, tlen, dec, sizeof(dec));
                    if (dlen > 0U && out->sps_pps_len + 4U + dlen <= sizeof(out->sps_pps_annexb)) {
                        out->sps_pps_annexb[out->sps_pps_len++] = 0x00U;
                        out->sps_pps_annexb[out->sps_pps_len++] = 0x00U;
                        out->sps_pps_annexb[out->sps_pps_len++] = 0x00U;
                        out->sps_pps_annexb[out->sps_pps_len++] = 0x01U;
                        memcpy(out->sps_pps_annexb + out->sps_pps_len, dec, dlen);
                        out->sps_pps_len += dlen;
                    }
                    cur += tlen + (comma ? 1U : 0U);
                }
            }
        }
    }

    if (!control[0] || strcmp(control, "*") == 0) {
        snprintf(out->track_url, sizeof(out->track_url), "%s", base_url);
    } else if (strstr(control, "://") != NULL) {
        snprintf(out->track_url, sizeof(out->track_url), "%s", control);
    } else {
        size_t blen = strlen(base_url);
        while (blen > 0U && base_url[blen - 1U] == '/') blen--;
        const char *c = control;
        while (*c == '/') c++;
        snprintf(out->track_url, sizeof(out->track_url), "%.*s/%s", (int)blen, base_url, c);
    }
    return out->has_video;
}

/* ============================================================================
 * RFC 6184 RTP H.264 Depacketizer (Single NALU / STAP-A / FU-A -> Annex-B AU)
 * ============================================================================ */

static void rtp_reset_au(bambu_rtp_h264_t *d)
{
    d->au_len = 0U;
    d->au_has_idr = false;
    d->au_has_vcl = false;
    d->au_corrupt = false;
    d->fu_active = false;
    d->fu_start_off = 0U;
    d->fu_nal_type = 0U;
}

static void rtp_flush_au(bambu_rtp_h264_t *d, bambu_rtp_au_cb_t on_au, void *user)
{
    if (d->au_len == 0U) {
        rtp_reset_au(d);
        return;
    }
    if (!d->fu_active && !d->au_corrupt) {
        d->au_emitted++;
        if (on_au) {
            on_au(d->au_buf, d->au_len, d->last_ts, d->au_has_idr, user);
        }
    } else {
        d->au_dropped++;
    }
    rtp_reset_au(d);
}

static bool rtp_append_nalu(bambu_rtp_h264_t *d, const uint8_t *nal, size_t nlen)
{
    if (!nal || nlen == 0U) return true;
    if (d->au_len + 4U + nlen > d->au_cap) {
        d->au_corrupt = true;
        return false;
    }
    d->au_buf[d->au_len++] = 0x00U;
    d->au_buf[d->au_len++] = 0x00U;
    d->au_buf[d->au_len++] = 0x00U;
    d->au_buf[d->au_len++] = 0x01U;
    memcpy(d->au_buf + d->au_len, nal, nlen);
    d->au_len += nlen;

    uint8_t nt = nal[0] & 0x1FU;
    if (nt == 5U) d->au_has_idr = true;
    if (nt >= 1U && nt <= 5U) d->au_has_vcl = true;
    return true;
}

void bambu_rtp_h264_init(bambu_rtp_h264_t *d, uint8_t *au_buf, size_t au_cap, int expected_pt)
{
    if (!d) return;
    memset(d, 0, sizeof(*d));
    d->au_buf = au_buf;
    d->au_cap = au_cap;
    d->expected_pt = expected_pt;
}

void bambu_rtp_h264_reset(bambu_rtp_h264_t *d)
{
    if (!d) return;
    rtp_reset_au(d);
    d->have_ts = false;
    d->have_seq = false;
}

void bambu_rtp_h264_push(bambu_rtp_h264_t *d, const uint8_t *pkt, size_t len,
                         bambu_rtp_au_cb_t on_au, void *user)
{
    if (!d || !d->au_buf || d->au_cap < 16U || !pkt || len < 12U) return;
    if ((pkt[0] >> 6) != 2U) return;

    uint8_t pt = pkt[1] & 0x7FU;
    if (d->expected_pt >= 0 && (int)pt != d->expected_pt) return;

    size_t csrc = (size_t)(pkt[0] & 0x0FU);
    size_t off = 12U + csrc * 4U;
    if (off > len) return;

    if (pkt[0] & 0x10U) { /* Extension */
        if (off + 4U > len) return;
        size_t ext_words = ((size_t)pkt[off + 2U] << 8) | (size_t)pkt[off + 3U];
        off += 4U + ext_words * 4U;
        if (off > len) return;
    }

    size_t end = len;
    if ((pkt[0] & 0x20U) && end > off) { /* Padding */
        size_t pad = (size_t)pkt[end - 1U];
        if (pad > 0U && pad <= end - off) end -= pad;
    }
    if (off >= end) return;

    d->rtp_packets++;
    bool marker = (pkt[1] & 0x80U) != 0U;
    uint16_t seq = (uint16_t)(((uint16_t)pkt[2] << 8) | (uint16_t)pkt[3]);
    uint32_t ts  = ((uint32_t)pkt[4] << 24) | ((uint32_t)pkt[5] << 16) |
                   ((uint32_t)pkt[6] << 8)  | (uint32_t)pkt[7];

    if (d->have_seq) {
        uint16_t diff = (uint16_t)(seq - d->last_seq);
        if (diff == 0U) return; /* duplicate */
        if (diff > 1U && diff < 30000U) {
            d->seq_gaps += (uint32_t)(diff - 1U);
            if (d->fu_active || d->au_len > 0U) {
                d->au_corrupt = true;
                d->fu_active = false;
            }
        }
    }
    d->have_seq = true;
    d->last_seq = seq;

    if (d->have_ts && ts != d->last_ts && d->au_len > 0U) {
        rtp_flush_au(d, on_au, user);
    }
    d->have_ts = true;
    d->last_ts = ts;

    const uint8_t *p = pkt + off;
    size_t plen = end - off;
    uint8_t nal_type = p[0] & 0x1FU;

    if (nal_type >= 1U && nal_type <= 23U) {
        if (d->fu_active) {
            d->au_len = d->fu_start_off;
            d->fu_active = false;
            d->au_corrupt = true;
        }
        (void)rtp_append_nalu(d, p, plen);
    } else if (nal_type == 24U) { /* STAP-A */
        if (d->fu_active) {
            d->au_len = d->fu_start_off;
            d->fu_active = false;
            d->au_corrupt = true;
        }
        size_t i = 1U;
        while (i + 2U <= plen) {
            size_t nlen = ((size_t)p[i] << 8) | (size_t)p[i + 1U];
            i += 2U;
            if (nlen == 0U || i + nlen > plen) break;
            if (!rtp_append_nalu(d, p + i, nlen)) break;
            i += nlen;
        }
    } else if (nal_type == 28U && plen >= 2U) { /* FU-A */
        uint8_t fu = p[1];
        bool start = (fu & 0x80U) != 0U;
        bool stop  = (fu & 0x40U) != 0U;
        uint8_t orig_type = fu & 0x1FU;
        size_t frag_len = plen - 2U;

        if (start) {
            if (d->fu_active) {
                d->au_len = d->fu_start_off;
                d->au_corrupt = true;
            }
            d->fu_start_off = d->au_len;
            d->fu_nal_type = orig_type;
            if (d->au_len + 5U + frag_len <= d->au_cap) {
                d->au_buf[d->au_len++] = 0x00U;
                d->au_buf[d->au_len++] = 0x00U;
                d->au_buf[d->au_len++] = 0x00U;
                d->au_buf[d->au_len++] = 0x01U;
                d->au_buf[d->au_len++] = (uint8_t)((p[0] & 0xE0U) | orig_type);
                if (frag_len > 0U) {
                    memcpy(d->au_buf + d->au_len, p + 2U, frag_len);
                    d->au_len += frag_len;
                }
                d->fu_active = true;
            } else {
                d->au_corrupt = true;
                d->fu_active = false;
            }
        } else if (d->fu_active) {
            if (d->au_len + frag_len <= d->au_cap) {
                if (frag_len > 0U) {
                    memcpy(d->au_buf + d->au_len, p + 2U, frag_len);
                    d->au_len += frag_len;
                }
            } else {
                d->au_corrupt = true;
                d->fu_active = false;
            }
        } else {
            /* Mid/end fragment without start (e.g. lost start packet) */
            d->au_corrupt = true;
        }

        if (stop && d->fu_active) {
            d->fu_active = false;
            if (d->fu_nal_type == 5U) d->au_has_idr = true;
            if (d->fu_nal_type >= 1U && d->fu_nal_type <= 5U) d->au_has_vcl = true;
        }
    }

    if (marker && d->au_len > 0U) {
        rtp_flush_au(d, on_au, user);
    }
}
