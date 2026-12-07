#include "network_flow_monitor/process/identity_resolver.h"

#include <algorithm>
#include <string>
#include <utility>

namespace nfm::process {
namespace {

char ToLowerAscii(char value) noexcept {
    if (value >= 'A' && value <= 'Z') {
        return static_cast<char>(value + ('a' - 'A'));
    }
    return value;
}

bool EqualsAsciiCaseInsensitive(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (ToLowerAscii(left.at(index)) != ToLowerAscii(right.at(index))) {
            return false;
        }
    }
    return true;
}

bool StartsWithAsciiCaseInsensitive(std::string_view value, std::string_view prefix) noexcept {
    return value.size() >= prefix.size() &&
           EqualsAsciiCaseInsensitive(value.substr(0U, prefix.size()), prefix);
}

bool EndsWithAsciiCaseInsensitive(std::string_view value, std::string_view suffix) noexcept {
    return value.size() >= suffix.size() &&
           EqualsAsciiCaseInsensitive(value.substr(value.size() - suffix.size()), suffix);
}

std::size_t FindLastAsciiCaseInsensitive(std::string_view haystack,
                                         std::string_view needle) noexcept {
    if (needle.empty() || haystack.size() < needle.size()) {
        return std::string_view::npos;
    }
    for (std::size_t pos = haystack.size() - needle.size() + 1U; pos > 0U; --pos) {
        const std::size_t candidate = pos - 1U;
        if (EqualsAsciiCaseInsensitive(haystack.substr(candidate, needle.size()), needle)) {
            return candidate;
        }
    }
    return std::string_view::npos;
}

bool IsAsciiAlpha(char value) noexcept {
    const char lower = ToLowerAscii(value);
    return lower >= 'a' && lower <= 'z';
}

bool IsDriveAbsolute(std::string_view path) noexcept {
    return path.size() >= 3U && IsAsciiAlpha(path.at(0U)) && path.at(1U) == ':' &&
           path.at(2U) == '\\';
}

bool IsUncAbsolute(std::string_view path) noexcept {
    if (!path.starts_with("\\\\")) {
        return false;
    }
    const auto server_end = path.find('\\', 2U);
    if (server_end == std::string_view::npos || server_end == 2U) {
        return false;
    }
    const auto share_start = server_end + 1U;
    const auto share_end = path.find('\\', share_start);
    return share_start < path.size() && share_end != share_start;
}

bool IsExtendedAbsolute(std::string_view path) noexcept {
    return path.size() > 4U && path.starts_with(R"(\\?\)");
}

std::size_t UncRootLength(std::string_view path) noexcept {
    const auto server_end = path.find('\\', 2U);
    if (server_end == std::string_view::npos) {
        return path.size();
    }
    const auto share_end = path.find('\\', server_end + 1U);
    return share_end == std::string_view::npos ? path.size() : share_end;
}

std::string DisplayName(const ProcessProbeData& data,
                        const std::optional<std::string>& normalized_path) {
    if (!data.image_name_hint.empty()) {
        return data.image_name_hint;
    }
    if (normalized_path.has_value()) {
        const auto separator = normalized_path->find_last_of('\\');
        if (separator == std::string::npos) {
            return *normalized_path;
        }
        if (separator + 1U < normalized_path->size()) {
            return normalized_path->substr(separator + 1U);
        }
    }
    if (data.application_user_model_id.has_value() && !data.application_user_model_id->empty()) {
        return *data.application_user_model_id;
    }
    if (data.package_family_name.has_value() && !data.package_family_name->empty()) {
        return *data.package_family_name;
    }
    return {};
}

ResolvedApplicationIdentity MakeIdentity(std::string id, std::string display_name,
                                         std::string icon_key, IdentityKind kind) {
    return {.id = std::move(id),
            .metadata = {.display_name = std::move(display_name), .icon_key = std::move(icon_key)},
            .kind = kind};
}

} // namespace

bool IdentityResolutionResult::ok() const noexcept {
    return error == IdentityResolutionError::None;
}

std::optional<std::string> NormalizeWindowsImagePath(std::string_view path) {
    if (path.empty() || path.find('\0') != std::string_view::npos) {
        return std::nullopt;
    }

    std::string normalized{path};
    std::ranges::replace(normalized, '/', '\\');
    constexpr std::string_view extended_unc_prefix{R"(\\?\UNC\)"};
    constexpr std::string_view extended_prefix{R"(\\?\)"};
    if (StartsWithAsciiCaseInsensitive(normalized, extended_unc_prefix)) {
        normalized = R"(\\)" + normalized.substr(extended_unc_prefix.size());
    } else if (normalized.starts_with(extended_prefix) &&
               IsDriveAbsolute(std::string_view{normalized}.substr(extended_prefix.size()))) {
        normalized.erase(0U, extended_prefix.size());
    }

    if (!IsDriveAbsolute(normalized) && !IsUncAbsolute(normalized) &&
        !IsExtendedAbsolute(normalized)) {
        return std::nullopt;
    }

    const std::size_t root_length = IsDriveAbsolute(normalized) ? 3U : UncRootLength(normalized);
    while (normalized.size() > root_length && normalized.back() == '\\') {
        normalized.pop_back();
    }
    return normalized;
}

