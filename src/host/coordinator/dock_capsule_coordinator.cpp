#include "network_flow_monitor/host/coordinator/dock_capsule_coordinator.h"

#include <cmath>

namespace nfm::host::coordinator {
namespace {

MonitorArea make_default_monitor() {
    return {.monitor_id = "primary",
            .right_px = 1920,
            .bottom_px = 1080,
            .work_right_px = 1920,
            .work_bottom_px = 1040,
            .is_primary = true,
            .dpi = 96};
}

void reset_timer(bool& active, std::chrono::milliseconds& elapsed, bool enable = false) noexcept {
    active = enable;
    elapsed = std::chrono::milliseconds{0};
}

} // namespace

DockCapsuleCoordinator::DockCapsuleCoordinator(config::AppConfig config,
                                               std::vector<MonitorArea> monitors)
    : config_(std::move(config)), monitors_(std::move(monitors)) {
    if (monitors_.empty()) {
        monitors_.push_back(make_default_monitor());
    }
    state_.presentation_state = PresentationState::CapsuleVisible;
    state_.is_pinned = config_.floating.nfm_pinned;
    state_.is_topmost = true;
    state_.anchor_side = config_.floating.anchor_side;
    state_.anchor_vertical_offset_dip = config_.floating.anchor_vertical_offset_dip;
    state_.anchor_monitor_id = config_.floating.anchor_monitor_id.data();
    if (state_.is_pinned) {
        state_.presentation_state = PresentationState::PanelVisible;
    } else if (config_.floating.auto_hide_enabled) {
        reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_, true);
    }
    recalculate_geometry();
}

const MonitorArea* DockCapsuleCoordinator::active_monitor() const {
    return &resolve_active_monitor();
}

const MonitorArea& DockCapsuleCoordinator::resolve_active_monitor() const {
    if (monitors_.empty()) {
        static const MonitorArea kFallback = make_default_monitor();
        return kFallback;
    }
    if (!state_.anchor_monitor_id.empty()) {
        for (const auto& mon : monitors_) {
            if (mon.monitor_id == state_.anchor_monitor_id) {
                return mon;
            }
        }
    }
    for (const auto& mon : monitors_) {
        if (mon.is_primary) {
            return mon;
        }
    }
    return monitors_.front();
}

const MonitorArea& DockCapsuleCoordinator::find_monitor_for_point(ScreenPoint pt) const {
    if (monitors_.empty()) {
        static const MonitorArea kFallback = make_default_monitor();
        return kFallback;
    }
    for (const auto& mon : monitors_) {
        if (pt.x_px >= mon.left_px && pt.x_px < mon.right_px && pt.y_px >= mon.top_px &&
            pt.y_px < mon.bottom_px) {
            return mon;
        }
    }
    double best_d2 = 1e18;
    const MonitorArea* best = &monitors_.front();
    for (const auto& mon : monitors_) {
        const double dx = static_cast<double>(pt.x_px) - (0.5 * (mon.left_px + mon.right_px));
        const double dy = static_cast<double>(pt.y_px) - (0.5 * (mon.top_px + mon.bottom_px));
        if (const double d2 = (dx * dx) + (dy * dy); d2 < best_d2) {
            best_d2 = d2;
            best = &mon;
        }
    }
    return *best;
}

void DockCapsuleCoordinator::update_config(const config::AppConfig& new_config) {
    config_ = new_config;
    state_.is_pinned = config_.floating.nfm_pinned;
    state_.anchor_side = config_.floating.anchor_side;
    state_.anchor_vertical_offset_dip = config_.floating.anchor_vertical_offset_dip;
    state_.anchor_monitor_id = config_.floating.anchor_monitor_id.data();
    if (state_.is_pinned && state_.presentation_state == PresentationState::CapsuleVisible) {
        state_.presentation_state = PresentationState::PanelVisible;
    }
    if (!config_.floating.auto_hide_enabled) {
        state_.is_auto_hidden = false;
        reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_);
    } else if (state_.presentation_state == PresentationState::CapsuleVisible &&
               !pointer_in_capsule_ && !state_.is_auto_hidden) {
        reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_, true);
    }
    set_fullscreen_active_on_same_monitor(fullscreen_active_);
    recalculate_geometry();
}

