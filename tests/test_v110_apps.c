#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "pcmon_proto.h"
#include "cast_proto.h"
#include "bili_proto.h"
#include "bambu_proto.h"
#include "epapp_loader.h"
#include "syscfg.h"

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static void test_pcmon_proto(void)
{
    uint8_t raw[PCMON_PKT_SIZE];
    memset(raw, 0, sizeof(raw));
    memcpy(raw, "PCM1", 4);
    raw[4] = PCMON_PROTO_VER;
    raw[5] = PCMON_FLAG_CPU_TEMP | PCMON_FLAG_GPU | PCMON_FLAG_GPU_TEMP | PCMON_FLAG_VRAM;
    wr16(raw + 6, 42);
    wr16(raw + 8, 537);       /* 53.7% CPU */
    wr16(raw + 10, 4800);     /* 4800 MHz */
    wr16(raw + 12, 625);      /* 62.5 C */
    wr16(raw + 14, 812);      /* 81.2% GPU */
    wr16(raw + 16, 710);      /* 71.0 C */
    wr16(raw + 18, 1855);     /* 185.5 W */
    wr32(raw + 20, 6144);     /* VRAM used */
    wr32(raw + 24, 12288);    /* VRAM total */
    wr32(raw + 28, 16384);    /* RAM used */
    wr32(raw + 32, 32768);    /* RAM total */
    wr32(raw + 36, 2048);     /* Net RX */
    wr32(raw + 40, 512);      /* Net TX */
    wr32(raw + 44, 4096);     /* Disk R */
    wr32(raw + 48, 1024);     /* Disk W */
    wr32(raw + 52, 7265);     /* Uptime */
    raw[56] = 17; raw[57] = 25; raw[58] = 9;
    memcpy(raw + 60, "IKAROS-PC", 9);
    memcpy(raw + 84, "RTX 4070", 8);
    wr16(raw + 124, pcmon_crc16_ccitt(raw, 124));

    pcmon_packet_t pkt;
    assert(pcmon_proto_decode(raw, sizeof(raw), &pkt));
    assert(pkt.seq == 42);
    assert(pkt.cpu_pct_x10 == 537);
    assert(pkt.cpu_freq_mhz == 4800);
    assert(pkt.cpu_temp_x10 == 625);
    assert(pkt.gpu_pct_x10 == 812);
    assert(pkt.vram_used_mb == 6144);
    assert(pkt.ram_total_mb == 32768);
    assert(strcmp(pkt.host_name, "IKAROS-PC") == 0);
    assert(strcmp(pkt.gpu_name, "RTX 4070") == 0);

    /* Corrupt CRC must fail */
    raw[10] ^= 0x01U;
    assert(!pcmon_proto_decode(raw, sizeof(raw), &pkt));
}

static void test_cast_proto(void)
{
    uint8_t h[CAST_HDR_SIZE];
    memcpy(h, "CAST", 4);
    h[4] = CAST_FMT_H264;
    h[5] = CAST_FLAG_KEYFRAME | CAST_FLAG_LANDSCAPE;
    wr16(h + 6, 640);
    wr16(h + 8, 360);
    wr16(h + 10, 7);
    wr32(h + 12, 12345);

    cast_frame_hdr_t hdr;
    assert(cast_proto_parse_hdr(h, &hdr));
    assert(hdr.fmt == CAST_FMT_H264);
    assert(hdr.width == 640 && hdr.height == 360);
    assert(hdr.payload_len == 12345);

    /* Oversized payload rejected */
    wr32(h + 12, CAST_MAX_PAYLOAD + 1U);
    assert(!cast_proto_parse_hdr(h, &hdr));

    /* RLE565 decode: repeat 3x 0xF800 + literal 2x (0x07E0, 0x001F) */
    uint8_t rle[] = {
        0x82, 0x00, 0xF8,          /* repeat 3x 0xF800 */
        0x01, 0xE0, 0x07, 0x1F, 0x00 /* literal 2x 0x07E0, 0x001F */
    };
    uint16_t out[5];
    assert(cast_proto_decode_rle565(rle, sizeof(rle), out, 5));
    assert(out[0] == 0xF800 && out[1] == 0xF800 && out[2] == 0xF800);
    assert(out[3] == 0x07E0 && out[4] == 0x001F);

    /* Reverse ctrl */
    uint8_t ctrl[CAST_CTRL_SIZE];
    cast_proto_build_ctrl(ctrl, CAST_ACT_NEXT_SOURCE, 1, 0x12345678U);
    assert(ctrl[0] == 'C' && ctrl[1] == 'K' && ctrl[2] == CAST_ACT_NEXT_SOURCE);
    assert(cast_rd32(ctrl + 4) == 0x12345678U);
}

