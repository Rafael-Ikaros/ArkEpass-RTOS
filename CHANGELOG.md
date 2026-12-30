# 更新日志 (Changelog)

本项目遵循语义化版本号规则，从 **`1.0.0`** 起依次递增发布。GitHub Actions 会自动识别本文件顶部最新版本号与对应日志内容并发布正式版 GitHub Release。

## [1.5.1] - 2026-12-31

### 稳定性与固件修复
- **内存/主频稳态与软重启加固**：收敛为经过验证的 **`156 MHz` SiP DDR1 + `600 MHz` CPU** 稳态参数，修复全志硬件看门狗软重启链路，提升冷/热启动一致性。
- **P0 长跑稳定性与交互修复**：修复长时间运行状态机隐患与物理按键连发异常；加固 EPM USB 协议通信稳定性，并支持纯内存按需单帧截屏（`EPM_MSG_SCREEN_FRAME`，零闪存写入）。
- **官方条形码与异格排版修正**：修正明日方舟/终末地叠加层的官方 **`+90° CW`** 正序条形码文字排版（`ARKNIGHTS - <CODE>`）与异格干员双字号底对齐排版（支持 `MAIN|EPITHET` 与英文 `MAIN THE EPITHET`）。

### 自建国内镜像、社区投稿与 PRTS Wiki
- **自建国内双节点高速镜像（`deploy/mirror/`）**：
  - 桌面工具箱、Android 配套端与 WebUSB 控制台全端默认切换至自建国内高速节点：**`https://ep.ikarosr.top`**（Server A 核心枢纽）+ **`https://repository.ikarosr.top:18443`**（Server B 大文件存储与转码节点），上游不可达时自动静默回退；新增 1Panel 零端口冲突反代编排、Webhook 驱动 `web/` 秒级热更新及国内友好 `GOPROXY` 构建配置。
  - **云端干员库全量自动转码**：Server B 自动检测并完成全量干员包 **HEVC / 10-bit → F1C200s 8-bit H.264** 兼容转码，Server A 通过 `60s` TTL `/internal/asset-overrides.json` 实时校准转码后的 `SHA-256` 与文件体积，推送零黑屏。
- **社区干员 / 主题自助投稿系统**：
  - 上线网页端免登录自助投稿与进度查询弹窗，支持浏览器端 + 服务端双重 ZIP 预检、IP 限流、口令与 Cloudflare Turnstile 动态防刷校验；管理员在 `/admin` 审核通过后即由 Server B 自动转码、5 秒内合并上架全端商店并后台异步归档回 GitHub。
- **PRTS 风格自托管 Wiki 与全仓文档同步**：
  - 上线零外部 CDN 的 PRTS 战术终端深色官方文档站（**`https://ep.ikarosr.top/wiki/`**，由 `tools/build_web_wiki.py` 确定性构建，支持 `/` 与 `Ctrl+K` 全文实时检索、安全 Markdown 渲染、一键代码复制与 CI 自动同步）；同步刷新 `README.md`、`docs/wiki/`、`FLASH_GUIDE.md` 与 GitHub Issue 模板。

### 客户端与网页端升级
- **Android 配套端原生重写与持久化签名**：
  - 全面重写为原生 **Kotlin + Jetpack Compose** 应用，启用持久化 Release Keystore 签名与证书指纹校验，保障后续版本无损覆盖安装。
- **FEL 线刷即登记设备与遥测隔离**：
  - 新增 F1C100s/F1C200s 裸机 SRAM 探针桩（`spl/fel_uid_stub.c`，链接于 `0x00002000`），在 FEL 阶段直接读取 SPI-NAND 出厂 OTP UID 并按与固件一致的 FNV-1a-32 算法计算 **`EP-0203-XXXXXXXX`** 唯一序列号，覆盖 **WebUSB 网页端**、**Windows 桌面工具箱（单刷 / 批量单次 / 批量自动连刷）** 与 **Android/Linux USB OTG FEL 线刷**，在 `/admin` 自动归并到同一台设备；
  - 新增 `testing.Testing()` 守卫，彻底阻止 Go CI 单元测试向生产服务器发送测试遥测。
- **WebUSB 控制台与桌面端体验升级**：
  - 按 `DESIGN.md` + Apple HIG + Material Design 3 Compact 重塑移动端界面（单行紧凑顶栏、横向滑动状态胶囊条、5 项带安全区底栏与底部抽屉、`100dvh` 底部弹出模态框），统一使用定制 Ikaros 手持通行证 LOGO 与 Favicon，移除冗余镜像源选择器；
  - 补齐 WebUSB FEL 的 Standard / B0.1 Lite 双变体与 `TPK1` 主题直刷、按需单次截屏与端侧纯 JS HEVC/High10 拦截；修复 `store-themes` 主题包解压字段名、模态框拖选文字误关闭与社区投稿内存 `Blob` 缓存上传；桌面工具箱同步合并干员/应用至「素材」分页并优化移动端预览体验。

## [1.5.0] - 2026-12-28

### 新增特性
- **6 套官方定制主题与电影级首次启动仪式**：
  - 完整内置 **莱茵生命 (`rhine`)**、**明日方舟 PRTS (`prts`，1:1 复刻 `BV1Gx4y1V747` 三段徽标与空心转实心字体)**、**明日方舟：终末地 (`endfield`)**、**崩坏：星穹铁道 (`starrail`)**、**绝区零 (`zzz`)**、**原神 (`genshin`)** 6 套独立主题体系；
  - 每套主题均配有官方透明开机 Logo（Alpha 混合渲染）、FEL 全新刷机后独享的 **9.6 秒启动仪式动画**、日常开机 **1.2 秒快速过渡微动画**、动态待机循环，以及 **6 套对应主题风格的「快速上手」新手教程**；
  - `RFJ1` 刷机协议扩展 `ui_theme` 预置字节（`buf[29]`），支持在 FEL 刷机时直接写入出厂主题，亦可通过桌面工具箱 / WebUSB / Android 端一键热推主题包至 `1:/themes/<id>/` 或即时切换。
- **NT3H2111 NFC 标签卡包（预览版）**：
  - 全志 F1C200s TWI0 裸机驱动新增联合写后重发起始读接口 `bsp_i2c0_write_read()`，带 2 ms 超时保护且缺芯绝不卡死总线；
  - 新增纯 C 主机可测 Type-2 NDEF 编解码器 `port/epass_apps/nt3h_ndef.{h,c}`（完整支持 URI 前缀压缩、UTF-8 Text、Wi-Fi WSC WPA2/Open 凭证编码、回读解码校验与 `1:/nfc/cards.json` 解析，并由 `test_nt3h_ndef` 覆盖）；
  - 标准版内置核心应用扩展至 **4 款**，新增 **`nfc_wallet`（NFC 卡包）**：硬件未焊接 `NT3H2111`（`0x55`）时无缝进入 **880 B 模拟预览模式**，待新板焊芯后零改动自动识别真实 UID 与 EEPROM 写入校验（仅支持 Type-2 NDEF 标签，不支持加密门禁卡或银行卡模拟）。
- **原生 PC 模拟器（`sim/` + `tools/run_simulator.ps1`）**：
  - 基于 **SDL2 + FFmpeg + LVGL 9** 实现免真机原生 PC 模拟器（`build-sim/arkepass-sim`），支持 6 套主题、FEL 首次启动仪式、4 款内置应用预览及 `--script`（含 `app:<slug>`、`theme:<id>`、`shot:<path>`）自动化截屏验收。

