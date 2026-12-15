#include "network_flow_monitor/host/platform/startup_registration.h"

#include "network_flow_monitor/host/surface/settings_view_model.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cwctype>
#include <shlobj.h>
#include <system_error>
#include <vector>

namespace nfm::host::platform {
namespace {

std::wstring to_lower_w(std::wstring_view in) {
    std::wstring out;
    out.reserve(in.size());
    for (wchar_t ch : in) {
        out.push_back(static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch))));
    }
    return out;
}

bool eq_icase(std::wstring_view a, std::wstring_view b) noexcept {
    return a.size() == b.size() && std::ranges::equal(a, b, [](wchar_t x, wchar_t y) noexcept {
               return std::towlower(static_cast<wint_t>(x)) ==
                      std::towlower(static_cast<wint_t>(y));
           });
}

std::wstring trim_ws(std::wstring_view s) {
    while (!s.empty() && std::iswspace(static_cast<wint_t>(s.front())) != 0) {
        s.remove_prefix(1U);
    }
    while (!s.empty() && std::iswspace(static_cast<wint_t>(s.back())) != 0) {
        s.remove_suffix(1U);
    }
    return std::wstring(s);
}

struct ScopedRegKey {
    HKEY key{nullptr};
    explicit ScopedRegKey(HKEY k) noexcept : key(k) {}
    ~ScopedRegKey() {
        if (key != nullptr) {
            RegCloseKey(key);
        }
    }
    ScopedRegKey(const ScopedRegKey&) = delete;
    ScopedRegKey& operator=(const ScopedRegKey&) = delete;
    ScopedRegKey(ScopedRegKey&&) = delete;
    ScopedRegKey& operator=(ScopedRegKey&&) = delete;
};

std::filesystem::path resolve_startup_folder(const StartupRegistrationOptions& opts) {
    if (!opts.startup_folder_override.empty()) {
        return opts.startup_folder_override;
    }
    if (opts.registry_subkey != kDefaultStartupRegistrySubKey) {
        return {};
    }
    std::array<wchar_t, MAX_PATH> folder{};
    return SUCCEEDED(
               SHGetFolderPathW(nullptr, CSIDL_STARTUP, nullptr, SHGFP_TYPE_CURRENT, folder.data()))
               ? std::filesystem::path(folder.data())
               : std::filesystem::path{};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::size_t remove_matching_startup_links(const std::filesystem::path& folder,
                                          const std::filesystem::path& exe,
                                          std::wstring_view id_name) {
    if (folder.empty()) {
        return 0U;
    }
    const DWORD attrs = GetFileAttributesW(folder.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
        return 0U;
    }
    const std::wstring exe_stem = to_lower_w(exe.stem().wstring());
    const std::wstring exe_name = to_lower_w(exe.filename().wstring());
    const std::wstring id_low = to_lower_w(id_name);
    WIN32_FIND_DATAW fd{};
    HANDLE fh = FindFirstFileW((folder / L"*").c_str(), &fd);
    if (fh == INVALID_HANDLE_VALUE) {
        return 0U;
    }
    std::size_t removed = 0U;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U) {
            continue;
        }
        const auto fp = folder / fd.cFileName;
        const auto ext = to_lower_w(fp.extension().wstring());
        if (ext != L".lnk" && ext != L".url" && ext != L".bat" && ext != L".cmd") {
            continue;
        }
        const auto stem = to_lower_w(fp.stem().wstring());
        if ((stem == id_low || (!exe_stem.empty() && stem == exe_stem) ||
             (!exe_name.empty() && stem == exe_name)) &&
            DeleteFileW(fp.c_str()) != FALSE) {
            ++removed;
        }
    } while (FindNextFileW(fh, &fd) != FALSE);
    FindClose(fh);
    return removed;
}

} // namespace

std::filesystem::path StartupRegistration::current_executable_path() {
    std::vector<wchar_t> buf(MAX_PATH, L'\0');
    while (true) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0U) {
            return {};
        }
        if (n < buf.size() - 1U) {
            return std::filesystem::path(std::wstring(buf.data(), n));
        }
        if (buf.size() >= 32768U) {
            return {};
        }
        buf.resize(buf.size() * 2U, L'\0');
    }
}

