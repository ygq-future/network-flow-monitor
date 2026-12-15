#include "network_flow_monitor/host/platform/app_updater.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <memory>
#include <utility>
#include <vector>
#include <winhttp.h>
#include <yyjson.h>

namespace nfm::host::platform {
namespace {

constexpr DWORD kHttpConnectTimeoutMs = 8'000;
constexpr DWORD kHttpSendReceiveTimeoutMs = 30'000;
constexpr std::uint64_t kMaxReleaseArchiveSizeBytes = 256ULL * 1024ULL * 1024ULL;

bool SetErr(std::string* out, std::string msg) {
    if (out != nullptr) {
        *out = std::move(msg);
    }
    return false;
}

std::wstring TrimWide(std::wstring_view text) {
    constexpr std::wstring_view kWs = L" \t\r\n";
    const auto a = text.find_first_not_of(kWs);
    return (a == std::wstring_view::npos)
               ? std::wstring{}
               : std::wstring{text.substr(a, text.find_last_not_of(kWs) - a + 1U)};
}

std::string WideToUtf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(n), '\0');
    static_cast<void>(::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                            out.data(), n, nullptr, nullptr));
    return out;
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int n =
        ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    static_cast<void>(::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
                                            out.data(), n));
    return out;
}

struct WinHttpDeleter {
    void operator()(HINTERNET h) const noexcept {
        if (h != nullptr) {
            ::WinHttpCloseHandle(h);
        }
    }
};
using UniqueInternet = std::unique_ptr<void, WinHttpDeleter>;

struct JsonDocDeleter {
    void operator()(yyjson_doc* d) const noexcept {
        yyjson_doc_free(d);
    }
};
using UniqueJsonDoc = std::unique_ptr<yyjson_doc, JsonDocDeleter>;

std::wstring ReadEnvironmentProxy() {
    constexpr std::array<const wchar_t*, 6> kVars{L"HTTPS_PROXY", L"https_proxy", L"HTTP_PROXY",
                                                  L"http_proxy",  L"ALL_PROXY",   L"all_proxy"};
    std::array<wchar_t, 512> buf{};
    for (const wchar_t* name : kVars) {
        const DWORD len =
            ::GetEnvironmentVariableW(name, buf.data(), static_cast<DWORD>(buf.size()));
        if (len > 0U && len < buf.size()) {
            if (auto norm = AppUpdater::normalize_winhttp_proxy_server({buf.data(), len});
                !norm.empty()) {
                return norm;
            }
        }
    }
    return {};
}

std::vector<HttpAccessCandidate> DiscoverRuntimeHttpAccessCandidates() {
    std::wstring reg_server;
    bool reg_enabled = false;
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0,
                        KEY_QUERY_VALUE, &key) == ERROR_SUCCESS &&
        key != nullptr) {
        DWORD enabled = 0U;
        DWORD sz = sizeof(enabled);
        DWORD type = 0U;
        if (::RegQueryValueExW(key, L"ProxyEnable", nullptr, &type,
                               reinterpret_cast<LPBYTE>(&enabled), &sz) == ERROR_SUCCESS &&
            type == REG_DWORD) {
            reg_enabled = (enabled != 0U);
        }
        std::array<wchar_t, 512> buf{};
        DWORD bytes = sizeof(buf) - sizeof(wchar_t);
        type = 0U;
        if (::RegQueryValueExW(key, L"ProxyServer", nullptr, &type,
                               reinterpret_cast<LPBYTE>(buf.data()), &bytes) == ERROR_SUCCESS &&
            (type == REG_SZ || type == REG_EXPAND_SZ)) {
            reg_server = buf.data();
        }
        ::RegCloseKey(key);
    }
    return AppUpdater::build_http_access_candidates({
        .env_proxy = ReadEnvironmentProxy(),
        .registry_proxy = reg_server,
        .registry_proxy_enabled = reg_enabled,
    });
}

