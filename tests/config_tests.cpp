#include "network_flow_monitor/config/app_config.h"
#include "network_flow_monitor/config/config_codec.h"
#include "network_flow_monitor/config/config_paths.h"
#include "network_flow_monitor/config/config_store.h"
#include "network_flow_monitor/config/config_validation.h"

#include <windows.h>

#include "support/test_context.h"
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

using nfm::config::AppConfig;
using nfm::config::CapsuleRateMapping;
using nfm::config::ConfigDocumentKind;
using nfm::config::ConfigErrorCode;
using nfm::config::ConfigIssue;
using nfm::config::ConfigIssueCode;
using nfm::config::ConfigLoadStatus;
using nfm::config::DefaultAppConfig;
using nfm::config::LanguageMode;
using nfm::config::LoadConfigFile;
using nfm::config::LogLevel;
using nfm::config::ParseConfigJson;
using nfm::config::SaveConfigFile;
using nfm::config::SerializeConfigJson;
using nfm::config::SpeedUnit;
using nfm::config::ThemeMode;
using nfm::config::ValidateAppConfig;
using nfm::test::TestContext;

constexpr std::string_view kCompleteUserJson = R"json({
  "schema_version": 2,
  "ranking": {"top_n": 7, "window_ms": 1750, "excluded_programs": ["mihomo-multi.exe", "clash.exe"]},
  "display": {"refresh_interval_ms": 250, "speed_unit": "bits", "show_upload": false, "show_download": true, "show_taskbar_monitor": false, "show_taskbar_speed": true, "show_taskbar_cpu_usage": true, "show_taskbar_cpu_temp": false, "show_taskbar_cpu_power": true, "show_taskbar_memory_usage": true, "show_taskbar_gpu_usage": false, "show_taskbar_gpu_memory": true},
  "interaction": {"hover_delay_ms": 100, "dismiss_delay_ms": 200},
  "floating": {"auto_hide_enabled": false, "auto_hide_delay_ms": 300, "opacity_percent": 85, "blur_strength_percent": 75, "capsule_width_dip": 12, "capsule_height_dip": 96, "capsule_end_rounding_dip": 6, "nfm_pinned": true, "ignore_hover_when_fullscreen": false, "hide_capsule_when_fullscreen": true, "anchor_monitor_id": "DISPLAY-1", "anchor_side": "left", "anchor_vertical_offset_dip": 72},
  "appearance": {"language": "simplified_chinese", "theme": "dark"},
  "startup": {"ui_at_login": true},
  "diagnostics": {"log_level": "debug"}
})json";

struct ErrorCase {
    std::string_view json;
    ConfigLoadStatus status;
    ConfigErrorCode code;
    std::string_view path;
    std::string_view name;
};

void CheckError(TestContext& ctx, const ErrorCase& c) {
    const auto r = ParseConfigJson(c.json, ConfigDocumentKind::User);
    ctx.Check(r.status == c.status, c.name);
    ctx.Check(r.error && r.error->code == c.code && r.error->field_path == c.path, c.name);
}

void CheckInvalidRange(TestContext& ctx, const AppConfig& cfg, std::string_view path,
                       std::string_view name) {
    const auto r = ValidateAppConfig(cfg);
    ctx.Check(!r.ok() && !r.issues.empty() &&
                  r.issues.front() == ConfigIssue{.code = ConfigIssueCode::OutOfRange,
                                                  .field_path = std::string{path}},
              name);
}

std::string FieldDoc(std::string_view grp, std::string_view fld, std::int64_t val) {
    return R"json({"schema_version":2,")json" + std::string{grp} + R"json(":{")json" +
           std::string{fld} + R"json(":)json" + std::to_string(val) + "}}";
}

