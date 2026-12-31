/*
 * ArkEPass GalLauncher - KAG3-compatible scenario engine.
 *
 * Design notes:
 *  - The scenario is kept as UTF-8 text and executed with a byte cursor.
 *    Labels are offsets; call/return keeps (scenario, offset) frames.
 *  - Text is accumulated in a message box buffer. Control tags may pause the
 *    runner (WAIT_CLICK / WAIT_CHOICE / WAIT_TIMER) or end the chapter.
 *  - Both KAG3 core tags ([l][r][p][link]...) and the common NVL / KAGEx
 *    command-line extensions (@bg, @chara_show, @say, @select...) are handled.
 *  - TJS2 is not executed; a small expression evaluator covers the common
 *    f.* variable conditions/assignments. Unsupported commands are ignored
 *    and counted in unsupported_count.
 */
#include "gal_engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gal_enc.h"

#define ATTR_MAX       12
#define ATTR_VAL_MAX   256
#define EXPR_STR_MAX   128

typedef struct {
    char key[24];
    char val[ATTR_VAL_MAX];
} kag_attr_t;

typedef struct {
    bool   is_str;
    double num;
    char   str[EXPR_STR_MAX];
} ev_val_t;

typedef struct {
    const char *p;
    const char *end;
    gal_engine_t *e;
    bool err;
} ev_t;

#define GAL_SNAP_MAGIC   0x47414c53u /* "GALS" */
#define GAL_SNAP_VERSION 1u

typedef struct {
    uint32_t     magic;
    uint32_t     version;
    uint32_t     engine_size;
    uint32_t     checksum;
    gal_engine_t engine;
    gal_var_t    vars[GAL_MAX_VARS];
} gal_snapshot_t;

static void history_capture(gal_engine_t *e);
static int  gal_engine_run_inner(gal_engine_t *e);

static int gal_ascii_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

static bool gal_ascii_isalpha(int c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool gal_ascii_isdigit(int c)
{
    return c >= '0' && c <= '9';
}

static bool gal_ascii_isalnum(int c)
{
    return gal_ascii_isalpha(c) || gal_ascii_isdigit(c);
}

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int gal_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (char)gal_ascii_lower((unsigned char)*a++);
        char cb = (char)gal_ascii_lower((unsigned char)*b++);
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static const char *attr_get(const kag_attr_t *attrs, int n, const char *key)
{
    for (int i = 0; i < n; i++) {
        if (gal_ieq(attrs[i].key, key)) return attrs[i].val;
    }
    return NULL;
}

/* Parse "name k=v k2=\"v 2\"" into name + attributes. Returns attr count. */
static int parse_tag_attrs(const char *s, char *name, size_t namecap,
                           kag_attr_t *attrs, int max_attrs)
{
    const char *p = s;
    if (name && namecap) name[0] = '\0';
    while (*p == ' ' || *p == '\t' || *p == '\r') p++;
    {
        size_t n = 0;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '=' &&
               *p != ']' && *p != '\n') {
            if (name && n + 1 < namecap) name[n++] = *p;
            p++;
        }
        if (name && namecap) name[n] = '\0';
    }
    int count = 0;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r') p++;
        if (!*p || *p == '\n' || *p == ']') break;
        char key[24];
        size_t kn = 0;
        while (*p && *p != '=' && *p != ' ' && *p != '\t' && *p != '\r' &&
               *p != '\n' && *p != ']') {
            if (kn + 1 < sizeof(key)) key[kn++] = *p;
            p++;
        }
        key[kn] = '\0';
        if (!*p || *p != '=') {
            /* flag-style attribute */
            if (count < max_attrs && kn > 0) {
                snprintf(attrs[count].key, sizeof(attrs[count].key), "%s", key);
                snprintf(attrs[count].val, sizeof(attrs[count].val), "1");
                count++;
            }
            continue;
        }
        p++; /* '=' */
        while (*p == ' ' || *p == '\t') p++;
        char val[ATTR_VAL_MAX];
        size_t vn = 0;
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            while (*p && *p != q) {
                if (*p == '\\' && p[1]) p++;
                if (vn + 1 < sizeof(val)) val[vn++] = *p;
                p++;
            }
            if (*p == q) p++;
        } else {
            while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n' &&
                   *p != ']') {
                if (vn + 1 < sizeof(val)) val[vn++] = *p;
                p++;
            }
        }
        val[vn] = '\0';
        if (count < max_attrs && kn > 0) {
            snprintf(attrs[count].key, sizeof(attrs[count].key), "%s", key);
            snprintf(attrs[count].val, sizeof(attrs[count].val), "%s", val);
            count++;
        }
    }
    return count;
}

static void gap_copy(char *dst, size_t cap, const char *src)
{
    if (cap) snprintf(dst, cap, "%s", src ? src : "");
}

static void gap_append(char *dst, size_t *len, size_t cap, const char *s, size_t n)
{
    if (*len + n >= cap) {
        if (*len + 1 >= cap) return;
        n = cap - 1 - *len;
    }
    memcpy(dst + *len, s, n);
    *len += n;
    dst[*len] = '\0';
}

static void msg_append(gal_engine_t *e, const char *s, size_t n)
{
    if (e->link_active) {
        gap_append(e->link_text, &e->link_text_len, sizeof(e->link_text), s, n);
    } else {
        gap_append(e->msg, &e->msg_len, sizeof(e->msg), s, n);
    }
}

static void msg_append_str(gal_engine_t *e, const char *s)
{
    msg_append(e, s, strlen(s));
}

/* ------------------------------------------------------------------ */
/* variables + expression evaluator                                    */
/* ------------------------------------------------------------------ */

static gal_var_t *var_find(gal_engine_t *e, const char *name)
{
    for (int i = 0; i < e->var_count; i++) {
        if (strcmp(e->vars[i].name, name) == 0) return &e->vars[i];
    }
    return NULL;
}

static void ev_format_num(double n, char *out, size_t cap)
{
    if (isfinite(n) && n == (double)(long long)n &&
        n > -1e15 && n < 1e15) {
        snprintf(out, cap, "%.0f", n);
    } else {
        snprintf(out, cap, "%.6g", n);
    }
}

static gal_var_t *var_ensure(gal_engine_t *e, const char *name)
{
    gal_var_t *v = var_find(e, name);
    if (v) return v;
    if (e->var_count >= GAL_MAX_VARS) return NULL;
    v = &e->vars[e->var_count++];
    memset(v, 0, sizeof(*v));
    snprintf(v->name, sizeof(v->name), "%s", name);
    return v;
}

static void var_set_num(gal_engine_t *e, const char *name, double n)
{
    gal_var_t *v = var_ensure(e, name);
    if (!v) return;
    v->is_num = true;
    v->num = n;
    ev_format_num(n, v->val, sizeof(v->val));
}

static void var_set_str(gal_engine_t *e, const char *name, const char *s)
{
    gal_var_t *v = var_ensure(e, name);
    if (!v) return;
    v->is_num = false;
    snprintf(v->val, sizeof(v->val), "%s", s ? s : "");
    v->num = 0;
}

static void ev_ws(ev_t *v)
{
    while (v->p < v->end && (*v->p == ' ' || *v->p == '\t' || *v->p == '\r' ||
                             *v->p == '\n')) {
        v->p++;
    }
}

/* Local fmod: avoids pulling libm's fmod into the .epapp dependency set.
 * C's fmod truncates the quotient toward zero, which matches the cast. */
static double gal_fmod(double x, double y)
{
    if (y == 0.0) return 0.0;
    double q = x / y;
    if (q > -9.0e15 && q < 9.0e15) {
        return x - (double)(long long)q * y;
    }
    return 0.0;
}

static bool ev_match(ev_t *v, const char *op)
{
    ev_ws(v);
    size_t n = strlen(op);
    if ((size_t)(v->end - v->p) >= n && memcmp(v->p, op, n) == 0) {
        v->p += n;
        return true;
    }
    return false;
}

static bool ev_truthy(const ev_val_t *v)
{
    if (v->is_str) return v->str[0] != '\0';
    return v->num != 0.0;
}

static double ev_num(const ev_val_t *v)
{
    if (v->is_str) return strtod(v->str, NULL);
    return v->num;
}

static void ev_to_str(const ev_val_t *v, char *out, size_t cap)
{
    if (v->is_str) {
        snprintf(out, cap, "%s", v->str);
    } else {
        ev_format_num(v->num, out, cap);
    }
}

static ev_val_t ev_num_val(double n)
{
    ev_val_t r;
    memset(&r, 0, sizeof(r));
    r.is_str = false;
    r.num = n;
    return r;
}

static ev_val_t ev_str_val(const char *s)
{
    ev_val_t r;
    memset(&r, 0, sizeof(r));
    r.is_str = true;
    snprintf(r.str, sizeof(r.str), "%s", s ? s : "");
    return r;
}

static ev_val_t ev_parse_or(ev_t *v);

