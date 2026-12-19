# ArkEPass FreeRTOS Next (`ArkEpass-RTOS`)

[![Build ArkEPass FreeRTOS Firmware](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml/badge.svg)](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/actions/workflows/build-firmware.yml)

面向全志 **F1C100s / F1C200s (`suniv`, ARM926EJ-S)** 明日方舟电子通行证的独立实时操作系统固件，采用 **Bare-metal eGON.BT0 A/B SPL + FreeRTOS 11.3.3 + LVGL 9.6 + Cedrus VE 硬解 + ArkEPass Next UI** 架构，彻底摆脱 Linux 漫长启动与高闪存占用，实现秒级冷启、60 FPS 硬件视频播放与免 FEL A/B 防变砖 OTA。

---

## 核心特性

- **极速秒启 & 高主频**：自研 16 KiB `eGON.BT0` SPL（SPI0 50 MHz Dual-RX），默认 **CPU 600 MHz / DRAM 204 MHz**（对齐原版 Buildroot），加载 5.2 MiB 完整固件 + IEEE CRC32 校验仅需约 **648 ms**；81 MiB 可用 SPI-NAND 数据区（DHARA FTL + FatFs）。
- **独立常驻 Bootloader（Stage-1.5，类 Hekate / Fastboot）**：位于独立 `512 KiB` 分区（`0x080000`），开机按住任意键、系统菜单「重启进入 Bootloader」或双槽异常自动进入；支持**零驱动 USB 虚拟 U 盘 (`EPASS-BOOT`) 拖入 `.epu` 刷机**、TF/本机 `update/` 刷机、手动选择 `Slot A / B / SD` 启动，以及**软件一键直跳全志 FEL (`0xFFFF0020`)**（免拆壳按物理键）。
- **防变砖 A/B 双槽 OTA**：`SPL A/B` + `bootctrl A/B` + `Bootloader (512 KiB)` + `Slot A (8 MiB)` + `Slot B (8 MiB)` 架构；支持通过 MTP / TF 卡放置 `.epu` 通用包，在「应用 → 系统维护 → 固件更新 (A/B 槽)」屏内实时升级；3 秒自动确认，3 次试启失败自动回滚，并支持一键手动切回旧槽。
- **通用固件与首次硬件选择向导**：单份通用固件适配主板 `v0.2 ~ v0.6` 与 6 种屏幕驱动（`laowu` / `hsd` / `boe` / `boe_035` / `hsd_nv3052` / `hg4274`）。首次烧录自动进入纯矢量硬件初始化向导（四色红/绿/蓝/白方向校准条、即时红蓝反转、不重启点亮测试、串口盲配），随后无缝衔接 7 页「快速上手」教程。
- **ArkEPass Next 完整交互体验**：32-bit `ARGB8888` DEBE Layer 2 透明玻璃面板浮于 60 FPS Cedrus H.264 硬解实时视频之上，内置 `Sable Ops` / `孤星 Lone Trail` 双主题、Next 动态叠加层、左上角常驻电量与软时钟、以及 5 款原生应用（快速上手、系统维护、视频播放器、图片查看器、电子书阅读器）+ 嵌入式 MicroPython v1.24。
- **多模式 USB 与生态兼容**：支持 **MTP**、**ePass 设备管理器 (WinUSB)**、**RNDIS（内置 `http://192.168.7.1` Web 管理页）** 与 **USB CDC Shell** 实时热切换。
- **多主控通用容器 (`EPU1`)**：内置 `EPFW v2` `soc_id` 校验、`F1C100s/F1C200s` 运行时主控与 DRAM 探测，以及面向未来 D1s (RISC-V) 扩展的多架构封装工具链（`tools/pack_universal.py`、`tools/flash_universal.py`）。

---

## 固件产物与烧录方式

