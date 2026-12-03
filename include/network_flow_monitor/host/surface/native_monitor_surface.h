#ifndef NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_MONITOR_SURFACE_H
#define NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_MONITOR_SURFACE_H

#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/host/bridge/bridge_types.h"
#include "network_flow_monitor/host/surface/monitor_surface_model.h"

#include <chrono>
#include <cstdint>
#include <memory>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace nfm::host::surface {

struct ClientPointPx {
    int x_px{0};
    int y_px{0};
};

struct SurfaceSizePx {
    int width_px{0};
    int height_px{0};
};

class NativeMonitorSurface {
  public:
    NativeMonitorSurface();
    ~NativeMonitorSurface();

    NativeMonitorSurface(const NativeMonitorSurface&) = delete;
    NativeMonitorSurface& operator=(const NativeMonitorSurface&) = delete;
    NativeMonitorSurface(NativeMonitorSurface&&) = delete;
    NativeMonitorSurface& operator=(NativeMonitorSurface&&) = delete;

    bool attach(HWND hwnd);
    void detach() noexcept;

    void set_config(const config::AppConfig& config, SurfacePresentationOptions options);
    void set_surface_state(SurfaceVisibilityState state);
    void on_traffic_tick(const bridge::TrafficTickDto& tick);
    void on_ranking_snapshot(const bridge::RankingSnapshotDto& snapshot);
    void on_collector_status(const bridge::CollectorStatusDto& status);
    void on_session_reset(const bridge::SessionResetDto& reset);
    void on_window_resized(SurfaceSizePx size);
    void on_dpi_changed(std::uint32_t dpi);

    // Advances active animations and repaints if needed. Returns true when a frame was presented.
    bool tick_and_render(std::chrono::milliseconds elapsed);
    // Forces a paint if dirty or explicitly requested.
    bool render_if_needed(bool force = false);

    // Pointer interaction in client physical pixels.
    void on_pointer_move_px(ClientPointPx point);
    void on_pointer_leave();
    SurfaceHitTarget on_pointer_down_px(ClientPointPx point);
    SurfaceInteractionAction on_pointer_up_px(ClientPointPx point);
    void cancel_pointer_press();

    [[nodiscard]] int desired_panel_height_dip() const noexcept;
    [[nodiscard]] bool is_panel_mounted() const noexcept;
    [[nodiscard]] bool has_active_animations() const noexcept;
    [[nodiscard]] bool needs_frame() const noexcept;
    [[nodiscard]] const MonitorSurfaceModel& model() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace nfm::host::surface

#endif // NETWORK_FLOW_MONITOR_HOST_SURFACE_NATIVE_MONITOR_SURFACE_H