static ev_val_t ev_parse_primary(ev_t *v)
{
    ev_ws(v);
    if (v->p >= v->end) return ev_num_val(0.0);
    char c = *v->p;
    if (c == '(') {
        v->p++;
        ev_val_t r = ev_parse_or(v);
        ev_match(v, ")");
        return r;
    }
    if (c == '!') {
        v->p++;
        ev_val_t a = ev_parse_primary(v);
        return ev_num_val(!ev_truthy(&a));
    }
    if (c == '-') {
        v->p++;
        ev_val_t a = ev_parse_primary(v);
        return ev_num_val(-ev_num(&a));
    }
    if (c == '+') {
        v->p++;
        return ev_parse_primary(v);
    }
    if (c == '"' || c == '\'') {
        char q = *v->p++;
        char buf[EXPR_STR_MAX];
        size_t n = 0;
        while (v->p < v->end && *v->p != q) {
            char ch = *v->p++;
            if (ch == '\\' && v->p < v->end) {
                char esc = *v->p++;
                if (esc == 'n') ch = '\n';
                else if (esc == 't') ch = '\t';
                else ch = esc;
            }
            if (n + 1 < sizeof(buf)) buf[n++] = ch;
        }
        if (v->p < v->end && *v->p == q) v->p++;
        buf[n] = '\0';
        return ev_str_val(buf);
    }
    if (gal_ascii_isdigit((unsigned char)c) || (c == '.' && v->p + 1 < v->end &&
                                      gal_ascii_isdigit((unsigned char)v->p[1]))) {
        char tmp[64];
        size_t n = 0;
        while (v->p < v->end && n + 1 < sizeof(tmp) &&
               (gal_ascii_isdigit((unsigned char)*v->p) || *v->p == '.' ||
                *v->p == 'e' || *v->p == 'E' ||
                ((*v->p == '+' || *v->p == '-') && n > 0 &&
                 (tmp[n - 1] == 'e' || tmp[n - 1] == 'E')))) {
            tmp[n++] = *v->p++;
        }
        tmp[n] = '\0';
        return ev_num_val(strtod(tmp, NULL));
    }
    if (gal_ascii_isalpha((unsigned char)c) || c == '_') {
        char ident[GAL_NAME_MAX];
        size_t n = 0;
        while (v->p < v->end &&
               (gal_ascii_isalnum((unsigned char)*v->p) || *v->p == '_' || *v->p == '.' ||
                *v->p == '$')) {
            if (n + 1 < sizeof(ident)) ident[n++] = *v->p;
            v->p++;
        }
        ident[n] = '\0';
        if (strcmp(ident, "true") == 0) return ev_num_val(1.0);
        if (strcmp(ident, "false") == 0) return ev_num_val(0.0);
        if (strcmp(ident, "null") == 0 || strcmp(ident, "void") == 0)
            return ev_num_val(0.0);
        gal_var_t *gv = var_find(v->e, ident);
        if (!gv) return ev_num_val(0.0);
        return gv->is_num ? ev_num_val(gv->num) : ev_str_val(gv->val);
    }
    v->p++; /* unknown */
    return ev_num_val(0.0);
}

static ev_val_t ev_parse_unary(ev_t *v)
{
    return ev_parse_primary(v);
}

static ev_val_t ev_parse_mul(ev_t *v)
{
    ev_val_t l = ev_parse_unary(v);
    for (;;) {
        ev_ws(v);
        if (v->p >= v->end) break;
        char op = *v->p;
        if (op != '*' && op != '/' && op != '%') break;
        v->p++;
        if (op == '*' && v->p < v->end && *v->p == '*') {
            /* TJS power operator? treat '**' as multiply to stay benign. */
            v->p++;
        }
        ev_val_t r = ev_parse_unary(v);
        double a = ev_num(&l), b = ev_num(&r);
        double o = 0;
        if (op == '*') o = a * b;
        else if (op == '/' && b != 0) o = a / b;
        else if (op == '%' && b != 0) o = gal_fmod(a, b);
        l = ev_num_val(o);
    }
    return l;
}

static ev_val_t ev_parse_add(ev_t *v)
{
    ev_val_t l = ev_parse_mul(v);
    for (;;) {
        ev_ws(v);
        if (v->p >= v->end) break;
        char op = *v->p;
        if (op != '+' && op != '-') break;
        v->p++;
        ev_val_t r = ev_parse_mul(v);
        if (op == '+') {
            if (l.is_str || r.is_str) {
                char a[EXPR_STR_MAX], b[EXPR_STR_MAX], out[EXPR_STR_MAX];
                ev_to_str(&l, a, sizeof(a));
                ev_to_str(&r, b, sizeof(b));
                snprintf(out, sizeof(out), "%s%s", a, b);
                l = ev_str_val(out);
            } else {
                l = ev_num_val(l.num + r.num);
            }
        } else {
            l = ev_num_val(ev_num(&l) - ev_num(&r));
        }
    }
    return l;
}

static ev_val_t ev_parse_rel(ev_t *v)
{
    ev_val_t l = ev_parse_add(v);
    for (;;) {
        ev_ws(v);
        if (v->p >= v->end) break;
        const char *op = NULL;
        if (v->p + 1 < v->end && v->p[0] == '<' && v->p[1] == '=') op = "<=";
        else if (v->p + 1 < v->end && v->p[0] == '>' && v->p[1] == '=') op = ">=";
        else if (*v->p == '<') op = "<";
        else if (*v->p == '>') op = ">";
        else break;
        v->p += strlen(op);
        ev_val_t r = ev_parse_add(v);
        double a = ev_num(&l), b = ev_num(&r);
        int res;
        if (!strcmp(op, "<=")) res = a <= b;
        else if (!strcmp(op, ">=")) res = a >= b;
        else if (!strcmp(op, "<")) res = a < b;
        else res = a > b;
        l = ev_num_val(res);
    }
    return l;
}

static ev_val_t ev_parse_eq(ev_t *v)
{
    ev_val_t l = ev_parse_rel(v);
    for (;;) {
        ev_ws(v);
        if (v->p + 1 >= v->end) break;
        int ne = 0;
        if (v->p[0] == '=' && v->p[1] == '=') { /* equality */ }
        else if (v->p[0] == '!' && v->p[1] == '=') ne = 1;
        else break;
        v->p += 2;
        ev_val_t r = ev_parse_rel(v);
        int res;
        if (l.is_str || r.is_str) {
            char a[EXPR_STR_MAX], b[EXPR_STR_MAX];
            ev_to_str(&l, a, sizeof(a));
            ev_to_str(&r, b, sizeof(b));
            res = (strcmp(a, b) == 0);
        } else {
            res = (l.num == r.num);
        }
        if (ne) res = !res;
        l = ev_num_val(res);
    }
    return l;
}

static ev_val_t ev_parse_and(ev_t *v)
{
    ev_val_t l = ev_parse_eq(v);
    for (;;) {
        ev_ws(v);
        if (!(v->p + 1 < v->end && v->p[0] == '&' && v->p[1] == '&')) break;
        v->p += 2;
        ev_val_t r = ev_parse_eq(v);
        l = ev_num_val(ev_truthy(&l) && ev_truthy(&r));
    }
    return l;
}

static ev_val_t ev_parse_or(ev_t *v)
{
    ev_val_t l = ev_parse_and(v);
    for (;;) {
        ev_ws(v);
        if (!(v->p + 1 < v->end && v->p[0] == '|' && v->p[1] == '|')) break;
        v->p += 2;
        ev_val_t r = ev_parse_and(v);
        l = ev_num_val(ev_truthy(&l) || ev_truthy(&r));
    }
    return l;
}

static const char *expr_strip_amp(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '&') {
        s++;
        while (*s == ' ' || *s == '\t') s++;
    }
    return s;
}

/* Evaluate an expression. Returns false on (soft) failure. */
static bool gal_eval(gal_engine_t *e, const char *expr, ev_val_t *out)
{
    if (!expr) return false;
    const char *s = expr_strip_amp(expr);
    ev_t v;
    v.p = s;
    v.end = s + strlen(s);
    v.e = e;
    v.err = false;
    ev_val_t r = ev_parse_or(&v);
    if (out) *out = r;
    return true;
}

/* Evaluate exp="..." attribute or fail with false. */
static bool gal_eval_attr(gal_engine_t *e, const kag_attr_t *attrs, int n,
                          const char *key, ev_val_t *out)
{
    const char *ex = attr_get(attrs, n, key);
    if (!ex) ex = attr_get(attrs, n, "exp");
    if (!ex) ex = attr_get(attrs, n, "cond");
    if (!ex) return false;
    return gal_eval(e, ex, out);
}

/* Support simple assignments: f.x = expr, f.x += expr, f.x++, -- */
static bool gal_eval_assign(gal_engine_t *e, const char *expr)
{
    if (!expr) return false;
    const char *p = expr;
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '&') p++;
    char name[GAL_NAME_MAX];
    size_t n = 0;
    while (*p && (gal_ascii_isalnum((unsigned char)*p) || *p == '_' || *p == '.' ||
                  *p == '$')) {
        if (n + 1 < sizeof(name)) name[n++] = *p;
        p++;
    }
    name[n] = '\0';
    if (n == 0) {
        ev_val_t tmp;
        return gal_eval(e, expr, &tmp);
    }
    while (*p == ' ' || *p == '\t') p++;
    if (p[0] == '+' && p[1] == '+') {
        gal_var_t *gv = var_find(e, name);
        double cur = gv ? (gv->is_num ? gv->num : strtod(gv->val, NULL)) : 0.0;
        var_set_num(e, name, cur + 1.0);
        return true;
    }
    if (p[0] == '-' && p[1] == '-') {
        gal_var_t *gv = var_find(e, name);
        double cur = gv ? (gv->is_num ? gv->num : strtod(gv->val, NULL)) : 0.0;
        var_set_num(e, name, cur - 1.0);
        return true;
    }
    char op = 0;
    if (*p == '=' && p[1] != '=') {
        op = '=';
        p++;
    } else if ((p[0] == '+' || p[0] == '-' || p[0] == '*' || p[0] == '/' ||
                p[0] == '%') && p[1] == '=') {
        op = p[0];
        p += 2;
    } else {
        ev_val_t tmp;
        return gal_eval(e, expr, &tmp);
    }
    ev_val_t rv;
    if (!gal_eval(e, p, &rv)) return false;
    if (op == '=') {
        if (rv.is_str) var_set_str(e, name, rv.str);
        else var_set_num(e, name, rv.num);
        return true;
    }
    gal_var_t *gv = var_find(e, name);
    double cur = 0;
    if (gv) {
        if (gv->is_num) cur = gv->num;
        else cur = strtod(gv->val, NULL);
    } else {
        var_set_num(e, name, 0);
    }
    double rhs = ev_num(&rv);
    double out = cur;
    if (op == '+') out = cur + rhs;
    else if (op == '-') out = cur - rhs;
    else if (op == '*') out = cur * rhs;
    else if (op == '/' && rhs != 0) out = cur / rhs;
    else if (op == '%' && rhs != 0) out = gal_fmod(cur, rhs);
    var_set_num(e, name, out);
    return true;
}

