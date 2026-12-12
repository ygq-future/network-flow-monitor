#ifndef NETWORK_FLOW_MONITOR_HOST_APP_PRODUCT_HOST_H
#define NETWORK_FLOW_MONITOR_HOST_APP_PRODUCT_HOST_H

#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/config/config_store.h"
#include "network_flow_monitor/host/bridge/bridge_dispatcher.h"
#include "network_flow_monitor/host/bridge/native_bridge.h"
#include "network_flow_monitor/host/coordinator/dock_capsule_coordinator.h"
#include "network_flow_monitor/host/history/traffic_history_store.h"
#include "network_flow_monitor/host/lifecycle/collector_companion.h"
#include "network_flow_monitor/host/lifecycle/data_liveness_monitor.h"
#include "network_flow_monitor/host/platform/app_updater.h"
#include "network_flow_monitor/host/platform/rotating_file_logger.h"
#include "network_flow_monitor/host/platform/startup_registration.h"
#include "network_flow_monitor/host/platform/system_telemetry_sampler.h"
#include "network_flow_monitor/host/platform/taskbar_speed_window.h"
#include "network_flow_monitor/host/platform/win32_window.h"
#include "network_flow_monitor/host/surface/native_monitor_surface.h"
#include "network_flow_monitor/host/surface/settings_loading_surface.h"
#include "network_flow_monitor/host/webview/webview_controller.h"

#include <array>
#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace nfm::host::app {

struct SettingsWindowBoundsPx {
    int x_px{0};
    int y_px{0};
    int width_px{0};
    int height_px{0};
};

struct SettingsWindowSizeRequest {
    int width_dip{520};
    double height_dip{260.0};
    double effective_scale{1.0};
    surface::MonitorArea work_area{};
    bool has_work_area{false};
    std::optional<surface::ScreenPoint> anchor_origin_px;
};

[[nodiscard]] SettingsWindowBoundsPx compute_settings_window_bounds(
    const SettingsWindowSizeRequest& request) noexcept;

struct ProductHostOptions {
    std::filesystem::path static_assets_dir;
    std::filesystem::path collector_executable_path;
    std::filesystem::path config_file_path;
    std::filesystem::path traffic_history_file_path;
    std::filesystem::path log_directory_path;
    platform::StartupRegistrationOptions startup_options;
    bool enable_dev_tools{false};
    std::wstring dev_server_url; // Optional: e.g. L"http://localhost:5173"
    std::function<std::shared_ptr<webview::IWebViewController>()> settings_webview_factory;
};

