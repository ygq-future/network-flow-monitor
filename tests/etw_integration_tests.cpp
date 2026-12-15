#include "network_flow_monitor/collector/windows_etw_session.h"
#include "network_flow_monitor/process/identity_resolver.h"
#include "network_flow_monitor/process/windows_process_probe.h"

#include <windows.h>

#include "support/test_context.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <winsafer.h>
#include <winsock2.h>
#include <ws2tcpip.h>

namespace {

using namespace std::chrono_literals;
using nfm::test::TestContext;

constexpr std::size_t kPayloadSize = 4'096U;
constexpr auto kTimeout = 8s;

struct WinsockRuntime {
    static int init_wsa() noexcept {
        WSADATA d{};
        return WSAStartup(MAKEWORD(2, 2), &d);
    }

    int err{0};
    bool ok{false};
    WinsockRuntime() noexcept : err(init_wsa()), ok(err == 0) {}
    ~WinsockRuntime() {
        if (ok) {
            static_cast<void>(WSACleanup());
        }
    }
    WinsockRuntime(const WinsockRuntime&) = delete;
    WinsockRuntime& operator=(const WinsockRuntime&) = delete;
    WinsockRuntime(WinsockRuntime&&) = delete;
    WinsockRuntime& operator=(WinsockRuntime&&) = delete;
};

struct SocketHandle {
    SOCKET s{INVALID_SOCKET};
    explicit SocketHandle(SOCKET sock = INVALID_SOCKET) noexcept : s(sock) {}
    ~SocketHandle() {
        if (valid()) {
            static_cast<void>(closesocket(s));
        }
    }
    SocketHandle(const SocketHandle&) = delete;
    SocketHandle& operator=(const SocketHandle&) = delete;
    SocketHandle(SocketHandle&&) = delete;
    SocketHandle& operator=(SocketHandle&&) = delete;
    [[nodiscard]] bool valid() const noexcept {
        constexpr SOCKET kInvalid = ~SOCKET{0U};
        return s != kInvalid;
    }
};

struct Win32Handle {
    HANDLE h{nullptr};
    explicit Win32Handle(HANDLE handle = nullptr) noexcept : h(handle) {}
    ~Win32Handle() {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            static_cast<void>(CloseHandle(h));
        }
    }
    Win32Handle(const Win32Handle&) = delete;
    Win32Handle& operator=(const Win32Handle&) = delete;
    Win32Handle(Win32Handle&&) = delete;
    Win32Handle& operator=(Win32Handle&&) = delete;
};

struct SaferHandle {
    SAFER_LEVEL_HANDLE h{nullptr};
    explicit SaferHandle(SAFER_LEVEL_HANDLE handle = nullptr) noexcept : h(handle) {}
    ~SaferHandle() {
        if (h != nullptr) {
            static_cast<void>(SaferCloseLevel(h));
        }
    }
    SaferHandle(const SaferHandle&) = delete;
    SaferHandle& operator=(const SaferHandle&) = delete;
    SaferHandle(SaferHandle&&) = delete;
    SaferHandle& operator=(SaferHandle&&) = delete;
};

struct TrafficResult {
    bool ok{};
    int err{};
    std::uint64_t bytes_each_dir{};
};

struct ExpectedTraffic {
    std::uint64_t tcp{};
    std::uint64_t udp{};
    std::uint64_t ipv4{};
    std::uint64_t ipv6{};
    [[nodiscard]] std::uint64_t total() const noexcept {
        return tcp + udp;
    }
};

enum class IpFamily : std::uint8_t {
    V4 = AF_INET,
    V6 = AF_INET6,
};

void SetTimeouts(SOCKET s) noexcept {
    constexpr DWORD kMs = 5'000U;
    static_cast<void>(
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&kMs), sizeof(kMs)));
    static_cast<void>(
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&kMs), sizeof(kMs)));
}

bool BindLoopback(SOCKET s, IpFamily f) noexcept {
    if (f == IpFamily::V4) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0;
    }
    sockaddr_in6 a{};
    a.sin6_family = AF_INET6;
    a.sin6_addr = in6addr_loopback;
    return bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0;
}

