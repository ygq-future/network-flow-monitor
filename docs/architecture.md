# Architecture

## Overview

Network Flow Monitor is a lightweight Windows 11 per-application traffic monitor built on a single-process pure native C++20 / Direct2D architecture:

```text
NetworkFlowMonitor.exe (Standard User by default; one-time UAC --authorize-etw / --elevated-session fallback)
  ├── Win32 Product Host (`ProductHost`)
  │     ├── Tray shell & single-instance mutex
  │     ├── Deterministic DockCapsuleCoordinator (TrayOnly / CapsuleVisible / PanelVisible)
  │     ├── NativeMonitorSurface (Direct2D + DirectWrite + UpdateLayeredWindow capsule & 340 DIP panel)
  │     ├── NativeSettingsWindow + SettingsViewModel (Direct2D + DirectWrite 4-tab Settings & Traffic History)
  │     ├── Native TaskbarSpeedWindow + SystemTelemetrySampler (GDI taskbar hardware & speed monitor)
  │     ├── TrafficHistoryStore, AppUpdater, StartupRegistration & RotatingFileLogger
  │     └── Authoritative AppConfig (static yyjson 0.12.0)
  └── InProcessCollector (background worker thread)
        ├── Real-time Windows ETW session (`NetworkFlowMonitor.SystemTrace`, TCP/UDP IPv4/IPv6 + Process)
        ├── Generation-tracked process identity & PID reuse protection
        ├── Per-application byte accumulation & sliding-window Top N ranking engine
        └── Direct in-process callbacks (4 Hz TrafficTick, 1 Hz RankingSnapshot & CollectorStatus)
```

- **Single-Process Native Runtime (`NetworkFlowMonitor.exe`)**: Consolidates ETW collection, process attribution, ranking, configuration, floating Direct2D capsule/panel, Direct2D settings/history center, and GDI taskbar monitor into one self-contained portable executable.

---

## Core Domain Glossary

| Term | Chinese | Definition |
| :--- | :--- | :--- |
| **Product Host** | 产品宿主 | Standard-privilege Win32 process hosting windows, tray, configuration, and Collector lifecycle. |
| **In-Process Collector** | 进程内采集器 | Background worker thread inside the Host capturing ETW events and publishing ticks, snapshots, and status in-process. |
| **Collection Session** | 采集会话 | A single run epoch of the Collector, uniquely identified by `collector_instance_id`. |
| **Monitor Panel** | 监控面板 | 340 DIP desktop surface displaying total download/upload rates and Top N active applications. |
| **Dock Capsule** | 贴边胶囊 | Compact edge-docked indicator showing configurable linear or logarithmic bidirectional traffic gradients; expands to Monitor Panel on hover or click. |
| **Dock** | 贴边 | Snapping the floating surface to the left or right edge of the release monitor's work area (`rcWork`). |
| **Pin** | 固定显示 | Persistent user preference preventing the Monitor Panel from collapsing back into the Dock Capsule on pointer leave. |
| **Tray Only** | 仅托盘 | Surface state where both Capsule and Panel are hidden while tray icon and background collection remain active. |
| **Traffic Tick** | 流量节拍 | 4 Hz (250 ms) total download and upload rate published from the Collector to the Host. |
| **Ranking Snapshot** | 排行快照 | 1 Hz (1000 ms) Top N per-application rate and metadata snapshot. |
| **Session Reset** | 会话重置 | State reset triggered when `collector_instance_id` changes, clearing stale sequence assumptions and visual history. |

---

## Key Architectural Decisions

