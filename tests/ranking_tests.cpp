#include "network_flow_monitor/ranking/application_accumulator.h"
#include "network_flow_monitor/ranking/ranking_engine.h"

#include "support/test_context.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;
using nfm::ranking::AccumulationDisposition;
using nfm::ranking::AccumulationDuration;
using nfm::ranking::AccumulationError;
using nfm::ranking::AccumulationTimePoint;
using nfm::ranking::ApplicationAccumulator;
using nfm::ranking::ApplicationCounters;
using nfm::ranking::ApplicationMetadata;
using nfm::ranking::CounterSnapshot;
using nfm::ranking::CreateRankingEngine;
using nfm::ranking::RankedApplication;
using nfm::ranking::RankingEngine;
using nfm::ranking::RankingError;
using nfm::ranking::RankingOptions;
using nfm::ranking::RankingStatus;
using nfm::ranking::TrafficDirection;
using nfm::test::TestContext;

AccumulationTimePoint At(std::chrono::milliseconds off) {
    return AccumulationTimePoint{std::chrono::duration_cast<AccumulationDuration>(off)};
}

const ApplicationCounters* FindApp(const CounterSnapshot& snap, std::string_view id) {
    const auto it = std::ranges::find(snap.applications, id, &ApplicationCounters::id);
    return it != snap.applications.end() ? &(*it) : nullptr;
}

