#include "gui/app_host.hpp"

#include "core/config.hpp"
#include "core/fonts.hpp"
#include "core/json.hpp"
#include "core/util.hpp"
#include "gui/resources.hpp"
#include "gui/tray.hpp"
#include "gui/webview.hpp"
#include "irc/manager.hpp"
#include "update/updater.hpp"

#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace nullex::gui {

namespace {

constexpr UINT wm_wake_ui = WM_APP + 1;
constexpr UINT wm_run_ui = WM_APP + 2;
constexpr UINT wm_show_window = WM_APP + 3;
constexpr UINT wm_quit_app = WM_APP + 4;
constexpr UINT_PTR timer_flush = 1;

constexpr UINT tray_id_show = 1001;
constexpr UINT tray_id_update = 1002;
constexpr UINT tray_id_quit = 1003;

constexpr ULONG_PTR copydata_irc_uri = 0x4E554C58; // 'NULX'

struct ChromePalette {
    COLORREF caption;
    COLORREF border;
    COLORREF text;
    bool dark;
};

ChromePalette palette_for_theme(std::string_view theme) {
    if (theme == "obsidian") return {RGB(4, 6, 11), RGB(24, 32, 48), RGB(243, 246, 248), true};
    if (theme == "slate") return {RGB(24, 28, 38), RGB(49, 59, 80), RGB(245, 247, 250), true};
    if (theme == "mist") return {RGB(238, 241, 246), RGB(188, 198, 214), RGB(17, 24, 39), false};
    if (theme == "paper") return {RGB(235, 231, 223), RGB(191, 183, 166), RGB(28, 25, 23), false};
    return {RGB(15, 18, 25), RGB(38, 47, 66), RGB(243, 246, 248), true}; // carbon (default)
}

void apply_win11_chrome(HWND hwnd, std::string_view theme) {
    const auto pal = palette_for_theme(theme);
    const BOOL dark = pal.dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    const DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &pal.caption, sizeof(pal.caption));
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &pal.border, sizeof(pal.border));
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &pal.text, sizeof(pal.text));
}

std::optional<std::string> extract_irc_uri_arg() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return std::nullopt;
    std::optional<std::string> found;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = core::to_utf8(argv[i]);
        if (arg.starts_with("irc://") || arg.starts_with("ircs://")) {
            found = arg;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

bool has_cli_flag(std::wstring_view flag) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool found = false;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring_view(argv[i]) == flag) {
            found = true;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

std::optional<int> handle_cli_flags() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return std::nullopt;
    std::optional<int> exit_code;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--version" || arg == L"-v") {
            if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                FILE* fp = nullptr;
                freopen_s(&fp, "CONOUT$", "w", stdout);
            }
            const std::string out = std::format("Nullex {}\n", NULLEX_VERSION);
            DWORD written = 0;
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), out.data(), static_cast<DWORD>(out.size()),
                      &written, nullptr);
            exit_code = 0;
            break;
        }
        if (arg == L"--check-update") {
            const auto res = update::check_latest();
            exit_code = res ? (res->update_available ? 10 : 0) : 1;
            break;
        }
    }
    LocalFree(argv);
    return exit_code;
}

class AppController {
public:
    explicit AppController(HINSTANCE inst) : instance_(inst) {}

