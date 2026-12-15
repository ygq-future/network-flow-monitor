#ifndef NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_SETTINGS_WINDOW_H
#define NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_SETTINGS_WINDOW_H

#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/host/host_types.h"
#include "network_flow_monitor/host/surface/settings_view_model.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace nfm::host::surface {

struct SettingsWindowCallbacks {
    std::function<void(const config::AppConfig&)> on_config_changed;
    std::function<void(SettingsTab)> on_route_changed;
    std::function<void(int)> on_desired_height_changed;
    std::function<void()> on_close_requested;
    std::function<void()> on_start_window_drag;
    std::function<void()> on_check_for_update;
    std::function<void()> on_download_and_apply_update;
    std::function<void()> on_request_connected_apps;
    std::function<void()> on_browse_excluded_program;
    std::function<void()> on_request_traffic_history;
};

class NativeSettingsWindow {
  public:
    static constexpr int kFixedWidthDip = 520;
    static constexpr int kMinHeightDip = 150;
    static constexpr int kMaxHeightDip = 640;
    static constexpr float kHeaderHeightDip = 36.0F;

    explicit NativeSettingsWindow(SettingsWindowCallbacks callbacks = {});
    ~NativeSettingsWindow();

    NativeSettingsWindow(const NativeSettingsWindow&) = delete;
    NativeSettingsWindow& operator=(const NativeSettingsWindow&) = delete;
    NativeSettingsWindow(NativeSettingsWindow&&) = delete;
    NativeSettingsWindow& operator=(NativeSettingsWindow&&) = delete;

    bool attach(HWND hwnd);
    void detach() noexcept;

    void set_config(const config::AppConfig& config);
    void set_presentation(SurfacePresentationOptions options);
    void set_route(std::string_view route, bool animate = true);
    void set_connected_apps(std::vector<ConnectedApp> apps);
    void set_history(TrafficHistory history);
    void set_update_status(UpdateStatus status);
    void set_error_banner(std::string message);
    void dismiss_overlays() noexcept;

    void on_resized(SurfaceSizePx size);
    void on_dpi_changed(std::uint32_t dpi);
    bool on_paint(HWND hwnd);
    bool tick(std::chrono::milliseconds elapsed);

    void on_pointer_move_px(ClientPointPx point);
    void on_pointer_leave();
    void on_pointer_down_px(ClientPointPx point);
    void on_pointer_up_px(ClientPointPx point);
    void on_mouse_wheel(ClientPointPx point, int wheel_delta);
    void on_char(wchar_t ch);
    void on_key_down(std::uint32_t vk);
    [[nodiscard]] HCURSOR desired_cursor() const noexcept;

    [[nodiscard]] int desired_height_dip() const noexcept;
    [[nodiscard]] bool has_active_animations() const noexcept;
    [[nodiscard]] SettingsTab active_tab() const noexcept;
    [[nodiscard]] const SettingsViewModel& view_model() const noexcept;
    [[nodiscard]] std::vector<std::string> add_excluded_program(std::string_view exe_name);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nfm::host::surface

#endif // NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_SETTINGS_WINDOW_H