### 界面与客户端重构
- **Vue 3 + TypeScript + Vite 全新桌面工具箱（Windows / Linux）**：
  - 使用 Vue 3 + TypeScript + `vite-plugin-singlefile` 彻底重写 `tools/flasher_gui/frontend/`，单文件产物瘦身 **51%+**（`148.5 KB`，gzip `50.3 KB`），采用统一的 **莱茵生命浅色图纸风 / PRTS 深色战术终端风** 双工业主题与可跳过双风格开场动画；
  - 固件刷机页收口为极简 3 步向导（在线拉取最新标准版固件、自动反色与 6 主题 RFJ1 预选、一键 FEL / OTA / TF 写卡），新增「主题外观」一键推送管理页，CI 工作流同步自动执行 `npm ci && npm run build`。
- **GitHub Pages WebUSB 在线控制台 (`web/`) 全面重构**：
  - 对标克制工业美学重做为莱茵浅色 / PRTS 深色双主题与 PC / 手机双端自适应布局，支持**一键在线拉取最新标准版固件**直刷 A/B OTA 或 WebUSB FEL、6 主题预选与推送，并修复含空格 Wi-Fi SSID/密码转义引用。
- **设备文件管理中文名与实时缩略图预览**：
  - 桌面端、Android 端与 WebUSB 网页端浏览 `assets` / `apps` / `themes` / `dispimg` 时，自动解析并展示干员/应用/主题的中文名、简介与真实缩略图（Go 后端内置 60s 元数据缓存 + 64 项 LRU 缩略图缓存 `/api/files/thumb`）。
- **Android 配套端（EP设备管理器）精简与版本修复**：
  - 聚焦日常随身管理（OTG EPM / Wi-Fi、6 套主题、干员/应用/缩略图文件管理与标准版免拆机 A/B OTA），彻底移除 Android FEL（含 `UsbFelManager.kt` 与 `7994:61416` USB 过滤）与大屏 Lite 固件展示；
  - 启动时自动读取已安装 APK 真实 `PackageInfo.versionName` 注入 Go 后端并严格按 `app_update_available === true` 渲染横幅，彻底根治虚假 APK 更新提示，补齐硬件返回键与主题包入口。

### 修复与优化
- **HG4274 Bootloader → RTOS 无闪烁热接管**：在 `bsp/suniv/bsp_disp.c` 中新增 `live_hg4274` 实时扫描接管，命中 Bootloader 已点亮的 `360×640 @ 21 MHz` TCON0 状态时原子静默旧 DEBE 图层并免重跑 `g6_run_init_seq()`，消除跳转时的 ~330 ms 黑屏闪烁。
- **屏驱精简与自动反色**：彻底移除废弃屏驱 `boe_035` / `hsd_nv3052`，手持通行证收敛为 4 款真实屏幕（`laowu` / `hsd` / `boe` / `hg4274`）外加桌面端 10 寸 `lcd10`，由系统自动匹配红蓝反色。
- **Bootloader 瘦身与运行稳定性**：独立中文 Bootloader 瘦身至 `261 KB`；解耦 OTA 自动确认与用户素材错误；修复蓝屏闪帧与卡入场动画并发竞争；异常素材日志统一写入 `1:/log/asset.log`；开机底部文字统一为 `Power By Ikaros` 并清理旧版 `Momo` 残留。
- **面向新手重写官方文档**：全面重写 `docs/wiki/Home.md`、`docs/wiki/User-Manual.md`、`tools/flash_kit/FLASH_GUIDE.md`、`README.md` 并对齐 `docs/wiki/Developer-Architecture.md`。

## [1.4.1] - 2026-12-27

### 新增特性
- **内置隔离式物理安全密钥（类 YubiKey 5 + 离线硬件账户密码库）**：
  - **纯 HID 复合设备与双协议栈**：新增独立内置应用「安全密钥」（`port/epass_apps/fido_key_rtos.c`），进入后自动切换为纯双接口 USB HID 复合设备（Interface 0 为 FIDO2 `CTAPHID`，Interface 1 为标准 HID Boot 键盘，零 EPM/CDC/RNDIS/MTP 暴露）；完整实现 FIDO2 / Passkey（CTAP2.1 `hmac-secret`、`credProtect`、`CredentialManagement 0x0A/0x41`）与 `U2F_V2` 兼容协议，支持 Chrome / Edge 原生通行密钥管理与 RFC 6979 确定性 P-256 签名。
  - **RFC 9106 Argon2id v1.3 内存硬抗 GPU 密钥派生与零信任保险库**：内置零依赖纯 C **RFC 9106 Argon2id v1.3**（通过 §5.3 官方测试向量，工作块全堆分配且栈占用 `< 512 B`），64 MiB 设备默认 `8 MiB × 3 轮`（600 MHz ARM926 实测解锁 `< 1 秒`），32 MiB 设备内存紧张时自动降级 `4 MiB × 4 轮`；结合 16 字节芯片 SPI-NAND UID 与 `AES-256-GCM` 认证加密存储 `vault.bin`（Vault v3）与跨设备备份 `passvault.enc`（v2），旧版 PBKDF2 库首次解锁自动无感迁移升级且数据零丢失；内置 8 次错误口令自动全零覆写销毁与 Base32 + CRC16 离线纸质恢复码机制。
  - **可选「字母 + 数字 + 符号」增强口令模式（6~24 位）**：保留默认 3×4 乱序防肩窥纯数字拨号盘的同时，支持一键切换全屏 6 列字母/数字/符号触控感键盘（6~24 位）；口令类型自动记忆于密文头并在下次解锁直达对应键盘，100% 兼容 Windows Hello / Chrome CTAP2 UTF-8 PIN 弹窗。
  - **64 组离线硬件账户密码库与免插件自动填表**：新增 `port/fido/fido_passvault.{h,c}`（独立密文 `1:/fido/passvault.bin`），支持「账号 → Tab（120 ms 焦点切换）→ 密码 → 回车」一键自动填表登录、5 秒防肩窥屏幕明文查看（超时或按任意键立即清屏擦除）、Chrome / Edge / Bitwarden / KeePass CSV 与管道符 TXT 一次性批量导入（导入后立即全零覆写 + `f_sync` + `f_unlink` 销毁明文文件），以及不绑本机 UID 的跨设备主 PIN 加密备份/恢复（`passvault.enc`）。
  - **8 组静态高熵密码槽与 TOTP / HOTP 双模验证码**：支持基于多源硬件熵池无偏拒采样生成 32~64 位静态高熵密码并通过 USB HID 键盘一键键入；统一支持 RFC 6238 TOTP（30s 彩色倒计时条）与 RFC 4226 HOTP（计数器自增加密落盘），均支持一键键盘键入与 `totp_import.txt` 导入后自动销毁明文。
  - **360×640 满屏硬件钱包 UI 与全量硬件安全锁**：采用硬件钱包美学满屏布局（顶部 40px 隔离状态栏、底部常驻 4 键胶囊导航条、Hero 盾牌卡 + `WINK` 寻呼青色闪烁、全屏 3×4 超大乱序防肩窥 PIN 拨号盘与全屏置顶 25s 防钓鱼域名确认弹窗）；激活硬件安全模式期间通过强符号全局锁死 `UART0` 串口 CLI、全部 LwIP HTTP 接口与远程按键注入，退出或 3 分钟无操作自动锁屏时彻底 `zeroize` 全部 RAM 敏感缓存并恢复原 USB 模式。
- **60 FPS 莉莉丝互动桌宠与云端商店选装扩展包 (`data_packs`)**：
  - 新增基于 Cedrus 硬解的 60 FPS 互动桌宠应用 **`lilith_pet`**，接入 `_gettimeofday` → `soft_clock` 实现 5 档自动作息切换；支持「基础核心包 + 13 套主题穿搭扩展包」按需切换。
  - 桌面端、Android 端及 WebUSB 在线管理台应用商店统一新增 **`data_packs`** 选装扩展包架构（默认包含基础核心包，13 套主题服装扩展包按需勾选递归下载、SHA-256 校验并推荐存放至 TF / SD 卡，同步提供存储空间提示）。

