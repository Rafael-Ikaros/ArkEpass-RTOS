#pragma once
#include "icons.h"

// ========== Resource Layout ==========
#ifndef RES_SUBDIR
#define RES_SUBDIR "res"
#endif
#define RES_FONTS_SUBDIR "fonts"
#define RES_DEFAULT_ICON_FILE "defaulticon.png"

// ========== Application Information ==========
#define APP_SUBCODENAME "a10bydesign"
#define APP_ABOUT_MSG \
    "基于LVGL和寄存器魔法的方舟通行证展示程序\n" \
    "电子通行证 Contributers 2026 GPLV3\n" \
    "白银 伊卡洛斯sama 薄云 Et al.\n" \
    "https://github.com/rhodesepass\n" \
    "电子通行证是白银个人业余时间设计的一款开源的自由硬件，人人均可复刻，" \
    "与鹰角网络没有任何直接或间接的关联。相关游戏素材版权属于鹰角网络。\n" \
    "本设计方案按“原样”提供，不附带任何形式的明示或默示担保。"

#ifndef EPASS_GIT_TAG
#define EPASS_GIT_TAG "FreeRTOS"
#endif
#ifndef EPASS_GIT_VERSION
#define EPASS_GIT_VERSION "RTOS"
#endif
#define APP_VERSION EPASS_GIT_TAG
#define APP_VERSION_STRING (APP_VERSION "_" EPASS_GIT_VERSION)

// Alias Next enum spelling to epass-arch ui_enums.h persisted value (2)
#define sw_mode_t_SW_MODE_MANUAL sw_mode_t_SW_RANDOM_MANUAL

// ========== Settings Configuration ==========
#define SETTINGS_FILE_PATH "/root/.epass/epass_cfg.bin"
#define SETTINGS_MAGIC 0x45504153434F4E46ULL
#define SETTINGS_VERSION 4
#define SETTINGS_BRIGHTNESS_PATH "/sys/class/backlight/backlight/brightness"

#define FILEMANAGER_ROOT_DIR "A:/root/"
#define FILEMANAGER_LAST_DIR_FILE "/root/.epass/epass_fm_lastdir.txt"

// ========== Storage Configuration ==========
#define NAND_MOUNT_POINT "/"
#define SD_MOUNT_POINT "/sd"
#define SD_BOOT_CMDLINE_SIGN  "root=/dev/mmcblk0p2"
#define SD_DEV_PATH_NAND_BOOT "/dev/mmcblk0p1"
#define SD_DEV_PATH_SD_BOOT   "/dev/mmcblk0p3"

// ========== PRTS Configuration ==========
#define PRTS_OPERATORS_MAX 256
#define PRTS_TIMER_MAX 64
#define PRTS_OPERATOR_PARSE_LOG "/mnt/epass-data/log/asset.log"
#define PRTS_OPERATOR_PARSE_LOG_SD SD_MOUNT_POINT "/log/asset.log"
#define PRTS_ORDER_FILE "/root/.epass/epass_oporder.txt"
#define PRTS_ASSET_VERSION_NUMBER 3
#define PRTS_ASSET_CONFIG_FILENAME "epconfig.json"
#define PRTS_ASSET_DIR "/mnt/epass-data/assets/"
#define PRTS_ASSET_DIR_SD SD_MOUNT_POINT "/assets/"
#define PRTS_TICK_PERIOD (1000 * 1000)
#define PRTS_FALLBACK_ASSET_SUBDIR "fallback"
#define PRTS_FALLBACK_ASSET_DIR "/root/res/fallback"
#define PRTS_DEFAULT_ICON_PATH "A:/root/res/defaulticon.png"

// ========== Apps Configuration ==========
#define APPS_MAX 64
#define APPS_EXTMAP_MAX 128
#define APPS_PARSE_LOG "/root/.epass/apps.log"
#define APPS_ORDER_FILE "/root/.epass/epass_apporder.txt"
#define APPS_AUTOSTART_FILE "/root/.epass/epass_autostart.txt"
#define APPS_CONFIG_VERSION 2
#define APPS_CONFIG_FILENAME "appconfig.json"
#define APPS_DIR "/app/"
#define APPS_DIR_SD SD_MOUNT_POINT "/app/"
#define APPS_BG_APP_CHECK_PERIOD (1000 * 1000)
#define APPS_BG_KILL_TIMEOUT_US (1000 * 1000)
#define APPS_IPC_SOCKET_PATH "/tmp/epass_drm_app.sock"
#define APPS_IPC_MAX_MSG 512
#define APPS_IPC_BACKLOG 16