void CheckModelDefaultsAndRanges(TestContext& ctx) {
    using namespace std::chrono_literals;
    const auto def = DefaultAppConfig();
    ctx.Check(def.schema_version == nfm::config::kCurrentSchemaVersion && def.ranking.top_n == 5U &&
                  def.ranking.window == 2000ms && def.display.refresh_interval == 500ms &&
                  def.display.speed_unit == SpeedUnit::Auto && def.display.show_upload &&
                  def.display.show_download && !def.display.show_taskbar_speed &&
                  def.display.show_taskbar_monitor &&
                  !nfm::config::IsTaskbarMonitorActive(def.display) &&
                  !def.display.show_taskbar_cpu_usage && !def.display.show_taskbar_cpu_temp &&
                  !def.display.show_taskbar_cpu_power && !def.display.show_taskbar_memory_usage &&
                  !def.display.show_taskbar_gpu_usage && !def.display.show_taskbar_gpu_memory,
              "default ranking and display");
    ctx.Check(
        def.interaction.hover_delay == 350ms && def.interaction.dismiss_delay == 250ms &&
            def.floating.auto_hide_enabled && def.floating.auto_hide_delay == 500ms &&
            def.floating.opacity_percent == 92U && def.floating.blur_strength_percent == 60U &&
            def.floating.ignore_hover_when_fullscreen &&
            !def.floating.hide_capsule_when_fullscreen && def.floating.capsule_width_dip == 10 &&
            def.floating.capsule_height_dip == 64 && def.floating.capsule_end_rounding_dip == 5 &&
            def.floating.capsule_rate_mapping == CapsuleRateMapping::Logarithmic &&
            nfm::config::EffectiveCapsuleEndRoundingDip(def.floating) == 5 &&
            def.appearance.language == LanguageMode::English &&
            def.appearance.theme == ThemeMode::System && !def.startup.ui_at_login &&
            def.diagnostics.log_level == LogLevel::Info && ValidateAppConfig(def).ok(),
        "default interaction, floating, appearance, startup, diagnostics");

    auto check_bound = [&](auto setter, auto min_v, auto max_v, auto lo_v, auto hi_v,
                           std::string_view path) {
        auto c = DefaultAppConfig();
        setter(c, min_v);
        ctx.Check(ValidateAppConfig(c).ok(), path);
        setter(c, max_v);
        ctx.Check(ValidateAppConfig(c).ok(), path);
        setter(c, lo_v);
        CheckInvalidRange(ctx, c, path, path);
        setter(c, hi_v);
        CheckInvalidRange(ctx, c, path, path);
    };
    check_bound([](AppConfig& c, std::uint8_t v) { c.ranking.top_n = v; }, std::uint8_t{1},
                std::uint8_t{20}, std::uint8_t{0}, std::uint8_t{21}, "ranking.top_n");
    check_bound([](AppConfig& c, std::chrono::milliseconds v) { c.ranking.window = v; }, 500ms,
                10000ms, 499ms, 10001ms, "ranking.window_ms");
    check_bound([](AppConfig& c, std::chrono::milliseconds v) { c.display.refresh_interval = v; },
                100ms, 5000ms, 99ms, 5001ms, "display.refresh_interval_ms");
    check_bound([](AppConfig& c, std::chrono::milliseconds v) { c.interaction.hover_delay = v; },
                0ms, 2000ms, -1ms, 2001ms, "interaction.hover_delay_ms");
    check_bound([](AppConfig& c, std::chrono::milliseconds v) { c.interaction.dismiss_delay = v; },
                0ms, 2000ms, -1ms, 2001ms, "interaction.dismiss_delay_ms");
    check_bound([](AppConfig& c, std::chrono::milliseconds v) { c.floating.auto_hide_delay = v; },
                0ms, 5000ms, -1ms, 5001ms, "floating.auto_hide_delay_ms");
    check_bound([](AppConfig& c, std::int32_t v) { c.floating.capsule_end_rounding_dip = v; }, 0,
                12, -1, 13, "floating.capsule_end_rounding_dip");

    auto c = DefaultAppConfig();
    c.ranking.window = 500ms;
    c.display.refresh_interval = 5000ms;
    ctx.Check(ValidateAppConfig(c).ok(), "window may be shorter than refresh");
    c = DefaultAppConfig();
    c.floating.opacity_percent = 101U;
    CheckInvalidRange(ctx, c, "floating.opacity_percent", "opacity > 100");
    c = DefaultAppConfig();
    c.floating.blur_strength_percent = 101U;
    CheckInvalidRange(ctx, c, "floating.blur_strength_percent", "blur > 100");
    c = DefaultAppConfig();
    c.floating.capsule_width_dip = 7;
    CheckInvalidRange(ctx, c, "floating.capsule_width_dip", "capsule width < 8");
    c = DefaultAppConfig();
    c.floating.capsule_height_dip = 161;
    CheckInvalidRange(ctx, c, "floating.capsule_height_dip", "capsule height > 160");
    c = DefaultAppConfig();
    c.floating.capsule_width_dip = 8;
    c.floating.capsule_end_rounding_dip = 10;
    ctx.Check(nfm::config::EffectiveCapsuleEndRoundingDip(c.floating) == 4, "rounding capped");
}

