# ArkEPass RTOS 自建双机镜像与 EPM 售后登记后台

本目录 (`deploy/mirror/`) 提供独立 Go Module 与容器编排，用于搭建 ArkEPass RTOS 双机分发镜像与 EPM 设备售后登记后台：

- **Server A (`arkepass-hub`)**：轻量核心枢纽
  - 同步最新 **2 个正式固件版本**（可由 `FW_RETAIN_VERSIONS` 配置），本地从合集 `.zip` 解压缺失的 `.epu` / `.img.zip` 单文件并计算 `SHA-256`，自动裁剪旧版本。
  - 暴露 100% 兼容桌面工具箱（`schema=1`）的 `GET /api/v1/update-manifest.json`、`GET /api/v1/releases.json` 与 `/files/firmware/<tag>/<file>`。
  - 同步三商店（`store-operators` / `store-apps` / `store-themes`）轻索引与预览缩略图，将大文件下载 URL 统一重写指向 **Server B**，并自动拉取 B 机 `/internal/asset-overrides.json`（含 `60s` TTL 轻量覆盖刷新）实时同步转码后的 `sha256` 与 `size`。
  - 接收带 HMAC-SHA256 签名和 ±300s 防重放校验的 `POST /api/v1/webhook/github`，5 秒防抖刷新 A 机并异步通知 B 机（纯网页端 `event=web` 事件仅秒级热同步 `web/`，不冗余通知 B 机）。
  - **WebUSB 网页端秒级自动热更新（`websync`）**：基于 GitHub Git Trees API 增量拉取 `main` 分支 `web/` 静态文件至 `/data/web/current`（未变更零下载、旧文件自动清理），`.html`/`.js`/`.css` 自动下发 `Cache-Control: no-cache`，冷启动或上游离线时无缝回退只读挂载的 `/srv/web`，由 `arkepass-hub` 统一托管（Caddy 全量反代至 `arkepass-hub:8080`）。
  - 内置零 CGO SQLite WAL（`/data/devices.db`），提供公开的 `POST /api/v1/telemetry/device`（带 IP 限流）、**社区干员/主题投稿与审核归档系统**（`POST /api/v1/submissions`、`GET /api/v1/submissions/{id}`、审核通过即秒级推送 B 机转码并合并进商店索引、可选异步归档 GitHub）与受 `ADMIN_TOKEN` 保护的 `/admin` 售后与审核管理后台。
  - 镜像构建内置国内友好的 `ARG GOPROXY=https://goproxy.cn,https://proxy.golang.org,direct`，国内与海外服务器均可直接 `docker compose up -d --build` 一次通过。
- **Server B (`arkepass-asset-node`)**：大文件增量存储、自动转码与分发节点
  - 接收 A 机 `POST /internal/sync` 通知 + 启动对账 + 定时兜底（默认 `6h`）。
  - 按大小与 `SHA-256` 并发增量拉取三商店大文件（`.tmp` → 校验 → 原子重命名），自动清理索引已下架的孤儿文件。
  - **干员包 HEVC/10-bit 自动转码适配 F1C200s**：容器内置 `ffmpeg`/`ffprobe`（默认 `AUTO_TRANSCODE_HEVC=true`，`TRANSCODE_CONCURRENCY=1`）；同步 `operators/*.zip` 时自动体检 MP4 编码，仅对不兼容视频按 Cedrus 8-bit H.264 配方原子转码并持久化至 `<DataDir>/transcode_manifest.json`，通过受 `INTERNAL_SYNC_TOKEN` 保护的 `GET /internal/asset-overrides.json` 向 Server A 暴露覆盖清单。
  - 分发 `/files/{operators,apps,themes}/...`（支持 `Range` 断点续传与不可变强缓存），**对尚未落盘的合法索引文件自动返回 `302 Found` 兜底重定向至上游源，确保零 404**。

---

## 前置要求

1. **域名解析**：
   - A 记录 `hub.example.com` → Server A 公网 IP
   - A 记录 `assets.example.com` → Server B 公网 IP
2. **防火墙放行**：
   - Server A 与 Server B 均放行入站 `TCP 80`、`TCP 443`、`UDP 443`（用于 Caddy ACME 自动 HTTPS 与 HTTP/3）。
   - 容器内部端口 `8080` / `8081` 仅在 Docker 内网暴露，无需对外开放。
