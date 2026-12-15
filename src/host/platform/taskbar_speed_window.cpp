#include "network_flow_monitor/host/platform/taskbar_speed_window.h"

#include "network_flow_monitor/host/platform/win32_window.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <dwmapi.h>
#include <string_view>
#include <windowsx.h>

namespace nfm::host::platform {
namespace {

constexpr wchar_t kTaskbarOverlayClassName[] = L"NetworkFlowMonitor_TaskbarSpeedWindow";
constexpr wchar_t kTaskbarTooltipClassName[] = L"NetworkFlowMonitor_TaskbarTooltipWindow";
constexpr wchar_t kUiFontFace[] = L"\u5FAE\u8F6F\u96C5\u9ED1";
constexpr DWORD kDwmwaDark = 20;
constexpr DWORD kDwmwaCorners = 33;
constexpr DWORD kDwmwaBorder = 34;
constexpr DWORD kDwmwaBackdrop = 38;
constexpr int kDwmwcpRoundSmall = 3;
constexpr int kDwmsbtDisable = 1;
constexpr std::uint64_t kSuppressedClickWindowMs = 500;

[[nodiscard]] bool consume_suppressed_click(std::uint64_t& deadline) noexcept {
    if (deadline == 0U) {
        return false;
    }
    const bool fresh = ::GetTickCount64() <= deadline;
    deadline = 0U;
    return fresh;
}

[[nodiscard]] POINT point_from_lparam(LPARAM lp) noexcept {
    return {.x = GET_X_LPARAM(lp), .y = GET_Y_LPARAM(lp)};
}

[[nodiscard]] HFONT create_yahei_font(int lf_height) noexcept {
    return ::CreateFontW(lf_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                         DEFAULT_PITCH | FF_SWISS, kUiFontFace);
}

[[nodiscard]] bool is_windows_11_or_greater() noexcept {
    static const bool kIsWin11 = []() noexcept {
        HKEY key = nullptr;
        if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                            0, KEY_READ, &key) != ERROR_SUCCESS) {
            return false;
        }
        std::array<wchar_t, 32> buf{};
        auto sz = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
        DWORD type = 0U;
        const LSTATUS st = ::RegQueryValueExW(key, L"CurrentBuildNumber", nullptr, &type,
                                              reinterpret_cast<LPBYTE>(buf.data()), &sz);
        ::RegCloseKey(key);
        if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
            return false;
        }
        wchar_t* end = nullptr;
        return std::wcstol(buf.data(), &end, 10) >= 22000L;
    }();
    return kIsWin11;
}

[[nodiscard]] bool is_win11_xaml_taskbar(HWND tb) noexcept {
    return is_windows_11_or_greater() && tb != nullptr &&
           ::FindWindowExW(tb, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge",
                           nullptr) != nullptr;
}

struct RegDwordQuery {
    const wchar_t* subkey{nullptr};
    const wchar_t* value_name{nullptr};
    DWORD fallback{0U};
};

[[nodiscard]] DWORD read_hkcu_dword(RegDwordQuery q) noexcept {
    DWORD val = q.fallback;
    DWORD sz = sizeof(val);
    return ::RegGetValueW(HKEY_CURRENT_USER, q.subkey, q.value_name, RRF_RT_REG_DWORD, nullptr,
                          &val, &sz) == ERROR_SUCCESS
               ? val
               : q.fallback;
}

[[nodiscard]] std::wstring fmt_num(const wchar_t* spec, double val) {
    std::array<wchar_t, 32> buf{};
    const double c = std::isfinite(val) ? std::max(0.0, val) : 0.0;
    static_cast<void>(std::swprintf(buf.data(), buf.size(), spec, c));
    return buf.data();
}

[[nodiscard]] std::wstring format_magnitude(double val) {
    return val >= 100.0 ? fmt_num(L"%.0f", std::round(val)) : fmt_num(L"%.1f", val);
}

[[nodiscard]] std::wstring format_power_watts(double val) {
    const double c = std::isfinite(val) ? std::max(0.0, val) : 0.0;
    return c >= 10.0 ? fmt_num(L"%.0f", std::round(c)) : fmt_num(L"%.1f", c);
}

struct CapacityDetail {
    double pct{0.0};
    double used_gb{0.0};
    double total_gb{0.0};
};

[[nodiscard]] std::wstring format_capacity(CapacityDetail cap) {
    std::array<wchar_t, 64> buf{};
    const double pct = std::isfinite(cap.pct) ? std::clamp(cap.pct, 0.0, 100.0) : 0.0;
    if (!std::isfinite(cap.total_gb) || cap.total_gb <= 0.0) {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.1f%%", pct));
        return buf.data();
    }
    const double used =
        std::isfinite(cap.used_gb) ? std::clamp(cap.used_gb, 0.0, cap.total_gb) : 0.0;
    static_cast<void>(
        std::swprintf(buf.data(), buf.size(), L"%.1f%% (%.1f / %.1f GB)", pct, used, cap.total_gb));
    return buf.data();
}

[[nodiscard]] COLORREF sanitize_transparent_color(COLORREF color) noexcept {
    if (color == 0) {
        return RGB(1, 1, 1);
    }
    if (color == RGB(255, 255, 255)) {
        return RGB(254, 254, 254);
    }
    const BYTE r = GetRValue(color);
    const BYTE g = GetGValue(color);
    BYTE b = GetBValue(color);
    if (r == b) {
        b = (b >= 255U) ? static_cast<BYTE>(b - 1U) : static_cast<BYTE>(b + 1U);
    }
    return RGB(r, g, b);
}

[[nodiscard]] bool is_color_similar(COLORREF c1, COLORREF c2) noexcept {
    return (std::abs(static_cast<int>(GetRValue(c1)) - static_cast<int>(GetRValue(c2))) +
            std::abs(static_cast<int>(GetGValue(c1)) - static_cast<int>(GetGValue(c2))) +
            std::abs(static_cast<int>(GetBValue(c1)) - static_cast<int>(GetBValue(c2)))) < 24;
}

[[nodiscard]] constexpr COLORREF warning_text_color_for(bool light_bg) noexcept {
    return light_bg ? RGB(161, 98, 7) : RGB(250, 204, 21);
}

void apply_tooltip_dwm_theme(HWND tip_hwnd, bool light_mode) noexcept {
    const BOOL dark = light_mode ? FALSE : TRUE;
    static_cast<void>(::DwmSetWindowAttribute(tip_hwnd, kDwmwaDark, &dark, sizeof(dark)));
    const COLORREF border = light_mode ? RGB(224, 224, 224) : RGB(51, 51, 51);
    static_cast<void>(::DwmSetWindowAttribute(tip_hwnd, kDwmwaBorder, &border, sizeof(border)));
}

