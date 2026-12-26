# ArkEPass `.epapp` SDK AI 编程助手开发指南

本文档专为 **Claude / Gemini / Cursor / Codex** 等 AI 编程助手与使用 AI 开发 `.epapp` 应用的开发者设计。所有符号与函数签名均直接核自当前固件导出表 `build-arm/generated/epapp_symtab.c`（**共 345 个导出符号**）。

---

## 一、一键复制给 AI 的 System Context

将下方代码块直接粘贴到你的 AI 对话系统提示词或首条消息中，即可让 AI 生成可在真机一次编译运行的 `.epapp` 应用：

```text
你正在为 ArkEPass RTOS（全志 F1C100s / F1C200s, ARM926EJ-S ARMv5TEJ 软浮点, FreeRTOS 11.3.3, LVGL 9.6）编写可重定位原生应用模块（.epapp, ELF32 ET_REL）。

必须严格遵守以下硬性规则：
1. 目标架构：arm-none-eabi-gcc -mcpu=arm926ej-s -marm -mfloat-abi=soft -mno-unaligned-access -Os -mlong-calls -fno-common -std=gnu11。
2. 单进程 RTOS：没有 fork/exec/mmap/dlopen/pthread 进程隔离；所有代码运行在 ui_task_entry 线程内，单包 app.epapp 上限 2 MiB。
3. 严禁二次调用 lv_init()、lv_display_create() 或初始化输入驱动！LVGL 9.6 已经运行，直接基于 lv_screen_active() 构建界面，退出前删除自己创建的子对象/定时器并释放全部堆内存。
4. 退出响应：主循环必须检查 hal_freertos_stop_requested()（若使用 game_run() 已内置检查），并在用户按 KEY4（GAME_KEY_BACK / HAL_KEY_4）或收到停止请求时干净退出返回 0。
5. 两条官方开发路线二选一：
   - 像素游戏/图形演示：使用 epass_game.h（60 FPS 双缓冲，360x640 逻辑坐标，KEY1=UP, KEY2=DOWN, KEY3=OK, KEY4=BACK，零 DMA 池占用）。
   - 工具/信息界面：使用 LVGL 9.6 + font_get(FONT_BODY/FONT_TITLE/FONT_DISPLAY/FONT_ICON, px) + hal_input_init/hal_input_next_event/hal_input_destroy。
6. 严禁调用未在固件 g_epapp_symtab（345 个导出符号）中声明的外部函数（例如不要调用 libm 的 sinf/cosf/sqrtf 或未导出的 LVGL 控件 API），否则运行时 epapp_load_mem 会报 unresolved symbol。需要三角函数请用查表或自实现。
7. 如需使用 Cedrus VE 硬解或 bsp_dma_pool_alloc，必须在 manifest.json 声明 "needs_dma": true；普通游戏和应用设 "needs_dma": false。
8. 入口函数使用宏重命名：编译时加 -Dmain=app_<slug>_main，使最终符号名为 app_<slug>_main。
```

---

## 二、硬性架构与约束红线

| 类别 | 红线要求 | 违反后果 |
| --- | --- | --- |
| **CPU 与 ABI** | ARM926EJ-S（ARMv5TEJ），软浮点 `-mfloat-abi=soft`，禁止非对齐访问 `-mno-unaligned-access`，必须带 `-mlong-calls -fno-common` | 触发 Data Abort 或 `SHN_COMMON` / 分支越界加载失败 |
| **LVGL 生命周期** | **严禁调用 `lv_init()`**；退出前必须 `lv_timer_delete()` 并释放全部 `malloc`/`calloc` | 破坏主系统 UI 堆或退出后崩溃 |
| **系统强退响应** | 主循环必须轮询 `hal_freertos_stop_requested()`（`game_run()` 已自动轮询） | 无法响应工具箱 `app stop` / `app switch` 切应用 |
| **内存与静态区** | F1C100s 总可用 RAM 仅 18 MiB（F1C200s 36 MiB），`app.epapp` 单文件限制 `≤ 2 MiB`，避免定义超大未初始化全局数组 | 加载期 OOM（`epapp_run_file` 返回 `-4`） |
| **DMA 池协作** | 使用 `bsp_dma_pool_alloc` 或 Cedrus VE 必须在 `manifest.json` 置 `"needs_dma": true` | 与后台 PRTS 视频争抢 DEFE / DMA 池 |
| **符号白名单** | 只能引用下表已导出的 345 个符号，或把纯 C 辅助代码编译进本模块 `.rel.elf` | `epapp_load_mem` 返回 `unresolved symbol` 拒绝启动 |