std::string DescribeAccessCandidate(const HttpAccessCandidate& c) {
    if (c.mode == HttpAccessMode::AutomaticProxy) {
        return "auto-proxy";
    }
    return c.mode == HttpAccessMode::NamedProxy ? ("proxy=" + WideToUtf8(c.proxy_server))
                                                : "direct";
}

struct ParsedUrl {
    std::wstring host;
    std::wstring path_and_query;
    INTERNET_PORT port{INTERNET_DEFAULT_HTTPS_PORT};
    bool is_https{true};
};

std::optional<ParsedUrl> CrackUrl(std::string_view url_utf8) {
    const std::wstring w = Utf8ToWide(url_utf8);
    if (w.empty()) {
        return std::nullopt;
    }
    URL_COMPONENTS c{};
    c.dwStructSize = sizeof(c);
    c.dwHostNameLength = static_cast<DWORD>(-1);
    c.dwUrlPathLength = static_cast<DWORD>(-1);
    c.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (::WinHttpCrackUrl(w.c_str(), static_cast<DWORD>(w.size()), 0, &c) == FALSE ||
        c.lpszHostName == nullptr || c.dwHostNameLength == 0U) {
        return std::nullopt;
    }
    ParsedUrl out{.host = {c.lpszHostName, c.dwHostNameLength},
                  .path_and_query = (c.lpszUrlPath != nullptr && c.dwUrlPathLength > 0U)
                                        ? std::wstring{c.lpszUrlPath, c.dwUrlPathLength}
                                        : L"/",
                  .port = c.nPort,
                  .is_https = (c.nScheme == INTERNET_SCHEME_HTTPS)};
    if (c.lpszExtraInfo != nullptr && c.dwExtraInfoLength > 0U) {
        out.path_and_query.append(c.lpszExtraInfo, c.dwExtraInfoLength);
    }
    return out;
}

struct OpenRequestHandles {
    UniqueInternet session;
    UniqueInternet connection;
    UniqueInternet request;
};

bool OpenAndSendRequest(const ParsedUrl& parsed, const HttpAccessCandidate& cand,
                        std::wstring_view extra_headers, OpenRequestHandles& out,
                        std::string* err) {
    DWORD access = WINHTTP_ACCESS_TYPE_NO_PROXY;
    if (cand.mode == HttpAccessMode::AutomaticProxy) {
        access = WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    } else if (cand.mode == HttpAccessMode::NamedProxy) {
        access = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
    }
    const wchar_t* proxy =
        cand.mode == HttpAccessMode::NamedProxy ? cand.proxy_server.c_str() : WINHTTP_NO_PROXY_NAME;
    const wchar_t* bypass =
        cand.mode == HttpAccessMode::NamedProxy ? L"<local>" : WINHTTP_NO_PROXY_BYPASS;
    out.session.reset(::WinHttpOpen(L"NetworkFlowMonitor-Updater/1.0", access, proxy, bypass, 0));
    if (!out.session) {
        return SetErr(err, "WinHttpOpen failed (win32=" + std::to_string(::GetLastError()) + ")");
    }
    ::WinHttpSetTimeouts(out.session.get(), kHttpConnectTimeoutMs, kHttpConnectTimeoutMs,
                         kHttpSendReceiveTimeoutMs, kHttpSendReceiveTimeoutMs);
    out.connection.reset(::WinHttpConnect(out.session.get(), parsed.host.c_str(), parsed.port, 0));
    if (!out.connection) {
        return SetErr(err,
                      "WinHttpConnect failed (win32=" + std::to_string(::GetLastError()) + ")");
    }
    out.request.reset(::WinHttpOpenRequest(
        out.connection.get(), L"GET", parsed.path_and_query.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, parsed.is_https ? WINHTTP_FLAG_SECURE : 0U));
    if (!out.request) {
        return SetErr(err,
                      "WinHttpOpenRequest failed (win32=" + std::to_string(::GetLastError()) + ")");
    }
    const wchar_t* hdr_ptr =
        extra_headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extra_headers.data();
    const auto hdr_len = static_cast<DWORD>(extra_headers.size());
    if (::WinHttpSendRequest(out.request.get(), hdr_ptr, hdr_len, WINHTTP_NO_REQUEST_DATA, 0, 0,
                             0) == FALSE ||
        ::WinHttpReceiveResponse(out.request.get(), nullptr) == FALSE) {
        return SetErr(err, "HTTP request failed (win32=" + std::to_string(::GetLastError()) + ")");
    }
    DWORD code = 0U;
    DWORD sz = sizeof(code);
    if (::WinHttpQueryHeaders(
            out.request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &code, &sz, WINHTTP_NO_HEADER_INDEX) == FALSE ||
        code != 200U) {
        return SetErr(err, "HTTP status " + std::to_string(code));
    }
    return true;
}

