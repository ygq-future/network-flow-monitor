#include "network_flow_monitor/host/surface/native_monitor_surface.h"

#include "network_flow_monitor/host/surface/native_icon_cache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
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

struct GradientSpec {
    D2D1_POINT_2F start{};
    D2D1_POINT_2F end{};
    D2D1_COLOR_F c0{};
    D2D1_COLOR_F c1{};
};

struct FontSpec {
    const wchar_t* family{nullptr};
    DWRITE_FONT_WEIGHT weight{DWRITE_FONT_WEIGHT_NORMAL};
    float variable_weight{400.0F};
    float size_dip{12.0F};
    const wchar_t* locale{L"en-US"};
    DWRITE_TEXT_ALIGNMENT align{DWRITE_TEXT_ALIGNMENT_LEADING};
    bool ellipsis{false};
    bool prefer_variable_ui{false};
};

[[nodiscard]] D2D1_COLOR_F to_d2d(RgbaColor c, float alpha_scale = 1.0F) noexcept {
    return D2D1::ColorF(c.r, c.g, c.b, std::clamp(c.a * alpha_scale, 0.0F, 1.0F));
}

[[nodiscard]] D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float alpha) noexcept {
    c.a *= alpha;
    return c;
}

[[nodiscard]] D2D1_RECT_F to_rect(DipRect r) noexcept {
    return D2D1::RectF(r.left, r.top, r.right(), r.bottom());
}

[[nodiscard]] D2D1_ROUNDED_RECT to_rr(DipRect r, float radius) noexcept {
    const float rad = std::max(0.0F, std::min({radius, r.width * 0.5F, r.height * 0.5F}));
    return D2D1::RoundedRect(to_rect(r), rad, rad);
}

