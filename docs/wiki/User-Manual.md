# ArkEPass RTOS 完整用户使用手册

本手册补齐设备内置 7 页「快速上手」教程之外的全部进阶操作，涵盖硬件选型、首次烧录、主界面按键锁、USB 多模式、四端客户端用法、A/B OTA 与救砖排障。

---

## 一、硬件兼容矩阵与固件选型

### 1. 支持的主板版本与屏幕驱动

| 主板版本 (`board_rev`) | 典型机型 | 按键与供电特征 | 推荐固件分支 |
| --- | --- | --- | --- |
| `v0.2` / `v0.3` | 早期电子通行证 | 屏 SPI CS=`PE3`，分压按键 | **标准完整版 (Full)** |
| `v0.5` | 中期电子通行证 | 屏 SPI CS=`PE11`，5 键 LRADC | **标准完整版 (Full)** |
| `v0.6` | 主流电子通行证 | 屏 SPI CS=`PE11`，5 键 LRADC，`PE2` 硬件断电 | **标准完整版 (Full)** |
| `B0.1` | 保资 10 寸电子价签（F1C200s + SSD2828 + XR819） | 800×1280 MIPI 桥接、板载 XR819 Wi-Fi、无 TF 卡槽、无物理按键（RNDIS/EPM/Wi-Fi 遥控） | **大屏精简版 (BigScreen Lite)** 优先 |

支持的 7 种屏幕驱动（`screen_type`）：

| 编号 | 名称 | 分辨率 | 说明 |
| --- | --- | --- | --- |
| `0` | `laowu` | 384×640（可见 360×640） | ST7701 24 MHz，v0.6 常用 |
| `1` | `hsd` | 384×640（可见 360×640） | ST7701 24 MHz |
| `2` | `boe` | 384×640（可见 360×640） | ST7701 24 MHz（倒装 Y-flip） |
| `3` | `boe_035` | 720×1280 | 高分屏 60 MHz |
| `4` | `hsd_nv3052` | 720×1280 | 高分屏 40 MHz |
| `5` | `hg4274` | 360×640 | G6 倒装翻转 + Gamma |
| `6` | `lcd10` | 800×1280 | B0.1 SSD2828 MIPI 桥 76 MHz |

### 2. 标准完整版 (Full) vs 大屏精简版 (BigScreen Lite)

- **标准完整版 (`ArkEPass-RTOS-Firmware-Standard-*.zip`)**：保留完整中文字库、PRTS 60 FPS 干员播放、MicroPython v1.24 与全部 12 款云端 `.epapp` 动态应用；**所有电子通行证（`v0.2 ~ v0.6`）一律选此版**。
- **大屏精简版 (`ArkEPass-RTOS-Firmware-Lite-*.zip`)**：裁剪 PRTS 干员播放、MicroPython 与动态加载器以释放最大连续 Non-Cacheable DMA 池，内置「拓竹副屏 (`bambu_panel`)」、「电脑投屏 (`usb_cast`)」与「系统维护 (`system_maintenance`)」，专为 B0.1 10 寸价签的 1080p RTSPS 相机硬解与 60 FPS 桌面投屏优化。

---

## 二、首次烧录三大路径

### 路径 1：8 秒 RAM 辅助 FEL 极速线刷（最推荐，写入板载 SPI-NAND）

1. **进入 FEL 模式**：
   - 全新或救砖：拔出 TF 卡、关闭电源，按住电源拨杆旁的 **FEL 键** 后上电/插线，约 1 秒松开；
   - 原厂 Linux 通行证：在 Windows 工具箱点击 **ADB 免拆机进 FEL**；
   - 已刷本固件：开机按住任意功能键进 Bootloader → 选 **「软件进入全志 FEL 刷机模式」**，或在桌面/网页/Android 客户端点击「进入 FEL 模式」。
2. **绑定驱动（仅首次）**：
   - Windows：在工具箱内启动随附 `Zadig`，勾选 `Options → List All Devices`，为 `USB Device (1F3A:EFE8)` 安装 **WinUSB**；
   - Linux：运行 `sudo ./install-udev.sh` 并重插数据线；
   - Android：通过 OTG 线接入后在系统弹窗授予 USB 权限。
3. **执行刷写**：在桌面工具箱（Windows / Linux）或 Android 端加载 `epass-universal.epu`（可在软件内「更新中心」一键按需下载），勾选「首次全新烧录」或「保留数据升级」，点击开始后约 **8 秒**完成双份 SPL + 512 KiB Bootloader + Slot A 烧录与 50 MHz 全量 CRC32 校验并自动重启。

