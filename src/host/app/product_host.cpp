#include "network_flow_monitor/host/app/product_host.h"

#include "network_flow_monitor/build/dependencies.h"
#include "network_flow_monitor/collector/collector_log.h"
#include "network_flow_monitor/config/config_paths.h"
#include "network_flow_monitor/config/config_validation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tuple>
#include <utility>

namespace nfm::host::app {
namespace {

constexpr int kSettingsMinHDip = surface::NativeSettingsWindow::kMinHeightDip;
constexpr int kSettingsMaxHDip = surface::NativeSettingsWindow::kMaxHeightDip;
constexpr float kSettingsHeightMs = 200.0F;
constexpr int kSettingsFallbackPx = 120;
constexpr int kSettingsWidthDip = surface::NativeSettingsWindow::kFixedWidthDip;
constexpr std::chrono::milliseconds kCollapseDelay{280};
constexpr std::chrono::milliseconds kShrinkDelay{240};
constexpr std::chrono::milliseconds kFullscreenPoll{250};
constexpr std::chrono::milliseconds kHistoryAutoSave{30'000};
constexpr std::chrono::milliseconds kRepairCooldown{30'000};
constexpr std::wstring_view kCollectorLogFileName = L"nfm-collector.log";

// Releases before 0.4.0 split the runtime into NetworkFlowMonitor.exe, nfm-collector.exe and a
// WebView2 ui/ directory, and their updater still validates that legacy layout before staging the
// 0.4.x archive. Clean those artifacts (including the compatibility copies carried by the archive)
// once the single-process runtime has taken over.
bool remove_legacy_runtime_artifacts(const std::filesystem::path& exe_path) {
    if (exe_path.empty()) {
        return false;
    }
    const auto root = exe_path.parent_path();
    std::error_code ec;
    bool removed = false;
    if (std::filesystem::remove(root / L"nfm-collector.exe", ec) && !ec) {
        removed = true;
    }
    ec.clear();
    if (std::filesystem::remove_all(root / L"ui", ec) > 0U && !ec) {
        removed = true;
    }
    ec.clear();
    if (std::filesystem::remove_all(root / L"data" / L"webview2", ec) > 0U && !ec) {
        removed = true;
    }
    return removed;
}

[[nodiscard]] bool system_prefers_reduced_motion() noexcept {
    BOOL enabled = TRUE;
    return ::SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0U, &enabled, 0U) != FALSE &&
           enabled == FALSE;
}

class SettingsWindowListener final : public platform::IWindowEventListener {
  public:
    explicit SettingsWindowListener(ProductHost& host) noexcept : host_(host) {}
    void set_hwnd(HWND hwnd) noexcept {
        hwnd_ = hwnd;
    }

    void on_window_created(HWND /*hwnd*/) override {}
    void on_window_destroyed() override {}
    void on_window_close_requested() override {
        host_.close_settings();
    }
    void on_window_size_changed(int w, int h) override {
        if (auto* s = host_.settings_surface()) {
            s->on_resized({w, h});
        }
    }
    void on_window_dpi_changed(std::uint32_t dpi, const RECT* /*suggested*/) override {
        if (auto* s = host_.settings_surface()) {
            s->on_dpi_changed(dpi);
        }
    }
    bool on_window_paint(HWND hwnd) override {
        auto* s = host_.settings_surface();
        return s != nullptr && s->on_paint(hwnd);
    }
    void on_surface_pointer_leave() override {
        if (auto* s = host_.settings_surface()) {
            s->on_pointer_leave();
        }
    }
    void on_surface_pointer_move(surface::ScreenPoint p) override {
        with_client(p, [](auto* s, auto cp) { s->on_pointer_move_px(cp); });
    }
    void on_surface_pointer_down(surface::ScreenPoint p) override {
        with_client(p, [](auto* s, auto cp) { s->on_pointer_down_px(cp); });
    }
    void on_surface_pointer_up(surface::ScreenPoint p) override {
        with_client(p, [](auto* s, auto cp) { s->on_pointer_up_px(cp); });
    }
    void on_mouse_wheel(surface::ScreenPoint p, int delta) override {
        with_client(p, [delta](auto* s, auto cp) { s->on_mouse_wheel(cp, delta); });
    }
    void on_char(wchar_t ch) override {
        if (auto* s = host_.settings_surface()) {
            s->on_char(ch);
        }
    }
    bool on_key_down(std::uint32_t vk) override {
        if (auto* s = host_.settings_surface()) {
            s->on_key_down(vk);
            return vk != VK_ESCAPE;
        }
        return false;
    }
    HCURSOR on_set_cursor() override {
        auto* s = host_.settings_surface();
        return s != nullptr ? s->desired_cursor() : nullptr;
    }

  private:
    template <typename Fn> void with_client(surface::ScreenPoint p, Fn&& fn) {
        if (auto* s = host_.settings_surface(); s != nullptr && hwnd_ != nullptr) {
            POINT pt{p.x_px, p.y_px};
            if (::ScreenToClient(hwnd_, &pt) != FALSE) {
                std::forward<Fn>(fn)(s, surface::ClientPointPx{pt.x, pt.y});
            }
        }
    }

    ProductHost& host_;
    HWND hwnd_{nullptr};
};

} // namespace

SettingsWindowBoundsPx compute_settings_window_bounds(
    const SettingsWindowSizeRequest& req) noexcept {
    const double sc = (std::isfinite(req.effective_scale) && req.effective_scale > 0.0)
                          ? req.effective_scale
                          : 1.0;
    int w = std::max(1, static_cast<int>(std::lround(static_cast<double>(req.width_dip) * sc)));
    int h = std::max(1, static_cast<int>(std::lround(static_cast<double>(req.height_dip) * sc)));
    int x = req.anchor_origin_px ? req.anchor_origin_px->x_px : kSettingsFallbackPx;
    int y = req.anchor_origin_px ? req.anchor_origin_px->y_px : kSettingsFallbackPx;
    if (req.has_work_area && req.work_area.work_width_px() > 0 &&
        req.work_area.work_height_px() > 0) {
        w = std::min(w, req.work_area.work_width_px());
        h = std::min(h, req.work_area.work_height_px());
        if (req.anchor_origin_px) {
            x = std::clamp(req.anchor_origin_px->x_px, req.work_area.work_left_px,
                           req.work_area.work_right_px - w);
            y = std::clamp(req.anchor_origin_px->y_px, req.work_area.work_top_px,
                           req.work_area.work_bottom_px - h);
        } else {
            x = req.work_area.work_left_px + ((req.work_area.work_width_px() - w) / 2);
            y = req.work_area.work_top_px + ((req.work_area.work_height_px() - h) / 2);
        }
    }
    return {x, y, w, h};
}

ProductHost::ProductHost(ProductHostOptions options)
    : options_(std::move(options)), current_config_(config::DefaultAppConfig()) {
    const auto exe = platform::StartupRegistration::current_executable_path();
    const auto exe_dir = exe.parent_path();

    if (options_.config_file_path.empty()) {
        options_.config_file_path = config::PortableConfigPath(exe);
        const auto legacy = config::LegacyRootConfigPath(exe);
        const DWORD dst_a = ::GetFileAttributesW(options_.config_file_path.c_str());
        const DWORD leg_a = ::GetFileAttributesW(legacy.c_str());
        if (dst_a == INVALID_FILE_ATTRIBUTES && leg_a != INVALID_FILE_ATTRIBUTES &&
            (leg_a & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
            static_cast<void>(::SHCreateDirectoryExW(
                nullptr, options_.config_file_path.parent_path().c_str(), nullptr));
            static_cast<void>(::MoveFileExW(legacy.c_str(), options_.config_file_path.c_str(),
                                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
        }
    }
    const auto cfg_dir = options_.config_file_path.parent_path();
    if (options_.traffic_history_file_path.empty()) {
        options_.traffic_history_file_path = !cfg_dir.empty()
                                                 ? (cfg_dir / L"traffic_history.json")
                                                 : config::PortableTrafficHistoryPath(exe);
    }
    traffic_history_store_ =
        std::make_unique<history::TrafficHistoryStore>(options_.traffic_history_file_path);

    if (options_.log_directory_path.empty()) {
        if (cfg_dir.filename() == L"data" && !cfg_dir.parent_path().empty()) {
            options_.log_directory_path = cfg_dir.parent_path() / L"logs";
        } else if (!cfg_dir.empty()) {
            options_.log_directory_path = cfg_dir / L"logs";
        } else {
            options_.log_directory_path = config::PortableLogDirectory(exe);
        }
    }
    logger_.set_options({.log_directory = options_.log_directory_path});

    app_updater_ = std::make_unique<platform::AppUpdater>(platform::AppUpdaterOptions{
        .current_version = NFM_APP_VERSION,
        .github_repo = NFM_GITHUB_REPO,
        .app_root_dir = exe_dir,
        .host_executable_path = exe,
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
    if (const auto exe = platform::StartupRegistration::current_executable_path();
        remove_legacy_runtime_artifacts(exe)) {
        write_diagnostic_log(config::LogLevel::Info, "Removed legacy pre-0.4.0 runtime artifacts");
    }
    auto loaded =
        config::LoadConfigFile(options_.config_file_path, config::ConfigDocumentKind::User);
    current_config_ = loaded.config;
    if (loaded.status == config::ConfigLoadStatus::Damaged ||
        loaded.status == config::ConfigLoadStatus::IoError) {
        write_diagnostic_log(config::LogLevel::Error,
                             "Configuration load degraded to defaults: " +
                                 (loaded.error ? loaded.error->detail : "unknown config error"));
    }
    if (traffic_history_store_) {
        static_cast<void>(traffic_history_store_->load());
    }
    if (const auto exe = platform::StartupRegistration::current_executable_path(); !exe.empty()) {
        const auto sync = platform::StartupRegistration::sync_login_startup(
            current_config_.startup.ui_at_login, exe, options_.startup_options);
        if (!sync.success) {
            write_diagnostic_log(config::LogLevel::Error,
                                 "Startup registration sync failed: " + sync.diagnostic_summary);
        }
    }

    coordinator_ = std::make_unique<coordinator::DockCapsuleCoordinator>(
        current_config_, platform::Win32Window::enumerate_monitors());
    coordinator_->update_drag_threshold(platform::Win32Window::system_drag_threshold());

    const auto& geo = coordinator_->state().geometry;
    window_ = std::make_unique<platform::Win32Window>(platform::WindowConfig{
        .title = L"Network Flow Monitor",
        .class_name = L"NetworkFlowMonitor_HostWindow",
        .initial_x = geo.x_px,
        .initial_y = geo.y_px,
        .initial_width = geo.width_px,
        .initial_height = geo.height_px,
        .frameless = true,
        .topmost = true,
        .tool_window = true,
        .transparent_backdrop = true,
        .layered_native_surface = true,
    });
    if (!window_->create(this)) {
        write_diagnostic_log(config::LogLevel::Error, "Failed to create native host window");
        return false;
    }

    if (native_surface_) {
        static_cast<void>(native_surface_->attach(window_->hwnd()));
        sync_native_surface_config();
    }

    taskbar_speed_window_ = std::make_unique<platform::TaskbarSpeedWindow>();
    static_cast<void>(taskbar_speed_window_->create(
        [this]() { on_context_menu_show_monitor(); },
        [this](int sx, int sy) {
            if (window_) {
                window_->show_context_menu(build_context_menu_options({sx, sy}));
            }
        }));
    telemetry_sampler_ = std::make_unique<platform::SystemTelemetrySampler>();
    apply_taskbar_monitor_config();

    auto request_exit = [this]() {
        if (window_ != nullptr) {
            window_->post_ui_task([this]() noexcept {
                try {
                    shutdown();
                    platform::Win32Window::exit_message_loop(0);
                } catch (...) {
                }
            });
        }
    };

    app_updater_->set_status_callback([this](const UpdateStatus& st) {
        if (window_ != nullptr) {
            auto status_ptr = std::make_shared<UpdateStatus>(st);
            window_->post_ui_task([this, status_ptr]() noexcept {
                try {
                    if (native_settings_) {
                        native_settings_->set_update_status(*status_ptr);
                    }
                } catch (...) {
                }
            });
        }
    });
    app_updater_->set_diagnostic_callback([this](bool err, std::string_view msg) {
        write_diagnostic_log(err ? config::LogLevel::Error : config::LogLevel::Info, msg);
    });
    app_updater_->set_shutdown_request_callback(request_exit);

    collector_ = std::make_shared<lifecycle::InProcessCollector>(options_.custom_etw_api,
                                                                 options_.enable_uac_elevation);
    collector_->set_excluded_programs(current_config_.ranking.excluded_programs);
    collector_->set_ranking_window(current_config_.ranking.window);
    collector_->set_diagnostic_callback([this](bool err, std::string_view msg) {
        write_diagnostic_log(err ? config::LogLevel::Error : config::LogLevel::Info, msg);
    });
    collector_->set_elevated_relaunch_callback([request_exit]() {
        const auto exe = platform::StartupRegistration::current_executable_path();
        if (exe.empty()) {
            return false;
        }
        const std::wstring exe_s = exe.wstring();
        const std::wstring dir_s = exe.parent_path().wstring();
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.lpVerb = L"runas";
        sei.lpFile = exe_s.c_str();
        sei.lpParameters = L"--elevated-session";
        sei.lpDirectory = dir_s.empty() ? nullptr : dir_s.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (::ShellExecuteExW(&sei) == FALSE) {
            return false;
        }
        request_exit();
        return true;
    });
    collector_->set_traffic_tick_callback([this](const TrafficTick& tick) {
        frames_received_.fetch_add(1U, std::memory_order_relaxed);
        if (window_ != nullptr) {
            window_->post_ui_task([this, tick]() noexcept {
                try {
                    if (native_surface_) {
                        native_surface_->on_traffic_tick(tick);
                    }
                    sync_adaptive_clock();
                } catch (...) {
                }
            });
        }
    });
    collector_->set_raw_ranking_snapshot_callback([this](const RankingSnapshot& raw) {
        bool changed = false;
        if (traffic_history_store_) {
            changed = traffic_history_store_->record_snapshot(
                raw, current_config_.ranking.excluded_programs);
        }
        if (changed && window_ != nullptr) {
            window_->post_ui_task([this]() noexcept {
                try {
                    if (!is_shutting_down_ && settings_surface_visible_ && native_settings_ &&
                        native_settings_->active_tab() == surface::SettingsTab::History &&
                        traffic_history_store_) {
                        native_settings_->set_history(traffic_history_store_->export_dto(
                            current_config_.ranking.excluded_programs));
                    }
                } catch (...) {
                }
            });
        }
    });
    collector_->set_ranking_snapshot_callback([this](const RankingSnapshot& snap) {
        frames_received_.fetch_add(1U, std::memory_order_relaxed);
        ranking_frames_received_.fetch_add(1U, std::memory_order_relaxed);
        if (window_ != nullptr) {
            auto snap_ptr = std::make_shared<RankingSnapshot>(snap);
            window_->post_ui_task([this, snap_ptr]() noexcept {
                try {
                    latest_ranking_snapshot_ = *snap_ptr;
                    if (native_surface_) {
                        native_surface_->on_ranking_snapshot(*snap_ptr);
                        sync_native_surface_height();
                        if (coordinator_ && coordinator_->state().presentation_state ==
                                                coordinator::PresentationState::PanelVisible) {
                            static_cast<void>(native_surface_->render_if_needed(false));
                        }
                    }
                    if (taskbar_speed_window_) {
                        taskbar_speed_window_->update_rates({snap_ptr->total_download_bytes_per_sec,
                                                             snap_ptr->total_upload_bytes_per_sec});
                    }
                    if (settings_surface_visible_ && native_settings_ && collector_ &&
                        native_settings_->view_model().is_exclusion_panel_open()) {
                        native_settings_->set_connected_apps(collector_->connected_applications());
                    }
                } catch (...) {
                }
            });
        }
    });
    collector_->set_collector_status_callback([this](const CollectorStatus& st) {
        if (window_ != nullptr) {
            auto status_ptr = std::make_shared<CollectorStatus>(st);
            window_->post_ui_task([this, status_ptr]() noexcept {
                try {
                    apply_collector_status(*status_ptr);
                } catch (...) {
                }
            });
        }
    });
    collector_->set_session_reset_callback([this](const SessionReset& reset) {
        if (traffic_history_store_) {
            traffic_history_store_->on_session_reset(reset.collector_instance_id);
        }
        if (window_ != nullptr) {
            auto reset_ptr = std::make_shared<SessionReset>(reset);
            window_->post_ui_task([this, reset_ptr]() noexcept {
                try {
                    latest_ranking_snapshot_.reset();
                    if (native_surface_) {
                        native_surface_->on_session_reset(*reset_ptr);
                        sync_native_surface_height();
                    }
                } catch (...) {
                }
            });
        }
    });

    apply_coordinator_state();
    publish_surface_state();
    if (native_surface_) {
        static_cast<void>(native_surface_->render_if_needed(true));
    }
    window_->create_tray_icon();
    if (!options_.log_directory_path.empty()) {
        collector::OpenCollectorLog(options_.log_directory_path / kCollectorLogFileName);
    }
    if (options_.auto_start_collector) {
        static_cast<void>(collector_->start());
    }
    sync_adaptive_clock();
    is_initialized_ = true;
    return true;
}

int ProductHost::run() const {
    return is_initialized_ ? platform::Win32Window::run_message_loop() : 1;
}

void ProductHost::shutdown() {
    if (is_shutting_down_) {
        return;
    }
    is_shutting_down_ = true;
    if (app_updater_) {
        app_updater_->cancel_and_wait();
    }
    if (collector_) {
        collector_->stop();
    }
    collector::CloseCollectorLog();
    if (traffic_history_store_) {
        static_cast<void>(traffic_history_store_->save_if_dirty());
    }
    if (taskbar_speed_window_) {
        taskbar_speed_window_->close();
    }
    if (native_settings_) {
        native_settings_->detach();
        native_settings_.reset();
    }
    if (settings_window_) {
        settings_window_->close();
        settings_window_.reset();
    }
    settings_listener_.reset();
    if (native_surface_) {
        native_surface_->detach();
    }
    if (window_) {
        window_->close();
    }
    is_initialized_ = false;
}

void ProductHost::on_window_created(HWND /*hwnd*/) {}
void ProductHost::on_window_destroyed() {}

void ProductHost::on_window_size_changed(int width_px, int height_px) {
    if (native_surface_) {
        native_surface_->on_window_resized({width_px, height_px});
    }
}

void ProductHost::on_window_position_changed() {
    if (coordinator_ && window_ && coordinator_->state().is_dragging) {
        POINT pt{};
        if (::GetCursorPos(&pt) != FALSE) {
            coordinator_->on_pointer_move({pt.x, pt.y});
        }
    }
}

void ProductHost::on_window_dpi_changed(std::uint32_t new_dpi, const RECT* /*suggested*/) {
    if (native_surface_) {
        native_surface_->on_dpi_changed(new_dpi);
    }
    on_display_change();
}

void ProductHost::on_window_close_requested() {
    if (coordinator_) {
        coordinator_->hide_monitor();
        apply_coordinator_state();
        publish_surface_state();
    }
}

void ProductHost::on_display_change() {
    if (!coordinator_) {
        return;
    }
    coordinator_->update_monitors(platform::Win32Window::enumerate_monitors());
    coordinator_->update_drag_threshold(platform::Win32Window::system_drag_threshold());
    apply_coordinator_state();
    publish_surface_state();
    if (settings_surface_visible_) {
        sync_settings_window_bounds(false);
    }
}

void ProductHost::on_taskbar_created() {
    if (taskbar_speed_window_) {
        taskbar_speed_window_->on_taskbar_created();
    }
}

void ProductHost::on_tray_show_monitor() {
    on_context_menu_show_monitor();
}
void ProductHost::on_tray_settings() {
    open_settings("general");
}
void ProductHost::on_tray_retry_collector() {
    on_context_menu_retry_collector();
}
void ProductHost::on_tray_exit() {
    on_context_menu_exit();
}
void ProductHost::on_tray_context_menu(int screen_x, int screen_y) {
    if (window_) {
        window_->show_context_menu(build_context_menu_options({screen_x, screen_y}));
    }
}

void ProductHost::on_context_menu_show_monitor() {
    if (!coordinator_) {
        return;
    }
    coordinator_->toggle_monitor();
    apply_coordinator_state();
    publish_surface_state();
    sync_adaptive_clock();
    if (coordinator_->state().presentation_state == coordinator::PresentationState::PanelVisible &&
        window_ && window_->hwnd() != nullptr) {
        ::SetForegroundWindow(window_->hwnd());
    }
}

void ProductHost::on_context_menu_toggle_pin() {
    if (!coordinator_) {
        return;
    }
    coordinator_->toggle_pin();
    current_config_.floating.nfm_pinned = coordinator_->state().is_pinned;
    coordinator_->clear_emitted_updates();
    static_cast<void>(config::SaveConfigFile(options_.config_file_path, current_config_,
                                             config::ConfigDocumentKind::User));
    apply_coordinator_state();
    publish_surface_state();
}

void ProductHost::on_context_menu_toggle_taskbar_monitor() {
    auto next = current_config_;
    next.display.show_taskbar_monitor = !next.display.show_taskbar_monitor;
    apply_updated_config(next);
}
void ProductHost::on_context_menu_settings() {
    open_settings("general");
}
void ProductHost::on_context_menu_traffic_history() {
    open_settings("history");
}
void ProductHost::on_context_menu_retry_collector() {
    if (collector_) {
        static_cast<void>(collector_->restart());
    }
}
void ProductHost::on_context_menu_exit() {
    shutdown();
    platform::Win32Window::exit_message_loop(0);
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
    }
    sync_adaptive_clock();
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
    sync_adaptive_clock();
}

void ProductHost::on_surface_pointer_down(surface::ScreenPoint point) {
    if (!coordinator_) {
        return;
    }
    auto hit = surface::SurfaceHitTarget::None;
    if (native_surface_) {
        if (const auto cp = screen_to_client_px(point)) {
            hit = native_surface_->on_pointer_down_px(*cp);
            static_cast<void>(native_surface_->render_if_needed(false));
        }
    }
    if (hit == surface::SurfaceHitTarget::Capsule ||
        hit == surface::SurfaceHitTarget::PanelHeader) {
        coordinator_->on_pointer_down_capsule(point);
    }
    sync_adaptive_clock();
}

void ProductHost::on_surface_pointer_move(surface::ScreenPoint point) {
    if (native_surface_) {
        if (const auto cp = screen_to_client_px(point)) {
            native_surface_->on_pointer_move_px(*cp);
            static_cast<void>(native_surface_->render_if_needed(false));
        }
    }
    if (!coordinator_) {
        return;
    }
    const bool was_dragging = coordinator_->state().is_dragging;
    coordinator_->on_pointer_move(point);
    if (!was_dragging && coordinator_->state().is_dragging && window_) {
        if (native_surface_) {
            native_surface_->cancel_pointer_press();
        }
        window_->perform_system_move();
    }
}

void ProductHost::on_surface_pointer_up(surface::ScreenPoint point) {
    auto action = surface::SurfaceInteractionAction::None;
    if (native_surface_) {
        if (const auto cp = screen_to_client_px(point)) {
            action = native_surface_->on_pointer_up_px(*cp);
            static_cast<void>(native_surface_->render_if_needed(false));
        }
    }
    if (action == surface::SurfaceInteractionAction::TogglePin) {
        on_context_menu_toggle_pin();
        return;
    }
    if (action == surface::SurfaceInteractionAction::OpenSettings) {
        open_settings("general");
        return;
    }
    if (!coordinator_) {
        return;
    }
    const bool was_dragging = coordinator_->state().is_dragging;
    coordinator_->on_pointer_up(point);
    if (coordinator_->state().anchor_updated) {
        current_config_.floating.anchor_side = coordinator_->state().anchor_side;
        current_config_.floating.anchor_vertical_offset_dip =
            coordinator_->state().anchor_vertical_offset_dip;
        current_config_.floating.anchor_monitor_id.fill('\0');
        const auto& mid = coordinator_->state().anchor_monitor_id;
        std::memcpy(current_config_.floating.anchor_monitor_id.data(), mid.data(),
                    std::min(mid.size(), current_config_.floating.anchor_monitor_id.size() - 1U));
        coordinator_->clear_emitted_updates();
        static_cast<void>(config::SaveConfigFile(options_.config_file_path, current_config_,
                                                 config::ConfigDocumentKind::User));
    } else if (!was_dragging && coordinator_->state().presentation_state ==
                                    coordinator::PresentationState::CapsuleVisible) {
        coordinator_->on_pointer_click_capsule();
    }
    apply_coordinator_state();
    publish_surface_state();
    sync_adaptive_clock();
}

void ProductHost::on_surface_pointer_cancel() {
    if (native_surface_) {
        native_surface_->cancel_pointer_press();
    }
    if (coordinator_) {
        coordinator_->on_cancel_drag();
    }
}

void ProductHost::on_surface_right_click(surface::ScreenPoint point) {
    if (window_) {
        window_->show_context_menu(build_context_menu_options(point));
    }
}

void ProductHost::on_surface_outside_click() {
    if (!coordinator_) {
        return;
    }
    POINT pt{};
    if (::GetCursorPos(&pt) != FALSE) {
        if (window_ && window_->contains_tray_icon_point(pt)) {
            return;
        }
        if (taskbar_speed_window_ && taskbar_speed_window_->is_enabled() &&
            taskbar_speed_window_->contains_screen_point(pt)) {
            return;
        }
    }
    const auto& state = coordinator_->state();
    if (state.presentation_state == coordinator::PresentationState::PanelVisible &&
        !state.is_pinned && !state.is_context_menu_open && !state.is_dragging) {
        coordinator_->show_capsule();
        apply_coordinator_state();
        publish_surface_state();
        sync_adaptive_clock();
    }
}

void ProductHost::on_surface_clock_tick(std::chrono::milliseconds elapsed) {
    if (!coordinator_) {
        return;
    }
    const auto& cur = coordinator_->state();
    const auto snap_before =
        std::tuple{cur.presentation_state,   cur.is_topmost,       cur.is_auto_hidden,
                   cur.is_fullscreen_hidden, cur.is_click_through, cur.is_pinned};

    fullscreen_poll_elapsed_ += elapsed;
    if (fullscreen_poll_elapsed_ >= kFullscreenPoll) {
        fullscreen_poll_elapsed_ = std::chrono::milliseconds{0};
        coordinator_->set_fullscreen_active_on_same_monitor(
            window_ &&
            platform::Win32Window::is_foreground_fullscreen_on_same_monitor(window_->hwnd()));
    }
    coordinator_->advance_time(elapsed);

    bool bounds_done = false;
    auto tick_delay = [&](std::chrono::milliseconds& rem) {
        if (rem.count() <= 0) {
            return;
        }
        if (elapsed >= rem) {
            rem = std::chrono::milliseconds{0};
            bounds_done = true;
        } else {
            rem -= elapsed;
        }
    };
    tick_delay(collapse_bounds_remaining_);
    tick_delay(panel_shrink_bounds_remaining_);

    const auto& after = coordinator_->state();
    const bool state_changed = (std::tuple{after.presentation_state, after.is_topmost,
                                           after.is_auto_hidden, after.is_fullscreen_hidden,
                                           after.is_click_through, after.is_pinned} != snap_before);

    if (native_surface_ && after.presentation_state != coordinator::PresentationState::TrayOnly &&
        !after.is_fullscreen_hidden) {
        static_cast<void>(native_surface_->tick_and_render(elapsed));
    }
    if (state_changed || bounds_done) {
        apply_coordinator_state();
        if (state_changed) {
            publish_surface_state();
        }
    }
    if (settings_surface_visible_ && native_settings_) {
        static_cast<void>(native_settings_->tick(elapsed));
    }
    if (settings_height_anim_.is_active()) {
        const bool chg = settings_height_anim_.advance(static_cast<float>(elapsed.count()));
        if ((chg || !settings_height_anim_.is_active()) && settings_surface_visible_) {
            sync_settings_window_bounds(false);
        }
    }

    watchdog_elapsed_ += elapsed;
    if (watchdog_elapsed_ >= std::chrono::milliseconds{1000}) {
        watchdog_elapsed_ = std::chrono::milliseconds{0};
        if (presentation_repair_log_cooldown_.count() > 0) {
            presentation_repair_log_cooldown_ -= std::chrono::milliseconds{1000};
        }
        ensure_window_presentation();
        if (taskbar_speed_window_) {
            if (config::IsTaskbarMonitorActive(current_config_.display) && telemetry_sampler_) {
                taskbar_speed_window_->update_telemetry(telemetry_sampler_->sample());
            }
            taskbar_speed_window_->sync_with_taskbar();
        }
        evaluate_data_liveness();
    }

    history_persist_elapsed_ += elapsed;
    if (history_persist_elapsed_ >= kHistoryAutoSave) {
        history_persist_elapsed_ = std::chrono::milliseconds{0};
        if (traffic_history_store_) {
            static_cast<void>(traffic_history_store_->save_if_dirty());
        }
    }
    sync_adaptive_clock();
}

void ProductHost::open_settings(std::string_view route) {
    settings_active_route_ =
        std::string{surface::settings_tab_to_route(surface::normalize_settings_tab(route))};
    ensure_settings_window();
    if (!settings_window_ || !native_settings_) {
        return;
    }
    native_settings_->set_presentation({
        .dark_mode = resolve_dark_mode(),
        .chinese_locale = platform::resolve_chinese_locale(current_config_.appearance.language),
        .reduced_motion = system_prefers_reduced_motion(),
    });
    native_settings_->set_config(current_config_);
    if (app_updater_) {
        native_settings_->set_update_status(app_updater_->status());
    }
    if (collector_) {
        native_settings_->set_connected_apps(collector_->connected_applications());
    }
    if (traffic_history_store_) {
        native_settings_->set_history(
            traffic_history_store_->export_dto(current_config_.ranking.excluded_programs));
    }
    native_settings_->set_route(settings_active_route_, settings_surface_visible_);

    const int target_h =
        std::clamp(native_settings_->desired_height_dip(), kSettingsMinHDip, kSettingsMaxHDip);
    settings_height_dip_ = target_h;
    settings_height_anim_.snap(static_cast<float>(target_h));

    const bool was_visible = settings_surface_visible_;
    settings_surface_visible_ = true;
    apply_settings_window_chrome();
    sync_settings_window_bounds(!was_visible);
    settings_window_->show(SW_SHOW);
    ::SetForegroundWindow(settings_window_->hwnd());
    sync_adaptive_clock();
}

void ProductHost::close_settings() {
    if (!settings_surface_visible_) {
        return;
    }
    settings_surface_visible_ = false;
    if (native_settings_) {
        native_settings_->dismiss_overlays();
    }
    if (settings_window_) {
        settings_window_->hide();
    }
    sync_adaptive_clock();
}

void ProductHost::apply_updated_config(const config::AppConfig& next_config) {
    if (!config::ValidateAppConfig(next_config).ok()) {
        return;
    }
    const bool startup_chg =
        (next_config.startup.ui_at_login != current_config_.startup.ui_at_login);
    const bool excl_chg =
        (next_config.ranking.excluded_programs != current_config_.ranking.excluded_programs);
    const bool win_chg = (next_config.ranking.window != current_config_.ranking.window);
    current_config_ = next_config;

    static_cast<void>(config::SaveConfigFile(options_.config_file_path, current_config_,
                                             config::ConfigDocumentKind::User));
    if (startup_chg) {
        if (const auto exe = platform::StartupRegistration::current_executable_path();
            !exe.empty()) {
            static_cast<void>(platform::StartupRegistration::sync_login_startup(
                current_config_.startup.ui_at_login, exe, options_.startup_options));
        }
    }
    if (collector_) {
        if (excl_chg) {
            collector_->set_excluded_programs(current_config_.ranking.excluded_programs);
        }
        if (win_chg) {
            collector_->set_ranking_window(current_config_.ranking.window);
        }
    }
    if (coordinator_) {
        coordinator_->update_config(current_config_);
        apply_coordinator_state();
        publish_surface_state();
    }
    sync_native_surface_config();
    apply_taskbar_monitor_config();
    if (native_settings_) {
        native_settings_->set_presentation({
            .dark_mode = resolve_dark_mode(),
            .chinese_locale = platform::resolve_chinese_locale(current_config_.appearance.language),
            .reduced_motion = system_prefers_reduced_motion(),
        });
        native_settings_->set_config(current_config_);
        if (excl_chg && traffic_history_store_) {
            native_settings_->set_history(
                traffic_history_store_->export_dto(current_config_.ranking.excluded_programs));
        }
    }
    if (settings_surface_visible_) {
        apply_settings_window_chrome();
    }
    sync_adaptive_clock();
}

void ProductHost::on_browse_excluded_program() {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&dlg))) ||
        dlg == nullptr) {
        return;
    }
    DWORD flags = 0;
    if (SUCCEEDED(dlg->GetOptions(&flags))) {
        static_cast<void>(
            dlg->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST));
    }
    const bool zh = platform::resolve_chinese_locale(current_config_.appearance.language);
    const COMDLG_FILTERSPEC filters[] = {
        {zh ? L"可执行程序 (*.exe)" : L"Executable Files (*.exe)", L"*.exe"},
        {zh ? L"所有文件 (*.*)" : L"All Files (*.*)", L"*.*"},
    };
    static_cast<void>(dlg->SetFileTypes(2U, filters));
    static_cast<void>(dlg->SetFileTypeIndex(1U));
    static_cast<void>(dlg->SetTitle(zh ? L"选择要排除的程序" : L"Select Program to Exclude"));

