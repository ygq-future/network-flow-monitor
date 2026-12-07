#include "network_flow_monitor/host/surface/native_monitor_surface.h"

#include "network_flow_monitor/host/surface/native_icon_cache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <d2d1.h>
#include <dwrite_3.h>
#include <numbers>
#include <string>
#include <unordered_map>
#include <wrl/client.h>

namespace nfm::host::surface {
namespace {

using Microsoft::WRL::ComPtr;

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

[[nodiscard]] D2D1_COLOR_F to_d2d_color(RgbaColor color, float alpha_scale = 1.0F) noexcept {
    return D2D1::ColorF(color.r, color.g, color.b, std::clamp(color.a * alpha_scale, 0.0F, 1.0F));
}

[[nodiscard]] D2D1_RECT_F to_d2d_rect(DipRect rect) noexcept {
    return D2D1::RectF(rect.left, rect.top, rect.right(), rect.bottom());
}

[[nodiscard]] D2D1_ROUNDED_RECT to_rounded_rect(DipRect rect, float radius) noexcept {
    const float clamped = std::max(0.0F, std::min({radius, rect.width * 0.5F, rect.height * 0.5F}));
    return D2D1::RoundedRect(to_d2d_rect(rect), clamped, clamped);
}

struct ThemePalette {
    D2D1_COLOR_F panel_bg;
    D2D1_COLOR_F panel_border;
    D2D1_COLOR_F divider;
    D2D1_COLOR_F title_text;
    D2D1_COLOR_F primary_text;
    D2D1_COLOR_F secondary_text;
    D2D1_COLOR_F muted_text;
    D2D1_COLOR_F row_hover_bg;
    D2D1_COLOR_F button_hover_bg;
    D2D1_COLOR_F button_pressed_bg;
    D2D1_COLOR_F button_icon;
    D2D1_COLOR_F primary_button_bg;
    D2D1_COLOR_F primary_button_hover_bg;
    D2D1_COLOR_F primary_button_fg;
    D2D1_COLOR_F fallback_badge_bg;
    D2D1_COLOR_F fallback_badge_border;
    D2D1_COLOR_F fallback_badge_text;
    D2D1_COLOR_F capsule_bg;
    D2D1_COLOR_F capsule_border;
    D2D1_COLOR_F capsule_warning_bg;
    D2D1_COLOR_F capsule_warning_border;
};

[[nodiscard]] ThemePalette palette_for(bool dark_mode) noexcept {
    if (dark_mode) {
        return ThemePalette{
            .panel_bg = D2D1::ColorF(0x09090B, 1.0F),
            .panel_border = D2D1::ColorF(0x27272A, 1.0F),
            .divider = D2D1::ColorF(0x27272A, 1.0F),
            .title_text = D2D1::ColorF(0xF4F4F5, 1.0F),
            .primary_text = D2D1::ColorF(0xF4F4F5, 1.0F),
            .secondary_text = D2D1::ColorF(0xE4E4E7, 1.0F),
            .muted_text = D2D1::ColorF(0xA1A1AA, 1.0F),
            .row_hover_bg = D2D1::ColorF(0x18181B, 1.0F),
            .button_hover_bg = D2D1::ColorF(0x27272A, 1.0F),
            .button_pressed_bg = D2D1::ColorF(0x3F3F46, 1.0F),
            .button_icon = D2D1::ColorF(0xA1A1AA, 1.0F),
            .primary_button_bg = D2D1::ColorF(0xF4F4F5, 1.0F),
            .primary_button_hover_bg = D2D1::ColorF(0xE4E4E7, 1.0F),
            .primary_button_fg = D2D1::ColorF(0x09090B, 1.0F),
            .fallback_badge_bg = D2D1::ColorF(0x27272A, 1.0F),
            .fallback_badge_border = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.10F),
            .fallback_badge_text = D2D1::ColorF(0xE4E4E7, 1.0F),
            .capsule_bg = D2D1::ColorF(0x09090B, 1.0F),
            .capsule_border = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.18F),
            .capsule_warning_bg = D2D1::ColorF(0xF59E0B, 1.0F),
            .capsule_warning_border = D2D1::ColorF(0xFDE68A, 0.55F),
        };
    }
    return ThemePalette{
        .panel_bg = D2D1::ColorF(0xFFFFFF, 1.0F),
        .panel_border = D2D1::ColorF(0xE4E4E7, 1.0F),
        .divider = D2D1::ColorF(0xE4E4E7, 1.0F),
        .title_text = D2D1::ColorF(0x18181B, 1.0F),
        .primary_text = D2D1::ColorF(0x18181B, 1.0F),
        .secondary_text = D2D1::ColorF(0x27272A, 1.0F),
        .muted_text = D2D1::ColorF(0x71717A, 1.0F),
        .row_hover_bg = D2D1::ColorF(0xF4F4F5, 1.0F),
        .button_hover_bg = D2D1::ColorF(0xF4F4F5, 1.0F),
        .button_pressed_bg = D2D1::ColorF(0xE4E4E7, 1.0F),
        .button_icon = D2D1::ColorF(0x52525B, 1.0F),
        .primary_button_bg = D2D1::ColorF(0x18181B, 1.0F),
        .primary_button_hover_bg = D2D1::ColorF(0x27272A, 1.0F),
        .primary_button_fg = D2D1::ColorF(0xFFFFFF, 1.0F),
        .fallback_badge_bg = D2D1::ColorF(0xF4F4F5, 1.0F),
        .fallback_badge_border = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.08F),
        .fallback_badge_text = D2D1::ColorF(0x3F3F46, 1.0F),
        .capsule_bg = D2D1::ColorF(0xFFFFFF, 1.0F),
        .capsule_border = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.16F),
        .capsule_warning_bg = D2D1::ColorF(0xF59E0B, 1.0F),
        .capsule_warning_border = D2D1::ColorF(0xB45309, 0.55F),
    };
}

} // namespace

struct NativeMonitorSurface::Impl {
    HWND hwnd_{nullptr};
    MonitorSurfaceModel model_;
    NativeIconCache icon_cache_;

    ComPtr<ID2D1Factory> d2d_factory_;
    ComPtr<IDWriteFactory> dwrite_factory_;
    ComPtr<IDWriteFactory6> dwrite_factory6_;
    ComPtr<IDWriteFontFallback> ui_font_fallback_;
    ComPtr<IDWriteRenderingParams> text_rendering_params_;
    ComPtr<ID2D1DCRenderTarget> render_target_;
    ComPtr<ID2D1SolidColorBrush> solid_brush_;
    ComPtr<ID2D1StrokeStyle> round_stroke_style_;

    ComPtr<IDWriteTextFormat> title_format_;
    ComPtr<IDWriteTextFormat> app_name_format_;
    ComPtr<IDWriteTextFormat> status_format_;
    ComPtr<IDWriteTextFormat> initial_format_;
    ComPtr<IDWriteTextFormat> mono_bold_format_;
    ComPtr<IDWriteTextFormat> mono_medium_format_;
    ComPtr<IDWriteTextFormat> mono_regular_format_;
    ComPtr<IDWriteTypography> tabular_typography_;

