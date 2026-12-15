#include "network_flow_monitor/collector/windows_etw_session.h"

#include "network_flow_monitor/collector/collector_log.h"
#include "network_flow_monitor/collector/etw_authorization.h"
#include "network_flow_monitor/process/windows_process_probe.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <string>
#include <system_error>
#include <utility>
#include <variant>

namespace nfm::collector {
namespace {

constexpr wchar_t kSessionName[] = L"NetworkFlowMonitor.SystemTrace";
constexpr std::uint64_t kMinimumStackActivityForStall = 64U;
constexpr GUID kSessionId = {.Data1 = 0x1473ea71U,
                             .Data2 = 0xa063U,
                             .Data3 = 0x4396U,
                             .Data4 = {0x8eU, 0xa1U, 0xe3U, 0xd1U, 0xedU, 0xe8U, 0x0aU, 0xf7U}};

PEVENT_TRACE_PROPERTIES Properties(std::vector<std::byte>& buf) noexcept {
    return reinterpret_cast<PEVENT_TRACE_PROPERTIES>(buf.data());
}

WindowsEtwSessionError ClassifyStartError(ULONG st) noexcept {
    if (st == ERROR_ALREADY_EXISTS) {
        return WindowsEtwSessionError::AlreadyExists;
    }
    if (st == ERROR_ACCESS_DENIED || st == ERROR_PRIVILEGE_NOT_HELD) {
        return WindowsEtwSessionError::AccessDenied;
    }
    return WindowsEtwSessionError::StartFailed;
}

void RecordMaskBit(std::atomic_uint32_t& mask, std::uint8_t val) noexcept {
    if (val < 32U) {
        mask.fetch_or(1U << val);
    }
}

struct SchemaMaskWriters final {
    std::atomic_uint32_t& versions;
    std::atomic_uint32_t& opcodes;
    std::atomic_uint32_t& v2_opcodes;
    std::atomic_uint32_t& v3_opcodes;
    std::atomic_uint32_t& v4_opcodes;
};

void RecordSchema(SchemaMaskWriters m, const EVENT_DESCRIPTOR& d) noexcept {
    RecordMaskBit(m.versions, d.Version);
    RecordMaskBit(m.opcodes, d.Opcode);
    if (d.Version == 2U) {
        RecordMaskBit(m.v2_opcodes, d.Opcode);
    } else if (d.Version == 3U) {
        RecordMaskBit(m.v3_opcodes, d.Opcode);
    } else if (d.Version == 4U) {
        RecordMaskBit(m.v4_opcodes, d.Opcode);
    }
}

void LogSessionError(std::string_view what, ULONG code) noexcept {
    try {
        WriteCollectorLog(CollectorLogSeverity::Error,
                          std::string{what} + " (code=" + std::to_string(code) + ")");
    } catch (...) {
    }
}

} // namespace

ULONG WindowsEtwApi::StartController(PTRACEHANDLE handle, LPCWSTR name,
                                     PEVENT_TRACE_PROPERTIES properties) noexcept {
    static_cast<void>(EnableCollectorPrivileges());
    return StartTraceW(handle, name, properties);
}
TRACEHANDLE WindowsEtwApi::OpenConsumer(PEVENT_TRACE_LOGFILEW logfile) noexcept {
    return OpenTraceW(logfile);
}
ULONG WindowsEtwApi::ProcessConsumer(PTRACEHANDLE handle) noexcept {
    return ProcessTrace(handle, 1U, nullptr, nullptr);
}
ULONG WindowsEtwApi::ControlController(TRACEHANDLE handle, LPCWSTR name,
                                       PEVENT_TRACE_PROPERTIES properties,
                                       ULONG control_code) noexcept {
    return ControlTraceW(handle, name, properties, control_code);
}
ULONG WindowsEtwApi::CloseConsumer(TRACEHANDLE handle) noexcept {
    return CloseTrace(handle);
}
bool WindowsEtwSessionResult::ok() const noexcept {
    return error == WindowsEtwSessionError::None;
}

WindowsEtwSession::WindowsEtwSession(EtwApi& api, WindowsEtwSessionOptions options)
    : api_{api}, options_{options}, decoder_{property_reader_}, core_{process_probe_},
      properties_buffer_(sizeof(EVENT_TRACE_PROPERTIES) + sizeof(kSessionName)) {
    PrepareProperties();
}

WindowsEtwSession::~WindowsEtwSession() {
    static_cast<void>(Stop());
}

WindowsEtwSessionResult WindowsEtwSession::Start() noexcept {
    const std::scoped_lock lock{lifecycle_mutex_};
    if (running_) {
        return {};
    }
    {
        const std::scoped_lock core_lock{core_mutex_};
        core_.SetState(CollectorState::Starting);
    }
    stop_requested_.store(false);
    fatal_callback_.store(false);
    latest_log_buffers_lost_.store(0U);
    latest_realtime_buffers_lost_.store(0U);
    for (auto* m : {&tcp_version_mask_, &tcp_opcode_mask_, &tcp_version2_opcode_mask_,
                    &tcp_version3_opcode_mask_, &tcp_version4_opcode_mask_, &udp_version_mask_,
                    &udp_opcode_mask_, &udp_version2_opcode_mask_, &udp_version3_opcode_mask_,
                    &udp_version4_opcode_mask_, &process_version_mask_, &process_opcode_mask_,
                    &process_version2_opcode_mask_, &process_version3_opcode_mask_,
                    &process_version4_opcode_mask_}) {
        m->store(0U);
    }
    statistics_ = {};
    PrepareProperties();

    auto fail_start = [&](CollectorErrorDomain dom, CollectorErrorStage stg, ULONG code,
                          WindowsEtwSessionError err,
                          bool fatal) noexcept -> WindowsEtwSessionResult {
        const std::scoped_lock core_lock{core_mutex_};
        core_.RecordExternalError({dom, stg, code}, fatal, false, false);
        return {.error = err, .win32_error = code};
    };

    ULONG status =
        api_.StartController(&controller_handle_, kSessionName, Properties(properties_buffer_));
    if (status == ERROR_ALREADY_EXISTS &&
        options_.existing_session_policy == ExistingSessionPolicy::StopAndRetry) {
        const ULONG rec = api_.ControlController(0U, kSessionName, Properties(properties_buffer_),
                                                 EVENT_TRACE_CONTROL_STOP);
        if (rec != ERROR_SUCCESS && rec != ERROR_WMI_INSTANCE_NOT_FOUND) {
            return fail_start(CollectorErrorDomain::Etw, CollectorErrorStage::StopSession, rec,
                              WindowsEtwSessionError::StopFailed, false);
        }
        PrepareProperties();
        status =
            api_.StartController(&controller_handle_, kSessionName, Properties(properties_buffer_));
    }
    if (status != ERROR_SUCCESS) {
        LogSessionError("ETW session start failed", status);
        return fail_start(CollectorErrorDomain::Etw, CollectorErrorStage::StartSession, status,
                          ClassifyStartError(status), true);
    }

    logfile_ = {};
    logfile_.LoggerName = const_cast<LPWSTR>(kSessionName);
    logfile_.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    logfile_.EventRecordCallback = &WindowsEtwSession::EventRecordCallback;
    logfile_.BufferCallback = &WindowsEtwSession::BufferCallback;
    logfile_.Context = this;
    consumer_handle_ = api_.OpenConsumer(&logfile_);
    if (consumer_handle_ == INVALID_PROCESSTRACE_HANDLE) {
        const auto err = GetLastError();
        static_cast<void>(StopPartial());
        return fail_start(CollectorErrorDomain::Win32, CollectorErrorStage::OpenConsumer, err,
                          WindowsEtwSessionError::OpenFailed, true);
    }

    if (options_.simulate_worker_start_failure) {
        static_cast<void>(StopPartial());
        return fail_start(CollectorErrorDomain::Internal, CollectorErrorStage::ProcessTrace,
                          ERROR_NOT_ENOUGH_MEMORY, WindowsEtwSessionError::WorkerStartFailed, true);
    }
    try {
        const TRACEHANDLE h = consumer_handle_;
        worker_ = std::jthread{[this, h] { ProcessWorker(h); }};
    } catch (const std::system_error& e) {
        static_cast<void>(StopPartial());
        return fail_start(CollectorErrorDomain::Internal, CollectorErrorStage::ProcessTrace,
                          static_cast<ULONG>(e.code().value()),
                          WindowsEtwSessionError::WorkerStartFailed, true);
    } catch (...) {
        static_cast<void>(StopPartial());
        return fail_start(CollectorErrorDomain::Internal, CollectorErrorStage::ProcessTrace,
                          ERROR_NOT_ENOUGH_MEMORY, WindowsEtwSessionError::WorkerStartFailed, true);
    }
    running_ = true;
    {
        const std::scoped_lock core_lock{core_mutex_};
        core_.SetState(CollectorState::Running);
    }
    WriteCollectorLog(CollectorLogSeverity::Info, "ETW realtime session started");
    return {};
}

WindowsEtwSessionResult WindowsEtwSession::FlushAndQuery() noexcept {
    const std::scoped_lock lock{lifecycle_mutex_};
    if (!running_) {
        return {.error = WindowsEtwSessionError::NotRunning};
    }
    auto control_step = [&](ULONG code, CollectorErrorStage stg, WindowsEtwSessionError err,
                            const char* verb) noexcept -> WindowsEtwSessionResult {
        PrepareProperties();
        const ULONG st = api_.ControlController(controller_handle_, kSessionName,
                                                Properties(properties_buffer_), code);
        if (st == ERROR_SUCCESS) {
            return {};
        }
        const bool lost = (st == ERROR_WMI_INSTANCE_NOT_FOUND);
        if (lost) {
            try {
                WriteCollectorLog(CollectorLogSeverity::Error,
                                  std::string{"ETW session disappeared ("} + verb +
                                      " returned ERROR_WMI_INSTANCE_NOT_FOUND)");
            } catch (...) {
            }
        }
        const std::scoped_lock core_lock{core_mutex_};
        core_.RecordExternalError({CollectorErrorDomain::Etw, stg, st}, lost, false, lost);
        return {.error = err, .win32_error = st};
    };
    if (const auto r = control_step(EVENT_TRACE_CONTROL_FLUSH, CollectorErrorStage::FlushSession,
                                    WindowsEtwSessionError::FlushFailed, "flush");
        !r.ok()) {
        return r;
    }
    if (const auto r = control_step(EVENT_TRACE_CONTROL_QUERY, CollectorErrorStage::QuerySession,
                                    WindowsEtwSessionError::QueryFailed, "query");
        !r.ok()) {
        return r;
    }
    const auto* p = Properties(properties_buffer_);
    statistics_ = {.number_of_buffers = p->NumberOfBuffers,
                   .buffer_size_kib = p->BufferSize,
                   .loss = {.events_lost = p->EventsLost,
                            .log_buffers_lost = p->LogBuffersLost,
                            .realtime_buffers_lost = p->RealTimeBuffersLost}};
    latest_log_buffers_lost_.store(p->LogBuffersLost);
    latest_realtime_buffers_lost_.store(p->RealTimeBuffersLost);
    const std::scoped_lock core_lock{core_mutex_};
    core_.UpdateEtwStatistics(statistics_.loss);
    return {};
}

bool IsEtwDeliveryStalled(const EtwDeliverySample& prev, const EtwDeliverySample& cur) noexcept {
    if (cur.stack_activity < prev.stack_activity || cur.events_received < prev.events_received) {
        return false;
    }
    return (cur.stack_activity - prev.stack_activity) >= kMinimumStackActivityForStall &&
           (cur.events_received - prev.events_received) == 0U;
}

void WindowsEtwSession::MarkDeliveryStalled(std::uint64_t stack_activity_delta) noexcept {
    try {
        WriteCollectorLog(CollectorLogSeverity::Error, "ETW delivery stalled (stack_activity=" +
                                                           std::to_string(stack_activity_delta) +
                                                           ", events_received=0)");
    } catch (...) {
    }
    const std::scoped_lock lock{core_mutex_};
    core_.RecordExternalError(
        {CollectorErrorDomain::Etw, CollectorErrorStage::ProcessTrace, ERROR_NO_DATA}, true, false,
        true);
}

WindowsEtwSessionResult WindowsEtwSession::Stop() noexcept {
    const std::scoped_lock lock{lifecycle_mutex_};
    if (!running_ && controller_handle_ == 0U && consumer_handle_ == INVALID_PROCESSTRACE_HANDLE) {
        return {};
    }
    stop_requested_.store(true);
    ULONG first_err = ERROR_SUCCESS;
    if (controller_handle_ != 0U) {
        PrepareProperties();
        const ULONG st =
            api_.ControlController(controller_handle_, kSessionName, Properties(properties_buffer_),
                                   EVENT_TRACE_CONTROL_STOP);
        if (st != ERROR_SUCCESS && st != ERROR_WMI_INSTANCE_NOT_FOUND) {
            first_err = st;
        }
        controller_handle_ = 0U;
    }
    if (consumer_handle_ != INVALID_PROCESSTRACE_HANDLE) {
        const ULONG st = api_.CloseConsumer(consumer_handle_);
        if (st != ERROR_SUCCESS && st != ERROR_CTX_CLOSE_PENDING && first_err == ERROR_SUCCESS) {
            first_err = st;
        }
        consumer_handle_ = INVALID_PROCESSTRACE_HANDLE;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    running_ = false;
    const std::scoped_lock core_lock{core_mutex_};
    if (first_err != ERROR_SUCCESS) {
        core_.RecordExternalError(
            {CollectorErrorDomain::Etw, CollectorErrorStage::StopSession, first_err}, false, false,
            false);
        return {.error = WindowsEtwSessionError::StopFailed, .win32_error = first_err};
    }
    core_.SetState(CollectorState::Stopped);
    WriteCollectorLog(CollectorLogSeverity::Info, "ETW realtime session stopped");
    return {};
}

CollectorHealth WindowsEtwSession::health() const noexcept {
    const std::scoped_lock lock{core_mutex_};
    return core_.health();
}
std::size_t WindowsEtwSession::active_process_count() const noexcept {
    const std::scoped_lock lock{core_mutex_};
    return core_.active_process_count();
}
WindowsEtwSessionStatistics WindowsEtwSession::statistics() const noexcept {
    const std::scoped_lock lock{lifecycle_mutex_};
    return statistics_;
}
WindowsEtwSchemaObservations WindowsEtwSession::observed_schemas() const noexcept {
    return {
        .tcp = {tcp_version_mask_.load(), tcp_opcode_mask_.load(), tcp_version2_opcode_mask_.load(),
                tcp_version3_opcode_mask_.load(), tcp_version4_opcode_mask_.load()},
        .udp = {udp_version_mask_.load(), udp_opcode_mask_.load(), udp_version2_opcode_mask_.load(),
                udp_version3_opcode_mask_.load(), udp_version4_opcode_mask_.load()},
        .process = {process_version_mask_.load(), process_opcode_mask_.load(),
                    process_version2_opcode_mask_.load(), process_version3_opcode_mask_.load(),
                    process_version4_opcode_mask_.load()},
    };
}
ranking::CounterSnapshot WindowsEtwSession::MakeSnapshot(
    std::chrono::steady_clock::time_point captured_at) const {
    const std::scoped_lock lock{core_mutex_};
    return core_.MakeSnapshot(captured_at);
}
void WindowsEtwSession::AdvanceWatermarkToWallClock() noexcept {
    FILETIME ft{};
    ::GetSystemTimePreciseAsFileTime(&ft);
    if (const auto wm = process::FileTimeToTraceTimePoint(ft)) {
        const std::scoped_lock lock{core_mutex_};
        static_cast<void>(core_.AdvanceWatermark(*wm));
    }
}
void WINAPI WindowsEtwSession::EventRecordCallback(PEVENT_RECORD record) noexcept {
    if (record != nullptr && record->UserContext != nullptr) {
        static_cast<WindowsEtwSession*>(record->UserContext)->OnEvent(*record);
    }
}
ULONG WINAPI WindowsEtwSession::BufferCallback(PEVENT_TRACE_LOGFILEW logfile) noexcept {
    return (logfile != nullptr && logfile->Context != nullptr)
               ? static_cast<WindowsEtwSession*>(logfile->Context)->OnBuffer(*logfile)
               : FALSE;
}

void WindowsEtwSession::ProcessWorker(TRACEHANDLE processing_handle) noexcept {
    const ULONG st = api_.ProcessConsumer(&processing_handle);
    if (stop_requested_.load() || fatal_callback_.load()) {
        return;
    }
    LogSessionError("ETW consumer returned unexpectedly", st);
    const std::scoped_lock lock{core_mutex_};
    core_.RecordExternalError({CollectorErrorDomain::Etw, CollectorErrorStage::ProcessTrace, st},
                              true, false, true);
}

void WindowsEtwSession::OnEvent(const EVENT_RECORD& record) noexcept {
    try {
        const auto& pid = record.EventHeader.ProviderId;
        if (IsEqualGUID(pid, TcpIpProviderId()) != FALSE) {
            RecordSchema({tcp_version_mask_, tcp_opcode_mask_, tcp_version2_opcode_mask_,
                          tcp_version3_opcode_mask_, tcp_version4_opcode_mask_},
                         record.EventHeader.EventDescriptor);
        } else if (IsEqualGUID(pid, UdpIpProviderId()) != FALSE) {
            RecordSchema({udp_version_mask_, udp_opcode_mask_, udp_version2_opcode_mask_,
                          udp_version3_opcode_mask_, udp_version4_opcode_mask_},
                         record.EventHeader.EventDescriptor);
        } else if (IsEqualGUID(pid, ProcessProviderId()) != FALSE) {
            RecordSchema({process_version_mask_, process_opcode_mask_,
                          process_version2_opcode_mask_, process_version3_opcode_mask_,
                          process_version4_opcode_mask_},
                         record.EventHeader.EventDescriptor);
        }
        if (options_.simulate_callback_failure) {
            throw std::bad_alloc{};
        }
        const auto decoded = decoder_.Decode(record);
        const std::scoped_lock lock{core_mutex_};
        if (decoded.status == WindowsEtwDecodeStatus::Ignored) {
            core_.RecordEtwEvent(CollectorEventDisposition::Ignored);
            return;
        }
        if (decoded.status == WindowsEtwDecodeStatus::Rejected) {
            core_.RecordEtwEvent(decoded.error == WindowsEtwDecodeError::UnsupportedVersion
                                     ? CollectorEventDisposition::UnsupportedSchema
                                     : CollectorEventDisposition::Malformed);
            return;
        }
        core_.RecordEtwEvent(CollectorEventDisposition::Decoded);
        if (!decoded.event) {
            core_.RecordExternalError({CollectorErrorDomain::Internal,
                                       CollectorErrorStage::EventCallback, ERROR_INVALID_DATA},
                                      true, true, true);
            fatal_callback_.store(true);
            return;
        }
        std::visit([this](const auto& ev) { static_cast<void>(core_.Consume(ev)); },
                   *decoded.event);
    } catch (...) {
        fatal_callback_.store(true);
        const std::scoped_lock lock{core_mutex_};
        core_.RecordExternalError({CollectorErrorDomain::Callback,
                                   CollectorErrorStage::EventCallback, ERROR_UNHANDLED_EXCEPTION},
                                  true, true, true);
    }
}

ULONG WindowsEtwSession::OnBuffer(const EVENT_TRACE_LOGFILEW& logfile) noexcept {
    try {
        AdvanceWatermarkToWallClock();
        const std::scoped_lock lock{core_mutex_};
        core_.UpdateEtwStatistics({logfile.EventsLost, latest_log_buffers_lost_.load(),
                                   latest_realtime_buffers_lost_.load()});
    } catch (...) {
        fatal_callback_.store(true);
        const std::scoped_lock lock{core_mutex_};
        core_.RecordExternalError({CollectorErrorDomain::Callback,
                                   CollectorErrorStage::BufferCallback, ERROR_UNHANDLED_EXCEPTION},
                                  true, true, true);
    }
    return (stop_requested_.load() || fatal_callback_.load()) ? FALSE : TRUE;
}

void WindowsEtwSession::PrepareProperties() noexcept {
    std::ranges::fill(properties_buffer_, std::byte{});
    auto* p = Properties(properties_buffer_);
    p->Wnode.BufferSize = static_cast<ULONG>(properties_buffer_.size());
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext = 1U;
    p->Wnode.Guid = kSessionId;
    p->BufferSize = 64U;
    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE | EVENT_TRACE_SYSTEM_LOGGER_MODE;
    p->FlushTimer = 1U;
    p->EnableFlags = EVENT_TRACE_FLAG_NETWORK_TCPIP | EVENT_TRACE_FLAG_PROCESS;
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    std::memcpy(properties_buffer_.data() + p->LoggerNameOffset, kSessionName,
                sizeof(kSessionName));
}

WindowsEtwSessionResult WindowsEtwSession::StopPartial() noexcept {
    if (consumer_handle_ != INVALID_PROCESSTRACE_HANDLE) {
        static_cast<void>(api_.CloseConsumer(consumer_handle_));
        consumer_handle_ = INVALID_PROCESSTRACE_HANDLE;
    }
    if (controller_handle_ != 0U) {
        PrepareProperties();
        static_cast<void>(api_.ControlController(controller_handle_, kSessionName,
                                                 Properties(properties_buffer_),
                                                 EVENT_TRACE_CONTROL_STOP));
        controller_handle_ = 0U;
    }
    return {};
}

const wchar_t* WindowsEtwSessionName() noexcept {
    return kSessionName;
}
const GUID& WindowsEtwSessionId() noexcept {
    return kSessionId;
}

} // namespace nfm::collector
