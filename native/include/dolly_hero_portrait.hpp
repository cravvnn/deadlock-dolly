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
// Normalized lowercase model stem used as a stable cache key (empty if invalid).
std::string hero_portrait_key(const char* model_path) noexcept;
// Worker-only, bounded disk reads. No game artwork is bundled or written to disk.
HeroPortrait load_hero_portrait(const std::filesystem::path& directory_vpk,
                                const char* model_path) noexcept;
// Load multiple hero portraits in a single pass over pak01_dir.vpk's directory tree.
std::vector<std::pair<std::string, HeroPortrait>> load_hero_portraits(
    const std::filesystem::path& directory_vpk, const std::vector<std::string>& model_paths) noexcept;
// All known canonical hero portrait stems for one-shot worker preload (Audio/Anim/Replay pickers).
const std::vector<std::string>& known_hero_portrait_keys() noexcept;
HeroPortrait decode_hero_portrait(const std::vector<std::uint8_t>& resource) noexcept;
} // namespace dolly
