#include "network_flow_monitor/collector/collector_core.h"
#include "network_flow_monitor/collector/collector_log.h"
#include "network_flow_monitor/collector/network_event_decoder.h"
#include "network_flow_monitor/collector/windows_etw_record_decoder.h"
#include "network_flow_monitor/collector/windows_etw_session.h"
#include "network_flow_monitor/collector/windows_process_probe_adapter.h"

#include <windows.h>

#include "support/test_context.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <evntrace.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <semaphore>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace nfm::collector {
struct CollectorCoreTestAccess {
    static void SetEventsReceived(CollectorCore& c, std::uint64_t v) noexcept {
        c.health_.events_received = v;
    }
    static bool FillDynamicCapacity(CollectorCore& c) {
        for (std::size_t i = 0U; i < ranking::kMaximumDynamicApplications; ++i) {
            if (!c.accumulator_
                     .AddTraffic("app.cap." + std::to_string(i), {.display_name = "Cap"},
                                 process::TraceTimePoint{}, ranking::TrafficDirection::Upload, 1U)
                     .ok()) {
                return false;
            }
        }
        return true;
    }
    static void SaturateCapacity(CollectorCore& c) noexcept {
        const auto m = std::numeric_limits<std::uint64_t>::max();
        c.health_.active_application_capacity_hits = m;
        c.health_.aggregated_application_events = m;
        c.health_.aggregated_application_bytes = m;
    }
};
} // namespace nfm::collector

