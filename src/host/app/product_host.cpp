#include "network_flow_monitor/host/app/product_host.h"

#include "network_flow_monitor/build/dependencies.h"
#include "network_flow_monitor/config/config_paths.h"
#include "network_flow_monitor/config/config_validation.h"
#include "network_flow_monitor/host/platform/webview2_environment.h"

#include <cmath>
#include <optional>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <utility>
#include <yyjson.h>
namespace nfm::host::app {

namespace {
constexpr int kSettingsSurfaceMinHeightDip = 140;
constexpr int kSettingsSurfaceMaxHeightDip = 680;
constexpr float kSettingsHeightTransitionMs = 200.0F;
constexpr int kSettingsFallbackOriginPx = 120;
constexpr int kSettingsSurfaceWidthDip = 520;
constexpr std::chrono::milliseconds kPanelCollapseBoundsDelay{280};
constexpr std::chrono::milliseconds kPanelShrinkBoundsDelay{240};
constexpr std::chrono::milliseconds kTrafficHistoryAutoSaveInterval{30'000};
constexpr std::chrono::milliseconds kPresentationRepairLogCooldown{30'000};
constexpr std::chrono::milliseconds kUiStallLogThreshold{750};
constexpr std::chrono::milliseconds kUiStallLogCooldown{5'000};
constexpr std::chrono::milliseconds kHistoryPushInterval{30'000};
// A ready controller has already created the browser process, so its local bundle should commit in
// well under a second. Creation itself can legitimately take much longer on a cold boot, so it gets
// a wider bound before the watchdog rebuilds the controller.
constexpr std::chrono::milliseconds kSettingsNavigationStallTimeout{10'000};
constexpr std::chrono::milliseconds kSettingsCreationStallTimeout{60'000};
constexpr std::uint32_t kMaxSettingsLoadingRecoveries{2};

[[nodiscard]] bool system_prefers_reduced_motion() noexcept {
    BOOL animations_enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0U, &animations_enabled, 0U) != FALSE) {
        return animations_enabled == FALSE;
    }
    return false;
}
enum class SettingsRouteKind : std::uint8_t {
    General = 0U,
    Capsule = 1U,
    Taskbar = 2U,
    History = 3U,
};

[[nodiscard]] constexpr SettingsRouteKind parse_settings_route(std::string_view route) noexcept {
    if (route == "capsule" || route == "monitor") {
        return SettingsRouteKind::Capsule;
    }
    if (route == "taskbar") {
        return SettingsRouteKind::Taskbar;
    }
    if (route == "history") {
        return SettingsRouteKind::History;
    }
    return SettingsRouteKind::General;
}

[[nodiscard]] constexpr std::string_view to_route_string(SettingsRouteKind kind) noexcept {
    switch (kind) {
    case SettingsRouteKind::Capsule:
        return "capsule";
    case SettingsRouteKind::Taskbar:
        return "taskbar";
    case SettingsRouteKind::History:
        return "history";
    case SettingsRouteKind::General:
    default:
        return "general";
    }
}
} // namespace

SettingsWindowBoundsPx compute_settings_window_bounds(
    const SettingsWindowSizeRequest& request) noexcept {
    const double scale = (std::isfinite(request.effective_scale) && request.effective_scale > 0.0)
                             ? request.effective_scale
                             : 1.0;
    int width_px =
        std::max(1, static_cast<int>(std::lround(static_cast<double>(request.width_dip) * scale)));
    int height_px =
        std::max(1, static_cast<int>(std::lround(static_cast<double>(request.height_dip) * scale)));

    int x_px = request.anchor_origin_px.has_value() ? request.anchor_origin_px->x_px
                                                    : kSettingsFallbackOriginPx;
    int y_px = request.anchor_origin_px.has_value() ? request.anchor_origin_px->y_px
                                                    : kSettingsFallbackOriginPx;

    if (request.has_work_area && request.work_area.work_width_px() > 0 &&
        request.work_area.work_height_px() > 0) {
        width_px = std::min(width_px, request.work_area.work_width_px());
        height_px = std::min(height_px, request.work_area.work_height_px());
        if (request.anchor_origin_px.has_value()) {
            const int max_x = request.work_area.work_right_px - width_px;
            const int max_y = request.work_area.work_bottom_px - height_px;
            x_px =
                std::clamp(request.anchor_origin_px->x_px, request.work_area.work_left_px, max_x);
            y_px = std::clamp(request.anchor_origin_px->y_px, request.work_area.work_top_px, max_y);
        } else {
            x_px = request.work_area.work_left_px +
                   ((request.work_area.work_width_px() - width_px) / 2);
            y_px = request.work_area.work_top_px +
                   ((request.work_area.work_height_px() - height_px) / 2);
        }
    }

    return SettingsWindowBoundsPx{
        .x_px = x_px,
        .y_px = y_px,
        .width_px = width_px,
        .height_px = height_px,
    };
}

ProductHost::ProductHost(ProductHostOptions options) : options_(std::move(options)) {
    const std::filesystem::path exe_path = platform::StartupRegistration::current_executable_path();
    const std::filesystem::path exe_dir = exe_path.parent_path();

    if (options_.static_assets_dir.empty() ||
        !std::filesystem::exists(options_.static_assets_dir / "index.html")) {
        const std::array<std::filesystem::path, 5> candidates = {
            exe_dir / "ui",
            exe_dir / "apps" / "nfm-ui" / "dist",
            exe_dir.parent_path() / "apps" / "nfm-ui" / "dist",
            exe_dir.parent_path().parent_path() / "apps" / "nfm-ui" / "dist",
            std::filesystem::current_path() / "ui",
        };
        for (const auto& candidate : candidates) {
            if (std::filesystem::exists(candidate / "index.html")) {
                options_.static_assets_dir = candidate;
                break;
            }
        }
    }
    if (options_.collector_executable_path.empty() ||
        !std::filesystem::exists(options_.collector_executable_path)) {
        const std::array<std::filesystem::path, 4> candidates = {
            exe_dir / "nfm-collector.exe",
            exe_dir.parent_path() / "nfm-collector.exe",
            std::filesystem::current_path() / "nfm-collector.exe",
            std::filesystem::current_path() / "build" / "windows-x64-debug" / "nfm-collector.exe",
        };
        for (const auto& candidate : candidates) {
            if (std::filesystem::exists(candidate)) {
                options_.collector_executable_path = candidate;
                break;
            }
        }
    }
    if (options_.config_file_path.empty()) {
        options_.config_file_path = config::PortableConfigPath(exe_path);
        const auto legacy_config_path = config::LegacyRootConfigPath(exe_path);
        const DWORD target_attrs = GetFileAttributesW(options_.config_file_path.c_str());
        const DWORD legacy_attrs = GetFileAttributesW(legacy_config_path.c_str());
        if (target_attrs == INVALID_FILE_ATTRIBUTES && legacy_attrs != INVALID_FILE_ATTRIBUTES &&
            (legacy_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
            static_cast<void>(SHCreateDirectoryExW(
                nullptr, options_.config_file_path.parent_path().c_str(), nullptr));
            static_cast<void>(MoveFileExW(legacy_config_path.c_str(),
                                          options_.config_file_path.c_str(),
                                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        }
    }
    if (options_.traffic_history_file_path.empty()) {
        if (!options_.config_file_path.empty() &&
            !options_.config_file_path.parent_path().empty()) {
            options_.traffic_history_file_path =
                options_.config_file_path.parent_path() / L"traffic_history.json";
        } else {
            options_.traffic_history_file_path = config::PortableTrafficHistoryPath(exe_path);
        }
    }
    traffic_history_store_ =
        std::make_unique<history::TrafficHistoryStore>(options_.traffic_history_file_path);
    if (options_.log_directory_path.empty()) {
        const std::filesystem::path cfg_parent = options_.config_file_path.parent_path();
        if (cfg_parent.filename() == L"data" && !cfg_parent.parent_path().empty()) {
            options_.log_directory_path = cfg_parent.parent_path() / L"logs";
        } else if (!cfg_parent.empty()) {
            options_.log_directory_path = cfg_parent / L"logs";
        } else {
            options_.log_directory_path = config::PortableLogDirectory(exe_path);
        }
    }
    logger_.set_options(platform::RotatingFileLoggerOptions{
        .log_directory = options_.log_directory_path,
    });

    app_updater_ = std::make_unique<platform::AppUpdater>(platform::AppUpdaterOptions{
        .current_version = NFM_APP_VERSION,
        .github_repo = NFM_GITHUB_REPO,
        .app_root_dir = exe_dir,
        .host_executable_path = exe_path,
    });
    coordinator_ = std::make_unique<coordinator::DockCapsuleCoordinator>(
        current_config_, platform::Win32Window::enumerate_monitors());
    coordinator_->update_drag_threshold(platform::Win32Window::system_drag_threshold());
    native_surface_ = std::make_unique<surface::NativeMonitorSurface>();
}

ProductHost::~ProductHost() {
    shutdown();
}

bool ProductHost::initialize() {
    if (is_initialized_) {
        return true;
    }

    // Load existing config or default
    auto load_result =
        config::LoadConfigFile(options_.config_file_path, config::ConfigDocumentKind::User);
    current_config_ = load_result.config;
    if (load_result.status == config::ConfigLoadStatus::Damaged ||
        load_result.status == config::ConfigLoadStatus::IoError) {
        std::string detail =
            load_result.error.has_value() ? load_result.error->detail : "unknown config error";
        if (load_result.error.has_value() && load_result.error->system_error != 0U) {
            detail += " (win32_error=" + std::to_string(load_result.error->system_error) + ")";
        }
        write_diagnostic_log(config::LogLevel::Error,
                             "Configuration load degraded to defaults: " + detail);
    }
    if (traffic_history_store_) {
        static_cast<void>(traffic_history_store_->load());
    }
    lifecycle::load_executable_icon_cache(options_.config_file_path.parent_path() /
                                          L"icon_cache.json");

    // Synchronize startup registry entry with authoritative config on launch
    const auto current_exe = platform::StartupRegistration::current_executable_path();
    if (!current_exe.empty()) {
        const auto startup_sync = platform::StartupRegistration::sync_login_startup(
            current_config_.startup.ui_at_login, current_exe, options_.startup_options);
        if (!startup_sync.success) {
            write_diagnostic_log(config::LogLevel::Error, "Startup registration sync failed: " +
                                                              startup_sync.diagnostic_summary);
        } else if (current_config_.startup.ui_at_login || startup_sync.removed_entries_count > 0U) {
            write_diagnostic_log(config::LogLevel::Info, startup_sync.diagnostic_summary);
        }
    }

    // 1. Initialize Coordinator & Native Layered Floating Window (zero WebView2 at startup)
    auto monitors = platform::Win32Window::enumerate_monitors();
    coordinator_ = std::make_unique<coordinator::DockCapsuleCoordinator>(current_config_, monitors);
    coordinator_->update_drag_threshold(platform::Win32Window::system_drag_threshold());
    const auto& geom = coordinator_->state().geometry;

    platform::WindowConfig win_cfg{
        .title = L"Network Flow Monitor",
        .initial_x = geom.x_px,
        .initial_y = geom.y_px,
        .initial_width = geom.width_px > 0 ? geom.width_px : 860,
        .initial_height = geom.height_px > 0 ? geom.height_px : 620,
        .frameless = true,
        .topmost = coordinator_->state().is_topmost,
        .tool_window = true,
        .transparent_backdrop = true,
        .layered_native_surface = true,
    };
    window_ = std::make_unique<platform::Win32Window>(win_cfg);
    native_surface_ = std::make_unique<surface::NativeMonitorSurface>();

    // 2. Initialize Bridge Dispatcher (used by on-demand Settings window WebView2)
    bridge_dispatcher_ = std::make_shared<bridge::BridgeDispatcher>(
        std::shared_ptr<bridge::IBridgeCommandHandler>(this, [](bridge::IBridgeCommandHandler*) {
            // Non-owning deleter because ProductHost owns bridge_dispatcher_
        }));

    // 3. Initialize Collector Companion
    collector_companion_ =
        std::make_shared<lifecycle::CollectorCompanion>(options_.collector_executable_path);

    collector_companion_->set_excluded_programs(current_config_.ranking.excluded_programs);
    collector_companion_->set_traffic_tick_callback([this](const bridge::TrafficTickDto& tick) {
        frames_received_.fetch_add(1U, std::memory_order_relaxed);
        if (window_ != nullptr) {
            window_->post_ui_task([this, tick]() noexcept {
                try {
                    if (native_surface_) {
                        native_surface_->on_traffic_tick(tick);
                        if (coordinator_ &&
                            coordinator_->state().presentation_state !=
                                coordinator::PresentationState::TrayOnly &&
                            !coordinator_->state().is_fullscreen_hidden) {
                            static_cast<void>(native_surface_->render_if_needed());
                        }
                    }
                    if (taskbar_speed_window_ && !latest_ranking_snapshot_.has_value()) {
                        taskbar_speed_window_->update_rates(platform::TaskbarRatePair{
                            .download_bytes_per_sec = tick.download_bytes_per_sec,
                            .upload_bytes_per_sec = tick.upload_bytes_per_sec,
                        });
                    }
                } catch (...) {
                }
            });
        }
    });

    collector_companion_->set_ranking_snapshot_callback(
        [this](const bridge::RankingSnapshotDto& snapshot) {
            frames_received_.fetch_add(1U, std::memory_order_relaxed);
            ranking_frames_received_.fetch_add(1U, std::memory_order_relaxed);
            if (window_ != nullptr) {
                auto snap_ptr = std::make_shared<bridge::RankingSnapshotDto>(snapshot);
                window_->post_ui_task([this, snap_ptr]() noexcept {
                    try {
                        if (snap_ptr) {
                            latest_ranking_snapshot_ = *snap_ptr;
                            if (native_surface_) {
                                native_surface_->on_ranking_snapshot(*snap_ptr);
                                sync_native_surface_height();
                                if (coordinator_ &&
                                    coordinator_->state().presentation_state ==
                                        coordinator::PresentationState::PanelVisible) {
                                    static_cast<void>(native_surface_->render_if_needed());
                                }
                            }
                            if (taskbar_speed_window_) {
                                taskbar_speed_window_->update_rates(platform::TaskbarRatePair{
                                    .download_bytes_per_sec =
                                        snap_ptr->total_download_bytes_per_sec,
                                    .upload_bytes_per_sec = snap_ptr->total_upload_bytes_per_sec,
                                });
                            }
                        }
                        if (settings_surface_visible_ && settings_bridge_ && collector_companion_) {
                            settings_bridge_->post_connected_applications(
                                collector_companion_->connected_applications());
                        }
                    } catch (...) {
                    }
                });
            }
        });
    collector_companion_->set_raw_ranking_snapshot_callback(
        [this](const ipc::RankingSnapshotMessage& raw_snapshot) {
            bool changed = false;
            if (traffic_history_store_) {
                changed = traffic_history_store_->record_snapshot(
                    raw_snapshot, current_config_.ranking.excluded_programs);
            }
            if (changed && window_ != nullptr) {
                window_->post_ui_task([this]() noexcept {
                    try {
                        // Snapshots change several times per second; publishing the full history at
                        // that rate makes the settings renderer re-parse and re-render it
                        // constantly.
                        if (!is_shutting_down_ && settings_surface_visible_) {
                            push_traffic_history_to_settings(false);
                        }
                    } catch (...) {
                    }
                });
            }
        });

    collector_companion_->set_diagnostic_callback([this](bool is_error, std::string_view message) {
        write_diagnostic_log(is_error ? config::LogLevel::Error : config::LogLevel::Info, message);
    });

    collector_companion_->set_collector_status_callback(
        [this](const bridge::CollectorStatusDto& status) {
            if (window_ != nullptr) {
                auto status_ptr = std::make_shared<bridge::CollectorStatusDto>(status);
                window_->post_ui_task([this, status_ptr]() noexcept {
                    try {
                        if (status_ptr) {
                            apply_collector_status(*status_ptr);
                        }
                    } catch (...) {
                    }
                });
            }
        });
    collector_companion_->set_session_reset_callback([this](const bridge::SessionResetDto& reset) {
        if (traffic_history_store_) {
            traffic_history_store_->on_session_reset(reset.collector_instance_id);
        }
        if (window_ != nullptr) {
            auto reset_ptr = std::make_shared<bridge::SessionResetDto>(reset);
            window_->post_ui_task([this, reset_ptr]() noexcept {
                try {
                    if (reset_ptr && native_surface_) {
                        native_surface_->on_session_reset(*reset_ptr);
                        sync_native_surface_height();
                        static_cast<void>(native_surface_->render_if_needed());
                    }
                } catch (...) {
                }
            });
        }
    });

    if (app_updater_) {
        app_updater_->set_diagnostic_callback([this](bool is_error, std::string_view message) {
            write_diagnostic_log(is_error ? config::LogLevel::Error : config::LogLevel::Info,
                                 message);
        });
        app_updater_->set_status_callback([this](const bridge::UpdateStatusDto& status) {
            if (window_ != nullptr) {
                auto status_ptr = std::make_shared<bridge::UpdateStatusDto>(status);
                window_->post_ui_task([this, status_ptr]() noexcept {
                    try {
                        if (!is_shutting_down_ && status_ptr) {
                            broadcast_to_all_bridges([&status_ptr](bridge::INativeBridge& b) {
                                b.post_update_status(*status_ptr);
                            });
                        }
                    } catch (...) {
                    }
                });
            } else {
                broadcast_to_all_bridges(
                    [&status](bridge::INativeBridge& b) { b.post_update_status(status); });
            }
        });
        app_updater_->set_shutdown_request_callback([this]() {
            if (window_ != nullptr) {
                window_->post_ui_task([this]() noexcept {
                    try {
                        shutdown();
                    } catch (...) {
                    }
                });
            } else {
                shutdown();
            }
        });
    }
    // 4. Create Win32 Window and attach Native Direct2D Floating Surface
    if (!window_->create(this)) {
        return false;
    }
    if (!native_surface_->attach(window_->hwnd())) {
        write_diagnostic_log(config::LogLevel::Error,
                             "Failed to initialize native Direct2D floating surface");
        return false;
    }
    sync_native_surface_config();
    apply_coordinator_state();
    publish_surface_state();
    static_cast<void>(native_surface_->render_if_needed(true));

    // 5. Start Collector Companion
    collector_companion_->start();

    window_->create_tray_icon();
    telemetry_sampler_ = std::make_unique<platform::SystemTelemetrySampler>();
    taskbar_speed_window_ = std::make_unique<platform::TaskbarSpeedWindow>();
    static_cast<void>(taskbar_speed_window_->create(
        [this]() { on_context_menu_show_monitor(); },
        [this](int screen_x, int screen_y) { on_open_context_menu(screen_x, screen_y); }));
    apply_taskbar_monitor_config();
    icon_warmup_thread_ = std::thread([this]() noexcept {
        try {
            warm_executable_icons();
        } catch (...) {
        }
    });
    is_initialized_ = true;
    write_diagnostic_log(config::LogLevel::Info, "Host ready (surface=native-d2d, monitors=" +
                                                     std::to_string(monitors.size()) + ")");
    return true;
}

// NOLINTNEXTLINE(readability-convert-member-functions-to-static)
int ProductHost::run() {
    return platform::Win32Window::run_message_loop();
}

void ProductHost::shutdown() {
    if (is_shutting_down_) {
        return;
    }
    is_shutting_down_ = true;
    icon_warmup_stop_.store(true);
    if (icon_warmup_thread_.joinable()) {
        icon_warmup_thread_.join();
    }
    if (app_updater_) {
        app_updater_->cancel_and_wait();
    }
    if (collector_companion_) {
        collector_companion_->stop();
    }
    if (traffic_history_store_) {
        static_cast<void>(traffic_history_store_->save_if_dirty());
    }
    static_cast<void>(lifecycle::save_executable_icon_cache_if_dirty());
    settings_reclaim_remaining_ = std::chrono::milliseconds{0};
    settings_webview_loaded_ = false;
    settings_loading_surface_.release_resources();
    release_settings_webview();
    if (settings_window_) {
        settings_window_->close();
    }

    if (native_surface_) {
        native_surface_->detach();
        native_surface_.reset();
    }
    if (taskbar_speed_window_) {
        taskbar_speed_window_->close();
    }
    if (window_) {
        window_->close();
    }
}

void ProductHost::on_window_created(HWND /*hwnd*/) {}

void ProductHost::on_window_size_changed(int width_px, int height_px) {
    if (native_surface_) {
        native_surface_->on_window_resized(
            surface::SurfaceSizePx{.width_px = width_px, .height_px = height_px});
    }
}

void ProductHost::on_window_position_changed() {}

void ProductHost::on_window_dpi_changed(std::uint32_t new_dpi, const RECT* /*suggested_rect*/) {
    if (coordinator_) {
        coordinator_->update_monitors(platform::Win32Window::enumerate_monitors());
        apply_coordinator_state();
    }
    if (native_surface_) {
        native_surface_->on_dpi_changed(new_dpi);
    }
    if (taskbar_speed_window_) {
        taskbar_speed_window_->sync_with_taskbar();
    }
}
void ProductHost::on_display_change() {
    if (coordinator_) {
        coordinator_->update_monitors(platform::Win32Window::enumerate_monitors());
        apply_coordinator_state();
    }
    if (taskbar_speed_window_) {
        taskbar_speed_window_->sync_with_taskbar();
    }
    if (settings_surface_visible_ && settings_window_) {
        sync_settings_window_bounds(false);
    }
}

void ProductHost::on_taskbar_created() {
    write_diagnostic_log(config::LogLevel::Info,
                         "Taskbar recreated; resynchronizing taskbar monitor");
    if (taskbar_speed_window_) {
        taskbar_speed_window_->on_taskbar_created();
    }
}

void ProductHost::on_window_close_requested() {
    shutdown();
}

void ProductHost::on_window_destroyed() {}

void ProductHost::on_tray_show_monitor() {
    on_show_monitor();
}

void ProductHost::on_tray_settings() {
    on_open_settings("");
}

void ProductHost::on_tray_retry_collector() {
    on_retry_collector();
}

void ProductHost::on_tray_exit() {
    on_exit_app();
}

void ProductHost::on_tray_context_menu(int screen_x, int screen_y) {
    on_open_context_menu(screen_x, screen_y);
}

void ProductHost::on_context_menu_show_monitor() {
    if (coordinator_ &&
        coordinator_->state().presentation_state == coordinator::PresentationState::PanelVisible) {
        on_hide_monitor();
    } else {
        on_show_monitor();
    }
}

void ProductHost::on_context_menu_toggle_pin() {
    if (coordinator_) {
        on_set_pin(!coordinator_->state().is_pinned);
    }
}

void ProductHost::on_context_menu_settings() {
    on_open_settings("");
}
void ProductHost::on_context_menu_traffic_history() {
    on_open_settings("history");
}

void ProductHost::on_context_menu_retry_collector() {
    on_retry_collector();
}

void ProductHost::on_context_menu_exit() {
    on_exit_app();
}

void ProductHost::on_context_menu_opened() {
    if (taskbar_speed_window_) {
        taskbar_speed_window_->set_context_menu_open(true);
    }
    if (coordinator_) {
        coordinator_->on_context_menu_opened();
    }
}

void ProductHost::on_context_menu_closed(bool cursor_inside) {
    if (taskbar_speed_window_) {
        taskbar_speed_window_->set_context_menu_open(false);
    }
    if (coordinator_) {
        coordinator_->on_context_menu_closed(cursor_inside);
        apply_coordinator_state();
        publish_surface_state();
    }
}

void ProductHost::on_surface_pointer_enter() {
    if (!coordinator_) {
        return;
    }
    if (coordinator_->state().presentation_state == coordinator::PresentationState::PanelVisible) {
        coordinator_->on_pointer_enter_panel();
    } else {
        coordinator_->on_pointer_enter_capsule();
        apply_coordinator_state();
        publish_surface_state();
    }
}

void ProductHost::on_surface_pointer_leave() {
    if (native_surface_) {
        native_surface_->on_pointer_leave();
    }
    if (!coordinator_) {
        return;
    }
    if (coordinator_->state().presentation_state == coordinator::PresentationState::PanelVisible) {
        coordinator_->on_pointer_leave_panel();
    } else {
        coordinator_->on_pointer_leave_capsule();
    }
}

void ProductHost::on_surface_pointer_down(surface::ScreenPoint point) {
    surface::SurfaceHitTarget hit = surface::SurfaceHitTarget::None;
    if (native_surface_) {
        if (const auto client_pt = screen_to_client_px(point); client_pt.has_value()) {
            hit = native_surface_->on_pointer_down_px(*client_pt);
        }
    }
    if (hit == surface::SurfaceHitTarget::PinButton ||
        hit == surface::SurfaceHitTarget::SettingsButton) {
        return;
    }
    if (coordinator_ && (coordinator_->state().presentation_state ==
                             coordinator::PresentationState::CapsuleVisible ||
                         (coordinator_->state().presentation_state ==
                              coordinator::PresentationState::PanelVisible &&
                          hit == surface::SurfaceHitTarget::PanelHeader))) {
        coordinator_->on_pointer_down_capsule(point);
    }
}

void ProductHost::on_surface_pointer_move(surface::ScreenPoint point) {
    if (native_surface_) {
        if (const auto client_pt = screen_to_client_px(point); client_pt.has_value()) {
            native_surface_->on_pointer_move_px(*client_pt);
        }
    }
    if (!coordinator_) {
        return;
    }
    const bool was_dragging = coordinator_->state().is_dragging;
    const auto before = coordinator_->state().geometry;
    coordinator_->on_pointer_move(point);
    if (!was_dragging && coordinator_->state().is_dragging && window_) {
        if (native_surface_) {
            native_surface_->cancel_pointer_press();
        }
        window_->perform_system_move();
        return;
    }
    if (coordinator_->state().geometry != before) {
        apply_coordinator_state();
    }
}

void ProductHost::on_surface_pointer_up(surface::ScreenPoint point) {
    surface::SurfaceInteractionAction action = surface::SurfaceInteractionAction::None;
    if (native_surface_) {
        if (const auto client_pt = screen_to_client_px(point); client_pt.has_value()) {
            action = native_surface_->on_pointer_up_px(*client_pt);
        }
    }
    if (action == surface::SurfaceInteractionAction::TogglePin) {
        if (coordinator_) {
            on_set_pin(!coordinator_->state().is_pinned);
        }
        return;
    }
    if (action == surface::SurfaceInteractionAction::OpenSettings) {
        on_open_settings("");
        return;
    }
    if (!coordinator_) {
        return;
    }
    coordinator_->on_pointer_up(point);
    apply_coordinator_state();
    publish_surface_state();
}

void ProductHost::on_surface_pointer_cancel() {
    if (native_surface_) {
        native_surface_->cancel_pointer_press();
    }
    if (!coordinator_) {
        return;
    }
    coordinator_->on_cancel_drag();
    apply_coordinator_state();
}

void ProductHost::on_surface_right_click(surface::ScreenPoint point) {
    on_open_context_menu(point.x_px, point.y_px);
}
void ProductHost::on_surface_clock_tick(std::chrono::milliseconds elapsed) {
    if (!coordinator_) {
        return;
    }
    // The surface clock is the only periodic work on the UI thread, so an unusually long gap means
    // the thread was blocked outside our control (shell, IME/TSF, WebView2 browser, DWM). Recording
    // the gap keeps those external stalls diagnosable while the 250 ms frame cap hides them from
    // the interaction timers.
    if (ui_stall_log_cooldown_.count() > 0) {
        ui_stall_log_cooldown_ -= elapsed;
    }
    if (history_push_cooldown_.count() > 0) {
        history_push_cooldown_ -= elapsed;
    }
    if (window_ != nullptr && ui_stall_log_cooldown_.count() <= 0) {
        const auto gap = window_->last_tick_gap();
        if (gap >= kUiStallLogThreshold) {
            ui_stall_log_cooldown_ = kUiStallLogCooldown;
            write_diagnostic_log(config::LogLevel::Info, "UI thread stalled for " +
                                                             std::to_string(gap.count()) +
                                                             " ms between surface ticks");
        }
    }
    const auto before = coordinator_->state().presentation_state;
    const bool was_topmost = coordinator_->state().is_topmost;
    const bool was_auto_hidden = coordinator_->state().is_auto_hidden;
    const bool was_fullscreen_hidden = coordinator_->state().is_fullscreen_hidden;
    const bool was_click_through = coordinator_->state().is_click_through;
    const bool was_pinned = coordinator_->state().is_pinned;
    const bool was_iconic =
        (window_ != nullptr && window_->hwnd() != nullptr && IsIconic(window_->hwnd()) != 0);
    if (coordinator_->state().is_dragging && (GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
        POINT pt{};
        if (GetCursorPos(&pt) != FALSE) {
            coordinator_->on_pointer_up(surface::ScreenPoint{.x_px = pt.x, .y_px = pt.y});
        } else {
            coordinator_->on_cancel_drag();
        }
        apply_coordinator_state();
        publish_surface_state();
    }
    coordinator_->set_fullscreen_active_on_same_monitor(
        window_ &&
        platform::Win32Window::is_foreground_fullscreen_on_same_monitor(window_->hwnd()));
    coordinator_->advance_time(elapsed);
    bool collapse_finished = false;
    if (collapse_bounds_remaining_.count() > 0) {
        if (elapsed >= collapse_bounds_remaining_) {
            collapse_bounds_remaining_ = std::chrono::milliseconds{0};
            collapse_finished = true;
        } else {
            collapse_bounds_remaining_ -= elapsed;
        }
    }
    if (panel_shrink_bounds_remaining_.count() > 0) {
        if (elapsed >= panel_shrink_bounds_remaining_) {
            panel_shrink_bounds_remaining_ = std::chrono::milliseconds{0};
            collapse_finished = true;
        } else {
            panel_shrink_bounds_remaining_ -= elapsed;
        }
    }
    const bool coordinator_state_changed =
        (coordinator_->state().presentation_state != before ||
         coordinator_->state().is_topmost != was_topmost ||
         coordinator_->state().is_auto_hidden != was_auto_hidden ||
         coordinator_->state().is_fullscreen_hidden != was_fullscreen_hidden ||
         coordinator_->state().is_click_through != was_click_through ||
         coordinator_->state().is_pinned != was_pinned || was_iconic);
    if (native_surface_ &&
        coordinator_->state().presentation_state != coordinator::PresentationState::TrayOnly &&
        !coordinator_->state().is_fullscreen_hidden) {
        static_cast<void>(native_surface_->tick_and_render(elapsed));
    }
    if (coordinator_state_changed || collapse_finished) {
        apply_coordinator_state();
        if (coordinator_state_changed) {
            publish_surface_state();
        }
    }
    if (settings_surface_visible_ && !settings_webview_loaded_ && settings_window_ &&
        settings_window_->hwnd() != nullptr) {
        settings_loading_surface_.advance(elapsed);
        if (!settings_loading_failed_ && settings_webview_) {
            settings_loading_elapsed_ += elapsed;
            const bool ready = settings_webview_->is_ready();
            const auto stall_timeout =
                ready ? kSettingsNavigationStallTimeout : kSettingsCreationStallTimeout;
            if (settings_loading_elapsed_ >= stall_timeout) {
                recover_settings_webview_from_stall(ready);
            }
        }
        InvalidateRect(settings_window_->hwnd(), nullptr, FALSE);
    }
    if (settings_height_anim_.is_active()) {
        const bool changed = settings_height_anim_.advance(static_cast<float>(elapsed.count()));
        if ((changed || !settings_height_anim_.is_active()) && settings_surface_visible_ &&
            settings_window_ && settings_window_->hwnd() != nullptr) {
            sync_settings_window_bounds(false);
        }
    }
    if (!settings_surface_visible_ && settings_webview_ &&
        settings_reclaim_remaining_.count() > 0) {
        if (elapsed >= settings_reclaim_remaining_) {
            settings_reclaim_remaining_ = std::chrono::milliseconds{0};
            reclaim_settings_webview();
        } else {
            settings_reclaim_remaining_ -= elapsed;
        }
    }
    watchdog_elapsed_ += elapsed;
    if (watchdog_elapsed_ >= std::chrono::milliseconds{1000}) {
        watchdog_elapsed_ = std::chrono::milliseconds{0};
        if (presentation_repair_log_cooldown_.count() > 0) {
            presentation_repair_log_cooldown_ -= std::chrono::milliseconds{1000};
        }
        if (settings_surface_visible_ && settings_webview_) {
            static_cast<void>(settings_webview_->ensure_alive());
        }
        ensure_window_presentation();
        if (taskbar_speed_window_) {
            if (config::IsTaskbarMonitorActive(current_config_.display) && telemetry_sampler_) {
                taskbar_speed_window_->update_telemetry(telemetry_sampler_->sample());
            } else {
                taskbar_speed_window_->sync_with_taskbar();
            }
        }
        evaluate_data_liveness();
    }
    history_persist_elapsed_ += elapsed;
    if (history_persist_elapsed_ >= kTrafficHistoryAutoSaveInterval) {
        history_persist_elapsed_ = std::chrono::milliseconds{0};
        if (traffic_history_store_) {
            static_cast<void>(traffic_history_store_->save_if_dirty());
        }
    }
}

void ProductHost::on_surface_outside_click() {
    if (!coordinator_) {
        return;
    }
    if (taskbar_speed_window_ && taskbar_speed_window_->is_enabled()) {
        POINT pt{};
        if (GetCursorPos(&pt) != FALSE && taskbar_speed_window_->contains_screen_point(pt)) {
            return;
        }
    }
    const auto& state = coordinator_->state();
    if (state.presentation_state == coordinator::PresentationState::PanelVisible &&
        !state.is_pinned && !state.is_context_menu_open && !state.is_dragging) {
        coordinator_->show_capsule();
        apply_coordinator_state();
        publish_surface_state();
    }
}
void ProductHost::broadcast_to_all_bridges(const std::function<void(bridge::INativeBridge&)>& fn) {
    if (settings_surface_visible_ && settings_bridge_) {
        fn(*settings_bridge_);
    }
}

bool ProductHost::resolve_dark_mode() const noexcept {
    if (current_config_.appearance.theme == config::ThemeMode::Light) {
        return false;
    }
    if (current_config_.appearance.theme == config::ThemeMode::Dark) {
        return true;
    }
    return platform::Win32Window::is_system_dark_mode();
}

std::optional<surface::ClientPointPx> ProductHost::screen_to_client_px(
    surface::ScreenPoint point) const noexcept {
    if (!window_ || window_->hwnd() == nullptr) {
        return std::nullopt;
    }
    POINT pt{.x = point.x_px, .y = point.y_px};
    if (ScreenToClient(window_->hwnd(), &pt) == FALSE) {
        return std::nullopt;
    }
    return surface::ClientPointPx{.x_px = pt.x, .y_px = pt.y};
}

void ProductHost::sync_native_surface_config() {
    if (!native_surface_) {
        return;
    }
    native_surface_->set_config(
        current_config_,
        surface::SurfacePresentationOptions{
            .dark_mode = resolve_dark_mode(),
            .chinese_locale = platform::resolve_chinese_locale(current_config_.appearance.language),
            .reduced_motion = system_prefers_reduced_motion(),
        });
}

void ProductHost::sync_native_surface_height() {
    if (!native_surface_) {
        return;
    }
    on_resize_panel(native_surface_->desired_panel_height_dip());
}

void ProductHost::apply_settings_window_chrome() {
    if (!settings_window_) {
        return;
    }
    settings_window_->configure_surface_chrome(true, resolve_dark_mode());
    sync_settings_loading_options();
}

void ProductHost::sync_settings_loading_options() noexcept {
    settings_loading_surface_.set_options(surface::SettingsLoadingOptions{
        .dark_mode = resolve_dark_mode(),
        .chinese_locale = platform::resolve_chinese_locale(current_config_.appearance.language),
        .reduced_motion = system_prefers_reduced_motion(),
        .load_failed = settings_loading_failed_,
    });
}
void ProductHost::create_settings_webview() {
    if (!settings_window_ || settings_webview_) {
        return;
    }
    if (options_.settings_webview_factory) {
        settings_webview_ = options_.settings_webview_factory();
    } else {
        const auto rt_info = platform::WebView2Environment::detect_runtime();
        if (!rt_info.is_available) {
            write_diagnostic_log(config::LogLevel::Error,
                                 "WebView2 Evergreen Runtime not detected when opening Settings");
            MessageBoxW(settings_window_->hwnd(),
                        platform::WebView2Environment::get_recovery_guidance().c_str(),
                        L"Network Flow Monitor - Missing Requirement", MB_ICONERROR | MB_OK);
            settings_surface_visible_ = false;
            settings_loading_surface_.release_resources();
            settings_window_->hide();
            return;
        }
        if (options_.dev_server_url.empty() &&
            !std::filesystem::exists(options_.static_assets_dir / "index.html")) {
            const std::wstring msg =
                L"Frontend UI static bundle was not found at:\n" +
                options_.static_assets_dir.wstring() +
                L"\n\nPlease ensure 'apps/nfm-ui/dist' is built or 'ui/' folder is present.";
            write_diagnostic_log(config::LogLevel::Error,
                                 "Frontend static bundle index.html missing when opening Settings");
            MessageBoxW(settings_window_->hwnd(), msg.c_str(),
                        L"Network Flow Monitor - Missing Assets", MB_ICONERROR | MB_OK);
            settings_surface_visible_ = false;
            settings_loading_surface_.release_resources();
            settings_window_->hide();
            return;
        }
        settings_webview_ = std::make_shared<webview::WebView2Controller>();
    }
    if (!settings_webview_) {
        settings_surface_visible_ = false;
        settings_loading_surface_.release_resources();
        settings_window_->hide();
        return;
    }
    write_diagnostic_log(config::LogLevel::Info, "Settings WebView2 cold start");
    settings_webview_loaded_ = false;
    settings_webview_->set_memory_target_low(!settings_surface_visible_);
    settings_webview_->set_visible(false);
    settings_webview_->set_diagnostic_callback(
        [this](std::string_view diag) { write_diagnostic_log(config::LogLevel::Error, diag); });
    settings_webview_->set_rasterization_scale_callback([this](double /*scale*/) {
        if (window_ != nullptr) {
            window_->post_ui_task([this]() noexcept {
                try {
                    if (!is_shutting_down_ && settings_window_) {
                        sync_settings_window_bounds(false);
                    }
                } catch (...) {
                }
            });
        }
    });
    settings_bridge_ = std::make_shared<bridge::NativeBridge>([this](std::string_view json) {
        if (settings_webview_ && settings_webview_->is_ready()) {
            settings_webview_->post_web_message_json(json);
        }
    });
    settings_webview_->set_message_callback([this](std::string_view json) {
        if (window_ != nullptr) {
            std::string msg(json);
            window_->post_ui_task([this, m = std::move(msg)]() noexcept {
                try {
                    if (!is_shutting_down_ && bridge_dispatcher_) {
                        bridge::BridgeErrorDto err;
                        bridge::CommandResponseDto resp;
                        if (!bridge_dispatcher_->dispatch_web_message(m, &err, &resp)) {
                            if (settings_bridge_) {
                                settings_bridge_->post_error(err);
                            }
                        } else if (!resp.command_id.empty() && settings_bridge_) {
                            settings_bridge_->post_command_response(resp);
                        }
                    }
                } catch (...) {
                }
            });
        }
    });
    const std::weak_ptr<webview::IWebViewController> webview_instance = settings_webview_;
    settings_webview_->set_navigation_callback(
        [this, webview_instance](bool /*is_success*/, int /*http_status*/) {
            if (window_ != nullptr) {
                window_->post_ui_task([this, webview_instance]() noexcept {
                    try {
                        const auto current_webview = webview_instance.lock();
                        if (!current_webview || current_webview != settings_webview_) {
                            // A superseded controller reported navigation after the watchdog
                            // rebuilt the surface; never let it reveal a page that no longer
                            // belongs here.
                            return;
                        }
                        settings_webview_loaded_ = true;
                        settings_loading_elapsed_ = std::chrono::milliseconds{0};
                        settings_loading_recovery_attempts_ = 0;
                        settings_loading_failed_ = false;
                        settings_loading_surface_.release_resources();
                        if (settings_window_ && settings_bridge_) {
                            settings_bridge_->post_surface_changed(bridge::SurfaceChangedDto{
                                .surface = bridge::SurfaceKind::Settings,
                                .pinned = coordinator_ ? coordinator_->state().is_pinned : false,
                                .dock_side = coordinator_ ? coordinator_->state().anchor_side
                                                          : config::DockSide::Right,
                                .auto_hidden = false,
                                .route = settings_active_route_,
                            });
                            settings_bridge_->post_config_changed(current_config_);
                            if (latest_collector_status_.has_value()) {
                                settings_bridge_->post_collector_status(*latest_collector_status_);
                            }
                            if (app_updater_) {
                                settings_bridge_->post_update_status(app_updater_->status());
                            }
                            if (collector_companion_) {
                                settings_bridge_->post_connected_applications(
                                    collector_companion_->connected_applications());
                            }
                            if (traffic_history_store_) {
                                settings_bridge_->post_traffic_history(
                                    traffic_history_store_->export_dto(
                                        current_config_.ranking.excluded_programs));
                            }
                            if (settings_surface_visible_) {
                                sync_settings_window_bounds(false);
                                if (settings_webview_) {
                                    settings_webview_->set_memory_target_low(false);
                                    settings_webview_->set_visible(true);
                                }
                                settings_window_->show(SW_SHOW);
                                SetForegroundWindow(settings_window_->hwnd());
                            } else if (settings_webview_) {
                                settings_webview_->set_memory_target_low(true);
                                settings_webview_->set_visible(false);
                            }
                        }
                    } catch (...) {
                    }
                });
            }
        });
    if (!settings_webview_->initialize(settings_window_->hwnd(), options_.static_assets_dir)) {
        write_diagnostic_log(config::LogLevel::Error,
                             "Failed to initialize the settings WebView2 controller");
        settings_surface_visible_ = false;
        settings_webview_loaded_ = false;
        settings_loading_surface_.release_resources();
        if (settings_window_) {
            settings_window_->hide();
        }
        release_settings_webview();
        return;
    }
    if (!options_.dev_server_url.empty()) {
        settings_webview_->navigate(options_.dev_server_url);
    }
}

double ProductHost::settings_effective_scale() const noexcept {
    if (settings_webview_) {
        const double webview_scale = settings_webview_->rasterization_scale();
        if (std::isfinite(webview_scale) && webview_scale > 0.0) {
            return webview_scale;
        }
    }
    if (settings_window_ && settings_window_->hwnd() != nullptr) {
        return settings_window_->dpi_scale();
    }
    const auto* monitor = coordinator_ ? coordinator_->active_monitor() : nullptr;
    return monitor != nullptr ? monitor->dpi_scale() : 1.0;
}

std::optional<surface::MonitorArea> ProductHost::settings_target_work_area() const {
    if (settings_window_ && settings_window_->hwnd() != nullptr) {
        if (auto area = platform::Win32Window::monitor_area_for_window(settings_window_->hwnd());
            area.has_value()) {
            return area;
        }
    }
    if (coordinator_) {
        if (const auto* monitor = coordinator_->active_monitor(); monitor != nullptr) {
            return *monitor;
        }
    }
    return std::nullopt;
}

std::optional<SettingsWindowBoundsPx> ProductHost::current_settings_window_bounds_px()
    const noexcept {
    if (!settings_window_) {
        return std::nullopt;
    }
    RECT rc{};
    if (!settings_window_->get_bounds(&rc)) {
        return std::nullopt;
    }
    return SettingsWindowBoundsPx{
        .x_px = rc.left,
        .y_px = rc.top,
        .width_px = rc.right - rc.left,
        .height_px = rc.bottom - rc.top,
    };
}

void ProductHost::sync_settings_window_bounds(bool center_in_work_area) {
    if (!settings_window_ || settings_window_->hwnd() == nullptr) {
        return;
    }
    std::optional<surface::ScreenPoint> anchor_origin;
    RECT rc{};
    const bool has_bounds = settings_window_->get_bounds(&rc);
    if (!center_in_work_area && has_bounds) {
        anchor_origin = surface::ScreenPoint{.x_px = rc.left, .y_px = rc.top};
    }
    const auto work_area = settings_target_work_area();
    const SettingsWindowBoundsPx target = compute_settings_window_bounds(SettingsWindowSizeRequest{
        .width_dip = kSettingsSurfaceWidthDip,
        .height_dip = static_cast<double>(settings_height_anim_.value()),
        .effective_scale = settings_effective_scale(),
        .work_area = work_area.value_or(surface::MonitorArea{}),
        .has_work_area = work_area.has_value(),
        .anchor_origin_px = anchor_origin,
    });
    if (!has_bounds || rc.left != target.x_px || rc.top != target.y_px ||
        (rc.right - rc.left) != target.width_px || (rc.bottom - rc.top) != target.height_px) {
        settings_window_->set_bounds(target.x_px, target.y_px, target.width_px, target.height_px);
    }
    if (settings_webview_) {
        settings_webview_->resize(target.width_px, target.height_px);
    }
}

void ProductHost::ensure_settings_window() {
    const auto initial_work_area = settings_target_work_area();
    const SettingsWindowBoundsPx initial_bounds =
        compute_settings_window_bounds(SettingsWindowSizeRequest{
            .width_dip = kSettingsSurfaceWidthDip,
            .height_dip = static_cast<double>(settings_height_anim_.value()),
            .effective_scale = settings_effective_scale(),
            .work_area = initial_work_area.value_or(surface::MonitorArea{}),
            .has_work_area = initial_work_area.has_value(),
            .anchor_origin_px = std::nullopt,
        });
    if (!settings_window_) {
        class SettingsWindowListener : public platform::IWindowEventListener {
          public:
            explicit SettingsWindowListener(ProductHost* host) : host_(host) {}
            void on_window_created(HWND /*hwnd*/) override {}
            bool on_window_paint(HWND hwnd) override {
                if (!host_->settings_webview_loaded_) {
                    return host_->settings_loading_surface_.paint(hwnd);
                }
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(hwnd, &ps);
                if (dc != nullptr) {
                    const COLORREF bg =
                        host_->resolve_dark_mode() ? RGB(9, 9, 11) : RGB(255, 255, 255);
                    SetDCBrushColor(dc, bg);
                    FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                    EndPaint(hwnd, &ps);
                    return true;
                }
                return false;
            }
            void on_window_size_changed(int width_px, int height_px) override {
                if (host_->settings_webview_) {
                    host_->settings_webview_->resize(width_px, height_px);
                }
                if (!host_->settings_webview_loaded_ && host_->settings_window_ &&
                    host_->settings_window_->hwnd() != nullptr) {
                    InvalidateRect(host_->settings_window_->hwnd(), nullptr, FALSE);
                }
            }
            void on_window_position_changed() override {
                if (host_->settings_webview_) {
                    host_->settings_webview_->notify_parent_window_position_changed();
                }
            }
            void on_window_dpi_changed(std::uint32_t /*new_dpi*/,
                                       const RECT* suggested_rect) override {
                if (host_->settings_window_ && suggested_rect != nullptr) {
                    host_->settings_window_->set_bounds(
                        suggested_rect->left, suggested_rect->top,
                        suggested_rect->right - suggested_rect->left,
                        suggested_rect->bottom - suggested_rect->top);
                }
            }
            void on_window_close_requested() override {
                host_->close_settings_window();
            }
            void on_window_destroyed() override {}
            void on_surface_pointer_leave() override {
                if (!host_->settings_webview_loaded_ && host_->settings_window_ &&
                    host_->settings_window_->hwnd() != nullptr) {
                    host_->settings_loading_surface_.on_pointer_leave();
                    InvalidateRect(host_->settings_window_->hwnd(), nullptr, FALSE);
                }
            }
            void on_surface_pointer_down(surface::ScreenPoint point) override {
                if (!host_->settings_webview_loaded_ && host_->settings_window_ &&
                    host_->settings_window_->hwnd() != nullptr) {
                    POINT pt{.x = point.x_px, .y = point.y_px};
                    if (ScreenToClient(host_->settings_window_->hwnd(), &pt) != FALSE) {
                        const surface::ClientPointPx client_pt{.x_px = pt.x, .y_px = pt.y};
                        if (surface::SettingsLoadingSurface::hit_test_close_button_px(
                                host_->settings_window_->hwnd(), client_pt)) {
                            close_button_pressed_ = true;
                            drag_armed_ = false;
                            return;
                        }
                        if (surface::SettingsLoadingSurface::hit_test_header_px(
                                host_->settings_window_->hwnd(), client_pt)) {
                            drag_origin_ = point;
                            drag_armed_ = true;
                            return;
                        }
                    }
                    return;
                }
                drag_origin_ = point;
                drag_armed_ = true;
            }
            void on_surface_pointer_move(surface::ScreenPoint point) override {
                if (!host_->settings_webview_loaded_ && host_->settings_window_ &&
                    host_->settings_window_->hwnd() != nullptr && !drag_armed_) {
                    POINT pt{.x = point.x_px, .y = point.y_px};
                    if (ScreenToClient(host_->settings_window_->hwnd(), &pt) != FALSE &&
                        host_->settings_loading_surface_.on_pointer_move_px(
                            host_->settings_window_->hwnd(),
                            surface::ClientPointPx{.x_px = pt.x, .y_px = pt.y})) {
                        InvalidateRect(host_->settings_window_->hwnd(), nullptr, FALSE);
                    }
                }
                if (!drag_armed_ || !host_->settings_window_) {
                    return;
                }
                const auto threshold = platform::Win32Window::system_drag_threshold();
                const int dx = std::abs(point.x_px - drag_origin_.x_px);
                const int dy = std::abs(point.y_px - drag_origin_.y_px);
                if (dx >= threshold.horizontal_px || dy >= threshold.vertical_px) {
                    drag_armed_ = false;
                    host_->settings_window_->perform_system_move();
                }
            }
            void on_surface_pointer_up(surface::ScreenPoint point) override {
                const bool was_close_pressed = close_button_pressed_;
                close_button_pressed_ = false;
                drag_armed_ = false;
                if (was_close_pressed && !host_->settings_webview_loaded_ &&
                    host_->settings_window_ && host_->settings_window_->hwnd() != nullptr) {
                    POINT pt{.x = point.x_px, .y = point.y_px};
                    if (ScreenToClient(host_->settings_window_->hwnd(), &pt) != FALSE &&
                        surface::SettingsLoadingSurface::hit_test_close_button_px(
                            host_->settings_window_->hwnd(),
                            surface::ClientPointPx{.x_px = pt.x, .y_px = pt.y})) {
                        host_->close_settings_window();
                    }
                }
            }
            void on_surface_pointer_cancel() override {
                close_button_pressed_ = false;
                drag_armed_ = false;
            }

          private:
            ProductHost* host_;
            surface::ScreenPoint drag_origin_{};
            bool drag_armed_{false};
            bool close_button_pressed_{false};
        };

        settings_listener_ = std::make_unique<SettingsWindowListener>(this);
        platform::WindowConfig cfg{
            .title = L"Network Flow Monitor - Settings",
            .class_name = L"NetworkFlowMonitor_SettingsWindow",
            .initial_x = initial_bounds.x_px,
            .initial_y = initial_bounds.y_px,
            .initial_width = initial_bounds.width_px,
            .initial_height = initial_bounds.height_px,
            .frameless = true,
            .topmost = false,
            .tool_window = false,
            .transparent_backdrop = false,
        };
        settings_window_ = std::make_unique<platform::Win32Window>(cfg);
        if (!settings_window_->create(settings_listener_.get())) {
            settings_window_.reset();
            settings_listener_.reset();
            return;
        }
        settings_window_->set_taskbar_visibility(true);
        apply_settings_window_chrome();
    }
    if (settings_surface_visible_) {
        apply_settings_window_chrome();
        if (settings_webview_) {
            settings_webview_->set_memory_target_low(false);
            settings_webview_->set_visible(settings_webview_loaded_);
            if (settings_webview_->is_ready()) {
                static_cast<void>(settings_webview_->ensure_alive());
            }
        }
        RECT rc{};
        if (GetWindowRect(settings_window_->hwnd(), &rc) == FALSE ||
            IsWindowVisible(settings_window_->hwnd()) == FALSE) {
            settings_height_anim_.snap(static_cast<float>(settings_height_dip_));
            sync_settings_window_bounds(true);
        } else {
            sync_settings_window_bounds(false);
        }
        // Show the Settings window immediately with its native D2D loading overlay so cold-starting
        // WebView2 gives instant visual feedback instead of a multi-second silent stall.
        settings_window_->show(SW_SHOW);
        if (!settings_webview_loaded_) {
            InvalidateRect(settings_window_->hwnd(), nullptr, FALSE);
            UpdateWindow(settings_window_->hwnd());
        }
        SetForegroundWindow(settings_window_->hwnd());
    }
    if (!settings_webview_) {
        create_settings_webview();
        return;
    }
    if (settings_surface_visible_) {
        if (settings_bridge_) {
            settings_bridge_->post_surface_changed(bridge::SurfaceChangedDto{
                .surface = bridge::SurfaceKind::Settings,
                .pinned = coordinator_ ? coordinator_->state().is_pinned : false,
                .dock_side =
                    coordinator_ ? coordinator_->state().anchor_side : config::DockSide::Right,
                .auto_hidden = false,
                .route = settings_active_route_,
            });
            settings_bridge_->post_config_changed(current_config_);
            if (latest_collector_status_.has_value()) {
                settings_bridge_->post_collector_status(*latest_collector_status_);
            }
            if (app_updater_) {
                settings_bridge_->post_update_status(app_updater_->status());
            }
            if (collector_companion_) {
                settings_bridge_->post_connected_applications(
                    collector_companion_->connected_applications());
            }
            if (traffic_history_store_) {
                settings_bridge_->post_traffic_history(
                    traffic_history_store_->export_dto(current_config_.ranking.excluded_programs));
            }
        }
        if (!settings_webview_ || settings_webview_->is_ready()) {
            settings_window_->show(SW_SHOW);
            SetForegroundWindow(settings_window_->hwnd());
        }
    }
}

void ProductHost::close_settings_window() {
    settings_height_anim_.snap(static_cast<float>(settings_height_dip_));
    settings_surface_visible_ = false;
    settings_loading_surface_.release_resources();
    if (settings_webview_) {
        settings_webview_->set_memory_target_low(true);
        settings_webview_->set_visible(false);
        settings_reclaim_remaining_ = kSettingsWebViewReclaimGracePeriod;
    } else {
        settings_reclaim_remaining_ = std::chrono::milliseconds{0};
    }
    if (settings_window_) {
        settings_window_->hide();
    }
    if (coordinator_) {
        collapse_bounds_remaining_ = std::chrono::milliseconds{0};
        panel_shrink_bounds_remaining_ = std::chrono::milliseconds{0};
        apply_coordinator_state();
        publish_surface_state();
    }
}

void ProductHost::reclaim_settings_webview() {
    if (settings_surface_visible_ || !settings_webview_) {
        return;
    }
    settings_webview_loaded_ = false;
    settings_loading_elapsed_ = std::chrono::milliseconds{0};
    settings_loading_recovery_attempts_ = 0;
    settings_loading_failed_ = false;
    settings_loading_surface_.release_resources();
    release_settings_webview();
    write_diagnostic_log(config::LogLevel::Info,
                         "Settings WebView2 reclaimed after idle grace period");
}

void ProductHost::release_settings_webview() noexcept {
    settings_bridge_.reset();
    settings_webview_.reset();
    webview::WebView2Controller::release_shared_environment_if_unused();
}

void ProductHost::recover_settings_webview_from_stall(bool ready) {
    ++settings_loading_recovery_attempts_;
    const std::string_view stage = ready ? "navigation" : "controller creation";
    write_diagnostic_log(config::LogLevel::Error,
                         "Settings WebView2 " + std::string{stage} + " stalled for " +
                             std::to_string(settings_loading_elapsed_.count()) + " ms (attempt=" +
                             std::to_string(settings_loading_recovery_attempts_) + ")");
    settings_loading_elapsed_ = std::chrono::milliseconds{0};
    if (settings_loading_recovery_attempts_ > kMaxSettingsLoadingRecoveries) {
        // Stop masking the failure behind an endless spinner. Releasing the controller keeps the
        // close button and the next open functional instead of trapping a wedged browser instance.
        settings_loading_failed_ = true;
        release_settings_webview();
        sync_settings_loading_options();
        write_diagnostic_log(config::LogLevel::Error,
                             "Settings WebView2 failed to present; the next Settings open retries");
        return;
    }
    if (ready) {
        settings_webview_->reload();
        return;
    }
    release_settings_webview();
    create_settings_webview();
}

void ProductHost::push_traffic_history_to_settings(bool force) {
    if (!traffic_history_store_ || !settings_bridge_) {
        return;
    }
    if (!force && history_push_cooldown_.count() > 0) {
        return;
    }
    history_push_cooldown_ = kHistoryPushInterval;
    settings_bridge_->post_traffic_history(
        traffic_history_store_->export_dto(current_config_.ranking.excluded_programs));
}

void ProductHost::evaluate_data_liveness() {
    if (collector_companion_ != nullptr && !is_shutting_down_) {
        static_cast<void>(collector_companion_->poll_process_exit());
    }
    const auto observation = lifecycle::DataLivenessObservation{
        .now = std::chrono::steady_clock::now(),
        .collector_streaming =
            collector_companion_ != nullptr && collector_companion_->is_running(),
        .frames_received = frames_received_.load(std::memory_order_relaxed),
        .ranking_frames_received = ranking_frames_received_.load(std::memory_order_relaxed),
        .etw_active =
            !latest_collector_status_.has_value() || latest_collector_status_->etw_session_active,
        .collector_expected = collector_companion_ != nullptr && !is_shutting_down_,
    };

    for (const auto action : liveness_monitor_.Observe(observation)) {
        switch (action) {
        case lifecycle::DataLivenessAction::CollectorStallDetected: {
            lifecycle::CollectorInfo info;
            if (collector_companion_ != nullptr) {
                info = collector_companion_->get_info();
            }
            write_diagnostic_log(
                config::LogLevel::Error,
                "Traffic data stream stalled for " +
                    std::to_string(liveness_monitor_.last_stall_duration().count()) +
                    " ms (collector pid=" + std::to_string(info.process_id) + ", instance=" +
                    info.instance_id + ", state=" + std::string{lifecycle::to_string(info.state)} +
                    ", etw_active=" + (observation.etw_active ? "true" : "false") + ")");
            break;
        }
        case lifecycle::DataLivenessAction::CollectorStallCleared:
            write_diagnostic_log(config::LogLevel::Info,
                                 "Traffic data stream recovered (" +
                                     std::to_string(observation.frames_received) +
                                     " frames accepted)");
            break;
        case lifecycle::DataLivenessAction::RankingStallDetected: {
            lifecycle::CollectorInfo info;
            if (collector_companion_ != nullptr) {
                info = collector_companion_->get_info();
            }
            write_diagnostic_log(
                config::LogLevel::Error,
                "Ranking snapshot stream stalled for " +
                    std::to_string(liveness_monitor_.last_ranking_stall_duration().count()) +
                    " ms while traffic ticks continue; monitor panel and taskbar rates are frozen "
                    "(collector pid=" +
                    std::to_string(info.process_id) + ", instance=" + info.instance_id +
                    ", state=" + std::string{lifecycle::to_string(info.state)} + ")");
            break;
        }
        case lifecycle::DataLivenessAction::RankingStallCleared:
            write_diagnostic_log(config::LogLevel::Info,
                                 "Ranking snapshot stream recovered (" +
                                     std::to_string(observation.ranking_frames_received) +
                                     " snapshots accepted)");
            break;
        case lifecycle::DataLivenessAction::RankingStallRestartRequested:
            write_diagnostic_log(
                config::LogLevel::Error,
                "Restarting collector: ranking snapshots stopped while traffic ticks continue");
            if (collector_companion_ != nullptr) {
                const bool restarted = collector_companion_->restart();
                write_diagnostic_log(restarted ? config::LogLevel::Info : config::LogLevel::Error,
                                     restarted ? "Collector restart completed"
                                               : "Collector restart failed");
            }
            break;
        case lifecycle::DataLivenessAction::CollectorUnavailable: {
            lifecycle::CollectorInfo info;
            if (collector_companion_ != nullptr) {
                info = collector_companion_->get_info();
            }
            write_diagnostic_log(
                config::LogLevel::Error,
                "Collector is not producing traffic (state=" +
                    std::string{lifecycle::to_string(info.state)} +
                    ", pid=" + std::to_string(info.process_id) + ", error=" +
                    (info.error_message.empty() ? std::string{"none"} : info.error_message) + ")");
            if (!latest_collector_status_.has_value()) {
                apply_collector_status(bridge::CollectorStatusDto{
                    .monotonic_ms = static_cast<std::uint64_t>(GetTickCount64()),
                    .etw_session_active = false,
                    .dropped_packets = 0U,
                    .active_pids = 0U,
                    .state = std::string{lifecycle::to_string(info.state)},
                    .process_id = info.process_id,
                    .instance_id = info.instance_id,
                    .is_elevated = false,
                    .last_error = info.error_message,
                });
            }
            break;
        }
        case lifecycle::DataLivenessAction::CollectorRestartRequested:
            write_diagnostic_log(
                config::LogLevel::Error,
                "Restarting collector: traffic stopped advancing, the collector is unavailable, or "
                "it reported an inactive ETW session");
            if (collector_companion_ != nullptr) {
                const bool restarted = collector_companion_->restart();
                write_diagnostic_log(restarted ? config::LogLevel::Info : config::LogLevel::Error,
                                     restarted ? "Collector restart completed"
                                               : "Collector restart failed");
            }
            break;
        }
    }
}

void ProductHost::warm_executable_icons() {
    std::vector<std::string> paths;
    if (traffic_history_store_) {
        paths = traffic_history_store_->collect_executable_paths();
    }
    if (collector_companion_) {
        for (const auto& app : collector_companion_->connected_applications().applications) {
            if (!app.executable_path.empty()) {
                paths.push_back(app.executable_path);
            }
        }
    }
    std::ranges::sort(paths);
    const auto unique_end = std::ranges::unique(paths).begin();
    paths.erase(unique_end, paths.end());

    std::size_t extracted_total = 0;
    std::size_t extracted_since_save = 0;
    for (const auto& path : paths) {
        if (icon_warmup_stop_.load()) {
            return;
        }
        if (!lifecycle::cached_executable_icon_data_uri(path).empty()) {
            continue;
        }
        if (!lifecycle::extract_executable_icon_data_uri(path).empty()) {
            ++extracted_total;
            ++extracted_since_save;
        }
        if (extracted_since_save >= 16U) {
            static_cast<void>(lifecycle::save_executable_icon_cache_if_dirty());
            extracted_since_save = 0;
        }
    }
    static_cast<void>(lifecycle::save_executable_icon_cache_if_dirty());
    if (!icon_warmup_stop_.load()) {
        write_diagnostic_log(config::LogLevel::Info,
                             "Icon cache warmed (" + std::to_string(extracted_total) + " new, " +
                                 std::to_string(lifecycle::executable_icon_cache_size()) +
                                 " cached)");
    }
    if (window_ != nullptr && !icon_warmup_stop_.load()) {
        window_->post_ui_task([this]() noexcept {
            if (!is_shutting_down_ && settings_surface_visible_) {
                push_traffic_history_to_settings(true);
            }
        });
    }
}

void ProductHost::ensure_window_presentation() {
    if (!coordinator_ || !window_ || window_->hwnd() == nullptr) {
        return;
    }
    if (!window_->has_tray_icon()) {
        static_cast<void>(window_->create_tray_icon());
    }
    bool monitors_changed = false;
    if (!coordinator_->state().is_dragging) {
        const auto live_monitors = platform::Win32Window::enumerate_monitors();
        if (live_monitors != coordinator_->monitors()) {
            coordinator_->update_monitors(live_monitors);
            monitors_changed = true;
        }
    }
    const auto& state = coordinator_->state();
    if (state.presentation_state == coordinator::PresentationState::TrayOnly ||
        state.is_fullscreen_hidden) {
        has_applied_window_geometry_ = false;
        return;
    }
    // TrackPopupMenu pumps the surface clock while the popup is on screen; reasserting the
    // topmost Z-order here would raise the panel above the menu being shown.
    if (state.is_context_menu_open) {
        return;
    }

    // The coordinator only pushes state on transitions, so an HWND hidden, minimized, moved or
    // de-topmosted by the shell, a fullscreen application, a DPI/display switch or a remote-desktop
    // tool would otherwise stay invisible until the next user interaction with the tray.
    std::string_view reason;
    if (!window_->is_presented()) {
        reason = "window hidden or minimized";
    } else if (state.is_topmost && !window_->is_topmost()) {
        reason = "topmost style lost";
    } else if (monitors_changed) {
        reason = "monitor geometry changed";
    } else if (has_applied_window_geometry_ && !state.is_dragging &&
               collapse_bounds_remaining_.count() == 0 &&
               panel_shrink_bounds_remaining_.count() == 0) {
        RECT actual{};
        const auto& expected = applied_window_geometry_;
        if (window_->get_bounds(&actual) &&
            (actual.left != expected.x_px || actual.top != expected.y_px ||
             (actual.right - actual.left) != expected.width_px ||
             (actual.bottom - actual.top) != expected.height_px)) {
            reason = "window bounds drifted";
        }
    }
    if (reason.empty()) {
        return;
    }

    apply_coordinator_state();
    if (state.is_topmost) {
        window_->set_topmost(true, true);
    }
    publish_surface_state();
    if (presentation_repair_log_cooldown_.count() == 0 ||
        reason != last_presentation_repair_reason_) {
        presentation_repair_log_cooldown_ = kPresentationRepairLogCooldown;
        last_presentation_repair_reason_.assign(reason);
        write_diagnostic_log(config::LogLevel::Info,
                             "Window presentation repaired: " + std::string(reason));
    }
}

void ProductHost::apply_coordinator_state() {
    if (!coordinator_ || !window_) {
        return;
    }
    const auto& state = coordinator_->state();
    window_->set_taskbar_visibility(false);
    if (state.presentation_state == coordinator::PresentationState::TrayOnly ||
        state.is_fullscreen_hidden) {
        collapse_bounds_remaining_ = std::chrono::milliseconds{0};
        panel_shrink_bounds_remaining_ = std::chrono::milliseconds{0};
        last_applied_presentation_state_ = state.presentation_state;
        has_applied_window_geometry_ = false;
        window_->clear_logical_hit_bounds();
        window_->set_click_through(false);
        window_->hide();
    } else {
        if (last_applied_presentation_state_ == coordinator::PresentationState::PanelVisible &&
            state.presentation_state == coordinator::PresentationState::CapsuleVisible &&
            !state.is_dragging) {
            collapse_bounds_remaining_ = system_prefers_reduced_motion()
                                             ? std::chrono::milliseconds{0}
                                             : kPanelCollapseBoundsDelay;
            panel_shrink_bounds_remaining_ = std::chrono::milliseconds{0};
        } else if (state.presentation_state != coordinator::PresentationState::CapsuleVisible ||
                   state.is_dragging) {
            collapse_bounds_remaining_ = std::chrono::milliseconds{0};
        }
        if (state.presentation_state != coordinator::PresentationState::PanelVisible ||
            state.is_dragging) {
            panel_shrink_bounds_remaining_ = std::chrono::milliseconds{0};
        }
        last_applied_presentation_state_ = state.presentation_state;
        window_->set_logical_hit_bounds(state.geometry.x_px, state.geometry.y_px,
                                        state.geometry.width_px, state.geometry.height_px);
        int window_x = state.geometry.x_px;
        const int window_y = state.geometry.y_px;
        int window_w = state.geometry.width_px;
        const int window_h = state.geometry.height_px;
        if (state.presentation_state == coordinator::PresentationState::CapsuleVisible &&
            !state.is_dragging) {
            if (const auto* mon = coordinator_->active_monitor(); mon != nullptr) {
                const auto canvas_w = static_cast<int>(std::round(
                    coordinator::DockCapsuleCoordinator::kDefaultPanelWidthDip * mon->dpi_scale()));
                if (state.anchor_side == config::DockSide::Right) {
                    window_x = (state.geometry.x_px + state.geometry.width_px) - canvas_w;
                }
                window_w = canvas_w;
            }
        }
        const bool is_collapsing =
            (state.presentation_state == coordinator::PresentationState::CapsuleVisible &&
             collapse_bounds_remaining_.count() > 0 && !state.is_dragging);
        const bool is_shrinking_panel =
            (state.presentation_state == coordinator::PresentationState::PanelVisible &&
             panel_shrink_bounds_remaining_.count() > 0 && !state.is_dragging);
        if (!is_collapsing && !is_shrinking_panel) {
            window_->set_bounds(window_x, window_y, window_w, window_h);
            applied_window_geometry_ = surface::WindowGeometry{
                .x_px = window_x,
                .y_px = window_y,
                .width_px = window_w,
                .height_px = window_h,
            };
            has_applied_window_geometry_ = true;
        }
        window_->set_click_through(state.is_click_through);
        window_->set_topmost(state.is_topmost);
        window_->show(SW_SHOWNOACTIVATE);
    }
    if (state.anchor_updated || state.pin_updated) {
        if (state.anchor_updated) {
            current_config_.floating.anchor_side = state.anchor_side;
            current_config_.floating.anchor_vertical_offset_dip = state.anchor_vertical_offset_dip;
            if (!state.anchor_monitor_id.empty()) {
                strncpy_s(current_config_.floating.anchor_monitor_id.data(),
                          current_config_.floating.anchor_monitor_id.size(),
                          state.anchor_monitor_id.c_str(), _TRUNCATE);
            }
        }
        if (state.pin_updated) {
            current_config_.floating.nfm_pinned = state.is_pinned;
        }
        coordinator_->clear_emitted_updates();
        static_cast<void>(config::SaveConfigFile(options_.config_file_path, current_config_,
                                                 config::ConfigDocumentKind::User));
        sync_native_surface_config();
        broadcast_to_all_bridges(
            [this](bridge::INativeBridge& b) { b.post_config_changed(current_config_); });
    }
}

void ProductHost::publish_surface_state() {
    if (!coordinator_) {
        return;
    }
    const auto& state = coordinator_->state();
    bridge::SurfaceKind surface = bridge::SurfaceKind::Capsule;
    switch (state.presentation_state) {
    case coordinator::PresentationState::TrayOnly:
        surface = bridge::SurfaceKind::Tray;
        break;
    case coordinator::PresentationState::PanelVisible:
        surface = bridge::SurfaceKind::Panel;
        break;
    case coordinator::PresentationState::CapsuleVisible:
    default:
        surface = bridge::SurfaceKind::Capsule;
        break;
    }
    last_published_surface_ = surface;
    if (native_surface_) {
        native_surface_->set_surface_state(surface::SurfaceVisibilityState{
            .presentation = state.is_fullscreen_hidden ? coordinator::PresentationState::TrayOnly
                                                       : state.presentation_state,
            .pinned = state.is_pinned,
            .dock_side = state.anchor_side,
            .auto_hidden = state.is_auto_hidden,
        });
        if (state.presentation_state != coordinator::PresentationState::TrayOnly &&
            !state.is_fullscreen_hidden) {
            static_cast<void>(native_surface_->render_if_needed());
        }
    }
}

void ProductHost::on_show_monitor() {
    if (coordinator_) {
        collapse_bounds_remaining_ = std::chrono::milliseconds{0};
        panel_shrink_bounds_remaining_ = std::chrono::milliseconds{0};
        coordinator_->show_monitor();
        apply_coordinator_state();
        if (window_ && window_->hwnd() != nullptr) {
            SetForegroundWindow(window_->hwnd());
        }
        publish_surface_state();
    } else if (window_) {
        window_->show();
    }
}

void ProductHost::on_hide_monitor() {
    if (settings_surface_visible_) {
        close_settings_window();
        return;
    }
    if (coordinator_) {
        coordinator_->show_capsule();
        apply_coordinator_state();
        publish_surface_state();
    } else if (window_) {
        window_->hide();
    }
}

void ProductHost::on_set_pin(bool pinned) {
    if (coordinator_) {
        current_config_.floating.nfm_pinned = pinned;
        coordinator_->set_pin(pinned);
        static_cast<void>(config::SaveConfigFile(options_.config_file_path, current_config_,
                                                 config::ConfigDocumentKind::User));
        apply_coordinator_state();
        broadcast_to_all_bridges(
            [this](bridge::INativeBridge& b) { b.post_config_changed(current_config_); });
        publish_surface_state();
    }
}

void ProductHost::on_context_menu_toggle_taskbar_monitor() {
    current_config_.display.show_taskbar_monitor = !current_config_.display.show_taskbar_monitor;
    static_cast<void>(config::SaveConfigFile(options_.config_file_path, current_config_,
                                             config::ConfigDocumentKind::User));
    apply_taskbar_monitor_config();
    broadcast_to_all_bridges(
        [this](bridge::INativeBridge& b) { b.post_config_changed(current_config_); });
}

void ProductHost::apply_taskbar_monitor_config() {
    if (!taskbar_speed_window_) {
        return;
    }
    taskbar_speed_window_->set_collector_connected(!is_collector_warning());
    taskbar_speed_window_->update_config(current_config_.display, current_config_.appearance.theme,
                                         current_config_.appearance.language);
    if (config::IsTaskbarMonitorActive(current_config_.display) && telemetry_sampler_) {
        taskbar_speed_window_->update_telemetry(telemetry_sampler_->sample());
    }
}

void ProductHost::apply_collector_status(const bridge::CollectorStatusDto& status) {
    latest_collector_status_ = status;
    if (!status.last_error.empty() && status.last_error != last_logged_collector_error_) {
        last_logged_collector_error_ = status.last_error;
        write_diagnostic_log(config::LogLevel::Error, "Collector error: " + status.last_error);
    } else if (status.last_error.empty()) {
        last_logged_collector_error_.clear();
    }
    if (status.dropped_packets > last_logged_dropped_packets_) {
        const auto delta = status.dropped_packets - last_logged_dropped_packets_;
        last_logged_dropped_packets_ = status.dropped_packets;
        write_diagnostic_log(config::LogLevel::Info,
                             "ETW packet drop detected (delta=" + std::to_string(delta) +
                                 ", total_dropped=" + std::to_string(status.dropped_packets) + ")");
    }
    if (native_surface_) {
        native_surface_->on_collector_status(status);
        sync_native_surface_height();
        static_cast<void>(native_surface_->render_if_needed());
    }
    if (taskbar_speed_window_) {
        taskbar_speed_window_->set_collector_connected(!is_collector_warning());
    }
    broadcast_to_all_bridges(
        [&status](bridge::INativeBridge& b) { b.post_collector_status(status); });
}

bool ProductHost::is_collector_warning() const noexcept {
    return latest_collector_status_.has_value() &&
           !bridge::is_collector_status_connected(*latest_collector_status_);
}

platform::ContextMenuOptions ProductHost::build_context_menu_options(
    surface::ScreenPoint screen_point, LANGID system_ui_language) const {
    const bool is_chinese =
        platform::resolve_chinese_locale(current_config_.appearance.language, system_ui_language);
    const bool is_running = collector_companion_ && collector_companion_->is_running();
    const bool is_pinned = coordinator_ ? coordinator_->state().is_pinned : false;
    const bool is_panel_visible = coordinator_ && coordinator_->state().presentation_state ==
                                                      coordinator::PresentationState::PanelVisible;
    return platform::ContextMenuOptions{
        .screen_x = screen_point.x_px,
        .screen_y = screen_point.y_px,
        .is_pinned = is_pinned,
        .is_panel_visible = is_panel_visible,
        .is_taskbar_monitor_visible = current_config_.display.show_taskbar_monitor,
        .can_retry_collector = !is_running,
        .is_chinese = is_chinese,
    };
}

void ProductHost::on_open_context_menu(int screen_x, int screen_y) {
    if (!window_ || !coordinator_) {
        return;
    }
    window_->show_context_menu(
        build_context_menu_options(surface::ScreenPoint{.x_px = screen_x, .y_px = screen_y}));
}

void ProductHost::on_resize_panel(int height_dip) {
    if (coordinator_) {
        const auto before = coordinator_->state().geometry;
        coordinator_->set_panel_height_dip(height_dip);
        const auto& after = coordinator_->state().geometry;
        if (after != before) {
            if (coordinator_->state().presentation_state ==
                    coordinator::PresentationState::PanelVisible &&
                !coordinator_->state().is_dragging && after.height_px < before.height_px &&
                after.x_px == before.x_px && after.y_px == before.y_px &&
                after.width_px == before.width_px) {
                panel_shrink_bounds_remaining_ = kPanelShrinkBoundsDelay;
            } else {
                panel_shrink_bounds_remaining_ = std::chrono::milliseconds{0};
            }
            apply_coordinator_state();
        }
    }
}
void ProductHost::on_resize_settings_window(int height_dip) {
    const int clamped_dip =
        std::clamp(height_dip, kSettingsSurfaceMinHeightDip, kSettingsSurfaceMaxHeightDip);
    const bool target_changed = (settings_height_dip_ != clamped_dip);
    settings_height_dip_ = clamped_dip;
    settings_route_heights_dip_[static_cast<std::size_t>(
        parse_settings_route(settings_active_route_))] = clamped_dip;
    if (!settings_window_ || settings_window_->hwnd() == nullptr) {
        settings_height_anim_.snap(static_cast<float>(clamped_dip));
        return;
    }
    const bool can_animate = settings_surface_visible_ && settings_webview_loaded_ &&
                             IsWindowVisible(settings_window_->hwnd()) != FALSE &&
                             !system_prefers_reduced_motion();
    if (!can_animate) {
        settings_height_anim_.snap(static_cast<float>(clamped_dip));
        sync_settings_window_bounds(false);
        return;
    }
    if (target_changed ||
        (!settings_height_anim_.is_active() &&
         std::fabs(settings_height_anim_.value() - static_cast<float>(clamped_dip)) >= 0.5F)) {
        settings_height_anim_.animate_to(surface::FloatTransitionSpec{
            .target = static_cast<float>(clamped_dip),
            .duration_ms = kSettingsHeightTransitionMs,
            .curve = surface::kEasePanelOut,
        });
    }
}
void ProductHost::on_set_settings_route(std::string_view route) {
    if (route.empty()) {
        return;
    }
    settings_active_route_.assign(to_route_string(parse_settings_route(route)));
}

void ProductHost::on_open_settings(std::string_view route) {
    const bool was_visible = settings_surface_visible_;
    if (!route.empty()) {
        const SettingsRouteKind kind = parse_settings_route(route);
        settings_active_route_.assign(to_route_string(kind));
        if (!was_visible || !settings_webview_loaded_) {
            const int cached_height = settings_route_heights_dip_[static_cast<std::size_t>(kind)];
            if (cached_height > 0) {
                settings_height_dip_ = cached_height;
                settings_height_anim_.snap(static_cast<float>(cached_height));
            }
        }
    } else if (settings_active_route_.empty()) {
        settings_active_route_ = "general";
    }
    settings_reclaim_remaining_ = std::chrono::milliseconds{0};
    settings_loading_elapsed_ = std::chrono::milliseconds{0};
    settings_loading_recovery_attempts_ = 0;
    settings_loading_failed_ = false;
    settings_surface_visible_ = true;
    if (window_ && window_->hwnd() != nullptr) {
        ensure_settings_window();
    }
}

void ProductHost::on_request_config() {
    publish_surface_state();
    if (settings_bridge_) {
        settings_bridge_->post_surface_changed(bridge::SurfaceChangedDto{
            .surface = bridge::SurfaceKind::Settings,
            .pinned = coordinator_ ? coordinator_->state().is_pinned : false,
            .dock_side = coordinator_ ? coordinator_->state().anchor_side : config::DockSide::Right,
            .auto_hidden = false,
            .route = settings_active_route_,
        });
        if (!settings_surface_visible_) {
            settings_bridge_->post_config_changed(current_config_);
            if (latest_collector_status_.has_value()) {
                settings_bridge_->post_collector_status(*latest_collector_status_);
            }
            if (app_updater_) {
                settings_bridge_->post_update_status(app_updater_->status());
            }
            if (collector_companion_) {
                settings_bridge_->post_connected_applications(
                    collector_companion_->connected_applications());
            }
        }
        if (traffic_history_store_) {
            settings_bridge_->post_traffic_history(
                traffic_history_store_->export_dto(current_config_.ranking.excluded_programs));
        }
    }
    broadcast_to_all_bridges([this](bridge::INativeBridge& b) {
        b.post_config_changed(current_config_);
        if (latest_collector_status_.has_value()) {
            b.post_collector_status(*latest_collector_status_);
        }
        if (app_updater_) {
            b.post_update_status(app_updater_->status());
        }
        if (collector_companion_) {
            b.post_connected_applications(collector_companion_->connected_applications());
        }
    });
}
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void ProductHost::on_update_setting(std::string_view key, std::string_view value_json) {
    yyjson_doc* doc = yyjson_read(value_json.data(), value_json.size(), 0);
    if (doc == nullptr) {
        if (settings_bridge_) {
            settings_bridge_->post_error(
                bridge::BridgeErrorDto{.code = std::string(bridge::to_error_code_string(
                                           bridge::BridgeErrorCode::InvalidSettingValue)),
                                       .message = "Failed to parse setting value JSON"});
        }
        return;
    }
    yyjson_val* val = yyjson_doc_get_root(doc);
    if (val == nullptr) {
        yyjson_doc_free(doc);
        if (settings_bridge_) {
            settings_bridge_->post_error(
                bridge::BridgeErrorDto{.code = std::string(bridge::to_error_code_string(
                                           bridge::BridgeErrorCode::InvalidSettingValue)),
                                       .message = "Empty setting value"});
        }
        return;
    }

    bool updated = false;
    bool theme_changed = false;
    bool locale_changed = false;
    std::string err_msg;

    auto check_int_range = [&](std::string_view name, std::int64_t v, std::int64_t min_v,
                               std::int64_t max_v, auto& out) -> bool {
        if (v < min_v || v > max_v) {
            err_msg = "Value " + std::to_string(v) + " out of allowed range [" +
                      std::to_string(min_v) + ", " + std::to_string(max_v) + "] for " +
                      std::string(name);
            return false;
        }
        out = static_cast<std::decay_t<decltype(out)>>(v);
        return true;
    };

    if (key == "startup.ui_at_login" || key == "general.uiAtLogin" || key == "uiAtLogin") {
        if (yyjson_is_bool(val)) {
            const bool desired_startup = yyjson_get_bool(val);
            const auto exe_path = platform::StartupRegistration::current_executable_path();
            const auto sync_res = platform::StartupRegistration::sync_login_startup(
                desired_startup, exe_path, options_.startup_options);
            if (!sync_res.success) {
                err_msg = sync_res.diagnostic_summary;
                write_diagnostic_log(config::LogLevel::Error, "Failed to update login startup: " +
                                                                  sync_res.diagnostic_summary);
            } else {
                current_config_.startup.ui_at_login = desired_startup;
                updated = true;
                write_diagnostic_log(config::LogLevel::Info, sync_res.diagnostic_summary);
            }
        } else {
            err_msg = "Expected boolean for ui_at_login";
        }
    } else if (key == "display.show_taskbar_monitor" || key == "general.showTaskbarMonitor" ||
               key == "showTaskbarMonitor") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_monitor = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_monitor";
        }
    } else if (key == "display.show_taskbar_speed" || key == "general.showTaskbarSpeed" ||
               key == "showTaskbarSpeed") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_speed = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_speed";
        }
    } else if (key == "display.show_taskbar_cpu_usage" || key == "general.showTaskbarCpuUsage" ||
               key == "showTaskbarCpuUsage") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_cpu_usage = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_cpu_usage";
        }
    } else if (key == "display.show_taskbar_cpu_temp" || key == "general.showTaskbarCpuTemp" ||
               key == "showTaskbarCpuTemp") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_cpu_temp = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_cpu_temp";
        }
    } else if (key == "display.show_taskbar_cpu_power" || key == "general.showTaskbarCpuPower" ||
               key == "showTaskbarCpuPower") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_cpu_power = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_cpu_power";
        }
    } else if (key == "display.show_taskbar_memory_usage" ||
               key == "general.showTaskbarMemoryUsage" || key == "showTaskbarMemoryUsage") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_memory_usage = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_memory_usage";
        }
    } else if (key == "display.show_taskbar_gpu_usage" || key == "general.showTaskbarGpuUsage" ||
               key == "showTaskbarGpuUsage") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_gpu_usage = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_gpu_usage";
        }
    } else if (key == "display.show_taskbar_gpu_memory" || key == "general.showTaskbarGpuMemory" ||
               key == "showTaskbarGpuMemory") {
        if (yyjson_is_bool(val)) {
            current_config_.display.show_taskbar_gpu_memory = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_taskbar_gpu_memory";
        }
    } else if (key == "appearance.theme" || key == "theme") {
        if (yyjson_is_str(val)) {
            std::string_view str = yyjson_get_str(val);
            if (str == "system") {
                current_config_.appearance.theme = config::ThemeMode::System;
                updated = true;
                theme_changed = true;
            } else if (str == "light") {
                current_config_.appearance.theme = config::ThemeMode::Light;
                updated = true;
                theme_changed = true;
            } else if (str == "dark") {
                current_config_.appearance.theme = config::ThemeMode::Dark;
                updated = true;
                theme_changed = true;
            } else {
                err_msg = "Invalid theme: " + std::string(str);
            }
        } else {
            err_msg = "Expected string for theme";
        }
    } else if (key == "appearance.language" || key == "language") {
        if (yyjson_is_str(val)) {
            std::string_view str = yyjson_get_str(val);
            if (str == "system") {
                current_config_.appearance.language = config::LanguageMode::System;
                updated = true;
                locale_changed = true;
            } else if (str == "english") {
                current_config_.appearance.language = config::LanguageMode::English;
                updated = true;
                locale_changed = true;
            } else if (str == "simplified_chinese") {
                current_config_.appearance.language = config::LanguageMode::SimplifiedChinese;
                updated = true;
                locale_changed = true;
            } else {
                err_msg = "Invalid language: " + std::string(str);
            }
        } else {
            err_msg = "Expected string for language";
        }
    } else if (key == "floating.capsule_width_dip" || key == "capsule.widthDip" ||
               key == "capsuleWidthDip") {
        if (yyjson_is_int(val)) {
            updated = check_int_range(key, yyjson_get_sint(val), config::kMinimumCapsuleWidthDip,
                                      config::kMaximumCapsuleWidthDip,
                                      current_config_.floating.capsule_width_dip);
        } else {
            err_msg = "Expected integer for capsule_width_dip";
        }
    } else if (key == "floating.capsule_height_dip" || key == "capsule.heightDip" ||
               key == "capsuleHeightDip") {
        if (yyjson_is_int(val)) {
            updated = check_int_range(key, yyjson_get_sint(val), config::kMinimumCapsuleHeightDip,
                                      config::kMaximumCapsuleHeightDip,
                                      current_config_.floating.capsule_height_dip);
        } else {
            err_msg = "Expected integer for capsule_height_dip";
        }
    } else if (key == "floating.capsule_end_rounding_dip" || key == "capsule.endRoundingDip" ||
               key == "capsuleEndRoundingDip") {
        if (yyjson_is_int(val)) {
            updated =
                check_int_range(key, yyjson_get_sint(val), config::kMinimumCapsuleEndRoundingDip,
                                config::kMaximumCapsuleEndRoundingDip,
                                current_config_.floating.capsule_end_rounding_dip);
        } else {
            err_msg = "Expected integer for capsule_end_rounding_dip";
        }
    } else if (key == "floating.capsule_rate_mapping" || key == "capsule.rateMapping" ||
               key == "capsuleRateMapping") {
        if (yyjson_is_str(val)) {
            const std::string_view str = yyjson_get_str(val);
            if (str == "linear") {
                current_config_.floating.capsule_rate_mapping = config::CapsuleRateMapping::Linear;
                updated = true;
            } else if (str == "logarithmic") {
                current_config_.floating.capsule_rate_mapping =
                    config::CapsuleRateMapping::Logarithmic;
                updated = true;
            } else {
                err_msg = "Invalid capsule_rate_mapping: " + std::string(str);
            }
        } else {
            err_msg = "Expected string for capsule_rate_mapping";
        }
    } else if (key == "interaction.hover_delay_ms" || key == "capsule.hoverDelayMs" ||
               key == "hoverDelayMs") {
        if (yyjson_is_int(val)) {
            std::int64_t ms = 0;
            if (check_int_range(key, yyjson_get_sint(val), config::kMinimumHoverDelay.count(),
                                config::kMaximumHoverDelay.count(), ms)) {
                current_config_.interaction.hover_delay = std::chrono::milliseconds{ms};
                updated = true;
            }
        } else {
            err_msg = "Expected integer for hover_delay_ms";
        }
    } else if (key == "floating.anchor_side" || key == "capsule.anchorSide" ||
               key == "anchorSide") {
        if (yyjson_is_str(val)) {
            std::string_view str = yyjson_get_str(val);
            if (str == "left") {
                current_config_.floating.anchor_side = config::DockSide::Left;
                updated = true;
            } else if (str == "right") {
                current_config_.floating.anchor_side = config::DockSide::Right;
                updated = true;
            } else {
                err_msg = "Invalid anchor_side: " + std::string(str);
            }
        } else {
            err_msg = "Expected string for anchor_side";
        }
    } else if (key == "floating.anchor_vertical_offset_dip" ||
               key == "capsule.anchorVerticalOffsetDip" || key == "anchorVerticalOffsetDip") {
        if (yyjson_is_int(val)) {
            updated = check_int_range(key, yyjson_get_sint(val), 0, 100000,
                                      current_config_.floating.anchor_vertical_offset_dip);
        } else {
            err_msg = "Expected integer for anchor_vertical_offset_dip";
        }
    } else if (key == "floating.auto_hide_enabled" || key == "capsule.autoHideEnabled" ||
               key == "autoHideEnabled") {
        if (yyjson_is_bool(val)) {
            current_config_.floating.auto_hide_enabled = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for auto_hide_enabled";
        }
    } else if (key == "floating.auto_hide_delay_ms" || key == "capsule.autoHideDelayMs" ||
               key == "autoHideDelayMs") {
        if (yyjson_is_int(val)) {
            current_config_.floating.auto_hide_delay = std::chrono::milliseconds{500};
            updated = true;
        } else {
            err_msg = "Expected integer for auto_hide_delay_ms";
        }
    } else if (key == "floating.download_color_hex" || key == "capsule.downloadColorHex" ||
               key == "downloadColorHex") {
        if (yyjson_is_str(val)) {
            std::string_view str = yyjson_get_str(val);
            if (str.size() == 7U && str.front() == '#') {
                current_config_.floating.download_color_hex.fill('\0');
                std::ranges::copy(str, current_config_.floating.download_color_hex.begin());
                updated = true;
            } else {
                err_msg = "Invalid download_color_hex";
            }
        } else {
            err_msg = "Expected string for download_color_hex";
        }
    } else if (key == "floating.upload_color_hex" || key == "capsule.uploadColorHex" ||
               key == "uploadColorHex") {
        if (yyjson_is_str(val)) {
            std::string_view str = yyjson_get_str(val);
            if (str.size() == 7U && str.front() == '#') {
                current_config_.floating.upload_color_hex.fill('\0');
                std::ranges::copy(str, current_config_.floating.upload_color_hex.begin());
                updated = true;
            } else {
                err_msg = "Invalid upload_color_hex";
            }
        } else {
            err_msg = "Expected string for upload_color_hex";
        }
    } else if (key == "floating.nfm_pinned" || key == "monitor.pinned" || key == "pinned" ||
               key == "nfmPinned") {
        if (yyjson_is_bool(val)) {
            current_config_.floating.nfm_pinned = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for nfm_pinned";
        }
    } else if (key == "interaction.dismiss_delay_ms" || key == "monitor.dismissDelayMs" ||
               key == "dismissDelayMs") {
        if (yyjson_is_int(val)) {
            std::int64_t ms = 0;
            if (check_int_range(key, yyjson_get_sint(val), config::kMinimumDismissDelay.count(),
                                config::kMaximumDismissDelay.count(), ms)) {
                current_config_.interaction.dismiss_delay = std::chrono::milliseconds{ms};
                updated = true;
            }
        } else {
            err_msg = "Expected integer for dismiss_delay_ms";
        }
    } else if (key == "floating.opacity_percent" || key == "monitor.opacityPercent" ||
               key == "opacityPercent") {
        if (yyjson_is_int(val)) {
            std::int64_t pct = 0;
            if (check_int_range(key, yyjson_get_sint(val), config::kMinimumOpacityPercent,
                                config::kMaximumOpacityPercent, pct)) {
                current_config_.floating.opacity_percent = static_cast<std::uint8_t>(pct);
                updated = true;
            }
        } else {
            err_msg = "Expected integer for opacity_percent";
        }
    } else if (key == "floating.blur_strength_percent" || key == "monitor.blurStrengthPercent" ||
               key == "blurStrengthPercent") {
        if (yyjson_is_int(val)) {
            std::int64_t pct = 0;
            if (check_int_range(key, yyjson_get_sint(val), config::kMinimumBlurStrengthPercent,
                                config::kMaximumBlurStrengthPercent, pct)) {
                current_config_.floating.blur_strength_percent = static_cast<std::uint8_t>(pct);
                updated = true;
            }
        } else {
            err_msg = "Expected integer for blur_strength_percent";
        }
    } else if (key == "floating.show_capsule_border" || key == "capsule.showCapsuleBorder" ||
               key == "showCapsuleBorder") {
        if (yyjson_is_bool(val)) {
            current_config_.floating.show_capsule_border = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for show_capsule_border";
        }
    } else if (key == "floating.ignore_hover_when_fullscreen" ||
               key == "capsule.ignoreHoverWhenFullscreen" ||
               key == "monitor.ignoreHoverWhenFullscreen" || key == "ignoreHoverWhenFullscreen") {
        if (yyjson_is_bool(val)) {
            current_config_.floating.ignore_hover_when_fullscreen = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for ignore_hover_when_fullscreen";
        }
    } else if (key == "floating.hide_capsule_when_fullscreen" ||
               key == "capsule.hideCapsuleWhenFullscreen" ||
               key == "monitor.hideCapsuleWhenFullscreen" || key == "hideCapsuleWhenFullscreen") {
        if (yyjson_is_bool(val)) {
            current_config_.floating.hide_capsule_when_fullscreen = yyjson_get_bool(val);
            updated = true;
        } else {
            err_msg = "Expected boolean for hide_capsule_when_fullscreen";
        }
    } else if (key == "ranking.top_n" || key == "ranking.topN" || key == "topN") {
        if (yyjson_is_int(val)) {
            std::int64_t n = 0;
            if (check_int_range(key, yyjson_get_sint(val), config::kMinimumTopN,
                                config::kMaximumTopN, n)) {
                current_config_.ranking.top_n = static_cast<std::uint8_t>(n);
                updated = true;
            }
        } else {
            err_msg = "Expected integer for top_n";
        }
    } else if (key == "ranking.excluded_programs" || key == "ranking.excludedPrograms" ||
               key == "excludedPrograms") {
        if (yyjson_is_arr(val)) {
            const auto count = yyjson_arr_size(val);
            if (count > config::kMaximumExcludedPrograms) {
                err_msg = "excluded_programs exceeds maximum count";
            } else {
                std::vector<std::string> next_list;
                next_list.reserve(count);
                bool valid_items = true;
                for (std::size_t idx = 0U; idx < count; ++idx) {
                    auto* item = yyjson_arr_get(val, idx);
                    if (!yyjson_is_str(item)) {
                        err_msg = "Expected string items in excluded_programs";
                        valid_items = false;
                        break;
                    }
                    std::string_view item_str{yyjson_get_str(item), yyjson_get_len(item)};
                    while (!item_str.empty() &&
                           (item_str.front() == ' ' || item_str.front() == '\t')) {
                        item_str.remove_prefix(1U);
                    }
                    while (!item_str.empty() &&
                           (item_str.back() == ' ' || item_str.back() == '\t')) {
                        item_str.remove_suffix(1U);
                    }
                    if (item_str.empty()) {
                        continue;
                    }
                    if (item_str.size() > config::kMaximumExcludedProgramBytes) {
                        err_msg = "Excluded program item exceeds maximum length";
                        valid_items = false;
                        break;
                    }
                    const std::string entry{item_str};
                    const bool duplicate =
                        std::ranges::any_of(next_list, [&](const std::string& existing) {
                            return lifecycle::is_application_excluded(
                                existing, existing, existing, std::vector<std::string>{entry});
                        });
                    if (!duplicate) {
                        next_list.push_back(entry);
                    }
                }
                if (valid_items) {
                    current_config_.ranking.excluded_programs = std::move(next_list);
                    if (collector_companion_) {
                        collector_companion_->set_excluded_programs(
                            current_config_.ranking.excluded_programs);
                    }
                    if (latest_ranking_snapshot_.has_value()) {
                        auto& snap = *latest_ranking_snapshot_;
                        std::uint64_t excl_dl = 0U;
                        std::uint64_t excl_ul = 0U;
                        std::vector<bridge::RankingAppDto> kept;
                        kept.reserve(snap.applications.size());
                        for (const auto& app : snap.applications) {
                            if (lifecycle::is_application_excluded(
                                    app.id, app.executable_path, app.display_name,
                                    current_config_.ranking.excluded_programs)) {
                                excl_dl += app.download_bytes_per_sec;
                                excl_ul += app.upload_bytes_per_sec;
                            } else {
                                kept.push_back(app);
                            }
                        }
                        snap.total_download_bytes_per_sec =
                            snap.total_download_bytes_per_sec > excl_dl
                                ? snap.total_download_bytes_per_sec - excl_dl
                                : 0U;
                        snap.total_upload_bytes_per_sec =
                            snap.total_upload_bytes_per_sec > excl_ul
                                ? snap.total_upload_bytes_per_sec - excl_ul
                                : 0U;
                        snap.applications = std::move(kept);
                        if (native_surface_) {
                            native_surface_->on_ranking_snapshot(snap);
                            sync_native_surface_height();
                            static_cast<void>(native_surface_->render_if_needed());
                        }
                    }
                    updated = true;
                    if (traffic_history_store_ && settings_bridge_) {
                        settings_bridge_->post_traffic_history(traffic_history_store_->export_dto(
                            current_config_.ranking.excluded_programs));
                    }
                }
            }
        } else {
            err_msg = "Expected array of strings for excluded_programs";
        }
    } else {
        err_msg = "Unknown or disallowed setting key: " + std::string(key);
    }

    yyjson_doc_free(doc);

    if (!updated) {
        if (settings_bridge_) {
            settings_bridge_->post_error(
                bridge::BridgeErrorDto{.code = std::string(bridge::to_error_code_string(
                                           bridge::BridgeErrorCode::InvalidSettingValue)),
                                       .message = err_msg});
        }
        return;
    }

    // Persist configuration atomically
    const auto save_res = config::SaveConfigFile(options_.config_file_path, current_config_,
                                                 config::ConfigDocumentKind::User);
    if (!save_res.saved && save_res.error.has_value()) {
        write_diagnostic_log(config::LogLevel::Error,
                             "Failed to persist configuration: " + save_res.error->detail +
                                 " (win32_error=" + std::to_string(save_res.error->system_error) +
                                 ")");
    }

    if (theme_changed) {
        std::string theme_str = "System";
        if (current_config_.appearance.theme == config::ThemeMode::Light) {
            theme_str = "Light";
        } else if (current_config_.appearance.theme == config::ThemeMode::Dark) {
            theme_str = "Dark";
        }
        broadcast_to_all_bridges([&theme_str](bridge::INativeBridge& b) {
            b.post_theme_changed(bridge::ThemeChangedDto{.theme = theme_str});
        });
    }
    if (locale_changed) {
        std::string locale_str = "System";
        if (current_config_.appearance.language == config::LanguageMode::English) {
            locale_str = "English";
        } else if (current_config_.appearance.language == config::LanguageMode::SimplifiedChinese) {
            locale_str = "SimplifiedChinese";
        }
        broadcast_to_all_bridges([&locale_str](bridge::INativeBridge& b) {
            b.post_locale_changed(bridge::LocaleChangedDto{.locale = locale_str});
        });
    }

    if (coordinator_) {
        coordinator_->update_config(current_config_);
        apply_coordinator_state();
        publish_surface_state();
    }
    sync_native_surface_config();
    sync_native_surface_height();
    if (native_surface_) {
        static_cast<void>(native_surface_->render_if_needed());
    }
    apply_settings_window_chrome();
    apply_taskbar_monitor_config();

    // Broadcast authoritative snapshot
    broadcast_to_all_bridges(
        [this](bridge::INativeBridge& b) { b.post_config_changed(current_config_); });
}

