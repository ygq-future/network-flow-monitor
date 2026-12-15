#include "network_flow_monitor/collector/windows_etw_record_decoder.h"

#include "network_flow_monitor/collector/network_event_decoder.h"
#include "network_flow_monitor/process/windows_process_probe.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tdh.h>
#include <utility>

namespace nfm::collector {
namespace {

constexpr GUID kTcpIpProvider = {
    0x9a280ac0U, 0xc8e0U, 0x11d1U, {0x84U, 0xe2U, 0x00U, 0xc0U, 0x4fU, 0xb9U, 0x98U, 0xa2U}};
constexpr GUID kUdpIpProvider = {
    0xbf3a50c5U, 0xa9c9U, 0x4988U, {0xa0U, 0x05U, 0x2dU, 0xf0U, 0xb7U, 0xc8U, 0x0fU, 0x80U}};
constexpr GUID kProcessProvider = {
    0x3d6fa8d0U, 0xfe05U, 0x11d0U, {0x9dU, 0xdaU, 0x00U, 0xc0U, 0x4fU, 0xd7U, 0xbaU, 0x7cU}};
constexpr GUID kEventTraceProvider = {
    0x68fdd900U, 0x4a3eU, 0x11d1U, {0x84U, 0xf4U, 0x00U, 0x00U, 0xf8U, 0x04U, 0x64U, 0xe3U}};

bool EqualGuid(const GUID& a, const GUID& b) noexcept {
    return IsEqualGUID(a, b) != FALSE;
}

std::wstring_view PropName(ProcessEtwProperty p) noexcept {
    switch (p) {
    case ProcessEtwProperty::UniqueProcessKey:
        return L"UniqueProcessKey";
    case ProcessEtwProperty::ProcessId:
        return L"ProcessId";
    case ProcessEtwProperty::ImageFileName:
        return L"ImageFileName";
    }
    return {};
}

bool IsMissing(std::uint32_t e) noexcept {
    return e == ERROR_NOT_FOUND || e == ERROR_INVALID_NAME;
}

std::optional<process::TraceTimePoint> ConvertTs(const EVENT_RECORD& r) noexcept {
    return process::FileTimeToTraceTimePoint(
        {r.EventHeader.TimeStamp.LowPart, static_cast<DWORD>(r.EventHeader.TimeStamp.HighPart)});
}

template <typename T> std::optional<T> ReadScalar(std::span<const std::byte> b) noexcept {
    if (b.size() != sizeof(T)) {
        return std::nullopt;
    }
    T v{};
    std::memcpy(&v, b.data(), sizeof(v));
    return v;
}

struct TextConv {
    WindowsEtwDecodeError err{WindowsEtwDecodeError::None};
    std::uint32_t win32{};
    std::string val;
};

TextConv ConvertAnsiImage(std::span<const std::byte> b) {
    if (b.empty()) {
        return {};
    }
    const auto nul = std::ranges::find(b, std::byte{});
    if (nul != b.end() && std::next(nul) != b.end()) {
        return {.err = WindowsEtwDecodeError::InvalidImageEncoding};
    }
    const auto sz = static_cast<std::size_t>(nul - b.begin());
    if (sz == 0U) {
        return {};
    }
    if (sz > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        return {.err = WindowsEtwDecodeError::ImageTooLong};
    }
    const auto* src = reinterpret_cast<const char*>(b.data());
    const int src_n = static_cast<int>(sz);
    const int wn = MultiByteToWideChar(CP_ACP, 0U, src, src_n, nullptr, 0);
    if (wn == 0) {
        return {WindowsEtwDecodeError::InvalidImageEncoding, GetLastError(), {}};
    }
    std::wstring wide(static_cast<std::size_t>(wn), L'\0');
    if (MultiByteToWideChar(CP_ACP, 0U, src, src_n, wide.data(), wn) == 0) {
        return {WindowsEtwDecodeError::InvalidImageEncoding, GetLastError(), {}};
    }
    const int un = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), wn, nullptr, 0,
                                       nullptr, nullptr);
    if (un == 0) {
        return {WindowsEtwDecodeError::InvalidImageEncoding, GetLastError(), {}};
    }
    std::string utf8(static_cast<std::size_t>(un), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), wn, utf8.data(), un,
                            nullptr, nullptr) == 0) {
        return {WindowsEtwDecodeError::InvalidImageEncoding, GetLastError(), {}};
    }
    return {WindowsEtwDecodeError::None, 0U, std::move(utf8)};
}

