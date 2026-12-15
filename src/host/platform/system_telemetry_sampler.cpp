#include "network_flow_monitor/host/platform/system_telemetry_sampler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <string>
#include <string_view>

namespace nfm::host::platform {
namespace {

constexpr double kBytesPerGib = 1024.0 * 1024.0 * 1024.0;
constexpr double kMilliwattsPerWatt = 1000.0;
constexpr double kKelvinTenthsZeroC = 2731.5;
constexpr double kMinValidC = 1.0;
constexpr double kMaxValidC = 135.0;
constexpr std::uint64_t kMinDedicatedVram = 512ULL * 1024ULL * 1024ULL;
constexpr std::uint32_t kGpuRefreshCadence = 30U;

#pragma pack(push, 4)
struct CoreTempSharedData {
    std::array<std::uint32_t, 256> uiLoad{};
    std::array<std::uint32_t, 128> uiTjMax{};
    std::uint32_t uiCoreCnt{0};
    std::uint32_t uiCPUCnt{0};
    std::array<float, 256> fTemp{};
    float fVID{0.0F};
    float fCPUSpeed{0.0F};
    float fFSBSpeed{0.0F};
    float fMultiplier{0.0F};
    std::array<char, 100> sCPUName{};
    unsigned char ucFahrenheit{0};
    unsigned char ucDeltaToTjMax{0};
};
#pragma pack(pop)

[[nodiscard]] bool is_bios_dummy_dk(double raw) noexcept {
    const long long r = std::llround(raw);
    return r == 3010LL || r == 3009LL || r == 3030LL || r == 2942LL || r == 2732LL;
}

[[nodiscard]] std::optional<double> sample_coretemp_celsius() noexcept {
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"CoreTempMappingObject");
    if (map == nullptr) {
        map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\CoreTempMappingObject");
    }
    if (map == nullptr) {
        return std::nullopt;
    }
    std::optional<double> max_c{};
    if (const void* view = MapViewOfFile(map, FILE_MAP_READ, 0U, 0U, sizeof(CoreTempSharedData));
        view != nullptr) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(view, &mbi, sizeof(mbi)) >= sizeof(mbi) &&
            mbi.RegionSize >= sizeof(CoreTempSharedData)) {
            const auto* d = static_cast<const CoreTempSharedData*>(view);
            const std::size_t cpus = std::clamp<std::size_t>(d->uiCPUCnt, 1U, 128U);
            const std::size_t cores = std::min<std::size_t>(
                static_cast<std::size_t>(d->uiCoreCnt) * cpus, d->fTemp.size());
            for (std::size_t i = 0U; i < cores; ++i) {
                auto t = static_cast<double>(d->fTemp[i]);
                if (!std::isfinite(t) || t <= 0.0) {
                    continue;
                }
                if (d->ucDeltaToTjMax != 0U && d->uiTjMax[0] > 0U) {
                    t = static_cast<double>(d->uiTjMax[0]) - t;
                }
                if (d->ucFahrenheit != 0U) {
                    t = (t - 32.0) * 5.0 / 9.0;
                }
                if (t >= kMinValidC && t <= kMaxValidC && (!max_c || t > *max_c)) {
                    max_c = t;
                }
            }
        }
        UnmapViewOfFile(view);
    }
    CloseHandle(map);
    return max_c;
}

[[nodiscard]] std::uint64_t ft_to_u64(const FILETIME& ft) noexcept {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32U) |
           static_cast<std::uint64_t>(ft.dwLowDateTime);
}

[[nodiscard]] bool contains_icase(std::wstring_view hay, std::wstring_view needle) noexcept {
    return !needle.empty() && hay.size() >= needle.size() &&
           !std::ranges::search(hay, needle, [](wchar_t a, wchar_t b) noexcept {
                return std::towlower(a) == std::towlower(b);
            }).empty();
}

struct ParsedGpuLuid {
    LUID luid{};
    bool valid{false};
};

[[nodiscard]] bool parse_hex_u32(std::wstring_view sv, unsigned long& out) noexcept {
    if (sv.empty() || sv.size() > 16U) {
        return false;
    }
    std::array<wchar_t, 20> buf{};
    for (std::size_t i = 0U; i < sv.size(); ++i) {
        buf[i] = sv[i];
    }
    wchar_t* end = nullptr;
    out = std::wcstoul(buf.data(), &end, 16);
    return end != buf.data();
}