static void test_bili_proto(void)
{
    bili_url_t u;
    assert(bili_parse_url("https://upos-sz-mirrorcos.bilivideo.com:443/upgcxcode/demo.mp4?e=1", &u));
    assert(u.is_https && u.port == 443);
    assert(strcmp(u.host, "upos-sz-mirrorcos.bilivideo.com") == 0);
    assert(strcmp(u.path, "/upgcxcode/demo.mp4?e=1") == 0);

    const char *hdrs =
        "HTTP/1.1 200 OK\r\n"
        "Set-Cookie: SESSDATA=abc123%2C456; Path=/; HttpOnly\r\n"
        "Set-Cookie: bili_jct=csrf999; Path=/\r\n"
        "Set-Cookie: DedeUserID=10086; Path=/\r\n";
    char sess[64] = {0}, jct[64] = {0}, uid[32] = {0};
    bili_extract_cookie_kv(hdrs, "SESSDATA", sess, sizeof(sess));
    bili_extract_cookie_kv(hdrs, "bili_jct", jct, sizeof(jct));
    bili_extract_cookie_kv(hdrs, "DedeUserID", uid, sizeof(uid));
    assert(strcmp(sess, "abc123%2C456") == 0);
    assert(strcmp(jct, "csrf999") == 0);
    assert(strcmp(uid, "10086") == 0);

    char qurl[128], qkey[64];
    assert(bili_parse_qr_generate(
        "{\"code\":0,\"data\":{\"url\":\"https://passport.bilibili.com/h5?k=1\",\"qrcode_key\":\"k123\"}}",
        qurl, sizeof(qurl), qkey, sizeof(qkey)));
    assert(strcmp(qkey, "k123") == 0);

    char msg[64];
    assert(bili_parse_qr_poll("{\"code\":0,\"data\":{\"code\":86090,\"message\":\"scanned\"}}", msg, sizeof(msg)) == 86090);

    bili_video_item_t items[4];
    int cnt = bili_parse_popular_list(
        "{\"code\":0,\"data\":{\"list\":[{\"bvid\":\"BV1xx\",\"cid\":12345,\"title\":\"Test Video\",\"duration\":125,\"owner\":{\"name\":\"Rhodes\"},\"stat\":{\"view\":9999}}]}}",
        items, 4);
    assert(cnt == 1);
    assert(strcmp(items[0].bvid, "BV1xx") == 0);
    assert(items[0].cid == 12345);
    assert(strcmp(items[0].author, "Rhodes") == 0);

    char mp4[256];
    assert(bili_parse_playurl_mp4(
        "{\"code\":0,\"data\":{\"durl\":[{\"url\":\"https://cdn.bilivideo.com/v.mp4\"}]}}",
        mp4, sizeof(mp4)));
    assert(strcmp(mp4, "https://cdn.bilivideo.com/v.mp4") == 0);

    /* Account nav info */
    bili_nav_info_t nav;
    assert(bili_parse_nav(
        "{\"code\":0,\"data\":{\"isLogin\":true,\"uname\":\"Ikaros\",\"mid\":123456,\"money\":88.5,\"vipStatus\":1,\"level_info\":{\"current_level\":6}}}",
        &nav));
    assert(nav.is_login && strcmp(nav.uname, "Ikaros") == 0 && nav.mid == 123456 && nav.level == 6 && nav.money_x10 == 885 && nav.vip_status == 1);

    /* Cookie header extraction */
    char jct2[64];
    assert(bili_extract_cookie_from_hdr("SESSDATA=abc; bili_jct=csrf999; DedeUserID=42", "bili_jct", jct2, sizeof(jct2)));
    assert(strcmp(jct2, "csrf999") == 0);

    /* RCMD / Dynamic / History / Fav / View parsers + cover pic URL normalization */
    assert(bili_parse_rcmd_list(
        "{\"code\":0,\"data\":{\"item\":[{\"bvid\":\"BV1rcmd\",\"cid\":555,\"title\":\"RcmdVideo\",\"pic\":\"http://i0.hdslb.com/a.jpg\",\"duration\":90,\"owner\":{\"name\":\"UP1\"},\"stat\":{\"view\":12345,\"like\":678}}]}}",
        items, BILI_MAX_ITEMS) == 1);
    assert(strcmp(items[0].bvid, "BV1rcmd") == 0 && items[0].cid == 555 && items[0].likes == 678);
    assert(strcmp(items[0].pic, "https://i0.hdslb.com/a.jpg") == 0);

    assert(bili_parse_dynamic_list(
        "{\"code\":0,\"data\":{\"items\":[{\"modules\":{\"module_author\":{\"name\":\"DynUP\"},\"module_dynamic\":{\"major\":{\"archive\":{\"bvid\":\"BV1dyn\",\"title\":\"DynTitle\",\"cover\":\"//i1.hdslb.com/b.jpg\",\"duration_text\":\"03:25\",\"stat\":{\"play\":\"12.3万\"}}}}}}]}}",
        items, BILI_MAX_ITEMS) == 1);
    assert(strcmp(items[0].bvid, "BV1dyn") == 0 && items[0].duration_s == 205 && items[0].views == 123000);
    assert(strcmp(items[0].pic, "https://i1.hdslb.com/b.jpg") == 0);

    assert(bili_parse_history_list(
        "{\"code\":0,\"data\":{\"list\":[{\"title\":\"HistVid\",\"author_name\":\"HistUP\",\"duration\":65,\"history\":{\"bvid\":\"BV1hist\",\"cid\":777}}]}}",
        items, BILI_MAX_ITEMS) == 1);
    assert(strcmp(items[0].bvid, "BV1hist") == 0 && items[0].cid == 777);

    uint64_t mid = 0;
    assert(bili_parse_fav_folder_id("{\"code\":0,\"data\":{\"list\":[{\"id\":987654321}]}}", &mid));
    assert(mid == 987654321ULL);
    assert(bili_parse_fav_list(
        "{\"code\":0,\"data\":{\"medias\":[{\"bvid\":\"BV1fav\",\"title\":\"FavVid\",\"duration\":120,\"upper\":{\"name\":\"FavUP\"},\"cnt_info\":{\"play\":9999}}]}}",
        items, BILI_MAX_ITEMS) == 1);
    assert(strcmp(items[0].bvid, "BV1fav") == 0 && items[0].views == 9999);

    bili_video_detail_t vd;
    assert(bili_parse_video_view(
        "{\"code\":0,\"data\":{\"bvid\":\"BV1v\",\"cid\":888,\"title\":\"FullTitle\",\"desc\":\"Hello Desc\",\"duration\":180,\"owner\":{\"name\":\"Author\"},\"stat\":{\"view\":50000,\"like\":1200,\"coin\":300,\"favorite\":400,\"danmaku\":50}}}",
        &vd));
    assert(vd.cid == 888 && vd.likes == 1200 && vd.coins == 300 && strcmp(vd.desc, "Hello Desc") == 0);

    /* Danmaku XML parsing, entity unescaping & chronological sorting */
    bili_dm_item_t dms[8];
    int dmc = bili_parse_danmaku_xml(
        "<i><d p=\"12.500,1,25,16711680,0,0,0,0\">Second &amp; Red</d><d p=\"2.250,1,25,16777215,0,0,0,0\">First &lt;OK&gt;</d></i>",
        dms, 8);
    assert(dmc == 2);
    assert(dms[0].time_ms == 2250 && strcmp(dms[0].text, "First <OK>") == 0 && dms[0].color == 0xFFFFFFU);
    assert(dms[1].time_ms == 12500 && strcmp(dms[1].text, "Second & Red") == 0 && dms[1].color == 0xFF0000U);

    char cbuf[32];
    bili_fmt_count(164112U, cbuf, sizeof(cbuf));
    assert(strcmp(cbuf, "16.4万") == 0);
}

