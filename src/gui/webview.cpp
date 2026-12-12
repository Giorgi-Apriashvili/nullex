#include "gui/webview.hpp"

#include "core/util.hpp"
#include "gui/resources.hpp"

#include <shellapi.h>
#include <shlwapi.h>
#include <wrl/event.h>

#include <string_view>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace nullex::gui {

namespace {

constexpr const wchar_t* ui_origin = L"https://nullex.ui";
constexpr const wchar_t* ui_index = L"https://nullex.ui/index.html";

struct CoString {
    LPWSTR p = nullptr;
    ~CoString() { CoTaskMemFree(p); }
    [[nodiscard]] std::wstring_view view() const { return p ? std::wstring_view(p) : std::wstring_view{}; }
};

const wchar_t* mime_for_path(std::wstring_view path) {
    if (path.ends_with(L".html")) return L"text/html; charset=utf-8";
    if (path.ends_with(L".css")) return L"text/css; charset=utf-8";
    if (path.ends_with(L".js")) return L"text/javascript; charset=utf-8";
    if (path.ends_with(L".svg")) return L"image/svg+xml";
    if (path.ends_with(L".woff2")) return L"font/woff2";
    return L"application/octet-stream";
}

bool is_safe_external_url(std::wstring_view url) {
    if (!url.starts_with(L"https://") && !url.starts_with(L"http://")) return false;
    return url.find_first_of(L" \"'<>\\`") == std::wstring_view::npos;
}

} // namespace

HRESULT WebViewHost::start(HWND hwnd, Options options, OnMessage on_message, OnReady on_ready) {
    hwnd_ = hwnd;
    options_ = std::move(options);
    on_message_ = std::move(on_message);
    on_ready_ = std::move(on_ready);

    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, options_.user_data_dir.empty() ? nullptr : options_.user_data_dir.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this](HRESULT result, ICoreWebView2Environment* env) {
                return on_environment(result, env);
            })
            .Get());
    if (FAILED(hr)) fail(hr);
    return hr;
}

void WebViewHost::fail(HRESULT hr) {
    if (on_ready_) {
        auto cb = std::move(on_ready_);
        on_ready_ = nullptr;
        cb(hr);
    }
}

HRESULT WebViewHost::on_environment(HRESULT result, ICoreWebView2Environment* env) {
    if (FAILED(result) || !env) {
        fail(FAILED(result) ? result : E_FAIL);
        return S_OK;
    }
    env_ = env;

    const HRESULT hr = env_->CreateCoreWebView2Controller(
        hwnd_,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this](HRESULT r, ICoreWebView2Controller* c) { return on_controller(r, c); })
            .Get());
    if (FAILED(hr)) fail(hr);
    return S_OK;
}

HRESULT WebViewHost::on_controller(HRESULT result, ICoreWebView2Controller* controller) {
    if (FAILED(result) || !controller) {
        fail(FAILED(result) ? result : E_FAIL);
        return S_OK;
    }
    controller_ = controller;
    controller_->get_CoreWebView2(&webview_);
    if (!webview_) {
        fail(E_FAIL);
        return S_OK;
    }

    // Match Nullex obsidian background immediately so there is zero white flash.
    ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(controller_.As(&ctrl2)) && ctrl2) {
        COREWEBVIEW2_COLOR bg{255, GetRValue(options_.background), GetGValue(options_.background),
                              GetBValue(options_.background)};
        ctrl2->put_DefaultBackgroundColor(bg);
    }

    // Force dark preferred color scheme (dark scrollbars, dark native inputs).
    ComPtr<ICoreWebView2_13> wv13;
    if (SUCCEEDED(webview_.As(&wv13)) && wv13) {
        ComPtr<ICoreWebView2Profile> profile;
        if (SUCCEEDED(wv13->get_Profile(&profile)) && profile) {
            profile->put_PreferredColorScheme(COREWEBVIEW2_PREFERRED_COLOR_SCHEME_DARK);
        }
    }

    ComPtr<ICoreWebView2Settings> settings;
    if (SUCCEEDED(webview_->get_Settings(&settings)) && settings) {
        settings->put_AreDefaultScriptDialogsEnabled(FALSE);
        settings->put_IsStatusBarEnabled(FALSE);
        settings->put_IsZoomControlEnabled(TRUE);
        settings->put_AreDevToolsEnabled(options_.dev_tools ? TRUE : FALSE);
        settings->put_AreDefaultContextMenusEnabled(options_.dev_tools ? TRUE : FALSE);
        ComPtr<ICoreWebView2Settings3> settings3;
        if (SUCCEEDED(settings.As(&settings3)) && settings3) {
            settings3->put_AreBrowserAcceleratorKeysEnabled(options_.dev_tools ? TRUE : FALSE);
        }
    }

    // Serve UI exclusively from virtual origin https://nullex.ui/
    webview_->AddWebResourceRequestedFilter(L"https://nullex.ui/*",
                                            COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
    EventRegistrationToken tok{};
    webview_->add_WebResourceRequested(
        Callback<ICoreWebView2WebResourceRequestedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) {
                return handle_web_resource(args);
            })
            .Get(),
        &tok);

    webview_->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) {
                CoString raw;
                if (SUCCEEDED(args->get_WebMessageAsJson(&raw.p)) && raw.p && on_message_) {
                    on_message_(core::to_utf8(raw.view()));
                }
                return S_OK;
            })
            .Get(),
        &tok);

    // Block navigations outside https://nullex.ui/; open safe http/https links externally.
    webview_->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
                CoString uri;
                if (SUCCEEDED(args->get_Uri(&uri.p)) && !uri.view().starts_with(ui_origin)) {
                    args->put_Cancel(TRUE);
                    if (is_safe_external_url(uri.view())) {
                        ShellExecuteW(nullptr, L"open", uri.p, nullptr, nullptr, SW_SHOWNORMAL);
                    }
                }
                return S_OK;
            })
            .Get(),
        &tok);

    webview_->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) {
                args->put_Handled(TRUE);
                CoString uri;
                if (SUCCEEDED(args->get_Uri(&uri.p)) && is_safe_external_url(uri.view())) {
                    ShellExecuteW(nullptr, L"open", uri.p, nullptr, nullptr, SW_SHOWNORMAL);
                }
                return S_OK;
            })
            .Get(),
        &tok);

    webview_->add_ProcessFailed(
        Callback<ICoreWebView2ProcessFailedEventHandler>(
            [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*) {
                if (restore_count_ < 3 && webview_) {
                    ++restore_count_;
                    webview_->Navigate(ui_index);
                }
                return S_OK;
            })
            .Get(),
        &tok);

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    resize(rc);
    controller_->put_IsVisible(TRUE);
    webview_->Navigate(ui_index);

    if (on_ready_) {
        auto cb = std::move(on_ready_);
        on_ready_ = nullptr;
        cb(S_OK);
    }
    return S_OK;
}