    int run(int show_cmd) {
        if (auto code = handle_cli_flags()) return *code;

        const bool post_update = has_cli_flag(L"--post-update");

        // Single-instance guard: bring existing window to front and forward any irc:// URI.
        // When relaunched by the updater (--post-update), wait briefly for the exiting old
        // instance to finish flushing logs/WebView2 and release the mutex.
        HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\Nullex.SingleInstance.v1");
        bool already_running = mutex && GetLastError() == ERROR_ALREADY_EXISTS;
        if (already_running && post_update) {
            const DWORD wr = WaitForSingleObject(mutex, 10'000);
            if (wr == WAIT_OBJECT_0 || wr == WAIT_ABANDONED) {
                already_running = false;
            }
        }
        if (already_running) {
            if (HWND existing = FindWindowW(window_class_name, nullptr)) {
                if (auto uri = extract_irc_uri_arg()) {
                    COPYDATASTRUCT cds{};
                    cds.dwData = copydata_irc_uri;
                    cds.cbData = static_cast<DWORD>(uri->size());
                    cds.lpData = uri->data();
                    SendMessageW(existing, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds));
                }
                PostMessageW(existing, wm_show_window, 0, 0);
            }
            CloseHandle(mutex);
            return 0;
        }

        struct MutexGuard {
            HANDLE h;
            ~MutexGuard() {
                if (h) {
                    ReleaseMutex(h);
                    CloseHandle(h);
                }
            }
        } mutex_guard{mutex};

        update::cleanup_old_binary();

        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        struct ComGuard {
            ~ComGuard() { CoUninitialize(); }
        } com_guard;

        taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

        manager_ = std::make_unique<irc::IrcManager>();
        (void)manager_->start();
        const auto cfg = manager_->config_copy();

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &AppController::wnd_proc_thunk;
        wc.hInstance = instance_;
        wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(1));
        wc.hIconSm = static_cast<HICON>(
            LoadImageW(instance_, MAKEINTRESOURCEW(1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        const auto pal = palette_for_theme(cfg.ui.theme);
        wc.hbrBackground = CreateSolidBrush(pal.caption);
        wc.lpszClassName = window_class_name;
        RegisterClassExW(&wc);

        const int x = cfg.ui.window_x >= 0 ? cfg.ui.window_x : CW_USEDEFAULT;
        const int y = cfg.ui.window_y >= 0 ? cfg.ui.window_y : CW_USEDEFAULT;
        const int w = cfg.ui.window_w > 0 ? cfg.ui.window_w : 1320;
        const int h = cfg.ui.window_h > 0 ? cfg.ui.window_h : 840;

        hwnd_ = CreateWindowExW(0, window_class_name, L"Nullex", WS_OVERLAPPEDWINDOW, x, y, w, h,
                                nullptr, nullptr, instance_, this);
        if (!hwnd_) {
            manager_->stop();
            return 1;
        }

        apply_win11_chrome(hwnd_, cfg.ui.theme);
        tray_.add(hwnd_, wc.hIconSm ? wc.hIconSm : wc.hIcon, wc.hIcon, L"Nullex — Pure IRC Relay");

        manager_->set_callbacks(
            [this]() {
                if (hwnd_) PostMessageW(hwnd_, wm_wake_ui, 0, 0);
            },
            [this](irc::NotificationEvent ev) {
                run_on_ui([this, ev = std::move(ev)]() { handle_notification(ev); });
            });

        WebViewHost::Options wv_opts;
        wv_opts.user_data_dir = (core::local_app_data_dir() / L"webview2").wstring();
        wv_opts.background = pal.caption;
        if (auto dev_dir = core::getenv_utf8("NULLEX_DEV_UI_DIR"); dev_dir && !dev_dir->empty()) {
            wv_opts.dev_ui_dir = core::to_wide(*dev_dir);
        }
        if (auto dt = core::getenv_utf8("NULLEX_DEVTOOLS"); dt && *dt == "1") {
            wv_opts.dev_tools = true;
        }

        webview_.start(
            hwnd_, std::move(wv_opts),
            [this](const std::string& msg_json) { handle_ui_message(msg_json); },
            [this](HRESULT hr) {
                if (FAILED(hr)) {
                    MessageBoxW(hwnd_,
                                L"Nullex requires the Microsoft Edge WebView2 Runtime.\n"
                                L"Download it from https://go.microsoft.com/fwlink/p/?LinkId=2124703",
                                L"Nullex", MB_OK | MB_ICONERROR);
                    PostMessageW(hwnd_, wm_quit_app, 0, 0);
                }
            });

        SetTimer(hwnd_, timer_flush, 16, nullptr);
        ShowWindow(hwnd_, cfg.ui.window_maximized ? SW_SHOWMAXIMIZED : show_cmd);
        UpdateWindow(hwnd_);

        if (auto uri = extract_irc_uri_arg()) {
            manager_->open_irc_uri(*uri);
        }

        if (cfg.ui.auto_check_updates) {
            check_updates_async(true);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        update_stop_.request_stop();
        if (update_thread_.joinable()) update_thread_.join();
        KillTimer(hwnd_, timer_flush);
        webview_.close();
        tray_.remove();
        manager_->stop();
        return static_cast<int>(msg.wParam);
    }

private:
    static LRESULT CALLBACK wnd_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        AppController* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<AppController*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        } else {
            self = reinterpret_cast<AppController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->wnd_proc(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }

    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
            tray_.readd();
            return 0;
        }

        switch (msg) {
        case WM_SIZE: {
            if (wp != SIZE_MINIMIZED) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                webview_.resize(rc);
            }
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize.x = 760;
            mmi->ptMinTrackSize.y = 520;
            return 0;
        }
        case WM_SETFOCUS:
            webview_.focus();
            return 0;
        case WM_KEYDOWN:
            if (wp == 'Q' && (GetKeyState(VK_CONTROL) & 0x8000) != 0 &&
                (GetKeyState(VK_MENU) & 0x8000) == 0 && (GetKeyState(VK_SHIFT) & 0x8000) == 0) {
                force_quit_ = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        case WM_CLOSE: {
            const auto cfg = manager_->config_copy();
            save_window_placement();
            if (!force_quit_ && cfg.ui.minimize_to_tray) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY:
            save_window_placement();
            PostQuitMessage(0);
            return 0;
        case wm_wake_ui:
            flush_ui_events();
            return 0;
        case WM_TIMER:
            if (wp == timer_flush) flush_ui_events();
            return 0;
        case wm_run_ui: {
            std::unique_ptr<std::function<void()>> fn(reinterpret_cast<std::function<void()>*>(lp));
            if (fn && *fn) (*fn)();
            return 0;
        }
        case wm_show_window:
            restore_window();
            return 0;
        case wm_quit_app:
            force_quit_ = true;
            DestroyWindow(hwnd);
            return 0;
        case WM_COPYDATA: {
            const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
            if (cds && cds->dwData == copydata_irc_uri && cds->lpData && cds->cbData > 0) {
                std::string_view uri(static_cast<const char*>(cds->lpData), cds->cbData);
                manager_->open_irc_uri(uri);
            }
            return TRUE;
        }
        case TrayIcon::callback_message:
            handle_tray_event(LOWORD(lp));
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
            case tray_id_show: restore_window(); return 0;
            case tray_id_update:
                restore_window();
                check_updates_async(false);
                return 0;
            case tray_id_quit:
                force_quit_ = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        default: break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void run_on_ui(std::function<void()> fn) {
        if (!hwnd_) return;
        auto* heap = new std::function<void()>(std::move(fn));
        if (!PostMessageW(hwnd_, wm_run_ui, 0, reinterpret_cast<LPARAM>(heap))) {
            delete heap;
        }
    }

    void restore_window() {
        if (!hwnd_) return;
        if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
        else ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);
        webview_.focus();
    }

    void save_window_placement() {
        if (!hwnd_ || !manager_) return;
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (!GetWindowPlacement(hwnd_, &wp)) return;
        auto cfg = manager_->config_copy();
        cfg.ui.window_x = wp.rcNormalPosition.left;
        cfg.ui.window_y = wp.rcNormalPosition.top;
        cfg.ui.window_w = wp.rcNormalPosition.right - wp.rcNormalPosition.left;
        cfg.ui.window_h = wp.rcNormalPosition.bottom - wp.rcNormalPosition.top;
        cfg.ui.window_maximized = (wp.showCmd == SW_SHOWMAXIMIZED);
        (void)manager_->update_ui_config(std::move(cfg.ui));
    }

    void handle_tray_event(UINT ev) {
        if (ev == NIN_SELECT || ev == NIN_KEYSELECT || ev == WM_LBUTTONDBLCLK ||
            ev == NIN_BALLOONUSERCLICK) {
            restore_window();
        } else if (ev == WM_CONTEXTMENU || ev == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, tray_id_show, L"Open Nullex");
            AppendMenuW(menu, MF_STRING, tray_id_update, L"Check for updates");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, tray_id_quit, L"Quit Nullex\tCtrl+Q");
            POINT pt{};
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd_);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
            DestroyMenu(menu);
        }
    }