    std::unordered_map<std::string, ComPtr<ID2D1Bitmap>> d2d_icon_bitmaps_;

    HDC mem_dc_{nullptr};
    HBITMAP dib_bitmap_{nullptr};
    HGDIOBJ old_bitmap_{nullptr};
    void* dib_bits_{nullptr};
    int surface_width_px_{0};
    int surface_height_px_{0};
    std::uint32_t dpi_{96};
    bool has_segoe_variable_text_{false};
    bool has_noto_sans_sc_{false};
    bool fonts_for_chinese_{false};
    bool fonts_created_{false};
    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;
    ~Impl() {
        release_dib();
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
        dib_bits_ = nullptr;
        surface_width_px_ = 0;
        surface_height_px_ = 0;
    }

    bool ensure_factories() {
        if (d2d_factory_.Get() == nullptr) {
            constexpr D2D1_FACTORY_OPTIONS factory_opts{.debugLevel = D2D1_DEBUG_LEVEL_NONE};
            if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory),
                                         &factory_opts,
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
            static_cast<void>(dwrite_factory_.As(&dwrite_factory6_));
            ComPtr<IDWriteFontCollection> sys_fonts;
            if (SUCCEEDED(dwrite_factory_->GetSystemFontCollection(&sys_fonts)) &&
                sys_fonts.Get() != nullptr) {
                UINT32 family_index = 0U;
                BOOL family_exists = FALSE;
                if (SUCCEEDED(sys_fonts->FindFamilyName(L"Segoe UI Variable Text", &family_index,
                                                        &family_exists))) {
                    has_segoe_variable_text_ = (family_exists != FALSE);
                }
                family_index = 0U;
                family_exists = FALSE;
                if (SUCCEEDED(sys_fonts->FindFamilyName(L"Noto Sans SC", &family_index,
                                                        &family_exists))) {
                    has_noto_sans_sc_ = (family_exists != FALSE);
                }
            }
            if (dwrite_factory6_.Get() != nullptr && has_noto_sans_sc_) {
                ComPtr<IDWriteFontFallbackBuilder> fb_builder;
                ComPtr<IDWriteFontFallback> sys_fallback;
                if (SUCCEEDED(dwrite_factory6_->CreateFontFallbackBuilder(&fb_builder)) &&
                    fb_builder.Get() != nullptr &&
                    SUCCEEDED(dwrite_factory6_->GetSystemFontFallback(&sys_fallback)) &&
                    sys_fallback.Get() != nullptr) {
                    constexpr std::array<DWRITE_UNICODE_RANGE, 6> kCjkRanges = {{
                        {.first = 0x2E80U, .last = 0x2EFFU},
                        {.first = 0x3000U, .last = 0x303FU},
                        {.first = 0x3400U, .last = 0x4DBFU},
                        {.first = 0x4E00U, .last = 0x9FFFU},
                        {.first = 0xF900U, .last = 0xFAFFU},
                        {.first = 0xFF00U, .last = 0xFFEFU},
                    }};
                    std::array<const wchar_t*, 1> cjk_families = {L"Noto Sans SC"};
                    if (SUCCEEDED(fb_builder->AddMapping(
                            kCjkRanges.data(), static_cast<UINT32>(kCjkRanges.size()),
                            cjk_families.data(), static_cast<UINT32>(cjk_families.size()))) &&
                        SUCCEEDED(fb_builder->AddMappings(sys_fallback.Get()))) {
                        static_cast<void>(fb_builder->CreateFontFallback(&ui_font_fallback_));
                    }
                }
            }
        }
        if (round_stroke_style_.Get() == nullptr && d2d_factory_.Get() != nullptr) {
            const D2D1_STROKE_STYLE_PROPERTIES props =
                D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                            D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
            static_cast<void>(
                d2d_factory_->CreateStrokeStyle(props, nullptr, 0U, &round_stroke_style_));
        }
        if (tabular_typography_.Get() == nullptr && dwrite_factory_.Get() != nullptr) {
            if (SUCCEEDED(dwrite_factory_->CreateTypography(&tabular_typography_)) &&
                tabular_typography_.Get() != nullptr) {
                const DWRITE_FONT_FEATURE feature{
                    .nameTag = DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES,
                    .parameter = 1U,
                };
                static_cast<void>(tabular_typography_->AddFontFeature(feature));
            }
        }
        return true;
    }

    void ensure_rendering_params() {
        if (dwrite_factory_.Get() == nullptr || text_rendering_params_.Get() != nullptr) {
            return;
        }
        // Use 2D symmetric grayscale antialiasing with slight stem darkening so curved Latin
        // and CJK strokes stay smooth, rounded, and balanced in both dark and light themes.
        if (SUCCEEDED(dwrite_factory_->CreateCustomRenderingParams(
                1.5F, 0.95F, 0.0F, DWRITE_PIXEL_GEOMETRY_FLAT,
                DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, &text_rendering_params_)) &&
            text_rendering_params_.Get() != nullptr) {
            return;
        }
        static_cast<void>(dwrite_factory_->CreateRenderingParams(&text_rendering_params_));
    }

    bool ensure_render_target() {
        if (!ensure_factories()) {
            return false;
        }
        if (render_target_.Get() == nullptr) {
            const auto dpi_f = static_cast<float>(dpi_);
            const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi_f,
                dpi_f, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT);
            if (FAILED(d2d_factory_->CreateDCRenderTarget(&props, &render_target_)) ||
                render_target_.Get() == nullptr) {
                return false;
            }
            render_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            solid_brush_.Reset();
            d2d_icon_bitmaps_.clear();
        }
        if (solid_brush_.Get() == nullptr && render_target_.Get() != nullptr) {
            if (FAILED(render_target_->CreateSolidColorBrush(D2D1::ColorF(1.0F, 1.0F, 1.0F, 1.0F),
                                                             &solid_brush_))) {
                return false;
            }
        }
        return true;
    }

    bool ensure_text_formats(bool chinese_locale) {
        if (!ensure_factories()) {
            return false;
        }
        if (fonts_created_ && fonts_for_chinese_ == chinese_locale) {
            return true;
        }
        fonts_for_chinese_ = chinese_locale;
        fonts_created_ = true;

        const wchar_t* ui_font = chinese_locale ? L"Microsoft YaHei UI" : L"Segoe UI";
        const wchar_t* locale = chinese_locale ? L"zh-CN" : L"en-US";
        const wchar_t* mono_font = L"Cascadia Mono";

        auto make_format = [this](const wchar_t* family, DWRITE_FONT_WEIGHT weight,
                                  float variable_weight, float size_dip, const wchar_t* loc,
                                  DWRITE_TEXT_ALIGNMENT align, bool ellipsis,
                                  bool prefer_variable_ui, ComPtr<IDWriteTextFormat>& out) {
            out.Reset();
            if (prefer_variable_ui && dwrite_factory6_.Get() != nullptr &&
                has_segoe_variable_text_) {
                const std::array<DWRITE_FONT_AXIS_VALUE, 2> axes = {{
                    {.axisTag = DWRITE_FONT_AXIS_TAG_WEIGHT, .value = variable_weight},
                    {.axisTag = DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, .value = size_dip},
                }};
                ComPtr<IDWriteTextFormat3> var_format;
                if (SUCCEEDED(dwrite_factory6_->CreateTextFormat(
                        L"Segoe UI Variable Text", nullptr, axes.data(),
                        static_cast<UINT32>(axes.size()), size_dip, loc, &var_format)) &&
                    var_format.Get() != nullptr) {
                    if (ui_font_fallback_.Get() != nullptr) {
                        static_cast<void>(var_format->SetFontFallback(ui_font_fallback_.Get()));
                    }
                    static_cast<void>(var_format.As(&out));
                }
            }
            if (out.Get() == nullptr) {
                if (FAILED(dwrite_factory_->CreateTextFormat(
                        family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                        DWRITE_FONT_STRETCH_NORMAL, size_dip, loc, &out)) ||
                    out.Get() == nullptr) {
                    return;
                }
            }
            static_cast<void>(out->SetTextAlignment(align));
            static_cast<void>(out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
            static_cast<void>(out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
            if (ellipsis) {
                ComPtr<IDWriteInlineObject> ellipsis_sign;
                if (SUCCEEDED(
                        dwrite_factory_->CreateEllipsisTrimmingSign(out.Get(), &ellipsis_sign))) {
                    const DWRITE_TRIMMING trimming{
                        .granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER,
                        .delimiter = 0U,
                        .delimiterCount = 0U,
                    };
                    static_cast<void>(out->SetTrimming(&trimming, ellipsis_sign.Get()));
                }
            }
        };

        const float app_name_variable_weight = has_noto_sans_sc_ ? 560.0F : 550.0F;
        make_format(ui_font, DWRITE_FONT_WEIGHT_SEMI_BOLD, 620.0F, 12.5F, locale,
                    DWRITE_TEXT_ALIGNMENT_LEADING, true, true, title_format_);
        make_format(ui_font, DWRITE_FONT_WEIGHT_MEDIUM, app_name_variable_weight, 12.0F, locale,
                    DWRITE_TEXT_ALIGNMENT_LEADING, true, true, app_name_format_);
        make_format(ui_font, DWRITE_FONT_WEIGHT_MEDIUM, 540.0F, 11.5F, locale,
                    DWRITE_TEXT_ALIGNMENT_CENTER, true, true, status_format_);
        make_format(ui_font, DWRITE_FONT_WEIGHT_BOLD, 700.0F, 9.5F, locale,
                    DWRITE_TEXT_ALIGNMENT_CENTER, false, true, initial_format_);

        make_format(mono_font, DWRITE_FONT_WEIGHT_SEMI_BOLD, 600.0F, 11.0F, L"en-US",
                    DWRITE_TEXT_ALIGNMENT_TRAILING, false, false, mono_bold_format_);
        make_format(mono_font, DWRITE_FONT_WEIGHT_MEDIUM, 500.0F, 11.0F, L"en-US",
                    DWRITE_TEXT_ALIGNMENT_TRAILING, false, false, mono_medium_format_);
        make_format(mono_font, DWRITE_FONT_WEIGHT_NORMAL, 400.0F, 11.0F, L"en-US",
                    DWRITE_TEXT_ALIGNMENT_TRAILING, false, false, mono_regular_format_);
        return title_format_.Get() != nullptr && app_name_format_.Get() != nullptr &&
               mono_bold_format_.Get() != nullptr;
    }

    bool ensure_dib(SurfaceSizePx size) {
        if (size.width_px <= 0 || size.height_px <= 0) {
            return false;
        }
        if (mem_dc_ != nullptr && dib_bitmap_ != nullptr && surface_width_px_ == size.width_px &&
            surface_height_px_ == size.height_px) {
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

        dib_bitmap_ = CreateDIBSection(mem_dc_, &bmi, DIB_RGB_COLORS, &dib_bits_, nullptr, 0);
        if (dib_bitmap_ == nullptr || dib_bits_ == nullptr) {
            release_dib();
            return false;
        }
        old_bitmap_ = SelectObject(mem_dc_, dib_bitmap_);
        surface_width_px_ = size.width_px;
        surface_height_px_ = size.height_px;
        return true;
    }

    ID2D1Bitmap* resolve_d2d_icon(std::string_view executable_path) {
        if (executable_path.empty() || render_target_.Get() == nullptr) {
            return nullptr;
        }
        std::string key = NativeIconCache::normalize_key(executable_path);
        auto it = d2d_icon_bitmaps_.find(key);
        if (it != d2d_icon_bitmaps_.end()) {
            return it->second.Get();
        }
        if (d2d_icon_bitmaps_.size() >= NativeIconCache::kMaxEntries) {
            d2d_icon_bitmaps_.clear();
        }
        const PremultipliedIconBitmap* pixels = icon_cache_.get_or_extract(executable_path);
        if (pixels == nullptr || !pixels->valid()) {
            d2d_icon_bitmaps_.emplace(std::move(key), ComPtr<ID2D1Bitmap>{});
            return nullptr;
        }
        const D2D1_BITMAP_PROPERTIES bmp_props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ComPtr<ID2D1Bitmap> bmp;
        const HRESULT hr = render_target_->CreateBitmap(D2D1::SizeU(pixels->width, pixels->height),
                                                        pixels->bgra_pixels.data(),
                                                        pixels->width * 4U, &bmp_props, &bmp);
        if (FAILED(hr) || bmp.Get() == nullptr) {
            return nullptr;
        }
        auto [inserted, _] = d2d_icon_bitmaps_.emplace(std::move(key), bmp);
        return inserted->second.Get();
    }

    void draw_text_line(const std::wstring& text, IDWriteTextFormat* format, DipRect rect,
                        D2D1_COLOR_F color, bool use_tabular) const {
        if (text.empty() || format == nullptr || render_target_.Get() == nullptr ||
            solid_brush_.Get() == nullptr || rect.width <= 0.5F || rect.height <= 0.5F) {
            return;
        }
        solid_brush_->SetColor(color);
        if (use_tabular && dwrite_factory_.Get() != nullptr &&
            tabular_typography_.Get() != nullptr) {
            ComPtr<IDWriteTextLayout> layout;
            if (SUCCEEDED(dwrite_factory_->CreateTextLayout(
                    text.c_str(), static_cast<UINT32>(text.size()), format, rect.width, rect.height,
                    &layout)) &&
                layout.Get() != nullptr) {
                const DWRITE_TEXT_RANGE range{
                    .startPosition = 0U,
                    .length = static_cast<UINT32>(text.size()),
                };
                static_cast<void>(layout->SetTypography(tabular_typography_.Get(), range));
                render_target_->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(),
                                               solid_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                return;
            }
        }
        render_target_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), format,
                                  to_d2d_rect(rect), solid_brush_.Get(),
                                  D2D1_DRAW_TEXT_OPTIONS_CLIP);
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

        auto create_grad = [this](D2D1_POINT_2F start, D2D1_POINT_2F end, D2D1_COLOR_F c0,
                                  D2D1_COLOR_F c1) -> ComPtr<ID2D1LinearGradientBrush> {
            const std::array<D2D1_GRADIENT_STOP, 2> stops = {
                D2D1::GradientStop(0.0F, c0),
                D2D1::GradientStop(1.0F, c1),
            };
            ComPtr<ID2D1GradientStopCollection> coll;
            if (FAILED(render_target_->CreateGradientStopCollection(stops.data(), 2U, &coll))) {
                return {};
            }
            ComPtr<ID2D1LinearGradientBrush> brush;
            static_cast<void>(render_target_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(start, end), coll.Get(), &brush));
            return brush;
        };

        const D2D1_ROUNDED_RECT badge =
            D2D1::RoundedRect(D2D1::RectF(24.0F, 24.0F, 488.0F, 488.0F), 116.0F, 116.0F);
        if (auto bg = create_grad(D2D1::Point2F(64.0F, 32.0F), D2D1::Point2F(448.0F, 480.0F),
                                  D2D1::ColorF(0x27272A, 1.0F), D2D1::ColorF(0x09090B, 1.0F))) {
            render_target_->FillRoundedRectangle(badge, bg.Get());
        }
        if (auto rim = create_grad(D2D1::Point2F(64.0F, 32.0F), D2D1::Point2F(448.0F, 480.0F),
                                   D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.40F),
                                   D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.08F))) {
            render_target_->DrawRoundedRectangle(badge, rim.Get(), 8.0F);
        }

        if (auto down_b = create_grad(D2D1::Point2F(184.0F, 120.0F), D2D1::Point2F(184.0F, 360.0F),
                                      D2D1::ColorF(0xFFFFFF, 1.0F), D2D1::ColorF(0xD4D4D8, 1.0F))) {
            render_target_->DrawLine(D2D1::Point2F(188.0F, 136.0F), D2D1::Point2F(188.0F, 336.0F),
                                     down_b.Get(), 34.0F, round_stroke_style_.Get());
            render_target_->DrawLine(D2D1::Point2F(132.0F, 284.0F), D2D1::Point2F(188.0F, 344.0F),
                                     down_b.Get(), 34.0F, round_stroke_style_.Get());
            render_target_->DrawLine(D2D1::Point2F(244.0F, 284.0F), D2D1::Point2F(188.0F, 344.0F),
                                     down_b.Get(), 34.0F, round_stroke_style_.Get());
        }

        if (auto up_b = create_grad(D2D1::Point2F(328.0F, 392.0F), D2D1::Point2F(328.0F, 152.0F),
                                    D2D1::ColorF(0xA1A1AA, 1.0F), D2D1::ColorF(0x71717A, 1.0F))) {
            render_target_->DrawLine(D2D1::Point2F(324.0F, 376.0F), D2D1::Point2F(324.0F, 176.0F),
                                     up_b.Get(), 34.0F, round_stroke_style_.Get());
            render_target_->DrawLine(D2D1::Point2F(268.0F, 228.0F), D2D1::Point2F(324.0F, 168.0F),
                                     up_b.Get(), 34.0F, round_stroke_style_.Get());
            render_target_->DrawLine(D2D1::Point2F(380.0F, 228.0F), D2D1::Point2F(324.0F, 168.0F),
                                     up_b.Get(), 34.0F, round_stroke_style_.Get());
        }

        render_target_->SetTransform(saved);
    }

    void draw_pin_icon(DipRect rect, bool pinned, D2D1_COLOR_F color) const {
        if (render_target_.Get() == nullptr || solid_brush_.Get() == nullptr) {
            return;
        }
        solid_brush_->SetColor(color);
        const float cx = rect.left + (rect.width * 0.5F);
        const float cy = rect.top + (rect.height * 0.5F);
        const float scale = std::min(rect.width, rect.height) / 14.0F;
        auto pt = [&](float x, float y) {
            return D2D1::Point2F(cx + ((x - 7.0F) * scale), cy + ((y - 7.0F) * scale));
        };
        const float stroke = 1.35F * scale;

        render_target_->DrawLine(pt(4.5F, 2.5F), pt(9.5F, 2.5F), solid_brush_.Get(), stroke,
                                 round_stroke_style_.Get());
        render_target_->DrawLine(pt(5.2F, 2.5F), pt(4.6F, 6.8F), solid_brush_.Get(), stroke,
                                 round_stroke_style_.Get());
        render_target_->DrawLine(pt(8.8F, 2.5F), pt(9.4F, 6.8F), solid_brush_.Get(), stroke,
                                 round_stroke_style_.Get());
        render_target_->DrawLine(pt(3.2F, 7.6F), pt(10.8F, 7.6F), solid_brush_.Get(), stroke,
                                 round_stroke_style_.Get());
        render_target_->DrawLine(pt(7.0F, 7.6F), pt(7.0F, 11.8F), solid_brush_.Get(), stroke,
                                 round_stroke_style_.Get());
        if (pinned) {
            render_target_->DrawLine(pt(2.4F, 2.4F), pt(11.6F, 11.6F), solid_brush_.Get(), stroke,
                                     round_stroke_style_.Get());
        }
    }

    void draw_settings_icon(DipRect rect, D2D1_COLOR_F color) const {
        if (render_target_.Get() == nullptr || solid_brush_.Get() == nullptr) {
            return;
        }
        solid_brush_->SetColor(color);
        const float cx = rect.left + (rect.width * 0.5F);
        const float cy = rect.top + (rect.height * 0.5F);
        const float scale = std::min(rect.width, rect.height) / 14.0F;
        const float stroke = 1.3F * scale;

        render_target_->DrawEllipse(
            D2D1::Ellipse(D2D1::Point2F(cx, cy), 2.1F * scale, 2.1F * scale), solid_brush_.Get(),
            stroke);
        render_target_->DrawEllipse(
            D2D1::Ellipse(D2D1::Point2F(cx, cy), 4.3F * scale, 4.3F * scale), solid_brush_.Get(),
            stroke);
        constexpr int kTeeth = 8;
        for (int i = 0; i < kTeeth; ++i) {
            const float angle = (static_cast<float>(i) * 2.0F * std::numbers::pi_v<float>) /
                                static_cast<float>(kTeeth);
            const float cs = std::cos(angle);
            const float sn = std::sin(angle);
            render_target_->DrawLine(
                D2D1::Point2F(cx + (cs * 4.5F * scale), cy + (sn * 4.5F * scale)),
                D2D1::Point2F(cx + (cs * 5.7F * scale), cy + (sn * 5.7F * scale)),
                solid_brush_.Get(), stroke, round_stroke_style_.Get());
        }
    }

    void draw_capsule(const CapsuleFrame& cap, const ThemePalette& palette,
                      bool panel_active) const {
        if (!cap.visible || render_target_.Get() == nullptr || solid_brush_.Get() == nullptr) {
            return;
        }

        if (!panel_active) {
            solid_brush_->SetColor(D2D1::ColorF(0.0F, 0.0F, 0.0F, 1.0F / 255.0F));
            render_target_->FillRectangle(to_d2d_rect(cap.hit_rect), solid_brush_.Get());
        }

        const float origin_x = cap.right_dock ? cap.visual_rect.right() : cap.visual_rect.left;
        const D2D1_POINT_2F origin = D2D1::Point2F(origin_x, cap.visual_rect.top);

        D2D1_MATRIX_3X2_F saved{};
        render_target_->GetTransform(&saved);
        render_target_->SetTransform(D2D1::Matrix3x2F::Scale(cap.scale_x, cap.scale_y, origin) *
                                     D2D1::Matrix3x2F::Translation(cap.translate_x_dip, 0.0F) *
                                     saved);

        ComPtr<ID2D1Layer> opacity_layer;
        const bool use_opacity_layer = (cap.opacity < 0.995F);
        if (use_opacity_layer && SUCCEEDED(render_target_->CreateLayer(&opacity_layer)) &&
            opacity_layer.Get() != nullptr) {
            render_target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr,
                                                            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                            D2D1::IdentityMatrix(), cap.opacity),
                                      opacity_layer.Get());
        }

        const D2D1_ROUNDED_RECT outer = to_rounded_rect(cap.visual_rect, cap.rounding_dip);
        solid_brush_->SetColor(cap.warning ? palette.capsule_warning_bg : palette.capsule_bg);
        render_target_->FillRoundedRectangle(outer, solid_brush_.Get());

        if (cap.connected && !cap.warning) {
            ComPtr<ID2D1RoundedRectangleGeometry> clip_geom;
            ComPtr<ID2D1Layer> clip_layer;
            bool pushed_clip = false;
            if (d2d_factory_.Get() != nullptr &&
                SUCCEEDED(d2d_factory_->CreateRoundedRectangleGeometry(outer, &clip_geom)) &&
                SUCCEEDED(render_target_->CreateLayer(&clip_layer)) &&
                clip_layer.Get() != nullptr) {
                render_target_->PushLayer(
                    D2D1::LayerParameters(to_d2d_rect(cap.visual_rect), clip_geom.Get()),
                    clip_layer.Get());
                pushed_clip = true;
            }

            const float down_h =
                std::clamp(cap.download_fill_percent, 0.0F, 50.0F) * 0.01F * cap.visual_rect.height;
            if (down_h > 0.25F) {
                const DipRect down_rect{
                    .left = cap.visual_rect.left,
                    .top = cap.visual_rect.top,
                    .width = cap.visual_rect.width,
                    .height = down_h,
                };
                const std::array<D2D1_GRADIENT_STOP, 2> stops = {
                    D2D1::GradientStop(0.0F, to_d2d_color(cap.download_light_color)),
                    D2D1::GradientStop(1.0F, to_d2d_color(cap.download_color)),
                };
                ComPtr<ID2D1GradientStopCollection> coll;
                ComPtr<ID2D1LinearGradientBrush> grad;
                if (SUCCEEDED(
                        render_target_->CreateGradientStopCollection(stops.data(), 2U, &coll)) &&
                    SUCCEEDED(render_target_->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(down_rect.left, down_rect.top),
                            D2D1::Point2F(down_rect.left, down_rect.bottom())),
                        coll.Get(), &grad))) {
                    render_target_->FillRoundedRectangle(
                        to_rounded_rect(down_rect, cap.rounding_dip), grad.Get());
                }
            }

            const float up_h =
                std::clamp(cap.upload_fill_percent, 0.0F, 50.0F) * 0.01F * cap.visual_rect.height;
            if (up_h > 0.25F) {
                const DipRect up_rect{
                    .left = cap.visual_rect.left,
                    .top = cap.visual_rect.bottom() - up_h,
                    .width = cap.visual_rect.width,
                    .height = up_h,
                };
                const std::array<D2D1_GRADIENT_STOP, 2> stops = {
                    D2D1::GradientStop(0.0F, to_d2d_color(cap.upload_light_color)),
                    D2D1::GradientStop(1.0F, to_d2d_color(cap.upload_color)),
                };
                ComPtr<ID2D1GradientStopCollection> coll;
                ComPtr<ID2D1LinearGradientBrush> grad;
                if (SUCCEEDED(
                        render_target_->CreateGradientStopCollection(stops.data(), 2U, &coll)) &&
                    SUCCEEDED(render_target_->CreateLinearGradientBrush(
                        D2D1::LinearGradientBrushProperties(
                            D2D1::Point2F(up_rect.left, up_rect.bottom()),
                            D2D1::Point2F(up_rect.left, up_rect.top)),
                        coll.Get(), &grad))) {
                    render_target_->FillRoundedRectangle(to_rounded_rect(up_rect, cap.rounding_dip),
                                                         grad.Get());
                }
            }

            if (pushed_clip) {
                render_target_->PopLayer();
            }
        }

        if (cap.show_border) {
            const DipRect border_rect{
                .left = cap.visual_rect.left + 0.5F,
                .top = cap.visual_rect.top + 0.5F,
                .width = std::max(0.0F, cap.visual_rect.width - 1.0F),
                .height = std::max(0.0F, cap.visual_rect.height - 1.0F),
            };
            solid_brush_->SetColor(cap.warning ? palette.capsule_warning_border
                                               : palette.capsule_border);
            render_target_->DrawRoundedRectangle(
                to_rounded_rect(border_rect, std::max(0.0F, cap.rounding_dip - 0.5F)),
                solid_brush_.Get(), 1.0F);
        }

        if (use_opacity_layer && opacity_layer.Get() != nullptr) {
            render_target_->PopLayer();
        }
        render_target_->SetTransform(saved);
    }

    void draw_panel(const PanelFrame& panel, const ThemePalette& palette) {
        if (!panel.visible || render_target_.Get() == nullptr || solid_brush_.Get() == nullptr) {
            return;
        }

        const float origin_x = panel.right_dock ? panel.rect.right() : panel.rect.left;
        const D2D1_POINT_2F origin = D2D1::Point2F(origin_x, panel.rect.top);

        D2D1_MATRIX_3X2_F saved{};
        render_target_->GetTransform(&saved);
        render_target_->SetTransform(D2D1::Matrix3x2F::Scale(panel.scale_x, panel.scale_y, origin) *
                                     saved);

        ComPtr<ID2D1Layer> opacity_layer;
        const bool use_opacity_layer = (panel.opacity < 0.995F);
        if (use_opacity_layer && SUCCEEDED(render_target_->CreateLayer(&opacity_layer)) &&
            opacity_layer.Get() != nullptr) {
            render_target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr,
                                                            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                            D2D1::IdentityMatrix(), panel.opacity),
                                      opacity_layer.Get());
        }

        const DipRect card_rect{
            .left = panel.rect.left + 0.5F,
            .top = panel.rect.top + 0.5F,
            .width = std::max(0.0F, panel.rect.width - 1.0F),
            .height = std::max(0.0F, panel.rect.height - 1.0F),
        };
        const D2D1_ROUNDED_RECT card_rr = to_rounded_rect(card_rect, panel.border_radius_dip);

        solid_brush_->SetColor(palette.panel_bg);
        render_target_->FillRoundedRectangle(card_rr, solid_brush_.Get());
        render_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        render_target_->SetTextRenderingParams(text_rendering_params_.Get());

        ComPtr<ID2D1RoundedRectangleGeometry> card_clip_geom;
        ComPtr<ID2D1Layer> card_clip_layer;
        bool pushed_card_clip = false;
        if (d2d_factory_.Get() != nullptr &&
            SUCCEEDED(d2d_factory_->CreateRoundedRectangleGeometry(card_rr, &card_clip_geom)) &&
            SUCCEEDED(render_target_->CreateLayer(&card_clip_layer)) &&
            card_clip_layer.Get() != nullptr) {
            render_target_->PushLayer(
                D2D1::LayerParameters(to_d2d_rect(card_rect), card_clip_geom.Get()),
                card_clip_layer.Get());
            pushed_card_clip = true;
        }

        const float header_mid_y =
            panel.header_rect.top + ((panel.header_rect.height - 6.0F) * 0.5F);
        const DipRect logo_rect{
            .left = panel.header_rect.left,
            .top = header_mid_y - 8.0F,
            .width = 16.0F,
            .height = 16.0F,
        };
        draw_app_logo(logo_rect);

        const float buttons_left = panel.pin_button_rect.left;
        constexpr float kRateBlockWidth = 66.0F;
        constexpr float kRateGap = 6.0F;
        const float up_rate_left = buttons_left - 6.0F - kRateBlockWidth;
        const float down_rate_left = up_rate_left - kRateGap - kRateBlockWidth;
        const float title_left = logo_rect.right() + 6.0F;
        const float title_width = std::max(0.0F, down_rate_left - title_left - 4.0F);

        draw_text_line(panel.title_text, title_format_.Get(),
                       DipRect{.left = title_left,
                               .top = panel.header_rect.top,
                               .width = title_width,
                               .height = panel.header_rect.height - 6.0F},
                       palette.title_text, false);

        draw_text_line(L"\x2193 " + panel.total_download_text, mono_bold_format_.Get(),
                       DipRect{.left = down_rate_left,
                               .top = panel.header_rect.top,
                               .width = kRateBlockWidth,
                               .height = panel.header_rect.height - 6.0F},
                       to_d2d_color(panel.download_color), true);

        draw_text_line(L"\x2191 " + panel.total_upload_text, mono_bold_format_.Get(),
                       DipRect{.left = up_rate_left,
                               .top = panel.header_rect.top,
                               .width = kRateBlockWidth,
                               .height = panel.header_rect.height - 6.0F},
                       to_d2d_color(panel.upload_color), true);

        {
            const bool is_hovered = (panel.hovered_button == SurfaceButtonKind::Pin);
            const bool is_pressed = (panel.pressed_button == SurfaceButtonKind::Pin);
            if (panel.pinned) {
                solid_brush_->SetColor(is_hovered ? palette.primary_button_hover_bg
                                                  : palette.primary_button_bg);
                render_target_->FillRoundedRectangle(to_rounded_rect(panel.pin_button_rect, 6.0F),
                                                     solid_brush_.Get());
            } else if (is_pressed || is_hovered) {
                solid_brush_->SetColor(is_pressed ? palette.button_pressed_bg
                                                  : palette.button_hover_bg);
                render_target_->FillRoundedRectangle(to_rounded_rect(panel.pin_button_rect, 6.0F),
                                                     solid_brush_.Get());
            }
            const DipRect icon_box{
                .left = panel.pin_button_rect.left + 4.0F,
                .top = panel.pin_button_rect.top + 4.0F,
                .width = panel.pin_button_rect.width - 8.0F,
                .height = panel.pin_button_rect.height - 8.0F,
            };
            draw_pin_icon(icon_box, panel.pinned,
                          panel.pinned ? palette.primary_button_fg : palette.button_icon);
        }

        {
            const bool is_hovered = (panel.hovered_button == SurfaceButtonKind::Settings);
            const bool is_pressed = (panel.pressed_button == SurfaceButtonKind::Settings);
            if (is_pressed || is_hovered) {
                solid_brush_->SetColor(is_pressed ? palette.button_pressed_bg
                                                  : palette.button_hover_bg);
                render_target_->FillRoundedRectangle(
                    to_rounded_rect(panel.settings_button_rect, 6.0F), solid_brush_.Get());
            }
            const DipRect icon_box{
                .left = panel.settings_button_rect.left + 4.0F,
                .top = panel.settings_button_rect.top + 4.0F,
                .width = panel.settings_button_rect.width - 8.0F,
                .height = panel.settings_button_rect.height - 8.0F,
            };
            draw_settings_icon(icon_box, palette.button_icon);
        }

        const float divider_y = panel.header_rect.bottom() - 0.5F;
        solid_brush_->SetColor(palette.divider);
        render_target_->DrawLine(D2D1::Point2F(panel.header_rect.left, divider_y),
                                 D2D1::Point2F(panel.header_rect.right(), divider_y),
                                 solid_brush_.Get(), 1.0F);

        if (panel.list_rect.height > 1.0F) {
            render_target_->PushAxisAlignedClip(to_d2d_rect(panel.list_rect),
                                                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            if (!panel.connected || panel.rows.empty()) {
                const D2D1_COLOR_F text_color =
                    panel.warning ? palette.secondary_text : palette.muted_text;
                draw_text_line(panel.empty_or_status_text, status_format_.Get(), panel.list_rect,
                               text_color, false);
            } else {
                constexpr float kRateColWidth = 88.0F;
                constexpr float kColGap = 4.0F;
                constexpr float kRowPadX = 6.0F;

                for (const auto& row : panel.rows) {
                    if (row.opacity <= 0.01F) {
                        continue;
                    }
                    const DipRect row_rect{
                        .left = panel.list_rect.left,
                        .top = panel.list_rect.top + row.y_dip,
                        .width = panel.list_rect.width,
                        .height = MonitorSurfaceModel::kAppRowHeightDip,
                    };
                    if (row_rect.bottom() < panel.list_rect.top ||
                        row_rect.top > panel.list_rect.bottom()) {
                        continue;
                    }

                    const float alpha = std::clamp(row.opacity, 0.0F, 1.0F);
                    if (row.hovered) {
                        D2D1_COLOR_F hover_c = palette.row_hover_bg;
                        hover_c.a *= alpha;
                        solid_brush_->SetColor(hover_c);
                        render_target_->FillRoundedRectangle(to_rounded_rect(row_rect, 6.0F),
                                                             solid_brush_.Get());
                    }

                    const float max_bar_w = std::max(0.0F, row_rect.width - (2.0F * kRowPadX));
                    const float bar_w = std::clamp(row.bar_percent * 0.01F, 0.0F, 1.0F) * max_bar_w;
                    if (bar_w > 0.5F) {
                        const float bar_top = row_rect.bottom() - 2.0F;
                        const float down_w =
                            bar_w * std::clamp(row.download_share_percent * 0.01F, 0.0F, 1.0F);
                        const float up_w = std::max(0.0F, bar_w - down_w);
                        const float bar_alpha = 0.55F * alpha;
                        if (down_w > 0.25F) {
                            solid_brush_->SetColor(to_d2d_color(panel.download_color, bar_alpha));
                            render_target_->FillRoundedRectangle(
                                to_rounded_rect(DipRect{.left = row_rect.left + kRowPadX,
                                                        .top = bar_top,
                                                        .width = down_w,
                                                        .height = 1.5F},
                                                0.75F),
                                solid_brush_.Get());
                        }
                        if (up_w > 0.25F) {
                            solid_brush_->SetColor(to_d2d_color(panel.upload_color, bar_alpha));
                            render_target_->FillRoundedRectangle(
                                to_rounded_rect(DipRect{.left = row_rect.left + kRowPadX + down_w,
                                                        .top = bar_top,
                                                        .width = up_w,
                                                        .height = 1.5F},
                                                0.75F),
                                solid_brush_.Get());
                        }
                    }

                    const DipRect icon_rect{
                        .left = row_rect.left + kRowPadX,
                        .top = row_rect.top + ((row_rect.height - 16.0F) * 0.5F),
                        .width = 16.0F,
                        .height = 16.0F,
                    };
                    ID2D1Bitmap* icon_bmp = resolve_d2d_icon(row.executable_path);
                    if (icon_bmp != nullptr) {
                        render_target_->DrawBitmap(icon_bmp, to_d2d_rect(icon_rect), alpha,
                                                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    } else {
                        D2D1_COLOR_F bg_c = palette.fallback_badge_bg;
                        bg_c.a *= alpha;
                        solid_brush_->SetColor(bg_c);
                        render_target_->FillRoundedRectangle(to_rounded_rect(icon_rect, 3.0F),
                                                             solid_brush_.Get());
                        D2D1_COLOR_F bd_c = palette.fallback_badge_border;
                        bd_c.a *= alpha;
                        solid_brush_->SetColor(bd_c);
                        render_target_->DrawRoundedRectangle(to_rounded_rect(icon_rect, 3.0F),
                                                             solid_brush_.Get(), 1.0F);
                        D2D1_COLOR_F txt_c = palette.fallback_badge_text;
                        txt_c.a *= alpha;
                        draw_text_line(row.initial_letter, initial_format_.Get(), icon_rect, txt_c,
                                       false);
                    }

                    const float up_col_left = row_rect.right() - kRowPadX - kRateColWidth;
                    const float down_col_left = up_col_left - kColGap - kRateColWidth;
                    const float name_left = icon_rect.right() + 8.0F;
                    const float name_width = std::max(0.0F, down_col_left - name_left - 4.0F);

                    D2D1_COLOR_F name_c = palette.primary_text;
                    name_c.a *= alpha;
                    draw_text_line(row.display_name, app_name_format_.Get(),
                                   DipRect{.left = name_left,
                                           .top = row_rect.top,
                                           .width = name_width,
                                           .height = row_rect.height},
                                   name_c, false);

                    D2D1_COLOR_F dl_c = palette.primary_text;
                    dl_c.a *= alpha;
                    draw_text_line(row.download_rate_text, mono_medium_format_.Get(),
                                   DipRect{.left = down_col_left,
                                           .top = row_rect.top,
                                           .width = kRateColWidth,
                                           .height = row_rect.height},
                                   dl_c, true);

                    D2D1_COLOR_F ul_c = palette.muted_text;
                    ul_c.a *= alpha;
                    draw_text_line(row.upload_rate_text, mono_regular_format_.Get(),
                                   DipRect{.left = up_col_left,
                                           .top = row_rect.top,
                                           .width = kRateColWidth,
                                           .height = row_rect.height},
                                   ul_c, true);
                }
            }
            render_target_->PopAxisAlignedClip();
        }

        if (pushed_card_clip) {
            render_target_->PopLayer();
        }

        solid_brush_->SetColor(palette.panel_border);
        render_target_->DrawRoundedRectangle(card_rr, solid_brush_.Get(), 1.0F);

        if (use_opacity_layer && opacity_layer.Get() != nullptr) {
            render_target_->PopLayer();
        }
        render_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        render_target_->SetTextRenderingParams(nullptr);
        render_target_->SetTransform(saved);
    }

    bool paint(bool force) {
        if (hwnd_ == nullptr || IsWindow(hwnd_) == FALSE) {
            return false;
        }
        if (!force && !model_.is_dirty()) {
            return false;
        }

        RECT client_rc{};
        if (GetClientRect(hwnd_, &client_rc) == FALSE) {
            return false;
        }
        const SurfaceSizePx size{
            .width_px = client_rc.right - client_rc.left,
            .height_px = client_rc.bottom - client_rc.top,
        };
        if (size.width_px <= 0 || size.height_px <= 0) {
            return false;
        }

        dpi_ = std::max<std::uint32_t>(96U, GetDpiForWindow(hwnd_));
        const float scale = static_cast<float>(dpi_) / 96.0F;
        const float width_dip = static_cast<float>(size.width_px) / scale;
        const float height_dip = static_cast<float>(size.height_px) / scale;
        model_.set_canvas_width_dip(width_dip);

        if (!ensure_render_target() || !ensure_dib(size)) {
            return false;
        }
        render_target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));

        const MonitorSurfaceFrame frame =
            model_.build_frame(DipSize{.width = width_dip, .height = height_dip});
        if (!ensure_text_formats(frame.chinese_locale)) {
            return false;
        }
        ensure_rendering_params();

        const RECT bind_rc{.left = 0, .top = 0, .right = size.width_px, .bottom = size.height_px};
        if (FAILED(render_target_->BindDC(mem_dc_, &bind_rc))) {
            return false;
        }

        const ThemePalette palette = palette_for(frame.dark_mode);
        render_target_->BeginDraw();
        render_target_->SetTransform(D2D1::Matrix3x2F::Identity());
        render_target_->Clear(D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.0F));

        draw_capsule(frame.capsule, palette, frame.panel.visible);
        draw_panel(frame.panel, palette);

        const HRESULT end_hr = render_target_->EndDraw();
        if (end_hr == D2DERR_RECREATE_TARGET) {
            render_target_.Reset();
            solid_brush_.Reset();
            d2d_icon_bitmaps_.clear();
            return false;
        }
        if (FAILED(end_hr)) {
            return false;
        }

        SIZE wnd_size{.cx = size.width_px, .cy = size.height_px};
        POINT src_pt{.x = 0, .y = 0};
        BLENDFUNCTION blend{
            .BlendOp = AC_SRC_OVER,
            .BlendFlags = 0,
            .SourceConstantAlpha = 255,
            .AlphaFormat = AC_SRC_ALPHA,
        };
        const ScopedScreenDc screen_dc(GetDC(nullptr));
        const BOOL updated = UpdateLayeredWindow(hwnd_, screen_dc.handle, nullptr, &wnd_size,
                                                 mem_dc_, &src_pt, 0, &blend, ULW_ALPHA);
        if (updated != FALSE) {
            model_.clear_dirty();
            return true;
        }
        return false;
    }

    [[nodiscard]] DipPoint px_to_dip(ClientPointPx point) const noexcept {
        const float scale = static_cast<float>(std::max<std::uint32_t>(96U, dpi_)) / 96.0F;
        return DipPoint{
            .x = static_cast<float>(point.x_px) / scale,
            .y = static_cast<float>(point.y_px) / scale,
        };
    }
};

