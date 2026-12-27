# ArkEPass RTOS 官方文档

**ArkEPass RTOS** 是专为全志 F1C100s / F1C200s 明日方舟电子通行证与 B0.1 10 寸价签打造的独立实时系统固件。它彻底告别漫长的 Linux 启动，带来**秒级冷启、60 FPS 硬件视频播放、内置隔离式物理安全密钥（类 YubiKey 5 + 离线账户密码库）、防变砖免拆机 A/B 升级**，以及跨 Windows / Linux / Android / 浏览器的全平台管理生态。

- 快速跳至：[v1.4.1 最新亮点](#v141-最新亮点) · [你想做什么？](#你想做什么) · [管理客户端怎么选？](#管理客户端怎么选) · [两大云端资源库](#两大云端资源库)

---

## v1.4.1 最新亮点

- **内置隔离式物理安全密钥与离线账户密码库**：内置「安全密钥」应用，切换纯双接口 USB HID（FIDO2 `CTAPHID` + Boot 键盘）并全局硬锁串口/HTTP；支持 CTAP2.1 Passkey / `hmac-secret` / `CredentialManagement`、**RFC 9106 Argon2id v1.3**（8 MiB × 3 轮抗 GPU）、可选 6~24 位字母+数字+符号增强口令、64 组离线加密账户密码库一键自动填表与跨设备备份 `passvault.enc`、8 槽 32 位静态高熵密码及 TOTP/HOTP 双模验证码（详见 [用户使用手册 · 物理安全密钥](User-Manual.md#5-内置物理安全密钥与离线账户密码库)）。
- **60 FPS 莉莉丝互动桌宠与选装扩展包 (`data_packs`)**：应用商店新增 60 FPS Cedrus 硬解桌宠 `lilith_pet`（基础核心包 + 13 套主题穿搭按需选装，推荐存 TF 卡），全端商店支持 `data_packs` 扩展包递归下载与 SHA-256 校验。
- **干员素材库真分页与 HG4274 屏驱修复**：桌面/Android 端干员库升级后端 `/api/store/operators/page` 真分页（24/48 每页、懒加载 + 6 路并发限流 + 24h 缓存），同时修复 HG4274 (GC9503) 9-bit SPI 保持时间导致的噪点与偶发闪烁。

---

## 你想做什么？

### 1. 我刚拿到设备，想刷机、连电脑、日常使用
- 阅读 **[用户使用手册](User-Manual.md)**：选对标准版或大屏精简版固件，掌握 8 秒极速线刷、TF 卡冷启、主界面按键锁、四种 USB 模式、四端管理软件与救砖方法。

### 2. 我想导入干员，或投稿自制干员素材
- 阅读 **[干员素材制作与投稿指南](Operator-Assets-Guide.md)**：了解素材包目录结构与 360p/720p 视频编码建议，掌握四端本地导入与向云端 1,180+ 干员库投稿的三条通道（支持免 Git 表单投稿）。

### 3. 我想给通行证开发小游戏或原生工具
- 阅读 **[第三方应用开发指南](Third-Party-App-Guide.md)**：了解 `.epapp` 动态应用如何运行，在 `epass_game` 60 FPS 像素游戏框架与 LVGL 9.6 界面框架之间选型，并完成编译、真机测试与商店上架。

### 4. 我想直接让 AI 编程助手帮我写 `.epapp`
- 阅读 **[AI 编程助手 SDK 指南](SDK-AI-Development-Guide.md)**：一键复制系统提示词给 Claude / Gemini / Cursor / Codex，内含架构红线、345 个真实导出符号速查与两套经真机交叉编译验证的单文件模板。

### 5. 我想深入研究固件底层与参与贡献
- 阅读 **[系统架构文档](Developer-Architecture.md)**：查阅 F1C100s / F1C200s 内存划分、128 MiB SPI-NAND 分区图、显示与硬解管线、USB/Wi-Fi 协议栈及本地双版编译方法。

---

## 管理客户端怎么选？

| 你的设备 | 推荐工具 | 特点 |
| --- | --- | --- |
| **Windows 电脑** | `ArkEPass-Desktop-Win64-*.zip` | 功能最全：8 秒线刷、批量连刷、投屏、OTA |
| **Linux 电脑** | `ArkEPass-Desktop-Linux-amd64-*.tar.gz` | 纯 Go 免依赖，原生支持 USB 管理与 FEL 线刷 |
| **Android 手机** | `ArkEPass-Android-*.apk` | 随身 OTG / Wi-Fi 管理，内置自动更新 |
| **macOS / Chromebook** | [WebUSB 在线管理页](https://rafael-ikaros.github.io/ArkEpass-RTOS/) | 浏览器即开即用，免安装直连设备 |

> [!TIP]
> **不想安装任何软件？** 在 Windows、macOS、Linux 或 Chromebook 上用 **Chrome / Edge** 打开 [WebUSB 在线管理页](https://rafael-ikaros.github.io/ArkEpass-RTOS/)，插上数据线即可直接校时、遥控、装应用、推干员和执行免拆机 OTA 升级。

---

## 两大云端资源库

所有四端管理工具均内置国内镜像加速，可直接在线拉取以下两座独立内容仓库：

### 云端应用商店（`store-apps`，共 13 款官方 `.epapp`）
- **桌宠与互动**：`lilith_pet`（60 FPS 莉莉丝桌宠，支持 5 档作息与 13 套主题穿搭 `data_packs` 选装扩展包）
- **工具与副屏**：`bambu_panel`（拓竹副屏）、`usb_cast`（60 FPS USB 副屏投屏）、`pc_monitor`（电脑性能监控）
- **影音与阅读**：`bilibili`（硬解客户端）、`video_player`（视频播放器）、`image_viewer`（图片查看器）、`ebook_reader`（电子书阅读器）
- **游戏与演示**：`flappy_bird`、`game_2048`、`snake`（贪吃蛇）、`tetris`（俄罗斯方块）、`epniccc`（ST-NICCC 3D 多边形演示）

### 云端干员素材库（`store-operators`，共 1,180 个素材包）
- 覆盖 **8 大分类**，提供 **360p 轻量版**（推荐存板载 Flash）与 **720p 高清版**（推荐存 TF 卡），客户端支持 **每页 24 / 48 条后端真分页**、搜索防抖、预览图懒加载与一键推送热刷新。

---

**下一步阅读**：[用户使用手册 →](User-Manual.md) · [干员素材制作与投稿 →](Operator-Assets-Guide.md)

<sub>本文档存放于主仓库 <code>docs/wiki/</code>，每次推送 <code>main</code> 分支时自动同步至 GitHub Wiki。</sub>
