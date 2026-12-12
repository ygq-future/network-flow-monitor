# Architecture

## Overview

Network Flow Monitor is a lightweight Windows 11 per-application traffic monitor built on a strict two-process native/web architecture:

```text
NetworkFlowMonitor.exe (Standard User)
  ├── C++20 Win32 Product Host
  │     ├── Tray shell & single-instance mutex
  │     ├── Deterministic DockCapsuleCoordinator (TrayOnly / CapsuleVisible / PanelVisible)
  │     ├── NativeMonitorSurface (Direct2D + DirectWrite + UpdateLayeredWindow capsule & 340 DIP panel)
  │     ├── Native TaskbarSpeedWindow (GDI taskbar hardware & speed monitor)
  │     ├── On-demand Settings window (WebView2 created on open, reclaimed after 60 s idle grace)
  │     ├── Authoritative AppConfig & rotating diagnostic logger
  │     ├── CollectorCompanion lifecycle & on-demand UAC elevation
  │     └── Versioned allow-listed Native/Web bridge (Settings & Traffic History)
  └── Packaged React + TypeScript + Tailwind CSS Settings UI (on-demand WebView2 https://nfm.local/)
          │
          │ Owner-scoped local Named Pipe (Protocol V1, 12-byte header + UTF-8 JSON)
          ▼
nfm-collector.exe (Portable Companion, WIN32 subsystem)
  ├── Real-time Windows ETW session (SystemTraceProvider TCP/UDP IPv4/IPv6 + Process events)
  ├── Generation-tracked process identity & PID reuse protection
  ├── Per-application byte accumulation & sliding-window Top N ranking engine
  └── Protocol V1 IPC server (4 Hz TrafficTick, 1 Hz RankingSnapshot & CollectorStatus)
```

- **Product Host (`NetworkFlowMonitor.exe`)**: Authority for Windows windowing, DPI/multi-monitor coordinates, native Direct2D/DirectWrite floating surface (Dock Capsule & 340 DIP Monitor Panel), native taskbar monitor, configuration validation/persistence, Collector process lifecycle, and on-demand Settings WebView2 lifecycle.
- **Frontend (`apps/nfm-ui`)**: Authority for the Settings Center and Traffic History visual presentation loaded on demand inside the Settings window. It has no direct access to Win32, named pipes, filesystem, shell, or elevation APIs.
- **Portable Collector (`nfm-collector.exe`)**: WIN32-subsystem companion C++ process (no `conhost.exe`) capturing ETW events and exiting when the Host terminates.

---

## Core Domain Glossary

| Term | Chinese | Definition |
| :--- | :--- | :--- |
| **Product Host** | 产品宿主 | Standard-privilege Win32 process hosting windows, tray, configuration, and Collector lifecycle. |
| **Portable Collector** | 便携采集器 | Companion C++ process capturing ETW events and exiting when the Host terminates. |
| **Collection Session** | 采集会话 | A single run epoch of the Collector, uniquely identified by `collector_instance_id`. |
| **Monitor Panel** | 监控面板 | 340 DIP desktop surface displaying total download/upload rates and Top N active applications. |
| **Dock Capsule** | 贴边胶囊 | Compact edge-docked indicator showing configurable linear or logarithmic bidirectional traffic gradients; expands to Monitor Panel on hover or click. |
| **Dock** | 贴边 | Snapping the floating surface to the left or right edge of the release monitor's work area (`rcWork`). |
| **Pin** | 固定显示 | Persistent user preference preventing the Monitor Panel from collapsing back into the Dock Capsule on pointer leave. |
| **Tray Only** | 仅托盘 | Surface state where both Capsule and Panel are hidden while tray icon and background collection remain active. |
| **Traffic Tick** | 流量节拍 | 4 Hz (250 ms) total download and upload rate broadcast from Collector to Host/UI. |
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
- **Session Health & Local Log**: A real-time consumer only returns when the session stops delivering events, so any `ProcessTrace` return that was not requested by `Stop()` is treated as a fatal session end, and `Flush`/`Query` reporting `ERROR_WMI_INSTANCE_NOT_FOUND` is fatal for the same reason. Because a session can also stop delivering while `ProcessTrace` is still blocked, every 5 s the OS TCP/UDP stack counters are compared with the events the session received: stack activity above a floor with zero trace events marks the session failed. Network idleness moves neither counter, so an idle desktop never trips the check. The failure, the session start/stop, and provider capture edges are appended to `<app_root>/logs/nfm-collector.log` (1 MiB cap, one rotated `.1` archive), the only record that survives when the IPC pipe is already gone.