WindowsEtwDecodeResult PropFail(ProcessPropertyReadResult r,
                                WindowsEtwDecodeError sz_err) noexcept {
    if (r.status == ProcessPropertyReadStatus::BufferTooSmall) {
        return {.status = WindowsEtwDecodeStatus::Rejected, .error = sz_err};
    }
    return {.status = WindowsEtwDecodeStatus::Rejected,
            .error = WindowsEtwDecodeError::PropertyReadFailed,
            .win32_error = r.win32_error};
}

} // namespace

ProcessPropertyReadResult TdhProcessPropertyReader::Read(
    const EVENT_RECORD& record, ProcessEtwProperty property,
    std::span<std::byte> destination) noexcept {
    const auto name = PropName(property);
    if (name.empty()) {
        return {.status = ProcessPropertyReadStatus::Failed, .win32_error = ERROR_INVALID_NAME};
    }
    PROPERTY_DATA_DESCRIPTOR desc{};
    desc.PropertyName = reinterpret_cast<ULONGLONG>(name.data());
    desc.ArrayIndex = ULONG_MAX;
    ULONG req = 0U;
    EVENT_RECORD mut = record;
    if (const ULONG st = TdhGetPropertySize(&mut, 0U, nullptr, 1U, &desc, &req);
        st != ERROR_SUCCESS) {
        return {.status = IsMissing(st) ? ProcessPropertyReadStatus::NotFound
                                        : ProcessPropertyReadStatus::Failed,
                .win32_error = st};
    }
    if (req > destination.size()) {
        return {.status = ProcessPropertyReadStatus::BufferTooSmall, .required_size = req};
    }
    if (req == 0U) {
        return {};
    }
    if (const ULONG st = TdhGetProperty(&mut, 0U, nullptr, 1U, &desc, req,
                                        reinterpret_cast<PBYTE>(destination.data()));
        st != ERROR_SUCCESS) {
        return {.status = IsMissing(st) ? ProcessPropertyReadStatus::NotFound
                                        : ProcessPropertyReadStatus::Failed,
                .required_size = req,
                .win32_error = st};
    }
    return {.bytes_written = req, .required_size = req};
}

WindowsEtwRecordDecoder::WindowsEtwRecordDecoder(ProcessPropertyReader& property_reader)
    : property_reader_{property_reader}, image_buffer_(kMaximumImageBytes) {}

WindowsEtwDecodeResult WindowsEtwRecordDecoder::Decode(const EVENT_RECORD& record) noexcept {
    try {
        return DecodeImpl(record);
    } catch (const std::bad_alloc&) {
        return {.status = WindowsEtwDecodeStatus::Rejected,
                .error = WindowsEtwDecodeError::OutOfMemory};
    } catch (...) {
        return {.status = WindowsEtwDecodeStatus::Rejected,
                .error = WindowsEtwDecodeError::InvariantViolation};
    }
}

WindowsEtwDecodeResult WindowsEtwRecordDecoder::DecodeImpl(const EVENT_RECORD& record) {
    const auto& pid = record.EventHeader.ProviderId;
    EtwProviderClass net = EtwProviderClass::Other;
    if (EqualGuid(pid, kTcpIpProvider)) {
        net = EtwProviderClass::Tcp;
    } else if (EqualGuid(pid, kUdpIpProvider)) {
        net = EtwProviderClass::Udp;
    } else if (EqualGuid(pid, kEventTraceProvider) || !EqualGuid(pid, kProcessProvider)) {
        return {};
    }

    if (net != EtwProviderClass::Other) {
        if (record.UserDataLength != 0U && record.UserData == nullptr) {
            return {.status = WindowsEtwDecodeStatus::Rejected,
                    .error = WindowsEtwDecodeError::InvalidUserData};
        }
        const auto dec = DecodeNetworkEvent(
            {net,
             record.EventHeader.EventDescriptor.Version,
             record.EventHeader.EventDescriptor.Opcode,
             {},
             std::span{static_cast<const std::byte*>(record.UserData), record.UserDataLength}});
        if (dec.status == NetworkDecodeStatus::Ignored) {
            return {};
        }
        if (dec.status == NetworkDecodeStatus::Rejected) {
            return {.status = WindowsEtwDecodeStatus::Rejected,
                    .error = dec.error == NetworkDecodeError::UnsupportedVersion
                                 ? WindowsEtwDecodeError::UnsupportedVersion
                                 : WindowsEtwDecodeError::PayloadTooShort};
        }
        const auto ts = ConvertTs(record);
        if (!ts) {
            return {.status = WindowsEtwDecodeStatus::Rejected,
                    .error = WindowsEtwDecodeError::InvalidTimestamp};
        }
        if (!dec.event) {
            return {.status = WindowsEtwDecodeStatus::Rejected,
                    .error = WindowsEtwDecodeError::InvariantViolation};
        }
        auto ev = *dec.event;
        ev.observed_at = *ts;
        return {.status = WindowsEtwDecodeStatus::Decoded, .event = ev};
    }

    const auto op = record.EventHeader.EventDescriptor.Opcode;
    if (op != 1U && op != 2U && op != 3U) {
        return {};
    }
    const auto ver = record.EventHeader.EventDescriptor.Version;
    if (ver != 2U && ver != 3U && ver != 4U) {
        return {.status = WindowsEtwDecodeStatus::Rejected,
                .error = WindowsEtwDecodeError::UnsupportedVersion};
    }
    const auto ts = ConvertTs(record);
    if (!ts) {
        return {.status = WindowsEtwDecodeStatus::Rejected,
                .error = WindowsEtwDecodeError::InvalidTimestamp};
    }
    return DecodeProcess(record, *ts);
}

