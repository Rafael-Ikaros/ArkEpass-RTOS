# ArkEPass RTOS 云端干员素材库（`store-operators`）

本分支是 [`Rafael-Ikaros/ArkEpass-RTOS`](https://github.com/Rafael-Ikaros/ArkEpass-RTOS) 的**独立内容孤儿分支（orphan branch）**，与 `main` 主线固件代码历史完全隔离。

ArkEPass 桌面工具箱（Windows）与 Android 伴侣 App（EP设备管理器）会自动拉取本分支根目录的 `index.json`，展示卡片预览图、作品分类与标签，并支持一键下载、SHA-256 校验、通过 USB EPM 推送至板载 Flash（`1:/assets/<op_id>/`）或 TF 卡（`0:/assets/<op_id>/`）并热刷新 `prts reload`。

---

## 目录结构

```text
store-operators/
├── README.md
├── index.json                 # 由 CI 自动生成并校验，请勿手动编辑
└── operators/
    └── <op_id>/               # 目录名仅限 [a-zA-Z0-9._-]，长度 1~64，且须与 meta.json 的 id 一致
        ├── meta.json          # 必填：素材元数据（见下方完整规范）
        ├── preview.png        # 推荐：封面预览图（支持 preview.png / .jpg / .jpeg / .webp）
        └── pack.zip           # 途径一：直接提交 <= 15 MB 压缩包（途径二大包可不放此文件，改填 download_url）
```

> **提示**：合并 PR 后，仓库 GitHub Actions 会自动运行 `tools/gen_store_index.py --kind operators` 校验压缩包安全性与 `epconfig.json` 并刷新根目录 `index.json`，**请勿在 PR 中手动修改 `index.json`**。

---

## 三种投稿途径

### 途径一：普通素材包直接提 PR（推荐，`pack.zip ≤ 15 MB`）

适合 360×640 标准分辨率或体积在 **15 MB 以内**的素材包：

1. Fork 本仓库，切换到 `store-operators` 分支；
2. 在 `operators/<op_id>/` 下放入 `meta.json`、`preview.png` 与 `pack.zip`；
3. 向 `Rafael-Ikaros/ArkEpass-RTOS` 的 **`store-operators` 分支**发起 Pull Request；
4. 等待自动校验（CI 会自动检查 `meta.json` 合法性、zip 路径安全、`epconfig.json` 存在性并计算 `size`/`sha256`）；合并后即刻在工具箱可见。

### 途径二：高清大包双轨外链 PR（`pack.zip > 15 MB`）

适合 720×1280 高分屏、高码率或长动画素材包（避免 `.git` 仓库历史膨胀）：

1. 将打包好的 `.zip` 上传至稳定的公开直链托管位置（推荐本仓库专用 Release `operator-packs`，或你自己的 GitHub Release 附件）；
2. 计算该 `.zip` 文件的精确字节数（`size`）与 64 位小写 `SHA-256`（`sha256`）：
   - Windows PowerShell：`(Get-FileHash .\pack.zip -Algorithm SHA256).Hash.ToLower()`
   - Linux / macOS：`sha256sum pack.zip`
3. 在 `operators/<op_id>/` 下仅提交 `meta.json` 与 `preview.png`（不提交 `pack.zip`），在 `meta.json` 中填写 `download_url`、`size`、`sha256`、`file_count`、`uncompressed_size`；
4. 向 `store-operators` 分支发起 Pull Request，合并后客户端会自动通过加速镜像（若配置）拉取并强校验 `SHA-256`。

### 途径三：不会 Git？直接通过 GitHub Issue 表单投稿

如果你不熟悉 Git / Pull Request：

1. 打开仓库的 **[新建干员 / 角色素材投稿 Issue](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/issues/new?template=operator_submission.yml)**；
2. 按表单填写角色名称、一级作品分类、分辨率、作者署名，并直接将 `.zip` 与预览图拖入文本框（或附公开网盘/直链）；
3. 勾选版权与社区收录授权声明后提交，维护者审核验证后会代为整理上架至 `store-operators`。

---

## `meta.json` 完整字段规范与示例

### 示例 A：普通包（途径一，同目录含 `pack.zip`）

```json
{
  "id": "amiya_guard",
  "name": "阿米娅（近卫）",
  "code_name": "AMIYA",
  "faction": "明日方舟",
  "author": "YourName",
  "desc": "60fps 硬解优化版，含精二立绘与入场动画。",
  "version": "1.0.0",
  "resolution": "360x640",
  "storage_hint": "flash",
  "tags": ["罗德岛", "近卫", "精二", "入场动画"],
  "pack_file": "pack.zip",
  "preview_file": "preview.png"
}
```

### 示例 B：高清大包双轨外链（途径二，不提交 `pack.zip`）

```json
{
  "id": "lappland_alter_720p",
  "name": "荒芜拉普兰德",
  "code_name": "LAPPLAND",
  "faction": "明日方舟",
  "author": "YourName",
  "desc": "720x1280 高分屏 60fps 版本，建议推送至 TF 卡。",
  "version": "1.0.0",
  "resolution": "720x1280",
  "storage_hint": "sd",
  "tags": ["叙拉古", "术师", "高分屏", "入场动画"],
  "preview_file": "preview.png",
  "download_url": "https://github.com/Rafael-Ikaros/ArkEpass-RTOS/releases/download/operator-packs/lappland_alter_720p-v1.0.0.zip",
  "size": 24681234,
  "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
  "file_count": 6,
  "uncompressed_size": 25104896
}
```

### 字段说明

| 字段 | 必填 | 说明 |
|---|---|---|
| `id` | 是 | 唯一目录 ID，必须与 `operators/<op_id>` 目录名完全一致，仅允许 `[a-zA-Z0-9._-]`（1~64 字符） |
| `name` | 是 | 展示在素材库卡片的主标题（角色 / 干员名称） |
| `code_name` | 否 | 英文代号或副标题，展示在卡片右上角 |
| `faction` | 推荐 | **一级作品分类**（请严格从下方标准清单中选取，供工具箱顶部分类筛选） |
| `author` | 推荐 | 素材作者署名 |
| `desc` | 否 | 一句话简介（建议 ≤ 60 字） |
| `version` | 否 | 语义化版本号（默认 `"1.0.0"`） |
| `resolution` | 推荐 | 目标分辨率，如 `"360x640"`、`"720x1280"`、`"480x854"` |
| `storage_hint` | 否 | 建议安装介质：`"flash"`（板载 SPI-NAND）或 `"sd"`（外置 TF 卡） |
| `tags` | 否 | 字符串数组，填写细分阵营、职业、皮肤或特性标签（若为独立主题/开机动画包可附加 `"theme"` / `"bootanim"`） |
| `pack_file` | 否 | 仓内压缩包文件名，默认 `"pack.zip"` |
| `preview_file` | 否 | 仓内封面预览图文件名；省略时自动查找 `preview.png` / `.jpg` / `.jpeg` / `.webp` |
| `preview_url` | 否 | 外部预览图链接（无仓内预览图时可选） |
| `download_url` | 二选一 | 双轨大包外链下载 URL（与仓内 `pack.zip` 至少提供其一） |
| `size` / `sha256` | 外链必填 | 双轨外链包的字节大小与 64 位十六进制 SHA-256（仓内 `pack.zip` 由脚本自动计算） |
| `file_count` / `uncompressed_size` | 否 | 双轨外链包内文件数与解压后总字节数（仓内 `pack.zip` 自动统计） |

---

## `pack.zip`、`epconfig.json` 与预览图规范

1. **压缩包结构（严格校验）**：
   - `epconfig.json` 必须位于压缩包根目录，或全部文件统一位于**单个顶层子目录**内（例如 `amiya_guard/epconfig.json` + `amiya_guard/loop.mp4`）；
   - 严禁包含 `..` 路径穿越、以 `/` 或盘符（如 `C:`）开头的绝对路径，以及空压缩包；
   - 打包时请尽量清理 `.DS_Store` / `__MACOSX` 等系统冗余文件。
2. **视频与配置文件建议**：
   - 必含 `epconfig.json` 与循环视频 `loop.mp4`（可选 `intro.mp4`、图标/背景图等）；
   - 视频建议使用 **H.264（Baseline / Main Profile，无 B 帧或少参考帧，YUV420P）** 编码以获得全志硬件解码器（Cedrus）最佳 60fps 流畅度与低内存占用；
   - 360×640 标准屏建议宽度不超过 `360`（或 16 像素对齐的 `368`），码率控制在 `1.5~4 Mbps` 兼顾画质与 Flash 空间。
3. **预览图规范（`preview.png` / `preview.jpg` / `preview.webp`）**：
   - 推荐尺寸：竖屏比例（如 `360×640` 或 `270×480`），单张体积建议 **`≤ 300 KB`**（推荐 WebP 或压缩后的 JPG/PNG），以加快工具箱与手机端加载速度。

---

## 一级作品分类标准清单（`faction` 字段）

为确保客户端顶部分类筛选栏整洁统一，`meta.json` 中的 `faction` 字段请统一使用以下 8 个一级分类之一（细分阵营、职业或皮肤请写在 `tags` 数组中）：

1. `明日方舟`
2. `蔚蓝档案`
3. `崩坏·星穹铁道`
4. `原神`
5. `鸣潮`
6. `绝区零`
7. `动漫与其他二游`
8. `其他与二创`

---

## 版权与社区准则

- 投稿内容须为本人原创或已取得原作者明确再分发授权；
- 请勿上传涉政、色情、恶意篡改文件或其他违反法律法规及 GitHub 服务条款的内容；
- 若发现素材存在版权争议，请通过 Issue 联系维护者，核实后将第一时间下架处理。
