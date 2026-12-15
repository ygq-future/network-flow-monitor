#include "network_flow_monitor/host/surface/native_settings_window.h"

#include "network_flow_monitor/build/dependencies.h"
#include "network_flow_monitor/host/lifecycle/in_process_collector.h"
#include "network_flow_monitor/host/surface/native_icon_cache.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <d2d1.h>
#include <dwrite_3.h>
#include <numbers>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <wrl/client.h>

namespace nfm::host::surface {
namespace {

using Microsoft::WRL::ComPtr;

constexpr float kPad = 12.0F;
constexpr float kCardPadX = 12.0F;
constexpr float kRowH = 46.0F;
constexpr float kHistoryInnerPad = 10.0F;
constexpr float kToggleW = 36.0F;
constexpr float kToggleH = 20.0F;
constexpr float kSliderW = 112.0F;
constexpr float kSliderValW = 48.0F;
constexpr float kSliderUnitlessValW = 22.0F;
constexpr float kSliderGap = 8.0F;
constexpr float kSelectW = 164.0F;
constexpr float kSelectH = 24.0F;
constexpr float kSelectItemH = 26.0F;
constexpr float kColorPopW = 216.0F;
constexpr float kColorPopH = 242.0F;
constexpr float kPopupAnimMs = 140.0F;
constexpr float kBarAnimMs = 200.0F;

struct Palette {
    D2D1_COLOR_F page_bg, header_bg, card_bg, card_border, divider;
    D2D1_COLOR_F seg_bg, seg_border, seg_pill_active_bg, tab_active_bg, tab_active_fg, tab_hover_bg;
    D2D1_COLOR_F text_primary, text_secondary, text_muted;
    D2D1_COLOR_F input_bg, input_border, input_focus_border;
    D2D1_COLOR_F btn_primary_bg, btn_primary_hover, btn_primary_fg;
    D2D1_COLOR_F btn_secondary_bg, btn_secondary_hover, btn_secondary_border;
    D2D1_COLOR_F toggle_off_bg, toggle_off_hover, toggle_off_border, toggle_off_thumb;
    D2D1_COLOR_F slider_track, slider_thumb_bg, slider_thumb_border;
    D2D1_COLOR_F hover_row_bg, selected_row_bg, table_header_bg;
    D2D1_COLOR_F scroll_thumb, shadow;
};

[[nodiscard]] D2D1_COLOR_F c_hex(std::uint32_t rgb, float a = 1.0F) noexcept {
    return D2D1::ColorF(rgb, a);
}
[[nodiscard]] D2D1_COLOR_F c_rgba(RgbaColor c) noexcept {
    return D2D1::ColorF(c.r, c.g, c.b, std::clamp(c.a, 0.0F, 1.0F));
}
[[nodiscard]] D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float mul) noexcept {
    c.a *= mul;
    return c;
}
struct ColorLerp {
    D2D1_COLOR_F from{};
    D2D1_COLOR_F to{};
    float t{0.0F};
};
[[nodiscard]] D2D1_COLOR_F lerp_color(ColorLerp cl) noexcept {
    const float k = std::clamp(cl.t, 0.0F, 1.0F);
    return D2D1::ColorF(
        cl.from.r + ((cl.to.r - cl.from.r) * k), cl.from.g + ((cl.to.g - cl.from.g) * k),
        cl.from.b + ((cl.to.b - cl.from.b) * k), cl.from.a + ((cl.to.a - cl.from.a) * k));
}

[[nodiscard]] Palette palette_for(bool dark) noexcept {
    if (dark) {
        return {
            .page_bg = c_hex(0x09090B),
            .header_bg = c_hex(0x18181B),
            .card_bg = c_hex(0x18181B),
            .card_border = c_hex(0x27272A),
            .divider = c_hex(0x27272A, 0.80F),
            .seg_bg = c_hex(0x09090B, 0.65F),
            .seg_border = c_hex(0x27272A),
            .seg_pill_active_bg = c_hex(0x27272A),
            .tab_active_bg = c_hex(0xF4F4F5),
            .tab_active_fg = c_hex(0x09090B),
            .tab_hover_bg = c_hex(0x27272A),
            .text_primary = c_hex(0xF4F4F5),
            .text_secondary = c_hex(0xD4D4D8),
            .text_muted = c_hex(0xA1A1AA),
            .input_bg = c_hex(0x09090B),
            .input_border = c_hex(0x3F3F46),
            .input_focus_border = c_hex(0x71717A),
            .btn_primary_bg = c_hex(0xF4F4F5),
            .btn_primary_hover = c_hex(0xFFFFFF),
            .btn_primary_fg = c_hex(0x09090B),
            .btn_secondary_bg = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.06F),
            .btn_secondary_hover = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.11F),
            .btn_secondary_border = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.12F),
            .toggle_off_bg = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.06F),
            .toggle_off_hover = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.10F),
            .toggle_off_border = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.25F),
            .toggle_off_thumb = c_hex(0xD4D4D8),
            .slider_track = c_hex(0x27272A),
            .slider_thumb_bg = c_hex(0xF4F4F5),
            .slider_thumb_border = c_hex(0x71717A),
            .hover_row_bg = c_hex(0x27272A, 0.70F),
            .selected_row_bg = c_hex(0xF4F4F5, 0.15F),
            .table_header_bg = c_hex(0x18181B, 0.90F),
            .scroll_thumb = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.18F),
            .shadow = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.45F),
        };
    }
    return {
        .page_bg = c_hex(0xFFFFFF),
        .header_bg = c_hex(0xFAFAFA),
        .card_bg = c_hex(0xFAFAFA),
        .card_border = c_hex(0xE4E4E7),
        .divider = c_hex(0xE4E4E7, 0.70F),
        .seg_bg = c_hex(0xE4E4E7, 0.50F),
        .seg_border = c_hex(0xE4E4E7, 0.80F),
        .seg_pill_active_bg = c_hex(0xFFFFFF),
        .tab_active_bg = c_hex(0x18181B),
        .tab_active_fg = c_hex(0xFFFFFF),
        .tab_hover_bg = c_hex(0xE4E4E7, 0.80F),
        .text_primary = c_hex(0x18181B),
        .text_secondary = c_hex(0x3F3F46),
        .text_muted = c_hex(0x71717A),
        .input_bg = c_hex(0xFFFFFF),
        .input_border = c_hex(0xD4D4D8),
        .input_focus_border = c_hex(0xA1A1AA),
        .btn_primary_bg = c_hex(0x18181B),
        .btn_primary_hover = c_hex(0x27272A),
        .btn_primary_fg = c_hex(0xFFFFFF),
        .btn_secondary_bg = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.85F),
        .btn_secondary_hover = c_hex(0xFFFFFF),
        .btn_secondary_border = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.10F),
        .toggle_off_bg = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.06F),
        .toggle_off_hover = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.10F),
        .toggle_off_border = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.25F),
        .toggle_off_thumb = c_hex(0x52525B),
        .slider_track = c_hex(0xE4E4E7),
        .slider_thumb_bg = c_hex(0xFFFFFF),
        .slider_thumb_border = c_hex(0xA1A1AA),
        .hover_row_bg = c_hex(0xF4F4F5),
        .selected_row_bg = c_hex(0x18181B, 0.10F),
        .table_header_bg = c_hex(0xFAFAFA, 0.95F),
        .scroll_thumb = c_hex(0x71717A, 0.30F),
        .shadow = D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.16F),
    };
}

[[nodiscard]] D2D1_RECT_F r_d2d(DipRect rc) noexcept {
    return D2D1::RectF(rc.left, rc.top, rc.right(), rc.bottom());
}
[[nodiscard]] D2D1_ROUNDED_RECT rr_d2d(DipRect rc, float radius) noexcept {
    const float r = std::max(0.0F, std::min({radius, rc.width * 0.5F, rc.height * 0.5F}));
    return D2D1::RoundedRect(r_d2d(rc), r, r);
}
[[nodiscard]] std::string upper_hex(std::string s) {
    for (char& ch : s) {
        if (ch >= 'a' && ch <= 'f') {
            ch = static_cast<char>(ch - ('a' - 'A'));
        }
    }
    return s;
}

enum class ControlKind : std::uint8_t {
    None = 0U,
    TitleDrag,
    CloseButton,
    TabButton,
    Toggle,
    Slider,
    SelectTrigger,
    SelectOption,
    ManageExclusionsBtn,
    ExclusionChipRemove,
    ExclusionInput,
    ExclusionInputClear,
    ExclusionAddBtn,
    ExclusionBrowseBtn,
    ExclusionRefreshBtn,
    ConnectedAppRow,
    UpdateActionBtn,
    ColorPreset,
    ColorPickerTrigger,
    ColorSvCanvas,
    ColorHueBar,
    ColorSwatch,
    ColorHexInput,
    HistoryDimBtn,
    HistoryGranularityBtn,
    HistoryScaleBtn,
    HistoryRefreshBtn,
    HistoryBackBtn,
    HistoryBreadcrumb,
    HistorySearchInput,
    HistorySearchClear,
    HistorySortHeader,
    HistoryRow,
};

enum class FocusInput : std::uint8_t {
    None = 0U,
    Exclusion,
    HistorySearch,
    ColorHex
};
enum class OpenSelectKind : std::uint8_t {
    None = 0U,
    Theme,
    Language
};
enum class OpenColorKind : std::uint8_t {
    None = 0U,
    Download,
    Upload
};

struct HitZone {
    DipRect rect{};
    ControlKind kind{ControlKind::None};
    int id{0};
    std::string payload;
    bool disabled{false};
};

struct SliderSpec {
    int id{0}, min_val{0}, max_val{100}, step{1}, current_val{0};
    std::wstring_view unit;
};

struct BoxColors {
    D2D1_COLOR_F fill;
    D2D1_COLOR_F border;
};

struct ButtonSpec {
    DipRect rc{};
    std::wstring_view label;
    bool primary{false};
    bool disabled{false};
    ControlKind kind{ControlKind::None};
    int id{0};
    float spin_deg{-1.0F};
};

struct RowShellSpec {
    DipRect rc{};
    std::wstring_view title;
    std::wstring_view desc;
    float right_reserved_w{0.0F};
    bool divider{true};
};

struct TextInputSpec {
    DipRect rc{};
    std::string_view value;
    std::wstring_view placeholder;
    FocusInput focus_id{FocusInput::None};
    ControlKind input_kind{ControlKind::None};
    ControlKind clear_kind{ControlKind::None};
};

struct TabLayout {
    float width{520.0F};
    float top_y{0.0F};
};

struct LineSeg {
    DipPoint a{};
    DipPoint b{};
};

[[nodiscard]] std::string clipboard_utf8_text(HWND hwnd) {
    if (::OpenClipboard(hwnd) == FALSE) {
        return {};
    }
    std::string result;
    if (HANDLE data = ::GetClipboardData(CF_UNICODETEXT); data != nullptr) {
        if (const auto* wide = static_cast<const wchar_t*>(::GlobalLock(data)); wide != nullptr) {
            result = wide_to_utf8(wide);
            ::GlobalUnlock(data);
        }
    }
    ::CloseClipboard();
    return result;
}

} // namespace

struct NativeSettingsWindow::Impl {
    SettingsWindowCallbacks callbacks;
    SettingsViewModel vm;

    HWND hwnd{nullptr};
    ComPtr<ID2D1Factory> d2d_factory;
    ComPtr<IDWriteFactory> dwrite_factory;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<ID2D1SolidColorBrush> brush;
    ComPtr<IDWriteTextFormat> fmt_title, fmt_label, fmt_desc, fmt_small;
    ComPtr<IDWriteTextFormat> fmt_mono, fmt_mono_bold, fmt_micro;

    NativeIconCache icon_cache;
    std::unordered_map<std::string, ComPtr<ID2D1Bitmap>> d2d_icons;
    std::unordered_map<std::string, AnimatedFloat> history_bar_anims;
    std::vector<HitZone> zones, overlay_zones;
    std::string hovered_payload;
    std::string picker_hex_draft;

    std::uint32_t dpi{96U};
    int width_px{520}, height_px{400}, desired_height_dip{380};
    float main_scroll_dip{0.0F}, connected_scroll_dip{0.0F}, history_scroll_dip{0.0F};
    int hovered_id{-1};
    float caret_blink_ms{0.0F};
    int dragging_slider_id{-1};

    DipPoint pointer_dip{-1000.0F, -1000.0F};
    HsvColor picker_hsv{};
    DipRect connected_list_viewport{}, history_body_viewport{};
    DipRect dragging_slider_rect{};
    DipRect color_sv_rect{}, color_hue_rect{};
    DipRect open_select_trigger{};
    DipRect open_color_trigger{};
    AnimatedFloat select_anim{0.0F};
    AnimatedFloat color_anim{0.0F};

    ControlKind hovered_kind{ControlKind::None};
    FocusInput focused_input{FocusInput::None};
    OpenSelectKind open_select{OpenSelectKind::None};
    OpenColorKind open_color{OpenColorKind::None};
    bool fonts_chinese{false}, fonts_ready{false};
    bool dragging_sv{false}, dragging_hue{false};
    bool dirty{true};

    explicit Impl(SettingsWindowCallbacks cbs) : callbacks(std::move(cbs)) {}

    [[nodiscard]] float scale() const noexcept {
        return static_cast<float>(std::max<std::uint32_t>(96U, dpi)) / 96.0F;
    }
    [[nodiscard]] DipSize viewport_dip() const noexcept {
        return {.width = std::max(320.0F, static_cast<float>(width_px) / scale()),
                .height = std::max(120.0F, static_cast<float>(height_px) / scale())};
    }
    void invalidate() noexcept {
        dirty = true;
        if (hwnd != nullptr && ::IsWindow(hwnd) != FALSE) {
            ::InvalidateRect(hwnd, nullptr, FALSE);
        }
    }

