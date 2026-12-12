#include "network_flow_monitor/host/webview/webview_controller.h"

#include "network_flow_monitor/host/platform/webview2_environment.h"
#include "network_flow_monitor/host/platform/webview2_includes.h"
#include "network_flow_monitor/host/platform/win32_window.h"

#include <array>
#include <commctrl.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <windowsx.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/implements.h>

using namespace Microsoft::WRL;

namespace nfm::host::webview {

namespace {

constexpr UINT_PTR kWebViewChildSubclassId = 0x8899;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
LRESULT CALLBACK WebViewChildSubclassProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam,
                                          UINT_PTR uIdSubclass, DWORD_PTR /*dwRefData*/) {
    HWND parent = GetAncestor(hwnd, GA_ROOT);
    if (parent != nullptr) {
        if (msg == WM_MOUSEMOVE) {
            TRACKMOUSEEVENT tracking{.cbSize = sizeof(TRACKMOUSEEVENT),
                                     .dwFlags = TME_LEAVE,
                                     .hwndTrack = hwnd,
                                     .dwHoverTime = HOVER_DEFAULT};
            TrackMouseEvent(&tracking);
            PostMessageW(parent, platform::kWebSurfacePointerMoveMessage, wparam, lparam);
        } else if (msg == WM_LBUTTONUP) {
            PostMessageW(parent, platform::kWebSurfacePointerUpMessage, wparam, lparam);
        } else if (msg == WM_MOUSELEAVE) {
            PostMessageW(parent, platform::kWebSurfacePointerLeaveMessage, 0, 0);
        }
    }
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, WebViewChildSubclassProc, uIdSubclass);
    }
    return DefSubclassProc(hwnd, msg, wparam, lparam);
}

void SubclassWebViewChildren(HWND parent_hwnd) {
    if (parent_hwnd == nullptr) {
        return;
    }
    EnumChildWindows(
        parent_hwnd,
        [](HWND child, LPARAM) -> BOOL {
            SetWindowSubclass(child, WebViewChildSubclassProc, kWebViewChildSubclassId, 0);
            return TRUE;
        },
        0);
}
void UnsubclassWebViewChildren(HWND parent_hwnd) {
    if (parent_hwnd == nullptr) {
        return;
    }
    EnumChildWindows(
        parent_hwnd,
        [](HWND child, LPARAM) -> BOOL {
            RemoveWindowSubclass(child, WebViewChildSubclassProc, kWebViewChildSubclassId);
            return TRUE;
        },
        0);
}

// Minimal ICoreWebView2EnvironmentOptions implementation. The WebView2 SDK's C++ helper
// (WebView2EnvironmentOptions.h) relies on template constructs that clang cannot parse, and only
// AdditionalBrowserArguments is needed here.
class BrowserEnvironmentOptions final
    : public RuntimeClass<RuntimeClassFlags<ClassicCom>, ICoreWebView2EnvironmentOptions> {
  public:
    BrowserEnvironmentOptions() = default;

    IFACEMETHODIMP get_AdditionalBrowserArguments(LPWSTR* out_arguments) override {
        return CopyString(additional_browser_arguments_, out_arguments);
    }
    IFACEMETHODIMP put_AdditionalBrowserArguments(LPCWSTR arguments) override {
        additional_browser_arguments_ = arguments != nullptr ? arguments : L"";
        return S_OK;
    }
    IFACEMETHODIMP get_Language(LPWSTR* out_language) override {
        return CopyString(L"", out_language);
    }
    IFACEMETHODIMP put_Language(LPCWSTR /*language*/) override {
        return S_OK;
    }
    IFACEMETHODIMP get_TargetCompatibleBrowserVersion(LPWSTR* out_version) override {
        if (out_version == nullptr) {
            return E_POINTER;
        }
        LPWSTR version = nullptr;
        if (SUCCEEDED(GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)) &&
            version != nullptr) {
            *out_version = version;
            return S_OK;
        }
        *out_version = nullptr;
        return S_OK;
    }
    IFACEMETHODIMP put_TargetCompatibleBrowserVersion(LPCWSTR /*version*/) override {
        return S_OK;
    }
    IFACEMETHODIMP get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* out_enabled) override {
        if (out_enabled == nullptr) {
            return E_POINTER;
        }
        *out_enabled = FALSE;
        return S_OK;
    }
    IFACEMETHODIMP put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL /*enabled*/) override {
        return S_OK;
    }

  private:
    static HRESULT CopyString(const std::wstring& text, LPWSTR* out_value) {
        if (out_value == nullptr) {
            return E_POINTER;
        }
        if (text.empty()) {
            *out_value = nullptr;
            return S_OK;
        }
        const std::size_t bytes = (text.size() + 1U) * sizeof(wchar_t);
        auto* buffer = static_cast<LPWSTR>(CoTaskMemAlloc(bytes));
        if (buffer == nullptr) {
            return E_OUTOFMEMORY;
        }
        std::memcpy(buffer, text.c_str(), bytes);
        *out_value = buffer;
        return S_OK;
    }

    std::wstring additional_browser_arguments_;
};