template <typename Fn>
bool RunWithProxyFallback(std::string_view url_utf8, const std::atomic_bool* stop_flag,
                          const Fn& fn, std::string* err) {
    const auto parsed = CrackUrl(url_utf8);
    if (!parsed) {
        return SetErr(err, "Invalid URL format");
    }
    std::string first_err;
    std::string last_err;
    for (const auto& cand : DiscoverRuntimeHttpAccessCandidates()) {
        if (stop_flag != nullptr && stop_flag->load()) {
            return SetErr(err, "Update download cancelled");
        }
        std::string attempt_err;
        if (fn(*parsed, cand, &attempt_err)) {
            return true;
        }
        const std::string tagged = attempt_err + " [" + DescribeAccessCandidate(cand) + "]";
        if (first_err.empty()) {
            first_err = tagged;
        }
        last_err = tagged;
    }
    return SetErr(err, (first_err == last_err || last_err.empty())
                           ? first_err
                           : (first_err + "; fallback: " + last_err));
}

std::optional<std::string> HttpGetBuffer(std::string_view url_utf8, std::string* err) {
    std::string out_body;
    const bool ok = RunWithProxyFallback(
        url_utf8, nullptr,
        [&](const ParsedUrl& parsed, const HttpAccessCandidate& cand, std::string* aerr) {
            OpenRequestHandles h{};
            if (!OpenAndSendRequest(
                    parsed, cand,
                    L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n",
                    h, aerr)) {
                return false;
            }
            std::string body;
            for (;;) {
                DWORD avail = 0U;
                if (::WinHttpQueryDataAvailable(h.request.get(), &avail) == FALSE) {
                    return SetErr(aerr, "WinHttpQueryDataAvailable failed");
                }
                if (avail == 0U) {
                    break;
                }
                if (body.size() + avail > 4ULL * 1024ULL * 1024ULL) {
                    return SetErr(aerr, "GitHub API response exceeded 4 MiB limit");
                }
                const std::size_t off = body.size();
                body.resize(off + avail);
                DWORD read = 0U;
                if (::WinHttpReadData(h.request.get(), body.data() + off, avail, &read) == FALSE) {
                    return SetErr(aerr, "WinHttpReadData failed");
                }
                body.resize(off + read);
            }
            out_body = std::move(body);
            return true;
        },
        err);
    return ok ? std::optional<std::string>{std::move(out_body)} : std::nullopt;
}

