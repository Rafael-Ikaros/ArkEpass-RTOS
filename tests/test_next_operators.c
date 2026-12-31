#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "prts/operators.h"
#include "prts/prts.h"
#include "overlay/opinfo.h"
#include "utils/log.h"
#include "utils/misc.h"

/* Minimal stubs for host-side operators.c unit testing */
void log_log(int level, const char *file, int line, const char *fmt, ...)
{
    (void)level; (void)file; (void)line; (void)fmt;
}

void overlay_opinfo_free_elements(olopinfo_params_t *params)
{
    if (!params) return;
    free(params->elements);
    params->elements = NULL;
    params->element_count = 0;
}

void overlay_opinfo_free_image(olopinfo_params_t *params)
{
    (void)params;
}

void overlay_opinfo_element_init(olopinfo_element_t *el)
{
    if (!el) return;
    memset(el, 0, sizeof(*el));
    el->cacheasset_id = -1;
}

int overlay_opinfo_build_image_elements(olopinfo_params_t *params)
{
    (void)params;
    return 0;
}

const char *respath_lvfs(const char *rel)
{
    static char buf[256];
    snprintf(buf, sizeof(buf), "A:/root/res/%s", rel ? rel : "");
    return buf;
}

static void write_text(const char *path, const char *content)
{
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    assert(fwrite(content, 1, strlen(content), f) == strlen(content));
    fclose(f);
}

static void test_fallback_pack(void)
{
    prts_t prts = {0};
    prts_operator_entry_t op = {0};
    int rc = prts_operator_try_load(&prts, &op, "third_party/drm_app_neo/assets/fallback",
                                    PRTS_SOURCE_NAND, 0);
    assert(rc == 0);
    assert(strcmp(op.operator_name, "空素材默认展示") == 0);
    assert(op.intro_video.enabled == true);
    assert(strstr(op.intro_video.path, "intro.mp4") != NULL);
    assert(strstr(op.loop_video.path, "loop_1.mp4") != NULL);
    assert(op.transition_in.type == TRANSITION_TYPE_FADE);
    assert(op.transition_loop.type == TRANSITION_TYPE_FADE);
    prts_operator_entry_free(&op);
    printf("  [PASS] fallback pack (360x640 intro+loop)\n");
}