ComPtr<ICoreWebView2Environment>& SharedEnvironment() {
    static ComPtr<ICoreWebView2Environment> shared_env;
    return shared_env;
}

std::size_t& ActiveControllerCount() noexcept {
    static std::size_t active_count = 0;
    return active_count;
}

} // namespace
struct WebView2Controller::Impl {
    std::shared_ptr<bool> alive_{std::make_shared<bool>(true)};
    HWND parent_hwnd_{nullptr};
    std::filesystem::path static_assets_dir_;
    std::wstring last_navigated_url_{L"https://nfm.local/index.html"};
    ComPtr<ICoreWebView2Environment> environment_;
    ComPtr<ICoreWebView2Controller> controller_;
    ComPtr<ICoreWebView2> webview_;

    WebMessageReceivedCallback message_cb_;
    NavigationCompletedCallback navigation_cb_;
    WebViewDiagnosticCallback diagnostic_cb_;
    RasterizationScaleChangedCallback scale_changed_cb_;
    double rasterization_scale_{0.0};
    bool is_ready_{false};
    bool is_creating_{false};
    bool navigation_pending_{false};
    bool has_completed_navigation_{false};
    bool desired_visible_{true};
    bool desired_low_memory_{false};
    bool is_suspended_{false};
    bool post_failing_{false};
    int last_width_px_{-1};
    int last_height_px_{-1};
    EventRegistrationToken message_token_{};
    EventRegistrationToken navigation_token_{};
    EventRegistrationToken new_window_token_{};
    EventRegistrationToken process_failed_token_{};
    EventRegistrationToken rasterization_scale_token_{};

    bool has_registered_controller_{false};

    void mark_controller_registered() noexcept {
        if (!has_registered_controller_) {
            has_registered_controller_ = true;
            ++ActiveControllerCount();
        }
    }

    void release_controller_registration() noexcept {
        if (has_registered_controller_) {
            has_registered_controller_ = false;
            auto& count = ActiveControllerCount();
            if (count > 0U) {
                --count;
            }
            if (count == 0U) {
                SharedEnvironment().Reset();
            }
        }
    }

    void reset_controller() {
        is_ready_ = false;
        is_creating_ = false;
        navigation_pending_ = false;
        has_completed_navigation_ = false;
        is_suspended_ = false;
        if (parent_hwnd_ != nullptr) {
            UnsubclassWebViewChildren(parent_hwnd_);
        }
        if (controller_.Get() != nullptr) {
            if (rasterization_scale_token_.value != 0) {
                ComPtr<ICoreWebView2Controller3> ctrl3;
                if (SUCCEEDED(controller_.As(&ctrl3)) && ctrl3.Get() != nullptr) {
                    static_cast<void>(
                        ctrl3->remove_RasterizationScaleChanged(rasterization_scale_token_));
                }
                rasterization_scale_token_ = {};
            }
            controller_->Close();
            controller_.Reset();
        }
        rasterization_scale_ = 0.0;
        webview_.Reset();
        environment_.Reset();
        release_controller_registration();
    }

