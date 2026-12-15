# Development, Quality Gate & Delivery

## Prerequisites

- **OS**: Windows 11 24H2 x64
- **C++ Toolchain**: Visual Studio 2022/2026 (Desktop development with C++ x64 workload), CMake 3.28+, Ninja, LLVM (`clang-format`, `clang-tidy`)

---

## Building & Running Tests

### 1. Authoritative Quality Gate (`tools/quality.ps1`)

`tools/quality.ps1` is the unified entry point for formatting, building, static analysis, testing, and packaging. It automatically locates Visual Studio C++ tools via `vswhere.exe` and caches the x64 developer environment in `build/.vsenv-x64.json`.

```powershell
# Format all C++ source files
powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Format

# Fast gate (headless daily development check)
powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Fast

# Full gate (Fast + clang-tidy + MSVC /analyze + Release build/tests + CPack ZIP)
powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Full

# Commit message & range validation (Conventional Commits)
powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Commit -CommitMessage "fix(host): example summary"
powershell -ExecutionPolicy Bypass -File tools/quality.ps1 -Mode Commit -CommitRange "HEAD~1..HEAD"
```

#### Gate Modes
- **Fast Mode**:
  1. Deprecation policy verification (rejects forbidden CMake CRT suppressions).
  2. Version consistency check across `CMakeLists.txt`, `resources/network_flow_monitor.rc`, and `.github/release-note/v<version>.md`.
  3. `clang-format --dry-run --Werror` across all C/C++ headers, sources, and tests.
  4. C++ Debug x64 configure + LSP compilation database generation (`build/windows-x64-tidy/compile_commands.json` consumed by `.clangd` without MSVC PCH flags).
  5. C++ Debug x64 build (`/W4 /WX /permissive- /sdl`, 0 warnings).
  6. C++ automated headless test suites (`ctest --output-on-failure -LE requires-admin`, 5 headless suites).
- **Full Mode**:
  - Runs everything in **Fast Mode**, plus:
  - `clang-tidy` & Clang Static Analyzer (`WarningsAsErrors: '*'`, 0 diagnostics enforced on exit code and output).
  - MSVC `/analyze` static analysis (0 warnings enforced on exit code and output).
  - C++ Release x64 build and test suites.
  - CPack portable ZIP archive generation.
- **Commit Mode**:
  - Validates commit message files (`-CommitMsgFile`), literal messages (`-CommitMessage`), or commit ranges (`-CommitRange`) against Conventional Commits (`feat|fix|docs|style|refactor|perf|test|build|ci|chore|revert`).

### 2. Capability Matrix & Diagnostic Parity

| Capability | Provider / Configuration | Command / Task | Scope | Enforcement Phase / Severity | Status |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Formatting / format check** | `clang-format` | `tools/quality.ps1 -Mode Fast` | `src/`, `include/`, `tests/` | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Syntax / compile** | MSVC C++20 (`cl.exe`) | `tools/quality.ps1 -Mode Fast` | All C++ targets | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Type check** | MSVC C++20 | `tools/quality.ps1 -Mode Fast` | `src/`, `include/`, `tests/` | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Lint & LSP parity** | `.clangd` + `.clang-tidy` (`WarningsAsErrors: '*'`) | `tools/quality.ps1 -Mode Full` | All first-party C++ TUs | Pre-commit (`Full`) & CI (`Full`) / Error (0 warnings/diagnostics) | Verified |
| **Compiler warnings** | MSVC `/W4 /WX /permissive- /sdl` | `tools/quality.ps1 -Mode Fast` | All first-party C++ targets | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Deprecated / obsolete API** | Deprecation policy + MSVC `/W4 /WX` | `tools/quality.ps1 -Mode Fast` | CMake & C++ | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Static analysis** | `clang-tidy` (`clang-analyzer-*`, `bugprone-*`, `concurrency-*`) + MSVC `/analyze` | `tools/quality.ps1 -Mode Full` | All first-party C++ targets | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Unused / unreachable code** | `.clangd` (`UnusedIncludes: Strict`), `misc-unused-*` | `tools/quality.ps1 -Mode Fast` / `Full` | C++ | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Tests** | CTest (`nfm_tests`, 5 headless suites + 1 admin ETW suite) | `tools/quality.ps1 -Mode Fast` | Debug & Release C++ | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Build validation** | CMake Release x64 + CPack ZIP | `tools/quality.ps1 -Mode Full` | `NetworkFlowMonitor.exe` | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Dependency / manifest / config** | vendored `yyjson 0.12.0`, CMake presets | `tools/quality.ps1 -Mode Fast` | Root & `cmake/` | Pre-commit (`Full`) & CI (`Full`) / Error | Verified |
| **Application version consistency** | `CMakeLists.txt` SSOT (`0.4.1`) vs `.rc`, `.github/release-note/v<ver>.md`, Git tag | `tools/quality.ps1 -Mode Fast` + CI `meta` | All manifests & release notes | Pre-commit (`Full`) & CI Release / Error | Verified |
| **Commit message validation** | Conventional Commits validator in `tools/quality.ps1 -Mode Commit` | `tools/quality.ps1 -Mode Commit` | `commit-msg` hook & CI commit range | `commit-msg` hook & CI / Error | Verified |
| **Git hooks** | `.githooks/pre-commit` (`Full`), `commit-msg` (`Commit`) | `git config --local core.hooksPath .githooks` | Local repository | Local Git lifecycle | Verified |
| **CI Quality Gate** | `.github/workflows/quality-and-publish.yml` | `tools/quality.ps1 -Mode Full -Clean` | Windows x64 full matrix & release | Push, PR, Release tag | Verified |