---

## 三、固件真实导出符号速查表（基于 `epapp_symtab.c`，345 项）

### 1. `epass_game` 完整 SDK（全部 23 个 API，零 DMA 占用）

```c
#include "epass_game.h"

/* 生命周期与帧缓冲（默认 RGB565；可选 GAME_PIXEL_FORMAT_ARGB8888） */
bool     game_platform_init(game_platform_t *platform);
bool     game_platform_init_ex(game_platform_t *platform, game_pixel_format_t format);
bool     game_platform_acquire_frame(game_platform_t *platform, game_framebuffer_t *framebuffer);
bool     game_platform_present(game_platform_t *platform);
void     game_platform_destroy(game_platform_t *platform);
int      game_platform_width(const game_platform_t *platform);
int      game_platform_height(const game_platform_t *platform);
uint64_t game_monotonic_ms(void);
void     game_run(game_platform_t *platform, game_tick_fn tick, void *userdata);
void     game_platform_idle(game_platform_t *platform, uint32_t ms);

/* 四键输入（HAL_KEY_1=UP, HAL_KEY_2=DOWN, HAL_KEY_3=OK, HAL_KEY_4=BACK） */
void     game_input_update(game_platform_t *platform);
void     game_input_set_repeat(game_platform_t *platform, uint32_t delay_ms, uint32_t interval_ms);
bool     game_key_down(const game_platform_t *platform, game_key_t key);
bool     game_key_pressed(const game_platform_t *platform, game_key_t key);
bool     game_key_repeated(const game_platform_t *platform, game_key_t key);

/* 物理像素绘图与 360x640 逻辑坐标自适应绘图 */
void     game_draw_fill(game_framebuffer_t *fb, uint32_t argb);
void     game_draw_rect_px(game_framebuffer_t *fb, int x, int y, int width, int height, uint32_t argb);
void     game_draw_line_px(game_framebuffer_t *fb, int x0, int y0, int x1, int y1, uint32_t argb);
void     game_draw_rect(game_framebuffer_t *fb, int x, int y, int width, int height, uint32_t argb);
void     game_draw_text(game_framebuffer_t *fb, int x, int y, const char *text, int scale, uint32_t argb);
void     game_draw_number(game_framebuffer_t *fb, int x, int y, int value, int scale, uint32_t argb);
int      game_logical_x(const game_framebuffer_t *fb, int x);
int      game_logical_y(const game_framebuffer_t *fb, int y);
```

### 2. 其他已导出核心符号分类速览