    void handle_notification(const irc::NotificationEvent& ev) {
        const auto cfg = manager_->config_copy();
        if (ev.is_dm && !cfg.ui.notify_dm) return;
        if (!ev.is_dm && !cfg.ui.notify_mentions) return;
        const bool focused = (GetForegroundWindow() == hwnd_) && IsWindowVisible(hwnd_);
        if (focused) return;

        const std::string title =
            ev.is_dm ? std::format("{} ({})", ev.sender, ev.network_name)
                     : std::format("{} in {} ({})", ev.sender, ev.target, ev.network_name);
        tray_.notify(core::to_wide(title), core::to_wide(ev.text));
    }

    void post_json(const core::json::Value& v) {
        if (ui_ready_ && webview_.ready()) webview_.post_json(core::json::stringify(v));
    }

    void flush_ui_events() {
        if (!ui_ready_ || !manager_) return;
        auto batch = manager_->drain_ui_events(128);
        if (batch.empty()) return;
        core::json::Value arr = core::json::Value::array();
        for (auto& ev : batch) arr.push(std::move(ev));
        post_json(core::json::Value::object()
                      .set("type", core::json::Value::string("batch"))
                      .set("events", std::move(arr)));
    }

    void handle_ui_message(const std::string& raw) {
        auto doc = core::json::parse(raw);
        if (!doc || doc->kind != core::json::Value::Kind::object_v) return;
        const auto type = doc->string_of("type").value_or("");

        if (type == "init") {
            ui_ready_ = true;
            auto state = manager_->full_state_json();
            state.set("webviewVersion", core::json::Value::string(webview_.browser_version()));
            state.set("license",
                      core::json::Value::string(std::string(embedded_license().value_or(""))));
            state.set("fontLicense",
                      core::json::Value::string(std::string(embedded_font_license().value_or(""))));
            if (system_fonts_.empty()) system_fonts_ = core::enumerate_system_fonts();
            core::json::Value fonts_arr = core::json::Value::array();
            for (const auto& f : system_fonts_) {
                fonts_arr.push(core::json::Value::object()
                                   .set("name", core::json::Value::string(f.name))
                                   .set("mono", core::json::Value::boolean(f.monospace))
                                   .set("bundled", core::json::Value::boolean(f.bundled)));
            }
            state.set("systemFonts", std::move(fonts_arr));
            state.set("installMode",
                      core::json::Value::string(update::detect_install_mode() ==
                                                        update::InstallMode::installer
                                                    ? "installer"
                                                    : "portable"));
            state.set("startWithWindows",
                      core::json::Value::boolean(core::is_autostart_enabled()));
            state.set("defaultLogsDir",
                      core::json::Value::string(
                          core::to_utf8((core::app_data_dir() / L"logs").wstring())));
            state.set("activeLogsDir",
                      core::json::Value::string(
                          core::to_utf8(manager_->active_logs_dir().wstring())));
            post_json(state);
            if (last_update_check_) post_update_state(*last_update_check_);
            flush_ui_events();
            return;
        }

        if (type == "connect") {
            manager_->connect_network(doc->string_of("net").value_or(""));
        } else if (type == "disconnect") {
            manager_->disconnect_network(doc->string_of("net").value_or(""));
        } else if (type == "send") {
            manager_->send_input(doc->string_of("net").value_or(""),
                                 doc->string_of("target").value_or("*status"),
                                 doc->string_of("text").value_or(""));
        } else if (type == "selectBuffer") {
            const std::string net = doc->string_of("net").value_or("");
            const std::string tgt = doc->string_of("target").value_or("*status");
            manager_->mark_read(net, tgt);
            post_json(manager_->buffer_messages_json(net, tgt));
            post_json(manager_->buffer_members_json(net, tgt));
        } else if (type == "markRead") {
            manager_->mark_read(doc->string_of("net").value_or(""),
                                doc->string_of("target").value_or("*status"));
        } else if (type == "openQuery") {
            manager_->open_query(doc->string_of("net").value_or(""),
                                 doc->string_of("nick").value_or(""));
        } else if (type == "closeBuffer") {
            manager_->close_buffer(doc->string_of("net").value_or(""),
                                   doc->string_of("target").value_or(""));
        } else if (type == "clearBuffer") {
            manager_->clear_buffer(doc->string_of("net").value_or(""),
                                   doc->string_of("target").value_or(""));
        } else if (type == "saveNetwork") {
            handle_save_network(*doc);
        } else if (type == "removeNetwork") {
            (void)manager_->remove_network(doc->string_of("net").value_or(""));
        } else if (type == "saveUiConfig") {
            handle_save_ui_config(*doc);
        } else if (type == "searchLogs") {
            handle_search_logs(*doc);
        } else if (type == "jumpToMessage") {
            handle_jump_to_message(*doc);
        } else if (type == "loadHistory") {
            handle_load_history(*doc);
        } else if (type == "openLogsFolder") {
            handle_open_logs_folder(*doc);
        } else if (type == "checkUpdate") {
            check_updates_async(false);
        } else if (type == "installUpdate") {
            install_update_async();
        } else if (type == "quitApp") {
            force_quit_ = true;
            if (hwnd_) PostMessageW(hwnd_, wm_quit_app, 0, 0);
        } else if (type == "openExternal") {
            const std::string url = doc->string_of("url").value_or("");
            if (url.starts_with("https://") || url.starts_with("http://")) {
                ShellExecuteW(nullptr, L"open", core::to_wide(url).c_str(), nullptr, nullptr,
                              SW_SHOWNORMAL);
            } else if (url.starts_with("irc://") || url.starts_with("ircs://")) {
                manager_->open_irc_uri(url);
            }
        }
    }