void CheckCodec(TestContext& ctx) {
    auto bad_utf8 = std::string{R"json({"schema_version":2,"diagnostics":{"log_level":")json"};
    bad_utf8.push_back(static_cast<char>(0xFF));
    bad_utf8 += "\"}}";

    const std::array<ErrorCase, 16> errs{{
        {"{}", ConfigLoadStatus::Damaged, ConfigErrorCode::MissingSchemaVersion, "schema_version",
         "missing schema"},
        {"[]", ConfigLoadStatus::Damaged, ConfigErrorCode::InvalidRoot, "", "array root"},
        {"{", ConfigLoadStatus::Damaged, ConfigErrorCode::ParseFailed, "", "malformed JSON"},
        {bad_utf8, ConfigLoadStatus::Damaged, ConfigErrorCode::ParseFailed, "", "invalid UTF-8"},
        {R"({"schema_version":2,"ranking":{"top_n":5,"top_n":6}})", ConfigLoadStatus::Damaged,
         ConfigErrorCode::DuplicateKey, "ranking.top_n", "duplicate key"},
        {R"({"schema_version":2,"mystery":{}})", ConfigLoadStatus::Damaged,
         ConfigErrorCode::UnknownKey, "mystery", "unknown root key"},
        {R"({"schema_version":2,"ranking":{"mystery":5}})", ConfigLoadStatus::Damaged,
         ConfigErrorCode::UnknownKey, "ranking.mystery", "unknown group key"},
        {R"({"schema_version":2,"service":{"start_type":"manual"}})", ConfigLoadStatus::Damaged,
         ConfigErrorCode::UnknownKey, "service", "service group rejected"},
        {R"({"schema_version":2,"ranking":{"top_n":"5"}})", ConfigLoadStatus::Damaged,
         ConfigErrorCode::TypeMismatch, "ranking.top_n", "wrong scalar type"},
        {R"({"schema_version":0})", ConfigLoadStatus::UnsupportedLegacyVersion,
         ConfigErrorCode::InvalidSchemaVersion, "schema_version", "legacy schema"},
        {R"({"schema_version":1,"floating":{"snap_distance_dip":20,"reveal_strip_dip":6}})",
         ConfigLoadStatus::ReplaceableDevelopmentVersion, ConfigErrorCode::InvalidSchemaVersion,
         "schema_version", "dev schema"},
        {R"({"schema_version":3})", ConfigLoadStatus::FutureVersion,
         ConfigErrorCode::InvalidSchemaVersion, "schema_version", "future schema"},
        {R"({"schema_version":1.0})", ConfigLoadStatus::Damaged,
         ConfigErrorCode::InvalidSchemaVersion, "schema_version", "float schema"},
        {R"({"schema_version":4294967296})", ConfigLoadStatus::FutureVersion,
         ConfigErrorCode::InvalidSchemaVersion, "schema_version", "schema > uint32"},
        {R"({"schema_version":2,"display":{"speed_unit":"packets"}})", ConfigLoadStatus::Damaged,
         ConfigErrorCode::InvalidEnum, "display.speed_unit", "invalid speed unit"},
        {R"({"schema_version":2,"floating":{"capsule_rate_mapping":"cubic"}})",
         ConfigLoadStatus::Damaged, ConfigErrorCode::InvalidEnum, "floating.capsule_rate_mapping",
         "invalid rate mapping"},
    }};
    for (const auto& e : errs) {
        CheckError(ctx, e);
    }

    const auto partial =
        ParseConfigJson(R"({"schema_version":2,"ranking":{"top_n":6}})", ConfigDocumentKind::User);
    ctx.Check(partial.status == ConfigLoadStatus::LoadedWithDefaults &&
                  partial.config.ranking.top_n == 6U &&
                  partial.config.ranking.window == std::chrono::milliseconds{2000},
              "partial config overlays defaults");
    const auto legacy_disp = ParseConfigJson(
        R"({"schema_version":2,"display":{"show_taskbar_speed":true}})", ConfigDocumentKind::User);
    ctx.Check(legacy_disp.status == ConfigLoadStatus::LoadedWithDefaults &&
                  legacy_disp.config.display.show_taskbar_monitor,
              "missing master switch keeps default");

    for (const auto* u : {"auto", "bytes", "bits"}) {
        ctx.Check(!ParseConfigJson(std::string{R"({"schema_version":2,"display":{"speed_unit":")"} +
                                       u + R"("}})",
                                   ConfigDocumentKind::User)
                       .error,
                  "valid speed unit");
    }
    for (const auto* lv : {"off", "error", "info", "debug"}) {
        ctx.Check(
            !ParseConfigJson(std::string{R"({"schema_version":2,"diagnostics":{"log_level":")"} +
                                 lv + R"("}})",
                             ConfigDocumentKind::User)
                 .error,
            "valid log level");
    }
    for (const auto* m : {"linear", "logarithmic"}) {
        ctx.Check(!ParseConfigJson(
                       std::string{R"({"schema_version":2,"floating":{"capsule_rate_mapping":")"} +
                           m + R"("}})",
                       ConfigDocumentKind::User)
                       .error,
                  "valid rate mapping");
    }

    struct NumCase {
        std::string_view grp;
        std::string_view fld;
        std::int64_t lo;
        std::int64_t hi;
        std::string_view path;
    };
    constexpr std::array<NumCase, 11> nums{{
        {"ranking", "top_n", 1, 20, "ranking.top_n"},
        {"ranking", "window_ms", 500, 10000, "ranking.window_ms"},
        {"display", "refresh_interval_ms", 100, 5000, "display.refresh_interval_ms"},
        {"interaction", "hover_delay_ms", 0, 2000, "interaction.hover_delay_ms"},
        {"interaction", "dismiss_delay_ms", 0, 2000, "interaction.dismiss_delay_ms"},
        {"floating", "auto_hide_delay_ms", 0, 5000, "floating.auto_hide_delay_ms"},
        {"floating", "opacity_percent", 0, 100, "floating.opacity_percent"},
        {"floating", "blur_strength_percent", 0, 100, "floating.blur_strength_percent"},
        {"floating", "capsule_width_dip", 8, 24, "floating.capsule_width_dip"},
        {"floating", "capsule_height_dip", 40, 160, "floating.capsule_height_dip"},
        {"floating", "capsule_end_rounding_dip", 0, 12, "floating.capsule_end_rounding_dip"},
    }};
    for (const auto& n : nums) {
        ctx.Check(!ParseConfigJson(FieldDoc(n.grp, n.fld, n.lo), ConfigDocumentKind::User).error,
                  n.path);
        ctx.Check(!ParseConfigJson(FieldDoc(n.grp, n.fld, n.hi), ConfigDocumentKind::User).error,
                  n.path);
        CheckError(ctx, {FieldDoc(n.grp, n.fld, n.lo - 1), ConfigLoadStatus::Damaged,
                         ConfigErrorCode::OutOfRange, n.path, n.path});
        CheckError(ctx, {FieldDoc(n.grp, n.fld, n.hi + 1), ConfigLoadStatus::Damaged,
                         ConfigErrorCode::OutOfRange, n.path, n.path});
    }
    CheckError(ctx, {FieldDoc("ranking", "top_n", 256), ConfigLoadStatus::Damaged,
                     ConfigErrorCode::OutOfRange, "ranking.top_n", "uint8 narrowing"});

    const auto u = ParseConfigJson(kCompleteUserJson, ConfigDocumentKind::User);
    ctx.Check(
        u.status == ConfigLoadStatus::Loaded && !u.error && u.config.ranking.top_n == 7U &&
            u.config.ranking.excluded_programs.size() == 2U &&
            u.config.ranking.excluded_programs[0] == "mihomo-multi.exe" &&
            !u.config.display.show_taskbar_monitor && u.config.display.show_taskbar_speed &&
            u.config.display.show_taskbar_cpu_usage && !u.config.display.show_taskbar_cpu_temp &&
            u.config.display.show_taskbar_cpu_power && u.config.display.show_taskbar_memory_usage &&
            !u.config.display.show_taskbar_gpu_usage && u.config.display.show_taskbar_gpu_memory &&
            u.config.floating.capsule_width_dip == 12 &&
            u.config.floating.anchor_side == nfm::config::DockSide::Left &&
            u.config.floating.capsule_rate_mapping == CapsuleRateMapping::Logarithmic &&
            u.config.floating.blur_strength_percent == 75U &&
            !u.config.floating.ignore_hover_when_fullscreen &&
            u.config.floating.hide_capsule_when_fullscreen &&
            u.config.appearance.language == LanguageMode::SimplifiedChinese &&
            u.config.appearance.theme == ThemeMode::Dark,
        "complete user JSON decoded");

    const auto s1 = SerializeConfigJson(u.config, ConfigDocumentKind::User);
    const auto s2 = SerializeConfigJson(u.config, ConfigDocumentKind::User);
    ctx.Check(s1.ok() && s1.json == s2.json && !s1.json.empty() && s1.json.back() == '\n' &&
                  s1.json.find("\"service\":") == std::string::npos &&
                  s1.json.find("snap_distance_dip") == std::string::npos &&
                  s1.json.find("\"capsule_rate_mapping\": \"logarithmic\"") != std::string::npos,
              "deterministic serialization");
    const auto rt = ParseConfigJson(s1.json, ConfigDocumentKind::User);
    ctx.Check(rt.status == ConfigLoadStatus::Loaded && rt.config == u.config, "round-trip");
    auto bad = DefaultAppConfig();
    bad.ranking.top_n = 0U;
    const auto bad_s = SerializeConfigJson(bad, ConfigDocumentKind::User);
    ctx.Check(!bad_s.ok() && bad_s.error && bad_s.error->code == ConfigErrorCode::OutOfRange,
              "invalid config rejected on serialize");
}

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        const auto base = std::filesystem::temp_directory_path();
        const auto id =
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
        for (std::uint32_t i = 0; i < 100U; ++i) {
            auto p = base / (L"nfm-config-tests-" + id + L"-" + std::to_wstring(i));
            std::error_code ec;
            if (std::filesystem::create_directory(p, ec)) {
                path = std::move(p);
                return;
            }
        }
    }
    ~TempDir() noexcept {
        try {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        } catch (...) {
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(TempDir&&) = delete;
};

struct UniqueHandle {
    HANDLE h{INVALID_HANDLE_VALUE};
    explicit UniqueHandle(HANDLE handle) noexcept : h(handle) {}
    ~UniqueHandle() {
        if (valid()) {
            CloseHandle(h);
        }
    }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&&) = delete;
    UniqueHandle& operator=(UniqueHandle&&) = delete;
    [[nodiscard]] bool valid() const noexcept {
        return h != nullptr && h != INVALID_HANDLE_VALUE;
    }
};