    // Compact D2D drawing primitives
    void fill_r(DipRect rc, D2D1_COLOR_F col) const noexcept {
        brush->SetColor(col);
        rt->FillRectangle(r_d2d(rc), brush.Get());
    }
    void fill_rr(DipRect rc, float r, D2D1_COLOR_F col) const noexcept {
        brush->SetColor(col);
        rt->FillRoundedRectangle(rr_d2d(rc, r), brush.Get());
    }
    void stroke_rr(DipRect rc, float r, D2D1_COLOR_F col, float w = 1.0F) const noexcept {
        brush->SetColor(col);
        rt->DrawRoundedRectangle(rr_d2d(rc, r), brush.Get(), w);
    }
    void box_rr(DipRect rc, float r, BoxColors cols, float stroke = 1.0F) const noexcept {
        fill_rr(rc, r, cols.fill);
        stroke_rr(rc, r, cols.border, stroke);
    }
    void line(LineSeg seg, D2D1_COLOR_F col, float w = 1.0F) const noexcept {
        brush->SetColor(col);
        rt->DrawLine(D2D1::Point2F(seg.a.x, seg.a.y), D2D1::Point2F(seg.b.x, seg.b.y), brush.Get(),
                     w);
    }
    void fill_dot(DipPoint c, float r, D2D1_COLOR_F col) const noexcept {
        brush->SetColor(col);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x, c.y), r, r), brush.Get());
    }
    void stroke_dot(DipPoint c, float r, D2D1_COLOR_F col, float w = 1.0F) const noexcept {
        brush->SetColor(col);
        rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(c.x, c.y), r, r), brush.Get(), w);
    }
    void grad_rr(DipRect rc, float r, std::span<const D2D1_GRADIENT_STOP> stops,
                 bool horizontal) const {
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> gb;
        const auto p0 = D2D1::Point2F(rc.left, rc.top);
        const auto p1 =
            horizontal ? D2D1::Point2F(rc.right(), rc.top) : D2D1::Point2F(rc.left, rc.bottom());
        if (SUCCEEDED(rt->CreateGradientStopCollection(stops.data(),
                                                       static_cast<UINT32>(stops.size()), &coll)) &&
            SUCCEEDED(rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1),
                                                    coll.Get(), &gb))) {
            rt->FillRoundedRectangle(rr_d2d(rc, r), gb.Get());
        }
    }

    // Crisp vector glyphs
    void icon_x(DipRect rc, D2D1_COLOR_F col, float stroke = 1.4F) const noexcept {
        const float cx = rc.left + (rc.width * 0.5F);
        const float cy = rc.top + (rc.height * 0.5F);
        const float r = std::min(rc.width, rc.height) * 0.28F;
        line({.a = {cx - r, cy - r}, .b = {cx + r, cy + r}}, col, stroke);
        line({.a = {cx + r, cy - r}, .b = {cx - r, cy + r}}, col, stroke);
    }
    void icon_chevron(DipRect rc, D2D1_COLOR_F col, int dir) const noexcept {
        const float cx = rc.left + (rc.width * 0.5F);
        const float cy = rc.top + (rc.height * 0.5F);
        const float s = std::min(rc.width, rc.height) * 0.24F;
        const float k = s * 0.45F;
        const float p = s * 0.55F;
        if (dir == 0) {
            line({.a = {cx - s, cy - k}, .b = {cx, cy + p}}, col, 1.4F);
            line({.a = {cx, cy + p}, .b = {cx + s, cy - k}}, col, 1.4F);
        } else if (dir == 1) {
            line({.a = {cx - s, cy + k}, .b = {cx, cy - p}}, col, 1.4F);
            line({.a = {cx, cy - p}, .b = {cx + s, cy + k}}, col, 1.4F);
        } else if (dir == 2) {
            line({.a = {cx + k, cy - s}, .b = {cx - p, cy}}, col, 1.4F);
            line({.a = {cx - p, cy}, .b = {cx + k, cy + s}}, col, 1.4F);
        } else {
            line({.a = {cx - k, cy - s}, .b = {cx + p, cy}}, col, 1.4F);
            line({.a = {cx + p, cy}, .b = {cx - k, cy + s}}, col, 1.4F);
        }
    }
    void icon_check(DipRect rc, D2D1_COLOR_F col) const noexcept {
        const float cx = rc.left + (rc.width * 0.5F);
        const float cy = rc.top + (rc.height * 0.5F);
        const float s = std::min(rc.width, rc.height) * 0.30F;
        line({.a = {cx - s, cy + (s * 0.05F)}, .b = {cx - (s * 0.25F), cy + (s * 0.80F)}}, col,
             1.6F);
        line({.a = {cx - (s * 0.25F), cy + (s * 0.80F)}, .b = {cx + s, cy - (s * 0.70F)}}, col,
             1.6F);
    }
    void icon_search(DipRect rc, D2D1_COLOR_F col) const noexcept {
        const float cx = rc.left + (rc.width * 0.44F);
        const float cy = rc.top + (rc.height * 0.44F);
        const float r = std::min(rc.width, rc.height) * 0.27F;
        stroke_dot({cx, cy}, r, col, 1.3F);
        line({.a = {cx + (r * 0.72F), cy + (r * 0.72F)},
              .b = {rc.right() - 2.0F, rc.bottom() - 2.0F}},
             col, 1.4F);
    }
    void icon_app_logo(DipRect rc) const noexcept {
        box_rr(rc, rc.width * 0.22F,
               {.fill = c_hex(0x18181B), .border = D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.25F)}, 0.9F);
        const float x1 = rc.left + (rc.width * 0.36F);
        const float x2 = rc.left + (rc.width * 0.64F);
        const float top = rc.top + (rc.height * 0.26F);
        const float bot = rc.top + (rc.height * 0.72F);
        const auto dl = c_hex(0xF4F4F5);
        const auto ul = c_hex(0xA1A1AA);
        line({.a = {x1, top}, .b = {x1, bot}}, dl, 1.5F);
        line({.a = {x1 - 2.2F, bot - 2.2F}, .b = {x1, bot + 0.3F}}, dl, 1.4F);
        line({.a = {x1 + 2.2F, bot - 2.2F}, .b = {x1, bot + 0.3F}}, dl, 1.4F);
        line({.a = {x2, bot}, .b = {x2, top}}, ul, 1.5F);
        line({.a = {x2 - 2.2F, top + 2.2F}, .b = {x2, top - 0.3F}}, ul, 1.4F);
        line({.a = {x2 + 2.2F, top + 2.2F}, .b = {x2, top - 0.3F}}, ul, 1.4F);
    }
    void icon_tab(DipRect rc, SettingsTab tab, D2D1_COLOR_F col) const noexcept {
        const float l = rc.left + 1.5F;
        const float r = rc.right() - 1.5F;
        const float t = rc.top + 1.5F;
        const float b = rc.bottom() - 1.5F;
        const float mid = (t + b) * 0.5F;
        switch (tab) {
        case SettingsTab::General:
            line({.a = {l, t + 1.5F}, .b = {r, t + 1.5F}}, col, 1.2F);
            line({.a = {l, mid}, .b = {r, mid}}, col, 1.2F);
            line({.a = {l, b - 1.5F}, .b = {r, b - 1.5F}}, col, 1.2F);
            fill_dot({l + 3.0F, t + 1.5F}, 1.4F, col);
            fill_dot({r - 3.0F, mid}, 1.4F, col);
            fill_dot({l + 4.0F, b - 1.5F}, 1.4F, col);
            break;
        case SettingsTab::Capsule:
            stroke_rr({l + 1.0F, t, r - l - 2.0F, (b - t) * 0.55F}, 2.0F, col, 1.2F);
            line({.a = {l + 1.5F, b - 2.0F}, .b = {r - 1.5F, b - 2.0F}}, col, 1.2F);
            break;
        case SettingsTab::Taskbar:
            stroke_rr({l, t, r - l, b - t}, 1.8F, col, 1.2F);
            line({.a = {l, t + 3.0F}, .b = {r, t + 3.0F}}, col, 1.1F);
            break;
        case SettingsTab::History:
            line({.a = {l + 1.5F, b}, .b = {l + 1.5F, mid + 1.0F}}, col, 1.8F);
            line({.a = {(l + r) * 0.5F, b}, .b = {(l + r) * 0.5F, t + 1.0F}}, col, 1.8F);
            line({.a = {r - 1.5F, b}, .b = {r - 1.5F, mid - 1.5F}}, col, 1.8F);
            break;
        }
    }
    void icon_refresh(DipRect rc, D2D1_COLOR_F col, float angle_deg) const noexcept {
        D2D1::Matrix3x2F saved{};
        rt->GetTransform(&saved);
        const float cx = rc.left + (rc.width * 0.5F);
        const float cy = rc.top + (rc.height * 0.5F);
        if (std::fabs(angle_deg) > 0.1F) {
            rt->SetTransform(D2D1::Matrix3x2F::Rotation(angle_deg, D2D1::Point2F(cx, cy)) * saved);
        }
        const float r = std::min(rc.width, rc.height) * 0.375F;
        constexpr float kDegToRad = std::numbers::pi_v<float> / 180.0F;
        auto pt_at = [&](float deg) noexcept {
            const float rad = deg * kDegToRad;
            return D2D1::Point2F(cx + (r * std::cos(rad)), cy + (r * std::sin(rad)));
        };
        const float sw = 1.2F;
        if (d2d_factory.Get() != nullptr) {
            ComPtr<ID2D1PathGeometry> geom;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(d2d_factory->CreatePathGeometry(&geom)) && SUCCEEDED(geom->Open(&sink))) {
                const auto arc_sz = D2D1::SizeF(r, r);
                // Lucide RefreshCw: top clockwise arc (180 deg -> 325 deg)
                sink->BeginFigure(pt_at(180.0F), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(pt_at(325.0F), arc_sz, 0.0F,
                                              D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                // Bottom clockwise arc (0 deg -> 145 deg)
                sink->BeginFigure(pt_at(0.0F), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddArc(D2D1::ArcSegment(pt_at(145.0F), arc_sz, 0.0F,
                                              D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
                if (SUCCEEDED(sink->Close())) {
                    brush->SetColor(col);
                    rt->DrawGeometry(geom.Get(), brush.Get(), sw);
                }
            }
        }
        const float head = std::max(2.3F, r * 0.56F);
        // Top-right L arrowhead meeting arc tip at 325 deg
        const auto tr = pt_at(325.0F);
        line({.a = {tr.x - head, tr.y}, .b = {tr.x, tr.y}}, col, sw);
        line({.a = {tr.x, tr.y - head}, .b = {tr.x, tr.y}}, col, sw);
        // Bottom-left L arrowhead meeting arc tip at 145 deg
        const auto bl = pt_at(145.0F);
        line({.a = {bl.x + head, bl.y}, .b = {bl.x, bl.y}}, col, sw);
        line({.a = {bl.x, bl.y + head}, .b = {bl.x, bl.y}}, col, sw);
        rt->SetTransform(saved);
    }
    void icon_calendar(DipRect rc, D2D1_COLOR_F col) const noexcept {
        const DipRect b{rc.left + 1.5F, rc.top + 2.5F, rc.width - 3.0F, rc.height - 4.0F};
        stroke_rr(b, 1.8F, col, 1.2F);
        line({.a = {b.left, b.top + 3.2F}, .b = {b.right(), b.top + 3.2F}}, col, 1.1F);
        line({.a = {b.left + 2.8F, b.top - 1.5F}, .b = {b.left + 2.8F, b.top + 1.0F}}, col, 1.2F);
        line({.a = {b.right() - 2.8F, b.top - 1.5F}, .b = {b.right() - 2.8F, b.top + 1.0F}}, col,
             1.2F);
    }

    bool ensure_device_resources() {
        if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
            return false;
        }
        if (d2d_factory.Get() == nullptr &&
            FAILED(
                D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d_factory)))) {
            return false;
        }
        if (dwrite_factory.Get() == nullptr &&
            FAILED(
                DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                    reinterpret_cast<IUnknown**>(dwrite_factory.GetAddressOf())))) {
            return false;
        }
        if (!fonts_ready || fonts_chinese != vm.chinese_locale()) {
            create_text_formats();
        }
        if (rt.Get() == nullptr) {
            auto props = D2D1::RenderTargetProperties();
            props.dpiX = static_cast<float>(dpi);
            props.dpiY = static_cast<float>(dpi);
            const auto sz = D2D1::SizeU(static_cast<UINT32>(std::max(1, width_px)),
                                        static_cast<UINT32>(std::max(1, height_px)));
            if (FAILED(d2d_factory->CreateHwndRenderTarget(
                    props,
                    D2D1::HwndRenderTargetProperties(hwnd, sz, D2D1_PRESENT_OPTIONS_IMMEDIATELY),
                    &rt))) {
                return false;
            }
            rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            if (FAILED(rt->CreateSolidColorBrush(c_hex(0xFFFFFF), &brush))) {
                rt.Reset();
                return false;
            }
            d2d_icons.clear();
        }
        return true;
    }

    void discard_device_resources() noexcept {
        d2d_icons.clear();
        brush.Reset();
        rt.Reset();
    }

    void create_text_formats() {
        const wchar_t* ui = vm.chinese_locale() ? L"Microsoft YaHei UI" : L"Segoe UI Variable Text";
        const wchar_t* loc = vm.chinese_locale() ? L"zh-CN" : L"en-US";
        auto mk = [&](const wchar_t* fam, float sz, DWRITE_FONT_WEIGHT w,
                      DWRITE_TEXT_ALIGNMENT align, ComPtr<IDWriteTextFormat>& out) {
            out.Reset();
            if (SUCCEEDED(
                    dwrite_factory->CreateTextFormat(fam, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                                     DWRITE_FONT_STRETCH_NORMAL, sz, loc, &out))) {
                out->SetTextAlignment(align);
                out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TRIMMING trim{.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER};
                ComPtr<IDWriteInlineObject> ell;
                if (SUCCEEDED(dwrite_factory->CreateEllipsisTrimmingSign(out.Get(), &ell))) {
                    out->SetTrimming(&trim, ell.Get());
                }
            }
        };
        mk(ui, 12.0F, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmt_title);
        mk(ui, 12.0F, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_LEADING, fmt_label);
        mk(ui, 11.0F, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, fmt_desc);
        mk(ui, 11.0F, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER, fmt_small);
        mk(L"Cascadia Mono", 11.0F, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING,
           fmt_mono);
        mk(L"Cascadia Mono", 11.0F, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_TRAILING,
           fmt_mono_bold);
        mk(ui, 10.0F, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, fmt_micro);
        fonts_chinese = vm.chinese_locale();
        fonts_ready = true;
    }

    ID2D1Bitmap* icon_bitmap_for(std::string_view exe_path) {
        if (rt.Get() == nullptr || exe_path.empty()) {
            return nullptr;
        }
        const std::string key = NativeIconCache::normalize_key(exe_path);
        if (const auto it = d2d_icons.find(key); it != d2d_icons.end()) {
            return it->second.Get();
        }
        const auto* bmp = icon_cache.get_or_extract(exe_path);
        if (bmp == nullptr || !bmp->valid()) {
            return nullptr;
        }
        ComPtr<ID2D1Bitmap> d2d_bmp;
        const auto props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(rt->CreateBitmap(D2D1::SizeU(bmp->width, bmp->height), bmp->bgra_pixels.data(),
                                    bmp->width * 4U, props, &d2d_bmp))) {
            return nullptr;
        }
        if (d2d_icons.size() >= NativeIconCache::kMaxEntries) {
            d2d_icons.clear();
        }
        auto* raw = d2d_bmp.Get();
        d2d_icons.emplace(key, std::move(d2d_bmp));
        return raw;
    }

    void draw_text(std::wstring_view text, DipRect rc, IDWriteTextFormat* fmt, D2D1_COLOR_F col,
                   DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) const noexcept {
        if (rt.Get() == nullptr || brush.Get() == nullptr || fmt == nullptr || text.empty() ||
            rc.width <= 0.0F || rc.height <= 0.0F) {
            return;
        }
        const auto prev = fmt->GetTextAlignment();
        if (prev != align) {
            fmt->SetTextAlignment(align);
        }
        brush->SetColor(col);
        rt->DrawText(text.data(), static_cast<UINT32>(text.size()), fmt, r_d2d(rc), brush.Get(),
                     D2D1_DRAW_TEXT_OPTIONS_CLIP);
        if (prev != align) {
            fmt->SetTextAlignment(prev);
        }
    }

    [[nodiscard]] bool is_hovered(ControlKind kind, int id = 0,
                                  std::string_view payload = {}) const noexcept {
        return hovered_kind == kind && hovered_id == id &&
               (payload.empty() || hovered_payload == payload);
    }

    void sync_history_bar_anims(bool immediate) {
        for (const auto& row : vm.history_view().rows) {
            auto& anim = history_bar_anims[row.id];
            if (immediate || vm.reduced_motion()) {
                anim.snap(row.fill_percent);
            } else if (std::fabs(anim.target() - row.fill_percent) > 0.1F) {
                anim.animate_to({.target = row.fill_percent,
                                 .duration_ms = kBarAnimMs,
                                 .curve = kEasePanelOut});
            }
        }
    }

    void refresh_history_ui(bool reset_scroll = true) {
        if (reset_scroll) {
            history_scroll_dip = 0.0F;
        }
        sync_history_bar_anims(false);
        notify_desired_height();
        invalidate();
    }

    [[nodiscard]] float exclusion_subpanel_height() const noexcept {
        if (!vm.is_exclusion_panel_open()) {
            return 0.0F;
        }
        const auto& excl = vm.config().ranking.excluded_programs;
        const auto apps = vm.filtered_connected_apps();
        const float chips_h =
            excl.empty() ? 0.0F : (24.0F * std::ceil(static_cast<float>(excl.size()) / 3.0F));
        const float list_h =
            apps.empty() ? 38.0F : std::min(144.0F, static_cast<float>(apps.size()) * 24.0F);
        return 8.0F + 16.0F + chips_h + 30.0F + list_h + 12.0F;
    }

    [[nodiscard]] float measure_text_width(std::wstring_view text, IDWriteTextFormat* fmt,
                                           float max_w) const noexcept {
        if (dwrite_factory.Get() == nullptr || fmt == nullptr || text.empty() || max_w <= 0.0F) {
            return 0.0F;
        }
        ComPtr<IDWriteTextLayout> layout;
        DWRITE_TEXT_METRICS m{};
        if (SUCCEEDED(dwrite_factory->CreateTextLayout(
                text.data(), static_cast<UINT32>(text.size()), fmt, max_w, 32.0F, &layout)) &&
            SUCCEEDED(layout->GetMetrics(&m))) {
            return m.widthIncludingTrailingWhitespace;
        }
        return 0.0F;
    }

    [[nodiscard]] float compute_content_height_dip() const noexcept {
        switch (vm.active_tab()) {
        case SettingsTab::General:
            return (kPad * 2.0F) + (kRowH * 6.0F) + exclusion_subpanel_height();
        case SettingsTab::Capsule:
            return (kPad * 2.0F) + (kRowH * 10.0F);
        case SettingsTab::Taskbar:
            return (kPad * 2.0F) + (kRowH * 8.0F);
        case SettingsTab::History: {
            const auto& rows = vm.history_view().rows;
            const float body_h =
                rows.empty() ? 80.0F : std::min(340.0F, static_cast<float>(rows.size()) * 32.0F);
            const float footer_h = rows.empty() ? 0.0F : 28.0F;
            const float card_h = (kHistoryInnerPad * 2.0F) + 100.0F + body_h + footer_h;
            return (kPad * 2.0F) + card_h;
        }
        }
        return kPad * 2.0F;
    }

    [[nodiscard]] float max_main_scroll_dip(float clip_h) const noexcept {
        const float total_h = compute_content_height_dip();
        if ((kHeaderHeightDip + total_h) <= (static_cast<float>(kMaxHeightDip) + 0.5F)) {
            return 0.0F;
        }
        return std::max(0.0F, total_h - clip_h);
    }

    [[nodiscard]] int compute_desired_height_dip() const noexcept {
        return std::clamp(
            static_cast<int>(std::ceil(kHeaderHeightDip + compute_content_height_dip())),
            kMinHeightDip, kMaxHeightDip);
    }

    void notify_desired_height() {
        if (const int next_h = compute_desired_height_dip(); next_h != desired_height_dip) {
            desired_height_dip = next_h;
            if (callbacks.on_desired_height_changed) {
                callbacks.on_desired_height_changed(desired_height_dip);
            }
        }
    }

    void emit_config_change(const config::AppConfig& next) {
        vm.set_config(next);
        if (callbacks.on_config_changed) {
            callbacks.on_config_changed(next);
        }
        notify_desired_height();
        invalidate();
    }

    [[nodiscard]] std::string current_color_hex(OpenColorKind kind) const {
        const auto& fl = vm.config().floating;
        const std::string_view raw = (kind == OpenColorKind::Download)
                                         ? std::string_view{fl.download_color_hex.data()}
                                         : std::string_view{fl.upload_color_hex.data()};
        if (const auto norm = normalize_hex_color(raw); norm.has_value()) {
            return *norm;
        }
        return std::string{(kind == OpenColorKind::Download) ? config::kDefaultDownloadColorHex
                                                             : config::kDefaultUploadColorHex};
    }

    void set_color_hex(OpenColorKind kind, std::string_view hex) {
        const auto norm = normalize_hex_color(hex);
        if (!norm.has_value()) {
            return;
        }
        auto next = vm.config();
        auto& dst = (kind == OpenColorKind::Download) ? next.floating.download_color_hex
                                                      : next.floating.upload_color_hex;
        dst.fill('\0');
        std::memcpy(dst.data(), norm->data(), std::min(norm->size(), dst.size() - 1U));
        emit_config_change(next);
    }

    [[nodiscard]] SliderSpec slider_spec_for(int id) const noexcept {
        const auto& c = vm.config();
        const std::array<SliderSpec, 6> kSpecs{{
            {0, config::kMinimumTopN, config::kMaximumTopN, 1, c.ranking.top_n, L""},
            {1, config::kMinimumCapsuleWidthDip, config::kMaximumCapsuleWidthDip, 1,
             c.floating.capsule_width_dip, L"DIP"},
            {2, config::kMinimumCapsuleHeightDip, config::kMaximumCapsuleHeightDip, 1,
             c.floating.capsule_height_dip, L"DIP"},
            {3, config::kMinimumCapsuleEndRoundingDip, config::kMaximumCapsuleEndRoundingDip, 1,
             c.floating.capsule_end_rounding_dip, L"DIP"},
            {4, static_cast<int>(config::kMinimumHoverDelay.count()),
             static_cast<int>(config::kMaximumHoverDelay.count()), 50,
             static_cast<int>(c.interaction.hover_delay.count()), L"ms"},
            {5, static_cast<int>(config::kMinimumDismissDelay.count()),
             static_cast<int>(config::kMaximumDismissDelay.count()), 50,
             static_cast<int>(c.interaction.dismiss_delay.count()), L"ms"},
        }};
        return (id >= 0 && id < 6) ? kSpecs[static_cast<std::size_t>(id)] : SliderSpec{};
    }

    void update_slider_from_x(float x_dip) {
        if (dragging_slider_id < 0 || dragging_slider_rect.width <= 1.0F) {
            return;
        }
        const auto sp = slider_spec_for(dragging_slider_id);
        const float r = std::clamp((x_dip - dragging_slider_rect.left) / dragging_slider_rect.width,
                                   0.0F, 1.0F);
        const float raw =
            static_cast<float>(sp.min_val) + (r * static_cast<float>(sp.max_val - sp.min_val));
        const int val = std::clamp(
            sp.min_val + (static_cast<int>(std::lround((raw - static_cast<float>(sp.min_val)) /
                                                       static_cast<float>(sp.step))) *
                          sp.step),
            sp.min_val, sp.max_val);
        if (val == sp.current_val) {
            return;
        }
        auto next = vm.config();
        switch (dragging_slider_id) {
        case 0:
            next.ranking.top_n = static_cast<std::uint8_t>(val);
            break;
        case 1:
            next.floating.capsule_width_dip = val;
            break;
        case 2:
            next.floating.capsule_height_dip = val;
            break;
        case 3:
            next.floating.capsule_end_rounding_dip = val;
            break;
        case 4:
            next.interaction.hover_delay = std::chrono::milliseconds{val};
            break;
        case 5:
            next.interaction.dismiss_delay = std::chrono::milliseconds{val};
            break;
        default:
            return;
        }
        emit_config_change(next);
    }

    void update_color_from_pointer(DipPoint pt) {
        if (open_color == OpenColorKind::None) {
            return;
        }
        if (dragging_sv && color_sv_rect.width > 1.0F && color_sv_rect.height > 1.0F) {
            picker_hsv.s =
                std::clamp((pt.x - color_sv_rect.left) / color_sv_rect.width, 0.0F, 1.0F);
            picker_hsv.v =
                std::clamp(1.0F - ((pt.y - color_sv_rect.top) / color_sv_rect.height), 0.0F, 1.0F);
        } else if (dragging_hue && color_hue_rect.width > 1.0F) {
            const float ratio =
                std::clamp((pt.x - color_hue_rect.left) / color_hue_rect.width, 0.0F, 1.0F);
            picker_hsv.h = std::min(359.9F, ratio * 360.0F);
        } else {
            return;
        }
        const std::string hex = hsv_to_hex(picker_hsv);
        picker_hex_draft = hex.substr(1U);
        set_color_hex(open_color, hex);
    }

    void toggle_setting_by_index(int index) {
        auto next = vm.config();
        const std::array<bool*, 12> bools{
            &next.startup.ui_at_login,
            &next.floating.auto_hide_enabled,
            &next.floating.ignore_hover_when_fullscreen,
            &next.floating.hide_capsule_when_fullscreen,
            &next.display.show_taskbar_monitor,
            &next.display.show_taskbar_speed,
            &next.display.show_taskbar_cpu_usage,
            &next.display.show_taskbar_cpu_temp,
            &next.display.show_taskbar_cpu_power,
            &next.display.show_taskbar_memory_usage,
            &next.display.show_taskbar_gpu_usage,
            &next.display.show_taskbar_gpu_memory,
        };
        if (index == 1) {
            next.floating.capsule_rate_mapping =
                (next.floating.capsule_rate_mapping == config::CapsuleRateMapping::Logarithmic)
                    ? config::CapsuleRateMapping::Linear
                    : config::CapsuleRateMapping::Logarithmic;
        } else {
            const int mapped = (index == 0) ? 0 : (index - 1);
            if (mapped < 0 || mapped >= 12) {
                return;
            }
            bool* target = bools[static_cast<std::size_t>(mapped)];
            *target = !(*target);
        }
        emit_config_change(next);
    }

    // Reusable UI widgets
    void draw_toggle(DipRect rc, int toggle_id, bool disabled, const Palette& p) {
        const float a = disabled ? 0.45F : 1.0F;
        const float prog = vm.toggle_progress(static_cast<std::size_t>(toggle_id));
        const bool hov = !disabled && is_hovered(ControlKind::Toggle, toggle_id);
        box_rr(
            rc, kToggleH * 0.5F,
            {.fill = with_alpha(
                 lerp_color({hov ? p.toggle_off_hover : p.toggle_off_bg, p.btn_primary_bg, prog}),
                 a),
             .border = with_alpha(lerp_color({p.toggle_off_border, p.btn_primary_bg, prog}), a)});
        const float thumb_x =
            rc.left + (rc.height * 0.5F) + (prog * std::max(0.0F, rc.width - rc.height));
        fill_dot({thumb_x, rc.top + (rc.height * 0.5F)}, 7.0F,
                 with_alpha(lerp_color({p.toggle_off_thumb, p.btn_primary_fg, prog}), a));
        zones.push_back(
            {.rect = rc, .kind = ControlKind::Toggle, .id = toggle_id, .disabled = disabled});
    }

    void draw_slider(DipRect slot, int slider_id, const Palette& p) {
        const auto sp = slider_spec_for(slider_id);
        const float val_w = sp.unit.empty() ? kSliderUnitlessValW : kSliderValW;
        const DipRect hit{slot.right() - val_w - kSliderGap - kSliderW,
                          slot.top + ((slot.height - 20.0F) * 0.5F), kSliderW, 20.0F};
        const float pct = std::clamp(static_cast<float>(sp.current_val - sp.min_val) /
                                         static_cast<float>(std::max(1, sp.max_val - sp.min_val)),
                                     0.0F, 1.0F);
        const float cy = hit.top + (hit.height * 0.5F);
        fill_rr({hit.left, cy - 2.0F, hit.width, 4.0F}, 2.0F, p.slider_track);
        if (pct > 0.0F) {
            fill_rr({hit.left, cy - 2.0F, hit.width * pct, 4.0F}, 2.0F, p.btn_primary_bg);
        }
        const float tr =
            (dragging_slider_id == slider_id || is_hovered(ControlKind::Slider, slider_id)) ? 6.6F
                                                                                            : 6.0F;
        const DipPoint c{hit.left + (hit.width * pct), cy};
        fill_dot(c, tr, p.slider_thumb_bg);
        stroke_dot(c, tr, p.slider_thumb_border);

        std::wstring val = std::to_wstring(sp.current_val);
        if (!sp.unit.empty()) {
            val.push_back(L' ');
            val.append(sp.unit);
        }
        draw_text(val, {hit.right() + kSliderGap, slot.top, val_w, slot.height}, fmt_mono.Get(),
                  p.text_secondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        zones.push_back({.rect = hit, .kind = ControlKind::Slider, .id = slider_id});
    }

    void draw_select_trigger(DipRect rc, int id, std::wstring_view label, bool open,
                             const Palette& p) {
        const bool hov = is_hovered(ControlKind::SelectTrigger, id);
        box_rr(rc, 4.0F,
               {.fill = hov ? p.hover_row_bg : p.input_bg,
                .border = (hov || open) ? p.input_focus_border : p.input_border});
        draw_text(label, {rc.left + 8.0F, rc.top, rc.width - 26.0F, rc.height}, fmt_label.Get(),
                  p.text_primary);
        icon_chevron({rc.right() - 20.0F, rc.top + 5.0F, 14.0F, 14.0F}, p.text_muted, open ? 1 : 0);
        zones.push_back({.rect = rc, .kind = ControlKind::SelectTrigger, .id = id});
    }

    void draw_button(const ButtonSpec& b, const Palette& p) {
        const bool hov = !b.disabled && is_hovered(b.kind, b.id);
        const float a = b.disabled ? 0.45F : 1.0F;
        const auto base_bg = [&]() noexcept {
            if (b.primary) {
                return hov ? p.btn_primary_hover : p.btn_primary_bg;
            }
            return hov ? p.btn_secondary_hover : p.btn_secondary_bg;
        }();
        const auto bg = with_alpha(base_bg, a);
        const auto fg = with_alpha(b.primary ? p.btn_primary_fg : p.text_primary, a);
        fill_rr(b.rc, 5.0F, bg);
        if (!b.primary) {
            stroke_rr(b.rc, 5.0F, with_alpha(p.btn_secondary_border, a));
        }
        if (b.spin_deg >= 0.0F) {
            icon_refresh({b.rc.left + 6.0F, b.rc.top + 6.0F, 12.0F, 12.0F}, fg, b.spin_deg);
            draw_text(b.label, {b.rc.left + 20.0F, b.rc.top, b.rc.width - 24.0F, b.rc.height},
                      fmt_small.Get(), fg, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            draw_text(b.label, b.rc, fmt_small.Get(), fg, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        zones.push_back({.rect = b.rc, .kind = b.kind, .id = b.id, .disabled = b.disabled});
    }

    void draw_row_shell(const RowShellSpec& r, const Palette& p) const noexcept {
        if (r.divider) {
            line({.a = {r.rc.left, r.rc.top}, .b = {r.rc.right(), r.rc.top}}, p.divider);
        }
        const float tw = std::max(80.0F, r.rc.width - r.right_reserved_w - 12.0F);
        draw_text(r.title, {r.rc.left, r.rc.top + 6.0F, tw, 17.0F}, fmt_label.Get(),
                  p.text_primary);
        if (!r.desc.empty()) {
            draw_text(r.desc, {r.rc.left, r.rc.top + 23.0F, tw, 17.0F}, fmt_desc.Get(),
                      p.text_muted);
        }
    }

    void draw_text_input(const TextInputSpec& in, const Palette& p) {
        const bool focused = (focused_input == in.focus_id);
        box_rr(in.rc, 5.0F,
               {.fill = p.input_bg, .border = focused ? p.input_focus_border : p.input_border});
        icon_search({in.rc.left + 7.0F, in.rc.top + ((in.rc.height - 12.0F) * 0.5F), 12.0F, 12.0F},
                    p.text_muted);
        const DipRect trc{in.rc.left + 24.0F, in.rc.top, in.rc.width - 46.0F, in.rc.height};
        const std::wstring wval = in.value.empty() ? std::wstring{} : utf8_to_wide(in.value);
        draw_text(in.value.empty() ? in.placeholder : std::wstring_view{wval}, trc, fmt_desc.Get(),
                  in.value.empty() ? p.text_muted : p.text_primary);
        if (focused && std::fmod(caret_blink_ms, 1000.0F) < 550.0F) {
            float cx = trc.left;
            if (!wval.empty() && dwrite_factory.Get() != nullptr && fmt_desc.Get() != nullptr) {
                ComPtr<IDWriteTextLayout> layout;
                DWRITE_TEXT_METRICS m{};
                if (SUCCEEDED(dwrite_factory->CreateTextLayout(
                        wval.c_str(), static_cast<UINT32>(wval.size()), fmt_desc.Get(), trc.width,
                        trc.height, &layout)) &&
                    SUCCEEDED(layout->GetMetrics(&m))) {
                    cx = std::min(trc.right() - 1.0F, trc.left + m.width + 1.0F);
                }
            }
            line({.a = {cx, in.rc.top + 5.0F}, .b = {cx, in.rc.bottom() - 5.0F}}, p.text_primary);
        }
        zones.push_back({.rect = in.rc, .kind = in.input_kind});
        if (!in.value.empty()) {
            const DipRect crc{in.rc.right() - 20.0F, in.rc.top + ((in.rc.height - 16.0F) * 0.5F),
                              16.0F, 16.0F};
            icon_x(crc, p.text_muted);
            zones.push_back({.rect = crc, .kind = in.clear_kind});
        }
    }

    // Section painters
    void paint_header(float w, const Palette& p) {
        const bool zh = vm.chinese_locale();
        const DipRect hdr{0.0F, 0.0F, w, kHeaderHeightDip};
        fill_r(hdr, p.header_bg);
        line({.a = {0.0F, kHeaderHeightDip - 0.5F}, .b = {w, kHeaderHeightDip - 0.5F}},
             p.card_border);
        zones.push_back({.rect = hdr, .kind = ControlKind::TitleDrag});

        icon_app_logo({12.0F, 10.0F, 16.0F, 16.0F});
        draw_text(settings_text(zh, "settings.title"), {35.0F, 0.0F, 68.0F, kHeaderHeightDip},
                  fmt_title.Get(), p.text_primary);

        constexpr std::array<SettingsTab, 4> kTabs{SettingsTab::General, SettingsTab::Capsule,
                                                   SettingsTab::Taskbar, SettingsTab::History};
        constexpr std::array<std::string_view, 4> kKeys{"settings.general", "settings.capsule",
                                                        "settings.taskbar", "settings.history"};
        const std::array<float, 4> widths = zh ? std::array<float, 4>{54.0F, 74.0F, 84.0F, 74.0F}
                                               : std::array<float, 4>{68.0F, 70.0F, 112.0F, 102.0F};
        const float seg_w = 10.0F + widths[0] + widths[1] + widths[2] + widths[3];
        const float seg_x = std::max(102.0F, (w - seg_w) * 0.5F);
        box_rr({seg_x, 4.0F, seg_w, 28.0F}, 6.0F, {.fill = p.seg_bg, .border = p.seg_border});

        float tx = seg_x + 2.0F;
        for (std::size_t i = 0U; i < 4U; ++i) {
            const DipRect trc{tx, 6.0F, widths[i], 24.0F};
            const bool active = (vm.active_tab() == kTabs[i]);
            const bool hov = is_hovered(ControlKind::TabButton, static_cast<int>(i));
            if (active || hov) {
                fill_rr(trc, 5.0F, active ? p.tab_active_bg : p.tab_hover_bg);
            }
            D2D1_COLOR_F fg = p.text_muted;
            if (active) {
                fg = p.tab_active_fg;
            } else if (hov) {
                fg = p.text_primary;
            }
            icon_tab({trc.left + 6.0F, trc.top + 6.0F, 12.0F, 12.0F}, kTabs[i], fg);
            draw_text(settings_text(zh, kKeys[i]),
                      {trc.left + 21.0F, trc.top, trc.width - 25.0F, trc.height}, fmt_small.Get(),
                      fg);
            zones.push_back(
                {.rect = trc, .kind = ControlKind::TabButton, .id = static_cast<int>(i)});
            tx += widths[i] + 2.0F;
        }

        const DipRect close_rc{w - 36.0F, 6.0F, 24.0F, 24.0F};
        const bool chov = is_hovered(ControlKind::CloseButton);
        if (chov) {
            fill_rr(close_rc, 6.0F, p.tab_hover_bg);
        }
        icon_x({close_rc.left + 5.0F, close_rc.top + 5.0F, 14.0F, 14.0F},
               chov ? p.text_primary : p.text_muted, 1.35F);
        zones.push_back({.rect = close_rc, .kind = ControlKind::CloseButton});
    }

    void paint_general_tab(TabLayout lay, const Palette& p) {
        const bool zh = vm.chinese_locale();
        const auto& cfg = vm.config();
        const float card_w = lay.width - (kPad * 2.0F);
        const float ix = kPad + kCardPadX;
        const float iw = card_w - (kCardPadX * 2.0F);
        const float excl_h = exclusion_subpanel_height();
        const float card_h = (kRowH * 6.0F) + excl_h;
        box_rr({kPad, lay.top_y, card_w, card_h}, 6.0F,
               {.fill = p.card_bg, .border = p.card_border});

        float y = lay.top_y;
        // 1. Startup
        draw_row_shell({{ix, y, iw, kRowH},
                        settings_text(zh, "settings.launchAtStartup"),
                        settings_text(zh, "settings.launchAtStartupDesc"),
                        kToggleW,
                        false},
                       p);
        draw_toggle({ix + iw - kToggleW, y + ((kRowH - kToggleH) * 0.5F), kToggleW, kToggleH}, 0,
                    false, p);
        y += kRowH;

        // 2. Theme & 3. Language selects
        const std::array<std::string_view, 3> kThemeLbls{
            "settings.themeSystem", "settings.themeLight", "settings.themeDark"};
        const std::array<std::string_view, 3> kLangLbls{
            "settings.langSystem", "settings.langEnglish", "settings.langChinese"};
        struct SelectRowSpec {
            std::string_view title_key;
            std::string_view desc_key;
            int id;
            OpenSelectKind kind;
            std::string_view val_key;
        };
        auto paint_sel_row = [&](const SelectRowSpec& spec) {
            draw_row_shell({{ix, y, iw, kRowH},
                            settings_text(zh, spec.title_key),
                            settings_text(zh, spec.desc_key),
                            kSelectW,
                            true},
                           p);
            const DipRect trig{ix + iw - kSelectW, y + ((kRowH - kSelectH) * 0.5F), kSelectW,
                               kSelectH};
            draw_select_trigger(trig, spec.id, settings_text(zh, spec.val_key),
                                open_select == spec.kind, p);
            if (open_select == spec.kind) {
                open_select_trigger = trig;
            }
            y += kRowH;
        };
        paint_sel_row({"settings.theme", "settings.themeDesc", 0, OpenSelectKind::Theme,
                       kThemeLbls[static_cast<std::size_t>(cfg.appearance.theme)]});
        paint_sel_row({"settings.language", "settings.languageDesc", 1, OpenSelectKind::Language,
                       kLangLbls[static_cast<std::size_t>(cfg.appearance.language)]});

        // 4. Top N slider
        draw_row_shell({{ix, y, iw, kRowH},
                        settings_text(zh, "settings.topN"),
                        settings_text(zh, "settings.topNDesc"),
                        kSliderW + kSliderUnitlessValW + kSliderGap,
                        true},
                       p);
        draw_slider({ix, y, iw, kRowH}, 0, p);
        y += kRowH;

        // 5. Excluded Programs
        const auto& excl = cfg.ranking.excluded_programs;
        const float manage_w = zh ? 96.0F : 122.0F;
        const std::wstring_view excl_title = settings_text(zh, "settings.excludedPrograms");
        draw_row_shell({{ix, y, iw, kRowH},
                        excl_title,
                        settings_text(zh, "settings.excludedProgramsDesc"),
                        manage_w + 26.0F,
                        true},
                       p);
        const std::wstring excl_count = std::to_wstring(excl.size());
        const float title_w = measure_text_width(excl_title, fmt_label.Get(), iw);
        const float badge_w =
            std::max(18.0F, measure_text_width(excl_count, fmt_micro.Get(), 40.0F) + 10.0F);
        const DipRect badge{ix + title_w + 6.0F, y + 6.5F, badge_w, 16.0F};
        box_rr(badge, 4.0F, {.fill = p.btn_secondary_bg, .border = p.btn_secondary_border});
        draw_text(excl_count, badge, fmt_micro.Get(), p.text_secondary,
                  DWRITE_TEXT_ALIGNMENT_CENTER);
        const DipRect mbtn{ix + iw - manage_w, y + ((kRowH - 24.0F) * 0.5F), manage_w, 24.0F};
        draw_button({.rc = mbtn,
                     .label = settings_text(zh, "settings.excludedProgramsManage"),
                     .kind = ControlKind::ManageExclusionsBtn},
                    p);
        icon_chevron({mbtn.right() - 16.0F, mbtn.top + 6.0F, 12.0F, 12.0F}, p.text_muted,
                     vm.is_exclusion_panel_open() ? 1 : 0);
        y += kRowH;

        if (vm.is_exclusion_panel_open()) {
            const auto apps = vm.filtered_connected_apps();
            const DipRect sub{ix, y + 4.0F, iw, excl_h - 10.0F};
            box_rr(sub, 6.0F, {.fill = p.page_bg, .border = p.card_border});
            float sy = sub.top + 8.0F;
            const float sx = sub.left + 8.0F;
            const float sw = sub.width - 16.0F;

            if (!excl.empty()) {
                float cx = sx;
                for (std::size_t i = 0U; i < excl.size(); ++i) {
                    const float cw =
                        std::min(150.0F, 32.0F + (static_cast<float>(excl[i].size()) * 6.0F));
                    if (cx + cw > sx + sw && cx > sx) {
                        cx = sx;
                        sy += 24.0F;
                    }
                    const DipRect chip{cx, sy, cw, 20.0F};
                    box_rr(chip, 4.0F, {.fill = p.card_bg, .border = p.card_border});
                    draw_text(utf8_to_wide(excl[i]),
                              {chip.left + 6.0F, chip.top, chip.width - 22.0F, 20.0F},
                              fmt_micro.Get(), p.text_secondary);
                    const DipRect rm{chip.right() - 16.0F, chip.top + 2.0F, 14.0F, 16.0F};
                    icon_x(rm, p.text_muted);
                    zones.push_back({.rect = rm,
                                     .kind = ControlKind::ExclusionChipRemove,
                                     .id = static_cast<int>(i),
                                     .payload = excl[i]});
                    cx += cw + 4.0F;
                }
                sy += 26.0F;
            }

            const float add_w = zh ? 44.0F : 46.0F;
            const float brw_w = zh ? 68.0F : 76.0F;
            const float ref_w = zh ? 44.0F : 56.0F;
            const float inp_w = std::max(80.0F, sw - add_w - brw_w - ref_w - 12.0F);
            draw_text_input(
                {.rc = {sx, sy, inp_w, 24.0F},
                 .value = vm.exclusion_input(),
                 .placeholder = settings_text(zh, "settings.excludedProgramsInputPlaceholder"),
                 .focus_id = FocusInput::Exclusion,
                 .input_kind = ControlKind::ExclusionInput,
                 .clear_kind = ControlKind::ExclusionInputClear},
                p);
            const bool has_pending = !vm.pending_exclusion_target().empty();
            draw_button({.rc = {sx + inp_w + 4.0F, sy, add_w, 24.0F},
                         .label = settings_text(zh, "settings.excludedProgramsAdd"),
                         .primary = has_pending,
                         .disabled = !has_pending,
                         .kind = ControlKind::ExclusionAddBtn},
                        p);
            draw_button({.rc = {sx + inp_w + add_w + 8.0F, sy, brw_w, 24.0F},
                         .label = settings_text(zh, "settings.excludedProgramsBrowse"),
                         .kind = ControlKind::ExclusionBrowseBtn},
                        p);
            draw_button({.rc = {sx + inp_w + add_w + brw_w + 12.0F, sy, ref_w, 24.0F},
                         .label = settings_text(zh, "settings.excludedProgramsRefresh"),
                         .kind = ControlKind::ExclusionRefreshBtn},
                        p);
            sy += 30.0F;

            const float list_h =
                apps.empty() ? 38.0F : std::min(144.0F, static_cast<float>(apps.size()) * 24.0F);
            const DipRect lrc{sx, sy, sw, list_h};
            connected_list_viewport = lrc;
            box_rr(lrc, 5.0F, {.fill = p.input_bg, .border = p.card_border});
            if (apps.empty()) {
                draw_text(settings_text(zh, "settings.excludedProgramsNoConnected"), lrc,
                          fmt_desc.Get(), p.text_muted, DWRITE_TEXT_ALIGNMENT_CENTER);
            } else {
                connected_scroll_dip =
                    std::clamp(connected_scroll_dip, 0.0F,
                               std::max(0.0F, (static_cast<float>(apps.size()) * 24.0F) - list_h));
                rt->PushAxisAlignedClip(r_d2d(lrc), D2D1_ANTIALIAS_MODE_ALIASED);
                for (std::size_t i = 0U; i < apps.size(); ++i) {
                    const float ry =
                        lrc.top + (static_cast<float>(i) * 24.0F) - connected_scroll_dip;
                    if (ry + 24.0F < lrc.top || ry > lrc.bottom()) {
                        continue;
                    }
                    const auto& app = apps[i];
                    const bool is_ex = lifecycle::is_application_excluded(
                        app.id, app.executable_path, app.display_name, excl);
                    const bool is_sel = !is_ex && vm.selected_connected_app_id() == app.id;
                    const DipRect rrc{lrc.left + 1.0F, ry, lrc.width - 2.0F, 24.0F};
                    if (is_sel) {
                        fill_r(rrc, p.selected_row_bg);
                    } else if (!is_ex &&
                               is_hovered(ControlKind::ConnectedAppRow, static_cast<int>(i))) {
                        fill_r(rrc, p.hover_row_bg);
                    }
                    if (auto* ico = icon_bitmap_for(app.executable_path)) {
                        rt->DrawBitmap(ico, r_d2d({rrc.left + 8.0F, ry + 5.0F, 14.0F, 14.0F}));
                    }
                    draw_text(utf8_to_wide(app.display_name), {rrc.left + 28.0F, ry, 130.0F, 24.0F},
                              fmt_desc.Get(), is_ex ? p.text_muted : p.text_primary);
                    draw_text(utf8_to_wide(app.executable_path),
                              {rrc.left + 162.0F, ry, std::max(40.0F, rrc.width - 220.0F), 24.0F},
                              fmt_micro.Get(), p.text_muted);
                    if (is_ex) {
                        draw_text(settings_text(zh, "settings.excludedProgramsAdded"),
                                  {rrc.right() - 56.0F, ry, 48.0F, 24.0F}, fmt_micro.Get(),
                                  p.text_muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
                    } else {
                        if (is_sel) {
                            icon_check({rrc.right() - 20.0F, ry + 6.0F, 12.0F, 12.0F},
                                       p.text_primary);
                        }
                        zones.push_back({.rect = rrc,
                                         .kind = ControlKind::ConnectedAppRow,
                                         .id = static_cast<int>(i),
                                         .payload = app.id});
                    }
                }
                rt->PopAxisAlignedClip();
            }
            y += excl_h;
        }

        // 6. Version & Online Update
        const auto& upd = vm.update_status();
        std::wstring desc{settings_text(zh, "settings.appVersionDesc")};
        if (upd.state == "Error" && !upd.error_message.empty()) {
            desc = std::wstring{settings_text(zh, "settings.updateFailed")} + L": " +
                   utf8_to_wide(upd.error_message);
        }
        const std::wstring cur_ver =
            L"v" + utf8_to_wide(upd.current_version.empty() ? std::string{NFM_APP_VERSION}
                                                            : upd.current_version);
        std::wstring status_badge;
        BoxColors status_box{.fill = p.btn_secondary_bg, .border = p.btn_secondary_border};
        D2D1_COLOR_F status_fg = p.text_secondary;
        if (upd.state == "UpdateAvailable" && !upd.latest_version.empty()) {
            status_badge = std::wstring{settings_text(zh, "settings.updateAvailable")} + L": v" +
                           utf8_to_wide(upd.latest_version);
            status_fg = p.text_primary;
        } else if (upd.state == "UpToDate") {
            status_badge = std::wstring{settings_text(zh, "settings.updateUpToDate")};
            status_box = {.fill = vm.dark_mode() ? D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.09F)
                                                 : D2D1::ColorF(0.09F, 0.09F, 0.11F, 0.06F),
                          .border = vm.dark_mode() ? D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.14F)
                                                   : D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.10F)};
            status_fg = p.text_primary;
        } else if (upd.state == "Error") {
            status_badge = std::wstring{settings_text(zh, "settings.updateFailed")};
            status_box = {.fill = vm.dark_mode() ? c_hex(0xF87171, 0.10F) : c_hex(0xEF4444, 0.10F),
                          .border =
                              vm.dark_mode() ? c_hex(0xF87171, 0.25F) : c_hex(0xEF4444, 0.25F)};
            status_fg = vm.dark_mode() ? c_hex(0xFECACA) : c_hex(0xB91C1C);
        }

        const float btn_w = zh ? 106.0F : 126.0F;
        const float ver_w =
            std::max(48.0F, measure_text_width(cur_ver, fmt_mono.Get(), 80.0F) + 14.0F);
        const float status_w =
            status_badge.empty()
                ? 0.0F
                : (std::max(54.0F,
                            measure_text_width(status_badge, fmt_small.Get(), 170.0F) + 14.0F));
        const float gap = 6.0F;
        const float right_w = btn_w + gap + ver_w + (status_w > 0.0F ? (gap + status_w) : 0.0F);
        draw_row_shell(
            {{ix, y, iw, kRowH}, settings_text(zh, "settings.appVersion"), desc, right_w, true}, p);

        const float ctrl_y = y + ((kRowH - 24.0F) * 0.5F);
        float rx = ix + iw - btn_w;
        if (status_w > 0.0F) {
            rx -= (gap + status_w);
            const DipRect src{rx, ctrl_y, status_w, 24.0F};
            box_rr(src, 5.0F, status_box);
            draw_text(status_badge, src, fmt_small.Get(), status_fg, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        rx -= (gap + ver_w);
        const DipRect vrc{rx, ctrl_y, ver_w, 24.0F};
        box_rr(vrc, 5.0F, {.fill = p.btn_secondary_bg, .border = p.btn_secondary_border});
        draw_text(cur_ver, vrc, fmt_mono.Get(), p.text_secondary, DWRITE_TEXT_ALIGNMENT_CENTER);

        std::wstring albl{settings_text(zh, "settings.checkForUpdates")};
        bool primary = true;
        bool disabled = false;
        float spin = -1.0F;
        if (upd.state == "UpdateAvailable") {
            albl = settings_text(zh, "settings.updateNowAndRestart");
        } else if (upd.state == "Downloading") {
            albl = std::wstring{settings_text(zh, "settings.downloadingUpdate")} + L" (" +
                   std::to_wstring(upd.download_progress_percent) + L"%)";
            primary = false;
            disabled = true;
            spin = vm.spinner_angle_deg();
        } else if (upd.state == "Applying") {
            albl = settings_text(zh, "settings.applyingUpdate");
            primary = false;
            disabled = true;
            spin = vm.spinner_angle_deg();
        } else if (upd.state == "Checking") {
            albl = settings_text(zh, "settings.checkingUpdates");
            disabled = true;
            spin = vm.spinner_angle_deg();
        }
        draw_button({.rc = {ix + iw - btn_w, ctrl_y, btn_w, 24.0F},
                     .label = albl,
                     .primary = primary,
                     .disabled = disabled,
                     .kind = ControlKind::UpdateActionBtn,
                     .spin_deg = spin},
                    p);
    }

    void paint_capsule_tab(TabLayout lay, const Palette& p) {
        const bool zh = vm.chinese_locale();
        const auto& fl = vm.config().floating;
        const float card_w = lay.width - (kPad * 2.0F);
        const float ix = kPad + kCardPadX;
        const float iw = card_w - (kCardPadX * 2.0F);
        const float card_h = kRowH * 10.0F;
        box_rr({kPad, lay.top_y, card_w, card_h}, 6.0F,
               {.fill = p.card_bg, .border = p.card_border});

        float y = lay.top_y;
        // 1. Colors
        draw_row_shell({{ix, y, iw, kRowH},
                        settings_text(zh, "settings.capsuleColors"),
                        settings_text(zh, "settings.capsuleColorsDesc"),
                        252.0F,
                        false},
                       p);
        const std::string cur_dl = current_color_hex(OpenColorKind::Download);
        const std::string cur_ul = current_color_hex(OpenColorKind::Upload);
        const float ctrl_y = y + ((kRowH - 24.0F) * 0.5F);
        const DipRect pbox{ix + iw - 252.0F, ctrl_y, 160.0F, 24.0F};
        box_rr(pbox, 6.0F, {.fill = p.seg_bg, .border = p.seg_border});
        for (std::size_t i = 0U; i < kCapsuleColorPresets.size(); ++i) {
            const auto& pr = kCapsuleColorPresets[i];
            const DipRect prc{pbox.left + 2.0F + (static_cast<float>(i) * 32.0F), pbox.top + 2.0F,
                              28.0F, 20.0F};
            if (cur_dl == pr.download_hex && cur_ul == pr.upload_hex) {
                box_rr(prc, 5.0F, {.fill = p.input_bg, .border = p.text_primary}, 1.2F);
            }
            const DipRect sw{prc.left + 2.5F, prc.top + 2.5F, prc.width - 5.0F, prc.height - 5.0F};
            const auto dl_col = c_rgba(parse_hex_color(pr.download_hex, {}));
            const auto ul_col = c_rgba(parse_hex_color(pr.upload_hex, {}));
            if (d2d_factory.Get() != nullptr) {
                ComPtr<ID2D1RoundedRectangleGeometry> sw_clip;
                ComPtr<ID2D1PathGeometry> tri_geom;
                ComPtr<ID2D1GeometrySink> tri_sink;
                if (SUCCEEDED(
                        d2d_factory->CreateRoundedRectangleGeometry(rr_d2d(sw, 3.0F), &sw_clip)) &&
                    SUCCEEDED(d2d_factory->CreatePathGeometry(&tri_geom)) &&
                    SUCCEEDED(tri_geom->Open(&tri_sink))) {
                    tri_sink->BeginFigure(D2D1::Point2F(sw.left, sw.top), D2D1_FIGURE_BEGIN_FILLED);
                    tri_sink->AddLine(D2D1::Point2F(sw.right(), sw.top));
                    tri_sink->AddLine(D2D1::Point2F(sw.left, sw.bottom()));
                    tri_sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    if (SUCCEEDED(tri_sink->Close())) {
                        rt->PushLayer(D2D1::LayerParameters(r_d2d(sw), sw_clip.Get(),
                                                            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE),
                                      nullptr);
                        fill_r(sw, ul_col);
                        brush->SetColor(dl_col);
                        rt->FillGeometry(tri_geom.Get(), brush.Get());
                        rt->PopLayer();
                    }
                }
            }
            stroke_rr(sw, 3.0F,
                      vm.dark_mode() ? D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.10F)
                                     : D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.10F),
                      0.8F);
            zones.push_back(
                {.rect = prc, .kind = ControlKind::ColorPreset, .id = static_cast<int>(i)});
        }
        auto paint_ctrig = [&](DipRect trc, int id, std::wstring_view pfx, std::string_view hex,
                               OpenColorKind kind) {
            const bool open = (open_color == kind);
            const bool hov = is_hovered(ControlKind::ColorPickerTrigger, id);
            D2D1_COLOR_F border_col = p.card_border;
            if (open) {
                border_col = p.text_primary;
            } else if (hov) {
                border_col = p.input_focus_border;
            }
            box_rr(trc, 6.0F, {.fill = open ? p.hover_row_bg : p.input_bg, .border = border_col});
            draw_text(pfx, {trc.left + 5.0F, trc.top, 12.0F, trc.height}, fmt_micro.Get(),
                      p.text_muted, DWRITE_TEXT_ALIGNMENT_CENTER);
            fill_dot({trc.right() - 12.0F, trc.top + 12.0F}, 6.0F,
                     c_rgba(parse_hex_color(hex, {})));
            zones.push_back({.rect = trc, .kind = ControlKind::ColorPickerTrigger, .id = id});
            if (open) {
                open_color_trigger = trc;
            }
        };
        paint_ctrig({pbox.right() + 8.0F, ctrl_y, 39.0F, 24.0F}, 0, L"↓", cur_dl,
                    OpenColorKind::Download);
        paint_ctrig({pbox.right() + 53.0F, ctrl_y, 39.0F, 24.0F}, 1, L"↑", cur_ul,
                    OpenColorKind::Upload);
        y += kRowH;

        // 2. Logarithmic toggle
        draw_row_shell({{ix, y, iw, kRowH},
                        settings_text(zh, "settings.capsuleRateMapping"),
                        settings_text(zh, "settings.capsuleRateMappingDesc"),
                        kToggleW,
                        true},
                       p);
        draw_toggle({ix + iw - kToggleW, y + ((kRowH - kToggleH) * 0.5F), kToggleW, kToggleH}, 1,
                    false, p);
        y += kRowH;

        // 3..7 Sliders
        constexpr std::array<std::pair<std::string_view, std::string_view>, 5> kSliders{{
            {"settings.capsuleWidth", "settings.capsuleWidthDesc"},
            {"settings.capsuleHeight", "settings.capsuleHeightDesc"},
            {"settings.capsuleEndRounding", "settings.capsuleEndRoundingDesc"},
            {"settings.hoverDelay", "settings.hoverDelayDesc"},
            {"settings.dismissDelay", "settings.dismissDelayDesc"},
        }};
        for (int i = 0; i < 5; ++i) {
            const auto& [tk, dk] = kSliders[static_cast<std::size_t>(i)];
            std::wstring desc{settings_text(zh, dk)};
            if (i == 2) {
                desc += L" (" + std::wstring{settings_text(zh, "settings.effectiveRoundingNote")} +
                        L": " + std::to_wstring(config::EffectiveCapsuleEndRoundingDip(fl)) +
                        L" DIP)";
            }
            draw_row_shell({{ix, y, iw, kRowH},
                            settings_text(zh, tk),
                            desc,
                            kSliderW + kSliderValW + 10.0F,
                            true},
                           p);
            draw_slider({ix, y, iw, kRowH}, i + 1, p);
            y += kRowH;
        }

        // 8..10 Toggles
        constexpr std::array<std::pair<std::string_view, std::string_view>, 3> kToggles{{
            {"settings.autoHide", "settings.autoHideDesc"},
            {"settings.ignoreHoverFullscreen", "settings.ignoreHoverFullscreenDesc"},
            {"settings.hideCapsuleFullscreen", "settings.hideCapsuleFullscreenDesc"},
        }};
        for (int i = 0; i < 3; ++i) {
            const auto& [tk, dk] = kToggles[static_cast<std::size_t>(i)];
            draw_row_shell(
                {{ix, y, iw, kRowH}, settings_text(zh, tk), settings_text(zh, dk), kToggleW, true},
                p);
            draw_toggle({ix + iw - kToggleW, y + ((kRowH - kToggleH) * 0.5F), kToggleW, kToggleH},
                        i + 2, false, p);
            y += kRowH;
        }
    }

    void paint_taskbar_tab(TabLayout lay, const Palette& p) {
        const bool zh = vm.chinese_locale();
        const bool master = vm.config().display.show_taskbar_monitor;
        const float card_w = lay.width - (kPad * 2.0F);
        const float ix = kPad + kCardPadX;
        const float iw = card_w - (kCardPadX * 2.0F);
        const float card_h = kRowH * 8.0F;
        box_rr({kPad, lay.top_y, card_w, card_h}, 6.0F,
               {.fill = p.card_bg, .border = p.card_border});

        constexpr std::array<std::pair<std::string_view, std::string_view>, 8> kRows{{
            {"settings.showTaskbarMonitor", "settings.showTaskbarMonitorDesc"},
            {"settings.showTaskbarSpeed", "settings.showTaskbarSpeedDesc"},
            {"settings.showTaskbarCpuUsage", "settings.showTaskbarCpuUsageDesc"},
            {"settings.showTaskbarCpuTemp", "settings.showTaskbarCpuTempDesc"},
            {"settings.showTaskbarCpuPower", "settings.showTaskbarCpuPowerDesc"},
            {"settings.showTaskbarMemoryUsage", "settings.showTaskbarMemoryUsageDesc"},
            {"settings.showTaskbarGpuUsage", "settings.showTaskbarGpuUsageDesc"},
            {"settings.showTaskbarGpuMemory", "settings.showTaskbarGpuMemoryDesc"},
        }};
        float y = lay.top_y;
        for (int i = 0; i < 8; ++i) {
            const auto& [tk, dk] = kRows[static_cast<std::size_t>(i)];
            draw_row_shell(
                {{ix, y, iw, kRowH}, settings_text(zh, tk), settings_text(zh, dk), kToggleW, i > 0},
                p);
            draw_toggle({ix + iw - kToggleW, y + ((kRowH - kToggleH) * 0.5F), kToggleW, kToggleH},
                        i + 5, i > 0 && !master, p);
            y += kRowH;
        }
    }

    void paint_history_tab(TabLayout lay, const Palette& p) {
        const bool zh = vm.chinese_locale();
        const auto& view = vm.history_view();
        const float card_w = lay.width - (kPad * 2.0F);
        const float ix = kPad + kHistoryInnerPad;
        const float iw = card_w - (kHistoryInnerPad * 2.0F);
        const float body_h = view.rows.empty()
                                 ? 80.0F
                                 : std::min(340.0F, static_cast<float>(view.rows.size()) * 32.0F);
        const float footer_h = view.rows.empty() ? 0.0F : 28.0F;
        const float card_h = (kHistoryInnerPad * 2.0F) + 100.0F + body_h + footer_h;
        box_rr({kPad, lay.top_y, card_w, card_h}, 6.0F,
               {.fill = p.card_bg, .border = p.card_border});

        float y = lay.top_y + kHistoryInnerPad;
        // Toolbar row 1: Dimension + Granularity + Scale + Refresh
        const float dw1 = zh ? 72.0F : 60.0F;
        const float dw2 = zh ? 72.0F : 56.0F;
        const DipRect dim_box{ix, y, dw1 + dw2 + 4.0F, 28.0F};
        box_rr(dim_box, 6.0F, {.fill = p.seg_bg, .border = p.seg_border});
        for (int d = 0; d < 2; ++d) {
            const DipRect brc{dim_box.left + 2.0F + (d == 0 ? 0.0F : dw1), y + 2.0F,
                              d == 0 ? dw1 : dw2, 24.0F};
            const bool act = (static_cast<int>(vm.history_root_dimension()) == d);
            const bool hov = is_hovered(ControlKind::HistoryDimBtn, d);
            if (act) {
                fill_rr(brc, 4.0F, p.seg_pill_active_bg);
            }
            D2D1_COLOR_F fg = p.text_muted;
            if (act) {
                fg = p.text_primary;
            } else if (hov) {
                fg = p.text_secondary;
            }
            draw_text(
                settings_text(zh, d == 0 ? "settings.historyByTime" : "settings.historyByApp"), brc,
                fmt_small.Get(), fg, DWRITE_TEXT_ALIGNMENT_CENTER);
            zones.push_back({.rect = brc, .kind = ControlKind::HistoryDimBtn, .id = d});
        }

        constexpr std::array<std::string_view, 5> kGrans{
            "settings.historyPeriodDay", "settings.historyPeriodWeek",
            "settings.historyPeriodMonth", "settings.historyPeriodQuarter",
            "settings.historyPeriodYear"};
        const float gw = zh ? 26.0F : 30.0F;
        const DipRect gbox{dim_box.right() + 6.0F, y, (gw * 5.0F) + 4.0F, 28.0F};
        box_rr(gbox, 6.0F, {.fill = p.seg_bg, .border = p.seg_border});
        for (int g = 0; g < 5; ++g) {
            const DipRect grc{gbox.left + 2.0F + (static_cast<float>(g) * gw), y + 2.0F, gw, 24.0F};
            const bool act = (static_cast<int>(vm.history_granularity()) == g);
            const bool hov = is_hovered(ControlKind::HistoryGranularityBtn, g);
            if (act) {
                fill_rr(grc, 4.0F, p.tab_active_bg);
            }
            D2D1_COLOR_F fg = p.text_muted;
            if (act) {
                fg = p.tab_active_fg;
            } else if (hov) {
                fg = p.text_primary;
            }
            draw_text(settings_text(zh, kGrans[static_cast<std::size_t>(g)]), grc, fmt_small.Get(),
                      fg, DWRITE_TEXT_ALIGNMENT_CENTER);
            zones.push_back({.rect = grc, .kind = ControlKind::HistoryGranularityBtn, .id = g});
        }

        const DipRect ref_rc{ix + iw - 28.0F, y + 2.0F, 28.0F, 24.0F};
        const bool ref_hov = is_hovered(ControlKind::HistoryRefreshBtn);
        if (ref_hov) {
            fill_rr(ref_rc, 5.0F, p.btn_secondary_bg);
        }
        stroke_rr(ref_rc, 5.0F, p.btn_secondary_border);
        icon_refresh({ref_rc.left + 8.0F, ref_rc.top + 6.0F, 12.0F, 12.0F},
                     ref_hov ? p.text_primary : p.text_secondary, 0.0F);
        zones.push_back({.rect = ref_rc, .kind = ControlKind::HistoryRefreshBtn});

        constexpr float kScaleW = 34.0F;
        const DipRect sbox{ref_rc.left - 6.0F - ((kScaleW * 2.0F) + 4.0F), y,
                           (kScaleW * 2.0F) + 4.0F, 28.0F};
        box_rr(sbox, 6.0F, {.fill = p.seg_bg, .border = p.seg_border});
        for (int s = 0; s < 2; ++s) {
            const DipRect src{sbox.left + 2.0F + (static_cast<float>(s) * kScaleW), y + 2.0F,
                              kScaleW, 24.0F};
            const bool act = (static_cast<int>(vm.history_scale_mode()) == s);
            const bool hov = is_hovered(ControlKind::HistoryScaleBtn, s);
            if (act) {
                fill_rr(src, 4.0F, p.seg_pill_active_bg);
            }
            D2D1_COLOR_F fg = p.text_muted;
            if (act) {
                fg = p.text_primary;
            } else if (hov) {
                fg = p.text_secondary;
            }
            draw_text(settings_text(zh, s == 0 ? "settings.historyScaleLog"
                                               : "settings.historyScaleLinear"),
                      src, fmt_small.Get(), fg, DWRITE_TEXT_ALIGNMENT_CENTER);
            zones.push_back({.rect = src, .kind = ControlKind::HistoryScaleBtn, .id = s});
        }
        y += 36.0F;

        // Toolbar row 2: Breadcrumb + Search
        const auto& stack = vm.drill_stack();
        DipRect search_rc{ix, y, iw, 28.0F};
        if (!stack.empty()) {
            const float sw = 186.0F;
            const DipRect bc{ix, y, iw - sw - 8.0F, 28.0F};
            box_rr(bc, 6.0F, {.fill = p.input_bg, .border = p.card_border});
            const DipRect back{bc.left + 4.0F, bc.top + 4.0F, 20.0F, 20.0F};
            icon_chevron(back, p.text_secondary, 2);
            zones.push_back({.rect = back, .kind = ControlKind::HistoryBackBtn});

            float bx = back.right() + 4.0F;
            const DipRect rrc{bx, bc.top, 64.0F, 28.0F};
            draw_text(settings_text(zh, vm.history_root_dimension() == HistoryRootDimension::Time
                                            ? "settings.historyByTime"
                                            : "settings.historyByApp"),
                      rrc, fmt_desc.Get(), p.text_muted);
            zones.push_back({.rect = rrc, .kind = ControlKind::HistoryBreadcrumb, .id = -1});
            bx += 66.0F;
            for (std::size_t i = 0U; i < stack.size(); ++i) {
                icon_chevron({bx, bc.top + 8.0F, 10.0F, 12.0F}, p.text_muted, 3);
                bx += 12.0F;
                const float avail = std::max(30.0F, bc.right() - bx - 6.0F);
                const bool last = (i + 1U == stack.size());
                const DipRect nrc{bx, bc.top, last ? avail : std::min(76.0F, avail), 28.0F};
                draw_text(utf8_to_wide(stack[i].label), nrc, fmt_desc.Get(),
                          last ? p.text_primary : p.text_muted);
                if (!last) {
                    zones.push_back({.rect = nrc,
                                     .kind = ControlKind::HistoryBreadcrumb,
                                     .id = static_cast<int>(i)});
                }
                bx += nrc.width + 2.0F;
            }
            search_rc = {ix + iw - sw, y, sw, 28.0F};
        }
        draw_text_input({.rc = search_rc,
                         .value = vm.history_search(),
                         .placeholder = settings_text(zh, "settings.historySearchPlaceholder"),
                         .focus_id = FocusInput::HistorySearch,
                         .input_kind = ControlKind::HistorySearchInput,
                         .clear_kind = ControlKind::HistorySearchClear},
                        p);
        y += 36.0F;

        // Data table (5 columns: 1fr | 68 | 62 | 62 | 78)
        const DipRect tbl{ix, y, iw, 28.0F + body_h + footer_h};
        box_rr(tbl, 6.0F, {.fill = p.input_bg, .border = p.card_border});
        constexpr float kDlW = 68.0F;
        constexpr float kUlW = 62.0F;
        constexpr float kTotW = 62.0F;
        constexpr float kBarW = 78.0F;
        const float x_bar = tbl.right() - 10.0F - kBarW;
        const float x_tot = x_bar - 4.0F - kTotW;
        const float x_ul = x_tot - 4.0F - kUlW;
        const float x_dl = x_ul - 4.0F - kDlW;
        const float x_name = tbl.left + 10.0F;
        const float w_name = std::max(80.0F, x_dl - 4.0F - x_name);

        fill_r({tbl.left + 1.0F, tbl.top + 1.0F, tbl.width - 2.0F, 27.0F}, p.table_header_bg);
        line({.a = {tbl.left, tbl.top + 28.0F}, .b = {tbl.right(), tbl.top + 28.0F}}, p.divider);

        auto sort_col = [&](DipRect crc, std::wstring_view txt, HistorySortField f,
                            DWRITE_TEXT_ALIGNMENT align) {
            const bool act = (vm.history_sort_field() == f);
            std::wstring lbl{txt};
            if (act) {
                lbl += (vm.history_sort_direction() == HistorySortDirection::Desc) ? L" ↓" : L" ↑";
            }
            draw_text(lbl, crc, fmt_micro.Get(), act ? p.text_primary : p.text_muted, align);
            zones.push_back(
                {.rect = crc, .kind = ControlKind::HistorySortHeader, .id = static_cast<int>(f)});
        };
        sort_col({x_name, tbl.top, w_name, 28.0F},
                 settings_text(zh, view.showing_periods ? "settings.historyColDate"
                                                        : "settings.historyColApp"),
                 HistorySortField::Name, DWRITE_TEXT_ALIGNMENT_LEADING);
        sort_col({x_dl, tbl.top, kDlW, 28.0F}, settings_text(zh, "settings.historyColDownload"),
                 HistorySortField::Download, DWRITE_TEXT_ALIGNMENT_TRAILING);
        sort_col({x_ul, tbl.top, kUlW, 28.0F}, settings_text(zh, "settings.historyColUpload"),
                 HistorySortField::Upload, DWRITE_TEXT_ALIGNMENT_TRAILING);
        sort_col({x_tot, tbl.top, kTotW, 28.0F}, settings_text(zh, "settings.historyColTotal"),
                 HistorySortField::Total, DWRITE_TEXT_ALIGNMENT_TRAILING);
        draw_text(settings_text(zh, "settings.historyColChart"), {x_bar, tbl.top, kBarW, 28.0F},
                  fmt_micro.Get(), p.text_muted, DWRITE_TEXT_ALIGNMENT_TRAILING);

        const DipRect body{tbl.left + 1.0F, tbl.top + 28.0F, tbl.width - 2.0F, body_h};
        history_body_viewport = body;
        const auto dl_col = c_rgba(parse_hex_color(current_color_hex(OpenColorKind::Download), {}));
        const auto ul_col = c_rgba(parse_hex_color(current_color_hex(OpenColorKind::Upload), {}));

        if (view.rows.empty()) {
            draw_text(settings_text(zh, vm.has_any_history_days() ? "settings.historyNoMatch"
                                                                  : "settings.historyEmpty"),
                      body, fmt_desc.Get(), p.text_muted, DWRITE_TEXT_ALIGNMENT_CENTER);
        } else {
            const float tot_h = static_cast<float>(view.rows.size()) * 32.0F;
            const float max_s = std::max(0.0F, tot_h - body_h);
            history_scroll_dip = std::clamp(history_scroll_dip, 0.0F, max_s);
            rt->PushAxisAlignedClip(r_d2d(body), D2D1_ANTIALIAS_MODE_ALIASED);
            for (std::size_t i = 0U; i < view.rows.size(); ++i) {
                const float ry = body.top + (static_cast<float>(i) * 32.0F) - history_scroll_dip;
                if (ry + 32.0F < body.top || ry > body.bottom()) {
                    continue;
                }
                const auto& row = view.rows[i];
                const DipRect rrc{body.left, ry, body.width, 32.0F};
                if (row.can_drill_down &&
                    is_hovered(ControlKind::HistoryRow, static_cast<int>(i))) {
                    fill_r(rrc, p.hover_row_bg);
                }
                if (i > 0U) {
                    line({.a = {body.left, ry}, .b = {body.right(), ry}}, p.divider, 0.7F);
                }
                if (row.is_period) {
                    icon_calendar({x_name, ry + 9.0F, 14.0F, 14.0F}, p.text_muted);
                } else if (auto* ico = icon_bitmap_for(row.executable_path)) {
                    rt->DrawBitmap(ico, r_d2d({x_name, ry + 8.0F, 16.0F, 16.0F}));
                } else {
                    icon_tab({x_name, ry + 9.0F, 14.0F, 14.0F}, SettingsTab::Taskbar, p.text_muted);
                }
                const float bsp = row.badge_count > 0U ? 24.0F : 0.0F;
                const float csp = row.can_drill_down ? 14.0F : 0.0F;
                draw_text(utf8_to_wide(row.primary_label),
                          {x_name + 20.0F, ry, std::max(30.0F, w_name - 22.0F - bsp - csp), 32.0F},
                          fmt_desc.Get(), p.text_primary);
                if (row.badge_count > 0U) {
                    const DipRect brc{x_name + w_name - bsp - csp, ry + 9.0F, 20.0F, 14.0F};
                    fill_rr(brc, 2.5F, p.seg_bg);
                    draw_text(std::to_wstring(row.badge_count), brc, fmt_micro.Get(), p.text_muted,
                              DWRITE_TEXT_ALIGNMENT_CENTER);
                }
                if (row.can_drill_down) {
                    icon_chevron({x_name + w_name - 12.0F, ry + 10.0F, 12.0F, 12.0F}, p.text_muted,
                                 3);
                    zones.push_back(
                        {.rect = rrc, .kind = ControlKind::HistoryRow, .id = static_cast<int>(i)});
                }
                draw_text(format_bytes_label(row.download_bytes), {x_dl, ry, kDlW, 32.0F},
                          fmt_mono.Get(), p.text_secondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
                draw_text(format_bytes_label(row.upload_bytes), {x_ul, ry, kUlW, 32.0F},
                          fmt_mono.Get(), p.text_muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
                draw_text(format_bytes_label(row.total_bytes), {x_tot, ry, kTotW, 32.0F},
                          fmt_mono_bold.Get(), p.text_primary, DWRITE_TEXT_ALIGNMENT_TRAILING);

                const DipRect trk{x_bar + 4.0F, ry + 12.0F, kBarW - 4.0F, 8.0F};
                fill_rr(trk, 4.0F, p.slider_track);
                float pct = row.fill_percent;
                if (const auto it = history_bar_anims.find(row.id); it != history_bar_anims.end()) {
                    pct = it->second.value();
                }
                const float fw = trk.width * std::clamp(pct / 100.0F, 0.0F, 1.0F);
                if (fw > 0.5F && d2d_factory.Get() != nullptr) {
                    const float dw =
                        fw * std::clamp(row.download_share_percent / 100.0F, 0.0F, 1.0F);
                    const DipRect pill{trk.left, trk.top, fw, trk.height};
                    const float pill_r = std::min(trk.height * 0.5F, fw * 0.5F);
                    ComPtr<ID2D1RoundedRectangleGeometry> pill_geom;
                    if (SUCCEEDED(d2d_factory->CreateRoundedRectangleGeometry(rr_d2d(pill, pill_r),
                                                                              &pill_geom))) {
                        rt->PushLayer(D2D1::LayerParameters(r_d2d(pill), pill_geom.Get(),
                                                            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE),
                                      nullptr);
                        if (fw - dw > 0.25F) {
                            fill_r(pill, ul_col);
                        }
                        if (dw > 0.25F) {
                            fill_r({pill.left, pill.top, dw, pill.height}, dl_col);
                        }
                        rt->PopLayer();
                    }
                }
            }
            if (max_s > 0.5F) {
                const float th = std::max(24.0F, body_h * (body_h / tot_h));
                const float ty = body.top + ((history_scroll_dip / max_s) * (body_h - th));
                fill_rr({body.right() - 5.5F, ty, 4.5F, th}, 2.25F, p.scroll_thumb);
            }
            rt->PopAxisAlignedClip();

            const DipRect ft{tbl.left + 1.0F, body.bottom(), tbl.width - 2.0F, footer_h - 1.0F};
            fill_r(ft, p.table_header_bg);
            line({.a = {tbl.left, body.bottom()}, .b = {tbl.right(), body.bottom()}}, p.divider);
            draw_text(std::wstring{settings_text(zh, "settings.historyTotalSummary")} + L" (" +
                          std::to_wstring(view.rows.size()) + L")",
                      {x_name, ft.top, w_name, footer_h}, fmt_desc.Get(), p.text_secondary);
            draw_text(format_bytes_label(view.total_download_bytes), {x_dl, ft.top, kDlW, footer_h},
                      fmt_mono_bold.Get(), p.text_secondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
            draw_text(format_bytes_label(view.total_upload_bytes), {x_ul, ft.top, kUlW, footer_h},
                      fmt_mono_bold.Get(), p.text_muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
            draw_text(format_bytes_label(view.total_bytes), {x_tot, ft.top, kTotW, footer_h},
                      fmt_mono_bold.Get(), p.text_primary, DWRITE_TEXT_ALIGNMENT_TRAILING);
            const float ly = ft.top + (footer_h * 0.5F);
            fill_dot({x_bar + 22.0F, ly}, 4.0F, dl_col);
            draw_text(L"↓", {x_bar + 28.0F, ft.top, 12.0F, footer_h}, fmt_micro.Get(),
                      p.text_muted);
            fill_dot({x_bar + 50.0F, ly}, 4.0F, ul_col);
            draw_text(L"↑", {x_bar + 56.0F, ft.top, 12.0F, footer_h}, fmt_micro.Get(),
                      p.text_muted);
        }
    }

    void paint_select_overlay(float vh, const Palette& p) {
        if (open_select == OpenSelectKind::None) {
            return;
        }
        const bool zh = vm.chinese_locale();
        const float anim = select_anim.value();
        const bool is_theme = (open_select == OpenSelectKind::Theme);
        const std::array<std::wstring_view, 3> labels =
            is_theme ? std::array{settings_text(zh, "settings.themeSystem"),
                                  settings_text(zh, "settings.themeLight"),
                                  settings_text(zh, "settings.themeDark")}
                     : std::array{settings_text(zh, "settings.langSystem"),
                                  settings_text(zh, "settings.langEnglish"),
                                  settings_text(zh, "settings.langChinese")};
        const int sel_idx = is_theme ? static_cast<int>(vm.config().appearance.theme)
                                     : static_cast<int>(vm.config().appearance.language);
        const float ph = (3.0F * kSelectItemH) + 8.0F;
        const bool flip =
            (vh - open_select_trigger.bottom() - 8.0F < ph) &&
            (open_select_trigger.top - 8.0F > vh - open_select_trigger.bottom() - 8.0F);
        const float top =
            (flip ? (open_select_trigger.top - 4.0F - ph) : (open_select_trigger.bottom() + 4.0F)) +
            ((1.0F - anim) * (flip ? 4.0F : -4.0F));
        const DipRect pop{open_select_trigger.left, top,
                          std::max(kSelectW, open_select_trigger.width), ph};
        fill_rr({pop.left, pop.top + 3.0F, pop.width, pop.height}, 6.0F,
                with_alpha(p.shadow, anim));
        box_rr(pop, 4.0F,
               {.fill = with_alpha(p.input_bg, anim), .border = with_alpha(p.input_border, anim)});

        for (int i = 0; i < 3; ++i) {
            const DipRect irc{pop.left + 4.0F,
                              pop.top + 4.0F + (static_cast<float>(i) * kSelectItemH),
                              pop.width - 8.0F, kSelectItemH};
            const bool sel = (i == sel_idx);
            if (sel || is_hovered(ControlKind::SelectOption, i)) {
                fill_rr(irc, 4.0F, with_alpha(sel ? p.selected_row_bg : p.hover_row_bg, anim));
            }
            const auto fg = with_alpha(sel ? p.text_primary : p.text_secondary, anim);
            draw_text(labels[static_cast<std::size_t>(i)],
                      {irc.left + 8.0F, irc.top, irc.width - 26.0F, irc.height}, fmt_label.Get(),
                      fg);
            if (sel) {
                icon_check({irc.right() - 18.0F, irc.top + 6.0F, 12.0F, 12.0F}, fg);
            }
            overlay_zones.push_back({.rect = irc, .kind = ControlKind::SelectOption, .id = i});
        }
    }

    void paint_color_overlay(DipSize vp, const Palette& p) {
        if (open_color == OpenColorKind::None) {
            return;
        }
        const bool zh = vm.chinese_locale();
        const float anim = color_anim.value();
        const bool flip =
            (vp.height - open_color_trigger.bottom() - 8.0F < kColorPopH) &&
            (open_color_trigger.top - 8.0F > vp.height - open_color_trigger.bottom() - 8.0F);
        const float left =
            std::clamp(open_color_trigger.right() - kColorPopW, 8.0F, vp.width - kColorPopW - 8.0F);
        const float top = (flip ? (open_color_trigger.top - 6.0F - kColorPopH)
                                : (open_color_trigger.bottom() + 6.0F)) +
                          ((1.0F - anim) * (flip ? 4.0F : -4.0F));
        const DipRect pop{left, top, kColorPopW, kColorPopH};
        fill_rr({pop.left, pop.top + 4.0F, pop.width, pop.height}, 8.0F,
                with_alpha(p.shadow, anim));
        box_rr(pop, 8.0F, {.fill = with_alpha(p.input_bg, anim), .border = p.card_border});

        const float x = pop.left + 10.0F;
        const float cw = pop.width - 20.0F;
        float y = pop.top + 8.0F;
        const std::string cur = current_color_hex(open_color);

        draw_text(settings_text(zh, open_color == OpenColorKind::Download ? "settings.downloadColor"
                                                                          : "settings.uploadColor"),
                  {x, y, cw * 0.55F, 16.0F}, fmt_desc.Get(), p.text_secondary);
        draw_text(utf8_to_wide(upper_hex(cur)), {x + (cw * 0.55F), y, cw * 0.45F, 16.0F},
                  fmt_micro.Get(), p.text_muted, DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += 22.0F;

        // 2D SV Canvas
        const DipRect sv{x, y, cw, 110.0F};
        color_sv_rect = sv;
        const auto pure =
            c_rgba(parse_hex_color(hsv_to_hex({.h = picker_hsv.h, .s = 1.0F, .v = 1.0F}), {}));
        fill_rr(sv, 6.0F, pure);
        const std::array<D2D1_GRADIENT_STOP, 2> white_s{{
            {0.0F, D2D1::ColorF(1.0F, 1.0F, 1.0F, 1.0F)},
            {1.0F, D2D1::ColorF(1.0F, 1.0F, 1.0F, 0.0F)},
        }};
        const std::array<D2D1_GRADIENT_STOP, 2> black_s{{
            {0.0F, D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.0F)},
            {1.0F, D2D1::ColorF(0.0F, 0.0F, 0.0F, 1.0F)},
        }};
        grad_rr(sv, 6.0F, white_s, true);
        grad_rr(sv, 6.0F, black_s, false);

        const DipPoint ret{sv.left + (picker_hsv.s * sv.width),
                           sv.top + ((1.0F - picker_hsv.v) * sv.height)};
        fill_dot(ret, 6.0F, c_rgba(parse_hex_color(cur, {})));
        stroke_dot(ret, 6.0F, c_hex(0xFFFFFF), 2.0F);
        stroke_dot(ret, 7.2F, D2D1::ColorF(0.0F, 0.0F, 0.0F, 0.45F));
        overlay_zones.push_back({.rect = sv, .kind = ControlKind::ColorSvCanvas});
        y += 118.0F;

        // 7-stop Hue bar
        const DipRect hue{x, y, cw, 12.0F};
        color_hue_rect = hue;
        const std::array<D2D1_GRADIENT_STOP, 7> hstops{{
            {0.00F, c_hex(0xFF0000)},
            {0.17F, c_hex(0xFFFF00)},
            {0.33F, c_hex(0x00FF00)},
            {0.50F, c_hex(0x00FFFF)},
            {0.67F, c_hex(0x0000FF)},
            {0.83F, c_hex(0xFF00FF)},
            {1.00F, c_hex(0xFF0000)},
        }};
        grad_rr(hue, 6.0F, hstops, true);
        const DipPoint hpt{hue.left + ((picker_hsv.h / 360.0F) * hue.width), hue.top + 6.0F};
        fill_dot(hpt, 6.5F, pure);
        stroke_dot(hpt, 6.5F, c_hex(0xFFFFFF), 2.0F);
        overlay_zones.push_back({.rect = hue, .kind = ControlKind::ColorHueBar});
        y += 20.0F;

        // 12 Quick Swatches
        const float sw_w = (cw - 30.0F) / 6.0F;
        for (std::size_t i = 0U; i < kQuickColorSwatches.size(); ++i) {
            const std::size_t col_idx = i % 6U;
            const std::size_t row_idx = i / 6U;
            const DipRect sw{x + (static_cast<float>(col_idx) * (sw_w + 6.0F)),
                             y + (static_cast<float>(row_idx) * 24.0F), sw_w, 18.0F};
            fill_rr(sw, 4.0F, c_rgba(parse_hex_color(kQuickColorSwatches[i], {})));
            if (cur == kQuickColorSwatches[i]) {
                stroke_rr(sw, 4.0F, p.text_primary, 1.8F);
                icon_check(sw, c_hex(0xFFFFFF));
            }
            overlay_zones.push_back(
                {.rect = sw, .kind = ControlKind::ColorSwatch, .id = static_cast<int>(i)});
        }
        y += 50.0F;

        // HEX input row
        fill_rr({x, y, 20.0F, 20.0F}, 4.0F, c_rgba(parse_hex_color(cur, {})));
        draw_text(L"HEX", {x + 26.0F, y, 36.0F, 20.0F}, fmt_desc.Get(), p.text_muted);
        const DipRect hrc{pop.right() - 90.0F, y - 2.0F, 80.0F, 24.0F};
        box_rr(hrc, 4.0F,
               {.fill = p.card_bg,
                .border = (focused_input == FocusInput::ColorHex) ? p.input_focus_border
                                                                  : p.card_border});
        draw_text(L"#", {hrc.left + 6.0F, hrc.top, 10.0F, 24.0F}, fmt_mono.Get(), p.text_muted);
        draw_text(utf8_to_wide(upper_hex(picker_hex_draft)),
                  {hrc.left + 16.0F, hrc.top, hrc.width - 20.0F, 24.0F}, fmt_mono.Get(),
                  p.text_primary);
        overlay_zones.push_back({.rect = hrc, .kind = ControlKind::ColorHexInput});
    }

    bool paint(HWND target_hwnd) {
        PAINTSTRUCT ps{};
        if (::BeginPaint(target_hwnd, &ps) == nullptr) {
            return false;
        }
        bool ok = false;
        try {
            if (ensure_device_resources()) {
                const auto vp = viewport_dip();
                const auto p = palette_for(vm.dark_mode());
                zones.clear();
                overlay_zones.clear();
                connected_list_viewport = {};
                history_body_viewport = {};

                rt->BeginDraw();
                rt->Clear(p.page_bg);

                const DipRect clip{0.0F, kHeaderHeightDip, vp.width,
                                   std::max(1.0F, vp.height - kHeaderHeightDip)};
                const float content_h = compute_content_height_dip();
                const float max_s = max_main_scroll_dip(clip.height);
                main_scroll_dip = std::clamp(main_scroll_dip, 0.0F, max_s);

                rt->PushAxisAlignedClip(r_d2d(clip), D2D1_ANTIALIAS_MODE_ALIASED);
                const float start_y = kHeaderHeightDip + kPad - main_scroll_dip;
                const TabLayout lay{.width = vp.width, .top_y = start_y};
                switch (vm.active_tab()) {
                case SettingsTab::General:
                    paint_general_tab(lay, p);
                    break;
                case SettingsTab::Capsule:
                    paint_capsule_tab(lay, p);
                    break;
                case SettingsTab::Taskbar:
                    paint_taskbar_tab(lay, p);
                    break;
                case SettingsTab::History:
                    paint_history_tab(lay, p);
                    break;
                }

                if (const float op = vm.tab_enter_opacity(); op < 0.995F) {
                    fill_r(clip, with_alpha(p.page_bg, 1.0F - op));
                }
                if (max_s > 0.5F && vp.height >= static_cast<float>(desired_height_dip) - 1.0F) {
                    const float th = std::max(28.0F, clip.height * (clip.height / content_h));
                    const float ty = clip.top + ((main_scroll_dip / max_s) * (clip.height - th));
                    fill_rr({vp.width - 6.0F, ty, 5.0F, th}, 2.5F, p.scroll_thumb);
                }
                rt->PopAxisAlignedClip();

                paint_header(vp.width, p);
                paint_select_overlay(vp.height, p);
                paint_color_overlay(vp, p);

                const HRESULT hr = rt->EndDraw();
                if (hr == D2DERR_RECREATE_TARGET) {
                    discard_device_resources();
                } else {
                    dirty = false;
                    ok = SUCCEEDED(hr);
                }
            }
        } catch (...) {
        }
        ::EndPaint(target_hwnd, &ps);
        return ok;
    }

    [[nodiscard]] const HitZone* hit_test(DipPoint pt) const noexcept {
        for (auto it = overlay_zones.rbegin(); it != overlay_zones.rend(); ++it) {
            if (it->rect.contains(pt)) {
                return &(*it);
            }
        }
        if (open_select != OpenSelectKind::None || open_color != OpenColorKind::None) {
            return nullptr;
        }
        for (auto it = zones.rbegin(); it != zones.rend(); ++it) {
            if (it->rect.contains(pt)) {
                return &(*it);
            }
        }
        return nullptr;
    }

    void start_popup_anim(AnimatedFloat& anim) const noexcept {
        if (vm.reduced_motion()) {
            anim.snap(1.0F);
        } else {
            anim.snap(0.0F);
            anim.animate_to({.target = 1.0F, .duration_ms = kPopupAnimMs, .curve = kEasePanelOut});
        }
    }
};

NativeSettingsWindow::NativeSettingsWindow(SettingsWindowCallbacks callbacks)
    : impl_(std::make_unique<Impl>(std::move(callbacks))) {}

NativeSettingsWindow::~NativeSettingsWindow() {
    detach();
}

bool NativeSettingsWindow::attach(HWND hwnd) {
    impl_->hwnd = hwnd;
    if (hwnd != nullptr && ::IsWindow(hwnd) != FALSE) {
        if (const UINT d = ::GetDpiForWindow(hwnd); d > 0U) {
            impl_->dpi = d;
        }
        RECT rc{};
        if (::GetClientRect(hwnd, &rc) != FALSE) {
            impl_->width_px = std::max(1, static_cast<int>(rc.right - rc.left));
            impl_->height_px = std::max(1, static_cast<int>(rc.bottom - rc.top));
        }
    }
    impl_->discard_device_resources();
    impl_->notify_desired_height();
    impl_->invalidate();
    return true;
}

void NativeSettingsWindow::detach() noexcept {
    if (impl_) {
        impl_->discard_device_resources();
        impl_->hwnd = nullptr;
    }
}

void NativeSettingsWindow::set_config(const config::AppConfig& config) {
    impl_->vm.set_config(config);
    impl_->notify_desired_height();
    impl_->invalidate();
}

void NativeSettingsWindow::set_presentation(SurfacePresentationOptions options) {
    impl_->vm.set_presentation(options);
    impl_->invalidate();
}

void NativeSettingsWindow::set_route(std::string_view route, bool animate) {
    const SettingsTab tab = normalize_settings_tab(route);
    impl_->open_select = OpenSelectKind::None;
    impl_->open_color = OpenColorKind::None;
    impl_->focused_input = FocusInput::None;
    impl_->main_scroll_dip = 0.0F;
    impl_->vm.set_tab(tab, animate);
    if (tab == SettingsTab::History) {
        impl_->sync_history_bar_anims(!animate);
    }
    impl_->notify_desired_height();
    impl_->invalidate();
}

void NativeSettingsWindow::set_connected_apps(std::vector<ConnectedApp> apps) {
    impl_->vm.set_connected_apps(std::move(apps));
    impl_->notify_desired_height();
    impl_->invalidate();
}

void NativeSettingsWindow::set_history(TrafficHistory history) {
    impl_->vm.set_history(std::move(history));
    impl_->refresh_history_ui(false);
}

void NativeSettingsWindow::set_update_status(UpdateStatus status) {
    impl_->vm.set_update_status(std::move(status));
    impl_->invalidate();
}

void NativeSettingsWindow::set_error_banner(std::string message) {
    impl_->vm.set_error_banner(std::move(message));
    impl_->invalidate();
}

void NativeSettingsWindow::dismiss_overlays() noexcept {
    if (impl_->open_select != OpenSelectKind::None || impl_->open_color != OpenColorKind::None) {
        impl_->open_select = OpenSelectKind::None;
        impl_->open_color = OpenColorKind::None;
        impl_->invalidate();
    }
}

void NativeSettingsWindow::on_resized(SurfaceSizePx size) {
    if (size.width_px <= 0 || size.height_px <= 0) {
        return;
    }
    impl_->width_px = size.width_px;
    impl_->height_px = size.height_px;
    if (impl_->rt.Get() != nullptr) {
        static_cast<void>(impl_->rt->Resize(
            D2D1::SizeU(static_cast<UINT32>(size.width_px), static_cast<UINT32>(size.height_px))));
    }
    impl_->invalidate();
}

void NativeSettingsWindow::on_dpi_changed(std::uint32_t dpi) {
    impl_->dpi = std::max<std::uint32_t>(96U, dpi);
    if (impl_->rt.Get() != nullptr) {
        impl_->rt->SetDpi(static_cast<float>(impl_->dpi), static_cast<float>(impl_->dpi));
    }
    impl_->invalidate();
}

bool NativeSettingsWindow::on_paint(HWND hwnd) {
    return impl_->paint(hwnd);
}

bool NativeSettingsWindow::tick(std::chrono::milliseconds elapsed) {
    const auto dt = static_cast<float>(elapsed.count());
    bool changed = impl_->vm.advance_animations(dt);
    changed = impl_->select_anim.advance(dt) || changed;
    changed = impl_->color_anim.advance(dt) || changed;
    for (auto& entry : impl_->history_bar_anims) {
        changed = entry.second.advance(dt) || changed;
    }
    if (impl_->focused_input != FocusInput::None) {
        const bool prev = std::fmod(impl_->caret_blink_ms, 1000.0F) < 550.0F;
        impl_->caret_blink_ms = std::fmod(impl_->caret_blink_ms + dt, 1000.0F);
        changed = (prev != (std::fmod(impl_->caret_blink_ms, 1000.0F) < 550.0F)) || changed;
    }
    if (changed) {
        impl_->invalidate();
    }
    return changed;
}

void NativeSettingsWindow::on_pointer_move_px(ClientPointPx point) {
    const float s = impl_->scale();
    const DipPoint pt{static_cast<float>(point.x_px) / s, static_cast<float>(point.y_px) / s};
    impl_->pointer_dip = pt;
    if (impl_->dragging_slider_id >= 0) {
        impl_->update_slider_from_x(pt.x);
        return;
    }
    if (impl_->dragging_sv || impl_->dragging_hue) {
        impl_->update_color_from_pointer(pt);
        return;
    }
    const HitZone* hit = impl_->hit_test(pt);
    const auto nk = (hit != nullptr) ? hit->kind : ControlKind::None;
    const int nid = (hit != nullptr) ? hit->id : -1;
    const std::string np = (hit != nullptr) ? hit->payload : std::string{};
    if (nk != impl_->hovered_kind || nid != impl_->hovered_id || np != impl_->hovered_payload) {
        impl_->hovered_kind = nk;
        impl_->hovered_id = nid;
        impl_->hovered_payload = np;
        impl_->invalidate();
    }
}

void NativeSettingsWindow::on_pointer_leave() {
    if (impl_->hovered_kind != ControlKind::None) {
        impl_->hovered_kind = ControlKind::None;
        impl_->hovered_id = -1;
        impl_->hovered_payload.clear();
        impl_->invalidate();
    }
}

void NativeSettingsWindow::on_pointer_down_px(ClientPointPx point) {
    const float s = impl_->scale();
    const DipPoint pt{static_cast<float>(point.x_px) / s, static_cast<float>(point.y_px) / s};
    impl_->pointer_dip = pt;
    const HitZone* hit = impl_->hit_test(pt);
    if (hit == nullptr) {
        if (impl_->open_select != OpenSelectKind::None ||
            impl_->open_color != OpenColorKind::None || impl_->focused_input != FocusInput::None) {
            impl_->open_select = OpenSelectKind::None;
            impl_->open_color = OpenColorKind::None;
            impl_->focused_input = FocusInput::None;
            impl_->invalidate();
        }
        return;
    }
    if (hit->disabled) {
        return;
    }
    auto capture = [&]() {
        if (impl_->hwnd != nullptr) {
            ::SetCapture(impl_->hwnd);
        }
    };
    switch (hit->kind) {
    case ControlKind::TitleDrag:
        if (impl_->callbacks.on_start_window_drag) {
            impl_->callbacks.on_start_window_drag();
        }
        break;
    case ControlKind::CloseButton:
        if (impl_->callbacks.on_close_requested) {
            impl_->callbacks.on_close_requested();
        }
        break;
    case ControlKind::TabButton: {
        const auto tab = static_cast<SettingsTab>(hit->id);
        set_route(settings_tab_to_route(tab), true);
        if (impl_->callbacks.on_route_changed) {
            impl_->callbacks.on_route_changed(tab);
        }
        if (tab == SettingsTab::History && impl_->callbacks.on_request_traffic_history) {
            impl_->callbacks.on_request_traffic_history();
        }
        break;
    }
    case ControlKind::Toggle:
        impl_->toggle_setting_by_index(hit->id);
        break;
    case ControlKind::Slider:
        impl_->dragging_slider_id = hit->id;
        impl_->dragging_slider_rect = hit->rect;
        capture();
        impl_->update_slider_from_x(pt.x);
        break;
    case ControlKind::SelectTrigger: {
        const auto k = (hit->id == 0) ? OpenSelectKind::Theme : OpenSelectKind::Language;
        if (impl_->open_select == k) {
            impl_->open_select = OpenSelectKind::None;
        } else {
            impl_->open_color = OpenColorKind::None;
            impl_->open_select = k;
            impl_->open_select_trigger = hit->rect;
            impl_->start_popup_anim(impl_->select_anim);
        }
        impl_->invalidate();
        break;
    }
    case ControlKind::SelectOption: {
        auto next = impl_->vm.config();
        if (impl_->open_select == OpenSelectKind::Theme) {
            next.appearance.theme = static_cast<config::ThemeMode>(hit->id);
        } else if (impl_->open_select == OpenSelectKind::Language) {
            next.appearance.language = static_cast<config::LanguageMode>(hit->id);
        }
        impl_->open_select = OpenSelectKind::None;
        impl_->emit_config_change(next);
        break;
    }
    case ControlKind::ManageExclusionsBtn: {
        const bool open = !impl_->vm.is_exclusion_panel_open();
        impl_->vm.set_exclusion_panel_open(open);
        if (open && impl_->callbacks.on_request_connected_apps) {
            impl_->callbacks.on_request_connected_apps();
        }
        impl_->notify_desired_height();
        impl_->invalidate();
        break;
    }
    case ControlKind::ExclusionChipRemove: {
        auto next = impl_->vm.config();
        next.ranking.excluded_programs = impl_->vm.remove_excluded_program(hit->payload);
        impl_->emit_config_change(next);
        break;
    }
    case ControlKind::ExclusionInput:
        impl_->focused_input = FocusInput::Exclusion;
        impl_->caret_blink_ms = 0.0F;
        impl_->invalidate();
        break;
    case ControlKind::ExclusionInputClear:
        impl_->vm.set_exclusion_input({});
        impl_->notify_desired_height();
        impl_->invalidate();
        break;
    case ControlKind::ExclusionAddBtn:
        if (const std::string t = impl_->vm.pending_exclusion_target(); !t.empty()) {
            auto next = impl_->vm.config();
            next.ranking.excluded_programs = impl_->vm.add_excluded_program(t);
            impl_->emit_config_change(next);
        }
        break;
    case ControlKind::ExclusionBrowseBtn:
        if (impl_->callbacks.on_browse_excluded_program) {
            impl_->callbacks.on_browse_excluded_program();
        }
        break;
    case ControlKind::ExclusionRefreshBtn:
        if (impl_->callbacks.on_request_connected_apps) {
            impl_->callbacks.on_request_connected_apps();
        }
        break;
    case ControlKind::ConnectedAppRow:
        impl_->vm.toggle_connected_app_selection(hit->payload);
        impl_->invalidate();
        break;
    case ControlKind::UpdateActionBtn:
        if (impl_->vm.update_status().state == "UpdateAvailable") {
            if (impl_->callbacks.on_download_and_apply_update) {
                impl_->callbacks.on_download_and_apply_update();
            }
        } else if (impl_->callbacks.on_check_for_update) {
            impl_->callbacks.on_check_for_update();
        }
        break;
    case ControlKind::ColorPreset:
        if (const auto idx = static_cast<std::size_t>(hit->id); idx < kCapsuleColorPresets.size()) {
            auto next = impl_->vm.config();
            const auto& pr = kCapsuleColorPresets[idx];
            next.floating.download_color_hex.fill('\0');
            std::memcpy(next.floating.download_color_hex.data(), pr.download_hex.data(),
                        pr.download_hex.size());
            next.floating.upload_color_hex.fill('\0');
            std::memcpy(next.floating.upload_color_hex.data(), pr.upload_hex.data(),
                        pr.upload_hex.size());
            impl_->emit_config_change(next);
        }
        break;
    case ControlKind::ColorPickerTrigger: {
        const auto k = (hit->id == 0) ? OpenColorKind::Download : OpenColorKind::Upload;
        if (impl_->open_color == k) {
            impl_->open_color = OpenColorKind::None;
        } else {
            impl_->open_select = OpenSelectKind::None;
            impl_->open_color = k;
            impl_->open_color_trigger = hit->rect;
            const std::string hex = impl_->current_color_hex(k);
            impl_->picker_hsv = hex_to_hsv(hex);
            impl_->picker_hex_draft = hex.size() >= 7U ? hex.substr(1U) : "38bdf8";
            impl_->start_popup_anim(impl_->color_anim);
        }
        impl_->invalidate();
        break;
    }
    case ControlKind::ColorSvCanvas:
        impl_->dragging_sv = true;
        capture();
        impl_->update_color_from_pointer(pt);
        break;
    case ControlKind::ColorHueBar:
        impl_->dragging_hue = true;
        capture();
        impl_->update_color_from_pointer(pt);
        break;
    case ControlKind::ColorSwatch:
        if (const auto idx = static_cast<std::size_t>(hit->id);
            idx < kQuickColorSwatches.size() && impl_->open_color != OpenColorKind::None) {
            const auto sw = kQuickColorSwatches[idx];
            impl_->picker_hsv = hex_to_hsv(sw);
            impl_->picker_hex_draft = std::string{sw.substr(1U)};
            impl_->set_color_hex(impl_->open_color, sw);
        }
        break;
    case ControlKind::ColorHexInput:
        impl_->focused_input = FocusInput::ColorHex;
        impl_->caret_blink_ms = 0.0F;
        impl_->invalidate();
        break;
    case ControlKind::HistoryDimBtn:
        impl_->vm.set_history_root_dimension(static_cast<HistoryRootDimension>(hit->id));
        impl_->refresh_history_ui();
        break;
    case ControlKind::HistoryGranularityBtn:
        impl_->vm.set_history_granularity(static_cast<HistoryGranularity>(hit->id));
        impl_->refresh_history_ui();
        break;
    case ControlKind::HistoryScaleBtn:
        impl_->vm.set_history_scale_mode(static_cast<HistoryScaleMode>(hit->id));
        impl_->refresh_history_ui(false);
        break;
    case ControlKind::HistoryRefreshBtn:
        if (impl_->callbacks.on_request_traffic_history) {
            impl_->callbacks.on_request_traffic_history();
        }
        break;
    case ControlKind::HistoryBackBtn:
        impl_->vm.pop_breadcrumb_to(static_cast<int>(impl_->vm.drill_stack().size()) - 2);
        impl_->refresh_history_ui();
        break;
    case ControlKind::HistoryBreadcrumb:
        impl_->vm.pop_breadcrumb_to(hit->id);
        impl_->refresh_history_ui();
        break;
    case ControlKind::HistorySearchInput:
        impl_->focused_input = FocusInput::HistorySearch;
        impl_->caret_blink_ms = 0.0F;
        impl_->invalidate();
        break;
    case ControlKind::HistorySearchClear:
        impl_->vm.set_history_search({});
        impl_->refresh_history_ui();
        break;
    case ControlKind::HistorySortHeader:
        impl_->vm.toggle_history_sort(static_cast<HistorySortField>(hit->id));
        impl_->invalidate();
        break;
    case ControlKind::HistoryRow:
        if (const auto idx = static_cast<std::size_t>(hit->id);
            idx < impl_->vm.history_view().rows.size()) {
            const auto row = impl_->vm.history_view().rows[idx];
            impl_->vm.drill_down_row(row);
            impl_->refresh_history_ui();
        }
        break;
    case ControlKind::None:
        break;
    }
}

void NativeSettingsWindow::on_pointer_up_px(ClientPointPx /*point*/) {
    if (impl_->dragging_slider_id >= 0 || impl_->dragging_sv || impl_->dragging_hue) {
        impl_->dragging_slider_id = -1;
        impl_->dragging_sv = false;
        impl_->dragging_hue = false;
        if (::GetCapture() == impl_->hwnd) {
            ::ReleaseCapture();
        }
        impl_->invalidate();
    }
}

void NativeSettingsWindow::on_mouse_wheel(ClientPointPx point, int wheel_delta) {
    const float s = impl_->scale();
    const DipPoint pt{static_cast<float>(point.x_px) / s, static_cast<float>(point.y_px) / s};
    const float step = -static_cast<float>(wheel_delta) * 0.35F;
    if (impl_->connected_list_viewport.contains(pt)) {
        const float max_conn = std::max(
            0.0F, (static_cast<float>(impl_->vm.filtered_connected_apps().size()) * 24.0F) -
                      impl_->connected_list_viewport.height);
        const float next = std::clamp(impl_->connected_scroll_dip + step, 0.0F, max_conn);
        if (next != impl_->connected_scroll_dip) {
            impl_->connected_scroll_dip = next;
            impl_->invalidate();
        }
    } else if (impl_->history_body_viewport.contains(pt)) {
        const float max_hist =
            std::max(0.0F, (static_cast<float>(impl_->vm.history_view().rows.size()) * 32.0F) -
                               impl_->history_body_viewport.height);
        const float next = std::clamp(impl_->history_scroll_dip + step, 0.0F, max_hist);
        if (next != impl_->history_scroll_dip) {
            impl_->history_scroll_dip = next;
            impl_->invalidate();
        }
    } else {
        const auto vp = impl_->viewport_dip();
        const float clip_h = std::max(1.0F, vp.height - kHeaderHeightDip);
        const float max_main = impl_->max_main_scroll_dip(clip_h);
        const float next = std::clamp(impl_->main_scroll_dip + step, 0.0F, max_main);
        if (next != impl_->main_scroll_dip) {
            impl_->main_scroll_dip = next;
            impl_->invalidate();
        }
    }
}

void NativeSettingsWindow::on_char(wchar_t ch) {
    if (impl_->focused_input == FocusInput::None || ch < 0x20U || ch == 0x7FU) {
        return;
    }
    if (impl_->focused_input == FocusInput::ColorHex) {
        const bool hex =
            (ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f') || (ch >= L'A' && ch <= L'F');
        if (hex && impl_->picker_hex_draft.size() < 6U) {
            impl_->picker_hex_draft.push_back(static_cast<char>(ch));
            if (impl_->picker_hex_draft.size() == 6U) {
                impl_->picker_hsv = hex_to_hsv("#" + impl_->picker_hex_draft);
                impl_->set_color_hex(impl_->open_color, "#" + impl_->picker_hex_draft);
            } else {
                impl_->invalidate();
            }
        }
        return;
    }
    const std::string utf8 = wide_to_utf8({&ch, 1U});
    if (impl_->focused_input == FocusInput::Exclusion) {
        impl_->vm.set_exclusion_input(impl_->vm.exclusion_input() + utf8);
        impl_->notify_desired_height();
    } else if (impl_->focused_input == FocusInput::HistorySearch) {
        impl_->vm.set_history_search(impl_->vm.history_search() + utf8);
        impl_->refresh_history_ui();
        return;
    }
    impl_->caret_blink_ms = 0.0F;
    impl_->invalidate();
}

void NativeSettingsWindow::on_key_down(std::uint32_t vk) {
    if (vk == VK_ESCAPE) {
        if (impl_->open_select != OpenSelectKind::None ||
            impl_->open_color != OpenColorKind::None) {
            dismiss_overlays();
        } else if (impl_->focused_input != FocusInput::None) {
            impl_->focused_input = FocusInput::None;
            impl_->invalidate();
        }
        return;
    }
    if (impl_->focused_input == FocusInput::None) {
        return;
    }
    const bool ctrl = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
    auto pop_utf8 = [](std::string& s) {
        while (!s.empty()) {
            const auto b = static_cast<unsigned char>(s.back());
            s.pop_back();
            if ((b & 0xC0U) != 0x80U) {
                break;
            }
        }
    };
    if (vk == VK_BACK) {
        if (impl_->focused_input == FocusInput::ColorHex && !impl_->picker_hex_draft.empty()) {
            impl_->picker_hex_draft.pop_back();
            impl_->invalidate();
        } else if (impl_->focused_input == FocusInput::Exclusion) {
            std::string cur = impl_->vm.exclusion_input();
            pop_utf8(cur);
            impl_->vm.set_exclusion_input(std::move(cur));
            impl_->notify_desired_height();
            impl_->invalidate();
        } else if (impl_->focused_input == FocusInput::HistorySearch) {
            std::string cur = impl_->vm.history_search();
            pop_utf8(cur);
            impl_->vm.set_history_search(std::move(cur));
            impl_->refresh_history_ui(false);
        }
    } else if (vk == VK_RETURN) {
        if (impl_->focused_input == FocusInput::Exclusion) {
            if (const std::string t = impl_->vm.pending_exclusion_target(); !t.empty()) {
                auto next = impl_->vm.config();
                next.ranking.excluded_programs = impl_->vm.add_excluded_program(t);
                impl_->emit_config_change(next);
            }
        } else if (impl_->focused_input == FocusInput::ColorHex) {
            if (const auto norm = normalize_hex_color(impl_->picker_hex_draft); norm.has_value()) {
                impl_->picker_hsv = hex_to_hsv(*norm);
                impl_->picker_hex_draft = norm->substr(1U);
                impl_->set_color_hex(impl_->open_color, *norm);
            }
            impl_->open_color = OpenColorKind::None;
            impl_->focused_input = FocusInput::None;
            impl_->invalidate();
        }
    } else if (ctrl && vk == 'V') {
        const std::string pasted = clipboard_utf8_text(impl_->hwnd);
        if (pasted.empty()) {
            return;
        }
        if (impl_->focused_input == FocusInput::ColorHex) {
            if (const auto norm = normalize_hex_color(pasted); norm.has_value()) {
                impl_->picker_hsv = hex_to_hsv(*norm);
                impl_->picker_hex_draft = norm->substr(1U);
                impl_->set_color_hex(impl_->open_color, *norm);
            }
        } else if (impl_->focused_input == FocusInput::Exclusion) {
            impl_->vm.set_exclusion_input(impl_->vm.exclusion_input() + pasted);
            impl_->notify_desired_height();
            impl_->invalidate();
        } else if (impl_->focused_input == FocusInput::HistorySearch) {
            impl_->vm.set_history_search(impl_->vm.history_search() + pasted);
            impl_->refresh_history_ui(false);
        }
    }
}

HCURSOR NativeSettingsWindow::desired_cursor() const noexcept {
    switch (impl_->hovered_kind) {
    case ControlKind::ExclusionInput:
    case ControlKind::HistorySearchInput:
    case ControlKind::ColorHexInput:
        return ::LoadCursorW(nullptr, IDC_IBEAM);
    case ControlKind::ColorSvCanvas:
        return ::LoadCursorW(nullptr, IDC_CROSS);
    case ControlKind::TitleDrag:
    case ControlKind::None:
        return ::LoadCursorW(nullptr, IDC_ARROW);
    default:
        return ::LoadCursorW(nullptr, IDC_HAND);
    }
}

int NativeSettingsWindow::desired_height_dip() const noexcept {
    return impl_->desired_height_dip;
}

bool NativeSettingsWindow::has_active_animations() const noexcept {
    if (impl_->vm.has_active_animations() || impl_->select_anim.is_active() ||
        impl_->color_anim.is_active() || impl_->focused_input != FocusInput::None) {
        return true;
    }
    return std::ranges::any_of(impl_->history_bar_anims,
                               [](const auto& entry) noexcept { return entry.second.is_active(); });
}

SettingsTab NativeSettingsWindow::active_tab() const noexcept {
    return impl_->vm.active_tab();
}

const SettingsViewModel& NativeSettingsWindow::view_model() const noexcept {
    return impl_->vm;
}

std::vector<std::string> NativeSettingsWindow::add_excluded_program(std::string_view exe_name) {
    return impl_->vm.add_excluded_program(exe_name);
}

} // namespace nfm::host::surface
