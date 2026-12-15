#include "network_flow_monitor/host/surface/settings_view_model.h"

#include "network_flow_monitor/host/lifecycle/in_process_collector.h"
#include "network_flow_monitor/process/identity_resolver.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <unordered_map>
#include <utility>

namespace nfm::host::surface {
namespace {

struct TextEntry {
    std::string_view key;
    std::wstring_view en;
    std::wstring_view zh;
};

constexpr auto kStrings = std::to_array<TextEntry>({
    {"common.close", L"Close", L"关闭"},
    {"settings.title", L"Settings", L"设置中心"},
    {"settings.general", L"General", L"通用"},
    {"settings.capsule", L"Capsule", L"贴边胶囊"},
    {"settings.taskbar", L"Taskbar Monitor", L"任务栏监控"},
    {"settings.history", L"Traffic History", L"流量统计"},
    {"settings.launchAtStartup", L"Launch at Windows startup", L"登录 Windows 时自动启动"},
    {"settings.launchAtStartupDesc", L"Start monitor automatically at user sign-in",
     L"登录系统桌面时自动运行监视器"},
    {"settings.theme", L"Application Theme", L"应用主题"},
    {"settings.themeDesc", L"Select monochrome palette or match Windows theme",
     L"选择黑白主题或跟随系统配色"},
    {"settings.themeSystem", L"Follow System", L"跟随系统"},
    {"settings.themeLight", L"Light Mode", L"浅色模式"},
    {"settings.themeDark", L"Dark Mode", L"深色模式"},
    {"settings.language", L"Language", L"界面语言"},
    {"settings.languageDesc", L"Interface language or system locale",
     L"切换显示语言或匹配系统区域设置"},
    {"settings.langSystem", L"Follow System", L"跟随系统"},
    {"settings.langEnglish", L"English (US)", L"English (英文)"},
    {"settings.langChinese", L"Simplified Chinese (简体中文)", L"简体中文"},
    {"settings.topN", L"Top N Applications", L"排行显示数量 (Top N)"},
    {"settings.topNDesc", L"Maximum active applications shown in panel",
     L"监控面板展示的最大活跃应用数量"},
    {"settings.excludedPrograms", L"Excluded Programs", L"排除程序"},
    {"settings.excludedProgramsDesc",
     L"Ignore matching proxy or background programs in ranking and totals",
     L"在实时排行与总速率中排除匹配的代理或后台程序"},
    {"settings.excludedProgramsManage", L"Manage Exclusions", L"管理排除项"},
    {"settings.excludedProgramsInputPlaceholder", L"Type name or filter connected apps...",
     L"输入程序名或筛选联网应用..."},
    {"settings.excludedProgramsAdd", L"Add", L"添加"},
    {"settings.excludedProgramsBrowse", L"Browse .exe", L"浏览 .exe"},
    {"settings.excludedProgramsRefresh", L"Refresh", L"刷新"},
    {"settings.excludedProgramsAdded", L"Added", L"已添加"},
    {"settings.excludedProgramsNoConnected", L"No connected apps detected yet",
     L"暂未检测到联网应用"},
    {"settings.appVersion", L"Version & Updates", L"版本与在线更新"},
    {"settings.appVersionDesc", L"Check GitHub Releases and apply portable updates in place",
     L"检查 GitHub Releases 并自动完成绿色版原地更新"},
    {"settings.checkForUpdates", L"Check Updates", L"检查更新"},
    {"settings.checkingUpdates", L"Checking...", L"正在检查..."},
    {"settings.updateNowAndRestart", L"Update & Restart", L"立即更新并重启"},
    {"settings.downloadingUpdate", L"Downloading...", L"正在下载..."},
    {"settings.applyingUpdate", L"Applying...", L"正在应用..."},
    {"settings.updateUpToDate", L"Up to Date", L"已是最新"},
    {"settings.updateAvailable", L"Update Available", L"发现新版本"},
    {"settings.updateFailed", L"Update failed", L"更新失败"},
    {"settings.capsuleColors", L"Capsule Flow Colors", L"流量双色配色"},
    {"settings.capsuleColorsDesc", L"Choose a preset or click ↓ / ↑ to customize colors",
     L"选择预设或点击右侧 ↓ / ↑ 色块自定义流量颜色"},
    {"settings.downloadColor", L"Download Color", L"下载颜色"},
    {"settings.uploadColor", L"Upload Color", L"上传颜色"},
    {"settings.capsuleRateMapping", L"Logarithmic Rate Scale", L"对数速率映射"},
    {"settings.capsuleRateMappingDesc",
     L"Better visibility for light traffic without clipping peaks", L"兼顾低速敏感度与高速不顶格"},
    {"settings.capsuleWidth", L"Capsule Width", L"胶囊宽度"},
    {"settings.capsuleWidthDesc", L"Visual capsule thickness along the screen edge",
     L"屏幕边缘贴边胶囊的视觉宽度"},
    {"settings.capsuleHeight", L"Capsule Height", L"胶囊高度"},
    {"settings.capsuleHeightDesc", L"Vertical length of the floating dock capsule",
     L"贴边胶囊在边缘上的垂直长度"},
    {"settings.capsuleEndRounding", L"Capsule End Rounding", L"胶囊端面圆角"},
    {"settings.capsuleEndRoundingDesc", L"Radius of the top and bottom capsule ends",
     L"贴边胶囊上下端面的圆角半径"},
    {"settings.effectiveRoundingNote", L"Effective radius", L"当前生效圆角"},
    {"settings.hoverDelay", L"Hover Expand Delay", L"悬停展开延迟"},
    {"settings.hoverDelayDesc", L"Wait time before expanding on capsule hover",
     L"鼠标悬停在贴边胶囊上展开面板的等待时间"},
    {"settings.dismissDelay", L"Auto-Dismiss Delay", L"自动收起延迟"},
    {"settings.dismissDelayDesc", L"Delay before collapsing after cursor leaves",
     L"鼠标离开面板后自动收起为胶囊的延迟"},
    {"settings.autoHide", L"Auto-hide Dock Capsule", L"自动半隐藏胶囊"},
    {"settings.autoHideDesc", L"Tuck capsule neatly into screen edge when idle",
     L"空闲时将胶囊半隐藏入屏幕边缘"},
    {"settings.ignoreHoverFullscreen", L"Ignore Hover in Fullscreen", L"全屏时忽略悬停"},
    {"settings.ignoreHoverFullscreenDesc", L"Keep capsule click-through during fullscreen apps",
     L"全屏游戏或视频时保持胶囊穿透"},
    {"settings.hideCapsuleFullscreen", L"Hide Capsule in Fullscreen", L"全屏时完全隐藏"},
    {"settings.hideCapsuleFullscreenDesc", L"Hide capsule completely during fullscreen apps",
     L"全屏应用运行时彻底隐藏胶囊"},
    {"settings.showTaskbarMonitor", L"Taskbar Monitor Display", L"任务栏监控显示"},
    {"settings.showTaskbarMonitorDesc", L"Master switch for the Windows taskbar monitor overlay",
     L"总开关：控制是否在 Windows 任务栏显示实时网速与硬件监控"},
    {"settings.showTaskbarSpeed", L"Show Network Speed", L"显示网络速度"},
    {"settings.showTaskbarSpeedDesc", L"Display live upload & download speeds on the taskbar",
     L"在系统任务栏实时展示当前上传与下载速率"},
    {"settings.showTaskbarCpuUsage", L"Show CPU Usage", L"显示 CPU 使用率"},
    {"settings.showTaskbarCpuUsageDesc", L"Display processor utilization (%) on the taskbar",
     L"在系统任务栏实时展示处理器总体使用率 (%)"},
    {"settings.showTaskbarCpuTemp", L"Show CPU Temperature", L"显示 CPU 温度"},
    {"settings.showTaskbarCpuTempDesc",
     L"Display CPU package temperature (℃); shows -- when sensor unavailable",
     L"在系统任务栏展示处理器温度 (℃)，传感器不可用时显示 --"},
    {"settings.showTaskbarCpuPower", L"Show CPU Power", L"显示 CPU 功耗"},
    {"settings.showTaskbarCpuPowerDesc",
     L"Display CPU package power (W); shows -- when sensor unavailable",
     L"在系统任务栏展示处理器封装功耗 (W)，不可用时显示 --"},
    {"settings.showTaskbarMemoryUsage", L"Show Memory Usage", L"显示内存使用率"},
    {"settings.showTaskbarMemoryUsageDesc",
     L"Display physical RAM utilization (%) on the taskbar with used/total GB on hover",
     L"在系统任务栏实时展示物理内存占用比例 (MEM: %)，悬浮查看具体 GB 用量"},
    {"settings.showTaskbarGpuUsage", L"Show GPU Usage", L"显示 GPU 使用率"},
    {"settings.showTaskbarGpuUsageDesc", L"Display GPU engine utilization (%) on the taskbar",
     L"在系统任务栏实时展示显卡核心使用率 (%)"},
    {"settings.showTaskbarGpuMemory", L"Show GPU Memory", L"显示 GPU 显存占用"},
    {"settings.showTaskbarGpuMemoryDesc",
     L"Display dedicated GPU VRAM utilization (VRM: %) with used/total GB on hover",
     L"在系统任务栏实时展示专用显存占用比例 (VRM: %)，悬浮查看已用/总容量 (GB)"},
    {"settings.historyByTime", L"By Time", L"按时间统计"},
    {"settings.historyByApp", L"By App", L"按应用总榜"},
    {"settings.historyPeriodDay", L"Day", L"日"},
    {"settings.historyPeriodWeek", L"Wk", L"周"},
    {"settings.historyPeriodMonth", L"Mo", L"月"},
    {"settings.historyPeriodQuarter", L"Qtr", L"季"},
    {"settings.historyPeriodYear", L"Yr", L"年"},
    {"settings.historyScaleLog", L"Log", L"对数"},
    {"settings.historyScaleLinear", L"Lin", L"线性"},
    {"settings.historySearchPlaceholder", L"Filter by date, app, or executable...",
     L"搜索日期、应用或进程名..."},
    {"settings.historyColDate", L"Period", L"日期周期"},
    {"settings.historyColApp", L"Application", L"应用程序"},
    {"settings.historyColDownload", L"↓ Download", L"↓ 下载"},
    {"settings.historyColUpload", L"↑ Upload", L"↑ 上传"},
    {"settings.historyColTotal", L"Total", L"总流量"},
    {"settings.historyColChart", L"Proportion", L"流量比例"},
    {"settings.historyTotalSummary", L"Filtered Total", L"当前合计"},
    {"settings.historyEmpty", L"No traffic history recorded yet",
     L"暂无历史流量记录（自动排除被过滤程序）"},
    {"settings.historyNoMatch", L"No matching traffic records found", L"未找到匹配的流量记录"},
});

char to_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}
std::string to_lower_copy(std::string_view sv) {
    std::string out(sv.size(), '\0');
    std::ranges::transform(sv, out.begin(), to_lower);
    return out;
}
std::string strip_exe_stem(std::string_view raw) {
    std::string tok = to_lower_copy(lifecycle::extract_executable_filename(raw));
    if (tok.size() > 4U && tok.ends_with(".exe")) {
        tok.resize(tok.size() - 4U);
    }
    return tok;
}

struct Ymd {
    int y{0}, m{0}, d{0};
    bool ok{false};
};

Ymd parse_ymd(std::string_view s) noexcept {
    if (s.size() != 10U || s[4] != '-' || s[7] != '-') {
        return {};
    }
    for (const std::size_t i : {0U, 1U, 2U, 3U, 5U, 6U, 8U, 9U}) {
        if (s[i] < '0' || s[i] > '9') {
            return {};
        }
    }
    auto d2 = [&](std::size_t p) { return ((s[p] - '0') * 10) + (s[p + 1U] - '0'); };
    return {(d2(0U) * 100) + d2(2U), d2(5U), d2(8U), true};
}

std::int64_t days_from_civil(Ymd dt) noexcept {
    const int y = dt.y - (dt.m <= 2 ? 1 : 0);
    const int era = (y >= 0 ? y : y - 399) / 400;
    const auto yoe = static_cast<unsigned>(y - (era * 400));
    const auto m = static_cast<unsigned>(dt.m);
    const unsigned doy = (((153U * (m + (m > 2U ? static_cast<unsigned>(-3) : 9U))) + 2U) / 5U) +
                         static_cast<unsigned>(dt.d) - 1U;
    const unsigned doe = (yoe * 365U) + (yoe / 4U) - (yoe / 100U) + doy;
    return (static_cast<std::int64_t>(era) * 146097LL) + static_cast<std::int64_t>(doe) - 719468LL;
}

Ymd civil_from_days(std::int64_t z) noexcept {
    z += 719468LL;
    const std::int64_t era = (z >= 0 ? z : z - 146096LL) / 146097LL;
    const auto doe = static_cast<unsigned>(z - (era * 146097LL));
    const unsigned yoe = (doe - (doe / 1460U) + (doe / 36524U) - (doe / 146096U)) / 365U;
    const unsigned doy = doe - ((365U * yoe) + (yoe / 4U) - (yoe / 100U));
    const unsigned mp = ((5U * doy) + 2U) / 153U;
    const unsigned d = doy - (((153U * mp) + 2U) / 5U) + 1U;
    const unsigned m = mp + (mp < 10U ? 3U : static_cast<unsigned>(-9));
    return {static_cast<int>(yoe) + static_cast<int>(era * 400LL) + (m <= 2U ? 1 : 0),
            static_cast<int>(m), static_cast<int>(d), true};
}

std::string canonical_history_key(const TrafficHistoryAppEntry& e) {
    const std::string cdisp = process::CanonicalizeExecutablePathOrName(e.display_name);
    const std::string cpath = process::CanonicalizeExecutableWithHint({e.executable_path, cdisp});
    std::string name =
        cpath.empty() ? std::string{} : lifecycle::extract_executable_filename(cpath);
    if (name.empty() && !e.executable_name.empty()) {
        name = lifecycle::extract_executable_filename(
            process::CanonicalizeExecutableWithHint({e.executable_name, cdisp}));
    }
    if (name.empty() && !cdisp.empty()) {
        name = lifecycle::extract_executable_filename(cdisp);
    }
    if (name.empty() && !e.app_id.empty()) {
        std::string_view id = e.app_id;
        for (const std::string_view pfx :
             {"exe:", "executable:", "package-app:", "package-family:", "system:"}) {
            if (id.starts_with(pfx)) {
                id.remove_prefix(pfx.size());
                break;
            }
        }
        name = lifecycle::extract_executable_filename(
            process::CanonicalizeExecutableWithHint({id, cdisp}));
    }
    return name.empty() ? to_lower_copy(e.app_id) : ("exe:" + to_lower_copy(name));
}

std::wstring fmt_mag1(double v) {
    std::array<wchar_t, 32> buf{};
    static_cast<void>(std::swprintf(buf.data(), buf.size(), v >= 100.0 ? L"%.0f" : L"%.1f",
                                    v >= 100.0 ? std::round(v) : v));
    return buf.data();
}

struct ICaseMatch {
    std::string_view text;
    std::string_view query;
};
bool contains_icase(ICaseMatch m) noexcept {
    return m.query.empty() || (m.text.size() >= m.query.size() &&
                               !std::ranges::search(m.text, m.query, [](char a, char b) noexcept {
                                    return to_lower(a) == to_lower(b);
                                }).empty());
}

} // namespace

