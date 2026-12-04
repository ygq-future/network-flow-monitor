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
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
#else
constexpr DWORD kDwmwaUseImmersiveDarkMode = DWMWA_USE_IMMERSIVE_DARK_MODE;
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
constexpr DWORD kDwmwaWindowCornerPreference = 33;
#else
constexpr DWORD kDwmwaWindowCornerPreference = DWMWA_WINDOW_CORNER_PREFERENCE;
#endif
#ifndef DWMWA_BORDER_COLOR
constexpr DWORD kDwmwaBorderColor = 34;
#else
constexpr DWORD kDwmwaBorderColor = DWMWA_BORDER_COLOR;
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
constexpr DWORD kDwmwaSystemBackdropType = 38;
#else
constexpr DWORD kDwmwaSystemBackdropType = DWMWA_SYSTEMBACKDROP_TYPE;
#endif
constexpr int kDwmwcpRoundSmall = 3;
constexpr int kDwmsbtDisable = 1;
constexpr std::uint64_t kSuppressedClickWindowMs = 500;

// Consumes a one-shot suppression flag if it is still fresh.
[[nodiscard]] bool consume_suppressed_click(std::uint64_t& deadline) noexcept {
    if (deadline == 0) {
        return false;
    }
    if (GetTickCount64() > deadline) {
        deadline = 0;
        return false;
    }
    deadline = 0;
    return true;
}

// Anchors the overlay menu at the click that requested it. WM_CONTEXTMENU already carries screen
// coordinates, while WM_RBUTTONUP carries client coordinates that the caller converts.
[[nodiscard]] POINT point_from_lparam(LPARAM lparam) noexcept {
    return POINT{.x = GET_X_LPARAM(lparam), .y = GET_Y_LPARAM(lparam)};
}
[[nodiscard]] bool is_windows_11_or_greater() noexcept {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0,
                      KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    std::array<wchar_t, 32> build_str{};
    auto size = static_cast<DWORD>(build_str.size() * sizeof(wchar_t));
    DWORD type = 0;
    const LSTATUS status = RegQueryValueExW(key, L"CurrentBuildNumber", nullptr, &type,
                                            reinterpret_cast<LPBYTE>(build_str.data()), &size);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return false;
    }
    wchar_t* end_ptr = nullptr;
    const long build_num = std::wcstol(build_str.data(), &end_ptr, 10);
    return build_num >= 22000L;
}

[[nodiscard]] bool is_windows_11_xaml_taskbar(HWND taskbar_hwnd) noexcept {
    if (!is_windows_11_or_greater() || taskbar_hwnd == nullptr) {
        return false;
    }
    return FindWindowExW(taskbar_hwnd, nullptr,
                         L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr) != nullptr;
}

[[nodiscard]] bool query_taskbar_centered(HWND taskbar_hwnd) noexcept {
    if (!is_windows_11_xaml_taskbar(taskbar_hwnd)) {
        return false;
    }
    DWORD align = 1U; // Windows 11 defaults to centered (1)
    DWORD size = sizeof(align);
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    if (RegGetValueW(HKEY_CURRENT_USER, subkey, L"TaskbarAl", RRF_RT_REG_DWORD, nullptr, &align,
                     &size) == ERROR_SUCCESS) {
        return align != 0U;
    }
    return true;
}

[[nodiscard]] bool query_taskbar_widgets_enabled(HWND taskbar_hwnd) noexcept {
    if (!is_windows_11_xaml_taskbar(taskbar_hwnd)) {
        return false;
    }
    DWORD widgets = 0U;
    DWORD size = sizeof(widgets);
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    if (RegGetValueW(HKEY_CURRENT_USER, subkey, L"TaskbarDa", RRF_RT_REG_DWORD, nullptr, &widgets,
                     &size) == ERROR_SUCCESS) {
        return widgets != 0U;
    }
    return false;
}

[[nodiscard]] std::wstring format_magnitude_value(double val) {
    std::array<wchar_t, 32> buf{};
    if (val >= 100.0) {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.0f", std::round(val)));
    } else {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.1f", val));
    }
    return std::wstring(buf.data());
}

[[nodiscard]] std::wstring format_rounded_int(double val) {
    std::array<wchar_t, 32> buf{};
    const double clamped = std::isfinite(val) ? std::max(0.0, val) : 0.0;
    static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.0f", std::round(clamped)));
    return std::wstring(buf.data());
}

[[nodiscard]] std::wstring format_one_decimal(double val) {
    std::array<wchar_t, 32> buf{};
    const double clamped = std::isfinite(val) ? std::max(0.0, val) : 0.0;
    static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.1f", clamped));
    return std::wstring(buf.data());
}

[[nodiscard]] std::wstring format_power_watts(double val) {
    std::array<wchar_t, 32> buf{};
    const double clamped = std::isfinite(val) ? std::max(0.0, val) : 0.0;
    if (clamped >= 10.0) {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.0f", std::round(clamped)));
    } else {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.1f", clamped));
    }
    return std::wstring(buf.data());
}

[[nodiscard]] std::wstring format_capacity_detail(double pct, double used_gb, double total_gb) {
    std::array<wchar_t, 64> buf{};
    const double safe_pct = std::isfinite(pct) ? std::clamp(pct, 0.0, 100.0) : 0.0;
    if (!std::isfinite(total_gb) || total_gb <= 0.0) {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.1f%%", safe_pct));
        return std::wstring(buf.data());
    }
    const double safe_used = std::isfinite(used_gb) ? std::clamp(used_gb, 0.0, total_gb) : 0.0;
    static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.1f%% (%.1f / %.1f GB)", safe_pct,
                                    safe_used, total_gb));
    return std::wstring(buf.data());
}

[[nodiscard]] COLORREF sanitize_transparent_color(COLORREF color) noexcept {
    if (color == 0) {
        return RGB(1, 1, 1);
    }
    if (color == RGB(255, 255, 255)) {
        return RGB(254, 254, 254);
    }
    BYTE r = GetRValue(color);
    BYTE g = GetGValue(color);
    BYTE b = GetBValue(color);
    if (r == b) {
        if (b >= 255U) {
            --b;
        } else {
            ++b;
        }
    }
    return RGB(r, g, b);
}

[[nodiscard]] bool is_color_similar(COLORREF c1, COLORREF c2) noexcept {
    constexpr int kDiffThreshold = 24;
    return (std::abs(static_cast<int>(GetRValue(c1)) - static_cast<int>(GetRValue(c2))) +
            std::abs(static_cast<int>(GetGValue(c1)) - static_cast<int>(GetGValue(c2))) +
            std::abs(static_cast<int>(GetBValue(c1)) - static_cast<int>(GetBValue(c2)))) <
           kDiffThreshold;
}

[[nodiscard]] constexpr COLORREF warning_text_color_for(bool light_background) noexcept {
    return light_background ? RGB(161, 98, 7) : RGB(250, 204, 21);
}

} // namespace

TaskbarSpeedWindow::TaskbarSpeedWindow() = default;

TaskbarSpeedWindow::~TaskbarSpeedWindow() {
    close();
}

TaskbarFormattedRate TaskbarSpeedWindow::format_rate_parts(std::uint64_t bytes_per_sec,
                                                           config::SpeedUnit unit_mode) {
    const auto bytes = static_cast<double>(bytes_per_sec);
    std::wstring value_str = L"0.0";
    std::wstring unit_str = (unit_mode == config::SpeedUnit::Bits) ? L"Kbps" : L"KB/s";

    if (bytes > 0.0) {
        if (unit_mode == config::SpeedUnit::Bits) {
            const double bits = bytes * 8.0;
            constexpr double kKb = 1000.0;
            constexpr double kMb = 1000.0 * kKb;
            constexpr double kGb = 1000.0 * kMb;
            if (bits >= 999.5 * kMb) {
                value_str = format_magnitude_value(bits / kGb);
                unit_str = L"Gbps";
            } else if (bits >= 999.5 * kKb) {
                value_str = format_magnitude_value(bits / kMb);
                unit_str = L"Mbps";
            } else {
                value_str = format_magnitude_value(bits / kKb);
                unit_str = L"Kbps";
            }
        } else {
            constexpr double kKB = 1024.0;
            constexpr double kMB = 1024.0 * kKB;
            constexpr double kGB = 1024.0 * kMB;
            if (bytes >= 999.5 * kMB) {
                value_str = format_magnitude_value(bytes / kGB);
                unit_str = L"GB/s";
            } else if (bytes >= 999.5 * kKB) {
                value_str = format_magnitude_value(bytes / kMB);
                unit_str = L"MB/s";
            } else {
                value_str = format_magnitude_value(bytes / kKB);
                unit_str = L"KB/s";
            }
        }
    }

    return TaskbarFormattedRate{
        .value = std::move(value_str),
        .unit = std::move(unit_str),
    };
}