static void w16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xFFU); p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU); p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU); p[3] = (uint8_t)((v >> 24) & 0xFFU);
}
static uint32_t r32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void test_epapp_loader(void)
{
    /* Build a minimal valid ARM32 ET_REL ELF wrapped in 64-byte EPAP header:
     *   sec 0: NULL
     *   sec 1: .text (16 bytes): [0]=bl ext_far (R_ARM_CALL), [4]=word(ext_abs) (R_ARM_ABS32), [8]=0, [12]=0
     *   sec 2: .bss  (16 bytes, SHT_NOBITS)
     *   sec 3: .strtab
     *   sec 4: .symtab (0=undef, 1=app_test_main in .text, 2=host_fn undef, 3=host_far undef)
     *   sec 5: .rel.text (R_ARM_CALL -> sym 3, R_ARM_ABS32 -> sym 2)
     */
    static uint8_t pkg[1024];
    memset(pkg, 0, sizeof(pkg));
    uint8_t *elf = pkg + EPAPP_HDR_SIZE;

    const char strtab[] = "\0app_test_main\0host_fn\0host_far\0";
    uint32_t off_text   = 64;
    uint32_t off_strtab = 96;
    uint32_t off_symtab = 144;
    uint32_t off_rel    = 224;
    uint32_t off_shdrs  = 256;
    uint32_t elf_size   = off_shdrs + 6U * 40U;

    /* ELF32 header */
    elf[0] = 0x7F; elf[1] = 'E'; elf[2] = 'L'; elf[3] = 'F';
    elf[4] = 1; elf[5] = 1; elf[6] = 1;
    w16(elf + 16, 1);  /* ET_REL */
    w16(elf + 18, 40); /* EM_ARM */
    w32(elf + 20, 1);
    w32(elf + 32, off_shdrs);
    w16(elf + 40, 52);
    w16(elf + 46, 40);
    w16(elf + 48, 6);

    /* .text: bl #-8 (0xEBFFFFFE) at +0, abs32 addend 4 at +4 */
    w32(elf + off_text + 0, 0xEBFFFFFEU);
    w32(elf + off_text + 4, 4U);

    /* .strtab */
    memcpy(elf + off_strtab, strtab, sizeof(strtab));

    /* .symtab (4 entries x 16 bytes) */
    uint8_t *s1 = elf + off_symtab + 16; /* app_test_main @ .text+0 */
    w32(s1 + 0, 1); w32(s1 + 4, 0); s1[12] = 0x12; w16(s1 + 14, 1);
    uint8_t *s2 = elf + off_symtab + 32; /* host_fn (SHN_UNDEF) */
    w32(s2 + 0, 15); s2[12] = 0x10; w16(s2 + 14, 0);
    uint8_t *s3 = elf + off_symtab + 48; /* host_far (SHN_UNDEF) */
    w32(s3 + 0, 23); s3[12] = 0x10; w16(s3 + 14, 0);

    /* .rel.text (2 entries x 8 bytes) */
    w32(elf + off_rel + 0, 0); w32(elf + off_rel + 4, (3U << 8) | 28U); /* R_ARM_CALL -> host_far */
    w32(elf + off_rel + 8, 4); w32(elf + off_rel + 12, (2U << 8) | 2U); /* R_ARM_ABS32 -> host_fn */

    /* Section headers */
    uint8_t *sh1 = elf + off_shdrs + 1 * 40; /* .text */
    w32(sh1 + 4, 1); w32(sh1 + 8, 6); w32(sh1 + 16, off_text); w32(sh1 + 20, 16); w32(sh1 + 32, 4);
    uint8_t *sh2 = elf + off_shdrs + 2 * 40; /* .bss */
    w32(sh2 + 4, 8); w32(sh2 + 8, 3); w32(sh2 + 16, 0); w32(sh2 + 20, 16); w32(sh2 + 32, 8);
    uint8_t *sh3 = elf + off_shdrs + 3 * 40; /* .strtab */
    w32(sh3 + 4, 3); w32(sh3 + 16, off_strtab); w32(sh3 + 20, sizeof(strtab));
    uint8_t *sh4 = elf + off_shdrs + 4 * 40; /* .symtab */
    w32(sh4 + 4, 2); w32(sh4 + 16, off_symtab); w32(sh4 + 20, 64); w32(sh4 + 24, 3); w32(sh4 + 36, 16);
    uint8_t *sh5 = elf + off_shdrs + 5 * 40; /* .rel.text */
    w32(sh5 + 4, 9); w32(sh5 + 16, off_rel); w32(sh5 + 20, 16); w32(sh5 + 24, 4); w32(sh5 + 28, 1); w32(sh5 + 36, 8);

    /* 64-byte EPAP header */
    uint32_t crc = epapp_crc32(elf, elf_size);
    w32(pkg + 0, EPAPP_MAGIC);
    w16(pkg + 4, EPAPP_VERSION);
    w16(pkg + 6, EPAPP_ABI_VER);
    w32(pkg + 8, 0);
    w32(pkg + 12, elf_size);
    w32(pkg + 16, crc);
    snprintf((char *)(pkg + 20), 24, "app_test_main");
    snprintf((char *)(pkg + 44), 20, "test_app");

    /* Sorted host export table: put host_far far away (0x12340000) to force veneer generation! */
    const epapp_sym_t syms[] = {
        { "host_far", (const void *)(uintptr_t)0x12340000U },
        { "host_fn",  (const void *)(uintptr_t)0x80010000U },
    };

    epapp_loaded_t mod;
    char err[128] = {0};
    int rc = epapp_load_mem(pkg, EPAPP_HDR_SIZE + elf_size, syms, 2, &mod, err, sizeof(err));
    assert(rc == 0);
    assert(mod.entry_addr == (uintptr_t)mod.mem_base);
    assert(mod.reloc_count == 2U);
    assert(mod.veneer_count == 1U); /* host_far > 32 MiB triggered automatic ARM32 veneer! */
    assert(r32(mod.mem_base + 4) == 0x80010004U); /* R_ARM_ABS32 with addend 4 */
    epapp_unload(&mod);

    /* Corrupt CRC must be rejected */
    pkg[EPAPP_HDR_SIZE + off_text] ^= 0xFFU;
    assert(epapp_load_mem(pkg, EPAPP_HDR_SIZE + elf_size, syms, 2, &mod, err, sizeof(err)) == -3);
}

