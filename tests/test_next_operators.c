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

    char loop_p[256], cfg_p[256];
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

    unlink(cfg_p);
    unlink(loop_p);
    rmdir(dir);
}

int main(void)
{
    test_fallback_pack();
    test_v2_custom_and_pass_cards();
    printf("test_next_operators: ALL PASSED\n");
    return 0;
}
