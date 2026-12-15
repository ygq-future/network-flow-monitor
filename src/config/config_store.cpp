#include "network_flow_monitor/config/config_store.h"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace nfm::config {
namespace {

constexpr std::uint64_t kMaxConfigBytes = 1024ULL * 1024ULL;
constexpr std::uint32_t kMaxTmpAttempts = 100U;

struct UniqueHandle {
    HANDLE h{INVALID_HANDLE_VALUE};
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE handle) noexcept : h(handle) {}
    ~UniqueHandle() {
        reset();
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h(std::exchange(o.h, INVALID_HANDLE_VALUE)) {}
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) {
            reset(std::exchange(o.h, INVALID_HANDLE_VALUE));
        }
        return *this;
    }
    [[nodiscard]] bool valid() const noexcept {
        return h != nullptr && h != INVALID_HANDLE_VALUE;
    }
    void reset(HANDLE next = INVALID_HANDLE_VALUE) noexcept {
        if (valid()) {
            CloseHandle(h);
        }
        h = next;
    }
};

struct TempGuard {
    std::filesystem::path path;
    bool active{true};
    explicit TempGuard(std::filesystem::path p) : path(std::move(p)) {}
    ~TempGuard() {
        if (active) {
            DeleteFileW(path.c_str());
        }
    }
    TempGuard(const TempGuard&) = delete;
    TempGuard& operator=(const TempGuard&) = delete;
    TempGuard(TempGuard&&) = delete;
    TempGuard& operator=(TempGuard&&) = delete;
};

ConfigError mk_err(ConfigErrorCode c, std::string d, std::uint32_t sys) {
    return {c, {}, std::move(d), sys};
}
ConfigLoadResult io_fail(ConfigErrorCode c, std::string d, std::uint32_t sys) {
    return {DefaultAppConfig(), ConfigLoadStatus::IoError, mk_err(c, std::move(d), sys)};
}
ConfigSaveResult save_fail(ConfigErrorCode c, std::string d, std::uint32_t sys) {
    return {false, mk_err(c, std::move(d), sys)};
}

struct TempFile {
    std::filesystem::path path;
    UniqueHandle handle;
    std::uint32_t err{};
};

TempFile create_tmp_sibling(const std::filesystem::path& target) {
    const auto base =
        target.filename().native() + L".tmp." + std::to_wstring(GetCurrentProcessId()) + L'.' +
        std::to_wstring(GetCurrentThreadId()) + L'.' + std::to_wstring(GetTickCount64()) + L'.';
    for (std::uint32_t i = 0; i < kMaxTmpAttempts; ++i) {
        auto p = target.parent_path() / (base + std::to_wstring(i));
        UniqueHandle h{CreateFileW(p.c_str(), GENERIC_WRITE, 0U, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (h.valid()) {
            return {std::move(p), std::move(h), ERROR_SUCCESS};
        }
        if (const auto e = GetLastError(); e != ERROR_FILE_EXISTS && e != ERROR_ALREADY_EXISTS) {
            return {std::move(p), {}, e};
        }
    }
    return {{}, {}, ERROR_FILE_EXISTS};
}

std::optional<std::uint32_t> write_and_flush(HANDLE f, std::string_view data) {
    std::size_t off = 0U;
    while (off < data.size()) {
        DWORD w = 0U;
        if (WriteFile(f, data.data() + off, static_cast<DWORD>(data.size() - off), &w, nullptr) ==
            FALSE) {
            return GetLastError();
        }
        if (w == 0U) {
            return ERROR_WRITE_FAULT;
        }
        off += w;
    }
    return FlushFileBuffers(f) == FALSE ? std::optional{GetLastError()} : std::nullopt;
}

std::optional<std::uint32_t> replace_target(const std::filesystem::path& dst,
                                            const std::filesystem::path& tmp) {
    const auto attr = GetFileAttributesW(dst.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES) {
        if ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0U) {
            return ERROR_DIRECTORY;
        }
        return ReplaceFileW(dst.c_str(), tmp.c_str(), nullptr, 0U, nullptr, nullptr) == FALSE
                   ? std::optional{GetLastError()}
                   : std::nullopt;
    }
    const auto ae = GetLastError();
    if (ae != ERROR_FILE_NOT_FOUND && ae != ERROR_PATH_NOT_FOUND) {
        return ae;
    }
    if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE) {
        return std::nullopt;
    }
    const auto me = GetLastError();
    if (me != ERROR_FILE_EXISTS && me != ERROR_ALREADY_EXISTS) {
        return me;
    }
    return ReplaceFileW(dst.c_str(), tmp.c_str(), nullptr, 0U, nullptr, nullptr) == FALSE
               ? std::optional{GetLastError()}
               : std::nullopt;
}

} // namespace