[[nodiscard]] ParsedGpuLuid parse_luid_from_instance(std::wstring_view inst) noexcept {
    constexpr std::wstring_view kPrefix = L"luid_0x";
    const std::size_t pos = inst.find(kPrefix);
    if (pos == std::wstring_view::npos) {
        return {};
    }
    const std::wstring_view rest = inst.substr(pos + kPrefix.size());
    const std::size_t sep = rest.find(L"_0x");
    if (sep == std::wstring_view::npos) {
        return {};
    }
    unsigned long hi = 0U;
    unsigned long lo = 0U;
    const std::wstring_view lo_part = rest.substr(sep + 3U);
    const std::size_t lo_end = lo_part.find(L'_');
    if (!parse_hex_u32(rest.substr(0U, sep), hi) ||
        !parse_hex_u32(lo_part.substr(0U, lo_end), lo)) {
        return {};
    }
    return {LUID{.LowPart = static_cast<DWORD>(lo), .HighPart = static_cast<LONG>(hi)}, true};
}

[[nodiscard]] std::wstring extract_engine_type(std::wstring_view inst) {
    constexpr std::wstring_view kTag = L"_engtype_";
    const std::size_t pos = inst.find(kTag);
    return pos == std::wstring_view::npos ? L"default"
                                          : std::wstring(inst.substr(pos + kTag.size()));
}

[[nodiscard]] std::uint64_t query_registry_max_vram(std::wstring_view desc) noexcept {
    if (desc.empty()) {
        return 0U;
    }
    try {
        static std::wstring cached_desc;
        static std::uint64_t cached_bytes = 0U;
        if (cached_desc == desc) {
            return cached_bytes;
        }
        HKEY cls = nullptr;
        constexpr const wchar_t* kPath =
            L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kPath, 0U, KEY_READ, &cls) != ERROR_SUCCESS) {
            return 0U;
        }
        std::uint64_t best = 0U;
        for (DWORD idx = 0U; idx < 64U; ++idx) {
            std::array<wchar_t, 64> name{};
            auto len = static_cast<DWORD>(name.size());
            if (RegEnumKeyExW(cls, idx, name.data(), &len, nullptr, nullptr, nullptr, nullptr) !=
                ERROR_SUCCESS) {
                break;
            }
            if (name[0] < L'0' || name[0] > L'9') {
                continue;
            }
            HKEY sub = nullptr;
            if (RegOpenKeyExW(cls, name.data(), 0U, KEY_READ, &sub) != ERROR_SUCCESS) {
                continue;
            }
            std::array<wchar_t, 128> dbuf{};
            auto dsz = static_cast<DWORD>(dbuf.size() * sizeof(wchar_t));
            DWORD dtype = 0U;
            if (RegQueryValueExW(sub, L"DriverDesc", nullptr, &dtype,
                                 reinterpret_cast<LPBYTE>(dbuf.data()), &dsz) == ERROR_SUCCESS &&
                (dtype == REG_SZ || dtype == REG_EXPAND_SZ) &&
                std::wstring_view(dbuf.data()) == desc) {
                std::uint64_t qw = 0U;
                DWORD qsz = sizeof(qw);
                DWORD qtype = 0U;
                if (RegQueryValueExW(sub, L"HardwareInformation.qwMemorySize", nullptr, &qtype,
                                     reinterpret_cast<LPBYTE>(&qw), &qsz) == ERROR_SUCCESS &&
                    qtype == REG_QWORD) {
                    best = std::max(best, qw);
                }
            }
            RegCloseKey(sub);
        }
        RegCloseKey(cls);
        cached_desc.assign(desc);
        cached_bytes = best;
        return best;
    } catch (...) {
        return 0U;
    }
}

template <typename Fn>
void for_each_pdh_item(void* handle, std::vector<std::uint8_t>& scratch, const Fn& cb) {
    if (handle == nullptr) {
        return;
    }
    DWORD sz = 0U;
    DWORD cnt = 0U;
    auto* c = static_cast<PDH_HCOUNTER>(handle);
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &sz, &cnt, nullptr) !=
            static_cast<PDH_STATUS>(PDH_MORE_DATA) ||
        sz == 0U) {
        return;
    }
    if (scratch.size() < sz) {
        scratch.resize(static_cast<std::size_t>(sz) + 4096U);
    }
    sz = static_cast<DWORD>(scratch.size());
    auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(scratch.data());
    if (PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &sz, &cnt, items) != ERROR_SUCCESS) {
        return;
    }
    for (DWORD i = 0U; i < cnt; ++i) {
        const auto& it = items[i];
        if (it.szName != nullptr && (it.FmtValue.CStatus == PDH_CSTATUS_VALID_DATA ||
                                     it.FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)) {
            cb(std::wstring_view(it.szName), it.FmtValue.doubleValue);
        }
    }
}

} // namespace