    void handle_save_network(const core::json::Value& doc) {
        const auto* net_v = doc.find("network");
        if (!net_v || net_v->kind != core::json::Value::Kind::object_v) return;
        core::Config tmp;
        core::json::Value wrap = core::json::Value::object().set(
            "networks", core::json::Value::array({*net_v}));
        auto parsed = core::Config::from_json(wrap);
        if (!parsed || parsed->networks.empty()) return;

        auto net = std::move(parsed->networks.front());
        // Preserve fields not exposed in the network modal when editing an existing entry.
        if (!net.id.empty()) {
            const auto existing_cfg = manager_->config_copy();
            if (const auto* old_net = existing_cfg.find_network(net.id)) {
                if (net.perform.empty()) net.perform = old_net->perform;
                if (net.quit_message.empty()) net.quit_message = old_net->quit_message;
            }
        }
        std::optional<std::string> sasl_pass;
        if (auto p = doc.string_of("saslPassword")) sasl_pass = std::move(*p);
        std::optional<std::string> srv_pass;
        if (auto p = doc.string_of("serverPassword")) srv_pass = std::move(*p);

        const bool connect_now = doc.bool_of("connectNow").value_or(false);
        const std::string id = net.id;
        if (auto r = manager_->upsert_network(std::move(net), std::move(sasl_pass), std::move(srv_pass));
            !r) {
            post_json(core::json::Value::object()
                          .set("type", core::json::Value::string("toast"))
                          .set("level", core::json::Value::string("error"))
                          .set("text", core::json::Value::string(r.error())));
            return;
        }
        if (connect_now) {
            const auto cfg = manager_->config_copy();
            const std::string target_id = id.empty() && !cfg.networks.empty()
                                              ? cfg.networks.back().id
                                              : id;
            manager_->connect_network(target_id);
        }
    }