void draw_text_line(HDC dc, std::wstring_view text, RECT rc, UINT align) noexcept {
    ::DrawTextW(dc, text.data(), static_cast<int>(text.size()), &rc,
                align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

} // namespace

TaskbarSpeedWindow::TaskbarSpeedWindow() = default;
TaskbarSpeedWindow::~TaskbarSpeedWindow() {
    close();
}

TaskbarFormattedRate TaskbarSpeedWindow::format_rate_parts(std::uint64_t bytes_per_sec,
                                                           config::SpeedUnit unit_mode) {
    const bool bits_mode = (unit_mode == config::SpeedUnit::Bits);
    const double base = bits_mode ? 1000.0 : 1024.0;
    const double raw = static_cast<double>(bytes_per_sec) * (bits_mode ? 8.0 : 1.0);
    const std::array<const wchar_t*, 3> units =
        bits_mode ? std::array{L"Kbps", L"Mbps", L"Gbps"} : std::array{L"KB/s", L"MB/s", L"GB/s"};
    if (raw <= 0.0) {
        return {.value = L"0.0", .unit = units[0]};
    }
    const double k2 = base * base;
    const double k3 = k2 * base;
    if (raw >= 999.5 * k2) {
        return {.value = format_magnitude(raw / k3), .unit = units[2]};
    }
    if (raw >= 999.5 * base) {
        return {.value = format_magnitude(raw / k2), .unit = units[1]};
    }
    return {.value = format_magnitude(raw / base), .unit = units[0]};
}

std::wstring TaskbarSpeedWindow::format_rate_line(std::wstring_view arrow_prefix,
                                                  std::uint64_t bytes_per_sec,
                                                  config::SpeedUnit unit_mode) {
    const auto p = format_rate_parts(bytes_per_sec, unit_mode);
    return std::wstring{arrow_prefix} + L": " + p.value + L" " + p.unit;
}

std::vector<TaskbarColumnPair> TaskbarSpeedWindow::build_display_columns(
    const config::DisplayConfig& display_config, TaskbarRatePair rates,
    const SystemTelemetrySnapshot& telemetry, bool collector_connected) {
    std::vector<TaskbarMetricCell> hw;
    hw.reserve(6U);
    auto add_hw = [&](bool on, const wchar_t* lbl, std::wstring val, const wchar_t* unit) {
        if (on) {
            hw.push_back({.label = lbl, .value = std::move(val), .unit = unit, .empty = false});
        }
    };
    add_hw(display_config.show_taskbar_cpu_usage, L"CPU:",
           fmt_num(L"%.0f", std::round(telemetry.cpu_usage_percent)), L"%");
    add_hw(display_config.show_taskbar_cpu_temp, L"CPU:",
           telemetry.cpu_temperature_celsius
               ? fmt_num(L"%.0f", std::round(*telemetry.cpu_temperature_celsius))
               : L"--",
           L"\u2103");
    add_hw(display_config.show_taskbar_cpu_power, L"CPU:",
           telemetry.cpu_package_power_watts
               ? format_power_watts(*telemetry.cpu_package_power_watts)
               : L"--",
           L"W");
    add_hw(display_config.show_taskbar_memory_usage, L"RAM:",
           fmt_num(L"%.0f", std::round(telemetry.memory_usage_percent)), L"%");
    add_hw(display_config.show_taskbar_gpu_usage, L"GPU:",
           fmt_num(L"%.0f", std::round(telemetry.gpu_usage_percent)), L"%");
    add_hw(display_config.show_taskbar_gpu_memory, L"VRM:",
           fmt_num(L"%.0f", std::round(telemetry.gpu_vram_usage_percent)), L"%");

    std::vector<TaskbarColumnPair> cols;
    cols.reserve(((hw.size() + 1U) / 2U) + 1U);
    for (std::size_t i = 0U; i < hw.size(); i += 2U) {
        TaskbarColumnPair col{.top = std::move(hw[i]), .width_dip = kHardwareColumnWidthDip};
        if (i + 1U < hw.size()) {
            col.bottom = std::move(hw[i + 1U]);
        }
        cols.push_back(std::move(col));
    }
    if (display_config.show_taskbar_speed) {
        if (collector_connected) {
            const auto up =
                format_rate_parts(rates.upload_bytes_per_sec, display_config.speed_unit);
            const auto dn =
                format_rate_parts(rates.download_bytes_per_sec, display_config.speed_unit);
            cols.push_back(
                {.top = {.label = L"\u2191:", .value = up.value, .unit = up.unit, .empty = false},
                 .bottom =
                     {.label = L"\u2193:", .value = dn.value, .unit = dn.unit, .empty = false},
                 .width_dip = kDefaultOverlayWidthDip,
                 .is_rate = true});
        } else {
            cols.push_back(
                {.top = {.label = L"\u2191:", .value = L"N/A", .empty = false, .warning = true},
                 .bottom = {.label = L"\u2193:", .value = L"N/A", .empty = false, .warning = true},
                 .width_dip = kDefaultOverlayWidthDip,
                 .is_rate = true});
        }
    }
    return cols;
}

std::vector<TaskbarTooltipRow> TaskbarSpeedWindow::build_tooltip_rows(
    const config::DisplayConfig& display_config, TaskbarRatePair rates,
    const SystemTelemetrySnapshot& telemetry, bool is_chinese, bool collector_connected) {
    std::vector<TaskbarTooltipRow> rows;
    rows.reserve(8U);
    if (display_config.show_taskbar_cpu_usage) {
        rows.push_back({.label = is_chinese ? L"CPU \u4F7F\u7528\u7387" : L"CPU Usage",
                        .value = fmt_num(L"%.1f", telemetry.cpu_usage_percent) + L"%"});
    }
    if (display_config.show_taskbar_cpu_temp) {
        rows.push_back(
            {.label = is_chinese ? L"CPU \u6E29\u5EA6" : L"CPU Temp",
             .value = telemetry.cpu_temperature_celsius
                          ? (fmt_num(L"%.1f", *telemetry.cpu_temperature_celsius) + L" \u2103")
                          : L"--"});
    }
    if (display_config.show_taskbar_cpu_power) {
        rows.push_back(
            {.label = is_chinese ? L"CPU \u5C01\u88C5\u529F\u8017" : L"CPU Power",
             .value = telemetry.cpu_package_power_watts
                          ? (fmt_num(L"%.1f", *telemetry.cpu_package_power_watts) + L" W")
                          : L"--"});
    }
    if (display_config.show_taskbar_memory_usage) {
        rows.push_back(
            {.label = is_chinese ? L"\u5185\u5B58\u5360\u7528 (RAM)" : L"Memory (RAM)",
             .value = format_capacity({telemetry.memory_usage_percent, telemetry.memory_used_gb,
                                       telemetry.memory_total_gb})});
    }
    if (display_config.show_taskbar_gpu_usage) {
        rows.push_back({.label = is_chinese ? L"GPU \u4F7F\u7528\u7387" : L"GPU Usage",
                        .value = fmt_num(L"%.1f", telemetry.gpu_usage_percent) + L"%"});
    }
    if (display_config.show_taskbar_gpu_memory) {
        rows.push_back(
            {.label = is_chinese ? L"GPU \u663E\u5B58 (VRM)" : L"GPU VRAM (VRM)",
             .value = format_capacity({telemetry.gpu_vram_usage_percent, telemetry.gpu_vram_used_gb,
                                       telemetry.gpu_vram_total_gb})});
    }
    if (display_config.show_taskbar_speed) {
        const auto* const up_lbl =
            is_chinese ? L"\u4E0A\u4F20\u7F51\u901F (\u2191)" : L"Upload (\u2191)";
        const auto* const dn_lbl =
            is_chinese ? L"\u4E0B\u8F7D\u7F51\u901F (\u2193)" : L"Download (\u2193)";
        if (collector_connected) {
            const auto up =
                format_rate_parts(rates.upload_bytes_per_sec, display_config.speed_unit);
            const auto dn =
                format_rate_parts(rates.download_bytes_per_sec, display_config.speed_unit);
            rows.push_back({.label = up_lbl, .value = up.value + L" " + up.unit});
            rows.push_back({.label = dn_lbl, .value = dn.value + L" " + dn.unit});
        } else {
            rows.push_back({.label = up_lbl, .value = L"N/A", .warning = true});
            rows.push_back({.label = dn_lbl, .value = L"N/A", .warning = true});
        }
    }
    return rows;
}

int TaskbarSpeedWindow::compute_required_width_dip(
    const std::vector<TaskbarColumnPair>& columns) noexcept {
    if (columns.empty()) {
        return kDefaultOverlayWidthDip;
    }
    int total = 0;
    for (std::size_t i = 0U; i < columns.size(); ++i) {
        total += (i > 0U ? kColumnGapDip : 0) + columns[i].width_dip;
    }
    return std::max(kHardwareColumnWidthDip, total);
}

TaskbarOverlayPlacement TaskbarSpeedWindow::compute_placement(
    const TaskbarLayoutInput& input) noexcept {
    TaskbarOverlayPlacement res{};
    const int tb_w = input.taskbar_rect.right - input.taskbar_rect.left;
    const int tb_h = input.taskbar_rect.bottom - input.taskbar_rect.top;
    if (tb_w <= 0 || tb_h <= 0 || tb_w < tb_h) {
        return res;
    }
    const int dpi = static_cast<int>(input.dpi > 0U ? input.dpi : 96U);
    const int w = std::min(
        tb_w,
        ((input.overlay_width_dip > 0 ? input.overlay_width_dip : kDefaultOverlayWidthDip) * dpi) /
            96);
    const int h = std::min(tb_h, (kDefaultOverlayHeightDip * dpi) / 96);
    const int margin = (kHorizontalMarginDip * dpi) / 96;
    res.y_px = std::max(0, (tb_h - h) / 2);
    res.width_px = w;
    res.height_px = h;
    res.valid = true;

    if (input.taskbar_centered && !input.widgets_enabled) {
        res.x_px = margin;
        res.placed_on_left = true;
        return res;
    }
    if (input.has_notify_rect && input.notify_rect.left > input.taskbar_rect.left + w &&
        input.notify_rect.left <= input.taskbar_rect.right) {
        res.x_px = std::max(0, static_cast<int>(input.notify_rect.left - input.taskbar_rect.left) -
                                   w - margin);
        return res;
    }
    const int reserve = (160 * dpi) / 96;
    if (input.taskbar_centered && reserve + w < tb_w) {
        res.x_px = reserve;
        res.placed_on_left = true;
        return res;
    }
    res.x_px = std::max(margin, tb_w - reserve - w - margin);
    return res;
}

bool TaskbarSpeedWindow::is_taskbar_light_theme() noexcept {
    constexpr const wchar_t* kKey =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    const DWORD sys = read_hkcu_dword({kKey, L"SystemUsesLightTheme", 2U});
    if (sys <= 1U) {
        return sys != 0U;
    }
    return read_hkcu_dword({kKey, L"AppsUseLightTheme", 0U}) != 0U;
}

bool TaskbarSpeedWindow::resolve_dark_text_mode() const noexcept {
    if (theme_mode_ == config::ThemeMode::Light) {
        return true;
    }
    if (theme_mode_ == config::ThemeMode::Dark) {
        return false;
    }
    return is_taskbar_light_theme();
}

bool TaskbarSpeedWindow::resolve_tooltip_light_mode() const noexcept {
    if (theme_mode_ == config::ThemeMode::Light) {
        return true;
    }
    if (theme_mode_ == config::ThemeMode::Dark) {
        return false;
    }
    const DWORD app =
        read_hkcu_dword({L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                         L"AppsUseLightTheme", 2U});
    return app <= 1U ? (app != 0U) : is_taskbar_light_theme();
}

bool TaskbarSpeedWindow::resolve_chinese_locale() const noexcept {
    return platform::resolve_chinese_locale(language_mode_);
}

bool TaskbarSpeedWindow::ensure_window_classes_registered() noexcept {
    HINSTANCE hinst = ::GetModuleHandleW(nullptr);
    auto reg = [&](const wchar_t* name, WNDPROC proc, UINT style) noexcept {
        WNDCLASSEXW ex{.cbSize = sizeof(WNDCLASSEXW)};
        if (::GetClassInfoExW(hinst, name, &ex) != FALSE) {
            return true;
        }
        WNDCLASSEXW wc{.cbSize = sizeof(WNDCLASSEXW),
                       .style = style,
                       .lpfnWndProc = proc,
                       .hInstance = hinst,
                       .hCursor = ::LoadCursorW(nullptr, IDC_ARROW),
                       .lpszClassName = name};
        return ::RegisterClassExW(&wc) != 0U || ::GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    };
    return reg(kTaskbarOverlayClassName, &TaskbarSpeedWindow::window_proc,
               CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS) &&
           reg(kTaskbarTooltipClassName, &TaskbarSpeedWindow::tooltip_window_proc,
               CS_HREDRAW | CS_VREDRAW);
}

void TaskbarSpeedWindow::reset_overlay_state() noexcept {
    hwnd_ = nullptr;
    attached_parent_hwnd_ = nullptr;
    visible_ = false;
    mouse_tracking_ = false;
    tooltip_hover_timer_active_ = false;
    left_button_down_ = false;
    right_button_down_ = false;
    current_relative_bounds_ = RECT{};
    last_color_sample_tick_ms_ = 0U;
    if (tooltip_font_ != nullptr) {
        ::DeleteObject(tooltip_font_);
        tooltip_font_ = nullptr;
        tooltip_font_dpi_ = 0U;
    }
    last_rendered_columns_.clear();
}

HWND TaskbarSpeedWindow::create_overlay_window() noexcept {
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        return hwnd_;
    }
    reset_overlay_state();
    if (!ensure_window_classes_registered()) {
        return nullptr;
    }
    hwnd_ = ::CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                              kTaskbarOverlayClassName, L"NFM Taskbar Speed", WS_POPUP, 0, 0, 1, 1,
                              nullptr, nullptr, ::GetModuleHandleW(nullptr), this);
    if (hwnd_ == nullptr) {
        return nullptr;
    }
    taskbar_back_color_ =
        sanitize_transparent_color(resolve_dark_text_mode() ? RGB(210, 210, 211) : RGB(32, 33, 33));
    ::SetLayeredWindowAttributes(hwnd_, taskbar_back_color_, 0, LWA_COLORKEY);
    return hwnd_;
}

