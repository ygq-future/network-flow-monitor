#include "network_flow_monitor/host/history/traffic_history_store.h"

#include "network_flow_monitor/host/lifecycle/in_process_collector.h"
#include "network_flow_monitor/host/platform/atomic_file.h"
#include "network_flow_monitor/process/identity_resolver.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>
#include <yyjson.h>

namespace nfm::host::history {
namespace {

std::string_view FirstNonEmpty(std::initializer_list<std::string_view> candidates) noexcept {
    for (const auto candidate : candidates) {
        if (!candidate.empty()) {
            return candidate;
        }
    }
    return {};
}

struct CounterReading {
    std::uint64_t total{};
    std::uint64_t baseline{};
};

std::uint64_t CumulativeDelta(CounterReading r) noexcept {
    return r.total >= r.baseline ? r.total - r.baseline : r.total;
}

constexpr std::uint64_t kMaxHistoryFileBytes = 16ULL * 1024ULL * 1024ULL;

struct DocDeleter {
    void operator()(yyjson_doc* d) const noexcept {
        yyjson_doc_free(d);
    }
};
struct MutDocDeleter {
    void operator()(yyjson_mut_doc* d) const noexcept {
        yyjson_mut_doc_free(d);
    }
};
using UniqueDoc = std::unique_ptr<yyjson_doc, DocDeleter>;
using UniqueMutDoc = std::unique_ptr<yyjson_mut_doc, MutDocDeleter>;

std::string NormalizeLowerPath(std::string_view input) {
    while (!input.empty() &&
           (input.front() == ' ' || input.front() == '\t' || input.front() == '"')) {
        input.remove_prefix(1U);
    }
    while (!input.empty() && (input.back() == ' ' || input.back() == '\t' || input.back() == '"')) {
        input.remove_suffix(1U);
    }
    std::string out;
    out.reserve(input.size());
    for (const char c : input) {
        if (c == '/') {
            out.push_back('\\');
        } else if (c >= 'A' && c <= 'Z') {
            out.push_back(static_cast<char>(c + ('a' - 'A')));
        } else {
            out.push_back(c);
        }
    }
    return out;
}

bool IsValidDateYmd(std::string_view d) noexcept {
    if (d.size() != 10U || d[4] != '-' || d[7] != '-') {
        return false;
    }
    constexpr std::array<std::size_t, 8> kDigits{0U, 1U, 2U, 3U, 5U, 6U, 8U, 9U};
    return std::ranges::all_of(kDigits, [d](std::size_t i) { return d[i] >= '0' && d[i] <= '9'; });
}

struct AppMeta {
    std::string_view key;
    std::string_view exe_path;
    std::string_view exe_name;
    std::string_view display;
};

void MergeMeta(TrafficHistoryAppEntry& e, const AppMeta& m) {
    if (e.app_id.empty()) {
        e.app_id = std::string{m.key};
    }
    if (!m.exe_path.empty() && e.executable_path.empty()) {
        e.executable_path = std::string{m.exe_path};
    }
    if (!m.exe_name.empty() && e.executable_name.empty()) {
        e.executable_name = std::string{m.exe_name};
    }
    if (!m.display.empty() && (e.display_name.empty() ||
                               (e.display_name == e.executable_name && m.display != m.exe_name))) {
        e.display_name = std::string{m.display};
    }
}

bool CompareAppsDesc(const TrafficHistoryAppEntry& a, const TrafficHistoryAppEntry& b) noexcept {
    const auto ta = a.download_bytes + a.upload_bytes;
    const auto tb = b.download_bytes + b.upload_bytes;
    return ta != tb ? (ta > tb) : (a.app_id < b.app_id);
}

} // namespace

std::string current_local_date_ymd() {
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    std::array<char, 16> buf{};
    const int n =
        std::snprintf(buf.data(), buf.size(), "%04u-%02u-%02u", static_cast<unsigned>(st.wYear),
                      static_cast<unsigned>(st.wMonth), static_cast<unsigned>(st.wDay));
    return n > 0 ? std::string{buf.data(), static_cast<std::size_t>(n)} : std::string{"1970-01-01"};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::string normalize_history_app_key(std::string_view app_id, std::string_view executable_path,
                                      std::string_view display_name) {
    const std::string cdisp = process::CanonicalizeExecutablePathOrName(display_name);
    std::string name;
    if (!executable_path.empty()) {
        name = lifecycle::extract_executable_filename(process::CanonicalizeExecutableWithHint(
            {.path_or_name = executable_path, .executable_hint = cdisp}));
    }
    if (name.empty() && !cdisp.empty()) {
        name = lifecycle::extract_executable_filename(cdisp);
    }
    if (name.empty() && !app_id.empty()) {
        std::string_view id = app_id;
        for (const std::string_view pfx :
             {"exe:", "executable:", "package-app:", "package-family:", "system:"}) {
            if (id.starts_with(pfx)) {
                id.remove_prefix(pfx.size());
                break;
            }
        }
        name = lifecycle::extract_executable_filename(process::CanonicalizeExecutableWithHint(
            {.path_or_name = id, .executable_hint = cdisp}));
    }
    return name.empty() ? std::string{} : ("exe:" + NormalizeLowerPath(name));
}

TrafficHistoryStore::TrafficHistoryStore(std::filesystem::path file_path,
                                         LocalDateProvider date_provider)
    : file_path_(std::move(file_path)),
      date_provider_(date_provider ? std::move(date_provider) : current_local_date_ymd) {}

void TrafficHistoryStore::set_file_path(std::filesystem::path file_path) {
    const std::scoped_lock lock(mutex_);
    file_path_ = std::move(file_path);
}
std::filesystem::path TrafficHistoryStore::file_path() const {
    const std::scoped_lock lock(mutex_);
    return file_path_;
}
void TrafficHistoryStore::set_date_provider(LocalDateProvider date_provider) {
    const std::scoped_lock lock(mutex_);
    if (date_provider) {
        date_provider_ = std::move(date_provider);
    }
}
void TrafficHistoryStore::on_session_reset(std::string_view collector_instance_id) {
    const std::scoped_lock lock(mutex_);
    if (active_collector_instance_id_ != collector_instance_id) {
        active_collector_instance_id_ = std::string{collector_instance_id};
        session_baselines_.clear();
    }
}

bool TrafficHistoryStore::load() {
    std::filesystem::path path;
    {
        const std::scoped_lock lock(mutex_);
        path = file_path_;
    }
    const auto raw = platform::ReadFileUtf8(path, kMaxHistoryFileBytes);
    if (!raw) {
        return false;
    }
    const UniqueDoc doc{yyjson_read(raw->data(), raw->size(), 0)};
    auto* root = doc ? yyjson_doc_get_root(doc.get()) : nullptr;
    auto* days_val =
        (root != nullptr && yyjson_is_obj(root)) ? yyjson_obj_get(root, "days") : nullptr;
    if (days_val == nullptr || !yyjson_is_arr(days_val)) {
        return false;
    }

    std::map<std::string, std::map<std::string, TrafficHistoryAppEntry>> loaded;
    bool migrated = false;
    std::size_t di = 0U;
    std::size_t dmax = 0U;
    yyjson_val* day_obj = nullptr;
    yyjson_arr_foreach(days_val, di, dmax, day_obj) {
        if (!yyjson_is_obj(day_obj)) {
            continue;
        }
        auto* dv = yyjson_obj_get(day_obj, "date");
        auto* av = yyjson_obj_get(day_obj, "applications");
        if (dv == nullptr || !yyjson_is_str(dv) || av == nullptr || !yyjson_is_arr(av)) {
            continue;
        }
        const std::string_view date_sv{yyjson_get_str(dv), yyjson_get_len(dv)};
        if (!IsValidDateYmd(date_sv)) {
            continue;
        }
        auto& app_map = loaded[std::string{date_sv}];
        std::size_t ai = 0U;
        std::size_t amax = 0U;
        yyjson_val* aobj = nullptr;
        yyjson_arr_foreach(av, ai, amax, aobj) {
            if (app_map.size() >= kMaximumAppsPerDay) {
                break;
            }
            if (!yyjson_is_obj(aobj)) {
                continue;
            }
            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
            auto get_s = [&](const char* k1, const char* k2) -> std::string {
                auto* v = yyjson_obj_get(aobj, k1);
                if (v == nullptr || !yyjson_is_str(v)) {
                    v = yyjson_obj_get(aobj, k2);
                }
                return (v != nullptr && yyjson_is_str(v))
                           ? std::string{yyjson_get_str(v), yyjson_get_len(v)}
                           : std::string{};
            };
            // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
            auto get_u = [&](const char* k1, const char* k2) -> std::uint64_t {
                auto* v = yyjson_obj_get(aobj, k1);
                if (v == nullptr || !yyjson_is_uint(v)) {
                    v = yyjson_obj_get(aobj, k2);
                }
                return (v != nullptr && yyjson_is_uint(v)) ? yyjson_get_uint(v) : 0U;
            };
            const std::uint64_t dl = get_u("download_bytes", "downloadBytes");
            const std::uint64_t ul = get_u("upload_bytes", "uploadBytes");
            if (dl == 0U && ul == 0U) {
                continue;
            }
            const std::string aid = get_s("app_id", "appId");
            const std::string raw_p = get_s("executable_path", "executablePath");
            const std::string raw_n = get_s("executable_name", "executableName");
            const std::string raw_d = get_s("display_name", "displayName");
            std::string disp = process::CanonicalizeExecutablePathOrName(raw_d);
            const std::string ep = process::CanonicalizeExecutableWithHint(
                {.path_or_name = raw_p, .executable_hint = disp});
            std::string en = process::CanonicalizeExecutableWithHint(
                {.path_or_name = raw_n, .executable_hint = disp});
            const std::string key = normalize_history_app_key(aid, ep, disp);
            if (key.empty()) {
                continue;
            }
            if (en.empty()) {
                const std::string_view src = FirstNonEmpty({ep, disp, aid});
                en = process::CanonicalizeExecutableWithHint(
                    {.path_or_name = lifecycle::extract_executable_filename(src),
                     .executable_hint = disp});
            }
            if (disp.empty()) {
                disp = !en.empty() ? en : key;
            }
            if (app_map.contains(key) || key != aid || ep != raw_p || en != raw_n ||
                disp != raw_d) {
                migrated = true;
            }
            auto& ex = app_map[key];
            MergeMeta(ex, {.key = key, .exe_path = ep, .exe_name = en, .display = disp});
            ex.download_bytes += dl;
            ex.upload_bytes += ul;
        }
        if (app_map.empty()) {
            loaded.erase(std::string{date_sv});
        }
    }
    while (loaded.size() > kMaximumTrafficHistoryDays) {
        loaded.erase(loaded.begin());
    }
    const std::scoped_lock lock(mutex_);
    days_ = std::move(loaded);
    dirty_ = migrated;
    return true;
}

bool TrafficHistoryStore::save() {
    std::filesystem::path target;
    std::string json;
    {
        const std::scoped_lock lock(mutex_);
        target = file_path_;
        if (target.empty()) {
            return false;
        }
        const UniqueMutDoc doc{yyjson_mut_doc_new(nullptr)};
        auto* d = doc.get();
        auto* root = yyjson_mut_obj(d);
        yyjson_mut_doc_set_root(d, root);
        yyjson_mut_obj_add_uint(d, root, "schema_version", kTrafficHistorySchemaVersion);
        auto* days_arr = yyjson_mut_arr(d);
        yyjson_mut_obj_add_val(d, root, "days", days_arr);
        for (auto it = days_.rbegin(); it != days_.rend(); ++it) {
            std::vector<const TrafficHistoryAppEntry*> apps;
            std::uint64_t day_dl = 0U;
            std::uint64_t day_ul = 0U;
            for (const auto& [_, e] : it->second) {
                if (e.download_bytes > 0U || e.upload_bytes > 0U) {
                    day_dl += e.download_bytes;
                    day_ul += e.upload_bytes;
                    apps.push_back(&e);
                }
            }
            if (apps.empty()) {
                continue;
            }
            std::ranges::sort(apps, [](const auto* a, const auto* b) noexcept {
                return CompareAppsDesc(*a, *b);
            });
            auto* dobj = yyjson_mut_obj(d);
            yyjson_mut_obj_add_str(d, dobj, "date", it->first.c_str());
            yyjson_mut_obj_add_uint(d, dobj, "total_download_bytes", day_dl);
            yyjson_mut_obj_add_uint(d, dobj, "total_upload_bytes", day_ul);
            auto* aarr = yyjson_mut_arr(d);
            yyjson_mut_obj_add_val(d, dobj, "applications", aarr);
            for (const auto* e : apps) {
                auto* aobj = yyjson_mut_obj(d);
                yyjson_mut_obj_add_str(d, aobj, "app_id", e->app_id.c_str());
                yyjson_mut_obj_add_str(d, aobj, "executable_path", e->executable_path.c_str());
                yyjson_mut_obj_add_str(d, aobj, "executable_name", e->executable_name.c_str());
                yyjson_mut_obj_add_str(d, aobj, "display_name", e->display_name.c_str());
                yyjson_mut_obj_add_uint(d, aobj, "download_bytes", e->download_bytes);
                yyjson_mut_obj_add_uint(d, aobj, "upload_bytes", e->upload_bytes);
                yyjson_mut_arr_append(aarr, aobj);
            }
            yyjson_mut_arr_append(days_arr, dobj);
        }
        std::size_t len = 0U;
        char* raw = yyjson_mut_write(d, YYJSON_WRITE_PRETTY_TWO_SPACES, &len);
        if (raw == nullptr) {
            return false;
        }
        json.assign(raw, len);
        std::free(raw); // NOLINT(cppcoreguidelines-no-malloc)
    }
    if (!platform::WriteFileAtomically(target, json)) {
        return false;
    }
    const std::scoped_lock lock(mutex_);
    dirty_ = false;
    return true;
}

bool TrafficHistoryStore::save_if_dirty() {
    {
        const std::scoped_lock lock(mutex_);
        if (!dirty_) {
            return true;
        }
    }
    return save();
}

bool TrafficHistoryStore::record_snapshot(const RankingSnapshot& snapshot,
                                          const std::vector<std::string>& excluded_programs) {
    const std::scoped_lock lock(mutex_);
    const std::string today = date_provider_ ? date_provider_() : current_local_date_ymd();
    if (!IsValidDateYmd(today)) {
        return false;
    }
    bool recorded = false;
    for (const auto& app : snapshot.applications) {
        if (app.id.empty() || app.id.starts_with("collector:")) {
            continue;
        }
        auto [it, inserted] = session_baselines_.try_emplace(
            app.id, AppCumulativeBaseline{app.total_download_bytes, app.total_upload_bytes});
        const std::uint64_t ddl =
            inserted ? app.total_download_bytes
                     : CumulativeDelta({app.total_download_bytes, it->second.total_download_bytes});
        const std::uint64_t dul =
            inserted ? app.total_upload_bytes
                     : CumulativeDelta({app.total_upload_bytes, it->second.total_upload_bytes});
        it->second = {app.total_download_bytes, app.total_upload_bytes};
        if (ddl == 0U && dul == 0U) {
            continue;
        }
        const std::string dhint = process::CanonicalizeExecutablePathOrName(app.display_name);
        const std::string cep = process::CanonicalizeExecutableWithHint(
            {.path_or_name = app.executable_path, .executable_hint = dhint});
        if (lifecycle::is_application_excluded(app.id, cep, dhint, excluded_programs)) {
            continue;
        }
        const std::string key = normalize_history_app_key(app.id, cep, dhint);
        if (key.empty()) {
            continue;
        }
        auto& day_apps = days_[today];
        if (!day_apps.contains(key) && day_apps.size() >= kMaximumAppsPerDay) {
            continue;
        }
        const std::string_view fb = FirstNonEmpty({cep, dhint, app.id});
        std::string en = process::CanonicalizeExecutableWithHint(
            {.path_or_name = lifecycle::extract_executable_filename(fb), .executable_hint = dhint});
        if (en.empty()) {
            en = dhint.empty() ? key : dhint;
        }
        auto& entry = day_apps[key];
        MergeMeta(
            entry,
            {.key = key, .exe_path = cep, .exe_name = en, .display = dhint.empty() ? en : dhint});
        entry.download_bytes += ddl;
        entry.upload_bytes += dul;
        recorded = true;
    }
    if (recorded) {
        while (days_.size() > kMaximumTrafficHistoryDays) {
            days_.erase(days_.begin());
        }
        dirty_ = true;
    }
    return recorded;
}

TrafficHistory TrafficHistoryStore::export_dto(
    const std::vector<std::string>& excluded_programs) const {
    TrafficHistory dto{.schema_version = kTrafficHistorySchemaVersion};
    const std::scoped_lock lock(mutex_);
    dto.days.reserve(days_.size());
    for (auto it = days_.rbegin(); it != days_.rend(); ++it) {
        TrafficHistoryDay day{.date = it->first};
        day.applications.reserve(it->second.size());
        for (const auto& [_, e] : it->second) {
            if ((e.download_bytes == 0U && e.upload_bytes == 0U) ||
                lifecycle::is_application_excluded(e.app_id, e.executable_path, e.display_name,
                                                   excluded_programs)) {
                continue;
            }
            day.total_download_bytes += e.download_bytes;
            day.total_upload_bytes += e.upload_bytes;
            day.applications.push_back(e);
        }
        if (!day.applications.empty()) {
            std::ranges::sort(day.applications, CompareAppsDesc);
            dto.days.push_back(std::move(day));
        }
    }
    return dto;
}

bool TrafficHistoryStore::is_dirty() const noexcept {
    const std::scoped_lock lock(mutex_);
    return dirty_;
}

} // namespace nfm::host::history