### 1. Real-Time ETW Session & Hybrid Event Decoding
- **Dedicated Multiplexed System Logger**: Instead of occupying the legacy single-instance `KERNEL_LOGGER_NAME` (`NT Kernel Logger`), the Collector starts a dedicated real-time session named `NetworkFlowMonitor.SystemTrace` (`{1473ea71-a063-4396-8ea1-e3d1ede80af7}`) using `EVENT_TRACE_SYSTEM_LOGGER_MODE | EVENT_TRACE_REAL_TIME_MODE` with only `EVENT_TRACE_FLAG_NETWORK_TCPIP | EVENT_TRACE_FLAG_PROCESS`.
- **Hybrid Hot/Cold Path Decoding**:
  - **High-frequency network events (TCP/UDP v4/v6 Send, Receive, Retransmit)**: Decoded via zero-allocation fixed-prefix bounds checks directly against the documented MOF v2 payload layout (`PID` and `size`), avoiding costly per-packet `TdhGetProperty` scans.
  - **Low-frequency process lifecycle events (Start, End, DCStart)**: Decoded via TDH (`UniqueProcessKey`, `ProcessId`, `ImageFileName` across versions 2/3/4) to safely handle pointer-sized fields and variable-length strings without brittle manual offsets.
  - **Privacy by Design**: Remote IP addresses, ports, packet payloads, and command-line arguments are neither decoded nor logged.
- **Session Health & Local Log**: A real-time consumer only returns when the session stops delivering events, so any `ProcessTrace` return that was not requested by `Stop()` is treated as a fatal session end, and `Flush`/`Query` reporting `ERROR_WMI_INSTANCE_NOT_FOUND` is fatal for the same reason. Because a session can also stop delivering while `ProcessTrace` is still blocked, every 5 s the OS TCP/UDP stack counters are compared with the events the session received: stack activity above a floor with zero trace events marks the session failed. Network idleness moves neither counter, so an idle desktop never trips the check. Session start/stop, capture edges, and fatal failures are logged to `<app_root>/logs/nfm-collector.log` and surfaced into `<app_root>/logs/nfm-host.log` through the collector diagnostics callback.

### 2. Event-Timeline Process Identity & PID Reuse Protection
- Windows aggressively reuses PIDs. Attributing network events by bare PID or executable filename causes false merges across process generations.
- `ProcessTracker` assigns a monotonically increasing generation to every process start (`ProcessInstanceId{pid, generation}`), cross-checked via the kernel `UniqueProcessKey`, and retains recently exited instances in a bounded cache so late-arriving pre-exit ETW network events resolve to the correct historical instance.
- Process metadata is queried via `PROCESS_QUERY_LIMITED_INFORMATION` (`GetProcessTimes`, `GetApplicationUserModelId`, `GetPackageFamilyName`, `QueryFullProcessImageNameW`), rejecting probe results whose creation time postdates the observed start event. Application identity prioritizes `AUMID > PackageFamilyName > NormalizedFullImagePath > Instance-Scoped Unresolved ID`.

### 3. On-Demand UAC Elevation & One-Time ETW Authorization
- **Standard-User Host**: `NetworkFlowMonitor.exe` runs as a standard user by default so `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` login startup never triggers UAC prompts.
- **One-Time Persistent ETW Authorization**: `InProcessCollector` attempts to start `NetworkFlowMonitor.SystemTrace` in-process first. If ETW returns `ERROR_ACCESS_DENIED (5)` while unelevated, it spawns `NetworkFlowMonitor.exe --authorize-etw` via `ShellExecuteExW(..., L"runas", ...)` to run `AuthorizeCollectorForCurrentUser()`—adding the user to `Performance Log Users`, granting `SeSystemProfilePrivilege`, and configuring DACLs on the ETW session and `SystemTraceProvider` GUIDs—and retries locally. If the current logon token still lacks group membership until next sign-in, it hands off to an elevated instance (`--elevated-session`) that waits for the single-instance mutex before taking over.

