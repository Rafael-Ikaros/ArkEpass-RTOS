# ArkEPass RTOS (`ArkEpass-RTOS`)

[![Build ArkEPass FreeRTOS Firmware](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml/badge.svg)](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml)

面向全志 **F1C100s / F1C200s (`suniv`, ARM926EJ-S)** 明日方舟电子通行证与 B0.1 10 寸价签的独立实时操作系统固件，采用 **Bare-metal eGON.BT0 A/B SPL + FreeRTOS 11.3.3 + LVGL 9.6 + Cedrus VE 硬解 + ArkEPass Next UI** 架构，彻底摆脱 Linux 漫长启动与高闪存占用，实现秒级冷启、60 FPS 硬件视频播放、免 FEL A/B 防变砖 OTA 与解耦式 `.epapp` 应用生态。

---

## 核心特性

- **极速秒启 & 动态功耗治理**：自研 16 KiB `eGON.BT0` SPL（SPI0 50 MHz Dual-RX），默认 **CPU 600 MHz / DRAM 204 MHz**，支持 `F1C100s (32 MiB)` / `F1C200s (64 MiB)` 运行时自动探测与内存划分；加载完整固件 + IEEE CRC32 校验仅需约 **648 ms**，内置 `power_gov` 动态调频与空闲降频治理。
- **双固件分支（标准通用版 Full + 大屏精简版 BigScreen Lite）**：
  - **标准通用版（Full）**：面向电子通行证（主板 `v0.2 ~ v0.6` 与 6 种屏幕驱动）及 B0.1 800×1280 大屏，提供完整的 PRTS 干员播放、MicroPython v1.24 与动态 `.epapp` 应用商店。
  - **大屏精简版（BigScreen Lite，`EPASS_BIGSCREEN_LITE=ON`）**：专为 B0.1 10 寸价签、拓竹副屏与 USB 副屏投屏优化，内置 `bambu_panel`、`usb_cast` 与 `system_maintenance`，裁剪 PRTS / MicroPython / 动态应用加载以释放更大连续 Non-Cacheable DMA 池，支撑 1080p RTSPS 实时硬解与三缓冲硬件旋转（~29.7 fps）。
- **独立常驻中文 Bootloader（Stage-1.5）与防变砖 A/B 双槽 OTA**：
  - 位于独立 `512 KiB` 分区（`0x080000`，内置 14/19px 及 800×1280 28/38px 抗锯齿中文字库），支持**零驱动 USB 虚拟 U 盘 (`EPASS-BOOT`) 拖入 `.epu` 刷机**、TF/本机 `update/` 刷机、手动选择 `Slot A / B / SD` 启动、主板版本与屏驱实时热切换，以及**软件一键直跳全志 FEL (`0xFFFF0020`)**。
  - 采用 `SPL A/B` + `bootctrl A/B` + `Bootloader` + `Slot A (8 MiB)` + `Slot B (8 MiB)` 架构；支持屏内或工具箱一键免拆机 OTA 写入非活动槽，3 秒自动确认、3 次试启失败自动回滚。
- **解耦式动态 `.epapp` 应用生态**：
  - 标准版固件仅内置「快速上手」与「系统维护」2 款核心应用，其余 7 款可重定位 `.epapp` 应用（**`bilibili`** 手机风硬解客户端、**`usb_cast`** 60 FPS H.264 副屏投屏、**`pc_monitor`** 横竖屏电脑性能监控、**`bambu_panel`** 拓竹 3D 打印机副屏与 1080p RTSPS 硬解监控、**`video_player`**、**`image_viewer`**、**`ebook_reader`**）按需在线安装、CRC32 增量更新与卸载。
- **一体化 WebView2 桌面工具箱（`ArkEPass-Flasher.exe`）与 Android 配套端**：
  - 纯 Go (`CGO_ENABLED=0`) 单文件桌面工具箱（解耦为桌面壳 + 共享 `core` + `gomobile` 桥接），支持独立轻量版（内置**软件与固件更新中心**、一键自更新、GitHub/国内镜像按需下载缓存双版固件、**云端 `.epapp` 应用商店**与**干员素材库**）及一体化离线工具包；集成 8 秒 RAM 辅助极速烧录、产测批量预配置连刷、零临时文件流式写 TF 卡、ADB 免拆机进 FEL、**USB RNDIS / Wi-Fi 局域网 HTTP / WinUSB EPM 全通路免 FEL A/B OTA**、Wi-Fi 扫描配网、拓竹 `:6000` 相机自动桥接、60 FPS 副屏投屏（含 Windows CCD / MttVDD 虚拟扩展屏）与免 ICS 反向网络隧道。
  - 配套 **Android 端（`ArkEPass-Android-Companion`）**：基于 `gomobile` 复用同一套 Go 核心与 WebUI，支持 Android 8.0+ 设备通过 USB OTG（WinUSB EPM）或局域网 Wi-Fi/RNDIS 管理通行证、安装应用与 OTA 升级。