#### Diagnostic Limits & Baseline Policy
- **Zero Historical Debt Baseline**: The repository maintains 0 accepted warnings and 0 static-analysis suppressions in baseline. All newly introduced compiler, linter, or static-analyzer diagnostics block completion.
- **LSP (`clangd`) Compilation Database**: `.clangd` points to `build/windows-x64-tidy/compile_commands.json` (which disables MSVC `/Yu`/`/Fp`/`/FI` precompiled headers that `clangd` cannot parse) and strips MSVC-only driver flags (`/Zc:preprocessor`, `/external:anglebrackets`, `/sdl`, `/RTC1`). Running `tools/quality.ps1 -Mode Fast` automatically generates this compilation database on a fresh clone.
- **Admin-Only Integration Suite**: `collector.etw_integration` requires an elevated token (`requires-admin` CTest label) and is verified via `tools/portable-acceptance.ps1` on target hosts.

### 3. Direct CMake & Git Hook Commands

```powershell
# Activate versioned Git hooks on a fresh clone
git config --local core.hooksPath .githooks

# C++ Debug build & tests
cmake --preset windows-x64-debug
cmake --build --preset windows-x64-debug
ctest --preset windows-x64-debug --output-on-failure -LE requires-admin

# Run a single C++ test suite directly
.\build\windows-x64-debug\nfm_tests.exe config.suite
```

---

## Portable Packaging & Delivery Layout

Run `tools/package.ps1` to produce a clean Release portable archive in `build/dist/`:

```powershell
powershell -ExecutionPolicy Bypass -File tools/package.ps1 -Configuration Release
```

The resulting `NetworkFlowMonitor-<version>-win-x64.zip` is self-contained (statically linking MSVC runtime and `yyjson`) and keeps all runtime state inside the portable application directory:

```text
NetworkFlowMonitor/
├── NetworkFlowMonitor.exe     # Single-process C++20 Win32/Direct2D/ETW Monitor
├── nfm-collector.exe         # TEMP upgrade bridge: pre-0.4.0 updaters require this name; removed on start
├── ui/index.html              # TEMP upgrade bridge: pre-0.4.0 updaters require this path; removed on start
├── README.md
├── LICENSE
├── data/                      # Created at runtime under application root
│   ├── config.json            # Atomic user configuration
│   └── traffic_history.json   # Persistent traffic history store
└── logs/                      # Created at runtime under application root
    ├── nfm-host.log           # Host diagnostic log (max 2 MiB per file)
    ├── nfm-host.1.log .. 5    # Size-capped rotating log archives
    ├── nfm-collector.log      # ETW session log (max 1 MiB, single .1 archive)
    └── nfm-collector.log.1    # Previous ETW session log
```

---

## Target-Host Acceptance Checklist (Windows 11 x64)

### 1. Collector & Elevation
- Standard-user launch of `NetworkFlowMonitor.exe` automatically prompts UAC (`runas`) on first run if ETW privileges are not yet configured, and persists one-time ETW authorization (`Performance Log Users` + `SeSystemProfilePrivilege` + ETW GUID DACL).
- Subsequent standard-user launches and `HKCU\Run` login startups connect without UAC prompts.
- Collector lifecycle probe (`tools/portable-acceptance.ps1` run as Administrator) confirms clean startup, window-close termination, exit code `0`, and removal of the `NetworkFlowMonitor.SystemTrace` ETW session.

### 2. Surface & Interaction
- **Dock Capsule**: Renders configurable linear or logarithmic bidirectional download/upload gradient fills, supports custom two-tone color presets, and honors the Windows client-area animation setting (`SPI_GETCLIENTAREAANIMATION`).
- **Hover & Click**: 350 ms hover or immediate click expands the 340 DIP Monitor Panel with smooth morphing transition; pointer leave collapses back after dismiss delay unless Pinned.
- **Native Drag & Edge Snap**: Dragging capsule or panel header beyond `SM_CXDRAG`/`SM_CYDRAG` invokes smooth native system move and snaps to the left or right edge of the release monitor's work area (`rcWork`), preserving a 4 DIP margin for auto-hide taskbars.
- **Fullscreen Yield**: Active fullscreen applications on the same monitor trigger click-through lock (`ignore_hover_when_fullscreen`) or capsule hiding (`hide_capsule_when_fullscreen`).
- **Settings Center**: Opens instantaneously as a native Direct2D window, synchronizes General / Capsule / Taskbar / Traffic History settings in real time, and cleans up stale cross-path `HKCU\Run` entries when toggling login startup.
