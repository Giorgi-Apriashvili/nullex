#pragma once

#include <windows.h>

#include <string_view>

namespace nullex::gui {

// Window class name used for single-instance activation and Inno Setup upgrade coordination.
inline constexpr const wchar_t* window_class_name = L"Nullex.MainWindow";

// Runs the Nullex Windows 11 desktop application (or handles --version / --check-update flags).
int run_app(HINSTANCE instance, int show_cmd);

} // namespace nullex::gui