NativeMonitorSurface::NativeMonitorSurface() : impl_(std::make_unique<Impl>()) {}

NativeMonitorSurface::~NativeMonitorSurface() {
    detach();
}

bool NativeMonitorSurface::attach(HWND hwnd) {
    if (hwnd == nullptr || IsWindow(hwnd) == FALSE) {
        return false;
    }
    impl_->hwnd_ = hwnd;
    impl_->dpi_ = std::max<std::uint32_t>(96U, GetDpiForWindow(hwnd));
    return impl_->ensure_factories();
}

void NativeMonitorSurface::detach() noexcept {
    if (impl_) {
        impl_->hwnd_ = nullptr;
        impl_->text_rendering_params_.Reset();
        impl_->d2d_icon_bitmaps_.clear();
        impl_->solid_brush_.Reset();
        impl_->render_target_.Reset();
        impl_->release_dib();
    }
}

void NativeMonitorSurface::set_config(const config::AppConfig& config,
                                      SurfacePresentationOptions options) {
    impl_->model_.set_config(config, options);
}

void NativeMonitorSurface::set_surface_state(SurfaceVisibilityState state) {
    impl_->model_.set_surface_state(state);
}

void NativeMonitorSurface::on_traffic_tick(const bridge::TrafficTickDto& tick) {
    impl_->model_.on_traffic_tick(tick);
}

