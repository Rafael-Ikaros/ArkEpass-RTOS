# 第三方 `.epapp` 应用开发指南

ArkEPass RTOS 标准完整版将全部可选应用解耦为独立可重定位的 ARM926 原生包（`.epapp`），存放在 `1:/apps/<slug>/` 或 `0:/apps/<slug>/`（最多同时支持 **32** 个动态应用）。

- 快速跳至：[1. 运行原理](#1-epapp-如何运行) · [2. 选择开发框架](#2-选择开发框架) · [3. 编译与打包](#3-编译与打包) · [4. 真机推送与调试](#4-真机推送与调试) · [5. 上架商店清单](#5-上架-store-apps-检查清单)

---

## 1. `.epapp` 如何运行

`.epapp` 是一个轻量的二进制封装，由 **64 字节 `EPAP` 头部 + 可重定位 ARM32 目标文件（`ET_REL`）** 组成：

- **校验与加载**：启动时由 `port/epass_apps/epapp_loader.c` 读入内存（单包上限 `2 MiB`），核对 `EPAP` v1 / ABI v1 魔数与整包 IEEE CRC32。
- **动态重定位**：按节对齐分配普通 SDRAM 堆空间，解析 ARM32 重定位项并二分查表绑定固件导出符号（`g_epapp_symtab`，共 **345** 个符号）；跨度超过 ±32 MiB 时自动生成 8 字节 `ldr pc, [pc, #-4]` veneer 跳板。
- **零残留退出**：清刷 D-Cache / I-Cache 后以原生 600 MHz 速度运行，应用退出时 `epapp_unload()` 100% 释放模块内存。

---

## 2. 选择开发框架

### 路线 A：`epass_game` 60 FPS 像素帧缓冲框架（游戏 / 图形演示）
- **适用场景**：小游戏、像素动画、3D 软渲染演示（参考仓库内 `flappy_bird`、`game_2048`、`snake`、`tetris`、`epniccc`）。
- **核心优势**：
  - 在可缓存 SDRAM 上分配双缓冲（默认 RGB565，可选 ARGB8888），**零占用 `bsp_dma_pool`**，退出应用无需重载背景干员视频；
  - 统一 `360×640` 逻辑坐标自动适配任意屏幕，`game_platform_present()` 自动刷 Cache 并内置 DEBE 末行防白线处理；
  - 四键自动映射：`KEY1=UP`、`KEY2=DOWN`、`KEY3=OK`、`KEY4=BACK`，内置软件连发与边沿防丢。

### 路线 B：LVGL 9.6 + HAL 界面框架（工具 / 网络 / 媒体）
- **适用场景**：列表、卡片、图表、二维码、网络监控或视频工具（参考 `image_viewer`、`ebook_reader`、`pc_monitor`、`bilibili`、`bambu_panel`）。
- **核心优势**：
  - 直接复用主系统运行中的 LVGL 9.6 环境与 `font_get()` 中文字体/图标字体；
  - 使用 `hal_input_init()` / `hal_input_next_event()` 接收四键输入，并可通过 `net_tcp_*` / `net_tunnel_*` 联网。

> [!IMPORTANT]
> 使用 LVGL 路线时**严禁再次调用 `lv_init()`**！主循环必须检查 `hal_freertos_stop_requested()`，退出前清理自己创建的 LVGL 定时器、子对象与堆内存。

---

## 3. 编译与打包

### 工具链准备（Ubuntu 24.04 / WSL2）
```bash
sudo apt-get update
sudo apt-get install -y gcc-arm-none-eabi binutils-arm-none-eabi \
  libnewlib-arm-none-eabi cmake ninja-build python3
```

### `manifest.json` 核心字段（`tools/mk_epapp.py` 自动生成）

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `slug` / `entry` | `string` | 目录名（≤ 19 字符）与入口符号名 |
| `name` / `desc` / `version` | `string` | 商店展示名、简介与版本号 |
| `needs_file` | `bool` | 是否接收文件管理器传入路径 |
| `needs_dma` | `bool` | 使用 Cedrus VE / DMA 池时须为 `true` |
| `exts` / `default_file` | `array` / `string` | 关联后缀名与默认打开文件 |
| `size` / `crc32` | `int` / `string` | `app.epapp` 大小与负载 CRC32 |

<details>
<summary>构建方式 A：集成进主仓库 <code>CMakeLists.txt</code>（点击展开）</summary>

在 `CMakeLists.txt` 非 Lite 分支新增 `OBJECT` 目标并调用 `epass_pack_epapp`：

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

执行 `cmake --build build-arm -j` 后产物输出至 `build-arm/images/apps/my_demo/`。

</details>

<details>
<summary>构建方式 B：独立 Out-of-Tree 编译打包（点击展开）</summary>

```bash
# 1. 编译 ARM926 可重定位目标文件
arm-none-eabi-gcc -mcpu=arm926ej-s -marm -mfloat-abi=soft -mno-unaligned-access \
  -Os -mlong-calls -fno-common -ffunction-sections -fdata-sections -std=gnu11 \
  -DEPASS_PLATFORM_F1C=1 -Dmain=app_my_demo_main \
  -Ithird_party/epass-applications/applications/common/epass_game/include \
  -Ithird_party/epass-applications/hal/include -Iport/compat_inc \
  -c my_demo.c -o my_demo.o

# 2. 合并为单个 ET_REL 并剥离调试段
arm-none-eabi-ld -r -o my_demo.rel.elf my_demo.o
arm-none-eabi-strip --strip-debug my_demo.rel.elf

# 3. 核查外部未定义符号是否全部在固件导出表中
arm-none-eabi-nm -u my_demo.rel.elf

# 4. 打包 app.epapp + manifest.json + icon.png
python3 tools/mk_epapp.py \
  --elf my_demo.rel.elf --slug my_demo --name "我的示例" \
  --desc "独立编译的 .epapp 演示" --version "1.0.0" \
  --entry app_my_demo_main --icon icon.png --out-dir out/my_demo
```

</details>

---

## 4. 真机推送与调试

1. 用桌面端、Android 端或 WebUSB 网页端将 `app.epapp`、`manifest.json`、`icon.png` 上传到 `1:/apps/<slug>/`（或 `0:/apps/<slug>/`）。
2. 在客户端 CLI 终端或串口执行热扫描与运行：
   ```text
   app reload
   app list
   app run <slug>
   ```
3. 观察日志 `[epapp] running ...` 与 `[epapp] unloaded ... (rc=0)`，确认退出后流畅回到主画面且无内存泄漏。

---

## 5. 上架 `store-apps` 检查清单

> [!IMPORTANT]
> **安全审核策略**：第三方 `.epapp` 应用包含在设备 ARM926 上直接执行的原生二进制代码，为保障用户设备与安全密钥隔离安全，**不开放免登录网页端投稿**。所有 `.epapp` 应用请务必通过 **GitHub Pull Request 附完整源码与构建说明** 提交至 `store-apps` 分支。

- 目录 `apps/<slug>/` 内仅包含 `app.epapp`、`manifest.json`、`icon.png` 三个文件（若有可选大容量扩展包，请按 `data_packs` 规范配置外链与 `sha256`）；
- `arm-none-eabi-nm -u` 全部外部符号均存在于最新固件 `epapp_symtab.c`；
- 本地运行 `python3 tools/gen_store_index.py --kind apps --root <store-apps-dir> --check` 零错误通过；
- 向 `store-apps` 分支发起 PR（无需手动编辑 `index.json`）；PR 审核合并后，GitHub Actions 会自动重建 `index.json` 并通过 HMAC-SHA256 Webhook 秒级同步至官方国内高速镜像站（`https://ep.ikarosr.top`）。

---

**下一步阅读**：[AI 编程助手 SDK 指南 →](SDK-AI-Development-Guide.md) · [系统架构文档 →](Developer-Architecture.md)
