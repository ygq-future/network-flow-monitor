#include "network_flow_monitor/host/platform/win32_window.h"

#include <algorithm>
#include <array>
#include <dwmapi.h>
#include <shellapi.h>
#include <utility>
#include <windowsx.h>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmDarkMode = 20;
#else
constexpr DWORD kDwmDarkMode = DWMWA_USE_IMMERSIVE_DARK_MODE;
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
constexpr DWORD kDwmCornerPref = 33;
#else
constexpr DWORD kDwmCornerPref = DWMWA_WINDOW_CORNER_PREFERENCE;
#endif
#ifndef DWMWA_BORDER_COLOR
constexpr DWORD kDwmBorderColor = 34;
#else
constexpr DWORD kDwmBorderColor = DWMWA_BORDER_COLOR;
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
constexpr DWORD kDwmBackdropType = 38;
#else
constexpr DWORD kDwmBackdropType = DWMWA_SYSTEMBACKDROP_TYPE;
#endif

namespace nfm::host::platform {
namespace {

constexpr COLORREF kDwmColorNone = 0xFFFFFFFE;
constexpr COLORREF kDwmColorDefault = 0xFFFFFFFF;
constexpr UINT kMsgPostUiTask = WM_USER + 100;
constexpr UINT kMsgTrayIcon = WM_USER + 101;
constexpr UINT kTrayIconId = 1;
constexpr UINT_PTR kClockTimerId = 1;
constexpr UINT kClockDefaultMs = 8;
constexpr int kAutoHideBarDip = 4;
constexpr WPARAM kSysDragMove = SC_MOVE | HTCAPTION;
constexpr UINT kSwpStyleFlags =
    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;

constexpr int kCmdShow = 1001;
constexpr int kCmdSettings = 1002;
constexpr int kCmdRetry = 1003;
constexpr int kCmdExit = 1004;
constexpr int kCmdPin = 1005;
constexpr int kCmdHistory = 1006;
constexpr int kCmdTaskbar = 1007;

std::string display_device_id(const wchar_t* name) {
    const int n =
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) {
        return "primary";
    }
    std::string res(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, -1, res.data(), n, nullptr, nullptr);
    res.resize(static_cast<std::size_t>(n - 1));
    return res;
}

struct AutoHideQuery {
    const RECT& rect;
    UINT edge;
    UINT dpi;
};

std::int32_t auto_hide_reservation_px(AutoHideQuery q) noexcept {
    APPBARDATA ab{.cbSize = sizeof(APPBARDATA), .uEdge = q.edge, .rc = q.rect};
    return SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &ab) == 0
               ? 0
               : MulDiv(kAutoHideBarDip, static_cast<int>(q.dpi), 96);
}

[[nodiscard]] std::optional<surface::MonitorArea> monitor_area_from_hmonitor(HMONITOR hmon) {
    if (hmon == nullptr) {
        return std::nullopt;
    }
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hmon, &mi) == 0) {
        return std::nullopt;
    }
    UINT dpi_x = 96;
    UINT dpi_y = 96;
    using GetDpiFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const auto kGetDpi = []() noexcept -> GetDpiFn {
        HMODULE shcore = LoadLibraryW(L"shcore.dll");
        // NOLINTNEXTLINE(clang-diagnostic-cast-function-type)
        return shcore != nullptr
                   ? reinterpret_cast<GetDpiFn>(GetProcAddress(shcore, "GetDpiForMonitor"))
                   : nullptr;
    }();
    if (kGetDpi != nullptr) {
        static_cast<void>(kGetDpi(hmon, 0, &dpi_x, &dpi_y));
    }
    return surface::MonitorArea{
        .monitor_id = display_device_id(mi.szDevice),
        .left_px = mi.rcMonitor.left,
        .top_px = mi.rcMonitor.top,
        .right_px = mi.rcMonitor.right,
        .bottom_px = mi.rcMonitor.bottom,
        .work_left_px = mi.rcWork.left,
        .work_top_px = mi.rcWork.top,
        .work_right_px = mi.rcWork.right,
        .work_bottom_px = mi.rcWork.bottom,
        .auto_hide_left_reservation_px = auto_hide_reservation_px({mi.rcMonitor, ABE_LEFT, dpi_x}),
        .auto_hide_top_reservation_px = auto_hide_reservation_px({mi.rcMonitor, ABE_TOP, dpi_x}),
        .auto_hide_right_reservation_px =
            auto_hide_reservation_px({mi.rcMonitor, ABE_RIGHT, dpi_x}),
        .auto_hide_bottom_reservation_px =
            auto_hide_reservation_px({mi.rcMonitor, ABE_BOTTOM, dpi_x}),
        .is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0,
        .dpi = dpi_x,
    };
}