[[nodiscard]] DipRect inset_rect(DipRect r, float delta) noexcept {
    return DipRect{.left = r.left + delta,
                   .top = r.top + delta,
                   .width = std::max(0.0F, r.width - (2.0F * delta)),
                   .height = std::max(0.0F, r.height - (2.0F * delta))};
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

[[nodiscard]] ThemePalette palette_for(bool dark) noexcept {
    using D2D1::ColorF;
    if (dark) {
        return {ColorF(0x09090B),
                ColorF(0x27272A),
                ColorF(0x27272A),
                ColorF(0xF4F4F5),
                ColorF(0xF4F4F5),
                ColorF(0xE4E4E7),
                ColorF(0xA1A1AA),
                ColorF(0x18181B),
                ColorF(0x27272A),
                ColorF(0x3F3F46),
                ColorF(0xA1A1AA),
                ColorF(0xF4F4F5),
                ColorF(0xE4E4E7),
                ColorF(0x09090B),
                ColorF(0x27272A),
                ColorF(1.0F, 1.0F, 1.0F, 0.10F),
                ColorF(0xE4E4E7),
                ColorF(0x09090B),
                ColorF(1.0F, 1.0F, 1.0F, 0.18F),
                ColorF(0xF59E0B),
                ColorF(0xFDE68A, 0.55F)};
    }
    return {ColorF(0xFFFFFF),
            ColorF(0xE4E4E7),
            ColorF(0xE4E4E7),
            ColorF(0x18181B),
            ColorF(0x18181B),
            ColorF(0x27272A),
            ColorF(0x71717A),
            ColorF(0xF4F4F5),
            ColorF(0xF4F4F5),
            ColorF(0xE4E4E7),
            ColorF(0x52525B),
            ColorF(0x18181B),
            ColorF(0x27272A),
            ColorF(0xFFFFFF),
            ColorF(0xF4F4F5),
            ColorF(0.0F, 0.0F, 0.0F, 0.08F),
            ColorF(0x3F3F46),
            ColorF(0xFFFFFF),
            ColorF(0.0F, 0.0F, 0.0F, 0.16F),
            ColorF(0xF59E0B),
            ColorF(0xB45309, 0.55F)};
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

    [[nodiscard]] ComPtr<ID2D1LinearGradientBrush> make_grad(const GradientSpec& g) const {
        const std::array<D2D1_GRADIENT_STOP, 2> stops = {
            D2D1::GradientStop(0.0F, g.c0),
            D2D1::GradientStop(1.0F, g.c1),
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> brush;
        if (SUCCEEDED(render_target_->CreateGradientStopCollection(stops.data(), 2U, &coll))) {
            static_cast<void>(render_target_->CreateLinearGradientBrush(
                D2D1::LinearGradientBrushProperties(g.start, g.end), coll.Get(), &brush));
        }
        return brush;
    }

    void fill_rr(DipRect r, float rad, D2D1_COLOR_F c) const {
        solid_brush_->SetColor(c);
        render_target_->FillRoundedRectangle(to_rr(r, rad), solid_brush_.Get());
    }

    void stroke_rr(DipRect r, float rad, D2D1_COLOR_F c, float w = 1.0F) const {
        solid_brush_->SetColor(c);
        render_target_->DrawRoundedRectangle(to_rr(r, rad), solid_brush_.Get(), w);
    }

    bool ensure_factories() {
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
            static_cast<void>(dwrite_factory_.As(&dwrite_factory6_));
            ComPtr<IDWriteFontCollection> sys_fonts;
            if (SUCCEEDED(dwrite_factory_->GetSystemFontCollection(&sys_fonts)) &&
                sys_fonts.Get() != nullptr) {
                auto has_family = [&](const wchar_t* name) {
                    UINT32 idx = 0U;
                    BOOL exists = FALSE;
                    return SUCCEEDED(sys_fonts->FindFamilyName(name, &idx, &exists)) &&
                           exists != FALSE;
                };
                has_segoe_variable_text_ = has_family(L"Segoe UI Variable Text");
                has_noto_sans_sc_ = has_family(L"Noto Sans SC");
            }
            if (dwrite_factory6_.Get() != nullptr && has_noto_sans_sc_) {
                ComPtr<IDWriteFontFallbackBuilder> fb;
                ComPtr<IDWriteFontFallback> sys_fb;
                if (SUCCEEDED(dwrite_factory6_->CreateFontFallbackBuilder(&fb)) &&
                    SUCCEEDED(dwrite_factory6_->GetSystemFontFallback(&sys_fb)) &&
                    fb.Get() != nullptr && sys_fb.Get() != nullptr) {
                    constexpr std::array<DWRITE_UNICODE_RANGE, 6> kCjk = {{
                        {.first = 0x2E80U, .last = 0x2EFFU},
                        {.first = 0x3000U, .last = 0x303FU},
                        {.first = 0x3400U, .last = 0x4DBFU},
                        {.first = 0x4E00U, .last = 0x9FFFU},
                        {.first = 0xF900U, .last = 0xFAFFU},
                        {.first = 0xFF00U, .last = 0xFFEFU},
                    }};
                    std::array<const wchar_t*, 1> fams = {L"Noto Sans SC"};
                    if (SUCCEEDED(fb->AddMapping(kCjk.data(), static_cast<UINT32>(kCjk.size()),
                                                 fams.data(), 1U)) &&
                        SUCCEEDED(fb->AddMappings(sys_fb.Get()))) {
                        static_cast<void>(fb->CreateFontFallback(&ui_font_fallback_));
                    }
                }
            }
        }
        if (round_stroke_style_.Get() == nullptr && d2d_factory_.Get() != nullptr) {
            const auto props =
                D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                            D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
            static_cast<void>(
                d2d_factory_->CreateStrokeStyle(props, nullptr, 0U, &round_stroke_style_));
        }
        if (tabular_typography_.Get() == nullptr && dwrite_factory_.Get() != nullptr &&
            SUCCEEDED(dwrite_factory_->CreateTypography(&tabular_typography_)) &&
            tabular_typography_.Get() != nullptr) {
            static_cast<void>(tabular_typography_->AddFontFeature(
                {.nameTag = DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, .parameter = 1U}));
        }
        return true;
    }

    void ensure_rendering_params() {
        if (dwrite_factory_.Get() == nullptr || text_rendering_params_.Get() != nullptr) {
            return;
        }
        if (FAILED(dwrite_factory_->CreateCustomRenderingParams(
                1.5F, 0.95F, 0.0F, DWRITE_PIXEL_GEOMETRY_FLAT,
                DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, &text_rendering_params_)) ||
            text_rendering_params_.Get() == nullptr) {
            static_cast<void>(dwrite_factory_->CreateRenderingParams(&text_rendering_params_));
        }
    }

    bool ensure_render_target() {
        if (!ensure_factories()) {
            return false;
        }
        if (render_target_.Get() == nullptr) {
            const auto dpi_f = static_cast<float>(dpi_);
            const auto props = D2D1::RenderTargetProperties(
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
        if (solid_brush_.Get() == nullptr &&
            FAILED(render_target_->CreateSolidColorBrush(D2D1::ColorF(1.0F, 1.0F, 1.0F, 1.0F),
                                                         &solid_brush_))) {
            return false;
        }
        return true;
    }

    void create_text_format(const FontSpec& spec, ComPtr<IDWriteTextFormat>& out) const {
        out.Reset();
        if (spec.prefer_variable_ui && dwrite_factory6_.Get() != nullptr &&
            has_segoe_variable_text_) {
            const std::array<DWRITE_FONT_AXIS_VALUE, 2> axes = {{
                {.axisTag = DWRITE_FONT_AXIS_TAG_WEIGHT, .value = spec.variable_weight},
                {.axisTag = DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, .value = spec.size_dip},
            }};
            ComPtr<IDWriteTextFormat3> var_fmt;
            if (SUCCEEDED(dwrite_factory6_->CreateTextFormat(L"Segoe UI Variable Text", nullptr,
                                                             axes.data(), 2U, spec.size_dip,
                                                             spec.locale, &var_fmt)) &&
                var_fmt.Get() != nullptr) {
                if (ui_font_fallback_.Get() != nullptr) {
                    static_cast<void>(var_fmt->SetFontFallback(ui_font_fallback_.Get()));
                }
                static_cast<void>(var_fmt.As(&out));
            }
        }
        if (out.Get() == nullptr &&
            (FAILED(dwrite_factory_->CreateTextFormat(
                 spec.family, nullptr, spec.weight, DWRITE_FONT_STYLE_NORMAL,
                 DWRITE_FONT_STRETCH_NORMAL, spec.size_dip, spec.locale, &out)) ||
             out.Get() == nullptr)) {
            return;
        }
        static_cast<void>(out->SetTextAlignment(spec.align));
        static_cast<void>(out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
        static_cast<void>(out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        if (spec.ellipsis) {
            ComPtr<IDWriteInlineObject> sign;
            if (SUCCEEDED(dwrite_factory_->CreateEllipsisTrimmingSign(out.Get(), &sign))) {
                const DWRITE_TRIMMING trim{
                    .granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER,
                    .delimiter = 0U,
                    .delimiterCount = 0U,
                };
                static_cast<void>(out->SetTrimming(&trim, sign.Get()));
            }
        }
    }

    bool ensure_text_formats(bool chinese) {
        if (!ensure_factories()) {
            return false;
        }
        if (fonts_created_ && fonts_for_chinese_ == chinese) {
            return true;
        }
        fonts_for_chinese_ = chinese;
        fonts_created_ = true;
        const wchar_t* ui = chinese ? L"Microsoft YaHei UI" : L"Segoe UI";
        const wchar_t* loc = chinese ? L"zh-CN" : L"en-US";
        const wchar_t* mono = L"Cascadia Mono";
        const float name_vw = has_noto_sans_sc_ ? 560.0F : 550.0F;
        create_text_format({ui, DWRITE_FONT_WEIGHT_SEMI_BOLD, 620.0F, 12.5F, loc,
                            DWRITE_TEXT_ALIGNMENT_LEADING, true, true},
                           title_format_);
        create_text_format({ui, DWRITE_FONT_WEIGHT_MEDIUM, name_vw, 12.0F, loc,
                            DWRITE_TEXT_ALIGNMENT_LEADING, true, true},
                           app_name_format_);
        create_text_format({ui, DWRITE_FONT_WEIGHT_MEDIUM, 540.0F, 11.5F, loc,
                            DWRITE_TEXT_ALIGNMENT_CENTER, true, true},
                           status_format_);
        create_text_format({ui, DWRITE_FONT_WEIGHT_BOLD, 700.0F, 9.5F, loc,
                            DWRITE_TEXT_ALIGNMENT_CENTER, false, true},
                           initial_format_);
        create_text_format({mono, DWRITE_FONT_WEIGHT_SEMI_BOLD, 600.0F, 11.0F, L"en-US",
                            DWRITE_TEXT_ALIGNMENT_TRAILING, false, false},
                           mono_bold_format_);
        create_text_format({mono, DWRITE_FONT_WEIGHT_MEDIUM, 500.0F, 11.0F, L"en-US",
                            DWRITE_TEXT_ALIGNMENT_TRAILING, false, false},
                           mono_medium_format_);
        create_text_format({mono, DWRITE_FONT_WEIGHT_NORMAL, 400.0F, 11.0F, L"en-US",
                            DWRITE_TEXT_ALIGNMENT_TRAILING, false, false},
                           mono_regular_format_);
        return title_format_.Get() != nullptr && app_name_format_.Get() != nullptr &&
               mono_bold_format_.Get() != nullptr;
    }

    bool ensure_dib(SurfaceSizePx sz) {
        if (sz.width_px <= 0 || sz.height_px <= 0) {
            return false;
        }
        if (mem_dc_ != nullptr && dib_bitmap_ != nullptr && surface_width_px_ == sz.width_px &&
            surface_height_px_ == sz.height_px) {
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
        bmi.bmiHeader.biWidth = sz.width_px;
        bmi.bmiHeader.biHeight = -sz.height_px;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dib_bitmap_ = CreateDIBSection(mem_dc_, &bmi, DIB_RGB_COLORS, &dib_bits_, nullptr, 0);
        if (dib_bitmap_ == nullptr || dib_bits_ == nullptr) {
            release_dib();
            return false;
        }
        old_bitmap_ = SelectObject(mem_dc_, dib_bitmap_);
        surface_width_px_ = sz.width_px;
        surface_height_px_ = sz.height_px;
        return true;
    }

    ID2D1Bitmap* resolve_d2d_icon(std::string_view exe_path) {
        if (exe_path.empty() || render_target_.Get() == nullptr) {
            return nullptr;
        }
        std::string key = NativeIconCache::normalize_key(exe_path);
        if (const auto it = d2d_icon_bitmaps_.find(key); it != d2d_icon_bitmaps_.end()) {
            return it->second.Get();
        }
        if (d2d_icon_bitmaps_.size() >= NativeIconCache::kMaxEntries) {
            d2d_icon_bitmaps_.clear();
        }
        const PremultipliedIconBitmap* px = icon_cache_.get_or_extract(exe_path);
        if (px == nullptr || !px->valid()) {
            d2d_icon_bitmaps_.emplace(std::move(key), ComPtr<ID2D1Bitmap>{});
            return nullptr;
        }
        const auto props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ComPtr<ID2D1Bitmap> bmp;
        if (FAILED(render_target_->CreateBitmap(D2D1::SizeU(px->width, px->height),
                                                px->bgra_pixels.data(), px->width * 4U, &props,
                                                &bmp)) ||
            bmp.Get() == nullptr) {
            return nullptr;
        }
        return d2d_icon_bitmaps_.emplace(std::move(key), bmp).first->second.Get();
    }

    void draw_text(const std::wstring& text, IDWriteTextFormat* fmt, DipRect rect,
                   D2D1_COLOR_F color, bool tabular) const {
        if (text.empty() || fmt == nullptr || render_target_.Get() == nullptr ||
            solid_brush_.Get() == nullptr || rect.width <= 0.5F || rect.height <= 0.5F) {
            return;
        }
        solid_brush_->SetColor(color);
        const auto len = static_cast<UINT32>(text.size());
        if (tabular && dwrite_factory_.Get() != nullptr && tabular_typography_.Get() != nullptr) {
            ComPtr<IDWriteTextLayout> layout;
            if (SUCCEEDED(dwrite_factory_->CreateTextLayout(text.c_str(), len, fmt, rect.width,
                                                            rect.height, &layout)) &&
                layout.Get() != nullptr) {
                static_cast<void>(layout->SetTypography(tabular_typography_.Get(), {0U, len}));
                render_target_->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(),
                                               solid_brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                return;
            }
        }
        render_target_->DrawTextW(text.c_str(), len, fmt, to_rect(rect), solid_brush_.Get(),
                                  D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void draw_app_logo(DipRect rect) const {
        if (render_target_.Get() == nullptr) {
            return;
        }
        D2D1_MATRIX_3X2_F saved{};
        render_target_->GetTransform(&saved);
        render_target_->SetTransform(
            D2D1::Matrix3x2F::Scale(rect.width / 512.0F, rect.height / 512.0F) *
            D2D1::Matrix3x2F::Translation(rect.left, rect.top) * saved);
        const auto badge =
            D2D1::RoundedRect(D2D1::RectF(24.0F, 24.0F, 488.0F, 488.0F), 116.0F, 116.0F);
        if (auto bg = make_grad({{64.0F, 32.0F},
                                 {448.0F, 480.0F},
                                 D2D1::ColorF(0x27272A),
                                 D2D1::ColorF(0x09090B)})) {
            render_target_->FillRoundedRectangle(badge, bg.Get());
        }
        if (auto rim = make_grad({{64.0F, 32.0F},
                                  {448.0F, 480.0F},
                                  D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.40F),
                                  D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.08F)})) {
            render_target_->DrawRoundedRectangle(badge, rim.Get(), 8.0F);
        }
        auto draw_arrow = [&](ID2D1Brush* b, const std::array<D2D1_POINT_2F, 6>& pts) {
            if (b == nullptr) {
                return;
            }
            for (std::size_t i = 0; i < 6; i += 2) {
                render_target_->DrawLine(pts[i], pts[i + 1], b, 34.0F, round_stroke_style_.Get());
            }
        };
        auto down_b = make_grad(
            {{184.0F, 120.0F}, {184.0F, 360.0F}, D2D1::ColorF(0xFFFFFF), D2D1::ColorF(0xD4D4D8)});
        draw_arrow(down_b.Get(), {{{188.0F, 136.0F},
                                   {188.0F, 336.0F},
                                   {132.0F, 284.0F},
                                   {188.0F, 344.0F},
                                   {244.0F, 284.0F},
                                   {188.0F, 344.0F}}});
        auto up_b = make_grad(
            {{328.0F, 392.0F}, {328.0F, 152.0F}, D2D1::ColorF(0xA1A1AA), D2D1::ColorF(0x71717A)});
        draw_arrow(up_b.Get(), {{{324.0F, 376.0F},
                                 {324.0F, 176.0F},
                                 {268.0F, 228.0F},
                                 {324.0F, 168.0F},
                                 {380.0F, 228.0F},
                                 {324.0F, 168.0F}}});
        render_target_->SetTransform(saved);
    }

    void draw_pin_icon(DipRect rect, bool pinned, D2D1_COLOR_F color) const {
        solid_brush_->SetColor(color);
        const float cx = rect.left + (rect.width * 0.5F);
        const float cy = rect.top + (rect.height * 0.5F);
        const float sc = std::min(rect.width, rect.height) / 14.0F;
        auto pt = [&](float x, float y) {
            return D2D1::Point2F(cx + ((x - 7.0F) * sc), cy + ((y - 7.0F) * sc));
        };
        const float sw = 1.35F * sc;
        const std::array<std::array<float, 4>, 5> segs = {{
            {4.5F, 2.5F, 9.5F, 2.5F},
            {5.2F, 2.5F, 4.6F, 6.8F},
            {8.8F, 2.5F, 9.4F, 6.8F},
            {3.2F, 7.6F, 10.8F, 7.6F},
            {7.0F, 7.6F, 7.0F, 11.8F},
        }};
        for (const auto& s : segs) {
            render_target_->DrawLine(pt(s[0], s[1]), pt(s[2], s[3]), solid_brush_.Get(), sw,
                                     round_stroke_style_.Get());
        }
        if (pinned) {
            render_target_->DrawLine(pt(2.4F, 2.4F), pt(11.6F, 11.6F), solid_brush_.Get(), sw,
                                     round_stroke_style_.Get());
        }
    }

    void draw_settings_icon(DipRect rect, D2D1_COLOR_F color) const {
        solid_brush_->SetColor(color);
        const float cx = rect.left + (rect.width * 0.5F);
        const float cy = rect.top + (rect.height * 0.5F);
        const float sc = std::min(rect.width, rect.height) / 14.0F;
        const float sw = 1.3F * sc;
        render_target_->DrawEllipse(D2D1::Ellipse({cx, cy}, 2.1F * sc, 2.1F * sc),
                                    solid_brush_.Get(), sw);
        render_target_->DrawEllipse(D2D1::Ellipse({cx, cy}, 4.3F * sc, 4.3F * sc),
                                    solid_brush_.Get(), sw);
        for (int i = 0; i < 8; ++i) {
            const float ang = (static_cast<float>(i) * 2.0F * std::numbers::pi_v<float>) / 8.0F;
            const float cs = std::cos(ang);
            const float sn = std::sin(ang);
            render_target_->DrawLine({cx + (cs * 4.5F * sc), cy + (sn * 4.5F * sc)},
                                     {cx + (cs * 5.7F * sc), cy + (sn * 5.7F * sc)},
                                     solid_brush_.Get(), sw, round_stroke_style_.Get());
        }
    }

    void draw_capsule(const CapsuleFrame& cap, const ThemePalette& pal, bool panel_active) const {
        if (!cap.visible || render_target_.Get() == nullptr || solid_brush_.Get() == nullptr) {
            return;
        }
        if (!panel_active) {
            solid_brush_->SetColor(D2D1::ColorF(0.0F, 0.0F, 0.0F, 1.0F / 255.0F));
            render_target_->FillRectangle(to_rect(cap.hit_rect), solid_brush_.Get());
        }
        const D2D1_POINT_2F origin = {
            cap.right_dock ? cap.visual_rect.right() : cap.visual_rect.left, cap.visual_rect.top};
        D2D1_MATRIX_3X2_F saved{};
        render_target_->GetTransform(&saved);
        render_target_->SetTransform(D2D1::Matrix3x2F::Scale(cap.scale_x, cap.scale_y, origin) *
                                     D2D1::Matrix3x2F::Translation(cap.translate_x_dip, 0.0F) *
                                     saved);
        ComPtr<ID2D1Layer> op_layer;
        const bool use_op = (cap.opacity < 0.995F) &&
                            SUCCEEDED(render_target_->CreateLayer(&op_layer)) &&
                            op_layer.Get() != nullptr;
        if (use_op) {
            render_target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr,
                                                            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                            D2D1::IdentityMatrix(), cap.opacity),
                                      op_layer.Get());
        }

        const auto outer = to_rr(cap.visual_rect, cap.rounding_dip);
        fill_rr(cap.visual_rect, cap.rounding_dip,
                cap.warning ? pal.capsule_warning_bg : pal.capsule_bg);

        if (cap.connected && !cap.warning) {
            ComPtr<ID2D1RoundedRectangleGeometry> clip_g;
            ComPtr<ID2D1Layer> clip_l;
            const bool clipped =
                d2d_factory_.Get() != nullptr &&
                SUCCEEDED(d2d_factory_->CreateRoundedRectangleGeometry(outer, &clip_g)) &&
                SUCCEEDED(render_target_->CreateLayer(&clip_l)) && clip_l.Get() != nullptr;
            if (clipped) {
                render_target_->PushLayer(
                    D2D1::LayerParameters(to_rect(cap.visual_rect), clip_g.Get()), clip_l.Get());
            }
            auto fill_bar = [&](float pct, bool from_top, RgbaColor c_light, RgbaColor c_main) {
                const float h = std::clamp(pct, 0.0F, 50.0F) * 0.01F * cap.visual_rect.height;
                if (h <= 0.25F) {
                    return;
                }
                const DipRect r{.left = cap.visual_rect.left,
                                .top =
                                    from_top ? cap.visual_rect.top : cap.visual_rect.bottom() - h,
                                .width = cap.visual_rect.width,
                                .height = h};
                const D2D1_POINT_2F p0 = {r.left, from_top ? r.top : r.bottom()};
                const D2D1_POINT_2F p1 = {r.left, from_top ? r.bottom() : r.top};
                if (auto g = make_grad({p0, p1, to_d2d(c_light), to_d2d(c_main)})) {
                    render_target_->FillRoundedRectangle(to_rr(r, cap.rounding_dip), g.Get());
                }
            };
            fill_bar(cap.download_fill_percent, true, cap.download_light_color, cap.download_color);
            fill_bar(cap.upload_fill_percent, false, cap.upload_light_color, cap.upload_color);
            if (clipped) {
                render_target_->PopLayer();
            }
        }

        if (cap.show_border) {
            stroke_rr(inset_rect(cap.visual_rect, 0.5F), std::max(0.0F, cap.rounding_dip - 0.5F),
                      cap.warning ? pal.capsule_warning_border : pal.capsule_border);
        }
        if (use_op) {
            render_target_->PopLayer();
        }
        render_target_->SetTransform(saved);
    }

    void draw_panel(const PanelFrame& panel, const ThemePalette& pal) {
        if (!panel.visible || render_target_.Get() == nullptr || solid_brush_.Get() == nullptr) {
            return;
        }
        const D2D1_POINT_2F origin = {panel.right_dock ? panel.rect.right() : panel.rect.left,
                                      panel.rect.top};
        D2D1_MATRIX_3X2_F saved{};
        render_target_->GetTransform(&saved);
        render_target_->SetTransform(D2D1::Matrix3x2F::Scale(panel.scale_x, panel.scale_y, origin) *
                                     saved);

        ComPtr<ID2D1Layer> op_layer;
        const bool use_op = (panel.opacity < 0.995F) &&
                            SUCCEEDED(render_target_->CreateLayer(&op_layer)) &&
                            op_layer.Get() != nullptr;
        if (use_op) {
            render_target_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr,
                                                            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                            D2D1::IdentityMatrix(), panel.opacity),
                                      op_layer.Get());
        }

        const DipRect card = inset_rect(panel.rect, 0.5F);
        const auto card_rr = to_rr(card, panel.border_radius_dip);
        fill_rr(card, panel.border_radius_dip, pal.panel_bg);
        render_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        render_target_->SetTextRenderingParams(text_rendering_params_.Get());

        ComPtr<ID2D1RoundedRectangleGeometry> clip_g;
        ComPtr<ID2D1Layer> clip_l;
        const bool clipped =
            d2d_factory_.Get() != nullptr &&
            SUCCEEDED(d2d_factory_->CreateRoundedRectangleGeometry(card_rr, &clip_g)) &&
            SUCCEEDED(render_target_->CreateLayer(&clip_l)) && clip_l.Get() != nullptr;
        if (clipped) {
            render_target_->PushLayer(D2D1::LayerParameters(to_rect(card), clip_g.Get()),
                                      clip_l.Get());
        }

        const float hdr_h = panel.header_rect.height - 6.0F;
        const DipRect logo_r{panel.header_rect.left, panel.header_rect.top + (hdr_h * 0.5F) - 8.0F,
                             16.0F, 16.0F};
        draw_app_logo(logo_r);

        constexpr float kRateW = 66.0F;
        const float up_x = panel.pin_button_rect.left - 6.0F - kRateW;
        const float dn_x = up_x - 6.0F - kRateW;
        const float title_x = logo_r.right() + 6.0F;
        draw_text(panel.title_text, title_format_.Get(),
                  {title_x, panel.header_rect.top, std::max(0.0F, dn_x - title_x - 4.0F), hdr_h},
                  pal.title_text, false);
        draw_text(L"\x2193 " + panel.total_download_text, mono_bold_format_.Get(),
                  {dn_x, panel.header_rect.top, kRateW, hdr_h}, to_d2d(panel.download_color), true);
        draw_text(L"\x2191 " + panel.total_upload_text, mono_bold_format_.Get(),
                  {up_x, panel.header_rect.top, kRateW, hdr_h}, to_d2d(panel.upload_color), true);

        auto draw_hdr_btn = [&](DipRect r, SurfaceButtonKind kind, bool active) {
            const bool hov = (panel.hovered_button == kind);
            const bool prs = (panel.pressed_button == kind);
            if (active) {
                fill_rr(r, 6.0F, hov ? pal.primary_button_hover_bg : pal.primary_button_bg);
            } else if (prs || hov) {
                fill_rr(r, 6.0F, prs ? pal.button_pressed_bg : pal.button_hover_bg);
            }
        };
        draw_hdr_btn(panel.pin_button_rect, SurfaceButtonKind::Pin, panel.pinned);
        draw_pin_icon(inset_rect(panel.pin_button_rect, 4.0F), panel.pinned,
                      panel.pinned ? pal.primary_button_fg : pal.button_icon);
        draw_hdr_btn(panel.settings_button_rect, SurfaceButtonKind::Settings, false);
        draw_settings_icon(inset_rect(panel.settings_button_rect, 4.0F), pal.button_icon);

        const float div_y = panel.header_rect.bottom() - 0.5F;
        solid_brush_->SetColor(pal.divider);
        render_target_->DrawLine({panel.header_rect.left, div_y},
                                 {panel.header_rect.right(), div_y}, solid_brush_.Get(), 1.0F);

        if (panel.list_rect.height > 1.0F) {
            render_target_->PushAxisAlignedClip(to_rect(panel.list_rect),
                                                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            if (!panel.connected || panel.rows.empty()) {
                draw_text(panel.empty_or_status_text, status_format_.Get(), panel.list_rect,
                          panel.warning ? pal.secondary_text : pal.muted_text, false);
            } else {
                constexpr float kColW = 88.0F;
                constexpr float kPadX = 6.0F;
                for (const auto& row : panel.rows) {
                    if (row.opacity <= 0.01F) {
                        continue;
                    }
                    const DipRect rr{panel.list_rect.left, panel.list_rect.top + row.y_dip,
                                     panel.list_rect.width, MonitorSurfaceModel::kAppRowHeightDip};
                    if (rr.bottom() < panel.list_rect.top || rr.top > panel.list_rect.bottom()) {
                        continue;
                    }
                    const float a = std::clamp(row.opacity, 0.0F, 1.0F);
                    if (row.hovered) {
                        fill_rr(rr, 6.0F, with_alpha(pal.row_hover_bg, a));
                    }
                    const float bar_w = std::clamp(row.bar_percent * 0.01F, 0.0F, 1.0F) *
                                        std::max(0.0F, rr.width - (2.0F * kPadX));
                    if (bar_w > 0.5F) {
                        const float dn_w =
                            bar_w * std::clamp(row.download_share_percent * 0.01F, 0.0F, 1.0F);
                        const float up_w = std::max(0.0F, bar_w - dn_w);
                        if (dn_w > 0.25F) {
                            fill_rr({rr.left + kPadX, rr.bottom() - 2.0F, dn_w, 1.5F}, 0.75F,
                                    to_d2d(panel.download_color, 0.55F * a));
                        }
                        if (up_w > 0.25F) {
                            fill_rr({rr.left + kPadX + dn_w, rr.bottom() - 2.0F, up_w, 1.5F}, 0.75F,
                                    to_d2d(panel.upload_color, 0.55F * a));
                        }
                    }
                    const DipRect ico{rr.left + kPadX, rr.top + ((rr.height - 16.0F) * 0.5F), 16.0F,
                                      16.0F};
                    if (ID2D1Bitmap* bmp = resolve_d2d_icon(row.executable_path); bmp != nullptr) {
                        render_target_->DrawBitmap(bmp, to_rect(ico), a,
                                                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    } else {
                        fill_rr(ico, 3.0F, with_alpha(pal.fallback_badge_bg, a));
                        stroke_rr(ico, 3.0F, with_alpha(pal.fallback_badge_border, a));
                        draw_text(row.initial_letter, initial_format_.Get(), ico,
                                  with_alpha(pal.fallback_badge_text, a), false);
                    }
                    const float up_col = rr.right() - kPadX - kColW;
                    const float dn_col = up_col - 4.0F - kColW;
                    const float name_x = ico.right() + 8.0F;
                    draw_text(row.display_name, app_name_format_.Get(),
                              {name_x, rr.top, std::max(0.0F, dn_col - name_x - 4.0F), rr.height},
                              with_alpha(pal.primary_text, a), false);
                    draw_text(row.download_rate_text, mono_medium_format_.Get(),
                              {dn_col, rr.top, kColW, rr.height}, with_alpha(pal.primary_text, a),
                              true);
                    draw_text(row.upload_rate_text, mono_regular_format_.Get(),
                              {up_col, rr.top, kColW, rr.height}, with_alpha(pal.muted_text, a),
                              true);
                }
            }
            render_target_->PopAxisAlignedClip();
        }
        if (clipped) {
            render_target_->PopLayer();
        }
        stroke_rr(card, panel.border_radius_dip, pal.panel_border);
        if (use_op) {
            render_target_->PopLayer();
        }
        render_target_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        render_target_->SetTextRenderingParams(nullptr);
        render_target_->SetTransform(saved);
    }

    bool paint(bool force) {
        if (hwnd_ == nullptr || IsWindow(hwnd_) == FALSE || (!force && !model_.is_dirty())) {
            return false;
        }
        RECT rc{};
        if (GetClientRect(hwnd_, &rc) == FALSE) {
            return false;
        }
        const SurfaceSizePx sz{rc.right - rc.left, rc.bottom - rc.top};
        if (sz.width_px <= 0 || sz.height_px <= 0) {
            return false;
        }
        dpi_ = std::max<std::uint32_t>(96U, GetDpiForWindow(hwnd_));
        const float sc = static_cast<float>(dpi_) / 96.0F;
        const float w_dip = static_cast<float>(sz.width_px) / sc;
        const float h_dip = static_cast<float>(sz.height_px) / sc;
        model_.set_canvas_width_dip(w_dip);
        if (!ensure_render_target() || !ensure_dib(sz)) {
            return false;
        }
        render_target_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
        const MonitorSurfaceFrame frame = model_.build_frame({w_dip, h_dip});
        if (!ensure_text_formats(frame.chinese_locale)) {
            return false;
        }
        ensure_rendering_params();
        const RECT bind_rc{0, 0, sz.width_px, sz.height_px};
        if (FAILED(render_target_->BindDC(mem_dc_, &bind_rc))) {
            return false;
        }
        const ThemePalette pal = palette_for(frame.dark_mode);
        render_target_->BeginDraw();
        render_target_->SetTransform(D2D1::Matrix3x2F::Identity());
        render_target_->Clear(D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.0F));
        draw_capsule(frame.capsule, pal, frame.panel.visible);
        draw_panel(frame.panel, pal);
        const HRESULT hr = render_target_->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            render_target_.Reset();
            solid_brush_.Reset();
            d2d_icon_bitmaps_.clear();
            return false;
        }
        if (FAILED(hr)) {
            return false;
        }
        SIZE wnd_sz{sz.width_px, sz.height_px};
        POINT src_pt{0, 0};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        const ScopedScreenDc screen_dc(GetDC(nullptr));
        if (UpdateLayeredWindow(hwnd_, screen_dc.handle, nullptr, &wnd_sz, mem_dc_, &src_pt, 0,
                                &blend, ULW_ALPHA) != FALSE) {
            model_.clear_dirty();
            return true;
        }
        return false;
    }

    [[nodiscard]] DipPoint px_to_dip(ClientPointPx p) const noexcept {
        const float sc = static_cast<float>(std::max<std::uint32_t>(96U, dpi_)) / 96.0F;
        return {static_cast<float>(p.x_px) / sc, static_cast<float>(p.y_px) / sc};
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
void NativeMonitorSurface::on_traffic_tick(const TrafficTick& tick) {
    impl_->model_.on_traffic_tick(tick);
}
void NativeMonitorSurface::on_ranking_snapshot(const RankingSnapshot& snapshot) {
    impl_->model_.on_ranking_snapshot(snapshot);
}
void NativeMonitorSurface::on_collector_status(const CollectorStatus& status) {
    impl_->model_.on_collector_status(status);
}
void NativeMonitorSurface::on_session_reset(const SessionReset& reset) {
    impl_->model_.on_session_reset(reset);
}
void NativeMonitorSurface::on_window_resized(SurfaceSizePx size) {
    if (size.width_px <= 0 || size.height_px <= 0) {
        return;
    }
    try {
        const float sc = static_cast<float>(std::max<std::uint32_t>(96U, impl_->dpi_)) / 96.0F;
        impl_->model_.set_canvas_width_dip(static_cast<float>(size.width_px) / sc);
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
        if (impl_->model_.advance(elapsed) || impl_->model_.is_dirty()) {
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
