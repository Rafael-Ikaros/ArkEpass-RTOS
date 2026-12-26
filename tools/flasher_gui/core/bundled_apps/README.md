# Official `.epapp` Packages Moved to `store-apps`

官方预编译应用包（`bambu_panel`、`bilibili`、`ebook_reader`、`image_viewer`、`pc_monitor`、`usb_cast`、`video_player`）已从主线 `main` 分支解耦，迁移至独立的云端应用仓库分支 **`store-apps`**，以保持主仓库轻量且减小桌面工具箱与 Android APK 体积。

- **在线安装（默认）**：桌面工具箱与 Android 伴侣 App 启动后会自动拉取 `store-apps/index.json`，点击安装时按需下载、校验并持久化到本地缓存。
- **离线外置目录**：如需完全离线安装或测试自编译应用，可将 `<slug>/{app.epapp, manifest.json, icon.png}` 放置在 `ArkEPass-Flasher.exe` 同级的 `apps/<slug>/` 目录中，工具箱会自动加载。
- **应用源码**：所有官方应用的 C 源码仍完整保留在仓库根目录的 `port/epass_apps/` 下，固件构建流程不受影响。
