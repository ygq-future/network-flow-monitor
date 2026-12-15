#include "network_flow_monitor/host/lifecycle/in_process_collector.h"

#include "network_flow_monitor/collector/etw_authorization.h"
#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/host/platform/startup_registration.h"
#include "network_flow_monitor/process/identity_resolver.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <iphlpapi.h>
#include <shellapi.h>
#include <unordered_map>
#include <utility>

namespace nfm::host::lifecycle {
namespace {

constexpr auto kTickInterval = std::chrono::milliseconds{250};
constexpr auto kSnapshotInterval = std::chrono::milliseconds{1000};
constexpr auto kDeliveryCheckInterval = std::chrono::seconds{5};
constexpr std::size_t kMaxConnectedApps = 256U;

char to_lower_ascii(char ch) noexcept {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

std::string normalize_rule_token(std::string_view input) {
    while (!input.empty() &&
           (input.front() == ' ' || input.front() == '\t' || input.front() == '"')) {
        input.remove_prefix(1U);
    }
    while (!input.empty() && (input.back() == ' ' || input.back() == '\t' || input.back() == '"')) {
        input.remove_suffix(1U);
    }
    std::string out;
    out.reserve(input.size());
    for (const char ch : input) {
        out.push_back(ch == '/' ? '\\' : to_lower_ascii(ch));
    }
    return out;
}

std::string strip_exe_extension(std::string_view input) {
    if (input.size() > 4U && input.ends_with(".exe")) {
        return std::string{input.substr(0U, input.size() - 4U)};
    }
    return std::string{input};
}

[[nodiscard]] std::uint64_t query_network_stack_activity() noexcept {
    std::uint64_t activity = 0U;
    MIB_TCPSTATS tcp{};
    if (::GetTcpStatistics(&tcp) == NO_ERROR) {
        activity += static_cast<std::uint64_t>(tcp.dwInSegs) + tcp.dwOutSegs;
    }
    MIB_UDPSTATS udp{};
    if (::GetUdpStatistics(&udp) == NO_ERROR) {
        activity += static_cast<std::uint64_t>(udp.dwInDatagrams) + udp.dwOutDatagrams;
    }
    return activity;
}

[[nodiscard]] std::string describe_health_failure(const collector::CollectorHealth& health) {
    if (health.state != collector::CollectorState::Failed) {
        return {};
    }
    if (!health.last_error.present()) {
        return "Collector core failed";
    }
    return "ETW pipeline failed (domain=" +
           std::to_string(static_cast<std::uint32_t>(health.last_error.domain)) +
           ", stage=" + std::to_string(static_cast<std::uint32_t>(health.last_error.stage)) +
           ", code=" + std::to_string(health.last_error.code) + ")";
}

[[nodiscard]] bool run_one_time_etw_authorization(DWORD* error_out) noexcept {
    try {
        const auto exe = platform::StartupRegistration::current_executable_path();
        if (exe.empty()) {
            if (error_out != nullptr) {
                *error_out = ERROR_FILE_NOT_FOUND;
            }
            return false;
        }
        const std::wstring exe_str = exe.wstring();
        const std::wstring dir_str = exe.parent_path().wstring();
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        sei.lpVerb = L"runas";
        sei.lpFile = exe_str.c_str();
        sei.lpParameters = L"--authorize-etw";
        sei.lpDirectory = dir_str.empty() ? nullptr : dir_str.c_str();
        sei.nShow = SW_HIDE;
        if (::ShellExecuteExW(&sei) == FALSE) {
            if (error_out != nullptr) {
                *error_out = ::GetLastError();
            }
            return false;
        }
        DWORD exit_code = ERROR_GEN_FAILURE;
        if (sei.hProcess != nullptr) {
            static_cast<void>(::WaitForSingleObject(sei.hProcess, 15'000U));
            static_cast<void>(::GetExitCodeProcess(sei.hProcess, &exit_code));
            ::CloseHandle(sei.hProcess);
        }
        if (error_out != nullptr) {
            *error_out = exit_code;
        }
        return exit_code == 0U;
    } catch (...) {
        if (error_out != nullptr) {
            *error_out = ERROR_NOT_ENOUGH_MEMORY;
        }
        return false;
    }
}

[[nodiscard]] std::uint64_t elapsed_ms(std::chrono::steady_clock::duration d) noexcept {
    return d.count() > 0 ? static_cast<std::uint64_t>(
                               std::chrono::duration_cast<std::chrono::milliseconds>(d).count())
                         : 0U;
}

} // namespace

std::string_view to_string(CollectorState state) noexcept {
    switch (state) {
    case CollectorState::Stopped:
        return "Stopped";
    case CollectorState::Starting:
        return "Starting";
    case CollectorState::Running:
        return "Running";
    case CollectorState::Failed:
        return "Failed";
    }
    return "Stopped";
}

std::string extract_executable_filename(std::string_view path_or_name) {
    if (path_or_name.starts_with("executable:")) {
        path_or_name.remove_prefix(11U);
    }
    if (const std::size_t slash = path_or_name.find_last_of("\\/");
        slash != std::string_view::npos) {
        path_or_name.remove_prefix(slash + 1U);
    }
    return std::string{path_or_name};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool is_application_excluded(std::string_view app_id, std::string_view executable_path,
                             std::string_view display_name,
                             const std::vector<std::string>& excluded_programs) {
    if (excluded_programs.empty()) {
        return false;
    }
    const std::string cdisp = process::CanonicalizeExecutablePathOrName(display_name);
    const std::string cpath = process::CanonicalizeExecutableWithHint(
        {.path_or_name = executable_path, .executable_hint = cdisp});
    const std::string nid = normalize_rule_token(app_id);
    const std::string npath = normalize_rule_token(cpath);
    const std::string ndisp = normalize_rule_token(cdisp);
    const std::string fname = normalize_rule_token(process::CanonicalizeExecutableWithHint(
        {.path_or_name = extract_executable_filename(!cpath.empty() ? cpath : app_id),
         .executable_hint = cdisp}));
    const std::string estem = strip_exe_extension(fname);
    const std::string dstem = strip_exe_extension(ndisp);
    return std::ranges::any_of(excluded_programs, [&](const auto& raw_rule) {
        const std::string rule = normalize_rule_token(raw_rule);
        if (rule.empty()) {
            return false;
        }
        const std::string rfname = normalize_rule_token(extract_executable_filename(rule));
        const std::string rstem = strip_exe_extension(rfname);
        if (rule == nid || (!npath.empty() && rule == npath) || (!ndisp.empty() && rule == ndisp) ||
            (!fname.empty() && (rule == fname || rfname == fname))) {
            return true;
        }
        return !rstem.empty() &&
               ((!estem.empty() && rstem == estem) || (!dstem.empty() && rstem == dstem));
    });
}

InProcessCollector::InProcessCollector(collector::EtwApi* custom_etw_api, bool enable_uac_elevation)
    : etw_api_(custom_etw_api != nullptr ? custom_etw_api : &default_etw_api_),
      enable_uac_elevation_(enable_uac_elevation) {}

InProcessCollector::~InProcessCollector() {
    try {
        stop();
    } catch (...) {
    }
}

void InProcessCollector::set_traffic_tick_callback(TrafficTickCallback callback) {
    const std::scoped_lock lock(mutex_);
    traffic_tick_cb_ = std::move(callback);
}
void InProcessCollector::set_ranking_snapshot_callback(RankingSnapshotCallback callback) {
    const std::scoped_lock lock(mutex_);
    ranking_snapshot_cb_ = std::move(callback);
}
void InProcessCollector::set_raw_ranking_snapshot_callback(RawRankingSnapshotCallback callback) {
    const std::scoped_lock lock(mutex_);
    raw_ranking_snapshot_cb_ = std::move(callback);
}
void InProcessCollector::set_collector_status_callback(CollectorStatusCallback callback) {
    const std::scoped_lock lock(mutex_);
    collector_status_cb_ = std::move(callback);
}
void InProcessCollector::set_session_reset_callback(SessionResetCallback callback) {
    const std::scoped_lock lock(mutex_);
    session_reset_cb_ = std::move(callback);
}
void InProcessCollector::set_diagnostic_callback(DiagnosticCallback callback) {
    const std::scoped_lock lock(mutex_);
    diagnostic_cb_ = std::move(callback);
}
void InProcessCollector::set_elevated_relaunch_callback(ElevationCallback callback) {
    const std::scoped_lock lock(mutex_);
    elevated_relaunch_cb_ = std::move(callback);
}
void InProcessCollector::set_excluded_programs(std::vector<std::string> excluded_programs) {
    const std::scoped_lock lock(mutex_);
    excluded_programs_ = std::move(excluded_programs);
}
std::vector<std::string> InProcessCollector::excluded_programs() const {
    const std::scoped_lock lock(mutex_);
    return excluded_programs_;
}
void InProcessCollector::set_ranking_window(std::chrono::milliseconds window) {
    const std::scoped_lock lock(mutex_);
    ranking_window_ = window;
    if (ranking_engine_) {
        static_cast<void>(ranking_engine_->UpdateOptions(
            ranking::RankingOptions{.window = window, .top_n = config::kMaximumTopN}));
    }
}
std::vector<ConnectedApp> InProcessCollector::connected_applications() const {
    const std::scoped_lock lock(mutex_);
    auto apps = observed_connected_apps_;
    std::ranges::sort(apps, [](const ConnectedApp& a, const ConnectedApp& b) {
        const auto ta = a.total_download_bytes + a.total_upload_bytes;
        const auto tb = b.total_download_bytes + b.total_upload_bytes;
        return ta != tb ? (ta > tb) : (a.display_name < b.display_name);
    });
    return apps;
}
CollectorInfo InProcessCollector::get_info() const {
    const std::scoped_lock lock(mutex_);
    return info_;
}
bool InProcessCollector::is_running() const noexcept {
    const std::scoped_lock lock(mutex_);
    return info_.state == CollectorState::Running;
}

void InProcessCollector::emit_diagnostic(bool is_error, std::string_view message) noexcept {
    try {
        DiagnosticCallback cb;
        {
            const std::scoped_lock lock(mutex_);
            cb = diagnostic_cb_;
        }
        if (cb) {
            cb(is_error, message);
        }
    } catch (...) {
    }
}

void InProcessCollector::emit_inactive_notifications(
    const TrafficTickCallback& tick_cb, const RankingSnapshotCallback& ranking_cb,
    const CollectorStatusCallback& status_cb, const CollectorInfo& status_snapshot) noexcept {
    try {
        const auto now_ms = static_cast<std::uint64_t>(::GetTickCount64());
        if (tick_cb) {
            tick_cb({.seq = 0U, .monotonic_ms = now_ms});
        }
        if (ranking_cb) {
            ranking_cb({.seq = 0U, .monotonic_ms = now_ms, .status = "Ready"});
        }
        if (status_cb) {
            status_cb({.monotonic_ms = now_ms,
                       .etw_session_active = false,
                       .state = std::string{to_string(status_snapshot.state)},
                       .process_id = status_snapshot.process_id,
                       .instance_id = status_snapshot.instance_id,
                       .is_elevated = collector::IsCurrentProcessElevated(),
                       .last_error = status_snapshot.error_message});
        }
    } catch (...) {
    }
}

bool InProcessCollector::start() {
    stop();
    const auto pid = static_cast<std::uint32_t>(::GetCurrentProcessId());
    if (collector::IsCurrentProcessElevated()) {
        static_cast<void>(collector::AuthorizeCollectorForCurrentUser());
    }
    static_cast<void>(collector::EnableCollectorPrivileges());

    const collector::WindowsEtwSessionOptions opts{
        .existing_session_policy = collector::ExistingSessionPolicy::StopAndRetry};
    auto session = std::make_unique<collector::WindowsEtwSession>(*etw_api_, opts);
    auto started = session->Start();

    if (!started.ok() && started.error == collector::WindowsEtwSessionError::AccessDenied &&
        enable_uac_elevation_ && !collector::IsCurrentProcessElevated()) {
        DWORD auth_err = ERROR_SUCCESS;
        emit_diagnostic(false, "ETW access denied; requesting one-time UAC ETW authorization");
        if (run_one_time_etw_authorization(&auth_err)) {
            static_cast<void>(collector::EnableCollectorPrivileges());
            session = std::make_unique<collector::WindowsEtwSession>(*etw_api_, opts);
            started = session->Start();
            if (!started.ok() && started.error == collector::WindowsEtwSessionError::AccessDenied) {
                ElevationCallback relaunch;
                {
                    const std::scoped_lock lock(mutex_);
                    relaunch = elevated_relaunch_cb_;
                }
                if (relaunch && relaunch()) {
                    emit_diagnostic(false, "One-time ETW authorization persisted; handing off to "
                                           "elevated session");
                    return true;
                }
            }
        } else {
            started.win32_error = auth_err;
        }
    }

    SessionResetCallback reset_cb;
    CollectorStatusCallback status_cb;
    CollectorInfo snap;
    std::string instance_id;
    {
        const std::scoped_lock lock(mutex_);
        ++session_counter_;
        instance_id = "inproc-" + std::to_string(pid) + "-" + std::to_string(session_counter_);
        info_.process_id = pid;
        info_.instance_id = instance_id;
        rate_samples_.clear();
        delivery_sample_.reset();
        delivery_check_at_.reset();
        capture_failing_ = false;
        last_reported_reason_.clear();
        tick_sequence_ = 0U;
        snapshot_sequence_ = 0U;
        started_at_ = std::chrono::steady_clock::now();

        if (!started.ok()) {
            info_.state = CollectorState::Failed;
            info_.error_message = started.win32_error == ERROR_CANCELLED
                                      ? "Administrator UAC prompt was declined (win32_error=1223)"
                                      : ("In-process ETW session start failed (win32_error=" +
                                         std::to_string(started.win32_error) + ")");
        } else {
            ranking_engine_ = ranking::CreateRankingEngine(
                                  {.window = ranking_window_, .top_n = config::kMaximumTopN})
                                  .engine;
            session_ = std::move(session);
            info_.state = CollectorState::Running;
            info_.error_message.clear();
            reset_cb = session_reset_cb_;
            worker_ = std::jthread([this](const std::stop_token& st) { run_capture_loop(st); });
        }
        status_cb = collector_status_cb_;
        snap = info_;
    }

    if (snap.state != CollectorState::Running) {
        emit_diagnostic(true, snap.error_message);
        if (status_cb) {
            status_cb({.monotonic_ms = static_cast<std::uint64_t>(::GetTickCount64()),
                       .etw_session_active = false,
                       .state = "Failed",
                       .process_id = snap.process_id,
                       .instance_id = snap.instance_id,
                       .is_elevated = collector::IsCurrentProcessElevated(),
                       .last_error = snap.error_message});
        }
        return false;
    }
    emit_diagnostic(false, "In-process ETW collector started (pid=" + std::to_string(pid) +
                               ", instance=" + instance_id + ")");
    if (reset_cb) {
        reset_cb({.collector_instance_id = instance_id, .collector_pid = pid});
    }
    if (status_cb) {
        status_cb({.monotonic_ms = 0U,
                   .etw_session_active = true,
                   .state = "Running",
                   .process_id = pid,
                   .instance_id = instance_id,
                   .is_elevated = collector::IsCurrentProcessElevated()});
    }
    return true;
}

void InProcessCollector::stop() {
    std::jthread worker;
    std::unique_ptr<collector::WindowsEtwSession> sess;
    TrafficTickCallback tick_cb;
    RankingSnapshotCallback rank_cb;
    CollectorStatusCallback status_cb;
    CollectorInfo snap;
    bool active = false;
    {
        const std::scoped_lock lock(mutex_);
        active = (info_.state == CollectorState::Running ||
                  info_.state == CollectorState::Starting || session_ != nullptr);
        if (worker_.joinable()) {
            worker_.request_stop();
            worker = std::move(worker_);
        }
        stop_cv_.notify_all();
    }
    if (worker.joinable()) {
        worker.join();
    }
    {
        const std::scoped_lock lock(mutex_);
        sess = std::move(session_);
        ranking_engine_.reset();
        info_.state = CollectorState::Stopped;
        tick_cb = traffic_tick_cb_;
        rank_cb = ranking_snapshot_cb_;
        status_cb = collector_status_cb_;
        snap = info_;
    }
    if (sess) {
        static_cast<void>(sess->Stop());
    }
    if (active) {
        emit_inactive_notifications(tick_cb, rank_cb, status_cb, snap);
    }
}

bool InProcessCollector::restart() {
    stop();
    return start();
}

void InProcessCollector::run_capture_loop(const std::stop_token& stop_token) noexcept {
    try {
        auto next_tick = std::chrono::steady_clock::now();
        auto next_snap = next_tick;
        while (!stop_token.stop_requested()) {
            const auto now = std::chrono::steady_clock::now();
            const bool t_due = (now >= next_tick);
            const bool s_due = (now >= next_snap);
            if (t_due || s_due) {
                publish_cycle(now, {.emit_tick = t_due, .emit_snapshot = s_due});
                if (t_due) {
                    next_tick = now + kTickInterval;
                }
                if (s_due) {
                    next_snap = now + kSnapshotInterval;
                }
            }
            std::unique_lock lock(mutex_);
            stop_cv_.wait_until(lock, stop_token, std::min(next_tick, next_snap),
                                [] { return false; });
        }
    } catch (...) {
        emit_diagnostic(true, "In-process capture loop terminated unexpectedly");
    }
}

void InProcessCollector::publish_cycle(std::chrono::steady_clock::time_point now,
                                       CycleFlags flags) noexcept {
    try {
        collector::WindowsEtwSession* sess = nullptr;
        std::chrono::steady_clock::time_point started_at{};
        {
            const std::scoped_lock lock(mutex_);
            sess = session_.get();
            started_at = started_at_;
        }
        if (sess == nullptr) {
            return;
        }
        const auto mono_ms = elapsed_ms(now - started_at);
        sess->AdvanceWatermarkToWallClock();
        const auto flushed = sess->FlushAndQuery();
        if (!flushed.ok()) {
            rate_samples_.clear();
            if (!capture_failing_) {
                capture_failing_ = true;
                emit_diagnostic(true, "In-process ETW capture failed (win32_error=" +
                                          std::to_string(flushed.win32_error) + ")");
            }
            if (flags.emit_tick) {
                inject_traffic_tick({.seq = ++tick_sequence_, .monotonic_ms = mono_ms});
            }
            if (flags.emit_snapshot) {
                inject_ranking_snapshot(
                    {.seq = ++snapshot_sequence_, .monotonic_ms = mono_ms, .status = "WarmingUp"});
                const auto h = sess->health();
                auto reason = describe_health_failure(h);
                if (reason.empty()) {
                    reason =
                        "ETW flush/query failed (code=" + std::to_string(flushed.win32_error) + ")";
                }
                inject_collector_status({.monotonic_ms = mono_ms,
                                         .etw_session_active = false,
                                         .dropped_packets = h.events_lost + h.realtime_buffers_lost,
                                         .last_error = std::move(reason)});
            }
            return;
        }
        if (capture_failing_) {
            capture_failing_ = false;
            emit_diagnostic(false, "In-process ETW capture recovered");
        }

        auto health = sess->health();
        if (!delivery_check_at_ || now - *delivery_check_at_ >= kDeliveryCheckInterval) {
            const collector::EtwDeliverySample cur{.stack_activity = query_network_stack_activity(),
                                                   .events_received = health.events_received};
            if (delivery_sample_ && collector::IsEtwDeliveryStalled(*delivery_sample_, cur)) {
                sess->MarkDeliveryStalled(cur.stack_activity - delivery_sample_->stack_activity);
                health = sess->health();
            }
            delivery_sample_ = cur;
            delivery_check_at_ = now;
        }

        auto counters = sess->MakeSnapshot(now);
        const auto active_pids = static_cast<std::uint32_t>(sess->active_process_count());
        std::uint64_t total_dl = 0U;
        std::uint64_t total_ul = 0U;
        for (const auto& app : counters.applications) {
            total_dl += app.download_bytes;
            total_ul += app.upload_bytes;
        }

        rate_samples_.push_back(
            {.captured_at = now, .total_download = total_dl, .total_upload = total_ul});
        while (rate_samples_.size() > 2U &&
               rate_samples_[1].captured_at + kSnapshotInterval <= now) {
            rate_samples_.pop_front();
        }
        std::uint64_t dl_rate = 0U;
        std::uint64_t ul_rate = 0U;
        if (rate_samples_.size() >= 2U && now > rate_samples_.front().captured_at) {
            const auto& base = rate_samples_.front();
            const auto us =
                std::chrono::duration_cast<std::chrono::microseconds>(now - base.captured_at)
                    .count();
            if (us > 0) {
                const double sec = static_cast<double>(us) / 1'000'000.0;
                dl_rate = static_cast<std::uint64_t>(
                    static_cast<double>(
                        total_dl >= base.total_download ? total_dl - base.total_download : 0U) /
                    sec);
                ul_rate = static_cast<std::uint64_t>(
                    static_cast<double>(total_ul >= base.total_upload ? total_ul - base.total_upload
                                                                      : 0U) /
                    sec);
            }
        }

        ranking::RankingResult rres;
        {
            const std::scoped_lock lock(mutex_);
            if (ranking_engine_) {
                rres = ranking_engine_->PushSnapshot(counters);
            }
        }
        if (flags.emit_tick) {
            inject_traffic_tick({.seq = ++tick_sequence_,
                                 .monotonic_ms = mono_ms,
                                 .download_bytes_per_sec = dl_rate,
                                 .upload_bytes_per_sec = ul_rate});
        }
        if (flags.emit_snapshot) {
            RankingSnapshot snap{.seq = ++snapshot_sequence_,
                                 .monotonic_ms = mono_ms,
                                 .status = "WarmingUp",
                                 .total_download_bytes_per_sec = dl_rate,
                                 .total_upload_bytes_per_sec = ul_rate};
            std::unordered_map<std::string_view, const ranking::ApplicationCounters*> cidx;
            cidx.reserve(counters.applications.size());
            for (const auto& ca : counters.applications) {
                cidx.emplace(ca.id, &ca);
            }
            if (rres.accepted()) {
                if (rres.snapshot.status == ranking::RankingStatus::Ready) {
                    snap.status = "Ready";
                    snap.total_download_bytes_per_sec = static_cast<std::uint64_t>(std::max(
                        0.0, std::round(rres.snapshot.total_rate.download_bytes_per_second)));
                    snap.total_upload_bytes_per_sec = static_cast<std::uint64_t>(std::max(
                        0.0, std::round(rres.snapshot.total_rate.upload_bytes_per_second)));
                }
                snap.applications.reserve(counters.applications.size());
                for (const auto& rk : rres.snapshot.applications) {
                    std::uint64_t cdl = 0U;
                    std::uint64_t cul = 0U;
                    if (const auto it = cidx.find(rk.id); it != cidx.end()) {
                        cdl = it->second->download_bytes;
                        cul = it->second->upload_bytes;
                        cidx.erase(it);
                    }
                    snap.applications.push_back({
                        .id = rk.id,
                        .executable_path = rk.metadata.icon_key,
                        .display_name =
                            rk.metadata.display_name.empty() ? rk.id : rk.metadata.display_name,
                        .download_bytes_per_sec = static_cast<std::uint64_t>(
                            std::max(0.0, std::round(rk.rate.download_bytes_per_second))),
                        .upload_bytes_per_sec = static_cast<std::uint64_t>(
                            std::max(0.0, std::round(rk.rate.upload_bytes_per_second))),
                        .total_download_bytes = cdl,
                        .total_upload_bytes = cul,
                    });
                }
            }
            for (const auto& entry : cidx) {
                const auto* ca = entry.second;
                if (ca->download_bytes > 0U || ca->upload_bytes > 0U) {
                    snap.applications.push_back({
                        .id = ca->id,
                        .executable_path = ca->metadata.icon_key,
                        .display_name =
                            ca->metadata.display_name.empty() ? ca->id : ca->metadata.display_name,
                        .total_download_bytes = ca->download_bytes,
                        .total_upload_bytes = ca->upload_bytes,
                    });
                }
            }
            inject_ranking_snapshot(snap);
            inject_collector_status({
                .monotonic_ms = mono_ms,
                .etw_session_active = health.state == collector::CollectorState::Running ||
                                      health.state == collector::CollectorState::Degraded,
                .dropped_packets = health.events_lost + health.realtime_buffers_lost,
                .active_pids = active_pids != 0U
                                   ? active_pids
                                   : static_cast<std::uint32_t>(counters.applications.size()),
                .last_error = describe_health_failure(health),
            });
        }
    } catch (...) {
    }
}

void InProcessCollector::inject_traffic_tick(const TrafficTick& tick) {
    TrafficTickCallback cb;
    std::uint64_t edl = 0U;
    std::uint64_t eul = 0U;
    {
        const std::scoped_lock lock(mutex_);
        cb = traffic_tick_cb_;
        edl = excluded_download_bytes_per_sec_;
        eul = excluded_upload_bytes_per_sec_;
    }
    if (cb) {
        cb({.seq = tick.seq,
            .monotonic_ms = tick.monotonic_ms,
            .download_bytes_per_sec =
                tick.download_bytes_per_sec > edl ? tick.download_bytes_per_sec - edl : 0U,
            .upload_bytes_per_sec =
                tick.upload_bytes_per_sec > eul ? tick.upload_bytes_per_sec - eul : 0U});
    }
}

void InProcessCollector::inject_ranking_snapshot(const RankingSnapshot& snapshot) {
    RankingSnapshotCallback cb;
    RawRankingSnapshotCallback raw_cb;
    std::vector<std::string> excluded;
    {
        const std::scoped_lock lock(mutex_);
        cb = ranking_snapshot_cb_;
        raw_cb = raw_ranking_snapshot_cb_;
        excluded = excluded_programs_;
    }
    if (raw_cb) {
        raw_cb(snapshot);
    }

    std::uint64_t excl_dl = 0U;
    std::uint64_t excl_ul = 0U;
    std::uint64_t inc_dl = 0U;
    std::uint64_t inc_ul = 0U;
    std::vector<ConnectedApp> observed_batch;
    observed_batch.reserve(snapshot.applications.size());

    RankingSnapshot filtered{
        .seq = snapshot.seq,
        .monotonic_ms = snapshot.monotonic_ms,
        .status = snapshot.status,
        .total_download_bytes_per_sec = snapshot.total_download_bytes_per_sec,
        .total_upload_bytes_per_sec = snapshot.total_upload_bytes_per_sec,
    };
    filtered.applications.reserve(snapshot.applications.size());

    for (const auto& app : snapshot.applications) {
        const std::string cdisp = process::CanonicalizeExecutablePathOrName(app.display_name);
        const std::string cexe = process::CanonicalizeExecutableWithHint(
            {.path_or_name = app.executable_path, .executable_hint = cdisp});
        std::string cid = app.id;
        if (cid.starts_with("executable:")) {
            cid = "executable:" + process::CanonicalizeExecutableWithHint(
                                      {.path_or_name = std::string_view{app.id}.substr(11U),
                                       .executable_hint = cdisp});
        }
        std::string ename = process::CanonicalizeExecutableWithHint(
            {.path_or_name = extract_executable_filename(!cexe.empty() ? cexe : cdisp),
             .executable_hint = cdisp});
        if (ename.empty()) {
            ename = cdisp.empty() ? cid : cdisp;
        }
        const std::string label = cdisp.empty() ? cid : cdisp;
        if (!cid.starts_with("collector:")) {
            observed_batch.push_back({.id = cid,
                                      .executable_path = cexe,
                                      .executable_name = ename,
                                      .display_name = label,
                                      .total_download_bytes = app.total_download_bytes,
                                      .total_upload_bytes = app.total_upload_bytes});
        }
        if (is_application_excluded(cid, cexe, label, excluded)) {
            excl_dl += app.download_bytes_per_sec;
            excl_ul += app.upload_bytes_per_sec;
            continue;
        }
        inc_dl += app.download_bytes_per_sec;
        inc_ul += app.upload_bytes_per_sec;
        if (app.download_bytes_per_sec > 0U || app.upload_bytes_per_sec > 0U ||
            snapshot.applications.size() == 1U) {
            auto it = std::ranges::find_if(filtered.applications,
                                           [&](const RankingApp& r) { return r.id == cid; });
            if (it != filtered.applications.end()) {
                it->download_bytes_per_sec += app.download_bytes_per_sec;
                it->upload_bytes_per_sec += app.upload_bytes_per_sec;
                it->total_download_bytes += app.total_download_bytes;
                it->total_upload_bytes += app.total_upload_bytes;
                if (it->executable_path.empty() && !cexe.empty()) {
                    it->executable_path = cexe;
                }
            } else {
                filtered.applications.push_back({
                    .id = std::move(cid),
                    .executable_path = cexe,
                    .display_name = label,
                    .download_bytes_per_sec = app.download_bytes_per_sec,
                    .upload_bytes_per_sec = app.upload_bytes_per_sec,
                    .total_download_bytes = app.total_download_bytes,
                    .total_upload_bytes = app.total_upload_bytes,
                });
            }
        }
    }

    if (!excluded.empty()) {
        filtered.total_download_bytes_per_sec =
            filtered.total_download_bytes_per_sec > excl_dl
                ? std::min(filtered.total_download_bytes_per_sec - excl_dl,
                           inc_dl > 0U ? inc_dl : filtered.total_download_bytes_per_sec - excl_dl)
                : 0U;
        filtered.total_upload_bytes_per_sec =
            filtered.total_upload_bytes_per_sec > excl_ul
                ? std::min(filtered.total_upload_bytes_per_sec - excl_ul,
                           inc_ul > 0U ? inc_ul : filtered.total_upload_bytes_per_sec - excl_ul)
                : 0U;
    }

    {
        const std::scoped_lock lock(mutex_);
        excluded_download_bytes_per_sec_ = excl_dl;
        excluded_upload_bytes_per_sec_ = excl_ul;
        for (const auto& obs : observed_batch) {
            auto it = std::ranges::find_if(observed_connected_apps_,
                                           [&](const ConnectedApp& x) { return x.id == obs.id; });
            if (it != observed_connected_apps_.end()) {
                if (!obs.executable_path.empty() && it->executable_path.empty()) {
                    it->executable_path = obs.executable_path;
                }
                if (!obs.executable_name.empty() && it->executable_name.empty()) {
                    it->executable_name = obs.executable_name;
                }
                if (!obs.display_name.empty() &&
                    (it->display_name.empty() || it->display_name == it->executable_name)) {
                    it->display_name = obs.display_name;
                }
                it->total_download_bytes =
                    std::max(it->total_download_bytes, obs.total_download_bytes);
                it->total_upload_bytes = std::max(it->total_upload_bytes, obs.total_upload_bytes);
            } else if (observed_connected_apps_.size() < kMaxConnectedApps) {
                observed_connected_apps_.push_back(obs);
            }
        }
    }
    if (cb) {
        cb(filtered);
    }
}

void InProcessCollector::inject_collector_status(const CollectorStatus& status) {
    CollectorStatusCallback cb;
    CollectorInfo cur;
    std::string diag;
    bool err = false;
    {
        const std::scoped_lock lock(mutex_);
        if (!status.last_error.empty()) {
            if (last_reported_reason_ != status.last_error) {
                last_reported_reason_ = status.last_error;
                info_.error_message = status.last_error;
                err = true;
                diag = "Collector reported: " + status.last_error;
            }
        } else if (!last_reported_reason_.empty()) {
            if (info_.error_message == last_reported_reason_) {
                info_.error_message.clear();
            }
            last_reported_reason_.clear();
            diag = "Collector pipeline reported healthy";
        }
        cb = collector_status_cb_;
        cur = info_;
    }
    if (!diag.empty()) {
        emit_diagnostic(err, diag);
    }
    if (cb) {
        cb({.monotonic_ms = status.monotonic_ms,
            .etw_session_active = status.etw_session_active,
            .dropped_packets = status.dropped_packets,
            .active_pids = status.active_pids,
            .state = status.state.empty() ? std::string{to_string(cur.state)} : status.state,
            .process_id = status.process_id != 0U ? status.process_id : cur.process_id,
            .instance_id = status.instance_id.empty() ? cur.instance_id : status.instance_id,
            .is_elevated = status.etw_session_active || collector::IsCurrentProcessElevated(),
            .last_error = cur.error_message});
    }
}

void InProcessCollector::inject_session_reset(const SessionReset& reset) {
    SessionResetCallback cb;
    {
        const std::scoped_lock lock(mutex_);
        info_.instance_id = reset.collector_instance_id;
        info_.process_id = reset.collector_pid;
        info_.state = CollectorState::Running;
        info_.error_message.clear();
        cb = session_reset_cb_;
    }
    if (cb) {
        cb(reset);
    }
}

} // namespace nfm::host::lifecycle