### 2. Event-Timeline Process Identity & PID Reuse Protection
- Windows aggressively reuses PIDs. Attributing network events by bare PID or executable filename causes false merges across process generations.
- `ProcessTracker` assigns a monotonically increasing generation to every process start (`ProcessInstanceId{pid, generation}`), cross-checked via the kernel `UniqueProcessKey`, and retains recently exited instances in a bounded cache so late-arriving pre-exit ETW network events resolve to the correct historical instance.
- Process metadata is queried via `PROCESS_QUERY_LIMITED_INFORMATION` (`GetProcessTimes`, `GetApplicationUserModelId`, `GetPackageFamilyName`, `QueryFullProcessImageNameW`), rejecting probe results whose creation time postdates the observed start event. Application identity prioritizes `AUMID > PackageFamilyName > NormalizedFullImagePath > Instance-Scoped Unresolved ID`.

### 3. On-Demand UAC Elevation, One-Time ETW Authorization & Split-Token IPC
- **Standard-User Host**: `NetworkFlowMonitor.exe` always runs as a standard user so `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` login startup never triggers UAC prompts.
- **One-Time Persistent ETW Authorization**: `CollectorCompanion` first spawns `nfm-collector.exe` as a standard user. If it exits with `ERROR_ACCESS_DENIED (5)` or `ERROR_PRIVILEGE_NOT_HELD (1314)`, Host falls back to `ShellExecuteExW(..., L"runas", ...)`. When elevated, `nfm-collector.exe` runs `AuthorizeCollectorForCurrentUser()`—adding the user to `Performance Log Users`, granting `SeSystemProfilePrivilege`, and configuring DACLs on the ETW session and `SystemTraceProvider` GUIDs—so subsequent launches run without elevation.
- **Cross-UAC Split-Token Named Pipe Security**: A standard-user Host and an elevated Collector under the same Windows account have different `Logon SID`s due to UAC split tokens, but share the exact same account `TokenUser` SID. The Collector's owner-scoped Named Pipe (`Protocol V1`) sets `authorized_sid` to the current account's `TokenUser` SID and verifies both `user_sid` and `group_sids` upon client impersonation, rejecting other accounts and all remote connections (`FILE_PIPE_REJECT_REMOTE_CLIENTS`).

### 4. Protocol V1 Framing & Vendored `yyjson`
- **Framing**: 12-byte little-endian header (`magic = "NFM1" (0x314D464E)`, `uint16 version = 1`, `uint16 message_type`, `uint32 payload_length` capped at 256 KiB) followed by strict RFC 8259 UTF-8 JSON (`Hello`, `HelloAck`, `TrafficTick`, `RankingSnapshot`, `CollectorStatus`, `ShutdownRequest`).
- **Failure Attribution**: `CollectorStatus` carries an optional `reason` string naming the failing component (`<domain> <stage> failed (code=N)`), emitted only while the collector is `Degraded`/`Failed` or capture fails. An omitted `reason` means the pipeline is healthy, so a healthy frame stays byte-identical to earlier builds.
- **Ranking Payload Budget**: A `RankingSnapshot` never exceeds the 256 KiB payload cap silently. Inactive applications are retired by a wall-clock retention watermark (the realtime `EVENT_TRACE_LOGFILE::CurrentTime` stays 0 and is never used), and if a snapshot still cannot be encoded it is reduced to the longest ranked prefix plus the `collector:` fixed buckets, with a one-shot diagnostic in `nfm-collector.log`.
- **Static JSON Dependency**: `yyjson 0.12.0` is vendored in `third_party/yyjson/` and compiled statically into the native binaries for deterministic, zero-DLL config persistence, IPC framing, and Native/Web bridge serialization.