SettingsTab normalize_settings_tab(std::string_view route) noexcept {
    if (route == "capsule" || route == "monitor") {
        return SettingsTab::Capsule;
    }
    if (route == "taskbar") {
        return SettingsTab::Taskbar;
    }
    return route == "history" ? SettingsTab::History : SettingsTab::General;
}

std::string_view settings_tab_to_route(SettingsTab tab) noexcept {
    constexpr std::array<std::string_view, 4> kRoutes{"general", "capsule", "taskbar", "history"};
    const auto idx = static_cast<std::size_t>(tab);
    return idx < kRoutes.size() ? kRoutes[idx] : "general";
}

HsvColor hex_to_hsv(std::string_view hex) noexcept {
    const RgbaColor c = parse_hex_color(hex, {0.22F, 0.74F, 0.97F, 1.0F});
    const float mx = std::max({c.r, c.g, c.b});
    const float d = mx - std::min({c.r, c.g, c.b});
    float h = 0.0F;
    if (d > 1e-6F) {
        if (mx == c.r) {
            h = 60.0F * std::fmod(((c.g - c.b) / d) + 6.0F, 6.0F);
        } else if (mx == c.g) {
            h = 60.0F * (((c.b - c.r) / d) + 2.0F);
        } else {
            h = 60.0F * (((c.r - c.g) / d) + 4.0F);
        }
    }
    return {std::clamp(h, 0.0F, 359.99F), mx > 1e-6F ? std::clamp(d / mx, 0.0F, 1.0F) : 0.0F, mx};
}