std::wstring TaskbarSpeedWindow::format_rate_line(std::wstring_view arrow_prefix,
                                                  std::uint64_t bytes_per_sec,
                                                  config::SpeedUnit unit_mode) {
    const TaskbarFormattedRate parts = format_rate_parts(bytes_per_sec, unit_mode);
    std::wstring line;
    line.reserve(16U);
    line.append(arrow_prefix);
    line.append(L": ");
    line.append(parts.value);
    line.push_back(L' ');
    line.append(parts.unit);
    return line;
}

std::vector<TaskbarColumnPair> TaskbarSpeedWindow::build_display_columns(
    const config::DisplayConfig& display_config, TaskbarRatePair rates,
    const SystemTelemetrySnapshot& telemetry, bool collector_connected) {
    struct HardwareItem {
        TaskbarMetricCell cell;
        int min_width_dip;
    };

    std::vector<HardwareItem> hw_items;
    hw_items.reserve(6U);

    // Canonical sequence requested:
    // 1. CPU: usage%
    // 2. CPU: temperature °C
    // 3. CPU: power W
    // 4. RAM: usage%
    // 5. GPU: usage%
    // 6. VRM: usage%
    if (display_config.show_taskbar_cpu_usage) {
        hw_items.push_back(HardwareItem{
            .cell =
                TaskbarMetricCell{
                    .label = L"CPU:",
                    .value = format_rounded_int(telemetry.cpu_usage_percent),
                    .unit = L"%",
                    .empty = false,
                },
            .min_width_dip = kHardwareColumnWidthDip,
        });
    }
    if (display_config.show_taskbar_cpu_temp) {
        hw_items.push_back(HardwareItem{
            .cell =
                TaskbarMetricCell{
                    .label = L"CPU:",
                    .value = telemetry.cpu_temperature_celsius.has_value()
                                 ? format_rounded_int(*telemetry.cpu_temperature_celsius)
                                 : L"--",
                    .unit = L"\u2103",
                    .empty = false,
                },
            .min_width_dip = kHardwareColumnWidthDip,
        });
    }
    if (display_config.show_taskbar_cpu_power) {
        hw_items.push_back(HardwareItem{
            .cell =
                TaskbarMetricCell{
                    .label = L"CPU:",
                    .value = telemetry.cpu_package_power_watts.has_value()
                                 ? format_power_watts(*telemetry.cpu_package_power_watts)
                                 : L"--",
                    .unit = L"W",
                    .empty = false,
                },
            .min_width_dip = kHardwareColumnWidthDip,
        });
    }
    if (display_config.show_taskbar_memory_usage) {
        hw_items.push_back(HardwareItem{
            .cell =
                TaskbarMetricCell{
                    .label = L"RAM:",
                    .value = format_rounded_int(telemetry.memory_usage_percent),
                    .unit = L"%",
                    .empty = false,
                },
            .min_width_dip = kHardwareColumnWidthDip,
        });
    }
    if (display_config.show_taskbar_gpu_usage) {
        hw_items.push_back(HardwareItem{
            .cell =
                TaskbarMetricCell{
                    .label = L"GPU:",
                    .value = format_rounded_int(telemetry.gpu_usage_percent),
                    .unit = L"%",
                    .empty = false,
                },
            .min_width_dip = kHardwareColumnWidthDip,
        });
    }
    if (display_config.show_taskbar_gpu_memory) {
        hw_items.push_back(HardwareItem{
            .cell =
                TaskbarMetricCell{
                    .label = L"VRM:",
                    .value = format_rounded_int(telemetry.gpu_vram_usage_percent),
                    .unit = L"%",
                    .empty = false,
                },
            .min_width_dip = kHardwareColumnWidthDip,
        });
    }

    std::vector<TaskbarColumnPair> columns;
    columns.reserve(((hw_items.size() + 1U) / 2U) + 1U);

    // Pair hardware items sequentially (top, bottom) so disabled items are filled by subsequent
    // hardware items.
    for (std::size_t idx = 0U; idx < hw_items.size(); idx += 2U) {
        TaskbarColumnPair col{};
        col.top = hw_items[idx].cell;
        col.width_dip = hw_items[idx].min_width_dip;
        if (idx + 1U < hw_items.size()) {
            col.bottom = hw_items[idx + 1U].cell;
            col.width_dip = std::max(col.width_dip, hw_items[idx + 1U].min_width_dip);
        }
        columns.push_back(std::move(col));
    }

    // Upload and download speeds never substitute into hardware slots and always appear as an
    // inseparable vertical pair in the rightmost column.
    if (display_config.show_taskbar_speed) {
        if (collector_connected) {
            const TaskbarFormattedRate up_parts =
                format_rate_parts(rates.upload_bytes_per_sec, display_config.speed_unit);
            const TaskbarFormattedRate down_parts =
                format_rate_parts(rates.download_bytes_per_sec, display_config.speed_unit);
            columns.push_back(TaskbarColumnPair{
                .top =
                    TaskbarMetricCell{
                        .label = L"\u2191:",
                        .value = up_parts.value,
                        .unit = up_parts.unit,
                        .empty = false,
                    },
                .bottom =
                    TaskbarMetricCell{
                        .label = L"\u2193:",
                        .value = down_parts.value,
                        .unit = down_parts.unit,
                        .empty = false,
                    },
                .width_dip = kDefaultOverlayWidthDip,
                .is_rate = true,
            });
        } else {
            columns.push_back(TaskbarColumnPair{
                .top =
                    TaskbarMetricCell{
                        .label = L"\u2191:",
                        .value = L"N/A",
                        .unit = {},
                        .empty = false,
                        .warning = true,
                    },
                .bottom =
                    TaskbarMetricCell{
                        .label = L"\u2193:",
                        .value = L"N/A",
                        .unit = {},
                        .empty = false,
                        .warning = true,
                    },
                .width_dip = kDefaultOverlayWidthDip,
                .is_rate = true,
            });
        }
    }

    return columns;
}

