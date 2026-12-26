# 干员素材制作与投稿指南

本指南介绍如何准备能在通行证上以 60 FPS 流畅硬解的干员素材包、如何通过四端工具导入设备，以及如何投稿到官方 1,180+ 云端干员素材库。

- 快速跳至：[1. 素材目录与视频规格](#1-素材目录与视频规格) · [2. 四种本地导入方式](#2-四种本地导入方式) · [3. 投稿到云端干员库](#3-投稿到云端-1180-干员库) · [4. 本地校验与排查](#4-本地校验与常见排查)

---

## 1. 素材目录与视频规格

每位干员在设备上占用一个独立文件夹，存放在板载 Flash 的 `1:/assets/<干员ID>/` 或 TF 卡的 `0:/assets/<干员ID>/`：

```text
<干员ID>/
├── epconfig.json      # 必填：干员信息、视频路径与叠加层配置（兼容 v1 / v2 / v3）
├── loop.mp4           # 必填：主循环展示视频
├── intro.mp4          # 选填：切入过渡视频
├── icon.png           # 选填：干员列表图标
└── ...                # 选填：自定义贴图 / 阵营徽章
```

### 视频编码与存储位置建议

| 规格版本 | 推荐分辨率与体积 | 推荐存放位置 |
| --- | --- | --- |
| **360p 轻量版** | `360×640`，建议 ≤ 15 MB | **板载 Flash**（`1:/assets/`） |
| **720p 高清版** | `720×1280`，通常 15~50 MB | **外置 TF 卡**（`0:/assets/`） |

> [!TIP]
> 为保证硬件解码零卡顿，视频请使用 **H.264（AVC）Baseline / Main Profile**、**YUV420P（8-bit）** 像素格式，帧率 `30 ~ 60 fps`、码率 `1.5 ~ 3.5 Mbps`，尽量减少 B 帧与过多参考帧。若编码宽度做了 16 像素对齐（如 `368×640`），固件会自动裁切黑边居中显示。

---

## 2. 四种本地导入方式

### 桌面工具箱（Windows / Linux）
- 切换到 **「干员素材库」** 页，可在线搜索 1,180 个云端干员一键推送，也可直接拖入本地 `.zip` 素材包；推送完成后自动热刷新干员列表，无需重启设备。

### WebUSB 在线管理页（Chrome / Edge）
- 打开 **「3. 云端干员素材库」** 页，支持云端筛选浏览与本地 `.zip` 拖拽导入（浏览器内自动解压、校验 `epconfig.json` 后分块推送并热刷新）。

### Android 配套端（EP设备管理器）
- 通过 USB OTG 连接后，在 **「资源 → 干员」** 页直接拉取云端素材或选择手机本地 `.zip` 推送。

### MTP 模式直拷
- 在设备 **设置 → USB 模式** 切到 **文件传输（MTP）**，把解压好的干员文件夹直接拷入 `assets/` 目录即可。

---

## 3. 投稿到云端 1,180+ 干员库

云端素材库托管在独立分支 `store-operators`。所有干员目录名 `<op_id>` 仅允许字母、数字及 `.` `_` `-`（1~64 位），且须与 `meta.json` 内的 `id` 一致。

### 官方 8 大标准分类（`faction` 字段）
> `明日方舟` · `蔚蓝档案` · `崩坏·星穹铁道` · `原神` · `鸣潮` · `绝区零` · `动漫与其他二游` · `其他与二创`

细分阵营、皮肤或角色标签请统一写在 `tags` 数组中。

### 通道一：免 Git 表单投稿（最简单，适合所有创作者）
- 前往仓库的 [干员素材投稿表单](https://github.com/Rafael-Ikaros/ArkEpass-RTOS/issues/new?template=operator_submission.yml)，按提示填写角色名、所属分类、分辨率与作者署名，直接拖入压缩包或附上公开下载链接即可，由维护者审核上架。

### 通道二：小包直接提 PR（`pack.zip ≤ 15 MB`）
1. Fork 仓库并切换到 `store-operators` 分支。
2. 新建目录 `operators/<op_id>/`，放入 `meta.json`、`preview.png`（建议竖屏且 ≤ 300 KB）和 `pack.zip`。
3. 向 `store-operators` 分支发起 Pull Request（**无需手动改根目录 `index.json`**，合并后由 CI 自动刷新）。

### 通道三：高清大包外链 PR（`pack.zip > 15 MB`）
1. 将大体积 720p 素材 `.zip` 上传至稳定的公开 HTTPS 直链（如你自己的 GitHub Release）。
2. 在 `operators/<op_id>/` 中只提交 `meta.json` 与 `preview.png`，并在 `meta.json` 中填写 `download_url`、`size`（字节数）与 64 位小写 `sha256`。

<details>
<summary>查看 <code>meta.json</code> 标准模板（点击展开）</summary>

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
  "tags": ["罗德岛", "近卫", "精二"],
  "pack_file": "pack.zip",
  "preview_file": "preview.png"
}
```

</details>

---

## 4. 本地校验与常见排查

提交 PR 前可用仓库自带校验脚本一键自检（零报错即表示 CI 必过）：

```bash
python3 tools/gen_store_index.py \
  --kind operators \
  --root /path/to/store-operators \
  --repo Rafael-Ikaros/ArkEpass-RTOS \
  --branch store-operators \
  --check
```

<details>
<summary>常见素材导入报错排查（点击展开）</summary>

- **提示找不到 `epconfig.json`**：确认 `epconfig.json` 位于 `.zip` 根目录或**唯一一层子目录**内，不要多套一层冗余目录，且不要包含 `..` 路径。
- **导入后黑屏不播放**：检查视频是否误用了 10-bit 编码（如 HEVC 或 H.264 High 10）；可在客户端 CLI 终端输入 `prts status` 查看解码器实时状态。
- **提示板载空间不足**：将客户端顶部目标切换为 **TF 卡（`0:/assets/`）**，或在「设备文件管理」中删除不再使用的旧干员目录。

</details>

---

**下一步阅读**：[用户使用手册 →](User-Manual.md) · [第三方应用开发 →](Third-Party-App-Guide.md)