std::string hsv_to_hex(HsvColor hsv) {
    const float h = std::fmod(std::max(0.0F, hsv.h), 360.0F);
    const float c = std::clamp(hsv.v, 0.0F, 1.0F) * std::clamp(hsv.s, 0.0F, 1.0F);
    const float x = c * (1.0F - std::fabs(std::fmod(h / 60.0F, 2.0F) - 1.0F));
    const float m = std::clamp(hsv.v, 0.0F, 1.0F) - c;
    const std::array<std::array<float, 3>, 6> kSec{{
        {c, x, 0.0F},
        {x, c, 0.0F},
        {0.0F, c, x},
        {0.0F, x, c},
        {x, 0.0F, c},
        {c, 0.0F, x},
    }};
    const auto& rgb = kSec[static_cast<std::size_t>(std::min(5, static_cast<int>(h / 60.0F)))];
    auto u8 = [&](float f) {
        return static_cast<unsigned>(std::clamp(std::lround((f + m) * 255.0F), 0L, 255L));
    };
    std::array<char, 16> buf{};
    static_cast<void>(
        std::snprintf(buf.data(), buf.size(), "#%02x%02x%02x", u8(rgb[0]), u8(rgb[1]), u8(rgb[2])));
    return buf.data();
}

std::optional<std::string> normalize_hex_color(std::string_view raw) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '#')) {
        raw.remove_prefix(1U);
    }
    while (!raw.empty() && raw.back() == ' ') {
        raw.remove_suffix(1U);
    }
    auto is_hex = [](char ch) noexcept {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    };
    if (raw.size() == 3U && std::ranges::all_of(raw, is_hex)) {
        std::string out = "#";
        for (const char ch : raw) {
            out.append(2U, to_lower(ch));
        }
        return out;
    }
    if (raw.size() == 6U && std::ranges::all_of(raw, is_hex)) {
        return "#" + to_lower_copy(raw);
    }
    return std::nullopt;
}