3. **软件环境**：两台服务器均安装 Docker Engine + Docker Compose v2。

---

## 快速部署步骤

### 1. 准备环境变量

在两台服务器上克隆本仓库并进入 `deploy/mirror/`：

```bash
cd deploy/mirror
cp .env.example .env
```

使用强随机值生成三组独立密钥并填入 `.env`：

```bash
openssl rand -hex 32  # WEBHOOK_SECRET
openssl rand -hex 32  # INTERNAL_SYNC_TOKEN（A/B 两机须保持一致）
openssl rand -hex 32  # ADMIN_TOKEN（仅 A 机需要）
```

同时修改 `HUB_DOMAIN`、`ASSET_DOMAIN`、`HUB_PUBLIC_URL`、`ASSET_NODE_PUBLIC_URL`、`ASSET_NODE_INTERNAL_URL`。国内服务器如访问 GitHub 较慢，可填写 `UPSTREAM_MIRROR_PREFIX=https://gh-proxy.com/` 及可选的 `GITHUB_TOKEN`。

### 2. 启动 Server B（大文件节点）

```bash
docker compose -f docker-compose.server-b.yml up -d --build
curl -fsS https://assets.example.com/healthz
```

### 3. 启动 Server A（Hub + WebUSB 静态站 + 售后后台）

```bash
docker compose -f docker-compose.server-a.yml up -d --build
curl -fsS https://hub.example.com/healthz
curl -fsS https://hub.example.com/api/v1/config.json
```

---

## 在已有 1Panel 的服务器上部署（零端口冲突）

若服务器已安装 1Panel 且内置 OpenResty 已占用 `80` / `443` 端口，请使用专用 `*.1panel.yml` 编排文件，仅监听宿主机回环 `127.0.0.1`，由 1Panel 统一负责反代与 SSL 证书签发：

### Server A（Hub + WebUSB 静态站 + 售后后台）

1. 在 `deploy/mirror/` 下准备好 `.env` 后，启动零端口冲突编排（默认监听 `127.0.0.1:18080`，可通过 `HUB_LOCAL_PORT` 自定义）：

```bash
docker compose -f docker-compose.server-a.1panel.yml up -d --build
curl -fsS http://127.0.0.1:18080/healthz
curl -fsS http://127.0.0.1:18080/api/v1/config.json
```

2. 进入 **1Panel 面板 → 网站 → 创建网站 → 反向代理**：
   - **主域名**：填写你的 Hub 正式域名（例如 `ep.example.com`）；
   - **代理地址**：填写 `http://127.0.0.1:18080`；
   - **HTTPS**：进入该网站设置 → 开启 **HTTPS**，申请或绑定对应域名的 SSL 证书并开启强制 HTTPS。
   - 内置 `Caddyfile.server-a.1panel` 已启用 `auto_https off` 与 `trusted_proxies static private_ranges`，会完整透传 1Panel OpenResty 传入的 `X-Forwarded-Proto: https` 与 `X-Forwarded-For`，确保 `/admin` 登录下发的 `Secure` Cookie 与设备 `last_ip` 均正常生效。

### Server B（大文件增量与自动转码节点，可选）

若 B 机同样运行 1Panel，可使用 `docker-compose.server-b.1panel.yml` 仅监听 `127.0.0.1:18081`（可通过 `ASSET_LOCAL_PORT` 自定义），并在 1Panel 中创建反向代理指向 `http://127.0.0.1:18081` 并开启 HTTPS：

```bash
docker compose -f docker-compose.server-b.1panel.yml up -d --build
curl -fsS http://127.0.0.1:18081/healthz
```

---

## GitHub Secrets 配置（用于 Webhook 秒级刷新）

在 GitHub 仓库 `Settings -> Secrets and variables -> Actions` 中配置以下 Secrets（供 Phase 2 工作流调用）：

| Secret 名称 | 说明 |
|---|---|
| `MIRROR_WEBHOOK_URL` | `https://hub.example.com/api/v1/webhook/github` |
| `MIRROR_WEBHOOK_SECRET` | 与 Server A `.env` 中 `WEBHOOK_SECRET` 完全一致 |

