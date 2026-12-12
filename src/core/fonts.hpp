#pragma once

#include <string>
#include <vector>

namespace nullex::core {

struct FontEntry {
    std::string name;
    bool monospace = false;
    bool bundled = false;
};

// Enumerates installed Windows fonts via DirectWrite (dwrite.dll), identifying monospace families
// accurately via IDWriteFont1::IsMonospacedFont(), with bundled Geist Mono listed first.
[[nodiscard]] std::vector<FontEntry> enumerate_system_fonts();

} // namespace nullex::core