ConfigLoadResult LoadConfigFile(const std::filesystem::path& path, ConfigDocumentKind kind) {
    UniqueHandle f{CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)};
    if (!f.valid()) {
        const auto e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
            return {DefaultAppConfig(), ConfigLoadStatus::Missing, std::nullopt};
        }
        return io_fail(ConfigErrorCode::OpenFailed, "cannot open configuration file", e);
    }
    FILE_STANDARD_INFO info{};
    if (GetFileInformationByHandleEx(f.h, FileStandardInfo, &info, sizeof(info)) == FALSE) {
        return io_fail(ConfigErrorCode::ReadFailed, "cannot inspect configuration file",
                       GetLastError());
    }
    if (info.Directory != FALSE) {
        return io_fail(ConfigErrorCode::ReadFailed, "configuration path is a directory",
                       ERROR_DIRECTORY);
    }
    const auto sz = static_cast<std::uint64_t>(info.EndOfFile.QuadPart);
    if (sz > kMaxConfigBytes) {
        return {DefaultAppConfig(), ConfigLoadStatus::Damaged,
                mk_err(ConfigErrorCode::FileTooLarge, "configuration file exceeds 1 MiB limit",
                       ERROR_FILE_TOO_LARGE)};
    }
    std::string body(static_cast<std::size_t>(sz), '\0');
    std::size_t off = 0U;
    while (off < body.size()) {
        DWORD n = 0U;
        if (ReadFile(f.h, body.data() + off, static_cast<DWORD>(body.size() - off), &n, nullptr) ==
            FALSE) {
            return io_fail(ConfigErrorCode::ReadFailed, "cannot read configuration file",
                           GetLastError());
        }
        if (n == 0U) {
            return io_fail(ConfigErrorCode::ReadFailed, "configuration file ended early",
                           ERROR_HANDLE_EOF);
        }
        off += n;
    }
    f.reset();
    auto parsed = ParseConfigJson(body, kind);
    if (parsed.status != ConfigLoadStatus::ReplaceableDevelopmentVersion) {
        return parsed;
    }
    const auto def = DefaultAppConfig();
    const auto saved = SaveConfigFile(path, def, kind);
    return {def, saved.saved ? ConfigLoadStatus::Loaded : ConfigLoadStatus::IoError, saved.error};
}

ConfigSaveResult SaveConfigFile(const std::filesystem::path& path, const AppConfig& config,
                                ConfigDocumentKind kind) {
    auto ser = SerializeConfigJson(config, kind);
    if (!ser.ok()) {
        return {false, std::move(ser.error)};
    }
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
    }
    auto tmp = create_tmp_sibling(path);
    if (!tmp.handle.valid()) {
        return save_fail(ConfigErrorCode::WriteFailed, "cannot create temp config", tmp.err);
    }
    TempGuard guard(tmp.path);
    if (const auto e = write_and_flush(tmp.handle.h, ser.json)) {
        return save_fail(ConfigErrorCode::WriteFailed, "cannot write temp config", *e);
    }
    tmp.handle.reset();
    if (const auto e = replace_target(path, tmp.path)) {
        return save_fail(ConfigErrorCode::ReplaceFailed, "cannot replace config file", *e);
    }
    guard.active = false;
    return {true, std::nullopt};
}

} // namespace nfm::config