void CheckAccumulator(TestContext& ctx) {
    // Basic accumulation
    {
        ApplicationAccumulator acc;
        const ApplicationMetadata m{.display_name = "Browser", .icon_key = "browser.exe"};
        ctx.Check(
            acc.AddTraffic("app.browser", m, At(0ms), TrafficDirection::Upload, 128U).ok() &&
                acc.AddTraffic("app.browser", m, At(1ms), TrafficDirection::Download, 512U).ok() &&
                acc.AddTraffic("app.browser", m, At(2ms), TrafficDirection::Upload, 64U).ok(),
            "basic traffic accepted");
        const auto ts = std::chrono::steady_clock::time_point{1s};
        const auto snap = acc.MakeSnapshot(ts);
        const auto* app = FindApp(snap, "app.browser");
        ctx.Check(snap.captured_at == ts && snap.applications.size() == 1U && app != nullptr &&
                      app->metadata == m && app->upload_bytes == 192U &&
                      app->download_bytes == 512U,
                  "merged application counters");
    }
    // Validation & ordering
    {
        ApplicationAccumulator acc;
        const ApplicationMetadata empty{};
        ctx.Check(acc.AddTraffic("", empty, At(0ms), TrafficDirection::Upload, 1U).error ==
                      AccumulationError::EmptyApplicationId,
                  "empty ID rejected");
        ctx.Check(acc.AddTraffic("app.zero", empty, At(0ms), TrafficDirection::Upload, 0U).ok() &&
                      acc.AddTraffic("app.z", empty, At(0ms), TrafficDirection::Upload, 1U).ok() &&
                      acc.AddTraffic("app.a", empty, At(0ms), TrafficDirection::Download, 2U).ok(),
                  "valid entries accepted");
        const auto snap = acc.MakeSnapshot({});
        ctx.Check(snap.applications.size() == 2U && snap.applications[0].id == "app.a" &&
                      snap.applications[1].id == "app.z",
                  "sorted non-zero snapshot");
    }
    // Metadata enrichment & conflict counting
    {
        ApplicationAccumulator acc;
        ctx.Check(acc.AddTraffic("app.editor", {.display_name = "Editor"}, At(0ms),
                                 TrafficDirection::Upload, 1U)
                          .ok() &&
                      acc.AddTraffic("app.editor", {.icon_key = "editor.exe"}, At(1ms),
                                     TrafficDirection::Download, 1U)
                          .ok() &&
                      acc.AddTraffic("app.editor",
                                     {.display_name = "Other", .icon_key = "editor.exe"}, At(2ms),
                                     TrafficDirection::Upload, 1U)
                          .ok(),
                  "metadata observations accepted");
        const auto snap = acc.MakeSnapshot({});
        const auto* app = FindApp(snap, "app.editor");
        ctx.Check(app != nullptr && app->metadata.display_name == "Editor" &&
                      app->metadata.icon_key == "editor.exe" && acc.metadata_conflicts() == 1U,
                  "metadata rules");
    }
    // Overflow rollback
    {
        ApplicationAccumulator acc;
        const ApplicationMetadata orig{.display_name = "Stable", .icon_key = "stable.exe"};
        const auto umax = std::numeric_limits<std::uint64_t>::max();
        ctx.Check(acc.AddTraffic("app.stable", orig, At(0ms), TrafficDirection::Upload, umax).ok(),
                  "max counter accepted");
        ctx.Check(acc.AddTraffic("app.stable", {.display_name = "Changed", .icon_key = "c.exe"},
                                 At(1ms), TrafficDirection::Upload, 1U)
                          .error == AccumulationError::CounterOverflow,
                  "overflow rejected");
        const auto snap = acc.MakeSnapshot({});
        const auto* app = FindApp(snap, "app.stable");
        ctx.Check(app != nullptr && app->upload_bytes == umax && app->metadata == orig &&
                      acc.metadata_conflicts() == 0U,
                  "overflow rollback");
    }
    // Retention & watermark
    {
        ApplicationAccumulator acc;
        ctx.Check(acc.AddTraffic("app.short", {.display_name = "Short"}, At(0ms),
                                 TrafficDirection::Upload, 1U)
                          .ok() &&
                      acc.AddTraffic(nfm::ranking::kUnattributedApplicationId,
                                     {.display_name = "Unattributed"}, At(0ms),
                                     TrafficDirection::Download, 2U)
                          .ok(),
                  "retention entries accepted");
        ctx.Check(acc.AdvanceWatermark(At(15s)).evicted == 0U, "survives boundary");
        const auto exp = acc.AdvanceWatermark(At(15s) + AccumulationDuration{1});
        ctx.Check(exp.error == AccumulationError::None && exp.evicted == 1U &&
                      FindApp(acc.MakeSnapshot({}), nfm::ranking::kUnattributedApplicationId) !=
                          nullptr &&
                      acc.AdvanceWatermark(At(15s)).error ==
                          AccumulationError::WatermarkMovedBackward,
                  "expiry and watermark monotonicity");
    }
    // Capacity & Other overflow rollback
    {
        ApplicationAccumulator acc;
        bool filled = true;
        for (std::size_t i = 0U; i < nfm::ranking::kMaximumDynamicApplications; ++i) {
            filled = filled && acc.AddTraffic("app.cap." + std::to_string(i), {.display_name = "C"},
                                              At(0ms), TrafficDirection::Upload, 1U)
                                   .ok();
        }
        ctx.Check(filled && acc.AddTraffic(nfm::ranking::kUnattributedApplicationId,
                                           {.display_name = "Unattributed"}, At(0ms),
                                           TrafficDirection::Download, 3U)
                                .ok(),
                  "capacity filled");
        const auto umax = std::numeric_limits<std::uint64_t>::max();
        const auto agg = acc.AddTraffic("app.ov.1", {.display_name = "O"}, At(1ms),
                                        TrafficDirection::Download, umax);
        ctx.Check(agg.error == AccumulationError::None &&
                      agg.disposition == AccumulationDisposition::AggregatedToOther &&
                      acc.MakeSnapshot({}).applications.size() ==
                          nfm::ranking::kMaximumActiveApplications,
                  "aggregates into Other at capacity");
        const auto ex = acc.AddTraffic("app.cap.0", {.display_name = "C"}, At(2ms),
                                       TrafficDirection::Download, 5U);
        const auto ov = acc.AddTraffic("app.ov.2", {.display_name = "O"}, At(3ms),
                                       TrafficDirection::Download, 1U);
        const auto snap = acc.MakeSnapshot({});
        const auto* other = FindApp(snap, nfm::ranking::kOtherApplicationId);
        ctx.Check(ex.ok() && ex.disposition == AccumulationDisposition::Counted &&
                      ov.error == AccumulationError::CounterOverflow &&
                      ov.disposition == AccumulationDisposition::AggregatedToOther &&
                      other != nullptr && other->download_bytes == umax &&
                      other->metadata.display_name == "Other" &&
                      FindApp(snap, "app.ov.2") == nullptr,
                  "Other overflow rollback");
    }
}

struct Bytes {
    std::uint64_t up{};
    std::uint64_t dn{};
};

ApplicationCounters App(std::string id, Bytes b = {}) {
    return {std::move(id), {.display_name = "Application", .icon_key = "app.exe"}, b.up, b.dn};
}

CounterSnapshot Snap(std::chrono::milliseconds t, std::initializer_list<ApplicationCounters> apps) {
    return {std::chrono::steady_clock::time_point{t}, std::vector<ApplicationCounters>{apps}};
}