Webhook 请求签名算法：

```text
X-ArkEPass-Timestamp: <unix_seconds>
X-ArkEPass-Signature-256: sha256=<hex(HMAC-SHA256(WEBHOOK_SECRET, "<timestamp>.<raw_body>"))>
```

---

## `/admin` 售后后台使用说明

1. 浏览器访问 `https://hub.example.com/admin`。
2. 输入 `.env` 中配置的 `ADMIN_TOKEN` 登录（服务端校验后下发 `HttpOnly; SameSite=Strict` 会话 Cookie；API 客户端也可直接使用 `Authorization: Bearer <ADMIN_TOKEN>`）。
3. 支持功能：
   - **A / B 同步监控与手动刷新**：查看保留的固件版本、三商店同步状态、B 机落盘文件数/体积，并可一键触发双机异步刷新。
   - **EPM 设备查询与售后备注**：按原始序列号、硬件型号、固件版本或备注搜索；点击任意设备行查看首次/最近连接时间、升级轨迹，并编辑保存售后备注。

---

## 本地开发与测试

```bash
cd deploy/mirror
go test -v ./...
CGO_ENABLED=0 go build ./cmd/arkepass-hub
CGO_ENABLED=0 go build ./cmd/arkepass-asset-node
```

---

## 双机自动更新（定时守护脚本）

`deploy/mirror/scripts/` 提供轻量化定时自更新守护脚本：仅当 `deploy/mirror/` 出现新提交时才自动编译并平滑切换服务，内置防重入锁、脏工作树保护、`/healthz` 健康检查、失败自动回滚与 2 MB 日志轮转（无 `deploy/mirror/` 改动时仅快进源码，不重启线上服务）。

### B 机（Windows Server 2025 + NSSM）：注册每 15 分钟计划任务（`SYSTEM` 运行）

以管理员身份打开 PowerShell，可先演练一次（`-DryRun`），确认无误后注册计划任务：

```powershell
# 手动演练（仅打印计划动作，不动服务）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "F:\ArkEPass-AssetNode\src\ArkEpass-RTOS\deploy\mirror\scripts\auto-update-asset-node.ps1" -DryRun

# 注册每 15 分钟自动运行的 Windows 计划任务（SYSTEM 账户）
$action = New-ScheduledTaskAction -Execute "powershell.exe" -Argument '-NoProfile -ExecutionPolicy Bypass -File "F:\ArkEPass-AssetNode\src\ArkEpass-RTOS\deploy\mirror\scripts\auto-update-asset-node.ps1"'
$trigger = New-ScheduledTaskTrigger -Once -At (Get-Date).AddMinutes(1) -RepetitionInterval (New-TimeSpan -Minutes 15) -RepetitionDuration ([TimeSpan]::MaxValue)
$principal = New-ScheduledTaskPrincipal -UserId "SYSTEM" -LogonType ServiceAccount -RunLevel Highest
Register-ScheduledTask -TaskName "ArkEPassAssetNode-AutoUpdate" -Action $action -Trigger $trigger -Principal $principal -Force
```

> 可通过 `-RepoDir`、`-BinPath`、`-ServiceName`、`-HealthUrl`、`-Branch`、`-LogFile`、`-Force` 按需覆盖默认参数。

### A 机（Linux 1Panel VPS + Docker Compose）：注册每 15 分钟 `cron`

```bash
chmod +x /opt/arkepass/ArkEpass-RTOS/deploy/mirror/scripts/auto-update-hub.sh

# 手动演练（仅打印计划动作，不动容器）
/opt/arkepass/ArkEpass-RTOS/deploy/mirror/scripts/auto-update-hub.sh --dry-run

# 写入 root crontab（每 15 分钟检查一次；若使用非默认 compose 文件可加 COMPOSE_FILE=...）
(crontab -l 2>/dev/null | grep -v 'auto-update-hub.sh'; echo '*/15 * * * * REPO_DIR=/opt/arkepass/ArkEpass-RTOS HEALTH_URL=http://127.0.0.1:18080/healthz /opt/arkepass/ArkEpass-RTOS/deploy/mirror/scripts/auto-update-hub.sh >/dev/null 2>&1') | crontab -
```
