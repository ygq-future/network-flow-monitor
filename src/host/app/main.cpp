#include "network_flow_monitor/collector/etw_authorization.h"
#include "network_flow_monitor/config/config_paths.h"
#include "network_flow_monitor/host/app/product_host.h"
#include "network_flow_monitor/host/platform/rotating_file_logger.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <objbase.h>
#include <shellapi.h>
#include <string>
#include <string_view>

namespace {

std::filesystem::path& StartupLogDirectory() {
    static std::filesystem::path directory;
    return directory;
}

void WriteStartupLog(nfm::config::LogLevel level, std::string_view message) noexcept {
    try {
        const auto& directory = StartupLogDirectory();
        if (directory.empty()) {
            return;
        }
        nfm::host::platform::RotatingFileLogger logger({.log_directory = directory});
        logger.write(nfm::config::LogLevel::Info, level, message);
    } catch (...) {
    }
}

LONG WINAPI StartupCrashFilter(EXCEPTION_POINTERS* info) noexcept {
    try {
        const auto* record = info != nullptr ? info->ExceptionRecord : nullptr;
        if (record != nullptr) {
            const void* fault_address = record->ExceptionAddress;
            std::array<wchar_t, MAX_PATH> module_path{};
            std::uintptr_t module_base = 0;
            MEMORY_BASIC_INFORMATION region{};
            if (::VirtualQuery(fault_address, &region, sizeof(region)) != 0U) {
                module_base = reinterpret_cast<std::uintptr_t>(region.AllocationBase);
                static_cast<void>(::GetModuleFileNameW(static_cast<HMODULE>(region.AllocationBase),
                                                       module_path.data(),
                                                       static_cast<DWORD>(module_path.size())));
            }
            std::array<char, MAX_PATH * 3> module_utf8{};
            const int module_length =
                ::WideCharToMultiByte(CP_UTF8, 0, module_path.data(), -1, module_utf8.data(),
                                      static_cast<int>(module_utf8.size()) - 1, nullptr, nullptr);
            const char* module = module_length > 0 ? module_utf8.data() : "<unknown>";
            const char* access = "n/a";
            unsigned long long target = 0ULL;
            if (record->NumberParameters >= 2U) {
                access = record->ExceptionInformation[0] == 1U ? "write" : "read";
                target = static_cast<unsigned long long>(record->ExceptionInformation[1]);
            }
            std::array<char, 512> message{};
            static_cast<void>(
                std::snprintf(message.data(), message.size(),
                              "Unhandled exception 0x%08lX at %s+0x%llX (%s address=0x%llX)",
                              static_cast<unsigned long>(record->ExceptionCode), module,
                              static_cast<unsigned long long>(
                                  reinterpret_cast<std::uintptr_t>(fault_address) - module_base),
                              access, target));
            WriteStartupLog(nfm::config::LogLevel::Error, message.data());
        }
    } catch (...) {
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

int WINAPI wWinMain(_In_ HINSTANCE /*hInstance*/, _In_opt_ HINSTANCE /*hPrevInstance*/,
                    _In_ LPWSTR lpCmdLine, _In_ int /*nShowCmd*/) {
    bool authorize_only = false;
    bool elevated_session = false;
    int argc = 0;
    LPWSTR* argv = ::CommandLineToArgvW(lpCmdLine, &argc);
    if (argv != nullptr) {
        for (int i = 0; i < argc; ++i) {
            const std::wstring_view arg{argv[i]};
            if (arg == L"--authorize-etw") {
                authorize_only = true;
            } else if (arg == L"--elevated-session") {
                elevated_session = true;
            }
        }
        ::LocalFree(static_cast<HLOCAL>(argv));
    }

    if (authorize_only) {
        return static_cast<int>(nfm::collector::AuthorizeCollectorForCurrentUser());
    }

    try {
        StartupLogDirectory() = nfm::config::PortableLogDirectory(
            nfm::host::platform::StartupRegistration::current_executable_path());
    } catch (...) {
    }
    static_cast<void>(::SetUnhandledExceptionFilter(&StartupCrashFilter));
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    if (FAILED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        WriteStartupLog(nfm::config::LogLevel::Error,
                        "Host startup aborted: CoInitializeEx failed");
        return 1;
    }

    HANDLE single_instance_mutex = nullptr;
    for (int attempt = 0; attempt < (elevated_session ? 20 : 1); ++attempt) {
        single_instance_mutex =
            ::CreateMutexW(nullptr, FALSE, L"Local\\NetworkFlowMonitor_SingleInstance_Mutex");
        if (single_instance_mutex != nullptr && ::GetLastError() == ERROR_ALREADY_EXISTS) {
            if (elevated_session && attempt + 1 < 20) {
                ::CloseHandle(single_instance_mutex);
                single_instance_mutex = nullptr;
                ::Sleep(100U);
                continue;
            }
            HWND existing_hwnd = ::FindWindowW(L"NetworkFlowMonitor_HostWindow", nullptr);
            if (existing_hwnd != nullptr) {
                DWORD owner_pid = 0;
                static_cast<void>(::GetWindowThreadProcessId(existing_hwnd, &owner_pid));
                WriteStartupLog(nfm::config::LogLevel::Info,
                                "Host startup skipped: another instance owns the single-instance "
                                "mutex; activated its window (pid=" +
                                    std::to_string(owner_pid) + ")");
                ::ShowWindow(existing_hwnd, SW_RESTORE);
                ::SetForegroundWindow(existing_hwnd);
            } else {
                WriteStartupLog(nfm::config::LogLevel::Error,
                                "Host startup aborted: single-instance mutex held with no window");
            }
            ::CloseHandle(single_instance_mutex);
            ::CoUninitialize();
            return 0;
        }
        break;
    }

    WriteStartupLog(nfm::config::LogLevel::Info,
                    "Host process starting (pid=" + std::to_string(::GetCurrentProcessId()) + ")");

    int exit_code = 0;
    {
        nfm::host::app::ProductHost host;
        if (host.initialize()) {
            exit_code = host.run();
        } else {
            exit_code = 1;
        }
    }

    if (single_instance_mutex != nullptr) {
        ::CloseHandle(single_instance_mutex);
    }
    ::CoUninitialize();
    return exit_code;
}