std::wstring StartupRegistration::extract_executable_path_from_command(
    std::wstring_view command_line) {
    const std::wstring s = trim_ws(command_line);
    if (s.empty()) {
        return {};
    }
    if (s.front() == L'"') {
        const std::size_t q = s.find(L'"', 1U);
        return trim_ws(q == std::wstring::npos ? std::wstring_view(s).substr(1U)
                                               : std::wstring_view(s).substr(1U, q - 1U));
    }
    if (const std::size_t ep = to_lower_w(s).find(L".exe"); ep != std::wstring::npos) {
        const std::size_t end = ep + 4U;
        if (end == s.size() || std::iswspace(static_cast<wint_t>(s[end])) != 0 || s[end] == L'"') {
            return trim_ws(std::wstring_view(s).substr(0U, end));
        }
    }
    std::size_t sp = 0U;
    while (sp < s.size() && std::iswspace(static_cast<wint_t>(s[sp])) == 0) {
        ++sp;
    }
    return s.substr(0U, sp);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool StartupRegistration::is_matching_application_entry(std::wstring_view value_name,
                                                        std::wstring_view command_line,
                                                        const std::filesystem::path& current_exe,
                                                        std::wstring_view app_identity_name) {
    const std::wstring name = trim_ws(value_name);
    const std::wstring exe_fn = current_exe.filename().wstring();
    const std::wstring exe_stem = current_exe.stem().wstring();
    if ((!app_identity_name.empty() && eq_icase(name, app_identity_name)) ||
        (!exe_stem.empty() && eq_icase(name, exe_stem)) ||
        (!exe_fn.empty() && eq_icase(name, exe_fn))) {
        return true;
    }
    const std::wstring extracted = extract_executable_path_from_command(command_line);
    if (extracted.empty()) {
        return false;
    }
    const std::filesystem::path ep(extracted);
    const std::wstring efn = ep.filename().wstring();
    const std::wstring estem = ep.stem().wstring();
    return (!exe_fn.empty() && eq_icase(efn, exe_fn)) ||
           (!exe_stem.empty() && eq_icase(estem, exe_stem)) ||
           (!app_identity_name.empty() &&
            (eq_icase(estem, app_identity_name) ||
             eq_icase(efn, std::wstring(app_identity_name) + L".exe")));
}

StartupRegistrationResult StartupRegistration::sync_login_startup(
    bool enabled, const std::filesystem::path& current_exe,
    const StartupRegistrationOptions& options) {
    StartupRegistrationResult res{};
    if (enabled && current_exe.empty()) {
        res.win32_error = ERROR_INVALID_PARAMETER;
        res.diagnostic_summary = "Cannot enable login startup: executable path is empty";
        return res;
    }
    HKEY raw = nullptr;
    DWORD disp = 0U;
    if (const LSTATUS st = RegCreateKeyExW(HKEY_CURRENT_USER, options.registry_subkey.c_str(), 0,
                                           nullptr, REG_OPTION_NON_VOLATILE,
                                           KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &raw, &disp);
        st != ERROR_SUCCESS) {
        res.win32_error = static_cast<std::uint32_t>(st);
        res.diagnostic_summary =
            "RegCreateKeyExW failed (win32_error=" + std::to_string(res.win32_error) + ")";
        return res;
    }
    const ScopedRegKey key(raw);

    std::vector<std::wstring> to_delete;
    std::vector<wchar_t> nbuf(16384U, L'\0');
    std::vector<BYTE> dbuf(65536U, 0U);
    for (DWORD idx = 0U;; ++idx) {
        auto nlen = static_cast<DWORD>(nbuf.size());
        auto dlen = static_cast<DWORD>(dbuf.size());
        DWORD vtype = 0U;
        const LSTATUS es =
            RegEnumValueW(key.key, idx, nbuf.data(), &nlen, nullptr, &vtype, dbuf.data(), &dlen);
        if (es == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (es != ERROR_SUCCESS) {
            continue;
        }
        std::wstring vdata;
        if ((vtype == REG_SZ || vtype == REG_EXPAND_SZ) && dlen >= sizeof(wchar_t)) {
            const auto* wp = reinterpret_cast<const wchar_t*>(dbuf.data());
            std::size_t cc = dlen / sizeof(wchar_t);
            while (cc > 0U && wp[cc - 1U] == L'\0') {
                --cc;
            }
            vdata.assign(wp, cc);
        }
        if (is_matching_application_entry({nbuf.data(), nlen}, vdata, current_exe,
                                          options.app_identity_name)) {
            to_delete.emplace_back(nbuf.data(), nlen);
        }
    }
    for (const auto& vn : to_delete) {
        if (const LSTATUS ds = RegDeleteValueW(key.key, vn.c_str()); ds == ERROR_SUCCESS) {
            ++res.removed_entries_count;
        } else if (ds != ERROR_FILE_NOT_FOUND) {
            res.win32_error = static_cast<std::uint32_t>(ds);
            res.diagnostic_summary = "RegDeleteValueW failed for '" + surface::wide_to_utf8(vn) +
                                     "' (win32_error=" + std::to_string(res.win32_error) + ")";
            return res;
        }
    }
    res.removed_entries_count += remove_matching_startup_links(
        resolve_startup_folder(options), current_exe, options.app_identity_name);

    if (!enabled) {
        res.success = true;
        res.diagnostic_summary =
            "Login startup disabled (removed_entries=" + std::to_string(res.removed_entries_count) +
            ")";
        return res;
    }
    std::error_code ec;
    auto norm = std::filesystem::absolute(current_exe, ec);
    if (ec || norm.empty()) {
        norm = current_exe;
    }
    const std::wstring cmd = L"\"" + norm.wstring() + L"\"";
    const auto bytes = static_cast<DWORD>((cmd.size() + 1U) * sizeof(wchar_t));
    if (const LSTATUS ss = RegSetValueExW(key.key, options.app_identity_name.c_str(), 0, REG_SZ,
                                          reinterpret_cast<const BYTE*>(cmd.c_str()), bytes);
        ss != ERROR_SUCCESS) {
        res.win32_error = static_cast<std::uint32_t>(ss);
        res.diagnostic_summary =
            "RegSetValueExW failed (win32_error=" + std::to_string(res.win32_error) + ")";
        return res;
    }
    res.success = true;
    res.diagnostic_summary = "Login startup enabled -> " + surface::wide_to_utf8(cmd) +
                             " (cleaned_previous=" + std::to_string(res.removed_entries_count) +
                             ")";
    return res;
}

bool StartupRegistration::is_registered_for_executable(const std::filesystem::path& current_exe,
                                                       const StartupRegistrationOptions& options) {
    if (current_exe.empty()) {
        return false;
    }
    HKEY raw = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, options.registry_subkey.c_str(), 0, KEY_QUERY_VALUE,
                      &raw) != ERROR_SUCCESS) {
        return false;
    }
    const ScopedRegKey key(raw);
    std::array<wchar_t, 2048> buf{};
    auto bytes = static_cast<DWORD>(buf.size() * sizeof(wchar_t));
    DWORD vtype = 0U;
    if (RegQueryValueExW(key.key, options.app_identity_name.c_str(), nullptr, &vtype,
                         reinterpret_cast<LPBYTE>(buf.data()), &bytes) != ERROR_SUCCESS ||
        (vtype != REG_SZ && vtype != REG_EXPAND_SZ)) {
        return false;
    }
    std::size_t cc = bytes / sizeof(wchar_t);
    while (cc > 0U && buf[cc - 1U] == L'\0') {
        --cc;
    }
    const std::wstring extracted = extract_executable_path_from_command({buf.data(), cc});
    return !extracted.empty() &&
           eq_icase(current_exe.lexically_normal().wstring(),
                    std::filesystem::path(extracted).lexically_normal().wstring());
}

} // namespace nfm::host::platform
