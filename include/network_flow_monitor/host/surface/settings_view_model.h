#ifndef NETWORK_FLOW_MONITOR_HOST_SURFACE_SETTINGS_VIEW_MODEL_H
#define NETWORK_FLOW_MONITOR_HOST_SURFACE_SETTINGS_VIEW_MODEL_H

#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/host/host_types.h"
#include "network_flow_monitor/host/surface/surface_animation.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nfm::host::surface {

enum class SettingsTab : std::uint8_t {
    General = 0U,
    Capsule = 1U,
    Taskbar = 2U,
    History = 3U,
};

enum class HistoryGranularity : std::uint8_t {
    Day = 0U,
    Week = 1U,
    Month = 2U,
    Quarter = 3U,
    Year = 4U,
};

enum class HistoryScaleMode : std::uint8_t {
    Logarithmic = 0U,
    Linear = 1U,
};

enum class HistorySortField : std::uint8_t {
    Name = 0U,
    Download = 1U,
    Upload = 2U,
    Total = 3U,
};

enum class HistorySortDirection : std::uint8_t {
    Desc = 0U,
    Asc = 1U,
};

enum class HistoryRootDimension : std::uint8_t {
    Time = 0U,
    App = 1U,
};

struct HistoryDrillNode {
    bool is_period{true};
    std::string key;
    std::string label;
    HistoryGranularity granularity{HistoryGranularity::Day};
    std::string executable_path;
};

struct HistoryTableRow {
    bool is_period{true};
    bool can_drill_down{true};
    std::string id;
    std::string primary_label;
    std::string secondary_label;
    std::string executable_path;
    std::string executable_name;
    std::uint64_t download_bytes{0U};
    std::uint64_t upload_bytes{0U};
    std::uint64_t total_bytes{0U};
    std::uint32_t badge_count{0U};
    float fill_percent{0.0F};
    float download_share_percent{0.0F};
};

struct HistoryViewResult {
    bool showing_periods{true};
    std::vector<HistoryTableRow> rows;
    std::uint64_t total_download_bytes{0U};
    std::uint64_t total_upload_bytes{0U};
    std::uint64_t total_bytes{0U};
};

struct CapsuleColorPreset {
    std::string_view id;
    std::string_view download_hex;
    std::string_view upload_hex;
};

struct HsvColor {
    float h{0.0F}; // [0, 360)
    float s{0.0F}; // [0, 1]
    float v{1.0F}; // [0, 1]
};

struct PeriodKeyLabel {
    std::string key;
    std::string label;
};

inline constexpr std::array<CapsuleColorPreset, 5> kCapsuleColorPresets{{
    {.id = "fresh-breeze", .download_hex = "#38bdf8", .upload_hex = "#2dd4bf"},
    {.id = "mint-lime", .download_hex = "#10b981", .upload_hex = "#84cc16"},
    {.id = "azure-violet", .download_hex = "#60a5fa", .upload_hex = "#a78bfa"},
    {.id = "coral-amber", .download_hex = "#fb7185", .upload_hex = "#fbbf24"},
    {.id = "mono-frost", .download_hex = "#e4e4e7", .upload_hex = "#71717a"},
}};

inline constexpr std::array<std::string_view, 12> kQuickColorSwatches{{
    "#38bdf8",
    "#2dd4bf",
    "#10b981",
    "#84cc16",
    "#60a5fa",
    "#818cf8",
    "#a78bfa",
    "#e879f9",
    "#f472b6",
    "#fb7185",
    "#fb923c",
    "#facc15",
}};

[[nodiscard]] SettingsTab normalize_settings_tab(std::string_view route) noexcept;
[[nodiscard]] std::string_view settings_tab_to_route(SettingsTab tab) noexcept;

[[nodiscard]] HsvColor hex_to_hsv(std::string_view hex) noexcept;
[[nodiscard]] std::string hsv_to_hex(HsvColor hsv);
[[nodiscard]] std::optional<std::string> normalize_hex_color(std::string_view raw);

struct HistoryBarInput {
    std::uint64_t value_bytes{0U};
    std::uint64_t max_bytes{0U};
    HistoryScaleMode mode{HistoryScaleMode::Logarithmic};
};

[[nodiscard]] std::wstring format_bytes_label(std::uint64_t bytes);
[[nodiscard]] PeriodKeyLabel period_key_and_label(std::string_view ymd,
                                                  HistoryGranularity granularity);
[[nodiscard]] float calculate_history_bar_fill_percent(HistoryBarInput input) noexcept;
[[nodiscard]] std::wstring utf8_to_wide(std::string_view utf8);
[[nodiscard]] std::string wide_to_utf8(std::wstring_view wide);

// Bilingual localized string lookup matching the original en-US / zh-CN Settings Center exactly.
[[nodiscard]] std::wstring_view settings_text(bool zh, std::string_view key) noexcept;

class SettingsViewModel {
  public:
    SettingsViewModel();

    void set_config(const config::AppConfig& config);
    void set_presentation(SurfacePresentationOptions options) noexcept;
    void set_connected_apps(std::vector<ConnectedApp> apps);
    void set_history(TrafficHistory history);
    void set_update_status(UpdateStatus status);
    void set_error_banner(std::string message);

