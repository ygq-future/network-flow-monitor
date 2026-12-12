#include "network_flow_monitor/host/surface/settings_loading_surface.h"

#include "network_flow_monitor/host/surface/surface_animation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <d2d1.h>
#include <dwrite.h>
#include <numbers>
#include <string>
#include <wrl/client.h>

namespace nfm::host::surface {
namespace {

using Microsoft::WRL::ComPtr;

constexpr float kSpinnerDegPerMs = 0.32F; // ~1.12 s per revolution

struct ScopedScreenDc final {
    HDC handle{nullptr};
    explicit ScopedScreenDc(HDC h) noexcept : handle(h) {}
    ~ScopedScreenDc() {
        if (handle != nullptr) {
            ReleaseDC(nullptr, handle);
        }
    }
    ScopedScreenDc(const ScopedScreenDc&) = delete;
    ScopedScreenDc& operator=(const ScopedScreenDc&) = delete;
    ScopedScreenDc(ScopedScreenDc&&) = delete;
    ScopedScreenDc& operator=(ScopedScreenDc&&) = delete;
};

struct ScopedPaint final {
    HWND hwnd{nullptr};
    PAINTSTRUCT ps{};
    HDC dc{nullptr};
    explicit ScopedPaint(HWND window) noexcept : hwnd(window) {
        if (hwnd != nullptr) {
            dc = BeginPaint(hwnd, &ps);
        }
    }
    ~ScopedPaint() {
        if (hwnd != nullptr && dc != nullptr) {
            EndPaint(hwnd, &ps);
        }
    }
    ScopedPaint(const ScopedPaint&) = delete;
    ScopedPaint& operator=(const ScopedPaint&) = delete;
    ScopedPaint(ScopedPaint&&) = delete;
    ScopedPaint& operator=(ScopedPaint&&) = delete;
};

struct LoadingPalette {
    D2D1_COLOR_F page_bg;
    D2D1_COLOR_F header_bg;
    D2D1_COLOR_F divider;
    D2D1_COLOR_F title_text;
    D2D1_COLOR_F caption_text;
    D2D1_COLOR_F spinner_track;
    D2D1_COLOR_F spinner_arc;
    D2D1_COLOR_F close_icon;
    D2D1_COLOR_F close_hover_bg;
};

[[nodiscard]] LoadingPalette loading_palette_for(bool dark_mode) noexcept {
    if (dark_mode) {
        return LoadingPalette{
            .page_bg = D2D1::ColorF(0x09090B, 1.0F),
            .header_bg = D2D1::ColorF(0x18181B, 1.0F),
            .divider = D2D1::ColorF(0x27272A, 1.0F),
            .title_text = D2D1::ColorF(0xF4F4F5, 1.0F),
            .caption_text = D2D1::ColorF(0xA1A1AA, 1.0F),
            .spinner_track = D2D1::ColorF(0x27272A, 1.0F),
            .spinner_arc = D2D1::ColorF(0xE4E4E7, 1.0F),
            .close_icon = D2D1::ColorF(0xA1A1AA, 1.0F),
            .close_hover_bg = D2D1::ColorF(0x27272A, 1.0F),
        };
    }
    return LoadingPalette{
        .page_bg = D2D1::ColorF(0xFFFFFF, 1.0F),
        .header_bg = D2D1::ColorF(0xFAFAFA, 1.0F),
        .divider = D2D1::ColorF(0xE4E4E7, 1.0F),
        .title_text = D2D1::ColorF(0x18181B, 1.0F),
        .caption_text = D2D1::ColorF(0x71717A, 1.0F),
        .spinner_track = D2D1::ColorF(0xE4E4E7, 1.0F),
        .spinner_arc = D2D1::ColorF(0x18181B, 1.0F),
        .close_icon = D2D1::ColorF(0x71717A, 1.0F),
        .close_hover_bg = D2D1::ColorF(0xF4F4F5, 1.0F),
    };
}

[[nodiscard]] DipRect close_button_rect_for(float width_dip) noexcept {
    constexpr float kRightPad = 8.0F;
    const float size = SettingsLoadingSurface::kCloseButtonSizeDip;
    const float top = (SettingsLoadingSurface::kHeaderHeightDip - size) * 0.5F;
    return DipRect{
        .left = std::max(0.0F, width_dip - kRightPad - size),
        .top = top,
        .width = size,
        .height = size,
    };
}

[[nodiscard]] float window_scale(HWND hwnd) noexcept {
    const std::uint32_t dpi = (hwnd != nullptr && IsWindow(hwnd) != FALSE)
                                  ? std::max<std::uint32_t>(96U, GetDpiForWindow(hwnd))
                                  : 96U;
    return static_cast<float>(dpi) / 96.0F;
}

} // namespace

struct SettingsLoadingSurface::Impl {
    SettingsLoadingOptions options_{};
    float spinner_angle_deg_{0.0F};
    bool close_hovered_{false};

