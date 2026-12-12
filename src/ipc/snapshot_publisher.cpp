#include "network_flow_monitor/ipc/snapshot_publisher.h"

#include "network_flow_monitor/collector/collector_health.h"
#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/ipc/frame_codec.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace nfm::ipc {
namespace {

constexpr auto kTrafficTickInterval = std::chrono::milliseconds{250};
constexpr auto kRankingSnapshotInterval = std::chrono::milliseconds{1000};

PublisherResult PublisherFailure(PublisherError error) noexcept {
    return {.error = error};
}

[[nodiscard]] std::string_view ErrorDomainName(collector::CollectorErrorDomain domain) noexcept {
    switch (domain) {
    case collector::CollectorErrorDomain::None:
        return "none";
    case collector::CollectorErrorDomain::Etw:
        return "ETW";
    case collector::CollectorErrorDomain::Win32:
        return "Win32";
    case collector::CollectorErrorDomain::Tdh:
        return "Tdh";
    case collector::CollectorErrorDomain::ProcessProbe:
        return "process probe";
    case collector::CollectorErrorDomain::ProcessTracker:
        return "process tracker";
    case collector::CollectorErrorDomain::Accumulator:
        return "accumulator";
    case collector::CollectorErrorDomain::Callback:
        return "ETW callback";
    case collector::CollectorErrorDomain::Internal:
        return "internal";
    }
    return "unknown";
}

[[nodiscard]] std::string_view ErrorStageName(collector::CollectorErrorStage stage) noexcept {
    switch (stage) {
    case collector::CollectorErrorStage::None:
        return "none";
    case collector::CollectorErrorStage::StartSession:
        return "start session";
    case collector::CollectorErrorStage::QuerySession:
        return "query session";
    case collector::CollectorErrorStage::FlushSession:
        return "flush session";
    case collector::CollectorErrorStage::StopSession:
        return "stop session";
    case collector::CollectorErrorStage::OpenConsumer:
        return "open consumer";
    case collector::CollectorErrorStage::DecodeTimestamp:
        return "decode timestamp";
    case collector::CollectorErrorStage::DecodeNetworkEvent:
        return "decode network event";
    case collector::CollectorErrorStage::DecodeProcessEvent:
        return "decode process event";
    case collector::CollectorErrorStage::ProbeProcess:
        return "probe process";
    case collector::CollectorErrorStage::ApplyProcessLifecycle:
        return "apply process lifecycle";
    case collector::CollectorErrorStage::AccumulateTraffic:
        return "accumulate traffic";
    case collector::CollectorErrorStage::ProcessTrace:
        return "consume trace";
    case collector::CollectorErrorStage::EventCallback:
        return "event callback";
    case collector::CollectorErrorStage::BufferCallback:
        return "buffer callback";
    }
    return "unknown";
}

// Projection of the collector health into the status frame. The host treats a non-empty reason as
// "the traffic pipeline is not trustworthy" and records it verbatim, so it must name the failing
// component rather than a generic failure. Only a fatal state qualifies: Degraded still delivers
// traffic and carries no reliable cause.
[[nodiscard]] std::string DescribeHealthFailure(const collector::CollectorHealth& health) {
    if (health.state != collector::CollectorState::Failed) {
        return {};
    }
    if (!health.last_error.present()) {
        return "Collector core failed";
    }
    return std::string{ErrorDomainName(health.last_error.domain)} + " " +
           std::string{ErrorStageName(health.last_error.stage)} +
           " failed (code=" + std::to_string(health.last_error.code) + ")";
}

} // namespace

SnapshotPublisher::SnapshotPublisher(std::string collector_instance_id,
                                     std::chrono::steady_clock::time_point instance_started_at,
                                     SnapshotProvider& provider, IpcServer& server)
    : SnapshotPublisher(std::move(collector_instance_id), instance_started_at, provider, server,
                        ranking::RankingOptions{.window = config::DefaultAppConfig().ranking.window,
                                                .top_n = config::kMaximumTopN}) {}