| 分组 | 已导出可用符号 |
| --- | --- |
| **C 标准库与内存** | `malloc`, `calloc`, `realloc`, `free`, `memcpy`, `memmove`, `memset`, `memcmp`, `memchr`, `strlen`, `strcmp`, `strncmp`, `strcasecmp`, `strncasecmp`, `strcpy`, `strncpy`, `strchr`, `strrchr`, `strstr`, `strcspn`, `strdup`, `snprintf`, `vsnprintf`, `printf`, `puts`, `fprintf`, `fputs`, `atoi`, `strtol`, `strtoul`, `strtoull`, `strtod`, `qsort`, `rand`, `srand`, `time`, `usleep`, `getpid`, `getenv`, `signal` 及 ARM `__aeabi_*` 软浮点/整除辅助 |
| **FreeRTOS 与同步** | `vTaskDelay`, `xTaskCreate`, `vTaskDelete`, `vPortEnterCritical`, `vPortExitCritical`, `xQueueCreateMutex`, `xQueueGenericSend`, `xQueueSemaphoreTake`, `vQueueDelete` |
| **HAL 输入与主循环** | `hal_input_init`, `hal_input_next_event`, `hal_input_destroy`, `hal_run`, `hal_idle`, `hal_freertos_stop_requested` |
| **显示与横竖屏控制** | `bsp_timer_get_us64`, `bsp_disp_get_safe_size`, `bsp_disp_get_safe_offset_x`, `bsp_disp_get_yflip`, `bsp_disp_wait_vsync`, `bsp_disp_get_vsync_count`, `bsp_disp_layer_enable`, `bsp_disp_video_enable`, `bsp_disp_video_set_fb`, `ui_host_bind_ui_layer`, `ui_host_is_landscape`, `ui_host_is_rgb565`, `ui_host_set_landscape`, `ui_host_set_landscape_top_overlay`, `ui_host_set_landscape_ui_strip`, `ui_host_set_portrait_video_cutout`, `bsp_lradc_read_raw` |
| **LVGL 9.6 核心与字体** | `font_get`, `lv_screen_active`, `lv_layer_top`, `lv_timer_handler`, `lv_tick_get`, `lv_timer_create`, `lv_timer_delete`, `lv_timer_get_user_data`, `lv_obj_create`, `lv_obj_delete`, `lv_obj_clean`, `lv_obj_remove_style_all`, `lv_obj_set_pos`, `lv_obj_set_size`, `lv_obj_set_width`, `lv_obj_set_height`, `lv_obj_align`, `lv_obj_center`, `lv_obj_set_hidden`, `lv_obj_set_scrollable`, `lv_obj_set_clickable`, `lv_obj_set_flex_flow`, `lv_obj_set_flex_align`, `lv_obj_set_style_*`, `lv_label_*`, `lv_bar_*`, `lv_slider_*`, `lv_chart_*`, `lv_image_*`, `lv_gif_*`, `lv_qrcode_*`, `lv_roller_*`, `lv_msgbox_*`, `lv_list_*`, `lv_style_*`, `lv_color_hex`, `lv_color_black`, `lv_color_white`, `lv_pct` |
| **文件系统（FatFs + POSIX）** | `f_open`, `f_read`, `f_write`, `f_close`, `f_mkdir`, `f_unlink`, `f_getfree`, `fopen`, `fread`, `fseek`, `ftell`, `fgets`, `fflush`, `fclose`, `opendir`, `readdir`, `closedir`, `mkdir`, `unlink`, `rename`, `access`, `realpath`, `vfs_get_syscfg`, `syscfg_has_wifi` |
| **JSON 与图像解码** | `cJSON_Parse`, `cJSON_Delete`, `cJSON_GetObjectItemCaseSensitive`, `cJSON_GetArraySize`, `cJSON_GetArrayItem`, `cJSON_IsString`, `cJSON_IsNumber`, `cJSON_IsObject`, `cJSON_IsArray`, `cJSON_IsTrue`, `stbi_load_from_memory`, `stbi_image_free`, `stbi_zlib_decode_malloc_guesssize_headerflag` |
| **Cedrus VE / H.264 / DMA** | `bsp_dma_pool_alloc`, `bsp_dma_pool_free`, `bsp_dma_pool_used`, `bsp_dma_pool_total`, `bsp_cedrus_session_open`, `bsp_cedrus_session_close`, `bsp_cedrus_h264_decode_slice`, `bsp_cedrus_h264_set_secondary_out`, `bsp_cedrus_sdrot`, `bsp_cedrus_sdrot_ex`, `bsp_cedrus_st12_layout`, `nalu_next_annexb`, `h264_parser_*`, `h264_dpb_*`, `vp_mp_*` |
| **网络与 USB 临时 RNDIS** | `net_service_get_status`, `net_service_wifi_get_ip`, `net_service_set_pcmon_cb`, `net_tcp_connect[_ch]`, `net_tcp_send[_ch]`, `net_tcp_recv[_ch]`, `net_tcp_rx_avail_ch`, `net_tcp_close[_ch]`, `net_tunnel_acquire[_ch]`, `net_tunnel_has_peer`, `net_cast_*`, `usb_service_enter_temp_rndis`, `usb_service_restore_temp_mode`, `usb_service_get_mode`, `usb_service_is_configured`, `usb_service_mode_name` |