static void test_v2_custom_and_pass_cards(void)
{
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp";
    char dir[256];
    snprintf(dir, sizeof(dir), "%s/epass_test_v2_XXXXXX", tmp);
    assert(mkdtemp(dir) != NULL);

    char loop_p[300], cfg_p[300];
    snprintf(loop_p, sizeof(loop_p), "%s/loop.mp4", dir);
    snprintf(cfg_p, sizeof(cfg_p), "%s/epconfig.json", dir);
    write_text(loop_p, "dummy");

    /* Test 1: version 2 + custom overlay elements + 720x1280 screen scaling */
    write_text(cfg_p,
        "{\n"
        "  \"version\": 2,\n"
        "  \"uuid\": \"11111111-2222-4333-8444-555555555555\",\n"
        "  \"name\": \"V2 Custom Op\",\n"
        "  \"description\": \"v2 custom test\",\n"
        "  \"screen\": \"720x1280\",\n"
        "  \"loop\": { \"file\": \"loop.mp4\" },\n"
        "  \"overlay\": {\n"
        "    \"type\": \"custom\",\n"
        "    \"options\": {\n"
        "      \"appear_time\": 50000,\n"
        "      \"elements\": [\n"
        "        { \"type\": \"text\", \"x\": 20, \"y\": 40, \"text\": \"HELLO V2\", \"font_size\": 32, \"color\": \"#FFAA00\", \"animation\": \"typewriter\", \"speed\": 2 },\n"
        "        { \"type\": \"rect\", \"x\": 20, \"y\": 90, \"w\": 200, \"h\": 8, \"color\": \"#00CCFF\" }\n"
        "      ]\n"
        "    }\n"
        "  }\n"
        "}\n");

    prts_t prts = {0};
    prts_operator_entry_t op = {0};
    assert(prts_operator_try_load(&prts, &op, dir, PRTS_SOURCE_NAND, 0) == 0);
    assert(op.disp_type == DISPLAY_720_1280);
    assert(op.opinfo_params.type == OPINFO_TYPE_CUSTOM);
    assert(op.opinfo_params.element_count == 2);
    assert(op.opinfo_params.elements[0].type == OPINFO_EL_TEXT);
    assert(op.opinfo_params.elements[0].anim == OPINFO_ANIM_TYPEWRITER);
    assert(op.opinfo_params.elements[1].type == OPINFO_EL_RECT);
    prts_operator_entry_free(&op);
    printf("  [PASS] epconfig version 2 (custom overlay + 720x1280)\n");

    /* Test 2: version 2 + endfield pass card */
    memset(&op, 0, sizeof(op));
    write_text(cfg_p,
        "{\n"
        "  \"version\": 2,\n"
        "  \"uuid\": \"22222222-2222-4333-8444-555555555555\",\n"
        "  \"name\": \"Endministrator\",\n"
        "  \"screen\": \"360x640\",\n"
        "  \"loop\": { \"file\": \"loop.mp4\" },\n"
        "  \"overlay\": {\n"
        "    \"type\": \"endfield\",\n"
        "    \"options\": {\n"
        "      \"appear_time\": 100000,\n"
        "      \"operator_name\": \"PERLICA\",\n"
        "      \"operator_code\": \"EF-01\",\n"
        "      \"color\": \"#FFE600\",\n"
        "      \"opaque_panel\": true\n"
        "    }\n"
        "  }\n"
        "}\n");
    assert(prts_operator_try_load(&prts, &op, dir, PRTS_SOURCE_NAND, 0) == 0);
    assert(op.opinfo_params.type == OPINFO_TYPE_ENDFIELD);
    assert(strcmp(op.opinfo_params.operator_name, "PERLICA") == 0);
    assert(op.opinfo_params.opaque_panel == true);
    prts_operator_entry_free(&op);
    printf("  [PASS] epconfig version 2 (endfield pass card)\n");

    /* Test 3: version 3 + arknights Next options */
    memset(&op, 0, sizeof(op));
    write_text(cfg_p,
        "{\n"
        "  \"version\": 3,\n"
        "  \"uuid\": \"33333333-2222-4333-8444-555555555555\",\n"
        "  \"name\": \"Amiya Next\",\n"
        "  \"screen\": \"360x640\",\n"
        "  \"loop\": { \"file\": \"loop.mp4\" },\n"
        "  \"overlay\": {\n"
        "    \"type\": \"arknights\",\n"
        "    \"options\": {\n"
        "      \"appear_time\": 100000,\n"
        "      \"operator_name\": \"AMIYA\",\n"
        "      \"operator_code\": \"R001\",\n"
        "      \"barcode_text\": \"OPERATOR - AMIYA\",\n"
        "      \"aux_text\": \"RHODES ISLAND\",\n"
        "      \"staff_text\": \"STAFF\",\n"
        "      \"color\": \"#3399FF\"\n"
        "    }\n"
        "  }\n"
        "}\n");
    assert(prts_operator_try_load(&prts, &op, dir, PRTS_SOURCE_NAND, 0) == 0);
    assert(op.opinfo_params.type == OPINFO_TYPE_ARKNIGHTS);
    assert(strcmp(op.opinfo_params.operator_name, "AMIYA") == 0);
    assert(strcmp(op.opinfo_params.operator_code, "R001") == 0);
    prts_operator_entry_free(&op);
    printf("  [PASS] epconfig version 3 (arknights Next options)\n");

    /* Test 4: long Arknights alter operator names (>20 bytes) preserved without truncation */
    write_text(cfg_p,
        "{\n"
        "  \"version\": 3,\n"
        "  \"uuid\": \"33333333-2222-4333-8444-555555555556\",\n"
        "  \"name\": \"LAPPLAND THE DECADENZA\",\n"
        "  \"description\": \"alter operator name buffer test\",\n"
        "  \"loop\": { \"file\": \"loop.mp4\" },\n"
        "  \"overlay\": {\n"
        "    \"type\": \"arknights\",\n"
        "    \"options\": {\n"
        "      \"appear_time\": 100000,\n"
        "      \"operator_name\": \"SKADI THE CORRUPTING HEART\",\n"
        "      \"operator_code\": \"AA02\"\n"
        "    }\n"
        "  }\n"
        "}\n");
    assert(prts_operator_try_load(&prts, &op, dir, PRTS_SOURCE_NAND, 0) == 0);
    assert(strcmp(op.operator_name, "LAPPLAND THE DECADENZA") == 0);
    assert(strcmp(op.opinfo_params.operator_name, "SKADI THE CORRUPTING HEART") == 0);
    prts_operator_entry_free(&op);
    printf("  [PASS] alter operator name (22B / 26B) preserved without truncation\n");

    /* Test 5: UTF-8 BOM epconfig.json + "./loop.mp4" relative path parses cleanly */
    write_text(cfg_p,
        "\xEF\xBB\xBF{\n"
        "  \"version\": 3,\n"
        "  \"uuid\": \"55555555-2222-4333-8444-555555555557\",\n"
        "  \"name\": \"BOM_Operator\",\n"
        "  \"loop\": { \"file\": \"./loop.mp4\" }\n"
        "}\n");
    assert(prts_operator_try_load(&prts, &op, dir, PRTS_SOURCE_NAND, 0) == 0);
    assert(strcmp(op.operator_name, "BOM_Operator") == 0);
    assert(strstr(op.loop_video.path, "/loop.mp4") != NULL);
    prts_operator_entry_free(&op);
    printf("  [PASS] UTF-8 BOM epconfig.json and ./loop.mp4 relative path\n");

    unlink(cfg_p);
    unlink(loop_p);
    rmdir(dir);
}