    HWND owner = nullptr;
    if (settings_window_ && settings_window_->hwnd() != nullptr &&
        ::IsWindowVisible(settings_window_->hwnd()) != FALSE) {
        owner = settings_window_->hwnd();
    } else if (window_) {
        owner = window_->hwnd();
    }
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item != nullptr) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
                const std::filesystem::path chosen(path);
                ::CoTaskMemFree(path);
                const std::string name = surface::wide_to_utf8(chosen.filename().wstring());
                if (!name.empty() && native_settings_) {
                    auto next = current_config_;
                    next.ranking.excluded_programs = native_settings_->add_excluded_program(name);
                    apply_updated_config(next);
                }
            }
            item->Release();
        }
    }
    dlg->Release();
}

void ProductHost::ensure_settings_window() {
    if (settings_window_ && settings_window_->hwnd() != nullptr) {
        return;
    }
    auto listener = std::make_unique<SettingsWindowListener>(*this);
    auto* raw_listener = listener.get();
    settings_listener_ = std::move(listener);

    native_settings_ =
        std::make_unique<surface::NativeSettingsWindow>(surface::SettingsWindowCallbacks{
            .on_config_changed = [this](const config::AppConfig& c) { apply_updated_config(c); },
            .on_route_changed =
                [this](surface::SettingsTab t) {
                    settings_active_route_ = std::string{surface::settings_tab_to_route(t)};
                    sync_adaptive_clock();
                },
            .on_desired_height_changed = [this](int h) { on_resize_settings_window(h); },
            .on_close_requested = [this]() { close_settings(); },
            .on_start_window_drag =
                [this]() {
                    if (settings_window_) {
                        settings_window_->perform_system_move();
                    }
                },
            .on_check_for_update =
                [this]() {
                    if (app_updater_) {
                        app_updater_->check_for_updates_async();
                    }
                },
            .on_download_and_apply_update =
                [this]() {
                    if (app_updater_) {
                        app_updater_->download_and_apply_async();
                    }
                },
            .on_request_connected_apps =
                [this]() {
                    if (collector_ && native_settings_) {
                        native_settings_->set_connected_apps(collector_->connected_applications());
                    }
                },
            .on_browse_excluded_program = [this]() { on_browse_excluded_program(); },
            .on_request_traffic_history =
                [this]() {
                    if (traffic_history_store_ && native_settings_) {
                        native_settings_->set_history(traffic_history_store_->export_dto(
                            current_config_.ranking.excluded_programs));
                    }
                },
        });

    settings_window_ = std::make_unique<platform::Win32Window>(platform::WindowConfig{
        .title = L"Network Flow Monitor - Settings",
        .class_name = L"NetworkFlowMonitor_SettingsWindow",
        .initial_width = kSettingsWidthDip,
        .initial_height = settings_height_dip_,
        .frameless = true,
        .topmost = false,
        .tool_window = false,
        .transparent_backdrop = false,
        .layered_native_surface = false,
    });
    if (!settings_window_->create(settings_listener_.get())) {
        settings_window_.reset();
        native_settings_.reset();
        settings_listener_.reset();
        return;
    }
    raw_listener->set_hwnd(settings_window_->hwnd());
    static_cast<void>(native_settings_->attach(settings_window_->hwnd()));
}