SnapshotPublisher::SnapshotPublisher(std::string collector_instance_id,
                                     std::chrono::steady_clock::time_point instance_started_at,
                                     SnapshotProvider& provider, IpcServer& server,
                                     ranking::RankingOptions ranking_options)
    : collector_instance_id_{std::move(collector_instance_id)},
      instance_started_at_{instance_started_at}, provider_{&provider}, server_{&server} {
    auto create_result = ranking::CreateRankingEngine(ranking_options);
    if (create_result.error == ranking::RankingError::None) {
        ranking_engine_ = std::move(create_result.engine);
    }
}

std::uint64_t SnapshotPublisher::MonotonicMs(
    std::chrono::steady_clock::time_point now,
    std::chrono::steady_clock::time_point started_at) noexcept {
    if (now <= started_at) {
        return 0U;
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - started_at);
    if (elapsed.count() <= 0) {
        return 0U;
    }
    return static_cast<std::uint64_t>(elapsed.count());
}

void SnapshotPublisher::ClientConnected(std::uint64_t client_id,
                                        const HelloMessage& hello) noexcept {
    try {
        const std::scoped_lock lock{mutex_};
        connected_clients_.insert_or_assign(client_id, hello);
    } catch (...) {
        pending_error_ = PublisherError::CaptureFailed;
    }
}

void SnapshotPublisher::ClientDisconnected(std::uint64_t client_id) noexcept {
    const std::scoped_lock lock{mutex_};
    connected_clients_.erase(client_id);
}

std::optional<std::chrono::steady_clock::time_point> SnapshotPublisher::next_deadline()
    const noexcept {
    const std::scoped_lock lock{mutex_};
    if (connected_clients_.empty()) {
        return std::nullopt;
    }
    const auto tick_deadline =
        last_tick_run_.has_value() ? *last_tick_run_ + kTrafficTickInterval : instance_started_at_;
    const auto snapshot_deadline = last_snapshot_run_.has_value()
                                       ? *last_snapshot_run_ + kRankingSnapshotInterval
                                       : instance_started_at_;
    return std::min(tick_deadline, snapshot_deadline);
}