namespace {

using namespace std::chrono_literals;
using nfm::collector::CollectorCore;
using nfm::collector::CollectorCoreError;
using nfm::collector::CollectorCoreTestAccess;
using nfm::collector::CollectorErrorDomain;
using nfm::collector::CollectorErrorStage;
using nfm::collector::CollectorState;
using nfm::collector::EtwProviderClass;
using nfm::collector::ExistingSessionPolicy;
using nfm::collector::IpVersion;
using nfm::collector::NetworkDecodeError;
using nfm::collector::NetworkDecodeStatus;
using nfm::collector::NetworkProtocol;
using nfm::collector::NetworkTrafficEvent;
using nfm::collector::ProcessEtwProperty;
using nfm::collector::ProcessPropertyReader;
using nfm::collector::ProcessPropertyReadResult;
using nfm::collector::ProcessPropertyReadStatus;
using nfm::collector::WindowsEtwDecodeError;
using nfm::collector::WindowsEtwDecodeStatus;
using nfm::collector::WindowsEtwRecordDecoder;
using nfm::collector::WindowsEtwSession;
using nfm::collector::WindowsEtwSessionError;
using nfm::process::ProcessEndObservation;
using nfm::process::ProcessStartKind;
using nfm::process::ProcessStartObservation;
using nfm::process::TraceDuration;
using nfm::process::TraceTimePoint;
using nfm::ranking::ApplicationCounters;
using nfm::ranking::CounterSnapshot;
using nfm::ranking::TrafficDirection;
using nfm::test::TestContext;

constexpr std::uint64_t kUnixFt = 116'444'736'000'000'000ULL;

TraceTimePoint At(std::chrono::milliseconds off) {
    return TraceTimePoint{std::chrono::duration_cast<TraceDuration>(off)};
}

struct NetPayloadInput {
    std::uint32_t pid{};
    std::uint32_t bytes{};
};

std::array<std::byte, 8U> NetPayload(NetPayloadInput in) {
    std::array<std::byte, 8U> p{};
    std::memcpy(p.data(), &in.pid, 4U);
    std::memcpy(p.data() + 4U, &in.bytes, 4U);
    return p;
}

void CheckNetworkDecoder(TestContext& ctx) {
    struct MatrixCase {
        EtwProviderClass prov;
        std::uint8_t op;
        NetworkProtocol proto;
        IpVersion ip;
        TrafficDirection dir;
        bool retx;
    };
    constexpr std::array<MatrixCase, 10> kMatrix{{
        {EtwProviderClass::Tcp, 10U, NetworkProtocol::Tcp, IpVersion::V4, TrafficDirection::Upload,
         false},
        {EtwProviderClass::Tcp, 11U, NetworkProtocol::Tcp, IpVersion::V4,
         TrafficDirection::Download, false},
        {EtwProviderClass::Tcp, 26U, NetworkProtocol::Tcp, IpVersion::V6, TrafficDirection::Upload,
         false},
        {EtwProviderClass::Tcp, 27U, NetworkProtocol::Tcp, IpVersion::V6,
         TrafficDirection::Download, false},
        {EtwProviderClass::Tcp, 14U, NetworkProtocol::Tcp, IpVersion::V4, TrafficDirection::Upload,
         true},
        {EtwProviderClass::Tcp, 30U, NetworkProtocol::Tcp, IpVersion::V6, TrafficDirection::Upload,
         true},
        {EtwProviderClass::Udp, 10U, NetworkProtocol::Udp, IpVersion::V4, TrafficDirection::Upload,
         false},
        {EtwProviderClass::Udp, 11U, NetworkProtocol::Udp, IpVersion::V4,
         TrafficDirection::Download, false},
        {EtwProviderClass::Udp, 26U, NetworkProtocol::Udp, IpVersion::V6, TrafficDirection::Upload,
         false},
        {EtwProviderClass::Udp, 27U, NetworkProtocol::Udp, IpVersion::V6,
         TrafficDirection::Download, false},
    }};
    const auto pay = NetPayload({.pid = 1234U, .bytes = 4096U});
    for (const auto& c : kMatrix) {
        const auto r = nfm::collector::DecodeNetworkEvent({c.prov, 2U, c.op, At(25ms), pay});
        ctx.Check(r.status == NetworkDecodeStatus::Decoded && r.event && r.event->pid == 1234U &&
                      r.event->bytes == 4096U && r.event->protocol == c.proto &&
                      r.event->ip_version == c.ip && r.event->direction == c.dir &&
                      r.event->retransmission == c.retx && r.event->observed_at == At(25ms),
                  "network protocol matrix");
    }
    const auto p7 = NetPayload({.pid = 7U, .bytes = 8U});
    const std::array<std::byte, 7U> short_p{};
    ctx.Check(
        nfm::collector::DecodeNetworkEvent({EtwProviderClass::Other, 2U, 10U, At(0ms), p7})
                    .status == NetworkDecodeStatus::Ignored &&
            nfm::collector::DecodeNetworkEvent({EtwProviderClass::Tcp, 2U, 12U, At(0ms), p7})
                    .status == NetworkDecodeStatus::Ignored &&
            nfm::collector::DecodeNetworkEvent({EtwProviderClass::Udp, 1U, 10U, At(0ms), p7})
                    .error == NetworkDecodeError::UnsupportedVersion &&
            nfm::collector::DecodeNetworkEvent({EtwProviderClass::Tcp, 2U, 10U, At(0ms), short_p})
                    .error == NetworkDecodeError::PayloadTooShort,
        "ignored and rejected events");

    std::array<std::byte, 9U> storage{};
    const auto max_p = NetPayload({.pid = 55U, .bytes = UINT32_MAX});
    std::memcpy(storage.data() + 1U, max_p.data(), 8U);
    const auto unal = nfm::collector::DecodeNetworkEvent(
        {EtwProviderClass::Tcp, 2U, 10U, At(1ms), std::span<const std::byte>{storage}.subspan(1U)});
    const auto z_p = NetPayload({.pid = 0U, .bytes = 0U});
    const auto zero =
        nfm::collector::DecodeNetworkEvent({EtwProviderClass::Udp, 2U, 11U, At(2ms), z_p});
    ctx.Check(unal.status == NetworkDecodeStatus::Decoded && unal.event &&
                  unal.event->bytes == UINT32_MAX && zero.status == NetworkDecodeStatus::Decoded &&
                  zero.event && zero.event->pid == 0U && zero.event->bytes == 0U,
              "unaligned and zero-value payloads");
}

class FakePropReader final : public ProcessPropertyReader {
  public:
    ProcessPropertyReadResult Read(const EVENT_RECORD& /*r*/, ProcessEtwProperty prop,
                                   std::span<std::byte> dst) noexcept override {
        ++total_reads;
        if (prop == ProcessEtwProperty::UniqueProcessKey) {
            ++key_reads;
            return Copy(key, key_st, dst);
        }
        if (prop == ProcessEtwProperty::ProcessId) {
            ++pid_reads;
            return fail_pid
                       ? ProcessPropertyReadResult{ProcessPropertyReadStatus::Failed, 0U, 0U, 1234U}
                       : Copy(pid, ProcessPropertyReadStatus::Success, dst);
        }
        if (prop == ProcessEtwProperty::ImageFileName) {
            ++image_reads;
            return img_long ? ProcessPropertyReadResult{ProcessPropertyReadStatus::BufferTooSmall,
                                                        0U, 32'769U, 0U}
                            : Copy(img, img_st, dst);
        }
        return {ProcessPropertyReadStatus::Failed, 0U, 0U, ERROR_INVALID_DATA};
    }
    template <typename T> void SetKey(T v) {
        key.resize(sizeof(v));
        std::memcpy(key.data(), &v, sizeof(v));
        key_st = ProcessPropertyReadStatus::Success;
    }
    void SetPid(std::uint32_t v) {
        pid.resize(sizeof(v));
        std::memcpy(pid.data(), &v, sizeof(v));
    }
    void SetImage(std::string_view s) {
        const auto b = std::as_bytes(std::span{s});
        img.assign(b.begin(), b.end());
        img.push_back(std::byte{});
        img_st = ProcessPropertyReadStatus::Success;
    }
    void ResetCounts() noexcept {
        total_reads = key_reads = pid_reads = image_reads = 0U;
    }

    std::vector<std::byte> key, pid, img;
    ProcessPropertyReadStatus key_st{ProcessPropertyReadStatus::NotFound};
    ProcessPropertyReadStatus img_st{ProcessPropertyReadStatus::NotFound};
    bool img_long{false};
    bool fail_pid{false};
    std::uint32_t total_reads{}, key_reads{}, pid_reads{}, image_reads{};

  private:
    static ProcessPropertyReadResult Copy(const std::vector<std::byte>& src,
                                          ProcessPropertyReadStatus st,
                                          std::span<std::byte> dst) noexcept {
        if (st != ProcessPropertyReadStatus::Success) {
            return {.status = st};
        }
        if (src.size() > dst.size()) {
            return {ProcessPropertyReadStatus::BufferTooSmall, 0U, src.size(), 0U};
        }
        std::memcpy(dst.data(), src.data(), src.size());
        return {ProcessPropertyReadStatus::Success, src.size(), src.size(), 0U};
    }
};

struct RecordSpec {
    const GUID& prov;
    std::uint8_t op{};
    std::uint8_t ver{2U};
    std::span<const std::byte> pay;
    std::uint64_t ft{kUnixFt};
};

EVENT_RECORD MkRec(RecordSpec s) {
    EVENT_RECORD r{};
    r.EventHeader.ProviderId = s.prov;
    r.EventHeader.EventDescriptor.Opcode = s.op;
    r.EventHeader.EventDescriptor.Version = s.ver;
    r.EventHeader.TimeStamp.LowPart = static_cast<DWORD>(s.ft);
    r.EventHeader.TimeStamp.HighPart = static_cast<LONG>(s.ft >> 32U);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    r.UserData = const_cast<std::byte*>(s.pay.data());
    r.UserDataLength = static_cast<USHORT>(s.pay.size());
    return r;
}

void CheckRecordDecoder(TestContext& ctx) {
    FakePropReader reader;
    WindowsEtwRecordDecoder dec{reader};
    const auto pay = NetPayload({.pid = 42U, .bytes = 128U});
    const auto& tcp = nfm::collector::TcpIpProviderId();
    const auto& udp = nfm::collector::UdpIpProviderId();
    const auto& proc = nfm::collector::ProcessProviderId();

    struct NetCase {
        const GUID* p;
        std::uint8_t op;
        NetworkProtocol proto;
        IpVersion ip;
        TrafficDirection dir;
        bool retx;
    };
    const std::array<NetCase, 10> cases{{
        {&tcp, 10U, NetworkProtocol::Tcp, IpVersion::V4, TrafficDirection::Upload, false},
        {&tcp, 11U, NetworkProtocol::Tcp, IpVersion::V4, TrafficDirection::Download, false},
        {&tcp, 14U, NetworkProtocol::Tcp, IpVersion::V4, TrafficDirection::Upload, true},
        {&tcp, 26U, NetworkProtocol::Tcp, IpVersion::V6, TrafficDirection::Upload, false},
        {&tcp, 27U, NetworkProtocol::Tcp, IpVersion::V6, TrafficDirection::Download, false},
        {&tcp, 30U, NetworkProtocol::Tcp, IpVersion::V6, TrafficDirection::Upload, true},
        {&udp, 10U, NetworkProtocol::Udp, IpVersion::V4, TrafficDirection::Upload, false},
        {&udp, 11U, NetworkProtocol::Udp, IpVersion::V4, TrafficDirection::Download, false},
        {&udp, 26U, NetworkProtocol::Udp, IpVersion::V6, TrafficDirection::Upload, false},
        {&udp, 27U, NetworkProtocol::Udp, IpVersion::V6, TrafficDirection::Download, false},
    }};
    for (const auto& c : cases) {
        const auto d = dec.Decode(MkRec({*c.p, c.op, 2U, pay}));
        const auto* ev = d.event ? std::get_if<NetworkTrafficEvent>(&*d.event) : nullptr;
        ctx.Check(d.status == WindowsEtwDecodeStatus::Decoded && ev != nullptr && ev->pid == 42U &&
                      ev->bytes == 128U && ev->protocol == c.proto && ev->ip_version == c.ip &&
                      ev->direction == c.dir && ev->retransmission == c.retx &&
                      ev->observed_at.time_since_epoch().count() == 0,
                  "ETW record network decode");
    }
    const GUID unk{0x12345678U, 0x1234U, 0x5678U, {1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U}};
    ctx.Check(
        dec.Decode(MkRec({tcp, 10U, 2U, std::span<const std::byte>{pay}.first(7U)})).error ==
                WindowsEtwDecodeError::PayloadTooShort &&
            dec.Decode(MkRec({tcp, 10U, 1U, pay})).error ==
                WindowsEtwDecodeError::UnsupportedVersion &&
            dec.Decode(MkRec({tcp, 10U, 2U, pay, kUnixFt - 1U})).error ==
                WindowsEtwDecodeError::InvalidTimestamp &&
            dec.Decode(MkRec({tcp, 10U, 2U, pay, std::numeric_limits<std::uint64_t>::max()}))
                    .error == WindowsEtwDecodeError::InvalidTimestamp &&
            dec.Decode(MkRec({unk, 10U, 2U, pay})).status == WindowsEtwDecodeStatus::Ignored &&
            dec.Decode(MkRec({nfm::collector::EventTraceProviderId(), 0U, 2U})).status ==
                WindowsEtwDecodeStatus::Ignored &&
            dec.Decode(MkRec({tcp, 12U, 2U, {}, 0U})).status == WindowsEtwDecodeStatus::Ignored,
        "network error/ignore adaptation");

    reader.SetPid(500U);
    reader.SetKey(std::uint64_t{0x1234'5678'90AB'CDEFULL});
    reader.SetImage("sample.exe");
    const auto st = dec.Decode(MkRec({proc, 1U, 2U}));
    const auto* sp = st.event ? std::get_if<ProcessStartObservation>(&*st.event) : nullptr;
    ctx.Check(sp != nullptr && sp->pid == 500U &&
                  sp->kernel_process_key == 0x1234'5678'90AB'CDEFULL &&
                  sp->image_name_hint == "sample.exe" && sp->kind == ProcessStartKind::Started &&
                  reader.key_reads == 1U && reader.pid_reads == 1U && reader.image_reads == 1U &&
                  reader.total_reads == 3U,
              "process Start mapped");

    reader.ResetCounts();
    reader.SetKey(std::uint32_t{0x89AB'CDEFU});
    const auto rd = dec.Decode(MkRec({proc, 3U, 2U}));
    const auto* rp = rd.event ? std::get_if<ProcessStartObservation>(&*rd.event) : nullptr;
    ctx.Check(rp != nullptr && rp->kernel_process_key == 0x89AB'CDEFU &&
                  rp->kind == ProcessStartKind::Rundown,
              "DCStart 32-bit key mapped");

    reader.ResetCounts();
    reader.key_st = ProcessPropertyReadStatus::NotFound;
    const auto en = dec.Decode(MkRec({proc, 2U, 2U}));
    const auto* ep = en.event ? std::get_if<ProcessEndObservation>(&*en.event) : nullptr;
    ctx.Check(ep != nullptr && ep->pid == 500U && !ep->kernel_process_key &&
                  reader.image_reads == 0U && reader.total_reads == 2U,
              "process End mapped");

    reader.SetKey(std::uint64_t{1U});
    ctx.Check(dec.Decode(MkRec({proc, 1U, 4U})).status == WindowsEtwDecodeStatus::Decoded &&
                  dec.Decode(MkRec({proc, 3U, 4U})).status == WindowsEtwDecodeStatus::Decoded &&
                  dec.Decode(MkRec({proc, 2U, 4U})).status == WindowsEtwDecodeStatus::Decoded &&
                  dec.Decode(MkRec({proc, 1U, 3U})).status == WindowsEtwDecodeStatus::Decoded,
              "v3/v4 process schemas");
    reader.ResetCounts();
    ctx.Check(dec.Decode(MkRec({proc, 4U, 2U})).status == WindowsEtwDecodeStatus::Ignored &&
                  dec.Decode(MkRec({proc, 39U, 2U})).status == WindowsEtwDecodeStatus::Ignored &&
                  reader.total_reads == 0U,
              "ignored process opcodes");

    // Process failure modes + probe adapter + TDH boundary
    reader.pid.assign(3U, std::byte{});
    ctx.Check(dec.Decode(MkRec({proc, 1U, 2U})).error ==
                  WindowsEtwDecodeError::InvalidProcessIdSize,
              "bad PID size");
    reader.SetPid(9U);
    reader.key_st = ProcessPropertyReadStatus::NotFound;
    const auto bad_img = std::as_bytes(std::span<const char>{"bad\0tail", 8U});
    reader.img.assign(bad_img.begin(), bad_img.end());
    ctx.Check(
        dec.Decode(MkRec({proc, 1U, 2U})).error == WindowsEtwDecodeError::InvalidImageEncoding &&
            dec.Decode(MkRec({proc, 1U, 1U})).error == WindowsEtwDecodeError::UnsupportedVersion,
        "bad image & version");
    reader.key.assign(6U, std::byte{});
    reader.key_st = ProcessPropertyReadStatus::Success;
    reader.SetImage("ok.exe");
    ctx.Check(dec.Decode(MkRec({proc, 1U, 2U})).error ==
                  WindowsEtwDecodeError::InvalidProcessKeySize,
              "bad key size");
    reader.SetKey(std::uint64_t{9U});
    reader.img_long = true;
    ctx.Check(dec.Decode(MkRec({proc, 1U, 2U})).error == WindowsEtwDecodeError::ImageTooLong,
              "oversized image");
    reader.img_long = false;
    reader.fail_pid = true;
    const auto fail = dec.Decode(MkRec({proc, 2U, 2U}));
    ctx.Check(fail.error == WindowsEtwDecodeError::PropertyReadFailed && fail.win32_error == 1234U,
              "property failure");

    nfm::collector::WindowsProcessProbeAdapter probe;
    const auto inv_p = probe.Probe({});
    ctx.Check(inv_p.error == nfm::collector::CollectorProcessProbeError::InvalidData &&
                  inv_p.diagnostic.stage == CollectorErrorStage::ProbeProcess,
              "probe adapter error");

    nfm::collector::TdhProcessPropertyReader tdh;
    EVENT_RECORD syn{};
    std::array<std::byte, 4U> dst{};
    ctx.Check(tdh.Read(syn, ProcessEtwProperty::ProcessId, dst).status !=
                  ProcessPropertyReadStatus::Success,
              "TDH rejects synthetic record");
}

class FakeEtwApi final : public nfm::collector::EtwApi {
  public:
    ULONG StartController(PTRACEHANDLE h, LPCWSTR name,
                          PEVENT_TRACE_PROPERTIES p) noexcept override {
        try {
            ++start_calls;
            captured_name = name != nullptr ? name : L"";
            captured_props = *p;
            embedded_name = reinterpret_cast<const wchar_t*>(reinterpret_cast<const std::byte*>(p) +
                                                             p->LoggerNameOffset);
            const ULONG st = start_calls == 1U ? first_start : retry_start;
            if (st == ERROR_SUCCESS) {
                *h = ctrl_val;
            }
            return st;
        } catch (...) {
            return ERROR_NOT_ENOUGH_MEMORY;
        }
    }
    TRACEHANDLE OpenConsumer(PEVENT_TRACE_LOGFILEW lf) noexcept override {
        ++open_calls;
        captured_lf = *lf;
        if (open_st == INVALID_PROCESSTRACE_HANDLE) {
            SetLastError(ERROR_INVALID_HANDLE);
        }
        return open_st;
    }
    ULONG ProcessConsumer(PTRACEHANDLE h) noexcept override {
        ++process_calls;
        processed_h = *h;
        if (invoke_ev && captured_lf.EventRecordCallback != nullptr) {
            EVENT_RECORD r{};
            r.EventHeader.ProviderId = nfm::collector::TcpIpProviderId();
            r.EventHeader.EventDescriptor.Version = 2U;
            r.EventHeader.EventDescriptor.Opcode = 10U;
            r.UserContext = captured_lf.Context;
            captured_lf.EventRecordCallback(&r);
        }
        if (invoke_buf && captured_lf.BufferCallback != nullptr) {
            captured_lf.CurrentTime = static_cast<LONGLONG>(kUnixFt);
            captured_lf.EventsLost = 2U;
            buf_res = captured_lf.BufferCallback(&captured_lf);
            buf_done.release();
        }
        if (!exit_now) {
            stop_gate.acquire();
        }
        return proc_st;
    }
    ULONG ControlController(TRACEHANDLE /*h*/, LPCWSTR /*n*/, PEVENT_TRACE_PROPERTIES p,
                            ULONG code) noexcept override {
        if (code == EVENT_TRACE_CONTROL_STOP) {
            ++stop_calls;
            bool exp = false;
            if (gate_released.compare_exchange_strong(exp, true)) {
                stop_gate.release();
            }
            return stop_st;
        }
        if (code == EVENT_TRACE_CONTROL_FLUSH) {
            ++flush_calls;
            return flush_st;
        }
        if (code == EVENT_TRACE_CONTROL_QUERY) {
            ++query_calls;
            if (query_st == ERROR_SUCCESS) {
                p->NumberOfBuffers = 7U;
                p->BufferSize = 64U;
                p->EventsLost = 3U;
                p->LogBuffersLost = 4U;
                p->RealTimeBuffersLost = 5U;
            }
            return query_st;
        }
        return ERROR_INVALID_FUNCTION;
    }
    ULONG CloseConsumer(TRACEHANDLE h) noexcept override {
        ++close_calls;
        closed_h = h;
        return close_st;
    }

    ULONG first_start{ERROR_SUCCESS}, retry_start{ERROR_SUCCESS}, proc_st{ERROR_SUCCESS},
        flush_st{ERROR_SUCCESS}, query_st{ERROR_SUCCESS}, stop_st{ERROR_SUCCESS},
        close_st{ERROR_SUCCESS};
    TRACEHANDLE ctrl_val{55U}, open_st{77U}, processed_h{}, closed_h{};
    bool invoke_ev{}, invoke_buf{}, exit_now{};
    std::binary_semaphore stop_gate{0}, buf_done{0};
    std::atomic_bool gate_released{false};
    std::atomic_uint32_t start_calls{0U}, open_calls{0U}, process_calls{0U}, stop_calls{0U},
        flush_calls{0U}, query_calls{0U}, close_calls{0U};
    std::wstring captured_name, embedded_name;
    EVENT_TRACE_PROPERTIES captured_props{};
    EVENT_TRACE_LOGFILEW captured_lf{};
    ULONG buf_res{};
};

void CheckEtwSession(TestContext& ctx) {
    {
        auto api = std::make_unique<FakeEtwApi>();
        api->close_st = ERROR_CTX_CLOSE_PENDING;
        api->invoke_ev = true;
        api->invoke_buf = true;
        WindowsEtwSession s{*api};
        ctx.Check(s.Start().ok(), "session starts");
        api->buf_done.acquire();
        const auto& p = api->captured_props;
        ctx.Check(api->buf_res == TRUE &&
                      api->captured_name == nfm::collector::WindowsEtwSessionName() &&
                      api->embedded_name == nfm::collector::WindowsEtwSessionName() &&
                      p.Wnode.ClientContext == 1U &&
                      IsEqualGUID(p.Wnode.Guid, nfm::collector::WindowsEtwSessionId()) != FALSE &&
                      (p.LogFileMode & EVENT_TRACE_SYSTEM_LOGGER_MODE) != 0U &&
                      (p.LogFileMode & EVENT_TRACE_REAL_TIME_MODE) != 0U && p.BufferSize == 64U &&
                      p.FlushTimer == 1U && p.LogFileNameOffset == 0U &&
                      (p.EnableFlags & EVENT_TRACE_FLAG_NETWORK_TCPIP) != 0U &&
                      (p.EnableFlags & EVENT_TRACE_FLAG_PROCESS) != 0U &&
                      api->captured_lf.Context == &s && s.FlushAndQuery().ok(),
                  "session config & query");
        const auto st = s.statistics();
        ctx.Check(st.number_of_buffers == 7U && st.buffer_size_kib == 64U &&
                      st.loss.events_lost == 3U && st.loss.log_buffers_lost == 4U &&
                      st.loss.realtime_buffers_lost == 5U && s.Stop().ok() && s.Stop().ok() &&
                      api->stop_calls == 1U && api->close_calls == 1U && api->closed_h == 77U &&
                      api->processed_h == 77U && s.health().malformed_events == 1U &&
                      s.observed_schemas().tcp.version2_opcode_mask == (1U << 10U),
                  "session lifecycle, stats & schema");
    }
    // Start & runtime failure modes
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->first_start = ERROR_ACCESS_DENIED;
        ctx.Check(WindowsEtwSession{*a}.Start().error == WindowsEtwSessionError::AccessDenied,
                  "access denied");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->first_start = ERROR_ALREADY_EXISTS;
        ctx.Check(WindowsEtwSession{*a}.Start().error == WindowsEtwSessionError::AlreadyExists &&
                      a->stop_calls == 0U,
                  "conflict default");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->first_start = ERROR_ALREADY_EXISTS;
        WindowsEtwSession s{*a, {.existing_session_policy = ExistingSessionPolicy::StopAndRetry}};
        ctx.Check(s.Start().ok() && s.Stop().ok() && a->start_calls == 2U && a->stop_calls == 2U,
                  "stop and retry");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->open_st = INVALID_PROCESSTRACE_HANDLE;
        ctx.Check(WindowsEtwSession{*a}.Start().error == WindowsEtwSessionError::OpenFailed &&
                      a->stop_calls == 1U,
                  "open failure");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        WindowsEtwSession s{*a, {.simulate_worker_start_failure = true}};
        ctx.Check(s.Start().error == WindowsEtwSessionError::WorkerStartFailed &&
                      a->close_calls == 1U && a->stop_calls == 1U,
                  "worker start failure");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->flush_st = ERROR_WRITE_FAULT;
        WindowsEtwSession s{*a};
        ctx.Check(s.Start().ok() &&
                      s.FlushAndQuery().error == WindowsEtwSessionError::FlushFailed &&
                      s.Stop().ok(),
                  "flush failure");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->query_st = ERROR_INVALID_DATA;
        WindowsEtwSession s{*a};
        ctx.Check(s.Start().ok() &&
                      s.FlushAndQuery().error == WindowsEtwSessionError::QueryFailed &&
                      s.Stop().ok(),
                  "query failure");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->proc_st = ERROR_INVALID_FUNCTION;
        a->exit_now = true;
        WindowsEtwSession s{*a};
        const bool ok = s.Start().ok();
        bool rec = false;
        for (int i = 0; i < 200 && !rec; ++i) {
            rec = s.health().unexpected_failures == 1U;
            if (!rec) {
                std::this_thread::sleep_for(10ms);
            }
        }
        ctx.Check(ok && s.Stop().ok() && rec, "process failure recorded");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->invoke_ev = true;
        a->invoke_buf = true;
        WindowsEtwSession s{*a, {.simulate_callback_failure = true}};
        ctx.Check(s.Start().ok() && s.Stop().ok() && s.health().callback_failures == 1U &&
                      a->buf_res == FALSE,
                  "callback exception contained");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        a->stop_st = ERROR_WRITE_FAULT;
        WindowsEtwSession s{*a};
        ctx.Check(s.Start().ok() && s.Stop().error == WindowsEtwSessionError::StopFailed,
                  "stop failure");
    }
    {
        auto a = std::make_unique<FakeEtwApi>();
        {
            WindowsEtwSession s{*a};
            ctx.Check(s.Start().ok(), "dtor session start");
        }
        ctx.Check(a->stop_calls == 1U && a->close_calls == 1U, "dtor cleanup");
    }
    using nfm::collector::EtwDeliverySample;
    using nfm::collector::IsEtwDeliveryStalled;
    const EtwDeliverySample idle{1000U, 50U};
    ctx.Check(!IsEtwDeliveryStalled(idle, idle) && !IsEtwDeliveryStalled(idle, {1020U, 50U}) &&
                  IsEtwDeliveryStalled(idle, {1500U, 50U}) &&
                  !IsEtwDeliveryStalled(idle, {1500U, 900U}) &&
                  !IsEtwDeliveryStalled(idle, {3U, 1U}),
              "delivery stall predicate");
}

class FakeProbe final : public nfm::collector::ProcessProbe {
  public:
    nfm::collector::CollectorProcessProbeResult Probe(
        const nfm::process::ProcessProbeRequest& r) noexcept override {
        ++calls;
        if (r.instance.pid == 200U) {
            return {.error = nfm::collector::CollectorProcessProbeError::AccessDenied};
        }
        if (r.instance.pid == 100U || r.instance.pid == 101U) {
            return {.data = {.application_user_model_id = "Family!Merged"}};
        }
        if (r.instance.pid == 300U) {
            return {.data = {.application_user_model_id =
                                 r.instance.generation == 1U ? "Family!Old" : "Family!New"}};
        }
        return {.data = {.image_path = R"(C:\Apps\other.exe)"}};
    }
    std::uint64_t calls{};
};

const ApplicationCounters* FindC(const CounterSnapshot& s, std::string_view id) {
    const auto it = std::ranges::find(s.applications, id, &ApplicationCounters::id);
    return it != s.applications.end() ? &(*it) : nullptr;
}

ProcessStartObservation CoreStart(std::uint32_t pid, std::chrono::milliseconds t,
                                  std::optional<std::uint64_t> key = std::nullopt,
                                  ProcessStartKind k = ProcessStartKind::Started) {
    return {pid, At(t), key, "test.exe", k};
}

NetworkTrafficEvent CoreNet(std::uint32_t pid, std::chrono::milliseconds t, TrafficDirection dir,
                            std::uint64_t bytes, bool retx = false,
                            NetworkProtocol proto = NetworkProtocol::Tcp,
                            IpVersion ip = IpVersion::V4) {
    return {pid, At(t), proto, ip, dir, bytes, retx};
}

void CheckCollectorCoreAndLog(TestContext& ctx) {
    FakeProbe probe;
    {
        CollectorCore c{probe};
        ctx.Check(c.Consume(CoreStart(100U, 0ms, 1000U)).ok() &&
                      c.Consume(CoreStart(101U, 0ms, 1001U)).ok() &&
                      c.Consume(CoreNet(100U, 1ms, TrafficDirection::Upload, 100U)).ok() &&
                      c.Consume(CoreNet(101U, 1ms, TrafficDirection::Download, 50U)).ok() &&
                      c.Consume(CoreNet(999U, 1ms, TrafficDirection::Upload, 7U)).ok() &&
                      c.Consume(CoreNet(101U, 2ms, TrafficDirection::Download, 13U, false,
                                        NetworkProtocol::Udp, IpVersion::V6))
                          .ok(),
                  "core events consumed");
        const auto s = c.MakeSnapshot({});
        const auto* m = FindC(s, "package-app:Family!Merged");
        const auto* u = FindC(s, nfm::collector::kUnattributedApplicationId);
        const auto h = c.health();
        ctx.Check(m != nullptr && m->upload_bytes == 100U && m->download_bytes == 63U &&
                      u != nullptr && u->upload_bytes == 7U && h.unmatched_network_events == 1U &&
                      h.unmatched_network_bytes == 7U && h.network_events_counted == 4U &&
                      h.network_bytes_counted == 170U && h.tcp_events == 3U &&
                      h.tcp_bytes == 157U && h.udp_events == 1U && h.udp_bytes == 13U &&
                      h.ipv4_events == 3U && h.ipv6_events == 1U && h.upload_bytes == 107U &&
                      h.download_bytes == 63U && probe.calls == 2U,
                  "core merge and health");
    }
    {
        CollectorCore c{probe};
        ctx.Check(c.Consume(CoreStart(200U, 0ms, 2000U)).ok() &&
                      c.Consume(CoreNet(200U, 1ms, TrafficDirection::Upload, 5U)).ok() &&
                      FindC(c.MakeSnapshot({}), "unresolved:200:1") != nullptr &&
                      c.health().process_probe_failures == 1U &&
                      c.health().first_error.domain == CollectorErrorDomain::ProcessProbe,
                  "probe failure unresolved");

        CollectorCore r{probe};
        ctx.Check(r.Consume(CoreStart(300U, 0ms, 3000U)).ok() &&
                      r.Consume(CoreStart(300U, 10ms, 3001U)).ok() &&
                      r.Consume(CoreNet(300U, 9ms, TrafficDirection::Upload, 9U)).ok() &&
                      r.Consume(CoreNet(300U, 10ms, TrafficDirection::Upload, 10U)).ok(),
                  "reuse events");
        const auto s = r.MakeSnapshot({});
        const auto* o = FindC(s, "package-app:Family!Old");
        const auto* n = FindC(s, "package-app:Family!New");
        ctx.Check(o != nullptr && o->upload_bytes == 9U && n != nullptr && n->upload_bytes == 10U,
                  "reuse generation boundary");
    }
    {
        const auto umax = std::numeric_limits<std::uint64_t>::max();
        CollectorCore c{probe};
        ctx.Check(c.Consume(CoreStart(400U, 0ms, 4000U)).ok() &&
                      c.Consume(CoreNet(400U, 1ms, TrafficDirection::Upload, umax, true)).ok() &&
                      c.health().tcp_retransmit_events == 1U &&
                      c.health().tcp_retransmitted_bytes == umax &&
                      c.Consume(CoreNet(400U, 2ms, TrafficDirection::Upload, 1U)).error ==
                          CollectorCoreError::CounterOverflow &&
                      c.health().state == CollectorState::Failed &&
                      c.health().first_error.domain == CollectorErrorDomain::Accumulator,
                  "retransmit and overflow");

        CollectorCore lc{probe};
        auto sys = CoreStart(4U, 0ms, 4U, ProcessStartKind::Rundown);
        sys.image_name_hint = "sYsTeM";
        ctx.Check(lc.Consume(std::move(sys)).ok() && lc.health().system_process_rundown_confirmed &&
                      lc.Consume(CoreStart(500U, 5ms, 5000U)).ok() &&
                      lc.Consume(ProcessEndObservation{500U, At(4ms), 5000U}).error ==
                          CollectorCoreError::LifecycleRejected &&
                      lc.health().lifecycle_errors == 1U,
                  "system rundown and lifecycle error");
        lc.UpdateEtwStatistics({10U, 0U, 2U});
        ctx.Check(lc.health().state == CollectorState::Degraded && lc.health().events_lost == 10U,
                  "ETW loss degrades");
        lc.UpdateEtwStatistics({1U, 0U, 0U});
        ctx.Check(lc.health().statistics_resets == 1U, "stats reset");
        CollectorCoreTestAccess::SetEventsReceived(lc, umax);
        lc.RecordEtwEvent(nfm::collector::CollectorEventDisposition::Decoded);
        ctx.Check(lc.Consume(CoreNet(999U, 6ms, TrafficDirection::Download, 1U)).ok() &&
                      lc.health().events_received == umax,
                  "events received saturates");
    }
    {
        CollectorCore c{probe};
        ctx.Check(CollectorCoreTestAccess::FillDynamicCapacity(c) &&
                      c.Consume(CoreStart(600U, 0ms, 6000U)).ok() &&
                      c.Consume(CoreNet(600U, 1ms, TrafficDirection::Upload, 9U)).ok(),
                  "capacity aggregation");
        const auto cap_snap = c.MakeSnapshot({});
        const auto* oth = FindC(cap_snap, nfm::ranking::kOtherApplicationId);
        ctx.Check(oth != nullptr && oth->upload_bytes == 9U &&
                      c.health().active_application_capacity_hits == 1U &&
                      c.health().state == CollectorState::Degraded,
                  "capacity health");
        CollectorCoreTestAccess::SaturateCapacity(c);
        ctx.Check(c.Consume(CoreNet(600U, 2ms, TrafficDirection::Upload, 4U)).ok() &&
                      c.health().aggregated_application_bytes ==
                          std::numeric_limits<std::uint64_t>::max(),
                  "capacity saturation");
    }
    {
        CollectorCore c{probe};
        ctx.Check(c.Consume(CoreStart(700U, 0ms, 7000U)).ok() &&
                      c.Consume(CoreNet(700U, 0ms, TrafficDirection::Upload, 5U)).ok() &&
                      c.Consume(CoreNet(999U, 0ms, TrafficDirection::Download, 2U)).ok() &&
                      c.AdvanceWatermark(At(15s)).ok() &&
                      FindC(c.MakeSnapshot({}), R"(executable:C:\Apps\other.exe)") != nullptr &&
                      c.AdvanceWatermark(At(15s) + TraceDuration{1}).ok() &&
                      FindC(c.MakeSnapshot({}), R"(executable:C:\Apps\other.exe)") == nullptr &&
                      FindC(c.MakeSnapshot({}), nfm::collector::kUnattributedApplicationId) !=
                          nullptr &&
                      c.AdvanceWatermark(At(0ms)).ok() &&
                      FindC(c.MakeSnapshot({}), R"(executable:C:\Apps\other.exe)") == nullptr,
                  "watermark pruning");
    }
    // Collector log writes, truncation & rotation
    {
        auto read_all = [](const std::filesystem::path& p) {
            std::ifstream f(p, std::ios::binary);
            return std::string{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
        };
        std::error_code ec;
        const auto dir = std::filesystem::temp_directory_path(ec) /
                         ("nfm-col-log-" + std::to_string(::GetCurrentProcessId()));
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        const auto p = dir / L"nfm-collector.log";
        nfm::collector::OpenCollectorLog(p);
        ctx.Check(nfm::collector::CollectorLogIsOpen(), "log opens");
        nfm::collector::WriteCollectorLog(nfm::collector::CollectorLogSeverity::Info, "first");
        nfm::collector::WriteCollectorLog(nfm::collector::CollectorLogSeverity::Error, "second");
        nfm::collector::CloseCollectorLog();
        auto txt = read_all(p);
        ctx.Check(!nfm::collector::CollectorLogIsOpen() && txt.starts_with("[20") &&
                      txt.find("[INFO] first") != std::string::npos &&
                      txt.find("[ERROR] second") != std::string::npos,
                  "log entries written");
        nfm::collector::OpenCollectorLog(p);
        nfm::collector::WriteCollectorLog(nfm::collector::CollectorLogSeverity::Info,
                                          std::string(4096U, 'x'));
        nfm::collector::CloseCollectorLog();
        txt = read_all(p);
        ctx.Check(txt.find("first") == std::string::npos && txt.size() < 1024U,
                  "log truncates and bounds lines");
        {
            std::ofstream f(p, std::ios::binary);
            f << std::string((1024U * 1024U) + 1U, 'y');
        }
        nfm::collector::OpenCollectorLog(p);
        nfm::collector::WriteCollectorLog(nfm::collector::CollectorLogSeverity::Info, "rotated");
        nfm::collector::CloseCollectorLog();
        auto arch = p;
        arch += L".1";
        ctx.Check(std::filesystem::exists(arch) && read_all(p).find("rotated") != std::string::npos,
                  "oversized log rotates");
        std::filesystem::remove_all(dir, ec);
    }
}

} // namespace

int main() {
    TestContext ctx;
    CheckNetworkDecoder(ctx);
    CheckRecordDecoder(ctx);
    CheckEtwSession(ctx);
    CheckCollectorCoreAndLog(ctx);
    return ctx.failures() == 0 ? 0 : 1;
}