std::string CanonicalizeExecutablePathOrName(std::string_view path_or_name) {
    if (path_or_name.empty()) {
        return {};
    }
    const std::size_t slash_pos = path_or_name.find_last_of("\\/");
    const std::size_t name_start = slash_pos == std::string_view::npos ? 0U : slash_pos + 1U;
    const std::string_view filename = path_or_name.substr(name_start);
    if (!EndsWithAsciiCaseInsensitive(filename, ".bak")) {
        return std::string{path_or_name};
    }

    const std::size_t exe_dot_pos = FindLastAsciiCaseInsensitive(filename, ".exe.");
    if (exe_dot_pos == std::string_view::npos || exe_dot_pos == 0U) {
        return std::string{path_or_name};
    }

    // Strip updater backup suffixes after ".exe" (e.g. "omp.exe.1795051255894.91312.0.bak" ->
    // "omp.exe").
    const std::size_t keep_length = name_start + exe_dot_pos + 4U;
    return std::string{path_or_name.substr(0U, keep_length)};
}

std::string CanonicalizeExecutableWithHint(CanonicalExecutableRequest request) {
    std::string canonical = CanonicalizeExecutablePathOrName(request.path_or_name);
    if (canonical.empty() || request.executable_hint.empty()) {
        return canonical;
    }

    const std::size_t slash_pos = canonical.find_last_of("\\/");
    const std::size_t name_start = slash_pos == std::string::npos ? 0U : slash_pos + 1U;
    const std::string_view filename = std::string_view{canonical}.substr(name_start);
    if (!EndsWithAsciiCaseInsensitive(filename, ".bak")) {
        return canonical;
    }

    const std::size_t hint_slash = request.executable_hint.find_last_of("\\/");
    const std::string_view hint_name = hint_slash == std::string_view::npos
                                           ? request.executable_hint
                                           : request.executable_hint.substr(hint_slash + 1U);
    if (!EndsWithAsciiCaseInsensitive(hint_name, ".exe") || hint_name.size() <= 4U) {
        return canonical;
    }

    const std::string_view hint_stem = hint_name.substr(0U, hint_name.size() - 4U);
    const std::string_view bak_without_ext = filename.substr(0U, filename.size() - 4U);
    const bool matches_stem = EqualsAsciiCaseInsensitive(bak_without_ext, hint_stem) ||
                              (bak_without_ext.size() > hint_stem.size() &&
                               StartsWithAsciiCaseInsensitive(bak_without_ext, hint_stem) &&
                               bak_without_ext[hint_stem.size()] == '.');
    if (!matches_stem) {
        return canonical;
    }

    return canonical.substr(0U, name_start) + std::string{hint_name};
}

IdentityResolutionResult ResolveApplicationIdentity(ProcessInstanceId instance,
                                                    const ProcessProbeData& data) {
    std::optional<std::string> normalized_path;
    if (data.image_path.has_value() && !data.image_path->empty()) {
        normalized_path = NormalizeWindowsImagePath(*data.image_path);
        if (!normalized_path.has_value()) {
            return {.error = IdentityResolutionError::InvalidImagePath};
        }
    }

    if (normalized_path.has_value()) {
        normalized_path = CanonicalizeExecutableWithHint(
            {.path_or_name = *normalized_path, .executable_hint = data.image_name_hint});
    }
    const auto display_name = CanonicalizeExecutablePathOrName(DisplayName(data, normalized_path));
    const auto icon_key = normalized_path.value_or(std::string{});
    if (data.application_user_model_id.has_value() && !data.application_user_model_id->empty()) {
        return {.identity = MakeIdentity("package-app:" + *data.application_user_model_id,
                                         display_name, icon_key, IdentityKind::PackageApplication)};
    }
    if (data.package_family_name.has_value() && !data.package_family_name->empty()) {
        return {.identity = MakeIdentity("package-family:" + *data.package_family_name,
                                         display_name, icon_key, IdentityKind::PackageFamily)};
    }
    if (normalized_path.has_value()) {
        return {.identity = MakeIdentity("executable:" + *normalized_path, display_name,
                                         *normalized_path, IdentityKind::Executable)};
    }
    if (instance.pid == 0U) {
        return {.identity =
                    MakeIdentity("system:idle", "System Idle Process", {}, IdentityKind::System)};
    }
    if (instance.pid == 4U && EqualsAsciiCaseInsensitive(data.image_name_hint, "System")) {
        return {.identity = MakeIdentity("system:kernel", "System", {}, IdentityKind::System)};
    }
    return {.identity = MakeIdentity("unresolved:" + std::to_string(instance.pid) + ":" +
                                         std::to_string(instance.generation),
                                     display_name, {}, IdentityKind::Unresolved)};
}

} // namespace nfm::process
