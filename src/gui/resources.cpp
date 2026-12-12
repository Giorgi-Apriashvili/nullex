#include "gui/resources.hpp"

#include <windows.h>

namespace nullex::gui {

namespace {

struct Entry {
    std::wstring_view path;
    const wchar_t* resource;
    const wchar_t* content_type;
};

constexpr Entry entries[] = {
    {L"/", L"UI_INDEX_HTML", L"text/html; charset=utf-8"},
    {L"/index.html", L"UI_INDEX_HTML", L"text/html; charset=utf-8"},
    {L"/app.css", L"UI_APP_CSS", L"text/css; charset=utf-8"},
    {L"/app.js", L"UI_APP_JS", L"text/javascript; charset=utf-8"},
    {L"/logo.svg", L"UI_LOGO_SVG", L"image/svg+xml"},
    {L"/fonts/GeistMono.woff2", L"UI_FONT_GEIST_MONO", L"font/woff2"},
    {L"/fonts/GeistMono-Italic.woff2", L"UI_FONT_GEIST_MONO_ITALIC", L"font/woff2"},
};

std::optional<std::string_view> load_rcdata(const wchar_t* name) {
    HRSRC res = FindResourceW(nullptr, name, RT_RCDATA);
    if (!res) return std::nullopt;
    HGLOBAL loaded = LoadResource(nullptr, res);
    const void* data = loaded ? LockResource(loaded) : nullptr;
    if (!data) return std::nullopt;
    return std::string_view(static_cast<const char*>(data), SizeofResource(nullptr, res));
}

} // namespace

std::optional<EmbeddedFile> find_embedded(std::wstring_view path) {
    for (const auto& e : entries) {
        if (e.path == path) {
            if (auto data = load_rcdata(e.resource)) {
                return EmbeddedFile{*data, e.content_type};
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::optional<std::string_view> embedded_license() { return load_rcdata(L"NULLEX_LICENSE"); }

std::optional<std::string_view> embedded_font_license() {
    return load_rcdata(L"LICENCE_GEIST_MONO");
}

} // namespace nullex::gui