std::vector<TaskbarTooltipRow> TaskbarSpeedWindow::build_tooltip_rows(
    const config::DisplayConfig& display_config, TaskbarRatePair rates,
    const SystemTelemetrySnapshot& telemetry, bool is_chinese, bool collector_connected) {
    std::vector<TaskbarTooltipRow> rows;
    rows.reserve(8U);

    if (display_config.show_taskbar_cpu_usage) {
        rows.push_back(TaskbarTooltipRow{
            .label = is_chinese ? L"CPU \u4F7F\u7528\u7387" : L"CPU Usage",
            .value = format_one_decimal(telemetry.cpu_usage_percent) + L"%",
        });
    }
    if (display_config.show_taskbar_cpu_temp) {
        rows.push_back(TaskbarTooltipRow{
            .label = is_chinese ? L"CPU \u6E29\u5EA6" : L"CPU Temp",
            .value = telemetry.cpu_temperature_celsius.has_value()
                         ? (format_one_decimal(*telemetry.cpu_temperature_celsius) + L" \u2103")
                         : L"--",
        });
    }
    if (display_config.show_taskbar_cpu_power) {
        rows.push_back(TaskbarTooltipRow{
            .label = is_chinese ? L"CPU \u5C01\u88C5\u529F\u8017" : L"CPU Power",
            .value = telemetry.cpu_package_power_watts.has_value()
                         ? (format_one_decimal(*telemetry.cpu_package_power_watts) + L" W")
                         : L"--",
        });
    }
    if (display_config.show_taskbar_memory_usage) {
        rows.push_back(TaskbarTooltipRow{
            .label = is_chinese ? L"\u5185\u5B58\u5360\u7528 (RAM)" : L"Memory (RAM)",
            .value = format_capacity_detail(telemetry.memory_usage_percent,
                                            telemetry.memory_used_gb, telemetry.memory_total_gb),
        });
    }
    if (display_config.show_taskbar_gpu_usage) {
        rows.push_back(TaskbarTooltipRow{
            .label = is_chinese ? L"GPU \u4F7F\u7528\u7387" : L"GPU Usage",
            .value = format_one_decimal(telemetry.gpu_usage_percent) + L"%",
        });
    }
    if (display_config.show_taskbar_gpu_memory) {
        rows.push_back(TaskbarTooltipRow{
            .label = is_chinese ? L"GPU \u663E\u5B58 (VRM)" : L"GPU VRAM (VRM)",
            .value =
                format_capacity_detail(telemetry.gpu_vram_usage_percent, telemetry.gpu_vram_used_gb,
                                       telemetry.gpu_vram_total_gb),
        });
    }
    if (display_config.show_taskbar_speed) {
        if (collector_connected) {
            const TaskbarFormattedRate up_parts =
                format_rate_parts(rates.upload_bytes_per_sec, display_config.speed_unit);
            const TaskbarFormattedRate down_parts =
                format_rate_parts(rates.download_bytes_per_sec, display_config.speed_unit);
            rows.push_back(TaskbarTooltipRow{
                .label = is_chinese ? L"\u4E0A\u4F20\u7F51\u901F (\u2191)" : L"Upload (\u2191)",
                .value = up_parts.value + L" " + up_parts.unit,
            });
            rows.push_back(TaskbarTooltipRow{
                .label = is_chinese ? L"\u4E0B\u8F7D\u7F51\u901F (\u2193)" : L"Download (\u2193)",
                .value = down_parts.value + L" " + down_parts.unit,
            });
        } else {
            rows.push_back(TaskbarTooltipRow{
                .label = is_chinese ? L"\u4E0A\u4F20\u7F51\u901F (\u2191)" : L"Upload (\u2191)",
                .value = L"N/A",
                .warning = true,
            });
            rows.push_back(TaskbarTooltipRow{
                .label = is_chinese ? L"\u4E0B\u8F7D\u7F51\u901F (\u2193)" : L"Download (\u2193)",
                .value = L"N/A",
                .warning = true,
            });
        }
    }

    return rows;
}

int TaskbarSpeedWindow::compute_required_width_dip(
    const std::vector<TaskbarColumnPair>& columns) noexcept {
    if (columns.empty()) {
        return kDefaultOverlayWidthDip;
    }
    int total_dip = 0;
    for (std::size_t i = 0U; i < columns.size(); ++i) {
        if (i > 0U) {
            total_dip += kColumnGapDip;
        }
        total_dip += columns[i].width_dip;
    }
    return std::max(kHardwareColumnWidthDip, total_dip);
}

TaskbarOverlayPlacement TaskbarSpeedWindow::compute_placement(
    const TaskbarLayoutInput& input) noexcept {
    TaskbarOverlayPlacement result{};
    const int tb_width = input.taskbar_rect.right - input.taskbar_rect.left;
    const int tb_height = input.taskbar_rect.bottom - input.taskbar_rect.top;
    if (tb_width <= 0 || tb_height <= 0 || tb_width < tb_height) {
        return result;
    }

    const int dpi_val = static_cast<int>(input.dpi > 0U ? input.dpi : 96U);
    const int desired_dip =
        (input.overlay_width_dip > 0) ? input.overlay_width_dip : kDefaultOverlayWidthDip;
    const int width_px = std::min(tb_width, (desired_dip * dpi_val) / 96);
    const int height_px = std::min(tb_height, (kDefaultOverlayHeightDip * dpi_val) / 96);
    const int margin_px = (kHorizontalMarginDip * dpi_val) / 96;

    result.y_px = std::max(0, (tb_height - height_px) / 2);
    result.width_px = width_px;
    result.height_px = height_px;
    result.valid = true;

    if (input.taskbar_centered && !input.widgets_enabled) {
        result.x_px = margin_px;
        result.placed_on_left = true;
        return result;
    }

    if (input.has_notify_rect && input.notify_rect.left > input.taskbar_rect.left + width_px &&
        input.notify_rect.left <= input.taskbar_rect.right) {
        const int notify_rel_x = input.notify_rect.left - input.taskbar_rect.left;
        result.x_px = std::max(0, notify_rel_x - width_px - margin_px);
        result.placed_on_left = false;
        return result;
    }

    if (input.taskbar_centered) {
        const int widget_reserve_px = (160 * dpi_val) / 96;
        if (widget_reserve_px + width_px < tb_width) {
            result.x_px = widget_reserve_px;
            result.placed_on_left = true;
            return result;
        }
    }

    const int fallback_right_reserve_px = (160 * dpi_val) / 96;
    result.x_px = std::max(margin_px, tb_width - fallback_right_reserve_px - width_px - margin_px);
    result.placed_on_left = false;
    return result;
}

bool TaskbarSpeedWindow::is_taskbar_light_theme() noexcept {
    DWORD value = 0; // Default Taskbar Dark = 0, Light = 1
    DWORD size = sizeof(value);
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    if (RegGetValueW(HKEY_CURRENT_USER, subkey, L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr,
                     &value, &size) == ERROR_SUCCESS) {
        return value != 0;
    }
    if (RegGetValueW(HKEY_CURRENT_USER, subkey, L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr,
                     &value, &size) == ERROR_SUCCESS) {
        return value != 0;
    }
    return false;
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
    DWORD value = 1;
    DWORD size = sizeof(value);
    const wchar_t* subkey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    if (RegGetValueW(HKEY_CURRENT_USER, subkey, L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr,
                     &value, &size) == ERROR_SUCCESS) {
        return value != 0;
    }
    return is_taskbar_light_theme();
}
bool TaskbarSpeedWindow::resolve_chinese_locale() const noexcept {
    return platform::resolve_chinese_locale(language_mode_);
}