    void refresh_rasterization_scale() noexcept {
        if (controller_.Get() == nullptr) {
            return;
        }
        ComPtr<ICoreWebView2Controller3> ctrl3;
        if (SUCCEEDED(controller_.As(&ctrl3)) && ctrl3.Get() != nullptr) {
            double scale = 0.0;
            if (SUCCEEDED(ctrl3->get_RasterizationScale(&scale)) && scale > 0.0) {
                rasterization_scale_ = scale;
            }
        }
    }
    void apply_memory_target_level() const {
        if (webview_.Get() == nullptr) {
            return;
        }
        ComPtr<ICoreWebView2_19> webview_v19;
        if (SUCCEEDED(webview_.As(&webview_v19)) && webview_v19.Get() != nullptr) {
            static_cast<void>(webview_v19->put_MemoryUsageTargetLevel(
                desired_low_memory_ ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
                                    : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL));
        }
    }

    void apply_memory_and_suspension_state() {
        if (webview_.Get() == nullptr) {
            return;
        }
        apply_memory_target_level();
        ComPtr<ICoreWebView2_3> webview_v3;
        if (SUCCEEDED(webview_.As(&webview_v3)) && webview_v3.Get() != nullptr) {
            if (desired_visible_) {
                if (is_suspended_) {
                    is_suspended_ = false;
                    const HRESULT resume_result = webview_v3->Resume();
                    if (FAILED(resume_result) && diagnostic_cb_) {
                        // A rejected resume leaves the surface rendering its last frame, so the
                        // failure must reach the diagnostic log.
                        diagnostic_cb_("WebView2 resume failed (hr=" +
                                       std::to_string(static_cast<std::uint32_t>(resume_result)) +
                                       ")");
                    }
                }
            } else if (is_ready_ && has_completed_navigation_ && !navigation_pending_ &&
                       !is_suspended_) {
                // A cold-started controller is intentionally invisible while its first navigation
                // runs, and it only becomes visible from NavigationCompleted. Suspending it before
                // that event pins a renderer that has no later visibility transition to wake it,
                // so only suspend a WebView that has finished presenting a page and is not loading.
                is_suspended_ = true;
                const auto alive = alive_;
                static_cast<void>(webview_v3->TrySuspend(
                    Callback<ICoreWebView2TrySuspendCompletedHandler>(
                        [this, alive](HRESULT error_code, BOOL is_successful) -> HRESULT {
                            if (!(*alive)) {
                                return S_OK;
                            }
                            // WebView2 rejects a suspend while the webview is still visible; only a
                            // real failure is worth a diagnostic line.
                            if (FAILED(error_code) || is_successful == FALSE) {
                                is_suspended_ = false;
                            }
                            if (FAILED(error_code) && diagnostic_cb_) {
                                diagnostic_cb_(
                                    "WebView2 suspend failed (hr=" +
                                    std::to_string(static_cast<std::uint32_t>(error_code)) + ")");
                            }
                            return S_OK;
                        })
                        .Get()));
            }
        }
    }
};
WebView2Controller::WebView2Controller() : impl_(std::make_unique<Impl>()) {}