void ProductHost::on_resize_settings_window(int height_dip) {
    const int clamped = std::clamp(height_dip, kSettingsMinHDip, kSettingsMaxHDip);
    settings_height_dip_ = clamped;
    if (!settings_surface_visible_ || system_prefers_reduced_motion()) {
        settings_height_anim_.snap(static_cast<float>(clamped));
        if (settings_surface_visible_) {
            sync_settings_window_bounds(false);
        }
    } else {
        settings_height_anim_.animate_to(
            {static_cast<float>(clamped), kSettingsHeightMs, surface::kEasePanelOut});
        sync_adaptive_clock();
    }
}

double ProductHost::settings_effective_scale() const noexcept {
    if (settings_window_ && settings_window_->hwnd() != nullptr) {
        return settings_window_->dpi_scale();
    }
    return window_ ? window_->dpi_scale() : 1.0;
}

std::optional<surface::MonitorArea> ProductHost::settings_target_work_area() const {
    if (settings_window_ && settings_window_->hwnd() != nullptr) {
        if (auto area = platform::Win32Window::monitor_area_for_window(settings_window_->hwnd())) {
            return area;
        }
    }
    if (coordinator_ && coordinator_->active_monitor() != nullptr) {
        return *coordinator_->active_monitor();
    }
    return std::nullopt;
}