[[nodiscard]] HICON load_app_icon(HINSTANCE inst, bool small_icon) noexcept {
    const int cx = GetSystemMetrics(small_icon ? SM_CXSMICON : SM_CXICON);
    const int cy = GetSystemMetrics(small_icon ? SM_CYSMICON : SM_CYICON);
    auto* ico = static_cast<HICON>(
        LoadImageW(inst, MAKEINTRESOURCEW(101), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR | LR_SHARED));
    return ico != nullptr ? ico : LoadIconW(nullptr, IDI_APPLICATION);
}

[[nodiscard]] bool is_cloaked_window(HWND hwnd) noexcept {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
           cloaked != 0;
}

[[nodiscard]] bool key_down(int vk) noexcept {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

} // namespace

std::chrono::milliseconds tick_elapsed_from_counter_delta(
    std::int64_t delta_ticks, std::int64_t counter_frequency,
    std::chrono::milliseconds max_elapsed) noexcept {
    if (counter_frequency <= 0 || delta_ticks <= 0 || max_elapsed.count() <= 0) {
        return std::chrono::milliseconds{0};
    }
    const std::int64_t clamped =
        std::min(delta_ticks, ((max_elapsed.count() * counter_frequency) / 1000) + 1);
    const std::int64_t ms = ((clamped * 1000) + (counter_frequency / 2)) / counter_frequency;
    return std::chrono::milliseconds{std::min(ms, max_elapsed.count())};
}

bool resolve_chinese_locale(config::LanguageMode language_mode,
                            LANGID system_ui_language) noexcept {
    if (language_mode == config::LanguageMode::SimplifiedChinese) {
        return true;
    }
    if (language_mode == config::LanguageMode::English) {
        return false;
    }
    return PRIMARYLANGID(system_ui_language) == LANG_CHINESE;
}

bool resolve_chinese_locale(config::LanguageMode language_mode) noexcept {
    return resolve_chinese_locale(language_mode, GetUserDefaultUILanguage());
}

Win32Window::Win32Window(WindowConfig config) : config_(std::move(config)) {}

Win32Window::~Win32Window() {
    close();
    if (class_registered_) {
        UnregisterClassW(config_.class_name.c_str(), GetModuleHandleW(nullptr));
        class_registered_ = false;
    }
    if (background_brush_ != nullptr) {
        DeleteObject(background_brush_);
        background_brush_ = nullptr;
    }
}

bool Win32Window::create(IWindowEventListener* listener) {
    listener_ = listener;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    HICON big_ico = load_app_icon(inst, false);
    HICON small_ico = load_app_icon(inst, true);
    if (!config_.transparent_backdrop) {
        background_brush_ = CreateSolidBrush(RGB(15, 23, 42));
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = inst;
    wc.hIcon = big_ico;
    wc.hIconSm = small_ico;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = background_brush_;
    wc.lpszClassName = config_.class_name.c_str();
    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    class_registered_ = true;

    const DWORD style =
        (config_.frameless ? WS_POPUP : WS_OVERLAPPEDWINDOW) | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    DWORD ex = (config_.tool_window ? WS_EX_TOOLWINDOW : WS_EX_APPWINDOW) |
               (config_.topmost ? WS_EX_TOPMOST : 0U) |
               (config_.layered_native_surface ? WS_EX_LAYERED : 0U);
    hwnd_ = CreateWindowExW(ex, config_.class_name.c_str(), config_.title.c_str(), style,
                            config_.initial_x, config_.initial_y, config_.initial_width,
                            config_.initial_height, nullptr, nullptr, inst, this);
    if (hwnd_ == nullptr) {
        return false;
    }
    if (config_.frameless && !config_.layered_native_surface) {
        const int ext = config_.transparent_backdrop ? -1 : 1;
        MARGINS m{ext, ext, ext, ext};
        DwmExtendFrameIntoClientArea(hwnd_, &m);
        configure_surface_chrome(false, true);
    }

    taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");
    SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(big_ico));
    SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(small_ico));
    if (listener_ != nullptr) {
        listener_->on_window_created(hwnd_);
    }
    if (config_.tool_window) {
        LARGE_INTEGER q{};
        if (QueryPerformanceFrequency(&q) != FALSE) {
            tick_counter_frequency_ = q.QuadPart;
        }
        if (QueryPerformanceCounter(&q) != FALSE) {
            last_tick_counter_ = q.QuadPart;
        }
        set_surface_clock_interval_ms(50U);
    }
    return true;
}

void Win32Window::set_surface_clock_interval_ms(UINT interval_ms) noexcept {
    if (hwnd_ == nullptr || !config_.tool_window || interval_ms == 0U ||
        current_clock_interval_ms_ == interval_ms) {
        return;
    }
    current_clock_interval_ms_ = interval_ms;
    SetTimer(hwnd_, kClockTimerId, interval_ms, nullptr);
}