/* ------------------------------------------------------------------ */
/* scenario loading + labels                                           */
/* ------------------------------------------------------------------ */

#if defined(EPASS_SIMULATOR) || (defined(EPASS_PLATFORM_F1C) && defined(__arm__))
extern uint64_t bsp_timer_get_us64(void);
static uint32_t default_now_ms(void)
{
    return (uint32_t)(bsp_timer_get_us64() / 1000ULL);
}
#else
static uint32_t default_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U);
}
#endif

static void clear_labels(gal_engine_t *e)
{
    free(e->labels);
    e->labels = NULL;
    e->label_count = 0;
}

static void add_label(gal_engine_t *e, const char *name, size_t pos)
{
    if (e->label_count >= GAL_MAX_LABELS || !name || !*name) return;
    gal_label_t *grown = (gal_label_t *)realloc(
        e->labels, (size_t)(e->label_count + 1) * sizeof(*grown));
    if (!grown) return;
    e->labels = grown;
    snprintf(e->labels[e->label_count].name,
             sizeof(e->labels[e->label_count].name), "%s", name);
    e->labels[e->label_count].pos = pos;
    e->label_count++;
}

static void strip_label_name(char *label)
{
    char *bar = strchr(label, '|');
    if (bar) *bar = '\0';
    char *s = label;
    while (*s == ' ' || *s == '\t') s++;
    if (s != label) memmove(label, s, strlen(s) + 1);
    size_t n = strlen(label);
    while (n > 0 && (label[n - 1] == ' ' || label[n - 1] == '\t' ||
                     label[n - 1] == '\r')) {
        label[--n] = '\0';
    }
}

static void scan_labels(gal_engine_t *e)
{
    size_t i = 0;
    while (i < e->text_len) {
        size_t line_start = i;
        size_t q = i;
        while (q < e->text_len && (e->text[q] == ' ' || e->text[q] == '\t')) q++;
        if (q < e->text_len && e->text[q] == '*') {
            char label[128];
            size_t n = 0;
            q++;
            while (q < e->text_len && e->text[q] != '\n' && e->text[q] != '|' &&
                   e->text[q] != ' ' && e->text[q] != '\t' && n + 1 < sizeof(label)) {
                label[n++] = e->text[q++];
            }
            label[n] = '\0';
            add_label(e, label, line_start);
        }
        while (i < e->text_len && e->text[i] != '\n') i++;
        if (i < e->text_len) i++;
    }
}

static int load_scenario(gal_engine_t *e, const char *storage)
{
    char chosen[GAL_STORAGE_MAX] = "";
    size_t raw_len = 0;
    uint8_t *raw = gal_vfs_read_asset(e->vfs, storage, GAL_SCRIPT_EXTS,
                                      GAL_SCRIPT_EXT_COUNT, &raw_len,
                                      GAL_SCRIPT_MAX, chosen, sizeof(chosen));
    if (!raw) {
        snprintf(e->error, sizeof(e->error), "scenario not found: %s", storage);
        return -1;
    }
    size_t utf_len = 0;
    char *utf = gal_decode_to_utf8(raw, raw_len, GAL_ENC_AUTO, &utf_len);
    free(raw);
    if (!utf) {
        snprintf(e->error, sizeof(e->error), "cannot decode scenario: %s", storage);
        return -1;
    }
    /* normalise CRLF / CR to LF in-place */
    size_t w = 0;
    for (size_t r = 0; r < utf_len; r++) {
        if (utf[r] == '\r') {
            if (r + 1 < utf_len && utf[r + 1] == '\n') continue;
            utf[w++] = '\n';
        } else {
            utf[w++] = utf[r];
        }
    }
    utf[w] = '\0';

    free(e->text);
    e->text = utf;
    e->text_len = w;
    e->pos = 0;
    e->link_active = false;
    e->link_text_len = 0;
    e->if_depth = 0;
    e->at_eof_shown = false;
    snprintf(e->scen, sizeof(e->scen), "%s", chosen[0] ? chosen : storage);
    clear_labels(e);
    scan_labels(e);
    if (e->label_count == 0) {
        /* no labels is legal; keep going */
    }
    return 0;
}

size_t gal_engine_find_label(const gal_engine_t *e, const char *label)
{
    if (!e || !label) return (size_t)-1;
    while (*label == '*' || *label == ' ' || *label == '\t') label++;
    char tmp[128];
    snprintf(tmp, sizeof(tmp), "%s", label);
    strip_label_name(tmp);
    for (int i = 0; i < e->label_count; i++) {
        if (strcmp(e->labels[i].name, tmp) == 0) return e->labels[i].pos;
    }
    for (int i = 0; i < e->label_count; i++) {
        if (gal_ieq(e->labels[i].name, tmp)) return e->labels[i].pos;
    }
    return (size_t)-1;
}

static int jump_to(gal_engine_t *e, const char *storage, const char *target)
{
    if (storage && *storage) {
        if (load_scenario(e, storage) != 0) return -1;
    }
    if (target && *target) {
        size_t p = gal_engine_find_label(e, target);
        if (p == (size_t)-1) {
            snprintf(e->error, sizeof(e->error), "label not found: %s (in %s)",
                     target, e->scen);
            return -1;
        }
        e->pos = p;
    } else if (storage && *storage) {
        e->pos = 0;
    }
    e->if_depth = 0;
    e->link_active = false;
    e->link_text_len = 0;
    e->at_eof_shown = false;
    return 0;
}

/* ------------------------------------------------------------------ */
/* conditionals                                                        */
/* ------------------------------------------------------------------ */

/* Scan forward for a matching elsif/else/endif.
 * stop_at_branch: stop at depth-0 elsif/else (evaluating elsif) or endif.
 * Otherwise stop at depth-0 endif only.
 * Returns true when e->pos was set to a taken branch (elsif==true or else). */
static bool skip_cond_scan(gal_engine_t *e, bool stop_at_branch)
{
    int depth = 0;
    while (e->pos < e->text_len) {
        bool line_start = (e->pos == 0 || e->text[e->pos - 1] == '\n');
        if (line_start) {
            size_t q = e->pos;
            while (q < e->text_len && (e->text[q] == ' ' || e->text[q] == '\t'))
                q++;
            if (q < e->text_len && e->text[q] == '@') {
                size_t eol = q;
                while (eol < e->text_len && e->text[eol] != '\n') eol++;
                size_t body_len = eol - q - 1;
                if (body_len > 512) body_len = 512;
                char body[520];
                memcpy(body, e->text + q + 1, body_len);
                body[body_len] = '\0';
                char name[32];
                kag_attr_t attrs[ATTR_MAX];
                int na = parse_tag_attrs(body, name, sizeof(name), attrs, ATTR_MAX);
                size_t next = (eol < e->text_len) ? eol + 1 : e->text_len;

                if (gal_ieq(name, "if")) {
                    depth++;
                } else if (gal_ieq(name, "endif")) {
                    if (depth == 0) { e->pos = next; return false; }
                    depth--;
                } else if (gal_ieq(name, "elsif") && depth == 0) {
                    /* evaluate attrs via a temporary copy to avoid side effects */
                    if (stop_at_branch) {
                        ev_val_t v;
                        if (gal_eval_attr(e, attrs, na, "exp", &v) && ev_truthy(&v)) {
                            e->pos = next;
                            return true;
                        }
                    }
                    /* keep scanning */
                } else if (gal_ieq(name, "else") && depth == 0) {
                    if (stop_at_branch) { e->pos = next; return true; }
                }
                /* command lines that look like our own tags but include body are fine */
                e->pos = next;
                continue;
            }
            if (q < e->text_len && (e->text[q] == ';' || e->text[q] == '#' ||
                                    e->text[q] == '*')) {
                size_t eol = q;
                while (eol < e->text_len && e->text[eol] != '\n') eol++;
                e->pos = (eol < e->text_len) ? eol + 1 : e->text_len;
                continue;
            }
        }
        if (e->text[e->pos] == '[') {
            size_t close = e->pos + 1;
            while (close < e->text_len && e->text[close] != ']' &&
                   e->text[close] != '\n') close++;
            if (close < e->text_len && e->text[close] == ']') {
                size_t body_len = close - e->pos - 1;
                if (body_len > 512) body_len = 512;
                char body[520];
                memcpy(body, e->text + e->pos + 1, body_len);
                body[body_len] = '\0';
                char name[32];
                kag_attr_t attrs[ATTR_MAX];
                int na = parse_tag_attrs(body, name, sizeof(name), attrs, ATTR_MAX);
                size_t next = close + 1;
                if (gal_ieq(name, "if")) {
                    depth++;
                } else if (gal_ieq(name, "endif")) {
                    if (depth == 0) { e->pos = next; return false; }
                    depth--;
                } else if (gal_ieq(name, "elsif") && depth == 0) {
                    if (stop_at_branch) {
                        ev_val_t v;
                        if (gal_eval_attr(e, attrs, na, "exp", &v) && ev_truthy(&v)) {
                            e->pos = next;
                            return true;
                        }
                    }
                } else if (gal_ieq(name, "else") && depth == 0) {
                    if (stop_at_branch) { e->pos = next; return true; }
                }
                e->pos = next;
                continue;
            }
        }
        e->pos++;
    }
    return false;
}

