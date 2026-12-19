#pragma once
//
// ui_enums —— 设置/屏标识枚举的独立真值源。
//
// 这些枚举原本由 EEZ 生成在 generated_ui/vars.h,却被核心非 UI 代码依赖
// (prts / settings / apps-ipc / lvgl 桥)。拆 EEZ 时搬到这里独立保留。
//
// ⚠ curr_screen_t 的**数值是跨进程 IPC 线协议**:
//   ipc_common.h 的 IPC_REQ_UI_{GET,SET}_CURRENT_SCREEN 会把它按值传给 /app 下的
//   第三方 app 子进程。改动任何一项的数值都不会编译报错,只会让第三方 app 的
//   目标屏错位 —— 这是静默故障。新增屏只能往后追加。
//   epass-arch/tests 里有一条契约测试锁定下面这张表。
//
// 同理 sw_mode_t / sw_interval_t / usb_mode_t 的数值会被 settings 持久化到
// /root/epass_cfg.bin,改值会让既有设备升级后读到错误的设置。
//
#include <stdint.h>
#include <stdbool.h>

// 干员自动切换模式。
// 注意第三项拼写为 SW_RANDOM_MANUAL(而非 SW_MODE_MANUAL),沿用 EEZ 时代的原名,
// 改名需连带改所有调用点,收益不抵风险。
typedef enum {
    sw_mode_t_SW_MODE_SEQUENCE = 0,
    sw_mode_t_SW_MODE_RANDOM = 1,
    sw_mode_t_SW_RANDOM_MANUAL = 2
} sw_mode_t;

typedef enum {
    sw_interval_t_SW_INTERVAL_1MIN = 0,
    sw_interval_t_SW_INTERVAL_3MIN = 1,
    sw_interval_t_SW_INTERVAL_5MIN = 2,
    sw_interval_t_SW_INTERVAL_10MIN = 3,
    sw_interval_t_SW_INTERVAL_30MIN = 4
} sw_interval_t;

typedef enum {
    usb_mode_t_MTP = 0,
    usb_mode_t_SERIAL = 1,
    usb_mode_t_RNDIS = 2,
    usb_mode_t_NONE = 3
} usb_mode_t;

// 屏标识。数值即 IPC 线协议,见文件头警告。
typedef enum {
    curr_screen_t_SCREEN_MAINMENU = 0,
    curr_screen_t_SCREEN_OPLIST = 1,
    curr_screen_t_SCREEN_SYSINFO = 2,
    curr_screen_t_SCREEN_SPINNER = 3,
    curr_screen_t_SCREEN_DISPLAYIMG = 4,
    curr_screen_t_SCREEN_FILEMANAGER = 5,
    curr_screen_t_SCREEN_SETTINGS = 6,
    curr_screen_t_SCREEN_WARNING = 7,
    curr_screen_t_SCREEN_CONFIRM = 8,
    curr_screen_t_SCREEN_APPLIST = 9,
    curr_screen_t_SCREEN_SYSINFO2 = 10,
    curr_screen_t_SCREEN_SHELL = 11,
    curr_screen_t_SCREEN_NET = 12
} curr_screen_t;
