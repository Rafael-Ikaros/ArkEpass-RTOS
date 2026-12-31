/*
 * ArkEPass GalLauncher - KAG3-compatible scenario engine (headless core).
 *
 * The engine reads .ks scripts (UTF-8 / Shift-JIS / GBK / UTF-16), executes
 * KAG3 text/tag streams plus the common NVL/KAGEx command-line extensions
 * (@bg, @chara_new, @chara_show, @say, @select, ...) and stops at points that
 * need user input. Rendering/audio are done by the host application.
 */
#ifndef EPASS_GAL_ENGINE_H
#define EPASS_GAL_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gal_vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GAL_MSG_MAX        4096
#define GAL_MSG_PAUSE_AT   3072
#define GAL_MAX_CHARAS     12
#define GAL_MAX_CHOICES    10
#define GAL_MAX_LABELS     1024
#define GAL_MAX_CALL_DEPTH 16
#define GAL_MAX_VARS       128
#define GAL_MAX_IF         24
#define GAL_NAME_MAX       48
#define GAL_STORAGE_MAX    256
#define GAL_SCRIPT_MAX     (2U * 1024U * 1024U)
#define GAL_HISTORY_MAX    24
#define GAL_HISTORY_TEXT   192

typedef enum {
    GAL_ST_RUNNING = 0,
    GAL_ST_WAIT_CLICK,
    GAL_ST_WAIT_CHOICE,
    GAL_ST_WAIT_TIMER,
    GAL_ST_DONE,
    GAL_ST_ERROR
} gal_state_t;

typedef struct {
    char name[GAL_NAME_MAX];
    char storage[GAL_STORAGE_MAX];
    int  x;          /* -1 = unspecified (host may centre) */
    int  y;
    bool visible;
    bool used;
    unsigned serial; /* bumps when storage changes */
} gal_chara_t;

typedef struct {
    char text[192];
    char target[128];
    char storage[160];
} gal_choice_t;

typedef struct {
    char   name[GAL_NAME_MAX];
    double num;
    char   val[96];
    bool   is_num;
} gal_var_t;

typedef struct {
    char   name[128];
    size_t pos;
} gal_label_t;

typedef struct {
    char speaker[GAL_NAME_MAX];
    char text[GAL_HISTORY_TEXT];
} gal_history_entry_t;

typedef struct gal_engine {
    gal_vfs_t *vfs;

    /* current scenario text */
    char   scen[GAL_STORAGE_MAX];
    char  *text;
    size_t text_len;
    size_t pos;

    gal_label_t *labels;
    int          label_count;

    struct {
        char   scen[GAL_STORAGE_MAX];
        size_t pos;
    } call_stack[GAL_MAX_CALL_DEPTH];
    int call_depth;

    bool if_taken[GAL_MAX_IF];
    int  if_depth;

    gal_var_t *vars;
    int        var_count;

    /* message box state */
    char   speaker[96];
    char   msg[GAL_MSG_MAX];
    size_t msg_len;
    bool   page_break;
    bool   at_eof_shown;
    gal_state_t state;
    uint32_t wait_until_ms;
    uint32_t clock_ms;
    uint32_t page_index; /* number of WAIT_CLICK dialogue pages reached */

    /* scene state */
    char        bg[GAL_STORAGE_MAX];
    unsigned    bg_serial;
    gal_chara_t charas[GAL_MAX_CHARAS];
    gal_choice_t choices[GAL_MAX_CHOICES];
    int         choice_count;

    /* dialogue screen history (most recent last) */
    gal_history_entry_t history[GAL_HISTORY_MAX];
    int                 history_count;

    /* inline [link] collection */
    bool   link_active;
    char   link_target[128];
    char   link_storage[160];
    char   link_text[192];
    size_t link_text_len;

    /* audio / event requests (host polls serials) */
    char     ev_bgm[GAL_STORAGE_MAX];
    unsigned ev_bgm_serial;
    char     ev_se[GAL_STORAGE_MAX];
    unsigned ev_se_serial;
    char     ev_voice[GAL_STORAGE_MAX];
    unsigned ev_voice_serial;
    unsigned ev_stop_bgm_serial;

    /* diagnostics */
    int  unsupported_count;
    char last_unsupported[64];
    char error[192];

    uint32_t (*now_ms_fn)(void);
} gal_engine_t;

/* Initialize engine on a scenario. scenario==NULL/"" => auto-detect entry. */
int  gal_engine_init(gal_engine_t *e, gal_vfs_t *vfs, const char *scenario,
                     char *err, size_t err_cap);
void gal_engine_destroy(gal_engine_t *e);

int  gal_engine_run(gal_engine_t *e);
int  gal_engine_advance(gal_engine_t *e);
int  gal_engine_choose(gal_engine_t *e, int index);
void gal_engine_tick(gal_engine_t *e, uint32_t now_ms);

/*
 * Engine snapshot for save/load. The snapshot contains no pointers and can be
 * written to storage directly. gal_engine_snapshot_size() is the required
 * buffer size. gal_engine_restore() expects an already-initialized engine;
 * on failure the engine is left untouched.
 */
size_t gal_engine_snapshot_size(void);
int    gal_engine_save(const gal_engine_t *e, void *buf, size_t cap,
                       size_t *out_len);
int    gal_engine_restore(gal_engine_t *e, const void *buf, size_t len,
                          char *err, size_t err_cap);

gal_state_t gal_engine_state(const gal_engine_t *e);
const char *gal_engine_state_str(gal_state_t s);
const char *gal_engine_current_scenario(const gal_engine_t *e);
/* Ordinal of the current dialogue page.  Used by the compact bookmark save
   format; replaying this many pages from the start restores visual state. */
uint32_t gal_engine_page_index(const gal_engine_t *e);

/* Look up the target label in the current scenario. */
size_t gal_engine_find_label(const gal_engine_t *e, const char *label);

#ifdef __cplusplus
}
#endif

#endif /* EPASS_GAL_ENGINE_H */