/* Skip raw block until @endname or [endname] (macro / iscript / ignore). */
static void skip_block(gal_engine_t *e, const char *endname)
{
    size_t en = strlen(endname);
    while (e->pos < e->text_len) {
        char c = e->text[e->pos];
        if (c == '@' || c == '[') {
            size_t j = e->pos + 1;
            bool match = (j + en <= e->text_len &&
                          memcmp(e->text + j, endname, en) == 0);
            if (match) {
                size_t k = j + en;
                if (k >= e->text_len || e->text[k] == ']' || e->text[k] == ' ' ||
                    e->text[k] == '\t' || e->text[k] == '\n' || e->text[k] == '\r') {
                    while (k < e->text_len && e->text[k] != '\n' && e->text[k] != ']')
                        k++;
                    if (k < e->text_len) k++;
                    e->pos = k;
                    return;
                }
            }
        }
        e->pos++;
    }
}

/* ------------------------------------------------------------------ */
/* scene helpers                                                       */
/* ------------------------------------------------------------------ */

static gal_chara_t *chara_find(gal_engine_t *e, const char *name, bool create)
{
    for (int i = 0; i < GAL_MAX_CHARAS; i++) {
        if (e->charas[i].used && strcmp(e->charas[i].name, name) == 0)
            return &e->charas[i];
    }
    if (!create) return NULL;
    for (int i = 0; i < GAL_MAX_CHARAS; i++) {
        if (!e->charas[i].used) {
            memset(&e->charas[i], 0, sizeof(e->charas[i]));
            e->charas[i].used = true;
            e->charas[i].x = -1;
            e->charas[i].y = -1;
            snprintf(e->charas[i].name, sizeof(e->charas[i].name), "%s", name);
            return &e->charas[i];
        }
    }
    return NULL;
}

static void chara_set_storage(gal_chara_t *c, const char *storage)
{
    if (!c || !storage) return;
    if (strcmp(c->storage, storage) != 0) {
        snprintf(c->storage, sizeof(c->storage), "%s", storage);
        c->serial++;
    }
}

static bool parse_int_attr(const kag_attr_t *attrs, int n, const char *key, int *out)
{
    const char *v = attr_get(attrs, n, key);
    if (!v || !*v) return false;
    *out = atoi(v);
    return true;
}

static void scene_update_pos(gal_chara_t *c, const kag_attr_t *attrs, int n)
{
    int v;
    if (parse_int_attr(attrs, n, "x", &v) || parse_int_attr(attrs, n, "left", &v))
        c->x = v;
    if (parse_int_attr(attrs, n, "y", &v) || parse_int_attr(attrs, n, "top", &v))
        c->y = v;
}

/* ------------------------------------------------------------------ */
/* command execution (@...)                                            */
/* ------------------------------------------------------------------ */