    void set_tab(SettingsTab tab, bool animate = true) noexcept;
    [[nodiscard]] SettingsTab active_tab() const noexcept {
        return active_tab_;
    }

    // Exclusion panel state
    void set_exclusion_panel_open(bool open) noexcept;
    [[nodiscard]] bool is_exclusion_panel_open() const noexcept {
        return exclusion_panel_open_;
    }
    void set_exclusion_input(std::string text);
    [[nodiscard]] const std::string& exclusion_input() const noexcept {
        return exclusion_input_;
    }
    void toggle_connected_app_selection(std::string_view app_id);
    [[nodiscard]] const std::string& selected_connected_app_id() const noexcept {
        return selected_connected_app_id_;
    }
    [[nodiscard]] std::string pending_exclusion_target() const;
    [[nodiscard]] std::vector<ConnectedApp> filtered_connected_apps() const;
    [[nodiscard]] std::vector<std::string> add_excluded_program(std::string_view raw_target);
    [[nodiscard]] std::vector<std::string> remove_excluded_program(std::string_view target) const;

    // History state
    void set_history_root_dimension(HistoryRootDimension dim);
    void set_history_granularity(HistoryGranularity granularity);
    void set_history_scale_mode(HistoryScaleMode mode);
    void set_history_search(std::string query);
    void toggle_history_sort(HistorySortField field);
    void drill_down_row(const HistoryTableRow& row);
    void pop_breadcrumb_to(int index); // -1 = root

    [[nodiscard]] HistoryRootDimension history_root_dimension() const noexcept {
        return history_root_dim_;
    }
    [[nodiscard]] HistoryGranularity history_granularity() const noexcept {
        return history_granularity_;
    }
    [[nodiscard]] HistoryScaleMode history_scale_mode() const noexcept {
        return history_scale_mode_;
    }
    [[nodiscard]] HistorySortField history_sort_field() const noexcept {
        return history_sort_field_;
    }
    [[nodiscard]] HistorySortDirection history_sort_direction() const noexcept {
        return history_sort_dir_;
    }
    [[nodiscard]] const std::string& history_search() const noexcept {
        return history_search_;
    }
    [[nodiscard]] const std::vector<HistoryDrillNode>& drill_stack() const noexcept {
        return drill_stack_;
    }
    [[nodiscard]] const HistoryViewResult& history_view() const noexcept {
        return cached_history_view_;
    }
    [[nodiscard]] bool has_any_history_days() const noexcept {
        return !history_.days.empty();
    }

    // Accessors
    [[nodiscard]] const config::AppConfig& config() const noexcept {
        return config_;
    }
    [[nodiscard]] bool dark_mode() const noexcept {
        return dark_mode_;
    }
    [[nodiscard]] bool chinese_locale() const noexcept {
        return chinese_locale_;
    }
    [[nodiscard]] bool reduced_motion() const noexcept {
        return reduced_motion_;
    }
    [[nodiscard]] const UpdateStatus& update_status() const noexcept {
        return update_status_;
    }
    [[nodiscard]] const std::string& error_banner() const noexcept {
        return error_banner_;
    }

    // Animations
    bool advance_animations(float delta_ms) noexcept;
    [[nodiscard]] bool has_active_animations() const noexcept;
    [[nodiscard]] float tab_enter_opacity() const noexcept {
        return tab_enter_opacity_.value();
    }
    [[nodiscard]] float spinner_angle_deg() const noexcept {
        return spinner_angle_deg_;
    }

    // Toggle thumb progress [0..1] indexed by toggle id (0..12)
    static constexpr std::size_t kToggleCount = 13U;
    [[nodiscard]] float toggle_progress(std::size_t index) const noexcept;
    void sync_toggle_targets(bool immediate) noexcept;

  private:
    void rebuild_history_view();
    void apply_default_history_sort() noexcept;
    [[nodiscard]] bool is_showing_periods() const noexcept;

    config::AppConfig config_{config::DefaultAppConfig()};
    bool dark_mode_{true};
    bool chinese_locale_{false};
    bool reduced_motion_{false};

    SettingsTab active_tab_{SettingsTab::General};
    std::string error_banner_;
    UpdateStatus update_status_{};

    bool exclusion_panel_open_{false};
    std::string exclusion_input_;
    std::string selected_connected_app_id_;
    std::vector<ConnectedApp> connected_apps_;

    TrafficHistory history_{};
    HistoryRootDimension history_root_dim_{HistoryRootDimension::Time};
    HistoryGranularity history_granularity_{HistoryGranularity::Day};
    HistoryScaleMode history_scale_mode_{HistoryScaleMode::Logarithmic};
    HistorySortField history_sort_field_{HistorySortField::Name};
    HistorySortDirection history_sort_dir_{HistorySortDirection::Desc};
    std::string history_search_;
    std::vector<HistoryDrillNode> drill_stack_;
    HistoryViewResult cached_history_view_{};

    AnimatedFloat tab_enter_opacity_{1.0F};
    std::array<AnimatedFloat, kToggleCount> toggle_anims_{};
    float spinner_angle_deg_{0.0F};
};

} // namespace nfm::host::surface

#endif // NETWORK_FLOW_MONITOR_HOST_SURFACE_SETTINGS_VIEW_MODEL_H
