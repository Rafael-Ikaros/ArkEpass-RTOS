# 系统架构文档

本文档面向固件维护者与嵌入式开发者，所有地址、分区、图层与协议定义均严格对应主仓库源码。

- 快速跳至：[1. 运行时内存布局](#1-运行时内存布局) · [2. 启动链与存储分区](#2-启动链与存储分区) · [3. 显示与硬解管线](#3-显示与硬解管线) · [4. USB 与 Wi-Fi 栈](#4-usb-多模式与-xr819-wi-fi) · [5. 双版边界与构建](#5-双固件边界pc-模拟器与本地构建) · [6. 双机高速镜像与文档站](#6-自建双机高速镜像与-prts-官方文档站)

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
- `0x80F00000`：`EPASS_RAMFLASH_JOB_ADDR`（64 B `RFJ1` RAM 辅助 FEL 烧录作业描述符；字节偏移 `[24..29]` 依次为 `board_rev`、`screen_type`、`swap_br`、`boot_mode`、`brightness`、`ui_theme`（`0..5` 对应 6 套官方主题，`0xFF` 保持默认），末尾 `[60..63]` 为 IEEE CRC32）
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

### Cedrus VE 硬解、`SDROT` 与精简屏驱
- `bsp/suniv/bsp_cedrus.c` 驱动 F1C Video Engine，支持 H.264 切片硬解、VE `0x501` 1/2 降采样与 `SDROT` 硬件旋转，支撑 360×640 @ 60 FPS 干员循环、USB 投屏及 B0.1 1080p RTSPS 实时解码。
- 已清理废弃屏驱，当前仅保留手持 4 款（`0=laowu`、`1=hsd`、`2=boe`、`5=hg4274`）与 10 寸 B0.1（`6=lcd10`），由 `DefaultSwapBRForScreen()` 自动确定 `swap_br`（`laowu`/`lcd10` 为 `1`，其余为 `0`）。
- TWI0 裸机驱动（`bsp/suniv/bsp_i2c.{h,c}`，PD0 SCK / PD12 SDA）新增联合写后重发起始读接口 `bsp_i2c0_write_read()`，支持 `NT3H2111`（`0x55`）Block 0 探测与 16 B 分页回读校验；NDEF 编解码器与预览应用位于 `port/epass_apps/nt3h_ndef.{h,c}` 及 `nfc_wallet_rtos.c`。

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
| `USB_SVC_MODE_FIDO` | `1D6B:0204` | 物理安全密钥纯双接口复合 HID（Interface 0 `CTAPHID` `0x81/0x01` + Interface 1 Boot Keyboard `0x82`，零 EPM/CDC/RNDIS/MTP 暴露） |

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
- 位于 `port/wifi/` 与 `port/net_service.c`，提供 5 ms 低抖动 HIF 轮询、`BSS_LOST` 防误杀与 `need_wsm_reset` 硬复位自愈；接入 LwIP 提供 DHCP、内置 HTTP 控制台（`/api/cmd`、`/api/time`、`/api/ota`）、反向网络隧道与无线投屏（当 `fido_security_lock_is_active()` 为真时，HTTP 入口统一返回 `403 Forbidden`）。

### 隔离式物理安全密钥子系统（`port/fido/`）
- **`fido_cbor.{h,c}`**：零动态内存 CBOR 编解码器，供 CTAP2 / CTAP2.1 报文收发使用。
- **`fido_argon2.{h,c}`**：纯 C 零外部依赖 **RFC 7693 BLAKE2b + RFC 9106 Argon2id v1.3** 引擎；工作矩阵与 7 个临时块通过单次 `malloc` 分配（调用栈 `< 512 B`），退出前无条件 `mbedtls_platform_zeroize` 后释放；通过 RFC 9106 §5.3 官方测试向量。
- **`fido_vault.{h,c}`**：零信任加密主保险库（`1:/fido/vault.bin`，`EPFK` v3，76 B 头部含 `FIDO_VAULT_FLAG_KDF_ARGON2ID` / `FIDO_VAULT_FLAG_PASSPHRASE` 与内存 MiB 编码，受 AES-256-GCM AAD 保护）；支持 8 MiB × 3 轮自适应降级 4 MiB × 4 轮、旧版 PBKDF2 v1/v2 解锁自动无感升级 v3、8 次错口令自毁、Base32+CRC16 纸质恢复码、HKDF-SHA256 + RFC 6979 确定性 P-256 签名、`hmac-secret` 派生、16 条常驻 Passkey、16 条 TOTP/HOTP、8 组静态高熵密码槽，以及全局强符号安全锁 `fido_security_lock_set/is_active()`（同步封锁 `app/cli_shell.c`、`port/net_service.c` 与远程按键注入）。
- **`fido_passvault.{h,c}`**：独立 64 组离线账户密码库（`1:/fido/passvault.bin`，`EPPW` v1，本地密钥由主库 `master_seed` + 16B UID 经 HKDF 派生）；支持管道 TXT 与 Chrome/Edge/Bitwarden CSV 批量解析，以及不绑本机 UID 的跨设备 Argon2id 加密备份 `passvault.enc`（`EPPB` v2，向后兼容读取 v1 PBKDF2 备份）。
- **`fido_ctap.{h,c}`**：CTAPHID 分帧重组、`KEEPALIVE(UPNEEDED)` 保活、CTAP2.1（`GetInfo`、`ClientPIN`、`MakeCredential`、`GetAssertion`、`GetNextAssertion`、`hmac-secret`、`credProtect`、`CredentialManagement 0x0A/0x41`、`Reset`、`Selection`）与 `U2F_V2` 完整状态机。

### 跨平台工具箱前端、云端商店扩展包与分页接口（`tools/flasher_gui/`）
- **Vue 3 + TypeScript + Vite 单文件前端（`tools/flasher_gui/frontend/`）**：通过 `vite-plugin-singlefile` 编译为单一零外链静态文件 `tools/flasher_gui/core/webui/index.html` 供 Go `//go:embed` 嵌入，统一服务 Windows / Linux 桌面端与 Android WebView（`?mobile=1` 与后端 `mobile_mode` 自动分流）；新增 `/api/themes/{list,install,apply}` 6 主题管理、`/api/files/thumb` 64 项 LRU 缩略图缓存及 `EPMFileEntry` 中文元数据丰富化。
- **`store-apps` `data_packs` 架构**：`index.json` 中每个应用条目支持可选 `data_packs` 数组（区分默认必装基础包与按需勾选扩展包，如 `lilith_pet` 的 13 套主题穿搭），客户端按依赖递归下载、校验 SHA-256 并向用户提示目标存储盘空间。
- **干员素材库真分页与限流**：`cloud_store.go` 提供 `SnapshotLite`（移除 `/api/state` 心跳中的全量 1,180 条干员数组，改为 `operators_rev` / `installed_ops_sig` 修订号驱动）、`QueryOperatorsPage` 与 6 路预览图并发信号量 + 同 ID 单飞去重；`webui_server.go` 暴露 `GET /api/store/operators/page?kind=&faction=&q=&page=&page_size=` 并将预览图缓存头设为 `Cache-Control: public, max-age=86400`。

---

## 5. 双固件边界、PC 模拟器与本地构建

| 特性 | 标准版 (`LITE=OFF`) | 精简版 (`LITE=ON`) |
| --- | --- | --- |
| 内置应用 | `quick_start`、`system_maintenance`、`fido_key`、`nfc_wallet`（4 款） | `bambu_panel`、`usb_cast`、`system_maintenance`（3 款） |
| PRTS / MicroPython | 启用 | 裁剪 |
| `.epapp` 动态应用 | 启用（上限 `32`） | 裁剪 |
| 主界面按键锁 | 启用 | 裁剪（无物理按键） |

```bash
# 1. 宿主单元测试（19 项 ctest，含 test_fido_key、test_nt3h_ndef 与条形码/文字旋转回归）
cmake -S . -B build-host -G Ninja -DEPASS_BUILD_HOST_TESTS=ON
cmake --build build-host -j && ctest --test-dir build-host --output-on-failure

# 2. 原生 PC 模拟器（sim/，SDL2 + FFmpeg + LVGL 9，支持 --script 自动化截屏）
cmake -S . -B build-sim -G Ninja -DEPASS_BUILD_SIMULATOR=ON
cmake --build build-sim -j && ./build-sim/arkepass-sim

# 3. 双版本 ARM 固件编译
cmake -S . -B build-arm -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake -DEPASS_BIGSCREEN_LITE=OFF
cmake --build build-arm -j

cmake -S . -B build-arm-lite -G Ninja -DCMAKE_TOOLCHAIN_FILE=toolchain-arm-suniv.cmake -DEPASS_BIGSCREEN_LITE=ON
cmake --build build-arm-lite -j
```

---

## 6. 自建双机高速镜像与 PRTS 官方文档站

为解决国内用户直连 GitHub 慢与社区干员包偶含 HEVC/10-bit 视频黑屏的问题，仓库 `deploy/mirror/` 提供零 CGO 独立 Go Module 与 Docker Compose（含 1Panel 零端口冲突编排）：

- **Server A（`arkepass-hub`，公网枢纽 `https://ep.ikarosr.top`）**：
  - **`fwsync`**：保留最新 2 个正式固件版本，本地解压合集 `.zip` 中的单文件并计算 `SHA-256`，对外提供 `schema=1` 的 `/api/v1/update-manifest.json` 与 `/api/v1/releases.json`；
  - **`storesync`**：同步三商店轻索引与缩略图，重写大文件下载 URL 指向 Server B，内置 60 秒 TTL 轻量拉取 B 机 `/internal/asset-overrides.json` 实时更新转码后的 `sha256`/`size`，并按 `id` 去重合并已过审社区干员/主题；
  - **`webhook` + `websync`**：验证 HMAC-SHA256 签名与 ±300s 防重放，`event=web` 事件 5 秒防抖后增量热同步 `main` 分支 `web/` 至 `/data/web/current`（零中断托管控制台与 `/wiki/`）；
  - **`submissions` + `admin`**：共享 `<DataDir>/devices.db`（SQLite WAL），支持公开投稿（IP 限流、口令、Cloudflare Turnstile、对齐 `gen_store_index.py` 的 ZIP 体检）、`/admin` 审核台（通过即推送 B 机并秒级合并索引、后台异步归档回 GitHub Release 与 `store-*` 分支）以及 EPM 售后设备登记。
- **Server B（`arkepass-asset-node`，大文件存储与转码节点）**：
  - 并发增量落盘三商店大文件（支持 `Range` 断点续传与冷启动 302 兜底），自动清理孤儿文件并保护 `community_manifest.json` 中已过审社区资产；
  - 内置纯 Go MP4 Box 探测（`InspectMP4Bytes`）+ `ffmpeg` 信号量并发转码（默认 `AUTO_TRANSCODE_HEVC=true`），将不兼容视频原子转为 F1C200s 8-bit H.264；提供受 `INTERNAL_SYNC_TOKEN` 保护的 `/internal/community/publish` 与 `/internal/community/asset` 内部发布/下架接口。
- **PRTS 官方文档站（`web/wiki/` + `tools/build_web_wiki.py`）**：
  - 纯 Python 标准库脚本 `tools/build_web_wiki.py` 将 `docs/wiki/_Sidebar.md` 与全部 Markdown 确定性打包为 `web/wiki/wiki-data.json`；
  - 零外部 CDN 的 PRTS 深色前端（`web/wiki/{index.html,wiki.css,wiki.js}`）提供 XSS 安全 Markdown 渲染、全文实时检索、右侧吸顶目录与 Hash 路由；`.github/workflows/sync-wiki.yml` 在每次更新 `docs/wiki/**` 时自动同步 GitHub Wiki、重建 `wiki-data.json` 并通过 Webhook 秒级热更新 `https://ep.ikarosr.top/wiki/`。

---

**下一步阅读**：[第三方应用开发 →](Third-Party-App-Guide.md) · [AI 编程助手 SDK 指南 →](SDK-AI-Development-Guide.md)
