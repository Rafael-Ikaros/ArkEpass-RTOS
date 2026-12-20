# ArkEPass FreeRTOS Next 固件烧录指南

本项目同时提供 **SPI-NAND 图形化烧录工具包**、**TF/SD 卡冷启镜像** 与 **免 FEL A/B OTA 通用更新包** 三种发行产物。

---

## 一、Windows 图形化一键烧录（最推荐，免装 Python 与运行库）

解压 `ArkEPass-RTOS-Flash-Toolkit-*.zip` 后，直接双击运行 **`ArkEPass-Flasher.exe`**（工具包已完整内置 `xfel.exe`、`libusb-1.0.dll` 与 `Drivers\zadig-2.9.exe`）：

### 1. 进入 FEL 烧录模式
- **首次刷机 / 救砖**：拔出 TF 卡并关闭电源开关，按住电源拨杆旁的 **FEL 键** 不放，拨动电源开机（或插入数据线），1 秒后松开按键。
- **已刷过本固件（免拆壳）**：开机按住任意键进入 Bootloader（或在系统内选「应用 → 系统维护 → 重启进入 Bootloader」），选择 **「6. 软件进入全志 FEL 刷机模式」** 即可自动跳转。
- **首次安装驱动**：若界面右上角提示未检测到 FEL 设备，直接点击软件内的 **「安装驱动」 / 「启动 Zadig 安装 WinUSB 驱动」**，在 Zadig 菜单勾选 `Options → List All Devices`，选中 `USB Device (1F3A:EFE8)` 后点击 `Install Driver` 绑定 **WinUSB**。

### 2. SPI-NAND 一键极速烧录（~8 秒完成）与批量预配置烧录
1. 打开 **`ArkEPass-Flasher.exe`**，软件会自动加载同目录的 `epass-universal.epu` 并实时探测 FEL 设备与 SPI-NAND 型号。
2. **「SPI-NAND 烧录」标签页**（默认启用 **⚡ 极速 RAM 引擎**，单台约 8 秒完成，亦可点击切换兼容慢速 FEL 模式）：
   - **首次全新烧录（整片擦除整个 Flash）**：整片擦除板载 SPI-NAND（自动跳过出厂坏块），写入双份 SPL（`0x0/0x20000`）+ 512 KiB 独立中文 Bootloader（`0x80000`）+ Slot A（`0x100000`），开机自动进入硬件/屏幕校准向导。
   - **保留数据升级**：仅刷新 SPL A/B、Bootloader 与 Slot A，保留板载 80 MiB 数据区内的干员素材与个人设置。
3. **「批量预配置烧录」标签页**（适合多机刷写 / 跳过首次盲配）：
   - 提前选好主板版本（`v0.2 ~ v0.6`）、屏幕驱动、红蓝反转与首次开机模式（默认 **「直进快速上手」**），支持单台烧录或开启 **「启动批量自动连刷」**——插入一台 FEL 设备约 8 秒自动完成整片擦除、刷写、写入预选配置与 50 MHz 全量 CRC32 校验并重启直进「快速上手」教程，拔下换下一台即可自动继续。

> 如需命令行备用方式：Windows 可运行全中文脚本 `flash-windows.bat`，Linux / macOS 可运行 `./flash-linux.sh`。

### 3. 首次开机向导
1. **Stage 1 · 首次硬件初始化**：屏幕顶部显示红/绿/蓝/白四色方向校准条，可选择主板版本（`v0.2 ~ v0.6`）、屏幕驱动（`laowu` / `hsd` / `boe` / `boe_035` / `hsd_nv3052` / `hg4274`）、即时切换红蓝反转并支持不重启实时点亮测试。如屏幕暂时黑屏或花屏，也可通过 UART0 串口执行 `firstboot rev/screen/swap/preview/confirm` 盲配。
2. **Stage 2 · 新手教程**：确认硬件后自动进入 7 页「快速上手」教程。

---

## 二、TF/SD 卡冷启镜像制作（支持插卡自动扩容至整张卡）

适用对象：希望直接插卡开机体验、测试新固件，或从 TF 卡覆盖启动的用户。

1. **使用内置图形化工具（推荐）**：在 `ArkEPass-Flasher.exe` 中切换到 **「TF / SD 卡系统制作」** 标签页（严格仅列出 USB 读卡器防误刷系统盘），支持直接选择 **`ArkEPass-RTOS-SDCard-*.img.zip`**（免解压直写）或 `epass-sdcard.img`，一键写入并执行 SHA-256 校验。
2. **或使用第三方工具**：解压得到 `epass-sdcard.img`（52 MiB 混合镜像：eGON.BT0 SPL + EPFW v2 + 中文 Bootloader + 40 MiB FAT32 初始区），用 **Rufus** / **BalenaEtcher** / `dd` 整盘写入 TF 卡。
3. 将 TF 卡插入通行证并上电，首次开机将**自动保留前 12 MiB 引导区**，并在约 2 秒内将 FAT32 数据区**自动无损扩容至整张 TF 卡容量**（实测 32 GB 卡自动扩至 29.10 GB，界面按 GB/MB 自动换算显示）。

---

## 三、日常免 FEL A/B 固件更新（OTA）

完成一次 SPI-NAND 烧录后，后续升级 **无需再进 FEL**：

1. 将设备通过 USB（默认 MTP 模式）连接电脑，把最新的 `epass-universal.epu` 复制到设备 `update/` 目录（或 TF 卡 `update/` 目录）。
2. 在通行证上进入 **主菜单 → 应用 → 系统维护 → 固件更新 (A/B 槽)**。
3. 选中更新包并按确认，设备会自动校验 CRC32、写入非活动槽位并全量回读校验后重启试启。
4. 新固件正常进入界面满 **3 秒** 后自动确认生效；若异常无法启动，连续失败 3 次后 SPL 将自动回滚至旧槽，亦可随时在系统维护页一键手动回滚。

---

## 四、独立常驻中文 Bootloader（Stage-1.5 救砖与引导菜单）

刷入完整工具包后，设备内置独立常驻中文 Bootloader（`0x080000`, 512 KiB），即使主系统双槽同时异常仍可救砖：

- **进入方式**：
  1. 开机时按住任意功能键（上/下/确认等功能键，**非电源键**）；
  2. 系统内进入「应用 → 系统维护 → 固件更新 (A/B 槽) → 重启进入 Bootloader」或串口执行 `reboot bootloader`；
  3. 当 Slot A 与 Slot B 均损坏时，SPL 自动拉起 Bootloader。
- **核心功能**：
  - **USB 虚拟 U 盘刷机 (`EPASS-BOOT`)**：选择菜单第 4 项并连接电脑，无需安装任何驱动即可弹出 10 MiB 虚拟 U 盘；直接拖入 `.epu` 或 `.epfw` 文件，设备将自动校验 CRC32、刷入非活动槽并重启。
  - **离线选包刷机**：选择第 5 项直接读取 TF 卡或本机 `update/` 中的 `.epu` 刷机。
  - **软件一键进入 FEL**：选择第 6 项直接软件跳转全志 BROM FEL，无需拆壳按物理 FEL 键。
  - **系统维护子菜单**：支持在 Bootloader 内直接切换主板版本（`v0.2 ~ v0.6`）、屏幕驱动与红蓝通道，修改立即落盘生效。