void TaskbarSpeedWindow::create_tooltip_window() noexcept {
    if (tooltip_hwnd_ != nullptr && ::IsWindow(tooltip_hwnd_) != FALSE) {
        return;
    }
    tooltip_hwnd_ = nullptr;
    tooltip_visible_ = false;
    if (!ensure_window_classes_registered()) {
        return;
    }
    tooltip_hwnd_ =
        ::CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
                          kTaskbarTooltipClassName, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr,
                          ::GetModuleHandleW(nullptr), this);
    if (tooltip_hwnd_ != nullptr) {
        const int corners = kDwmwcpRoundSmall;
        const int backdrop = kDwmsbtDisable;
        static_cast<void>(
            ::DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaCorners, &corners, sizeof(corners)));
        static_cast<void>(
            ::DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaBackdrop, &backdrop, sizeof(backdrop)));
    }
}

bool TaskbarSpeedWindow::create(ClickCallback on_left_click, ContextMenuCallback on_right_click) {
    if (created_ && hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        return true;
    }
    on_left_click_ = std::move(on_left_click);
    on_right_click_ = std::move(on_right_click);
    taskbar_created_msg_ = ::RegisterWindowMessageW(L"TaskbarCreated");
    if (create_overlay_window() == nullptr) {
        return false;
    }
    create_tooltip_window();
    created_ = true;
    sync_with_taskbar();
    return true;
}

