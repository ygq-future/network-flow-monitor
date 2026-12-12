#include "network_flow_monitor/host/surface/monitor_surface_model.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <unordered_map>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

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

[[nodiscard]] std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int needed =
        MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(),
                        needed);
    return result;
}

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
    return std::string_view{hex.data(), static_cast<std::size_t>(end - hex.begin())};
}

} // namespace

MonitorSurfaceModel::MonitorSurfaceModel() {
    panel_height_dip_.snap(kMinPanelHeightDip);
    sync_capsule_morph_tracks(true);
    sync_panel_geometry_tracks(true);
}
void MonitorSurfaceModel::set_canvas_width_dip(float width_dip) noexcept {
    const float safe_width = std::max(kMinCapsuleHitWidthDip, width_dip);
    if (std::fabs(last_canvas_width_dip_ - safe_width) > 0.25F) {
        last_canvas_width_dip_ = safe_width;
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
    const bool was_panel_active =
        (surface_.presentation == coordinator::PresentationState::PanelVisible);
    const bool is_panel_active =
        (state.presentation == coordinator::PresentationState::PanelVisible);
    const bool was_auto_hidden = surface_.auto_hidden;
    const bool was_right_dock = (surface_.dock_side == config::DockSide::Right);
    const bool is_right_dock = (state.dock_side == config::DockSide::Right);
    const bool was_pinned = surface_.pinned;
    const auto prev_presentation = surface_.presentation;

    surface_ = state;

    if (is_panel_active) {
        if (!panel_mounted_) {
            panel_mounted_ = true;
            panel_exiting_ = false;
            panel_exit_remaining_ms_ = 0.0F;
            const float target_h = compute_target_panel_height_dip();
            panel_height_dip_.snap(target_h);
            if (!options_.reduced_motion) {
                panel_scale_x_.snap(capsule_scale_x_for(target_h));
                panel_scale_y_.snap(capsule_scale_y_for(target_h));
                panel_opacity_.snap(0.0F);
                panel_border_radius_.snap(32.0F);
            }
        } else {
            panel_exiting_ = false;
            panel_exit_remaining_ms_ = 0.0F;
        }
        sync_panel_geometry_tracks(false);
    } else if (was_panel_active || panel_mounted_) {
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

    if (was_panel_active != is_panel_active || was_auto_hidden != state.auto_hidden ||
        was_right_dock != is_right_dock || prev_presentation != state.presentation) {
        sync_capsule_morph_tracks(false);
    }

    if (was_panel_active != is_panel_active || was_auto_hidden != state.auto_hidden ||
        was_right_dock != is_right_dock || was_pinned != state.pinned ||
        prev_presentation != state.presentation) {
        dirty_ = true;
    }
}

void MonitorSurfaceModel::on_traffic_tick(const bridge::TrafficTickDto& tick) {
    latest_tick_ = tick;
    if (!is_collector_connected()) {
        reset_rates_on_disconnect();
        return;
    }

    if (!has_processed_tick_ || tick.seq != last_tick_seq_) {
        has_processed_tick_ = true;
        last_tick_seq_ = tick.seq;
        smoothed_download_ = smooth_capsule_rate(CapsuleRateSample{
            .previous_smoothed_rate = smoothed_download_,
            .raw_sample_rate = static_cast<double>(tick.download_bytes_per_sec),
        });
        smoothed_upload_ = smooth_capsule_rate(CapsuleRateSample{
            .previous_smoothed_rate = smoothed_upload_,
            .raw_sample_rate = static_cast<double>(tick.upload_bytes_per_sec),
        });
        const double current_peak = std::max(smoothed_download_, smoothed_upload_);
        if (current_peak > capsule_peak_ceiling_) {
            capsule_peak_ceiling_ = std::min(kMaxReferenceRateBytesPerSec, current_peak * 1.5);
        } else {
            capsule_peak_ceiling_ =
                std::max(kInitialPeakCeilingBytesPerSec, capsule_peak_ceiling_ * 0.98);
        }
        sync_capsule_fill_tracks(false);
        dirty_ = true;
    }
}

void MonitorSurfaceModel::on_ranking_snapshot(const bridge::RankingSnapshotDto& snapshot) {
    latest_ranking_ = snapshot;
    sync_panel_rows(false);
    sync_panel_geometry_tracks(false);
    dirty_ = true;
}

void MonitorSurfaceModel::on_collector_status(const bridge::CollectorStatusDto& status) {
    const bool was_connected = is_collector_connected();
    latest_status_ = status;
    const bool now_connected = is_collector_connected();
    if (!now_connected) {
        latest_ranking_.reset();
        reset_rates_on_disconnect();
        rows_.clear();
        hovered_row_index_.reset();
        sync_panel_geometry_tracks(false);
    } else if (!was_connected) {
        sync_panel_rows(false);
        sync_panel_geometry_tracks(false);
    }
    dirty_ = true;
}

void MonitorSurfaceModel::on_session_reset(const bridge::SessionResetDto& /*reset*/) {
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
    const auto delta_ms = static_cast<float>(std::max<std::int64_t>(0, elapsed.count()));
    if (delta_ms <= 0.0F) {
        return false;
    }

    bool changed = false;
    changed = capsule_download_fill_.advance(delta_ms) || changed;
    changed = capsule_upload_fill_.advance(delta_ms) || changed;
    changed = capsule_translate_x_.advance(delta_ms) || changed;
    changed = capsule_scale_x_.advance(delta_ms) || changed;
    changed = capsule_scale_y_.advance(delta_ms) || changed;
    changed = capsule_opacity_.advance(delta_ms) || changed;

    changed = panel_height_dip_.advance(delta_ms) || changed;
    changed = panel_scale_x_.advance(delta_ms) || changed;
    changed = panel_scale_y_.advance(delta_ms) || changed;
    changed = panel_opacity_.advance(delta_ms) || changed;
    changed = panel_border_radius_.advance(delta_ms) || changed;

    for (auto& row : rows_) {
        changed = row.y_dip.advance(delta_ms) || changed;
        changed = row.opacity.advance(delta_ms) || changed;
        changed = row.bar_percent.advance(delta_ms) || changed;
        changed = row.download_share_percent.advance(delta_ms) || changed;
    }

    if (panel_exiting_) {
        panel_exit_remaining_ms_ -= delta_ms;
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
    const float safe_canvas_w = std::max(kMinCapsuleHitWidthDip, surface_size.width);
    const float panel_height_dip = surface_size.height;
    const bool right_dock = (surface_.dock_side == config::DockSide::Right);
    const auto cap_w = static_cast<float>(config_.floating.capsule_width_dip);
    const auto cap_h = static_cast<float>(config_.floating.capsule_height_dip);
    const float hit_w = std::max(cap_w, kMinCapsuleHitWidthDip);
    const float hit_left = right_dock ? (safe_canvas_w - hit_w) : 0.0F;

    const float p_left = panel_left_dip(safe_canvas_w);
    const float inner_left = p_left + kPanelPaddingXDip;
    const float inner_width = kPanelWidthDip - (2.0F * kPanelPaddingXDip);
    const float header_top = kPanelPaddingTopDip;
    const float settings_left = (inner_left + inner_width) - kButtonSizeDip;
    const float pin_left = settings_left - kButtonGapDip - kButtonSizeDip;
    const float button_top = header_top + ((kPanelHeaderHeightDip - 6.0F - kButtonSizeDip) * 0.5F);
    const float list_top = header_top + kPanelHeaderHeightDip + kPanelListTopGapDip;
    const float list_height = std::max(0.0F, panel_height_dip - list_top - kPanelPaddingBottomDip);

    return SurfaceHitLayout{
        .capsule_hit_rect = DipRect{.left = hit_left, .top = 0.0F, .width = hit_w, .height = cap_h},
        .panel_rect =
            DipRect{
                .left = p_left, .top = 0.0F, .width = kPanelWidthDip, .height = panel_height_dip},
        .header_rect = DipRect{.left = inner_left,
                               .top = header_top,
                               .width = inner_width,
                               .height = kPanelHeaderHeightDip},
        .list_rect =
            DipRect{
                .left = inner_left, .top = list_top, .width = inner_width, .height = list_height},
        .pin_button_rect = DipRect{.left = pin_left,
                                   .top = button_top,
                                   .width = kButtonSizeDip,
                                   .height = kButtonSizeDip},
        .settings_button_rect = DipRect{.left = settings_left,
                                        .top = button_top,
                                        .width = kButtonSizeDip,
                                        .height = kButtonSizeDip},
    };
}

bool MonitorSurfaceModel::on_pointer_move(DipPoint point) noexcept {
    const SurfaceButtonKind prev_btn = hovered_button_;
    const auto prev_row = hovered_row_index_;

    hovered_button_ = SurfaceButtonKind::None;
    hovered_row_index_.reset();

    if (surface_.presentation == coordinator::PresentationState::PanelVisible && panel_mounted_) {
        const auto layout = compute_hit_layout(
            DipSize{.width = last_canvas_width_dip_, .height = panel_height_dip_.value()});
        if (layout.pin_button_rect.contains(point)) {
            hovered_button_ = SurfaceButtonKind::Pin;
        } else if (layout.settings_button_rect.contains(point)) {
            hovered_button_ = SurfaceButtonKind::Settings;
        } else if (layout.list_rect.contains(point)) {
            for (std::size_t idx = 0; idx < rows_.size(); ++idx) {
                const DipRect row_rect{
                    .left = layout.list_rect.left,
                    .top = layout.list_rect.top + rows_[idx].y_dip.value(),
                    .width = layout.list_rect.width,
                    .height = kAppRowHeightDip,
                };
                if (row_rect.contains(point)) {
                    hovered_row_index_ = idx;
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
    const bool changed = (hovered_button_ != SurfaceButtonKind::None) ||
                         (pressed_button_ != SurfaceButtonKind::None) ||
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
    const SurfaceHitTarget target = hit_test(point);
    SurfaceButtonKind next_pressed = SurfaceButtonKind::None;
    if (target == SurfaceHitTarget::PinButton) {
        next_pressed = SurfaceButtonKind::Pin;
    } else if (target == SurfaceHitTarget::SettingsButton) {
        next_pressed = SurfaceButtonKind::Settings;
    }
    if (pressed_button_ != next_pressed) {
        pressed_button_ = next_pressed;
        dirty_ = true;
    }
    return target;
}

SurfaceInteractionAction MonitorSurfaceModel::on_pointer_up(DipPoint point) noexcept {
    const SurfaceButtonKind was_pressed = pressed_button_;
    pressed_button_ = SurfaceButtonKind::None;
    if (was_pressed != SurfaceButtonKind::None) {
        dirty_ = true;
    }
    const SurfaceHitTarget target = hit_test(point);
    if (was_pressed == SurfaceButtonKind::Pin && target == SurfaceHitTarget::PinButton) {
        return SurfaceInteractionAction::TogglePin;
    }
    if (was_pressed == SurfaceButtonKind::Settings && target == SurfaceHitTarget::SettingsButton) {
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
    const auto layout = compute_hit_layout(
        DipSize{.width = last_canvas_width_dip_, .height = panel_height_dip_.value()});
    if (surface_.presentation == coordinator::PresentationState::PanelVisible && panel_mounted_) {
        if (layout.pin_button_rect.contains(point)) {
            return SurfaceHitTarget::PinButton;
        }
        if (layout.settings_button_rect.contains(point)) {
            return SurfaceHitTarget::SettingsButton;
        }
        if (layout.header_rect.contains(point)) {
            return SurfaceHitTarget::PanelHeader;
        }
        if (layout.list_rect.contains(point)) {
            for (const auto& row : rows_) {
                const DipRect row_rect{
                    .left = layout.list_rect.left,
                    .top = layout.list_rect.top + row.y_dip.value(),
                    .width = layout.list_rect.width,
                    .height = kAppRowHeightDip,
                };
                if (row_rect.contains(point)) {
                    return SurfaceHitTarget::AppRow;
                }
            }
            return SurfaceHitTarget::PanelBody;
        }
        if (layout.panel_rect.contains(point)) {
            return SurfaceHitTarget::PanelBody;
        }
        return SurfaceHitTarget::None;
    }

    if (surface_.presentation == coordinator::PresentationState::CapsuleVisible &&
        layout.capsule_hit_rect.contains(point)) {
        return SurfaceHitTarget::Capsule;
    }
    return SurfaceHitTarget::None;
}

int MonitorSurfaceModel::desired_panel_height_dip() const noexcept {
    return static_cast<int>(std::lround(compute_target_panel_height_dip()));
}

bool MonitorSurfaceModel::has_active_animations() const noexcept {
    if (panel_exiting_ || capsule_download_fill_.is_active() || capsule_upload_fill_.is_active() ||
        capsule_translate_x_.is_active() || capsule_scale_x_.is_active() ||
        capsule_scale_y_.is_active() || capsule_opacity_.is_active() ||
        panel_height_dip_.is_active() || panel_scale_x_.is_active() || panel_scale_y_.is_active() ||
        panel_opacity_.is_active() || panel_border_radius_.is_active()) {
        return true;
    }
    return std::ranges::any_of(rows_, [](const AppRowTrack& row) {
        return row.y_dip.is_active() || row.opacity.is_active() || row.bar_percent.is_active() ||
               row.download_share_percent.is_active();
    });
}

MonitorSurfaceFrame MonitorSurfaceModel::build_frame(DipSize canvas_size) const {
    const float safe_canvas_w = std::max(kMinCapsuleHitWidthDip, canvas_size.width);
    const float safe_canvas_h = std::max(1.0F, canvas_size.height);

    const RgbaColor down_color = parse_hex_color(
        color_array_view(config_.floating.download_color_hex), kDefaultDownloadColor);
    const RgbaColor up_color =
        parse_hex_color(color_array_view(config_.floating.upload_color_hex), kDefaultUploadColor);

    const bool right_dock = (surface_.dock_side == config::DockSide::Right);
    const bool connected = is_collector_connected();
    const bool warning = is_collector_warning();
    const float p_height = panel_height_dip_.value();
    const SurfaceHitLayout layout =
        compute_hit_layout(DipSize{.width = safe_canvas_w, .height = p_height});
    const auto cap_w = static_cast<float>(config_.floating.capsule_width_dip);
    const auto cap_h = static_cast<float>(config_.floating.capsule_height_dip);
    const float effective_rounding = std::min(
        static_cast<float>(config::EffectiveCapsuleEndRoundingDip(config_.floating)), cap_w * 0.5F);
    const float visual_left = right_dock ? (safe_canvas_w - cap_w) : 0.0F;

    MonitorSurfaceFrame frame{};
    frame.dark_mode = options_.dark_mode;
    frame.chinese_locale = options_.chinese_locale;
    frame.canvas_width_dip = safe_canvas_w;
    frame.canvas_height_dip = safe_canvas_h;

    frame.capsule = CapsuleFrame{
        .visible = (surface_.presentation != coordinator::PresentationState::TrayOnly) &&
                   (capsule_opacity_.value() > 0.005F),
        .connected = connected,
        .warning = warning,
        .show_border = config_.floating.show_capsule_border,
        .right_dock = right_dock,
        .hit_rect = layout.capsule_hit_rect,
        .visual_rect = DipRect{.left = visual_left, .top = 0.0F, .width = cap_w, .height = cap_h},
        .rounding_dip = effective_rounding,
        .translate_x_dip = capsule_translate_x_.value(),
        .scale_x = capsule_scale_x_.value(),
        .scale_y = capsule_scale_y_.value(),
        .opacity = capsule_opacity_.value(),
        .download_fill_percent = capsule_download_fill_.value(),
        .upload_fill_percent = capsule_upload_fill_.value(),
        .download_color = down_color,
        .download_light_color = mix_color(down_color, kWhiteColor, 0.35F),
        .upload_color = up_color,
        .upload_light_color = mix_color(up_color, kWhiteColor, 0.35F),
    };

    const bool has_ready_ranking =
        connected && latest_ranking_.has_value() && latest_ranking_->status == "Ready";
    std::uint64_t total_down = 0U;
    std::uint64_t total_up = 0U;
    if (connected) {
        total_down = has_ready_ranking ? latest_ranking_->total_download_bytes_per_sec
                                       : latest_tick_.download_bytes_per_sec;
        total_up = has_ready_ranking ? latest_ranking_->total_upload_bytes_per_sec
                                     : latest_tick_.upload_bytes_per_sec;
    }
    const bool warming_up =
        connected && latest_ranking_.has_value() && latest_ranking_->status == "WarmingUp";
    std::wstring status_text;
    if (warning) {
        status_text = options_.chinese_locale ? L"已断开" : L"Disconnected";
    } else if (!connected) {
        status_text = options_.chinese_locale ? L"正在启动..." : L"Starting...";
    } else if (rows_.empty()) {
        if (warming_up) {
            status_text = options_.chinese_locale ? L"正在预热采集..." : L"Warming up...";
        } else {
            status_text =
                options_.chinese_locale ? L"当前无活跃应用流量" : L"No active application traffic";
        }
    }

    frame.panel = PanelFrame{
        .visible = panel_mounted_ && (panel_opacity_.value() > 0.005F),
        .pinned = surface_.pinned,
        .connected = connected,
        .warning = warning,
        .warming_up = warming_up,
        .right_dock = right_dock,
        .rect = layout.panel_rect,
        .header_rect = layout.header_rect,
        .list_rect = layout.list_rect,
        .pin_button_rect = layout.pin_button_rect,
        .settings_button_rect = layout.settings_button_rect,
        .scale_x = panel_scale_x_.value(),
        .scale_y = panel_scale_y_.value(),
        .opacity = panel_opacity_.value(),
        .border_radius_dip = panel_border_radius_.value(),
        .hovered_button = hovered_button_,
        .pressed_button = pressed_button_,
        .title_text = options_.chinese_locale ? L"网络流量监控" : L"Network Flow Monitor",
        .empty_or_status_text = std::move(status_text),
        .total_download_text = format_compact_rate(total_down, config_.display.speed_unit),
        .total_upload_text = format_compact_rate(total_up, config_.display.speed_unit),
        .download_color = down_color,
        .upload_color = up_color,
        .rows = {},
    };

    frame.panel.rows.reserve(rows_.size());
    for (std::size_t idx = 0; idx < rows_.size(); ++idx) {
        const auto& row = rows_[idx];
        frame.panel.rows.push_back(PanelAppRowFrame{
            .row_key = row.row_key,
            .executable_path = row.executable_path,
            .display_name = row.display_name,
            .initial_letter = row.initial_letter,
            .download_rate_text =
                format_compact_rate(row.download_bytes_per_sec, config_.display.speed_unit),
            .upload_rate_text =
                format_compact_rate(row.upload_bytes_per_sec, config_.display.speed_unit),
            .y_dip = row.y_dip.value(),
            .opacity = row.opacity.value(),
            .bar_percent = row.bar_percent.value(),
            .download_share_percent = row.download_share_percent.value(),
            .hovered = hovered_row_index_.has_value() && (*hovered_row_index_ == idx),
        });
    }

    return frame;
}

bool MonitorSurfaceModel::is_collector_connected() const noexcept {
    return latest_status_.has_value() && bridge::is_collector_status_connected(*latest_status_);
}

bool MonitorSurfaceModel::is_collector_warning() const noexcept {
    return latest_status_.has_value() && !bridge::is_collector_status_connected(*latest_status_);
}

float MonitorSurfaceModel::compute_target_panel_height_dip() const noexcept {
    const float content_h = (!is_collector_connected() || rows_.empty())
                                ? kEmptyContentHeightDip
                                : (static_cast<float>(rows_.size()) * kAppRowHeightDip);
    return std::clamp(32.0F + content_h + 8.0F, kMinPanelHeightDip, kMaxPanelHeightDip);
}

float MonitorSurfaceModel::capsule_scale_x_for(float /*panel_height*/) const noexcept {
    return std::clamp(static_cast<float>(config_.floating.capsule_width_dip) / kPanelWidthDip,
                      0.03F, 0.18F);
}

float MonitorSurfaceModel::capsule_scale_y_for(float panel_height) const noexcept {
    const float denom = std::max(kMinPanelHeightDip, panel_height);
    return std::clamp(static_cast<float>(config_.floating.capsule_height_dip) / denom, 0.16F,
                      0.75F);
}

float MonitorSurfaceModel::panel_left_dip(float canvas_width_dip) const noexcept {
    if (surface_.dock_side == config::DockSide::Right) {
        return std::max(0.0F, canvas_width_dip - kPanelWidthDip);
    }
    return 0.0F;
}

void MonitorSurfaceModel::sync_panel_geometry_tracks(bool immediate) noexcept {
    const float target_h = compute_target_panel_height_dip();
    const bool is_entered =
        (surface_.presentation == coordinator::PresentationState::PanelVisible) && !panel_exiting_;
    const bool collapsed = !is_entered && !options_.reduced_motion;

    const float target_sx = collapsed ? capsule_scale_x_for(target_h) : 1.0F;
    const float target_sy = collapsed ? capsule_scale_y_for(target_h) : 1.0F;
    const float target_opacity = is_entered ? 1.0F : 0.0F;
    const float target_radius = collapsed ? 32.0F : 12.0F;

    if (immediate || options_.reduced_motion) {
        panel_height_dip_.snap(target_h);
        panel_scale_x_.snap(target_sx);
        panel_scale_y_.snap(target_sy);
        panel_opacity_.snap(target_opacity);
        panel_border_radius_.snap(target_radius);
        return;
    }

    panel_height_dip_.animate_to(FloatTransitionSpec{
        .target = target_h,
        .duration_ms = kPanelHeightTransitionMs,
        .curve = kEasePanelOut,
    });

    if (is_entered) {
        panel_scale_x_.animate_to(FloatTransitionSpec{
            .target = target_sx,
            .duration_ms = kPanelEnterMorphMs,
            .curve = kEasePanelExpand,
        });
        panel_scale_y_.animate_to(FloatTransitionSpec{
            .target = target_sy,
            .duration_ms = kPanelEnterMorphMs,
            .curve = kEasePanelExpand,
        });
        panel_opacity_.animate_to(FloatTransitionSpec{
            .target = target_opacity,
            .duration_ms = kPanelEnterOpacityMs,
            .curve = kEaseOut,
        });
        panel_border_radius_.animate_to(FloatTransitionSpec{
            .target = target_radius,
            .duration_ms = kPanelEnterMorphMs,
            .curve = kEasePanelExpand,
        });
    } else {
        panel_scale_x_.animate_to(FloatTransitionSpec{
            .target = target_sx,
            .duration_ms = kPanelExitMorphMs,
            .curve = kEasePanelCollapse,
        });
        panel_scale_y_.animate_to(FloatTransitionSpec{
            .target = target_sy,
            .duration_ms = kPanelExitMorphMs,
            .curve = kEasePanelCollapse,
        });
        panel_opacity_.animate_to(FloatTransitionSpec{
            .target = target_opacity,
            .duration_ms = kPanelExitOpacityMs,
            .curve = kEaseOpacityExit,
        });
        panel_border_radius_.animate_to(FloatTransitionSpec{
            .target = target_radius,
            .duration_ms = kPanelExitMorphMs,
            .curve = kEaseIn,
        });
    }
}

void MonitorSurfaceModel::sync_capsule_morph_tracks(bool immediate) noexcept {
    const bool is_panel_active =
        (surface_.presentation == coordinator::PresentationState::PanelVisible);
    const bool right_dock = (surface_.dock_side == config::DockSide::Right);
    const float auto_hide_offset =
        surface_.auto_hidden
            ? std::max(0.0F, static_cast<float>(config_.floating.capsule_width_dip) - 4.0F)
            : 0.0F;
    float target_tx = 0.0F;
    if (surface_.auto_hidden) {
        target_tx = right_dock ? auto_hide_offset : -auto_hide_offset;
    }
    const float target_sx = is_panel_active ? 1.8F : 1.0F;
    const float target_sy = is_panel_active ? 1.2F : 1.0F;
    const float target_opacity = is_panel_active ? 0.0F : 1.0F;
    if (immediate || options_.reduced_motion || is_panel_active) {
        capsule_translate_x_.snap(target_tx);
        capsule_scale_x_.snap(target_sx);
        capsule_scale_y_.snap(target_sy);
        capsule_opacity_.snap(target_opacity);
        return;
    }

    capsule_translate_x_.animate_to(FloatTransitionSpec{
        .target = target_tx,
        .duration_ms = kCapsuleMorphBackMs,
        .curve = kEasePanelOut,
    });
    capsule_scale_x_.animate_to(FloatTransitionSpec{
        .target = target_sx,
        .duration_ms = kCapsuleMorphBackMs,
        .curve = kEasePanelOut,
    });
    capsule_scale_y_.animate_to(FloatTransitionSpec{
        .target = target_sy,
        .duration_ms = kCapsuleMorphBackMs,
        .curve = kEasePanelOut,
    });
    capsule_opacity_.animate_to(FloatTransitionSpec{
        .target = target_opacity,
        .duration_ms = kCapsuleMorphBackMs * 0.85F,
        .curve = kEaseOut,
    });
}

void MonitorSurfaceModel::sync_capsule_fill_tracks(bool immediate) noexcept {
    const bool connected = is_collector_connected();
    const double down_rate = connected ? smoothed_download_ : 0.0;
    const double up_rate = connected ? smoothed_upload_ : 0.0;
    const bool linear = config_.floating.capsule_rate_mapping == config::CapsuleRateMapping::Linear;
    const double reference_ceiling =
        linear ? kCapsuleLinearReferenceBytesPerSec : capsule_peak_ceiling_;

    const auto target_down =
        static_cast<float>(calculate_rate_fill_percent(RateFillInput{
                               .bytes_per_sec = down_rate,
                               .reference_ceiling_bytes_per_sec = reference_ceiling,
                               .mapping = config_.floating.capsule_rate_mapping,
                           }) *
                           0.5);
    const auto target_up =
        static_cast<float>(calculate_rate_fill_percent(RateFillInput{
                               .bytes_per_sec = up_rate,
                               .reference_ceiling_bytes_per_sec = reference_ceiling,
                               .mapping = config_.floating.capsule_rate_mapping,
                           }) *
                           0.5);

    if (immediate || options_.reduced_motion) {
        capsule_download_fill_.snap(target_down);
        capsule_upload_fill_.snap(target_up);
        return;
    }

    const bool down_rising = target_down >= capsule_download_fill_.value();
    capsule_download_fill_.animate_to(FloatTransitionSpec{
        .target = target_down,
        .duration_ms = down_rising ? kCapsuleRateUpMs : kCapsuleRateDownMs,
        .curve = down_rising ? kEaseCubicOut : kEasePanelOut,
    });

    const bool up_rising = target_up >= capsule_upload_fill_.value();
    capsule_upload_fill_.animate_to(FloatTransitionSpec{
        .target = target_up,
        .duration_ms = up_rising ? kCapsuleRateUpMs : kCapsuleRateDownMs,
        .curve = up_rising ? kEaseCubicOut : kEasePanelOut,
    });
}

void MonitorSurfaceModel::sync_panel_rows(bool immediate) {
    if (!is_collector_connected() || !latest_ranking_.has_value()) {
        rows_.clear();
        hovered_row_index_.reset();
        return;
    }

    const std::size_t max_rows =
        static_cast<std::size_t>(std::max<std::uint16_t>(1U, config_.ranking.top_n));
    const auto& src_apps = latest_ranking_->applications;
    const std::size_t count = std::min(src_apps.size(), max_rows);

    auto current_peak = static_cast<double>(std::max(latest_ranking_->total_download_bytes_per_sec,
                                                     latest_ranking_->total_upload_bytes_per_sec));
    for (std::size_t idx = 0; idx < count; ++idx) {
        const auto total = static_cast<double>(src_apps[idx].download_bytes_per_sec +
                                               src_apps[idx].upload_bytes_per_sec);
        current_peak = std::max(current_peak, total);
    }
    if (current_peak > panel_peak_ceiling_) {
        panel_peak_ceiling_ = std::min(kMaxReferenceRateBytesPerSec, current_peak * 1.5);
    } else {
        panel_peak_ceiling_ = std::max(kInitialPeakCeilingBytesPerSec, panel_peak_ceiling_ * 0.98);
    }

    const bool had_rows = !rows_.empty();
    std::unordered_map<std::string, AppRowTrack> existing;
    existing.reserve(rows_.size());
    for (auto& track : rows_) {
        existing.emplace(track.row_key, std::move(track));
    }

    std::vector<AppRowTrack> next_rows;
    next_rows.reserve(count);
    for (std::size_t idx = 0; idx < count; ++idx) {
        const auto& app = src_apps[idx];
        const std::string key =
            !app.id.empty() ? app.id : (app.display_name + "-" + std::to_string(idx));
        const float target_y = static_cast<float>(idx) * kAppRowHeightDip;
        const std::uint64_t total_app = app.download_bytes_per_sec + app.upload_bytes_per_sec;
        const auto target_bar = static_cast<float>(calculate_rate_fill_percent(RateFillInput{
            .bytes_per_sec = static_cast<double>(total_app),
            .reference_ceiling_bytes_per_sec = panel_peak_ceiling_,
        }));
        const float target_down_share =
            total_app > 0U ? static_cast<float>((static_cast<double>(app.download_bytes_per_sec) /
                                                 static_cast<double>(total_app)) *
                                                100.0)
                           : 0.0F;

        auto it = existing.find(key);
        AppRowTrack track;
        if (it != existing.end()) {
            track = std::move(it->second);
            track.executable_path = app.executable_path;
            track.display_name = utf8_to_wide(app.display_name);
            track.initial_letter = extract_initial_letter(track.display_name);
            track.download_bytes_per_sec = app.download_bytes_per_sec;
            track.upload_bytes_per_sec = app.upload_bytes_per_sec;
            if (immediate || options_.reduced_motion) {
                track.y_dip.snap(target_y);
                track.opacity.snap(1.0F);
                track.bar_percent.snap(target_bar);
                track.download_share_percent.snap(target_down_share);
            } else {
                track.y_dip.animate_to(FloatTransitionSpec{
                    .target = target_y,
                    .duration_ms = kRowFlipTransitionMs,
                    .curve = kEasePanelOut,
                });
                track.opacity.animate_to(FloatTransitionSpec{
                    .target = 1.0F,
                    .duration_ms = kRowFadeInMs,
                    .curve = kEaseOut,
                });
                track.bar_percent.animate_to(FloatTransitionSpec{
                    .target = target_bar,
                    .duration_ms = kRowBarTransitionMs,
                    .curve = kEasePanelOut,
                });
                track.download_share_percent.animate_to(FloatTransitionSpec{
                    .target = target_down_share,
                    .duration_ms = kRowBarTransitionMs,
                    .curve = kEasePanelOut,
                });
            }
        } else {
            track.row_key = key;
            track.executable_path = app.executable_path;
            track.display_name = utf8_to_wide(app.display_name);
            track.initial_letter = extract_initial_letter(track.display_name);
            track.download_bytes_per_sec = app.download_bytes_per_sec;
            track.upload_bytes_per_sec = app.upload_bytes_per_sec;
            track.y_dip.snap(target_y);
            track.bar_percent.snap(target_bar);
            track.download_share_percent.snap(target_down_share);
            if (!immediate && !options_.reduced_motion && had_rows) {
                track.opacity.snap(0.0F);
                track.opacity.animate_to(FloatTransitionSpec{
                    .target = 1.0F,
                    .duration_ms = kRowFadeInMs,
                    .curve = kEaseOut,
                });
            } else {
                track.opacity.snap(1.0F);
            }
        }
        next_rows.push_back(std::move(track));
    }
    rows_ = std::move(next_rows);
    if (hovered_row_index_.has_value() && *hovered_row_index_ >= rows_.size()) {
        hovered_row_index_.reset();
    }
}

void MonitorSurfaceModel::reset_rates_on_disconnect() noexcept {
    capsule_peak_ceiling_ = kInitialPeakCeilingBytesPerSec;
    smoothed_download_ = 0.0;
    smoothed_upload_ = 0.0;
    last_tick_seq_ = 0;
    has_processed_tick_ = false;
    sync_capsule_fill_tracks(false);
}

} // namespace nfm::host::surface