### 修复与优化
- **HG4274 (GC9503) 屏幕噪点与偶发闪烁修复**：
  - 修复 `g6_write_9bit()` 缺少 9-bit SPI 数据保持时间 `t_DH` 导致的初始化寄存器位错，优化热重入切换时静默 `TCON0` + `0x28/0x10` 清场与初始化时序；新增 `disp pol`、`disp drv`、`disp g6cmd` 现场诊断调试命令。
- **干员素材库真分页与性能大幅优化**：
  - 将 `/api/state` 心跳中的商店状态瘦身为 `SnapshotLite`（移除 1,180 条干员数组的重复序列化，改以 `operators_rev`、`theme_total`、`bootanim_total` 与 `installed_ops_sig` 同步变更）；新增后端真分页接口 `GET /api/store/operators/page`（支持 `all / theme / bootanim`、`faction` 与关键词过滤、24/48 每页切换、200 ms 搜索防抖与顶/底分页条）。
  - 干员/主题/开机动画预览图全面接入 `loading="lazy" decoding="async"` 懒加载、DOM `renderKey` 防重绘、上游 6 路并发信号量限流、同 ID 单飞去重与 `Cache-Control: public, max-age=86400` 24 小时浏览器长缓存，彻底消除 1,180 干员打开卡顿与上游镜像并发压力。

## [1.4.0] - 2026-12-27

### 新增特性
- **12 款完整动态 `.epapp` 应用生态与 `epass_game` 60 FPS 双缓冲 SDK**：
  - 移植上游 `rhodesepass/epass-applications` 剩余全部 5 款应用（**`flappy_bird`**、**`game_2048`**、**`snake`** 贪吃蛇、**`tetris`** 俄罗斯方块，以及自包含零拷贝内嵌 `scene1.bin` 的 **`epniccc`** ST-NICCC 3D 多边形演示），官方商店应用由 7 款扩展至完整的 **12 款**。
  - 实现基于可缓存 SDRAM 双缓冲、零占用 `bsp_dma_pool` 的 FreeRTOS `epass_game` 平台层（完整 23 个 SDK 接口，固件总导出符号达 **345 个**），并补齐 POSIX `signal.h` 最小兼容层实现 4 款本地游戏零源码改动编译；将动态应用槽位上限 `EPASS_APP_MAX_DYNAMIC` 提升至 `32`，发版流水线 `store-apps` 自动同步校验阈值更新为 `>= 12`。
- **WebUSB 在线管理页（GitHub Pages）与 Linux 纯 Go 免 CGO 桌面工具箱**：
  - 新增零外部 CDN 依赖的 `web/` 纯静态 WebUSB 在线管理台与 `.github/workflows/deploy-pages.yml` 自动部署流水线，支持 macOS / Linux / Chromebook / Windows（Chrome / Edge）零安装直连 EPM 执行自动/手动校时、四向虚拟遥控、12 款云端应用商店安装/卸载、1,180 个云端干员推送（内置纯 JS `STORED` + `DecompressionStream('deflate-raw')` ZIP 解压器）、双盘符文件管理、本地 `.epu` 免拆机 A/B OTA 与交互式 CLI 终端。
  - 新增纯 Go 免 CGO 的 Linux 桌面端（`ArkEPass-Desktop-Linux-amd64-v1.4.0.tar.gz`），基于 Linux sysfs 与 `usbfs` ioctl 原生支持 USB EPM 管理、MTP 自动识别与 USB FEL 极速线刷，随附 `tools/linux/99-arkepass.rules` 与一键安装脚本 `install-udev.sh`。
- **主界面按键锁（移植并适配上游 PR #23）**：
  - 开启 LVGL `LV_USE_ARC` 并新增 `SCREEN_LOCKHINT` 纵向平滑滑入/收起底部半透明玻璃提示条 + LVGL 原生矢量锁图标与 72×72 圆环解锁进度条；在「系统设置 → 系统设置」新增「主界面按键锁（默认关闭）」「自动锁定时间（10s / 30s / 1m / 3m / 5m）」「长按解锁时间（1s ~ 5s，默认 3s）」，完整实现单击 KEY1 呼出、再次长按 KEY1 进度环解锁、中途松手 1.5s「解锁中断」结束本次流程、无操作自动回锁并弹 2s「已锁定」提示，**锁定态吞掉全部按键（含关机键），非锁定态任意按键重置回锁计时**。
  - 持久化配置复用 `syscfg.h` 原有保留字节，严格保持 72 字节 `SYSCFG_V1_BASE_SIZE` 100% 向后兼容。
- **云端 1,180 个双清晰度干员素材库与三轨社区投稿体系**：
  - 完成 `store-operators` 独立分支 1,180 个双清晰度（360p 轻量版 + 720p 高清版，按 8 大一级作品分类）干员素材库上架与自动索引；新增 `.github/ISSUE_TEMPLATE/operator_submission.yml` 免 Git 投稿表单与 `config.yml` 快捷导航，并配套 `store-operators` 三轨投稿规范。
- **设备连接自动校时与手动一键校时**：
  - 在桌面端与 Android 共享 Go 核心中新增 EPM / HTTP（RNDIS / Wi-Fi）连接自动校时（按设备 10 分钟节流去重，切换新设备立即校时，下发 `time set <epoch> <tz_hours>` 或 `GET /api/time`），并在设备总览页增加手动「同步时间」按钮与最近校时状态展示。
- **官方中文 Wiki 文档体系与 SDK AI 编程助手指南**：
  - 在 `docs/wiki/` 新增 7 份以源码为唯一真值源的中文专题文档（Wiki 首页、侧边栏、完整用户手册、干员素材制作与投稿指南、第三方 `.epapp` 开发指南、开发者系统架构文档，以及含一键复制 System Context、345 个真实导出符号速查与两套实测可编译单文件模板的 `SDK-AI-Development-Guide.md`），新增 `.github/workflows/sync-wiki.yml` 自动同步至 GitHub Wiki 并同步更新根目录 `README.md`。

### 修复与优化
- **Allwinner F1C DEBE 末行 1px 白线硬件规避（Issue #22）**：
  - 在 `bsp/suniv/bsp_disp.h` 新增 `bsp_disp_pin_debe_lastline_argb32()`（钉黑首行与末行最右侧像素并执行 ARM926 D-Cache MVA Clean），接入全部 32-bit ARGB8888 图层提交与刷新路径（`port/drm_warpper_rtos.c`、`port/ui_host.c`、`port/next_ui/ui_plane_next.c`、`port/epass_apps/game_platform_rtos.c`），同时覆盖正装与倒装 BOE 屏并补充主机单元测试。
- **板端 USB 模式说明与二维码引导优化**：
  - 重写板端「ePass 管理 (推荐)」与「Web 网卡 (RNDIS)」说明文案（体现 DHCP 自动分配 IP 并移除旧版硬编码 `192.168.7.1` 二维码），在「ePass 管理」提示面板与「快速上手」第 5 页双栏卡片中嵌入可扫码直达本项目 Releases 的下载二维码。

## [1.3.1] - 2026-12-27

### 新增特性
- **主线与云端应用商店彻底解耦及 CI 自动同步（`store-apps` 独立分支）**：
  - 将 7 款官方动态 `.epapp` 应用（`bambu_panel`、`bilibili`、`ebook_reader`、`image_viewer`、`pc_monitor`、`usb_cast`、`video_player`）的预编译二进制包从 `main` 分支 `bundled_apps/` 整体迁移至 `store-apps` 独立云端分支并生成统一 `index.json`（保留 `port/epass_apps/` C 源码与固件编译），Windows 与 Android 客户端自动按需拉取/缓存安装并同步瘦身约 `0.90 MB`；同步修复 `tools/gen_store_index.py` 按 `EPAP` 容器头部校验 ELF 载荷 CRC32。
  - 发版流水线（`.github/workflows/build-firmware.yml`）新增自动同步步骤：每次编译发布固件后自动将 7 款最新 `.epapp` 包推送至 `store-apps` 分支并刷新校验 `index.json`（无内容变动自动跳过，不删除社区扩展应用）。
