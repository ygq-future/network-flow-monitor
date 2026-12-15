#include "network_flow_monitor/config/config_codec.h"

#include "network_flow_monitor/config/config_validation.h"

#include "yyjson.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace nfm::config {
namespace {

struct JsonDocDeleter {
    void operator()(yyjson_doc* d) const noexcept {
        yyjson_doc_free(d);
    }
};
struct JsonMutDeleter {
    void operator()(yyjson_mut_doc* d) const noexcept {
        yyjson_mut_doc_free(d);
    }
};
struct JsonBufDeleter {
    void operator()(char* b) const noexcept {
        std::free(b); // NOLINT(cppcoreguidelines-no-malloc)
    }
};

using UniqueDoc = std::unique_ptr<yyjson_doc, JsonDocDeleter>;
using UniqueMutDoc = std::unique_ptr<yyjson_mut_doc, JsonMutDeleter>;
using UniqueBuf = std::unique_ptr<char, JsonBufDeleter>;

constexpr std::array<std::string_view, 8> kUserRootKeys{
    "schema_version", "ranking",    "display", "interaction",
    "floating",       "appearance", "startup", "diagnostics"};
constexpr std::array<std::string_view, 3> kRankingKeys{"top_n", "window_ms", "excluded_programs"};
constexpr std::array<std::string_view, 12> kDisplayKeys{"refresh_interval_ms",
                                                        "speed_unit",
                                                        "show_upload",
                                                        "show_download",
                                                        "show_taskbar_monitor",
                                                        "show_taskbar_speed",
                                                        "show_taskbar_cpu_usage",
                                                        "show_taskbar_cpu_temp",
                                                        "show_taskbar_cpu_power",
                                                        "show_taskbar_memory_usage",
                                                        "show_taskbar_gpu_usage",
                                                        "show_taskbar_gpu_memory"};
constexpr std::array<std::string_view, 2> kInteractionKeys{"hover_delay_ms", "dismiss_delay_ms"};
constexpr std::array<std::string_view, 17> kFloatingKeys{"auto_hide_enabled",
                                                         "auto_hide_delay_ms",
                                                         "opacity_percent",
                                                         "blur_strength_percent",
                                                         "capsule_width_dip",
                                                         "capsule_height_dip",
                                                         "capsule_end_rounding_dip",
                                                         "capsule_rate_mapping",
                                                         "nfm_pinned",
                                                         "show_capsule_border",
                                                         "ignore_hover_when_fullscreen",
                                                         "hide_capsule_when_fullscreen",
                                                         "anchor_monitor_id",
                                                         "anchor_side",
                                                         "anchor_vertical_offset_dip",
                                                         "download_color_hex",
                                                         "upload_color_hex"};
constexpr std::array<std::string_view, 14> kDevFloatingKeys{"snap_distance_dip",
                                                            "auto_hide_enabled",
                                                            "auto_hide_delay_ms",
                                                            "reveal_strip_dip",
                                                            "opacity_percent",
                                                            "blur_strength_percent",
                                                            "capsule_width_dip",
                                                            "capsule_height_dip",
                                                            "capsule_end_rounding_dip",
                                                            "nfm_pinned",
                                                            "yield_topmost_when_fullscreen",
                                                            "anchor_monitor_id",
                                                            "anchor_side",
                                                            "anchor_vertical_offset_dip"};
constexpr std::array<std::string_view, 2> kAppearanceKeys{"language", "theme"};
constexpr std::array<std::string_view, 1> kStartupKeys{"ui_at_login"};
constexpr std::array<std::string_view, 1> kDiagnosticsKeys{"log_level"};

constexpr std::array<std::pair<std::string_view, SpeedUnit>, 3> kSpeedUnits{{
    {"auto", SpeedUnit::Auto},
    {"bytes", SpeedUnit::Bytes},
    {"bits", SpeedUnit::Bits},
}};
constexpr std::array<std::pair<std::string_view, LanguageMode>, 3> kLanguageModes{{
    {"system", LanguageMode::System},
    {"english", LanguageMode::English},
    {"simplified_chinese", LanguageMode::SimplifiedChinese},
}};
constexpr std::array<std::pair<std::string_view, ThemeMode>, 3> kThemeModes{{
    {"system", ThemeMode::System},
    {"light", ThemeMode::Light},
    {"dark", ThemeMode::Dark},
}};
constexpr std::array<std::pair<std::string_view, DockSide>, 2> kDockSides{{
    {"left", DockSide::Left},
    {"right", DockSide::Right},
}};
constexpr std::array<std::pair<std::string_view, CapsuleRateMapping>, 2> kRateMappings{{
    {"linear", CapsuleRateMapping::Linear},
    {"logarithmic", CapsuleRateMapping::Logarithmic},
}};
constexpr std::array<std::pair<std::string_view, LogLevel>, 4> kLogLevels{{
    {"off", LogLevel::Off},
    {"error", LogLevel::Error},
    {"info", LogLevel::Info},
    {"debug", LogLevel::Debug},
}};

ConfigError MakeErr(ConfigErrorCode code, std::string path, const char* detail) {
    return {.code = code,
            .field_path = std::move(path),
            .detail = detail != nullptr ? detail : "",
            .system_error = 0U};
}

ConfigLoadResult Fail(ConfigLoadStatus status, ConfigError err) {
    return {.config = DefaultAppConfig(), .status = status, .error = std::move(err)};
}

std::string_view JsonStr(yyjson_val* v) noexcept {
    return {yyjson_get_str(v), yyjson_get_len(v)};
}

bool Contains(std::span<const std::string_view> allowed, std::string_view key) noexcept {
    return std::ranges::find(allowed, key) != allowed.end();
}

std::optional<ConfigError> FindDuplicates(yyjson_val* root_obj, std::string_view root_prefix) {
    std::vector<std::pair<yyjson_val*, std::string>> stack;
    stack.emplace_back(root_obj, std::string{root_prefix});
    while (!stack.empty()) {
        auto [obj, prefix] = std::move(stack.back());
        stack.pop_back();
        std::unordered_set<std::string_view> seen;
        yyjson_obj_iter it{};
        if (!yyjson_obj_iter_init(obj, &it)) {
            continue;
        }
        while (auto* k = yyjson_obj_iter_next(&it)) {
            auto* v = yyjson_obj_iter_get_val(k);
            const auto ks = JsonStr(k);
            auto full = prefix.empty() ? std::string{ks} : (prefix + '.' + std::string{ks});
            if (!seen.insert(ks).second) {
                return MakeErr(ConfigErrorCode::DuplicateKey, std::move(full), "duplicate key");
            }
            if (yyjson_is_obj(v)) {
                stack.emplace_back(v, std::move(full));
            }
        }
    }
    return std::nullopt;
}

std::span<const std::string_view> AllowedGroupKeys(std::string_view group, bool dev) noexcept {
    if (group == "ranking") {
        return kRankingKeys;
    }
    if (group == "display") {
        return kDisplayKeys;
    }
    if (group == "interaction") {
        return kInteractionKeys;
    }
    if (group == "floating") {
        return dev ? std::span<const std::string_view>{kDevFloatingKeys}
                   : std::span<const std::string_view>{kFloatingKeys};
    }
    if (group == "appearance") {
        return kAppearanceKeys;
    }
    if (group == "startup") {
        return kStartupKeys;
    }
    if (group == "diagnostics") {
        return kDiagnosticsKeys;
    }
    return {};
}

std::optional<ConfigError> ValidateStructure(yyjson_val* root, bool dev) {
    yyjson_obj_iter it{};
    if (!yyjson_obj_iter_init(root, &it)) {
        return MakeErr(ConfigErrorCode::InvalidRoot, {}, "configuration root must be an object");
    }
    while (auto* k = yyjson_obj_iter_next(&it)) {
        auto* v = yyjson_obj_iter_get_val(k);
        const auto ks = JsonStr(k);
        if (!Contains(kUserRootKeys, ks)) {
            return MakeErr(ConfigErrorCode::UnknownKey, std::string{ks}, "unknown root key");
        }
        if (ks == "schema_version") {
            continue;
        }
        if (!yyjson_is_obj(v)) {
            return MakeErr(ConfigErrorCode::TypeMismatch, std::string{ks},
                           "group must be an object");
        }
        const auto allowed = AllowedGroupKeys(ks, dev);
        yyjson_obj_iter git{};
        static_cast<void>(yyjson_obj_iter_init(v, &git));
        while (auto* gk = yyjson_obj_iter_next(&git)) {
            const auto gks = JsonStr(gk);
            if (!Contains(allowed, gks)) {
                return MakeErr(ConfigErrorCode::UnknownKey,
                               std::string{ks} + '.' + std::string{gks}, "unknown key");
            }
        }
    }
    return std::nullopt;
}

struct UintRange {
    std::uint64_t lo{0U};
    std::uint64_t hi{0U};
};

struct MsRange {
    std::chrono::milliseconds lo{0};
    std::chrono::milliseconds hi{0};
};

struct ParserCtx {
    std::optional<ConfigError> err;
    bool complete{true};