void Win32Window::show(int cmd_show) {
    if (hwnd_ == nullptr) {
        return;
    }
    if (IsIconic(hwnd_) != 0 && cmd_show != SW_HIDE && cmd_show != SW_MINIMIZE) {
        ShowWindow(hwnd_, SW_RESTORE);
    }
    if (cmd_show != SW_HIDE && cmd_show != SW_MINIMIZE && IsWindowVisible(hwnd_) != FALSE) {
        return;
    }
    ShowWindow(hwnd_, cmd_show);
    UpdateWindow(hwnd_);
}

void Win32Window::hide() {
    if (hwnd_ != nullptr) {
        surface_pointer_inside_ = false;
        surface_button_down_ = false;
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void Win32Window::set_bounds(int x, int y, int width, int height) {
    if (hwnd_ == nullptr) {
        return;
    }
    if (IsIconic(hwnd_) != 0) {
        ShowWindow(hwnd_, SW_RESTORE);
    }
    UINT flags = SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS;
    RECT cur{};
    if (GetWindowRect(hwnd_, &cur) != FALSE) {
        const bool same_sz = (cur.right - cur.left == width && cur.bottom - cur.top == height);
        const bool same_pos = (cur.left == x && cur.top == y);
        if (same_sz && same_pos) {
            return;
        }
        if (same_sz) {
            flags |= SWP_NOSIZE;
        }
        if (same_pos) {
            flags |= SWP_NOMOVE;
        }
    }
    SetWindowPos(hwnd_, nullptr, x, y, width, height, flags);
}

void Win32Window::set_logical_hit_bounds(int x, int y, int width, int height) noexcept {
    has_logical_hit_bounds_ = true;
    logical_hit_rect_ = {x, y, x + width, y + height};
}

void Win32Window::clear_logical_hit_bounds() noexcept {
    has_logical_hit_bounds_ = false;
}

void Win32Window::set_topmost(bool topmost, bool force_z_order) {
    if (hwnd_ == nullptr || (!force_z_order && topmost_initialized_ && last_topmost_ == topmost &&
                             is_topmost() == topmost)) {
        return;
    }
    topmost_initialized_ = true;
    last_topmost_ = topmost;
    SetWindowPos(hwnd_, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

void Win32Window::begin_interactive_drag() noexcept {
    surface_button_down_ = true;
    if (hwnd_ != nullptr) {
        SetCapture(hwnd_);
    }
}

void Win32Window::perform_system_move() noexcept {
    if (hwnd_ == nullptr) {
        return;
    }
    surface_button_down_ = false;
    in_system_move_loop_ = true;
    ReleaseCapture();
    SetForegroundWindow(hwnd_);
    SendMessageW(hwnd_, WM_SYSCOMMAND, kSysDragMove, 0);
    in_system_move_loop_ = false;
    try {
        POINT pt{};
        if (!key_down(VK_ESCAPE) && GetCursorPos(&pt) != FALSE) {
            if (listener_ != nullptr) {
                listener_->on_surface_pointer_up({pt.x, pt.y});
            }
            RECT rc{};
            if (GetWindowRect(hwnd_, &rc) != FALSE) {
                const RECT& chk = has_logical_hit_bounds_ ? logical_hit_rect_ : rc;
                surface_pointer_inside_ = (PtInRect(&chk, pt) != FALSE);
                if (!surface_pointer_inside_ && listener_ != nullptr) {
                    listener_->on_surface_pointer_leave();
                }
            }
        } else if (listener_ != nullptr) {
            listener_->on_surface_pointer_cancel();
        }
    } catch (...) {
    }
}

void Win32Window::set_click_through(bool click_through) {
    if (hwnd_ == nullptr) {
        return;
    }
    explicit_click_through_ = click_through;
    bool eff = click_through;
    if (!eff && has_logical_hit_bounds_ && !surface_button_down_) {
        POINT pt{};
        if (GetCursorPos(&pt) != FALSE) {
            eff = (PtInRect(&logical_hit_rect_, pt) == FALSE);
        }
    }
    if (click_through) {
        surface_pointer_inside_ = false;
        surface_button_down_ = false;
    }
    if (click_through_enabled_ != eff) {
        apply_click_through_ex_style(eff);
    }
}

void Win32Window::apply_click_through_ex_style(bool want_click_through) noexcept {
    if (hwnd_ == nullptr) {
        return;
    }
    click_through_enabled_ = want_click_through;
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    const LONG_PTR mask = config_.layered_native_surface
                              ? static_cast<LONG_PTR>(WS_EX_TRANSPARENT)
                              : static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_LAYERED);
    ex = want_click_through ? (ex | mask) : (ex & ~mask);
    if (config_.layered_native_surface) {
        ex |= static_cast<LONG_PTR>(WS_EX_LAYERED);
    }
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, kSwpStyleFlags);
}

void Win32Window::set_taskbar_visibility(bool app_window) {
    if (hwnd_ == nullptr || (chrome_initialized_ && last_app_window_ == app_window)) {
        return;
    }
    last_app_window_ = app_window;
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    ex = app_window ? ((ex & ~static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) | WS_EX_APPWINDOW)
                    : ((ex & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW)) | WS_EX_TOOLWINDOW);
    SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex);
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, kSwpStyleFlags);
}

