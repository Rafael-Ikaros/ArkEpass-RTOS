# ArkEPass RTOS Design System (`DESIGN.md`)

本规范为 ArkEPass RTOS WebUSB 控制台（`web/`）及自建镜像与 EPM 售后后台（`deploy/mirror/internal/admin/`）的单一视觉与布局真值源。所有界面改动必须严格引用本文件锁定的 Design Tokens，严禁散落手写魔法像素。

---

## 1. 设计体系选型与冲突裁决原则

### 1.1 选型配对
| 角色 | 设计体系 | 在本项目中的职责 |
|---|---|---|
| **主体系（Primary）** | **IBM Carbon Design System** | 工业级锐利几何（`0px–2px` 圆角）、`2px–48px` 严格间距刻度、高密度硬件控制台排版、清晰表面层级（`bg → surface → surface-sub → surface-hover`）与 1px 细线网格对齐 |
| **辅助体系（Complement）** | **Ant Design** | 管理后台筛选栏、紧凑表单、CRUD 数据表格（数值列右对齐 + `tabular-nums`、窄屏安全横向滚动容器）与轻量 Toast / 状态反馈范式 |
| **品牌视觉（Brand Identity）** | **Rhine Light + PRTS Dark** | **100% 保留**项目既有的「莱茵生命浅色图纸风（Rhine Lab Light）」与「PRTS 深色战术终端风（PRTS Dark）」双主题色板、等宽编号气质与双风格开场动画 |

### 1.2 冲突裁决原则（借骨架、不换皮）
1. **几何与密度以 IBM Carbon 为最高裁决**：圆角严格锁定 `0px` / `2px`，间距严格走 `--space-1` 至 `--space-9`，拒绝大圆角（`> 2px`）、大面积弥散阴影与霓虹渐变。
2. **后台数据交互以 Ant Design 为补充**：筛选工具栏单行齐高、表头等宽轻量大写、数值列 `font-variant-numeric: tabular-nums`、表格外层自带 `overflow-x: auto` 滚动防撑破。
3. **零外部依赖**：严禁引入任何外部 CDN 字体、CSS 框架或远程图标库；全部使用系统字体栈与仓库内置静态资源，保证离线局域网与嵌入式控制台秒开可用。
4. **零业务侵入**：Token 标准化仅作用于样式层，不破坏既有 DOM ID、class 钩子与前后端协议契约。

---

## 2. 锁定的 Design Tokens 规范表

### 2.1 间距刻度（IBM Carbon Spacing Scale）
| Token | 值 | 典型用途 |
|---|---|---|
| `--space-1` | `2px` | 微距偏移、极紧凑徽章上下内边距 |
| `--space-2` | `4px` | 图标与文字微间距、标签与输入框间距、面包屑项间距 |
| `--space-3` | `8px` | 同类按钮/控件间距（`.row` / 工具栏）、紧凑网格槽宽、徽章左右内边距 |
| `--space-4` | `12px` | 卡片内部组件间距、表单网格间距、列表项内边距、移动端页面左右留白 |
| `--space-5` | `16px` | 标准卡片内边距（`.card`）、双栏/总览网格槽宽、桌面端内容基础留白 |
| `--space-6` | `24px` | 分区垂直间距（`.workspace` / `.panel` 卡片组间距）、顶栏左右留白 |
| `--space-7` | `32px` | 页面底部留白、大型容器区块分隔 |
| `--space-8` | `40px` | 大型标题/阶段区隔 |
| `--space-9` | `48px` | 顶层主内容底部安全留白与主区块分隔 |

> **留白层级纪律**：`外边距 / 分区间距 (--space-6)` > `卡片内边距 (--space-5)` > `卡片内组件间距 (--space-4)` > `同行控件间距 (--space-3)` > `标签到输入框间距 (--space-2)`。

### 2.2 圆角刻度（Architectural Geometry）
| Token | 值 | 用途 |
|---|---|---|
| `--radius-none` | `0px` | 侧栏导航项、全宽通栏、开关进度条、工业标尺 |
| `--radius-sm` | `2px` | 按钮、输入框、下拉框、卡片、代码块、徽章（兼容别名 `--radius: var(--radius-sm)`） |