    void read_bool(yyjson_val* g, const char* k, std::string_view path, bool& out,
                   bool optional = false) {
        if (err || g == nullptr) {
            return;
        }
        auto* v = yyjson_obj_get(g, k);
        if (v == nullptr) {
            if (!optional) {
                complete = false;
            }
            return;
        }
        if (!yyjson_is_bool(v)) {
            err = MakeErr(ConfigErrorCode::TypeMismatch, std::string{path}, "expected boolean");
            return;
        }
        out = yyjson_get_bool(v);
    }

    template <typename T>
    void read_uint(yyjson_val* g, const char* k, std::string_view path, UintRange range, T& out) {
        if (err || g == nullptr) {
            return;
        }
        auto* v = yyjson_obj_get(g, k);
        if (v == nullptr) {
            complete = false;
            return;
        }
        if (!yyjson_is_int(v)) {
            err = MakeErr(ConfigErrorCode::TypeMismatch, std::string{path}, "expected integer");
            return;
        }
        if (!yyjson_is_uint(v)) {
            err = MakeErr(ConfigErrorCode::OutOfRange, std::string{path}, "out of range");
            return;
        }
        const auto val = yyjson_get_uint(v);
        if (val < range.lo || val > range.hi) {
            err = MakeErr(ConfigErrorCode::OutOfRange, std::string{path}, "out of range");
            return;
        }
        out = static_cast<T>(val);
    }