- **Android 端内置 APK 更新下载器增强**：
  - 复用固件下载引擎（镜像加速、实时进度/速率、SHA-256 校验与本地缓存复用），在移动端「关于」页新增 APK 信息条、缓存/镜像徽章、同版本/新版均可直接内置下载安装与强制重新下载按钮，并在「升级」页顶部增加新版 App 提示入口。
- **多通行证 EPM 并行识别、安全切换与设备文件管理器（桌面端 + Android 端）**：
  - 支持同时接入多台 ArkEPass 设备（基于 SPI-NAND UID 唯一序列号区分），自动异步预探测各在线设备型号，切换目标设备时完整重置 Wi-Fi/截图/应用/文件上下文并加切换世代防串台锁；Windows 端所有 WinUSB EPM 通道收敛至单一持久连接句柄，根治并发 `Access is denied.` 错误。
  - 新增跨平台「设备文件管理器」（浏览板载 Flash `1:/` 与 TF 卡 `0:/` 目录、快捷跳转干员/应用/日志/开机动画/主题目录、上传/下载/新建目录与受保护删除），并新增 Windows MTP 模式（`PID 0x0101`）自动识别。
  - 桌面端与移动端同步优化导航结构：将「软件与固件更新」整合迁入「驱动工具与更新」分页。
- **移动端长连接提速、Wi-Fi 无线遥控与 Android OTG 免电脑 FEL 刷机**：
  - EPM 改为可复用持久长连接并拆分为非阻塞双阶段探测，手机端自动跳过无效 `192.168.7.1` 探针并打通局域网 Wi-Fi 遥控与 OTA，大幅降低操控卡顿。
  - 新增纯 Go AWUSBFEX FEL 协议引擎、基于 `spl/spl_dram.c` 编译的 F1C100s/F1C200s DDR1 初始化桩与 Android OTG `UsbFelManager`（`0x1F3A:0xEFE8`），支持无电脑环境下手机直接 FEL 刷机。
- **板端内核内存日志 `dmesg` 与扩展诊断命令**：
  - 将板载 `UART0` 日志环扩大至 `8 KiB` 并新增 `dmesg [bytes]` CLI 命令，无需外接硬件串口即可经 USB EPM 直接查看完整 `[wifi]`/`[xr819]`/`[sdio]`/`[bambu]` 运行日志；`wifi status` 与 `bambu stat` 补充链路丢包、重连原因与断流耗时统计。

### 修复与优化
- **B0.1 10 寸价签拓竹副屏（`bambu_panel`）1080p RTSPS 稳定性与 XR819 Wi-Fi 深度修复**：
  - 彻底关闭桌面工具箱对 B0.1 / 64 MiB 直连设备的 `:6000` 自动拉桥，避免 PC 代理与板端争抢打印机 `:322` 视频流；B0.1 在 `AUTO` 模式下强制直连 `rtsps://<printer_ip>:322` 并忽略残留 `camera_host:6000`。
  - 精简工具箱拓竹配置界面：移除 B0.1 / 64 MiB 及未连设备状态下的「强制改用本机 PC 相机桥接」勾选框并将 `:6000` 桥接栏收敛为仅面向旧版 32 MiB F1C100s 的默认折叠兼容项（B0.1 上整体隐藏并禁止上报 `camera_host_stale` 同步提示，`/api/bambu/bind` 双重剥离 `camera_host`）；将「仅使用云端模式」文案明确标注为「跨网段/异地看打印状态，无实时监控画面」。
  - 补齐上游 `xradio` 驱动关联阶段必配的 3 项 WSM MIB（`SET_ASSOCIATION_MODE (0x1010)`、`BEACON_WAKEUP_PERIOD (0x1007)`、`DOT11_SLOT_TIME = 9 μs` 短时隙与 `wsm_reset` 后重设发射功率），根治开机前 2 分钟反复 `BSS lost` 与 AP `deauth (reason=6)` 断连；`hif_reg_read32/write32` 新增 3 次 SDIO CRC 重试，`xr819_bh_task` 漏沿兜底轮询降至 `5 ms`，TX 策略补全 `54M→1M` 平滑速率阶梯并将 `shortRetryCount/longRetryCount` 调至 `15/12`；增强 `BSS_LOST` 实时流量防误杀与连续失败后的 XR819 自动硬复位自愈。
  - 64 MiB Lite 构建下将 `NETC_RX_RING_SIZE` 扩至 `128 KiB`、`PBUF_POOL_SIZE/MEMP_NUM_PBUF` 扩至 `96`、`TCP_WND` 扩至 `32*TCP_MSS`，并将 `lwip_net` 优先级提升至 `5`（高于视频解码任务）；修复 B0.1 开机误落入云端模式（等待 Wi-Fi 就绪后再计 `lan_fails`）、RTCP/OPTIONS 掩盖视频断流超时、横屏任务名重叠与状态文字残影问题。
  - 新增 B0.1 旧配置 `usb_mode=2 -> 5` 一次性自动迁移，所有新旧板默认开机即启用 WinUSB EPM；在 `EPASS_BIGSCREEN_LITE` 下接入电源调频忙态检测。
- **固件核心交互、OTA 启动流与屏幕/电量修复**：
  - 将 A/B OTA 试用槽自动确认移至后台 `heartbeat_task`，解决开机自启 `bambu_panel` 等前景应用时永远无法自动确认新槽位的问题；OTA 与 FEL 刷机重启统一跳过 Bootloader 按键误触发，直入系统。
  - 修复通用固件短按电源键误触发返回键的问题（增加 LRADC 交叉防护并移除 `KEY0->KEY4` 映射），仅保留长按弹出关机/重启选项；修复「重跑首次引导」逻辑，改为保留 `hw_configured=1` 并直入「快速上手」。
  - `CMakeLists.txt` 按变体与 `EPASS_VERSION_STR` 自动同步 `EPASS_FW_TAG`（`ArkEPass-RTOS-v1.3.1` / `ArkEPass-Lite-v1.3.1`）；按各屏驱设备树修正默认 `swap_br=0` 避免红蓝反色；新增电池 ADC 饱和/过压滤除（`>4600 mV` 或 `raw>=4090` 判为无电池）；修复 Bootloader 360×640 界面底栏裁切可读性与 FEL 烧录画面闪烁。
- **开机画面文字显示修复与三端应用图标统一**：
  - 修复默认静态开机 LOGO 未渲染底部 `splash.txt` 文字的问题：`boot_splash_show_logo` / `boot_splash_show_logo_styled` 改为在离屏缓冲中一次性合成 LOGO、`splash.txt`（默认回退内置文字，兼容 UTF-8 BOM 与尾部空白）及 BIOS 顶底栏后等 VSync 提交，消除首帧闪烁；BIOS 样式下自动将文字置于进度条区域上方（360×640 为 `Y=520`，800×1280 为 `Y=1040`），确保后续进度更新不擦除文字；同步修复大屏模式下自定义 GIF / 静态图底部文字漏乘缩放系数的问题。
  - 统一 Windows 桌面端（`.ico` + Win32 `.syso` 资源 ID `2`）、WebUI（`/logo.png`、`/favicon.ico`）与 Android 端（`ic_launcher` / `ic_launcher_round` 及自适应前景背景）三端品牌图标与资源，新增零依赖 Go 图标生成脚本 `tools/gen_app_icons.go`。