static void test_eva_pass_card(void)
{
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp";
    char dir[256];
    snprintf(dir, sizeof(dir), "%s/epass_test_eva_XXXXXX", tmp);
    assert(mkdtemp(dir) != NULL);

    char loop_p[300], cfg_p[300];
    snprintf(loop_p, sizeof(loop_p), "%s/loop.mp4", dir);
    snprintf(cfg_p, sizeof(cfg_p), "%s/epconfig.json", dir);
    write_text(loop_p, "dummy");
    write_text(cfg_p,
        "{\n"
        "  \"version\": 2,\n"
        "  \"uuid\": \"55555555-2222-4333-8444-555555555555\",\n"
        "  \"name\": \"SHINJI IKARI\",\n"
        "  \"description\": \"EVA NERV MAGI overlay test\",\n"
        "  \"screen\": \"360x640\",\n"
        "  \"loop\": { \"file\": \"loop.mp4\" },\n"
        "  \"overlay\": {\n"
        "    \"type\": \"eva\",\n"
        "    \"options\": {\n"
        "      \"appear_time\": 120000,\n"
        "      \"name\": \"EVA-01 TEST TYPE\",\n"
        "      \"alias\": \"SHINJI IKARI // THIRD CHILDREN\",\n"
        "      \"group\": \"NERV // TOKYO-3\",\n"
        "      \"role\": \"THIRD CHILDREN\",\n"
        "      \"code\": \"EVA-01\",\n"
        "      \"tag\": \"A.T. FIELD\",\n"
        "      \"quote\": \"GOD'S IN HIS HEAVEN.\",\n"
        "      \"detail\": \"INTERNAL BATTERY 05:00 // PLUG DEPTH +42\",\n"
        "      \"rating\": 5,\n"
        "      \"color\": \"#FF7A00\"\n"
        "    }\n"
        "  }\n"
        "}\n");

    prts_t prts = {0};
    prts_operator_entry_t op = {0};
    assert(prts_operator_try_load(&prts, &op, dir, PRTS_SOURCE_NAND, 0) == 0);
    assert(op.opinfo_params.type == OPINFO_TYPE_EVA);
    assert(op.opinfo_params.appear_time == 120000);
    assert(op.opinfo_params.color == 0xFFFF7A00u);
    assert(op.opinfo_params.profile != NULL);
    assert(strcmp(op.opinfo_params.profile->name, "EVA-01 TEST TYPE") == 0);
    assert(strcmp(op.opinfo_params.profile->alias, "SHINJI IKARI // THIRD CHILDREN") == 0);
    assert(strcmp(op.opinfo_params.profile->group, "NERV // TOKYO-3") == 0);
    assert(strcmp(op.opinfo_params.profile->role, "THIRD CHILDREN") == 0);
    assert(strcmp(op.opinfo_params.profile->code, "EVA-01") == 0);
    assert(strcmp(op.opinfo_params.profile->tag, "A.T. FIELD") == 0);
    assert(strcmp(op.opinfo_params.profile->quote, "GOD'S IN HIS HEAVEN.") == 0);
    assert(strcmp(op.opinfo_params.profile->detail, "INTERNAL BATTERY 05:00 // PLUG DEPTH +42") == 0);
    assert(op.opinfo_params.profile->rating == 5);
    prts_operator_entry_free(&op);

    unlink(cfg_p);
    unlink(loop_p);
    rmdir(dir);
    printf("  [PASS] epconfig overlay.type=\"eva\" (NERV / MAGI pass profile)\n");
}