void Win32Window::configure_surface_chrome(bool rounded_frame, bool dark_mode) {
    if (hwnd_ == nullptr || !config_.frameless ||
        (chrome_initialized_ && last_rounded_frame_ == rounded_frame &&
         last_dark_mode_ == dark_mode)) {
        return;
    }
    chrome_initialized_ = true;
    last_rounded_frame_ = rounded_frame;
    last_dark_mode_ = dark_mode;
    const BOOL use_dark = dark_mode ? TRUE : FALSE;
    const DWM_WINDOW_CORNER_PREFERENCE corner = rounded_frame ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    const COLORREF border = rounded_frame ? kDwmColorDefault : kDwmColorNone;
    constexpr int kBackdropDisable = 1;
    DwmSetWindowAttribute(hwnd_, kDwmDarkMode, &use_dark, sizeof(use_dark));
    DwmSetWindowAttribute(hwnd_, kDwmCornerPref, &corner, sizeof(corner));
    DwmSetWindowAttribute(hwnd_, kDwmBorderColor, &border, sizeof(border));
    DwmSetWindowAttribute(hwnd_, kDwmBackdropType, &kBackdropDisable, sizeof(kBackdropDisable));
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, kSwpStyleFlags);
}

bool Win32Window::is_system_dark_mode() noexcept {
    DWORD val = 1;
    DWORD sz = sizeof(val);
    return RegGetValueW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &val,
                        &sz) != ERROR_SUCCESS ||
           val == 0;
}

void Win32Window::show_context_menu(const ContextMenuOptions& options) {
    if (hwnd_ == nullptr) {
        return;
    }
    POINT pt{};
    if (GetCursorPos(&pt) == FALSE && options.screen_x >= 0 && options.screen_y >= 0) {
        pt = {options.screen_x, options.screen_y};
    }
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    struct MenuLabel {
        const wchar_t* zh_on;
        const wchar_t* zh_off;
        const wchar_t* en_on;
        const wchar_t* en_off;
    };
    auto pick = [&](const MenuLabel& label, bool flag) {
        if (options.is_chinese) {
            return flag ? label.zh_on : label.zh_off;
        }
        return flag ? label.en_on : label.en_off;
    };
    AppendMenuW(menu, MF_STRING, kCmdShow,
                pick({.zh_on = L"隐藏监控",
                      .zh_off = L"显示监控",
                      .en_on = L"Hide Monitor",
                      .en_off = L"Show Monitor"},
                     options.is_panel_visible));
    AppendMenuW(
        menu, MF_STRING, kCmdPin,
        pick({.zh_on = L"取消固定", .zh_off = L"固定显示", .en_on = L"Unpin", .en_off = L"Pin"},
             options.is_pinned));
    AppendMenuW(menu, MF_STRING, kCmdTaskbar,
                pick({.zh_on = L"隐藏任务栏监控",
                      .zh_off = L"显示任务栏监控",
                      .en_on = L"Hide Taskbar Monitor",
                      .en_off = L"Show Taskbar Monitor"},
                     options.is_taskbar_monitor_visible));
    AppendMenuW(menu, MF_STRING, kCmdSettings, options.is_chinese ? L"设置" : L"Settings");
    AppendMenuW(menu, MF_STRING, kCmdHistory,
                options.is_chinese ? L"流量统计" : L"Traffic History");
    AppendMenuW(menu, MF_STRING, kCmdRetry,
                pick({.zh_on = L"重试采集器",
                      .zh_off = L"重启采集器",
                      .en_on = L"Retry Collector",
                      .en_off = L"Restart Collector"},
                     options.can_retry_collector));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdExit, options.is_chinese ? L"退出" : L"Exit");

    if (listener_ != nullptr) {
        listener_->on_context_menu_opened();
    }
    SetForegroundWindow(hwnd_);
    const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y,
                                   0, hwnd_, nullptr);
    DestroyMenu(menu);

    POINT end_pt{};
    RECT rc{};
    GetCursorPos(&end_pt);
    GetWindowRect(hwnd_, &rc);
    outside_button_was_down_ = key_down(VK_LBUTTON) || key_down(VK_RBUTTON);
    if (listener_ == nullptr) {
        return;
    }
    listener_->on_context_menu_closed(PtInRect(&rc, end_pt) != 0);
    switch (cmd) {
    case kCmdShow:
        listener_->on_context_menu_show_monitor();
        break;
    case kCmdPin:
        listener_->on_context_menu_toggle_pin();
        break;
    case kCmdTaskbar:
        listener_->on_context_menu_toggle_taskbar_monitor();
        break;
    case kCmdSettings:
        listener_->on_context_menu_settings();
        break;
    case kCmdHistory:
        listener_->on_context_menu_traffic_history();
        break;
    case kCmdRetry:
        listener_->on_context_menu_retry_collector();
        break;
    case kCmdExit:
        listener_->on_context_menu_exit();
        break;
    default:
        break;
    }
}