### 2.3 控件高度与触控热区
| Token | 值 | 用途 |
|---|---|---|
| `--ctrl-h-sm` | `32px` | 紧凑表格行内按钮（`button.sm`）、分段切换项（`.seg button`） |
| `--ctrl-h-md` | `36px` | 桌面端标准按钮、文本输入框、搜索框、下拉选择框（**同行控件严格同高对齐**） |
| `--ctrl-h-lg` | `44px` | 移动端主交互按钮、输入框、下拉框、底栏导航与主题选择卡片（满足 `>= 44px` 触控热区） |

### 2.4 字阶与字体栈（Productive Typography）
| Token | 值 | 用途 |
|---|---|---|
| `--text-xs` | `12px` | 辅助说明、等宽代码、表格表头、徽章、时间戳、次级元数据 |
| `--text-sm` | `13px` | 表单标签、按钮、输入框、下拉框、侧栏导航、数据表格正文 |
| `--text-base` | `14px` | 全局默认正文、卡片标题 |
| `--text-md` | `16px` | 页面标题、后台区块标题（`h2`） |
| `--text-lg` | `18px` | 后台主标题（`header h1`） |
| `--text-xl` | `20px` | 关键统计数值与主视觉强调标题 |

- **无衬线字体栈（`--sans`）**：`"Segoe UI", "PingFang SC", "Microsoft YaHei", -apple-system, BlinkMacSystemFont, sans-serif`
- **等宽字体栈（`--mono`）**：`"JetBrains Mono", "Cascadia Mono", "Consolas", "SFMono-Regular", ui-monospace, monospace`
- **数值对齐**：序列号、版本号、容量、计数、时间戳等表格与指标区统一启用 `font-variant-numeric: tabular-nums`。

### 2.5 双主题语义色板（100% 保留既有气质）
| 语义 Token | Rhine Light（`[data-theme="rhine"]`） | PRTS Dark（`[data-theme="prts"]` / `/admin` 后台） | 用途 |
|---|---|---|---|
| `--bg` | `#f3ede2` | `#0a0d13` | 画布底色 |
| `--surface` | `#fbf8f2` | `#111822` | 一级卡片 / 顶栏 / 侧栏 |
| `--surface-sub` | `#efe7d8` | `#16202e` | 二级嵌板 / 表头 / 控件组底色 |
| `--surface-hover` | `#e8decb` | `#1c283a` | 悬停态底色 |
| `--border` | `#d4c9b8` | `#223247` | 标准 1px 细线边框 |
| `--border-strong` | `#b8aa95` | `#324a68` | 控件边框 / 强调分隔线 |
| `--text` | `#14130f` | `#e8eef6` | 主正文（对比度 `>= 4.5:1`） |
| `--muted` | `#5b554b` | `#8ea5bc` | 次级说明与表头文字 |
| `--dim` | `#8a8174` | `#5e748b` | 弱化编号与分组标签 |
| `--accent` | `#e8722a` | `#23ade5` | 主操作 CTA / 激活强调线 |
| `--accent-hover` | `#d3601b` | `#3bc0f5` | 主 CTA 悬停态 |
| `--accent-soft` | `#f8e3d4` | `#102a3b` | 强调浅底 / 拖拽高亮 |
| `--on-accent` | `#ffffff` | `#0a0d13` | 主强调色上的前景文字 |
| `--sec` / `--sec-soft` | `#3a6a8c` / `#dce7ee` | `#f0b429` / `#2b2414` | 链接 / 辅助信息标识 |
| `--ok` / `--ok-soft` | `#367756` / `#dcebe2` | `#2ecc71` / `#122e22` | 在线 / 校验通过状态 |
| `--warn` / `--warn-soft` | `#b4690e` / `#f7ead3` | `#f0b429` / `#2b2414` | 警告 / 兼容提示 |
| `--danger` / `--danger-soft` | `#b83227` / `#f6dcd9` | `#e74c3c` / `#311718` | 危险 / 删除操作 |
| `--term-bg` / `--term-text` | `#181714` / `#ece7dc` | `#070a0f` / `#d6e4f0` | 终端日志与截图画框 |