void NativeMonitorSurface::on_ranking_snapshot(const bridge::RankingSnapshotDto& snapshot) {
    impl_->model_.on_ranking_snapshot(snapshot);
}

void NativeMonitorSurface::on_collector_status(const bridge::CollectorStatusDto& status) {
    impl_->model_.on_collector_status(status);
}

void NativeMonitorSurface::on_session_reset(const bridge::SessionResetDto& reset) {
    impl_->model_.on_session_reset(reset);
}

void NativeMonitorSurface::on_window_resized(SurfaceSizePx size) {
    if (size.width_px <= 0 || size.height_px <= 0) {
        return;
    }
    try {
        const float scale = static_cast<float>(std::max<std::uint32_t>(96U, impl_->dpi_)) / 96.0F;
        impl_->model_.set_canvas_width_dip(static_cast<float>(size.width_px) / scale);
        static_cast<void>(impl_->paint(true));
    } catch (...) {
    }
}

void NativeMonitorSurface::on_dpi_changed(std::uint32_t dpi) {
    try {
        impl_->dpi_ = std::max<std::uint32_t>(96U, dpi);
        if (impl_->render_target_.Get() != nullptr) {
            impl_->render_target_->SetDpi(static_cast<float>(impl_->dpi_),
                                          static_cast<float>(impl_->dpi_));
        }
        static_cast<void>(impl_->paint(true));
    } catch (...) {
    }
}

