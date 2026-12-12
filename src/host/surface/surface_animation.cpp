#include "network_flow_monitor/host/surface/surface_animation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cwchar>

namespace nfm::host::surface {
namespace {

constexpr float kSnapEpsilon = 1e-4F;

[[nodiscard]] float sample_cubic(float a, float b, float t) noexcept {
    const float inv = 1.0F - t;
    return (3.0F * inv * inv * t * a) + (3.0F * inv * t * t * b) + (t * t * t);
}

[[nodiscard]] float sample_cubic_derivative(float a, float b, float t) noexcept {
    const float inv = 1.0F - t;
    return (3.0F * inv * inv * a) + (6.0F * inv * t * (b - a)) + (3.0F * t * t * (1.0F - b));
}

[[nodiscard]] int hex_digit_value(char ch) noexcept {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return 10 + (ch - 'a');
    }
    if (ch >= 'A' && ch <= 'F') {
        return 10 + (ch - 'A');
    }
    return -1;
}

[[nodiscard]] std::wstring format_magnitude(double value) {
    std::array<wchar_t, 32> buf{};
    if (value >= 100.0) {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.0f", std::round(value)));
    } else {
        static_cast<void>(std::swprintf(buf.data(), buf.size(), L"%.1f", value));
    }
    return std::wstring(buf.data());
}

} // namespace

float CubicBezier::evaluate(float t) const noexcept {
    if (t <= 0.0F) {
        return 0.0F;
    }
    if (t >= 1.0F) {
        return 1.0F;
    }
    if (std::fabs(x1 - y1) < kSnapEpsilon && std::fabs(x2 - y2) < kSnapEpsilon) {
        return t;
    }

    // Solve x(u) = t with Newton-Raphson, falling back to bisection if the slope flattens.
    float u = t;
    for (int i = 0; i < 6; ++i) {
        const float err = sample_cubic(x1, x2, u) - t;
        if (std::fabs(err) < 1e-5F) {
            return sample_cubic(y1, y2, u);
        }
        const float slope = sample_cubic_derivative(x1, x2, u);
        if (std::fabs(slope) < 1e-5F) {
            break;
        }
        u = std::clamp(u - (err / slope), 0.0F, 1.0F);
    }

    float lo = 0.0F;
    float hi = 1.0F;
    u = t;
    for (int i = 0; i < 12; ++i) {
        const float x = sample_cubic(x1, x2, u);
        if (std::fabs(x - t) < 1e-5F) {
            break;
        }
        if (x < t) {
            lo = u;
        } else {
            hi = u;
        }
        u = 0.5F * (lo + hi);
    }
    return sample_cubic(y1, y2, u);
}

void AnimatedFloat::snap(float value) noexcept {
    current_ = value;
    start_ = value;
    target_ = value;
    elapsed_ms_ = 0.0F;
    duration_ms_ = 0.0F;
    active_ = false;
}

void AnimatedFloat::animate_to(FloatTransitionSpec spec) noexcept {
    if (active_ && std::fabs(spec.target - target_) < kSnapEpsilon) {
        return;
    }
    if (!active_ && std::fabs(spec.target - current_) < kSnapEpsilon) {
        current_ = spec.target;
        target_ = spec.target;
        return;
    }
    if (spec.duration_ms <= 0.0F) {
        snap(spec.target);
        return;
    }
    start_ = current_;
    target_ = spec.target;
    elapsed_ms_ = 0.0F;
    duration_ms_ = spec.duration_ms;
    curve_ = spec.curve;
    active_ = true;
}

bool AnimatedFloat::advance(float delta_ms) noexcept {
    if (!active_ || delta_ms <= 0.0F) {
        return false;
    }
    const float previous = current_;
    elapsed_ms_ += delta_ms;
    if (elapsed_ms_ >= duration_ms_) {
        current_ = target_;
        start_ = target_;
        elapsed_ms_ = duration_ms_;
        active_ = false;
        return std::fabs(current_ - previous) >= 1e-6F;
    }
    const float progress = std::clamp(elapsed_ms_ / duration_ms_, 0.0F, 1.0F);
    const float eased = curve_.evaluate(progress);
    current_ = start_ + ((target_ - start_) * eased);
    return std::fabs(current_ - previous) >= 1e-6F;
}

double smooth_capsule_rate(CapsuleRateSample input) noexcept {
    const double prev =
        (std::isfinite(input.previous_smoothed_rate) && input.previous_smoothed_rate > 0.0)
            ? input.previous_smoothed_rate
            : 0.0;
    const double sample = (std::isfinite(input.raw_sample_rate) && input.raw_sample_rate > 0.0)
                              ? input.raw_sample_rate
                              : 0.0;

    const double alpha = (sample >= prev) ? kCapsuleAttackAlpha : kCapsuleReleaseAlpha;
    const double next = prev + (alpha * (sample - prev));

    if (sample == 0.0 && next < kCapsuleIdleSnapBytesPerSec) {
        return 0.0;
    }
    return next;
}