### 4. Vendored `yyjson` & Native Data Pipeline
- **In-Process Event Delivery**: `InProcessCollector` runs a background `std::jthread` publishing 4 Hz `TrafficTick` and 1 Hz `RankingSnapshot`/`CollectorStatus` callbacks directly to `ProductHost` in-process.
- **Wall-Clock Retention**: Inactive applications are retired by a monotonic wall-clock retention watermark (the realtime `EVENT_TRACE_LOGFILE::CurrentTime` stays 0 and is never used), keeping memory bounded over long uptimes.
- **Static JSON Dependency**: `yyjson 0.12.0` is vendored in `third_party/yyjson/` and compiled statically into `NetworkFlowMonitor.exe` for deterministic, zero-DLL configuration and traffic history persistence.

### 5. Surface Topology, Morphing Stage & Window Coordination
- **Pure Native Direct2D + GDI Window Topology**:
  - **Native Floating Surface Window (`NativeMonitorSurface`)**: Constant 340 DIP width layered Win32 window (`WS_EX_LAYERED`, `UpdateLayeredWindow`) rendered in-process with Direct2D (software 32bpp premultiplied DIB target) and DirectWrite (`DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES`), hosting both the Dock Capsule and 340 DIP Monitor Panel with cubic-bezier morphing, 240 ms smooth height scaling, and 340 ms per-application FLIP reordering animations.
  - **Native Settings Window (`NativeSettingsWindow` + `SettingsViewModel`)**: Independent frameless Direct2D/DirectWrite HWND (`520 DIP` fixed width, animated height clamping) rendering all four tabs (General, Capsule, Taskbar, Traffic History), interactive HSV color picker, dropdown menus, exclusion picker, bilingual en-US/zh-CN UI, and live history drill-down.
  - **Native Taskbar Monitor Window (`TaskbarSpeedWindow` + `SystemTelemetrySampler`)**: Optional lightweight taskbar-embedded window (`WS_POPUP` with `WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE` attached via `SetParent` to `Shell_TrayWnd` on Windows 10 and Windows 11) rendering real-time 1 Hz system hardware telemetry (`CPU: %`, `CPU: ℃`, `CPU: W`, `MEM: %`, `GPU: %`, `VRM: %` sampled via pure user-mode Windows PDH, `GlobalMemoryStatusEx`, and DXGI without kernel drivers) alongside paired upload/download rates (`↑:` / `↓:`) in a compact 2-row multi-column layout with native ClearType 9pt Microsoft YaHei typography, automatic taskbar background color sampling (`GetPixel` + `LWA_COLORKEY` transparency), monochrome theme-adaptive text, and a rich hover tooltip flyout showing detailed metrics (including `MEM` and `VRM` used/total GB). The flyout only appears after the pointer has dwelled on the overlay for at least 500 ms (`kTooltipHoverDelay`, armed once per entry by a `SetTimer` guard, cancelled on pointer leave, click, disable, or close), so transient pointer crossings never flash it. Dynamically places itself on the left edge when the Windows 11 XAML taskbar is centered (and Widgets are disabled) or immediately left of `TrayNotifyWnd` on Windows 10 and left-aligned Windows 11 taskbars while keeping sibling taskbar containers (`MSTaskSwWClass`) untouched; because it is parented directly to `Shell_TrayWnd` without independent `WS_EX_TOPMOST`, it moves, hides, and reveals natively in lockstep with `Shell_TrayWnd` across auto-hide slides, fullscreen applications, and `Win`-key Start Menu invocations. Left-clicking toggles the 340 DIP Monitor Panel (`on_context_menu_show_monitor`) and right-clicking opens the native context menu, which exposes a persisted master show/hide switch for the overlay itself (`display.show_taskbar_monitor`, default on, persisted through `ConfigDocumentKind::User`); the switch is independent of the per-item settings toggles, and the overlay renders only when the master switch is on and at least one item is selected (`IsTaskbarMonitorActive`), which also gates the 1 Hz telemetry sampling.