std::wstring format_bytes_label(std::uint64_t bytes) {
    if (bytes == 0U) {
        return L"0 B";
    }
    const auto v = static_cast<double>(bytes);
    constexpr double kK = 1024.0;
    constexpr double kM = kK * kK;
    constexpr double kG = kM * kK;
    constexpr double kT = kG * kK;
    if (v >= 999.5 * kG) {
        return fmt_mag1(v / kT) + L" TB";
    }
    if (v >= 999.5 * kM) {
        return fmt_mag1(v / kG) + L" GB";
    }
    if (v >= 999.5 * kK) {
        return fmt_mag1(v / kM) + L" MB";
    }
    if (v >= 999.5) {
        return std::to_wstring(std::max<long long>(1LL, std::llround(v / kK))) + L" KB";
    }
    return std::to_wstring(bytes) + L" B";
}

PeriodKeyLabel period_key_and_label(std::string_view ymd, HistoryGranularity g) {
    const auto p = parse_ymd(ymd);
    if (!p.ok) {
        return {std::string{ymd}, std::string{ymd}};
    }
    std::array<char, 32> kb{};
    std::array<char, 32> lb{};
    const int yy = p.y % 100;
    switch (g) {
    case HistoryGranularity::Day:
        static_cast<void>(std::snprintf(lb.data(), lb.size(), "%02d/%02d/%02d", yy, p.m, p.d));
        return {std::string{ymd}, lb.data()};
    case HistoryGranularity::Week: {
        const std::int64_t ser = days_from_civil(p);
        const int wd = static_cast<int>((((ser + 3LL) % 7LL) + 7LL) % 7LL);
        const Ymd mon = civil_from_days(ser - wd);
        const Ymd sun = civil_from_days(ser - wd + 6LL);
        static_cast<void>(
            std::snprintf(kb.data(), kb.size(), "%04d-%02d-%02d", mon.y, mon.m, mon.d));
        static_cast<void>(std::snprintf(lb.data(), lb.size(), "%02d/%02d/%02d~%02d/%02d",
                                        mon.y % 100, mon.m, mon.d, sun.m, sun.d));
        return {kb.data(), lb.data()};
    }
    case HistoryGranularity::Month:
        static_cast<void>(std::snprintf(kb.data(), kb.size(), "%04d-%02d", p.y, p.m));
        static_cast<void>(std::snprintf(lb.data(), lb.size(), "%02d/%02d", yy, p.m));
        return {kb.data(), lb.data()};
    case HistoryGranularity::Quarter: {
        const int q = ((p.m - 1) / 3) + 1;
        static_cast<void>(std::snprintf(kb.data(), kb.size(), "%04d-Q%d", p.y, q));
        static_cast<void>(std::snprintf(lb.data(), lb.size(), "%02d Q%d", yy, q));
        return {kb.data(), lb.data()};
    }
    case HistoryGranularity::Year:
        static_cast<void>(std::snprintf(kb.data(), kb.size(), "%04d", p.y));
        static_cast<void>(std::snprintf(lb.data(), lb.size(), "%02d", yy));
        return {kb.data(), lb.data()};
    }
    return {std::string{ymd}, std::string{ymd}};
}

