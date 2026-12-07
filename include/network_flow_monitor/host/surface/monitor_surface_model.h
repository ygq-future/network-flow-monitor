#ifndef NETWORK_FLOW_MONITOR_HOST_SURFACE_MONITOR_SURFACE_MODEL_H
#define NETWORK_FLOW_MONITOR_HOST_SURFACE_MONITOR_SURFACE_MODEL_H

#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/host/bridge/bridge_types.h"
#include "network_flow_monitor/host/coordinator/dock_capsule_coordinator.h"
#include "network_flow_monitor/host/surface/surface_animation.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nfm::host::surface {

enum class SurfaceButtonKind : std::uint8_t {
    None,
    Pin,
    Settings,
};

enum class SurfaceHitTarget : std::uint8_t {
    None,
    Capsule,
    PanelHeader,
    PinButton,
    SettingsButton,
    AppRow,
    PanelBody,
};

enum class SurfaceInteractionAction : std::uint8_t {
    None,
    TogglePin,
    OpenSettings,
};

struct SurfacePresentationOptions {
    bool dark_mode{true};
    bool chinese_locale{false};
    bool reduced_motion{false};
};

struct SurfaceVisibilityState {
    coordinator::PresentationState presentation{coordinator::PresentationState::CapsuleVisible};
    bool pinned{false};
    config::DockSide dock_side{config::DockSide::Right};
    bool auto_hidden{false};
};

struct CapsuleFrame {
    bool visible{true};
    bool connected{false};
    bool warning{false};
    bool show_border{false};
    bool right_dock{true};
    DipRect hit_rect{};
    DipRect visual_rect{};
    float rounding_dip{5.0F};
    float translate_x_dip{0.0F};
    float scale_x{1.0F};
    float scale_y{1.0F};
    float opacity{1.0F};
    float download_fill_percent{0.0F};
    float upload_fill_percent{0.0F};
    RgbaColor download_color{};
    RgbaColor download_light_color{};
    RgbaColor upload_color{};
    RgbaColor upload_light_color{};
};

struct PanelAppRowFrame {
    std::string row_key;
    std::string executable_path;
    std::wstring display_name;
    std::wstring initial_letter;
    std::wstring download_rate_text;
    std::wstring upload_rate_text;
    float y_dip{0.0F};
    float opacity{1.0F};
    float bar_percent{0.0F};
    float download_share_percent{0.0F};
    bool hovered{false};
};

struct PanelFrame {
    bool visible{false};
    bool pinned{false};
    bool connected{false};
    bool warning{false};
    bool warming_up{false};
    bool right_dock{true};
    DipRect rect{};
    DipRect header_rect{};
    DipRect list_rect{};
    DipRect pin_button_rect{};
    DipRect settings_button_rect{};
    float scale_x{1.0F};
    float scale_y{1.0F};
    float opacity{0.0F};
    float border_radius_dip{12.0F};
    SurfaceButtonKind hovered_button{SurfaceButtonKind::None};
    SurfaceButtonKind pressed_button{SurfaceButtonKind::None};
    std::wstring title_text;
    std::wstring empty_or_status_text;
    std::wstring total_download_text;
    std::wstring total_upload_text;
    RgbaColor download_color{};
    RgbaColor upload_color{};
    std::vector<PanelAppRowFrame> rows;
};

struct MonitorSurfaceFrame {
    bool dark_mode{true};
    bool chinese_locale{false};
    float canvas_width_dip{340.0F};
    float canvas_height_dip{80.0F};
    CapsuleFrame capsule;
    PanelFrame panel;
};

class MonitorSurfaceModel {
  public:
    static constexpr float kPanelWidthDip = 340.0F;
    static constexpr float kPanelHeaderHeightDip = 28.0F;
    static constexpr float kPanelPaddingXDip = 12.0F;
    static constexpr float kPanelPaddingTopDip = 6.0F;
    static constexpr float kPanelPaddingBottomDip = 4.0F;
    static constexpr float kPanelListTopGapDip = 2.0F;
    static constexpr float kAppRowHeightDip = 32.0F;
    static constexpr float kEmptyContentHeightDip = 44.0F;
    static constexpr float kMinPanelHeightDip = 80.0F;
    static constexpr float kMaxPanelHeightDip = 520.0F;
    static constexpr float kButtonSizeDip = 22.0F;
    static constexpr float kButtonGapDip = 2.0F;
    static constexpr float kMinCapsuleHitWidthDip = 16.0F;

    MonitorSurfaceModel();

    void set_config(const config::AppConfig& config, SurfacePresentationOptions options);
    void set_surface_state(SurfaceVisibilityState state);
    void on_traffic_tick(const bridge::TrafficTickDto& tick);
    void on_ranking_snapshot(const bridge::RankingSnapshotDto& snapshot);
    void on_collector_status(const bridge::CollectorStatusDto& status);
    void on_session_reset(const bridge::SessionResetDto& reset);

