#include "core/fonts.hpp"

#include "core/util.hpp"

#include <windows.h>

#include <dwrite_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <set>

using Microsoft::WRL::ComPtr;

namespace nullex::core {

std::vector<FontEntry> enumerate_system_fonts() {
    std::vector<FontEntry> out;
    out.push_back(FontEntry{.name = "Geist Mono", .monospace = true, .bundled = true});

    ComPtr<IDWriteFactory> factory;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(factory.GetAddressOf()))) ||
        !factory) {
        return out;
    }

    ComPtr<IDWriteFontCollection> collection;
    if (FAILED(factory->GetSystemFontCollection(&collection, FALSE)) || !collection) {
        return out;
    }

    std::set<std::string> seen;
    seen.insert("geist mono");

    std::vector<FontEntry> system_fonts;
    const UINT32 count = collection->GetFontFamilyCount();
    system_fonts.reserve(count);

    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IDWriteFontFamily> family;
        if (FAILED(collection->GetFontFamily(i, &family)) || !family) continue;

        ComPtr<IDWriteLocalizedStrings> names;
        if (FAILED(family->GetFamilyNames(&names)) || !names) continue;

        UINT32 idx = 0;
        BOOL exists = FALSE;
        if (FAILED(names->FindLocaleName(L"en-us", &idx, &exists)) || !exists) idx = 0;

        UINT32 len = 0;
        if (FAILED(names->GetStringLength(idx, &len)) || len == 0) continue;
        std::wstring wname(len + 1, L'\0');
        if (FAILED(names->GetString(idx, wname.data(), len + 1))) continue;
        wname.resize(len);

        std::string name = to_utf8(wname);
        if (name.empty() || name.front() == '@') continue;
        const std::string key = to_lower_ascii(name);
        if (!seen.insert(key).second) continue;

        bool is_mono = false;
        ComPtr<IDWriteFont> font;
        if (SUCCEEDED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_REGULAR,
                                                   DWRITE_FONT_STRETCH_NORMAL,
                                                   DWRITE_FONT_STYLE_NORMAL, &font)) &&
            font) {
            ComPtr<IDWriteFont1> font1;
            if (SUCCEEDED(font.As(&font1)) && font1) {
                is_mono = font1->IsMonospacedFont() != FALSE;
            }
        }
        system_fonts.push_back(FontEntry{.name = std::move(name), .monospace = is_mono, .bundled = false});
    }

    std::ranges::sort(system_fonts, [](const FontEntry& a, const FontEntry& b) {
        if (a.monospace != b.monospace) return a.monospace > b.monospace;
        return to_lower_ascii(a.name) < to_lower_ascii(b.name);
    });

    for (auto& f : system_fonts) out.push_back(std::move(f));
    return out;
}

} // namespace nullex::core
