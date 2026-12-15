#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/host/app/product_host.h"
#include "network_flow_monitor/host/coordinator/dock_capsule_coordinator.h"
#include "network_flow_monitor/host/history/traffic_history_store.h"
#include "network_flow_monitor/host/lifecycle/data_liveness_monitor.h"
#include "network_flow_monitor/host/lifecycle/in_process_collector.h"
#include "network_flow_monitor/host/platform/app_updater.h"
#include "network_flow_monitor/host/platform/rotating_file_logger.h"
#include "network_flow_monitor/host/platform/startup_registration.h"
#include "network_flow_monitor/host/platform/taskbar_speed_window.h"
#include "network_flow_monitor/host/platform/win32_window.h"
#include "network_flow_monitor/host/surface/monitor_surface_model.h"
#include "network_flow_monitor/host/surface/native_icon_cache.h"
#include "network_flow_monitor/host/surface/settings_view_model.h"
#include "network_flow_monitor/host/surface/surface_animation.h"

#include "test_headless_runtime.h"
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

struct TestCtx {
    int failures{0};
    void check(bool cond, std::string_view label) {
        if (!cond) {
            std::cerr << "[FAIL] " << label << '\n';
            ++failures;
        }
    }
};

void test_dock_capsule_coordinator(TestCtx& ctx) {
    using namespace nfm::host::coordinator;
    auto cfg = nfm::config::DefaultAppConfig();
    cfg.interaction.hover_delay = std::chrono::milliseconds{300};
    cfg.interaction.dismiss_delay = std::chrono::milliseconds{250};
    const std::vector<MonitorArea> monitors{{
        .monitor_id = "primary",
        .left_px = 0,
        .top_px = 0,
        .right_px = 1920,
        .bottom_px = 1080,
        .work_left_px = 0,
        .work_top_px = 0,
        .work_right_px = 1920,
        .work_bottom_px = 1040,
        .is_primary = true,
        .dpi = 96,
    }};
    DockCapsuleCoordinator coord(cfg, monitors);
    ctx.check(coord.state().presentation_state == PresentationState::CapsuleVisible,
              "starts in CapsuleVisible");

    coord.toggle_monitor();
    ctx.check(coord.state().presentation_state == PresentationState::PanelVisible,
              "taskbar/tray activation expands the monitor panel");
    coord.toggle_monitor();
    ctx.check(coord.state().presentation_state == PresentationState::CapsuleVisible,
              "second activation collapses the panel back to the capsule");
    coord.hide_monitor();
    coord.toggle_monitor();
    ctx.check(coord.state().presentation_state == PresentationState::PanelVisible,
              "activation from tray-only restores the monitor panel");

    coord.show_capsule();
    coord.on_pointer_enter_capsule();
    coord.advance_time(std::chrono::milliseconds{350});
    ctx.check(coord.state().presentation_state == PresentationState::PanelVisible,
              "hover delay expands panel");

    coord.on_pointer_leave_panel();
    coord.advance_time(std::chrono::milliseconds{300});
    ctx.check(coord.state().presentation_state == PresentationState::CapsuleVisible,
              "dismiss delay collapses panel");

    coord.show_monitor();
    coord.set_pin(true);
    coord.on_pointer_leave_panel();
    coord.advance_time(std::chrono::milliseconds{500});
    ctx.check(coord.state().presentation_state == PresentationState::PanelVisible,
              "pinned panel stays open on pointer leave");

    coord.set_fullscreen_active_on_same_monitor(true);
    ctx.check(coord.state().is_click_through, "fullscreen enables click-through lock");
}