void DockCapsuleCoordinator::update_monitors(std::vector<MonitorArea> monitors) {
    monitors_ = std::move(monitors);
    if (monitors_.empty()) {
        monitors_.push_back(make_default_monitor());
    }
    recalculate_geometry();
}

void DockCapsuleCoordinator::update_drag_threshold(DragThresholdPx threshold) noexcept {
    drag_threshold_ = {std::max(1, threshold.horizontal_px), std::max(1, threshold.vertical_px)};
}

void DockCapsuleCoordinator::set_panel_height_dip(std::int32_t height_dip) {
    const std::int32_t clamped = std::clamp(height_dip, 80, 640);
    if (panel_height_dip_ != clamped) {
        panel_height_dip_ = clamped;
        if (state_.presentation_state == PresentationState::PanelVisible && !state_.is_dragging) {
            recalculate_geometry();
        }
    }
}

void DockCapsuleCoordinator::recalculate_geometry() {
    if (state_.presentation_state == PresentationState::TrayOnly) {
        state_.geometry = {};
        return;
    }
    const MonitorArea& mon = resolve_active_monitor();
    const double sc = mon.dpi_scale();
    const bool is_panel = (state_.presentation_state == PresentationState::PanelVisible);
    const std::int32_t w_dip =
        is_panel ? kDefaultPanelWidthDip
                 : std::max(config_.floating.capsule_width_dip, kInwardHitTargetDip);
    const std::int32_t h_dip = is_panel ? panel_height_dip_ : config_.floating.capsule_height_dip;
    const auto w_px = static_cast<std::int32_t>(std::round(w_dip * sc));
    const auto h_px = static_cast<std::int32_t>(std::round(h_dip * sc));
    const auto min_y = mon.work_top_px + mon.auto_hide_top_reservation_px;
    const auto max_y =
        std::max(min_y, mon.work_bottom_px - h_px - mon.auto_hide_bottom_reservation_px);
    const auto desired_y =
        mon.work_top_px +
        static_cast<std::int32_t>(std::round(state_.anchor_vertical_offset_dip * sc));
    const auto x_px = (state_.anchor_side == config::DockSide::Right)
                          ? (mon.work_right_px - w_px - mon.auto_hide_right_reservation_px)
                          : (mon.work_left_px + mon.auto_hide_left_reservation_px);
    state_.geometry = {x_px, std::clamp(desired_y, min_y, max_y), w_px, h_px};
}

void DockCapsuleCoordinator::on_pointer_enter_capsule() {
    if (state_.is_fullscreen_hidden || state_.is_click_through) {
        return;
    }
    pointer_in_capsule_ = true;
    state_.is_auto_hidden = false;
    reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_);
    recalculate_geometry();
    if (state_.presentation_state == PresentationState::CapsuleVisible &&
        !state_.is_context_menu_open) {
        reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_, true);
    }
    if (state_.is_dismiss_timer_active) {
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
    }
}

void DockCapsuleCoordinator::on_pointer_leave_capsule() {
    pointer_in_capsule_ = false;
    reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
    if (state_.is_dragging) {
        return;
    }
    if (state_.presentation_state == PresentationState::PanelVisible && !state_.is_pinned &&
        !pointer_in_panel_ && !state_.is_context_menu_open) {
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_, true);
    } else if (state_.presentation_state == PresentationState::CapsuleVisible &&
               config_.floating.auto_hide_enabled) {
        reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_, true);
    }
}

void DockCapsuleCoordinator::on_pointer_enter_panel() {
    pointer_in_panel_ = true;
    reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
}

void DockCapsuleCoordinator::on_pointer_leave_panel() {
    pointer_in_panel_ = false;
    pointer_in_capsule_ = false;
    if (state_.presentation_state == PresentationState::PanelVisible && !state_.is_pinned &&
        !state_.is_context_menu_open) {
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_, true);
    }
}

void DockCapsuleCoordinator::on_pointer_click_capsule() {
    if (state_.is_fullscreen_hidden || state_.is_click_through) {
        return;
    }
    reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
    reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
    if (state_.presentation_state == PresentationState::CapsuleVisible) {
        state_.presentation_state = PresentationState::PanelVisible;
        recalculate_geometry();
    }
}

