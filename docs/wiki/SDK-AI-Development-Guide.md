# AI 编程助手 `.epapp` SDK 开发指南

本文档专为 **Claude / Gemini / Cursor / Codex** 等 AI 编程助手设计。所有 API 签名与导出符号均直接核自当前固件导出表 `build-arm/generated/epapp_symtab.c`（**精确 345 个导出符号**）。

- 快速跳至：[1. 一键复制 System Context](#1-一键复制给-ai-的-system-context) · [2. 硬性红线](#2-硬性架构红线) · [3. 345 导出符号速查](#3-345-个真实导出符号速查) · [4. 可编译单文件模板](#4-两套实测可编译单文件模板) · [5. 编译校验与交付自检](#5-一键编译符号校验与交付清单)

---

## 1. 一键复制给 AI 的 System Context

> [!TIP]
> 直接复制下方代码块发给任意 AI 编程助手，再补充你想做的功能（例如“帮我写一个贪吃蛇风格节奏小游戏”或“写一个番茄钟工具”），即可生成一次通过 ARM926 交叉编译的 `.epapp` 源码。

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

## 2. 硬性架构红线

> [!WARNING]
> 违反以下任一红线会导致模块被加载器拒绝启动（`unresolved symbol`）或在板端触发内存异常。

- **CPU 与编译标志**：ARM926EJ-S（ARMv5TEJ 软浮点），必须带 `-mcpu=arm926ej-s -marm -mfloat-abi=soft -mno-unaligned-access -mlong-calls -fno-common`。
- **禁止二次初始化 LVGL**：严禁调用 `lv_init()`；退出前必须 `lv_timer_delete()` 并释放全部 `malloc` / `calloc`。
- **必须响应系统强退**：主循环必须轮询 `hal_freertos_stop_requested()`（使用 `game_run()` 时已内置）。
- **内存与包体预算**：F1C100s 总 RAM 18 MiB（F1C200s 36 MiB），`app.epapp` 单包限制 `≤ 2 MiB`，禁止定义超大静态全局数组。
- **DMA 协作**：调用 `bsp_dma_pool_alloc` 或 Cedrus VE 必须在 `manifest.json` 置 `"needs_dma": true`。
- **符号白名单**：仅限使用下节列出的 345 个固件导出符号；如需 `libm` 三角函数请自实现查表，如需 HTTPS/TLS 须在 `ld -r` 阶段静态合并 `libmbedtls_rtos.a`。

---

## 3. 345 个真实导出符号速查

### `epass_game` 完整 SDK（全部 23 个 API，零 DMA 占用）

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

### 其余 8 类固件导出符号（按需展开复制）

<details>
<summary>C 标准库、内存管理与 ARM 软浮点辅助</summary>

`malloc`, `calloc`, `realloc`, `free`, `memcpy`, `memmove`, `memset`, `memcmp`, `memchr`, `strlen`, `strcmp`, `strncmp`, `strcasecmp`, `strncasecmp`, `strcpy`, `strncpy`, `strchr`, `strrchr`, `strstr`, `strcspn`, `strdup`, `snprintf`, `vsnprintf`, `printf`, `puts`, `fprintf`, `fputs`, `atoi`, `strtol`, `strtoul`, `strtoull`, `strtod`, `qsort`, `rand`, `srand`, `time`, `usleep`, `getpid`, `getenv`, `signal`, `_ctype_`, `_impure_ptr`, `__aeabi_*`, `__atomic_exchange_4`, `__atomic_fetch_add_4`, `__bswapsi2`, `__sync_synchronize`

</details>

<details>
<summary>FreeRTOS 任务与同步原语</summary>

`vTaskDelay`, `xTaskCreate`, `vTaskDelete`, `vPortEnterCritical`, `vPortExitCritical`, `xQueueCreateMutex`, `xQueueGenericSend`, `xQueueSemaphoreTake`, `vQueueDelete`

</details>

<details>
<summary>HAL 按键输入与通用主循环</summary>

`hal_input_init`, `hal_input_next_event`, `hal_input_destroy`, `hal_run`, `hal_idle`, `hal_freertos_stop_requested`

</details>

<details>
<summary>计时、显示图层与横竖屏控制</summary>

`bsp_timer_get_us64`, `bsp_disp_get_safe_size`, `bsp_disp_get_safe_offset_x`, `bsp_disp_get_yflip`, `bsp_disp_wait_vsync`, `bsp_disp_get_vsync_count`, `bsp_disp_layer_enable`, `bsp_disp_video_enable`, `bsp_disp_video_set_fb`, `bsp_lradc_read_raw`, `ui_host_bind_ui_layer`, `ui_host_is_landscape`, `ui_host_is_rgb565`, `ui_host_set_landscape`, `ui_host_set_landscape_top_overlay`, `ui_host_set_landscape_ui_strip`, `ui_host_set_portrait_video_cutout`

</details>

<details>
<summary>LVGL 9.6 核心控件、样式与系统字体</summary>

`font_get`, `lv_screen_active`, `lv_layer_top`, `lv_timer_handler`, `lv_tick_get`, `lv_timer_create`, `lv_timer_delete`, `lv_timer_get_user_data`, `lv_obj_create`, `lv_obj_delete`, `lv_obj_clean`, `lv_obj_remove_style_all`, `lv_obj_set_pos`, `lv_obj_set_size`, `lv_obj_set_width`, `lv_obj_set_height`, `lv_obj_align`, `lv_obj_center`, `lv_obj_set_hidden`, `lv_obj_set_scrollable`, `lv_obj_set_clickable`, `lv_obj_set_flex_flow`, `lv_obj_set_flex_align`, `lv_obj_set_style_*`, `lv_label_*`, `lv_bar_*`, `lv_slider_*`, `lv_chart_*`, `lv_image_*`, `lv_gif_*`, `lv_qrcode_*`, `lv_roller_*`, `lv_msgbox_*`, `lv_list_*`, `lv_style_*`, `lv_color_hex`, `lv_color_black`, `lv_color_white`, `lv_pct`, `lv_font_get_default`, `lv_font_get_glyph_dsc`, `lv_freetype_font_create`, `lv_freetype_font_delete`

</details>

<details>
<summary>文件系统（FatFs + POSIX 桥接）与系统配置</summary>

`f_open`, `f_read`, `f_write`, `f_close`, `f_mkdir`, `f_unlink`, `f_getfree`, `ff_oem2uni`, `fopen`, `fread`, `fseek`, `ftell`, `fgets`, `fflush`, `fclose`, `opendir`, `readdir`, `closedir`, `mkdir`, `unlink`, `rename`, `access`, `realpath`, `vfs_get_syscfg`, `syscfg_has_wifi`

</details>

<details>
<summary>cJSON、图像解码与 Cedrus VE / H.264 / DMA</summary>

- **JSON 与图像**：`cJSON_Parse`, `cJSON_Delete`, `cJSON_GetObjectItemCaseSensitive`, `cJSON_GetArraySize`, `cJSON_GetArrayItem`, `cJSON_IsString`, `cJSON_IsNumber`, `cJSON_IsObject`, `cJSON_IsArray`, `cJSON_IsTrue`, `stbi_load_from_memory`, `stbi_image_free`, `stbi_zlib_decode_malloc_guesssize_headerflag`
- **硬解与 DMA**：`bsp_dma_pool_alloc`, `bsp_dma_pool_free`, `bsp_dma_pool_used`, `bsp_dma_pool_total`, `bsp_cedrus_session_open`, `bsp_cedrus_session_close`, `bsp_cedrus_h264_decode_slice`, `bsp_cedrus_h264_set_secondary_out`, `bsp_cedrus_sdrot`, `bsp_cedrus_sdrot_ex`, `bsp_cedrus_st12_layout`, `nalu_next_annexb`, `h264_parser_*`, `h264_dpb_*`, `vp_mp_*`

</details>

<details>
<summary>TCP 网络、反向隧道、投屏与临时 RNDIS</summary>

`net_service_get_status`, `net_service_wifi_get_ip`, `net_service_set_pcmon_cb`, `net_tcp_connect`, `net_tcp_connect_ch`, `net_tcp_send`, `net_tcp_send_ch`, `net_tcp_recv`, `net_tcp_recv_ch`, `net_tcp_rx_avail_ch`, `net_tcp_close`, `net_tcp_close_ch`, `net_tunnel_acquire`, `net_tunnel_acquire_ch`, `net_tunnel_has_peer`, `net_cast_start`, `net_cast_stop`, `net_cast_is_connected`, `net_cast_recv`, `net_cast_send_ctrl`, `usb_service_enter_temp_rndis`, `usb_service_restore_temp_mode`, `usb_service_get_mode`, `usb_service_is_configured`, `usb_service_mode_name`

</details>

---

## 4. 两套实测可编译单文件模板

以下两套模板均经 `arm-none-eabi-gcc -Wall -Wextra` 与 345 导出符号表实测 **0 错误、0 警告、0 未解析符号**。

<details>
<summary>模板 1：<code>epass_game</code> 60 FPS 像素小游戏模板（<code>demo_game.c</code>，点击展开）</summary>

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

</details>

<details>
<summary>模板 2：LVGL 9.6 界面工具应用模板（<code>demo_tool.c</code>，点击展开）</summary>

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

</details>

---

## 5. 一键编译、符号校验与交付清单

```bash
# 1. 编译并生成可重定位 ELF（以模板 1 为例）
arm-none-eabi-gcc -mcpu=arm926ej-s -marm -mfloat-abi=soft -mno-unaligned-access \
  -Os -mlong-calls -fno-common -ffunction-sections -fdata-sections -std=gnu11 \
  -DEPASS_PLATFORM_F1C=1 -Dmain=app_demo_game_main \
  -Ithird_party/epass-applications/applications/common/epass_game/include \
  -Ithird_party/epass-applications/hal/include -Iport/compat_inc \
  -c demo_game.c -o demo_game.o
arm-none-eabi-ld -r -o demo_game.rel.elf demo_game.o
arm-none-eabi-strip --strip-debug demo_game.rel.elf

# 2. 自动核对外部符号（全部命中 345 导出表即 100% 兼容）
python3 -c '
import re, subprocess
sym = set(re.findall(r"\{\s*\"([^\"]+)\",", open("build-arm/generated/epapp_symtab.c").read()))
out = subprocess.check_output(["arm-none-eabi-nm", "-u", "demo_game.rel.elf"], text=True)
miss = [l.split()[1] for l in out.splitlines() if len(l.split()) >= 2 and l.split()[1] not in sym]
assert not miss, f"Unresolved symbols: {miss}"
print("SYMBOL_CHECK_OK: 0 unresolved symbols")
'

# 3. 封装为 app.epapp + manifest.json + icon.png
python3 tools/mk_epapp.py \
  --elf demo_game.rel.elf --slug demo_game --name "示例游戏" \
  --desc "AI 生成的 60 FPS 像素演示" --version "1.0.0" \
  --entry app_demo_game_main --icon assets/icons/pc_monitor.png --out-dir out/demo_game
```

### AI 交付前 6 项自检
1. `arm-none-eabi-nm -u` 对比 `epapp_symtab.c` **0 未解析符号**。
2. 入口符号名与 `manifest.json` 的 `entry` 一致，`slug` ≤ 19 字节。
3. 全程未调用 `lv_init()`，退出前清理所有堆内存、LVGL 定时器与屏幕子对象。
4. 主循环正确处理 `KEY4` 退出与 `hal_freertos_stop_requested()` 系统强退。
5. `app.epapp` 远小于 `2 MiB`，使用 Cedrus VE / DMA 池时已加 `--needs-dma`。
6. 真机上传至 `1:/apps/<slug>/` 执行 `app reload` + `app run <slug>` 后进退正常、无花屏或泄漏。

---

**下一步阅读**：[第三方应用开发 →](Third-Party-App-Guide.md) · [系统架构文档 →](Developer-Architecture.md)
