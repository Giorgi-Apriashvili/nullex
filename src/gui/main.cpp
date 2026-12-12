#include "gui/app_host.hpp"

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_cmd) {
    return nullex::gui::run_app(instance, show_cmd);
}