bool NativeMonitorSurface::tick_and_render(std::chrono::milliseconds elapsed) {
    try {
        const bool advanced = impl_->model_.advance(elapsed);
        if (advanced || impl_->model_.is_dirty()) {
            return impl_->paint(false);
        }
    } catch (...) {
    }
    return false;
}

bool NativeMonitorSurface::render_if_needed(bool force) {
    try {
        return impl_->paint(force);
    } catch (...) {
        return false;
    }
}

void NativeMonitorSurface::on_pointer_move_px(ClientPointPx point) {
    try {
        if (impl_->model_.on_pointer_move(impl_->px_to_dip(point))) {
            static_cast<void>(impl_->paint(false));
        }
    } catch (...) {
    }
}

void NativeMonitorSurface::on_pointer_leave() {
    try {
        if (impl_->model_.on_pointer_leave()) {
            static_cast<void>(impl_->paint(false));
        }
    } catch (...) {
    }
}

SurfaceHitTarget NativeMonitorSurface::on_pointer_down_px(ClientPointPx point) {
    try {
        const auto target = impl_->model_.on_pointer_down(impl_->px_to_dip(point));
        if (impl_->model_.is_dirty()) {
            static_cast<void>(impl_->paint(false));
        }
        return target;
    } catch (...) {
        return SurfaceHitTarget::None;
    }
}