static int exec_command(gal_engine_t *e, const char *raw, size_t raw_len)
{
    if (raw_len > 1024) raw_len = 1024;
    char body[1040];
    memcpy(body, raw, raw_len);
    body[raw_len] = '\0';
    char name[32];
    kag_attr_t attrs[ATTR_MAX];
    int na = parse_tag_attrs(body, name, sizeof(name), attrs, ATTR_MAX);

    if (gal_ieq(name, "bg") || gal_ieq(name, "clbg")) {
        const char *st = attr_get(attrs, na, "storage");
        if (gal_ieq(name, "clbg")) st = "";
        if (st) {
            gap_copy(e->bg, sizeof(e->bg), st);
            e->bg_serial++;
        }
        return 0;
    }
    if (gal_ieq(name, "image") || gal_ieq(name, "graph")) {
        const char *st = attr_get(attrs, na, "storage");
        const char *layer = attr_get(attrs, na, "layer");
        if (st && (!layer || strcmp(layer, "base") == 0 ||
                   strcmp(layer, "0") == 0)) {
            gap_copy(e->bg, sizeof(e->bg), st);
            e->bg_serial++;
        }
        return 0;
    }
    if (gal_ieq(name, "chara_new")) {
        const char *nm = attr_get(attrs, na, "name");
        const char *st = attr_get(attrs, na, "storage");
        if (!nm) return 0;
        gal_chara_t *c = chara_find(e, nm, true);
        if (!c) return 0;
        c->visible = false;
        if (st) chara_set_storage(c, st);
        c->x = -1;
        c->y = -1;
        return 0;
    }
    if (gal_ieq(name, "chara_show")) {
        const char *nm = attr_get(attrs, na, "name");
        const char *st = attr_get(attrs, na, "storage");
        if (!nm) return 0;
        gal_chara_t *c = chara_find(e, nm, true);
        if (!c) return 0;
        c->visible = true;
        if (st) chara_set_storage(c, st);
        else if (!c->storage[0]) chara_set_storage(c, nm);
        scene_update_pos(c, attrs, na);
        return 0;
    }
    if (gal_ieq(name, "chara_hide")) {
        const char *nm = attr_get(attrs, na, "name");
        if (!nm) return 0;
        gal_chara_t *c = chara_find(e, nm, false);
        if (c) {
            c->visible = false;
        }
        return 0;
    }
    if (gal_ieq(name, "chara_mod") || gal_ieq(name, "chara_move")) {
        const char *nm = attr_get(attrs, na, "name");
        const char *st = attr_get(attrs, na, "storage");
        if (!nm) return 0;
        gal_chara_t *c = chara_find(e, nm, true);
        if (!c) return 0;
        if (st) chara_set_storage(c, st);
        scene_update_pos(c, attrs, na);
        return 0;
    }
    if (gal_ieq(name, "say")) {
        const char *nm = attr_get(attrs, na, "name");
        const char *tx = attr_get(attrs, na, "text");
        gap_copy(e->speaker, sizeof(e->speaker), nm ? nm : "");
        /* @say is the NVL/KAGEx dialogue unit: each call replaces the box. */
        e->msg_len = 0;
        e->msg[0] = '\0';
        e->page_break = false;
        e->at_eof_shown = false;
        if (tx) msg_append_str(e, tx);
        e->state = GAL_ST_WAIT_CLICK;
        return 1;
    }
    if (gal_ieq(name, "text")) {
        const char *tx = attr_get(attrs, na, "text");
        if (tx) msg_append_str(e, tx);
        return 0;
    }
    if (gal_ieq(name, "name")) {
        const char *nm = attr_get(attrs, na, "name");
        if (nm) gap_copy(e->speaker, sizeof(e->speaker), nm);
        return 0;
    }
    if (gal_ieq(name, "jump")) {
        const char *st = attr_get(attrs, na, "storage");
        const char *tg = attr_get(attrs, na, "target");
        if (jump_to(e, st, tg) != 0) { e->state = GAL_ST_ERROR; return 1; }
        return 0;
    }
    if (gal_ieq(name, "call")) {
        const char *st = attr_get(attrs, na, "storage");
        const char *tg = attr_get(attrs, na, "target");
        if (e->call_depth < GAL_MAX_CALL_DEPTH) {
            snprintf(e->call_stack[e->call_depth].scen,
                     sizeof(e->call_stack[e->call_depth].scen), "%s", e->scen);
            e->call_stack[e->call_depth].pos = e->pos;
            e->call_depth++;
        }
        if (jump_to(e, st, tg) != 0) { e->state = GAL_ST_ERROR; return 1; }
        return 0;
    }
    if (gal_ieq(name, "return")) {
        const char *st = attr_get(attrs, na, "storage");
        const char *tg = attr_get(attrs, na, "target");
        if (st || tg) {
            if (e->call_depth > 0) e->call_depth--;
            if (jump_to(e, st, tg) != 0) { e->state = GAL_ST_ERROR; return 1; }
            return 0;
        }
        if (e->call_depth > 0) {
            e->call_depth--;
            char sc[GAL_STORAGE_MAX];
            size_t ps = e->call_stack[e->call_depth].pos;
            snprintf(sc, sizeof(sc), "%s", e->call_stack[e->call_depth].scen);
            e->call_stack[e->call_depth].scen[0] = '\0';
            if (load_scenario(e, sc) != 0) { e->state = GAL_ST_ERROR; return 1; }
            if (ps > e->text_len) ps = e->text_len;
            e->pos = ps;
            e->if_depth = 0;
            e->at_eof_shown = false;
            return 0;
        }
        /* no caller: end of scenario */
        e->state = GAL_ST_DONE;
        return 1;
    }
    if (gal_ieq(name, "if")) {
        ev_val_t v;
        bool cond = gal_eval_attr(e, attrs, na, "exp", &v) && ev_truthy(&v);
        if (cond) {
            if (e->if_depth < GAL_MAX_IF) {
                e->if_taken[e->if_depth] = true;
                e->if_depth++;
            }
        } else {
            bool found = skip_cond_scan(e, true);
            if (found) {
                if (e->if_depth < GAL_MAX_IF) {
                    e->if_taken[e->if_depth] = true;
                    e->if_depth++;
                }
            }
        }
        return 0;
    }
    if (gal_ieq(name, "elsif") || gal_ieq(name, "else")) {
        if (e->if_depth > 0) {
            (void)skip_cond_scan(e, false);
            e->if_depth--;
        }
        return 0;
    }
    if (gal_ieq(name, "endif")) {
        if (e->if_depth > 0) e->if_depth--;
        return 0;
    }
    if (gal_ieq(name, "select")) {
        const char *tx = attr_get(attrs, na, "text");
        const char *tg = attr_get(attrs, na, "target");
        const char *st = attr_get(attrs, na, "storage");
        if (e->choice_count < GAL_MAX_CHOICES) {
            gal_choice_t *c = &e->choices[e->choice_count++];
            memset(c, 0, sizeof(*c));
            if (tx) snprintf(c->text, sizeof(c->text), "%s", tx);
            if (tg) snprintf(c->target, sizeof(c->target), "%s", tg);
            if (st) snprintf(c->storage, sizeof(c->storage), "%s", st);
        }
        /* are more @select command lines directly following? */
        size_t save = e->pos;
        bool more = false;
        while (e->pos < e->text_len) {
            size_t q = e->pos;
            while (q < e->text_len && (e->text[q] == ' ' || e->text[q] == '\t' ||
                                       e->text[q] == '\n')) q++;
            if (q < e->text_len && e->text[q] == '@' &&
                q + 7 <= e->text_len &&
                strncmp(e->text + q + 1, "select", 6) == 0 &&
                (q + 7 == e->text_len || e->text[q + 7] == ' ' ||
                 e->text[q + 7] == '\n' || e->text[q + 7] == '\t')) {
                more = true;
                e->pos = q;
            } else {
                e->pos = save;
            }
            break;
        }
        if (!more) {
            e->state = GAL_ST_WAIT_CHOICE;
            return 1;
        }
        return 0;
    }
    if (gal_ieq(name, "eval")) {
        const char *ex = attr_get(attrs, na, "exp");
        if (ex) (void)gal_eval_assign(e, ex);
        return 0;
    }
    if (gal_ieq(name, "set")) {
        const char *nm = attr_get(attrs, na, "name");
        const char *vl = attr_get(attrs, na, "value");
        if (nm && vl) {
            if (vl[0] == '"' || vl[0] == '\'') {
                char buf[ATTR_VAL_MAX];
                snprintf(buf, sizeof(buf), "%s", vl + 1);
                size_t l = strlen(buf);
                if (l > 0 && (buf[l - 1] == '"' || buf[l - 1] == '\'')) buf[l - 1] = '\0';
                var_set_str(e, nm, buf);
            } else {
                char *endp = NULL;
                double d = strtod(vl, &endp);
                if (endp && endp != vl && *endp == '\0') var_set_num(e, nm, d);
                else var_set_str(e, nm, vl);
            }
        }
        return 0;
    }
    if (gal_ieq(name, "clearvar")) {
        e->var_count = 0;
        return 0;
    }
    if (gal_ieq(name, "inc") || gal_ieq(name, "dec") || gal_ieq(name, "add") ||
        gal_ieq(name, "sub") || gal_ieq(name, "mul") || gal_ieq(name, "div") ||
        gal_ieq(name, "mod")) {
        const char *nm = attr_get(attrs, na, "name");
        const char *vl = attr_get(attrs, na, "value");
        if (!nm) return 0;
        double d = vl ? strtod(vl, NULL) : 1.0;
        gal_var_t *gv = var_find(e, nm);
        double cur = gv ? (gv->is_num ? gv->num : strtod(gv->val, NULL)) : 0.0;
        if (gal_ieq(name, "inc")) cur += 1.0;
        else if (gal_ieq(name, "dec")) cur -= 1.0;
        else if (gal_ieq(name, "add")) cur += d;
        else if (gal_ieq(name, "sub")) cur -= d;
        else if (gal_ieq(name, "mul")) cur *= d;
        else if (gal_ieq(name, "div") && d != 0) cur /= d;
        else if (gal_ieq(name, "mod") && d != 0) cur = gal_fmod(cur, d);
        var_set_num(e, nm, cur);
        return 0;
    }
    if (gal_ieq(name, "wait") || gal_ieq(name, "waittrig")) {
        const char *tm = attr_get(attrs, na, "time");
        if (gal_ieq(name, "waittrig") || !tm) return 0;
        uint32_t ms = (uint32_t)strtoul(tm, NULL, 10);
        e->wait_until_ms = e->clock_ms + ms;
        e->state = GAL_ST_WAIT_TIMER;
        return 1;
    }
    if (gal_ieq(name, "playbgm")) {
        const char *st = attr_get(attrs, na, "storage");
        if (st) { gap_copy(e->ev_bgm, sizeof(e->ev_bgm), st); e->ev_bgm_serial++; }
        return 0;
    }
    if (gal_ieq(name, "stopbgm") || gal_ieq(name, "fadeoutbgm")) {
        e->ev_stop_bgm_serial++;
        e->ev_bgm[0] = '\0';
        return 0;
    }
    if (gal_ieq(name, "playse")) {
        const char *st = attr_get(attrs, na, "storage");
        if (st) { gap_copy(e->ev_se, sizeof(e->ev_se), st); e->ev_se_serial++; }
        return 0;
    }
    if (gal_ieq(name, "playvoice")) {
        const char *st = attr_get(attrs, na, "storage");
        if (st) { gap_copy(e->ev_voice, sizeof(e->ev_voice), st); e->ev_voice_serial++; }
        return 0;
    }
    if (gal_ieq(name, "end")) {
        e->state = GAL_ST_DONE;
        return 1;
    }
    if (gal_ieq(name, "emb")) {
        const char *ex = attr_get(attrs, na, "exp");
        ev_val_t v;
        if (ex && gal_eval(e, ex, &v)) {
            char buf[EXPR_STR_MAX];
            ev_to_str(&v, buf, sizeof(buf));
            msg_append_str(e, buf);
        }
        return 0;
    }
    if (gal_ieq(name, "ignore")) { skip_block(e, "endignore"); return 0; }
    if (gal_ieq(name, "iscript")) { skip_block(e, "endscript"); return 0; }
    if (gal_ieq(name, "macro")) { skip_block(e, "endmacro"); return 0; }
    if (gal_ieq(name, "endignore") || gal_ieq(name, "endscript") ||
        gal_ieq(name, "endmacro") || gal_ieq(name, "nowait") ||
        gal_ieq(name, "endnowait") || gal_ieq(name, "history") ||
        gal_ieq(name, "record") || gal_ieq(name, "store") ||
        gal_ieq(name, "save") || gal_ieq(name, "load") ||
        gal_ieq(name, "title") || gal_ieq(name, "trans") ||
        gal_ieq(name, "stoptrans") || gal_ieq(name, "delay") ||
        gal_ieq(name, "quake") || gal_ieq(name, "stopquake") ||
        gal_ieq(name, "bgmopt") || gal_ieq(name, "seopt") ||
        gal_ieq(name, "chara_face") || gal_ieq(name, "chara_eyes") ||
        gal_ieq(name, "chara_effect") || gal_ieq(name, "fg") ||
        gal_ieq(name, "fg2") || gal_ieq(name, "layer") ||
        gal_ieq(name, "layopt") || gal_ieq(name, "stopse") ||
        gal_ieq(name, "fadeinse") || gal_ieq(name, "fadeoutse") ||
        gal_ieq(name, "fadese") || gal_ieq(name, "fadeinbgm") ||
        gal_ieq(name, "fadebgm") || gal_ieq(name, "pausebgm") ||
        gal_ieq(name, "resumebgm") || gal_ieq(name, "xchgbgm") ||
        gal_ieq(name, "clearbgmstop") || gal_ieq(name, "setbgmstop") ||
        gal_ieq(name, "setbgmlabel") || gal_ieq(name, "clearbgmlabel") ||
        gal_ieq(name, "locklink") || gal_ieq(name, "unlocklink") ||
        gal_ieq(name, "image") || gal_ieq(name, "graph") ||
        gal_ieq(name, "freeimage") || gal_ieq(name, "ptext") ||
        gal_ieq(name, "openvideo") || gal_ieq(name, "playvideo")) {
        return 0;
    }

    e->unsupported_count++;
    snprintf(e->last_unsupported, sizeof(e->last_unsupported), "%s", name);
    return 0;
}

/* ------------------------------------------------------------------ */
/* inline tag execution ([...])                                        */
/* ------------------------------------------------------------------ */