- **桌面与移动端「EP设备管理器」连接路由、自动发现与响应式打磨**：
  - 新增 RNDIS / 局域网设备 ARP 与网卡自动发现，自动绕过本机代理 TUN/虚拟网卡直连设备 IP；Windows 端新增 WinUSB VID/PID 回退探测、远程设备屏幕/主板元数据解析，并默认开启单机烧录硬件预配置。
  - 优化 `execRemoteCommandTimeout()` 遥控通道路由（仅在 HTTP 已在线且 EPM 未连时优先 HTTP，并将建连超时收敛至 1.5 秒），新增 2 秒 USB RNDIS 切换抑制窗口与旧通道对称清零机制（保持 Wi-Fi LAN 目标不受 USB 切换影响），修复 USB 模式切换时的状态回写竞态与 EPM 在线时被失效 HTTP 阻塞的问题。
  - 修复 Android 端刘海屏（`displayCutout`）适配、底栏防挤压变形与升级页顶部按钮排布，完善窄屏响应式布局及安全 Markdown 更新日志渲染器。
- **SPI-NAND 唯一 USB 序列号、引导体验与板端交互加固**：
  - 在 `bsp_spinand` 初始化阶段读取 SPI-NAND OTP Page 0x00 的 16 字节工厂唯一 UID（含反码校验与 `REG_CONFIG` 恢复），按 `SPI-NAND UID → SD 卡 CID → 非 suniv SoC SID` 优先级生成 `EP-0203-<HEX>` 唯一 USB 序列号，避免多机序列号冲突，并在 CLI `nand` / `usb` 命令以及板端「设备信息」与「系统维护 → 系统总览」中展示独立「设备序列号」（不受当前 USB 模式影响）。
  - 跳过 FEL 烧录完成重启后的 Bootloader 热键误触发，默认 USB 模式调整为 WinUSB EPM 并暴露 USB 2.0 BOS 描述符；修复 `HG4274` 屏幕驱动显示，补充 SPI-NAND 坏块统计上报。
  - 加固电源键与升频触发逻辑，板端系统维护页硬件信息改为只读防误改，细化电量显示；优化标准版固件「关于」页文案（去除仓库链接前 `github.com/` 并改写为通用跨平台简介）。
- **视频硬件旋转/降采样、功耗治理与 LVGL 9.6 迁移**：
  - 面板垂直翻转（`yflip`）统一由 `bsp_disp` 经 Cedrus VE MPEG SDROT 硬件加速并去除应用层重复翻转；新增 VE `0x501` 1/2 硬件降采样、ST12 右侧黑边检测、DEFE 子瓦片裁剪与分屏感知 DRAM QoS。
  - 将高清 MP4 读合并窗口约束为 96 KiB，修复 `power_gov` 在 `opinfo`/busy 锁期间的空闲遥测保活；完成 LVGL 9.6 公共头文件、`lv_conf.h` 与对象标志辅助 API 迁移。
- **发布流水线维护**：
  - CI 发布阶段自动清理 GitHub Release 中旧命名残留产物，并去重 Android 配套端工作流的重复触发。

## [1.3.0] - 2026-12-25

### 新增特性
- **全通路免 FEL A/B OTA 升级（USB RNDIS / Wi-Fi 局域网 HTTP / WinUSB EPM）**：
  - 板端内置流式 HTTP OTA 接口（`POST /api/ota/upload`、`POST /api/ota/flash`、`GET /api/ota/progress`），采用 4 KiB 缓冲写入与电源防休眠锁保护，彻底摆脱单靠 WinUSB 或拔卡拷包的限制。
  - 桌面与移动工具箱同步支持按当前连接通道自动选择 HTTP（RNDIS / Wi-Fi 局域网）或 EPM 路径完成 A/B 槽固件升级，并在旧固件上自动回退 RNDIS→EPM、配备 150 秒刷写超时保护。
- **极简 4 主文件发布体系、解耦式更新中心、双分支云端商店与干员素材库**：
  - 将 GitHub Release 产物从 13 个分散文件精简为 **4 主文件 + 2 校验清单**：Windows 轻量桌面版 `ArkEPass-Desktop-Win64-<ver>.zip`（含 `ArkEPass-Flasher.exe` + `xfel.exe` + `libusb-1.0.dll` + `Drivers/zadig`，不含大体积固件）、Android 端 `ArkEPass-Android-<ver>.apk`、标准/精简双版融合固件包 `ArkEPass-RTOS-Firmware-{Standard,Lite}-<ver>.zip`（单包同时含 `.epu` + `epass-sdcard.img`），配合 `update-manifest.json` 与统一 `SHA256SUMS`。
  - 桌面端与移动端更新引擎全面兼容新旧清单及 GitHub API 降级路径：支持桌面 `.zip` 原地解压热替换并自动补齐缺失的 `xfel`/驱动文件、融合固件包按端拆包（移动端仅解 `.epu`，桌面端 `zip.Writer.Copy` 零重压缓存 `.img.zip`）与国内镜像加速。
  - 新增双分支云端商店索引器与自动化工作流（`update-store-index.yml`），工具箱内置云端 `.epapp` 应用商店与在线干员素材库浏览/一键推送。
- **Android 配套端「EP设备管理器」与应用内 APK 自更新闭环**：
  - 将 `tools/flasher_gui` 拆分为极简桌面入口（`main.go`）、共享核心包（`core/`）与 `gomobile` 桥接层（`mobile/`）。
  - 新增基于 Gradle 9.2.1 / AGP 9.0.1 的 Android 配套端 **EP设备管理器**（Android 8.0+），支持 USB OTG WinUSB EPM（`VID 0x1D6B / PID 0x0203`）与局域网 Wi-Fi/RNDIS 管理、跨 Android 8–15 统一 Edge-to-Edge 深色主题、移动端 4-Tab 紧凑布局、定制品牌 Logo、前端返回键拦截与双击退出、文件上传与可选 Release Keystore 签名。
  - 完整打通 Android 应用内自更新链路：`android-companion.yml` 构建上传 `ArkEPass-Android-<ver>.apk` 后自动回填 Release 中的 `update-manifest.json`（`android` 字段）与合并 `SHA256SUMS`；App 内「关于」页支持版本检测、镜像加速下载、SHA-256 校验与本地缓存复用，并通过 `REQUEST_INSTALL_PACKAGES` + `FileProvider` 自动引导授权并拉起系统安装界面。
  - 开启 Android Release APK 瘦身构建：`packaging.jniLibs.useLegacyPackaging = true` 压缩 `libgojni.so`、默认仅打包 `arm64-v8a`（支持 `-PappAbiFilters` 与 CI `abi_targets` 联动覆写），并开启 R8 代码混淆、资源裁剪与中英文 `localeFilters`，同步补全 `proguard-rules.pro` 保活 `gomobile` JNI 胶水与回调接口。
- **B0.1 10 寸价签零配置开箱体验**：
  - 首次全新刷机自动识别 B0.1 硬件并预配置 `SSD2828 LCD10`、默认 `RNDIS` 与跳过硬件向导；初始化顺序调整至挂载 SPI-NAND 之后，彻底规避 `PF0–PF5 (mmc0)` 与 XR819 SDIO Wi-Fi 引脚冲突。
- **SPI-NAND 伪坏块治理与低层诊断 CLI**：
  - 新增 `nand scrub_fake_bb`、`nand scan`、`nand oob`、`nand stats` 命令，加固 SPI-NAND 与 MMC 并发访问互斥，快速恢复被误标伪坏块的闪存芯片。

### 修复与优化
- **XR819 Wi-Fi 冷启稳定性与 USB 模式异步防断流切换**：
  - XR819 SDIO 初始化与 `HIF_CONFIG_REG` 读取增加 deinit 后自动重试，解决冷启动偶发 `rc=-2` 问题；新增异步延时切换 `usb_service_set_mode_async`，确保 CLI/HTTP 响应完整发出后再触发 USB 重枚举。
  - 工具箱串行化 EPM CLI 调用、修正 `ota flash 1:/...` 盘符路径，并支持通过 HTTP/EPM 探测 `ota status` / `app list` / `bootapp`，动态禁用未安装应用的快捷启动并校验默认开机应用保存结果。
