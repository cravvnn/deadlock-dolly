#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace dolly {
struct HeroPortrait {
    unsigned width = 0, height = 0;
    std::vector<std::uint8_t> bgra;
};
std::string hero_portrait_key(const char* model_path) noexcept;
HeroPortrait load_hero_portrait(const std::filesystem::path& directory_vpk,
                                const char* model_path) noexcept;
std::vector<std::pair<std::string, HeroPortrait>> load_hero_portraits(
    const std::filesystem::path& directory_vpk, const std::vector<std::string>& model_paths) noexcept;
const std::vector<std::string>& known_hero_portrait_keys() noexcept;
HeroPortrait decode_hero_portrait(const std::vector<std::uint8_t>& resource) noexcept;
}
