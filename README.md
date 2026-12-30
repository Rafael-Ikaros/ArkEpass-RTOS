# ArkEPass RTOS (`ArkEpass-RTOS`)

[![Build ArkEPass FreeRTOS Firmware](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml/badge.svg)](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml)

面向全志 **F1C100s / F1C200s (`suniv`, ARM926EJ-S)** 明日方舟电子通行证（全面兼容 **「白银」电子通行证** 及社区主流 F1C200s 硬件：`v0.2~v0.6` 主板与老五/HSD/BOE/HG4274 屏，另支持 B0.1 10 寸价签 Lite 版）的独立实时操作系统固件，采用 **Bare-metal eGON.BT0 A/B SPL + FreeRTOS 11.3.3 + LVGL 9.6 + Cedrus VE 硬解 + ArkEPass Next UI** 架构，实现秒级冷启、60 FPS 硬件视频播放、6 套官方定制主题与启动仪式、12 套多二游叠加模板、免 FEL A/B 防变砖 OTA 以及解耦式 `.epapp` 应用生态。

> **官方直连入口（国内高速首选）**：
> - **WebUSB 在线控制台 & 社区投稿**：[https://ep.ikarosr.top](https://ep.ikarosr.top)（海外备选：[GitHub Pages](https://rafael-ikaros.github.io/ArkEpass-RTOS/)）
> - **官方 PRTS 风格 Wiki 文档站**：[https://ep.ikarosr.top/wiki/](https://ep.ikarosr.top/wiki/)（海外备选：[GitHub Wiki](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/wiki)）

---

## 核心特性

- **极速秒启 & 动态功耗治理**：自研 16 KiB `eGON.BT0` SPL（SPI0 50 MHz Dual-RX），默认 **CPU 600 MHz / DRAM 204 MHz**，支持 `F1C100s (32 MiB)` / `F1C200s (64 MiB)` 运行时自动探测；加载完整固件 + IEEE CRC32 校验仅需约 **648 ms**，开机底部默认署名 `Power By Ikaros`（支持 `splash.txt` 自定义）。
- **6 套官方定制主题 + 首次启动仪式**：内置 **`00 莱茵生命`**、**`01 明日方舟 PRTS`**、**`02 明日方舟：终末地`**、**`03 崩坏：星穹铁道`**、**`04 绝区零`**、**`05 原神`** 6 套完整主题（支持 FEL 刷机 `RFJ1 ui_theme` 预选与日常一键推送），各自拥有透明开机 Logo、**FEL 全新刷机后独享的 9.6 秒启动仪式动画**、日常 1.2 秒快速过渡、待机循环及 6 套独立风格的「快速上手」教程。
- **双固件分支与零盲猜屏驱**：
  - **标准通用版（Standard / Full）**：面向手持电子通行证（`v0.2 ~ v0.6`，精简保留 **`laowu` / `hsd` / `boe` / `hg4274`** 4 款真实屏幕并自动匹配红蓝反色），提供完整 6 主题、PRTS 干员播放、MicroPython v1.24 与动态 `.epapp` 应用商店。
  - **大屏精简版（BigScreen Lite，`EPASS_BIGSCREEN_LITE=ON`）**：专为 10 寸 B0.1 价签屏（`lcd10`，自动反色）、拓竹副屏与 USB 副屏投屏优化，释放更大连续 DMA 池支撑 1080p RTSPS 实时硬解。
- **12 套多二游叠加模板 & 异格双字号底对齐排版**：支持明日方舟、终末地、星穹铁道、原神、绝区零、鸣潮、BanG Dream!、蔚蓝档案、魔法少女的魔女审判、弹丸论破 V3、图片叠加等 12 套模板；支持异格干员双字号底对齐（`MAIN|EPITHET` / `MAIN THE EPITHET`）与官方正序条形码（`ARKNIGHTS - <CODE>`）。
- **标准版内置 4 款核心应用 + 13 款云端 `.epapp` 应用**：
  - **4 款内置核心应用**：
    1. **快速上手 (`quick_start`)**：随 6 套官方主题切换风格的新手引导；
    2. **系统维护 (`system_maintenance`)**：硬件/屏驱切换、存储总览、TF 格式化与免拆机 A/B OTA；
    3. **物理安全密钥 (`fido_key`)**：纯双接口 USB HID 隔离模式 + **RFC 9106 Argon2id v1.3** + FIDO2/Passkey + 64 组离线加密密码库 + TOTP/HOTP；
    4. **NFC 卡包 (`nfc_wallet`，预览版)**：面向 **NXP NT3H2111**（TWI0 `0x55`）的 Type-2 NDEF 标签卡包，支持 URI / 名片文本 / Wi-Fi 一碰连、`1:/nfc/cards.json` 自定义及无芯片 **880 B 模拟预览模式**（仅支持 Type-2 NDEF 标签，不支持加密门禁卡/银行卡模拟）。
  - **13 款云端应用（`store-apps`）**：包含 60 FPS 硬解互动桌宠 `lilith_pet`（支持 13 套主题穿搭 `data_packs` 按需选装）、`bambu_panel`、`usb_cast`、`pc_monitor`、`bilibili`、`video_player`、`image_viewer`、`ebook_reader`、`flappy_bird`、`game_2048`、`snake`、`tetris`、`epniccc`；以及 **1,180+ 个云端干员素材库（`store-operators`）**，异常素材日志统一记录于 `1:/log/asset.log`。
- **自建国内双机高速镜像 & 社区在线投稿闭环（`deploy/mirror/`）**：
  - 三端默认直连自建国内高速镜像（`https://ep.ikarosr.top`，不可达时自动静默回退公开加速源 / GitHub），**全库 1,180+ 干员已由 B 机自动转码为 F1C200s 8-bit H.264，彻底告别 HEVC/10-bit 黑屏**；
  - 网页端内置 **社区干员 / 主题一键投稿**（先审后发 + 过审 B 机自动转码并在 5 秒内全网三端商店上架 + 后台异步归档 GitHub），支持凭回执编号随时查询审核进度。
- **统一 PRTS 深色 / 莱茵生命浅色工业风四端管理工具**：
  - **Windows / Linux 桌面工具箱**：采用 **Vue 3 + TypeScript + Vite 单文件**全新重写，PRTS 深色 / 莱茵浅色一键切换，3 步极简刷机向导（含在线拉取 Standard / Lite 固件、自动反色、6 主题 RFJ1 预选、10 寸 B0.1 支持与 TF 写卡）、6 主题推送、带中文名与缩略图的设备文件管理、干员真分页商店及投屏/监控/拓竹伴侣服务。
  - **WebUSB 在线控制台（[https://ep.ikarosr.top](https://ep.ikarosr.top)，`web/`）**：零外链纯静态，默认 PRTS 深色双主题，免选镜像源直走官方国内镜像；支持单设备 **Standard / B0.1 Lite 双变体 A/B OTA 与 8 秒 FEL 线刷**、概览页按需单次截屏（防卡顿）、干员推送居中进度弹窗 + 纯 JS MP4 编码体检、6 主题推送、13 款应用商店、1,180+ 干员库与社区一键投稿。
  - **Android 配套端（EP设备管理器，`ArkEPass-Android-*.apk`）**：精简聚焦日常随身管理（USB OTG EPM / Wi-Fi 连接、干员/应用/文件缩略图、6 套主题与**标准版免拆机 A/B OTA**，移除 Android FEL 与 Lite 固件）。
- **原生 PC 模拟器（`sim/`）**：基于 **SDL2 + FFmpeg + LVGL 9**，支持在电脑上免真机预览 6 套主题、FEL 首次启动仪式、4 款内置应用（含 NFC 卡包模拟预览）与自动化脚本截屏。

---

## 文档与 Wiki 导航

本仓库以 `docs/wiki/` 为唯一文档真值源，推送 `main` 时自动同步至 **官方国内 PRTS 风格文档站（[https://ep.ikarosr.top/wiki/](https://ep.ikarosr.top/wiki/)）** 与海外备选 **GitHub Wiki**：

| 文档 | 适用对象 | 说明 |
| --- | --- | --- |
| [Wiki 首页与总览](docs/wiki/Home.md) | 全部用户 | 3 步新手速通入口、白银硬件兼容说明、客户端选择表与社区投稿总览 |
| [完整用户使用手册](docs/wiki/User-Manual.md) | 普通用户 / 新手 | 选软件与固件速查、白银原厂转刷与 ADB→FEL、3 步刷机、6 主题、安全密钥、NFC 卡包与排障 FAQ |
| [干员素材制作与投稿指南](docs/wiki/Operator-Assets-Guide.md) | 素材创作者 | `epconfig.json`、异格双字号与条形码规范、360p/720p 规格及网页一键投稿 / PR 指南 |
| [第三方 `.epapp` 应用开发指南](docs/wiki/Third-Party-App-Guide.md) | 应用开发者 | `.epapp` 重定位原理、`epass_game` 与 LVGL 9.6 双范式、独立编译打包与源码 PR 上架 |
| [开发者系统架构文档](docs/wiki/Developer-Architecture.md) | 固件开发者 | 内存布局、SPI-NAND A/B 分区、DEBE/DEFE/Cedrus、RFJ1、自建双机镜像与 PRTS 文档站 |
| [SDK AI 编程助手开发指南](docs/wiki/SDK-AI-Development-Guide.md) | AI 辅助开发 | 一键复制 System Context、架构红线、导出符号速查表与单文件模板 |

---

## 固件产物与客户端下载

每次正式发布均在 [GitHub Releases](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/releases) 提供以下产物（国内高速直连优先由自建镜像自动分流，离线烧录说明见 [tools/flash_kit/FLASH_GUIDE.md](tools/flash_kit/FLASH_GUIDE.md)）：

| 产物 | 用途 | 使用方式 |
| --- | --- | --- |
| [WebUSB 在线控制台](https://ep.ikarosr.top) | **全平台浏览器免安装首选（`web/`）** | Chrome / Edge 打开即用（海外备选：[GitHub Pages](https://rafael-ikaros.github.io/ArkEpass-RTOS/)）：PRTS/莱茵双主题、免选镜像源、Standard & B0.1 Lite 双版 8 秒 FEL / OTA、按需单次截屏、社区一键投稿与 1,180+ 干员库 |
| `ArkEPass-Desktop-Win64-*.zip` | **Windows 桌面工具箱（功能最全）** | 解压运行 `ArkEPass-Flasher.exe`，3 步在线拉固件 / FEL 8 秒线刷 / 10 寸 B0.1 / TF 写卡 / 投屏与拓竹伴侣 |
| `ArkEPass-Desktop-Linux-amd64-*.tar.gz` | **Linux 桌面工具箱（纯 Go 免 CGO）** | 执行 `sudo ./install-udev.sh` 后运行 `./arkepass-toolbox`，原生支持 EPM 与 FEL |
| `ArkEPass-Android-*.apk` | **Android 配套端（EP设备管理器）** | Android 8.0+ 随身 OTG EPM / Wi-Fi 管理、6 套主题、干员/应用/文件与标准版免拆机 A/B OTA |
| `ArkEPass-RTOS-Firmware-Standard-*.zip` | **标准完整版固件包（手持通行证）** | 含 `epass-universal.epu` + `epass-sdcard.img`，桌面/网页/手机端均可直接在线拉取 |
| `ArkEPass-RTOS-Firmware-Lite-*.zip` | **大屏精简版固件包（10 寸 B0.1）** | 专为 B0.1 价签、拓竹副屏与 USB 投屏优化，桌面工具箱与 WebUSB 网页端均可直接在线拉取烧录或 OTA |

---

## 本地构建与 PC 模拟器

### 1. 克隆仓库（含子模块）

```bash
git clone --recursive https://github.com/Rafael-Ikaros/ArkEpass-RTOS.git
cd ArkEpass-RTOS
```

### 2. 安装依赖（Ubuntu 24.04 / WSL2）

```bash
sudo apt-get update
sudo apt-get install -y \
  gcc-arm-none-eabi binutils-arm-none-eabi libnewlib-arm-none-eabi \
  build-essential cmake ninja-build python3 python3-pil libdrm-dev \
  libsdl2-dev libavformat-dev libavcodec-dev libswscale-dev libavutil-dev
```

### 3. 运行主机单元测试（18 项）

```bash
cmake -S . -B build-host -G Ninja -DEPASS_BUILD_HOST_TESTS=ON
cmake --build build-host -j"$(nproc)"
ctest --test-dir build-host --output-on-failure
```

### 4. 编译并运行原生 PC 模拟器

```bash
cmake -S . -B build-sim -G Ninja -DEPASS_BUILD_SIMULATOR=ON
cmake --build build-sim -j"$(nproc)"
./build-sim/arkepass-sim
# Windows PowerShell 快捷启动：
# .\tools\run_simulator.ps1
```

### 5. 交叉编译 ARM 双版本固件与桌面前端

```bash
# 标准通用版（Standard）
cmake -S . -B build-arm -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake \
  -DEPASS_BIGSCREEN_LITE=OFF \
  -DEPASS_FW_TAG="ArkEPass-RTOS-Local"
cmake --build build-arm -j"$(nproc)"

# 大屏精简版（BigScreen Lite）
cmake -S . -B build-arm-lite -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake \
  -DEPASS_BIGSCREEN_LITE=ON \
  -DEPASS_FW_TAG="ArkEPass-Lite-Local"
cmake --build build-arm-lite -j"$(nproc)"

# 桌面工具箱 Vue 3 单文件前端 + Go 后端测试
cd tools/flasher_gui/frontend && npm ci && npm run build
cd .. && go test ./...
```

---

## 目录结构

```text
├── android/              # Android 配套端工程（Gradle / USB OTG EPM / gomobile WebView 壳）
├── arch/arm926/          # ARM926EJ-S 启动汇编、MMU、FreeRTOS 移植与链接脚本
├── app/                  # RTOS 主入口与 UART0 / USB 维护命令行 Shell
├── assets/               # 内嵌字体子集、图标字体、6 套官方主题包与开机 Logo 资源
├── bootloader/           # 独立 Stage-1.5 中文 Bootloader（含 EPASS-BOOT 救砖与 800×1280 字库）
├── bsp/suniv/            # F1C100s/F1C200s 裸机驱动（CCU/DEBE/DEFE/TCON/Cedrus/SPI-NAND/MMC/MUSB/LRADC/I2C）
├── deploy/mirror/        # 自建双机高速镜像与售后/投稿审核后台（Server A Hub + Server B Asset/HEVC 转码）
├── docs/wiki/            # 官方中文 Wiki 唯一真值源（自动同步至 GitHub Wiki 与 ep.ikarosr.top/wiki/）
├── include/              # EPFW v2 / bootctrl / EPU1 / RFJ1 容器协议与多主控抽象头文件
├── port/                 # 存储 VFS、A/B OTA、动态功耗治理、XR819 Wi-Fi、USB 协议栈、Next UI、FIDO 与 NFC 卡包
├── sim/                  # 原生 PC 模拟器（SDL2 + FFmpeg + LVGL 9，支持自动化脚本与截屏）
├── spl/                  # 16 KiB eGON.BT0 二级引导（SD0 + SPI-NAND A/B 试启与自动回滚）
├── tests/                # 19 项主机单元测试（含 FIDO2/Argon2id/PassVault、NT3H2111 NDEF、bootctrl、OTA 等）
├── third_party/          # FreeRTOS / LVGL / FreeType / CherryUSB / LwIP / mbedTLS / FatFs / Dhara / MicroPython 等
├── tools/                # 镜像打包、.epapp 打包、Web Wiki 构建脚本与 Vue 3 + Go 跨平台工具箱（flasher_gui/）
└── web/                  # 零外链纯静态 WebUSB 在线控制台 + PRTS 风格 Wiki（web/wiki/，支持 Webhook 秒级热更新）
```

---

## 致谢与上游参考

本项目参考并适配了以下开源项目与社区成果：
- FreeRTOS Kernel、LVGL、FreeType、CherryUSB、LwIP、mbedTLS、FatFs、Dhara、MicroPython、xboot/xfel