void ProductHost::sync_settings_window_bounds(bool center_in_work_area) {
    if (!settings_window_ || settings_window_->hwnd() == nullptr) {
        return;
    }
    SettingsWindowSizeRequest req{
        .width_dip = kSettingsWidthDip,
        .height_dip = static_cast<double>(settings_height_anim_.value()),
        .effective_scale = settings_effective_scale(),
    };
    if (const auto area = settings_target_work_area()) {
        req.work_area = *area;
        req.has_work_area = true;
    }
    if (!center_in_work_area) {
        RECT rc{};
        if (settings_window_->get_bounds(&rc)) {
            req.anchor_origin_px = surface::ScreenPoint{rc.left, rc.top};
        }
    }
    const auto b = compute_settings_window_bounds(req);
    settings_window_->set_bounds(b.x_px, b.y_px, b.width_px, b.height_px);
}

void ProductHost::apply_settings_window_chrome() {
    if (settings_window_ && settings_window_->hwnd() != nullptr) {
        settings_window_->configure_surface_chrome(true, resolve_dark_mode());
    }
}

void ProductHost::apply_coordinator_state() {
    if (!coordinator_ || !window_) {
        return;
    }
    const auto& st = coordinator_->state();
    if (st.presentation_state == coordinator::PresentationState::TrayOnly ||
        st.is_fullscreen_hidden) {
        window_->hide();
        last_applied_presentation_state_ = st.presentation_state;
        return;
    }
    if (last_applied_presentation_state_ == coordinator::PresentationState::PanelVisible &&
        st.presentation_state == coordinator::PresentationState::CapsuleVisible) {
        collapse_bounds_remaining_ = kCollapseDelay;
    } else if (st.presentation_state == coordinator::PresentationState::PanelVisible) {
        collapse_bounds_remaining_ = std::chrono::milliseconds{0};
    }

    const bool defer =
        (collapse_bounds_remaining_.count() > 0 || panel_shrink_bounds_remaining_.count() > 0);
    if (!defer || !has_applied_window_geometry_ ||
        st.geometry.width_px > applied_window_geometry_.width_px ||
        st.geometry.height_px > applied_window_geometry_.height_px ||
        st.geometry.x_px != applied_window_geometry_.x_px ||
        st.geometry.y_px != applied_window_geometry_.y_px) {
        window_->set_bounds(st.geometry.x_px, st.geometry.y_px, st.geometry.width_px,
                            st.geometry.height_px);
        applied_window_geometry_ = st.geometry;
        has_applied_window_geometry_ = true;
    }
    window_->set_topmost(st.is_topmost, false);
    window_->set_click_through(st.is_click_through);
    window_->show(SW_SHOWNOACTIVATE);
    last_applied_presentation_state_ = st.presentation_state;
}

