#ifndef NETWORK_FLOW_MONITOR_HOST_SURFACE_SETTINGS_LOADING_SURFACE_H
#define NETWORK_FLOW_MONITOR_HOST_SURFACE_SETTINGS_LOADING_SURFACE_H

#include "network_flow_monitor/host/surface/native_monitor_surface.h"

#include <chrono>
#include <memory>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace nfm::host::surface {

struct SettingsLoadingOptions {
    bool dark_mode{true};
    bool chinese_locale{false};
    bool reduced_motion{false};
    bool load_failed{false};
};

// Lightweight transient Direct2D/DirectWrite loading overlay painted directly onto the Settings
// HWND while WebView2 cold-starts. Released as soon as WebView2 finishes navigating so it holds
// zero resident memory.
class SettingsLoadingSurface {
  public:
    static constexpr float kHeaderHeightDip = 36.0F;
    static constexpr float kCloseButtonSizeDip = 24.0F;

    SettingsLoadingSurface();
    ~SettingsLoadingSurface();

    SettingsLoadingSurface(const SettingsLoadingSurface&) = delete;
    SettingsLoadingSurface& operator=(const SettingsLoadingSurface&) = delete;
    SettingsLoadingSurface(SettingsLoadingSurface&&) = delete;
    SettingsLoadingSurface& operator=(SettingsLoadingSurface&&) = delete;

    void set_options(SettingsLoadingOptions options) noexcept;
    void advance(std::chrono::milliseconds elapsed) noexcept;
    bool on_pointer_move_px(HWND hwnd, ClientPointPx point) noexcept;
    void on_pointer_leave() noexcept;
    [[nodiscard]] static bool hit_test_close_button_px(HWND hwnd, ClientPointPx point) noexcept;
    [[nodiscard]] static bool hit_test_header_px(HWND hwnd, ClientPointPx point) noexcept;
    [[nodiscard]] float spinner_angle_deg() const noexcept;

    bool paint(HWND hwnd) noexcept;
    void release_resources() noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nfm::host::surface

#endif // NETWORK_FLOW_MONITOR_HOST_SURFACE_SETTINGS_LOADING_SURFACE_H
