#include "py/runtime.h"
#include "py/obj.h"
#include "py/objstr.h"
#include "py/gc.h"
#include "mpy_epass_hooks.h"

#include <string.h>

static const mpy_epass_hooks_t *s_hooks = NULL;

void mpy_epass_set_hooks(const mpy_epass_hooks_t *hooks)
{
    s_hooks = hooks;
}

static mp_obj_t epass_get_screen(void)
{
    int scr = (s_hooks && s_hooks->get_screen) ? s_hooks->get_screen() : 3;
    return mp_obj_new_int(scr);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epass_get_screen_obj, epass_get_screen);

static mp_obj_t epass_set_screen(mp_obj_t scr_obj)
{
    int scr = mp_obj_get_int(scr_obj);
    if (s_hooks && s_hooks->set_screen) {
        s_hooks->set_screen(scr);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_set_screen_obj, epass_set_screen);

static mp_obj_t epass_warning(size_t n_args, const mp_obj_t *args)
{
    const char *title = mp_obj_str_get_str(args[0]);
    const char *desc  = mp_obj_str_get_str(args[1]);
    const char *icon  = (n_args >= 3) ? mp_obj_str_get_str(args[2]) : "";
    uint32_t color    = (n_args >= 4) ? (uint32_t)mp_obj_get_int(args[3]) : 0U;
    if (s_hooks && s_hooks->warning) {
        s_hooks->warning(title, desc, icon, color);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(epass_warning_obj, 2, 4, epass_warning);

static mp_obj_t epass_force_dispimg(mp_obj_t path_obj)
{
    const char *path = mp_obj_str_get_str(path_obj);
    if (s_hooks && s_hooks->force_dispimg) {
        s_hooks->force_dispimg(path);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_force_dispimg_obj, epass_force_dispimg);

static mp_obj_t epass_prts_status(void)
{
    int state = 0, count = 0, index = 0;
    if (s_hooks && s_hooks->prts_status) {
        s_hooks->prts_status(&state, &count, &index);
    }
    mp_obj_t d = mp_obj_new_dict(3);
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_state), mp_obj_new_int(state));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_operator_count), mp_obj_new_int(count));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_operator_index), mp_obj_new_int(index));
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_0(epass_prts_status_obj, epass_prts_status);

static mp_obj_t epass_set_operator(mp_obj_t idx_obj)
{
    int idx = mp_obj_get_int(idx_obj);
    int rc = (s_hooks && s_hooks->set_operator) ? s_hooks->set_operator(idx) : -1;
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_set_operator_obj, epass_set_operator);

static mp_obj_t epass_get_operator_info(mp_obj_t idx_obj)
{
    int idx = mp_obj_get_int(idx_obj);
    char name[64] = {0};
    char desc[256] = {0};
    int source = 0;
    if (!s_hooks || !s_hooks->get_operator_info ||
        s_hooks->get_operator_info(idx, name, sizeof(name), desc, sizeof(desc), &source) != 0) {
        return mp_const_none;
    }
    mp_obj_t d = mp_obj_new_dict(4);
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_index), mp_obj_new_int(idx));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_name), mp_obj_new_str(name, strlen(name)));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_description), mp_obj_new_str(desc, strlen(desc)));
    mp_obj_dict_store(d, MP_OBJ_NEW_QSTR(MP_QSTR_source), mp_obj_new_int(source));
    return d;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_get_operator_info_obj, epass_get_operator_info);

