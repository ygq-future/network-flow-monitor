#ifndef NETWORK_FLOW_MONITOR_HOST_LIFECYCLE_IN_PROCESS_COLLECTOR_H
#define NETWORK_FLOW_MONITOR_HOST_LIFECYCLE_IN_PROCESS_COLLECTOR_H

#include "network_flow_monitor/collector/windows_etw_session.h"
#include "network_flow_monitor/host/host_types.h"
#include "network_flow_monitor/ranking/ranking_engine.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace nfm::host::lifecycle {

enum class CollectorState : std::uint8_t {
    Stopped,
    Starting,
    Running,
    Failed,
};

struct CollectorInfo {
    CollectorState state{CollectorState::Stopped};
    std::string instance_id;
    std::uint32_t process_id{};
    std::string error_message;
};

using TrafficTickCallback = std::function<void(const TrafficTick&)>;
using RankingSnapshotCallback = std::function<void(const RankingSnapshot&)>;
using RawRankingSnapshotCallback = std::function<void(const RankingSnapshot&)>;
using CollectorStatusCallback = std::function<void(const CollectorStatus&)>;
using SessionResetCallback = std::function<void(const SessionReset&)>;
using DiagnosticCallback = std::function<void(bool is_error, std::string_view message)>;
using ElevationCallback = std::function<bool()>;

[[nodiscard]] std::string_view to_string(CollectorState state) noexcept;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] bool is_application_excluded(std::string_view app_id,
                                           std::string_view executable_path,
                                           std::string_view display_name,
                                           const std::vector<std::string>& excluded_programs);
[[nodiscard]] std::string extract_executable_filename(std::string_view path_or_name);

class InProcessCollector {
  public:
    explicit InProcessCollector(collector::EtwApi* custom_etw_api = nullptr,
                                bool enable_uac_elevation = true);
    ~InProcessCollector();

    InProcessCollector(const InProcessCollector&) = delete;
    InProcessCollector& operator=(const InProcessCollector&) = delete;
    InProcessCollector(InProcessCollector&&) = delete;
    InProcessCollector& operator=(InProcessCollector&&) = delete;

    void set_traffic_tick_callback(TrafficTickCallback callback);
    void set_ranking_snapshot_callback(RankingSnapshotCallback callback);
    void set_raw_ranking_snapshot_callback(RawRankingSnapshotCallback callback);
    void set_collector_status_callback(CollectorStatusCallback callback);
    void set_session_reset_callback(SessionResetCallback callback);
    void set_diagnostic_callback(DiagnosticCallback callback);
    void set_elevated_relaunch_callback(ElevationCallback callback);

    void set_excluded_programs(std::vector<std::string> excluded_programs);
    [[nodiscard]] std::vector<std::string> excluded_programs() const;
    void set_ranking_window(std::chrono::milliseconds window);
    [[nodiscard]] std::vector<ConnectedApp> connected_applications() const;

    bool start();
    void stop();
    bool restart();

    [[nodiscard]] CollectorInfo get_info() const;
    [[nodiscard]] bool is_running() const noexcept;

    // Test/injection seams for deterministic headless verification.
    void inject_traffic_tick(const TrafficTick& tick);
    void inject_ranking_snapshot(const RankingSnapshot& snapshot);
    void inject_collector_status(const CollectorStatus& status);
    void inject_session_reset(const SessionReset& reset);

  private:
    struct RateSample {
        std::chrono::steady_clock::time_point captured_at;
        std::uint64_t total_download{};
        std::uint64_t total_upload{};
    };

    struct CycleFlags {
        bool emit_tick{false};
        bool emit_snapshot{false};
    };

    void run_capture_loop(const std::stop_token& stop_token) noexcept;
    void publish_cycle(std::chrono::steady_clock::time_point now, CycleFlags flags) noexcept;
    void emit_diagnostic(bool is_error, std::string_view message) noexcept;
    static void emit_inactive_notifications(const TrafficTickCallback& tick_cb,
                                            const RankingSnapshotCallback& ranking_cb,
                                            const CollectorStatusCallback& status_cb,
                                            const CollectorInfo& status_snapshot) noexcept;

    collector::WindowsEtwApi default_etw_api_;
    collector::EtwApi* etw_api_{nullptr};
    bool enable_uac_elevation_{true};

    mutable std::mutex mutex_;
    std::condition_variable_any stop_cv_;
    CollectorInfo info_;

    std::unique_ptr<collector::WindowsEtwSession> session_;
    std::unique_ptr<ranking::RankingEngine> ranking_engine_;
    std::jthread worker_;

    std::chrono::steady_clock::time_point started_at_;
    std::uint64_t tick_sequence_{0U};
    std::uint64_t snapshot_sequence_{0U};
    std::uint64_t session_counter_{0U};
    std::deque<RateSample> rate_samples_;
    std::optional<collector::EtwDeliverySample> delivery_sample_;
    std::optional<std::chrono::steady_clock::time_point> delivery_check_at_;
    bool capture_failing_{false};
    std::string last_reported_reason_;

    TrafficTickCallback traffic_tick_cb_;
    RankingSnapshotCallback ranking_snapshot_cb_;
    RawRankingSnapshotCallback raw_ranking_snapshot_cb_;
    CollectorStatusCallback collector_status_cb_;
    SessionResetCallback session_reset_cb_;
    DiagnosticCallback diagnostic_cb_;
    ElevationCallback elevated_relaunch_cb_;

    std::vector<std::string> excluded_programs_;
    std::chrono::milliseconds ranking_window_{2000};
    std::uint64_t excluded_download_bytes_per_sec_{0U};
    std::uint64_t excluded_upload_bytes_per_sec_{0U};
    std::vector<ConnectedApp> observed_connected_apps_;
};

} // namespace nfm::host::lifecycle

#endif // NETWORK_FLOW_MONITOR_HOST_LIFECYCLE_IN_PROCESS_COLLECTOR_H