void ProductHost::ensure_window_presentation() {
    if (!coordinator_ || !window_) {
        return;
    }
    const auto& st = coordinator_->state();
    if (st.presentation_state == coordinator::PresentationState::TrayOnly ||
        st.is_fullscreen_hidden) {
        return;
    }
    if (!window_->is_presented() || (st.is_topmost && !window_->is_topmost())) {
        window_->set_bounds(st.geometry.x_px, st.geometry.y_px, st.geometry.width_px,
                            st.geometry.height_px);
        window_->set_topmost(st.is_topmost, true);
        window_->show(SW_SHOWNOACTIVATE);
        if (presentation_repair_log_cooldown_.count() <= 0) {
            presentation_repair_log_cooldown_ = kRepairCooldown;
            write_diagnostic_log(config::LogLevel::Info,
                                 "Repaired host surface presentation/Z-order");
        }
    }
}

void ProductHost::publish_surface_state() {
    if (!coordinator_) {
        return;
    }
    const auto& st = coordinator_->state();
    if (st.presentation_state == coordinator::PresentationState::PanelVisible) {
        last_published_surface_ = SurfaceKind::Panel;
    } else if (st.presentation_state == coordinator::PresentationState::CapsuleVisible) {
        last_published_surface_ = SurfaceKind::Capsule;
    } else {
        last_published_surface_ = SurfaceKind::Tray;
    }
    if (native_surface_) {
        native_surface_->set_surface_state(
            {st.presentation_state, st.is_pinned, st.anchor_side, st.is_auto_hidden});
        static_cast<void>(native_surface_->render_if_needed(false));
    }
}