static mp_obj_t epass_set_auto_switch_blocked(mp_obj_t blk_obj)
{
    bool blk = mp_obj_is_true(blk_obj);
    if (s_hooks && s_hooks->set_auto_switch_blocked) {
        s_hooks->set_auto_switch_blocked(blk);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_set_auto_switch_blocked_obj, epass_set_auto_switch_blocked);

static mp_obj_t epass_get_brightness(void)
{
    int b = (s_hooks && s_hooks->get_brightness) ? s_hooks->get_brightness() : 6;
    return mp_obj_new_int(b);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epass_get_brightness_obj, epass_get_brightness);

static mp_obj_t epass_set_brightness(mp_obj_t val_obj)
{
    int b = mp_obj_get_int(val_obj);
    if (s_hooks && s_hooks->set_brightness) {
        s_hooks->set_brightness(b);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_set_brightness_obj, epass_set_brightness);

static mp_obj_t epass_get_video_path(void)
{
    char path[128] = {0};
    if (s_hooks && s_hooks->get_video_path) {
        s_hooks->get_video_path(path, sizeof(path));
    }
    return mp_obj_new_str(path, strlen(path));
}
static MP_DEFINE_CONST_FUN_OBJ_0(epass_get_video_path_obj, epass_get_video_path);

static mp_obj_t epass_play_video(mp_obj_t path_obj)
{
    const char *path = mp_obj_str_get_str(path_obj);
    int rc = (s_hooks && s_hooks->play_video) ? s_hooks->play_video(path) : -1;
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_play_video_obj, epass_play_video);

static mp_obj_t epass_uptime_ms(void)
{
    uint32_t ms = (s_hooks && s_hooks->uptime_ms) ? s_hooks->uptime_ms() : 0U;
    return mp_obj_new_int_from_uint(ms);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epass_uptime_ms_obj, epass_uptime_ms);

static mp_obj_t epass_sleep_ms(mp_obj_t ms_obj)
{
    uint32_t ms = (uint32_t)mp_obj_get_int(ms_obj);
    if (s_hooks && s_hooks->sleep_ms) {
        s_hooks->sleep_ms(ms);
    }
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_sleep_ms_obj, epass_sleep_ms);

static mp_obj_t epass_battery_raw(void)
{
    int v = (s_hooks && s_hooks->battery_raw) ? s_hooks->battery_raw() : 0;
    return mp_obj_new_int(v);
}
static MP_DEFINE_CONST_FUN_OBJ_0(epass_battery_raw_obj, epass_battery_raw);

static mp_obj_t epass_read_file(mp_obj_t path_obj)
{
    const char *path = mp_obj_str_get_str(path_obj);
    if (!s_hooks || !s_hooks->read_file) {
        return mp_const_none;
    }
    char buf[2048];
    int n = s_hooks->read_file(path, buf, sizeof(buf) - 1U);
    if (n < 0) return mp_const_none;
    buf[n] = '\0';
    return mp_obj_new_str(buf, (size_t)n);
}
static MP_DEFINE_CONST_FUN_OBJ_1(epass_read_file_obj, epass_read_file);

static mp_obj_t epass_write_file(mp_obj_t path_obj, mp_obj_t data_obj)
{
    const char *path = mp_obj_str_get_str(path_obj);
    size_t len = 0;
    const char *data = mp_obj_str_get_data(data_obj, &len);
    int rc = (s_hooks && s_hooks->write_file) ? s_hooks->write_file(path, data, len) : -1;
    return mp_obj_new_int(rc);
}
static MP_DEFINE_CONST_FUN_OBJ_2(epass_write_file_obj, epass_write_file);

static const mp_rom_map_elem_t epass_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__),               MP_ROM_QSTR(MP_QSTR_epass) },
    { MP_ROM_QSTR(MP_QSTR_get_screen),             MP_ROM_PTR(&epass_get_screen_obj) },
    { MP_ROM_QSTR(MP_QSTR_set_screen),             MP_ROM_PTR(&epass_set_screen_obj) },
    { MP_ROM_QSTR(MP_QSTR_warning),                MP_ROM_PTR(&epass_warning_obj) },
    { MP_ROM_QSTR(MP_QSTR_force_dispimg),          MP_ROM_PTR(&epass_force_dispimg_obj) },
    { MP_ROM_QSTR(MP_QSTR_prts_status),            MP_ROM_PTR(&epass_prts_status_obj) },
    { MP_ROM_QSTR(MP_QSTR_set_operator),           MP_ROM_PTR(&epass_set_operator_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_operator_info),      MP_ROM_PTR(&epass_get_operator_info_obj) },
    { MP_ROM_QSTR(MP_QSTR_set_auto_switch_blocked),MP_ROM_PTR(&epass_set_auto_switch_blocked_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_brightness),         MP_ROM_PTR(&epass_get_brightness_obj) },
    { MP_ROM_QSTR(MP_QSTR_set_brightness),         MP_ROM_PTR(&epass_set_brightness_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_video_path),         MP_ROM_PTR(&epass_get_video_path_obj) },
    { MP_ROM_QSTR(MP_QSTR_play_video),             MP_ROM_PTR(&epass_play_video_obj) },
    { MP_ROM_QSTR(MP_QSTR_uptime_ms),              MP_ROM_PTR(&epass_uptime_ms_obj) },
    { MP_ROM_QSTR(MP_QSTR_sleep_ms),               MP_ROM_PTR(&epass_sleep_ms_obj) },
    { MP_ROM_QSTR(MP_QSTR_battery_raw),            MP_ROM_PTR(&epass_battery_raw_obj) },
    { MP_ROM_QSTR(MP_QSTR_read_file),              MP_ROM_PTR(&epass_read_file_obj) },
    { MP_ROM_QSTR(MP_QSTR_write_file),             MP_ROM_PTR(&epass_write_file_obj) },
    /* curr_screen_t constants matching ui_enums.h */
    { MP_ROM_QSTR(MP_QSTR_SCREEN_MAINMENU),        MP_ROM_INT(0) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_OPLIST),          MP_ROM_INT(1) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_SYSINFO),         MP_ROM_INT(2) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_SPINNER),         MP_ROM_INT(3) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_DISPLAYIMG),      MP_ROM_INT(4) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_FILEMANAGER),     MP_ROM_INT(5) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_SETTINGS),        MP_ROM_INT(6) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_WARNING),         MP_ROM_INT(7) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_APPLIST),         MP_ROM_INT(9) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_SYSINFO2),        MP_ROM_INT(10) },
    { MP_ROM_QSTR(MP_QSTR_SCREEN_SHELL),           MP_ROM_INT(11) },
};
static MP_DEFINE_CONST_DICT(epass_module_globals, epass_module_globals_table);

const mp_obj_module_t mp_module_epass = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&epass_module_globals,
};

MP_REGISTER_MODULE(MP_QSTR_epass, mp_module_epass);