// ========== Platform Configuration ==========
#ifndef EPASS_PLATFORM_F1C
#define EPASS_PLATFORM_F1C 1
#endif
#define PRTS_INDEXED 0
#define EPASS_ENABLE_SPINE 0

// ========== Screen Configuration ==========
#if !defined(USE_360_640_SCREEN) && !defined(USE_480_854_SCREEN) && !defined(USE_720_1280_SCREEN)
#define USE_360_640_SCREEN 1
#endif

#define UI_SCALE 1

#define VIDEO_WIDTH 384
#define VIDEO_HEIGHT 640
#define VIDEO_HIRES_WIDTH 736
#define VIDEO_HIRES_HEIGHT 1280
#define VIDEO_HIRES_CROP_WIDTH 720

#define UI_WIDTH 360
#define UI_HEIGHT 640
#define OVERLAY_WIDTH 360
#define OVERLAY_HEIGHT 640
#define SCREEN_WIDTH 360
#define SCREEN_HEIGHT 640

#define UI_OPLIST_VISIBLE_SLOTS 8
#define UI_OPLIST_ITEM_HEIGHT 80
#define UI_APP_VISIBLE_SLOTS 12
#define UI_APP_ITEM_HEIGHT 80

#define UI_OPLIST_Y 250
#define UI_SPINNER_INTRO_Y 580
#define UI_MAINMENU_Y 190
#define UI_WARNING_Y 565
#define UI_CONFIRM_Y (UI_HEIGHT - 125)
#define UI_USBSELECT_Y (UI_HEIGHT - 190)

// ========== Overlay Coordinate Constants (Next 1x) ==========
#define OVERLAY_ARKNIGHTS_RECT_OFFSET_X        (55 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_BTM_INFO_OFFSET_X    (70 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_OPNAME_OFFSET_Y      (415 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_UPPERLINE_OFFSET_Y   (455 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_LOWERLINE_OFFSET_Y   (475 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_LINE_WIDTH           (280 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_OPCODE_OFFSET_Y      (460 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_STAFF_TEXT_OFFSET_Y  (481 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_CLASS_ICON_OFFSET_Y  (525 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_CLASS_ICON_WIDTH     (50 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_CLASS_ICON_HEIGHT    (50 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_AK_BAR_OFFSET_Y      (577 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_AUX_TEXT_OFFSET_Y    (592 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_AUX_TEXT_LINE_HEIGHT (15 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_BARCODE_OFFSET_Y     (450 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_BARCODE_WIDTH        (50 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_BARCODE_HEIGHT       (180 * UI_SCALE)
#define OVERLAY_ARKNIGHTS_TOP_RIGHT_ARROW_OFFSET_Y (100 * UI_SCALE)

// ========== DRM Warpper Layer Configuration ==========
#define DRM_WARPPER_LAYER_VIDEO   0
#define DRM_WARPPER_LAYER_OVERLAY 1
#define DRM_WARPPER_LAYER_UI      2

// Native 32-bit ARGB8888 overlay on FreeRTOS F1C200s (no C8 palette indirection)
#define OVERLAY_USE_C8 0
#define OVERLAY_BPP 4
#define OVERLAY_BUF_BYTES (OVERLAY_WIDTH * OVERLAY_HEIGHT * OVERLAY_BPP)

#define C8PAL_BAKED_COUNT        96
#define C8PAL_IDX_TRANSPARENT    0
#define C8PAL_IDX_BLACK          1
#define C8PAL_IDX_WHITE          2
#define C8PAL_DYN_BASE           96
#define C8PAL_DYN_QUOTA          159
#define C8PAL_IMAGE_BASE         1
#define C8PAL_IMAGE_QUOTA        254
#define C8PAL_QUOTA_CLASS        16
#define C8PAL_QUOTA_AKLOGO       24
#define C8PAL_QUOTA_TRIMG        32
#define C8PAL_QUOTA_CUSTOM_IMG   32
#define C8PAL_THEME_RAMP_LEVELS  32
#define C8PAL_COLOR_RAMP_LEVELS  8
#define C8PAL_COLOR_RAMPS_MAX    4