> **关于 TLS / mbedTLS 与 `libm`**：基础固件未将 `mbedtls_*` 或 `sinf`/`cosf` 加入全局导出表；若应用需要 HTTPS/TLS，应在 `arm-none-eabi-ld -r` 阶段静态合并 `libmbedtls_rtos.a`（参考主仓 `bilibili` 与 `bambu_panel`）。

---

## 四、两份可直接编译的单文件最小参考模板

### 模板 1：`epass_game` 60 FPS 像素小游戏模板（`demo_game.c`）

```c
#include "epass_game.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    game_platform_t platform;
    int player_x;
    int score;
} demo_app_t;

static bool tick(void *userdata)
{
    demo_app_t *app = (demo_app_t *)userdata;
    game_input_update(&app->platform);

    /* KEY4 = 返回退出 */
    if (game_key_pressed(&app->platform, GAME_KEY_BACK)) {
        return false;
    }
    /* KEY1 = 左/上, KEY2 = 右/下, KEY3 = 确认 */
    if (game_key_pressed(&app->platform, GAME_KEY_UP) ||
        game_key_repeated(&app->platform, GAME_KEY_UP)) {
        app->player_x -= 16;
        if (app->player_x < 16) app->player_x = 16;
    }
    if (game_key_pressed(&app->platform, GAME_KEY_DOWN) ||
        game_key_repeated(&app->platform, GAME_KEY_DOWN)) {
        app->player_x += 16;
        if (app->player_x > GAME_LOGICAL_WIDTH - 56) app->player_x = GAME_LOGICAL_WIDTH - 56;
    }
    if (game_key_pressed(&app->platform, GAME_KEY_OK)) {
        app->score++;
    }

    game_framebuffer_t fb;
    if (!game_platform_acquire_frame(&app->platform, &fb)) {
        return false;
    }
    game_draw_fill(&fb, 0xFF0B1018U);
    game_draw_text(&fb, 20, 24, "DEMO GAME", 3, 0xFF38BDF8U);
    game_draw_text(&fb, 20, 68, "SCORE:", 2, 0xFF94A3B8U);
    game_draw_number(&fb, 104, 68, app->score, 2, 0xFFFFFFFFU);
    game_draw_rect(&fb, app->player_x, 300, 40, 40, 0xFF22C55EU);
    game_draw_text(&fb, 20, 580, "1/2 MOVE  3 +1  4 EXIT", 2, 0xFF94A3B8U);

    if (!game_platform_present(&app->platform)) {
        return false;
    }
    game_platform_idle(&app->platform, 16);
    return true;
}

int main(void)
{
    static demo_app_t app;
    app.player_x = 160;
    app.score = 0;

    if (!game_platform_init(&app.platform)) {
        return 1;
    }
    game_input_set_repeat(&app.platform, 280, 80);
    game_run(&app.platform, tick, &app);
    game_platform_destroy(&app.platform);
    return 0;
}
```

### 模板 2：LVGL 9.6 界面工具应用模板（`demo_tool.c`）

