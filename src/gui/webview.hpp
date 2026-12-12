#pragma once

#include <windows.h>

#include <objbase.h>

#include <WebView2.h>
#include <wrl/client.h>

#include <filesystem>
#include <functional>
#include <string>

namespace nullex::gui {

// Hosts Microsoft Edge WebView2 serving embedded UI files from https://nullex.ui/.
class WebViewHost {
public:
    struct Options {
        std::wstring user_data_dir;
        std::wstring dev_ui_dir;
        bool dev_tools = false;
        COLORREF background = RGB(4, 6, 11);
    };

    using OnMessage = std::function<void(const std::string& json)>;
    using OnReady = std::function<void(HRESULT)>;

    HRESULT start(HWND hwnd, Options options, OnMessage on_message, OnReady on_ready);
    void resize(const RECT& bounds);
    void set_background(COLORREF color);
    void post_json(const std::string& json);
    void focus();
    void close();

    [[nodiscard]] bool ready() const { return webview_ != nullptr; }
    [[nodiscard]] std::string browser_version() const;

private:
    HRESULT on_environment(HRESULT result, ICoreWebView2Environment* env);
    HRESULT on_controller(HRESULT result, ICoreWebView2Controller* controller);
    HRESULT handle_web_resource(ICoreWebView2WebResourceRequestedEventArgs* args);
    void fail(HRESULT hr);

    HWND hwnd_ = nullptr;
    Options options_;
    OnMessage on_message_;
    OnReady on_ready_;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment> env_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
    int restore_count_ = 0;
};

} // namespace nullex::gui
