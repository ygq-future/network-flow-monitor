#ifndef NETWORK_FLOW_MONITOR_COLLECTOR_COLLECTOR_LOG_H
#define NETWORK_FLOW_MONITOR_COLLECTOR_COLLECTOR_LOG_H

#include <cstdint>
#include <filesystem>
#include <string_view>

namespace nfm::collector {

enum class CollectorLogSeverity : std::uint8_t {
    Info,
    Warning,
    Error,
};

// Append-only ETW session log, opened by the host for the in-process collector. It keeps the raw
// session start/stop/stall edges that the host's own diagnostic stream does not observe.
// Writes are no-ops until OpenCollectorLog succeeds.
void OpenCollectorLog(const std::filesystem::path& file_path) noexcept;
void CloseCollectorLog() noexcept;
void WriteCollectorLog(CollectorLogSeverity severity, std::string_view message) noexcept;

[[nodiscard]] bool CollectorLogIsOpen() noexcept;

} // namespace nfm::collector

#endif // NETWORK_FLOW_MONITOR_COLLECTOR_COLLECTOR_LOG_H