    void read_ms(yyjson_val* g, const char* k, std::string_view path, MsRange range,
                 std::chrono::milliseconds& out) {
        auto tmp = static_cast<std::uint64_t>(out.count());
        read_uint(g, k, path,
                  {.lo = static_cast<std::uint64_t>(range.lo.count()),
                   .hi = static_cast<std::uint64_t>(range.hi.count())},
                  tmp);
        if (!err && yyjson_obj_get(g, k) != nullptr) {
            out = std::chrono::milliseconds{tmp};
        }
    }

    template <typename Enum, std::size_t N>
    void read_enum(yyjson_val* g, const char* k, std::string_view path,
                   const std::array<std::pair<std::string_view, Enum>, N>& table, Enum& out,
                   bool optional = false) {
        if (err || g == nullptr) {
            return;
        }
        auto* v = yyjson_obj_get(g, k);
        if (v == nullptr) {
            if (!optional) {
                complete = false;
            }
            return;
        }
        if (!yyjson_is_str(v)) {
            err = MakeErr(ConfigErrorCode::TypeMismatch, std::string{path}, "expected string");
            return;
        }
        const auto sv = JsonStr(v);
        for (const auto& [name, val] : table) {
            if (sv == name) {
                out = val;
                return;
            }
        }
        err = MakeErr(ConfigErrorCode::InvalidEnum, std::string{path}, "unknown enum value");
    }