    void set_canvas_width_dip(float width_dip) noexcept;
    bool advance(std::chrono::milliseconds elapsed) noexcept;

    bool on_pointer_move(DipPoint point) noexcept;
    bool on_pointer_leave() noexcept;
    SurfaceHitTarget on_pointer_down(DipPoint point) noexcept;
    SurfaceInteractionAction on_pointer_up(DipPoint point) noexcept;
    void cancel_pointer_press() noexcept;

    [[nodiscard]] SurfaceHitTarget hit_test(DipPoint point) const noexcept;

    [[nodiscard]] int desired_panel_height_dip() const noexcept;
    [[nodiscard]] float current_panel_height_dip() const noexcept {
        return panel_height_dip_.value();
    }
    [[nodiscard]] bool is_panel_mounted() const noexcept {
        return panel_mounted_;
    }
    [[nodiscard]] bool has_active_animations() const noexcept;
    [[nodiscard]] bool is_dirty() const noexcept {
        return dirty_;
    }
    void clear_dirty() noexcept {
        dirty_ = false;
    }

    [[nodiscard]] MonitorSurfaceFrame build_frame(DipSize canvas_size) const;

  private:
    struct AppRowTrack {
        std::string row_key;
        std::string executable_path;
        std::wstring display_name;
        std::wstring initial_letter;
        std::uint64_t download_bytes_per_sec{0};
        std::uint64_t upload_bytes_per_sec{0};
        AnimatedFloat y_dip{0.0F};
        AnimatedFloat opacity{1.0F};
        AnimatedFloat bar_percent{0.0F};
        AnimatedFloat download_share_percent{0.0F};
    };
    struct SurfaceHitLayout {
        DipRect capsule_hit_rect{};
        DipRect panel_rect{};
        DipRect header_rect{};
        DipRect list_rect{};
        DipRect pin_button_rect{};
        DipRect settings_button_rect{};
    };

    [[nodiscard]] SurfaceHitLayout compute_hit_layout(DipSize surface_size) const noexcept;
    [[nodiscard]] bool is_collector_connected() const noexcept;
    [[nodiscard]] bool is_collector_warning() const noexcept;
    [[nodiscard]] float compute_target_panel_height_dip() const noexcept;
    [[nodiscard]] float capsule_scale_x_for(float panel_height) const noexcept;
    [[nodiscard]] float capsule_scale_y_for(float panel_height) const noexcept;
    [[nodiscard]] float panel_left_dip(float canvas_width_dip) const noexcept;
    void sync_panel_geometry_tracks(bool immediate) noexcept;
    void sync_capsule_morph_tracks(bool immediate) noexcept;
    void sync_capsule_fill_tracks(bool immediate) noexcept;
    void sync_panel_rows(bool immediate);
    void reset_rates_on_disconnect() noexcept;

    config::AppConfig config_{};
    SurfacePresentationOptions options_{};
    SurfaceVisibilityState surface_{};

    bridge::TrafficTickDto latest_tick_{};
    std::optional<bridge::RankingSnapshotDto> latest_ranking_;
    std::optional<bridge::CollectorStatusDto> latest_status_;

    double capsule_peak_ceiling_{10.0 * 1024.0 * 1024.0};
    double smoothed_download_{0.0};
    double smoothed_upload_{0.0};
    std::uint64_t last_tick_seq_{0};
    bool has_processed_tick_{false};

    double panel_peak_ceiling_{10.0 * 1024.0 * 1024.0};

    bool panel_mounted_{false};
    bool panel_exiting_{false};
    float panel_exit_remaining_ms_{0.0F};

    AnimatedFloat capsule_download_fill_{0.0F};
    AnimatedFloat capsule_upload_fill_{0.0F};
    AnimatedFloat capsule_translate_x_{0.0F};
    AnimatedFloat capsule_scale_x_{1.0F};
    AnimatedFloat capsule_scale_y_{1.0F};
    AnimatedFloat capsule_opacity_{1.0F};

    AnimatedFloat panel_height_dip_{kMinPanelHeightDip};
    AnimatedFloat panel_scale_x_{0.1F};
    AnimatedFloat panel_scale_y_{0.5F};
    AnimatedFloat panel_opacity_{0.0F};
    AnimatedFloat panel_border_radius_{32.0F};

    std::vector<AppRowTrack> rows_;

    SurfaceButtonKind hovered_button_{SurfaceButtonKind::None};
    SurfaceButtonKind pressed_button_{SurfaceButtonKind::None};
    std::optional<std::size_t> hovered_row_index_;
    float last_canvas_width_dip_{kPanelWidthDip};
    bool dirty_{true};
};

} // namespace nfm::host::surface

#endif // NETWORK_FLOW_MONITOR_HOST_SURFACE_MONITOR_SURFACE_MODEL_H
