# 干员素材制作、导入与云端投稿指南

本指南面向希望自定义干员展示内容、或将自制素材投稿至官方云端干员素材库（`store-operators`）的创作者与用户。

---

## 一、干员素材包目录结构与 `epconfig.json`

每个干员素材在设备上对应独立文件夹，路径位于板载 Flash 的 `1:/assets/<op_id>/` 或外置 TF 卡的 `0:/assets/<op_id>/`：

```text
<op_id>/
├── epconfig.json      # 必填：素材元数据、视频/图片与叠加层配置（兼容 v1 / v2 / v3）
├── loop.mp4           # 必填：主循环展示视频（H.264 YUV420P）
├── intro.mp4          # 选填：切换入场过渡视频
├── icon.png           # 选填：干员列表缩略图标
└── ...                # 选填：背景图、阵营徽章、自定义贴图等
```

### 视频编码与分辨率建议（全志 Cedrus VE 硬解最佳实践）

- **编码格式**：H.264（AVC），**Baseline / Main Profile**，像素格式 **YUV420P**，关闭或减少 B 帧与过多参考帧以降低解码延迟与 DMA 占用。
- **360p 轻量版（推荐存板载 Flash `1:/assets/`）**：
  - 目标分辨率 `360×640`（若需 16 像素对齐可编码为 `368×640` 或 `384×640`，显示管线自动裁切黑边居中）；
  - 帧率 `30 ~ 60 fps`，码率 `1.5 ~ 3.5 Mbps`，单包建议控制在 **≤ 15 MB**，可在 111 MiB 板载数据区同时存放多位干员。
- **720p 高清版（推荐存外置 TF 卡 `0:/assets/`）**：
  - 目标分辨率 `720×1280`，适合 `boe_035` / `hsd_nv3052` 等高分屏；
  - 体积通常在 `15 ~ 50 MB`，建议通过客户端选择推送至 TF 卡。

---

## 二、四种本地导入方式与排障

1. **Windows / Linux 桌面工具箱**：切至「干员素材库」页，可在线检索 1,180 个云端干员一键推送，也可直接拖入本地 `.zip` 压缩包；传输完成后客户端自动执行 `prts reload` 热刷新，无需重启。
2. **Android 配套端（EP设备管理器）**：通过 USB OTG EPM 连接后，在「资源 → 干员」页一键拉取云端素材或导入手机本地 `.zip`。
3. **WebUSB 在线管理页（Chrome / Edge）**：进入「3. 云端干员素材库」页，支持云端浏览与本地拖入 `.zip`（内置纯 JS 解压器，自动校验 `epconfig.json` 后按 16 KiB 分块推送并执行 `prts reload`）。
4. **MTP 模式直拷**：在设备「设置 → USB 模式」切至 **MTP**，将解压好的干员目录直接复制到 `assets/<op_id>/`，拔线后在设备「干员列表」刷新即可。

### 常见素材问题排查

- **提示缺少 `epconfig.json`**：确认 `.zip` 中 `epconfig.json` 位于压缩包根目录或**唯一顶层子目录**内，且不存在 `..` 路径穿越或绝对路径。
- **视频黑屏或无法硬解**：核查视频是否为 10-bit（HEVC / H.264 High 10）或非 YUV420P 格式；可通过 USB 串口或客户端 CLI 终端运行 `prts status` 查看 `mp_status` 与解码状态。
- **板载 Flash 空间不足**：切至 TF 卡存储目标（`0:/assets/`），或在客户端「设备文件管理」清理不再使用的旧干员目录。

---

## 三、向 `store-operators` 云端素材库投稿（三条官方通道）

云端素材库位于本仓库独立的孤儿分支 `store-operators`（与 `main` 固件源码隔离），所有目录名 `<op_id>` 须匹配 `^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$` 且与 `meta.json` 中的 `id` 完全一致。

### 一级作品分类标准清单（`faction` 字段）

客户端顶部筛选栏统一采用以下 8 个一级分类（细分阵营、职业或皮肤请写在 `tags` 数组）：

`明日方舟`、`蔚蓝档案`、`崩坏·星穹铁道`、`原神`、`鸣潮`、`绝区零`、`动漫与其他二游`、`其他与二创`

### 通道 1：普通素材包直接提 PR（`pack.zip ≤ 15 MB`）

1. Fork 仓库并切换到 `store-operators` 分支；
2. 创建 `operators/<op_id>/` 并放入 `meta.json`、`preview.png`（建议竖屏且 `≤ 300 KB`）与 `pack.zip`；
3. 向 `store-operators` 分支发起 Pull Request（**请勿手动编辑根目录 `index.json`**，合并后由 CI 自动刷新）。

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

### 通道 2：不会 Git / 中大包投稿（GitHub Issue 表单）

直接使用本仓库内置的表单模板（`.github/ISSUE_TEMPLATE/operator_submission.yml`）发起 `[干员投稿]` Issue：
- 按表单填写角色名称、一级作品分类、分辨率、作者署名，直接拖入 `.zip` / 预览图或填写公开下载链接，并勾选原创/授权声明；
- 维护者审核校验后代为打包上架至 `store-operators`。

### 通道 3：高清大包创作者自托管 Release / 外部直链 PR（`pack.zip > 15 MB`）

为避免大文件撑爆 Git 历史，超过 15 MB 的 720p/高码率素材包可采用双轨外链模式：
1. 将 `.zip` 上传至稳定的公开 HTTPS 直链（例如 GitHub Release 附件）；
2. 在 `operators/<op_id>/` 下仅提交 `meta.json` 与 `preview.png`，并在 `meta.json` 中提供 `download_url`、`size`（字节数）与 64 位小写 `sha256`（可选 `file_count`、`uncompressed_size`）。

---

## 四、本地校验索引命令（`tools/gen_store_index.py`）

提交 PR 前建议在本地用仓库自带脚本预先校验（零错误即代表 CI 必过）：

```bash
# 仅校验目录、meta.json、pack.zip 安全性与 epconfig.json（不改写 index.json）
python3 tools/gen_store_index.py \
  --kind operators \
  --root /path/to/store-operators \
  --repo Rafael-Ikaros/ArkEpass-RTOS \
  --branch store-operators \
  --check

# 生成并更新 index.json（常规 PR 无需手动提交 index.json，供本地调试查看）
python3 tools/gen_store_index.py \
  --kind operators \
  --root /path/to/store-operators \
  --repo Rafael-Ikaros/ArkEpass-RTOS \
  --branch store-operators
```
