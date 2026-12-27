# ArkEPass RTOS (`ArkEpass-RTOS`)

[![Build ArkEPass FreeRTOS Firmware](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml/badge.svg)](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml)

面向全志 **F1C100s / F1C200s (`suniv`, ARM926EJ-S)** 明日方舟电子通行证与 B0.1 10 寸价签的独立实时操作系统固件，采用 **Bare-metal eGON.BT0 A/B SPL + FreeRTOS 11.3.3 + LVGL 9.6 + Cedrus VE 硬解 + ArkEPass Next UI** 架构，彻底摆脱 Linux 漫长启动与高闪存占用，实现秒级冷启、60 FPS 硬件视频播放、免 FEL A/B 防变砖 OTA 与解耦式 `.epapp` 应用生态。

---

## 核心特性

- **极速秒启 & 动态功耗治理**：自研 16 KiB `eGON.BT0` SPL（SPI0 50 MHz Dual-RX），默认 **CPU 600 MHz / DRAM 204 MHz**，支持 `F1C100s (32 MiB)` / `F1C200s (64 MiB)` 运行时自动探测与内存划分；加载完整固件 + IEEE CRC32 校验仅需约 **648 ms**，内置 `power_gov` 动态调频与空闲降频治理，支持 Clean / srgnboot BIOS 双开机样式及 `splash.txt` 底部文字叠加与 VE 硬件旋转/降采样加速。
- **双固件分支（标准通用版 Full + 大屏精简版 BigScreen Lite）**：
  - **标准通用版（Full）**：面向电子通行证（主板 `v0.2 ~ v0.6` 与 6 种屏幕驱动）及 B0.1 800×1280 大屏，提供完整的 PRTS 干员播放、MicroPython v1.24 与动态 `.epapp` 应用商店。
  - **大屏精简版（BigScreen Lite，`EPASS_BIGSCREEN_LITE=ON`）**：专为 B0.1 10 寸价签、拓竹副屏与 USB 副屏投屏优化，内置 `bambu_panel`、`usb_cast` 与 `system_maintenance`，裁剪 PRTS / MicroPython / 动态应用加载以释放更大连续 Non-Cacheable DMA 池，支撑 1080p RTSPS 实时硬解与三缓冲硬件旋转（~29.7 fps）。
- **独立常驻中文 Bootloader（Stage-1.5）与防变砖 A/B 双槽 OTA**：
  - 位于独立 `512 KiB` 分区（`0x080000`，内置 14/19px 及 800×1280 28/38px 抗锯齿中文字库），支持**零驱动 USB 虚拟 U 盘 (`EPASS-BOOT`) 拖入 `.epu` 刷机**、TF/本机 `update/` 刷机、手动选择 `Slot A / B / SD` 启动、主板版本与屏驱实时热切换，以及**软件一键直跳全志 FEL (`0xFFFF0020`)**。
  - 采用 `SPL A/B` + `bootctrl A/B` + `Bootloader` + `Slot A (8 MiB)` + `Slot B (8 MiB)` 架构；支持屏内或工具箱一键免拆机 OTA 写入非活动槽，3 秒自动确认、3 次试启失败自动回滚。
- **内置隔离式物理安全密钥（类 YubiKey 5 + 离线硬件账户密码库）**：
  - 标准版固件内置独立「安全密钥」应用（`fido_key`），进入后自动切换为纯双接口 USB HID 复合设备（FIDO2 `CTAPHID` + HID Boot 键盘，零 EPM/CDC/RNDIS/MTP 暴露），并全局硬锁死 `UART0` 串口 CLI 与全部 HTTP 远程接口，退出或 3 分钟无操作自动锁屏时全零擦除 RAM 并恢复原 USB 模式。
  - 完整支持 FIDO2 / Passkey（CTAP2.1 `hmac-secret`、`credProtect`、`CredentialManagement 0x0A/0x41` + `U2F_V2`、RFC 6979 确定性 P-256 签名）、**RFC 9106 Argon2id v1.3**（8 MiB × 3 轮抗 GPU，旧 PBKDF2 库自动无感迁移）、**可选 6~24 位字母+数字+符号增强口令与乱序数字 PIN**、8 次错 PIN 自动销毁 + Base32/CRC16 纸质恢复码、**64 组离线加密账户密码库**（`账号→Tab→密码→回车` 免插件一键自动填表、5 秒防肩窥明文查看、Chrome/Bitwarden CSV & TXT 一次性导入并覆写销毁、跨设备 PIN 加密备份 `passvault.enc`）、8 组 32 位静态高熵密码槽及 TOTP/HOTP 双模验证码。
