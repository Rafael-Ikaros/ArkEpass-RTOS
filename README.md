# ArkEPass RTOS 云端第三方应用商店 (`store-apps`)

本分支是 `Rafael-Ikaros/ArkEpass-RTOS` 的独立内容孤儿支线，与 `main` 主线代码历史完全隔离。
ArkEPass 桌面工具箱会自动拉取本分支根目录的 `index.json`，实时同步应用数量并支持一键下载与 EPM 热安装。

## 如何上架一个 `.epapp` 应用

在 `apps/<slug>/` 目录下放置以下文件并提交（或发起 PR 到 `store-apps` 分支）：

```text
apps/<slug>/
├── manifest.json   # 必填：slug/name/version/desc/author/category/entry 等
├── icon.png        # 推荐：应用图标 PNG
└── app.epapp       # 必填：编译后的动态应用包（大文件也可留空并在 manifest.json 填写 download_url + sha256）
```

合并后 GitHub Actions 会自动校验并更新 `index.json`，无需手动修改 `index.json`。
