# 更新日志 (Changelog)

本项目遵循语义化版本号规则，从 **`1.0.0`** 起依次递增发布。GitHub Actions 会自动识别本文件顶部最新版本号与对应日志内容并发布正式版 GitHub Release。

## [1.0.0] - 2026-12-20

### 新增特性
- **独立常驻 Bootloader（Stage-1.5，类 Hekate / Fastboot）**：新增独立 512 KiB SPI-NAND Bootloader 分区（`Blocks 4..7`, `0x080000`），支持开机按住任意功能键 / RTOS 系统维护菜单「重启进入 Bootloader」/ 双槽异常自动救砖三重触发（日常开机无按键仍保持 ~612 ms 秒启）。内置 Sable Ops 矢量交互菜单，支持手动启动 `Slot A` / `Slot B` / `TF 卡`、**零驱动 USB 虚拟 U 盘救砖刷机 (`EPASS-BOOT`，拖入 `.epu`/`.epfw` 自动校验刷写并重启)**、离线扫描 `update/` 刷机、**软件一键直跳全志 BROM FEL (`0xFFFF0020`) 免拆壳**、以及屏驱/红蓝反转热切换与数据区重置工具。
- **裸机 SPL + FreeRTOS 11.3.3 实时内核**：面向全志 F1C100s / F1C200s (`suniv`, ARM926EJ-S) 重构的独立实时固件，默认 **CPU 600 MHz / DRAM 204 MHz / AHB 200 MHz**（对齐原版 Buildroot），20 KiB `eGON.BT0` SPL（SPI0 50 MHz Dual-RX）约 612 ms 完成 5.2 MiB 固件加载与 IEEE CRC32 校验。
- **防变砖 A/B 双槽 OTA 升级**：采用 `SPL A/B` + `bootctrl A/B` 乒乓区 + `Bootloader (512 KiB)` + `Slot A (8 MiB)` + `Slot B (8 MiB)` + `DHARA/FatFs (80 MiB)` 分区布局；支持通过 MTP 或 TF 卡放入 `.epu` 通用更新包，在「应用 → 系统维护 → 固件更新 (A/B 槽)」屏内进度条升级，正常运行 3 秒自动确认、异常 3 次自动回滚，并支持一键手动切回旧槽。
- **通用固件与首次硬件初始化向导**：单份通用固件支持主板 `v0.2 ~ v0.6` 与全部 6 种屏幕驱动（`laowu` / `hsd` / `boe` / `boe_035` / `hsd_nv3052` / `hg4274`）；首次烧录自动进入纯矢量四色校准向导（支持红蓝反转即时生效、不重启实时点亮测试与串口盲配），确认后无缝衔接 7 页「快速上手」新手教程。
- **ArkEPass Next 完整交互界面**：32-bit `ARGB8888` DEBE Layer 2 透明玻璃态面板叠加在 60 FPS Cedrus H.264 硬件解码实时视频之上；支持 `Sable Ops` / `孤星 Lone Trail` 双主题、Next 动态叠加层、v2 干员配置解析、左上角常驻电量与软时钟，以及 5 款精选原生应用与嵌入式 MicroPython v1.24。
- **多模式 USB 与首次烧录工具包**：支持 MTP、ePass 设备管理器 (WinUSB)、RNDIS（内置 `http://192.168.7.1` Web 管理页）与 USB CDC 维护终端热切换；自动构建并发布 **SPI-NAND 首次烧录工具包（含 `xfel.exe` 与一键脚本）**、**TF/SD 卡冷启镜像** 与 **免 FEL A/B OTA `.epu` 包**。
- **多主控容器与识别框架**：支持 `EPFW v2` `soc_id` 校验、运行时 `F1C100s (32 MiB)` / `F1C200s (64 MiB)` 自动识别、`EPU1` 多架构通用封装容器与 `flash_universal.py` 自动芯片探测。

### 修复与稳定性
- 将 SPI-NAND 探针时钟由 `25 MHz (SDM=0)` 边缘采样修正为 `20 MHz (SDM=1)` 上升沿采样并增加 3 次探针重试与块保护自动解锁，根除热启偶发 `NAND=0` 问题。
- 修复前台应用与首次硬件向导运行期间后台无素材告警抢占画面的问题，并确保 Layer 2 独占显示。
