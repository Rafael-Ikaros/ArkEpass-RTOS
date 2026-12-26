# ArkEPass RTOS 开发者系统架构文档

本文档面向固件维护者与嵌入式开发者，所有地址、分区、接口均严格对应主仓库源码实现。

---

## 一、SoC 与运行时内存布局（`arch/arm926/arm926_mem.h`）

全志 `suniv`（ARM926EJ-S，ARMv5TEJ，无硬件 FPU，默认 CPU 600 MHz / DRAM 204 MHz）在 `arm926_mmu_init()` 开启 MMU/Cache 前动态探测片上封装 DDR1 容量并划分可缓存 RAM 与非缓存 DMA 池：

| 运行目标 | 总 DDR1 | 可缓存 RAM（代码 + 堆） | Non-Cacheable DMA 池（视频 / 显示 / USB） |
| --- | --- | --- | --- |
| **F1C200s（标准 / 精简固件）** | `64 MiB` | `0x80008000 .. 0x823FFFFF`（**36 MiB**） | `0x82400000 .. 0x83FFFFFF`（**28 MiB**） |
| **F1C100s（标准 / 精简固件）** | `32 MiB` | `0x80008000 .. 0x811FFFFF`（**18 MiB**） | `0x81200000 .. 0x81FFFFFF`（**14 MiB**） |
| **Stage-1.5 Bootloader 构建** | `32 / 64 MiB` | `.. 0x81DFFFFF`（**30 MiB**） | `0x81E00000 .. 0x81FFFFFF`（**2 MiB**） |

关键固定物理地址：
- `0x80003F00`：`EPASS_BOOT_HANDOFF_ADDR`（64 字节 `epass_boot_handoff_t`，魔数 `EPBH`，位于 MMU L1 页表 `0x80004000` 之下，由 SPL 写入、FreeRTOS 读取）。
- `0x80008000`：`EPASS_FW_LOAD_ADDR`（主固件加载与入口地址，同时复用为 RAM 极速烧录 `EPASS_RAMFLASH_EPU_ADDR`）。
- `0x80F00000`：`EPASS_RAMFLASH_JOB_ADDR`（64 字节 `RFJ1` RAM 辅助 FEL 烧录作业描述符）。
- `0x81008000`：`EPASS_BL_LOAD_ADDR`（Stage-1.5 独立中文 Bootloader 加载与入口地址）。

---

## 二、启动链与存储分区图（`include/epass_fw_header.h`）

### 1. 启动流程

```text
Allwinner BROM
  └─> SPI-NAND Block 0/1 (或 SD Sector 16): 16 KiB eGON.BT0 SPL (SPI0 50 MHz Dual-RX)
        ├─ 读取 Block 2/3 ping-pong bootctrl (EPBC, 64 B)
        ├─ 检测快捷键 / boot_mode / 双槽失效 ──> Stage-1.5 中文 Bootloader (Block 4..7, 0x81008000)
        └─ 校验并加载 Slot A (Block 8..71) 或 Slot B (Block 72..135) EPFW v2 ──> 0x80008000 FreeRTOS
              └─ 试启满 3 秒且显示/存储健康 ──> bootctrl_confirm() 转正；连续 3 次失败自动回滚
```

### 2. 128 MiB SPI-NAND (`W25N01GV`) 分区表（1024 Blocks × 128 KiB）

| Block 范围 | 偏移地址 | 大小 | 用途 |
| --- | --- | --- | --- |
| `0` | `0x000000 .. 0x020000` | `128 KiB` | 主 `eGON.BT0` SPL（Block A） |
| `1` | `0x020000 .. 0x040000` | `128 KiB` | 冗余 `eGON.BT0` SPL（Block B） |
| `2` | `0x040000 .. 0x060000` | `128 KiB` | A/B 引导控制元数据 Bank A（`EPBC`） |
| `3` | `0x060000 .. 0x080000` | `128 KiB` | A/B 引导控制元数据 Bank B（ping-pong） |
| `4 .. 7` | `0x080000 .. 0x100000` | `512 KiB` | Stage-1.5 独立中文 Bootloader（`EPASS-BOOT` 虚拟 U 盘、硬件切换、软件进 FEL） |
| `8 .. 71` | `0x100000 .. 0x900000` | `8.0 MiB` | 固件槽位 A（单包上限 `7.75 MiB`，预留坏块余量） |
| `72 .. 135` | `0x900000 .. 0x1100000` | `8.0 MiB` | 固件槽位 B（单包上限 `7.75 MiB`） |
| `136 .. 1023` | `0x1100000 .. 0x8000000` | `111.0 MiB` | Dhara 磨损均衡 FTL + FatFs 数据卷（`1:/`，存放 `assets/`、`apps/`、`update/`、`epass_cfg_a/b.bin`） |