bool HttpDownloadFile(std::string_view url_utf8, const std::filesystem::path& dest,
                      std::uint64_t expected_size, const std::atomic_bool& stop_requested,
                      const std::function<void(std::uint8_t)>& on_progress, std::string* err) {
    return RunWithProxyFallback(
        url_utf8, &stop_requested,
        [&](const ParsedUrl& parsed, const HttpAccessCandidate& cand, std::string* aerr) {
            OpenRequestHandles h{};
            if (!OpenAndSendRequest(parsed, cand, {}, h, aerr)) {
                return false;
            }
            std::uint64_t total = expected_size;
            std::array<wchar_t, 64> clen{};
            DWORD clen_sz = sizeof(clen);
            if (::WinHttpQueryHeaders(h.request.get(), WINHTTP_QUERY_CONTENT_LENGTH,
                                      WINHTTP_HEADER_NAME_BY_INDEX, clen.data(), &clen_sz,
                                      WINHTTP_NO_HEADER_INDEX) != FALSE) {
                if (const auto v = std::wcstoull(clen.data(), nullptr, 10); v > 0U) {
                    total = v;
                }
            }
            std::error_code ec;
            std::filesystem::create_directories(dest.parent_path(), ec);
            std::ofstream out(dest, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                return SetErr(aerr, "Failed to open update archive for writing");
            }
            std::vector<char> buf(std::size_t{64U} * 1024U);
            std::uint64_t dl = 0U;
            std::uint8_t last_pct = 0U;
            for (;;) {
                if (stop_requested.load()) {
                    return SetErr(aerr, "Update download cancelled");
                }
                DWORD avail = 0U;
                if (::WinHttpQueryDataAvailable(h.request.get(), &avail) == FALSE) {
                    return SetErr(aerr, "WinHttpQueryDataAvailable failed during download");
                }
                if (avail == 0U) {
                    break;
                }
                DWORD read = 0U;
                if (::WinHttpReadData(h.request.get(), buf.data(),
                                      std::min<DWORD>(avail, static_cast<DWORD>(buf.size())),
                                      &read) == FALSE) {
                    return SetErr(aerr, "WinHttpReadData failed during download");
                }
                if (read == 0U) {
                    break;
                }
                dl += read;
                if (dl > kMaxReleaseArchiveSizeBytes) {
                    return SetErr(aerr, "Update archive exceeded maximum allowed size");
                }
                out.write(buf.data(), static_cast<std::streamsize>(read));
                if (!out.good()) {
                    return SetErr(aerr, "Failed to write update archive to disk");
                }
                if (total > 0U && on_progress) {
                    const auto pct = static_cast<std::uint8_t>(
                        std::min<std::uint64_t>(99ULL, (dl * 100ULL) / total));
                    if (pct != last_pct) {
                        last_pct = pct;
                        on_progress(pct);
                    }
                }
            }
            out.flush();
            out.close();
            if (dl == 0U) {
                std::filesystem::remove(dest, ec);
                return SetErr(aerr, "Downloaded update archive is empty");
            }
            if (on_progress) {
                on_progress(100U);
            }
            return true;
        },
        err);
}

