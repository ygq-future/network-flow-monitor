#ifndef NETWORK_FLOW_MONITOR_HOST_SURFACE_SURFACE_ANIMATION_H
#define NETWORK_FLOW_MONITOR_HOST_SURFACE_SURFACE_ANIMATION_H

#include "network_flow_monitor/config/app_config.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace nfm::host::surface {

struct DipPoint {
    float x{0.0F};
    float y{0.0F};
};

struct DipSize {
    float width{0.0F};
    float height{0.0F};
};

struct ClientPointPx {
    int x_px{0};
    int y_px{0};
};

struct SurfaceSizePx {
    int width_px{0};
    int height_px{0};
};

struct SurfacePresentationOptions {
    bool dark_mode{true};
    bool chinese_locale{false};
    bool reduced_motion{false};
};

struct DipRect {
    float left{0.0F};
    float top{0.0F};
    float width{0.0F};
    float height{0.0F};

    [[nodiscard]] float right() const noexcept {
        return left + width;
    }

    [[nodiscard]] float bottom() const noexcept {
        return top + height;
    }

    [[nodiscard]] bool contains(DipPoint point) const noexcept {
        return point.x >= left && point.x < right() && point.y >= top && point.y < bottom();
    }
};

struct RgbaColor {
    float r{0.0F};
    float g{0.0F};
    float b{0.0F};
    float a{1.0F};
};

struct CubicBezier {
    float x1{0.0F};
    float y1{0.0F};
    float x2{1.0F};
    float y2{1.0F};

    [[nodiscard]] float evaluate(float t) const noexcept;
};

inline constexpr CubicBezier kEaseLinear{.x1 = 0.0F, .y1 = 0.0F, .x2 = 1.0F, .y2 = 1.0F};
inline constexpr CubicBezier kEaseOut{.x1 = 0.0F, .y1 = 0.0F, .x2 = 0.58F, .y2 = 1.0F};
inline constexpr CubicBezier kEaseIn{.x1 = 0.42F, .y1 = 0.0F, .x2 = 1.0F, .y2 = 1.0F};
inline constexpr CubicBezier kEaseCubicOut{.x1 = 0.33F, .y1 = 1.0F, .x2 = 0.68F, .y2 = 1.0F};
inline constexpr CubicBezier kEasePanelOut{.x1 = 0.22F, .y1 = 1.0F, .x2 = 0.36F, .y2 = 1.0F};
inline constexpr CubicBezier kEasePanelExpand{.x1 = 0.16F, .y1 = 1.0F, .x2 = 0.30F, .y2 = 1.0F};
inline constexpr CubicBezier kEasePanelCollapse{.x1 = 0.36F, .y1 = 0.0F, .x2 = 0.66F, .y2 = -0.05F};
inline constexpr CubicBezier kEaseOpacityExit{.x1 = 0.40F, .y1 = 0.0F, .x2 = 1.0F, .y2 = 1.0F};

struct FloatTransitionSpec {
    float target{0.0F};
    float duration_ms{0.0F};
    CubicBezier curve{kEasePanelOut};
};

class AnimatedFloat {
  public:
    AnimatedFloat() noexcept = default;
    explicit AnimatedFloat(float initial_value) noexcept
        : current_(initial_value), start_(initial_value), target_(initial_value) {}

    void snap(float value) noexcept;
    void animate_to(FloatTransitionSpec spec) noexcept;
    bool advance(float delta_ms) noexcept;

    [[nodiscard]] float value() const noexcept {
        return current_;
    }

    [[nodiscard]] float target() const noexcept {
        return target_;
    }

    [[nodiscard]] bool is_active() const noexcept {
        return active_;
    }

  private:
    float current_{0.0F};
    float start_{0.0F};
    float target_{0.0F};
    float elapsed_ms_{0.0F};
    float duration_ms_{0.0F};
    CubicBezier curve_{kEaseLinear};
    bool active_{false};
};

inline constexpr double kMaxReferenceRateBytesPerSec = 100.0 * 1024.0 * 1024.0;
inline constexpr double kCapsuleLinearReferenceBytesPerSec = 10.0 * 1024.0 * 1024.0;
inline constexpr double kMinVisibleFillPercent = 3.0;
inline constexpr double kBaseSensitivityFloorBytesPerSec = 10.0 * 1024.0;
inline constexpr double kRateCurveExponent = 3.0;
inline constexpr double kCapsuleAttackAlpha = 0.8;
inline constexpr double kCapsuleReleaseAlpha = 0.65;
inline constexpr double kCapsuleIdleSnapBytesPerSec = 4096.0;

struct CapsuleRateSample {
    double previous_smoothed_rate{0.0};
    double raw_sample_rate{0.0};
};

struct RateFillInput {
    double bytes_per_sec{0.0};
    double reference_ceiling_bytes_per_sec{kMaxReferenceRateBytesPerSec};
    config::CapsuleRateMapping mapping{config::CapsuleRateMapping::Logarithmic};
};

[[nodiscard]] double smooth_capsule_rate(CapsuleRateSample input) noexcept;
[[nodiscard]] double calculate_rate_fill_percent(RateFillInput input) noexcept;
[[nodiscard]] RgbaColor parse_hex_color(std::string_view hex, RgbaColor fallback) noexcept;
[[nodiscard]] RgbaColor mix_color(RgbaColor base, RgbaColor target, float ratio) noexcept;
[[nodiscard]] std::wstring format_compact_rate(
    std::uint64_t bytes_per_sec, config::SpeedUnit unit_mode = config::SpeedUnit::Auto);

} // namespace nfm::host::surface

#endif // NETWORK_FLOW_MONITOR_HOST_SURFACE_SURFACE_ANIMATION_H