void DockCapsuleCoordinator::on_pointer_down_capsule(ScreenPoint pt) {
    if (state_.is_fullscreen_hidden || state_.is_click_through) {
        return;
    }
    pointer_down_candidate_ = true;
    drag_start_pt_ = pt;
    drag_grab_offset_x_px_ = pt.x_px - state_.geometry.x_px;
    drag_grab_offset_y_px_ = pt.y_px - state_.geometry.y_px;
}

void DockCapsuleCoordinator::on_pointer_move(ScreenPoint pt) {
    if (pointer_down_candidate_ && !state_.is_dragging &&
        (std::abs(pt.x_px - drag_start_pt_.x_px) >= drag_threshold_.horizontal_px ||
         std::abs(pt.y_px - drag_start_pt_.y_px) >= drag_threshold_.vertical_px)) {
        state_.is_dragging = true;
        reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
    }
    if (state_.is_dragging) {
        state_.geometry.x_px = (state_.presentation_state == PresentationState::PanelVisible)
                                   ? (pt.x_px - drag_grab_offset_x_px_)
                                   : (pt.x_px - (state_.geometry.width_px / 2));
        state_.geometry.y_px = pt.y_px - drag_grab_offset_y_px_;
    }
}

void DockCapsuleCoordinator::on_pointer_up(ScreenPoint pt) {
    if (state_.is_dragging) {
        state_.is_dragging = false;
        pointer_down_candidate_ = false;
        const MonitorArea& mon = find_monitor_for_point(pt);
        const double sc = mon.dpi_scale();
        const auto mid_x = mon.work_left_px + (mon.work_width_px() / 2);
        auto new_side = state_.anchor_side == config::DockSide::Left ? config::DockSide::Left
                                                                     : config::DockSide::Right;
        if (pt.x_px < mid_x) {
            new_side = config::DockSide::Left;
        } else if (pt.x_px > mid_x) {
            new_side = config::DockSide::Right;
        }
        const auto min_y = mon.work_top_px + mon.auto_hide_top_reservation_px;
        const auto h_dip = (state_.presentation_state == PresentationState::PanelVisible)
                               ? panel_height_dip_
                               : config_.floating.capsule_height_dip;
        const auto h_px = static_cast<std::int32_t>(std::round(h_dip * sc));
        const auto max_y =
            std::max(min_y, mon.work_bottom_px - h_px - mon.auto_hide_bottom_reservation_px);
        const auto clamped_y = std::clamp(pt.y_px - drag_grab_offset_y_px_, min_y, max_y);
        state_.anchor_side = new_side;
        state_.anchor_vertical_offset_dip = static_cast<std::int32_t>(
            std::round(static_cast<double>(clamped_y - mon.work_top_px) / sc));
        state_.anchor_monitor_id = mon.monitor_id;
        state_.anchor_updated = true;
        recalculate_geometry();
    } else if (pointer_down_candidate_) {
        pointer_down_candidate_ = false;
        on_pointer_click_capsule();
    }
}

void DockCapsuleCoordinator::on_cancel_drag() {
    state_.is_dragging = false;
    pointer_down_candidate_ = false;
    recalculate_geometry();
}

void DockCapsuleCoordinator::advance_time(std::chrono::milliseconds elapsed) {
    if (state_.is_hover_timer_active) {
        if (state_.is_context_menu_open) {
            reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
        } else {
            hover_timer_elapsed_ += elapsed;
            if (hover_timer_elapsed_ >= config_.interaction.hover_delay) {
                reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
                if (state_.presentation_state == PresentationState::CapsuleVisible) {
                    state_.presentation_state = PresentationState::PanelVisible;
                    recalculate_geometry();
                }
            }
        }
    }
    if (state_.is_auto_hide_timer_active) {
        auto_hide_timer_elapsed_ += elapsed;
    }
    if (state_.is_auto_hide_timer_active &&
        auto_hide_timer_elapsed_ >= std::chrono::milliseconds{500}) {
        reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_);
        if (state_.presentation_state == PresentationState::CapsuleVisible &&
            config_.floating.auto_hide_enabled) {
            state_.is_auto_hidden = true;
            recalculate_geometry();
        }
    }
    if (state_.is_dismiss_timer_active) {
        dismiss_timer_elapsed_ += elapsed;
    }
    if (state_.is_dismiss_timer_active &&
        dismiss_timer_elapsed_ >= config_.interaction.dismiss_delay) {
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
        if (state_.presentation_state == PresentationState::PanelVisible && !state_.is_pinned &&
            !state_.is_context_menu_open) {
            state_.presentation_state = PresentationState::CapsuleVisible;
            if (config_.floating.auto_hide_enabled && !pointer_in_capsule_) {
                reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_, true);
            }
            recalculate_geometry();
        }
    }
}