WebView2Controller::~WebView2Controller() {
    if (impl_ && impl_->alive_) {
        *impl_->alive_ = false;
    }
    impl_->reset_controller();
}
bool WebView2Controller::initialize(HWND parent_hwnd,
                                    const std::filesystem::path& static_assets_dir) {
    impl_->parent_hwnd_ = parent_hwnd;
    impl_->static_assets_dir_ = static_assets_dir;
    if (impl_->parent_hwnd_ == nullptr || IsWindow(impl_->parent_hwnd_) == FALSE) {
        return false;
    }
    if (impl_->is_creating_) {
        return true;
    }
    impl_->is_creating_ = true;
    impl_->mark_controller_registered();

    // Browser flags must be supplied through ICoreWebView2EnvironmentOptions instead of
    // WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS: elevated hosts ignore the environment variable.
    // Chromium may keep a warm spare renderer per site; this on-demand settings surface only needs
    // one active renderer. Keep full V8 JIT enabled for faster cold startup because WebView2 is
    // reclaimed after the idle grace period rather than staying resident in the background.
    constexpr wchar_t kAdditionalBrowserArguments[] =
        L"--disable-features=CalculateNativeWinOcclusion,SpareRendererForSitePerProcess";
    const auto alive = impl_->alive_;
    auto create_controller_with_env = [this, alive](ICoreWebView2Environment* env) -> HRESULT {
        if (!(*alive)) {
            return S_OK;
        }
        if (impl_->parent_hwnd_ == nullptr || IsWindow(impl_->parent_hwnd_) == FALSE) {
            impl_->is_creating_ = false;
            impl_->release_controller_registration();
            return E_FAIL;
        }
        impl_->environment_ = env;
        return env->CreateCoreWebView2Controller(
            impl_->parent_hwnd_,
            Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                [this, alive](HRESULT ctrl_hr, ICoreWebView2Controller* ctrl) -> HRESULT {
                    if (!(*alive)) {
                        if (SUCCEEDED(ctrl_hr) && ctrl != nullptr) {
                            static_cast<void>(ctrl->Close());
                        }
                        WebView2Controller::release_shared_environment_if_unused();
                        return S_OK;
                    }
                    impl_->is_creating_ = false;
                    if (FAILED(ctrl_hr) || ctrl == nullptr) {
                        impl_->release_controller_registration();
                        SharedEnvironment().Reset();
                        if (impl_->diagnostic_cb_) {
                            impl_->diagnostic_cb_("WebView2 controller creation failed (hr=" +
                                                  std::to_string(static_cast<long long>(ctrl_hr)) +
                                                  ")");
                        }
                        return ctrl_hr;
                    }
                    impl_->controller_ = ctrl;
                    ctrl->get_CoreWebView2(&impl_->webview_);

                    if (impl_->webview_.Get() == nullptr) {
                        impl_->reset_controller();
                        return E_FAIL;
                    }
                    // Configure settings
                    ComPtr<ICoreWebView2Settings> settings;
                    if (SUCCEEDED(impl_->webview_->get_Settings(&settings)) &&
                        settings.Get() != nullptr) {
                        settings->put_IsScriptEnabled(TRUE);
                        settings->put_AreDefaultScriptDialogsEnabled(TRUE);
                        settings->put_IsWebMessageEnabled(TRUE);
                        settings->put_AreDevToolsEnabled(TRUE);
                        settings->put_AreDefaultContextMenusEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
                        settings->put_IsStatusBarEnabled(FALSE);
                    }

                    // Setup virtual host name mapping for static assets
                    ComPtr<ICoreWebView2_3> webview_v3;
                    if (SUCCEEDED(impl_->webview_.As(&webview_v3)) && webview_v3.Get() != nullptr &&
                        !impl_->static_assets_dir_.empty()) {
                        std::error_code ec;
                        auto abs_path = std::filesystem::absolute(impl_->static_assets_dir_, ec);
                        if (!ec && std::filesystem::exists(abs_path)) {
                            std::wstring folder_path = abs_path.wstring();
                            static_cast<void>(webview_v3->SetVirtualHostNameToFolderMapping(
                                L"nfm.local", folder_path.c_str(),
                                COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW));
                        }
                    }

                    // Navigation starting policy filter
                    impl_->webview_->add_NavigationStarting(
                        Callback<ICoreWebView2NavigationStartingEventHandler>(
                            [this,
                             alive](ICoreWebView2* /*sender*/,
                                    ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                                if (!(*alive)) {
                                    return S_OK;
                                }
                                impl_->navigation_pending_ = true;
                                LPWSTR uri_raw = nullptr;
                                if (SUCCEEDED(args->get_Uri(&uri_raw)) && uri_raw != nullptr) {
                                    std::wstring uri = uri_raw;
                                    CoTaskMemFree(uri_raw);
                                    if (!platform::WebView2Environment::is_allowed_navigation(
                                            uri)) {
                                        args->put_Cancel(TRUE);
                                    }
                                }
                                return S_OK;
                            })
                            .Get(),
                        &impl_->navigation_token_);

                    // Block new window requests
                    impl_->webview_->add_NewWindowRequested(
                        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                            [](ICoreWebView2* /*sender*/,
                               ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                                args->put_Handled(TRUE);
                                return S_OK;
                            })
                            .Get(),
                        &impl_->new_window_token_);

                    // Message received handler
                    impl_->webview_->add_WebMessageReceived(
                        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                            [this,
                             alive](ICoreWebView2* /*sender*/,
                                    ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                if (!(*alive)) {
                                    return S_OK;
                                }
                                LPWSTR msg_raw = nullptr;
                                HRESULT str_hr = args->TryGetWebMessageAsString(&msg_raw);
                                if (FAILED(str_hr) || msg_raw == nullptr) {
                                    static_cast<void>(args->get_WebMessageAsJson(&msg_raw));
                                }
                                if (msg_raw != nullptr) {
                                    int size_needed = WideCharToMultiByte(
                                        CP_UTF8, 0, msg_raw, -1, nullptr, 0, nullptr, nullptr);
                                    if (size_needed > 1) {
                                        std::string utf8_msg(size_needed - 1, '\0');
                                        WideCharToMultiByte(CP_UTF8, 0, msg_raw, -1,
                                                            utf8_msg.data(), size_needed, nullptr,
                                                            nullptr);
                                        if (impl_->message_cb_) {
                                            impl_->message_cb_(utf8_msg);
                                        }
                                    }
                                    CoTaskMemFree(msg_raw);
                                }
                                return S_OK;
                            })
                            .Get(),
                        &impl_->message_token_);

                    // Navigation completed handler
                    impl_->webview_->add_NavigationCompleted(
                        Callback<ICoreWebView2NavigationCompletedEventHandler>(
                            [this,
                             alive](ICoreWebView2* /*sender*/,
                                    ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                                if (!(*alive)) {
                                    return S_OK;
                                }
                                impl_->navigation_pending_ = false;
                                impl_->has_completed_navigation_ = true;
                                BOOL is_success = FALSE;
                                args->get_IsSuccess(&is_success);
                                int http_status = 200;
                                SubclassWebViewChildren(impl_->parent_hwnd_);
                                impl_->refresh_rasterization_scale();
                                if (impl_->navigation_cb_) {
                                    impl_->navigation_cb_(is_success == TRUE, http_status);
                                }
                                impl_->apply_memory_and_suspension_state();
                                return S_OK;
                            })
                            .Get(),
                        nullptr);

                    impl_->webview_->add_ProcessFailed(
                        Callback<ICoreWebView2ProcessFailedEventHandler>(
                            [this, alive](ICoreWebView2* /*sender*/,
                                          ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                                if (!(*alive)) {
                                    return S_OK;
                                }
                                COREWEBVIEW2_PROCESS_FAILED_KIND kind =
                                    COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
                                if (args != nullptr) {
                                    static_cast<void>(args->get_ProcessFailedKind(&kind));
                                }
                                if (impl_->diagnostic_cb_) {
                                    impl_->diagnostic_cb_(
                                        "WebView2 ProcessFailed triggered (kind=" +
                                        std::to_string(static_cast<int>(kind)) +
                                        "); attempting automatic recovery");
                                }
                                if (kind ==
                                    COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
                                    if (SharedEnvironment().Get() == impl_->environment_.Get()) {
                                        SharedEnvironment().Reset();
                                    }
                                    HWND hwnd = impl_->parent_hwnd_;
                                    auto assets = impl_->static_assets_dir_;
                                    impl_->reset_controller();
                                    if (impl_->desired_visible_) {
                                        static_cast<void>(initialize(hwnd, assets));
                                    }
                                } else if (impl_->webview_.Get() != nullptr) {
                                    if (FAILED(impl_->webview_->Reload())) {
                                        if (SharedEnvironment().Get() ==
                                            impl_->environment_.Get()) {
                                            SharedEnvironment().Reset();
                                        }
                                        HWND hwnd = impl_->parent_hwnd_;
                                        auto assets = impl_->static_assets_dir_;
                                        impl_->reset_controller();
                                        if (impl_->desired_visible_) {
                                            static_cast<void>(initialize(hwnd, assets));
                                        }
                                    }
                                }
                                return S_OK;
                            })
                            .Get(),
                        &impl_->process_failed_token_);

                    ComPtr<ICoreWebView2Controller2> ctrl2;
                    if (SUCCEEDED(impl_->controller_.As(&ctrl2)) && ctrl2.Get() != nullptr) {
                        COREWEBVIEW2_COLOR bg_color{.A = 0, .R = 0, .G = 0, .B = 0};
                        ctrl2->put_DefaultBackgroundColor(bg_color);
                    }

                    ComPtr<ICoreWebView2Controller3> ctrl3;
                    if (SUCCEEDED(impl_->controller_.As(&ctrl3)) && ctrl3.Get() != nullptr) {
                        ctrl3->put_BoundsMode(COREWEBVIEW2_BOUNDS_MODE_USE_RAW_PIXELS);
                        ctrl3->put_ShouldDetectMonitorScaleChanges(TRUE);
                        double initial_scale = 0.0;
                        if (SUCCEEDED(ctrl3->get_RasterizationScale(&initial_scale)) &&
                            initial_scale > 0.0) {
                            impl_->rasterization_scale_ = initial_scale;
                        }
                        static_cast<void>(ctrl3->add_RasterizationScaleChanged(
                            Callback<ICoreWebView2RasterizationScaleChangedEventHandler>(
                                [this, alive](ICoreWebView2Controller* sender,
                                              IUnknown* /*args*/) -> HRESULT {
                                    if (!(*alive) || sender == nullptr) {
                                        return S_OK;
                                    }
                                    ComPtr<ICoreWebView2Controller3> c3;
                                    if (SUCCEEDED(sender->QueryInterface(IID_PPV_ARGS(&c3))) &&
                                        c3.Get() != nullptr) {
                                        double scale = 0.0;
                                        if (SUCCEEDED(c3->get_RasterizationScale(&scale)) &&
                                            scale > 0.0) {
                                            impl_->rasterization_scale_ = scale;
                                            if (impl_->scale_changed_cb_) {
                                                impl_->scale_changed_cb_(scale);
                                            }
                                        }
                                    }
                                    return S_OK;
                                })
                                .Get(),
                            &impl_->rasterization_scale_token_));
                    }

                    // Resize controller to parent HWND client rect
                    RECT client_rect{};
                    GetClientRect(impl_->parent_hwnd_, &client_rect);
                    ctrl->put_Bounds(client_rect);
                    impl_->last_width_px_ = client_rect.right - client_rect.left;
                    impl_->last_height_px_ = client_rect.bottom - client_rect.top;
                    ctrl->put_IsVisible(impl_->desired_visible_ ? TRUE : FALSE);
                    SubclassWebViewChildren(impl_->parent_hwnd_);
                    impl_->is_ready_ = true;
                    impl_->apply_memory_and_suspension_state();
                    if (impl_->scale_changed_cb_ && impl_->rasterization_scale_ > 0.0) {
                        impl_->scale_changed_cb_(impl_->rasterization_scale_);
                    }
                    // Navigate to target URL
                    navigate(impl_->last_navigated_url_);
                    return S_OK;
                })
                .Get());
    };

    if (SharedEnvironment().Get() != nullptr) {
        HRESULT ctrl_hr = create_controller_with_env(SharedEnvironment().Get());
        if (SUCCEEDED(ctrl_hr)) {
            return true;
        }
        SharedEnvironment().Reset();
        impl_->is_creating_ = true;
    }

    std::wstring user_data_dir = platform::WebView2Environment::get_user_data_directory();
    ComPtr<BrowserEnvironmentOptions> environment_options = Make<BrowserEnvironmentOptions>();
    if (environment_options.Get() != nullptr) {
        static_cast<void>(
            environment_options->put_AdditionalBrowserArguments(kAdditionalBrowserArguments));
    }
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, user_data_dir.c_str(), environment_options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, alive, create_controller_with_env](HRESULT env_hr,
                                                      ICoreWebView2Environment* env) -> HRESULT {
                if (!(*alive)) {
                    WebView2Controller::release_shared_environment_if_unused();
                    return S_OK;
                }
                if (FAILED(env_hr) || env == nullptr) {
                    impl_->is_creating_ = false;
                    impl_->release_controller_registration();
                    if (impl_->diagnostic_cb_) {
                        impl_->diagnostic_cb_("WebView2 environment creation failed (hr=" +
                                              std::to_string(static_cast<long long>(env_hr)) + ")");
                    }
                    return env_hr;
                }
                SharedEnvironment() = env;
                return create_controller_with_env(env);
            })
            .Get());

    if (FAILED(hr)) {
        impl_->is_creating_ = false;
        impl_->release_controller_registration();
        if (impl_->diagnostic_cb_) {
            impl_->diagnostic_cb_("CreateCoreWebView2EnvironmentWithOptions failed (hr=" +
                                  std::to_string(static_cast<long long>(hr)) + ")");
        }
    }
    return SUCCEEDED(hr);
}

