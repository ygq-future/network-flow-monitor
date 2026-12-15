#ifndef NETWORK_FLOW_MONITOR_HOST_HOST_TYPES_H
#define NETWORK_FLOW_MONITOR_HOST_HOST_TYPES_H

#include "network_flow_monitor/config/app_config.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nfm::host {

enum class SurfaceKind : std::uint8_t {
    Tray,
    Capsule,
    Panel,
    Settings,
};

[[nodiscard]] constexpr std::string_view to_string(SurfaceKind surface) noexcept {
    switch (surface) {
    case SurfaceKind::Tray:
        return "tray";
    case SurfaceKind::Capsule:
        return "capsule";
    case SurfaceKind::Panel:
        return "panel";
    case SurfaceKind::Settings:
        return "settings";
    }
    return "capsule";
}

struct TrafficTick {
    std::uint64_t seq{};
    std::uint64_t monotonic_ms{};
    std::uint64_t download_bytes_per_sec{};
    std::uint64_t upload_bytes_per_sec{};

    bool operator==(const TrafficTick&) const = default;
};

struct RankingApp {
    std::string id;
    std::string executable_path;
    std::string display_name;
    std::uint64_t download_bytes_per_sec{};
    std::uint64_t upload_bytes_per_sec{};
    std::uint64_t total_download_bytes{};
    std::uint64_t total_upload_bytes{};

    bool operator==(const RankingApp&) const = default;
};

struct RankingSnapshot {
    std::uint64_t seq{};
    std::uint64_t monotonic_ms{};
    std::string status{"Ready"};
    std::uint64_t total_download_bytes_per_sec{};
    std::uint64_t total_upload_bytes_per_sec{};
    std::vector<RankingApp> applications;

    bool operator==(const RankingSnapshot&) const = default;
};

struct CollectorStatus {
    std::uint64_t monotonic_ms{};
    bool etw_session_active{true};
    std::uint64_t dropped_packets{};
    std::uint32_t active_pids{};
    std::string state{"Running"};
    std::uint32_t process_id{};
    std::string instance_id;
    bool is_elevated{false};
    std::string last_error;

    bool operator==(const CollectorStatus&) const = default;
};

[[nodiscard]] inline bool is_collector_status_connected(const CollectorStatus& status) noexcept {
    return status.etw_session_active && (status.state == "Running" || status.state == "Starting");
}

struct SessionReset {
    std::string collector_instance_id;
    std::uint32_t collector_pid{};

    bool operator==(const SessionReset&) const = default;
};

struct UpdateStatus {
    std::string state{"Idle"};
    std::string current_version;
    std::string latest_version;
    std::uint8_t download_progress_percent{0};
    std::string error_message;

    bool operator==(const UpdateStatus&) const = default;
};

struct ConnectedApp {
    std::string id;
    std::string executable_path;
    std::string executable_name;
    std::string display_name;
    std::uint64_t total_download_bytes{};
    std::uint64_t total_upload_bytes{};

    bool operator==(const ConnectedApp&) const = default;
};

struct TrafficHistoryAppEntry {
    std::string app_id;
    std::string executable_path;
    std::string executable_name;
    std::string display_name;
    std::uint64_t download_bytes{};
    std::uint64_t upload_bytes{};

    bool operator==(const TrafficHistoryAppEntry&) const = default;
};

struct TrafficHistoryDay {
    std::string date;
    std::uint64_t total_download_bytes{};
    std::uint64_t total_upload_bytes{};
    std::vector<TrafficHistoryAppEntry> applications;

    bool operator==(const TrafficHistoryDay&) const = default;
};

struct TrafficHistory {
    std::uint32_t schema_version{1U};
    std::vector<TrafficHistoryDay> days;

    bool operator==(const TrafficHistory&) const = default;
};

} // namespace nfm::host

#endif // NETWORK_FLOW_MONITOR_HOST_HOST_TYPES_H