SystemTelemetrySampler::SystemTelemetrySampler() {
    pdh_buffer_.reserve(16384U);
}

SystemTelemetrySampler::~SystemTelemetrySampler() noexcept {
    if (pdh_query_ != nullptr) {
        PdhCloseQuery(static_cast<PDH_HQUERY>(pdh_query_));
        pdh_query_ = nullptr;
    }
}

void SystemTelemetrySampler::ensure_initialized() noexcept {
    if (!initialized_) {
        initialized_ = true;
        FILETIME idle{};
        FILETIME kern{};
        FILETIME user{};
        if (GetSystemTimes(&idle, &kern, &user) != FALSE) {
            prev_idle_ticks_ = ft_to_u64(idle);
            prev_total_ticks_ = ft_to_u64(kern) + ft_to_u64(user);
        }
    }
    if ((pdh_query_ != nullptr && cpu_utility_counter_ != nullptr &&
         cpu_power_counter_ != nullptr && thermal_zone_counter_ != nullptr &&
         gpu_engine_counter_ != nullptr && gpu_adapter_mem_counter_ != nullptr &&
         gpu_adapter_shared_mem_counter_ != nullptr) ||
        (sample_count_ > 0U && (sample_count_ % 5U) != 0U)) {
        return;
    }
    if (pdh_query_ == nullptr) {
        PDH_HQUERY q = nullptr;
        if (PdhOpenQueryW(nullptr, 0U, &q) != ERROR_SUCCESS || q == nullptr) {
            return;
        }
        pdh_query_ = q;
    }
    auto* q = static_cast<PDH_HQUERY>(pdh_query_);
    bool added = false;
    auto bind = [&](void*& slot, const wchar_t* primary, const wchar_t* fallback = nullptr) {
        if (slot != nullptr) {
            return;
        }
        PDH_HCOUNTER c = nullptr;
        if (PdhAddEnglishCounterW(q, primary, 0U, &c) == ERROR_SUCCESS ||
            (fallback != nullptr && PdhAddEnglishCounterW(q, fallback, 0U, &c) == ERROR_SUCCESS)) {
            slot = c;
            added = true;
        }
    };
    bind(cpu_utility_counter_, L"\\Processor Information(_Total)\\% Processor Time",
         L"\\Processor(_Total)\\% Processor Time");
    bind(cpu_power_counter_, L"\\Energy Meter(*)\\Power");
    bind(thermal_zone_counter_, L"\\Thermal Zone Information(*)\\High Precision Temperature");
    bind(gpu_engine_counter_, L"\\GPU Engine(*)\\Utilization Percentage");
    bind(gpu_adapter_mem_counter_, L"\\GPU Adapter Memory(*)\\Dedicated Usage");
    bind(gpu_adapter_shared_mem_counter_, L"\\GPU Adapter Memory(*)\\Shared Usage");
    if (added) {
        static_cast<void>(PdhCollectQueryData(q));
    }
}

void SystemTelemetrySampler::refresh_gpu_adapters_if_needed() noexcept {
    if (!gpu_adapters_.empty() && (sample_count_ % kGpuRefreshCadence) != 0U) {
        return;
    }
    IDXGIFactory1* fac = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&fac))) ||
        fac == nullptr) {
        return;
    }
    std::vector<GpuAdapterInfo> found;
    try {
        for (UINT idx = 0U; idx < 32U; ++idx) {
            IDXGIAdapter1* adp = nullptr;
            if (fac->EnumAdapters1(idx, &adp) == DXGI_ERROR_NOT_FOUND || adp == nullptr) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            const HRESULT hr = adp->GetDesc1(&desc);
            adp->Release();
            if (FAILED(hr) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0U ||
                (desc.DedicatedVideoMemory == 0U && desc.SharedSystemMemory == 0U)) {
                continue;
            }
            if (std::ranges::any_of(found, [&](const GpuAdapterInfo& e) noexcept {
                    return e.luid.LowPart == desc.AdapterLuid.LowPart &&
                           e.luid.HighPart == desc.AdapterLuid.HighPart;
                })) {
                continue;
            }
            const auto ded = std::max(static_cast<std::uint64_t>(desc.DedicatedVideoMemory),
                                      query_registry_max_vram(desc.Description));
            found.push_back(
                {desc.AdapterLuid, ded, static_cast<std::uint64_t>(desc.SharedSystemMemory)});
        }
        if (!found.empty()) {
            gpu_adapters_ = std::move(found);
        }
    } catch (...) {
    }
    fac->Release();
}