void WebView2Controller::resize(int width_px, int height_px) {
    if (impl_->controller_.Get() != nullptr) {
        bool child_mismatch = false;
        if (impl_->parent_hwnd_ != nullptr) {
            HWND child = GetWindow(impl_->parent_hwnd_, GW_CHILD);
            if (child != nullptr && IsWindow(child) != FALSE) {
                RECT child_rc{};
                if (GetClientRect(child, &child_rc) != FALSE) {
                    const int cw = child_rc.right - child_rc.left;
                    const int ch = child_rc.bottom - child_rc.top;
                    child_mismatch = (cw != width_px || ch != height_px);
                }
            }
        }
        if (impl_->last_width_px_ != width_px || impl_->last_height_px_ != height_px ||
            child_mismatch) {
            impl_->last_width_px_ = width_px;
            impl_->last_height_px_ = height_px;
            RECT bounds{.left = 0, .top = 0, .right = width_px, .bottom = height_px};
            impl_->controller_->put_Bounds(bounds);
        }
        if (impl_->desired_visible_) {
            impl_->controller_->put_IsVisible(TRUE);
        }
    }
}

void WebView2Controller::notify_parent_window_position_changed() {
    if (impl_->controller_.Get() != nullptr) {
        static_cast<void>(impl_->controller_->NotifyParentWindowPositionChanged());
    }
}