void TaskbarSpeedWindow::set_target_taskbar_for_testing(HWND taskbar_hwnd) noexcept {
    target_taskbar_override_hwnd_ = taskbar_hwnd;
    attached_parent_hwnd_ = nullptr;
    current_relative_bounds_ = RECT{};
}

void TaskbarSpeedWindow::on_taskbar_created() {
    attached_parent_hwnd_ = nullptr;
    current_relative_bounds_ = RECT{};
    last_rendered_columns_.clear();
    sync_with_taskbar();
}

void TaskbarSpeedWindow::close() noexcept {
    created_ = false;
    hide_tooltip();
    if (tooltip_hwnd_ != nullptr) {
        if (::IsWindow(tooltip_hwnd_) != FALSE) {
            ::DestroyWindow(tooltip_hwnd_);
        }
        tooltip_hwnd_ = nullptr;
    }
    if (hwnd_ != nullptr) {
        if (::IsWindow(hwnd_) != FALSE) {
            ::DestroyWindow(hwnd_);
        }
        hwnd_ = nullptr;
    }
    reset_overlay_state();
}

void TaskbarSpeedWindow::set_context_menu_open(bool open) noexcept {
    context_menu_open_ = open;
    if (open) {
        left_button_down_ = false;
        right_button_down_ = false;
        suppress_left_click_until_ = 0U;
        suppress_right_click_until_ = 0U;
        return;
    }
    const std::uint64_t dl = ::GetTickCount64() + kSuppressedClickWindowMs;
    if ((::GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
        suppress_left_click_until_ = dl;
    }
    if ((::GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0) {
        suppress_right_click_until_ = dl;
    }
}

void TaskbarSpeedWindow::set_enabled(bool enabled) {
    if (enabled_ == enabled) {
        return;
    }
    enabled_ = enabled;
    if (!enabled_) {
        hide_tooltip();
    } else if (!config::HasAnyTaskbarMonitorItem(display_config_)) {
        display_config_.show_taskbar_speed = true;
    }
    sync_with_taskbar();
}

void TaskbarSpeedWindow::update_config(const config::DisplayConfig& display_config,
                                       config::ThemeMode theme_mode,
                                       config::LanguageMode language_mode) {
    const bool changed = (display_config_ != display_config || theme_mode_ != theme_mode ||
                          language_mode_ != language_mode);
    display_config_ = display_config;
    theme_mode_ = theme_mode;
    language_mode_ = language_mode;
    const bool next_enabled = config::IsTaskbarMonitorActive(display_config_);
    if (enabled_ != next_enabled) {
        enabled_ = next_enabled;
        if (!enabled_) {
            hide_tooltip();
        }
        sync_with_taskbar();
        return;
    }
    if (changed && enabled_ && created_) {
        sync_with_taskbar();
        if (visible_ && hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (tooltip_visible_ && tooltip_hwnd_ != nullptr && ::IsWindow(tooltip_hwnd_) != FALSE) {
            apply_tooltip_dwm_theme(tooltip_hwnd_, resolve_tooltip_light_mode());
            show_or_update_tooltip();
            ::RedrawWindow(tooltip_hwnd_, nullptr, nullptr,
                           RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
        }
    }
}

void TaskbarSpeedWindow::refresh_if_needed() {
    if (!enabled_ || !created_) {
        return;
    }
    sync_with_taskbar();
    if (!visible_ || hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return;
    }
    try {
        const auto next_cols =
            build_display_columns(display_config_, {download_bytes_per_sec_, upload_bytes_per_sec_},
                                  telemetry_, collector_connected_);
        if (next_cols != last_rendered_columns_ ||
            resolve_dark_text_mode() != last_rendered_dark_text_) {
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (tooltip_visible_) {
            POINT pt{};
            if (::GetCursorPos(&pt) != FALSE && !contains_screen_point(pt)) {
                mouse_tracking_ = false;
                hide_tooltip();
            } else {
                show_or_update_tooltip();
            }
        }
    } catch (...) {
    }
}

void TaskbarSpeedWindow::update_rates(TaskbarRatePair rates) {
    download_bytes_per_sec_ = rates.download_bytes_per_sec;
    upload_bytes_per_sec_ = rates.upload_bytes_per_sec;
    refresh_if_needed();
}

void TaskbarSpeedWindow::update_telemetry(const SystemTelemetrySnapshot& telemetry) {
    telemetry_ = telemetry;
    refresh_if_needed();
}

void TaskbarSpeedWindow::set_collector_connected(bool connected) {
    if (collector_connected_ != connected) {
        collector_connected_ = connected;
        refresh_if_needed();
    }
}

void TaskbarSpeedWindow::start_tooltip_hover_timer() {
    if (!tooltip_hover_timer_active_ && hwnd_ != nullptr &&
        ::SetTimer(hwnd_, kTooltipHoverTimerId, static_cast<UINT>(kTooltipHoverDelay.count()),
                   nullptr) != 0U) {
        tooltip_hover_timer_active_ = true;
    }
}

void TaskbarSpeedWindow::cancel_tooltip_hover_timer() noexcept {
    if (tooltip_hover_timer_active_) {
        tooltip_hover_timer_active_ = false;
        if (hwnd_ != nullptr) {
            ::KillTimer(hwnd_, kTooltipHoverTimerId);
        }
    }
}

void TaskbarSpeedWindow::on_tooltip_hover_timer_fired() {
    cancel_tooltip_hover_timer();
    POINT pt{};
    if (::GetCursorPos(&pt) == FALSE || !contains_screen_point(pt)) {
        mouse_tracking_ = false;
        return;
    }
    show_or_update_tooltip();
}

void TaskbarSpeedWindow::hide_tooltip() noexcept {
    cancel_tooltip_hover_timer();
    if (tooltip_hwnd_ != nullptr && tooltip_visible_) {
        ::ShowWindow(tooltip_hwnd_, SW_HIDE);
    }
    tooltip_visible_ = false;
}

void TaskbarSpeedWindow::show_or_update_tooltip() {
    if (tooltip_hwnd_ == nullptr || hwnd_ == nullptr || !enabled_ || !visible_) {
        hide_tooltip();
        return;
    }
    std::vector<TaskbarTooltipRow> rows;
    try {
        rows = build_tooltip_rows(display_config_, {download_bytes_per_sec_, upload_bytes_per_sec_},
                                  telemetry_, resolve_chinese_locale(), collector_connected_);
    } catch (...) {
        return;
    }
    if (rows.empty()) {
        hide_tooltip();
        return;
    }
    last_tooltip_rows_ = std::move(rows);

    const UINT dpi_u = current_dpi_ > 0U ? current_dpi_ : 96U;
    const int dpi = static_cast<int>(dpi_u);
    const int pad_x = (12 * dpi) / 96;
    const int pad_y = (8 * dpi) / 96;
    const int row_h = (20 * dpi) / 96;
    const int gap = (18 * dpi) / 96;

    if (tooltip_font_ == nullptr || tooltip_font_dpi_ != dpi_u) {
        if (tooltip_font_ != nullptr) {
            ::DeleteObject(tooltip_font_);
        }
        tooltip_font_ = create_yahei_font(-::MulDiv(9, dpi, 72));
        tooltip_font_dpi_ = dpi_u;
    }

    int max_lbl = (60 * dpi) / 96;
    int max_val = (118 * dpi) / 96;
    if (HDC dc = ::GetDC(nullptr); dc != nullptr) {
        HGDIOBJ old = tooltip_font_ != nullptr ? ::SelectObject(dc, tooltip_font_) : nullptr;
        for (const auto& r : last_tooltip_rows_) {
            SIZE ls{};
            SIZE vs{};
            ::GetTextExtentPoint32W(dc, r.label.c_str(), static_cast<int>(r.label.size()), &ls);
            ::GetTextExtentPoint32W(dc, r.value.c_str(), static_cast<int>(r.value.size()), &vs);
            max_lbl = std::max(max_lbl, static_cast<int>(ls.cx));
            max_val = std::max(max_val, static_cast<int>(vs.cx));
        }
        if (old != nullptr) {
            ::SelectObject(dc, old);
        }
        ::ReleaseDC(nullptr, dc);
    }

    const int tip_w = (pad_x * 2) + max_lbl + gap + max_val;
    const int tip_h = (pad_y * 2) + (static_cast<int>(last_tooltip_rows_.size()) * row_h);
    RECT ov{};
    ::GetWindowRect(hwnd_, &ov);
    MONITORINFO mi{.cbSize = sizeof(mi)};
    RECT mon{0, 0, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
    if (HMONITOR hm = ::MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
        hm != nullptr && ::GetMonitorInfoW(hm, &mi) != FALSE) {
        mon = mi.rcMonitor;
    }
    const int m = (6 * dpi) / 96;
    const int min_x = static_cast<int>(mon.left) + m;
    const int tip_x = std::clamp(static_cast<int>((ov.left + ov.right) / 2) - (tip_w / 2), min_x,
                                 std::max(min_x, static_cast<int>(mon.right) - tip_w - m));
    int tip_y = static_cast<int>(ov.top) - tip_h - m;
    if (tip_y < static_cast<int>(mon.top) + m) {
        tip_y = static_cast<int>(ov.bottom) + m;
    }

    if (!tooltip_visible_) {
        apply_tooltip_dwm_theme(tooltip_hwnd_, resolve_tooltip_light_mode());
        ::SetWindowPos(tooltip_hwnd_, HWND_TOPMOST, tip_x, tip_y, tip_w, tip_h,
                       SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        tooltip_visible_ = true;
        ::ShowWindow(tooltip_hwnd_, SW_SHOWNOACTIVATE);
        ::RedrawWindow(tooltip_hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
    } else {
        RECT cur{};
        if (::GetWindowRect(tooltip_hwnd_, &cur) == FALSE || cur.left != tip_x ||
            cur.top != tip_y || (cur.right - cur.left) != tip_w ||
            (cur.bottom - cur.top) != tip_h) {
            ::SetWindowPos(tooltip_hwnd_, HWND_TOPMOST, tip_x, tip_y, tip_w, tip_h,
                           SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        ::InvalidateRect(tooltip_hwnd_, nullptr, FALSE);
    }
}

void TaskbarSpeedWindow::paint_tooltip_window(HDC paint_dc) noexcept {
    RECT rc{};
    if (tooltip_hwnd_ == nullptr || paint_dc == nullptr ||
        ::GetClientRect(tooltip_hwnd_, &rc) == FALSE || rc.right <= rc.left ||
        rc.bottom <= rc.top) {
        return;
    }
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    HDC mem = ::CreateCompatibleDC(paint_dc);
    HBITMAP bmp = mem != nullptr ? ::CreateCompatibleBitmap(paint_dc, w, h) : nullptr;
    if (mem == nullptr || bmp == nullptr) {
        if (mem != nullptr) {
            ::DeleteDC(mem);
        }
        return;
    }
    HGDIOBJ old_bmp = ::SelectObject(mem, bmp);
    const bool light = resolve_tooltip_light_mode();
    HBRUSH bg = ::CreateSolidBrush(light ? RGB(255, 255, 255) : RGB(0, 0, 0));
    ::FillRect(mem, &rc, bg);
    ::DeleteObject(bg);
    HBRUSH bd = ::CreateSolidBrush(light ? RGB(224, 224, 224) : RGB(51, 51, 51));
    ::FrameRect(mem, &rc, bd);
    ::DeleteObject(bd);

    const UINT dpi_u = current_dpi_ > 0U ? current_dpi_ : 96U;
    const int dpi = static_cast<int>(dpi_u);
    if (tooltip_font_ == nullptr || tooltip_font_dpi_ != dpi_u) {
        if (tooltip_font_ != nullptr) {
            ::DeleteObject(tooltip_font_);
        }
        tooltip_font_ = create_yahei_font(-::MulDiv(9, dpi, 72));
        tooltip_font_dpi_ = dpi_u;
    }
    HGDIOBJ old_f = tooltip_font_ != nullptr ? ::SelectObject(mem, tooltip_font_) : nullptr;
    ::SetBkMode(mem, TRANSPARENT);
    const int px = (12 * dpi) / 96;
    const int py = (8 * dpi) / 96;
    const int rh = (20 * dpi) / 96;
    const COLORREF lbl_c = light ? RGB(102, 102, 102) : RGB(166, 166, 166);
    const COLORREF val_c = light ? RGB(0, 0, 0) : RGB(255, 255, 255);
    const COLORREF wrn_c = warning_text_color_for(light);
    for (std::size_t i = 0U; i < last_tooltip_rows_.size(); ++i) {
        const auto& r = last_tooltip_rows_[i];
        const int ty = py + (static_cast<int>(i) * rh);
        const RECT rrc{px, ty, w - px, ty + rh};
        ::SetTextColor(mem, lbl_c);
        draw_text_line(mem, r.label, rrc, DT_LEFT);
        ::SetTextColor(mem, r.warning ? wrn_c : val_c);
        draw_text_line(mem, r.value, rrc, DT_RIGHT);
    }
    ::BitBlt(paint_dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    if (old_f != nullptr) {
        ::SelectObject(mem, old_f);
    }
    ::SelectObject(mem, old_bmp);
    ::DeleteObject(bmp);
    ::DeleteDC(mem);
}

bool TaskbarSpeedWindow::contains_screen_point(POINT pt) const noexcept {
    RECT rc{};
    return hwnd_ != nullptr && visible_ && ::IsWindowVisible(hwnd_) != FALSE &&
           ::GetWindowRect(hwnd_, &rc) != FALSE && ::PtInRect(&rc, pt) != FALSE;
}

void TaskbarSpeedWindow::sample_and_apply_taskbar_background_color(HWND taskbar_hwnd,
                                                                   const RECT& taskbar_rect,
                                                                   bool placed_on_left) noexcept {
    if (hwnd_ == nullptr || taskbar_hwnd == nullptr) {
        return;
    }
    const std::uint64_t now = ::GetTickCount64();
    if (last_color_sample_tick_ms_ != 0U && (now - last_color_sample_tick_ms_) < 10'000U) {
        return;
    }
    if ((::GetWindowLongPtrW(taskbar_hwnd, GWL_EXSTYLE) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) ==
        0) {
        return;
    }
    RECT wrc{};
    if (::GetWindowRect(hwnd_, &wrc) == FALSE) {
        return;
    }
    const int sx = std::clamp(static_cast<int>(placed_on_left ? (wrc.right + 2) : (wrc.left - 2)),
                              static_cast<int>(taskbar_rect.left + 1),
                              static_cast<int>(taskbar_rect.right - 2));
    const int sy =
        std::clamp(static_cast<int>(wrc.bottom - 1), static_cast<int>(taskbar_rect.top + 1),
                   static_cast<int>(taskbar_rect.bottom - 2));
    HDC dc = ::GetDC(nullptr);
    if (dc == nullptr) {
        return;
    }
    const COLORREF raw = ::GetPixel(dc, sx, sy);
    ::ReleaseDC(nullptr, dc);
    last_color_sample_tick_ms_ = now;
    if (raw == CLR_INVALID || raw == 0) {
        return;
    }
    const COLORREF san = sanitize_transparent_color(raw);
    if (!is_color_similar(san, taskbar_back_color_)) {
        taskbar_back_color_ = san;
        ::SetLayeredWindowAttributes(hwnd_, taskbar_back_color_, 0, LWA_COLORKEY);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TaskbarSpeedWindow::sync_with_taskbar() {
    if (!created_) {
        return;
    }
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) == FALSE) {
        reset_overlay_state();
    }
    auto hide_overlay = [&]() {
        hide_tooltip();
        if (hwnd_ != nullptr && (visible_ || ::IsWindowVisible(hwnd_) != FALSE)) {
            ::ShowWindow(hwnd_, SW_HIDE);
        }
        visible_ = false;
    };
    if (!enabled_) {
        hide_overlay();
        return;
    }
    HWND tb = target_taskbar_override_hwnd_ != nullptr ? target_taskbar_override_hwnd_
                                                       : ::FindWindowW(L"Shell_TrayWnd", nullptr);
    if (tb == nullptr || ::IsWindow(tb) == FALSE) {
        hide_overlay();
        attached_parent_hwnd_ = nullptr;
        current_relative_bounds_ = RECT{};
        return;
    }
    HWND ov = hwnd_ != nullptr ? hwnd_ : create_overlay_window();
    if (ov == nullptr) {
        return;
    }
    create_tooltip_window();
    RECT tb_rc{};
    if (::GetWindowRect(tb, &tb_rc) == FALSE) {
        return;
    }
    const UINT d = ::GetDpiForWindow(tb);
    current_dpi_ = d > 0U ? d : 96U;

    if (attached_parent_hwnd_ != tb || ::GetAncestor(ov, GA_PARENT) != tb) {
        ::MoveWindow(ov, 0, 0, 1, 1, FALSE);
        ::SetLastError(0);
        HWND prev = ::SetParent(ov, tb);
        if ((prev == nullptr && ::GetLastError() != 0U) || ::GetAncestor(ov, GA_PARENT) != tb) {
            attached_parent_hwnd_ = nullptr;
            current_relative_bounds_ = RECT{};
            return;
        }
        ::SetLayeredWindowAttributes(ov, taskbar_back_color_, 0, LWA_COLORKEY);
        attached_parent_hwnd_ = tb;
        current_relative_bounds_ = RECT{};
        last_rendered_columns_.clear();
    }

    int req_w = kDefaultOverlayWidthDip;
    try {
        req_w = compute_required_width_dip(
            build_display_columns(display_config_, {download_bytes_per_sec_, upload_bytes_per_sec_},
                                  telemetry_, collector_connected_));
    } catch (...) {
    }

    HWND notify = ::FindWindowExW(tb, nullptr, L"TrayNotifyWnd", nullptr);
    RECT nrc{};
    const bool has_notify = notify != nullptr && ::GetWindowRect(notify, &nrc) != FALSE;
    const bool xaml = is_win11_xaml_taskbar(tb);
    constexpr const wchar_t* kAdv =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    const auto pl = compute_placement({
        .taskbar_rect = tb_rc,
        .notify_rect = nrc,
        .has_notify_rect = has_notify,
        .taskbar_centered = xaml && read_hkcu_dword({kAdv, L"TaskbarAl", 1U}) != 0U,
        .widgets_enabled = xaml && read_hkcu_dword({kAdv, L"TaskbarDa", 0U}) != 0U,
        .dpi = current_dpi_,
        .overlay_width_dip = req_w,
    });
    if (!pl.valid) {
        return;
    }
    int rel_y = pl.y_px;
    RECT start_rc{};
    if (HWND start = ::FindWindowExW(tb, nullptr, L"Start", nullptr);
        start != nullptr && ::GetWindowRect(start, &start_rc) != FALSE) {
        const int sh = start_rc.bottom - start_rc.top;
        const int th = tb_rc.bottom - tb_rc.top;
        if (sh > 0 && th >= sh) {
            rel_y = ((sh - pl.height_px) / 2) + (th - sh);
        }
    }
    const RECT target{pl.x_px, rel_y, pl.x_px + pl.width_px, rel_y + pl.height_px};
    if (::EqualRect(&current_relative_bounds_, &target) == FALSE) {
        current_relative_bounds_ = target;
        ::MoveWindow(ov, pl.x_px, rel_y, pl.width_px, pl.height_px, TRUE);
        ::InvalidateRect(ov, nullptr, FALSE);
    }
    if (!visible_ || ::IsWindowVisible(ov) == FALSE) {
        visible_ = true;
        ::ShowWindow(ov, SW_SHOWNOACTIVATE);
        ::InvalidateRect(ov, nullptr, FALSE);
    }
    if (::GetWindow(ov, GW_HWNDPREV) != nullptr) {
        ::SetWindowPos(ov, HWND_TOP, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    sample_and_apply_taskbar_background_color(tb, tb_rc, pl.placed_on_left);
}

void TaskbarSpeedWindow::paint_window(HDC paint_dc) noexcept {
    RECT rc{};
    if (hwnd_ == nullptr || paint_dc == nullptr || ::GetClientRect(hwnd_, &rc) == FALSE ||
        rc.right <= rc.left || rc.bottom <= rc.top) {
        return;
    }
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    std::vector<TaskbarColumnPair> cols;
    try {
        cols =
            build_display_columns(display_config_, {download_bytes_per_sec_, upload_bytes_per_sec_},
                                  telemetry_, collector_connected_);
        last_rendered_columns_ = cols;
    } catch (...) {
        return;
    }
    const bool dark_text = resolve_dark_text_mode();
    last_rendered_dark_text_ = dark_text;

    HDC mem = ::CreateCompatibleDC(paint_dc);
    HBITMAP bmp = mem != nullptr ? ::CreateCompatibleBitmap(paint_dc, w, h) : nullptr;
    if (mem == nullptr || bmp == nullptr) {
        if (mem != nullptr) {
            ::DeleteDC(mem);
        }
        return;
    }
    HGDIOBJ old_bmp = ::SelectObject(mem, bmp);
    HBRUSH bg = ::CreateSolidBrush(taskbar_back_color_);
    ::FillRect(mem, &rc, bg);
    ::DeleteObject(bg);

    const int dpi = static_cast<int>(current_dpi_ > 0U ? current_dpi_ : 96U);
    const int lf_h = -::MulDiv(9, dpi, 72);
    HFONT font = create_yahei_font(lf_h);
    HFONT compact_lbl = create_yahei_font(-std::max(8, ::MulDiv(-lf_h, 9, 10)));
    HFONT compact_3d = create_yahei_font(-std::max(7, ::MulDiv(-lf_h, 13, 20)));
    HGDIOBJ old_f = font != nullptr ? ::SelectObject(mem, font) : nullptr;
    ::SetBkMode(mem, TRANSPARENT);
    const COLORREF norm_c = dark_text ? RGB(0, 0, 0) : RGB(255, 255, 255);
    const COLORREF warn_c = warning_text_color_for(dark_text);

    auto measure = [&](std::wstring_view s, HFONT f) noexcept -> int {
        if (s.empty()) {
            return 0;
        }
        if (f != nullptr) {
            ::SelectObject(mem, f);
        }
        SIZE sz{};
        ::GetTextExtentPoint32W(mem, s.data(), static_cast<int>(s.size()), &sz);
        if (f != nullptr && font != nullptr) {
            ::SelectObject(mem, font);
        }
        return sz.cx > 0 ? static_cast<int>(sz.cx) : ((12 * dpi) / 96);
    };
    const auto lbl_font = [&](std::wstring_view l) noexcept {
        return (l == L"RAM:" || l == L"VRM:") && compact_lbl != nullptr ? compact_lbl : font;
    };

    const int max_hw_w = std::max((14 * dpi) / 96, measure(L"88", font));
    const int max_rt_w = std::max((24 * dpi) / 96, measure(L"88.8", font));
    int lead_w = (12 * dpi) / 96;
    for (const wchar_t* c : {L"K", L"M", L"G"}) {
        lead_w = std::max(lead_w, measure(c, font));
    }
    int hw_lbl_w = 0;
    for (const wchar_t* l : {L"CPU:", L"GPU:", L"RAM:", L"VRM:"}) {
        hw_lbl_w = std::max(hw_lbl_w, measure(l, lbl_font(l)));
    }

    const int half_h = h / 2;
    const int col_gap = std::max(3, (kColumnGapDip * dpi) / 96);
    const int colon_gap = std::max(1, dpi / 96);
    const int rt_ugap = std::max(2, (2 * dpi) / 96);
    const int hw_ugap = std::max(1, dpi / 96);

    auto draw_cell = [&](RECT rb, const TaskbarMetricCell& cell, bool is_rate, int lw) {
        if (cell.empty) {
            return;
        }
        ::SetTextColor(mem, cell.warning ? warn_c : norm_c);
        HFONT lf = lbl_font(cell.label);
        if (lf != nullptr) {
            ::SelectObject(mem, lf);
        }
        draw_text_line(mem, cell.label, {rb.left, rb.top, rb.left + lw, rb.bottom}, DT_LEFT);
        if (lf != nullptr && font != nullptr) {
            ::SelectObject(mem, font);
        }
        const int vl = rb.left + lw + colon_gap;
        if (is_rate && cell.unit.empty()) {
            draw_text_line(mem, cell.value, {vl, rb.top, rb.right, rb.bottom}, DT_LEFT);
            return;
        }
        const int vr = std::min(static_cast<int>(rb.right), vl + (is_rate ? max_rt_w : max_hw_w));
        const bool shrink = !is_rate && cell.value.size() >= 3U && compact_3d != nullptr;
        if (shrink) {
            ::SelectObject(mem, compact_3d);
        }
        draw_text_line(mem, cell.value, {vl, rb.top, vr, rb.bottom}, DT_RIGHT);
        if (shrink && font != nullptr) {
            ::SelectObject(mem, font);
        }
        const int ul = vr + (is_rate ? rt_ugap : hw_ugap);
        if (is_rate && cell.unit.size() > 1U) {
            const int lr = std::min(static_cast<int>(rb.right), ul + lead_w);
            draw_text_line(mem, std::wstring_view{cell.unit}.substr(0U, 1U),
                           {ul, rb.top, lr, rb.bottom}, DT_CENTER);
            draw_text_line(mem, std::wstring_view{cell.unit}.substr(1U),
                           {lr, rb.top, rb.right, rb.bottom}, DT_LEFT);
        } else {
            draw_text_line(mem, cell.unit, {ul, rb.top, rb.right, rb.bottom}, DT_LEFT);
        }
    };

    int cx = (2 * dpi) / 96;
    for (std::size_t i = 0U; i < cols.size(); ++i) {
        const auto& col = cols[i];
        const int cr = (i + 1U == cols.size()) ? w : std::min(w, cx + ((col.width_dip * dpi) / 96));
        const int lw = col.is_rate
                           ? std::max(measure(col.top.label, font), measure(col.bottom.label, font))
                           : hw_lbl_w;
        draw_cell({cx, 0, cr, half_h}, col.top, col.is_rate, lw);
        draw_cell({cx, half_h, cr, h}, col.bottom, col.is_rate, lw);
        cx = cr + col_gap;
    }

    ::BitBlt(paint_dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    if (old_f != nullptr) {
        ::SelectObject(mem, old_f);
    }
    for (HFONT f : {compact_3d, compact_lbl, font}) {
        if (f != nullptr) {
            ::DeleteObject(f);
        }
    }
    ::SelectObject(mem, old_bmp);
    ::DeleteObject(bmp);
    ::DeleteDC(mem);
}

LRESULT CALLBACK TaskbarSpeedWindow::tooltip_window_proc(HWND hwnd, UINT msg, WPARAM wparam,
                                                         LPARAM lparam) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    auto* self = reinterpret_cast<TaskbarSpeedWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* const create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<TaskbarSpeedWindow*>(create->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (self == nullptr) {
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (msg == WM_NCDESTROY) {
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self->tooltip_hwnd_ == hwnd) {
            self->tooltip_hwnd_ = nullptr;
            self->tooltip_visible_ = false;
        }
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC dc = ::BeginPaint(hwnd, &ps);
        self->paint_tooltip_window(dc);
        ::EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return TRUE;
    }
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK TaskbarSpeedWindow::window_proc(HWND hwnd, UINT msg, WPARAM wparam,
                                                 LPARAM lparam) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    auto* self = reinterpret_cast<TaskbarSpeedWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* const create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<TaskbarSpeedWindow*>(create->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (self == nullptr) {
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (msg == WM_NCDESTROY) {
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self->hwnd_ == hwnd) {
            self->reset_overlay_state();
            self->hide_tooltip();
        }
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (self->taskbar_created_msg_ != 0U && msg == self->taskbar_created_msg_) {
        self->on_taskbar_created();
        return 0;
    }
    auto arm_leave = [&]() {
        TRACKMOUSEEVENT tme{.cbSize = sizeof(tme), .dwFlags = TME_LEAVE, .hwndTrack = hwnd};
        if (::TrackMouseEvent(&tme) != FALSE) {
            self->mouse_tracking_ = true;
        }
    };
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = ::BeginPaint(hwnd, &ps);
        self->paint_window(dc);
        ::EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return TRUE;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_SETCURSOR:
        ::SetCursor(::LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_MOUSEMOVE:
        if (!self->mouse_tracking_) {
            arm_leave();
        }
        if (!self->tooltip_visible_) {
            self->start_tooltip_hover_timer();
        }
        return 0;
    case WM_MOUSELEAVE: {
        self->mouse_tracking_ = false;
        POINT pt{};
        if (!self->context_menu_open_ && ::GetCursorPos(&pt) != FALSE &&
            ::WindowFromPoint(pt) == hwnd) {
            arm_leave();
            return 0;
        }
        self->hide_tooltip();
        return 0;
    }
    case WM_TIMER:
        if (wparam == kTooltipHoverTimerId) {
            self->on_tooltip_hover_timer_fired();
            return 0;
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        self->cancel_tooltip_hover_timer();
        if (self->context_menu_open_) {
            ::EndMenu();
            return 0;
        }
        if (!consume_suppressed_click(self->suppress_left_click_until_)) {
            self->left_button_down_ = true;
        }
        return 0;
    case WM_MBUTTONDOWN:
        if (self->context_menu_open_) {
            ::EndMenu();
        }
        return 0;
    case WM_LBUTTONUP: {
        const bool had = self->left_button_down_;
        self->left_button_down_ = false;
        if (!consume_suppressed_click(self->suppress_left_click_until_) &&
            !self->context_menu_open_ && had) {
            if (self->on_left_click_) {
                self->on_left_click_();
            }
            if (self->tooltip_visible_ && self->tooltip_hwnd_ != nullptr) {
                ::SetWindowPos(self->tooltip_hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            }
        }
        return 0;
    }
    case WM_RBUTTONDOWN:
        if (self->context_menu_open_) {
            ::EndMenu();
            return 0;
        }
        if (!consume_suppressed_click(self->suppress_right_click_until_)) {
            self->right_button_down_ = true;
        }
        return 0;
    case WM_RBUTTONUP: {
        const bool had = self->right_button_down_;
        self->right_button_down_ = false;
        if (!consume_suppressed_click(self->suppress_right_click_until_) &&
            !self->context_menu_open_ && had) {
            self->hide_tooltip();
            POINT pt = point_from_lparam(lparam);
            ::ClientToScreen(hwnd, &pt);
            if (self->on_right_click_) {
                self->on_right_click_(pt.x, pt.y);
            }
        }
        return 0;
    }
    case WM_CONTEXTMENU: {
        const bool had = self->right_button_down_;
        self->right_button_down_ = false;
        if (!self->context_menu_open_ && had) {
            self->hide_tooltip();
            POINT pt = point_from_lparam(lparam);
            if (pt.x == -1 && pt.y == -1) {
                ::GetCursorPos(&pt);
            }
            if (self->on_right_click_) {
                self->on_right_click_(pt.x, pt.y);
            }
        }
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED:
        self->sync_with_taskbar();
        return 0;
    default:
        break;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace nfm::host::platform