static int exec_inline(gal_engine_t *e, const char *raw, size_t raw_len)
{
    if (raw_len > 512) raw_len = 512;
    char body[520];
    memcpy(body, raw, raw_len);
    body[raw_len] = '\0';
    char name[32];
    kag_attr_t attrs[ATTR_MAX];
    int na = parse_tag_attrs(body, name, sizeof(name), attrs, ATTR_MAX);

    /* KAG treats [@tag] and [tag] identically, and plain KAG games use the
     * bracket form inline everywhere ([jump], [chara_show], [bg]...).  Those
     * commands live in exec_command: route them there instead of counting
     * them as unsupported. */
    if (gal_ieq(name, "jump") || gal_ieq(name, "call") ||
        gal_ieq(name, "return") || gal_ieq(name, "chara_new") ||
        gal_ieq(name, "chara_show") || gal_ieq(name, "chara_hide") ||
        gal_ieq(name, "chara_mod") || gal_ieq(name, "chara_move") ||
        gal_ieq(name, "bg") || gal_ieq(name, "clbg") ||
        gal_ieq(name, "say") || gal_ieq(name, "select") ||
        gal_ieq(name, "sselect")) {
        return exec_command(e, raw, raw_len);
    }

    if (gal_ieq(name, "l")) {
        if (e->choice_count > 0) {
            e->state = GAL_ST_WAIT_CHOICE;
            return 1;
        }
        e->state = GAL_ST_WAIT_CLICK;
        return 1;
    }
    if (gal_ieq(name, "r") || gal_ieq(name, "br")) {
        msg_append_str(e, "\n");
        return 0;
    }
    if (gal_ieq(name, "p")) {
        if (e->choice_count > 0) {
            e->state = GAL_ST_WAIT_CHOICE;
            return 1;
        }
        e->page_break = true;
        e->state = GAL_ST_WAIT_CLICK;
        return 1;
    }
    if (gal_ieq(name, "cm")) {
        e->msg_len = 0;
        e->msg[0] = '\0';
        return 0;
    }
    if (gal_ieq(name, "wait")) {
        const char *tm = attr_get(attrs, na, "time");
        if (!tm) return 0;
        e->wait_until_ms = e->clock_ms + (uint32_t)strtoul(tm, NULL, 10);
        e->state = GAL_ST_WAIT_TIMER;
        return 1;
    }
    if (gal_ieq(name, "name")) {
        const char *nm = attr_get(attrs, na, "name");
        if (nm) gap_copy(e->speaker, sizeof(e->speaker), nm);
        return 0;
    }
    if (gal_ieq(name, "emb")) {
        /* allow bare [emb exp="..."] */
        const char *ex = attr_get(attrs, na, "exp");
        ev_val_t v;
        if (ex && gal_eval(e, ex, &v)) {
            char buf[EXPR_STR_MAX];
            ev_to_str(&v, buf, sizeof(buf));
            msg_append_str(e, buf);
        }
        return 0;
    }
    if (gal_ieq(name, "eval")) {
        const char *ex = attr_get(attrs, na, "exp");
        if (ex) (void)gal_eval_assign(e, ex);
        return 0;
    }
    if (gal_ieq(name, "if")) {
        ev_val_t v;
        bool cond = gal_eval_attr(e, attrs, na, "exp", &v) && ev_truthy(&v);
        if (cond) {
            if (e->if_depth < GAL_MAX_IF) e->if_depth++;
        } else {
            bool found = skip_cond_scan(e, true);
            if (found && e->if_depth < GAL_MAX_IF) e->if_depth++;
        }
        return 0;
    }
    if (gal_ieq(name, "elsif") || gal_ieq(name, "else")) {
        if (e->if_depth > 0) {
            (void)skip_cond_scan(e, false);
            e->if_depth--;
        }
        return 0;
    }
    if (gal_ieq(name, "endif")) {
        if (e->if_depth > 0) e->if_depth--;
        return 0;
    }
    if (gal_ieq(name, "link")) {
        e->link_active = true;
        e->link_text_len = 0;
        e->link_text[0] = '\0';
        gap_copy(e->link_target, sizeof(e->link_target),
                 attr_get(attrs, na, "target"));
        gap_copy(e->link_storage, sizeof(e->link_storage),
                 attr_get(attrs, na, "storage"));
        return 0;
    }
    if (gal_ieq(name, "endlink")) {
        if (e->link_active && e->choice_count < GAL_MAX_CHOICES) {
            gal_choice_t *c = &e->choices[e->choice_count++];
            memset(c, 0, sizeof(*c));
            snprintf(c->text, sizeof(c->text), "%s", e->link_text);
            snprintf(c->target, sizeof(c->target), "%s", e->link_target);
            snprintf(c->storage, sizeof(c->storage), "%s", e->link_storage);
        }
        e->link_active = false;
        return 0;
    }
    if (gal_ieq(name, "ignore")) { skip_block(e, "endignore"); return 0; }
    if (gal_ieq(name, "iscript")) { skip_block(e, "endscript"); return 0; }
    if (gal_ieq(name, "macro")) { skip_block(e, "endmacro"); return 0; }
    if (gal_ieq(name, "image") || gal_ieq(name, "graph")) {
        const char *st = attr_get(attrs, na, "storage");
        const char *layer = attr_get(attrs, na, "layer");
        /* Only the base layer is mapped (to background); other layers are
           silently left to the host (currently unused). */
        if (st && (!layer || strcmp(layer, "base") == 0 ||
                   strcmp(layer, "0") == 0)) {
            gap_copy(e->bg, sizeof(e->bg), st);
            e->bg_serial++;
        }
        return 0;
    }
    /* formatting / layout tags that do not change text content */
    if (gal_ieq(name, "nowait") || gal_ieq(name, "endnowait") ||
        gal_ieq(name, "endignore") || gal_ieq(name, "endscript") ||
        gal_ieq(name, "endmacro") || gal_ieq(name, "font") ||
        gal_ieq(name, "color") || gal_ieq(name, "shadow") ||
        gal_ieq(name, "outline") || gal_ieq(name, "bold") ||
        gal_ieq(name, "italic") || gal_ieq(name, "style") ||
        gal_ieq(name, "position") || gal_ieq(name, "indent") ||
        gal_ieq(name, "deffont") || gal_ieq(name, "resetfont") ||
        gal_ieq(name, "resetstyle") || gal_ieq(name, "glyph") ||
        gal_ieq(name, "ruby") || gal_ieq(name, "current") ||
        gal_ieq(name, "ct") || gal_ieq(name, "ctimeout") ||
        gal_ieq(name, "hch") || gal_ieq(name, "ch") ||
        gal_ieq(name, "er") || gal_ieq(name, "delay") ||
        gal_ieq(name, "trans") || gal_ieq(name, "stoptrans") ||
        gal_ieq(name, "hide") || gal_ieq(name, "hidemessage") ||
        gal_ieq(name, "quake") || gal_ieq(name, "stopquake") ||
        gal_ieq(name, "n") || gal_ieq(name, "br")) {
        return 0;
    }

    e->unsupported_count++;
    snprintf(e->last_unsupported, sizeof(e->last_unsupported), "%s", name);
    return 0;
}

/* ------------------------------------------------------------------ */
/* main runner                                                         */
/* ------------------------------------------------------------------ */

static size_t line_end_at(const char *t, size_t len, size_t start)
{
    size_t i = start;
    while (i < len && t[i] != '\n') i++;
    return i;
}

/* True when the next non-whitespace token is another inline [link] tag, so
 * choice collection must continue across the newline. */
static bool next_is_link_tag(const char *t, size_t len, size_t pos)
{
    size_t q = pos;
    while (q < len && (t[q] == ' ' || t[q] == '\t' || t[q] == '\r' ||
                       t[q] == '\n')) q++;
    if (q + 5U > len || t[q] != '[') return false;
    static const char kw[5] = { 'l', 'i', 'n', 'k', '\0' };
    /* compare "[link" case-insensitively */
    if (gal_ascii_lower((unsigned char)t[q + 1]) != kw[0] ||
        gal_ascii_lower((unsigned char)t[q + 2]) != kw[1] ||
        gal_ascii_lower((unsigned char)t[q + 3]) != kw[2] ||
        gal_ascii_lower((unsigned char)t[q + 4]) != kw[3]) return false;
    if (q + 5U < len) {
        char after = t[q + 5U];
        if (!(after == ' ' || after == '\t' || after == ']' || after == '\n' ||
              after == '\r')) return false;
    }
    return true;
}

static int gal_engine_run_inner(gal_engine_t *e)
{
    if (!e) return -1;
    if (e->state == GAL_ST_ERROR || e->state == GAL_ST_DONE) return 0;
    e->state = GAL_ST_RUNNING;

    for (int guard = 0; guard < 200000; guard++) {
        if (e->state == GAL_ST_ERROR || e->state == GAL_ST_DONE) return 0;
        if (e->pos >= e->text_len) {
            if (e->call_depth > 0) {
                e->call_depth--;
                char sc[GAL_STORAGE_MAX];
                size_t ps = e->call_stack[e->call_depth].pos;
                snprintf(sc, sizeof(sc), "%s", e->call_stack[e->call_depth].scen);
                if (load_scenario(e, sc) != 0) { e->state = GAL_ST_ERROR; return -1; }
                e->pos = (ps <= e->text_len) ? ps : e->text_len;
                continue;
            }
            if (e->choice_count > 0) { e->state = GAL_ST_WAIT_CHOICE; return 0; }
            if (e->msg_len > 0 && !e->at_eof_shown) {
                e->at_eof_shown = true;
                e->state = GAL_ST_WAIT_CLICK;
                return 0;
            }
            e->state = GAL_ST_DONE;
            return 0;
        }

        bool line_start = (e->pos == 0 || e->text[e->pos - 1] == '\n');
        if (line_start) {
            size_t q = e->pos;
            while (q < e->text_len && (e->text[q] == ' ' || e->text[q] == '\t')) q++;
            if (q < e->text_len && (e->text[q] == ';' || e->text[q] == '#')) {
                size_t eol = line_end_at(e->text, e->text_len, q);
                e->pos = (eol < e->text_len) ? eol + 1 : e->text_len;
                continue;
            }
            if (q < e->text_len && e->text[q] == '*') {
                size_t eol = line_end_at(e->text, e->text_len, q);
                e->pos = (eol < e->text_len) ? eol + 1 : e->text_len;
                continue;
            }
            if (q < e->text_len && e->text[q] == '@') {
                size_t eol = line_end_at(e->text, e->text_len, q);
                size_t body_start = q + 1;
                size_t body_len = eol - body_start;
                size_t next = (eol < e->text_len) ? eol + 1 : e->text_len;
                e->pos = next;
                int paused = exec_command(e, e->text + body_start, body_len);
                if (paused || e->state == GAL_ST_ERROR || e->state == GAL_ST_DONE)
                    return 0;
                continue;
            }
            /* Ignore indentation before ordinary text lines. */
            if (q > e->pos && q < e->text_len && e->text[q] != '\n') {
                e->pos = q;
            }
        }

        char c = e->text[e->pos];
        if (c == '[') {
            size_t close = e->pos + 1;
            while (close < e->text_len && e->text[close] != ']' &&
                   e->text[close] != '\n') close++;
            if (close < e->text_len && e->text[close] == ']') {
                size_t body_start = e->pos + 1;
                size_t body_len = close - body_start;
                e->pos = close + 1;
                int paused = exec_inline(e, e->text + body_start, body_len);
                if (paused || e->state == GAL_ST_ERROR || e->state == GAL_ST_DONE)
                    return 0;
                continue;
            }
            /* no closing bracket on this line: literal text */
            msg_append(e, &e->text[e->pos], 1U);
            e->pos++;
            continue;
        }
        if (c == '\n' || c == '\r') {
            e->pos++;
            if (e->choice_count > 0 && !e->link_active &&
                !next_is_link_tag(e->text, e->text_len, e->pos)) {
                e->state = GAL_ST_WAIT_CHOICE;
                return 0;
            }
            if (e->msg_len >= GAL_MSG_PAUSE_AT) {
                e->state = GAL_ST_WAIT_CLICK;
                return 0;
            }
            continue;
        }
        /* one UTF-8 character (or byte) at a time */
        msg_append(e, &e->text[e->pos], 1U);
        e->pos++;
        if (!e->link_active && e->msg_len >= GAL_MSG_PAUSE_AT) {
            e->state = GAL_ST_WAIT_CLICK;
            return 0;
        }
    }
    snprintf(e->error, sizeof(e->error), "scenario runaway loop");
    e->state = GAL_ST_ERROR;
    return -1;
}