    void handle_save_ui_config(const core::json::Value& doc) {
        const auto* ui_v = doc.find("ui");
        if (!ui_v || ui_v->kind != core::json::Value::Kind::object_v) return;
        core::json::Value wrap = core::json::Value::object().set("ui", *ui_v);
        auto parsed = core::Config::from_json(wrap);
        if (!parsed) return;
        auto cur = manager_->config_copy().ui;
        parsed->ui.window_x = cur.window_x;
        parsed->ui.window_y = cur.window_y;
        parsed->ui.window_w = cur.window_w;
        parsed->ui.window_h = cur.window_h;
        parsed->ui.window_maximized = cur.window_maximized;
        if (hwnd_) {
            apply_win11_chrome(hwnd_, parsed->ui.theme);
            webview_.set_background(palette_for_theme(parsed->ui.theme).caption);
        }
        if (auto autostart = doc.bool_of("startWithWindows")) {
            if (*autostart != core::is_autostart_enabled()) {
                if (auto r = core::set_autostart_enabled(*autostart); !r) {
                    post_json(core::json::Value::object()
                                  .set("type", core::json::Value::string("toast"))
                                  .set("level", core::json::Value::string("error"))
                                  .set("text", core::json::Value::string(r.error())));
                }
            }
            post_json(core::json::Value::object()
                          .set("type", core::json::Value::string("autostartState"))
                          .set("enabled", core::json::Value::boolean(core::is_autostart_enabled())));
        }
        (void)manager_->update_ui_config(std::move(parsed->ui));
    }