void ProductHost::on_retry_collector() {
    if (collector_companion_) {
        collector_companion_->restart();
    }
}

void ProductHost::on_restart_collector() {
    if (collector_companion_) {
        collector_companion_->restart();
    }
}

void ProductHost::on_minimize_window() {
    if (window_) {
        window_->show(SW_MINIMIZE);
    }
}

void ProductHost::on_toggle_maximize() {
    if (window_ != nullptr && window_->hwnd() != nullptr) {
        if (IsZoomed(window_->hwnd()) != 0) {
            ShowWindow(window_->hwnd(), SW_RESTORE);
        } else {
            ShowWindow(window_->hwnd(), SW_MAXIMIZE);
        }
    }
}

void ProductHost::on_start_window_drag() {
    if (window_ == nullptr || window_->hwnd() == nullptr) {
        return;
    }
    POINT pt{};
    if (GetCursorPos(&pt) == FALSE) {
        return;
    }
    if (settings_window_ && settings_window_->hwnd() != nullptr &&
        IsWindowVisible(settings_window_->hwnd()) != FALSE) {
        RECT settings_rc{};
        if (GetWindowRect(settings_window_->hwnd(), &settings_rc) != FALSE &&
            PtInRect(&settings_rc, pt) != FALSE) {
            settings_window_->begin_interactive_drag();
            if (settings_listener_) {
                settings_listener_->on_surface_pointer_down(
                    surface::ScreenPoint{.x_px = pt.x, .y_px = pt.y});
            }
            return;
        }
    }
    if (coordinator_) {
        if (collapse_bounds_remaining_.count() > 0) {
            collapse_bounds_remaining_ = std::chrono::milliseconds{0};
            apply_coordinator_state();
        }
        window_->begin_interactive_drag();
        coordinator_->on_pointer_down_capsule(surface::ScreenPoint{.x_px = pt.x, .y_px = pt.y});
    }
}

