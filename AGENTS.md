# AGENTS.md

本文件约束 Network Flow Monitor 的开发代理和维护者。开始设计或修改前，必须阅读：

- `docs/architecture.md`（系统架构、核心设计决策、进程内采集器与配置契约）
- `docs/development.md`（构建、质量门、打包与验收规范）
- `docs/progress.md`（阶段演进与交付记录）

## 代码索引

XERJ prefix: "nfm"

## 产品架构

- 目标系统：Windows 11 24H2 x64。
- 单进程纯原生应用 (`NetworkFlowMonitor.exe`)：C++20、CMake、Win32、Direct2D/DirectWrite、ETW、进程身份、聚合、排行。
- 交付形态是单文件便携 `NetworkFlowMonitor.exe`；默认普通权限启动，支持 `--authorize-etw` 一次性 ETW 持久授权及 `--elevated-session` 按需提权回退。
- 不实现内核驱动、Explorer 注入或通用 Native RPC。

## 模块职责

- `collector`: ETW 会话、事件解码、特权激活/一次性授权和累计计数。
- `process`: 进程生命周期、PID 防复用和应用身份。
- `ranking`: 滑动窗口、速率、应用合并和 Top N。
- `config`: 带版本的 `AppConfig`、默认值、校验、迁移和持久化。
- `host`: HWND、托盘、贴边胶囊协调器 (`DockCapsuleCoordinator`)、Direct2D 浮层 (`NativeMonitorSurface`)、Direct2D 设置中心 (`NativeSettingsWindow` + `SettingsViewModel`)、任务栏监控 (`TaskbarSpeedWindow` + `SystemTelemetrySampler`)、进程内采集器 (`InProcessCollector`)、历史流量存储 (`TrafficHistoryStore`)、滚动日志、开机启动和自更新。

C++ 依赖方向为 composition root -> domain interface -> adapter，禁止循环依赖。

## 工程结构与复用约束

- 模块拥有自己的策略、类型、常量、测试和特性专用 helper；只有已有多个真实调用方的代码才能进入 shared/common。
- 公共常量按领域归属：配置默认值与范围属于 `config`，视觉值属于各原生 surface 语义化调色板，特性几何与时序属于对应 feature。
- `shared/constants` 只承载真正跨特性的不可变常量，禁止成为无归属的常量堆放目录。
- 表达时间、DIP、字节、速率、容量和重试次数的值必须使用强类型或带单位名称；禁止在业务代码中散落代表产品规则的裸字面量。
- `shared/utils` 只接受纯函数、平台无关且具有多个调用方的工具；Win32 能力必须位于窄 adapter，feature 私有 helper 保留在 feature 内。
- 同一规则、转换、校验或格式化逻辑只有一个权威实现。发现重复实现时必须抽取到其最窄共同所有者，并补充针对该接口的测试。
- 禁止只做转发的工具类、无内聚职责的 `Utils`/`Common` 大类，以及为了复用而暴露实现细节的公共接口。

## 安全与隐私

- 日志不记录网络载荷、敏感命令行参数或非必要远端地址。
- 配置与流量历史持久化采用原子写入与严格 JSON 校验（静态链接 `yyjson`），所有外部输入必须做边界校验。

## C++ 质量

- 使用 RAII 管理 Windows handle、COM、ETW session、thread 和 memory。
- 优先值语义、`std::unique_ptr`、`std::span`、`std::string_view` 和 `std::chrono`。
- 禁止裸 `new`/`delete`，除非封装 ABI 且说明所有权。
- 异常不得穿过 Win32 callback、thread entry 或 ETW 回调边界。
- 第一方 Debug、Release 和 CI 启用 `/W4 /WX /permissive- /sdl`。
- `.clang-format` 和 `.clang-tidy` 是唯一 C/C++ 格式与 lint 配置。
- 稳定状态不得运行永久高频渲染循环（通过自适应时钟在空闲/仅托盘态降频）。
- 所有用户可见文本支持中英双语（`settings_text` / 原生本地化辅助），所有主题相关颜色随浅色/深色模式切换。

## 质量门与编码完成规则 (Quality Gate & Coding-Completion Rule)

统一入口是 `tools/quality.ps1`，完整契约与能力矩阵记录在 `docs/development.md`。Fast/Full 必须 headless：不显示 HWND、无 UAC、无人工交互。

- **单一权威命令**：
  - 日常快速门禁：`powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Fast`
  - 完整发布/静态分析门禁：`powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Full`
  - 提交信息校验：`powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Commit -CommitMessage "<type>(<scope>): <summary>"`
- **Agent 编码完成规则**：
  > 在开发迭代期间，针对修改范围运行窄检查（如单个 C++ 测试套件或前端单测），不要在每次编辑后重复运行完整门禁。`.githooks/pre-commit` 已在提交时执行 `tools/quality.ps1 -Mode Full`，因此交付提交本身即为最终完整门禁；钩子已挂载时不要在提交前重复空跑，仅在需要提前定位失败阶段时手动执行。若门禁失败，修复失败阶段、单独复验该阶段，并在最后重跑一次完整门禁。必须修复新引入的所有诊断（含警告、LSP 诊断和弃用 API 引用）。禁止通过禁用规则、随意添加抑制注解、删除测试或 `--no-verify` 绕过门禁。当生成提交信息时，使用 `tools/quality.ps1 -Mode Commit` 校验实际提交信息。

## 完成与交付

功能或修复完成后按 `docs/development.md` 运行适用质量门并更新 `docs/progress.md`；交付前汇报修改、质量结果、目标机验收步骤和待验收项。