static void test_bambu_proto_and_b01(void)
{
    /* 1. B0.1 syscfg board & screen names */
    assert(strcmp(syscfg_board_rev_name(EPASS_BOARD_REV_B0_1), "b0.1") == 0);
    assert(strcmp(syscfg_screen_name(EPASS_SCREEN_LCD10_SSD2828), "lcd10") == 0);

    /* 2. bambulab.txt parser (UTF-8 BOM, quotes, LAN + Cloud fallback, rotation, corner) */
    bambu_cfg_t cfg;
    const char *txt =
        "\xEF\xBB\xBF# comment\n"
        "printer_name = \"My A1 Mini\"\n"
        "printer_model=A1MINI\n"
        "printer_ip=192.168.1.88\n"
        "printer_serial=0309CA0001\n"
        "access_code=12345678\n"
        "rotation=90\n"
        "window_corner=bl\n"
        "cloud_account=u_998877\n"
        "cloud_token=tok_xyz\n";
    bambu_cfg_parse_text(&cfg, txt);
    assert(cfg.mode == BAMBU_MODE_LAN); /* auto-inferred from LAN credentials */
    assert(strcmp(cfg.printer_name, "My A1 Mini") == 0);
    assert(strcmp(cfg.printer_model, "A1MINI") == 0);
    assert(strcmp(cfg.printer_ip, "192.168.1.88") == 0);
    assert(cfg.rotation == 90 && cfg.hud_corner == 3);
    assert(bambu_cfg_has_lan(&cfg) && bambu_cfg_has_cloud(&cfg));
    assert(strcmp(bambu_cfg_effective_serial(&cfg, true), "0309CA0001") == 0);

    /* 3. MQTT 3.1.1 varint, CONNECT, SUBSCRIBE, PUBLISH (QoS0 & QoS1), PINGREQ */
    uint8_t vb[4];
    size_t vn = bambu_mqtt_encode_varint(vb, 16385U);
    assert(vn == 3U);
    uint32_t dv = 0; size_t dh = 0;
    assert(bambu_mqtt_decode_varint(vb, vn, &dv, &dh) == 1 && dv == 16385U && dh == 3U);

    uint8_t pkt[256];
    size_t cn = bambu_mqtt_build_connect(pkt, sizeof(pkt), "cid1", "bblp", "12345678", 60);
    assert(cn > 20U && pkt[0] == 0x10U);
    size_t sn = bambu_mqtt_build_subscribe(pkt, sizeof(pkt), 7, "device/0309CA0001/report");
    assert(sn > 10U && pkt[0] == 0x82U);
    size_t pn = bambu_mqtt_build_publish(pkt, sizeof(pkt), "device/0309CA0001/request",
                                         (const uint8_t *)"{\"a\":1}", 7U);
    assert(pn > 10U && pkt[0] == 0x30U);
    char topic[64];
    const uint8_t *pl = NULL; size_t pl_len = 0;
    assert(bambu_mqtt_parse_publish(pkt + 2, pn - 2, 0x00, topic, sizeof(topic), &pl, &pl_len));
    assert(strcmp(topic, "device/0309CA0001/request") == 0 && pl_len == 7U && memcmp(pl, "{\"a\":1}", 7) == 0);
    assert(bambu_mqtt_build_pingreq(pkt, sizeof(pkt)) == 2U && pkt[0] == 0xC0U && pkt[1] == 0x00U);

    /* 4. Bambu JSON report delta parser + AMS trays + lights_report */
    bambu_state_t st;
    bambu_state_init(&st);
    const char *rep1 =
        "{\"print\":{\"gcode_state\":\"RUNNING\",\"subtask_name\":\"Benchy.3mf\","
        "\"mc_percent\":42,\"mc_remaining_time\":75,\"layer_num\":88,\"total_layer_num\":210,"
        "\"nozzle_temper\":219.6,\"nozzle_target_temper\":220,\"bed_temper\":60.2,\"bed_target_temper\":60,"
        "\"chamber_temper\":34.5,\"cooling_fan_speed\":\"12\",\"spd_lvl\":3,"
        "\"lights_report\":[{\"node\":\"chamber_light\",\"mode\":\"on\"}],"
        "\"ams\":{\"ams\":[{\"tray\":[{\"tray_type\":\"PLA\",\"tray_color\":\"00AE42FF\",\"remain\":85},"
        "{\"tray_type\":\"PETG\",\"tray_color\":\"FFFFFFFF\",\"remain\":40}]}]}}}";
    assert(bambu_parse_report_json(rep1, strlen(rep1), &st));
    assert(st.online && strcmp(st.gcode_state, "RUNNING") == 0);
    assert(strcmp(bambu_state_label_zh(st.gcode_state), "打印中") == 0);
    assert(st.progress == 42 && st.remaining_min == 75 && st.layer_num == 88 && st.total_layer_num == 210);
    assert(st.nozzle_temp_x10 == 2196 && st.bed_temp_x10 == 602 && st.chamber_temp_x10 == 345);
    assert(st.fan_cooling_pct == 80 && st.spd_lvl == 3 && st.chamber_light);
    assert(st.ams_count == 2 && strcmp(st.ams_type[0], "PLA") == 0 && st.ams_color[0] == 0x00AE42U);

    /* Delta update preserves untouched fields */
    const char *rep2 = "{\"print\":{\"mc_percent\":45,\"gcode_state\":\"PAUSE\"}}";
    assert(bambu_parse_report_json(rep2, strlen(rep2), &st));
    assert(st.progress == 45 && strcmp(st.gcode_state, "PAUSE") == 0 && st.nozzle_temp_x10 == 2196);

    /* 5. A1/P1 TLS:6000 Camera 80-byte auth packet & 16-byte header */
    uint8_t auth[BAMBU_CAM_AUTH_LEN];
    bambu_cam_build_auth(auth, "87654321");
    assert(r32(auth + 0) == 0x40U && r32(auth + 4) == 0x3000U);
    assert(strcmp((const char *)(auth + 16), "bblp") == 0);
    assert(strcmp((const char *)(auth + 48), "87654321") == 0);

    uint8_t chdr[BAMBU_CAM_HDR_LEN] = {0};
    w32(chdr, 45678U);
    uint32_t flen = 0;
    assert(bambu_cam_parse_hdr(chdr, &flen) && flen == 45678U);
    w32(chdr, 9999999U);
    assert(!bambu_cam_parse_hdr(chdr, &flen));
}

int main(void)
{
    test_pcmon_proto();
    test_cast_proto();
    test_bili_proto();
    test_epapp_loader();
    test_bambu_proto_and_b01();
    printf("ALL V1.1.0 PCMON / CAST / BILIBILI / EPAPP LOADER TESTS PASSED\n");
    return 0;
}