SurfaceInteractionAction NativeMonitorSurface::on_pointer_up_px(ClientPointPx point) {
    try {
        const auto action = impl_->model_.on_pointer_up(impl_->px_to_dip(point));
        if (impl_->model_.is_dirty()) {
            static_cast<void>(impl_->paint(false));
        }
        return action;
    } catch (...) {
        return SurfaceInteractionAction::None;
    }
}

void NativeMonitorSurface::cancel_pointer_press() {
    try {
        impl_->model_.cancel_pointer_press();
        if (impl_->model_.is_dirty()) {
            static_cast<void>(impl_->paint(false));
        }
    } catch (...) {
    }
}

int NativeMonitorSurface::desired_panel_height_dip() const noexcept {
    return impl_->model_.desired_panel_height_dip();
}

bool NativeMonitorSurface::is_panel_mounted() const noexcept {
    return impl_->model_.is_panel_mounted();
}

bool NativeMonitorSurface::has_active_animations() const noexcept {
    return impl_->model_.has_active_animations();
}

bool NativeMonitorSurface::needs_frame() const noexcept {
    return impl_->model_.has_active_animations() || impl_->model_.is_dirty();
}

const MonitorSurfaceModel& NativeMonitorSurface::model() const noexcept {
    return impl_->model_;
}

} // namespace nfm::host::surface
