#include "network_flow_monitor/process/identity_resolver.h"
#include "network_flow_monitor/process/process_tracker.h"
#include "network_flow_monitor/process/windows_process_probe.h"

#include <windows.h>

#include "support/test_context.h"
#include <aclapi.h>
#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nfm::process {
struct ProcessTrackerTestAccess {
    static void SetNextGeneration(ProcessTracker& t, std::uint64_t g) noexcept {
        t.next_generation_ = g;
    }
    static void SetUnmatchedNetworkEvents(ProcessTracker& t, std::uint64_t v) noexcept {
        t.diagnostics_.unmatched_network_events = v;
    }
    [[nodiscard]] static std::size_t RetiredSize(const ProcessTracker& t) noexcept {
        return t.retired_.size();
    }
};
} // namespace nfm::process

namespace {

using namespace std::chrono_literals;
using nfm::process::CanonicalizeExecutablePathOrName;
using nfm::process::FileTimeToTraceTimePoint;
using nfm::process::IdentityKind;
using nfm::process::IdentityResolutionError;
using nfm::process::NormalizeWindowsImagePath;
using nfm::process::ProbeWindowsProcess;
using nfm::process::ProcessEndObservation;
using nfm::process::ProcessInstanceId;
using nfm::process::ProcessLookupResult;
using nfm::process::ProcessProbeError;
using nfm::process::ProcessProbeRequest;
using nfm::process::ProcessStartKind;
using nfm::process::ProcessStartObservation;
using nfm::process::ProcessTracker;
using nfm::process::ProcessTrackerError;
using nfm::process::ProcessTrackerTestAccess;
using nfm::process::ResolveApplicationIdentity;
using nfm::process::TraceDuration;
using nfm::process::TraceTimePoint;
using nfm::test::TestContext;

TraceTimePoint At(std::chrono::milliseconds off) {
    return TraceTimePoint{std::chrono::duration_cast<TraceDuration>(off)};
}

void CheckIdentityResolver(TestContext& ctx) {
    const ProcessInstanceId id{100U, 7U};
    const auto pkg = ResolveApplicationIdentity(id, {.application_user_model_id = "Family!App",
                                                     .package_family_name = "Family",
                                                     .image_path = R"(C:\App\app.exe)",
                                                     .image_name_hint = "app.exe"});
    ctx.Check(pkg.ok() && pkg.identity.kind == IdentityKind::PackageApplication &&
                  pkg.identity.id == "package-app:Family!App" &&
                  pkg.identity.metadata.display_name == "app.exe" &&
                  pkg.identity.metadata.icon_key == R"(C:\App\app.exe)",
              "AUMID priority");

    const auto fam = ResolveApplicationIdentity(id, {.package_family_name = "Family"});
    ctx.Check(fam.ok() && fam.identity.kind == IdentityKind::PackageFamily &&
                  fam.identity.id == "package-family:Family",
              "package family priority");

    const auto exe = ResolveApplicationIdentity(id, {.image_path = "C:/App/app.exe"});
    ctx.Check(exe.ok() && exe.identity.kind == IdentityKind::Executable &&
                  exe.identity.id == R"(executable:C:\App\app.exe)" &&
                  exe.identity.metadata.display_name == "app.exe",
              "executable priority");

    const auto idle = ResolveApplicationIdentity({0U, 1U}, {});
    const auto kern = ResolveApplicationIdentity({4U, 2U}, {.image_name_hint = "System"});
    const auto unv = ResolveApplicationIdentity({4U, 3U}, {});
    const auto u1 = ResolveApplicationIdentity({42U, 8U}, {});
    const auto u2 = ResolveApplicationIdentity({42U, 9U}, {});
    ctx.Check(idle.identity.kind == IdentityKind::System && idle.identity.id == "system:idle" &&
                  kern.identity.kind == IdentityKind::System &&
                  kern.identity.id == "system:kernel" &&
                  unv.identity.kind == IdentityKind::Unresolved &&
                  u1.identity.id == "unresolved:42:8" && u1.identity.id != u2.identity.id,
              "system and unresolved identities");

    const ProcessInstanceId p1{1U, 1U};
    const ProcessInstanceId p2{2U, 2U};
    ctx.Check(
        ResolveApplicationIdentity(p1, {.image_path = R"(C:\One\same.exe)"}).identity.id !=
                ResolveApplicationIdentity(p2, {.image_path = R"(D:\Two\same.exe)"}).identity.id &&
            ResolveApplicationIdentity(p1, {.image_path = R"(C:\One\same.exe)"}).identity.id ==
                ResolveApplicationIdentity(p2, {.image_path = R"(C:\One\same.exe)"}).identity.id &&
            ResolveApplicationIdentity(p1, {.image_path = R"(C:\One\same.exe)"}).identity.id !=
                ResolveApplicationIdentity(p2, {.image_path = R"(c:\one\same.exe)"}).identity.id &&
            ResolveApplicationIdentity(p1, {.application_user_model_id = "Family!First"})
                    .identity.id !=
                ResolveApplicationIdentity(p2, {.application_user_model_id = "Family!Second"})
                    .identity.id,
        "path and AUMID separation");

    const std::string nul_path{"C:\\App\0evil.exe", 15U};
    ctx.Check(
        NormalizeWindowsImagePath(R"(\\?\C:\App\app.exe)") == R"(C:\App\app.exe)" &&
            NormalizeWindowsImagePath(R"(\\?\UNC\server\share\app.exe)") ==
                R"(\\server\share\app.exe)" &&
            NormalizeWindowsImagePath(R"(C:\App\)") == R"(C:\App)" &&
            NormalizeWindowsImagePath(R"(C:\)") == R"(C:\)" &&
            !NormalizeWindowsImagePath(R"(relative\app.exe)") && !NormalizeWindowsImagePath("") &&
            !NormalizeWindowsImagePath(nul_path) &&
            ResolveApplicationIdentity({8U, 8U}, {.image_path = R"(relative\app.exe)"}).error ==
                IdentityResolutionError::InvalidImagePath,
        "path normalization");

    ctx.Check(CanonicalizeExecutablePathOrName(
                  R"(D:\Users\sheepyu\.bun\bin\omp.exe.1795051255894.91312.0.bak)") ==
                      R"(D:\Users\sheepyu\.bun\bin\omp.exe)" &&
                  CanonicalizeExecutablePathOrName(R"(C:\Apps\tool.EXE.BAK)") ==
                      R"(C:\Apps\tool.EXE)" &&
                  CanonicalizeExecutablePathOrName(R"(C:\Backup.bak\app.exe)") ==
                      R"(C:\Backup.bak\app.exe)" &&
                  CanonicalizeExecutablePathOrName(R"(C:\Apps\app.exe.config)") ==
                      R"(C:\Apps\app.exe.config)" &&
                  CanonicalizeExecutablePathOrName(R"(C:\Apps\.exe.bak)") == R"(C:\Apps\.exe.bak)",
              "backup canonicalization");

    const auto live =
        ResolveApplicationIdentity({11U, 1U}, {.image_path = R"(D:\Users\sheepyu\.bun\bin\omp.exe)",
                                               .image_name_hint = "omp.exe"});
    const auto bak = ResolveApplicationIdentity(
        {12U, 2U}, {.image_path = R"(D:\Users\sheepyu\.bun\bin\omp.exe.1795051255894.91312.0.bak)",
                    .image_name_hint = "omp.exe.1795051255894.91312.0.bak"});
    const auto stem =
        ResolveApplicationIdentity({12U, 2U}, {.image_path = R"(D:\Users\sheepyu\.bun\bin\omp.bak)",
                                               .image_name_hint = "omp.exe"});
    ctx.Check(live.ok() && bak.ok() && live.identity.id == bak.identity.id &&
                  live.identity.id == R"(executable:D:\Users\sheepyu\.bun\bin\omp.exe)" &&
                  bak.identity.metadata.display_name == "omp.exe" &&
                  bak.identity.metadata.icon_key == R"(D:\Users\sheepyu\.bun\bin\omp.exe)" &&
                  stem.identity.id == live.identity.id,
              ".bak shares canonical executable identity");
}

ProcessStartObservation MkStart(std::uint32_t pid, std::chrono::milliseconds t,
                                std::optional<std::uint64_t> key = std::nullopt,
                                std::string hint = {}) {
    return {pid, At(t), key, std::move(hint), ProcessStartKind::Started};
}
ProcessEndObservation MkEnd(std::uint32_t pid, std::chrono::milliseconds t,
                            std::optional<std::uint64_t> key = std::nullopt) {
    return {pid, At(t), key};
}
bool HasId(const ProcessLookupResult& r, std::string_view expected) {
    return r.process && r.process->application.id == expected;
}

bool HasInstance(const ProcessLookupResult& r, ProcessInstanceId expected) {
    return r.process && r.process->instance == expected;
}

void CheckProcessTracker(TestContext& ctx) {
    // Basic lifecycle
    {
        ProcessTracker tr;
        const auto st = tr.ObserveStart(MkStart(100U, 0ms, 1000U, "app.exe"));
        ctx.Check(st.accepted() && st.instance == ProcessInstanceId{100U, 1U} && st.probe_request &&
                      HasId(tr.ResolveAt(100U, At(0ms)), "unresolved:100:1") &&
                      tr.ApplyProbeData(st.instance, {.image_path = R"(C:\Apps\app.exe)"}) ==
                          ProcessTrackerError::None &&
                      HasId(tr.ResolveAt(100U, At(5ms)), R"(executable:C:\Apps\app.exe)") &&
                      tr.ObserveEnd(MkEnd(100U, 10ms, 1000U)) == ProcessTrackerError::None &&
                      tr.ResolveAt(100U, At(9ms)).found() && !tr.ResolveAt(100U, At(10ms)).found(),
                  "basic lifecycle");
    }
    // Duplicate start & stale end
    {
        ProcessTracker tr;
        const auto f = tr.ObserveStart(MkStart(200U, 0ms, 2000U));
        const auto d = tr.ObserveStart(MkStart(200U, 1ms, 2000U, "dup.exe"));
        const auto res = tr.ResolveAt(200U, At(1ms));
        ctx.Check(d.accepted() && d.instance == f.instance && !d.probe_request && res.process &&
                      res.process->application.metadata.display_name == "dup.exe" &&
                      tr.ObserveEnd(MkEnd(200U, 2ms, 9999U)) == ProcessTrackerError::StaleEnd &&
                      tr.ResolveAt(200U, At(3ms)).found() &&
                      tr.diagnostics().stale_end_events == 1U &&
                      tr.ObserveStart(MkStart(200U, -1ms, 2000U)).error ==
                          ProcessTrackerError::NonIncreasingStartTime &&
                      HasInstance(tr.ResolveAt(200U, At(3ms)), f.instance),
                  "duplicate start and stale end");
    }
    // Implicit & explicit PID reuse
    {
        ProcessTracker tr;
        const auto old_p = tr.ObserveStart(MkStart(300U, 0ms, 3000U, "old.exe"));
        ctx.Check(tr.ApplyProbeData(old_p.instance, {.image_path = R"(C:\Old\same.exe)"}) ==
                      ProcessTrackerError::None,
                  "old probe");
        const auto new_p = tr.ObserveStart(MkStart(300U, 10ms, 3001U, "new.exe"));
        ctx.Check(new_p.accepted() && new_p.instance.generation == 2U &&
                      tr.diagnostics().implicit_pid_reuses == 1U &&
                      HasInstance(tr.ResolveAt(300U, At(9ms)), old_p.instance) &&
                      HasInstance(tr.ResolveAt(300U, At(10ms)), new_p.instance) &&
                      tr.ApplyProbeData(old_p.instance, {.image_path = R"(C:\Old\late.exe)"}) ==
                          ProcessTrackerError::None &&
                      HasId(tr.ResolveAt(300U, At(9ms)), R"(executable:C:\Old\late.exe)") &&
                      HasId(tr.ResolveAt(300U, At(10ms)), "unresolved:300:2") &&
                      tr.ObserveStart(MkStart(300U, 20ms)).instance.generation == 3U,
                  "implicit PID reuse");
    }
    {
        ProcessTracker tr;
        const auto old_p = tr.ObserveStart(MkStart(350U, 0ms, 3500U));
        ctx.Check(tr.ObserveEnd(MkEnd(350U, 10ms, 3500U)) == ProcessTrackerError::None, "end old");
        const auto new_p = tr.ObserveStart(MkStart(350U, 20ms, 3501U));
        ctx.Check(new_p.accepted() && new_p.instance.generation == 2U &&
                      HasInstance(tr.ResolveAt(350U, At(9ms)), old_p.instance) &&
                      !tr.ResolveAt(350U, At(10ms)).found() &&
                      HasInstance(tr.ResolveAt(350U, At(20ms)), new_p.instance) &&
                      tr.diagnostics().implicit_pid_reuses == 0U,
                  "explicit PID reuse");
    }
    // Retired expiry, system probe suppression, invalid probe
    {
        ProcessTracker tr;
        const auto s = tr.ObserveStart(MkStart(400U, 0ms, 4000U));
        ctx.Check(tr.ObserveEnd(MkEnd(400U, 1ms, 4000U)) == ProcessTrackerError::None &&
                      tr.AdvanceWatermark(At(30'000ms)) == ProcessTrackerError::None &&
                      tr.ResolveAt(400U, At(0ms)).found() &&
                      tr.AdvanceWatermark(At(30'001ms)) == ProcessTrackerError::None &&
                      !tr.ResolveAt(400U, At(0ms)).found() &&
                      tr.diagnostics().expired_retired_processes == 1U &&
                      tr.ApplyProbeData(s.instance, {.image_path = R"(C:\Late\app.exe)"}) ==
                          ProcessTrackerError::StaleProbeResult &&
                      tr.diagnostics().stale_probe_results == 1U &&
                      tr.AdvanceWatermark(At(30'000ms)) ==
                          ProcessTrackerError::WatermarkMovedBackward,
                  "retired expiry and stale probe");
    }
    {
        ProcessTracker tr;
        const auto idle = tr.ObserveStart(MkStart(0U, 0ms));
        const auto kern = tr.ObserveStart(MkStart(4U, 0ms, 4U, "System"));
        const auto ord = tr.ObserveStart(MkStart(500U, 0ms));
        ctx.Check(idle.accepted() && !idle.probe_request &&
                      HasId(tr.ResolveAt(0U, At(0ms)), "system:idle") && kern.accepted() &&
                      !kern.probe_request && HasId(tr.ResolveAt(4U, At(0ms)), "system:kernel") &&
                      tr.ApplyProbeData(ord.instance, {.image_path = R"(relative\app.exe)"}) ==
                          ProcessTrackerError::InvalidProbeData &&
                      HasId(tr.ResolveAt(500U, At(1ms)), "unresolved:500:3"),
                  "system probe suppression and invalid probe");
    }
    // Capacity, generation exhaustion, saturation
    {
        ProcessTracker tr;
        constexpr std::uint32_t kBase = 10'000U;
        bool ok = true;
        for (std::size_t i = 0U; i <= nfm::process::kMaximumRetiredProcesses; ++i) {
            const auto t = std::chrono::milliseconds{static_cast<std::int64_t>(i)};
            const auto pid = kBase + static_cast<std::uint32_t>(i);
            ok = ok && tr.ObserveStart(MkStart(pid, t)).accepted() &&
                 tr.ObserveEnd(MkEnd(pid, t + 1ms)) == ProcessTrackerError::None;
        }
        ctx.Check(ok &&
                      ProcessTrackerTestAccess::RetiredSize(tr) ==
                          nfm::process::kMaximumRetiredProcesses &&
                      tr.diagnostics().capacity_evictions == 1U &&
                      !tr.ResolveAt(kBase, At(0ms)).found(),
                  "retired capacity eviction");

        ProcessTracker exh;
        ProcessTrackerTestAccess::SetNextGeneration(exh, std::numeric_limits<std::uint64_t>::max());
        const auto last = exh.ObserveStart(MkStart(600U, 0ms));
        ctx.Check(last.accepted() &&
                      last.instance.generation == std::numeric_limits<std::uint64_t>::max() &&
                      exh.ObserveStart(MkStart(601U, 1ms)).error ==
                          ProcessTrackerError::GenerationExhausted,
                  "generation exhaustion");

        ProcessTracker sat;
        ProcessTrackerTestAccess::SetUnmatchedNetworkEvents(
            sat, std::numeric_limits<std::uint64_t>::max());
        ctx.Check(!sat.ResolveAt(999U, At(0ms)).found() &&
                      sat.diagnostics().unmatched_network_events ==
                          std::numeric_limits<std::uint64_t>::max(),
                  "diagnostic counter saturation");
    }
}

struct ScopedHandle {
    HANDLE h{nullptr};
    explicit ScopedHandle(HANDLE handle = nullptr) noexcept : h(handle) {}
    ~ScopedHandle() {
        if (h != nullptr && h != INVALID_HANDLE_VALUE) {
            static_cast<void>(CloseHandle(h));
        }
    }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    ScopedHandle(ScopedHandle&&) = delete;
    ScopedHandle& operator=(ScopedHandle&&) = delete;
};

struct ScopedDisabledDebugPriv {
    HANDLE tok{nullptr};
    TOKEN_PRIVILEGES prev{};
    bool ready{false};
    ScopedDisabledDebugPriv() noexcept {
        LUID luid{};
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok) ==
                FALSE ||
            LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &luid) == FALSE) {
            return;
        }
        TOKEN_PRIVILEGES req{.PrivilegeCount = 1U, .Privileges = {{luid, 0U}}};
        DWORD sz = sizeof(prev);
        ready = (AdjustTokenPrivileges(tok, FALSE, &req, sizeof(prev), &prev, &sz) != FALSE);
    }
    ~ScopedDisabledDebugPriv() {
        if (ready && prev.PrivilegeCount != 0U) {
            static_cast<void>(AdjustTokenPrivileges(tok, FALSE, &prev, 0U, nullptr, nullptr));
        }
        if (tok != nullptr) {
            static_cast<void>(CloseHandle(tok));
        }
    }
    ScopedDisabledDebugPriv(const ScopedDisabledDebugPriv&) = delete;
    ScopedDisabledDebugPriv& operator=(const ScopedDisabledDebugPriv&) = delete;
    ScopedDisabledDebugPriv(ScopedDisabledDebugPriv&&) = delete;
    ScopedDisabledDebugPriv& operator=(ScopedDisabledDebugPriv&&) = delete;
};

std::optional<TraceTimePoint> NowTraceTime() {
    FILETIME ft{};
    GetSystemTimePreciseAsFileTime(&ft);
    return FileTimeToTraceTimePoint(ft);
}

std::optional<std::wstring> ProbeChildCommand() {
    std::vector<wchar_t> path(32'768U);
    const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (n == 0U || n >= path.size()) {
        return std::nullopt;
    }
    return L"\"" + std::wstring{path.data(), n} + L"\" --probe-child";
}

void CheckWindowsProbe(TestContext& ctx) {
    const auto now = NowTraceTime();
    ctx.Check(now.has_value(), "FILETIME converts");
    if (now) {
        const ProcessProbeRequest req{{static_cast<std::uint32_t>(GetCurrentProcessId()), 1U},
                                      *now,
                                      ProcessStartKind::Started};
        const auto res = ProbeWindowsProcess(req);
        ctx.Check(res.ok() && res.creation_time && res.data.image_path, "current probe ok");
        if (res.ok() && res.creation_time && res.data.image_path) {
            const auto id = ResolveApplicationIdentity(req.instance, res.data);
            ctx.Check(*res.creation_time <= req.observed_at && id.ok() &&
                          (id.identity.kind == IdentityKind::Executable ||
                           id.identity.kind == IdentityKind::PackageApplication ||
                           id.identity.kind == IdentityKind::PackageFamily),
                      "current identity resolves");
            ProcessTracker tr;
            const auto st = tr.ObserveStart(
                {req.instance.pid, req.observed_at, 1U, "probe.exe", ProcessStartKind::Started});
            ctx.Check(st.accepted() &&
                          tr.ApplyProbeData(st.instance, res.data) == ProcessTrackerError::None &&
                          HasId(tr.ResolveAt(req.instance.pid, req.observed_at), id.identity.id),
                      "probe handoff to tracker");
            auto imp = req;
            imp.observed_at = *res.creation_time - TraceDuration{1};
            ctx.Check(ProbeWindowsProcess(imp).error == ProcessProbeError::PidReusedBeforeProbe,
                      "Start PID reuse rejected");
            imp.kind = ProcessStartKind::Rundown;
            ctx.Check(ProbeWindowsProcess(imp).error == ProcessProbeError::PidReusedBeforeProbe,
                      "Rundown PID reuse rejected");
        }
        ctx.Check(ProbeWindowsProcess({{0U, 0U}, *now, ProcessStartKind::Started}).error ==
                      ProcessProbeError::InvalidRequest,
                  "invalid request rejected");
    }

    constexpr std::uint64_t kUnixFt = 116'444'736'000'000'000ULL;
    const auto ep = FileTimeToTraceTimePoint(
        {static_cast<DWORD>(kUnixFt & 0xFFFF'FFFFULL), static_cast<DWORD>(kUnixFt >> 32U)});
    ctx.Check(ep && ep->time_since_epoch() == TraceDuration::zero(), "Unix epoch exact");

    if (auto cmd = ProbeChildCommand()) {
        // Exited child
        {
            std::wstring mut = *cmd;
            const auto obs = NowTraceTime();
            STARTUPINFOW si{.cb = sizeof(si)};
            PROCESS_INFORMATION pi{};
            if (obs && CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE,
                                      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != FALSE) {
                const ScopedHandle ph{pi.hProcess};
                const ScopedHandle th{pi.hThread};
                ctx.Check(WaitForSingleObject(pi.hProcess, 10'000U) == WAIT_OBJECT_0,
                          "child exited");
                const auto ex =
                    ProbeWindowsProcess({{static_cast<std::uint32_t>(pi.dwProcessId), 2U},
                                         *obs,
                                         ProcessStartKind::Started});
                ctx.Check(!ex.ok() && (ex.error == ProcessProbeError::ProcessUnavailable ||
                                       ex.error == ProcessProbeError::AccessDenied ||
                                       ex.error == ProcessProbeError::PidReusedBeforeProbe),
                          "exited child rejected");
            } else {
                ctx.Check(false, "spawn exited child");
            }
        }
        // Access-denied suspended child
        {
            std::wstring mut = *cmd;
            STARTUPINFOW si{.cb = sizeof(si)};
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(nullptr, mut.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si,
                               &pi) != FALSE) {
                const ScopedHandle ph{pi.hProcess};
                const ScopedHandle th{pi.hThread};
                ACL dacl{};
                const bool acl_ok = InitializeAcl(&dacl, sizeof(dacl), ACL_REVISION) != FALSE;
                const DWORD sr = acl_ok ? SetSecurityInfo(pi.hProcess, SE_KERNEL_OBJECT,
                                                          DACL_SECURITY_INFORMATION |
                                                              PROTECTED_DACL_SECURITY_INFORMATION,
                                                          nullptr, nullptr, &dacl, nullptr)
                                        : ERROR_INVALID_ACL;
                const auto obs = NowTraceTime();
                const ScopedDisabledDebugPriv dbg;
                ctx.Check(acl_ok && sr == ERROR_SUCCESS && obs && dbg.ready, "setup access denied");
                if (sr == ERROR_SUCCESS && obs && dbg.ready) {
                    const auto den =
                        ProbeWindowsProcess({{static_cast<std::uint32_t>(pi.dwProcessId), 3U},
                                             *obs,
                                             ProcessStartKind::Started});
                    ctx.Check(den.error == ProcessProbeError::AccessDenied &&
                                  den.stage == nfm::process::ProcessProbeStage::OpenProcess,
                              "empty DACL yields AccessDenied");
                }
                ctx.Check(TerminateProcess(pi.hProcess, 0U) != FALSE &&
                              WaitForSingleObject(pi.hProcess, 10'000U) == WAIT_OBJECT_0,
                          "reaped suspended child");
            } else {
                ctx.Check(false, "spawn suspended child");
            }
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view{argv[1]} == "--probe-child") {
        return 0;
    }
    TestContext ctx;
    CheckIdentityResolver(ctx);
    CheckProcessTracker(ctx);
    CheckWindowsProbe(ctx);
    return ctx.failures() == 0 ? 0 : 1;
}