float calculate_history_bar_fill_percent(HistoryBarInput in) noexcept {
    if (in.value_bytes == 0U || in.max_bytes == 0U) {
        return 0.0F;
    }
    if (in.mode == HistoryScaleMode::Linear) {
        return static_cast<float>(std::clamp(
            (static_cast<double>(in.value_bytes) / static_cast<double>(in.max_bytes)) * 100.0, 2.0,
            100.0));
    }
    const double lm = std::log10(1.0 + (static_cast<double>(in.max_bytes) / 1024.0));
    return lm > 0.0 ? static_cast<float>(std::clamp(
                          (std::log10(1.0 + (static_cast<double>(in.value_bytes) / 1024.0)) / lm) *
                              100.0,
                          4.0, 100.0))
                    : 0.0F;
}

std::wstring utf8_to_wide(std::string_view u) {
    if (u.empty()) {
        return {};
    }
    const int n =
        ::MultiByteToWideChar(CP_UTF8, 0, u.data(), static_cast<int>(u.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    static_cast<void>(
        ::MultiByteToWideChar(CP_UTF8, 0, u.data(), static_cast<int>(u.size()), out.data(), n));
    return out;
}

std::string wide_to_utf8(std::wstring_view w) {
    if (w.empty()) {
        return {};
    }
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr,
                                        0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(n), '\0');
    static_cast<void>(::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                            out.data(), n, nullptr, nullptr));
    return out;
}

std::wstring_view settings_text(bool zh, std::string_view key) noexcept {
    for (const auto& e : kStrings) {
        if (e.key == key) {
            return zh ? e.zh : e.en;
        }
    }
    return L"";
}