static void history_capture(gal_engine_t *e)
{
    if (!e) return;
    if (e->state != GAL_ST_WAIT_CLICK && e->state != GAL_ST_WAIT_CHOICE) return;
    if (!e->msg[0] && !e->speaker[0]) return;
    if (e->history_count > 0) {
        const gal_history_entry_t *last = &e->history[e->history_count - 1];
        if (strcmp(last->speaker, e->speaker) == 0 &&
            strcmp(last->text, e->msg) == 0) {
            return;
        }
    }
    if (e->history_count >= GAL_HISTORY_MAX) {
        memmove(&e->history[0], &e->history[1],
                (GAL_HISTORY_MAX - 1) * sizeof(e->history[0]));
        e->history_count = GAL_HISTORY_MAX - 1;
    }
    gal_history_entry_t *h = &e->history[e->history_count++];
    memset(h, 0, sizeof(*h));
    snprintf(h->speaker, sizeof(h->speaker), "%s", e->speaker);
    snprintf(h->text, sizeof(h->text), "%s", e->msg);
}

int gal_engine_run(gal_engine_t *e)
{
    int rc = gal_engine_run_inner(e);
    history_capture(e);
    if (e && e->state == GAL_ST_WAIT_CLICK) e->page_index++;
    return rc;
}

/* ------------------------------------------------------------------ */
/* public API                                                          */
/* ------------------------------------------------------------------ */

static bool find_exact_entry(gal_engine_t *e, const char *name, char *out, size_t cap)
{
    /* VFS lookup deliberately falls back to suffix matching, which is useful
     * for assets but wrong for selecting the scenario entry: a "first.ks"
     * candidate must not resolve to "sysscn/first.ks". */
    if (gal_vfs_is_plain(e->vfs)) {
        if (gal_vfs_has_exact(e->vfs, name)) {
            snprintf(out, cap, "%s", name);
            return true;
        }
        return false;
    }
    for (int ai = e->vfs->count - 1; ai >= 0; ai--) {
        const xp3_entry_t *en = xp3_find(&e->vfs->arcs[ai], name);
        if (en) {
            snprintf(out, cap, "%s", en->name);
            return true;
        }
    }
    return false;
}

static bool is_system_script_path(const char *name)
{
    static const char *const dirs[] = {
        "system/", "sysscn/", "k2compat/", "main/", "plugin/", "plugins/", "lib/", "module/"
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (strncmp(name, dirs[i], strlen(dirs[i])) == 0) return true;
    }
    return false;
}

static const char *detect_scenario(gal_engine_t *e, char *out, size_t cap)
{
    static const char *const primary[] = {
        "first.ks", "scenario/first.ks", "startup.ks", "system/startup.ks",
        "main.ks", "scenario/main.ks"
    };
    static const char *const secondary[] = {
        "scenario.ks", "scenario/scenario.ks", "start.ks", "scenario/start.ks"
    };
    for (size_t i = 0; i < sizeof(primary) / sizeof(primary[0]); i++) {
        if (find_exact_entry(e, primary[i], out, cap)) {
            return out;
        }
    }
    /* KiriKiri itself starts by executing startup.tjs (falling back to
     * system/Initialize.tjs); KAG, menus and title screens are all TJS2
     * scripts. Do not silently mistake a system .ks script for the game. */
    if (find_exact_entry(e, "startup.tjs", out, cap) ||
        find_exact_entry(e, "system/Initialize.tjs", out, cap)) {
        snprintf(e->error, sizeof(e->error),
                 "检测到 KiriKiri/TJS2 启动脚本，当前仅支持 KAG 子集，无法运行此游戏");
        return NULL;
    }
    for (size_t i = 0; i < sizeof(secondary) / sizeof(secondary[0]); i++) {
        if (find_exact_entry(e, secondary[i], out, cap)) {
            return out;
        }
    }
    /* Loose directory stories use explicit entry names above; scanning an
     * arbitrary FAT tree for a random .ks is not useful (and can be slow). */
    if (gal_vfs_is_plain(e->vfs)) return NULL;
    /* fallback: any .ks, preferring first/start/main names */
    for (int ai = e->vfs->count - 1; ai >= 0; ai--) {
        xp3_archive_t *arc = &e->vfs->arcs[ai];
        for (size_t i = 0; i < xp3_count(arc); i++) {
            const xp3_entry_t *en = xp3_entry_at(arc, i);
            size_t l = strlen(en->name);
            if (l < 3 || !gal_ieq(en->name + l - 3, ".ks")) continue;
            if (is_system_script_path(en->name)) continue;
            if (strstr(en->name, "first") || strstr(en->name, "start") ||
                strstr(en->name, "main")) {
                snprintf(out, cap, "%s", en->name);
                return out;
            }
        }
    }
    for (int ai = e->vfs->count - 1; ai >= 0; ai--) {
        xp3_archive_t *arc = &e->vfs->arcs[ai];
        for (size_t i = 0; i < xp3_count(arc); i++) {
            const xp3_entry_t *en = xp3_entry_at(arc, i);
            size_t l = strlen(en->name);
            if (l >= 3 && gal_ieq(en->name + l - 3, ".ks") &&
                !is_system_script_path(en->name)) {
                snprintf(out, cap, "%s", en->name);
                return out;
            }
        }
    }
    return NULL;
}

int gal_engine_init(gal_engine_t *e, gal_vfs_t *vfs, const char *scenario,
                    char *err, size_t err_cap)
{
    if (!e || !vfs) return -1;
    memset(e, 0, sizeof(*e));
    e->vfs = vfs;
    e->vars = (gal_var_t *)calloc(GAL_MAX_VARS, sizeof(gal_var_t));
    if (!e->vars) return -1;
    e->now_ms_fn = default_now_ms;
    e->clock_ms = e->now_ms_fn();

    char sc[GAL_STORAGE_MAX];
    if (scenario && *scenario) {
        snprintf(sc, sizeof(sc), "%s", scenario);
    } else {
        if (!detect_scenario(e, sc, sizeof(sc))) {
            if (!e->error[0]) {
                snprintf(e->error, sizeof(e->error), "no .ks scenario found in archive");
            }
            if (err && err_cap) snprintf(err, err_cap, "%s", e->error);
            e->state = GAL_ST_ERROR;
            return -1;
        }
    }
    if (load_scenario(e, sc) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "%s", e->error);
        e->state = GAL_ST_ERROR;
        return -1;
    }
    e->state = GAL_ST_RUNNING;
    if (gal_engine_run(e) != 0 && e->state == GAL_ST_ERROR) {
        if (err && err_cap) snprintf(err, err_cap, "%s", e->error);
    }
    if (err && err_cap) {
        if (e->state == GAL_ST_ERROR && !err[0]) snprintf(err, err_cap, "%s", e->error);
        else if (err[0] == '\0') err[0] = '\0';
    }
    return 0;
}