    yyjson_val* group(yyjson_val* root, const char* name) {
        auto* g = yyjson_obj_get(root, name);
        if (g == nullptr) {
            complete = false;
        }
        return g;
    }
};

template <typename Enum, std::size_t N>
std::string_view EnumToText(const std::array<std::pair<std::string_view, Enum>, N>& table,
                            Enum val) noexcept {
    for (const auto& [name, e] : table) {
        if (e == val) {
            return name;
        }
    }
    return {};
}

bool AddStr(yyjson_mut_doc* doc, yyjson_mut_val* obj, const char* k, std::string_view v) noexcept {
    return yyjson_mut_obj_add_strn(doc, obj, k, v.data(), v.size());
}

} // namespace

bool ConfigJsonResult::ok() const noexcept {
    return !error.has_value();
}

ConfigLoadResult ParseConfigJson(std::string_view json, ConfigDocumentKind /*kind*/) {
    const UniqueDoc doc{yyjson_read(json.data(), json.size(), YYJSON_READ_NOFLAG)};
    if (!doc) {
        return Fail(ConfigLoadStatus::Damaged,
                    MakeErr(ConfigErrorCode::ParseFailed, {}, "malformed JSON or invalid UTF-8"));
    }
    auto* root = yyjson_doc_get_root(doc.get());
    if (!yyjson_is_obj(root)) {
        return Fail(ConfigLoadStatus::Damaged,
                    MakeErr(ConfigErrorCode::InvalidRoot, {}, "root must be an object"));
    }
    if (auto err = FindDuplicates(root, {})) {
        return Fail(ConfigLoadStatus::Damaged, std::move(*err));
    }
    auto* schema = yyjson_obj_get(root, "schema_version");
    if (schema == nullptr) {
        return Fail(ConfigLoadStatus::Damaged,
                    MakeErr(ConfigErrorCode::MissingSchemaVersion, "schema_version",
                            "schema_version is required"));
    }
    if (!yyjson_is_uint(schema)) {
        return Fail(ConfigLoadStatus::Damaged,
                    MakeErr(ConfigErrorCode::InvalidSchemaVersion, "schema_version",
                            "schema_version must be an unsigned integer"));
    }
    const auto ver = yyjson_get_uint(schema);
    if (ver == 0U) {
        return Fail(ConfigLoadStatus::UnsupportedLegacyVersion,
                    MakeErr(ConfigErrorCode::InvalidSchemaVersion, "schema_version",
                            "unsupported legacy schema"));
    }
    if (ver > kCurrentSchemaVersion) {
        return Fail(ConfigLoadStatus::FutureVersion,
                    MakeErr(ConfigErrorCode::InvalidSchemaVersion, "schema_version",
                            "newer schema version"));
    }
    const bool dev_schema = (ver == 1U);
    if (auto err = ValidateStructure(root, dev_schema)) {
        return Fail(ConfigLoadStatus::Damaged, std::move(*err));
    }
    if (dev_schema) {
        return Fail(ConfigLoadStatus::ReplaceableDevelopmentVersion,
                    MakeErr(ConfigErrorCode::InvalidSchemaVersion, "schema_version",
                            "pre-release schema replaced with defaults"));
    }

    auto cfg = DefaultAppConfig();
    ParserCtx ctx{};

    if (auto* g = ctx.group(root, "ranking")) {
        ctx.read_uint(g, "top_n", "ranking.top_n", {.lo = kMinimumTopN, .hi = kMaximumTopN},
                      cfg.ranking.top_n);
        ctx.read_ms(g, "window_ms", "ranking.window_ms",
                    {.lo = kMinimumRankingWindow, .hi = kMaximumRankingWindow}, cfg.ranking.window);
        if (!ctx.err) {
            if (auto* arr = yyjson_obj_get(g, "excluded_programs"); arr != nullptr) {
                if (!yyjson_is_arr(arr)) {
                    ctx.err = MakeErr(ConfigErrorCode::TypeMismatch, "ranking.excluded_programs",
                                      "expected array");
                } else if (yyjson_arr_size(arr) > kMaximumExcludedPrograms) {
                    ctx.err = MakeErr(ConfigErrorCode::OutOfRange, "ranking.excluded_programs",
                                      "too many excluded programs");
                } else {
                    cfg.ranking.excluded_programs.clear();
                    std::size_t idx = 0U;
                    std::size_t max_i = 0U;
                    yyjson_val* el = nullptr;
                    yyjson_arr_foreach(arr, idx, max_i, el) {
                        if (!yyjson_is_str(el)) {
                            ctx.err = MakeErr(ConfigErrorCode::TypeMismatch,
                                              "ranking.excluded_programs", "expected string");
                            break;
                        }
                        const auto sv = JsonStr(el);
                        if (sv.empty() || sv.size() > kMaximumExcludedProgramBytes) {
                            ctx.err = MakeErr(ConfigErrorCode::OutOfRange,
                                              "ranking.excluded_programs", "invalid item length");
                            break;
                        }
                        cfg.ranking.excluded_programs.emplace_back(sv);
                    }
                }
            }
        }
    }
    if (auto* g = ctx.group(root, "display")) {
        ctx.read_ms(g, "refresh_interval_ms", "display.refresh_interval_ms",
                    {.lo = kMinimumRefreshInterval, .hi = kMaximumRefreshInterval},
                    cfg.display.refresh_interval);
        ctx.read_enum(g, "speed_unit", "display.speed_unit", kSpeedUnits, cfg.display.speed_unit);
        ctx.read_bool(g, "show_upload", "display.show_upload", cfg.display.show_upload);
        ctx.read_bool(g, "show_download", "display.show_download", cfg.display.show_download);
        ctx.read_bool(g, "show_taskbar_monitor", "display.show_taskbar_monitor",
                      cfg.display.show_taskbar_monitor, true);
        ctx.read_bool(g, "show_taskbar_speed", "display.show_taskbar_speed",
                      cfg.display.show_taskbar_speed);
        ctx.read_bool(g, "show_taskbar_cpu_usage", "display.show_taskbar_cpu_usage",
                      cfg.display.show_taskbar_cpu_usage, true);
        ctx.read_bool(g, "show_taskbar_cpu_temp", "display.show_taskbar_cpu_temp",
                      cfg.display.show_taskbar_cpu_temp, true);
        ctx.read_bool(g, "show_taskbar_cpu_power", "display.show_taskbar_cpu_power",
                      cfg.display.show_taskbar_cpu_power, true);
        ctx.read_bool(g, "show_taskbar_memory_usage", "display.show_taskbar_memory_usage",
                      cfg.display.show_taskbar_memory_usage, true);
        ctx.read_bool(g, "show_taskbar_gpu_usage", "display.show_taskbar_gpu_usage",
                      cfg.display.show_taskbar_gpu_usage, true);
        ctx.read_bool(g, "show_taskbar_gpu_memory", "display.show_taskbar_gpu_memory",
                      cfg.display.show_taskbar_gpu_memory, true);
    }
    if (auto* g = ctx.group(root, "interaction")) {
        ctx.read_ms(g, "hover_delay_ms", "interaction.hover_delay_ms",
                    {.lo = kMinimumHoverDelay, .hi = kMaximumHoverDelay},
                    cfg.interaction.hover_delay);
        ctx.read_ms(g, "dismiss_delay_ms", "interaction.dismiss_delay_ms",
                    {.lo = kMinimumDismissDelay, .hi = kMaximumDismissDelay},
                    cfg.interaction.dismiss_delay);
    }
    if (auto* g = ctx.group(root, "floating")) {
        ctx.read_bool(g, "auto_hide_enabled", "floating.auto_hide_enabled",
                      cfg.floating.auto_hide_enabled);
        ctx.read_ms(g, "auto_hide_delay_ms", "floating.auto_hide_delay_ms",
                    {.lo = kMinimumAutoHideDelay, .hi = kMaximumAutoHideDelay},
                    cfg.floating.auto_hide_delay);
        ctx.read_uint(g, "opacity_percent", "floating.opacity_percent",
                      {.lo = kMinimumOpacityPercent, .hi = kMaximumOpacityPercent},
                      cfg.floating.opacity_percent);
        ctx.read_uint(g, "blur_strength_percent", "floating.blur_strength_percent",
                      {.lo = kMinimumBlurStrengthPercent, .hi = kMaximumBlurStrengthPercent},
                      cfg.floating.blur_strength_percent);
        ctx.read_uint(g, "capsule_width_dip", "floating.capsule_width_dip",
                      {.lo = static_cast<std::uint64_t>(kMinimumCapsuleWidthDip),
                       .hi = static_cast<std::uint64_t>(kMaximumCapsuleWidthDip)},
                      cfg.floating.capsule_width_dip);
        ctx.read_uint(g, "capsule_height_dip", "floating.capsule_height_dip",
                      {.lo = static_cast<std::uint64_t>(kMinimumCapsuleHeightDip),
                       .hi = static_cast<std::uint64_t>(kMaximumCapsuleHeightDip)},
                      cfg.floating.capsule_height_dip);
        ctx.read_uint(g, "capsule_end_rounding_dip", "floating.capsule_end_rounding_dip",
                      {.lo = static_cast<std::uint64_t>(kMinimumCapsuleEndRoundingDip),
                       .hi = static_cast<std::uint64_t>(kMaximumCapsuleEndRoundingDip)},
                      cfg.floating.capsule_end_rounding_dip);
        ctx.read_enum(g, "capsule_rate_mapping", "floating.capsule_rate_mapping", kRateMappings,
                      cfg.floating.capsule_rate_mapping, true);
        ctx.read_bool(g, "nfm_pinned", "floating.nfm_pinned", cfg.floating.nfm_pinned);
        ctx.read_bool(g, "show_capsule_border", "floating.show_capsule_border",
                      cfg.floating.show_capsule_border, true);
        ctx.read_bool(g, "ignore_hover_when_fullscreen", "floating.ignore_hover_when_fullscreen",
                      cfg.floating.ignore_hover_when_fullscreen);
        ctx.read_bool(g, "hide_capsule_when_fullscreen", "floating.hide_capsule_when_fullscreen",
                      cfg.floating.hide_capsule_when_fullscreen);
        if (!ctx.err) {
            if (auto* mon = yyjson_obj_get(g, "anchor_monitor_id"); mon == nullptr) {
                ctx.complete = false;
            } else if (!yyjson_is_str(mon)) {
                ctx.err = MakeErr(ConfigErrorCode::TypeMismatch, "floating.anchor_monitor_id",
                                  "expected string");
            } else if (const auto sv = JsonStr(mon); sv.size() > kMaximumMonitorIdentifierBytes) {
                ctx.err = MakeErr(ConfigErrorCode::OutOfRange, "floating.anchor_monitor_id",
                                  "monitor identifier too long");
            } else {
                cfg.floating.anchor_monitor_id.fill('\0');
                std::ranges::copy(sv, cfg.floating.anchor_monitor_id.begin());
            }
        }
        ctx.read_enum(g, "anchor_side", "floating.anchor_side", kDockSides,
                      cfg.floating.anchor_side);
        ctx.read_uint(g, "anchor_vertical_offset_dip", "floating.anchor_vertical_offset_dip",
                      {.lo = 0U, .hi = 100000U}, cfg.floating.anchor_vertical_offset_dip);
        auto read_hex = [&](const char* k, std::string_view path,
                            std::array<char, kMaximumColorHexBytes + 1U>& dst) {
            if (ctx.err) {
                return;
            }
            if (auto* v = yyjson_obj_get(g, k); v != nullptr) {
                if (!yyjson_is_str(v)) {
                    ctx.err = MakeErr(ConfigErrorCode::TypeMismatch, std::string{path},
                                      "expected string");
                } else if (const auto sv = JsonStr(v); sv.size() == 7U && sv.front() == '#') {
                    dst.fill('\0');
                    std::ranges::copy(sv, dst.begin());
                }
            }
        };
        read_hex("download_color_hex", "floating.download_color_hex",
                 cfg.floating.download_color_hex);
        read_hex("upload_color_hex", "floating.upload_color_hex", cfg.floating.upload_color_hex);
    }
    if (auto* g = ctx.group(root, "appearance")) {
        ctx.read_enum(g, "language", "appearance.language", kLanguageModes,
                      cfg.appearance.language);
        ctx.read_enum(g, "theme", "appearance.theme", kThemeModes, cfg.appearance.theme);
    }
    if (auto* g = ctx.group(root, "startup")) {
        ctx.read_bool(g, "ui_at_login", "startup.ui_at_login", cfg.startup.ui_at_login);
    }
    if (auto* g = ctx.group(root, "diagnostics")) {
        ctx.read_enum(g, "log_level", "diagnostics.log_level", kLogLevels,
                      cfg.diagnostics.log_level);
    }

    if (ctx.err) {
        return Fail(ConfigLoadStatus::Damaged, std::move(*ctx.err));
    }
    return {.config = cfg,
            .status =
                ctx.complete ? ConfigLoadStatus::Loaded : ConfigLoadStatus::LoadedWithDefaults,
            .error = std::nullopt};
}