bool TaskbarSpeedWindow::ensure_window_classes_registered() noexcept {
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSEXW existing{};
    existing.cbSize = sizeof(WNDCLASSEXW);
    if (GetClassInfoExW(hinst, kTaskbarOverlayClassName, &existing) == FALSE) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(WNDCLASSEXW);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &TaskbarSpeedWindow::window_proc;
        wc.hInstance = hinst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kTaskbarOverlayClassName;
        if (RegisterClassExW(&wc) == 0U && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
    }

    existing = WNDCLASSEXW{};
    existing.cbSize = sizeof(WNDCLASSEXW);
    if (GetClassInfoExW(hinst, kTaskbarTooltipClassName, &existing) == FALSE) {
        WNDCLASSEXW tip_wc{};
        tip_wc.cbSize = sizeof(WNDCLASSEXW);
        tip_wc.style = CS_HREDRAW | CS_VREDRAW;
        tip_wc.lpfnWndProc = &TaskbarSpeedWindow::tooltip_window_proc;
        tip_wc.hInstance = hinst;
        tip_wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        tip_wc.lpszClassName = kTaskbarTooltipClassName;
        if (RegisterClassExW(&tip_wc) == 0U && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
    }
    return true;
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
    last_rendered_columns_.clear();
}

HWND TaskbarSpeedWindow::create_overlay_window() noexcept {
    if (hwnd_ != nullptr && IsWindow(hwnd_) != FALSE) {
        return hwnd_;
    }
    reset_overlay_state();

    if (!ensure_window_classes_registered()) {
        return nullptr;
    }

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    // Create hidden at 1x1 as WS_POPUP with WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE
    // (and no independent WS_EX_TOPMOST) so that once parented to Shell_TrayWnd, the window
    // inherits the taskbar's exact Z-order and fullscreen/auto-hide behavior. Starting at 1x1 (and
    // shrinking to 1x1 prior to any SetParent) ensures the subsequent MoveWindow after SetParent
    // always resizes the window to its target dimensions, forcing Win32/DWM to allocate a valid
    // child layered redirection bitmap even at 96 DPI (80x32).
    constexpr DWORD kExStyle = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(kExStyle, kTaskbarOverlayClassName, L"NFM Taskbar Speed", WS_POPUP, 0,
                            0, 1, 1, nullptr, nullptr, hinst, this);
    if (hwnd_ == nullptr) {
        return nullptr;
    }
    taskbar_back_color_ =
        sanitize_transparent_color(resolve_dark_text_mode() ? RGB(210, 210, 211) : RGB(32, 33, 33));
    SetLayeredWindowAttributes(hwnd_, taskbar_back_color_, 0, LWA_COLORKEY);
    return hwnd_;
}

void TaskbarSpeedWindow::create_tooltip_window() noexcept {
    if (tooltip_hwnd_ != nullptr && IsWindow(tooltip_hwnd_) != FALSE) {
        return;
    }
    tooltip_hwnd_ = nullptr;
    tooltip_visible_ = false;
    if (!ensure_window_classes_registered()) {
        return;
    }

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    constexpr DWORD kTipExStyle =
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT;
    tooltip_hwnd_ = CreateWindowExW(kTipExStyle, kTaskbarTooltipClassName, L"", WS_POPUP, 0, 0, 1,
                                    1, nullptr, nullptr, hinst, this);
    if (tooltip_hwnd_ != nullptr) {
        const int corner_pref = kDwmwcpRoundSmall;
        static_cast<void>(DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaWindowCornerPreference,
                                                &corner_pref, sizeof(corner_pref)));
        const int backdrop_type = kDwmsbtDisable;
        static_cast<void>(DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaSystemBackdropType,
                                                &backdrop_type, sizeof(backdrop_type)));
    }
}

bool TaskbarSpeedWindow::create(ClickCallback on_left_click, ContextMenuCallback on_right_click) {
    if (created_ && hwnd_ != nullptr && IsWindow(hwnd_) != FALSE) {
        return true;
    }
    on_left_click_ = std::move(on_left_click);
    on_right_click_ = std::move(on_right_click);
    taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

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
        if (IsWindow(tooltip_hwnd_) != FALSE) {
            DestroyWindow(tooltip_hwnd_);
        }
        tooltip_hwnd_ = nullptr;
    }
    if (hwnd_ != nullptr) {
        if (IsWindow(hwnd_) != FALSE) {
            DestroyWindow(hwnd_);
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
        suppress_left_click_until_ = 0;
        suppress_right_click_until_ = 0;
        return;
    }
    // A popup menu dismissed by an outside click ends on that press, and the same press is then
    // delivered to this overlay. Swallow the pending press so dismissing the menu never toggles
    // the monitor panel or reopens the menu.
    const std::uint64_t deadline = GetTickCount64() + kSuppressedClickWindowMs;
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
        suppress_left_click_until_ = deadline;
    }
    if ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0) {
        suppress_right_click_until_ = deadline;
    }
}

void TaskbarSpeedWindow::set_enabled(bool enabled) {
    if (enabled_ == enabled) {
        return;
    }
    enabled_ = enabled;
    if (!enabled_) {
        hide_tooltip();
    }
    if (enabled_ && !config::HasAnyTaskbarMonitorItem(display_config_)) {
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
        if (visible_ && hwnd_ != nullptr && IsWindow(hwnd_) != FALSE) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (tooltip_visible_ && tooltip_hwnd_ != nullptr && IsWindow(tooltip_hwnd_) != FALSE) {
            const bool light_mode = resolve_tooltip_light_mode();
            const BOOL use_dark = light_mode ? FALSE : TRUE;
            static_cast<void>(DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaUseImmersiveDarkMode,
                                                    &use_dark, sizeof(use_dark)));
            const COLORREF dwm_border = light_mode ? RGB(224, 224, 224) : RGB(51, 51, 51);
            static_cast<void>(DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaBorderColor, &dwm_border,
                                                    sizeof(dwm_border)));
            show_or_update_tooltip();
            RedrawWindow(tooltip_hwnd_, nullptr, nullptr,
                         RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
        }
    }
}