// NOLINTNEXTLINE(misc-multiple-inheritance)
class ProductHost : public platform::IWindowEventListener,
                    public bridge::IBridgeCommandHandler,
                    public std::enable_shared_from_this<ProductHost> {
  public:
    explicit ProductHost(ProductHostOptions options = {});
    ~ProductHost() override;

    ProductHost(const ProductHost&) = delete;
    ProductHost& operator=(const ProductHost&) = delete;
    ProductHost(ProductHost&&) = delete;
    ProductHost& operator=(ProductHost&&) = delete;

    bool initialize();
    int run();
    void shutdown();

    // IWindowEventListener implementation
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
    void on_show_monitor() override;
    void on_hide_monitor() override;
    void on_set_pin(bool pinned) override;
    void on_open_settings(std::string_view route) override;
    void on_set_settings_route(std::string_view route) override;
    void on_request_config() override;
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
    void on_update_setting(std::string_view key, std::string_view value_json) override;
    void on_retry_collector() override;
    void on_restart_collector() override;
    void on_minimize_window() override;
    void on_toggle_maximize() override;
    void on_start_window_drag() override;
    void on_exit_app() override;
    void on_set_theme(std::string_view theme) override;
    void on_set_locale(std::string_view locale) override;
    void on_open_context_menu(int screen_x, int screen_y) override;
    void on_resize_panel(int height_dip);
    void on_resize_settings_window(int height_dip) override;
    void on_open_log_directory() override;
    void on_check_for_update() override;
    void on_download_and_apply_update() override;
    void on_request_connected_applications() override;
    void on_browse_excluded_program() override;
    void on_request_traffic_history() override;
    [[nodiscard]] std::shared_ptr<lifecycle::CollectorCompanion> collector() const noexcept {
        return collector_companion_;
    }
    [[nodiscard]] coordinator::DockCapsuleCoordinator* coordinator() const noexcept {
        return coordinator_.get();
    }
    [[nodiscard]] history::TrafficHistoryStore* history_store() const noexcept {
        return traffic_history_store_.get();
    }
    [[nodiscard]] bridge::SurfaceKind last_published_surface() const noexcept {
        return last_published_surface_;
    }
    [[nodiscard]] bool has_settings_webview() const noexcept {
        return settings_webview_ != nullptr;
    }
    [[nodiscard]] bool is_settings_loading() const noexcept {
        return settings_surface_visible_ && !settings_webview_loaded_;
    }
    [[nodiscard]] std::chrono::milliseconds settings_reclaim_remaining() const noexcept {
        return settings_reclaim_remaining_;
    }
    [[nodiscard]] const std::string& settings_active_route() const noexcept {
        return settings_active_route_;
    }
    [[nodiscard]] int settings_height_dip() const noexcept {
        return settings_height_dip_;
    }
    [[nodiscard]] bool is_settings_height_animating() const noexcept {
        return settings_height_anim_.is_active();
    }
    [[nodiscard]] bool is_collector_warning() const noexcept;
    [[nodiscard]] std::optional<SettingsWindowBoundsPx> current_settings_window_bounds_px()
        const noexcept;
    static constexpr std::chrono::milliseconds kSettingsWebViewReclaimGracePeriod{60'000};
    [[nodiscard]] platform::ContextMenuOptions build_context_menu_options(
        surface::ScreenPoint screen_point,
        LANGID system_ui_language = GetUserDefaultUILanguage()) const;

  private:
    void apply_coordinator_state();
    void ensure_window_presentation();
    void publish_surface_state();
    void sync_native_surface_config();
    void sync_native_surface_height();
    void push_traffic_history_to_settings(bool force);
    void warm_executable_icons();
    void evaluate_data_liveness();
    void ensure_settings_window();
    void create_settings_webview();
    void close_settings_window();
    void reclaim_settings_webview();
    void release_settings_webview() noexcept;
    void recover_settings_webview_from_stall(bool ready);
    [[nodiscard]] double settings_effective_scale() const noexcept;
    [[nodiscard]] std::optional<surface::MonitorArea> settings_target_work_area() const;
    void sync_settings_window_bounds(bool center_in_work_area);
    void apply_settings_window_chrome();
    void sync_settings_loading_options() noexcept;
    void apply_taskbar_monitor_config();
    void broadcast_to_all_bridges(const std::function<void(bridge::INativeBridge&)>& fn);
    void apply_collector_status(const bridge::CollectorStatusDto& status);
    [[nodiscard]] bool resolve_dark_mode() const noexcept;
    [[nodiscard]] std::optional<surface::ClientPointPx> screen_to_client_px(
        surface::ScreenPoint point) const noexcept;
    [[nodiscard]] std::filesystem::path log_directory_path() const;
    void write_diagnostic_log(config::LogLevel level, std::string_view message) const noexcept;

    ProductHostOptions options_;
    std::unique_ptr<platform::Win32Window> window_;
    std::unique_ptr<coordinator::DockCapsuleCoordinator> coordinator_;
    std::unique_ptr<surface::NativeMonitorSurface> native_surface_;

    std::unique_ptr<platform::Win32Window> settings_window_;
    std::unique_ptr<platform::IWindowEventListener> settings_listener_;
    surface::SettingsLoadingSurface settings_loading_surface_;
    std::shared_ptr<webview::IWebViewController> settings_webview_;
    std::shared_ptr<bridge::NativeBridge> settings_bridge_;
    std::shared_ptr<bridge::BridgeDispatcher> bridge_dispatcher_;
    std::shared_ptr<lifecycle::CollectorCompanion> collector_companion_;
    std::unique_ptr<platform::AppUpdater> app_updater_;
    std::unique_ptr<history::TrafficHistoryStore> traffic_history_store_;
    std::unique_ptr<platform::TaskbarSpeedWindow> taskbar_speed_window_;
    std::unique_ptr<platform::SystemTelemetrySampler> telemetry_sampler_;
    config::AppConfig current_config_;
    std::optional<bridge::RankingSnapshotDto> latest_ranking_snapshot_;
    std::optional<bridge::CollectorStatusDto> latest_collector_status_;
    bool is_initialized_{false};
    bool is_shutting_down_{false};
    bool settings_surface_visible_{false};
    bool settings_webview_loaded_{false};
    std::string settings_active_route_{"general"};
    int settings_height_dip_{260};
    surface::AnimatedFloat settings_height_anim_{260.0F};
    std::array<int, 4> settings_route_heights_dip_{};
    bridge::SurfaceKind last_published_surface_{bridge::SurfaceKind::Capsule};
    coordinator::PresentationState last_applied_presentation_state_{
        coordinator::PresentationState::CapsuleVisible};
    std::chrono::milliseconds collapse_bounds_remaining_{0};
    std::chrono::milliseconds panel_shrink_bounds_remaining_{0};
    std::chrono::milliseconds settings_reclaim_remaining_{0};
    std::chrono::milliseconds settings_loading_elapsed_{0};
    std::uint32_t settings_loading_recovery_attempts_{0};
    bool settings_loading_failed_{false};
    std::chrono::milliseconds watchdog_elapsed_{0};
    std::chrono::milliseconds history_persist_elapsed_{0};
    std::chrono::milliseconds history_push_cooldown_{0};
    std::thread icon_warmup_thread_;
    std::atomic<bool> icon_warmup_stop_{false};
    std::chrono::milliseconds presentation_repair_log_cooldown_{0};
    std::chrono::milliseconds ui_stall_log_cooldown_{0};
    std::string last_presentation_repair_reason_;
    surface::WindowGeometry applied_window_geometry_{};
    bool has_applied_window_geometry_{false};
    mutable platform::RotatingFileLogger logger_;
    std::string last_logged_collector_error_;
    std::uint64_t last_logged_dropped_packets_{0};
    // Traffic-pipeline liveness: frames accepted from the collector.
    std::atomic<std::uint64_t> frames_received_{0};
    // Ranking snapshots are a separate 1 Hz stream; ticks staying alive must not hide a ranking
    // stall that freezes the monitor panel and taskbar rates.
    std::atomic<std::uint64_t> ranking_frames_received_{0};
    lifecycle::DataLivenessMonitor liveness_monitor_;
};
} // namespace nfm::host::app

#endif // NETWORK_FLOW_MONITOR_HOST_APP_PRODUCT_HOST_H
