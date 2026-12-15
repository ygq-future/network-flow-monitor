# Progress & Milestones

## 核心架构基线

- **产品拓扑**：单进程纯原生 `NetworkFlowMonitor.exe`（C++20 / Win32 / Direct2D / DirectWrite / ETW），内置 `InProcessCollector`、`NativeMonitorSurface`、`NativeSettingsWindow` 与 `TaskbarSpeedWindow`。
- **权限与安全**：默认普通用户权限运行，支持 `--authorize-etw` 一次性 ETW 持久授权及 `--elevated-session` 按需提权回退；配置与历史采用静态 `yyjson` 原子持久化。
- **质量门禁**：统一入口 `tools/quality.ps1`（`-Mode Fast` / `-Mode Full`），覆盖 `clang-format`、`clang-tidy`、MSVC `/W4 /WX /permissive- /sdl` & `/analyze`、C++ 无头单测（Debug/Release）及 CPack 打包。

## 版本里程碑

### v0.1.x — 产品基础设施、动态提权与自更新

- 完成 `app` / `collector` / `process` / `ranking` / `ipc` / `config` / `host` 与 `apps/nfm-ui` 全链路落地。
- 实现基于命名互斥量的单实例、系统托盘、便携采集器生命周期管理、原生移动循环拖拽、全屏防误触与滚动诊断日志。
- 实现普通权限双击启动 + 采集器按需 UAC 提权、跨 UAC 令牌 IPC 对齐、WebView2 隐藏态 `TrySuspend` 内存优化，以及零 PowerShell 依赖的在线自更新与 GitHub Actions 自动发布。

### v0.2.0 — 排除过滤与历史流量统计

- 实现排除程序流量显示与统计过滤。
- 实现多级递进历史流量统计 `TrafficHistoryStore`，支持按应用总榜与时间维度下钻查询。

### v0.3.0 – v0.3.4 — 性能、稳定性与质量门禁加固

- 实现 `.exe` 图标缓存持久化、后台预热与同名程序归并，优化设置页打开响应速度。
- 修复贴边胶囊隐形、Z 序下沉（`Win+D` 恢复）、右键菜单跨 DPI/遮挡等表面问题；引入非对称 EMA 平滑与 1 秒滚动窗口脉冲抑制。
- 对齐 `clangd` 与全仓零诊断质量门禁。

### v0.3.5 – v0.3.9 — 原生任务栏监控与 Direct2D 浮层重构

- **任务栏监控**：新增 `TaskbarSpeedWindow` 与 `SystemTelemetrySampler`，在 Windows 10/11 任务栏原生渲染实时网速与硬件指标（CPU/RAM/GPU），支持等宽字格对齐与悬浮提示。
- **原生浮层与内存收敛**：贴边胶囊与监控面板迁移至 Direct2D 原生渲染（`NativeMonitorSurface`），设置中心 WebView2 支持 60 秒空闲回收，降低常驻内存占用。
- **工程与体验完善**：构建输出统一收敛至 `build/`；支持采集器异常状态告警（黄色警告胶囊与任务栏 `N/A`）、启动期状态平滑过渡、`.bak` 热更新备份进程聚合，以及设置中心路由与高度一致恢复。

### v0.3.10 — 排名可靠性、设置中心恢复与胶囊映射模式

#### 任务栏监控总开关

- 设置中心“任务栏监控”页新增与托盘右键菜单一致的总开关（`display.show_taskbar_monitor`）；关闭后停止 CPU/GPU/内存等硬件遥测采样并隐藏浮层，ETW 网络采集与流量历史保持运行。

#### 排名快照回收与停滞自愈

- **应用累计表回收**：实时 ETW 会话的 `EVENT_TRACE_LOGFILE::CurrentTime` 恒为 0，旧逻辑因此从未推进保留水位，非活跃应用在整个采集器生命周期内持续累积。现改为由系统墙钟（单调钳制）在每次缓存回调与快照抓取时推进 15 秒保留水位，应用集合与进程留存不再无界增长。
- **排名快照容量保护**：排名快照超出 Protocol V1 256 KiB 上限时，按“排名前缀 + `collector:` 固定桶”截断并写入一次性采集器诊断，避免编码失败被 IPC 层静默忽略后仅剩流量节拍流动、面板与任务栏网速冻结。
- **排名流独立存活检测**：`DataLivenessMonitor` 分别跟踪 `TrafficTick` 与 `RankingSnapshot`；仅排名流停止时记录 `Ranking snapshot stream stalled ...` 并在 10 秒后自动重启采集器，恢复后记录 cleared 事件。