static uint32_t snap_checksum(const gal_snapshot_t *s)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t off = offsetof(gal_snapshot_t, checksum) + sizeof(s->checksum);
    uint32_t h = 2166136261u;
    for (size_t i = off; i < sizeof(*s); i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

size_t gal_engine_snapshot_size(void)
{
    return sizeof(gal_snapshot_t);
}

int gal_engine_save(const gal_engine_t *e, void *buf, size_t cap,
                    size_t *out_len)
{
    if (out_len) *out_len = 0;
    if (!e || !buf || cap < sizeof(gal_snapshot_t)) return -1;
    /* Serialize directly into the caller's buffer.  The caller must provide
       an 8-byte-aligned buffer (malloc/file buffers satisfy this on ARM926);
       avoiding a second full-size snapshot cuts peak save RAM roughly in half. */
    if (((uintptr_t)buf & (uintptr_t)(_Alignof(gal_snapshot_t) - 1U)) != 0)
        return -1;
    gal_snapshot_t *s = (gal_snapshot_t *)buf;
    memset(s, 0, sizeof(*s));

    s->magic = GAL_SNAP_MAGIC;
    s->version = GAL_SNAP_VERSION;
    s->engine_size = (uint32_t)sizeof(gal_engine_t);
    s->engine = *e;

    int vc = e->var_count;
    if (vc < 0) vc = 0;
    if (vc > GAL_MAX_VARS) vc = GAL_MAX_VARS;
    if (!e->vars) vc = 0;
    if (vc > 0) memcpy(s->vars, e->vars, (size_t)vc * sizeof(s->vars[0]));
    s->engine.var_count = vc;

    /* Pointers and derived lookup tables are intentionally not serialized. */
    s->engine.vfs = NULL;
    s->engine.text = NULL;
    s->engine.labels = NULL;
    s->engine.label_count = 0;
    s->engine.vars = NULL;
    s->engine.now_ms_fn = NULL;
    s->checksum = snap_checksum(s);

    if (out_len) *out_len = sizeof(gal_snapshot_t);
    return 0;
}

int gal_engine_restore(gal_engine_t *e, const void *buf, size_t len,
                       char *err, size_t err_cap)
{
    if (err && err_cap) err[0] = '\0';
    if (!e || !e->vfs) {
        if (err && err_cap) snprintf(err, err_cap, "engine is not initialized");
        return -1;
    }
    if (!buf || len != sizeof(gal_snapshot_t)) {
        if (err && err_cap) snprintf(err, err_cap, "invalid save size");
        return -1;
    }

    bool s_owned = false;
    gal_snapshot_t *s;
    if (((uintptr_t)buf & (uintptr_t)(_Alignof(gal_snapshot_t) - 1U)) == 0) {
        s = (gal_snapshot_t *)buf;
    } else {
        s = (gal_snapshot_t *)malloc(sizeof(*s));
        if (!s) {
            if (err && err_cap) snprintf(err, err_cap, "out of memory");
            return -1;
        }
        memcpy(s, buf, sizeof(*s));
        s_owned = true;
    }
    if (s->magic != GAL_SNAP_MAGIC || s->version != GAL_SNAP_VERSION ||
        s->engine_size != (uint32_t)sizeof(gal_engine_t) ||
        s->checksum != snap_checksum(s)) {
        if (err && err_cap) snprintf(err, err_cap, "save data is corrupt or incompatible");
        if (s_owned) free(s);
        return -1;
    }

    const gal_engine_t *src = &s->engine;
    if (src->state < GAL_ST_RUNNING || src->state > GAL_ST_ERROR) {
        if (err && err_cap) snprintf(err, err_cap, "invalid save state");
        if (s_owned) free(s);
        return -1;
    }

    /* Keep the large engine state off the embedded task stack. */
    gal_engine_t *tmp = (gal_engine_t *)calloc(1, sizeof(*tmp));
    if (!tmp) {
        if (err && err_cap) snprintf(err, err_cap, "out of memory");
        if (s_owned) free(s);
        return -1;
    }
    *tmp = *src;
    tmp->vfs = e->vfs;
    tmp->now_ms_fn = e->now_ms_fn ? e->now_ms_fn : default_now_ms;
    tmp->text = NULL;
    tmp->labels = NULL;
    tmp->label_count = 0;
    tmp->vars = NULL;
    tmp->var_count = 0;

    /* Force-terminate every saved string before trusting it. */
    tmp->scen[sizeof(tmp->scen) - 1] = '\0';
    tmp->speaker[sizeof(tmp->speaker) - 1] = '\0';
    tmp->msg[sizeof(tmp->msg) - 1] = '\0';
    tmp->bg[sizeof(tmp->bg) - 1] = '\0';
    tmp->link_target[sizeof(tmp->link_target) - 1] = '\0';
    tmp->link_storage[sizeof(tmp->link_storage) - 1] = '\0';
    tmp->link_text[sizeof(tmp->link_text) - 1] = '\0';
    tmp->error[sizeof(tmp->error) - 1] = '\0';
    tmp->msg_len = strlen(tmp->msg);
    tmp->link_text_len = strlen(tmp->link_text);

    if (tmp->if_depth < 0) tmp->if_depth = 0;
    if (tmp->if_depth > GAL_MAX_IF) tmp->if_depth = GAL_MAX_IF;
    if (tmp->call_depth < 0) tmp->call_depth = 0;
    if (tmp->call_depth > GAL_MAX_CALL_DEPTH) tmp->call_depth = GAL_MAX_CALL_DEPTH;
    if (tmp->choice_count < 0) tmp->choice_count = 0;
    if (tmp->choice_count > GAL_MAX_CHOICES) tmp->choice_count = GAL_MAX_CHOICES;
    if (tmp->history_count < 0) tmp->history_count = 0;
    if (tmp->history_count > GAL_HISTORY_MAX) tmp->history_count = GAL_HISTORY_MAX;
    for (int i = 0; i < tmp->choice_count; i++) {
        tmp->choices[i].text[sizeof(tmp->choices[i].text) - 1] = '\0';
        tmp->choices[i].target[sizeof(tmp->choices[i].target) - 1] = '\0';
        tmp->choices[i].storage[sizeof(tmp->choices[i].storage) - 1] = '\0';
    }
    for (int i = 0; i < tmp->history_count; i++) {
        tmp->history[i].speaker[sizeof(tmp->history[i].speaker) - 1] = '\0';
        tmp->history[i].text[sizeof(tmp->history[i].text) - 1] = '\0';
    }
    for (int i = 0; i < tmp->call_depth; i++) {
        tmp->call_stack[i].scen[sizeof(tmp->call_stack[i].scen) - 1] = '\0';
    }
    for (int i = 0; i < GAL_MAX_CHARAS; i++) {
        tmp->charas[i].name[sizeof(tmp->charas[i].name) - 1] = '\0';
        tmp->charas[i].storage[sizeof(tmp->charas[i].storage) - 1] = '\0';
    }

    int vc = src->var_count;
    if (vc < 0) vc = 0;
    if (vc > GAL_MAX_VARS) vc = GAL_MAX_VARS;
    tmp->vars = (gal_var_t *)calloc(GAL_MAX_VARS, sizeof(gal_var_t));
    if (!tmp->vars) {
        if (err && err_cap) snprintf(err, err_cap, "out of memory");
        free(tmp);
        if (s_owned) free(s);
        return -1;
    }
    tmp->var_count = vc;
    if (vc > 0) memcpy(tmp->vars, s->vars, (size_t)vc * sizeof(tmp->vars[0]));

    size_t saved_pos = src->pos;
    bool saved_link_active = src->link_active;
    int saved_if_depth = tmp->if_depth;
    bool saved_at_eof = tmp->at_eof_shown;

    char scenario[GAL_STORAGE_MAX];
    snprintf(scenario, sizeof(scenario), "%s", tmp->scen);
    if (load_scenario(tmp, scenario) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "%s", tmp->error);
        free(tmp->vars);
        free(tmp->text);
        free(tmp->labels);
        free(tmp);
        if (s_owned) free(s);
        return -1;
    }
    if (saved_pos > tmp->text_len) {
        if (err && err_cap) snprintf(err, err_cap, "save position is outside scenario");
        free(tmp->vars);
        free(tmp->text);
        free(tmp->labels);
        free(tmp);
        if (s_owned) free(s);
        return -1;
    }

    tmp->pos = saved_pos;
    tmp->link_active = saved_link_active;
    tmp->link_text_len = strlen(tmp->link_text);
    tmp->if_depth = saved_if_depth;
    tmp->at_eof_shown = saved_at_eof;

    uint32_t now = tmp->now_ms_fn ? tmp->now_ms_fn() : 0;
    tmp->clock_ms = now;
    if (tmp->state == GAL_ST_WAIT_TIMER) {
        int32_t remain = (int32_t)(src->wait_until_ms - src->clock_ms);
        if (remain < 0) remain = 0;
        if (remain > 60000) remain = 60000;
        tmp->wait_until_ms = now + (uint32_t)remain;
    }

    free(e->text);
    free(e->labels);
    free(e->vars);
    *e = *tmp;
    free(tmp);
    if (s_owned) free(s);
    return 0;
}

void gal_engine_destroy(gal_engine_t *e)
{
    if (!e) return;
    free(e->text);
    free(e->labels);
    free(e->vars);
    memset(e, 0, sizeof(*e));
}

int gal_engine_advance(gal_engine_t *e)
{
    if (!e) return -1;
    if (e->state == GAL_ST_WAIT_CHOICE) return 0;
    if (e->state == GAL_ST_DONE || e->state == GAL_ST_ERROR) return 0;
    if (e->state == GAL_ST_RUNNING) return 0;
    if (e->page_break) {
        e->msg_len = 0;
        e->msg[0] = '\0';
        e->page_break = false;
    }
    e->state = GAL_ST_RUNNING;
    return gal_engine_run(e);
}

int gal_engine_choose(gal_engine_t *e, int index)
{
    if (!e || e->state != GAL_ST_WAIT_CHOICE) return -1;
    if (index < 0 || index >= e->choice_count) return -1;
    gal_choice_t c = e->choices[index];
    e->choice_count = 0;
    e->state = GAL_ST_RUNNING;
    if (c.storage[0] || c.target[0]) {
        if (jump_to(e, c.storage[0] ? c.storage : NULL,
                    c.target[0] ? c.target : NULL) != 0) {
            e->state = GAL_ST_ERROR;
            return -1;
        }
    }
    return gal_engine_run(e);
}

void gal_engine_tick(gal_engine_t *e, uint32_t now_ms)
{
    if (!e) return;
    e->clock_ms = now_ms;
    if (e->state == GAL_ST_WAIT_TIMER &&
        (int32_t)(now_ms - e->wait_until_ms) >= 0) {
        e->state = GAL_ST_RUNNING;
        (void)gal_engine_run(e);
    }
}

gal_state_t gal_engine_state(const gal_engine_t *e)
{
    return e ? e->state : GAL_ST_ERROR;
}

const char *gal_engine_state_str(gal_state_t s)
{
    switch (s) {
    case GAL_ST_RUNNING: return "running";
    case GAL_ST_WAIT_CLICK: return "wait-click";
    case GAL_ST_WAIT_CHOICE: return "wait-choice";
    case GAL_ST_WAIT_TIMER: return "wait-timer";
    case GAL_ST_DONE: return "done";
    case GAL_ST_ERROR: return "error";
    }
    return "?";
}

const char *gal_engine_current_scenario(const gal_engine_t *e)
{
    return e ? e->scen : "";
}

uint32_t gal_engine_page_index(const gal_engine_t *e)
{
    return e ? e->page_index : 0U;
}