### 路径 2：TF 卡冷启镜像（免焊免 FEL，插卡即用）

1. 在 Windows 工具箱切换到「TF / SD 卡系统制作」页（仅列出 USB 读卡器防误刷硬盘），直接选择 `epass-sdcard.img` 或固件融合包 `.zip` 写入；也可使用 Rufus / BalenaEtcher / `dd` 整盘写入 52 MiB `epass-sdcard.img`。
2. 插卡上电后，系统会保留前 12 MiB 引导区并在约 2 秒内自动将 FAT32 数据区无损扩容至整张 TF 卡容量。

### 路径 3：独立中文 Bootloader 虚拟 U 盘（`EPASS-BOOT`）

已刷过本固件的设备开机按住任意功能键（**非电源键**）进入独立中文 Bootloader：
- 选择 **USB 虚拟 U 盘刷机 (`EPASS-BOOT`)**，电脑会免驱弹出 10 MiB 虚拟 U 盘；
- 直接将 `epass-universal.epu` 或 `epass-fw.epfw` 拖入盘内，设备自动校验 CRC32、刷入非活动槽并重启。

---

## 三、按键交互与主界面按键锁

### 1. 基础五键操作

| 按键 | 主播放画面 | 菜单 / 列表 | 说明 |
| --- | --- | --- | --- |
| **KEY0（电源键）** | 长按 0.8s 弹出电源操作面板 | 长按 0.8s 弹出电源面板；弹窗打开时短按取消 | 电源面板提供：取消 / 重启设备 / 关闭电源（均自动落盘 DHARA） |
| **KEY1（左 / 上）** | 打开干员列表（锁定时用于呼出提示/长按解锁） | 上移选项 / 左移 | 锁定态下按两步解锁 |
| **KEY2（右 / 下）** | 打开干员列表 | 下移选项 / 右移 | — |
| **KEY3（确认）** | 进入扩列图（主菜单下为确认进入） | 确认 / 切换开关 | — |
| **KEY4（返回）** | 进入主菜单 | 返回上一级 / 退出应用 | — |

### 2. 主界面按键锁（防止揣兜误触）

1. **开启与配置**：进入 `主菜单 → 设置 → 系统设置`，可配置 3 项持久化参数（默认关闭，不影响老用户 OTA 体验）：
   - **主界面按键锁**：`开` / `关`（`key_lock_enabled`）
   - **自动锁定时间**：`10 秒` / `30 秒` / `1 分钟` / `3 分钟` / `5 分钟`（`auto_lock_idx`）
   - **长按解锁时间**：`1 秒` / `2 秒` / `3 秒`（默认）/ `4 秒` / `5 秒`（`unlock_hold_sec`）
2. **解锁流程**：
   - 锁定态在主画面吞掉全部按键（**含电源/关机键**），仅认 `KEY1` 单击呼出 + 再次长按解锁；解锁后的非锁定态下，任意界面的任意按键操作都会重置自动回锁计时；
   - **第一步**：单击 **KEY1**，屏幕底部弹出半透明玻璃提示条（「按键已锁定 · 再次长按 KEY1 解除锁定」，4 秒无操作自动收起）；
   - **第二步**：提示条可见时**再次按住 KEY1 不放**，左侧 72×72 圆环进度条实时推进并显示 `按住不放 X.X / Y.Y 秒`；
   - **解锁完成**：按满设定时长后自动解锁并收起提示条；若中途松手则提示「解锁中断 · 请重新长按 KEY1」（1.5 秒后收起并保持锁定）；
   - **自动回锁**：解锁后超过设定时间无任何按键操作，系统自动回锁并弹出 2 秒「已锁定」提示。

---

## 四、四种 USB 模式详解

在 `主菜单 → 设置 → 连接与设备 → USB 模式` 可实时热切换（默认 **ePass 管理**）：

| 模式 | VID:PID | 特点与适用场景 |
| --- | --- | --- |
| **ePass 管理 (推荐，默认)** | `1D6B:0203` | WinUSB / WebUSB 高速二进制协议（MS OS 1.0 WCID 免驱），基于出厂硬件 UID 派生唯一序列号 `EP-0203-XXXXXXXX`；供 Windows / Linux / Android / WebUSB 客户端进行应用商店、干员库、文件管理、自动校时与免拆机 OTA（兼容 `epm` 协议） |
| **文件传输 (MTP)** | `1D6B:0101` | 电脑识别为便携媒体设备，直接拖放干员素材至 `assets/` 或将 `.epu` 放进 `update/` |
| **Web 网卡 (RNDIS)** | `1D6B:0103` | 模拟 USB 虚拟网卡（支持 DHCP 自动分配 IP，默认 `192.168.7.1`），支持电脑副屏投屏、性能监控、局域网 OTA、实时截屏与设备内置 Web 控制台 |
| **串口终端 (CDC)** | `1D6B:0102` | 虚拟串口 FreeRTOS 命令行调试控制台 |
| **仅充电** | — | 关闭 USB 设备栈，仅供电/充电 |