bool TransferAll(SOCKET s, std::span<char> buf, bool is_send) noexcept {
    std::size_t done = 0U;
    while (done < buf.size()) {
        const int req = static_cast<int>(
            std::min(buf.size() - done, static_cast<std::size_t>(std::numeric_limits<int>::max())));
        const int n =
            is_send ? send(s, buf.data() + done, req, 0) : recv(s, buf.data() + done, req, 0);
        if (n <= 0) {
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    return true;
}

TrafficResult RunTcpLoopback(IpFamily fam, std::size_t reps) noexcept {
    const int af = static_cast<int>(fam);
    const SocketHandle ls{socket(af, SOCK_STREAM, IPPROTO_TCP)};
    sockaddr_storage ep{};
    int ep_len = sizeof(ep);
    if (!ls.valid()) {
        return {.err = WSAGetLastError()};
    }
    SetTimeouts(ls.s);
    if (!BindLoopback(ls.s, fam) || listen(ls.s, 1) != 0 ||
        getsockname(ls.s, reinterpret_cast<sockaddr*>(&ep), &ep_len) != 0) {
        return {.err = WSAGetLastError()};
    }
    const SocketHandle cli{socket(af, SOCK_STREAM, IPPROTO_TCP)};
    if (!cli.valid()) {
        return {.err = WSAGetLastError()};
    }
    SetTimeouts(cli.s);
    if (connect(cli.s, reinterpret_cast<const sockaddr*>(&ep), ep_len) != 0) {
        return {.err = WSAGetLastError()};
    }
    const SocketHandle srv{accept(ls.s, nullptr, nullptr)};
    if (!srv.valid()) {
        return {.err = WSAGetLastError()};
    }
    SetTimeouts(srv.s);
    std::array<char, kPayloadSize> pay{};
    std::array<char, kPayloadSize> rx{};
    pay.fill('\x5a');
    for (std::size_t i = 0U; i < reps; ++i) {
        if (!TransferAll(cli.s, pay, true) || !TransferAll(srv.s, rx, false) ||
            !TransferAll(srv.s, pay, true) || !TransferAll(cli.s, rx, false)) {
            return {.err = WSAGetLastError()};
        }
    }
    return {true, 0, static_cast<std::uint64_t>(kPayloadSize) * reps * 2U};
}

TrafficResult RunUdpLoopback(IpFamily fam, std::size_t reps) noexcept {
    const int af = static_cast<int>(fam);
    const SocketHandle srv{socket(af, SOCK_DGRAM, IPPROTO_UDP)};
    sockaddr_storage ep{};
    int ep_len = sizeof(ep);
    if (!srv.valid()) {
        return {.err = WSAGetLastError()};
    }
    SetTimeouts(srv.s);
    if (!BindLoopback(srv.s, fam) ||
        getsockname(srv.s, reinterpret_cast<sockaddr*>(&ep), &ep_len) != 0) {
        return {.err = WSAGetLastError()};
    }
    const SocketHandle cli{socket(af, SOCK_DGRAM, IPPROTO_UDP)};
    if (!cli.valid()) {
        return {.err = WSAGetLastError()};
    }
    SetTimeouts(cli.s);
    if (connect(cli.s, reinterpret_cast<const sockaddr*>(&ep), ep_len) != 0) {
        return {.err = WSAGetLastError()};
    }
    std::array<char, kPayloadSize> pay{};
    std::array<char, kPayloadSize> rx{};
    pay.fill('\x6b');
    sockaddr_storage peer{};
    constexpr int kPayloadLen = static_cast<int>(kPayloadSize);
    for (std::size_t i = 0U; i < reps; ++i) {
        int peer_addr_len = sizeof(peer);
        if (send(cli.s, pay.data(), kPayloadLen, 0) != kPayloadLen ||
            recvfrom(srv.s, rx.data(), kPayloadLen, 0, reinterpret_cast<sockaddr*>(&peer),
                     &peer_addr_len) != kPayloadLen ||
            sendto(srv.s, pay.data(), kPayloadLen, 0, reinterpret_cast<const sockaddr*>(&peer),
                   peer_addr_len) != kPayloadLen ||
            recv(cli.s, rx.data(), kPayloadLen, 0) != kPayloadLen) {
            return {.err = WSAGetLastError()};
        }
    }
    return {true, 0, static_cast<std::uint64_t>(kPayloadSize) * reps * 2U};
}

std::optional<ExpectedTraffic> RunTrafficMatrix(std::size_t reps) {
    const auto t4 = RunTcpLoopback(IpFamily::V4, reps);
    const auto t6 = RunTcpLoopback(IpFamily::V6, reps);
    const auto u4 = RunUdpLoopback(IpFamily::V4, reps);
    const auto u6 = RunUdpLoopback(IpFamily::V6, reps);
    if (!t4.ok || !t6.ok || !u4.ok || !u6.ok) {
        std::cerr << "Loopback failed WSA: " << t4.err << "," << t6.err << "," << u4.err << ","
                  << u6.err << '\n';
        return std::nullopt;
    }
    return ExpectedTraffic{
        t4.bytes_each_dir + t6.bytes_each_dir, u4.bytes_each_dir + u6.bytes_each_dir,
        t4.bytes_each_dir + u4.bytes_each_dir, t6.bytes_each_dir + u6.bytes_each_dir};
}

const nfm::ranking::ApplicationCounters* FindApp(const nfm::ranking::CounterSnapshot& snap,
                                                 std::string_view id) noexcept {
    const auto it =
        std::ranges::find(snap.applications, id, &nfm::ranking::ApplicationCounters::id);
    return it != snap.applications.end() ? &(*it) : nullptr;
}

struct SnapPair {
    const nfm::ranking::CounterSnapshot& before;
    const nfm::ranking::CounterSnapshot& after;
};

bool HasAppDelta(SnapPair sp, std::uint64_t min_each) noexcept {
    return std::ranges::any_of(sp.after.applications, [&](const auto& c) {
        const auto* p = FindApp(sp.before, c.id);
        const std::uint64_t pu = p != nullptr ? p->upload_bytes : 0U;
        const std::uint64_t pd = p != nullptr ? p->download_bytes : 0U;
        return c.upload_bytes >= pu && c.download_bytes >= pd && c.upload_bytes - pu >= min_each &&
               c.download_bytes - pd >= min_each;
    });
}

std::optional<std::string> CurrentAppId() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    const auto obs = nfm::process::FileTimeToTraceTimePoint(ft);
    if (!obs) {
        return std::nullopt;
    }
    const nfm::process::ProcessProbeRequest req{{GetCurrentProcessId(), 1U}, *obs};
    const auto p = nfm::process::ProbeWindowsProcess(req);
    if (!p.ok()) {
        return std::nullopt;
    }
    const auto r = nfm::process::ResolveApplicationIdentity(req.instance, p.data);
    return r.ok() ? std::optional{r.identity.id} : std::nullopt;
}

template <typename Pred> bool WaitUntil(Pred pred) {
    const auto dl = std::chrono::steady_clock::now() + kTimeout;
    while (std::chrono::steady_clock::now() < dl) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return pred();
}

std::optional<std::uint64_t> AppBytes(nfm::collector::WindowsEtwSession& sess, std::string_view id,
                                      nfm::ranking::TrafficDirection dir) {
    const auto snap = sess.MakeSnapshot(std::chrono::steady_clock::now());
    const auto* c = FindApp(snap, id);
    if (c == nullptr) {
        return std::nullopt;
    }
    return dir == nfm::ranking::TrafficDirection::Upload ? c->upload_bytes : c->download_bytes;
}

std::optional<std::wstring> ExePath() {
    std::vector<wchar_t> buf(32'768U);
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    return (n > 0U && n < buf.size()) ? std::optional{std::wstring{buf.data(), n}} : std::nullopt;
}

bool RunChildProcess(HANDLE token, std::wstring_view arg) {
    const auto exe = ExePath();
    if (!exe) {
        return false;
    }
    std::wstring cmd = L"\"" + *exe + L"\" " + std::wstring{arg};
    STARTUPINFOW si{.cb = sizeof(si)};
    PROCESS_INFORMATION pi{};
    const BOOL ok = token != nullptr
                        ? CreateProcessAsUserW(token, nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                               CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)
                        : CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                                         CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (ok == FALSE) {
        return false;
    }
    const Win32Handle ph{pi.hProcess};
    const Win32Handle th{pi.hThread};
    if (WaitForSingleObject(ph.h, 15'000U) != WAIT_OBJECT_0) {
        static_cast<void>(TerminateProcess(ph.h, ERROR_TIMEOUT));
        static_cast<void>(WaitForSingleObject(ph.h, 5'000U));
        return false;
    }
    DWORD ec = 1U;
    return GetExitCodeProcess(ph.h, &ec) != FALSE && ec == 0U;
}

bool RunDeElevatedAccessDenied() {
    SAFER_LEVEL_HANDLE raw_lvl{};
    HANDLE raw_tok{};
    HANDLE raw_mem{};
    if (SaferCreateLevel(SAFER_SCOPEID_USER, SAFER_LEVELID_NORMALUSER, SAFER_LEVEL_OPEN, &raw_lvl,
                         nullptr) == FALSE) {
        return false;
    }
    const SaferHandle lvl{raw_lvl};
    if (SaferComputeTokenFromLevel(lvl.h, nullptr, &raw_tok, 0U, nullptr) == FALSE) {
        return false;
    }
    const Win32Handle tok{raw_tok};
    DWORD restr = 0U;
    DWORD rlen = 0U;
    alignas(DWORD) std::array<std::byte, SECURITY_MAX_SID_SIZE> sid{};
    auto sid_sz = static_cast<DWORD>(sid.size());
    BOOL is_admin = TRUE;
    if (GetTokenInformation(tok.h, TokenHasRestrictions, &restr, sizeof(restr), &rlen) == FALSE ||
        CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid.data(), &sid_sz) == FALSE ||
        DuplicateTokenEx(tok.h, TOKEN_QUERY, nullptr, SecurityIdentification, TokenImpersonation,
                         &raw_mem) == FALSE) {
        return false;
    }
    const Win32Handle mem{raw_mem};
    if (CheckTokenMembership(mem.h, sid.data(), &is_admin) == FALSE || restr == 0U ||
        is_admin != FALSE) {
        return false;
    }
    return RunChildProcess(tok.h, L"--expect-access-denied");
}

bool SessionGone() noexcept {
    constexpr std::size_t kNameBytes = sizeof(L"NetworkFlowMonitor.SystemTrace");
    alignas(EVENT_TRACE_PROPERTIES)
        std::array<std::byte, sizeof(EVENT_TRACE_PROPERTIES) + kNameBytes>
            buf{};
    auto* p = reinterpret_cast<EVENT_TRACE_PROPERTIES*>(buf.data());
    p->Wnode.BufferSize = static_cast<ULONG>(buf.size());
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    std::memcpy(buf.data() + p->LoggerNameOffset, nfm::collector::WindowsEtwSessionName(),
                kNameBytes);
    return ControlTraceW(0U, nfm::collector::WindowsEtwSessionName(), p,
                         EVENT_TRACE_CONTROL_QUERY) == ERROR_WMI_INSTANCE_NOT_FOUND;
}

int RunIntegration() {
    TestContext ctx;
    const WinsockRuntime wsa;
    ctx.Check(wsa.ok, "Winsock starts");
    const auto app_id = CurrentAppId();
    ctx.Check(app_id.has_value(), "current app ID resolves");
    if (!wsa.ok || !app_id) {
        return ctx.failures();
    }

    nfm::collector::WindowsEtwApi api;
    nfm::collector::WindowsEtwSession sess{api};
    const auto st = sess.Start();
    ctx.Check(st.ok(), "ETW system logger starts");
    if (!st.ok()) {
        return ctx.failures();
    }

    ctx.Check(sess.FlushAndQuery().ok(), "initial flush/query");
    ctx.Check(WaitUntil([&] { return sess.health().system_process_rundown_confirmed; }),
              "DCStart confirms PID 4");

    using Dir = nfm::ranking::TrafficDirection;
    const auto base_u = AppBytes(sess, *app_id, Dir::Upload).value_or(0U);
    const auto base_d = AppBytes(sess, *app_id, Dir::Download).value_or(0U);
    const auto mat = RunTrafficMatrix(2U);
    ctx.Check(mat.has_value(), "TCP/UDP IPv4/IPv6 loopback matrix");
    if (mat) {
        ctx.Check(sess.FlushAndQuery().ok(), "matrix flush/query");
        ctx.Check(
            WaitUntil([&] {
                return AppBytes(sess, *app_id, Dir::Upload).value_or(0U) >= base_u + mat->total() &&
                       AppBytes(sess, *app_id, Dir::Download).value_or(0U) >= base_d + mat->total();
            }),
            "matrix bytes attributed");
        const auto h = sess.health();
        ctx.Check(h.tcp_bytes >= mat->tcp * 2U && h.udp_bytes >= mat->udp * 2U &&
                      h.ipv4_bytes >= mat->ipv4 * 2U && h.ipv6_bytes >= mat->ipv6 * 2U,
                  "TCP/UDP/IPv4/IPv6 bytes observed");
    }

    const auto pre_child = sess.MakeSnapshot(std::chrono::steady_clock::now());
    const auto pre_ends = sess.health().process_end_events;
    ctx.Check(RunChildProcess(nullptr, L"--child"), "short-lived child traffic");
    ctx.Check(sess.FlushAndQuery().ok(), "child flush/query");
    constexpr std::uint64_t kChildBytes = kPayloadSize * 4U * 2U;
    ctx.Check(WaitUntil([&] {
                  return sess.health().process_end_events > pre_ends &&
                         HasAppDelta(
                             {pre_child, sess.MakeSnapshot(std::chrono::steady_clock::now())},
                             kChildBytes);
              }),
              "child delta retained");

    const auto pre_u = AppBytes(sess, *app_id, Dir::Upload).value_or(0U);
    const auto pre_d = AppBytes(sess, *app_id, Dir::Download).value_or(0U);
    const auto loss_sum = [](const nfm::collector::CollectorHealth& h) {
        return h.events_lost + h.log_buffers_lost + h.realtime_buffers_lost;
    };
    const auto pre_loss = loss_sum(sess.health());
    const auto burst = RunTcpLoopback(IpFamily::V4, 128U);
    ctx.Check(burst.ok && sess.FlushAndQuery().ok(), "burst completes");
    if (burst.ok) {
        ctx.Check(WaitUntil([&] {
                      return (AppBytes(sess, *app_id, Dir::Upload).value_or(0U) >=
                                  pre_u + burst.bytes_each_dir &&
                              AppBytes(sess, *app_id, Dir::Download).value_or(0U) >=
                                  pre_d + burst.bytes_each_dir) ||
                             loss_sum(sess.health()) > pre_loss;
                  }),
                  "burst complete or loss visible");
        const auto h = sess.health();
        if (loss_sum(h) > pre_loss) {
            ctx.Check(h.state == nfm::collector::CollectorState::Degraded,
                      "loss degrades collector health");
        }
    }

    const auto sc = sess.observed_schemas();
    constexpr std::uint32_t kV2 = 1U << 2U;
    constexpr std::uint32_t kNetOps = (1U << 10U) | (1U << 11U) | (1U << 26U) | (1U << 27U);
    constexpr std::uint32_t kProcOps = (1U << 1U) | (1U << 2U) | (1U << 3U);
    ctx.Check((sc.tcp.version_mask & kV2) != 0U &&
                  (sc.tcp.version2_opcode_mask & kNetOps) == kNetOps &&
                  (sc.udp.version_mask & kV2) != 0U &&
                  (sc.udp.version2_opcode_mask & kNetOps) == kNetOps &&
                  ((sc.process.version2_opcode_mask & kProcOps) == kProcOps ||
                   (sc.process.version3_opcode_mask & kProcOps) == kProcOps ||
                   (sc.process.version4_opcode_mask & kProcOps) == kProcOps),
              "live TCP/UDP/Process schemas observed");

    ctx.Check(sess.Stop().ok() && SessionGone(), "session stops cleanly");
    ctx.Check(RunDeElevatedAccessDenied(), "de-elevated child gets AccessDenied");
    return ctx.failures();
}

} // namespace

int main(int argc, char** argv) {
    static_cast<void>(
        SetErrorMode(GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX));
    if (argc == 2 && std::string_view{argv[1]} == "--child") {
        const WinsockRuntime wsa;
        if (!wsa.ok) {
            return wsa.err;
        }
        const auto r = RunTcpLoopback(IpFamily::V4, 4U);
        return r.ok ? 0 : r.err;
    }
    if (argc == 2 && std::string_view{argv[1]} == "--expect-access-denied") {
        nfm::collector::WindowsEtwApi api;
        nfm::collector::WindowsEtwSession sess{api};
        const auto st = sess.Start();
        if (st.error == nfm::collector::WindowsEtwSessionError::AccessDenied &&
            (st.win32_error == ERROR_ACCESS_DENIED || st.win32_error == ERROR_PRIVILEGE_NOT_HELD)) {
            return 0;
        }
        if (st.ok()) {
            static_cast<void>(sess.Stop());
        }
        return 1;
    }
    return RunIntegration();
}
