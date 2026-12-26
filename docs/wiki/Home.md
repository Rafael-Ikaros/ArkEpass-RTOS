# ArkEPass RTOS 官方文档中心

欢迎来到 **ArkEPass RTOS** 官方 Wiki！本 Wiki 以主仓库 `docs/wiki/` 目录为唯一真值源，并在推送至 `main` 分支后自动同步至 GitHub Wiki。

ArkEPass RTOS 是面向全志 **F1C100s / F1C200s (`suniv`, ARM926EJ-S)** 明日方舟电子通行证（`v0.2 ~ v0.6`）与 **B0.1 10 寸价签（800×1280）** 的独立实时操作系统固件，采用 **eGON.BT0 A/B SPL + 独立中文 Bootloader + FreeRTOS 11.3.3 + LVGL 9.6 + Cedrus VE 硬件视频解码 + 解耦式 `.epapp` 动态应用生态**。

---

## 按角色快速导航

| 你的角色 | 推荐阅读入口 | 核心内容 |
| --- | --- | --- |
| **普通用户** | [完整用户使用手册](User-Manual.md) | 硬件兼容矩阵、三大烧录方式、四键与主界面按键锁、四种 USB 模式、四端客户端用法、A/B OTA 与救砖排障 |
| **干员素材创作者** | [干员素材制作与投稿指南](Operator-Assets-Guide.md) | `epconfig.json` 与视频规范、360p/720p 存储建议、四端本地导入与向 `store-operators` 投稿的 3 条官方通道 |
| **第三方应用开发者** | [第三方 `.epapp` 应用开发指南](Third-Party-App-Guide.md) | `.epapp` 重定位原理、`epass_game` 与 LVGL 9.6 双开发范式、独立编译打包、真机推送测试与上架 `store-apps` |
| **底层固件开发者** | [开发者系统架构文档](Developer-Architecture.md) | F1C100s/F1C200s 内存布局、SPI-NAND A/B 分区图、DEBE/DEFE/Cedrus 管线与 Issue #22 规避、USB/Wi-Fi 栈与双版构建 |
| **AI 编程助手用户** | [ArkEPass `.epapp` SDK AI 开发指南](SDK-AI-Development-Guide.md) | 一键复制的 System Context 提示词、硬性架构红线、345 个真实导出符号速查表、两套可编译单文件模板与自检清单 |

---

## 全平台四大管理客户端

| 客户端 | 适用平台 | 获取与入口 | 核心能力 |
| --- | --- | --- | --- |
| **Windows 桌面工具箱** | Windows 10 / 11 (x64) | Release 产物 `ArkEPass-Desktop-Win64-*.zip` | 单文件 WebView2 工具箱；8 秒 RAM FEL 极速线刷、产测批量连刷、TF 卡写卡、ADB 免拆进 FEL、全通路 OTA、60 FPS 副屏投屏、性能监控、反向隧道、应用商店、干员库、自动/手动校时 |
| **Linux 纯 Go 桌面工具箱** | Linux (x86_64，零 CGO) | Release 产物 `ArkEPass-Desktop-Linux-amd64-*.tar.gz` | 原生 `usbfs` ioctl 直通 USB EPM 与 USB FEL 极速线刷（随附 `99-arkepass.rules` 与 `install-udev.sh`）、云端应用/干员管理、免拆机 OTA、自动/手动校时 |
| **Android 配套端（EP设备管理器）** | Android 8.0+ | Release 产物 `ArkEPass-Android-*.apk` | 基于 `gomobile` 复用同一套 Go 核心与 WebUI；支持 USB OTG（WinUSB EPM / OTG FEL）、局域网 Wi-Fi/RNDIS、内置 APK 更新下载器、应用/干员管理与免拆机 OTA |
| **WebUSB 在线管理页** | macOS / Linux / Chromebook / Windows（Chrome / Edge） | GitHub Pages 在线地址 `https://rafael-ikaros.github.io/ArkEpass-RTOS/`（源码见仓库 `web/`） | **零安装即开即用**；纯静态 WebUSB EPM 二进制协议直连，支持自动/手动校时、四向虚拟遥控、云端 12 款应用商店、1,180 个干员库、双盘符文件管理、本地 `.epu` A/B OTA 与 CLI 终端 |

---

## 两大云端内容分支（与 `main` 代码完全隔离）

- **`store-apps`（云端第三方应用商店 · 12 款官方动态 `.epapp`）**
  - 包含 `video_player`、`image_viewer`、`ebook_reader`、`usb_cast`、`pc_monitor`、`bilibili`、`bambu_panel`、`flappy_bird`、`game_2048`、`snake`、`tetris`、`epniccc`。
  - 每次正式发版由 CI 自动同步最新构建的 `.epapp` 包并校验刷新 `index.json`，支持全部四端客户端一键下载、SHA-256 校验、推送与卸载。
- **`store-operators`（云端干员素材库 · 1,180 个双清晰度素材包）**
  - 提供 360p 轻量版（适配板载 SPI-NAND Flash）与 720p 高清版（推荐外置 TF 卡），按 8 大一级作品分类组织，支持 PR 与免 Git 的 GitHub Issue 表单投稿。