WindowsEtwDecodeResult WindowsEtwRecordDecoder::DecodeProcess(const EVENT_RECORD& record,
                                                              process::TraceTimePoint observed_at) {
    const auto op = record.EventHeader.EventDescriptor.Opcode;
    std::optional<std::uint64_t> key;
    auto prop = property_reader_.Read(record, ProcessEtwProperty::UniqueProcessKey, scalar_buffer_);
    if (prop.status == ProcessPropertyReadStatus::Success) {
        const auto kb = std::span<const std::byte>{scalar_buffer_}.first(prop.bytes_written);
        if (const auto k64 = ReadScalar<std::uint64_t>(kb)) {
            key = k64;
        } else if (const auto k32 = ReadScalar<std::uint32_t>(kb)) {
            key = *k32;
        } else {
            return {.status = WindowsEtwDecodeStatus::Rejected,
                    .error = WindowsEtwDecodeError::InvalidProcessKeySize};
        }
    } else if (prop.status != ProcessPropertyReadStatus::NotFound) {
        return PropFail(prop, WindowsEtwDecodeError::InvalidProcessKeySize);
    }

    prop = property_reader_.Read(record, ProcessEtwProperty::ProcessId, scalar_buffer_);
    if (prop.status != ProcessPropertyReadStatus::Success) {
        return PropFail(prop, WindowsEtwDecodeError::InvalidProcessIdSize);
    }
    const auto pid = ReadScalar<std::uint32_t>(
        std::span<const std::byte>{scalar_buffer_}.first(prop.bytes_written));
    if (!pid) {
        return {.status = WindowsEtwDecodeStatus::Rejected,
                .error = WindowsEtwDecodeError::InvalidProcessIdSize};
    }
    if (op == 2U) {
        return {.status = WindowsEtwDecodeStatus::Decoded,
                .event = process::ProcessEndObservation{*pid, observed_at, key}};
    }
    std::string hint;
    prop = property_reader_.Read(record, ProcessEtwProperty::ImageFileName, image_buffer_);
    if (prop.status == ProcessPropertyReadStatus::Success) {
        const auto conv =
            ConvertAnsiImage(std::span<const std::byte>{image_buffer_}.first(prop.bytes_written));
        if (conv.err != WindowsEtwDecodeError::None) {
            return {WindowsEtwDecodeStatus::Rejected, conv.err, conv.win32, std::nullopt};
        }
        hint = conv.val;
    } else if (prop.status != ProcessPropertyReadStatus::NotFound) {
        return PropFail(prop, WindowsEtwDecodeError::ImageTooLong);
    }
    return {.status = WindowsEtwDecodeStatus::Decoded,
            .event =
                process::ProcessStartObservation{*pid, observed_at, key, std::move(hint),
                                                 op == 3U ? process::ProcessStartKind::Rundown
                                                          : process::ProcessStartKind::Started}};
}

const GUID& TcpIpProviderId() noexcept {
    return kTcpIpProvider;
}
const GUID& UdpIpProviderId() noexcept {
    return kUdpIpProvider;
}
const GUID& ProcessProviderId() noexcept {
    return kProcessProvider;
}
const GUID& EventTraceProviderId() noexcept {
    return kEventTraceProvider;
}

} // namespace nfm::collector