- **USB 传输与视频/图片渲染性能全面提速**：
  - 优化 EPM / MTP 批量 RX 聚合、写合并与超时处理，显著提升大文件传输速度与稳定性；内嵌打补丁版 CherryUSB MUSB 驱动（`port/usb_dc_musb_suniv.c`），消除上游子模块差异导致的构建问题。
  - DEFE `yflip` 改为双缓冲、对齐视频播放 VSync 节拍并调优高清解复用与 `power_gov` 策略；`displayimg` 大分辨率图片改为流式降采样解码并支持底栏自动隐藏。
- **统一各屏幕驱动默认红蓝通道配置（`swap_br`）**：跨固件、Bootloader 与桌面工具箱统一各屏驱默认 `swap_br` 策略，并修正 `app/main.c` 中 GPADC 按主板版本初始化逻辑。

## [1.2.0] - 2026-12-24

### 新增特性
- **双固件分支正式发布（标准通用版 Full + 大屏精简版 BigScreen Lite）**：
  - 新增 `EPASS_BIGSCREEN_LITE` 构建分支（`ArkEPass-RTOS-Lite-*` 产物），专为 B0.1 10 寸价签与拓竹副屏/USB 副屏投屏场景优化：内置 `bambu_panel`、`usb_cast` 与 `system_maintenance`，裁剪 PRTS / MicroPython / 动态 `.epapp` 生态，释放更大连续 Non-Cacheable DMA 缓冲池以支撑 1080p RTSPS 实时硬解与三缓冲硬件旋转。
  - GitHub Actions 流水线与 `tools/package_release.py` 同步升级为单次自动构建并发布两套完整产物（一体化 Flash Toolkit / 纯固件融合包 Firmware Bundle / SDCard 镜像 / OTA `.epu` + 统一 `SHA256SUMS`）。
- **一体化 WebView2 桌面工具箱全面重构（`ArkEPass-Flasher.exe`）**：
  - 通过 `go:embed`（`bundled_fw.go` + `tools/sync_bundled_fw.py`）直接内嵌标准通用版 + 大屏精简版双版 `.epu` 与 TF 卡 `.img.zip` 镜像，支持零临时文件流式直写 TF 卡与自动 UAC 提权，打开即刷。
  - 新增**路径 C 一键免拆机 A/B 双槽 OTA 升级**与槽位状态查询（`ota_parse.go` / EPM `GetFile` & OTA RPC），以及**应用商店 CRC32 / 版本号对比与「一键更新全部」**批量升级。
  - 新增拓竹 `:6000` 相机桥接自动托管、ADB 免拆机一键进 FEL 辅助（`adb_windows.go`）与 Windows CCD 虚拟扩展屏拓扑管理（`vdd_ccd_windows.go`）。
  - 修复 HiDPI 初始窗口尺寸自适应与窄屏（小于 1120px）响应式排版，默认折叠底部实时日志抽屉以聚焦核心操作。
- **拓竹副屏（`bambu_panel`）横屏 1080p RTSPS 硬解性能飞跃（~29.7 fps 满帧快转）**：
  - 引入 VE `0x501` 随路 1/2 缩放（`960×540` ST12 暂存缓冲）+ `SDROT` 三缓冲异步旋转管线，将横屏旋转单帧耗时从 `24~26 ms` 降至 **`3.6 ms`**，解码帧率提升至 **`29.7 fps`**、实测送显达 **`28~29.7 fps`**、端到端延迟降至 **`~112 ms`** 并净省 **3.0 MiB DMA**；同时保留 `bambu scale 0` 动态切回 1080p 原画档位及 540p/1080p 自适应追帧阈值。
  - 新增板端直连拓竹 X2D/P1/A1 局域网 RTSPS（TLS + RTP/H.264）与桌面工具箱 RTSPS 实时桥接双通路支持。
- **B0.1 10 寸价签（800×1280）全面高分适配**：
  - Stage-1.5 Bootloader 升级至 28/38px RLE 抗锯齿字库与 800×1280 2× 开机 Logo / Panic 界面；Next UI、核心应用及动态 `.epapp`（含 `bilibili` 2× HiDPI 缩放）全面适配 800×1280 大屏。
- **XR819 SDIO Wi-Fi 无线配网与局域网模式**：
  - 集成 XR819 SDIO Wi-Fi STA、DHCP、`syscfg` 持久化自动重连与看门狗恢复，桌面工具箱 WebUI 同步新增 Wi-Fi 扫描配网管理与局域网无线控制/传输通道。
- **动态功耗与频率治理（`port/power_gov.c`）**：
  - 新增按负载动态调节 CPU/PLL 频率与空闲降频策略，配套单元测试 `test_power_gov`，兼顾视频硬解峰值算力与日常待机功耗。
- **品牌全面统一为 `ArkEPass RTOS` / `EPass RTOS`**：
  - 统一启动 Logo（`epass-logo-1x.png`）、固件内嵌 Tag、CLI 提示、烧录脚本与桌面工具箱界面标识。

### 修复与优化
- **修复拓竹副屏首次连接中途断连问题（`port/epass_apps/bambu_panel_rtos.c`）**：为 MQTT TLS 分配 4 KiB 读缓冲并将 `rx_body` 扩至 32 KiB，将 `CONNACK`、`pushall` 大包及报文体读取改为容忍 8 秒分片/CPU 抢占抖动的流式读取，并新增 `mqtt_ready` 信号错峰启动相机任务；`:6000` JPEG 会话同步增加 8 KiB 读缓冲与 12 秒容忍窗口，彻底消除首连闪断。
- **修复 B0.1 硬件边界异常**：修复首次启动 mailbox 越界、软待机 PE2 隔离及 RNDIS 唤醒问题。
- **同步刷新内置 `.epapp` 应用与校验清单**：更新 `bambu_panel`（`403,228 B`, `0x900615a8`）、`bilibili`（`369,244 B`, `0xea12e128`）、`usb_cast`（`15,488 B`, `0x80d159de`）固件包及 `manifest.json`。
- **底层显示、存储与测试加固**：优化 F1C200s DEFE/DEBE 视频层切换与截屏（`screenshot_rtos.c`）、VFS 存储与 `bootctrl` A/B 回滚健壮性，主机单元测试扩展至 16 项（新增 `test_power_gov`，完善 `test_bootctrl`、`test_storage`、`test_vdec_demux`、`test_v110_apps`）。

## [1.1.0] - 2026-12-20

### 新增特性
- **应用生态解耦合（独立动态 `.epapp` 包架构 + 应用商店按需安装）**：
  - 板端固件瘦身为仅内置「快速上手」与「系统维护」2 个核心必备应用；其余 7 款独立应用（`bilibili`、`USB 副屏投屏`、`电脑性能监控`、`拓竹副屏`、`视频播放器`、`图片查看器`、`电子书阅读器`）改为可重定位动态 `.epapp` 包（含真实图标与 `manifest.json`），支持通过统一桌面工具箱按 `epm.iccmc.cc` WinUSB EPM 协议一键在线安装/卸载至板载 Flash 或 TF 卡。