void test_surface_model_and_animation(TestCtx& ctx) {
    using namespace nfm::host::surface;
    const double linear_half = calculate_rate_fill_percent(RateFillInput{
        .bytes_per_sec = 5.0 * 1024.0 * 1024.0,
        .reference_ceiling_bytes_per_sec = 10.0 * 1024.0 * 1024.0,
        .mapping = nfm::config::CapsuleRateMapping::Linear,
    });
    ctx.check(std::fabs(linear_half - 50.0) < 0.5, "linear 5 MB/s maps to 50%");

    const double log_low = calculate_rate_fill_percent(RateFillInput{
        .bytes_per_sec = kBaseSensitivityFloorBytesPerSec * 2.0,
        .reference_ceiling_bytes_per_sec = 10.0 * 1024.0 * 1024.0,
        .mapping = nfm::config::CapsuleRateMapping::Logarithmic,
    });
    ctx.check(log_low >= kMinVisibleFillPercent, "logarithmic traffic above floor keeps >=3%");

    MonitorSurfaceModel model;
    model.set_config(nfm::config::DefaultAppConfig(),
                     {.dark_mode = true, .chinese_locale = false, .reduced_motion = true});
    model.on_collector_status(
        nfm::host::CollectorStatus{.etw_session_active = true, .state = "Running"});
    model.on_traffic_tick(nfm::host::TrafficTick{
        .seq = 1U,
        .monotonic_ms = 250U,
        .download_bytes_per_sec = 2'000'000U,
        .upload_bytes_per_sec = 500'000U,
    });
    model.on_ranking_snapshot(nfm::host::RankingSnapshot{
        .seq = 1U,
        .monotonic_ms = 1000U,
        .status = "Ready",
        .total_download_bytes_per_sec = 2'000'000U,
        .total_upload_bytes_per_sec = 500'000U,
        .applications = {{
            .id = "executable:chrome.exe",
            .executable_path = "C:\\Program Files\\Google\\Chrome\\chrome.exe",
            .display_name = "chrome.exe",
            .download_bytes_per_sec = 2'000'000U,
            .upload_bytes_per_sec = 500'000U,
        }},
    });
    const auto frame = model.build_frame({.width = 340.0F, .height = 128.0F});
    ctx.check(frame.capsule.connected && !frame.capsule.warning, "surface model tracks connected");
    ctx.check(frame.panel.rows.size() == 1U, "surface model renders ranked app row");
}

void test_in_process_collector_and_exclusions(TestCtx& ctx) {
    using namespace nfm::host::lifecycle;
    ctx.check(is_application_excluded("executable:clash.exe", "C:\\Tools\\clash.exe", "clash.exe",
                                      {"clash"}),
              "stem exclusion matches executable");
    ctx.check(extract_executable_filename("C:\\Program Files\\App\\demo.exe") == "demo.exe",
              "extracts executable filename");

    InProcessCollector collector(nullptr, false);
    nfm::host::TrafficTick received_tick{};
    nfm::host::RankingSnapshot received_snap{};
    collector.set_excluded_programs({"clash.exe"});
    collector.set_traffic_tick_callback(
        [&](const nfm::host::TrafficTick& t) { received_tick = t; });
    collector.set_ranking_snapshot_callback(
        [&](const nfm::host::RankingSnapshot& s) { received_snap = s; });

    collector.inject_ranking_snapshot(nfm::host::RankingSnapshot{
        .seq = 1U,
        .monotonic_ms = 1000U,
        .status = "Ready",
        .total_download_bytes_per_sec = 1000U,
        .total_upload_bytes_per_sec = 500U,
        .applications =
            {
                {.id = "executable:clash.exe",
                 .executable_path = "C:\\clash.exe",
                 .display_name = "clash.exe",
                 .download_bytes_per_sec = 400U,
                 .upload_bytes_per_sec = 100U,
                 .total_download_bytes = 4000U,
                 .total_upload_bytes = 1000U},
                {.id = "executable:chrome.exe",
                 .executable_path = "C:\\chrome.exe",
                 .display_name = "chrome.exe",
                 .download_bytes_per_sec = 600U,
                 .upload_bytes_per_sec = 400U,
                 .total_download_bytes = 6000U,
                 .total_upload_bytes = 4000U},
            },
    });
    ctx.check(received_snap.applications.size() == 1U &&
                  received_snap.applications.front().display_name == "chrome.exe",
              "excluded app filtered from ranking snapshot");
    ctx.check(received_snap.total_download_bytes_per_sec == 600U,
              "excluded download rate subtracted from total");

    collector.inject_traffic_tick(nfm::host::TrafficTick{
        .seq = 2U,
        .monotonic_ms = 1250U,
        .download_bytes_per_sec = 1000U,
        .upload_bytes_per_sec = 500U,
    });
    ctx.check(received_tick.download_bytes_per_sec == 600U &&
                  received_tick.upload_bytes_per_sec == 400U,
              "traffic tick subtracts excluded app rates");
    ctx.check(collector.connected_applications().size() == 2U,
              "connected applications tracks both observed apps");
}