void ProductHost::on_exit_app() {
    shutdown();
}

void ProductHost::on_set_theme(std::string_view theme) {
    const std::string t_str(theme);
    broadcast_to_all_bridges([&t_str](bridge::INativeBridge& b) {
        b.post_theme_changed(bridge::ThemeChangedDto{.theme = t_str});
    });
}

void ProductHost::on_set_locale(std::string_view locale) {
    std::optional<config::LanguageMode> next_mode;
    std::string normalized_locale(locale);
    if (locale == "System" || locale == "system") {
        next_mode = config::LanguageMode::System;
        normalized_locale = "System";
    } else if (locale == "English" || locale == "english") {
        next_mode = config::LanguageMode::English;
        normalized_locale = "English";
    } else if (locale == "SimplifiedChinese" || locale == "simplified_chinese") {
        next_mode = config::LanguageMode::SimplifiedChinese;
        normalized_locale = "SimplifiedChinese";
    }

    if (next_mode.has_value() && current_config_.appearance.language != *next_mode) {
        current_config_.appearance.language = *next_mode;
        if (!options_.config_file_path.empty()) {
            const auto save_res = config::SaveConfigFile(options_.config_file_path, current_config_,
                                                         config::ConfigDocumentKind::User);
            if (!save_res.saved && save_res.error.has_value()) {
                write_diagnostic_log(
                    config::LogLevel::Error,
                    "Failed to persist configuration: " + save_res.error->detail +
                        " (win32_error=" + std::to_string(save_res.error->system_error) + ")");
            }
        }
        apply_taskbar_monitor_config();
        sync_native_surface_config();
        if (native_surface_) {
            static_cast<void>(native_surface_->render_if_needed());
        }
    }

    const bool has_mode = next_mode.has_value();
    broadcast_to_all_bridges([&normalized_locale, this, has_mode](bridge::INativeBridge& b) {
        b.post_locale_changed(bridge::LocaleChangedDto{.locale = normalized_locale});
        if (has_mode) {
            b.post_config_changed(current_config_);
        }
    });
}

