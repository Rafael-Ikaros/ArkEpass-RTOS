# 第三方 `.epapp` 动态应用开发、编译与发布指南

ArkEPass RTOS 标准完整版将所有可选应用解耦为独立的可重定位 ARM926 原生包（`.epapp`），存放在板载 Flash `1:/apps/<slug>/` 或 TF 卡 `0:/apps/<slug>/`（容量上限 `EPASS_APP_MAX_DYNAMIC = 32`）。

---

## 一、`.epapp` 运行原理与文件格式

### 1. 二进制封装结构（`port/epass_apps/epapp_loader.h`）

```text
偏移 [0 .. 63]   epapp_hdr_t (64 字节，小端序)
  ├── [0..3]     magic     = 0x50415045 ("EPAP" LE)
  ├── [4..5]     version   = 1
  ├── [6..7]     abi_ver   = 1
  ├── [8..11]    flags     = bit0: EPAPP_FLAG_ARGV (入口签名 int main(int argc, char **argv))
  ├── [12..15]   elf_size  = 负载 ET_REL 字节长度
  ├── [16..19]   elf_crc32 = 负载 IEEE CRC32
  ├── [20..43]   entry_sym = 入口符号名（最多 23 ASCII 字符 + '\0'）
  └── [44..63]   slug      = 应用标识（最多 19 ASCII 字符 + '\0'）
偏移 [64 .. end] ARM32 ELF32 ET_REL 目标文件（arm-none-eabi-ld -r 生成，经 strip --strip-debug）
```

### 2. 运行时重定位与内存回收（`port/epass_apps/epapp_loader.c`）

1. 应用加载器从 FatFs 读取 `app.epapp`（单包上限 `2 MiB`），校验魔数、ABI 版本与 IEEE CRC32。
2. 在普通可缓存 SDRAM 堆中一次性分配所有 `SHF_ALLOC` 段（含 `.text`、`.rodata`、`.data`、`.bss`）及跳转跳板区，解析 ARM32 重定位（`R_ARM_ABS32`、`R_ARM_REL32`、`R_ARM_PC24`、`R_ARM_CALL`、`R_ARM_JUMP24`、`R_ARM_TARGET1`、`R_ARM_V4BX`、`R_ARM_PREL31`）。
3. 外部符号通过二分查找匹配固件导出表 `g_epapp_symtab`（当前共 345 个符号）；当分支跳转距离超过 ARM ±32 MiB 范围时自动生成 8 字节 `ldr pc, [pc, #-4]` veneer 跳板。
4. 执行 `arm926_dcache_clean_all()` 与 `arm926_icache_invalidate_all()` 后原生全速运行；退出时 `epapp_unload()` 100% 释放模块内存。

---

## 二、开发环境与 `manifest.json` 规范

### 1. 工具链依赖（Ubuntu 24.04 / WSL2）

```bash
sudo apt-get update
sudo apt-get install -y gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi \
                        cmake ninja-build python3
```

### 2. `manifest.json` 字段说明（由 `tools/mk_epapp.py` 自动生成）

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `slug` | `string` | 唯一目录标识（仅限 `[A-Za-z0-9_-]`，≤ 19 字符） |
| `name` | `string` | 设备应用列表与云端商店显示名称 |
| `desc` | `string` | 一句话功能简介 |
| `version` | `string` | 语义化版本号（如 `"1.3.1"`） |
| `entry` | `string` | 入口函数符号名（如 `"app_mygame_main"`） |
| `needs_file` | `bool` | `true` 表示由文件管理器带文件路径启动（`EPAPP_FLAG_ARGV`） |
| `needs_dma` | `bool` | `true` 表示启动前暂停后台 PRTS 播放并释放背景视频/overlay DMA 池（需使用 Cedrus VE 或大块 DMA 时必填） |
| `exts` | `string[]` | 关联文件扩展名数组（如 `[".mp4"]`），空数组表示无文件关联 |
| `default_file` | `string` | 无文件参数启动时的默认打开路径 |
| `size` | `int` | `app.epapp` 总字节大小（64 字节头 + ELF 体积） |
| `crc32` | `string` | 负载 IEEE CRC32 十六进制字符串（如 `"0x12345678"`） |

---

## 三、两大官方开发范式

### 范式 A：`epass_game` 60 FPS 像素帧缓冲框架（游戏 / 图形演示推荐）

- 头文件：`third_party/epass-applications/applications/common/epass_game/include/epass_game.h`
- FreeRTOS 实现：`port/epass_apps/game_platform_rtos.c` + `game_draw.c`
- **特性**：
  - 默认 `GAME_PIXEL_FORMAT_RGB565`（也支持 `game_platform_init_ex(..., GAME_PIXEL_FORMAT_ARGB8888)`），在 SDRAM 堆上分配 2 块 64 字节对齐双缓冲，**不占用 `bsp_dma_pool`**，退出应用无需重载背景 PRTS 视频；
  - `game_platform_present()` 自动刷清 D-Cache、在 ARGB8888 模式下自动钉黑 DEBE 末行角落像素规避白线，并通过 DEBE Layer 2 VSync 翻转；
  - 统一逻辑坐标系 `360×640`（`game_draw_rect` / `game_draw_text` / `game_draw_number` 自动适配任意屏幕）；
  - 统一四键映射：`KEY1=GAME_KEY_UP`、`KEY2=GAME_KEY_DOWN`、`KEY3=GAME_KEY_OK`、`KEY4=GAME_KEY_BACK`，支持软件连发与同 tick 按放边沿保护。