- **XR819 SDIO Wi-Fi 与多模式 USB**：支持 XR819 SDIO Wi-Fi STA / DHCP / 持久化自动重连与局域网无线控制；USB 支持 **MTP**、**ePass 设备管理器 (WinUSB EPM)**、**RNDIS（内置 `http://192.168.7.1` Web 管理页）** 与 **USB CDC Shell** 实时热切换。

---

## 固件产物与烧录方式

本项目通过根目录 [CHANGELOG.md](CHANGELOG.md) 自动识别最新版本号并发布**正式版 GitHub Release**，每次发布均同时提供 **标准通用版** 与 **大屏精简版（`-Lite-`）** 两套完整产物（详见 [tools/flash_kit/FLASH_GUIDE.md](tools/flash_kit/FLASH_GUIDE.md)）：

| 产物 | 用途 | 烧录 / 更新方式 |
| --- | --- | --- |
| `ArkEPass-Flasher-*.exe` | **独立轻量桌面工具箱（日常推荐）**（单文件，内置软件自更新、云端商店、干员素材库与固件按需下载） | 双击运行，支持自动拉取最新固件、RNDIS/Wi-Fi/EPM 全通路免 FEL OTA 与设备管理 |
| `ArkEPass-Android-Companion-*.apk` | **Android 配套端安装包**（Android 8.0+，复用同一套 Go 核心与 WebUI） | 手机安装后通过 USB OTG 或局域网 Wi-Fi/RNDIS 直连管理通行证 |
| `ArkEPass-RTOS-[Lite-]Flash-Toolkit-*.zip` | **一体化离线工具包（首次刷机推荐）**（含 `ArkEPass-Flasher.exe`、`xfel.exe`、`libusb-1.0.dll`、`Drivers/zadig` 与同级离线 `.epu` / TF 卡 `.img.zip`） | 解压运行 `ArkEPass-Flasher.exe`，支持 8 秒 RAM 极速刷写、TF 卡流式写卡、ADB 进 FEL 与批量产测 |
| `ArkEPass-RTOS-[Lite-]Firmware-Bundle-*.zip` | **纯固件融合包**（单包内含 `epass-universal.epu` + `epass-sdcard.img`） | 在桌面工具箱内点一次「导入固件/融合包」即可同时就绪板载刷写与 TF 卡写卡 |
| `ArkEPass-RTOS-[Lite-]SDCard-*.img.zip` | **TF/SD 卡冷启镜像**（`epass-sdcard.img`，首次启动自动扩容至整卡容量） | 通过工具箱流式写入或 Rufus / BalenaEtcher 写入 TF 卡，插卡即可从 SD0 冷启 |
| `ArkEPass-RTOS-[Lite-]OTA-*.epu` | **免 FEL A/B 通用更新包** | 通过桌面/Android 工具箱（RNDIS / Wi-Fi HTTP / EPM）一键 OTA，或经 MTP 拷入 `update/` 在设备端屏内升级 |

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

### 3. 运行主机单元测试（16 项）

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
├── include/              # EPFW v2 / bootctrl / EPU1 容器协议与多主控抽象头文件
├── port/                 # 存储 VFS、A/B OTA、动态功耗治理、XR819 Wi-Fi、USB 协议栈、Next UI 与动态 .epapp 应用
├── spl/                  # 16 KiB eGON.BT0 二级引导（SD0 + SPI-NAND A/B 试启与自动回滚）
├── tests/                # 16 项主机单元测试（bootctrl、power_gov、OTA 容器、存储、MTP/EPM、视频解复用等）
├── third_party/          # FreeRTOS / LVGL / FreeType / CherryUSB / LwIP / mbedTLS / FatFs / Dhara / MicroPython 等
└── tools/                # 镜像打包、多主控封装、.epapp 链接打包与 Go WebView2 一体化桌面工具箱（flasher_gui/）
```

---

## 致谢与上游参考

本项目参考并适配了以下开源项目与社区成果：
- FreeRTOS Kernel、LVGL、FreeType、CherryUSB、LwIP、mbedTLS、FatFs、Dhara、MicroPython、xboot/xfel