void test_traffic_history_and_settings_view_model(TestCtx& ctx) {
    using namespace nfm::host::history;
    using namespace nfm::host::surface;

    const auto tmp = std::filesystem::temp_directory_path() / "nfm_host_test_history.json";
    std::error_code ec;
    std::filesystem::remove(tmp, ec);

    TrafficHistoryStore store(tmp, []() { return std::string{"2026-04-15"}; });
    store.on_session_reset("inproc-1");
    ctx.check(store.record_snapshot(
                  nfm::host::RankingSnapshot{
                      .applications = {{.id = "executable:chrome.exe",
                                        .executable_path = "C:\\chrome.exe",
                                        .display_name = "chrome.exe",
                                        .total_download_bytes = 2'048'000U,
                                        .total_upload_bytes = 512'000U}},
                  },
                  {}),
              "records traffic history delta");
    ctx.check(store.save(), "saves traffic history atomically");

    TrafficHistoryStore reloaded(tmp);
    ctx.check(reloaded.load(), "reloads saved traffic history");
    const auto dto = reloaded.export_dto({});
    ctx.check(dto.days.size() == 1U && dto.days.front().date == "2026-04-15",
              "exported history matches recorded date");
    std::filesystem::remove(tmp, ec);

    // SettingsViewModel 1:1 checks: color math, period buckets, drill-down, exclusions, i18n
    ctx.check(normalize_settings_tab("monitor") == SettingsTab::Capsule,
              "legacy monitor -> capsule");
    ctx.check(normalize_hex_color("3af") == std::optional<std::string>{"#33aaff"},
              "3-char hex expands cleanly");
    const auto hsv = hex_to_hsv("#38bdf8");
    ctx.check(hsv_to_hex(hsv).size() == 7U, "HSV round-trip produces valid hex");
    ctx.check(format_bytes_label(1536ULL * 1024ULL) == L"1.5 MB", "format_bytes_label matches 1:1");

    const auto wk = period_key_and_label("2026-04-15", HistoryGranularity::Week);
    ctx.check(wk.key == "2026-04-13" && wk.label == "26/04/13~04/19",
              "Monday-Sunday week period calculation");
    const auto qtr = period_key_and_label("2026-04-15", HistoryGranularity::Quarter);
    ctx.check(qtr.key == "2026-Q2" && qtr.label == "26 Q2", "quarter period calculation");

    SettingsViewModel vm;
    vm.set_history(dto);
    ctx.check(vm.history_view().showing_periods && vm.history_view().rows.size() == 1U,
              "history defaults to time periods");
    vm.drill_down_row(vm.history_view().rows.front());
    ctx.check(!vm.history_view().showing_periods && vm.drill_stack().size() == 1U,
              "drilling into period shows applications");
    vm.pop_breadcrumb_to(-1);
    ctx.check(vm.history_view().showing_periods && vm.drill_stack().empty(),
              "popping breadcrumb returns to root");
    ctx.check(settings_text(true, "settings.title") == L"设置中心" &&
                  settings_text(false, "settings.title") == L"Settings",
              "bilingual i18n lookup works");
}

void test_data_liveness_and_platform_helpers(TestCtx& ctx) {
    using namespace nfm::host::lifecycle;
    using namespace nfm::host::platform;

    DataLivenessMonitor mon;
    const auto t0 = std::chrono::steady_clock::now();
    static_cast<void>(mon.Observe({.now = t0,
                                   .collector_streaming = true,
                                   .frames_received = 1U,
                                   .ranking_frames_received = 1U,
                                   .etw_active = true,
                                   .collector_expected = true}));
    const auto stall_actions = mon.Observe({.now = t0 + std::chrono::seconds{11},
                                            .collector_streaming = true,
                                            .frames_received = 1U,
                                            .ranking_frames_received = 1U,
                                            .etw_active = true,
                                            .collector_expected = true});
    ctx.check(!stall_actions.empty(), "liveness monitor flags 11s collector stall");

    ctx.check(AppUpdater::is_newer_version("0.3.9", "0.3.10") &&
                  !AppUpdater::is_newer_version("0.3.10", "0.3.10"),
              "semver comparison works");
    const auto fmt_rate = TaskbarSpeedWindow::format_rate_parts(2ULL * 1024ULL * 1024ULL,
                                                                nfm::config::SpeedUnit::Bytes);
    ctx.check(fmt_rate.value == L"2.0" && fmt_rate.unit == L"MB/s",
              "taskbar speed formatter matches");

    const auto bounds = nfm::host::app::compute_settings_window_bounds({
        .width_dip = 520,
        .height_dip = 400.0,
        .effective_scale = 1.5,
        .work_area =
            {.work_left_px = 0, .work_top_px = 0, .work_right_px = 1920, .work_bottom_px = 1040},
        .has_work_area = true,
    });
    ctx.check(bounds.width_px == 780 && bounds.height_px == 600, "settings bounds scales with DPI");
    ctx.check(tick_elapsed_from_counter_delta(1000, 10000, std::chrono::milliseconds{250}) ==
                  std::chrono::milliseconds{100},
              "QPC tick delta conversion");
}

} // namespace

int main() {
    TestCtx ctx{};
    test_dock_capsule_coordinator(ctx);
    test_surface_model_and_animation(ctx);
    test_in_process_collector_and_exclusions(ctx);
    test_traffic_history_and_settings_view_model(ctx);
    test_data_liveness_and_platform_helpers(ctx);
    if (ctx.failures != 0) {
        std::cerr << ctx.failures << " host test failure(s)\n";
        return 1;
    }
    std::cout << "host tests passed\n";
    return 0;
}
