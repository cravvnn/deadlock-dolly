#include "dolly_cube_lut.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <system_error>

namespace post_fx {
namespace {

constexpr float kLuma[3] = {0.2126f, 0.7152f, 0.0722f};

bool fail(std::string* error, const char* message) {
    if (error)
        *error = message;
    return false;
}

bool is_space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\v' || c == '\f';
}

// Splits one line into whitespace-separated tokens (at most `cap`); returns the
// count, or cap + 1 when there are more.
std::size_t tokens(std::string_view line, std::string_view* out, std::size_t cap) {
    std::size_t n = 0, i = 0;
    while (i < line.size()) {
        while (i < line.size() && is_space(line[i]))
            ++i;
        if (i >= line.size())
            break;
        std::size_t j = i;
        while (j < line.size() && !is_space(line[j]))
            ++j;
        if (n == cap)
            return cap + 1;
        out[n++] = line.substr(i, j - i);
        i = j;
    }
    return n;
}

bool number(std::string_view token, float& value) {
    const char* first = token.data();
    const char* last = first + token.size();
    if (first != last && *first == '+')
        ++first;
    const auto result = std::from_chars(first, last, value);
    return result.ec == std::errc() && result.ptr == last && std::isfinite(value);
}

bool integer(std::string_view token, int& value) {
    const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
    return result.ec == std::errc() && result.ptr == token.data() + token.size();
}

float clamp01(float v) noexcept {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float smoothstep(float e0, float e1, float x) noexcept {
    const float t = clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

float sig(float x, float a) noexcept {
    x = (std::min)((std::max)(x, 1e-5f), 1.0f - 1e-5f);
    const float p = std::pow(x, a), q = std::pow(1.0f - x, a);
    return p / (p + q);
}

float luma(const float c[3]) noexcept {
    return c[0] * kLuma[0] + c[1] * kLuma[1] + c[2] * kLuma[2];
}

struct Grade {
    float contrast, sat;
    float shadow[3], high[3];
    float lift = 0.0f, roll = 1.0f, pivot_gain = 1.0f;
};

// The reference grade: an S-curve, saturation about luma, split-toned shadows
// and highlights, a highlight roll-off and a lifted black.
void grade(const Grade& g, const float in[3], float out[3]) noexcept {
    float x[3];
    for (int i = 0; i < 3; ++i) {
        x[i] = clamp01(in[i] * g.pivot_gain);
        x[i] = x[i] + g.contrast * (sig(x[i], 1.6f) - x[i]);
    }
    const float lum = luma(x);
    const float shadow_w =
        std::pow((std::max)(1.0f - lum, 0.0f), 2.2f) * smoothstep(0.0f, 0.08f, lum);
    const float high_w = std::pow((std::max)(lum, 0.0f), 1.6f);
    for (int i = 0; i < 3; ++i) {
        float v = lum + (x[i] - lum) * g.sat;
        v += g.shadow[i] * shadow_w;
        v += g.high[i] * high_w;
        v = 1.0f - std::pow(1.0f - clamp01(v), g.roll);
        out[i] = clamp01(g.lift + (1.0f - g.lift) * v);
    }
}

void preset_colour(int preset, const float in[3], float out[3]) noexcept {
    switch (preset) {
    case kPresetPrintFilmWarm: {
        // Print-film emulation: dense teal-leaning shadows, warm rolled highlights,
        // and saturated reds held dense rather than neon.
        static const Grade g{0.55f, 0.90f, {-0.030f, 0.012f, 0.040f},
                             {0.035f, 0.008f, -0.060f}, 0.012f, 1.12f, 1.03f};
        float y[3];
        grade(g, in, y);
        const float lum = luma(y);
        const float chroma = (std::max)({y[0], y[1], y[2]}) - (std::min)({y[0], y[1], y[2]});
        for (int i = 0; i < 3; ++i)
            out[i] = clamp01(lum + (y[i] - lum) * (1.0f - 0.14f * chroma));
        return;
    }
    case kPresetTealAmber: {
        static const Grade g{0.40f, 1.05f, {-0.050f, 0.020f, 0.060f}, {0.050f, 0.015f, -0.070f}};
        grade(g, in, out);
        return;
    }
    case kPresetBleachBypass: {
        static const Grade g{0.85f, 0.45f, {0.0f, 0.004f, 0.010f}, {0.0f, 0.0f, -0.010f}, 0.0f,
                             1.05f};
        grade(g, in, out);
        return;
    }
    case kPresetCoolNocturne: {
        static const Grade g{0.45f, 0.78f, {-0.035f, 0.000f, 0.055f}, {-0.035f, 0.000f, 0.035f},
                             0.008f, 1.0f, 0.94f};
        grade(g, in, out);
        return;
    }
    default:
        for (int i = 0; i < 3; ++i)
            out[i] = in[i];
        return;
    }
}

bool ascii_iequal(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z')
            x = char(x - 'A' + 'a');
        if (y >= 'A' && y <= 'Z')
            y = char(y - 'A' + 'a');
        if (x != y)
            return false;
    }
    return true;
}

std::filesystem::path utf8_path(std::string_view text) {
#if defined(__cpp_char8_t)
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
#else
    return std::filesystem::u8path(text.begin(), text.end());
#endif
}

} // namespace

const char* preset_label(int preset) noexcept {
    static const char* const labels[] = {"Neutral",       "Print Film Warm", "Teal & Amber",
                                         "Bleach Bypass", "Cool Nocturne",   "Custom .cube"};
    return preset >= 0 && preset <= kPresetCustom ? labels[preset] : "Neutral";
}

bool parse_cube(std::string_view text, CubeLut& out, std::string* error) {
    if (text.size() > kMaxCubeFileBytes)
        return fail(error, "The .cube file is too large.");
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);
    CubeLut lut;
    std::size_t expected = 0, rows = 0;
    bool have_min = false, have_max = false;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string_view::npos)
            end = text.size();
        std::string_view line = text.substr(pos, end - pos);
        pos = end + 1;
        if (line.find('\0') != std::string_view::npos)
            return fail(error, "The .cube file holds a NUL byte.");
        const std::size_t hash = line.find('#');
        if (hash != std::string_view::npos)
            line = line.substr(0, hash);
        std::string_view tok[5];
        const std::size_t n = tokens(line, tok, 4);
        if (n == 0) {
            if (end == text.size())
                break;
            continue;
        }
        const char lead = tok[0][0];
        const bool keyword = (lead >= 'A' && lead <= 'Z') || (lead >= 'a' && lead <= 'z');
        if (keyword) {
            if (rows)
                return fail(error, "A .cube keyword follows the table data.");
            if (tok[0] == "TITLE")
                continue; // the title may hold any text
            if (tok[0] == "LUT_1D_SIZE" || tok[0] == "LUT_1D_INPUT_RANGE")
                return fail(error, "1D LUTs are not supported; use a 3D .cube.");
            if (tok[0] == "LUT_3D_SIZE") {
                int size = 0;
                if (n != 2 || !integer(tok[1], size))
                    return fail(error, "LUT_3D_SIZE is malformed.");
                if (lut.size)
                    return fail(error, "LUT_3D_SIZE appears twice.");
                if (size < kLutMinSize || size > kLutMaxSize)
                    return fail(error, "LUT_3D_SIZE must be between 2 and 65.");
                lut.size = size;
                expected = std::size_t(size) * std::size_t(size) * std::size_t(size);
                lut.rgb.reserve(expected * 3);
                continue;
            }
            if (tok[0] == "DOMAIN_MIN" || tok[0] == "DOMAIN_MAX") {
                float v[3];
                if (n != 4 || !number(tok[1], v[0]) || !number(tok[2], v[1]) ||
                    !number(tok[3], v[2]))
                    return fail(error, "DOMAIN_MIN / DOMAIN_MAX is malformed.");
                float* dst = tok[0] == "DOMAIN_MIN" ? lut.domain_min : lut.domain_max;
                (tok[0] == "DOMAIN_MIN" ? have_min : have_max) = true;
                std::memcpy(dst, v, sizeof(v));
                continue;
            }
            if (tok[0] == "LUT_3D_INPUT_RANGE") {
                float lo = 0, hi = 0;
                if (n != 3 || !number(tok[1], lo) || !number(tok[2], hi))
                    return fail(error, "LUT_3D_INPUT_RANGE is malformed.");
                for (int i = 0; i < 3; ++i) {
                    lut.domain_min[i] = lo;
                    lut.domain_max[i] = hi;
                }
                have_min = have_max = true;
                continue;
            }
            return fail(error, "The .cube file holds an unknown keyword.");
        }
        if (!lut.size)
            return fail(error, "Table data comes before LUT_3D_SIZE.");
        float v[3];
        if (n != 3 || !number(tok[0], v[0]) || !number(tok[1], v[1]) || !number(tok[2], v[2]))
            return fail(error, "A .cube row is malformed or not finite.");
        if (rows == expected)
            return fail(error, "The .cube file holds more rows than LUT_3D_SIZE cubed.");
        for (float x : v)
            if (std::fabs(x) > 65504.0f)
                return fail(error, "A .cube value is out of range.");
        lut.rgb.insert(lut.rgb.end(), v, v + 3);
        ++rows;
        if (end == text.size())
            break;
    }
    if (!lut.size)
        return fail(error, "The .cube file has no LUT_3D_SIZE.");
    if (rows != expected)
        return fail(error, "The .cube row count does not match LUT_3D_SIZE cubed.");
    (void)have_min;
    (void)have_max;
    for (int i = 0; i < 3; ++i)
        if (!(lut.domain_max[i] > lut.domain_min[i]))
            return fail(error, "DOMAIN_MAX must be above DOMAIN_MIN.");
    out = std::move(lut);
    return true;
}