void WebView2Controller::set_visible(bool visible) {
    impl_->desired_visible_ = visible;
    if (impl_->controller_.Get() != nullptr) {
        if (visible) {
            impl_->refresh_rasterization_scale();
            impl_->apply_memory_and_suspension_state();
            impl_->controller_->put_IsVisible(TRUE);
        } else {
            impl_->controller_->put_IsVisible(FALSE);
            impl_->apply_memory_and_suspension_state();
        }
    }
}

void WebView2Controller::set_memory_target_low(bool low_memory) {
    impl_->desired_low_memory_ = low_memory;
    impl_->apply_memory_target_level();
}
void WebView2Controller::navigate(std::wstring_view url) {
    if (!url.empty()) {
        impl_->last_navigated_url_.assign(url);
    }
    if (impl_->webview_.Get() != nullptr && !url.empty()) {
        impl_->navigation_pending_ = true;
        std::wstring url_str(url);
        const HRESULT navigate_result = impl_->webview_->Navigate(url_str.c_str());
        if (FAILED(navigate_result)) {
            impl_->navigation_pending_ = false;
            if (impl_->diagnostic_cb_) {
                impl_->diagnostic_cb_("WebView2 navigate failed (hr=" +
                                      std::to_string(static_cast<std::uint32_t>(navigate_result)) +
                                      ")");
            }
        }
    }
}