SettingsViewModel::SettingsViewModel() {
    sync_toggle_targets(true);
}
void SettingsViewModel::set_config(const config::AppConfig& config) {
    config_ = config;
    sync_toggle_targets(false);
}
void SettingsViewModel::set_presentation(SurfacePresentationOptions options) noexcept {
    dark_mode_ = options.dark_mode;
    chinese_locale_ = options.chinese_locale;
    reduced_motion_ = options.reduced_motion;
}
void SettingsViewModel::set_connected_apps(std::vector<ConnectedApp> apps) {
    connected_apps_ = std::move(apps);
}
void SettingsViewModel::set_history(TrafficHistory history) {
    history_ = std::move(history);
    rebuild_history_view();
}
void SettingsViewModel::set_update_status(UpdateStatus status) {
    update_status_ = std::move(status);
}
void SettingsViewModel::set_error_banner(std::string message) {
    error_banner_ = std::move(message);
}

void SettingsViewModel::set_tab(SettingsTab tab, bool animate) noexcept {
    if (active_tab_ == tab) {
        return;
    }
    active_tab_ = tab;
    exclusion_panel_open_ = false;
    selected_connected_app_id_.clear();
    exclusion_input_.clear();
    if (animate && !reduced_motion_) {
        tab_enter_opacity_.snap(0.45F);
        tab_enter_opacity_.animate_to({1.0F, 150.0F, kEasePanelOut});
    } else {
        tab_enter_opacity_.snap(1.0F);
    }
}

void SettingsViewModel::set_exclusion_panel_open(bool open) noexcept {
    exclusion_panel_open_ = open;
    selected_connected_app_id_.clear();
}
void SettingsViewModel::set_exclusion_input(std::string text) {
    exclusion_input_ = std::move(text);
    selected_connected_app_id_.clear();
}
void SettingsViewModel::toggle_connected_app_selection(std::string_view app_id) {
    selected_connected_app_id_ =
        (selected_connected_app_id_ == app_id) ? std::string{} : std::string{app_id};
}

std::string SettingsViewModel::pending_exclusion_target() const {
    if (!selected_connected_app_id_.empty()) {
        for (const auto& a : connected_apps_) {
            if (a.id == selected_connected_app_id_) {
                if (!a.executable_name.empty()) {
                    return a.executable_name;
                }
                if (!a.executable_path.empty()) {
                    return a.executable_path;
                }
                return a.display_name;
            }
        }
    }
    std::string_view sv = exclusion_input_;
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) {
        sv.remove_prefix(1U);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t')) {
        sv.remove_suffix(1U);
    }
    return std::string{sv};
}

std::vector<ConnectedApp> SettingsViewModel::filtered_connected_apps() const {
    if (exclusion_input_.empty()) {
        return connected_apps_;
    }
    std::vector<ConnectedApp> out;
    for (const auto& a : connected_apps_) {
        if (contains_icase({a.display_name, exclusion_input_}) ||
            contains_icase({a.executable_name, exclusion_input_}) ||
            contains_icase({a.executable_path, exclusion_input_})) {
            out.push_back(a);
        }
    }
    return out;
}

std::vector<std::string> SettingsViewModel::add_excluded_program(std::string_view raw_target) {
    auto next = config_.ranking.excluded_programs;
    while (!raw_target.empty() && (raw_target.front() == ' ' || raw_target.front() == '"')) {
        raw_target.remove_prefix(1U);
    }
    while (!raw_target.empty() && (raw_target.back() == ' ' || raw_target.back() == '"')) {
        raw_target.remove_suffix(1U);
    }
    if (raw_target.empty() || next.size() >= config::kMaximumExcludedPrograms) {
        return next;
    }
    const std::string stem = strip_exe_stem(raw_target);
    if (!std::ranges::any_of(next, [&](const std::string& s) {
            return !stem.empty() && strip_exe_stem(s) == stem;
        })) {
        next.emplace_back(raw_target);
    }
    exclusion_input_.clear();
    selected_connected_app_id_.clear();
    return next;
}

std::vector<std::string> SettingsViewModel::remove_excluded_program(std::string_view target) const {
    auto next = config_.ranking.excluded_programs;
    std::erase(next, target);
    return next;
}