本项目通过根目录 [CHANGELOG.md](CHANGELOG.md) 自动识别版本号（从 `1.0.0` 起依次递增）并发布**正式版 GitHub Release**，每次发布均包含以下三类固件（详见 [tools/flash_kit/FLASH_GUIDE.md](tools/flash_kit/FLASH_GUIDE.md)）：

| 产物 | 用途 | 烧录 / 更新方式 |
| --- | --- | --- |
| `ArkEPass-RTOS-Flash-Toolkit-*.zip` | **SPI-NAND Flash 首次烧录工具包**（含 `epass-universal.epu`、`epass-spl-nand.bin`、`epass-fw.epfw`、`flash-windows.bat`、`flash-linux.sh`、`xfel.exe`） | 进 FEL 模式，运行 `flash-windows.bat` 或 `./flash-linux.sh`，自动完成写入与 SHA-256 回读校验 |
| `ArkEPass-RTOS-SDCard-*.img.zip` | **TF/SD 卡冷启镜像**（`epass-sdcard.img`，44 MiB 混合冷启镜像） | 使用 Rufus / BalenaEtcher 写入 TF 卡，插卡即可从 SD0 启动 |
| `ArkEPass-RTOS-OTA-*.epu` | **免 FEL A/B 通用更新包** | 经 MTP 拷入 `update/`，在设备端「应用 → 系统维护 → 固件更新 (A/B 槽)」一键写入非活动槽 |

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

### 3. 运行主机单元测试（14 项）

```bash
cmake -S . -B build-host -G Ninja -DEPASS_BUILD_HOST_TESTS=ON
cmake --build build-host -j"$(nproc)"
ctest --test-dir build-host --output-on-failure
```

### 4. 交叉编译完整固件与发行包

```bash
cmake -S . -B build-arm -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake \
  -DEPASS_FW_TAG="ArkEPass-Next-Local"
cmake --build build-arm -j"$(nproc)"

# 可选：打包 Flash 首次烧录工具包 + SD 卡冷启镜像 + OTA .epu
python3 tools/package_release.py \
  --images-dir build-arm/images \
  --tools-dir tools \
  --out-dir dist \
  --version local
```

构建产物位于 `build-arm/images/`（`epass-spl-nand.bin`、`epass-spl.bin`、`epass-fw.epfw`、`epass-universal.epu`、`epass-sdcard.img`）。

---

## 目录结构

```text
├── arch/arm926/          # ARM926EJ-S 启动汇编、MMU、FreeRTOS 移植与链接脚本
├── app/                  # RTOS 主入口与 UART0 / USB 维护命令行 Shell
├── assets/               # 内嵌字体子集、图标字体与开机 Logo 资源
├── bsp/suniv/            # F1C100s/F1C200s 裸机驱动（CCU/DEBE/TCON/Cedrus/SPI-NAND/MMC/MUSB/LRADC/I2C）
├── include/              # EPFW v2 / bootctrl / EPU1 容器协议与多主控抽象头文件
├── port/                 # 存储 VFS、A/B OTA 引擎、USB 协议栈、Next UI 适配与 5 款原生应用
├── spl/                  # 16 KiB eGON.BT0 二级引导（SD0 + SPI-NAND A/B 试启与自动回滚）
├── tests/                # 14 项主机单元测试（bootctrl、OTA 容器、存储、MTP/EPM、视频解复用等）
├── third_party/          # FreeRTOS / LVGL / FreeType / CherryUSB / LwIP / FatFs / Dhara 等第三方依赖
└── tools/                # 镜像打包、多主控封装、FEL 烧录与 Flash Toolkit 脚本
```

---

## 致谢与上游参考

本项目参考并适配了以下开源项目与社区成果：
- [rhodesepass/buildroot](https://github.com/rhodesepass/buildroot)、[rhodesepass/buildroot-next](https://github.com/rhodesepass/buildroot-next)、[rhodesepass/epass-applications](https://github.com/rhodesepass/epass-applications)
- FreeRTOS Kernel、LVGL、FreeType、CherryUSB、LwIP、FatFs、Dhara、MicroPython、xboot/xfel