void WebView2Controller::post_web_message_json(std::string_view json) {
    if (impl_->webview_.Get() != nullptr && !json.empty()) {
        int w_size =
            MultiByteToWideChar(CP_UTF8, 0, json.data(), static_cast<int>(json.size()), nullptr, 0);
        if (w_size > 0) {
            std::wstring w_json(w_size, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, json.data(), static_cast<int>(json.size()),
                                w_json.data(), w_size);
            const HRESULT post_result = impl_->webview_->PostWebMessageAsJson(w_json.c_str());
            if (FAILED(post_result)) {
                if (!impl_->post_failing_ && impl_->diagnostic_cb_) {
                    impl_->post_failing_ = true;
                    impl_->diagnostic_cb_("WebView2 PostWebMessageAsJson failed (hr=" +
                                          std::to_string(static_cast<std::uint32_t>(post_result)) +
                                          ")");
                }
            } else if (impl_->post_failing_) {
                impl_->post_failing_ = false;
                if (impl_->diagnostic_cb_) {
                    impl_->diagnostic_cb_("WebView2 PostWebMessageAsJson recovered");
                }
            }
        }
    }
}

void WebView2Controller::reload() {
    if (impl_->webview_.Get() == nullptr) {
        return;
    }
    impl_->navigation_pending_ = true;
    const HRESULT reload_result = impl_->webview_->Reload();
    if (FAILED(reload_result)) {
        impl_->navigation_pending_ = false;
        if (impl_->diagnostic_cb_) {
            impl_->diagnostic_cb_("WebView2 reload failed (hr=" +
                                  std::to_string(static_cast<std::uint32_t>(reload_result)) + ")");
        }
    }
}

