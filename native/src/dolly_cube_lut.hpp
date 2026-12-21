#pragma once
// 3D colour lookup tables for the Post-FX suite: a strict `.cube` parser, the
// five built-in presets generated procedurally, and the custom-LUT file name
// rules. Pure CPU and engine-free, so it builds and tests anywhere.
//
// Data order is red fastest (the `.cube` convention), which is also the
// Texture3D upload order: x = R, y = G, z = B. Do not wrap this header in a
// namespace named `dolly` (see AGENTS.md rule 1).

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace post_fx {

constexpr int kLutMinSize = 2;
constexpr int kLutMaxSize = 65;
constexpr int kBuiltinLutSize = 33;
// Largest `.cube` file accepted (a 65-point cube at ~30 bytes a row is ~8 MB).
constexpr std::size_t kMaxCubeFileBytes = 16u * 1024u * 1024u;
// Custom LUT file names travel in a 64-byte NUL-padded wire field.
constexpr std::size_t kLutFileBytes = 64;

// Built-in presets in wire order; kPresetCustom selects the user's `.cube` file.
constexpr int kPresetNeutral = 0;
constexpr int kPresetPrintFilmWarm = 1;
constexpr int kPresetTealAmber = 2;
constexpr int kPresetBleachBypass = 3;
constexpr int kPresetCoolNocturne = 4;
constexpr int kPresetCustom = 5;
constexpr int kBuiltinPresetCount = 5;

// Display labels in wire order (index 5 is "Custom .cube").
const char* preset_label(int preset) noexcept;

struct CubeLut {
    int size = 0;
    std::vector<float> rgb;
    float domain_min[3]{0.0f, 0.0f, 0.0f};
    float domain_max[3]{1.0f, 1.0f, 1.0f};
    bool valid() const noexcept {
        return size >= kLutMinSize && size <= kLutMaxSize &&
               rgb.size() == std::size_t(size) * std::size_t(size) * std::size_t(size) * 3u;
    }
};

bool parse_cube(std::string_view text, CubeLut& out, std::string* error = nullptr);

CubeLut builtin_preset(int preset, int size = kBuiltinLutSize);

void sample(const CubeLut& lut, const float in[3], float out[3]) noexcept;

// A strict custom-LUT basename: 1..63 bytes of printable UTF-8, ending in
// ".cube" (any case), with no '/', '\\', ':', "..", control characters or a
// leading dot / trailing space or dot, and not a reserved device name.
bool valid_lut_basename(std::string_view name) noexcept;

std::filesystem::path user_lut_directory();

bool load_cube_file(const std::filesystem::path& directory, std::string_view name, CubeLut& out,
                    std::string* error = nullptr);

std::vector<std::uint16_t> to_rgba16f(const CubeLut& lut);
std::uint16_t float_to_half(float value) noexcept;

}