### 2.6 响应式断点规范
| 档位 | 宽度范围 | 布局规则 |
|---|---|---|
| **Mobile（移动单栏）** | `< 672px` | 单栏堆叠，隐藏侧栏并启用固定底栏导航；所有主控件与导航触控高度 `>= 44px`（`var(--ctrl-h-lg)`）；指标条 2 列；数据表格在容器内安全横向滚动，页面零水平溢出 |
| **Tablet（平板适配）** | `672px – 1055px` | 紧凑双栏/3 列指标条；`< 900px` 切换底栏导航避免侧栏挤压主工作区；表单与卡片网格自适应折行 |
| **Desktop（标准桌面）** | `>= 1056px` | 固定 `216px` 左侧栏 + 流式主工作区（`max-width: 1240px`），6 列设备指标条，双栏总览布局 |
| **Wide（宽屏桌面）** | `>= 1312px` | 扩展主内容最大宽度至 `1312px`，适合多列干员/应用网格与售后数据宽表 |

---

## 3. 禁止项清单（Forbidden Patterns）

- **禁止手写非刻度魔法像素**：`padding`、`margin`、`gap` 不得再出现 `3px`、`6px`、`9px`、`10px`、`11px`、`14px`、`18px`、`22px`、`28px` 等脱轨值，一律使用 `var(--space-1)` ~ `var(--space-9)`。
- **禁止大圆角与装饰性霓虹渐变**：不得使用 `border-radius > 2px`（如 `8px` / `16px` / `999px` 胶囊）及赛博霓虹渐变背景或重阴影。
- **禁止引入外部 CDN**：禁止在 HTML/CSS 中引用 Google Fonts、BootCDN、unpkg、jsDelivr 等外部样式或字体。
- **禁止同行控件高度错位**：同一工具栏、筛选栏或表单行内的 `button`、`input`、`select` 必须共享 `var(--ctrl-h-md)`（桌面）或 `var(--ctrl-h-lg)`（移动）并居中对齐。
- **禁止移动端横向溢出**：任意 `< 672px` 视口下 `document.documentElement.scrollWidth` 不得大于 `window.innerWidth`；宽表格必须置于 `overflow-x: auto` 容器内，禁止硬编码超过 `100%` 的固定 `min-width` 撑破页面。
- **禁止纯色表达状态**：在线/离线/错误/警告必须同时提供文案或等宽标签，不能仅依赖色点。

---

## 4. 上线前视觉截图自查清单

每次样式调整完成后，须在 **桌面端（`1440×900`）** 与 **移动端（`390×844`）** 视口（覆盖 Rhine Light 与 PRTS Dark 双主题及 `/admin` 后台）执行以下 6 项核验：

- [ ] **对齐（Alignment）**：顶栏操作项、筛选栏输入与按钮、卡片标题栏、KV 网格与表格列基线整齐无错位。
- [ ] **留白与密度（Whitespace & Density）**：外边距 > 分区间距（`24px`）> 卡片内边距（`16px`）> 控件间距（`8–12px`），无局部拥挤或孤立空洞。
- [ ] **视觉层级（Visual Hierarchy）**：每屏主 CTA 唯一明确，次级操作呈线框/中性态，危险操作明显隔离。
- [ ] **排版与对比度（Typography & Contrast）**：正文对比度 `>= 4.5:1`、边框与控件 `>= 3:1`；数字/序列号/时间列采用等宽 `tabular-nums`，无意外折行或裁切。
- [ ] **响应式与移动端（Responsive / Mobile）**：`390×844` 下零横向滚动条，吸顶顶栏与底栏无遮挡重叠，主按钮与导航触控高度 `>= 44px`。
- [ ] **Token 一致性（Token Consistency）**：无未定义 CSS 变量、无脱轨圆角与魔法像素、括号与语法校验 100% 通过。