void WebView2Controller::execute_script(std::wstring_view script) {
    if (impl_->webview_.Get() != nullptr && !script.empty()) {
        std::wstring script_str(script);
        impl_->webview_->ExecuteScript(script_str.c_str(), nullptr);
    }
}

void WebView2Controller::set_message_callback(WebMessageReceivedCallback callback) {
    impl_->message_cb_ = std::move(callback);
}

void WebView2Controller::set_navigation_callback(NavigationCompletedCallback callback) {
    impl_->navigation_cb_ = std::move(callback);
}
void WebView2Controller::set_diagnostic_callback(const WebViewDiagnosticCallback& callback) {
    impl_->diagnostic_cb_ = callback;
}
void WebView2Controller::set_rasterization_scale_callback(
    const RasterizationScaleChangedCallback& callback) {
    impl_->scale_changed_cb_ = callback;
}

double WebView2Controller::rasterization_scale() const noexcept {
    return impl_->rasterization_scale_;
}

bool WebView2Controller::is_ready() const noexcept {
    return impl_->is_ready_;
}

bool WebView2Controller::ensure_alive() {
    if (impl_->parent_hwnd_ == nullptr || IsWindow(impl_->parent_hwnd_) == FALSE) {
        return false;
    }
    if (impl_->is_creating_) {
        return true;
    }
    HWND child = GetWindow(impl_->parent_hwnd_, GW_CHILD);
    if (impl_->is_ready_ && impl_->controller_.Get() != nullptr &&
        impl_->webview_.Get() != nullptr && child != nullptr && IsWindow(child) != FALSE) {
        // Check both the cached controller size and the live Win32 child HWND client
        // rect/visibility without making a synchronous cross-process get_Bounds COM call on the UI
        // thread.
        RECT parent_rc{};
        RECT child_rc{};
        if (GetClientRect(impl_->parent_hwnd_, &parent_rc) != FALSE) {
            const int w = parent_rc.right - parent_rc.left;
            const int h = parent_rc.bottom - parent_rc.top;
            const bool has_child_rc = (GetClientRect(child, &child_rc) != FALSE);
            const int cw = has_child_rc ? (child_rc.right - child_rc.left) : -1;
            const int ch = has_child_rc ? (child_rc.bottom - child_rc.top) : -1;
            const bool child_hidden = (impl_->desired_visible_ && IsWindowVisible(child) == FALSE);
            if (w > 0 && h > 0 &&
                (impl_->last_width_px_ != w || impl_->last_height_px_ != h || cw != w || ch != h ||
                 child_hidden)) {
                impl_->last_width_px_ = -1;
                impl_->last_height_px_ = -1;
                resize(w, h);
            }
        }
        return true;
    }
    HWND hwnd = impl_->parent_hwnd_;
    auto assets = impl_->static_assets_dir_;
    impl_->reset_controller();
    return initialize(hwnd, assets);
}

void WebView2Controller::release_shared_environment_if_unused() noexcept {
    if (ActiveControllerCount() == 0U) {
        SharedEnvironment().Reset();
    }
}

} // namespace nfm::host::webview