double calculate_rate_fill_percent(RateFillInput input) noexcept {
    if (!std::isfinite(input.bytes_per_sec) || input.bytes_per_sec <= 0.0) {
        return 0.0;
    }
    if (input.mapping == config::CapsuleRateMapping::Linear) {
        const double ceiling = std::max(1.0, input.reference_ceiling_bytes_per_sec);
        return std::clamp((input.bytes_per_sec / ceiling) * 100.0, 0.0, 100.0);
    }
    if (input.bytes_per_sec <= kBaseSensitivityFloorBytesPerSec) {
        return (input.bytes_per_sec / kBaseSensitivityFloorBytesPerSec) * kMinVisibleFillPercent;
    }
    const double ceiling = std::max(2.0 * 1024.0 * 1024.0, input.reference_ceiling_bytes_per_sec);
    const double log_floor = std::log10(kBaseSensitivityFloorBytesPerSec);
    const double log_ceiling = std::log10(ceiling);
    const double log_rate = std::log10(input.bytes_per_sec);
    const double normalized =
        std::clamp((log_rate - log_floor) / (log_ceiling - log_floor), 0.0, 1.0);
    const double curved = std::pow(normalized, kRateCurveExponent);
    return kMinVisibleFillPercent + (curved * (100.0 - kMinVisibleFillPercent));
}

RgbaColor parse_hex_color(std::string_view hex, RgbaColor fallback) noexcept {
    if (!hex.empty() && hex.front() == '#') {
        hex.remove_prefix(1);
    }
    if (hex.size() != 6U) {
        return fallback;
    }
    const int r_hi = hex_digit_value(hex[0]);
    const int r_lo = hex_digit_value(hex[1]);
    const int g_hi = hex_digit_value(hex[2]);
    const int g_lo = hex_digit_value(hex[3]);
    const int b_hi = hex_digit_value(hex[4]);
    const int b_lo = hex_digit_value(hex[5]);
    if (r_hi < 0 || r_lo < 0 || g_hi < 0 || g_lo < 0 || b_hi < 0 || b_lo < 0) {
        return fallback;
    }
    return RgbaColor{
        .r = static_cast<float>((r_hi * 16) + r_lo) / 255.0F,
        .g = static_cast<float>((g_hi * 16) + g_lo) / 255.0F,
        .b = static_cast<float>((b_hi * 16) + b_lo) / 255.0F,
        .a = 1.0F,
    };
}

RgbaColor mix_color(RgbaColor base, RgbaColor target, float ratio) noexcept {
    const float clamped = std::clamp(ratio, 0.0F, 1.0F);
    return RgbaColor{
        .r = base.r + ((target.r - base.r) * clamped),
        .g = base.g + ((target.g - base.g) * clamped),
        .b = base.b + ((target.b - base.b) * clamped),
        .a = base.a + ((target.a - base.a) * clamped),
    };
}

std::wstring format_compact_rate(std::uint64_t bytes_per_sec, config::SpeedUnit unit_mode) {
    if (bytes_per_sec == 0U) {
        return unit_mode == config::SpeedUnit::Bits ? L"0 bps" : L"0 B/s";
    }
    const auto bytes = static_cast<double>(bytes_per_sec);
    if (unit_mode == config::SpeedUnit::Bits) {
        const double bits = bytes * 8.0;
        constexpr double kKb = 1000.0;
        constexpr double kMb = 1000.0 * kKb;
        constexpr double kGb = 1000.0 * kMb;
        if (bits >= 999.5 * kMb) {
            return format_magnitude(bits / kGb) + L" Gbps";
        }
        if (bits >= 999.5 * kKb) {
            return format_magnitude(bits / kMb) + L" Mbps";
        }
        return format_magnitude(bits / kKb) + L" Kbps";
    }

    constexpr double kKb = 1024.0;
    constexpr double kMb = 1024.0 * kKb;
    constexpr double kGb = 1024.0 * kMb;
    if (bytes >= 999.5 * kMb) {
        return format_magnitude(bytes / kGb) + L" GB/s";
    }
    if (bytes >= 999.5 * kKb) {
        return format_magnitude(bytes / kMb) + L" MB/s";
    }
    return format_magnitude(bytes / kKb) + L" KB/s";
}

} // namespace nfm::host::surface