#### 胶囊网速映射模式

- 胶囊填充新增 `floating.capsule_rate_mapping` 配置（`linear` / `logarithmic`），默认保持现有对数曲线。线性模式按 0–10 MB/s 映射并在 10 MB/s 封顶；对数模式提升低速占用，同时保留非零流量 3% 的最低填充与 10–100 MB/s 自适应参考上限。
- 设置中心胶囊页新增“对数网速响应”开关，Host 原生渲染与 WebView2 `configChanged` 共享同一 `AppConfig`。

#### 设置中心冷启动卡死恢复

- **根因**：冷启动的 WebView2 控制器在隐藏状态下先被请求 `TrySuspend`，随后才发起首次导航；挂起请求在导航开始后完成时，渲染进程停留在挂起态，而页面唯一的可见性唤醒点正是等待中的 `NavigationCompleted`，原生加载层因此可能永久停留在转圈状态。
- **挂起约束**：WebView2 仅在首次导航完成且当前没有进行中的导航时进入挂起；关闭/回收路径的隐藏态内存优化保持不变。
- **加载看门狗**：设置加载层新增导航停滞（10 秒）与控制器创建停滞（60 秒）看门狗；先重新加载卡住的控制器，连续两次恢复失败后释放控制器并在加载层显示明确的失败提示，下一次打开设置立即重建并重试，不再无限转圈。
- **诊断**：WebView2 环境/控制器创建失败、设置冷启动以及每次停滞恢复均写入 `nfm-host.log`。

### v0.4.0 — 单进程纯原生 Direct2D 架构迁移与全量门禁收敛

- **架构收敛**：移除 WebView2 / `apps/nfm-ui` 前端及独立 `nfm-collector.exe` / Named Pipe IPC，将 ETW 采集（`InProcessCollector`）与 4 标签设置中心（`NativeSettingsWindow` + `SettingsViewModel`）合入单文件 `NetworkFlowMonitor.exe`。
- **静态分析与质量门禁修复**：清零 10 个源文件与测试文件中的全部 59 项 `clang-tidy` 告警（涵盖参数防误换、嵌套三元表达式、WRL `ComPtr` 显式判空、异常逃逸与 `std::forward` 转发、`std::optional` 边界校验等）以及 `tests/collector_tests.cpp` 的 MSVC `/analyze` `C6262` 栈帧过大告警。
- **运行期联动补齐**：在 `ProductHost` 中补齐设置中心开启时的实时连接应用列表与历史流量自动刷新、面板态排名快照即时重绘，以及配置变更/标签切换后的自适应时钟升频，使 `tools/quality.ps1 -Mode Full`（14 项检查）与 `tools/package.ps1 -Configuration Release` 全部零告警通过。
- **原生设置中心视觉对齐**：对齐 `NativeSettingsWindow` 页面高度与滚动边界（消除底部空白与切页闪现滚动条）、对称开关滑块与列表行上下留白、流量统计分段底色/Lucide `RefreshCw` 图标/无缝裁剪双色进度条、对角双色预设块、滑块数值间距、排除程序计数徽章定位、关闭按钮尺寸，以及版本行“发现新版本: vX.Y.Z / 已是最新 / 更新失败”状态徽章。
- **采集器日志贯通**：`ProductHost` 初始化时为进程内 ETW 会话打开 `logs/nfm-collector.log`（1 MiB 上限、轮转 `.1`），关停时关闭，使会话启停、投递停滞与致命失败与宿主诊断日志同时可查。

### v0.4.1 — 交互修复与 0.3.x 升级通道恢复

- **修复托盘/任务栏图标点击语义**：点击图标由“隐藏胶囊”改为展开监控面板，面板已展开时再次点击收起回胶囊；`on_surface_outside_click()` 对托盘图标与任务栏监控浮层命中提前返回，消除时钟轮询先收起面板、点击回调再展开导致的“永远重新打开”现象。
- **恢复 0.3.x → 0.4.x 自动升级通道**：发行 ZIP 携带 `nfm-collector.exe` 与 `ui/index.html` 兼容条目以满足旧版更新器暂存校验，新版本首次启动清理旧架构残留。