- **全新 WebView2 统一桌面工具箱（`ArkEPass-Flasher.exe`）**：
  - 全面重构为 Edge WebView2 现代化暗色桌面界面（纯 Go `CGO_ENABLED=0` 单文件，旧系统自动回退默认浏览器），整合五大功能区：
    1. **设备总览与虚拟遥控**：同时支持 USB RNDIS（`192.168.7.1`）与 WinUSB EPM 双通路识别、一键切换 USB 模式、无按键设备虚拟遥控器（`KEY1–KEY4` / 快捷跳转 / 快捷启停应用）与实时截屏预览；
    2. **固件烧录中心**：单机 SPI-NAND 极速 RAM 刷写、产测批量预配置连刷与 TF 卡冷启写卡；
    3. **应用商店与拓竹副屏中心**：7 款带图标 `.epapp` 应用勾选安装/卸载、内置拓竹云端验证码登录、局域网 SSDP / 云端打印机发现与一键写入 `bambulab.txt`；
    4. **60 FPS 副屏投屏与电脑性能监控**：Media Foundation H.264 硬编 60 FPS 高清投屏、MttVDD 虚拟扩展屏一键管理、CPU/GPU/温度/内存/网速实时推送，以及免防火墙/免 Windows ICS 的反向网络隧道（同时服务 B 站联网与拓竹 X2D 摄像头实时桥接）；
    5. **驱动修复与调试工具**：`xfel` / `libusb` / `Zadig` / `MttVDD` 环境自检与免串口 CLI 终端。
- **60 FPS USB 副屏投屏（`usb_cast`）**：
  - 基于 USB RNDIS + Windows Media Foundation 硬件 H.264 编码 + F1C Cedrus VPU 硬解 + DEFE 零拷贝显示管线，支持 30/60 FPS、横竖屏自适应、画质档位与 MttVDD 虚拟扩展屏；并保留免驱 RLE565 轻量模式。
- **横竖屏电脑性能监控（`pc_monitor`）**：
  - 支持通过 USB RNDIS 实时展示主机 CPU、GPU、温度、内存、显存与网络速率，按键一键自由切换横屏与竖屏仪表板。
- **手机风纯板端 `bilibili` 客户端（`bilibili`）**：
  - 内置裁剪版 mbedTLS 2.28 LTS，支持扫码登录、双列带封面瀑布流推荐、搜索、详情页、Cedrus H.264 硬解播放与滚动弹幕，配合桌面工具箱免配置反向网络隧道即插联网。
- **拓竹 3D 打印机副屏监控（`bambu_panel`）**：
  - 支持竖屏完整仪表盘（实时进度、层数、喷嘴/热床/腔温、AMS 耗材槽与暂停/照明/速度控制）与横屏全屏实时相机 + 可移动悬浮 HUD；支持 A1/P1 本地 TLS:6000 相机与 X2D RTSPS H.264 经桌面工具箱实时硬解桥接（已在 F1C200s v0.6 + X2D 实机验证通过）。
- **ArkEPass B0.1 10 寸价签（800×1280 SSD2828）实验性预览支持（Experimental）**：
  - 通用固件新增 B0.1 硬件自动识别（SSD2828 `0x2828` 探测、跳过浮空 LRADC、PA1 GPADC1 电池采样、`76.2857 MHz` 60 Hz 时序与无缝 live handover）、原生 RGB565 扫描与 RNDIS 虚拟网卡遥控（含板端 `http://192.168.7.1/` 内置虚拟按键）。
  - *注：B0.1 当前为实验性预览支持，大屏原生高分排版、高清素材与深度适配将在后续版本继续完善。*

### 修复与优化
- **移除电源键短按弹出主菜单行为 (`port/next_ui/screen_manager_next.c`)**：播放主界面短按电源键不再误弹菜单，仅在菜单/应用打开时收起界面；长按电源键保持关机/重启确认弹窗。
- **对齐 F1C DEBE 寄存器 VBlank 原子提交 (`bsp/suniv/bsp_disp.c`, `bsp/suniv/bsp_panic_screen.c`)** 与 **非 384 宽屏幕水平安全偏移归零 (`bsp_disp_get_safe_offset_x`)**，避免宽屏/360 宽屏幕 12px 偏移。
- **免配置反向网络隧道 (`port/net_service.c`, `tools/flasher_gui/pcmon_proto.go`)**：彻底摆脱 Windows ICS 共享与防火墙拦截，B 站、拓竹云与 X2D 局域网摄像头均可即插即通。

## [1.0.2] - 2026-12-20

### 新增特性
- **RAM 辅助 10 倍极速烧录引擎（单台 ~95 秒 → ~8 秒）与整片 Flash 擦除**：
  - `ArkEPass-Flasher.exe` 与 Stage-1.5 中文 Bootloader 新增 `RFJ1` 内存辅助极速烧录协议：通过 `xfel ddr` + USB 高速直传 `.epu` 通用包与 Bootloader 至板载 DRAM（`0x80008000` / `0x81008000`，同时兼容 32 MiB F1C100s 与 64 MiB F1C200s），再由板端 600 MHz CPU + 50 MHz SPI0 直接完成 **全片 SPI-NAND 擦除（自动跳过出厂坏块）→ 写入 SPL A/B + Bootloader + Slot A → 50 MHz Dual-RX 全量 CRC32 回读校验 → 自动重启**，屏幕同步实时显示中文烧录进度条。
  - 经典慢速 FEL 模式及命令行脚本（`flash-windows.bat` / `flash_universal.py`）的「首次全新烧录」同步修正为整片擦除整个 SPI-NAND（`0x0 .. 全片实际容量`），彻底清除旧系统残留分区。
- **烧录工具新增「批量预配置烧录」产测流水线**：
  - `ArkEPass-Flasher.exe` 新增「批量预配置烧录」标签页，支持在 PC 端预先选定主板版本（`v0.2 ~ v0.6`）、6 款屏幕驱动、红蓝反转与首次开机行为（默认 **「跳过硬件向导 → 直进快速上手」**）；烧录时由板端自动格式化干净的 80 MiB 数据区并预写入 `syscfg`，重启后直接点亮目标屏幕进入「快速上手」教程。
  - 支持「自动连刷模式」（插入进入 FEL 模式的通行证即自动 8 秒极速烧录 + 校验 + 重启，拔下换下一台自动续刷）并实时统计成功/失败台数。

### 修复与优化
- **修复 F1C100s（32 MiB DDR1）无法播放 720p 素材问题 (`arch/arm926/mmu.c`, `port/mediaplayer_rtos.c`)**：将 32 MiB 芯片运行时内存划分优化为 `18 MiB Cacheable RAM + 14 MiB Non-Cacheable DMA (0x81200000..0x81FFFFFF)`，并在低内存高清解码时自适应裁剪 Cedrus 捕获帧缓冲数量（`4 ~ 6` 帧且 OOM 自动降帧重试），彻底消除 720×1280 播放 `DMA pool OOM`。
- **修复「快速上手」App 芯片识别错误 (`port/epass_apps/quick_start_next.c`)**：改为动态读取 `plat_soc_get_info()`，如实显示 `F1C100s (32M)` 或 `F1C200s (64M)`，不再写死为 `F1C200s`。
- **修复首次「快速上手」点击“开始使用通行证”后误弹扩列图问题 (`port/key_rtos.c`)**：在原生 App 退出解除按键静音时加入物理松键等待锁存（`s_wait_release`），必须检测到手指松开 `KEY3` 后才响应下一次按键，彻底根治所有 App 退出时的按键穿透。

## [1.0.1] - 2026-12-20

### 新增特性
- **Stage-1.5 引导程序全面中文化（4-bit 抗锯齿字库）与主板版本切换**：
  - 新增构建期字库生成器 `tools/gen_bl_font.py`，基于 `SourceHanSansSC-Regular-opt.otf` 自动抽取全部界面汉字生成 14px 正文与 19px 标题 4-bit 抗锯齿点阵（零缺字构建拦截），全面本地化主菜单、维护子菜单、`EPASS-BOOT` USB 救砖虚拟盘、刷写进度条与 FEL/关机提示（体积仅 `229 KiB`，56 ms 从 TF 卡或 26 ms 从 SPI-NAND 启动）。
  - 维护与显示工具子菜单新增 **`1. 主板版本: v0.2 / v0.3 / v0.5 / v0.6（实时生效并保存）`**，与屏幕驱动、红蓝通道反转统一支持实时重初始化屏幕并持久化保存至 `syscfg`；串口同步补齐 `board <v0.2|v0.3|v0.5|v0.6>` 与 `screen <name>` 盲配命令。