bool ExtractZipArchiveToDirectory(const std::filesystem::path& zip_path,
                                  const std::filesystem::path& stage_dir, std::string* err) {
    std::error_code ec;
    std::filesystem::remove_all(stage_dir, ec);
    std::filesystem::create_directories(stage_dir, ec);
    std::wstring cmd =
        L"tar.exe -xf \"" + zip_path.wstring() + L"\" -C \"" + stage_dir.wstring() + L"\"";
    std::vector<wchar_t> mut_cmd(cmd.begin(), cmd.end());
    mut_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (::CreateProcessW(nullptr, mut_cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                         nullptr, nullptr, &si, &pi) == FALSE) {
        return SetErr(err,
                      "Failed to launch tar.exe (win32=" + std::to_string(::GetLastError()) + ")");
    }
    static_cast<void>(::WaitForSingleObject(pi.hProcess, 60'000U));
    DWORD code = 1U;
    static_cast<void>(::GetExitCodeProcess(pi.hProcess, &code));
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (code != 0U) {
        return SetErr(err, "tar.exe extraction failed with exit code " + std::to_string(code));
    }
    if (!std::filesystem::exists(stage_dir / L"NetworkFlowMonitor.exe", ec)) {
        return SetErr(
            err, "Extracted archive is missing required portable binary (NetworkFlowMonitor.exe)");
    }
    return true;
}

} // namespace

AppUpdater::AppUpdater(AppUpdaterOptions options) : options_(std::move(options)) {
    status_.state = "Idle";
    status_.current_version = options_.current_version;
}

AppUpdater::~AppUpdater() {
    cancel_and_wait();
}

void AppUpdater::set_status_callback(StatusCallback callback) {
    const std::scoped_lock lock(mutex_);
    status_callback_ = std::move(callback);
}
void AppUpdater::set_diagnostic_callback(DiagnosticCallback callback) {
    const std::scoped_lock lock(mutex_);
    diagnostic_callback_ = std::move(callback);
}
void AppUpdater::set_shutdown_request_callback(ShutdownRequestCallback callback) {
    const std::scoped_lock lock(mutex_);
    shutdown_callback_ = std::move(callback);
}
UpdateStatus AppUpdater::status() const {
    const std::scoped_lock lock(mutex_);
    return status_;
}

void AppUpdater::cancel_and_wait() noexcept {
    stop_requested_.store(true);
    if (worker_thread_.joinable()) {
        try {
            worker_thread_.join();
        } catch (...) {
        }
    }
    worker_busy_.store(false);
}

std::optional<SemanticVersion> AppUpdater::parse_semver(std::string_view version_text) noexcept {
    while (!version_text.empty() && (version_text.front() == ' ' || version_text.front() == '\t' ||
                                     version_text.front() == 'v' || version_text.front() == 'V')) {
        version_text.remove_prefix(1U);
    }
    while (!version_text.empty() && (version_text.back() == ' ' || version_text.back() == '\t' ||
                                     version_text.back() == '\r' || version_text.back() == '\n')) {
        version_text.remove_suffix(1U);
    }
    if (const auto dash = version_text.find_first_of("-+"); dash != std::string_view::npos) {
        version_text = version_text.substr(0U, dash);
    }
    const auto d1 = version_text.find('.');
    const auto d2 =
        (d1 == std::string_view::npos) ? std::string_view::npos : version_text.find('.', d1 + 1U);
    if (d2 == std::string_view::npos || version_text.find('.', d2 + 1U) != std::string_view::npos) {
        return std::nullopt;
    }
    auto parse_part = [](std::string_view p, std::uint32_t& out) noexcept {
        if (p.empty()) {
            return false;
        }
        const auto [ptr, ec] = std::from_chars(p.data(), p.data() + p.size(), out);
        return ec == std::errc{} && ptr == p.data() + p.size();
    };
    SemanticVersion ver{};
    if (!parse_part(version_text.substr(0U, d1), ver.major) ||
        !parse_part(version_text.substr(d1 + 1U, d2 - d1 - 1U), ver.minor) ||
        !parse_part(version_text.substr(d2 + 1U), ver.patch)) {
        return std::nullopt;
    }
    return ver;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool AppUpdater::is_newer_version(std::string_view current_version,
                                  std::string_view candidate_version) noexcept {
    const auto cur = parse_semver(current_version);
    const auto cand = parse_semver(candidate_version);
    return cur.has_value() && cand.has_value() && *cand > *cur;
}

std::optional<ReleaseAssetInfo> AppUpdater::parse_github_release_json(std::string_view json_payload,
                                                                      std::string* error_out) {
    const UniqueJsonDoc doc{
        json_payload.empty() ? nullptr : yyjson_read(json_payload.data(), json_payload.size(), 0)};
    auto* root = doc ? yyjson_doc_get_root(doc.get()) : nullptr;
    if (root == nullptr || !yyjson_is_obj(root)) {
        SetErr(error_out, "Malformed JSON from GitHub Releases API");
        return std::nullopt;
    }
    auto* tag_val = yyjson_obj_get(root, "tag_name");
    if (tag_val == nullptr || !yyjson_is_str(tag_val)) {
        SetErr(error_out, "GitHub release JSON missing 'tag_name'");
        return std::nullopt;
    }
    const std::string tag = yyjson_get_str(tag_val);
    const auto ver = parse_semver(tag);
    if (!ver) {
        SetErr(error_out, "Release tag_name is not a valid semantic version: " + tag);
        return std::nullopt;
    }
    ReleaseAssetInfo info{.version = std::to_string(ver->major) + "." + std::to_string(ver->minor) +
                                     "." + std::to_string(ver->patch)};
    if (auto* assets = yyjson_obj_get(root, "assets"); assets != nullptr && yyjson_is_arr(assets)) {
        std::size_t idx = 0U;
        std::size_t max = 0U;
        yyjson_val* asset = nullptr;
        yyjson_arr_foreach(assets, idx, max, asset) {
            if (asset == nullptr || !yyjson_is_obj(asset)) {
                continue;
            }
            auto* nv = yyjson_obj_get(asset, "name");
            auto* dv = yyjson_obj_get(asset, "browser_download_url");
            if (nv == nullptr || !yyjson_is_str(nv) || dv == nullptr || !yyjson_is_str(dv)) {
                continue;
            }
            const std::string_view name = yyjson_get_str(nv);
            if (name.ends_with(".zip") && name.find("win-x64") != std::string_view::npos) {
                info.download_url = yyjson_get_str(dv);
                if (auto* sv = yyjson_obj_get(asset, "size"); sv != nullptr && yyjson_is_uint(sv)) {
                    info.asset_size_bytes = yyjson_get_uint(sv);
                }
                break;
            }
        }
    }
    if (info.download_url.empty()) {
        SetErr(error_out, "No Windows x64 portable .zip asset found in release " + tag);
        return std::nullopt;
    }
    return info;
}

std::wstring AppUpdater::build_apply_update_script(std::uint32_t host_pid,
                                                   const std::filesystem::path& staged_dir,
                                                   const std::filesystem::path& app_root_dir,
                                                   const std::filesystem::path& host_exe_path) {
    return L"@echo off\r\nchcp 65001 >nul 2>&1\r\n"
           L"set \"HOST_PID=" +
           std::to_wstring(host_pid) + L"\"\r\nset \"STAGED_DIR=" + staged_dir.wstring() +
           L"\"\r\nset \"APP_ROOT=" + app_root_dir.wstring() + L"\"\r\nset \"HOST_EXE=" +
           host_exe_path.wstring() + L"\"\r\nset \"UPDATE_ROOT=" +
           staged_dir.parent_path().wstring() +
           L"\"\r\n"
           L"for /L %%I in (1,1,60) do (\r\n"
           L"    tasklist /FI \"PID eq %HOST_PID%\" /NH 2>nul | findstr /I "
           L"\"NetworkFlowMonitor\" >nul\r\n"
           L"    if errorlevel 1 goto :host_exited\r\n"
           L"    ping 127.0.0.1 -n 2 -w 200 >nul 2>&1\r\n)\r\n:host_exited\r\n"
           L"for /L %%I in (1,1,20) do (\r\n"
           L"    xcopy \"%STAGED_DIR%\\*\" \"%APP_ROOT%\\\" /E /I /Y /Q >nul 2>&1\r\n"
           L"    if not errorlevel 1 goto :copy_done\r\n"
           L"    ping 127.0.0.1 -n 2 -w 250 >nul 2>&1\r\n)\r\n:copy_done\r\n"
           L"start \"\" /D \"%APP_ROOT%\" \"%HOST_EXE%\"\r\n"
           L"ping 127.0.0.1 -n 2 -w 500 >nul 2>&1\r\n"
           L"rmdir /S /Q \"%UPDATE_ROOT%\" >nul 2>&1\r\n";
}

bool AppUpdater::write_utf8_script(const std::filesystem::path& script_path,
                                   std::wstring_view script_content, std::string* error_out) {
    std::ofstream out(script_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return SetErr(error_out, "Failed to write update helper script");
    }
    if (const std::string utf8 = WideToUtf8(script_content); !utf8.empty()) {
        out.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    }
    out.flush();
    return out.good() ? true : SetErr(error_out, "Failed to flush update helper script");
}

bool AppUpdater::launch_detached_update_script(const std::filesystem::path& script_path,
                                               std::string* error_out) {
    std::wstring cmd = L"cmd.exe /D /C \"\"" + script_path.wstring() + L"\"\"";
    std::vector<wchar_t> mut_cmd(cmd.begin(), cmd.end());
    mut_cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    const auto work = script_path.parent_path();
    if (::CreateProcessW(nullptr, mut_cmd.data(), nullptr, nullptr, FALSE,
                         CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr,
                         work.empty() ? nullptr : work.c_str(), &si, &pi) == FALSE) {
        return SetErr(error_out, "Failed to spawn update installer script (win32=" +
                                     std::to_string(::GetLastError()) + ")");
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return true;
}

std::wstring AppUpdater::normalize_winhttp_proxy_server(std::wstring_view raw_proxy) {
    std::wstring s = TrimWide(raw_proxy);
    if (s.empty() || s.starts_with(L"socks") || s.starts_with(L"SOCKS")) {
        return {};
    }
    if (s.find(L'=') != std::wstring::npos) {
        std::wstring picked;
        for (std::size_t pos = 0U; pos < s.size();) {
            const std::size_t next = s.find(L';', pos);
            const std::wstring_view tok = next == std::wstring::npos
                                              ? std::wstring_view{s}.substr(pos)
                                              : std::wstring_view{s}.substr(pos, next - pos);
            if (const auto eq = tok.find(L'='); eq != std::wstring_view::npos) {
                const auto sch = TrimWide(tok.substr(0U, eq));
                const auto val = TrimWide(tok.substr(eq + 1U));
                if ((sch == L"https" || sch == L"HTTPS") && !val.empty()) {
                    picked = val;
                    break;
                }
                if ((sch == L"http" || sch == L"HTTP") && picked.empty() && !val.empty()) {
                    picked = val;
                }
            }
            if (next == std::wstring::npos) {
                break;
            }
            pos = next + 1U;
        }
        if (!picked.empty()) {
            s = std::move(picked);
        }
    }
    for (const std::wstring_view pfx : {L"http://", L"HTTP://", L"https://", L"HTTPS://"}) {
        if (s.starts_with(pfx)) {
            s.erase(0U, pfx.size());
            break;
        }
    }
    if (const auto at = s.rfind(L'@'); at != std::wstring::npos) {
        s.erase(0U, at + 1U);
    }
    if (const auto slash = s.find(L'/'); slash != std::wstring::npos) {
        s.erase(slash);
    }
    s = TrimWide(s);
    return (!s.empty() && s.find(L':') != std::wstring::npos) ? s : std::wstring{};
}

std::vector<HttpAccessCandidate> AppUpdater::build_http_access_candidates(
    const HttpProxyConfigSources& sources) {
    std::vector<HttpAccessCandidate> out{{.mode = HttpAccessMode::AutomaticProxy}};
    auto add = [&](std::wstring_view raw) {
        if (auto norm = normalize_winhttp_proxy_server(raw);
            !norm.empty() && std::ranges::none_of(out, [&](const HttpAccessCandidate& c) {
                return c.mode == HttpAccessMode::NamedProxy && c.proxy_server == norm;
            })) {
            out.push_back({.mode = HttpAccessMode::NamedProxy, .proxy_server = std::move(norm)});
        }
    };
    add(sources.env_proxy);
    add(sources.registry_proxy);
    if (!sources.registry_proxy_enabled && out.size() == 1U) {
        add(L"127.0.0.1:7890");
        add(L"127.0.0.1:7897");
        add(L"127.0.0.1:10809");
    }
    out.push_back({.mode = HttpAccessMode::NoProxy});
    return out;
}

void AppUpdater::update_state(const UpdateStatus& next_status) {
    StatusCallback cb;
    {
        const std::scoped_lock lock(mutex_);
        status_ = next_status;
        cb = status_callback_;
    }
    if (cb) {
        cb(next_status);
    }
}

void AppUpdater::log_diagnostic(bool is_error, std::string_view message) const noexcept {
    try {
        DiagnosticCallback cb;
        {
            const std::scoped_lock lock(mutex_);
            cb = diagnostic_callback_;
        }
        if (cb) {
            cb(is_error, message);
        }
    } catch (...) {
    }
}

void AppUpdater::check_for_updates_async() {
    bool expected = false;
    if (!worker_busy_.compare_exchange_strong(expected, true)) {
        return;
    }
    stop_requested_.store(false);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread([this]() noexcept {
        try {
            run_check_worker();
        } catch (...) {
        }
        worker_busy_.store(false);
    });
}

void AppUpdater::download_and_apply_async() {
    std::optional<ReleaseAssetInfo> target;
    {
        const std::scoped_lock lock(mutex_);
        target = latest_release_;
    }
    if (!target || target->download_url.empty()) {
        auto st = status();
        st.state = "Error";
        st.error_message = "No available release package to download";
        update_state(st);
        return;
    }
    bool expected = false;
    if (!worker_busy_.compare_exchange_strong(expected, true)) {
        return;
    }
    stop_requested_.store(false);
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
    worker_thread_ = std::thread([this, rel = std::move(*target)]() noexcept {
        try {
            run_download_and_apply_worker(rel);
        } catch (...) {
        }
        worker_busy_.store(false);
    });
}

void AppUpdater::run_check_worker() {
    update_state({.state = "Checking", .current_version = options_.current_version});
    std::string err;
    const auto body = HttpGetBuffer(
        "https://api.github.com/repos/" + options_.github_repo + "/releases/latest", &err);
    if (!body) {
        log_diagnostic(true, "Update check failed: " + err);
        update_state(
            {.state = "Error", .current_version = options_.current_version, .error_message = err});
        return;
    }
    const auto rel = parse_github_release_json(*body, &err);
    if (!rel) {
        log_diagnostic(true, "Update check parse failed: " + err);
        update_state(
            {.state = "Error", .current_version = options_.current_version, .error_message = err});
        return;
    }
    {
        const std::scoped_lock lock(mutex_);
        latest_release_ = *rel;
    }
    const bool newer = is_newer_version(options_.current_version, rel->version);
    log_diagnostic(false, newer
                              ? ("Update available: v" + rel->version + " (current v" +
                                 options_.current_version + ")")
                              : ("Application is up to date (v" + options_.current_version + ")"));
    update_state({.state = newer ? "UpdateAvailable" : "UpToDate",
                  .current_version = options_.current_version,
                  .latest_version = rel->version});
}

void AppUpdater::run_download_and_apply_worker(const ReleaseAssetInfo& release_info) {
    UpdateStatus st{.state = "Downloading",
                    .current_version = options_.current_version,
                    .latest_version = release_info.version};
    update_state(st);
    const auto upd_dir = options_.app_root_dir / L"data" / L"update";
    const auto zip_path = upd_dir / ("NetworkFlowMonitor-" + release_info.version + "-win-x64.zip");
    const auto staged_dir = upd_dir / L"staged";
    const auto script_path = upd_dir / L"apply-update.cmd";
    std::string err;
    auto fail = [&](std::string_view stage) {
        log_diagnostic(true, std::string{stage} + ": " + err);
        st.state = "Error";
        st.error_message = err;
        update_state(st);
    };
    if (!HttpDownloadFile(
            release_info.download_url, zip_path, release_info.asset_size_bytes, stop_requested_,
            [&](std::uint8_t pct) {
                st.download_progress_percent = pct;
                update_state(st);
            },
            &err)) {
        fail("Update download failed");
        return;
    }
    st.state = "Applying";
    st.download_progress_percent = 100U;
    update_state(st);
    if (!ExtractZipArchiveToDirectory(zip_path, staged_dir, &err)) {
        fail("Update staging failed");
        return;
    }
    if (!write_utf8_script(script_path,
                           build_apply_update_script(::GetCurrentProcessId(), staged_dir,
                                                     options_.app_root_dir,
                                                     options_.host_executable_path),
                           &err)) {
        fail("Update script write failed");
        return;
    }
    if (!launch_detached_update_script(script_path, &err)) {
        fail("Failed to launch update script");
        return;
    }
    log_diagnostic(false,
                   "Applying update v" + release_info.version + " and restarting application");
    ShutdownRequestCallback cb;
    {
        const std::scoped_lock lock(mutex_);
        cb = shutdown_callback_;
    }
    if (cb) {
        cb();
    }
}

} // namespace nfm::host::platform
