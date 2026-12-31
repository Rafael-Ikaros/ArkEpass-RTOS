# `gal_launcher` — ArkEPass 视觉小说启动器（KAG3 / XP3）

面向 ArkEPass-RTOS（F1C100s / F1C200s）的独立 `.epapp` 视觉小说启动器，支持横屏（640×360）阅读、50 槽存档 + 自动存档、历史记录回看、标题/后日谈独立按钮菜单与 CG 鉴赏。

## 架构说明

- **`gal_launcher.c`**：LVGL 9 界面、文件浏览器与横屏游戏主循环，统一通过官方 `hal_input`（`hal_input_init` / `hal_input_next_event`）处理四键输入与防穿透保护，完整适配全板型硬件按键、PC 模拟器与 ADB 虚拟按键。
- **`gal_engine.{c,h}`**：无头 KAG3 / `story.json` 脚本解析与演出状态机。
- **`gal_vfs.{c,h}` / `xp3.{c,h}` / `vendor/miniz/`**：XP3 归档与解包文件夹双后端只读虚拟文件系统（内嵌精简 `miniz_tinfl` 解压器）。
- **`gal_enc.{c,h}` / `gal_enc_tables.h`**：Shift-JIS / UTF-16 / UTF-8 文本转码。
- **`gal_fs.{c,h}`**：目录与临时文件管理走标准 POSIX（`mkdir` / `unlink`），文件写入复用主仓实时 `port/ffconf.h` 与 FatFs `FIL` ABI。
- **缓存与临时文件回收**：背景、立绘、菜单底图与标题按钮图切换及退出时自动配对执行 `lv_image_cache_drop()` 与 `.galcache` 临时文件清理，避免长时阅读造成缓存与磁盘泄漏。

## 游戏目录放置规范

将以下任一形式的游戏资源放入 SD 卡 `/sd/games/`（或板载 `/mnt/epass-data/`）：

```text
/sd/games/
├── my_novel.xp3                # 单个 XP3 归档（未加密）
└── my_unpacked_game/
    ├── story.json              # 或 KAG 脚本 + 资源文件
    └── ...
```

## 扩展中文字库（可选，商店默认勾选）

固件内置精简字库未涵盖部分生僻汉字（如 `柊 / 䌷 / 紬`）。通过云端商店安装 `gal_launcher` 时默认勾选 `gal_font` 数据包（`gal_font.otf`，约 2.4 MB，8195 码位 SourceHanSansSC 静态子集），仅由本应用按需加载，不修改系统字库。