ConfigJsonResult SerializeConfigJson(const AppConfig& config, ConfigDocumentKind /*kind*/) {
    if (const auto val = ValidateAppConfig(config); !val.ok()) {
        const auto& iss = val.issues.front();
        return {.error =
                    MakeErr(iss.code == ConfigIssueCode::InvalidEnum ? ConfigErrorCode::InvalidEnum
                                                                     : ConfigErrorCode::OutOfRange,
                            iss.field_path, "invalid configuration value")};
    }

    const UniqueMutDoc doc{yyjson_mut_doc_new(nullptr)};
    auto* root = doc ? yyjson_mut_obj(doc.get()) : nullptr;
    if (!doc || root == nullptr) {
        return {.error = MakeErr(ConfigErrorCode::WriteFailed, {}, "cannot allocate JSON doc")};
    }
    yyjson_mut_doc_set_root(doc.get(), root);
    auto* d = doc.get();

    bool ok = yyjson_mut_obj_add_uint(d, root, "schema_version", config.schema_version);
    if (auto* g = yyjson_mut_obj_add_obj(d, root, "ranking")) {
        ok = ok && yyjson_mut_obj_add_uint(d, g, "top_n", config.ranking.top_n) &&
             yyjson_mut_obj_add_sint(d, g, "window_ms", config.ranking.window.count());
        if (auto* arr = yyjson_mut_obj_add_arr(d, g, "excluded_programs")) {
            for (const auto& item : config.ranking.excluded_programs) {
                ok = ok && yyjson_mut_arr_add_strn(d, arr, item.data(), item.size());
            }
        } else {
            ok = false;
        }
    } else {
        ok = false;
    }
    if (auto* g = yyjson_mut_obj_add_obj(d, root, "display")) {
        ok = ok &&
             yyjson_mut_obj_add_sint(d, g, "refresh_interval_ms",
                                     config.display.refresh_interval.count()) &&
             AddStr(d, g, "speed_unit", EnumToText(kSpeedUnits, config.display.speed_unit)) &&
             yyjson_mut_obj_add_bool(d, g, "show_upload", config.display.show_upload) &&
             yyjson_mut_obj_add_bool(d, g, "show_download", config.display.show_download) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_monitor",
                                     config.display.show_taskbar_monitor) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_speed",
                                     config.display.show_taskbar_speed) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_cpu_usage",
                                     config.display.show_taskbar_cpu_usage) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_cpu_temp",
                                     config.display.show_taskbar_cpu_temp) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_cpu_power",
                                     config.display.show_taskbar_cpu_power) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_memory_usage",
                                     config.display.show_taskbar_memory_usage) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_gpu_usage",
                                     config.display.show_taskbar_gpu_usage) &&
             yyjson_mut_obj_add_bool(d, g, "show_taskbar_gpu_memory",
                                     config.display.show_taskbar_gpu_memory);
    } else {
        ok = false;
    }
    if (auto* g = yyjson_mut_obj_add_obj(d, root, "interaction")) {
        ok = ok &&
             yyjson_mut_obj_add_sint(d, g, "hover_delay_ms",
                                     config.interaction.hover_delay.count()) &&
             yyjson_mut_obj_add_sint(d, g, "dismiss_delay_ms",
                                     config.interaction.dismiss_delay.count());
    } else {
        ok = false;
    }
    if (auto* g = yyjson_mut_obj_add_obj(d, root, "floating")) {
        ok =
            ok &&
            yyjson_mut_obj_add_bool(d, g, "auto_hide_enabled", config.floating.auto_hide_enabled) &&
            yyjson_mut_obj_add_sint(d, g, "auto_hide_delay_ms",
                                    config.floating.auto_hide_delay.count()) &&
            yyjson_mut_obj_add_uint(d, g, "opacity_percent", config.floating.opacity_percent) &&
            yyjson_mut_obj_add_uint(d, g, "blur_strength_percent",
                                    config.floating.blur_strength_percent) &&
            yyjson_mut_obj_add_sint(d, g, "capsule_width_dip", config.floating.capsule_width_dip) &&
            yyjson_mut_obj_add_sint(d, g, "capsule_height_dip",
                                    config.floating.capsule_height_dip) &&
            yyjson_mut_obj_add_sint(d, g, "capsule_end_rounding_dip",
                                    config.floating.capsule_end_rounding_dip) &&
            AddStr(d, g, "capsule_rate_mapping",
                   EnumToText(kRateMappings, config.floating.capsule_rate_mapping)) &&
            yyjson_mut_obj_add_bool(d, g, "nfm_pinned", config.floating.nfm_pinned) &&
            yyjson_mut_obj_add_bool(d, g, "show_capsule_border",
                                    config.floating.show_capsule_border) &&
            yyjson_mut_obj_add_bool(d, g, "ignore_hover_when_fullscreen",
                                    config.floating.ignore_hover_when_fullscreen) &&
            yyjson_mut_obj_add_bool(d, g, "hide_capsule_when_fullscreen",
                                    config.floating.hide_capsule_when_fullscreen) &&
            AddStr(d, g, "anchor_monitor_id",
                   std::string_view{config.floating.anchor_monitor_id.data()}) &&
            AddStr(d, g, "anchor_side", EnumToText(kDockSides, config.floating.anchor_side)) &&
            yyjson_mut_obj_add_sint(d, g, "anchor_vertical_offset_dip",
                                    config.floating.anchor_vertical_offset_dip) &&
            AddStr(d, g, "download_color_hex",
                   std::string_view{config.floating.download_color_hex.data()}) &&
            AddStr(d, g, "upload_color_hex",
                   std::string_view{config.floating.upload_color_hex.data()});
    } else {
        ok = false;
    }
    if (auto* g = yyjson_mut_obj_add_obj(d, root, "appearance")) {
        ok = ok &&
             AddStr(d, g, "language", EnumToText(kLanguageModes, config.appearance.language)) &&
             AddStr(d, g, "theme", EnumToText(kThemeModes, config.appearance.theme));
    } else {
        ok = false;
    }
    if (auto* g = yyjson_mut_obj_add_obj(d, root, "startup")) {
        ok = ok && yyjson_mut_obj_add_bool(d, g, "ui_at_login", config.startup.ui_at_login);
    } else {
        ok = false;
    }
    if (auto* g = yyjson_mut_obj_add_obj(d, root, "diagnostics")) {
        ok = ok && AddStr(d, g, "log_level", EnumToText(kLogLevels, config.diagnostics.log_level));
    } else {
        ok = false;
    }
    if (!ok) {
        return {.error = MakeErr(ConfigErrorCode::WriteFailed, {}, "cannot build JSON document")};
    }

    std::size_t len = 0U;
    const UniqueBuf buf{yyjson_mut_write(d, YYJSON_WRITE_PRETTY_TWO_SPACES, &len)};
    if (!buf) {
        return {.error = MakeErr(ConfigErrorCode::WriteFailed, {}, "cannot encode JSON document")};
    }
    std::string out{buf.get(), len};
    if (out.empty() || out.back() != '\n') {
        out.push_back('\n');
    }
    return {.json = std::move(out), .error = std::nullopt};
}

} // namespace nfm::config