PublisherResult SnapshotPublisher::RunDue(std::chrono::steady_clock::time_point now) noexcept {
    try {
        const std::scoped_lock lock{mutex_};
        PublisherResult result{};
        if (pending_error_ != PublisherError::None) {
            const auto error = pending_error_;
            pending_error_ = PublisherError::None;
            return PublisherFailure(error);
        }
        if (now < instance_started_at_) {
            return PublisherFailure(PublisherError::TimeMovedBackward);
        }
        if (connected_clients_.empty()) {
            return {};
        }

        const bool tick_due =
            !last_tick_run_.has_value() || (now >= *last_tick_run_ + kTrafficTickInterval);
        const bool snapshot_due = !last_snapshot_run_.has_value() ||
                                  (now >= *last_snapshot_run_ + kRankingSnapshotInterval);

        if (!tick_due && !snapshot_due) {
            return {};
        }

        const auto monotonic_ms = MonotonicMs(now, instance_started_at_);
        const auto capture_result = provider_->Capture();
        if (capture_result.error != CaptureError::None) {
            rate_samples_.clear();
            if (tick_due) {
                const TrafficTickMessage zero_tick{
                    .seq = ++tick_sequence_,
                    .monotonic_ms = monotonic_ms,
                    .download_bytes_per_sec = 0U,
                    .upload_bytes_per_sec = 0U,
                };
                static_cast<void>(server_->PublishTrafficTick(zero_tick));
                last_tick_run_ = now;
            }
            if (snapshot_due) {
                const RankingSnapshotMessage empty_snapshot{
                    .seq = ++snapshot_sequence_,
                    .monotonic_ms = monotonic_ms,
                    .status = "WarmingUp",
                    .total_rate = {.download_bytes_per_sec = 0U, .upload_bytes_per_sec = 0U},
                };
                static_cast<void>(server_->PublishRankingSnapshot(empty_snapshot));
                auto failure_reason = DescribeHealthFailure(capture_result.capture.health);
                if (failure_reason.empty()) {
                    failure_reason = "Collector capture failed (source_error=" +
                                     std::to_string(capture_result.source_error) + ")";
                }
                const CollectorStatusMessage inactive_status{
                    .monotonic_ms = monotonic_ms,
                    .etw_session_active = false,
                    .dropped_packets = capture_result.capture.health.events_lost +
                                       capture_result.capture.health.realtime_buffers_lost,
                    .active_pids = 0U,
                    .reason = failure_reason,
                };
                static_cast<void>(server_->PublishCollectorStatus(inactive_status));
                last_snapshot_run_ = now;
            }
            return PublisherFailure(PublisherError::CaptureFailed);
        }

        std::uint64_t total_download = 0U;
        std::uint64_t total_upload = 0U;
        for (const auto& app : capture_result.capture.counters.applications) {
            total_download += app.download_bytes;
            total_upload += app.upload_bytes;
        }

        std::uint64_t download_rate = 0U;
        std::uint64_t upload_rate = 0U;

        rate_samples_.push_back(RateSample{
            .captured_at = now,
            .total_download = total_download,
            .total_upload = total_upload,
        });
        while (rate_samples_.size() > 2U &&
               rate_samples_[1].captured_at + kRankingSnapshotInterval <= now) {
            rate_samples_.pop_front();
        }

        if (rate_samples_.size() >= 2U && now > rate_samples_.front().captured_at) {
            const auto& baseline = rate_samples_.front();
            const auto elapsed_us =
                std::chrono::duration_cast<std::chrono::microseconds>(now - baseline.captured_at)
                    .count();
            if (elapsed_us > 0) {
                const auto delta_download = total_download >= baseline.total_download
                                                ? total_download - baseline.total_download
                                                : 0U;
                const auto delta_upload = total_upload >= baseline.total_upload
                                              ? total_upload - baseline.total_upload
                                              : 0U;
                const double elapsed_seconds = static_cast<double>(elapsed_us) / 1'000'000.0;
                download_rate = static_cast<std::uint64_t>(static_cast<double>(delta_download) /
                                                           elapsed_seconds);
                upload_rate =
                    static_cast<std::uint64_t>(static_cast<double>(delta_upload) / elapsed_seconds);
            }
        }

        ranking::RankingResult ranking_result;
        if (ranking_engine_) {
            ranking_result = ranking_engine_->PushSnapshot(capture_result.capture.counters);
        }

        if (tick_due) {
            const TrafficTickMessage tick{
                .seq = ++tick_sequence_,
                .monotonic_ms = monotonic_ms,
                .download_bytes_per_sec = download_rate,
                .upload_bytes_per_sec = upload_rate,
            };
            const auto pub_result = server_->PublishTrafficTick(tick);
            if (!pub_result.ok()) {
                return PublisherFailure(PublisherError::ServerFailed);
            }
            last_tick_run_ = now;
        }

        if (snapshot_due) {
            std::string status = "WarmingUp";
            std::uint64_t snapshot_dl_rate = download_rate;
            std::uint64_t snapshot_ul_rate = upload_rate;

            RankingSnapshotMessage snapshot{
                .seq = ++snapshot_sequence_,
                .monotonic_ms = monotonic_ms,
                .status = status,
                .total_rate =
                    {
                        .download_bytes_per_sec = snapshot_dl_rate,
                        .upload_bytes_per_sec = snapshot_ul_rate,
                    },
            };

            if (ranking_result.accepted()) {
                if (ranking_result.snapshot.status == ranking::RankingStatus::Ready) {
                    snapshot.status = "Ready";
                    snapshot.total_rate.download_bytes_per_sec = static_cast<std::uint64_t>(
                        std::max(0.0, std::round(ranking_result.snapshot.total_rate
                                                     .download_bytes_per_second)));
                    snapshot.total_rate.upload_bytes_per_sec = static_cast<std::uint64_t>(std::max(
                        0.0,
                        std::round(ranking_result.snapshot.total_rate.upload_bytes_per_second)));
                }
                for (const auto& ranked_app : ranking_result.snapshot.applications) {
                    std::uint64_t cum_dl = 0U;
                    std::uint64_t cum_ul = 0U;
                    for (const auto& counter_app : capture_result.capture.counters.applications) {
                        if (counter_app.id == ranked_app.id) {
                            cum_dl = counter_app.download_bytes;
                            cum_ul = counter_app.upload_bytes;
                            break;
                        }
                    }
                    RankingApplication app_item{
                        .id = ranked_app.id,
                        .executable_path = ranked_app.metadata.icon_key,
                        .display_name = ranked_app.metadata.display_name.empty()
                                            ? ranked_app.id
                                            : ranked_app.metadata.display_name,
                        .icon_key = ranked_app.metadata.icon_key,
                        .download_bytes_per_sec = static_cast<std::uint64_t>(
                            std::max(0.0, std::round(ranked_app.rate.download_bytes_per_second))),
                        .upload_bytes_per_sec = static_cast<std::uint64_t>(
                            std::max(0.0, std::round(ranked_app.rate.upload_bytes_per_second))),
                        .total_download_bytes = cum_dl,
                        .total_upload_bytes = cum_ul,
                    };
                    snapshot.applications.push_back(std::move(app_item));
                }
            }

            for (const auto& counter_app : capture_result.capture.counters.applications) {
                const bool already_present =
                    std::ranges::any_of(snapshot.applications, [&](const RankingApplication& item) {
                        return item.id == counter_app.id;
                    });
                if (!already_present &&
                    (counter_app.download_bytes > 0U || counter_app.upload_bytes > 0U)) {
                    snapshot.applications.push_back(RankingApplication{
                        .id = counter_app.id,
                        .executable_path = counter_app.metadata.icon_key,
                        .display_name = counter_app.metadata.display_name.empty()
                                            ? counter_app.id
                                            : counter_app.metadata.display_name,
                        .icon_key = counter_app.metadata.icon_key,
                        .download_bytes_per_sec = 0U,
                        .upload_bytes_per_sec = 0U,
                        .total_download_bytes = counter_app.download_bytes,
                        .total_upload_bytes = counter_app.upload_bytes,
                    });
                }
            }

            const auto fitted = FitRankingSnapshotPayload(std::move(snapshot));
            if (fitted.dropped_applications > 0U && !ranking_payload_overflow_logged_) {
                ranking_payload_overflow_logged_ = true;
                result.notice = PublisherNotice::RankingPayloadReduced;
                result.dropped_applications = fitted.dropped_applications;
            } else if (fitted.dropped_applications == 0U && ranking_payload_overflow_logged_) {
                ranking_payload_overflow_logged_ = false;
                result.notice = PublisherNotice::RankingPayloadRecovered;
            }

            const auto pub_result = server_->PublishRankingSnapshot(fitted.snapshot);
            if (!pub_result.ok()) {
                return PublisherFailure(PublisherError::ServerFailed);
            }

            const CollectorStatusMessage status_msg{
                .monotonic_ms = monotonic_ms,
                .etw_session_active =
                    capture_result.capture.health.state == collector::CollectorState::Running ||
                    capture_result.capture.health.state == collector::CollectorState::Degraded,
                .dropped_packets = capture_result.capture.health.events_lost +
                                   capture_result.capture.health.realtime_buffers_lost,
                .active_pids = capture_result.capture.active_pids != 0U
                                   ? capture_result.capture.active_pids
                                   : static_cast<std::uint32_t>(
                                         capture_result.capture.counters.applications.size()),
                .reason = DescribeHealthFailure(capture_result.capture.health),
            };
            const auto status_pub_result = server_->PublishCollectorStatus(status_msg);
            if (!status_pub_result.ok()) {
                return PublisherFailure(PublisherError::ServerFailed);
            }

            last_snapshot_run_ = now;
        }

        return result;
    } catch (...) {
        return PublisherFailure(PublisherError::CaptureFailed);
    }
}

} // namespace nfm::ipc