std::filesystem::path ProductHost::log_directory_path() const {
    return logger_.log_directory();
}

void ProductHost::write_diagnostic_log(config::LogLevel level,
                                       std::string_view message) const noexcept {
    logger_.write(current_config_.diagnostics.log_level, level, message);
}

void ProductHost::on_open_log_directory() {
    const std::filesystem::path log_dir = log_directory_path();
    std::error_code ec;
    std::filesystem::create_directories(log_dir, ec);
    const std::filesystem::path target_dir =
        std::filesystem::exists(log_dir, ec) ? log_dir : log_dir.parent_path();
    static_cast<void>(
        ShellExecuteW(nullptr, L"open", target_dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
}

void ProductHost::on_check_for_update() {
    if (app_updater_) {
        app_updater_->check_for_updates_async();
    }
}

void ProductHost::on_download_and_apply_update() {
    if (app_updater_) {
        app_updater_->download_and_apply_async();
    }
}
void ProductHost::on_request_connected_applications() {
    if (!collector_companion_) {
        return;
    }
    const auto dto = collector_companion_->connected_applications();
    broadcast_to_all_bridges(
        [&dto](bridge::INativeBridge& b) { b.post_connected_applications(dto); });
}
void ProductHost::on_request_traffic_history() {
    if (!traffic_history_store_) {
        return;
    }
    const auto dto = traffic_history_store_->export_dto(current_config_.ranking.excluded_programs);
    broadcast_to_all_bridges([&dto](bridge::INativeBridge& b) { b.post_traffic_history(dto); });
}
void ProductHost::on_browse_excluded_program() {
    IFileOpenDialog* dialog = nullptr;
    const HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || dialog == nullptr) {
        return;
    }
    DWORD flags = 0;
    if (SUCCEEDED(dialog->GetOptions(&flags))) {
        static_cast<void>(dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                                             FOS_PATHMUSTEXIST));
    }
    const bool is_zh = platform::resolve_chinese_locale(current_config_.appearance.language);
    const COMDLG_FILTERSPEC filter_specs[] = {
        {is_zh ? L"可执行程序 (*.exe)" : L"Executable Files (*.exe)", L"*.exe"},
        {is_zh ? L"所有文件 (*.*)" : L"All Files (*.*)", L"*.*"},
    };
    static_cast<void>(dialog->SetFileTypes(2U, filter_specs));
    static_cast<void>(dialog->SetFileTypeIndex(1U));
    static_cast<void>(dialog->SetTitle(is_zh ? L"选择要排除的程序" : L"Select Program to Exclude"));

    HWND owner_hwnd = nullptr;
    if (settings_window_ && settings_window_->hwnd() != nullptr &&
        IsWindowVisible(settings_window_->hwnd()) != FALSE) {
        owner_hwnd = settings_window_->hwnd();
    } else if (window_) {
        owner_hwnd = window_->hwnd();
    }

    if (SUCCEEDED(dialog->Show(owner_hwnd))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
            PWSTR file_path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &file_path)) &&
                file_path != nullptr) {
                const std::filesystem::path chosen_path(file_path);
                CoTaskMemFree(file_path);
                const auto u8_name = chosen_path.filename().u8string();
                std::string exe_name(reinterpret_cast<const char*>(u8_name.data()), u8_name.size());
                if (!exe_name.empty() && current_config_.ranking.excluded_programs.size() <
                                             config::kMaximumExcludedPrograms) {
                    const bool already = std::ranges::any_of(
                        current_config_.ranking.excluded_programs,
                        [&](const std::string& existing) {
                            return lifecycle::is_application_excluded(
                                existing, existing, existing, std::vector<std::string>{exe_name});
                        });
                    if (!already) {
                        current_config_.ranking.excluded_programs.push_back(exe_name);
                        if (collector_companion_) {
                            collector_companion_->set_excluded_programs(
                                current_config_.ranking.excluded_programs);
                        }
                        static_cast<void>(config::SaveConfigFile(options_.config_file_path,
                                                                 current_config_,
                                                                 config::ConfigDocumentKind::User));
                        broadcast_to_all_bridges([this](bridge::INativeBridge& b) {
                            b.post_config_changed(current_config_);
                        });
                        if (traffic_history_store_) {
                            const auto hist_dto = traffic_history_store_->export_dto(
                                current_config_.ranking.excluded_programs);
                            broadcast_to_all_bridges([&hist_dto](bridge::INativeBridge& b) {
                                b.post_traffic_history(hist_dto);
                            });
                        }
                    }
                }
            }
            item->Release();
        }
    }
    dialog->Release();
}
} // namespace nfm::host::app