void ProductHost::sync_native_surface_config() {
    if (!native_surface_) {
        return;
    }
    native_surface_->set_config(
        current_config_,
        {.dark_mode = resolve_dark_mode(),
         .chinese_locale = platform::resolve_chinese_locale(current_config_.appearance.language),
         .reduced_motion = system_prefers_reduced_motion()});
    sync_native_surface_height();
    static_cast<void>(native_surface_->render_if_needed(false));
}

void ProductHost::sync_native_surface_height() {
    if (!native_surface_ || !coordinator_) {
        return;
    }
    const int prev_h = coordinator_->state().geometry.height_px;
    coordinator_->set_panel_height_dip(native_surface_->desired_panel_height_dip());
    if (coordinator_->state().geometry.height_px < prev_h) {
        panel_shrink_bounds_remaining_ = kShrinkDelay;
    }
    apply_coordinator_state();
}

void ProductHost::sync_adaptive_clock() noexcept {
    if (!window_ || !coordinator_) {
        return;
    }
    const auto& st = coordinator_->state();
    const bool fast = st.is_dragging || st.is_hover_timer_active || st.is_dismiss_timer_active ||
                      st.is_auto_hide_timer_active || collapse_bounds_remaining_.count() > 0 ||
                      panel_shrink_bounds_remaining_.count() > 0 ||
                      settings_height_anim_.is_active() ||
                      (native_surface_ && native_surface_->has_active_animations()) ||
                      (settings_surface_visible_ && native_settings_ &&
                       native_settings_->has_active_animations());
    UINT interval = 50U;
    if (fast) {
        interval = 8U;
    } else if (st.presentation_state == coordinator::PresentationState::TrayOnly &&
               !settings_surface_visible_) {
        interval = 250U;
    }
    window_->set_surface_clock_interval_ms(interval);
}