bool SettingsViewModel::is_showing_periods() const noexcept {
    return drill_stack_.empty() ? (history_root_dim_ == HistoryRootDimension::Time)
                                : !drill_stack_.back().is_period;
}
void SettingsViewModel::apply_default_history_sort() noexcept {
    history_sort_field_ = is_showing_periods() ? HistorySortField::Name : HistorySortField::Total;
    history_sort_dir_ = HistorySortDirection::Desc;
}
void SettingsViewModel::set_history_root_dimension(HistoryRootDimension dim) {
    if (history_root_dim_ == dim && drill_stack_.empty()) {
        return;
    }
    history_root_dim_ = dim;
    drill_stack_.clear();
    apply_default_history_sort();
    rebuild_history_view();
}
void SettingsViewModel::set_history_granularity(HistoryGranularity granularity) {
    const bool prev = is_showing_periods();
    history_granularity_ = granularity;
    std::erase_if(drill_stack_, [](const HistoryDrillNode& n) { return n.is_period; });
    if (is_showing_periods() != prev) {
        apply_default_history_sort();
    }
    rebuild_history_view();
}
void SettingsViewModel::set_history_scale_mode(HistoryScaleMode mode) {
    if (history_scale_mode_ != mode) {
        history_scale_mode_ = mode;
        rebuild_history_view();
    }
}
void SettingsViewModel::set_history_search(std::string query) {
    history_search_ = std::move(query);
    rebuild_history_view();
}
void SettingsViewModel::toggle_history_sort(HistorySortField field) {
    if (history_sort_field_ == field) {
        history_sort_dir_ = (history_sort_dir_ == HistorySortDirection::Desc)
                                ? HistorySortDirection::Asc
                                : HistorySortDirection::Desc;
    } else {
        history_sort_field_ = field;
        history_sort_dir_ = HistorySortDirection::Desc;
    }
    rebuild_history_view();
}
void SettingsViewModel::drill_down_row(const HistoryTableRow& row) {
    if (!row.can_drill_down) {
        return;
    }
    drill_stack_.push_back(
        {row.is_period, row.id, row.primary_label, history_granularity_, row.executable_path});
    apply_default_history_sort();
    rebuild_history_view();
}
void SettingsViewModel::pop_breadcrumb_to(int index) {
    if (index < 0) {
        drill_stack_.clear();
    } else if (const auto sz = static_cast<std::size_t>(index) + 1U; sz < drill_stack_.size()) {
        drill_stack_.resize(sz);
    }
    apply_default_history_sort();
    rebuild_history_view();
}

void SettingsViewModel::rebuild_history_view() {
    HistoryViewResult out{};
    out.showing_periods = is_showing_periods();
    std::optional<std::string> app_filter;
    std::optional<HistoryDrillNode> per_filter;
    for (const auto& n : drill_stack_) {
        if (n.is_period) {
            per_filter = n;
        } else {
            app_filter = n.key;
        }
    }
    const bool can_drill = !app_filter.has_value();

    if (out.showing_periods) {
        struct Acc {
            std::string label;
            std::uint64_t dl{}, ul{};
            std::set<std::string> apps;
        };
        std::map<std::string, Acc> buckets;
        for (const auto& day : history_.days) {
            const auto pk = period_key_and_label(day.date, history_granularity_);
            for (const auto& e : day.applications) {
                if (e.download_bytes == 0U && e.upload_bytes == 0U) {
                    continue;
                }
                const std::string ck = canonical_history_key(e);
                if (app_filter && ck != *app_filter) {
                    continue;
                }
                auto& a = buckets[pk.key];
                if (a.label.empty()) {
                    a.label = pk.label;
                }
                a.dl += e.download_bytes;
                a.ul += e.upload_bytes;
                a.apps.insert(ck);
            }
        }
        for (const auto& [k, a] : buckets) {
            out.rows.push_back(
                {.is_period = true,
                 .can_drill_down = can_drill,
                 .id = k,
                 .primary_label = a.label,
                 .download_bytes = a.dl,
                 .upload_bytes = a.ul,
                 .total_bytes = a.dl + a.ul,
                 .badge_count = app_filter ? 0U : static_cast<std::uint32_t>(a.apps.size())});
        }
    } else {
        struct Acc {
            std::string path, exe, disp;
            std::uint64_t dl{}, ul{};
            std::set<std::string> days;
        };
        std::unordered_map<std::string, Acc> apps;
        for (const auto& day : history_.days) {
            if (per_filter &&
                period_key_and_label(day.date, per_filter->granularity).key != per_filter->key) {
                continue;
            }
            for (const auto& e : day.applications) {
                if (e.download_bytes == 0U && e.upload_bytes == 0U) {
                    continue;
                }
                auto& a = apps[canonical_history_key(e)];
                if (a.path.empty()) {
                    a.path = e.executable_path;
                }
                if (a.exe.empty()) {
                    a.exe = e.executable_name;
                }
                if (!e.display_name.empty() &&
                    (a.disp.empty() || (a.disp == a.exe && e.display_name != e.executable_name))) {
                    a.disp = e.display_name;
                }
                a.dl += e.download_bytes;
                a.ul += e.upload_bytes;
                a.days.insert(day.date);
            }
        }
        for (const auto& [k, a] : apps) {
            std::string primary = k;
            if (!a.disp.empty()) {
                primary = a.disp;
            } else if (!a.exe.empty()) {
                primary = a.exe;
            }
            out.rows.push_back({.is_period = false,
                                .can_drill_down = can_drill,
                                .id = k,
                                .primary_label = std::move(primary),
                                .secondary_label = a.path,
                                .executable_path = a.path,
                                .executable_name = a.exe,
                                .download_bytes = a.dl,
                                .upload_bytes = a.ul,
                                .total_bytes = a.dl + a.ul,
                                .badge_count = static_cast<std::uint32_t>(a.days.size())});
        }
    }

    if (!history_search_.empty()) {
        std::erase_if(out.rows, [&](const HistoryTableRow& r) {
            return !contains_icase({r.primary_label, history_search_}) &&
                   !contains_icase({r.secondary_label, history_search_}) &&
                   !contains_icase({r.executable_name, history_search_}) &&
                   !contains_icase({r.id, history_search_});
        });
    }
    std::uint64_t max_b = 0U;
    for (const auto& r : out.rows) {
        max_b = std::max(max_b, r.total_bytes);
        out.total_download_bytes += r.download_bytes;
        out.total_upload_bytes += r.upload_bytes;
        out.total_bytes += r.total_bytes;
    }
    for (auto& r : out.rows) {
        r.fill_percent =
            calculate_history_bar_fill_percent({r.total_bytes, max_b, history_scale_mode_});
        r.download_share_percent = r.total_bytes > 0U
                                       ? static_cast<float>((static_cast<double>(r.download_bytes) /
                                                             static_cast<double>(r.total_bytes)) *
                                                            100.0)
                                       : 0.0F;
    }

    const bool desc = (history_sort_dir_ == HistorySortDirection::Desc);
    std::ranges::sort(out.rows, [&](const HistoryTableRow& a, const HistoryTableRow& b) {
        auto cmp_u64 = [](std::uint64_t x, std::uint64_t y) { return (x > y) - (x < y); };
        int cmp = 0;
        switch (history_sort_field_) {
        case HistorySortField::Name:
            cmp = a.is_period
                      ? a.id.compare(b.id)
                      : to_lower_copy(a.primary_label).compare(to_lower_copy(b.primary_label));
            break;
        case HistorySortField::Download:
            cmp = cmp_u64(a.download_bytes, b.download_bytes);
            break;
        case HistorySortField::Upload:
            cmp = cmp_u64(a.upload_bytes, b.upload_bytes);
            break;
        case HistorySortField::Total:
            cmp = cmp_u64(a.total_bytes, b.total_bytes);
            break;
        }
        if (cmp == 0) {
            return b.id < a.id;
        }
        return desc ? (cmp > 0) : (cmp < 0);
    });
    cached_history_view_ = std::move(out);
}