### 5. Surface Topology, Morphing Stage & Window Coordination
- **Dual-Window Native + On-Demand Web Architecture**:
  - **Native Floating Surface Window (`NativeMonitorSurface`)**: Constant 340 DIP width layered Win32 window (`WS_EX_LAYERED`, `UpdateLayeredWindow`) rendered in-process with Direct2D (software 32bpp premultiplied DIB target) and DirectWrite (`DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES`), hosting both the Dock Capsule and 340 DIP Monitor Panel with cubic-bezier morphing, 240 ms smooth height scaling, and 340 ms per-application FLIP reordering animations. Zero `msedgewebview2.exe` processes run while monitoring in the background.
  - **On-Demand & Reclaimed Settings Window**: Independent `Win32Window` + `WebView2Controller` created only when the user opens Settings or Traffic History. On cold open, the window appears immediately with a transient Direct2D/DirectWrite loading surface (`SettingsLoadingSurface` matching the active theme, header bar, close button, and spinning progress ring) while WebView2 boots hidden in the background and reveals seamlessly once navigation completes. A cold-start watchdog reloads a ready controller whose navigation completion is lost (10 s) and, after bounded retries, releases it and switches the overlay to an explicit failure caption so a wedged WebView2 cannot trap the window behind an endless spinner. Suspension is requested only after the first navigation completes and never while a navigation is in flight, because the hidden cold-start controller has no later visibility transition to wake a renderer suspended mid-load. On close, WebView2 drops to `COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW` + `TrySuspend` for a 60 s grace period (instant reopen), after which the controller, bridge, and shared `ICoreWebView2Environment` are released so all `msedgewebview2.exe` child processes exit cleanly.
  - **Browser Flags Through Environment Options**: Browser/renderer switches are passed via `ICoreWebView2EnvironmentOptions::AdditionalBrowserArguments` (`SpareRendererForSitePerProcess` disabled, native window occlusion detection disabled; full V8 JIT stays enabled for faster transient Settings cold start).
  - **Native Taskbar Monitor Window (`TaskbarSpeedWindow` + `SystemTelemetrySampler`)**: Optional lightweight taskbar-embedded window (`WS_POPUP` with `WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE` attached via `SetParent` to `Shell_TrayWnd` on Windows 10 and Windows 11) rendering real-time 1 Hz system hardware telemetry (`CPU: %`, `CPU: ℃`, `CPU: W`, `MEM: %`, `GPU: %`, `VRM: %` sampled via pure user-mode Windows PDH, `GlobalMemoryStatusEx`, and DXGI without kernel drivers) alongside paired upload/download rates (`↑:` / `↓:`) in a compact 2-row multi-column layout with native ClearType 9pt Microsoft YaHei typography, automatic taskbar background color sampling (`GetPixel` + `LWA_COLORKEY` transparency), monochrome theme-adaptive text, and a rich hover tooltip flyout showing detailed metrics (including `MEM` and `VRM` used/total GB). The flyout only appears after the pointer has dwelled on the overlay for at least 500 ms (`kTooltipHoverDelay`, armed once per entry by a `SetTimer` guard, cancelled on pointer leave, click, disable, or close), so transient pointer crossings never flash it. Dynamically places itself on the left edge when the Windows 11 XAML taskbar is centered (and Widgets are disabled) or immediately left of `TrayNotifyWnd` on Windows 10 and left-aligned Windows 11 taskbars while keeping sibling taskbar containers (`MSTaskSwWClass`) untouched; because it is parented directly to `Shell_TrayWnd` without independent `WS_EX_TOPMOST`, it moves, hides, and reveals natively in lockstep with `Shell_TrayWnd` across auto-hide slides, fullscreen applications, and `Win`-key Start Menu invocations. Left-clicking toggles the 340 DIP Monitor Panel (`on_context_menu_show_monitor`) and right-clicking opens the native context menu, which exposes a persisted master show/hide switch for the overlay itself (`display.show_taskbar_monitor`, default on, persisted through `ConfigDocumentKind::User`); the switch is independent of the per-item settings toggles, and the overlay renders only when the master switch is on and at least one item is selected (`IsTaskbarMonitorActive`), which also gates the 1 Hz telemetry sampling.