    ComPtr<ID2D1Factory> d2d_factory_;
    ComPtr<IDWriteFactory> dwrite_factory_;
    ComPtr<ID2D1DCRenderTarget> render_target_;
    ComPtr<ID2D1SolidColorBrush> solid_brush_;
    ComPtr<ID2D1StrokeStyle> round_stroke_style_;
    ComPtr<IDWriteTextFormat> title_format_;
    ComPtr<IDWriteTextFormat> caption_format_;

    HDC mem_dc_{nullptr};
    HBITMAP dib_bitmap_{nullptr};
    HGDIOBJ old_bitmap_{nullptr};
    int dib_width_px_{0};
    int dib_height_px_{0};
    bool fonts_created_{false};
    bool fonts_chinese_{false};

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;
    ~Impl() {
        release_all();
    }

    void release_dib() noexcept {
        if (mem_dc_ != nullptr) {
            if (old_bitmap_ != nullptr) {
                SelectObject(mem_dc_, old_bitmap_);
                old_bitmap_ = nullptr;
            }
            if (dib_bitmap_ != nullptr) {
                DeleteObject(dib_bitmap_);
                dib_bitmap_ = nullptr;
            }
            DeleteDC(mem_dc_);
            mem_dc_ = nullptr;
        }
        dib_width_px_ = 0;
        dib_height_px_ = 0;
    }

    void release_all() noexcept {
        release_dib();
        title_format_.Reset();
        caption_format_.Reset();
        fonts_created_ = false;
        solid_brush_.Reset();
        round_stroke_style_.Reset();
        render_target_.Reset();
        dwrite_factory_.Reset();
        d2d_factory_.Reset();
    }