CubeLut builtin_preset(int preset, int size) {
    if (size < kLutMinSize || size > kLutMaxSize)
        size = kBuiltinLutSize;
    CubeLut lut;
    lut.size = size;
    lut.rgb.resize(std::size_t(size) * size * size * 3);
    const float step = 1.0f / float(size - 1);
    std::size_t k = 0;
    for (int b = 0; b < size; ++b)
        for (int g = 0; g < size; ++g)
            for (int r = 0; r < size; ++r) {
                const float in[3] = {r * step, g * step, b * step};
                preset_colour(preset, in, &lut.rgb[k]);
                k += 3;
            }
    return lut;
}

void sample(const CubeLut& lut, const float in[3], float out[3]) noexcept {
    if (!lut.valid()) {
        for (int i = 0; i < 3; ++i)
            out[i] = in[i];
        return;
    }
    const int n = lut.size;
    int i0[3];
    float f[3];
    for (int c = 0; c < 3; ++c) {
        const float span = lut.domain_max[c] - lut.domain_min[c];
        const float t = clamp01((in[c] - lut.domain_min[c]) / span) * float(n - 1);
        i0[c] = (std::min)(int(std::floor(t)), n - 2);
        f[c] = t - float(i0[c]);
    }
    for (int c = 0; c < 3; ++c)
        out[c] = 0.0f;
    for (int db = 0; db < 2; ++db)
        for (int dg = 0; dg < 2; ++dg)
            for (int dr = 0; dr < 2; ++dr) {
                const float w = (dr ? f[0] : 1 - f[0]) * (dg ? f[1] : 1 - f[1]) *
                                (db ? f[2] : 1 - f[2]);
                const std::size_t idx =
                    ((std::size_t(i0[2] + db) * n + std::size_t(i0[1] + dg)) * n +
                     std::size_t(i0[0] + dr)) * 3;
                for (int c = 0; c < 3; ++c)
                    out[c] += w * lut.rgb[idx + c];
            }
}