void ProductHost::apply_taskbar_monitor_config() {
    if (!taskbar_speed_window_) {
        return;
    }
    taskbar_speed_window_->update_config(current_config_.display, current_config_.appearance.theme,
                                         current_config_.appearance.language);
    taskbar_speed_window_->set_enabled(config::IsTaskbarMonitorActive(current_config_.display));
    taskbar_speed_window_->sync_with_taskbar();
}

void ProductHost::apply_collector_status(const CollectorStatus& status) {
    latest_collector_status_ = status;
    if (native_surface_) {
        native_surface_->on_collector_status(status);
        static_cast<void>(native_surface_->render_if_needed(false));
    }
    if (taskbar_speed_window_) {
        taskbar_speed_window_->set_collector_connected(is_collector_status_connected(status));
    }
    if (!status.last_error.empty() && status.last_error != last_logged_collector_error_) {
        last_logged_collector_error_ = status.last_error;
        write_diagnostic_log(config::LogLevel::Error, "Collector error: " + status.last_error);
    }
    last_logged_dropped_packets_ = std::max(last_logged_dropped_packets_, status.dropped_packets);
}

void ProductHost::evaluate_data_liveness() {
    if (!collector_ || is_shutting_down_) {
        return;
    }
    const auto actions = liveness_monitor_.Observe({
        .now = std::chrono::steady_clock::now(),
        .collector_streaming = collector_->is_running(),
        .frames_received = frames_received_.load(std::memory_order_relaxed),
        .ranking_frames_received = ranking_frames_received_.load(std::memory_order_relaxed),
        .etw_active = !latest_collector_status_ || latest_collector_status_->etw_session_active,
        .collector_expected = options_.auto_start_collector,
    });
    for (const auto act : actions) {
        using A = lifecycle::DataLivenessAction;
        switch (act) {
        case A::CollectorStallDetected:
            write_diagnostic_log(config::LogLevel::Error, "Collector traffic stream stalled");
            break;
        case A::CollectorStallCleared:
            write_diagnostic_log(config::LogLevel::Info, "Collector traffic stream recovered");
            break;
        case A::RankingStallDetected:
            write_diagnostic_log(config::LogLevel::Error, "Ranking snapshot stream stalled");
            break;
        case A::RankingStallCleared:
            write_diagnostic_log(config::LogLevel::Info, "Ranking snapshot stream recovered");
            break;
        case A::CollectorUnavailable:
            write_diagnostic_log(config::LogLevel::Error, "Collector unavailable");
            break;
        case A::CollectorRestartRequested:
        case A::RankingStallRestartRequested:
            write_diagnostic_log(config::LogLevel::Info, "Auto-restarting in-process collector");
            static_cast<void>(collector_->restart());
            break;
        }
    }
}