- **Deterministic `DockCapsuleCoordinator`**:
  - Coordinates `TrayOnly`, `CapsuleVisible`, and `PanelVisible` state transitions.
  - Crosses Windows drag thresholds (`SM_CXDRAG` / `SM_CYDRAG`) into a native `WM_SYSCOMMAND` (`SC_MOVE | HTCAPTION`) move loop, snapping on pointer release to the left or right edge of the target monitor's work area (`rcWork`) while reserving a 4 DIP margin for auto-hide taskbars.
  - Supports configurable hover reveal (default 350 ms), pointer-leave dismiss (default 250 ms), edge auto-hide (4 px peek strip), and fullscreen application detection (`ignore_hover_when_fullscreen` / `hide_capsule_when_fullscreen`).
  - **Presentation Self-Healing**: coordinator state is applied only on transitions, so `Win32Window` exposes live presentation facts (`IsWindowVisible`, `IsIconic`, `DWMWA_CLOAKED`, `WS_EX_TOPMOST` plus `GW_HWNDPREV` Z-order verification, and `GetWindowRect`) and `set_bounds` / `set_topmost` reconcile against the actual window using `SWP_NOOWNERZORDER` so per-thread owned IME helper windows (`Default IME` / `MSCTFIME UI`) cannot drag or pin the host HWND below normal windows or `Progman`. The Host's 1 s watchdog re-applies the intended surface whenever the HWND was hidden, minimized, moved, lost topmost, or was buried in Z-order (`WM_SETTINGCHANGE` `SPI_SETWORKAREA` also re-resolves monitor geometry), keeping the docked capsule recoverable without user interaction.
  - **Wall-Clock Frame Deltas**: `SetTimer` supplies only the cadence; each `WM_TIMER` derives its interval from `QueryPerformanceCounter` (bounded to 250 ms) before driving hover, dismiss, auto-hide, panel-resize delays and the watchdog, so interaction timings stay true to their configured milliseconds despite Windows quantizing and coalescing timer messages. The unclamped gap is logged past 750 ms as an external UI-thread stall, and the watchdog reconciles WebView2 bounds against the last requested size instead of polling the controller every second.

### 6. Authoritative Configuration & Cross-Path Startup Hygiene
- **Single Source of Truth (`AppConfig`)**: Defaults, units, legal ranges, and schema migrations are defined once in the C++ `config` module and persisted atomically to `<app_root>/data/config.json`. Host broadcasts `configChanged` with both current values and schema bounds (`min`, `max`, `step`, `unit`, `enums`) to the React UI.
- **Cross-Path Login Startup Governance (`StartupRegistration`)**: Toggling `startup.ui_at_login` scans both `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` and the user `Startup` folder, purging any stale entries matching `NetworkFlowMonitor` or `NetworkFlowMonitor.exe` across old disk locations before writing the quoted path of the active executable.

### 7. Traffic Pipeline Liveness & Self-Healing
- **Collector Liveness Signal (`DataLivenessMonitor`)**: `frames_received` counts every accepted frame while `ranking_frames_received` counts `RankingSnapshot` frames separately, evaluated once per second from the surface clock. Collector frames older than 3 s are logged, and 10 s without a frame restarts the collector process automatically; a ranking-only stall (ticks continue, panel/taskbar rates freeze) is logged and restarted the same way. A collector reporting `etw_session_active = false` for 3 s while streaming or remaining unavailable for 10 s while expected is restarted the same way, throttled by a 60 s recovery cooldown.
- **Silent-Failure Instrumentation**: WebView2 `PostWebMessageAsJson`, `Resume`, `TrySuspend`, and `Reload` results are logged on their failing/recovering edges, settings cold-start staleness is logged on every bounded recovery, environment/controller creation failures are logged instead of being discarded, and the collector's named failure (`reason`) is logged once per distinct value.
- **Startup Diagnostics**: `wWinMain` resolves the log directory and installs an unhandled-exception filter before any host object exists, so a crash during startup is recorded as `Unhandled exception 0x… at <module>+0x… (read|write address=0x…)` in `nfm-host.log` while WER still receives it. The single-instance path logs `Host startup skipped: another instance owns the single-instance mutex…` (or, when the mutex is held with no host window, an error).
