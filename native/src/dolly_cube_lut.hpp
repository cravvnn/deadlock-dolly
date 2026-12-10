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
    int size = 0;              // points per axis
    std::vector<float> rgb;    // size^3 * 3 floats, red fastest
    float domain_min[3]{0.0f, 0.0f, 0.0f};
    float domain_max[3]{1.0f, 1.0f, 1.0f};
    bool valid() const noexcept {
        return size >= kLutMinSize && size <= kLutMaxSize &&
               rgb.size() == std::size_t(size) * std::size_t(size) * std::size_t(size) * 3u;
    }
};

// Parses a `.cube` text. Accepts LUT_3D_SIZE 2..65, DOMAIN_MIN / DOMAIN_MAX and
// LUT_3D_INPUT_RANGE; skips TITLE, `#` comments and blank lines. Rejects 1D LUTs,
// sizes outside 2..65, a row count other than size^3, non-finite or malformed
// values, unknown keywords and a domain whose max is not above its min. On
// failure `out` is untouched and `error` (when given) says why.
bool parse_cube(std::string_view text, CubeLut& out, std::string* error = nullptr);

// The built-in preset `preset` (0..4) at `size` points (the same maths as the
// design reference renders). An identity cube for anything out of range.
CubeLut builtin_preset(int preset, int size = kBuiltinLutSize);

// Trilinear lookup of `in` (display-encoded, clamped to the domain), as the
// shader samples it. For tests and CPU previews.
void sample(const CubeLut& lut, const float in[3], float out[3]) noexcept;

// A strict custom-LUT basename: 1..63 bytes of printable UTF-8, ending in
// ".cube" (any case), with no '/', '\\', ':', "..", control characters or a
// leading dot / trailing space or dot, and not a reserved device name.
bool valid_lut_basename(std::string_view name) noexcept;

// The user LUT folder: %LOCALAPPDATA%\DeadlockDolly\luts (empty when the
// variable is missing). dolly/post_fx.py lut_directory() is the same folder.
std::filesystem::path user_lut_directory();

// Loads `name` (a valid basename) from `directory`, refusing anything that does
// not resolve to a regular file directly inside it or exceeds kMaxCubeFileBytes.
bool load_cube_file(const std::filesystem::path& directory, std::string_view name, CubeLut& out,
                    std::string* error = nullptr);

// IEEE half-float RGBA texels for a R16G16B16A16_FLOAT Texture3D (alpha 1).
std::vector<std::uint16_t> to_rgba16f(const CubeLut& lut);
std::uint16_t float_to_half(float value) noexcept;

} // namespace post_fx