bool ProductHost::is_collector_warning() const noexcept {
    return latest_collector_status_ && !is_collector_status_connected(*latest_collector_status_);
}

std::optional<SettingsWindowBoundsPx> ProductHost::current_settings_window_bounds_px()
    const noexcept {
    RECT rc{};
    if (!settings_window_ || settings_window_->hwnd() == nullptr ||
        !settings_window_->get_bounds(&rc)) {
        return std::nullopt;
    }
    return SettingsWindowBoundsPx{rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top};
}

platform::ContextMenuOptions ProductHost::build_context_menu_options(
    surface::ScreenPoint screen_point, LANGID system_ui_language) const {
    return {
        .screen_x = screen_point.x_px,
        .screen_y = screen_point.y_px,
        .is_pinned = coordinator_ && coordinator_->state().is_pinned,
        .is_panel_visible = coordinator_ && coordinator_->state().presentation_state ==
                                                coordinator::PresentationState::PanelVisible,
        .is_taskbar_monitor_visible = current_config_.display.show_taskbar_monitor,
        .can_retry_collector = is_collector_warning(),
        .is_chinese = platform::resolve_chinese_locale(current_config_.appearance.language,
                                                       system_ui_language),
    };
}

bool ProductHost::resolve_dark_mode() const noexcept {
    if (current_config_.appearance.theme == config::ThemeMode::Dark) {
        return true;
    }
    if (current_config_.appearance.theme == config::ThemeMode::Light) {
        return false;
    }
    return platform::Win32Window::is_system_dark_mode();
}

std::optional<surface::ClientPointPx> ProductHost::screen_to_client_px(
    surface::ScreenPoint point) const noexcept {
    POINT pt{point.x_px, point.y_px};
    if (!window_ || window_->hwnd() == nullptr || ::ScreenToClient(window_->hwnd(), &pt) == FALSE) {
        return std::nullopt;
    }
    return surface::ClientPointPx{pt.x, pt.y};
}

void ProductHost::write_diagnostic_log(config::LogLevel level,
                                       std::string_view message) const noexcept {
    logger_.write(current_config_.diagnostics.log_level, level, message);
}

} // namespace nfm::host::app