std::unique_ptr<RankingEngine> MakeEngine(TestContext& ctx, std::chrono::milliseconds win = 2000ms,
                                          std::uint8_t top_n = 5U) {
    auto c = CreateRankingEngine({win, top_n});
    ctx.Check(c.error == RankingError::None && c.engine != nullptr, "engine created");
    return std::move(c.engine);
}

void CheckRankingEngine(TestContext& ctx) {
    // Option validation
    const std::array<std::pair<RankingOptions, RankingError>, 6> bad_opts{{
        {{0ms, 5U}, RankingError::InvalidWindow},
        {{-1ms, 5U}, RankingError::InvalidWindow},
        {{499ms, 5U}, RankingError::InvalidWindow},
        {{10001ms, 5U}, RankingError::InvalidWindow},
        {{2000ms, 0U}, RankingError::InvalidTopN},
        {{2000ms, 21U}, RankingError::InvalidTopN},
    }};
    for (const auto& [opt, err] : bad_opts) {
        const auto c = CreateRankingEngine(opt);
        ctx.Check(c.engine == nullptr && c.error == err, "invalid option rejected");
    }

    // Warm-up & ready rate
    if (auto e = MakeEngine(ctx)) {
        const auto r1 = e->PushSnapshot(Snap(0ms, {App("app", {100U, 100U})}));
        const auto r2 = e->PushSnapshot(Snap(1999ms, {App("app", {200U, 300U})}));
        const auto r3 = e->PushSnapshot(Snap(2000ms, {App("app", {300U, 500U})}));
        ctx.Check(r1.accepted() && r1.snapshot.status == RankingStatus::WarmingUp &&
                      r1.snapshot.applications.empty() && r2.accepted() &&
                      r2.snapshot.status == RankingStatus::WarmingUp && r3.accepted() &&
                      r3.snapshot.status == RankingStatus::Ready &&
                      r3.snapshot.sampled_span == 2000ms && r3.snapshot.applications.size() == 1U,
                  "warm-up transitions to ready");
        ctx.CheckNear({r1.snapshot.total_rate.total_bytes_per_second(), 0.0}, "warm-up total 0");
        if (!r3.snapshot.applications.empty()) {
            ctx.CheckNear({r3.snapshot.applications[0].rate.upload_bytes_per_second, 100.0}, "up");
            ctx.CheckNear({r3.snapshot.applications[0].rate.download_bytes_per_second, 200.0},
                          "dn");
        }
        ctx.CheckNear({r3.snapshot.total_rate.total_bytes_per_second(), 300.0}, "total");
    }

    // Irregular intervals & late/single-sample app
    if (auto e = MakeEngine(ctx)) {
        ctx.Check(
            e->PushSnapshot(Snap(0ms, {App("base")})).accepted() &&
                e->PushSnapshot(Snap(700ms, {App("base", {700U, 0U}), App("late", {100U, 0U})}))
                    .accepted() &&
                e->PushSnapshot(Snap(1300ms, {App("base", {1300U, 0U}), App("late", {400U, 0U})}))
                    .accepted(),
            "irregular snapshots accepted");
        const auto r =
            e->PushSnapshot(Snap(2400ms, {App("base", {2400U, 0U}), App("late", {1800U, 0U}),
                                          App("single", {500U, 0U})}));
        ctx.Check(r.snapshot.status == RankingStatus::Ready && r.snapshot.sampled_span == 2400ms &&
                      r.snapshot.applications.size() == 2U &&
                      r.snapshot.diagnostics.ignored_single_sample_applications == 1U,
                  "irregular span and single-sample ignored");
        for (const auto& a : r.snapshot.applications) {
            ctx.CheckNear({a.rate.upload_bytes_per_second, 1000.0}, "per-app span rate");
        }
    }

    // Rejected pushes preserve state
    if (auto clean = MakeEngine(ctx), ch = MakeEngine(ctx); clean && ch) {
        const auto base = Snap(0ms, {App("app")});
        ctx.Check(clean->PushSnapshot(base).accepted() && ch->PushSnapshot(base).accepted(),
                  "baseline");
        ctx.Check(ch->PushSnapshot(Snap(0ms, {App("app")})).error ==
                          RankingError::NonIncreasingTimestamp &&
                      ch->PushSnapshot(Snap(-1ms, {App("app")})).error ==
                          RankingError::NonIncreasingTimestamp &&
                      ch->PushSnapshot(Snap(1000ms, {App("")})).error ==
                          RankingError::EmptyApplicationId &&
                      ch->PushSnapshot(Snap(1000ms, {App("app"), App("app", {1U, 1U})})).error ==
                          RankingError::DuplicateApplicationId,
                  "invalid pushes rejected");
        const auto r1 = clean->PushSnapshot(Snap(2000ms, {App("app", {2000U, 1000U})}));
        const auto r2 = ch->PushSnapshot(Snap(2000ms, {App("app", {2000U, 1000U})}));
        ctx.Check(r1.snapshot.status == r2.snapshot.status &&
                      r1.snapshot.sampled_span == r2.snapshot.sampled_span,
                  "state preserved");
        ctx.CheckNear({r1.snapshot.total_rate.upload_bytes_per_second,
                       r2.snapshot.total_rate.upload_bytes_per_second},
                      "up preserved");
        ctx.CheckNear({r1.snapshot.total_rate.download_bytes_per_second,
                       r2.snapshot.total_rate.download_bytes_per_second},
                      "dn preserved");
    }

    // Counter epochs (reset & uint64 wrap) + warm-up reset
    if (auto e = MakeEngine(ctx)) {
        const auto umax = std::numeric_limits<std::uint64_t>::max();
        ctx.Check(
            e->PushSnapshot(Snap(0ms, {App("reset", {1000U, 1000U}), App("wrap", {0U, umax})}))
                .accepted(),
            "epoch baseline");
        const auto rst =
            e->PushSnapshot(Snap(2000ms, {App("reset", {100U, 1500U}), App("wrap", {0U, 5U})}));
        ctx.Check(rst.accepted() && rst.snapshot.diagnostics.counter_discontinuities == 2U,
                  "discontinuities counted");
        if (const auto it =
                std::ranges::find(rst.snapshot.applications, "reset", &RankedApplication::id);
            it != rst.snapshot.applications.end()) {
            ctx.CheckNear({it->rate.upload_bytes_per_second, 0.0}, "reset up suppressed");
            ctx.CheckNear({it->rate.download_bytes_per_second, 250.0}, "dn continues");
        } else {
            ctx.Check(false, "reset app missing");
        }
        const auto rec =
            e->PushSnapshot(Snap(3000ms, {App("reset", {600U, 2000U}), App("wrap", {0U, 1005U})}));
        ctx.Check(rec.accepted() && rec.snapshot.diagnostics.counter_discontinuities == 0U,
                  "epoch recovered");
        if (const auto it =
                std::ranges::find(rec.snapshot.applications, "reset", &RankedApplication::id);
            it != rec.snapshot.applications.end()) {
            ctx.CheckNear({it->rate.upload_bytes_per_second, 500.0}, "reset up resumes");
        }
        if (const auto it =
                std::ranges::find(rec.snapshot.applications, "wrap", &RankedApplication::id);
            it != rec.snapshot.applications.end()) {
            ctx.CheckNear({it->rate.download_bytes_per_second, 1000.0}, "wrap dn resumes");
        }
    }
    if (auto e = MakeEngine(ctx)) {
        ctx.Check(e->PushSnapshot(Snap(0ms, {App("app", {1000U, 0U})})).accepted(), "warm base");
        const auto rst = e->PushSnapshot(Snap(500ms, {App("app", {100U, 0U})}));
        const auto rec = e->PushSnapshot(Snap(2000ms, {App("app", {1100U, 0U})}));
        ctx.Check(rst.snapshot.status == RankingStatus::WarmingUp &&
                      rst.snapshot.diagnostics.counter_discontinuities == 1U &&
                      rec.snapshot.status == RankingStatus::Ready &&
                      rec.snapshot.applications.size() == 1U &&
                      rec.snapshot.diagnostics.counter_discontinuities == 0U,
                  "warm-up reset recovers");
        if (!rec.snapshot.applications.empty()) {
            ctx.CheckNear({rec.snapshot.applications[0].rate.upload_bytes_per_second, 1000.0 / 1.5},
                          "warm-up reset rate");
        }
    }

    // Top-N tie-breaking, dynamic resizing, totals
    if (auto e = MakeEngine(ctx, 2000ms, 2U)) {
        ctx.Check(e->PushSnapshot(Snap(0ms, {App("a"), App("b"), App("c"), App("d"), App("zero")}))
                      .accepted(),
                  "top-N base");
        const auto r1 = e->PushSnapshot(
            Snap(2000ms, {App("a", {100U, 100U}), App("b", {0U, 200U}), App("c", {200U, 0U}),
                          App("d", {100U, 100U}), App("zero")}));
        ctx.Check(r1.snapshot.applications.size() == 2U && r1.snapshot.applications[0].id == "b" &&
                      r1.snapshot.applications[1].id == "a",
                  "top-N tie-breaking");
        ctx.CheckNear({r1.snapshot.total_rate.upload_bytes_per_second, 200.0}, "tot up");
        ctx.CheckNear({r1.snapshot.total_rate.download_bytes_per_second, 200.0}, "tot dn");
        ctx.Check(e->UpdateOptions({2000ms, 4U}) == RankingError::None, "top-N increase");
        const auto r2 = e->PushSnapshot(
            Snap(4000ms, {App("a", {200U, 200U}), App("b", {0U, 400U}), App("c", {400U, 0U}),
                          App("d", {200U, 200U}), App("zero")}));
        ctx.Check(r2.snapshot.applications.size() == 4U && r2.snapshot.applications[0].id == "b" &&
                      r2.snapshot.applications[1].id == "a" &&
                      r2.snapshot.applications[2].id == "d" &&
                      r2.snapshot.applications[3].id == "c",
                  "expanded order");
        ctx.Check(e->UpdateOptions({2000ms, 1U}) == RankingError::None &&
                      e->UpdateOptions({2000ms, 0U}) == RankingError::InvalidTopN,
                  "top-N decrease & invalid reject");
        const auto r3 = e->PushSnapshot(
            Snap(6000ms, {App("a", {300U, 300U}), App("b", {0U, 600U}), App("c", {600U, 0U}),
                          App("d", {300U, 300U}), App("zero")}));
        ctx.Check(r3.snapshot.applications.size() == 1U, "top-N kept");
    }

    // Window updates & disappearance
    if (auto e = MakeEngine(ctx)) {
        ctx.Check(e->PushSnapshot(Snap(0ms, {App("app")})).accepted() &&
                      e->PushSnapshot(Snap(500ms, {App("app", {500U, 0U})})).accepted() &&
                      e->PushSnapshot(Snap(1000ms, {App("app", {1000U, 0U})})).accepted() &&
                      e->UpdateOptions({500ms, 5U}) == RankingError::None,
                  "window decrease");
        const auto dec = e->PushSnapshot(Snap(1500ms, {App("app", {1500U, 0U})}));
        ctx.Check(dec.snapshot.status == RankingStatus::Ready &&
                      dec.snapshot.sampled_span == 500ms &&
                      e->UpdateOptions({2000ms, 5U}) == RankingError::None &&
                      e->PushSnapshot(Snap(2000ms, {App("app", {2000U, 0U})})).snapshot.status ==
                          RankingStatus::Ready &&
                      e->UpdateOptions({10001ms, 5U}) == RankingError::InvalidWindow &&
                      e->PushSnapshot(Snap(2500ms, {App("app", {2500U, 0U})})).snapshot.status ==
                          RankingStatus::Ready,
                  "window updates reuse history");
    }
    if (auto s = MakeEngine(ctx, 500ms, 5U)) {
        ctx.Check(s->PushSnapshot(Snap(0ms, {App("app")})).accepted() &&
                      s->PushSnapshot(Snap(500ms, {App("app", {500U, 0U})})).accepted() &&
                      s->UpdateOptions({2000ms, 5U}) == RankingError::None &&
                      s->PushSnapshot(Snap(1000ms, {App("app", {1000U, 0U})})).snapshot.status ==
                          RankingStatus::WarmingUp,
                  "short window increase rewarms");
    }
    if (auto e = MakeEngine(ctx)) {
        ctx.Check(e->PushSnapshot(Snap(0ms, {App("gone", {100U, 100U})})).accepted(), "gone base");
        const auto dis = e->PushSnapshot(Snap(2000ms, {}));
        ctx.Check(dis.snapshot.status == RankingStatus::Ready && dis.snapshot.applications.empty(),
                  "disappeared app cleared");
        ctx.CheckNear({dis.snapshot.total_rate.total_bytes_per_second(), 0.0}, "gone total 0");
    }
}

} // namespace

int main() {
    TestContext ctx;
    CheckAccumulator(ctx);
    CheckRankingEngine(ctx);
    return ctx.failures() == 0 ? 0 : 1;
}
