#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "port/micropython_embed.h"
#include "mpy_epass_hooks.h"

typedef void (*mpy_stdout_sink_t)(void *ctx, const char *str, size_t len);
extern void mpy_set_stdout_sink(mpy_stdout_sink_t sink, void *ctx);

typedef struct {
    char  *buf;
    size_t max_len;
    size_t pos;
} cap_t;

static void cap_sink(void *ctx, const char *str, size_t len)
{
    cap_t *c = (cap_t *)ctx;
    if (!c || !c->buf || c->pos + 1U >= c->max_len) return;
    size_t rem = c->max_len - 1U - c->pos;
    if (len > rem) len = rem;
    memcpy(c->buf + c->pos, str, len);
    c->pos += len;
    c->buf[c->pos] = '\0';
}

static int s_screen = 3;
static int s_bright = 6;
static int s_cur_op = 0;
static char s_last_warn[64];

static int  mock_get_screen(void) { return s_screen; }
static void mock_set_screen(int id) { s_screen = id; }
static void mock_warning(const char *t, const char *d, const char *i, uint32_t c)
{
    (void)d; (void)i; (void)c;
    snprintf(s_last_warn, sizeof(s_last_warn), "%s", t ? t : "");
}
static void mock_prts_status(int *st, int *cnt, int *idx)
{
    *st = 2; *cnt = 3; *idx = s_cur_op;
}
static int mock_set_op(int idx)
{
    if (idx < 0 || idx >= 3) return -1;
    s_cur_op = idx;
    return 0;
}
static int mock_get_op_info(int idx, char *n, size_t ns, char *d, size_t ds, int *src)
{
    if (idx < 0 || idx >= 3) return -1;
    snprintf(n, ns, "Operator_%d", idx);
    snprintf(d, ds, "Test operator #%d", idx);
    *src = (idx == 0) ? 0 : 1;
    return 0;
}
static int mock_get_bl(void) { return s_bright; }
static void mock_set_bl(int l) { s_bright = l; }
static uint32_t mock_uptime(void) { return 12345U; }
static int mock_bat(void) { return 3850; }

int main(void)
{
    static char heap[128 * 1024];
    char out[1024];

    mpy_epass_hooks_t h;
    memset(&h, 0, sizeof(h));
    h.get_screen = mock_get_screen;
    h.set_screen = mock_set_screen;
    h.warning = mock_warning;
    h.prts_status = mock_prts_status;
    h.set_operator = mock_set_op;
    h.get_operator_info = mock_get_op_info;
    h.get_brightness = mock_get_bl;
    h.set_brightness = mock_set_bl;
    h.uptime_ms = mock_uptime;
    h.battery_raw = mock_bat;
    mpy_epass_set_hooks(&h);

    int stack_top = 0;
    mp_embed_init(heap, sizeof(heap), &stack_top);

    cap_t cap = { out, sizeof(out), 0 };
    out[0] = '\0';
    mpy_set_stdout_sink(cap_sink, &cap);
    const char *script =
        "import epass, json, math\n"
        "epass.set_brightness(8)\n"
        "epass.set_operator(2)\n"
        "epass.set_screen(1)\n"
        "epass.warning('TEST_WARN', 'desc')\n"
        "st = epass.prts_status()\n"
        "op = epass.get_operator_info(2)\n"
        "print(json.dumps({'bl': epass.get_brightness(), 'scr': epass.get_screen(), "
        "'op': op['name'], 'cnt': st['operator_count'], 'idx': st['operator_index'], "
        "'up': epass.uptime_ms(), 'bat': epass.battery_raw(), 'sq': int(math.sqrt(81))}))\n";

    mp_embed_exec_str(script);
    mpy_set_stdout_sink(NULL, NULL);
    mp_embed_deinit();

    fprintf(stderr, "MPy output: %s\n", out);
    assert(s_bright == 8);
    assert(s_cur_op == 2);
    assert(s_screen == 1);
    assert(strcmp(s_last_warn, "TEST_WARN") == 0);
    assert(strstr(out, "\"Operator_2\"") != NULL);
    assert(strstr(out, "\"sq\": 9") != NULL);
    assert(strstr(out, "\"bat\": 3850") != NULL);

    printf("test_mpy_embed: ALL PASSED\n");
    return 0;
}
