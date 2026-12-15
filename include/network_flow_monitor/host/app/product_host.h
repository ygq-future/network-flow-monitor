#ifndef NETWORK_FLOW_MONITOR_HOST_APP_PRODUCT_HOST_H
#define NETWORK_FLOW_MONITOR_HOST_APP_PRODUCT_HOST_H

#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/config/config_store.h"
#include "network_flow_monitor/host/coordinator/dock_capsule_coordinator.h"
#include "network_flow_monitor/host/history/traffic_history_store.h"
#include "network_flow_monitor/host/host_types.h"
#include "network_flow_monitor/host/lifecycle/data_liveness_monitor.h"
#include "network_flow_monitor/host/lifecycle/in_process_collector.h"
#include "network_flow_monitor/host/platform/app_updater.h"
#include "network_flow_monitor/host/platform/rotating_file_logger.h"
#include "network_flow_monitor/host/platform/startup_registration.h"
#include "network_flow_monitor/host/platform/system_telemetry_sampler.h"
#include "network_flow_monitor/host/platform/taskbar_speed_window.h"
#include "network_flow_monitor/host/platform/win32_window.h"
#include "network_flow_monitor/host/surface/native_monitor_surface.h"
#include "network_flow_monitor/host/surface/native_settings_window.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace nfm::host::app {

struct SettingsWindowBoundsPx {
    int x_px{0};
    int y_px{0};
    int width_px{0};
    int height_px{0};
};

struct SettingsWindowSizeRequest {
    int width_dip{520};
    double height_dip{380.0};
    double effective_scale{1.0};
    surface::MonitorArea work_area{};
    bool has_work_area{false};
    std::optional<surface::ScreenPoint> anchor_origin_px;
};

[[nodiscard]] SettingsWindowBoundsPx compute_settings_window_bounds(
    const SettingsWindowSizeRequest& request) noexcept;

struct ProductHostOptions {
    std::filesystem::path config_file_path;
    std::filesystem::path traffic_history_file_path;
    std::filesystem::path log_directory_path;
    platform::StartupRegistrationOptions startup_options;
    collector::EtwApi* custom_etw_api{nullptr};
    bool enable_uac_elevation{true};
    bool auto_start_collector{true};
};

class ProductHost : public platform::IWindowEventListener {
  public:
    explicit ProductHost(ProductHostOptions options = {});
    ~ProductHost() override;

    ProductHost(const ProductHost&) = delete;
    ProductHost& operator=(const ProductHost&) = delete;
    ProductHost(ProductHost&&) = delete;
    ProductHost& operator=(ProductHost&&) = delete;

    bool initialize();
    [[nodiscard]] int run() const;
    void shutdown();

    // IWindowEventListener
    void on_window_created(HWND hwnd) override;
    void on_window_size_changed(int width_px, int height_px) override;
    void on_window_position_changed() override;
    void on_window_dpi_changed(std::uint32_t new_dpi, const RECT* suggested_rect) override;
    void on_window_close_requested() override;
    void on_window_destroyed() override;
    void on_display_change() override;
    void on_taskbar_created() override;
    void on_tray_show_monitor() override;
    void on_tray_settings() override;
    void on_tray_retry_collector() override;
    void on_tray_exit() override;
    void on_tray_context_menu(int screen_x, int screen_y) override;

    void on_context_menu_show_monitor() override;
    void on_context_menu_toggle_pin() override;
    void on_context_menu_toggle_taskbar_monitor() override;
    void on_context_menu_settings() override;
    void on_context_menu_traffic_history() override;
    void on_context_menu_retry_collector() override;
    void on_context_menu_exit() override;
    void on_context_menu_opened() override;
    void on_context_menu_closed(bool cursor_inside) override;
    void on_surface_pointer_enter() override;
    void on_surface_pointer_leave() override;
    void on_surface_pointer_down(surface::ScreenPoint point) override;
    void on_surface_pointer_move(surface::ScreenPoint point) override;
    void on_surface_pointer_up(surface::ScreenPoint point) override;
    void on_surface_pointer_cancel() override;
    void on_surface_clock_tick(std::chrono::milliseconds elapsed) override;
    void on_surface_right_click(surface::ScreenPoint point) override;
    void on_surface_outside_click() override;

    void open_settings(std::string_view route = "general");
    void close_settings();
    void apply_updated_config(const config::AppConfig& next_config);
    void on_browse_excluded_program();