// ========== Media Player ==========
#define VDEC_OUTPUT_BUF_SIZE (512 * 1024)
#define VDEC_OUTPUT_BUF_SIZE_H265 (1024 * 1024)
#define VDEC_CAPTURE_NV12_BUDGET_OVERLAY_D1S (16 * 1024 * 1024)
#define VDEC_RAM_RESERVE_D1S (4u * 1024u * 1024u)
#define VDEC_OUTPUT_BUF_COUNT 2
#define VDEC_REORDER_DEPTH 2
#define VDEC_CAPTURE_BUF_MIN 5
#define VDEC_CAPTURE_BUF_MAX_LARGE 8
#define VDEC_CAPTURE_BUF_MAX_SMALL 16
#define VDEC_CAPTURE_LARGE_AREA (600 * 1000)

// ========== Animation Configuration ==========
#define LAYER_ANIMATION_STEP_TIME 20000
#define OVERLAY_ANIMATION_STEP_TIME 33000

#define OPINFO_ELEMENTS_MAX 24
#define OPINFO_PASS_DURATION_US 3000000u
#define OVERLAY_ARKNIGHTS_CORNER_RADIUS 192

// ========== UI Configuration ==========
#define UI_LAYER_ANIMATION_DURATION (500 * 1000)
#define UI_IPC_HELPER_TIMER_TICK_PERIOD (100 * 1000)
#define UI_TRANSITION_DIP_DURATION  (200 * 1000)
#define UI_TRANSITION_RISE_DURATION (300 * 1000)
#define UI_TRANSITION_CURTAIN_RETRACT_MS 150
#define UI_WARNING_TIMER_TICK_PERIOD (200 * 1000)
#define UI_WARNING_DISPLAY_DURATION (3 * 1000 * 1000)
#define UI_WARNING_MAX_TITLE_LENGTH 64
#define UI_WARNING_MAX_DESC_LENGTH 128
#define UI_WARNING_MAX_ICON_LENGTH 16

#define UI_COLOR_ERROR   0xffb93030
#define UI_COLOR_WARNING 0xff8b7200
#define UI_COLOR_INFO    0xff646464
#define UI_COLOR_OK      0xff0d6802

// ========== Battery Configuration ==========
#define UI_BATTERY_PSY_ROOT "/sys/class/power_supply"
#define UI_BATTERY_EMPTY_PERCENT 5
#define UI_BATTERY_1_4_PERCENT 25
#define UI_BATTERY_1_2_PERCENT 50
#define UI_BATTERY_3_4_PERCENT 75
#define UI_BATTERY_PADDING 5
#define UI_BATTERY_SIZE 25
#define UI_BATTERY_EMPTY_CHAR UI_ICON_BATTERY_EMPTY
#define UI_BATTERY_FULL_CHAR UI_ICON_BATTERY_FULL
#define UI_BATTERY_1_4_CHAR UI_ICON_BATTERY_QUARTER
#define UI_BATTERY_1_2_CHAR UI_ICON_BATTERY_HALF
#define UI_BATTERY_3_4_CHAR UI_ICON_BATTERY_THREE_QUARTERS
#define UI_BATTERY_CHARGING_CHAR UI_ICON_BOLT
#define UI_BATTERY_LOW_BAT_WARNING_THRESHOLD 3
#define UI_BATTERY_LOW_BAT_TRIP_THRESHOLD 6
#define UI_BATTERY_TIMER_TICK_PERIOD (10 * 1000 * 1000)

// ========== Cached Assets Configuration ==========
#define CACHED_ASSETS_MAX_SIZE (VIDEO_HEIGHT * VIDEO_WIDTH * 3 / 2)
#define CACHED_ASSETS_FILE_AK_BAR "ak_bar.png"
#define CACHED_ASSETS_FILE_BTM_LEFT_BAR "btm_left_bar.png"
#define CACHED_ASSETS_FILE_TOP_LEFT_RECT "top_left_rect.png"
#define CACHED_ASSETS_FILE_TOP_LEFT_RHODES "top_left_rhodes.png"
#define CACHED_ASSETS_FILE_TOP_RIGHT_BAR "top_right_bar.png"
#define CACHED_ASSETS_FILE_TOP_RIGHT_ARROW "top_right_arrow.png"

// ========== Exitcode Definition ==========
#define EXITCODE_NORMAL 0
#define EXITCODE_RESTART_APP 1
#define EXITCODE_APPSTART 2
#define EXITCODE_SHUTDOWN 3
#define EXITCODE_FORMAT_SD_CARD 4
#define EXITCODE_SRGN_CONFIG 5

// ========== Display Image Configuration ==========
#define DISPLAYIMG_MAX_COUNT 128
#define DISPLAYIMG_MAX_PATH_LENGTH 128
#define DISPLAYIMG_PATH "/dispimg/"
