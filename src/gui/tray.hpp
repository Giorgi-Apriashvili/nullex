#pragma once

#include <windows.h>

#include <shellapi.h>

#include <string_view>

namespace nullex::gui {

class TrayIcon {
public:
    static constexpr UINT callback_message = WM_APP + 20;

    TrayIcon() = default;
    ~TrayIcon() { remove(); }

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool add(HWND hwnd, HICON icon, HICON large_icon, std::wstring_view tip);
    bool readd();
    void set_tip(std::wstring_view tip);
    void notify(std::wstring_view title, std::wstring_view body);
    void remove();

private:
    NOTIFYICONDATAW data_{};
    HICON large_icon_ = nullptr;
    bool added_ = false;
};

} // namespace nullex::gui