double SystemTelemetrySampler::sample_cpu_fallback_percent() noexcept {
    FILETIME idle{};
    FILETIME kern{};
    FILETIME user{};
    if (GetSystemTimes(&idle, &kern, &user) == FALSE) {
        return 0.0;
    }
    const std::uint64_t i_now = ft_to_u64(idle);
    const std::uint64_t t_now = ft_to_u64(kern) + ft_to_u64(user);
    const std::uint64_t di = (i_now >= prev_idle_ticks_) ? (i_now - prev_idle_ticks_) : 0U;
    const std::uint64_t dt = (t_now >= prev_total_ticks_) ? (t_now - prev_total_ticks_) : 0U;
    prev_idle_ticks_ = i_now;
    prev_total_ticks_ = t_now;
    if (dt == 0U || di >= dt) {
        return 0.0;
    }
    return std::clamp(static_cast<double>(dt - di) * 100.0 / static_cast<double>(dt), 0.0, 100.0);
}

SystemTelemetrySnapshot SystemTelemetrySampler::sample() noexcept {
    ensure_initialized();
    refresh_gpu_adapters_if_needed();
    ++sample_count_;

    SystemTelemetrySnapshot snap{};
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms) != FALSE && ms.ullTotalPhys > 0U) {
        const std::uint64_t used =
            (ms.ullTotalPhys >= ms.ullAvailPhys) ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0U;
        snap.memory_used_gb = static_cast<double>(used) / kBytesPerGib;
        snap.memory_total_gb = static_cast<double>(ms.ullTotalPhys) / kBytesPerGib;
        snap.memory_usage_percent = std::clamp(
            static_cast<double>(used) * 100.0 / static_cast<double>(ms.ullTotalPhys), 0.0, 100.0);
    }
    snap.cpu_usage_percent = sample_cpu_fallback_percent();
    if (pdh_query_ == nullptr ||
        PdhCollectQueryData(static_cast<PDH_HQUERY>(pdh_query_)) != ERROR_SUCCESS) {
        return snap;
    }

    if (cpu_utility_counter_ != nullptr) {
        PDH_FMT_COUNTERVALUE v{};
        if (PdhGetFormattedCounterValue(static_cast<PDH_HCOUNTER>(cpu_utility_counter_),
                                        PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS &&
            (v.CStatus == PDH_CSTATUS_VALID_DATA || v.CStatus == PDH_CSTATUS_NEW_DATA) &&
            std::isfinite(v.doubleValue)) {
            snap.cpu_usage_percent = std::clamp(v.doubleValue, 0.0, 100.0);
        }
    }

    if (cpu_power_counter_ != nullptr) {
        double pkg_mw = 0.0;
        double tot_mw = 0.0;
        bool has_pkg = false;
        try {
            for_each_pdh_item(cpu_power_counter_, pdh_buffer_, [&](std::wstring_view n, double mw) {
                if (!std::isfinite(mw) || mw <= 0.0) {
                    return;
                }
                if ((contains_icase(n, L"_PKG") || contains_icase(n, L"package")) &&
                    (contains_icase(n, L"_PKG") || !contains_icase(n, L"_CORE"))) {
                    pkg_mw += mw;
                    has_pkg = true;
                } else if (n == L"_Total" || n == L"_total") {
                    tot_mw = mw;
                }
            });
        } catch (...) {
        }
        if (const double chosen = has_pkg ? pkg_mw : tot_mw; chosen > 0.0) {
            snap.cpu_package_power_watts = chosen / kMilliwattsPerWatt;
        }
    }

    snap.cpu_temperature_celsius = sample_coretemp_celsius();
    if (!snap.cpu_temperature_celsius && thermal_zone_counter_ != nullptr) {
        std::optional<double> tz01{};
        std::optional<double> max_t{};
        try {
            for_each_pdh_item(thermal_zone_counter_, pdh_buffer_,
                              [&](std::wstring_view n, double dk) {
                                  if (!std::isfinite(dk) || is_bios_dummy_dk(dk)) {
                                      return;
                                  }
                                  const double c = (dk - kKelvinTenthsZeroC) / 10.0;
                                  if (c < kMinValidC || c > kMaxValidC) {
                                      return;
                                  }
                                  if ((contains_icase(n, L"TZ01") || contains_icase(n, L"CPU")) &&
                                      (!tz01 || c > *tz01)) {
                                      tz01 = c;
                                  }
                                  if (!max_t || c > *max_t) {
                                      max_t = c;
                                  }
                              });
        } catch (...) {
        }
        snap.cpu_temperature_celsius = tz01 ? tz01 : max_t;
    }

    struct AdapterStats {
        LUID luid{};
        std::uint64_t tot_ded{0};
        std::uint64_t used_ded{0};
        std::uint64_t tot_shr{0};
        std::uint64_t used_shr{0};
        double max_util{0.0};
    };
    std::vector<AdapterStats> stats;
    try {
        stats.reserve(gpu_adapters_.size() + 2U);
        for (const auto& g : gpu_adapters_) {
            stats.push_back({g.luid, g.total_dedicated_bytes, 0U, g.total_shared_bytes, 0U, 0.0});
        }
        auto find_or_add = [&](LUID l) -> AdapterStats* {
            for (auto& s : stats) {
                if (s.luid.LowPart == l.LowPart && s.luid.HighPart == l.HighPart) {
                    return &s;
                }
            }
            stats.push_back({.luid = l});
            return &stats.back();
        };
        auto collect_mem = [&](void* ctr, bool dedicated) {
            for_each_pdh_item(ctr, pdh_buffer_, [&](std::wstring_view n, double val) {
                if (!std::isfinite(val) || val < 0.0) {
                    return;
                }
                if (const auto p = parse_luid_from_instance(n); p.valid) {
                    auto* s = find_or_add(p.luid);
                    auto& dst = dedicated ? s->used_ded : s->used_shr;
                    dst = std::max(dst, static_cast<std::uint64_t>(val));
                }
            });
        };
        collect_mem(gpu_adapter_mem_counter_, true);
        collect_mem(gpu_adapter_shared_mem_counter_, false);

        if (gpu_engine_counter_ != nullptr) {
            struct Bucket {
                LUID luid{};
                std::wstring eng;
                double sum{0.0};
            };
            std::vector<Bucket> buckets;
            for_each_pdh_item(gpu_engine_counter_, pdh_buffer_, [&](std::wstring_view n, double u) {
                if (!std::isfinite(u) || u <= 0.0) {
                    return;
                }
                const auto p = parse_luid_from_instance(n);
                if (!p.valid) {
                    return;
                }
                std::wstring eng = extract_engine_type(n);
                for (auto& b : buckets) {
                    if (b.luid.LowPart == p.luid.LowPart && b.luid.HighPart == p.luid.HighPart &&
                        b.eng == eng) {
                        b.sum += u;
                        return;
                    }
                }
                buckets.push_back({p.luid, std::move(eng), u});
            });
            for (const auto& b : buckets) {
                auto* s = find_or_add(b.luid);
                s->max_util = std::max(s->max_util, std::clamp(b.sum, 0.0, 100.0));
            }
        }

        if (!stats.empty()) {
            const AdapterStats* best = &stats.front();
            for (const auto& c : stats) {
                const bool cd = c.tot_ded >= kMinDedicatedVram;
                const bool bd = best->tot_ded >= kMinDedicatedVram;
                if ((cd && !bd) || (cd && bd && c.tot_ded > best->tot_ded) ||
                    (!cd && !bd &&
                     (c.used_shr > best->used_shr ||
                      (c.used_shr == best->used_shr && c.tot_shr > best->tot_shr)))) {
                    best = &c;
                }
            }
            double max_u = best->max_util;
            for (const auto& c : stats) {
                if (c.tot_ded > 0U || c.tot_shr > 0U) {
                    max_u = std::max(max_u, c.max_util);
                }
            }
            snap.gpu_usage_percent = std::clamp(max_u, 0.0, 100.0);
            const bool use_ded =
                best->tot_ded >= kMinDedicatedVram && (best->used_ded > 0U || best->used_shr == 0U);
            const std::uint64_t u_b = use_ded ? best->used_ded : best->used_shr;
            const std::uint64_t t_b = use_ded ? best->tot_ded : best->tot_shr;
            snap.gpu_vram_used_gb = static_cast<double>(u_b) / kBytesPerGib;
            snap.gpu_vram_total_gb = static_cast<double>(t_b) / kBytesPerGib;
            if (t_b > 0U) {
                snap.gpu_vram_usage_percent = std::clamp(
                    static_cast<double>(u_b) * 100.0 / static_cast<double>(t_b), 0.0, 100.0);
            }
        }
    } catch (...) {
    }
    return snap;
}

} // namespace nfm::host::platform