void TaskbarSpeedWindow::refresh_if_needed() {
    if (!enabled_ || !created_) {
        return;
    }
    sync_with_taskbar();
    if (!visible_ || hwnd_ == nullptr || IsWindow(hwnd_) == FALSE) {
        return;
    }
    try {
        const auto next_cols =
            build_display_columns(display_config_,
                                  TaskbarRatePair{.download_bytes_per_sec = download_bytes_per_sec_,
                                                  .upload_bytes_per_sec = upload_bytes_per_sec_},
                                  telemetry_, collector_connected_);
        const bool dark_text = resolve_dark_text_mode();
        if (next_cols != last_rendered_columns_ || dark_text != last_rendered_dark_text_) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (tooltip_visible_) {
            POINT pt{};
            if (GetCursorPos(&pt) != FALSE && !contains_screen_point(pt)) {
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
    if (collector_connected_ == connected) {
        return;
    }
    collector_connected_ = connected;
    refresh_if_needed();
}

void TaskbarSpeedWindow::start_tooltip_hover_timer() {
    if (tooltip_hover_timer_active_ || hwnd_ == nullptr) {
        return;
    }
    if (SetTimer(hwnd_, kTooltipHoverTimerId, static_cast<UINT>(kTooltipHoverDelay.count()),
                 nullptr) != 0U) {
        tooltip_hover_timer_active_ = true;
    }
}

void TaskbarSpeedWindow::cancel_tooltip_hover_timer() noexcept {
    if (!tooltip_hover_timer_active_) {
        return;
    }
    tooltip_hover_timer_active_ = false;
    if (hwnd_ != nullptr) {
        KillTimer(hwnd_, kTooltipHoverTimerId);
    }
}

void TaskbarSpeedWindow::on_tooltip_hover_timer_fired() {
    cancel_tooltip_hover_timer();
    POINT pt{};
    if (GetCursorPos(&pt) == FALSE || !contains_screen_point(pt)) {
        mouse_tracking_ = false;
        return;
    }
    show_or_update_tooltip();
}

void TaskbarSpeedWindow::hide_tooltip() noexcept {
    cancel_tooltip_hover_timer();
    if (tooltip_hwnd_ != nullptr && tooltip_visible_) {
        ShowWindow(tooltip_hwnd_, SW_HIDE);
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
        rows = build_tooltip_rows(display_config_,
                                  TaskbarRatePair{.download_bytes_per_sec = download_bytes_per_sec_,
                                                  .upload_bytes_per_sec = upload_bytes_per_sec_},
                                  telemetry_, resolve_chinese_locale(), collector_connected_);
    } catch (...) {
        return;
    }
    if (rows.empty()) {
        hide_tooltip();
        return;
    }

    last_tooltip_rows_ = std::move(rows);

    const int dpi_int = static_cast<int>(current_dpi_ > 0U ? current_dpi_ : 96U);
    const int pad_x = (12 * dpi_int) / 96;
    const int pad_y = (8 * dpi_int) / 96;
    const int row_h = (20 * dpi_int) / 96;
    const int mid_gap = (18 * dpi_int) / 96;

    HDC screen_dc = GetDC(nullptr);
    int max_lbl_w = (60 * dpi_int) / 96;
    int max_val_w = (118 * dpi_int) / 96;
    if (screen_dc != nullptr) {
        const int lf_height = -MulDiv(9, dpi_int, 72);
        HFONT font =
            CreateFontW(lf_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                        DEFAULT_PITCH | FF_SWISS, L"\u5FAE\u8F6F\u96C5\u9ED1");
        HGDIOBJ old_font = (font != nullptr) ? SelectObject(screen_dc, font) : nullptr;
        for (const auto& row : last_tooltip_rows_) {
            SIZE lsz{};
            SIZE vsz{};
            GetTextExtentPoint32W(screen_dc, row.label.c_str(), static_cast<int>(row.label.size()),
                                  &lsz);
            GetTextExtentPoint32W(screen_dc, row.value.c_str(), static_cast<int>(row.value.size()),
                                  &vsz);
            max_lbl_w = std::max(max_lbl_w, static_cast<int>(lsz.cx));
            max_val_w = std::max(max_val_w, static_cast<int>(vsz.cx));
        }
        if (old_font != nullptr) {
            SelectObject(screen_dc, old_font);
        }
        if (font != nullptr) {
            DeleteObject(font);
        }
        ReleaseDC(nullptr, screen_dc);
    }

    const int tip_w = (pad_x * 2) + max_lbl_w + mid_gap + max_val_w;
    const int tip_h = (pad_y * 2) + (static_cast<int>(last_tooltip_rows_.size()) * row_h);

    RECT overlay_rc{};
    GetWindowRect(hwnd_, &overlay_rc);

    MONITORINFO mi{};
    mi.cbSize = sizeof(MONITORINFO);
    HMONITOR hmon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    RECT mon_rc{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    if (hmon != nullptr && GetMonitorInfoW(hmon, &mi) != FALSE) {
        mon_rc = mi.rcMonitor;
    }

    const int overlay_center_x = (overlay_rc.left + overlay_rc.right) / 2;
    const int screen_margin = (6 * dpi_int) / 96;
    int tip_x = overlay_center_x - (tip_w / 2);
    tip_x = std::clamp(tip_x, static_cast<int>(mon_rc.left) + screen_margin,
                       std::max(static_cast<int>(mon_rc.left) + screen_margin,
                                static_cast<int>(mon_rc.right) - tip_w - screen_margin));

    int tip_y = overlay_rc.top - tip_h - screen_margin;
    if (tip_y < mon_rc.top + screen_margin) {
        tip_y = overlay_rc.bottom + screen_margin;
    }

    if (!tooltip_visible_) {
        const bool light_mode = resolve_tooltip_light_mode();
        const BOOL use_dark = light_mode ? FALSE : TRUE;
        static_cast<void>(DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaUseImmersiveDarkMode,
                                                &use_dark, sizeof(use_dark)));
        const COLORREF dwm_border = light_mode ? RGB(224, 224, 224) : RGB(51, 51, 51);
        static_cast<void>(DwmSetWindowAttribute(tooltip_hwnd_, kDwmwaBorderColor, &dwm_border,
                                                sizeof(dwm_border)));
        SetWindowPos(tooltip_hwnd_, HWND_TOPMOST, tip_x, tip_y, tip_w, tip_h,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        tooltip_visible_ = true;
        ShowWindow(tooltip_hwnd_, SW_SHOWNOACTIVATE);
        RedrawWindow(tooltip_hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
    } else {
        RECT cur_rc{};
        const bool bounds_changed =
            (GetWindowRect(tooltip_hwnd_, &cur_rc) == FALSE || cur_rc.left != tip_x ||
             cur_rc.top != tip_y || (cur_rc.right - cur_rc.left) != tip_w ||
             (cur_rc.bottom - cur_rc.top) != tip_h);
        if (bounds_changed) {
            SetWindowPos(tooltip_hwnd_, HWND_TOPMOST, tip_x, tip_y, tip_w, tip_h,
                         SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        InvalidateRect(tooltip_hwnd_, nullptr, FALSE);
    }
}

void TaskbarSpeedWindow::paint_tooltip_window(HDC paint_dc) noexcept {
    if (tooltip_hwnd_ == nullptr || paint_dc == nullptr) {
        return;
    }
    RECT client_rc{};
    if (GetClientRect(tooltip_hwnd_, &client_rc) == FALSE) {
        return;
    }
    const int width = client_rc.right - client_rc.left;
    const int height = client_rc.bottom - client_rc.top;
    if (width <= 0 || height <= 0) {
        return;
    }

    HDC mem_dc = CreateCompatibleDC(paint_dc);
    if (mem_dc == nullptr) {
        return;
    }
    HBITMAP mem_bmp = CreateCompatibleBitmap(paint_dc, width, height);
    if (mem_bmp == nullptr) {
        DeleteDC(mem_dc);
        return;
    }
    HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

    const bool light_mode = resolve_tooltip_light_mode();
    const COLORREF bg_color = light_mode ? RGB(255, 255, 255) : RGB(0, 0, 0);
    const COLORREF border_color = light_mode ? RGB(224, 224, 224) : RGB(51, 51, 51);
    const COLORREF label_color = light_mode ? RGB(102, 102, 102) : RGB(166, 166, 166);
    const COLORREF value_color = light_mode ? RGB(0, 0, 0) : RGB(255, 255, 255);
    const COLORREF warning_color = warning_text_color_for(light_mode);
    HBRUSH bg_brush = CreateSolidBrush(bg_color);
    FillRect(mem_dc, &client_rc, bg_brush);
    DeleteObject(bg_brush);

    HBRUSH border_brush = CreateSolidBrush(border_color);
    FrameRect(mem_dc, &client_rc, border_brush);
    DeleteObject(border_brush);

    const int dpi_int = static_cast<int>(current_dpi_ > 0U ? current_dpi_ : 96U);
    const int lf_height = -MulDiv(9, dpi_int, 72);
    HFONT font = CreateFontW(lf_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"\u5FAE\u8F6F\u96C5\u9ED1");
    HGDIOBJ old_font = (font != nullptr) ? SelectObject(mem_dc, font) : nullptr;

    SetBkMode(mem_dc, TRANSPARENT);
    const int pad_x = (12 * dpi_int) / 96;
    const int pad_y = (8 * dpi_int) / 96;
    const int row_h = (20 * dpi_int) / 96;

    for (std::size_t idx = 0U; idx < last_tooltip_rows_.size(); ++idx) {
        const auto& row = last_tooltip_rows_[idx];
        const int top_y = pad_y + (static_cast<int>(idx) * row_h);
        RECT rc_row{
            .left = pad_x,
            .top = top_y,
            .right = width - pad_x,
            .bottom = top_y + row_h,
        };
        SetTextColor(mem_dc, label_color);
        DrawTextW(mem_dc, row.label.c_str(), static_cast<int>(row.label.size()), &rc_row,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SetTextColor(mem_dc, row.warning ? warning_color : value_color);
        DrawTextW(mem_dc, row.value.c_str(), static_cast<int>(row.value.size()), &rc_row,
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    BitBlt(paint_dc, 0, 0, width, height, mem_dc, 0, 0, SRCCOPY);

    if (old_font != nullptr) {
        SelectObject(mem_dc, old_font);
    }
    if (font != nullptr) {
        DeleteObject(font);
    }
    SelectObject(mem_dc, old_bmp);
    DeleteObject(mem_bmp);
    DeleteDC(mem_dc);
}

bool TaskbarSpeedWindow::contains_screen_point(POINT pt) const noexcept {
    if (hwnd_ == nullptr || !visible_ || IsWindowVisible(hwnd_) == FALSE) {
        return false;
    }
    RECT rc{};
    if (GetWindowRect(hwnd_, &rc) == FALSE) {
        return false;
    }
    return PtInRect(&rc, pt) != FALSE;
}

void TaskbarSpeedWindow::sample_and_apply_taskbar_background_color(HWND taskbar_hwnd,
                                                                   const RECT& taskbar_rect,
                                                                   bool placed_on_left) noexcept {
    if (hwnd_ == nullptr || taskbar_hwnd == nullptr) {
        return;
    }
    // Only sample when taskbar is topmost (i.e. not covered by a fullscreen window)
    if ((GetWindowLongPtrW(taskbar_hwnd, GWL_EXSTYLE) & static_cast<LONG_PTR>(WS_EX_TOPMOST)) ==
        0) {
        return;
    }
    RECT wnd_rc{};
    if (GetWindowRect(hwnd_, &wnd_rc) == FALSE) {
        return;
    }
    const int candidate_x =
        static_cast<int>(placed_on_left ? (wnd_rc.right + 2) : (wnd_rc.left - 2));
    const int sample_x = std::clamp(candidate_x, static_cast<int>(taskbar_rect.left + 1),
                                    static_cast<int>(taskbar_rect.right - 2));
    const int sample_y =
        std::clamp(static_cast<int>(wnd_rc.bottom - 1), static_cast<int>(taskbar_rect.top + 1),
                   static_cast<int>(taskbar_rect.bottom - 2));

    HDC desktop_dc = GetDC(nullptr);
    if (desktop_dc == nullptr) {
        return;
    }
    const COLORREF raw_color = GetPixel(desktop_dc, sample_x, sample_y);
    ReleaseDC(nullptr, desktop_dc);

    if (raw_color == CLR_INVALID || raw_color == 0) {
        return;
    }
    const COLORREF sanitized = sanitize_transparent_color(raw_color);
    if (!is_color_similar(sanitized, taskbar_back_color_)) {
        taskbar_back_color_ = sanitized;
        SetLayeredWindowAttributes(hwnd_, taskbar_back_color_, 0, LWA_COLORKEY);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void TaskbarSpeedWindow::sync_with_taskbar() {
    if (!created_) {
        return;
    }
    if (hwnd_ != nullptr && IsWindow(hwnd_) == FALSE) {
        reset_overlay_state();
    }
    if (!enabled_) {
        hide_tooltip();
        if (hwnd_ != nullptr && (visible_ || IsWindowVisible(hwnd_) != FALSE)) {
            ShowWindow(hwnd_, SW_HIDE);
        }
        visible_ = false;
        return;
    }

    HWND taskbar_hwnd = (target_taskbar_override_hwnd_ != nullptr)
                            ? target_taskbar_override_hwnd_
                            : FindWindowW(L"Shell_TrayWnd", nullptr);
    if (taskbar_hwnd == nullptr || IsWindow(taskbar_hwnd) == FALSE) {
        hide_tooltip();
        if (hwnd_ != nullptr && (visible_ || IsWindowVisible(hwnd_) != FALSE)) {
            ShowWindow(hwnd_, SW_HIDE);
        }
        visible_ = false;
        attached_parent_hwnd_ = nullptr;
        current_relative_bounds_ = RECT{};
        return;
    }

    HWND overlay_hwnd = (hwnd_ != nullptr) ? hwnd_ : create_overlay_window();
    if (overlay_hwnd == nullptr) {
        return;
    }
    create_tooltip_window();

    RECT taskbar_rect{};
    if (GetWindowRect(taskbar_hwnd, &taskbar_rect) == FALSE) {
        return;
    }

    const UINT dpi_val = GetDpiForWindow(taskbar_hwnd);
    current_dpi_ = (dpi_val > 0U) ? dpi_val : 96U;

    // Attach directly to Shell_TrayWnd and position relative to native taskbar components
    // (TrayNotifyWnd, Start, Widgets) while preserving sibling taskbar container geometry.
    if (attached_parent_hwnd_ != taskbar_hwnd ||
        GetAncestor(overlay_hwnd, GA_PARENT) != taskbar_hwnd) {
        MoveWindow(overlay_hwnd, 0, 0, 1, 1, FALSE);
        SetLastError(0);
        HWND prev_parent = SetParent(overlay_hwnd, taskbar_hwnd);
        if ((prev_parent == nullptr && GetLastError() != 0) ||
            GetAncestor(overlay_hwnd, GA_PARENT) != taskbar_hwnd) {
            attached_parent_hwnd_ = nullptr;
            current_relative_bounds_ = RECT{};
            return;
        }
        SetLayeredWindowAttributes(overlay_hwnd, taskbar_back_color_, 0, LWA_COLORKEY);
        attached_parent_hwnd_ = taskbar_hwnd;
        current_relative_bounds_ = RECT{};
        last_rendered_columns_.clear();
    }
    int required_width_dip = kDefaultOverlayWidthDip;
    try {
        const auto cols =
            build_display_columns(display_config_,
                                  TaskbarRatePair{.download_bytes_per_sec = download_bytes_per_sec_,
                                                  .upload_bytes_per_sec = upload_bytes_per_sec_},
                                  telemetry_, collector_connected_);
        required_width_dip = compute_required_width_dip(cols);
    } catch (...) {
    }

    HWND notify_hwnd = FindWindowExW(taskbar_hwnd, nullptr, L"TrayNotifyWnd", nullptr);
    RECT notify_rect{};
    const bool has_notify =
        (notify_hwnd != nullptr && GetWindowRect(notify_hwnd, &notify_rect) != FALSE);

    const TaskbarLayoutInput layout_input{
        .taskbar_rect = taskbar_rect,
        .notify_rect = notify_rect,
        .has_notify_rect = has_notify,
        .taskbar_centered = query_taskbar_centered(taskbar_hwnd),
        .widgets_enabled = query_taskbar_widgets_enabled(taskbar_hwnd),
        .dpi = current_dpi_,
        .overlay_width_dip = required_width_dip,
    };
    const TaskbarOverlayPlacement placement = compute_placement(layout_input);
    if (!placement.valid) {
        return;
    }

    int rel_y = placement.y_px;
    HWND start_hwnd = FindWindowExW(taskbar_hwnd, nullptr, L"Start", nullptr);
    RECT start_rect{};
    if (start_hwnd != nullptr && GetWindowRect(start_hwnd, &start_rect) != FALSE) {
        const int start_h = start_rect.bottom - start_rect.top;
        const int tb_h = taskbar_rect.bottom - taskbar_rect.top;
        if (start_h > 0 && tb_h >= start_h) {
            rel_y = ((start_h - placement.height_px) / 2) + (tb_h - start_h);
        }
    }

    const RECT target_rel{
        .left = placement.x_px,
        .top = rel_y,
        .right = placement.x_px + placement.width_px,
        .bottom = rel_y + placement.height_px,
    };
    if (current_relative_bounds_.left != target_rel.left ||
        current_relative_bounds_.top != target_rel.top ||
        current_relative_bounds_.right != target_rel.right ||
        current_relative_bounds_.bottom != target_rel.bottom) {
        current_relative_bounds_ = target_rel;
        MoveWindow(overlay_hwnd, placement.x_px, rel_y, placement.width_px, placement.height_px,
                   TRUE);
        InvalidateRect(overlay_hwnd, nullptr, FALSE);
    }

    if (!visible_ || IsWindowVisible(overlay_hwnd) == FALSE) {
        visible_ = true;
        ShowWindow(overlay_hwnd, SW_SHOWNOACTIVATE);
        InvalidateRect(overlay_hwnd, nullptr, FALSE);
    }

    if (GetWindow(overlay_hwnd, GW_HWNDPREV) != nullptr) {
        SetWindowPos(overlay_hwnd, HWND_TOP, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    sample_and_apply_taskbar_background_color(taskbar_hwnd, taskbar_rect, placement.placed_on_left);
}

void TaskbarSpeedWindow::paint_window(HDC paint_dc) noexcept {
    if (hwnd_ == nullptr || paint_dc == nullptr) {
        return;
    }
    RECT client_rc{};
    if (GetClientRect(hwnd_, &client_rc) == FALSE) {
        return;
    }
    const int width = client_rc.right - client_rc.left;
    const int height = client_rc.bottom - client_rc.top;
    if (width <= 0 || height <= 0) {
        return;
    }

    std::vector<TaskbarColumnPair> columns;
    try {
        columns =
            build_display_columns(display_config_,
                                  TaskbarRatePair{.download_bytes_per_sec = download_bytes_per_sec_,
                                                  .upload_bytes_per_sec = upload_bytes_per_sec_},
                                  telemetry_, collector_connected_);
        last_rendered_columns_ = columns;
    } catch (...) {
        return;
    }
    const bool dark_text = resolve_dark_text_mode();
    last_rendered_dark_text_ = dark_text;

    HDC mem_dc = CreateCompatibleDC(paint_dc);
    if (mem_dc == nullptr) {
        return;
    }
    HBITMAP mem_bmp = CreateCompatibleBitmap(paint_dc, width, height);
    if (mem_bmp == nullptr) {
        DeleteDC(mem_dc);
        return;
    }
    HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

    // Fill background with the sampled taskbar color (which also matches LWA_COLORKEY).
    // This gives GDI ClearType subpixel rendering the exact taskbar background luminance so
    // font strokes are 100% razor-sharp with zero color fringing.
    HBRUSH bg_brush = CreateSolidBrush(taskbar_back_color_);
    FillRect(mem_dc, &client_rc, bg_brush);
    DeleteObject(bg_brush);

    // Match TrafficMonitor's default font: 9pt Microsoft YaHei ("微软雅黑"), FW_NORMAL,
    // DEFAULT_QUALITY (ClearType enabled).
    const int dpi_int = static_cast<int>(current_dpi_ > 0U ? current_dpi_ : 96U);
    const int lf_height = -MulDiv(9, dpi_int, 72);
    HFONT font = CreateFontW(lf_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                             DEFAULT_PITCH | FF_SWISS, L"\u5FAE\u8F6F\u96C5\u9ED1");
    // "RAM:" and "VRM:" are set at 90% of 9pt so their advance matches "CPU:" / "GPU:" and every
    // hardware label lands inside the same label cell; 3-digit hardware values are set at ~68%
    // of 9pt so "100" fits inside a 2-digit ("88") slot. "CPU:" / "GPU:" keep 9pt.
    const int compact_label_lf_height = -std::max(8, MulDiv(-lf_height, 9, 10));
    HFONT compact_label_font =
        CreateFontW(compact_label_lf_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                    DEFAULT_PITCH | FF_SWISS, L"\u5FAE\u8F6F\u96C5\u9ED1");
    const int compact_3digit_lf_height = -std::max(7, MulDiv(-lf_height, 13, 20));
    HFONT compact_3digit_font =
        CreateFontW(compact_3digit_lf_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                    DEFAULT_PITCH | FF_SWISS, L"\u5FAE\u8F6F\u96C5\u9ED1");
    HGDIOBJ old_font = (font != nullptr) ? SelectObject(mem_dc, font) : nullptr;
    SetBkMode(mem_dc, TRANSPARENT);
    const COLORREF normal_text_color = dark_text ? RGB(0, 0, 0) : RGB(255, 255, 255);
    const COLORREF warning_text_color = warning_text_color_for(dark_text);
    SetTextColor(mem_dc, normal_text_color);

    const int half_h = height / 2;
    const int pad_x = (2 * dpi_int) / 96;
    const int col_gap_px = std::max(3, (kColumnGapDip * dpi_int) / 96);
    const int colon_gap_px = std::max(1, (1 * dpi_int) / 96);
    const int rate_unit_gap_px = std::max(2, (2 * dpi_int) / 96);
    const int hw_unit_gap_px = std::max(1, (1 * dpi_int) / 96);

    // Fixed 2-digit slot ("88") for hardware values (3-digit values scale down to fit this exact
    // 2-digit width) and fixed 4-char slot ("88.8") for network rates so units stay stationary.
    SIZE max_hw_val_sz{};
    GetTextExtentPoint32W(mem_dc, L"88", 2, &max_hw_val_sz);
    const int max_hw_val_w = (max_hw_val_sz.cx > 0) ? max_hw_val_sz.cx : ((14 * dpi_int) / 96);

    SIZE max_rate_val_sz{};
    GetTextExtentPoint32W(mem_dc, L"88.8", 4, &max_rate_val_sz);
    const int max_rate_val_w =
        (max_rate_val_sz.cx > 0) ? max_rate_val_sz.cx : ((24 * dpi_int) / 96);

    // Rate units are tabular: the magnitude letter sits in a fixed cell sized to the widest
    // one ("M"), and the shared suffix ("B/s" / "bps") is pinned right after that cell. All
    // three units therefore share one total width and one exact glyph-column layout, so the
    // unit block never changes size or moves as the value changes.
    int rate_unit_lead_w = 0;
    for (const wchar_t* lead : {L"K", L"M", L"G"}) {
        SIZE lead_sz{};
        GetTextExtentPoint32W(mem_dc, lead, 1, &lead_sz);
        rate_unit_lead_w = std::max(rate_unit_lead_w, static_cast<int>(lead_sz.cx));
    }
    if (rate_unit_lead_w <= 0) {
        rate_unit_lead_w = (12 * dpi_int) / 96;
    }

    // Every hardware label occupies one fixed cell, sized to the widest of them, so the value
    // column starts at the same x in all hardware columns regardless of which metrics are
    // enabled and how the remaining ones pair up.
    const auto label_font_for = [&](std::wstring_view label) -> HFONT {
        if (label == L"RAM:" || label == L"VRM:") {
            return (compact_label_font != nullptr) ? compact_label_font : font;
        }
        return font;
    };
    const auto measure_label_w = [&](std::wstring_view label) {
        if (label.empty()) {
            return 0;
        }
        HFONT label_font = label_font_for(label);
        if (label_font != nullptr) {
            SelectObject(mem_dc, label_font);
        }
        SIZE lbl_sz{};
        GetTextExtentPoint32W(mem_dc, label.data(), static_cast<int>(label.size()), &lbl_sz);
        if (label_font != nullptr && font != nullptr) {
            SelectObject(mem_dc, font);
        }
        return (lbl_sz.cx > 0) ? static_cast<int>(lbl_sz.cx) : ((12 * dpi_int) / 96);
    };
    int hw_label_w = 0;
    for (const wchar_t* label : {L"CPU:", L"GPU:", L"RAM:", L"VRM:"}) {
        hw_label_w = std::max(hw_label_w, measure_label_w(label));
    }

    const auto draw_metric_cell = [&](RECT row_bounds, const TaskbarMetricCell& cell,
                                      bool is_rate_col, int label_w) {
        if (cell.empty) {
            return;
        }
        SetTextColor(mem_dc, cell.warning ? warning_text_color : normal_text_color);
        RECT rc_label{
            .left = row_bounds.left,
            .top = row_bounds.top,
            .right = row_bounds.left + label_w,
            .bottom = row_bounds.bottom,
        };
        HFONT label_font = label_font_for(cell.label);
        if (label_font != nullptr) {
            SelectObject(mem_dc, label_font);
        }
        DrawTextW(mem_dc, cell.label.c_str(), static_cast<int>(cell.label.size()), &rc_label,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (label_font != nullptr && font != nullptr) {
            SelectObject(mem_dc, font);
        }

        const int slot_val_w = is_rate_col ? max_rate_val_w : max_hw_val_w;
        const int unit_gap_px = is_rate_col ? rate_unit_gap_px : hw_unit_gap_px;
        const int val_left = static_cast<int>(rc_label.right) + colon_gap_px;
        if (is_rate_col && cell.unit.empty()) {
            RECT rc_status{
                .left = val_left,
                .top = row_bounds.top,
                .right = row_bounds.right,
                .bottom = row_bounds.bottom,
            };
            DrawTextW(mem_dc, cell.value.c_str(), static_cast<int>(cell.value.size()), &rc_status,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            return;
        }
        const int val_right = std::min(static_cast<int>(row_bounds.right), val_left + slot_val_w);
        RECT rc_val{
            .left = val_left,
            .top = row_bounds.top,
            .right = val_right,
            .bottom = row_bounds.bottom,
        };
        const bool shrink_3digit_hw = (!is_rate_col && cell.value.size() >= 3U);
        if (shrink_3digit_hw && compact_3digit_font != nullptr) {
            SelectObject(mem_dc, compact_3digit_font);
        }
        DrawTextW(mem_dc, cell.value.c_str(), static_cast<int>(cell.value.size()), &rc_val,
                  DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (shrink_3digit_hw && font != nullptr) {
            SelectObject(mem_dc, font);
        }

        RECT rc_unit{
            .left = val_right + unit_gap_px,
            .top = row_bounds.top,
            .right = row_bounds.right,
            .bottom = row_bounds.bottom,
        };
        if (is_rate_col && cell.unit.size() > 1U) {
            // Magnitude letter is centered in its fixed cell so "M" fills it and "K"/"G" keep an
            // even bearing; the suffix after the cell stays on one exact column for every unit.
            RECT rc_lead{
                .left = rc_unit.left,
                .top = rc_unit.top,
                .right = std::min(static_cast<int>(rc_unit.right),
                                  static_cast<int>(rc_unit.left) + rate_unit_lead_w),
                .bottom = rc_unit.bottom,
            };
            DrawTextW(mem_dc, cell.unit.c_str(), 1, &rc_lead,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            RECT rc_suffix{
                .left = rc_lead.right,
                .top = rc_unit.top,
                .right = rc_unit.right,
                .bottom = rc_unit.bottom,
            };
            DrawTextW(mem_dc, cell.unit.c_str() + 1, static_cast<int>(cell.unit.size()) - 1,
                      &rc_suffix, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        } else {
            DrawTextW(mem_dc, cell.unit.c_str(), static_cast<int>(cell.unit.size()), &rc_unit,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    };

    int cursor_x = pad_x;
    for (std::size_t idx = 0U; idx < columns.size(); ++idx) {
        const auto& col = columns[idx];
        const int col_w_px = (col.width_dip * dpi_int) / 96;
        const int col_right =
            (idx + 1U == columns.size()) ? width : std::min(width, cursor_x + col_w_px);
        const bool is_rate_col = col.is_rate;

        const int rate_label_w =
            std::max(measure_label_w(col.top.label), measure_label_w(col.bottom.label));
        const int col_label_w = is_rate_col ? rate_label_w : hw_label_w;
        draw_metric_cell(RECT{cursor_x, 0, col_right, half_h}, col.top, is_rate_col, col_label_w);
        draw_metric_cell(RECT{cursor_x, half_h, col_right, height}, col.bottom, is_rate_col,
                         col_label_w);
        cursor_x = col_right + col_gap_px;
    }

    BitBlt(paint_dc, 0, 0, width, height, mem_dc, 0, 0, SRCCOPY);

    if (old_font != nullptr) {
        SelectObject(mem_dc, old_font);
    }
    if (compact_3digit_font != nullptr) {
        DeleteObject(compact_3digit_font);
    }
    if (compact_label_font != nullptr) {
        DeleteObject(compact_label_font);
    }
    if (font != nullptr) {
        DeleteObject(font);
    }
    SelectObject(mem_dc, old_bmp);
    DeleteObject(mem_bmp);
    DeleteDC(mem_dc);
}

LRESULT CALLBACK TaskbarSpeedWindow::tooltip_window_proc(HWND hwnd, UINT msg, WPARAM wparam,
                                                         LPARAM lparam) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    auto* self = reinterpret_cast<TaskbarSpeedWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = reinterpret_cast<TaskbarSpeedWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (self == nullptr) {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self->tooltip_hwnd_ == hwnd) {
            self->tooltip_hwnd_ = nullptr;
            self->tooltip_visible_ = false;
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        self->paint_tooltip_window(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return TRUE;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK TaskbarSpeedWindow::window_proc(HWND hwnd, UINT msg, WPARAM wparam,
                                                 LPARAM lparam) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    auto* self = reinterpret_cast<TaskbarSpeedWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = reinterpret_cast<TaskbarSpeedWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (self == nullptr) {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (self->hwnd_ == hwnd) {
            self->reset_overlay_state();
            self->hide_tooltip();
        }
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    if (self->taskbar_created_msg_ != 0U && msg == self->taskbar_created_msg_) {
        self->on_taskbar_created();
        return 0;
    }

    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        self->paint_window(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return TRUE;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST:
        return HTCLIENT;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_MOUSEMOVE: {
        if (!self->mouse_tracking_) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(TRACKMOUSEEVENT);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            if (TrackMouseEvent(&tme) != FALSE) {
                self->mouse_tracking_ = true;
            }
        }
        if (!self->tooltip_visible_) {
            self->start_tooltip_hover_timer();
        }
        return 0;
    }
    case WM_MOUSELEAVE: {
        self->mouse_tracking_ = false;
        POINT pt{};
        HWND under = nullptr;
        if (GetCursorPos(&pt) != FALSE) {
            under = WindowFromPoint(pt);
        }
        // Re-arm only for a spurious leave caused by the overlay being repositioned under a
        // stationary cursor. A popup menu keeps the cursor inside the overlay rect while the
        // window is no longer under it; re-arming then posts WM_MOUSELEAVE again immediately and
        // spins the UI thread, so leaves during an open menu are always treated as real.
        if (!self->context_menu_open_ && under == hwnd) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(TRACKMOUSEEVENT);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            if (TrackMouseEvent(&tme) != FALSE) {
                self->mouse_tracking_ = true;
            }
            return 0;
        }
        self->hide_tooltip();
        return 0;
    }
    case WM_TIMER: {
        if (wparam == kTooltipHoverTimerId) {
            self->on_tooltip_hover_timer_fired();
            return 0;
        }
        break;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        self->cancel_tooltip_hover_timer();
        // A background popup menu cannot capture clicks outside its own window, so presses on the
        // overlay reach this window instead of the menu; end the menu here and swallow the press.
        if (self->context_menu_open_) {
            EndMenu();
            return 0;
        }
        if (consume_suppressed_click(self->suppress_left_click_until_)) {
            return 0;
        }
        self->left_button_down_ = true;
        return 0;
    case WM_MBUTTONDOWN:
        if (self->context_menu_open_) {
            EndMenu();
        }
        return 0;
    case WM_LBUTTONUP: {
        const bool had_press = self->left_button_down_;
        self->left_button_down_ = false;
        if (consume_suppressed_click(self->suppress_left_click_until_)) {
            return 0;
        }
        // The press that dismissed the menu was swallowed above; its release must not toggle the
        // monitor panel.
        if (self->context_menu_open_ || !had_press) {
            return 0;
        }
        if (self->on_left_click_) {
            self->on_left_click_();
        }
        if (self->tooltip_visible_ && self->tooltip_hwnd_ != nullptr) {
            SetWindowPos(self->tooltip_hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        return 0;
    }
    case WM_RBUTTONDOWN:
        if (self->context_menu_open_) {
            EndMenu();
            return 0;
        }
        if (consume_suppressed_click(self->suppress_right_click_until_)) {
            return 0;
        }
        self->right_button_down_ = true;
        return 0;
    case WM_RBUTTONUP: {
        const bool had_press = self->right_button_down_;
        self->right_button_down_ = false;
        if (consume_suppressed_click(self->suppress_right_click_until_)) {
            return 0;
        }
        if (self->context_menu_open_ || !had_press) {
            return 0;
        }
        self->hide_tooltip();
        POINT pt = point_from_lparam(lparam);
        ClientToScreen(hwnd, &pt);
        if (self->on_right_click_) {
            self->on_right_click_(pt.x, pt.y);
        }
        return 0;
    }
    case WM_CONTEXTMENU: {
        const bool had_press = self->right_button_down_;
        self->right_button_down_ = false;
        if (self->context_menu_open_ || !had_press) {
            return 0;
        }
        self->hide_tooltip();
        POINT pt = point_from_lparam(lparam);
        if (pt.x == -1 && pt.y == -1) {
            GetCursorPos(&pt);
        }
        if (self->on_right_click_) {
            self->on_right_click_(pt.x, pt.y);
        }
        return 0;
    }
    case WM_SETTINGCHANGE:
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED: {
        self->sync_with_taskbar();
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace nfm::host::platform