    bool ensure_resources(std::uint32_t dpi, bool chinese_locale) {
        if (d2d_factory_.Get() == nullptr) {
            constexpr D2D1_FACTORY_OPTIONS opts{.debugLevel = D2D1_DEBUG_LEVEL_NONE};
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory),
                                         &opts,
                                         reinterpret_cast<void**>(d2d_factory_.GetAddressOf())))) {
                return false;
            }
        }
        if (dwrite_factory_.Get() == nullptr) {
            if (FAILED(DWriteCreateFactory(
                    DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                    reinterpret_cast<IUnknown**>(dwrite_factory_.GetAddressOf())))) {
                return false;
            }
        }
        if (round_stroke_style_.Get() == nullptr) {
            const D2D1_STROKE_STYLE_PROPERTIES props =
                D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                            D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
            static_cast<void>(
                d2d_factory_->CreateStrokeStyle(props, nullptr, 0U, &round_stroke_style_));
        }
        if (render_target_.Get() == nullptr) {
            const auto dpi_f = static_cast<float>(dpi);
            const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpi_f, dpi_f,
                D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
            if (FAILED(d2d_factory_->CreateDCRenderTarget(&props, &render_target_)) ||
                render_target_.Get() == nullptr) {
                return false;
            }
            render_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
            solid_brush_.Reset();
        }
        if (solid_brush_.Get() == nullptr) {
            if (FAILED(render_target_->CreateSolidColorBrush(D2D1::ColorF(1.0F, 1.0F, 1.0F, 1.0F),
                                                             &solid_brush_))) {
                return false;
            }
        }
        if (!fonts_created_ || fonts_chinese_ != chinese_locale) {
            fonts_created_ = true;
            fonts_chinese_ = chinese_locale;
            const wchar_t* family = chinese_locale ? L"Microsoft YaHei UI" : L"Segoe UI";
            const wchar_t* locale = chinese_locale ? L"zh-CN" : L"en-US";
            title_format_.Reset();
            caption_format_.Reset();
            if (SUCCEEDED(dwrite_factory_->CreateTextFormat(
                    family, nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, 12.0F, locale, &title_format_)) &&
                title_format_.Get() != nullptr) {
                static_cast<void>(title_format_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING));
                static_cast<void>(
                    title_format_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
                static_cast<void>(title_format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
            }
            if (SUCCEEDED(dwrite_factory_->CreateTextFormat(
                    family, nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                    DWRITE_FONT_STRETCH_NORMAL, 12.0F, locale, &caption_format_)) &&
                caption_format_.Get() != nullptr) {
                static_cast<void>(caption_format_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
                static_cast<void>(
                    caption_format_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
                static_cast<void>(caption_format_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
            }
        }
        return title_format_.Get() != nullptr && caption_format_.Get() != nullptr;
    }

    bool ensure_dib(SurfaceSizePx size) {
        if (size.width_px <= 0 || size.height_px <= 0) {
            return false;
        }
        if (mem_dc_ != nullptr && dib_bitmap_ != nullptr && dib_width_px_ == size.width_px &&
            dib_height_px_ == size.height_px) {
            return true;
        }
        release_dib();

        const ScopedScreenDc screen_dc(GetDC(nullptr));
        mem_dc_ = CreateCompatibleDC(screen_dc.handle);
        if (mem_dc_ == nullptr) {
            return false;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = size.width_px;
        bmi.bmiHeader.biHeight = -size.height_px;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dib_bitmap_ = CreateDIBSection(mem_dc_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib_bitmap_ == nullptr || bits == nullptr) {
            release_dib();
            return false;
        }
        old_bitmap_ = SelectObject(mem_dc_, dib_bitmap_);
        dib_width_px_ = size.width_px;
        dib_height_px_ = size.height_px;
        return true;
    }

    void draw_app_logo(DipRect rect) const {
        if (render_target_.Get() == nullptr) {
            return;
        }
        const float sx = rect.width / 512.0F;
        const float sy = rect.height / 512.0F;
        D2D1_MATRIX_3X2_F saved{};
        render_target_->GetTransform(&saved);
        render_target_->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy) *
                                     D2D1::Matrix3x2F::Translation(rect.left, rect.top) * saved);

        const D2D1_ROUNDED_RECT badge =
            D2D1::RoundedRect(D2D1::RectF(24.0F, 24.0F, 488.0F, 488.0F), 116.0F, 116.0F);
        solid_brush_->SetColor(D2D1::ColorF(0x18181B, 1.0F));
        render_target_->FillRoundedRectangle(badge, solid_brush_.Get());
        solid_brush_->SetColor(D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.25F));
        render_target_->DrawRoundedRectangle(badge, solid_brush_.Get(), 10.0F);

        solid_brush_->SetColor(D2D1::ColorF(0xFFFFFF, 1.0F));
        render_target_->DrawLine(D2D1::Point2F(188.0F, 136.0F), D2D1::Point2F(188.0F, 336.0F),
                                 solid_brush_.Get(), 34.0F, round_stroke_style_.Get());
        render_target_->DrawLine(D2D1::Point2F(132.0F, 284.0F), D2D1::Point2F(188.0F, 344.0F),
                                 solid_brush_.Get(), 34.0F, round_stroke_style_.Get());
        render_target_->DrawLine(D2D1::Point2F(244.0F, 284.0F), D2D1::Point2F(188.0F, 344.0F),
                                 solid_brush_.Get(), 34.0F, round_stroke_style_.Get());

        solid_brush_->SetColor(D2D1::ColorF(0xA1A1AA, 1.0F));
        render_target_->DrawLine(D2D1::Point2F(324.0F, 376.0F), D2D1::Point2F(324.0F, 176.0F),
                                 solid_brush_.Get(), 34.0F, round_stroke_style_.Get());
        render_target_->DrawLine(D2D1::Point2F(268.0F, 228.0F), D2D1::Point2F(324.0F, 168.0F),
                                 solid_brush_.Get(), 34.0F, round_stroke_style_.Get());
        render_target_->DrawLine(D2D1::Point2F(380.0F, 228.0F), D2D1::Point2F(324.0F, 168.0F),
                                 solid_brush_.Get(), 34.0F, round_stroke_style_.Get());

        render_target_->SetTransform(saved);
    }

    void draw_spinner(float cx, float cy, const LoadingPalette& palette) const {
        constexpr float kRadius = 13.0F;
        constexpr float kStroke = 2.2F;
        solid_brush_->SetColor(palette.spinner_track);
        render_target_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), kRadius, kRadius),
                                    solid_brush_.Get(), kStroke);

        ComPtr<ID2D1PathGeometry> arc_geom;
        if (FAILED(d2d_factory_->CreatePathGeometry(&arc_geom)) || arc_geom.Get() == nullptr) {
            return;
        }
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(arc_geom->Open(&sink)) || sink.Get() == nullptr) {
            return;
        }

        const float start_rad = (spinner_angle_deg_ - 90.0F) * (std::numbers::pi_v<float> / 180.0F);
        constexpr float kSweepDeg = 105.0F;
        const float end_rad =
            (spinner_angle_deg_ + kSweepDeg - 90.0F) * (std::numbers::pi_v<float> / 180.0F);
        const D2D1_POINT_2F start_pt = D2D1::Point2F(cx + (std::cos(start_rad) * kRadius),
                                                     cy + (std::sin(start_rad) * kRadius));
        const D2D1_POINT_2F end_pt =
            D2D1::Point2F(cx + (std::cos(end_rad) * kRadius), cy + (std::sin(end_rad) * kRadius));

        sink->BeginFigure(start_pt, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc(D2D1::ArcSegment(end_pt, D2D1::SizeF(kRadius, kRadius), 0.0F,
                                      D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (SUCCEEDED(sink->Close())) {
            solid_brush_->SetColor(palette.spinner_arc);
            render_target_->DrawGeometry(arc_geom.Get(), solid_brush_.Get(), kStroke,
                                         round_stroke_style_.Get());
        }
    }

    bool render(HWND hwnd) {
        if (hwnd == nullptr || IsWindow(hwnd) == FALSE) {
            return false;
        }
        const ScopedPaint paint_guard(hwnd);
        if (paint_guard.dc == nullptr) {
            return false;
        }
        RECT client_rc{};
        if (GetClientRect(hwnd, &client_rc) == FALSE) {
            return false;
        }
        const SurfaceSizePx size{
            .width_px = client_rc.right - client_rc.left,
            .height_px = client_rc.bottom - client_rc.top,
        };
        if (size.width_px <= 0 || size.height_px <= 0) {
            return false;
        }
        const std::uint32_t dpi = std::max<std::uint32_t>(96U, GetDpiForWindow(hwnd));
        if (!ensure_resources(dpi, options_.chinese_locale) || !ensure_dib(size)) {
            return false;
        }
        render_target_->SetDpi(static_cast<float>(dpi), static_cast<float>(dpi));
        const RECT bind_rc{.left = 0, .top = 0, .right = size.width_px, .bottom = size.height_px};
        if (FAILED(render_target_->BindDC(mem_dc_, &bind_rc))) {
            return false;
        }

        const float scale = static_cast<float>(dpi) / 96.0F;
        const float width_dip = static_cast<float>(size.width_px) / scale;
        const float height_dip = static_cast<float>(size.height_px) / scale;
        const LoadingPalette palette = loading_palette_for(options_.dark_mode);

        render_target_->BeginDraw();
        render_target_->SetTransform(D2D1::Matrix3x2F::Identity());
        render_target_->Clear(palette.page_bg);

        // Header bar matching SettingsCenter (36 DIP)
        solid_brush_->SetColor(palette.header_bg);
        render_target_->FillRectangle(D2D1::RectF(0.0F, 0.0F, width_dip, kHeaderHeightDip),
                                      solid_brush_.Get());
        solid_brush_->SetColor(palette.divider);
        render_target_->DrawLine(D2D1::Point2F(0.0F, kHeaderHeightDip - 0.5F),
                                 D2D1::Point2F(width_dip, kHeaderHeightDip - 0.5F),
                                 solid_brush_.Get(), 1.0F);

        draw_app_logo(DipRect{.left = 12.0F,
                              .top = (kHeaderHeightDip - 16.0F) * 0.5F,
                              .width = 16.0F,
                              .height = 16.0F});

        const std::wstring title = options_.chinese_locale ? L"设置" : L"Settings";
        solid_brush_->SetColor(palette.title_text);
        render_target_->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()),
                                  title_format_.Get(),
                                  D2D1::RectF(36.0F, 0.0F, width_dip - 40.0F, kHeaderHeightDip),
                                  solid_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);

        const DipRect close_rc = close_button_rect_for(width_dip);
        if (close_hovered_) {
            solid_brush_->SetColor(palette.close_hover_bg);
            render_target_->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(close_rc.left, close_rc.top, close_rc.right(), close_rc.bottom()),
                    6.0F, 6.0F),
                solid_brush_.Get());
        }
        const float close_cx = close_rc.left + (close_rc.width * 0.5F);
        const float close_cy = close_rc.top + (close_rc.height * 0.5F);
        constexpr float kCrossHalf = 4.2F;
        solid_brush_->SetColor(palette.close_icon);
        render_target_->DrawLine(D2D1::Point2F(close_cx - kCrossHalf, close_cy - kCrossHalf),
                                 D2D1::Point2F(close_cx + kCrossHalf, close_cy + kCrossHalf),
                                 solid_brush_.Get(), 1.35F, round_stroke_style_.Get());
        render_target_->DrawLine(D2D1::Point2F(close_cx + kCrossHalf, close_cy - kCrossHalf),
                                 D2D1::Point2F(close_cx - kCrossHalf, close_cy + kCrossHalf),
                                 solid_brush_.Get(), 1.35F, round_stroke_style_.Get());

        // Centered spinner + caption in body area
        const float body_cy = kHeaderHeightDip + ((height_dip - kHeaderHeightDip) * 0.46F);
        const float body_cx = width_dip * 0.5F;
        std::wstring caption;
        if (options_.load_failed) {
            caption = options_.chinese_locale ? L"设置加载失败，请关闭后重新打开"
                                              : L"Settings failed to load. Close and reopen.";
        } else {
            draw_spinner(body_cx, body_cy - 10.0F, palette);
            caption = options_.chinese_locale ? L"正在加载设置..." : L"Loading settings...";
        }

        solid_brush_->SetColor(palette.caption_text);
        render_target_->DrawTextW(
            caption.c_str(), static_cast<UINT32>(caption.size()), caption_format_.Get(),
            D2D1::RectF(16.0F, body_cy + 14.0F, width_dip - 16.0F, body_cy + 36.0F),
            solid_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);

        const HRESULT end_hr = render_target_->EndDraw();
        if (end_hr == D2DERR_RECREATE_TARGET) {
            render_target_.Reset();
            solid_brush_.Reset();
            return false;
        }
        if (FAILED(end_hr)) {
            return false;
        }
        return BitBlt(paint_guard.dc, 0, 0, size.width_px, size.height_px, mem_dc_, 0, 0,
                      SRCCOPY) != FALSE;
    }
};

