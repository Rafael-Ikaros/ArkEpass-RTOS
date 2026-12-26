# 系统架构文档

本文档面向固件维护者与嵌入式开发者，所有地址、分区、图层与协议定义均严格对应主仓库源码。

- 快速跳至：[1. 运行时内存布局](#1-运行时内存布局) · [2. 启动链与存储分区](#2-启动链与存储分区) · [3. 显示与硬解管线](#3-显示与硬解管线) · [4. USB 与 Wi-Fi 栈](#4-usb-多模式与-xr819-wi-fi) · [5. 双版边界与构建](#5-双固件边界与本地构建)

---

## 1. 运行时内存布局

全志 `suniv`（ARM926EJ-S，ARMv5TEJ 软浮点，默认 CPU 600 MHz / DRAM 204 MHz）在 `arm926_mmu_init()` 中动态探测 DDR1 容量并划分可缓存 RAM 与非缓存 DMA 池（定义于 `arch/arm926/arm926_mem.h`）：

| 目标（总 DDR1） | 可缓存 RAM | Non-Cacheable DMA |
| --- | --- | --- |
| **F1C200s**（64 MiB） | `0x80008000` 起 **36 MiB** | `0x82400000` 起 **28 MiB** |
| **F1C100s**（32 MiB） | `0x80008000` 起 **18 MiB** | `0x81200000` 起 **14 MiB** |
| **Bootloader 构建** | 至 `0x81DFFFFF`（**30 MiB**） | `0x81E00000` 起 **2 MiB** |

关键固定物理地址（`include/epass_fw_header.h`）：
- `0x80003F00`：`EPASS_BOOT_HANDOFF_ADDR`（64 B `EPBH`，位于 MMU L1 页表 `0x80004000` 之下，SPL 写入、FreeRTOS 读取）
- `0x80008000`：`EPASS_FW_LOAD_ADDR`（主固件加载与入口；亦为 RAM 线刷 `.epu` 缓存区）
- `0x80F00000`：`EPASS_RAMFLASH_JOB_ADDR`（64 B `RFJ1` RAM 辅助 FEL 烧录作业描述符）
- `0x81008000`：`EPASS_BL_LOAD_ADDR`（Stage-1.5 独立中文 Bootloader 加载与入口）

---

## 2. 启动链与存储分区

```text
Allwinner BROM
  └─> SPI-NAND Block 0/1 (或 SD Sector 16): 16 KiB eGON.BT0 SPL (50 MHz Dual-RX)
        ├─ 读取 Block 2/3 ping-pong bootctrl (EPBC, 64 B)
        ├─ 热键 / boot_mode / 双槽异常 ──> Stage-1.5 中文 Bootloader (0x81008000)
        └─ 校验加载 Slot A 或 Slot B EPFW v2 ──> 0x80008000 FreeRTOS
              └─ 试启满 3s 且健康 ──> bootctrl_confirm()；失败 3 次自动回滚
```

### 128 MiB SPI-NAND (`W25N01GV`) 分区表

| Block（偏移） | 大小 | 用途 |
| --- | --- | --- |
| `0..1`（`0x000000`） | `256 KiB` | 主 / 冗余 `eGON.BT0` SPL（Block A/B） |
| `2..3`（`0x040000`） | `256 KiB` | Ping-Pong `bootctrl` 元数据（`EPBC`） |
| `4..7`（`0x080000`） | `512 KiB` | Stage-1.5 独立中文 Bootloader |
| `8..71`（`0x100000`） | `8.0 MiB` | 固件槽位 A（单包上限 `7.75 MiB`） |
| `72..135`（`0x900000`） | `8.0 MiB` | 固件槽位 B（单包上限 `7.75 MiB`） |
| `136..1023`（`0x1100000`） | `111 MiB` | Dhara FTL + FatFs 数据盘（`1:/`） |

### TF / SD 卡冷启布局（512 B 扇区）
- Sector `16`（8 KiB）：`eGON.BT0` SPL · Sector `128`（64 KiB）：`EPFW` 主固件
- Sector `20480`（10 MiB）：可选 Bootloader · Sector `24576`（12 MiB）：MBR FAT32 数据区（`0:/`，首次开机自动无损扩容至整张卡）

---

## 3. 显示与硬解管线

### DEBE / DEFE / TCON0 多图层合成（`bsp/suniv/bsp_disp.c`）
- **Layer 0（zpos 0）**：DEFE 前端缩放 + BT.601 CSC，直出 Cedrus VE 解码后的 MB32 Tiled NV12 视频帧，支持 16px 对齐黑边自动检测与裁切。
- **Layer 1（zpos 1）**：PRTS ARGB8888 干员叠加层与过场动画（`port/drm_warpper_rtos.c`）；菜单打开或 Lite 模式下自动让出。
- **Layer 2（zpos 2）**：LVGL 9.6 UI 主平面（`port/ui_host.c` + `port/next_ui/ui_plane_next.c`）。360×640/720×1280 屏走 `DISP_FMT_ARGB8888` 支持毛玻璃叠加；`≥ 640px` 大屏（B0.1 800×1280）切 `DISP_FMT_RGB565` 减半 DDR1 带宽。
- **HWC（硬件光标）**：64×64 1bpp 电量角标，近零 DRAM 带宽开销。

> [!NOTE]
> **DEBE 末行 1px 白线硬件规避（Issue #22）**：F1C100s/F1C200s DEBE 硅片在扫描帧末行（正装 `y=h-1` / 倒装 BOE `y=0`）时，会将行末像素（`x=w-1`）复制到整行。`bsp/suniv/bsp_disp.h` 提供 `bsp_disp_pin_debe_lastline_argb32()`，同时将 `(w-1, 0)` 与 `(w-1, h-1)` 钉为不透明纯黑 `0xFF000000U` 并执行 ARM926 D-Cache MVA Clean，已全面接入 Layer 1、Layer 2 与 `game_platform_rtos.c` ARGB8888 路径（并由 `test_debe_pin_lastline_argb32` 覆盖）。

### Cedrus VE 硬解与 `SDROT`
- `bsp/suniv/bsp_cedrus.c` 驱动 F1C Video Engine，支持 H.264 切片硬解、VE `0x501` 1/2 降采样与 `SDROT` 硬件旋转，支撑 360×640 @ 60 FPS 干员循环、USB 投屏及 B0.1 1080p RTSPS 实时解码。

---

## 4. USB 多模式与 XR819 Wi-Fi

### CherryUSB 多模式切换（`port/usb_service.c`）

各模式采用独立 PID 避免 Windows 驱动缓存冲突，序列号基于 SPI-NAND OTP UID（无 NAND 回退 SD CID）FNV-1a32 派生 `EP-0203-XXXXXXXX`：

| 模式 | VID:PID | 用途 |
| --- | --- | --- |
| `USB_SVC_MODE_EPASS` | `1D6B:0203` | 默认 WinUSB/WebUSB EPM（MS OS 1.0 WCID） |
| `USB_SVC_MODE_MTP` | `1D6B:0101` | 便携媒体设备文件传输 |
| `USB_SVC_MODE_SERIAL` | `1D6B:0102` | CDC 虚拟串口调试 Shell |
| `USB_SVC_MODE_RNDIS` | `1D6B:0103` | 虚拟网卡（DHCP / 内置 Web / 投屏） |
| `USB_SVC_MODE_MSC` | `1D6B:0104` | 大容量存储模式 |

<details>
<summary>查看 EPM 24 字节二进制协议头与全部 Opcode（点击展开）</summary>

Bulk OUT `0x02` / Bulk IN `0x81`，实现于 `port/usb_epm_responder.c`、`tools/flasher_gui/core/epm_proto.go` 与 `web/epm-webusb.js`：

```text
[0..3]   magic = 0x45504153 ("EPAS" LE)
[4..5]   version = 1
[6..7]   msgType
[8..11]  flags = 0
[12..15] reqID
[16..19] payloadLen
[20..23] IEEE CRC32(payload)
```

已实现 Opcode：
- `1` (`HELLO`)、`2` (`STATUS`)、`3` (`ERROR`)、`30` (`DEV_INFO`)
- `10/11/12` (`FILE_PUT_BEGIN/CHUNK/END`，16 KiB 分块)、`13` (`FILE_GET`)、`14` (`FILE_LIST`)、`15` (`FILE_DELETE`)、`16` (`FILE_RENAME`)、`17` (`FILE_MKDIR`)、`18` (`FILE_STAT`)
- `20/21` (`COMMAND_EXEC/RES`，20 字节结果头 + stdout)

</details>

### XR819 SDIO Wi-Fi 与 LwIP
- 位于 `port/wifi/` 与 `port/net_service.c`，提供 5 ms 低抖动 HIF 轮询、`BSS_LOST` 防误杀与 `need_wsm_reset` 硬复位自愈；接入 LwIP 提供 DHCP、内置 HTTP 控制台（`/api/cmd`、`/api/time`、`/api/ota`）、反向网络隧道与无线投屏。

---

## 5. 双固件边界与本地构建

| 特性 | 标准版 (`LITE=OFF`) | 精简版 (`LITE=ON`) |
| --- | --- | --- |
| 内置应用 | `quick_start`、`system_maintenance` | `bambu_panel`、`usb_cast`、`system_maintenance` |
| PRTS / MicroPython | 启用 | 裁剪 |
| `.epapp` 动态应用 | 启用（上限 `32`） | 裁剪 |
| 主界面按键锁 | 启用 | 裁剪（无物理按键） |

```bash
# 1. 宿主单元测试（16 项 ctest）
cmake -S . -B build-host -G Ninja -DEPASS_BUILD_HOST_TESTS=ON
cmake --build build-host -j && ctest --test-dir build-host --output-on-failure

# 2. 双版本 ARM 固件编译
cmake -S . -B build-arm -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake -DEPASS_BIGSCREEN_LITE=OFF
cmake --build build-arm -j

cmake -S . -B build-arm-lite -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake -DEPASS_BIGSCREEN_LITE=ON
cmake --build build-arm-lite -j
```

---

**下一步阅读**：[第三方应用开发 →](Third-Party-App-Guide.md) · [AI 编程助手 SDK 指南 →](SDK-AI-Development-Guide.md)