---

## 五、全平台客户端使用指南

### 1. Windows 桌面工具箱（`ArkEPass-Desktop-Win64-*.zip`）
- 解压后双击 `ArkEPass-Flasher.exe` 即可运行，无需安装 Python 或其他运行库。
- 支持软件一键原地自更新、按需拉取双版固件缓存、12 款云端 `.epapp` 应用商店、1,180 个云端干员素材库、全通路（EPM / RNDIS / Wi-Fi）免 FEL A/B OTA、自动/手动校时、XR819 Wi-Fi 配网、60 FPS 副屏投屏与电脑性能监控。

### 2. Linux 纯 Go 桌面工具箱（`ArkEPass-Desktop-Linux-amd64-*.tar.gz`）
- 纯 Go 免 CGO 编译，无需安装 `libusb`：
  ```bash
  tar -xzf ArkEPass-Desktop-Linux-amd64-*.tar.gz
  cd arkepass-toolbox-*
  sudo ./install-udev.sh   # 首次安装 udev 规则后重插 USB 线
  ./arkepass-toolbox       # 自动在默认浏览器打开本地管理页面
  ```
- 支持无头参数 `./arkepass-toolbox --no-browser`（控制台打印 `WEBUI_URL`）与 `--tab=flash`，原生支持 USB EPM 管理与 USB FEL 极速线刷。

### 3. WebUSB 在线管理页（macOS / Linux / Chromebook / Windows 免安装）
- 使用 Chrome 或 Edge 打开 GitHub Pages 在线管理页（仓库 `web/` 目录自动部署），点击右上角 **「连接 WebUSB 设备」** 选中通行证即可管理：
  - 连接后自动执行 `time set <epoch> <tz_hours>` 校准本机软时钟，亦可随时点击「一键校时」；
  - 支持右上角一键切换 GitHub 加速镜像（直连 / `ghfast.top` / `gh-proxy.com`）；
  - 完整覆盖：总览与四向遥控、12 款云端应用一键安装/卸载、1,180 个干员搜索筛选与纯 JS 解压直推、双盘符文件管理、本地 `.epu` 免拆机 A/B OTA 与交互式 CLI 终端。

### 4. Android 配套端（`ArkEPass-Android-*.apk`）
- 支持 Android 8.0+，复用同一套 Go 核心与移动端自适应 WebUI。
- 通过 USB OTG 线直连通行证（支持 EPM 管理与 OTG FEL 线刷），也可通过局域网 Wi-Fi IP 无线控制；在「关于」页内置 APK 更新下载器（支持镜像加速、SHA-256 校验、本地缓存复用与强制重下）。

---

## 六、A/B OTA、救砖与常见排障 FAQ

1. **OTA 试启与自动回滚如何工作？**
   - 刷写时写入非活动槽（当前跑 A 则写 B，反之亦然），校验整槽回读 CRC32 后设置 `trial_pending=1, tries_left=3` 并重启；
   - 新固件进入画面且存储/显示健康运行满 **3 秒** 后自动确认转正；若连续 3 次启动失败，SPL 自动回滚至已确认旧槽。
2. **如何查看 SPI-NAND Flash 坏块与设备序列号？**
   - 坏块统计：进入 `应用 → 快速上手` 第 6 页（本机实时自检）查看 `Flash 坏块`；
   - 设备唯一序列号：进入 `主菜单 → 设备 → 设备序列号` 或 `系统维护 → 系统与存储总览`，显示与工具箱完全一致的 `EP-0203-XXXXXXXX`。
3. **屏幕颜色红蓝颠倒或无显示怎么办？**
   - 开机按住任意功能键进入 Bootloader → 硬件维护菜单，或进入 `主菜单 → 应用 → 系统维护 → 硬件与屏幕` 实时切换主板版本、屏幕驱动与 `swap_br`；也可通过串口执行 `firstboot rev/screen/swap/preview/confirm`。
4. **Linux / WebUSB 提示权限不足（`EACCES` / `Access denied`）？**
   - Linux 请执行 `sudo ./install-udev.sh` 后重插数据线；Windows 下请确认没有其他进程占用 WinUSB 接口（关闭同时打开的桌面端或网页端标签页）。