std::vector<surface::MonitorArea> Win32Window::enumerate_monitors() {
    std::vector<surface::MonitorArea> res;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR hmon, HDC /*hdc*/, LPRECT /*rc*/, LPARAM lp) -> BOOL {
            // NOLINTNEXTLINE(performance-no-int-to-ptr)
            auto* out = reinterpret_cast<std::vector<surface::MonitorArea>*>(lp);
            if (auto a = monitor_area_from_hmonitor(hmon)) {
                out->push_back(std::move(*a));
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&res));
    if (res.empty()) {
        RECT work{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        static_cast<void>(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0));
        res.push_back({.monitor_id = "primary",
                       .right_px = GetSystemMetrics(SM_CXSCREEN),
                       .bottom_px = GetSystemMetrics(SM_CYSCREEN),
                       .work_left_px = work.left,
                       .work_top_px = work.top,
                       .work_right_px = work.right,
                       .work_bottom_px = work.bottom,
                       .is_primary = true,
                       .dpi = 96});
    }
    return res;
}

std::optional<surface::MonitorArea> Win32Window::monitor_area_for_window(HWND hwnd) {
    if (hwnd == nullptr || IsWindow(hwnd) == FALSE) {
        return std::nullopt;
    }
    return monitor_area_from_hmonitor(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
}

bool Win32Window::is_foreground_fullscreen_on_same_monitor(HWND product_window) {
    if (product_window == nullptr) {
        return false;
    }
    HWND fg = GetForegroundWindow();
    if (fg != nullptr) {
        if (HWND root = GetAncestor(fg, GA_ROOT); root != nullptr) {
            fg = root;
        }
    }
    if (fg == nullptr || fg == product_window || IsWindowVisible(fg) == 0 || IsIconic(fg) != 0) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId() || is_cloaked_window(fg)) {
        return false;
    }
    std::array<wchar_t, 64> cls_buf{};
    if (GetClassNameW(fg, cls_buf.data(), static_cast<int>(cls_buf.size())) > 0) {
        constexpr std::array<std::wstring_view, 9> kIgnored = {
            L"Progman",
            L"WorkerW",
            L"Shell_TrayWnd",
            L"Shell_SecondaryTrayWnd",
            L"XamlExplorerHostIslandWindow",
            L"Windows.UI.Core.CoreWindow",
            L"TopLevelWindowForOverflowXamlIsland",
            L"NetworkFlowMonitor_SettingsWindow",
            L"NetworkFlowMonitor_HostWindow",
        };
        if (std::ranges::find(kIgnored, std::wstring_view{cls_buf.data()}) != kIgnored.end()) {
            return false;
        }
    }
    HMONITOR fg_mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    if (MonitorFromWindow(product_window, MONITOR_DEFAULTTONEAREST) != fg_mon) {
        return false;
    }
    MONITORINFO mi{.cbSize = sizeof(mi)};
    RECT rc{};
    if (GetMonitorInfoW(fg_mon, &mi) == 0 || GetWindowRect(fg, &rc) == 0) {
        return false;
    }
    auto covers = [&](const RECT& r) {
        return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top &&
               r.right >= mi.rcMonitor.right && r.bottom >= mi.rcMonitor.bottom;
    };
    if (covers(rc)) {
        return true;
    }
    RECT cli{};
    POINT tl{0, 0};
    if (GetClientRect(fg, &cli) != 0) {
        POINT br{cli.right, cli.bottom};
        if (ClientToScreen(fg, &tl) != 0 && ClientToScreen(fg, &br) != 0) {
            return covers({tl.x, tl.y, br.x, br.y});
        }
    }
    return false;
}

surface::DragThresholdPx Win32Window::system_drag_threshold() noexcept {
    return {std::max(1, GetSystemMetrics(SM_CXDRAG)), std::max(1, GetSystemMetrics(SM_CYDRAG))};
}

