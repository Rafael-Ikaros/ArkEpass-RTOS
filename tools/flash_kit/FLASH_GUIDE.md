# ArkEPass FreeRTOS Next 固件烧录指南

本项目同时提供 **SPI-NAND Flash 固件（首次烧录工具包）**、**TF/SD 卡冷启镜像** 与 **免 FEL A/B OTA 通用更新包** 三种发行产物。

---

## 一、SPI-NAND Flash 首次烧录（推荐：脱卡运行 + 独立 Bootloader + A/B OTA）

适用对象：板载 W25N01GV / W25N01KV / W25N02KV / MX35LF 系列 SPI-NAND 的 F1C100s / F1C200s 电子通行证（`v0.2 ~ v0.6` 通用）。

### 1. 进入 FEL 烧录模式
1. 拔出 TF 卡并关闭电源开关。
2. 按住电源拨杆旁的 **FEL 键** 不放，拨动电源开机（或插入数据线），1 秒后松开按键。
3. 首次在 Windows 下使用 FEL 时，请先运行 [Zadig](https://zadig.akeo.ie/)，在 `Options -> List All Devices` 中找到 `USB Device(VID_1F3A_PID_EFE8)`，将驱动替换为 **WinUSB**。

### 2. 一键烧录
- **Windows**：解压 `ArkEPass-RTOS-Flash-Toolkit-*.zip`，双击运行 **`flash-windows.bat`**，按提示选择：
  - `[1]` **首次完整烧录（推荐）**：写入双份 SPL（`0x0/0x20000`）+ 独立常驻 Bootloader（`0x80000`）+ Slot A（`0x100000`），清除旧配置并进入首次硬件/屏幕初始化向导。
  - `[2]` **保留数据区升级**：仅刷新 SPL A/B、Bootloader 与 Slot A，保留 `1:/` 现有干员素材与设置。
- **Linux / macOS**：运行 `./flash-linux.sh`（需已安装 `xfel` 与 `python3`）。

> 烧录脚本会自动识别主控芯片 ID（`0x00166300` F1C100s/F1C200s），执行全量 **SHA-256 回读校验**，校验 100% 一致后自动重启。

### 3. 首次开机向导
1. **Stage 1 · 首次硬件初始化**：屏幕顶部显示红/绿/蓝/白四色方向校准条，可选择主板版本（`v0.2 ~ v0.6`）、屏幕驱动（`laowu` / `hsd` / `boe` / `boe_035` / `hsd_nv3052` / `hg4274`）、即时切换红蓝反转并支持不重启实时点亮测试。如屏幕暂时黑屏或花屏，也可通过 UART0 串口执行 `firstboot rev/screen/swap/preview/confirm` 盲配。
2. **Stage 2 · 新手教程**：确认硬件后自动进入 7 页「快速上手」教程。

---

## 二、TF/SD 卡冷启镜像（免 FEL 体验 / 救砖调试）

适用对象：希望直接插卡开机体验、测试新固件，或从 TF 卡覆盖启动的用户。

1. 解压 `ArkEPass-RTOS-SDCard-*.img.zip` 得到 `epass-sdcard.img`（44 MiB 混合镜像：8 KiB eGON.BT0 SPL + Sector 128 EPFW v2 + 32 MiB FAT32 数据区）。
2. 使用 **Rufus** / **BalenaEtcher** / **Win32DiskImager**（Linux 下 `sudo dd if=epass-sdcard.img of=/dev/sdX bs=4M status=progress conv=fsync`）将镜像整盘写入 TF 卡。
3. 将 TF 卡插入通行证并开机（F1C200s BROM 与 SPL 均优先从 SD0 启动）。

---

## 三、日常免 FEL A/B 固件更新（OTA）

完成一次 SPI-NAND 烧录后，后续升级 **无需再进 FEL**：

1. 将设备通过 USB（默认 MTP 模式）连接电脑，把最新的 `epass-universal.epu` 复制到设备 `update/` 目录（或 TF 卡 `update/` 目录）。
2. 在通行证上进入 **主菜单 → 应用 → 系统维护 → 固件更新 (A/B 槽)**。
3. 选中更新包并按确认，设备会自动校验 CRC32、写入非活动槽位并全量回读校验后重启试启。
4. 新固件正常进入界面满 **3 秒** 后自动确认生效；若异常无法启动，连续失败 3 次后 SPL 将自动回滚至旧槽，亦可随时在系统维护页一键手动回滚。

---

## 四、独立常驻 Bootloader（Stage-1.5 救砖与引导菜单）

刷入完整工具包后，设备内置独立常驻 Bootloader（`0x080000`, 512 KiB），即使主系统双槽同时异常仍可救砖：

- **进入方式**：
  1. 开机时按住任意功能键（`KEY1 ~ KEY4`）；
  2. 系统内进入「应用 → 系统维护 → 固件更新 (A/B 槽) → 重启进入 Bootloader」或串口执行 `reboot bootloader`；
  3. 当 Slot A 与 Slot B 均损坏时，SPL 自动拉起 Bootloader。
- **核心功能**：
  - **USB 虚拟 U 盘刷机 (`EPASS-BOOT`)**：选择菜单第 4 项并连接电脑，无需安装任何驱动即可弹出 10 MiB 虚拟 U 盘；直接拖入 `.epu` 或 `.epfw` 文件，设备将自动校验 CRC32、刷入非活动槽并重启。
  - **离线选包刷机**：选择第 5 项直接读取 TF 卡或本机 `update/` 中的 `.epu` 刷机。
  - **手动切换启动槽位**：支持临时从 Slot A、Slot B 或 TF 卡直接引导。
  - **软件一键进入 FEL**：选择第 6 项直接软件跳转全志 BROM FEL，无需拆壳按物理 FEL 键。