- **Deterministic `DockCapsuleCoordinator`**:
  - Coordinates `TrayOnly`, `CapsuleVisible`, and `PanelVisible` state transitions.
  - Crosses Windows drag thresholds (`SM_CXDRAG` / `SM_CYDRAG`) into a native `WM_SYSCOMMAND` (`SC_MOVE | HTCAPTION`) move loop, snapping on pointer release to the left or right edge of the target monitor's work area (`rcWork`) while reserving a 4 DIP margin for auto-hide taskbars.
  - Supports configurable hover reveal (default 350 ms), pointer-leave dismiss (default 250 ms), edge auto-hide (4 px peek strip), and fullscreen application detection (`ignore_hover_when_fullscreen` / `hide_capsule_when_fullscreen`).
  - **Presentation Self-Healing**: coordinator state is applied only on transitions, so `Win32Window` exposes live presentation facts (`IsWindowVisible`, `IsIconic`, `DWMWA_CLOAKED`, `WS_EX_TOPMOST` plus `GW_HWNDPREV` Z-order verification, and `GetWindowRect`) and `set_bounds` / `set_topmost` reconcile against the actual window using `SWP_NOOWNERZORDER` so per-thread owned IME helper windows (`Default IME` / `MSCTFIME UI`) cannot drag or pin the host HWND below normal windows or `Progman`. The Host's 1 s watchdog re-applies the intended surface whenever the HWND was hidden, minimized, moved, lost topmost, or was buried in Z-order (`WM_SETTINGCHANGE` `SPI_SETWORKAREA` also re-resolves monitor geometry), keeping the docked capsule recoverable without user interaction.
  - **Wall-Clock Frame Deltas**: `SetTimer` supplies only the cadence; each `WM_TIMER` derives its interval from `QueryPerformanceCounter` (bounded to 250 ms) before driving hover, dismiss, auto-hide, panel-resize delays and the watchdog, so interaction timings stay true to their configured milliseconds despite Windows quantizing and coalescing timer messages. The unclamped gap is logged past 750 ms as an external UI-thread stall.

### 6. Authoritative Configuration & Cross-Path Startup Hygiene
- **Single Source of Truth (`AppConfig`)**: Defaults, units, legal ranges, and schema migrations are defined once in the C++ `config` module and persisted atomically to `<app_root>/data/config.json`. `ProductHost` synchronizes `AppConfig` changes directly across `InProcessCollector`, `DockCapsuleCoordinator`, `NativeMonitorSurface`, `NativeSettingsWindow`, and `TaskbarSpeedWindow`.
- **Cross-Path Login Startup Governance (`StartupRegistration`)**: Toggling `startup.ui_at_login` scans both `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` and the user `Startup` folder, purging any stale entries matching `NetworkFlowMonitor` or `NetworkFlowMonitor.exe` across old disk locations before writing the quoted path of the active executable.

### 7. Traffic Pipeline Liveness & Self-Healing
- **Collector Liveness Signal (`DataLivenessMonitor`)**: `frames_received` counts every accepted frame while `ranking_frames_received` counts `RankingSnapshot` frames separately, evaluated once per second from the surface clock. Collector frames older than 3 s are logged, and 10 s without a frame restarts the in-process collector automatically; a ranking-only stall (ticks continue, panel/taskbar rates freeze) is logged and restarted the same way. A collector reporting `etw_session_active = false` for 3 s while streaming or remaining unavailable for 10 s while expected is restarted the same way, throttled by a 60 s recovery cooldown.
- **Diagnostic Instrumentation**: Collector start/failure/recovery transitions, distinct capture error reasons, window presentation repairs, and update lifecycle events are logged to the rotating file logger in `<app_root>/logs/nfm-host.log`.
- **Startup Diagnostics**: `wWinMain` resolves the log directory and installs an unhandled-exception filter before any host object exists, so a crash during startup is recorded as `Unhandled exception 0x… at <module>+0x… (read|write address=0x…)` in `nfm-host.log` while WER still receives it. The single-instance path logs `Host startup skipped: another instance owns the single-instance mutex…` (or, when the mutex is held with no host window, an error).