### 3. TF / SD 卡冷启布局（512 字节扇区）

- Sector `16` (`8 KiB`)：`eGON.BT0` SPL
- Sector `128` (`64 KiB`)：`EPFW` 主固件
- Sector `20480` (`10 MiB`)：可选 Stage-1.5 Bootloader
- Sector `24576` (`12 MiB`)：MBR 分区 1 FAT32 数据区（`0:/`，首次开机自动无损扩容至整张卡）

---

## 三、显示与多媒体子系统

### 1. DEBE / DEFE / TCON0 多图层硬件合成（`bsp/suniv/bsp_disp.c`）

- **Layer 0 (zpos 0)**：DEFE 前端缩放 + BT.601 CSC 转换，直出 Cedrus VE 解码后的 MB32 Tiled NV12 视频帧；支持 `bsp_disp_detect_st12_right_bar()` 与 `bsp_disp_calc_cover_crop()` 自动裁切 16 像素对齐黑边。
- **Layer 1 (zpos 1)**：PRTS ARGB8888 干员信息叠加层与过场动画（`port/drm_warpper_rtos.c`）；菜单打开或大屏精简模式下自动让出。
- **Layer 2 (zpos 2)**：LVGL 9.6 UI 主平面（`port/ui_host.c` + `port/next_ui/ui_plane_next.c`）。标准 360×640/720×1280 屏使用 `DISP_FMT_ARGB8888` 支持半透明玻璃叠加在视频上；`≥ 640px` 宽大屏（B0.1 800×1280）自动切换 `DISP_FMT_RGB565` 减半 DDR1 扫描带宽。
- **HWC（硬件光标）**：64×64 1bpp 电量角标，几乎零 DRAM 带宽开销。

### 2. DEBE 末行 1px 白线硬件怪癖规避（`drm_app_neo` Issue #22）

Allwinner F1C100s/F1C200s DEBE 硅片在扫描每帧最后一根可见行（正装屏为 `y = h - 1`，倒装 BOE 屏为 `y = 0`）时，会将该行末像素（`x = w - 1`）的颜色复制到整行。当叠加层或 UI 将角落绘制为浅色时，会产生贯穿全屏的 1px 白线。

本仓库在 `bsp/suniv/bsp_disp.h` 中提供 `bsp_disp_pin_debe_lastline_argb32(uint32_t *fb, uint32_t w, uint32_t h)`：
- 同时将首行末像素 `fb[w - 1]` 与末行末像素 `fb[(h - 1) * w + (w - 1)]` 钉为不透明纯黑 `0xFF000000U`；
- 在 ARM926 硬件目标上紧随执行两行 D-Cache MVA Clean（`mcr p15, 0, addr, c7, c10, 1`）与写缓冲排空（`mcr p15, 0, zero, c7, c10, 4`）；
- 已全面接入 Layer 1（`port/drm_warpper_rtos.c`）、Layer 2（`port/ui_host.c`、`port/next_ui/ui_plane_next.c`）以及 `epass_game` ARGB8888 提交路径（`port/epass_apps/game_platform_rtos.c`），跳过 RGB565 大屏，并配有主机单元测试 `test_debe_pin_lastline_argb32`。

### 3. Cedrus VE 硬件视频解码与 `SDROT`

`bsp/suniv/bsp_cedrus.c` 驱动 F1C 内置 Video Engine，完成 H.264 切片硬解与 `SDROT` 硬件旋转/降采样，支持 360×640 @ 60 FPS 干员循环播放、USB 投屏以及 B0.1 1080p RTSPS 实时解码。