bool valid_lut_basename(std::string_view name) noexcept {
    if (name.empty() || name.size() >= kLutFileBytes)
        return false;
    for (char c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x20 || u == 0x7f || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|')
            return false;
    }
    if (name.find("..") != std::string_view::npos || name.front() == '.' ||
        name.front() == ' ' || name.back() == ' ' || name.back() == '.')
        return false;
    if (name.size() <= 5 || !ascii_iequal(name.substr(name.size() - 5), ".cube"))
        return false;
    const std::string_view stem = name.substr(0, name.find('.'));
    static const char* const reserved[] = {"CON",  "PRN",  "AUX",  "NUL",  "COM1", "COM2",
                                           "COM3", "COM4", "COM5", "COM6", "COM7", "COM8",
                                           "COM9", "LPT1", "LPT2", "LPT3", "LPT4", "LPT5",
                                           "LPT6", "LPT7", "LPT8", "LPT9"};
    for (const char* r : reserved)
        if (ascii_iequal(stem, r))
            return false;
    return true;
}

std::filesystem::path user_lut_directory() {
#if defined(_MSC_VER)
    wchar_t* owned = nullptr;
    std::size_t length = 0;
    std::filesystem::path result;
    if (_wdupenv_s(&owned, &length, L"LOCALAPPDATA") == 0 && owned) {
        if (*owned)
            result = std::filesystem::path(owned) / L"DeadlockDolly" / L"luts";
        std::free(owned);
    }
    return result;
#else
    const char* local = std::getenv("LOCALAPPDATA");
    if (!local || !*local)
        return {};
    return utf8_path(local) / "DeadlockDolly" / "luts";
#endif
}

