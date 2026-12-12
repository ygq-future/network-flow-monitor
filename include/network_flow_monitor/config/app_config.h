#ifndef NETWORK_FLOW_MONITOR_CONFIG_APP_CONFIG_H
#define NETWORK_FLOW_MONITOR_CONFIG_APP_CONFIG_H

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nfm::config {

inline constexpr std::uint32_t kCurrentSchemaVersion = 2U;

inline constexpr std::uint8_t kMinimumTopN = 1U;
inline constexpr std::uint8_t kMaximumTopN = 20U;
inline constexpr auto kMinimumRankingWindow = std::chrono::milliseconds{500};
inline constexpr auto kMaximumRankingWindow = std::chrono::milliseconds{10000};
inline constexpr auto kMinimumRefreshInterval = std::chrono::milliseconds{100};
inline constexpr auto kMaximumRefreshInterval = std::chrono::milliseconds{5000};
inline constexpr auto kMinimumHoverDelay = std::chrono::milliseconds{0};
inline constexpr auto kMaximumHoverDelay = std::chrono::milliseconds{2000};
inline constexpr auto kMinimumDismissDelay = std::chrono::milliseconds{0};
inline constexpr auto kMaximumDismissDelay = std::chrono::milliseconds{2000};
inline constexpr auto kMinimumAutoHideDelay = std::chrono::milliseconds{0};
inline constexpr auto kMaximumAutoHideDelay = std::chrono::milliseconds{5000};
inline constexpr std::uint8_t kMinimumOpacityPercent = 0U;
inline constexpr std::uint8_t kMaximumOpacityPercent = 100U;
inline constexpr std::uint8_t kMinimumBlurStrengthPercent = 0U;
inline constexpr std::uint8_t kMaximumBlurStrengthPercent = 100U;
inline constexpr std::int32_t kMinimumCapsuleWidthDip = 8;
inline constexpr std::int32_t kMaximumCapsuleWidthDip = 24;
inline constexpr std::int32_t kMinimumCapsuleHeightDip = 40;
inline constexpr std::int32_t kMaximumCapsuleHeightDip = 160;
inline constexpr std::int32_t kMinimumCapsuleEndRoundingDip = 0;
inline constexpr std::int32_t kMaximumCapsuleEndRoundingDip = 12;
inline constexpr std::int32_t kDefaultCapsuleEndRoundingDip = 5;
inline constexpr std::size_t kMaximumMonitorIdentifierBytes = 255U;
inline constexpr std::size_t kMaximumColorHexBytes = 15U;
inline constexpr std::size_t kMaximumExcludedPrograms = 128U;
inline constexpr std::size_t kMaximumExcludedProgramBytes = 260U;
inline constexpr std::string_view kDefaultDownloadColorHex = "#38bdf8";
inline constexpr std::string_view kDefaultUploadColorHex = "#2dd4bf";
enum class SpeedUnit : std::uint8_t {
    Auto,
    Bytes,
    Bits,
};

enum class LanguageMode : std::uint8_t {
    System,
    English,
    SimplifiedChinese
};
enum class ThemeMode : std::uint8_t {
    System,
    Light,
    Dark
};
enum class DockSide : std::uint8_t {
    Left,
    Right
};

enum class CapsuleRateMapping : std::uint8_t {
    Linear,
    Logarithmic,
};

enum class LogLevel : std::uint8_t {
    Off,
    Error,
    Info,
    Debug,
};

struct RankingConfig {
    std::uint8_t top_n;
    std::chrono::milliseconds window;
    std::vector<std::string> excluded_programs;

    bool operator==(const RankingConfig&) const = default;
};

struct DisplayConfig {
    std::chrono::milliseconds refresh_interval{250};
    SpeedUnit speed_unit{SpeedUnit::Auto};
    bool show_upload{true};
    bool show_download{true};
    // Master switch for the taskbar monitor overlay itself; independent of the per-item flags.
    bool show_taskbar_monitor{true};
    bool show_taskbar_speed{false};
    bool show_taskbar_cpu_usage{false};
    bool show_taskbar_cpu_temp{false};
    bool show_taskbar_cpu_power{false};
    bool show_taskbar_memory_usage{false};
    bool show_taskbar_gpu_usage{false};
    bool show_taskbar_gpu_memory{false};

    bool operator==(const DisplayConfig&) const = default;
};

[[nodiscard]] constexpr bool HasAnyTaskbarMonitorItem(const DisplayConfig& display) noexcept {
    return display.show_taskbar_speed || display.show_taskbar_cpu_usage ||
           display.show_taskbar_cpu_temp || display.show_taskbar_cpu_power ||
           display.show_taskbar_memory_usage || display.show_taskbar_gpu_usage ||
           display.show_taskbar_gpu_memory;
}

// The taskbar overlay is rendered only when its master switch is on and at least one monitored item
// is selected; this is the single authoritative gate for rendering and telemetry sampling.
[[nodiscard]] constexpr bool IsTaskbarMonitorActive(const DisplayConfig& display) noexcept {
    return display.show_taskbar_monitor && HasAnyTaskbarMonitorItem(display);
}

struct InteractionConfig {
    std::chrono::milliseconds hover_delay{350};
    std::chrono::milliseconds dismiss_delay{500};

    bool operator==(const InteractionConfig&) const = default;
};

struct FloatingConfig {
    bool auto_hide_enabled{false};
    std::chrono::milliseconds auto_hide_delay{500};
    std::uint8_t opacity_percent{100};
    std::uint8_t blur_strength_percent{0};
    std::int32_t capsule_width_dip{10};
    std::int32_t capsule_height_dip{64};
    std::int32_t capsule_end_rounding_dip{5};
    CapsuleRateMapping capsule_rate_mapping{CapsuleRateMapping::Logarithmic};
    bool nfm_pinned{false};
    bool show_capsule_border{true};
    bool ignore_hover_when_fullscreen{true};
    bool hide_capsule_when_fullscreen{false};
    std::array<char, kMaximumMonitorIdentifierBytes + 1U> anchor_monitor_id{};
    DockSide anchor_side{DockSide::Right};
    std::int32_t anchor_vertical_offset_dip{0};
    std::array<char, kMaximumColorHexBytes + 1U> download_color_hex{"#38bdf8"};
    std::array<char, kMaximumColorHexBytes + 1U> upload_color_hex{"#2dd4bf"};

    bool operator==(const FloatingConfig&) const = default;
};

[[nodiscard]] inline std::int32_t EffectiveCapsuleEndRoundingDip(
    const FloatingConfig& floating) noexcept {
    const auto max_possible = floating.capsule_width_dip / 2;
    return std::min(floating.capsule_end_rounding_dip, max_possible);
}

struct AppearanceConfig {
    LanguageMode language{LanguageMode::System};
    ThemeMode theme{ThemeMode::System};

    bool operator==(const AppearanceConfig&) const = default;
};

struct StartupConfig {
    bool ui_at_login{false};

    bool operator==(const StartupConfig&) const = default;
};

struct DiagnosticsConfig {
    LogLevel log_level{LogLevel::Info};

    bool operator==(const DiagnosticsConfig&) const = default;
};

struct AppConfig {
    std::uint32_t schema_version{};
    RankingConfig ranking{};
    DisplayConfig display{};
    InteractionConfig interaction{};
    FloatingConfig floating{};
    AppearanceConfig appearance{};
    StartupConfig startup{};
    DiagnosticsConfig diagnostics{};

    bool operator==(const AppConfig&) const = default;
};

[[nodiscard]] AppConfig DefaultAppConfig() noexcept;

} // namespace nfm::config

#endif // NETWORK_FLOW_MONITOR_CONFIG_APP_CONFIG_H