    [[nodiscard]] std::shared_ptr<lifecycle::InProcessCollector> collector() const noexcept {
        return collector_;
    }
    [[nodiscard]] coordinator::DockCapsuleCoordinator* coordinator() const noexcept {
        return coordinator_.get();
    }
    [[nodiscard]] history::TrafficHistoryStore* history_store() const noexcept {
        return traffic_history_store_.get();
    }
    [[nodiscard]] surface::NativeSettingsWindow* settings_surface() const noexcept {
        return native_settings_.get();
    }
    [[nodiscard]] SurfaceKind last_published_surface() const noexcept {
        return last_published_surface_;
    }
    [[nodiscard]] bool is_settings_visible() const noexcept {
        return settings_surface_visible_;
    }
    [[nodiscard]] const std::string& settings_active_route() const noexcept {
        return settings_active_route_;
    }
    [[nodiscard]] int settings_height_dip() const noexcept {
        return settings_height_dip_;
    }
    [[nodiscard]] bool is_collector_warning() const noexcept;
    [[nodiscard]] std::optional<SettingsWindowBoundsPx> current_settings_window_bounds_px()
        const noexcept;
    [[nodiscard]] platform::ContextMenuOptions build_context_menu_options(
        surface::ScreenPoint screen_point,
        LANGID system_ui_language = GetUserDefaultUILanguage()) const;

  private:
    void apply_coordinator_state();
    void ensure_window_presentation();
    void publish_surface_state();
    void sync_native_surface_config();
    void sync_native_surface_height();
    void sync_adaptive_clock() noexcept;
    void evaluate_data_liveness();
    void ensure_settings_window();
    void on_resize_settings_window(int height_dip);
    void sync_settings_window_bounds(bool center_in_work_area);
    void apply_settings_window_chrome();
    void apply_taskbar_monitor_config();
    void apply_collector_status(const CollectorStatus& status);
    [[nodiscard]] double settings_effective_scale() const noexcept;
    [[nodiscard]] std::optional<surface::MonitorArea> settings_target_work_area() const;
    [[nodiscard]] bool resolve_dark_mode() const noexcept;
    [[nodiscard]] std::optional<surface::ClientPointPx> screen_to_client_px(
        surface::ScreenPoint point) const noexcept;
    void write_diagnostic_log(config::LogLevel level, std::string_view message) const noexcept;

    ProductHostOptions options_;
    std::unique_ptr<platform::Win32Window> window_;
    std::unique_ptr<coordinator::DockCapsuleCoordinator> coordinator_;
    std::unique_ptr<surface::NativeMonitorSurface> native_surface_;

    std::unique_ptr<platform::Win32Window> settings_window_;
    std::unique_ptr<platform::IWindowEventListener> settings_listener_;
    std::unique_ptr<surface::NativeSettingsWindow> native_settings_;

    std::shared_ptr<lifecycle::InProcessCollector> collector_;
    std::unique_ptr<platform::AppUpdater> app_updater_;
    std::unique_ptr<history::TrafficHistoryStore> traffic_history_store_;
    std::unique_ptr<platform::TaskbarSpeedWindow> taskbar_speed_window_;
    std::unique_ptr<platform::SystemTelemetrySampler> telemetry_sampler_;

    config::AppConfig current_config_;
    std::optional<RankingSnapshot> latest_ranking_snapshot_;
    std::optional<CollectorStatus> latest_collector_status_;

    bool is_initialized_{false};
    bool is_shutting_down_{false};
    bool settings_surface_visible_{false};
    std::string settings_active_route_{"general"};
    int settings_height_dip_{360};
    surface::AnimatedFloat settings_height_anim_{360.0F};

    SurfaceKind last_published_surface_{SurfaceKind::Capsule};
    coordinator::PresentationState last_applied_presentation_state_{
        coordinator::PresentationState::CapsuleVisible};
    std::chrono::milliseconds collapse_bounds_remaining_{0};
    std::chrono::milliseconds panel_shrink_bounds_remaining_{0};
    std::chrono::milliseconds fullscreen_poll_elapsed_{0};
    std::chrono::milliseconds watchdog_elapsed_{0};
    std::chrono::milliseconds history_persist_elapsed_{0};
    std::chrono::milliseconds presentation_repair_log_cooldown_{0};
    surface::WindowGeometry applied_window_geometry_{};
    bool has_applied_window_geometry_{false};

    mutable platform::RotatingFileLogger logger_;
    std::string last_logged_collector_error_;
    std::uint64_t last_logged_dropped_packets_{0};
    std::atomic<std::uint64_t> frames_received_{0};
    std::atomic<std::uint64_t> ranking_frames_received_{0};
    lifecycle::DataLivenessMonitor liveness_monitor_;
};

} // namespace nfm::host::app

#endif // NETWORK_FLOW_MONITOR_HOST_APP_PRODUCT_HOST_H