- **仓库范例**：`flappy_bird`、`game_2048`、`snake`、`tetris`、`epniccc`。

### 范式 B：LVGL 9.6 + HAL 界面框架（工具 / 媒体 / 网络应用推荐）

- 头文件：`lvgl.h`、`hal_input.h`、`ui/font_registry.h`
- **特性**：
  - 直接在 `ui_task_entry` 现有的 LVGL 9.6 环境中绘制到 `lv_screen_active()`，**严禁再次调用 `lv_init()`**；
  - 通过 `font_get(FONT_BODY | FONT_TITLE | FONT_DISPLAY | FONT_ICON, base_px)` 复用系统已加载的中文字体与图标字体；
  - 使用 `hal_input_init()` / `hal_input_next_event()` / `hal_input_destroy()` 读取四键事件，主循环每帧调用 `lv_timer_handler()` 与 `vTaskDelay(pdMS_TO_TICKS(16))` 并轮询 `hal_freertos_stop_requested()`；
  - 若使用 Wi-Fi / RNDIS 网络与 TLS，可调用已导出的 `net_tcp_*` / `net_tunnel_*`，并将 `mbedtls_rtos` 静态合并进模块（`EXTRA_LIBS`）。
- **仓库范例**：`image_viewer`、`ebook_reader`、`video_player`、`pc_monitor`、`usb_cast`、`bilibili`、`bambu_panel`。

---

## 四、两种编译打包路线

### 路线 1：集成进主仓库 `CMakeLists.txt`（推荐）

在 `CMakeLists.txt` 的 `else()`（非 Lite 分支）中新增一个 `OBJECT` 目标并调用 `epass_pack_epapp`：

```cmake
add_library(epass_app_my_demo_obj OBJECT
    port/epass_apps/my_demo.c
)
target_include_directories(epass_app_my_demo_obj PRIVATE ${EPASS_APPS_COMMON_INC})
target_compile_definitions(epass_app_my_demo_obj PRIVATE
    ${EPASS_APPS_COMMON_DEFS}
    EPASS_PLATFORM_F1C=1
    main=app_my_demo_main
)
target_compile_options(epass_app_my_demo_obj PRIVATE ${EPASS_DYN_APP_OPTS})

epass_pack_epapp("my_demo" epass_app_my_demo_obj "app_my_demo_main"
    "我的示例" "最小 .epapp 演示应用"
    "${CMAKE_CURRENT_SOURCE_DIR}/assets/icons/my_demo.png"
    "" "" FALSE "" FALSE)
```

执行 `cmake --build build-arm -j` 后，产物自动输出至 `build-arm/images/apps/my_demo/{app.epapp, manifest.json, icon.png}`。

### 路线 2：独立 Out-of-Tree 编译打包（不修改主仓库）

```bash
# 1. 编译可重定位目标文件（务必启用 -mlong-calls -fno-common -mcpu=arm926ej-s -marm -mfloat-abi=soft）
arm-none-eabi-gcc -mcpu=arm926ej-s -marm -mfloat-abi=soft -mno-unaligned-access \
  -Os -mlong-calls -fno-common -ffunction-sections -fdata-sections -std=gnu11 \
  -DEPASS_PLATFORM_F1C=1 -Dmain=app_my_demo_main \
  -Ithird_party/epass-applications/applications/common/epass_game/include \
  -Ithird_party/epass-applications/hal/include \
  -Iport/compat_inc \
  -c my_demo.c -o my_demo.o

# 2. 合并多个 .o 为单个 ET_REL 并剥离调试段
arm-none-eabi-ld -r -o my_demo.rel.elf my_demo.o
arm-none-eabi-strip --strip-debug my_demo.rel.elf

# 3. 检查未定义符号是否全部在 build-arm/generated/epapp_symtab.c 中导出
arm-none-eabi-nm -u my_demo.rel.elf

# 4. 封装为 app.epapp + manifest.json + icon.png
python3 tools/mk_epapp.py \
  --elf my_demo.rel.elf \
  --slug my_demo \
  --name "我的示例" \
  --desc "独立编译的 .epapp 演示应用" \
  --version "1.0.0" \
  --entry app_my_demo_main \
  --icon icon.png \
  --out-dir out/my_demo
```

---

## 五、真机推送测试与上架 `store-apps`

1. **推送到设备**：使用 Windows / Linux 工具箱、Android 端或 WebUSB 在线管理页，将 `app.epapp`、`manifest.json`、`icon.png` 上传至 `1:/apps/<slug>/`（或 TF 卡 `0:/apps/<slug>/`）。
2. **热扫描生效**：在客户端 CLI 终端或串口执行：
   ```text
   app reload
   app list
   app run <slug>
   ```
   串口/终端日志将打印 `[epapp] running ... (mem=... B, relocs=..., veneers=...)` 与退出码 `[epapp] unloaded ... (rc=0)`。
3. **提交至 `store-apps` 分支检查清单**：
   - 仅保留 3 个文件：`apps/<slug>/app.epapp`、`apps/<slug>/manifest.json`、`apps/<slug>/icon.png`；
   - `arm-none-eabi-nm -u` 全部外部符号均存在于固件正式版 `epapp_symtab.c`；
   - 本地校验通过：`python3 tools/gen_store_index.py --kind apps --root <store-apps-dir> --check`；
   - 向 `store-apps` 分支提 PR（不要手动修改 `index.json`）。