    void handle_search_logs(const core::json::Value& doc) {
        irc::SearchQuery q;
        q.text = doc.string_of("query").value_or("");
        q.network_id = doc.string_of("net").value_or("");
        q.target = doc.string_of("target").value_or("");
        q.max_results = 150;
        const std::int64_t req_id = doc.int_of("reqId").value_or(0);

        manager_->thread_pool().post([this, q = std::move(q), req_id]() mutable {
            auto hits = manager_->search_logs_sync(std::move(q));
            core::json::Value arr = core::json::Value::array();
            for (const auto& h : hits) arr.push(h.to_json());
            auto resp = core::json::Value::object()
                            .set("type", core::json::Value::string("searchResults"))
                            .set("reqId", core::json::Value::integer(req_id))
                            .set("entries", std::move(arr));
            run_on_ui([this, resp = std::move(resp)]() { post_json(resp); });
        });
    }

    void handle_jump_to_message(const core::json::Value& doc) {
        const std::string net = doc.string_of("net").value_or("");
        const std::string tgt = doc.string_of("target").value_or("");
        const std::int64_t ts = doc.int_of("ts").value_or(0);
        if (net.empty() || tgt.empty()) return;
        manager_->jump_to_message(net, tgt, ts);
    }

    void handle_load_history(const core::json::Value& doc) {
        const std::string net = doc.string_of("net").value_or("");
        const std::string tgt = doc.string_of("target").value_or("");
        if (net.empty() || tgt.empty()) return;
        const bool all = doc.bool_of("all").value_or(false);
        manager_->load_buffer_history(net, tgt, all, true);
    }