```c
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"
#include "lvgl.h"
#include "bsp_disp.h"
#include "hal_input.h"
#include "ui/font_registry.h"

extern bool hal_freertos_stop_requested(void);

int main(void)
{
    uint32_t sw = 360U, sh = 640U;
    bsp_disp_get_safe_size(&sw, &sh);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1018U), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "ArkEPass LVGL 工具示例");
    lv_obj_set_style_text_font(title, font_get(FONT_TITLE, 20), 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x38BDF8U), 0);
    lv_obj_set_pos(title, 20, 40);

    lv_obj_t *counter = lv_label_create(scr);
    lv_obj_set_style_text_font(counter, font_get(FONT_BODY, 16), 0);
    lv_obj_set_style_text_color(counter, lv_color_white(), 0);
    lv_obj_set_pos(counter, 20, 100);

    lv_obj_t *hint = lv_label_create(scr);
    lv_label_set_text(hint, "KEY1/KEY2 计数 · KEY4 退出");
    lv_obj_set_style_text_font(hint, font_get(FONT_BODY, 14), 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x94A3B8U), 0);
    lv_obj_set_pos(hint, 20, (int32_t)sh - 48);

    hal_input_t in;
    hal_input_init(&in);

    int val = 0;
    lv_label_set_text_fmt(counter, "当前数值：%d", val);

    bool running = true;
    while (running && !hal_freertos_stop_requested()) {
        hal_input_event_t ev;
        while (hal_input_next_event(&in, &ev)) {
            if (!ev.pressed) continue;
            if (ev.key == HAL_KEY_4) {
                running = false;
                break;
            } else if (ev.key == HAL_KEY_1) {
                val--;
                lv_label_set_text_fmt(counter, "当前数值：%d", val);
            } else if (ev.key == HAL_KEY_2 || ev.key == HAL_KEY_3) {
                val++;
                lv_label_set_text_fmt(counter, "当前数值：%d", val);
            }
        }
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(16));
    }

    hal_input_destroy(&in);
    lv_obj_clean(scr);
    return 0;
}
```

---

## 五、一键编译、符号校验与 AI 交付自检清单

```bash
# 编译 + 重定位打包（以模板 1 为例）
arm-none-eabi-gcc -mcpu=arm926ej-s -marm -mfloat-abi=soft -mno-unaligned-access \
  -Os -mlong-calls -fno-common -ffunction-sections -fdata-sections -std=gnu11 \
  -DEPASS_PLATFORM_F1C=1 -Dmain=app_demo_game_main \
  -Ithird_party/epass-applications/applications/common/epass_game/include \
  -Ithird_party/epass-applications/hal/include -Iport/compat_inc \
  -c demo_game.c -o demo_game.o
arm-none-eabi-ld -r -o demo_game.rel.elf demo_game.o
arm-none-eabi-strip --strip-debug demo_game.rel.elf

# 自动核对：确认所有未定义外部符号都在固件导出表中（输出为空即 100% 兼容）
python3 -c '
import re, subprocess
symtab = set(re.findall(r"\"([^\"]+)\"", open("build-arm/generated/epapp_symtab.c").read()))
out = subprocess.check_output(["arm-none-eabi-nm", "-u", "demo_game.rel.elf"], text=True)
missing = [l.split()[1] for l in out.splitlines() if len(l.split()) >= 2 and l.split()[1] not in symtab]
assert not missing, f"Unresolved symbols: {missing}"
print("SYMBOL_CHECK_OK: 0 unresolved symbols")
'

# 打包为可安装目录 out/demo_game/{app.epapp, manifest.json, icon.png}
python3 tools/mk_epapp.py \
  --elf demo_game.rel.elf --slug demo_game --name "示例游戏" \
  --desc "AI 生成的 60 FPS 像素演示" --version "1.0.0" \
  --entry app_demo_game_main --icon assets/icons/pc_monitor.png --out-dir out/demo_game
```

### AI 交付前 6 项自检清单
1. `arm-none-eabi-nm -u` 对比 `build-arm/generated/epapp_symtab.c` **0 未解析符号**。
2. 入口函数名严格匹配 `manifest.json` 的 `entry` 字段，且 `slug` ≤ 19 字节。
3. 全程未调用 `lv_init()`，且退出前清理了所有 `malloc` 内存、LVGL 定时器和屏幕对象。
4. 主循环正确处理 `KEY4` 退出与 `hal_freertos_stop_requested()` 系统强退。
5. `app.epapp` 体积远小于 2 MiB，且若使用了 Cedrus VE / DMA 池已正确设置 `--needs-dma`。
6. 在真机推送到 `1:/apps/<slug>/` 并运行 `app reload` + `app run <slug>` 后，进入与退出均能无缝返回主画面无花屏或内存泄漏。