---

## 四、USB 多模式协议栈与 XR819 Wi-Fi

### 1. CherryUSB 多模式切换（`port/usb_service.c`）

支持运行时无缝切换 5 种模式（各模式使用独立 PID 防止 Windows 驱动缓存冲突）：
- `USB_SVC_MODE_EPASS` (`1D6B:0203`)：MS OS 1.0 WCID（`WINUSB` + GUID `{0D8E9A49-5DB7-4D38-88A0-5A8C5A9A6401}`），序列号基于 SPI-NAND 128 位 OTP UID（无 NAND 时回退 SD CID）FNV-1a32 派生 `EP-0203-XXXXXXXX`。
- `USB_SVC_MODE_MTP` (`1D6B:0101`)、 `USB_SVC_MODE_SERIAL` (`1D6B:0102`)、`USB_SVC_MODE_RNDIS` (`1D6B:0103`)、`USB_SVC_MODE_MSC` (`1D6B:0104`)。

### 2. EPM 二进制协议（`port/usb_epm_responder.c` / `tools/flasher_gui/core/epm_proto.go` / `web/epm-webusb.js`）

Bulk OUT `0x02` / Bulk IN `0x81`，24 字节小端帧头：

```text
[0..3]  magic = 0x45504153 ("EPAS" LE)
[4..5]  version = 1
[6..7]  msgType
[8..11] flags = 0
[12..15] reqID
[16..19] payloadLen
[20..23] IEEE CRC32(payload)
```

已实现全部 Opcode：`1` (`HELLO`)、`2` (`STATUS`)、`3` (`ERROR`)、`10/11/12` (`FILE_PUT_BEGIN/CHUNK/END`，16 KiB 分块)、`13` (`FILE_GET`)、`14` (`FILE_LIST`)、`15` (`FILE_DELETE`)、`16` (`FILE_RENAME`)、`17` (`FILE_MKDIR`)、`18` (`FILE_STAT`)、`20/21` (`COMMAND_EXEC/RES`，20 字节结果头 + stdout)、`30` (`DEV_INFO`)。

### 3. XR819 SDIO Wi-Fi 与 LwIP（`port/wifi/`、`port/net_service.c`）

面向 B0.1 及扩展板提供 XR819 SDIO HIF 驱动、5 ms 低抖动轮询、STA 抗抖动与 `need_wsm_reset` 硬复位自愈，接入 LwIP TCP/IP 栈（DHCP、内置 HTTP 控制台 `/api/cmd`、`/api/time`、`/api/ota`、反向网络隧道与无线投屏）。

---

## 五、双固件边界与构建测试体系

| 维度 | 标准完整版 (`EPASS_BIGSCREEN_LITE=OFF`) | 大屏精简版 (`EPASS_BIGSCREEN_LITE=ON`) |
| --- | --- | --- |
| 内置应用 | `quick_start`、`system_maintenance` | `bambu_panel`、`usb_cast`、`system_maintenance` |
| PRTS 干员播放 | 启用（60 FPS + 叠加层） | 裁剪 |
| MicroPython v1.24 | 启用 | 裁剪 |
| `.epapp` 动态加载器与 12 款应用 | 启用（`EPASS_APP_MAX_DYNAMIC = 32`） | 裁剪 |
| 主界面按键锁 | 启用 | 裁剪（无物理按键） |
| 典型目标 | 电子通行证 `v0.2 ~ v0.6` / G6 | B0.1 10 寸价签 / 拓竹副屏 |

### 本地测试与编译命令

```bash
# 1. 宿主单元测试（16 项 ctest）
cmake -S . -B build-host -G Ninja -DEPASS_BUILD_HOST_TESTS=ON
cmake --build build-host -j && ctest --test-dir build-host --output-on-failure

# 2. 标准版 & 精简版双 ARM 固件编译
cmake -S . -B build-arm -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake -DEPASS_BIGSCREEN_LITE=OFF
cmake --build build-arm -j

cmake -S . -B build-arm-lite -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake -DEPASS_BIGSCREEN_LITE=ON
cmake --build build-arm-lite -j
```
