#include "network_flow_monitor/host/surface/monitor_surface_model.h"

#include "network_flow_monitor/host/surface/settings_view_model.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <unordered_map>

namespace nfm::host::surface {
namespace {

constexpr double kInitialPeakCeilingBytesPerSec = kCapsuleLinearReferenceBytesPerSec;
constexpr float kPanelExitUnmountMs = 280.0F;
constexpr float kPanelEnterMorphMs = 320.0F;
constexpr float kPanelEnterOpacityMs = 180.0F;
constexpr float kPanelExitMorphMs = 260.0F;
constexpr float kPanelExitOpacityMs = 220.0F;
constexpr float kPanelHeightTransitionMs = 240.0F;
constexpr float kRowFlipTransitionMs = 340.0F;
constexpr float kRowBarTransitionMs = 300.0F;
constexpr float kRowFadeInMs = 200.0F;
constexpr float kCapsuleMorphBackMs = 220.0F;
constexpr float kCapsuleRateUpMs = 200.0F;
constexpr float kCapsuleRateDownMs = 250.0F;

constexpr RgbaColor kDefaultDownloadColor{.r = 0.2196F, .g = 0.7412F, .b = 0.9725F, .a = 1.0F};
constexpr RgbaColor kDefaultUploadColor{.r = 0.1765F, .g = 0.8314F, .b = 0.7490F, .a = 1.0F};
constexpr RgbaColor kWhiteColor{.r = 1.0F, .g = 1.0F, .b = 1.0F, .a = 1.0F};

[[nodiscard]] std::wstring extract_initial_letter(const std::wstring& display_name) {
    for (const wchar_t ch : display_name) {
        if (std::iswspace(ch) == 0) {
            return std::wstring(1U, static_cast<wchar_t>(std::towupper(ch)));
        }
    }
    return L"?";
}

[[nodiscard]] std::string_view color_array_view(
    const std::array<char, config::kMaximumColorHexBytes + 1U>& hex) noexcept {
    const auto end = std::ranges::find(hex, '\0');
    return {hex.data(), static_cast<std::size_t>(end - hex.begin())};
}

} // namespace

MonitorSurfaceModel::MonitorSurfaceModel() {
    panel_height_dip_.snap(kMinPanelHeightDip);
    sync_capsule_morph_tracks(true);
    sync_panel_geometry_tracks(true);
}

void MonitorSurfaceModel::set_canvas_width_dip(float width_dip) noexcept {
    const float w = std::max(kMinCapsuleHitWidthDip, width_dip);
    if (std::fabs(last_canvas_width_dip_ - w) > 0.25F) {
        last_canvas_width_dip_ = w;
        dirty_ = true;
    }
}

void MonitorSurfaceModel::set_config(const config::AppConfig& config,
                                     SurfacePresentationOptions options) {
    config_ = config;
    options_ = options;
    sync_capsule_morph_tracks(false);
    sync_capsule_fill_tracks(false);
    sync_panel_rows(false);
    sync_panel_geometry_tracks(false);
    dirty_ = true;
}

void MonitorSurfaceModel::set_surface_state(SurfaceVisibilityState state) {
    const bool was_panel = surface_.presentation == coordinator::PresentationState::PanelVisible;
    const bool is_panel = state.presentation == coordinator::PresentationState::PanelVisible;
    const bool changed =
        (was_panel != is_panel || surface_.auto_hidden != state.auto_hidden ||
         surface_.dock_side != state.dock_side || surface_.presentation != state.presentation);
    const bool pin_changed = surface_.pinned != state.pinned;
    surface_ = state;

    if (is_panel) {
        if (!panel_mounted_) {
            panel_mounted_ = true;
            const float h = compute_target_panel_height_dip();
            panel_height_dip_.snap(h);
            if (!options_.reduced_motion) {
                panel_scale_x_.snap(capsule_scale_x_for(h));
                panel_scale_y_.snap(capsule_scale_y_for(h));
                panel_opacity_.snap(0.0F);
                panel_border_radius_.snap(32.0F);
            }
        }
        panel_exiting_ = false;
        panel_exit_remaining_ms_ = 0.0F;
        sync_panel_geometry_tracks(false);
    } else if (was_panel || panel_mounted_) {
        if (state.presentation == coordinator::PresentationState::TrayOnly ||
            options_.reduced_motion) {
            panel_mounted_ = false;
            panel_exiting_ = false;
            panel_exit_remaining_ms_ = 0.0F;
            panel_opacity_.snap(0.0F);
            hovered_button_ = SurfaceButtonKind::None;
            pressed_button_ = SurfaceButtonKind::None;
            hovered_row_index_.reset();
        } else if (!panel_exiting_) {
            panel_exiting_ = true;
            panel_exit_remaining_ms_ = kPanelExitUnmountMs;
            hovered_button_ = SurfaceButtonKind::None;
            pressed_button_ = SurfaceButtonKind::None;
            hovered_row_index_.reset();
            sync_panel_geometry_tracks(false);
        }
    }

    if (changed) {
        sync_capsule_morph_tracks(false);
    }
    if (changed || pin_changed) {
        dirty_ = true;
    }
}

void MonitorSurfaceModel::on_traffic_tick(const TrafficTick& tick) {
    latest_tick_ = tick;
    if (!is_collector_connected()) {
        reset_rates_on_disconnect();
        return;
    }
    if (!has_processed_tick_ || tick.seq != last_tick_seq_) {
        has_processed_tick_ = true;
        last_tick_seq_ = tick.seq;
        smoothed_download_ = smooth_capsule_rate(
            {smoothed_download_, static_cast<double>(tick.download_bytes_per_sec)});
        smoothed_upload_ =
            smooth_capsule_rate({smoothed_upload_, static_cast<double>(tick.upload_bytes_per_sec)});
        const double peak = std::max(smoothed_download_, smoothed_upload_);
        capsule_peak_ceiling_ =
            peak > capsule_peak_ceiling_
                ? std::min(kMaxReferenceRateBytesPerSec, peak * 1.5)
                : std::max(kInitialPeakCeilingBytesPerSec, capsule_peak_ceiling_ * 0.98);
        sync_capsule_fill_tracks(false);
        dirty_ = true;
    }
}

void MonitorSurfaceModel::on_ranking_snapshot(const RankingSnapshot& snapshot) {
    latest_ranking_ = snapshot;
    sync_panel_rows(false);
    sync_panel_geometry_tracks(false);
    dirty_ = true;
}

void MonitorSurfaceModel::on_collector_status(const CollectorStatus& status) {
    const bool was_conn = is_collector_connected();
    latest_status_ = status;
    if (!is_collector_connected()) {
        latest_ranking_.reset();
        reset_rates_on_disconnect();
        rows_.clear();
        hovered_row_index_.reset();
        sync_panel_geometry_tracks(false);
    } else if (!was_conn) {
        sync_panel_rows(false);
        sync_panel_geometry_tracks(false);
    }
    dirty_ = true;
}

void MonitorSurfaceModel::on_session_reset(const SessionReset& /*reset*/) {
    latest_tick_ = {};
    latest_ranking_.reset();
    reset_rates_on_disconnect();
    rows_.clear();
    hovered_row_index_.reset();
    panel_peak_ceiling_ = kInitialPeakCeilingBytesPerSec;
    sync_panel_geometry_tracks(false);
    dirty_ = true;
}

bool MonitorSurfaceModel::advance(std::chrono::milliseconds elapsed) noexcept {
    const auto dt = static_cast<float>(std::max<std::int64_t>(0, elapsed.count()));
    if (dt <= 0.0F) {
        return false;
    }
    bool changed = false;
    for (AnimatedFloat* f :
         {&capsule_download_fill_, &capsule_upload_fill_, &capsule_translate_x_, &capsule_scale_x_,
          &capsule_scale_y_, &capsule_opacity_, &panel_height_dip_, &panel_scale_x_,
          &panel_scale_y_, &panel_opacity_, &panel_border_radius_}) {
        changed = f->advance(dt) || changed;
    }
    for (auto& r : rows_) {
        changed = r.y_dip.advance(dt) || changed;
        changed = r.opacity.advance(dt) || changed;
        changed = r.bar_percent.advance(dt) || changed;
        changed = r.download_share_percent.advance(dt) || changed;
    }
    if (panel_exiting_) {
        panel_exit_remaining_ms_ -= dt;
        if (panel_exit_remaining_ms_ <= 0.0F) {
            panel_exit_remaining_ms_ = 0.0F;
            panel_exiting_ = false;
            panel_mounted_ = false;
            changed = true;
        }
    }
    if (changed) {
        dirty_ = true;
    }
    return changed;
}

MonitorSurfaceModel::SurfaceHitLayout MonitorSurfaceModel::compute_hit_layout(
    DipSize surface_size) const noexcept {
    const float cw = std::max(kMinCapsuleHitWidthDip, surface_size.width);
    const bool right = (surface_.dock_side == config::DockSide::Right);
    const auto cap_w = static_cast<float>(config_.floating.capsule_width_dip);
    const auto cap_h = static_cast<float>(config_.floating.capsule_height_dip);
    const float hit_w = std::max(cap_w, kMinCapsuleHitWidthDip);
    const float pl = panel_left_dip(cw);
    const float il = pl + kPanelPaddingXDip;
    const float iw = kPanelWidthDip - (2.0F * kPanelPaddingXDip);
    const float sl = (il + iw) - kButtonSizeDip;
    const float bt = kPanelPaddingTopDip + ((kPanelHeaderHeightDip - 6.0F - kButtonSizeDip) * 0.5F);
    const float lt = kPanelPaddingTopDip + kPanelHeaderHeightDip + kPanelListTopGapDip;
    return {
        .capsule_hit_rect = {right ? (cw - hit_w) : 0.0F, 0.0F, hit_w, cap_h},
        .panel_rect = {pl, 0.0F, kPanelWidthDip, surface_size.height},
        .header_rect = {il, kPanelPaddingTopDip, iw, kPanelHeaderHeightDip},
        .list_rect = {il, lt, iw,
                      std::max(0.0F, surface_size.height - lt - kPanelPaddingBottomDip)},
        .pin_button_rect = {sl - kButtonGapDip - kButtonSizeDip, bt, kButtonSizeDip,
                            kButtonSizeDip},
        .settings_button_rect = {sl, bt, kButtonSizeDip, kButtonSizeDip},
    };
}

bool MonitorSurfaceModel::on_pointer_move(DipPoint point) noexcept {
    const auto prev_btn = hovered_button_;
    const auto prev_row = hovered_row_index_;
    hovered_button_ = SurfaceButtonKind::None;
    hovered_row_index_.reset();

    if (surface_.presentation == coordinator::PresentationState::PanelVisible && panel_mounted_) {
        const auto lay = compute_hit_layout({last_canvas_width_dip_, panel_height_dip_.value()});
        if (lay.pin_button_rect.contains(point)) {
            hovered_button_ = SurfaceButtonKind::Pin;
        } else if (lay.settings_button_rect.contains(point)) {
            hovered_button_ = SurfaceButtonKind::Settings;
        } else if (lay.list_rect.contains(point)) {
            for (std::size_t i = 0U; i < rows_.size(); ++i) {
                const DipRect rr{lay.list_rect.left, lay.list_rect.top + rows_[i].y_dip.value(),
                                 lay.list_rect.width, kAppRowHeightDip};
                if (rr.contains(point)) {
                    hovered_row_index_ = i;
                    break;
                }
            }
        }
    }
    const bool changed = (prev_btn != hovered_button_) || (prev_row != hovered_row_index_);
    if (changed) {
        dirty_ = true;
    }
    return changed;
}

bool MonitorSurfaceModel::on_pointer_leave() noexcept {
    const bool changed = hovered_button_ != SurfaceButtonKind::None ||
                         pressed_button_ != SurfaceButtonKind::None ||
                         hovered_row_index_.has_value();
    hovered_button_ = SurfaceButtonKind::None;
    pressed_button_ = SurfaceButtonKind::None;
    hovered_row_index_.reset();
    if (changed) {
        dirty_ = true;
    }
    return changed;
}

SurfaceHitTarget MonitorSurfaceModel::on_pointer_down(DipPoint point) noexcept {
    const auto target = hit_test(point);
    SurfaceButtonKind next = SurfaceButtonKind::None;
    if (target == SurfaceHitTarget::PinButton) {
        next = SurfaceButtonKind::Pin;
    } else if (target == SurfaceHitTarget::SettingsButton) {
        next = SurfaceButtonKind::Settings;
    }
    if (pressed_button_ != next) {
        pressed_button_ = next;
        dirty_ = true;
    }
    return target;
}

SurfaceInteractionAction MonitorSurfaceModel::on_pointer_up(DipPoint point) noexcept {
    const auto was = pressed_button_;
    pressed_button_ = SurfaceButtonKind::None;
    if (was != SurfaceButtonKind::None) {
        dirty_ = true;
    }
    const auto target = hit_test(point);
    if (was == SurfaceButtonKind::Pin && target == SurfaceHitTarget::PinButton) {
        return SurfaceInteractionAction::TogglePin;
    }
    if (was == SurfaceButtonKind::Settings && target == SurfaceHitTarget::SettingsButton) {
        return SurfaceInteractionAction::OpenSettings;
    }
    return SurfaceInteractionAction::None;
}

void MonitorSurfaceModel::cancel_pointer_press() noexcept {
    if (pressed_button_ != SurfaceButtonKind::None) {
        pressed_button_ = SurfaceButtonKind::None;
        dirty_ = true;
    }
}

SurfaceHitTarget MonitorSurfaceModel::hit_test(DipPoint point) const noexcept {
    const auto lay = compute_hit_layout({last_canvas_width_dip_, panel_height_dip_.value()});
    if (surface_.presentation == coordinator::PresentationState::PanelVisible && panel_mounted_) {
        if (lay.pin_button_rect.contains(point)) {
            return SurfaceHitTarget::PinButton;
        }
        if (lay.settings_button_rect.contains(point)) {
            return SurfaceHitTarget::SettingsButton;
        }
        if (lay.header_rect.contains(point)) {
            return SurfaceHitTarget::PanelHeader;
        }
        if (lay.list_rect.contains(point)) {
            for (const auto& r : rows_) {
                const DipRect rr{lay.list_rect.left, lay.list_rect.top + r.y_dip.value(),
                                 lay.list_rect.width, kAppRowHeightDip};
                if (rr.contains(point)) {
                    return SurfaceHitTarget::AppRow;
                }
            }
            return SurfaceHitTarget::PanelBody;
        }
        return lay.panel_rect.contains(point) ? SurfaceHitTarget::PanelBody
                                              : SurfaceHitTarget::None;
    }
    return (surface_.presentation == coordinator::PresentationState::CapsuleVisible &&
            lay.capsule_hit_rect.contains(point))
               ? SurfaceHitTarget::Capsule
               : SurfaceHitTarget::None;
}

int MonitorSurfaceModel::desired_panel_height_dip() const noexcept {
    return static_cast<int>(std::lround(compute_target_panel_height_dip()));
}

bool MonitorSurfaceModel::has_active_animations() const noexcept {
    if (panel_exiting_) {
        return true;
    }
    for (const AnimatedFloat* f :
         {&capsule_download_fill_, &capsule_upload_fill_, &capsule_translate_x_, &capsule_scale_x_,
          &capsule_scale_y_, &capsule_opacity_, &panel_height_dip_, &panel_scale_x_,
          &panel_scale_y_, &panel_opacity_, &panel_border_radius_}) {
        if (f->is_active()) {
            return true;
        }
    }
    return std::ranges::any_of(rows_, [](const AppRowTrack& r) noexcept {
        return r.y_dip.is_active() || r.opacity.is_active() || r.bar_percent.is_active() ||
               r.download_share_percent.is_active();
    });
}

MonitorSurfaceFrame MonitorSurfaceModel::build_frame(DipSize canvas_size) const {
    const float cw = std::max(kMinCapsuleHitWidthDip, canvas_size.width);
    const float ch = std::max(1.0F, canvas_size.height);
    const auto dn_c = parse_hex_color(color_array_view(config_.floating.download_color_hex),
                                      kDefaultDownloadColor);
    const auto up_c =
        parse_hex_color(color_array_view(config_.floating.upload_color_hex), kDefaultUploadColor);
    const bool right = (surface_.dock_side == config::DockSide::Right);
    const bool conn = is_collector_connected();
    const bool warn = is_collector_warning();
    const auto lay = compute_hit_layout({cw, panel_height_dip_.value()});
    const auto cap_w = static_cast<float>(config_.floating.capsule_width_dip);
    const auto cap_h = static_cast<float>(config_.floating.capsule_height_dip);

    const bool ready = conn && latest_ranking_ && latest_ranking_->status == "Ready";
    const bool warm = conn && latest_ranking_ && latest_ranking_->status == "WarmingUp";
    std::uint64_t tot_dn = 0U;
    std::uint64_t tot_up = 0U;
    if (conn) {
        tot_dn = ready ? latest_ranking_->total_download_bytes_per_sec
                       : latest_tick_.download_bytes_per_sec;
        tot_up =
            ready ? latest_ranking_->total_upload_bytes_per_sec : latest_tick_.upload_bytes_per_sec;
    }
    std::wstring status_txt;
    if (warn) {
        status_txt = options_.chinese_locale ? L"已断开" : L"Disconnected";
    } else if (!conn) {
        status_txt = options_.chinese_locale ? L"正在启动..." : L"Starting...";
    } else if (rows_.empty()) {
        if (warm) {
            status_txt = options_.chinese_locale ? L"正在预热采集..." : L"Warming up...";
        } else {
            status_txt =
                options_.chinese_locale ? L"当前无活跃应用流量" : L"No active application traffic";
        }
    }

    MonitorSurfaceFrame frame{
        .dark_mode = options_.dark_mode,
        .chinese_locale = options_.chinese_locale,
        .canvas_width_dip = cw,
        .canvas_height_dip = ch,
        .capsule =
            {
                .visible = (surface_.presentation != coordinator::PresentationState::TrayOnly) &&
                           (capsule_opacity_.value() > 0.005F),
                .connected = conn,
                .warning = warn,
                .show_border = config_.floating.show_capsule_border,
                .right_dock = right,
                .hit_rect = lay.capsule_hit_rect,
                .visual_rect = {right ? (cw - cap_w) : 0.0F, 0.0F, cap_w, cap_h},
                .rounding_dip = std::min(
                    static_cast<float>(config::EffectiveCapsuleEndRoundingDip(config_.floating)),
                    cap_w * 0.5F),
                .translate_x_dip = capsule_translate_x_.value(),
                .scale_x = capsule_scale_x_.value(),
                .scale_y = capsule_scale_y_.value(),
                .opacity = capsule_opacity_.value(),
                .download_fill_percent = capsule_download_fill_.value(),
                .upload_fill_percent = capsule_upload_fill_.value(),
                .download_color = dn_c,
                .download_light_color = mix_color(dn_c, kWhiteColor, 0.35F),
                .upload_color = up_c,
                .upload_light_color = mix_color(up_c, kWhiteColor, 0.35F),
            },
        .panel =
            {
                .visible = panel_mounted_ && (panel_opacity_.value() > 0.005F),
                .pinned = surface_.pinned,
                .connected = conn,
                .warning = warn,
                .warming_up = warm,
                .right_dock = right,
                .rect = lay.panel_rect,
                .header_rect = lay.header_rect,
                .list_rect = lay.list_rect,
                .pin_button_rect = lay.pin_button_rect,
                .settings_button_rect = lay.settings_button_rect,
                .scale_x = panel_scale_x_.value(),
                .scale_y = panel_scale_y_.value(),
                .opacity = panel_opacity_.value(),
                .border_radius_dip = panel_border_radius_.value(),
                .hovered_button = hovered_button_,
                .pressed_button = pressed_button_,
                .title_text = options_.chinese_locale ? L"网络流量监控" : L"Network Flow Monitor",
                .empty_or_status_text = std::move(status_txt),
                .total_download_text = format_compact_rate(tot_dn, config_.display.speed_unit),
                .total_upload_text = format_compact_rate(tot_up, config_.display.speed_unit),
                .download_color = dn_c,
                .upload_color = up_c,
            },
    };
    frame.panel.rows.reserve(rows_.size());
    for (std::size_t i = 0U; i < rows_.size(); ++i) {
        const auto& r = rows_[i];
        frame.panel.rows.push_back({
            .row_key = r.row_key,
            .executable_path = r.executable_path,
            .display_name = r.display_name,
            .initial_letter = r.initial_letter,
            .download_rate_text =
                format_compact_rate(r.download_bytes_per_sec, config_.display.speed_unit),
            .upload_rate_text =
                format_compact_rate(r.upload_bytes_per_sec, config_.display.speed_unit),
            .y_dip = r.y_dip.value(),
            .opacity = r.opacity.value(),
            .bar_percent = r.bar_percent.value(),
            .download_share_percent = r.download_share_percent.value(),
            .hovered = hovered_row_index_.has_value() && (*hovered_row_index_ == i),
        });
    }
    return frame;
}

bool MonitorSurfaceModel::is_collector_connected() const noexcept {
    return latest_status_.has_value() && is_collector_status_connected(*latest_status_);
}
bool MonitorSurfaceModel::is_collector_warning() const noexcept {
    return latest_status_.has_value() && !is_collector_status_connected(*latest_status_);
}
float MonitorSurfaceModel::compute_target_panel_height_dip() const noexcept {
    const float ch = (!is_collector_connected() || rows_.empty())
                         ? kEmptyContentHeightDip
                         : (static_cast<float>(rows_.size()) * kAppRowHeightDip);
    return std::clamp(40.0F + ch, kMinPanelHeightDip, kMaxPanelHeightDip);
}
float MonitorSurfaceModel::capsule_scale_x_for(float /*panel_height*/) const noexcept {
    return std::clamp(static_cast<float>(config_.floating.capsule_width_dip) / kPanelWidthDip,
                      0.03F, 0.18F);
}
float MonitorSurfaceModel::capsule_scale_y_for(float panel_height) const noexcept {
    return std::clamp(static_cast<float>(config_.floating.capsule_height_dip) /
                          std::max(kMinPanelHeightDip, panel_height),
                      0.16F, 0.75F);
}
float MonitorSurfaceModel::panel_left_dip(float canvas_width_dip) const noexcept {
    return surface_.dock_side == config::DockSide::Right
               ? std::max(0.0F, canvas_width_dip - kPanelWidthDip)
               : 0.0F;
}

void MonitorSurfaceModel::sync_panel_geometry_tracks(bool immediate) noexcept {
    const float h = compute_target_panel_height_dip();
    const bool entered =
        surface_.presentation == coordinator::PresentationState::PanelVisible && !panel_exiting_;
    const bool collapsed = !entered && !options_.reduced_motion;
    const float sx = collapsed ? capsule_scale_x_for(h) : 1.0F;
    const float sy = collapsed ? capsule_scale_y_for(h) : 1.0F;
    const float op = entered ? 1.0F : 0.0F;
    const float rad = collapsed ? 32.0F : 12.0F;
    if (immediate || options_.reduced_motion) {
        panel_height_dip_.snap(h);
        panel_scale_x_.snap(sx);
        panel_scale_y_.snap(sy);
        panel_opacity_.snap(op);
        panel_border_radius_.snap(rad);
        return;
    }
    panel_height_dip_.animate_to({h, kPanelHeightTransitionMs, kEasePanelOut});
    const float dur = entered ? kPanelEnterMorphMs : kPanelExitMorphMs;
    const auto curve = entered ? kEasePanelExpand : kEasePanelCollapse;
    panel_scale_x_.animate_to({sx, dur, curve});
    panel_scale_y_.animate_to({sy, dur, curve});
    panel_opacity_.animate_to({op, entered ? kPanelEnterOpacityMs : kPanelExitOpacityMs,
                               entered ? kEaseOut : kEaseOpacityExit});
    panel_border_radius_.animate_to({rad, dur, entered ? kEasePanelExpand : kEaseIn});
}

void MonitorSurfaceModel::sync_capsule_morph_tracks(bool immediate) noexcept {
    const bool panel = surface_.presentation == coordinator::PresentationState::PanelVisible;
    const float hide =
        surface_.auto_hidden
            ? std::max(0.0F, static_cast<float>(config_.floating.capsule_width_dip) - 4.0F)
            : 0.0F;
    float tx = 0.0F;
    if (surface_.auto_hidden) {
        tx = (surface_.dock_side == config::DockSide::Right) ? hide : -hide;
    }
    const float sx = panel ? 1.8F : 1.0F;
    const float sy = panel ? 1.2F : 1.0F;
    const float op = panel ? 0.0F : 1.0F;
    if (immediate || options_.reduced_motion || panel) {
        capsule_translate_x_.snap(tx);
        capsule_scale_x_.snap(sx);
        capsule_scale_y_.snap(sy);
        capsule_opacity_.snap(op);
        return;
    }
    capsule_translate_x_.animate_to({tx, kCapsuleMorphBackMs, kEasePanelOut});
    capsule_scale_x_.animate_to({sx, kCapsuleMorphBackMs, kEasePanelOut});
    capsule_scale_y_.animate_to({sy, kCapsuleMorphBackMs, kEasePanelOut});
    capsule_opacity_.animate_to({op, kCapsuleMorphBackMs * 0.85F, kEaseOut});
}

void MonitorSurfaceModel::sync_capsule_fill_tracks(bool immediate) noexcept {
    const bool conn = is_collector_connected();
    const double ceil_bps =
        config_.floating.capsule_rate_mapping == config::CapsuleRateMapping::Linear
            ? kCapsuleLinearReferenceBytesPerSec
            : capsule_peak_ceiling_;
    const auto dn =
        static_cast<float>(calculate_rate_fill_percent({conn ? smoothed_download_ : 0.0, ceil_bps,
                                                        config_.floating.capsule_rate_mapping}) *
                           0.5);
    const auto up =
        static_cast<float>(calculate_rate_fill_percent({conn ? smoothed_upload_ : 0.0, ceil_bps,
                                                        config_.floating.capsule_rate_mapping}) *
                           0.5);
    if (immediate || options_.reduced_motion) {
        capsule_download_fill_.snap(dn);
        capsule_upload_fill_.snap(up);
        return;
    }
    auto anim = [](AnimatedFloat& f, float t) noexcept {
        const bool rise = t >= f.value();
        f.animate_to({t, rise ? kCapsuleRateUpMs : kCapsuleRateDownMs,
                      rise ? kEaseCubicOut : kEasePanelOut});
    };
    anim(capsule_download_fill_, dn);
    anim(capsule_upload_fill_, up);
}

void MonitorSurfaceModel::sync_panel_rows(bool immediate) {
    if (!is_collector_connected() || !latest_ranking_) {
        rows_.clear();
        hovered_row_index_.reset();
        return;
    }
    const auto& src = latest_ranking_->applications;
    const std::size_t count = std::min(
        src.size(), static_cast<std::size_t>(std::max<std::uint16_t>(1U, config_.ranking.top_n)));

    auto peak = static_cast<double>(std::max(latest_ranking_->total_download_bytes_per_sec,
                                             latest_ranking_->total_upload_bytes_per_sec));
    for (std::size_t i = 0U; i < count; ++i) {
        peak = std::max(
            peak, static_cast<double>(src[i].download_bytes_per_sec + src[i].upload_bytes_per_sec));
    }
    panel_peak_ceiling_ =
        peak > panel_peak_ceiling_
            ? std::min(kMaxReferenceRateBytesPerSec, peak * 1.5)
            : std::max(kInitialPeakCeilingBytesPerSec, panel_peak_ceiling_ * 0.98);

    const bool had = !rows_.empty();
    std::unordered_map<std::string, AppRowTrack> old;
    old.reserve(rows_.size());
    for (auto& t : rows_) {
        old.emplace(t.row_key, std::move(t));
    }

    std::vector<AppRowTrack> next;
    next.reserve(count);
    for (std::size_t i = 0U; i < count; ++i) {
        const auto& app = src[i];
        const std::string key =
            !app.id.empty() ? app.id : (app.display_name + "-" + std::to_string(i));
        const float ty = static_cast<float>(i) * kAppRowHeightDip;
        const std::uint64_t tot = app.download_bytes_per_sec + app.upload_bytes_per_sec;
        const auto tbar = static_cast<float>(
            calculate_rate_fill_percent({static_cast<double>(tot), panel_peak_ceiling_}));
        const float tshare =
            tot > 0U ? static_cast<float>((static_cast<double>(app.download_bytes_per_sec) /
                                           static_cast<double>(tot)) *
                                          100.0)
                     : 0.0F;
        const auto it = old.find(key);
        const bool existed = (it != old.end());
        AppRowTrack tr = existed ? std::move(it->second) : AppRowTrack{.row_key = key};
        tr.executable_path = app.executable_path;
        tr.display_name = utf8_to_wide(app.display_name);
        tr.initial_letter = extract_initial_letter(tr.display_name);
        tr.download_bytes_per_sec = app.download_bytes_per_sec;
        tr.upload_bytes_per_sec = app.upload_bytes_per_sec;
        if (!existed || immediate || options_.reduced_motion) {
            tr.y_dip.snap(ty);
            tr.bar_percent.snap(tbar);
            tr.download_share_percent.snap(tshare);
            if (!existed && !immediate && !options_.reduced_motion && had) {
                tr.opacity.snap(0.0F);
                tr.opacity.animate_to({1.0F, kRowFadeInMs, kEaseOut});
            } else {
                tr.opacity.snap(1.0F);
            }
        } else {
            tr.y_dip.animate_to({ty, kRowFlipTransitionMs, kEasePanelOut});
            tr.opacity.animate_to({1.0F, kRowFadeInMs, kEaseOut});
            tr.bar_percent.animate_to({tbar, kRowBarTransitionMs, kEasePanelOut});
            tr.download_share_percent.animate_to({tshare, kRowBarTransitionMs, kEasePanelOut});
        }
        next.push_back(std::move(tr));
    }
    rows_ = std::move(next);
    if (hovered_row_index_ && *hovered_row_index_ >= rows_.size()) {
        hovered_row_index_.reset();
    }
}

void MonitorSurfaceModel::reset_rates_on_disconnect() noexcept {
    capsule_peak_ceiling_ = kInitialPeakCeilingBytesPerSec;
    smoothed_download_ = 0.0;
    smoothed_upload_ = 0.0;
    last_tick_seq_ = 0U;
    has_processed_tick_ = false;
    sync_capsule_fill_tracks(false);
}

} // namespace nfm::host::surface