void DockCapsuleCoordinator::show_capsule() {
    reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
    reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
    state_.presentation_state =
        state_.is_pinned ? PresentationState::PanelVisible : PresentationState::CapsuleVisible;
    if (state_.presentation_state == PresentationState::CapsuleVisible &&
        config_.floating.auto_hide_enabled && !pointer_in_capsule_) {
        reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_, true);
    }
    recalculate_geometry();
}

void DockCapsuleCoordinator::show_monitor() {
    reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
    reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
    reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_);
    state_.is_auto_hidden = false;
    state_.is_fullscreen_hidden = false;
    state_.is_click_through = false;
    state_.is_topmost = true;
    state_.presentation_state = PresentationState::PanelVisible;
    recalculate_geometry();
}

void DockCapsuleCoordinator::hide_monitor() {
    state_.presentation_state = PresentationState::TrayOnly;
    recalculate_geometry();
}

void DockCapsuleCoordinator::toggle_monitor() {
    state_.presentation_state = (state_.presentation_state == PresentationState::TrayOnly)
                                    ? PresentationState::CapsuleVisible
                                    : PresentationState::TrayOnly;
    recalculate_geometry();
}

void DockCapsuleCoordinator::set_pin(bool pinned) {
    state_.is_pinned = pinned;
    if (state_.is_pinned) {
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
        state_.presentation_state = PresentationState::PanelVisible;
    } else if (!pointer_in_capsule_ && !pointer_in_panel_ && !state_.is_context_menu_open) {
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_, true);
    }
    recalculate_geometry();
}

void DockCapsuleCoordinator::toggle_pin() {
    set_pin(!state_.is_pinned);
}

void DockCapsuleCoordinator::on_context_menu_opened() {
    state_.is_context_menu_open = true;
    reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
    reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
    reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_);
}

void DockCapsuleCoordinator::on_context_menu_closed(bool cursor_inside) {
    state_.is_context_menu_open = false;
    reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
    if (!cursor_inside) {
        pointer_in_capsule_ = false;
        pointer_in_panel_ = false;
        if (!state_.is_pinned && state_.presentation_state == PresentationState::PanelVisible) {
            reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_, true);
        } else if (state_.presentation_state == PresentationState::CapsuleVisible &&
                   config_.floating.auto_hide_enabled) {
            reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_, true);
        }
    }
}

void DockCapsuleCoordinator::set_fullscreen_active_on_same_monitor(bool active) {
    const bool entered = (!fullscreen_active_ && active);
    fullscreen_active_ = active;
    state_.is_fullscreen_hidden = (config_.floating.hide_capsule_when_fullscreen && active);
    state_.is_click_through =
        active && !state_.is_fullscreen_hidden && config_.floating.ignore_hover_when_fullscreen;
    state_.is_topmost = !state_.is_fullscreen_hidden;

    auto collapse_to_capsule = [&]() {
        if (state_.presentation_state != PresentationState::PanelVisible) {
            return;
        }
        state_.presentation_state = PresentationState::CapsuleVisible;
        if (!state_.is_fullscreen_hidden && config_.floating.auto_hide_enabled &&
            !state_.is_auto_hidden) {
            reset_timer(state_.is_auto_hide_timer_active, auto_hide_timer_elapsed_, true);
        }
        recalculate_geometry();
    };

    if (entered && state_.is_pinned) {
        state_.is_pinned = false;
        config_.floating.nfm_pinned = false;
        state_.pin_updated = true;
        pointer_in_panel_ = false;
        pointer_in_capsule_ = false;
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
        collapse_to_capsule();
    }
    if (state_.is_fullscreen_hidden || state_.is_click_through) {
        reset_timer(state_.is_hover_timer_active, hover_timer_elapsed_);
        reset_timer(state_.is_dismiss_timer_active, dismiss_timer_elapsed_);
        pointer_in_capsule_ = false;
        pointer_in_panel_ = false;
        pointer_down_candidate_ = false;
        state_.is_dragging = false;
        if (entered) {
            collapse_to_capsule();
        }
    }
}

} // namespace nfm::host::coordinator