- **解耦式动态 `.epapp` 应用生态（13 款官方应用 + 选装扩展包 `data_packs` + 社区 SDK）**：
  - 标准版固件内置「快速上手」「系统维护」「安全密钥」3 款核心应用（支持最多 `32` 个动态应用槽位），其余 **13 款**可重定位 `.epapp` 应用全部托管在 `store-apps` 分支（发版 CI 自动同步），新增基于 Cedrus 硬解的 60 FPS 互动桌宠 **`lilith_pet`**（支持 `soft_clock` 5 档作息及「基础核心包 + 13 套主题穿搭」`data_packs` 按需选装），并包含 **`bilibili`**、**`usb_cast`**、**`pc_monitor`**、**`bambu_panel`**、**`video_player`**、**`image_viewer`**、**`ebook_reader`**，以及基于 `epass_game` 60 FPS 双缓冲 SDK 移植的 **`flappy_bird`**、**`game_2048`**、**`snake`**、**`tetris`** 与 **`epniccc`**。
- **四端全平台管理工具 + 干员素材库真分页提速**：
  - **Windows 轻量桌面工具箱（`ArkEPass-Desktop-Win64-*.zip`）**：纯 Go (`CGO_ENABLED=0`) 单文件 WebView2 工具箱，内置更新中心与一键自更新、按需下载缓存双版固件、**云端 13 款应用商店（支持 `data_packs` 选装扩展包）**与 **1,180 个双清晰度干员素材库（`store-operators`，后端 `/api/store/operators/page` 真分页 + 24/48 每页 + 200 ms 搜索防抖 + 6 路并发限流与 24h 缩略图缓存）**、8 秒 RAM 辅助极速烧录、产测批量连刷、TF 卡写卡、ADB 免拆进 FEL、全通路免 FEL A/B OTA、连接自动/手动校时、Wi-Fi 配网、60 FPS 副屏投屏与反向网络隧道。
  - **Linux 纯 Go 免 CGO 桌面工具箱（`ArkEPass-Desktop-Linux-amd64-*.tar.gz`）**：零 CGO / 零 `libusb` 依赖，通过 Linux `usbfs` ioctl 原生支持 **USB EPM 管理与 USB FEL 极速线刷**，随附 `99-arkepass.rules` 与一键安装脚本 `install-udev.sh`。
  - **WebUSB 在线管理页（GitHub Pages，`web/`）**：面向 **macOS / Linux / Chromebook / Windows（Chrome / Edge）** 用户**零安装即开即用**，完整实现 WebUSB EPM 二进制协议，支持连接自动/手动校时、四向虚拟遥控、13 款云端应用商店（含 `data_packs` 选装）、1,180 个干员库（内置纯 JS ZIP 解压直推）、双盘符文件管理、本地 `.epu` 免拆机 A/B OTA 与交互式 CLI 终端。
  - **Android 配套端（EP设备管理器，`ArkEPass-Android-*.apk`）**：基于 `gomobile` 复用同一套 Go 核心与响应式 WebUI，支持 Android 8.0+ 通过 USB OTG（EPM / FEL）或局域网 Wi-Fi/RNDIS 管理通行证、真分页浏览干员库、自动/手动校时及内置 APK 更新下载器。
- **硬件显示优化、主界面按键锁与 XR819 Wi-Fi / 多模式 USB**：
  - 修复 **HG4274 (GC9503)** 9-bit SPI 保持时间 `t_DH` 导致的屏幕噪点与偶发闪烁并新增 `disp pol / drv / g6cmd` 现场调试命令；移植全志 F1C **DEBE 帧末 1px 白线硬件怪癖规避补丁**（`bsp_disp_pin_debe_lastline_argb32`，同时覆盖正装与倒装屏）及**主界面按键锁**（系统设置开关、单击 KEY1 提示、再次长按 KEY1 圆环进度条解锁、中途松手中断与 10s~5m 自动回锁）。
  - 支持 XR819 SDIO Wi-Fi STA / DHCP / 持久化自动重连与局域网无线控制；USB 支持 **ePass 管理 (默认，WinUSB/WebUSB EPM，出厂硬件 UID 派生唯一序列号并在设备端显示)**、**MTP**、**RNDIS（DHCP 自动分配 IP）**、**USB CDC Shell** 以及进入安全密钥时的 **纯双接口 FIDO2 + HID Boot 键盘** 实时热切换。

