# ArkEPass RTOS 云端干员素材库 (`store-operators`)

本分支是 `Rafael-Ikaros/ArkEpass-RTOS` 的独立内容孤儿支线，与 `main` 主线代码历史完全隔离。
ArkEPass 桌面工具箱会自动拉取本分支根目录的 `index.json`，展示干员预览图并支持一键下载、SHA-256 校验、通过 EPM WinUSB 推送至 `assets/<op_id>/` 并热刷新 `prts reload`。

## 如何上架一位干员素材

在 `operators/<op_id>/` 目录下放置以下文件并提交（或发起 PR 到 `store-operators` 分支）：

```text
operators/<op_id>/
├── meta.json       # 必填：id/name/code_name/faction/author/version/resolution/tags
├── preview.png     # 推荐：干员卡片预览图（支持 png/jpg/webp）
└── pack.zip        # 压缩包内含 epconfig.json 与视频/静态资源（若体积较大，可上传至同仓 `operator-packs` Release 并在 meta.json 中填写 download_url + size + sha256）
```

合并后 GitHub Actions 会自动校验 `epconfig.json` 与压缩包安全性并更新 `index.json`，无需手动修改 `index.json`。
