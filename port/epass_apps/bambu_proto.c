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
    cfg->rotation = 0;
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
        "rotation=0\n"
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