---

## 文档与 Wiki 导航

本仓库以 `docs/wiki/` 为唯一文档真值源，并已通过 `.github/workflows/sync-wiki.yml` 配置推送 `main` 时**自动同步至 GitHub Wiki**：

| 文档 | 适用对象 | 说明 |
| --- | --- | --- |
| [Wiki 首页与总览](docs/wiki/Home.md) | 全部用户 | 按角色导航矩阵、四大客户端入口与 `store-apps` / `store-operators` 说明 |
| [完整用户使用手册](docs/wiki/User-Manual.md) | 普通用户 | 硬件兼容矩阵、三大烧录路径、主界面按键锁、四种 USB 模式、四端客户端用法与救砖排障 |
| [干员素材制作与投稿指南](docs/wiki/Operator-Assets-Guide.md) | 素材创作者 | `epconfig.json` 与 360p/720p 编码规范、四端导入及 `store-operators` 3 条官方投稿通道 |
| [第三方 `.epapp` 应用开发指南](docs/wiki/Third-Party-App-Guide.md) | 应用开发者 | `.epapp` 重定位原理、`epass_game` 与 LVGL 9.6 双范式、独立编译打包与上架商店 |
| [开发者系统架构文档](docs/wiki/Developer-Architecture.md) | 固件开发者 | 内存布局、SPI-NAND A/B 分区图、DEBE/DEFE/Cedrus 管线与 Issue #22 规避、USB/Wi-Fi 协议栈 |
| [SDK AI 编程助手开发指南](docs/wiki/SDK-AI-Development-Guide.md) | AI 辅助开发 | 一键复制的 System Context、架构红线、345 个真实导出符号速查表与两套可编译单文件模板 |

---

## 固件产物与烧录方式

本项目通过根目录 [CHANGELOG.md](CHANGELOG.md) 自动识别最新版本号并发布**正式版 GitHub Release**，每次发布均同时提供 **标准通用版** 与 **大屏精简版（`-Lite-`）** 两套完整产物（详见 [tools/flash_kit/FLASH_GUIDE.md](tools/flash_kit/FLASH_GUIDE.md)）：