    void handle_open_logs_folder(const core::json::Value& doc) {
        const std::string custom = std::string(core::trim(doc.string_of("path").value_or("")));
        std::filesystem::path dir =
            custom.empty() ? manager_->active_logs_dir() : std::filesystem::path(core::to_wide(custom));
        std::error_code ec;
        if (custom.empty()) {
            std::filesystem::create_directories(dir, ec);
        } else if (!std::filesystem::exists(dir, ec)) {
            post_json(core::json::Value::object()
                          .set("type", core::json::Value::string("toast"))
                          .set("level", core::json::Value::string("error"))
                          .set("text", core::json::Value::string("Log directory does not exist")));
            return;
        }
        ShellExecuteW(nullptr, L"open", dir.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    void post_update_state(const update::CheckResult& cr) {
        using core::json::Value;
        post_json(Value::object()
                      .set("type", Value::string("updateStatus"))
                      .set("state", Value::string(cr.update_available ? "available" : "upToDate"))
                      .set("current", Value::string(update::to_string(cr.current)))
                      .set("latest", Value::string(update::to_string(cr.latest.version)))
                      .set("tag", Value::string(cr.latest.tag))
                      .set("page", Value::string(cr.latest.page))
                      .set("notes", Value::string(cr.latest.notes)));
    }

    void check_updates_async(bool silent) {
        if (update_busy_.exchange(true)) return;
        if (!silent) {
            post_json(core::json::Value::object()
                          .set("type", core::json::Value::string("updateStatus"))
                          .set("state", core::json::Value::string("checking")));
        }
        if (update_thread_.joinable()) update_thread_.join();
        update_thread_ = std::jthread([this, silent](std::stop_token) {
            auto res = update::check_latest();
            update_busy_.store(false);
            run_on_ui([this, silent, res = std::move(res)]() mutable {
                if (!res) {
                    if (!silent) {
                        post_json(core::json::Value::object()
                                      .set("type", core::json::Value::string("updateStatus"))
                                      .set("state", core::json::Value::string("error"))
                                      .set("error", core::json::Value::string(res.error())));
                    }
                    return;
                }
                last_update_check_ = *res;
                post_update_state(*res);
            });
        });
    }

    void install_update_async() {
        if (!last_update_check_ || !last_update_check_->update_available) return;
        if (update_busy_.exchange(true)) return;
        const auto check = *last_update_check_;

        if (update_thread_.joinable()) update_thread_.join();
        update_stop_ = std::stop_source{};
        update_thread_ = std::jthread([this, check](std::stop_token) {
            auto verified = update::download_and_verify(
                check,
                [this](const update::DownloadProgress& p) {
                    run_on_ui([this, p]() {
                        post_json(core::json::Value::object()
                                      .set("type", core::json::Value::string("updateProgress"))
                                      .set("phase", core::json::Value::string(p.phase))
                                      .set("received",
                                           core::json::Value::integer(static_cast<std::int64_t>(p.received_bytes)))
                                      .set("total",
                                           core::json::Value::integer(static_cast<std::int64_t>(p.total_bytes))));
                    });
                },
                update_stop_.get_token());

            if (!verified) {
                update_busy_.store(false);
                run_on_ui([this, err = verified.error()]() {
                    post_json(core::json::Value::object()
                                  .set("type", core::json::Value::string("updateStatus"))
                                  .set("state", core::json::Value::string("error"))
                                  .set("error", core::json::Value::string(err)));
                });
                return;
            }

            auto applied = update::apply_verified_update(*verified, check.mode);
            update_busy_.store(false);
            if (!applied) {
                run_on_ui([this, err = applied.error()]() {
                    post_json(core::json::Value::object()
                                  .set("type", core::json::Value::string("updateStatus"))
                                  .set("state", core::json::Value::string("error"))
                                  .set("error", core::json::Value::string(err)));
                });
                return;
            }
            if (hwnd_) PostMessageW(hwnd_, wm_quit_app, 0, 0);
        });
    }

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT taskbar_created_msg_ = 0;
    bool ui_ready_ = false;
    bool force_quit_ = false;

    std::unique_ptr<irc::IrcManager> manager_;
    WebViewHost webview_;
    TrayIcon tray_;
    std::vector<core::FontEntry> system_fonts_;

    std::optional<update::CheckResult> last_update_check_;
    std::atomic<bool> update_busy_{false};
    std::stop_source update_stop_;
    std::jthread update_thread_;
};

} // namespace

int run_app(HINSTANCE instance, int show_cmd) {
    AppController app(instance);
    return app.run(show_cmd);
}

} // namespace nullex::gui
