#pragma once

#include "core/util.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace nullex::core::crypto {

using Sha256Digest = std::array<std::uint8_t, 32>;

[[nodiscard]] Result<Sha256Digest> sha256(std::span<const std::uint8_t> data);
[[nodiscard]] Result<Sha256Digest> sha256(std::string_view data);
[[nodiscard]] Result<Sha256Digest> sha256_file(const std::filesystem::path& path);

[[nodiscard]] std::string to_hex(std::span<const std::uint8_t> bytes);
[[nodiscard]] bool ct_equal(std::string_view a, std::string_view b);

} // namespace nullex::core::crypto
