#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "py/builtin.h"
#include "py/lexer.h"
#include "py/mphal.h"
#include "py/mperrno.h"
#include "py/runtime.h"

typedef void (*mpy_stdout_sink_t)(void *ctx, const char *str, size_t len);

static mpy_stdout_sink_t s_sink = NULL;
static void             *s_sink_ctx = NULL;

void mpy_set_stdout_sink(mpy_stdout_sink_t sink, void *ctx)
{
    s_sink = sink;
    s_sink_ctx = ctx;
}

void mp_hal_stdout_tx_strn_cooked(const char *str, size_t len)
{
    if (!str || len == 0U) return;
    if (s_sink) {
        s_sink(s_sink_ctx, str, len);
    } else {
        printf("%.*s", (int)len, str);
    }
}

mp_import_stat_t mp_import_stat(const char *path)
{
#ifndef EPASS_HOST_TEST
    FILE *fp = fopen(path, "rb");
    if (fp) {
        fclose(fp);
        return MP_IMPORT_STAT_FILE;
    }
#else
    (void)path;
#endif
    return MP_IMPORT_STAT_NO_EXIST;
}

mp_lexer_t *mp_lexer_new_from_file(qstr filename)
{
#ifndef EPASS_HOST_TEST
    const char *path = qstr_str(filename);
    FILE *fp = fopen(path, "rb");
    if (fp) {
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (sz > 0 && sz < 65536) {
            char *buf = (char *)m_new(char, (size_t)sz);
            size_t n = fread(buf, 1, (size_t)sz, fp);
            fclose(fp);
            return mp_lexer_new_from_str_len(filename, buf, n, 0);
        }
        fclose(fp);
    }
#else
    (void)filename;
#endif
    mp_raise_OSError(MP_ENOENT);
}

mp_obj_t mp_builtin_open(size_t n_args, const mp_obj_t *args, mp_map_t *kwargs)
{
    (void)n_args; (void)args; (void)kwargs;
    mp_raise_OSError(MP_EPERM);
}
MP_DEFINE_CONST_FUN_OBJ_KW(mp_builtin_open_obj, 1, mp_builtin_open);