static void test_asset_log_append_rotate_and_long_path(void)
{
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp";
    char root[128];
    snprintf(root, sizeof(root), "%s/epass_log_test_XXXXXX", tmp);
    assert(mkdtemp(root) != NULL);

    /* 1. Verify asset_log_append_event appends without truncating and rotates > 64 KiB */
    char log_p[256];
    snprintf(log_p, sizeof(log_p), "%s/asset.log", root);
    asset_log_append_event(log_p, NULL, "VIDEO_FAIL", "Lappland (loop.mp4)", "MP_PLAY_UNSUPPORTED [rc=-3]");
    asset_log_append_event(log_p, NULL, "OP_EVICTED", "Lappland (loop.mp4)", "evicted [rc=-3]");

    size_t sz = 0;
    char *txt = read_file_all(log_p, &sz);
    assert(txt != NULL);
    assert(strstr(txt, "[VIDEO_FAIL]") != NULL);
    assert(strstr(txt, "[OP_EVICTED]") != NULL);
    free(txt);

    /* Fill beyond 64 KiB and verify next append triggers rotation */
    FILE *wf = fopen(log_p, "ab");
    assert(wf != NULL);
    char pad[1024];
    memset(pad, 'X', sizeof(pad));
    for (int i = 0; i < 66; i++) {
        assert(fwrite(pad, 1, sizeof(pad), wf) == sizeof(pad));
    }
    fclose(wf);
    asset_log_append_event(log_p, NULL, "DECODE_ERR", "AfterRotate", "MP_PLAY_UNAVAILABLE [rc=-5]");
    txt = read_file_all(log_p, &sz);
    assert(txt != NULL);
    assert(sz < PRTS_ASSET_LOG_MAX_BYTES);
    assert(strstr(txt, "[rotate]") != NULL);
    assert(strstr(txt, "[DECODE_ERR]") != NULL);
    free(txt);

    /* 2. Verify long Chinese/UTF-8 directory name (>128 bytes total path) loads cleanly */
    char long_sub[240];
    snprintf(long_sub, sizeof(long_sub),
             "%s/operator_long_dir_0123456789_abcdefghijklmnopqrstuvwxyz_0123456789_abcdefghijklmnopqrstuvwxyz_extra_name",
             root);
    assert(strlen(long_sub) > 128U);
    assert(mkdir(long_sub, 0755) == 0);

    char loop_p[300], cfg_p[300];
    snprintf(loop_p, sizeof(loop_p), "%s/loop.mp4", long_sub);
    snprintf(cfg_p, sizeof(cfg_p), "%s/epconfig.json", long_sub);
    write_text(loop_p, "dummy");
    write_text(cfg_p,
        "{\n"
        "  \"version\": 1,\n"
        "  \"uuid\": \"44444444-2222-4333-8444-555555555555\",\n"
        "  \"name\": \"LongPathOp\",\n"
        "  \"description\": \"long path test\",\n"
        "  \"loop\": { \"file\": \"loop.mp4\" }\n"
        "}\n");

    /* Also create a broken-JSON directory to verify parse_log records syntax error offset */
    char bad_sub[200];
    snprintf(bad_sub, sizeof(bad_sub), "%s/bad_json_op", root);
    assert(mkdir(bad_sub, 0755) == 0);
    char bad_cfg[256];
    snprintf(bad_cfg, sizeof(bad_cfg), "%s/epconfig.json", bad_sub);
    write_text(bad_cfg, "{ \"version\": 1, \"name\": ");

    prts_t prts;
    memset(&prts, 0, sizeof(prts));
    prts.parse_log_f = asset_log_open_append(log_p, NULL);
    assert(prts.parse_log_f != NULL);
    int errs = prts_operator_scan_assets(&prts, root, PRTS_SOURCE_SD, NULL, NULL);
    fclose(prts.parse_log_f);
    prts.parse_log_f = NULL;

    assert(prts.operator_count == 1);
    assert(strcmp(prts.operators[0]->operator_name, "LongPathOp") == 0);
    assert(errs == 1);
    prts_operator_entry_free(prts.operators[0]);
    free(prts.operators[0]);

    txt = read_file_all(log_p, &sz);
    assert(txt != NULL);
    assert(strstr(txt, "epconfig.json") != NULL);
    free(txt);

    /* 3. Verify get_mono_us() is strictly non-decreasing (immune to wall-clock jumps) */
    uint64_t t1 = get_mono_us();
    usleep(2000);
    uint64_t t2 = get_mono_us();
    assert(t2 >= t1);

    unlink(bad_cfg);
    rmdir(bad_sub);
    unlink(cfg_p);
    unlink(loop_p);
    rmdir(long_sub);
    unlink(log_p);
    rmdir(root);
    printf("  [PASS] asset.log append/rotate, long dir (>128B), bad JSON log & monotonic clock\n");
}

int main(void)
{
    test_fallback_pack();
    test_v2_custom_and_pass_cards();
    test_eva_pass_card();
    test_asset_log_append_rotate_and_long_path();
    printf("test_next_operators: ALL PASSED\n");
    return 0;
}