SettingsLoadingSurface::SettingsLoadingSurface() : impl_(std::make_unique<Impl>()) {}

SettingsLoadingSurface::~SettingsLoadingSurface() = default;

void SettingsLoadingSurface::set_options(SettingsLoadingOptions options) noexcept {
    impl_->options_ = options;
}

void SettingsLoadingSurface::advance(std::chrono::milliseconds elapsed) noexcept {
    if (impl_->options_.reduced_motion || elapsed.count() <= 0) {
        return;
    }
    impl_->spinner_angle_deg_ = std::fmod(
        impl_->spinner_angle_deg_ + (static_cast<float>(elapsed.count()) * kSpinnerDegPerMs),
        360.0F);
}

bool SettingsLoadingSurface::on_pointer_move_px(HWND hwnd, ClientPointPx point) noexcept {
    const bool next_hover = hit_test_close_button_px(hwnd, point);
    if (next_hover != impl_->close_hovered_) {
        impl_->close_hovered_ = next_hover;
        return true;
    }
    return false;
}

void SettingsLoadingSurface::on_pointer_leave() noexcept {
    impl_->close_hovered_ = false;
}

bool SettingsLoadingSurface::hit_test_close_button_px(HWND hwnd, ClientPointPx point) noexcept {
    if (hwnd == nullptr || IsWindow(hwnd) == FALSE) {
        return false;
    }
    RECT rc{};
    if (GetClientRect(hwnd, &rc) == FALSE) {
        return false;
    }
    const float scale = window_scale(hwnd);
    const float width_dip = static_cast<float>(rc.right - rc.left) / scale;
    const DipPoint dip_pt{
        .x = static_cast<float>(point.x_px) / scale,
        .y = static_cast<float>(point.y_px) / scale,
    };
    return close_button_rect_for(width_dip).contains(dip_pt);
}

bool SettingsLoadingSurface::hit_test_header_px(HWND hwnd, ClientPointPx point) noexcept {
    if (hwnd == nullptr || IsWindow(hwnd) == FALSE) {
        return false;
    }
    const float scale = window_scale(hwnd);
    const float y_dip = static_cast<float>(point.y_px) / scale;
    return y_dip >= 0.0F && y_dip <= kHeaderHeightDip && !hit_test_close_button_px(hwnd, point);
}

float SettingsLoadingSurface::spinner_angle_deg() const noexcept {
    return impl_->spinner_angle_deg_;
}

bool SettingsLoadingSurface::paint(HWND hwnd) noexcept {
    try {
        return impl_->render(hwnd);
    } catch (...) {
        return false;
    }
}

void SettingsLoadingSurface::release_resources() noexcept {
    impl_->release_all();
    impl_->close_hovered_ = false;
}

} // namespace nfm::host::surface