bool WriteAll(const std::filesystem::path& p, std::string_view s) {
    std::ofstream f{p, std::ios::binary | std::ios::trunc};
    f.write(s.data(), static_cast<std::streamsize>(s.size()));
    return f.good();
}
std::string ReadAll(const std::filesystem::path& p) {
    std::ifstream f{p, std::ios::binary};
    return {std::istreambuf_iterator<char>{f}, std::istreambuf_iterator<char>{}};
}
std::size_t EntryCount(const std::filesystem::path& d) {
    std::size_t n = 0U;
    for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator{d}) {
        ++n;
    }
    return n;
}

void CheckStore(TestContext& ctx) {
    const TempDir dir;
    ctx.Check(!dir.path.empty(), "create temp dir");
    if (dir.path.empty()) {
        return;
    }
    constexpr const wchar_t* kExe = LR"(C:\Tools\NetworkFlowMonitor.exe)";
    ctx.Check(nfm::config::PortableDataDirectory(kExe) == LR"(C:\Tools\data)" &&
                  nfm::config::PortableLogDirectory(kExe) == LR"(C:\Tools\logs)" &&
                  nfm::config::PortableConfigPath(kExe) == LR"(C:\Tools\data\config.json)" &&
                  nfm::config::LegacyRootConfigPath(kExe) == LR"(C:\Tools\config.json)",
              "portable paths");

    const auto miss = LoadConfigFile(dir.path / L"missing.json", ConfigDocumentKind::User);
    ctx.Check(miss.status == ConfigLoadStatus::Missing && miss.config == DefaultAppConfig(),
              "missing file");

    const auto dmg = dir.path / L"damaged.json";
    ctx.Check(WriteAll(dmg, "{ not JSON"), "write damaged");
    const auto dmg_r = LoadConfigFile(dmg, ConfigDocumentKind::User);
    ctx.Check(dmg_r.status == ConfigLoadStatus::Damaged && dmg_r.error &&
                  dmg_r.error->code == ConfigErrorCode::ParseFailed && ReadAll(dmg) == "{ not JSON",
              "damaged file preserved");

    const auto dev = dir.path / L"dev.json";
    ctx.Check(WriteAll(dev, R"({"schema_version":1,"floating":{"snap_distance_dip":20}})"),
              "write dev");
    const auto dev_r = LoadConfigFile(dev, ConfigDocumentKind::User);
    const auto dev_txt = ReadAll(dev);
    ctx.Check(dev_r.status == ConfigLoadStatus::Loaded && dev_r.config == DefaultAppConfig() &&
                  dev_txt.find("\"schema_version\": 2") != std::string::npos &&
                  dev_txt.find("snap_distance_dip") == std::string::npos,
              "dev schema replaced");

    const auto big = dir.path / L"oversized.json";
    ctx.Check(WriteAll(big, std::string((1024U * 1024U) + 1U, 'x')), "write oversized");
    const auto big_r = LoadConfigFile(big, ConfigDocumentKind::User);
    ctx.Check(big_r.status == ConfigLoadStatus::Damaged && big_r.error &&
                  big_r.error->code == ConfigErrorCode::FileTooLarge,
              "oversized rejected");

    const auto cfg_p = dir.path / L"config.json";
    const auto before = EntryCount(dir.path);
    auto cfg = DefaultAppConfig();
    cfg.ranking.top_n = 8U;
    const auto sv1 = SaveConfigFile(cfg_p, cfg, ConfigDocumentKind::User);
    const auto ld1 = LoadConfigFile(cfg_p, ConfigDocumentKind::User);
    ctx.Check(sv1.saved && !sv1.error && ld1.status == ConfigLoadStatus::Loaded &&
                  ld1.config.ranking.top_n == 8U && EntryCount(dir.path) == before + 1U,
              "first save");
    cfg.ranking.top_n = 11U;
    const auto sv2 = SaveConfigFile(cfg_p, cfg, ConfigDocumentKind::User);
    ctx.Check(sv2.saved &&
                  LoadConfigFile(cfg_p, ConfigDocumentKind::User).config.ranking.top_n == 11U &&
                  EntryCount(dir.path) == before + 1U,
              "replacement save");

    const auto locked = dir.path / L"locked.json";
    const auto init = SerializeConfigJson(DefaultAppConfig(), ConfigDocumentKind::User);
    ctx.Check(init.ok() && WriteAll(locked, init.json), "write locked");
    const auto orig = ReadAll(locked);
    const auto l_before = EntryCount(dir.path);
    const UniqueHandle lock{CreateFileW(locked.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    ctx.Check(lock.valid(), "open lock");
    cfg.ranking.top_n = 9U;
    const auto sv_fail = SaveConfigFile(locked, cfg, ConfigDocumentKind::User);
    ctx.Check(!sv_fail.saved && sv_fail.error &&
                  sv_fail.error->code == ConfigErrorCode::ReplaceFailed &&
                  sv_fail.error->system_error != 0U && ReadAll(locked) == orig &&
                  EntryCount(dir.path) == l_before,
              "locked replacement fails atomically");
}

} // namespace

int main() {
    TestContext ctx;
    CheckModelDefaultsAndRanges(ctx);
    CheckCodec(ctx);
    CheckStore(ctx);
    return ctx.failures() == 0 ? 0 : 1;
}