- **TF 卡首次启动全容量自适应扩容与引导区无损格式化**：
  - 首次挂载 `epass-sdcard.img` 出厂 `40 MiB` FAT32 数据区时，自动保留 `0..12 MiB` 引导区（MBR / SPL / RTOS / Bootloader 零触碰），约 1.7 秒内将分区 1 扩展至整张 TF 卡实际物理容量并按容量自适应 FAT32 簇大小（支持 32 GB ~ 2 TB SDXC；实机 32 GB TF 卡自动从 `39 MiB` 扩容至 **`29,793 MiB`**），后续重启自动跳过零损数据。
  - 「系统维护 → 格式化 TF 卡」同步升级为保留引导区的全容量安全重建。
  - **数据盘容量自动换算 GB / MB**：统一设置设备页、系统维护总览、快速上手、启动日志与串口 `df` 的容量显示逻辑，达到 `≥ 1 GB` 时自动换算为 `GB`（如 `29.1/29.1 GB`），小于 `1 GB` 仍保留 `MB`（如 `80/80 MB`）。
- **Windows 中文图形化烧录软件 `ArkEPass-Flasher.exe` 与完整 `libusb-1.0.dll` / `Zadig` 打包**：
  - 新增纯原生零依赖 Windows 中文桌面烧录软件 **`ArkEPass-Flasher.exe`**（Go 1.24 原生 Win32，免安装 Python 或任何运行库，支持高分屏 DPI 自适应与深色界面），提供 **SPI-NAND 一键烧录**（实时自动探测 FEL 芯片与闪存、自动解析 `.epu`/`.epfw`、首次全新烧录/保留数据升级、进度条与 100% SHA-256 逐字节回读校验）、**TF / SD 卡系统制作**（严格仅列出 USB 读卡器防误刷系统盘，支持 `.img` 与 `.img.zip` 免解压直写并回读校验）以及 **设备检测与一键启动 Zadig 驱动助手**三大标签页。
  - 修复此前发行版 `ArkEPass-RTOS-Flash-Toolkit` 漏打包 `libusb-1.0.dll` 导致运行报错的问题：CI 现完整提取并打包 `xfel.exe`、`libusb-1.0.dll` 与 `Drivers/zadig-2.9.exe`，并在打包阶段强制校验缺文件拦截；命令行备用脚本 `flash-windows.bat` / `flash-linux.sh` 与 `FLASH_GUIDE.md` 同步全面汉化。
- **TF 卡镜像内置 Stage-1.5 Bootloader 与 `Boot=TF/SD` 标识**：`epass-sdcard.img` 在 `LBA 20480`（`10 MiB` 偏移）嵌入独立中文 Bootloader；即使插入 TF 卡，`reboot bootloader` 与按键触发均优先进入 TF 卡内置 Bootloader，空 SPI-NAND 设备也可纯靠 TF 卡进入救砖与引导界面。

### 修复与稳定性
- **修复全志 suniv MMC0 控制器时钟与采样相位 Bug (`bsp/suniv/bsp_mmc.c`)**：
  1. 在控制器复位与首次 `mmc_update_clk()` 之前预先使能 `CCU_MMC0_CLK_REG (BIT 31)`，彻底解决 MMC0 初始化超时 (`init rc=-1`) 问题。
  2. 在 `OSC24M / 1`（`24 MHz`, `div=1, n=0`）直通分频下将采样相位修正为 `oclk_dly=0, sclk_dly=0`（避免写入 `sclk_dly=5` 导致 `CMD17` `RESP_ERR / RTO`），实机 32 GB SDHC 24 MHz 4-bit 读写校验 100% 通过。
- **修复 `epass-sdcard.img` FAT32 分区规范问题 (`tools/pack_images.py`)**：将数据区调整为 `40 MiB`（`spc=1`，`80,628` 簇 `≥ 65,525`）并写入 `EPASS-SD` 卷标，解决 Windows 提示格式化与 FatFs `FR_NO_FILESYSTEM` 无法挂载 `0:` 的问题，挂载 `0:` 时自动初始化 `assets/`、`apps/`、`dispimg/`、`update/` 等标准目录。
- **修复 Bootloader / SPL 读取 TF 卡固件尾块越界 Bug (`bootloader/bl_main.c`, `spl/spl_main.c`)**：修正非 512 字节整数倍尾块长度计算（`rem / 512` 向下取整），实机验证 TF 卡纯 BROM 冷启（`1273 ms`）与 Bootloader `boot sd` 链式启动（`729 ms`）均 100% 通过 CRC32 校验。
- **修复 F1C100s（32 MiB DDR1）烧录后无法启动问题（实现 F1C100s / F1C200s 单固件通用运行时内存自适应）**：
  1. **芯片 ID 通用匹配 (`port/bootctrl.c`, `tools/pack_images.py`, `tools/flash_universal.py`)**：`epass-fw.epfw` 与 `epass-bootloader.epfw` 默认打标为 `EPASS_SOC_ANY_F1C (0x00166300)`，且 SPL/OTA 校验放行整个 suniv F1C 家族（`0x001663xx`），彻底解决 F1C100s 上 SPL 因 `0x00166302 != 0x00166301` 拒载固件的问题（同时继续严格拦截 D1s 等异构芯片）。
  2. **运行时 32 MiB / 64 MiB 动态 MMU、堆与 DMA 池布局 (`arch/arm926/mmu.c`, `syscalls.c`, `bsp_dma_pool.c`, `bsp_panic_screen.c`, `ui_backend_next.c`)**：启动期依据 SPL `boot_handoff`（无 SPL 直启时辅以硬件 +32 MiB 地址回绕探测）自动划分内存：F1C200s（64 MiB）保持 `48 MiB Cacheable RAM + 16 MiB DMA @ 0x83000000`；F1C100s（32 MiB）自动切换为 `22 MiB Cacheable RAM (0x80008000..0x815FFFFF) + 10 MiB Non-Cacheable DMA (0x81600000..0x81FFFFFF)`，杜绝 32 MiB 上 DMA 越界回绕踩踏内存。
  3. **SPL DRAM 自适应降频回退 (`spl/spl_dram.c`)**：204 MHz 初始化后增加多区间稳定性校验，若部分 F1C100s SIP 颗粒在 204 MHz 校验不通过，自动回退至保守的 156 MHz 规范频率。
- **修复每次开机误入 Bootloader 问题 (`spl/spl_main.c`)**：ArkEPass v0.6 电源键 (`KEY0`) 对应 LRADC `raw=0`（同时也是冷启未稳定时的复位值），此前 SPL 按键触发条件包含 `raw=0` 导致正常按电源键开机即误入 Bootloader；现已限定仅在按住非电源功能键（`raw 9..50` 且连续两次稳定采样差值 `≤ 3`）时进入 Bootloader，日常正常开机直达系统。
- **修复仅向 TF 卡上传干员素材却在 Flash 与 SD 同时重复显示的问题 (`port/vfs_storage.c`)**：严格隔离 `/mnt/epass-data`（始终映射至板载 SPI-NAND `1:`）与 `/sd`（始终映射至外置 TF 卡 `0:`），彻底避免插卡时 PRTS 扫描两次同一张 TF 卡并把 SD 素材误标为板载 Flash 素材。
- **修复设备信息与系统维护界面误报启动源与存储标签问题 (`port/next_ui/ui_backend_next.c`, `port/epass_apps/sysmaint_next.c`, `screen_sysinfo.c`)**：依据真实 `epass_boot_handoff_get()->boot_src` 准确显示当前引导方式（`TF / SD 卡冷启` vs `SPI-NAND 槽 A/B`），并将存储双卡片清晰标识为「板载闪存」与「外置 TF 卡」，插卡冷启一目了然。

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
