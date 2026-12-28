# ArkEPass RTOS 云端主题包商店 (`store-themes`)

本分支是 `Rafael-Ikaros/ArkEpass-RTOS` 的独立外置主题包孤儿支线，与 `main` 主线固件代码历史完全隔离。
固件仅内置默认 `prts` 主题；ArkEPass 桌面工具箱与 WebUSB 控制台会自动拉取本分支根目录的 `index.json`，支持官方与社区主题包的一键按需下载、SHA-256 校验、EPM 热推送至 `1:/themes/<id>/` 及 FEL 8 秒极速刷机写入。

## 目录结构与投稿规范

在 `themes/<id>/` 目录下放置以下文件并向 `store-themes` 分支提交 PR（`<id>` 仅允许 1..23 位小写字母、数字、下划线或连字符，匹配 `^[a-z0-9][a-z0-9_-]{0,22}$`）：

```text
themes/<id>/
├── meta.json     # 必填：id/name/author/version/description/is_dark/accent/easter_egg_name/launch_duration_ms/tags
├── preview.png   # 推荐：主题预览图（支持 png/jpg/jpeg/webp）
└── pack.zip      # 必填：扁平主题资源包（也可留空并在 meta.json 填写 download_url + size + sha256）
```

## `pack.zip` 与 `theme.json` 规范

- **解压总大小上限**：必须 `<= 7 MiB`（`7,340,032` 字节），以确保兼容 F1C100s 32 MiB DRAM 的 RFJ1/TPK1 极速烧录窗口；
- **文件数量与路径**：1..32 个扁平文件（允许包内顶层嵌套一层同名文件夹，禁止 `..` 路径穿越或绝对路径）；
- **必需清单**：至少包含 `theme.json` 或 `epconfig.json` 之一；
- **`theme.json` 字段示例**：
  - 基础：`id`, `name`, `code_tag`, `easter_egg_name`, `launch_duration_ms`, `is_dark`, `glass_opa`, `border_opa`, `tile_style` (`"dark"` / `"light"`)
  - 全局色板：`primary`, `primary_focus`, `warning`, `danger`, `danger_focus`, `success`, `accent`, `accent_secondary`, `neutral`, `muted`, `surface`, `info`, `on_accent`, `bg`, `text`
  - 开机画面：`splash_bg`, `splash_accent`, `splash_text`
  - 快速上手覆盖（可选嵌套 `qs` 对象）：`brand_tag`, `intro_lead`, `canvas`, `card`, `card_sub`, `border`, `track`, `accent`, `on_accent`, `accent_soft`, `sec`, `on_sec`, `sec_soft`, `ok`, `ok_soft`, `ink`, `muted`, `radius`, `stripe_h`, `bar_w`, `dual_stripe_mode`

## PR 自动校验

提交 PR 后 GitHub Actions 会自动运行 `tools/gen_store_index.py --kind themes --check` 校验 ID、JSON 合法性、zip-slip 安全性及 7 MiB 体积上限；合并后会自动更新 `index.json`，无需手动编辑 `index.json`。