| 产物 | 用途 | 烧录 / 更新方式 |
| --- | --- | --- |
| `ArkEPass-Desktop-Win64-*.zip` | **Windows 轻量桌面版（推荐）**（含 `ArkEPass-Flasher.exe`、`xfel.exe`、`libusb-1.0.dll` 与 `Drivers/zadig`，不含大体积固件） | 解压运行 `ArkEPass-Flasher.exe`，内置软件一键自更新、按需下载双版固件、8 秒 RAM 极速刷写、TF 卡写卡与全通路免 FEL OTA |
| `ArkEPass-Desktop-Linux-amd64-*.tar.gz` | **Linux 轻量桌面版（纯 Go 免 CGO）**（含 `arkepass-toolbox`、`99-arkepass.rules` 与 `install-udev.sh`） | 解压执行 `sudo ./install-udev.sh` 后运行 `./arkepass-toolbox`，原生支持 USB EPM 管理与 USB FEL 极速线刷 |
| WebUSB 在线管理页（GitHub Pages） | **macOS / Linux / Chromebook / Windows 浏览器免安装版**（源码位于 `web/`，Chrome / Edge 直连） | 打开 [在线管理页](https://rafael-ikaros.github.io/ArkEpass-RTOS/)，直连设备执行自动校时、遥控、12 款应用安装、1,180 个干员推送与 `.epu` A/B OTA |
| `ArkEPass-Android-*.apk` | **Android 配套端（EP设备管理器）**（Android 8.0+，复用同一套 Go 核心与 WebUI） | 手机安装后支持 USB OTG（EPM / FEL）/ Wi-Fi / RNDIS 管理通行证、在线拉取 `.epu` 免拆机 OTA 及内置 APK 更新下载器 |
| `ArkEPass-RTOS-Firmware-Standard-*.zip` | **标准完整版固件包**（单包同时含板载 `epass-universal.epu` + TF 卡冷启镜像 `epass-sdcard.img`） | 桌面/Android 客户端可直接在「更新中心 / 升级」页按需拉取，也可下载后在工具箱一键导入 |
| `ArkEPass-RTOS-Firmware-Lite-*.zip` | **大屏精简版固件包（BigScreen Lite）**（同上，专为 B0.1 10 寸价签 / 拓竹副屏与 USB 投屏优化） | 同上，支持工具箱一键导入或免 FEL A/B OTA 升级 |

---

## 本地构建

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
  build-essential cmake ninja-build python3 python3-pil libdrm-dev
```

### 3. 运行主机单元测试（17 项）

```bash
cmake -S . -B build-host -G Ninja -DEPASS_BUILD_HOST_TESTS=ON
cmake --build build-host -j"$(nproc)"
ctest --test-dir build-host --output-on-failure
```

### 4. 交叉编译完整固件与发行包

```bash
# 标准通用版（Full）
cmake -S . -B build-arm -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake \
  -DEPASS_BIGSCREEN_LITE=OFF \
  -DEPASS_FW_TAG="ArkEPass-RTOS-Local"
cmake --build build-arm -j"$(nproc)"

# 可选：大屏精简版（BigScreen Lite）
cmake -S . -B build-arm-lite -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake \
  -DEPASS_BIGSCREEN_LITE=ON \
  -DEPASS_FW_TAG="ArkEPass-Lite-Local"
cmake --build build-arm-lite -j"$(nproc)"

# 可选：打包 Flash 首次烧录工具包 + 融合包 + SD 卡冷启镜像 + OTA .epu
python3 tools/package_release.py \
  --images-dir build-arm/images \
  --tools-dir tools \
  --out-dir dist \
  --version local
```

构建产物位于 `build-arm/images/`（`epass-spl-nand.bin`、`epass-spl.bin`、`epass-fw.epfw`、`epass-universal.epu`、`epass-sdcard.img` 与 `apps/*.epapp`）。

---

## 目录结构

```text
├── android/              # Android 配套端工程（Gradle 9 / USB OTG WinUSB EPM / gomobile WebView 壳）
├── arch/arm926/          # ARM926EJ-S 启动汇编、MMU、FreeRTOS 移植与链接脚本
├── app/                  # RTOS 主入口与 UART0 / USB 维护命令行 Shell
├── assets/               # 内嵌字体子集、图标字体与开机 Logo 资源
├── bootloader/           # 独立 Stage-1.5 中文 Bootloader（含 EPASS-BOOT 救砖与 800×1280 字库）
├── bsp/suniv/            # F1C100s/F1C200s 裸机驱动（CCU/DEBE/DEFE/TCON/Cedrus/SPI-NAND/MMC/MUSB/LRADC/I2C）
├── docs/wiki/            # 官方中文 Wiki 唯一真值源（7 篇专题手册 + SDK AI 开发指南，自动同步至 GitHub Wiki）
├── include/              # EPFW v2 / bootctrl / EPU1 容器协议与多主控抽象头文件
├── port/                 # 存储 VFS、A/B OTA、动态功耗治理、XR819 Wi-Fi、USB 协议栈、Next UI 与动态 .epapp 应用
├── spl/                  # 16 KiB eGON.BT0 二级引导（SD0 + SPI-NAND A/B 试启与自动回滚）
├── tests/                # 17 项主机单元测试（含 FIDO2/Argon2id/PassVault/安全锁、bootctrl、power_gov、OTA 容器、存储等）
├── third_party/          # FreeRTOS / LVGL / FreeType / CherryUSB / LwIP / mbedTLS / FatFs / Dhara / MicroPython 等
├── tools/                # 镜像打包、多主控封装、.epapp 链接打包、Linux udev 规则与 Go 跨平台桌面工具箱（flasher_gui/）
└── web/                  # 零依赖纯静态 WebUSB 在线设备管理台（自动部署至 GitHub Pages）
```

---

## 致谢与上游参考

本项目参考并适配了以下开源项目与社区成果：
- FreeRTOS Kernel、LVGL、FreeType、CherryUSB、LwIP、mbedTLS、FatFs、Dhara、MicroPython、xboot/xfel