void Win32Window::close() {
    remove_tray_icon();
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

bool Win32Window::create_tray_icon() {
    if (hwnd_ == nullptr) {
        return false;
    }
    tray_icon_requested_ = true;
    if (tray_icon_active_) {
        return true;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = kMsgTrayIcon;
    nid.hIcon = load_app_icon(GetModuleHandleW(nullptr), true);
    wcsncpy_s(nid.szTip, config_.title.c_str(), _TRUNCATE);
    tray_icon_active_ = (Shell_NotifyIconW(NIM_ADD, &nid) == TRUE);
    return tray_icon_active_;
}

void Win32Window::remove_tray_icon() {
    tray_icon_requested_ = false;
    if (hwnd_ != nullptr && tray_icon_active_) {
        NOTIFYICONDATAW nid{.cbSize = sizeof(NOTIFYICONDATAW), .hWnd = hwnd_, .uID = kTrayIconId};
        Shell_NotifyIconW(NIM_DELETE, &nid);
        tray_icon_active_ = false;
    }
}

bool Win32Window::contains_tray_icon_point(POINT pt) const noexcept {
    if (!tray_icon_active_ || hwnd_ == nullptr) {
        return false;
    }
    NOTIFYICONIDENTIFIER id{};
    id.cbSize = sizeof(id);
    id.hWnd = hwnd_;
    id.uID = kTrayIconId;
    RECT rc{};
    return SUCCEEDED(::Shell_NotifyIconGetRect(&id, &rc)) && ::PtInRect(&rc, pt) != FALSE;
}

void Win32Window::post_ui_task(std::function<void()> task) {
    if (hwnd_ == nullptr || !task) {
        return;
    }
    {
        const std::scoped_lock lock(task_mutex_);
        task_queue_.push(std::move(task));
    }
    static_cast<void>(PostMessageW(hwnd_, kMsgPostUiTask, 0, 0));
}

std::uint32_t Win32Window::dpi() const noexcept {
    return hwnd_ != nullptr ? GetDpiForWindow(hwnd_) : 96U;
}

double Win32Window::dpi_scale() const noexcept {
    return static_cast<double>(dpi()) / 96.0;
}

bool Win32Window::is_presented() const noexcept {
    return hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE && IsIconic(hwnd_) == 0 &&
           !is_cloaked_window(hwnd_);
}

bool Win32Window::is_topmost() const noexcept {
    if (hwnd_ == nullptr || (GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
        return false;
    }
    if (IsWindowVisible(hwnd_) == FALSE) {
        return true;
    }
    RECT self_rc{};
    const bool has_self = (GetWindowRect(hwnd_, &self_rc) != FALSE);
    constexpr std::array<std::wstring_view, 7> kAllowedTopmost = {
        L"Shell_TrayWnd",
        L"Shell_SecondaryTrayWnd",
        L"TopLevelWindowForOverflowXamlIsland",
        L"Xaml_WindowedPopupClass",
        L"XamlExplorerHostIslandWindow",
        L"tooltips_class32",
        L"#32768",
    };
    int steps = 0;
    for (HWND prev = GetWindow(hwnd_, GW_HWNDPREV); prev != nullptr && steps < 256;
         prev = GetWindow(prev, GW_HWNDPREV), ++steps) {
        if (IsWindowVisible(prev) == FALSE || IsIconic(prev) != 0 || is_cloaked_window(prev)) {
            continue;
        }
        if ((GetWindowLongPtrW(prev, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) {
            return false;
        }
        RECT pr{};
        RECT inter{};
        if (!has_self || GetWindowRect(prev, &pr) == FALSE ||
            IntersectRect(&inter, &self_rc, &pr) == FALSE) {
            continue;
        }
        std::array<wchar_t, 64> cls_buf{};
        if (GetClassNameW(prev, cls_buf.data(), static_cast<int>(cls_buf.size())) > 0 &&
            std::ranges::find(kAllowedTopmost, std::wstring_view{cls_buf.data()}) !=
                kAllowedTopmost.end()) {
            continue;
        }
        return false;
    }
    return true;
}

bool Win32Window::get_bounds(RECT* bounds) const noexcept {
    return hwnd_ != nullptr && bounds != nullptr && GetWindowRect(hwnd_, bounds) != FALSE;
}

std::chrono::milliseconds Win32Window::last_tick_gap() const noexcept {
    return last_tick_gap_;
}

std::chrono::milliseconds Win32Window::next_tick_elapsed() noexcept {
    LARGE_INTEGER now{};
    if (tick_counter_frequency_ <= 0 || QueryPerformanceCounter(&now) == FALSE ||
        last_tick_counter_ == 0) {
        if (now.QuadPart != 0) {
            last_tick_counter_ = now.QuadPart;
        }
        last_tick_gap_ = std::chrono::milliseconds{kClockDefaultMs};
        return last_tick_gap_;
    }
    const std::int64_t dt = now.QuadPart - last_tick_counter_;
    last_tick_counter_ = now.QuadPart;
    last_tick_gap_ =
        tick_elapsed_from_counter_delta(dt, tick_counter_frequency_, kMaximumObservedTickGap);
    return tick_elapsed_from_counter_delta(dt, tick_counter_frequency_);
}

int Win32Window::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void Win32Window::exit_message_loop(int exit_code) {
    PostQuitMessage(exit_code);
}

LRESULT CALLBACK Win32Window::window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    auto* self = reinterpret_cast<Win32Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (self == nullptr) {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (self->taskbar_created_msg_ != 0U && msg == self->taskbar_created_msg_) {
        if (self->tray_icon_requested_) {
            self->tray_icon_active_ = false;
            static_cast<void>(self->create_tray_icon());
        }
        if (self->listener_ != nullptr) {
            self->listener_->on_taskbar_created();
        }
        return 0;
    }
    auto* L = self->listener_;
    switch (msg) {
    case WM_NCCALCSIZE:
        if (self->config_.frameless && wparam == TRUE) {
            if (IsZoomed(hwnd) != 0) {
                MONITORINFO mi{.cbSize = sizeof(mi)};
                if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi) != 0) {
                    // NOLINTNEXTLINE(performance-no-int-to-ptr)
                    reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam)->rgrc[0] = mi.rcWork;
                }
            }
            return 0;
        }
        break;
    case WM_NCHITTEST:
        if (self->config_.frameless) {
            return HTCLIENT;
        }
        break;
    case WM_SYSCOMMAND:
        if (self->config_.tool_window && (wparam & 0xFFF0U) == SC_MINIMIZE) {
            return 0;
        }
        break;
    case WM_GETMINMAXINFO:
        return 0;
    case WM_MOUSEMOVE: {
        POINT pt{};
        GetCursorPos(&pt);
        if (self->has_logical_hit_bounds_ && !self->surface_button_down_ &&
            PtInRect(&self->logical_hit_rect_, pt) == FALSE) {
            if (self->surface_pointer_inside_) {
                self->surface_pointer_inside_ = false;
                if (L != nullptr) {
                    L->on_surface_pointer_leave();
                }
            }
            return 0;
        }
        if (!self->surface_pointer_inside_) {
            self->surface_pointer_inside_ = true;
            if (self->config_.layered_native_surface || !self->config_.tool_window) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, HOVER_DEFAULT};
                TrackMouseEvent(&tme);
            }
            if (L != nullptr) {
                L->on_surface_pointer_enter();
            }
        }
        if (self->surface_button_down_ && !key_down(VK_LBUTTON)) {
            self->surface_button_down_ = false;
            if (L != nullptr) {
                L->on_surface_pointer_up({pt.x, pt.y});
            }
            return 0;
        }
        if (L != nullptr) {
            L->on_surface_pointer_move({pt.x, pt.y});
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        POINT pt{};
        GetCursorPos(&pt);
        self->surface_button_down_ = true;
        SetCapture(hwnd);
        if (L != nullptr) {
            L->on_surface_pointer_down({pt.x, pt.y});
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT pt{};
        GetCursorPos(&pt);
        self->surface_button_down_ = false;
        if (L != nullptr) {
            L->on_surface_pointer_up({pt.x, pt.y});
        }
        if (GetCapture() == hwnd) {
            ReleaseCapture();
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT pt{};
        if (GetCursorPos(&pt) != FALSE && L != nullptr) {
            L->on_surface_right_click({pt.x, pt.y});
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (!self->surface_button_down_) {
            POINT pt{};
            RECT rc{};
            const bool has_rc =
                self->has_logical_hit_bounds_ || (GetWindowRect(hwnd, &rc) != FALSE);
            const RECT& chk = self->has_logical_hit_bounds_ ? self->logical_hit_rect_ : rc;
            if (GetCursorPos(&pt) != FALSE && has_rc && PtInRect(&chk, pt) != FALSE) {
                return 0;
            }
            if (self->surface_pointer_inside_) {
                self->surface_pointer_inside_ = false;
                if (L != nullptr) {
                    L->on_surface_pointer_leave();
                }
            }
        }
        return 0;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (!self->in_system_move_loop_) {
            self->surface_button_down_ = false;
            if (L != nullptr) {
                L->on_surface_pointer_cancel();
            }
        }
        return 0;
    case WM_MOVE:
        if (L != nullptr) {
            L->on_window_position_changed();
        }
        return 0;
    case WM_TIMER:
        if (wparam == kClockTimerId && L != nullptr) {
            if (!self->in_system_move_loop_ && IsWindowVisible(hwnd) != FALSE &&
                !self->explicit_click_through_) {
                POINT pt{};
                RECT rc{};
                if (GetCursorPos(&pt) != FALSE && GetWindowRect(hwnd, &rc) != FALSE) {
                    const RECT& hit = self->has_logical_hit_bounds_ ? self->logical_hit_rect_ : rc;
                    const bool inside = (PtInRect(&hit, pt) != FALSE);
                    if (self->has_logical_hit_bounds_ && !self->surface_button_down_ &&
                        self->click_through_enabled_ != !inside) {
                        self->apply_click_through_ex_style(!inside);
                    }
                    const bool ldn = key_down(VK_LBUTTON);
                    const bool any = ldn || key_down(VK_RBUTTON);
                    if (self->surface_button_down_) {
                        if (ldn) {
                            L->on_surface_pointer_move({pt.x, pt.y});
                        } else {
                            self->surface_button_down_ = false;
                            L->on_surface_pointer_up({pt.x, pt.y});
                            self->surface_pointer_inside_ = inside;
                            if (!inside) {
                                L->on_surface_pointer_leave();
                            }
                        }
                    } else {
                        if (inside && !self->surface_pointer_inside_) {
                            self->surface_pointer_inside_ = true;
                            L->on_surface_pointer_enter();
                        } else if (!inside && self->surface_pointer_inside_) {
                            self->surface_pointer_inside_ = false;
                            L->on_surface_pointer_leave();
                        }
                        if (!inside && any && !self->outside_button_was_down_) {
                            L->on_surface_outside_click();
                        }
                    }
                    self->outside_button_was_down_ = any;
                }
            }
            L->on_surface_clock_tick(self->next_tick_elapsed());
        }
        return 0;
    case kMsgPostUiTask: {
        std::function<void()> task;
        {
            const std::scoped_lock lock(self->task_mutex_);
            if (!self->task_queue_.empty()) {
                task = std::move(self->task_queue_.front());
                self->task_queue_.pop();
            }
        }
        if (task) {
            try {
                task();
            } catch (...) {
            }
        }
        return 0;
    }
    case kMsgTrayIcon:
        switch (LOWORD(lparam)) {
        case WM_LBUTTONDOWN:
            self->outside_button_was_down_ = true;
            break;
        case WM_LBUTTONUP:
            self->outside_button_was_down_ = true;
            if (L != nullptr) {
                L->on_tray_show_monitor();
            }
            break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU: {
            POINT pt{};
            GetCursorPos(&pt);
            if (L != nullptr) {
                L->on_tray_context_menu(pt.x, pt.y);
            }
            break;
        }
        default:
            break;
        }
        return 0;
    case WM_ERASEBKGND:
        if (self->config_.frameless && !self->config_.layered_native_surface &&
            !self->config_.transparent_backdrop) {
            return 1;
        }
        break;
    case WM_PAINT:
        if (L != nullptr && L->on_window_paint(hwnd)) {
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        if (L != nullptr) {
            L->on_mouse_wheel({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
                              GET_WHEEL_DELTA_WPARAM(wparam));
            return 0;
        }
        break;
    case WM_CHAR:
        if (L != nullptr) {
            L->on_char(static_cast<wchar_t>(wparam));
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(lparam) == HTCLIENT && L != nullptr) {
            if (HCURSOR c = L->on_set_cursor(); c != nullptr) {
                SetCursor(c);
                return TRUE;
            }
        }
        break;
    case WM_KEYDOWN:
        if (L != nullptr && L->on_key_down(static_cast<std::uint32_t>(wparam))) {
            return 0;
        }
        if (wparam == VK_ESCAPE && !self->config_.tool_window && L != nullptr) {
            L->on_window_close_requested();
            return 0;
        }
        break;
    case WM_SIZE:
        if (L != nullptr) {
            L->on_window_size_changed(LOWORD(lparam), HIWORD(lparam));
        }
        return 0;
    case WM_DPICHANGED: {
        const auto dpi = static_cast<std::uint32_t>(HIWORD(wparam));
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        const auto* rc = reinterpret_cast<const RECT*>(lparam);
        if (L != nullptr) {
            L->on_window_dpi_changed(dpi, rc);
        } else if (rc != nullptr) {
            SetWindowPos(hwnd, nullptr, rc->left, rc->top, rc->right - rc->left,
                         rc->bottom - rc->top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_DISPLAYCHANGE:
        if (L != nullptr) {
            L->on_display_change();
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (wparam == SPI_SETWORKAREA && L != nullptr) {
            L->on_display_change();
        }
        break;
    case WM_CLOSE:
        if (L != nullptr) {
            L->on_window_close_requested();
        } else {
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_DESTROY:
        if (L != nullptr) {
            L->on_window_destroyed();
        }
        self->hwnd_ = nullptr;
        if (self->config_.class_name == L"NetworkFlowMonitor_HostWindow") {
            PostQuitMessage(0);
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace nfm::host::platform