bool load_cube_file(const std::filesystem::path& directory, std::string_view name, CubeLut& out,
                    std::string* error) {
    if (directory.empty())
        return fail(error, "The LUT folder is unavailable.");
    if (!valid_lut_basename(name))
        return fail(error, "The LUT file name is not allowed.");
    std::error_code ec;
    const auto path = directory / utf8_path(name);
    const auto status = std::filesystem::symlink_status(path, ec);
    if (ec || !std::filesystem::is_regular_file(status))
        return fail(error, "The .cube file is missing from the LUT folder.");
    const auto folder = std::filesystem::weakly_canonical(directory, ec);
    if (ec)
        return fail(error, "The LUT folder is unavailable.");
    const auto resolved = std::filesystem::weakly_canonical(path, ec);
    if (ec || resolved.parent_path() != folder)
        return fail(error, "The .cube file is outside the LUT folder.");
    const auto bytes = std::filesystem::file_size(path, ec);
    if (ec || bytes > kMaxCubeFileBytes)
        return fail(error, "The .cube file is too large.");
    std::ifstream file(path, std::ios::binary);
    if (!file)
        return fail(error, "The .cube file cannot be opened.");
    std::string text(static_cast<std::size_t>(bytes), '\0');
    if (bytes && !file.read(text.data(), static_cast<std::streamsize>(bytes)))
        return fail(error, "The .cube file cannot be read.");
    return parse_cube(text, out, error);
}

std::uint16_t float_to_half(float value) noexcept {
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::int32_t exponent = std::int32_t((bits >> 23) & 0xffu) - 127 + 15;
    std::uint32_t mantissa = bits & 0x7fffffu;
    if (((bits >> 23) & 0xffu) == 0xffu)
        return std::uint16_t(sign | 0x7c00u | (mantissa ? 0x200u : 0u));
    if (exponent >= 31)
        return std::uint16_t(sign | 0x7bffu); // clamp to the largest finite half
    if (exponent <= 0) {
        if (exponent < -10)
            return std::uint16_t(sign);
        mantissa |= 0x800000u;
        const int shift = 14 - exponent;
        std::uint32_t half = mantissa >> shift;
        if ((mantissa >> (shift - 1)) & 1u)
            ++half;
        return std::uint16_t(sign | half);
    }
    std::uint32_t half = sign | (std::uint32_t(exponent) << 10) | (mantissa >> 13);
    if (mantissa & 0x1000u)
        ++half; // round half up; carries into the exponent correctly
    return std::uint16_t(half);
}

std::vector<std::uint16_t> to_rgba16f(const CubeLut& lut) {
    std::vector<std::uint16_t> texels;
    if (!lut.valid())
        return texels;
    const std::size_t count = lut.rgb.size() / 3;
    texels.resize(count * 4);
    const std::uint16_t one = float_to_half(1.0f);
    for (std::size_t i = 0; i < count; ++i) {
        for (int c = 0; c < 3; ++c)
            texels[i * 4 + c] = float_to_half(lut.rgb[i * 3 + c]);
        texels[i * 4 + 3] = one;
    }
    return texels;
}

} // namespace post_fx