HRESULT WebViewHost::handle_web_resource(ICoreWebView2WebResourceRequestedEventArgs* args) {
    ComPtr<ICoreWebView2WebResourceRequest> req;
    if (FAILED(args->get_Request(&req)) || !req) return S_OK;
    CoString uri;
    if (FAILED(req->get_Uri(&uri.p)) || !uri.p) return S_OK;

    std::wstring_view sv = uri.view();
    if (!sv.starts_with(ui_origin)) return S_OK;
    sv.remove_prefix(std::wstring_view(ui_origin).size());
    if (const auto q = sv.find(L'?'); q != std::wstring_view::npos) sv = sv.substr(0, q);
    if (sv.empty() || sv == L"/") sv = L"/index.html";

    std::string disk_buf;
    std::string_view payload;
    const wchar_t* content_type = mime_for_path(sv);

    // Optional live-reload UI directory for local development (NULLEX_DEV_UI_DIR).
    if (!options_.dev_ui_dir.empty() && sv.find(L"..") == std::wstring_view::npos) {
        std::wstring rel(sv.substr(1));
        const auto disk_path = std::filesystem::path(options_.dev_ui_dir) / rel;
        if (auto content = core::read_file(disk_path)) {
            disk_buf = std::move(*content);
            payload = disk_buf;
        }
    }

    if (payload.empty()) {
        if (auto emb = find_embedded(sv)) {
            payload = emb->data;
            content_type = emb->content_type;
        }
    }

    ComPtr<ICoreWebView2WebResourceResponse> resp;
    if (payload.empty()) {
        env_->CreateWebResourceResponse(nullptr, 404, L"Not Found",
                                        L"Content-Type: text/plain\r\n", &resp);
    } else {
        ComPtr<IStream> stream;
        stream.Attach(SHCreateMemStream(reinterpret_cast<const BYTE*>(payload.data()),
                                        static_cast<UINT>(payload.size())));
        std::wstring headers = std::wstring(L"Content-Type: ") + content_type +
                               L"\r\nCache-Control: no-store\r\n"
                               L"Content-Security-Policy: default-src 'self' 'unsafe-inline'; "
                               L"img-src 'self' data:; connect-src 'none';\r\n";
        env_->CreateWebResourceResponse(stream.Get(), 200, L"OK", headers.c_str(), &resp);
    }
    if (resp) args->put_Response(resp.Get());
    return S_OK;
}

void WebViewHost::resize(const RECT& bounds) {
    if (controller_) controller_->put_Bounds(bounds);
}

void WebViewHost::set_background(COLORREF color) {
    options_.background = color;
    if (!controller_) return;
    ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(controller_.As(&ctrl2)) && ctrl2) {
        COREWEBVIEW2_COLOR bg{255, GetRValue(color), GetGValue(color), GetBValue(color)};
        ctrl2->put_DefaultBackgroundColor(bg);
    }
}

void WebViewHost::post_json(const std::string& json) {
    if (!webview_) return;
    const std::wstring wide = core::to_wide(json);
    webview_->PostWebMessageAsJson(wide.c_str());
}

void WebViewHost::focus() {
    if (controller_) controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

void WebViewHost::close() {
    if (controller_) {
        controller_->Close();
        controller_.Reset();
    }
    webview_.Reset();
    env_.Reset();
}

std::string WebViewHost::browser_version() const {
    if (!env_) return {};
    CoString ver;
    if (SUCCEEDED(env_->get_BrowserVersionString(&ver.p)) && ver.p) {
        return core::to_utf8(ver.view());
    }
    return {};
}

} // namespace nullex::gui