void SettingsViewModel::sync_toggle_targets(bool immediate) noexcept {
    const std::array<bool, kToggleCount> st{{
        config_.startup.ui_at_login,
        config_.floating.capsule_rate_mapping == config::CapsuleRateMapping::Logarithmic,
        config_.floating.auto_hide_enabled,
        config_.floating.ignore_hover_when_fullscreen,
        config_.floating.hide_capsule_when_fullscreen,
        config_.display.show_taskbar_monitor,
        config_.display.show_taskbar_speed,
        config_.display.show_taskbar_cpu_usage,
        config_.display.show_taskbar_cpu_temp,
        config_.display.show_taskbar_cpu_power,
        config_.display.show_taskbar_memory_usage,
        config_.display.show_taskbar_gpu_usage,
        config_.display.show_taskbar_gpu_memory,
    }};
    for (std::size_t i = 0U; i < kToggleCount; ++i) {
        const float tgt = st[i] ? 1.0F : 0.0F;
        if (immediate || reduced_motion_) {
            toggle_anims_[i].snap(tgt);
        } else if (std::fabs(toggle_anims_[i].target() - tgt) > 0.01F) {
            toggle_anims_[i].animate_to({tgt, 150.0F, kEaseOut});
        }
    }
}

float SettingsViewModel::toggle_progress(std::size_t index) const noexcept {
    return index < kToggleCount ? toggle_anims_[index].value() : 0.0F;
}

bool SettingsViewModel::advance_animations(float delta_ms) noexcept {
    bool chg = tab_enter_opacity_.advance(delta_ms);
    for (auto& a : toggle_anims_) {
        chg = a.advance(delta_ms) || chg;
    }
    if (!reduced_motion_ &&
        (update_status_.state == "Checking" || update_status_.state == "Downloading" ||
         update_status_.state == "Applying")) {
        spinner_angle_deg_ = std::fmod(spinner_angle_deg_ + (delta_ms * 0.36F), 360.0F);
        chg = true;
    }
    return chg;
}

bool SettingsViewModel::has_active_animations() const noexcept {
    return tab_enter_opacity_.is_active() ||
           std::ranges::any_of(toggle_anims_, [](const auto& a) { return a.is_active(); }) ||
           (!reduced_motion_ &&
            (update_status_.state == "Checking" || update_status_.state == "Downloading" ||
             update_status_.state == "Applying"));
}

} // namespace nfm::host::surface
