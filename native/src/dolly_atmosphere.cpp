#include "dolly_atmosphere.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace atmosphere {

const char* const kProceduralSkies[kProceduralSkyCount] = {
    "Studio Neutral", "Sunset Dusk", "Midnight Moon", "Overcast Soft", "Neon Night"};
const char* const kStockSkies[kStockSkyCount] = {
    "Deadlock Dusk",     "Deadlock Late Dusk",    "Midtown Dusk",
    "Midtown Halloween", "Hideout Sunset Clouds", "Hideout Winter Sunset",
    "Hideout Storm",     "Sandbox Sky",           "New York Sunset",
    "Spruit Sunrise",    "Overcast",              "Low Moon",
    "Night Urban"};

namespace {

bool in_range(float value, float low, float high) noexcept {
    return std::isfinite(value) && value >= low && value <= high;
}

constexpr float kPi = 3.14159265358979f;

struct Vec3 {
    float x, y, z;
};
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 mix(Vec3 a, Vec3 b, float t) { return a * (1.0f - t) + b * t; }
float smooth(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 direction(float azimuth_deg, float elevation_deg) {
    const float az = azimuth_deg * kPi / 180.0f, el = elevation_deg * kPi / 180.0f;
    return {std::cos(el) * std::cos(az), std::cos(el) * std::sin(az), std::sin(el)};
}
// A stable hash in 0..1 for stars and cloud noise.
float hash(std::uint32_t x, std::uint32_t y) {
    std::uint32_t h = x * 374761393u + y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float((h ^ (h >> 16)) & 0xffffffu) / float(0xffffff);
}
// Smooth value noise on a wrapped grid (period `cells` across the azimuth).
float value_noise(float u, float v, std::uint32_t cells) {
    const float fx = u * float(cells), fy = v * float(cells) * 0.5f;
    const auto x0 = std::uint32_t(std::floor(fx)), y0 = std::uint32_t(std::floor(fy));
    const float tx = smooth(0.0f, 1.0f, fx - std::floor(fx)),
                ty = smooth(0.0f, 1.0f, fy - std::floor(fy));
    const auto at = [&](std::uint32_t x, std::uint32_t y) { return hash(x % cells, y); };
    const float a = at(x0, y0), b = at(x0 + 1, y0), c = at(x0, y0 + 1), d = at(x0 + 1, y0 + 1);
    return (a * (1 - tx) + b * tx) * (1 - ty) + (c * (1 - tx) + d * tx) * ty;
}

// Sky radiance (linear) for a world direction; ground below the horizon.
Vec3 sky_color(std::uint32_t index, Vec3 dir, float u, float v) {
    const float el = dir.z; // sin(elevation)
    const float up = std::clamp(el, 0.0f, 1.0f);
    switch (index) {
    case 0: { // Studio Neutral: a soft grey cyclorama with a broad key light
        Vec3 c = mix(Vec3{0.80f, 0.80f, 0.80f}, Vec3{0.60f, 0.62f, 0.66f}, std::sqrt(up));
        if (el < 0.0f)
            c = mix(Vec3{0.80f, 0.80f, 0.80f}, Vec3{0.30f, 0.30f, 0.31f}, smooth(0.0f, 0.25f, -el));
        const float key = std::max(0.0f, dot(dir, direction(45.0f, 35.0f)));
        return c + Vec3{1.0f, 0.98f, 0.95f} * (0.6f * std::pow(key, 24.0f));
    }
    case 1: { // Sunset Dusk: warm horizon, deep blue zenith, a low sun
        Vec3 c = mix(Vec3{1.00f, 0.46f, 0.18f}, Vec3{0.09f, 0.13f, 0.32f}, std::pow(up, 0.45f));
        const float sun = std::max(0.0f, dot(dir, direction(0.0f, 4.0f)));
        c = c + Vec3{1.6f, 0.75f, 0.30f} * (0.7f * std::pow(sun, 12.0f)) +
            Vec3{3.0f, 1.6f, 0.7f} * smooth(0.9993f, 0.9997f, sun);
        if (el < 0.0f)
            c = mix(Vec3{0.55f, 0.26f, 0.12f}, Vec3{0.10f, 0.07f, 0.06f}, smooth(0.0f, 0.2f, -el));
        return c;
    }
    case 2: { // Midnight Moon: a dark blue night with stars and a bright moon
        Vec3 c = mix(Vec3{0.05f, 0.07f, 0.12f}, Vec3{0.008f, 0.012f, 0.035f}, std::sqrt(up));
        const float moon = std::max(0.0f, dot(dir, direction(120.0f, 30.0f)));
        c = c + Vec3{0.25f, 0.28f, 0.36f} * (0.5f * std::pow(moon, 64.0f)) +
            Vec3{1.6f, 1.6f, 1.75f} * smooth(0.99975f, 0.99985f, moon);
        if (el > 0.02f) {
            const auto sx = std::uint32_t(u * 2048.0f), sy = std::uint32_t(v * 1024.0f);
            const float star = hash(sx, sy);
            if (star > 0.9985f)
                c = c + Vec3{0.9f, 0.9f, 1.0f} * ((star - 0.9985f) / 0.0015f * smooth(0.02f, 0.2f, el));
        }
        if (el < 0.0f)
            c = mix(Vec3{0.04f, 0.05f, 0.08f}, Vec3{0.01f, 0.01f, 0.015f}, smooth(0.0f, 0.2f, -el));
        return c;
    }
    case 3: { // Overcast Soft: an even, bright grey cloud deck
        Vec3 c = mix(Vec3{0.78f, 0.79f, 0.80f}, Vec3{0.62f, 0.65f, 0.70f}, std::sqrt(up));
        const float n = value_noise(u, v, 16) * 0.6f + value_noise(u, v, 48) * 0.4f;
        c = c * (0.94f + 0.12f * n * smooth(0.0f, 0.3f, el));
        if (el < 0.0f)
            c = mix(Vec3{0.74f, 0.75f, 0.76f}, Vec3{0.28f, 0.28f, 0.29f}, smooth(0.0f, 0.2f, -el));
        return c;
    }
    default: { // Neon Night: magenta haze over the skyline, a cyan band, deep violet above
        Vec3 c = mix(Vec3{0.55f, 0.10f, 0.45f}, Vec3{0.03f, 0.01f, 0.08f}, std::pow(up, 0.35f));
        const float band = std::exp(-std::pow((el - 0.14f) / 0.05f, 2.0f));
        c = c + Vec3{0.05f, 0.50f, 0.60f} * (0.6f * band);
        if (el < 0.0f)
            c = mix(Vec3{0.35f, 0.06f, 0.28f}, Vec3{0.02f, 0.01f, 0.03f}, smooth(0.0f, 0.2f, -el));
        return c;
    }
    }
}

std::uint32_t rd32(const std::uint8_t* p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

std::size_t bc6h_bytes(std::uint32_t size) {
    const std::size_t blocks = std::max<std::uint32_t>(1, (size + 3) / 4);
    return blocks * blocks * 16;
}

} // namespace

const char* choice_label(std::uint32_t index) noexcept {
    static const char* const labels[kSkyChoiceCount] = {
        "Off (map sky)",
        "Studio Neutral",
        "Sunset Dusk",
        "Midnight Moon",
        "Overcast Soft",
        "Neon Night",
        "Deadlock: Deadlock Dusk",
        "Deadlock: Deadlock Late Dusk",
        "Deadlock: Midtown Dusk",
        "Deadlock: Midtown Halloween",
        "Deadlock: Hideout Sunset Clouds",
        "Deadlock: Hideout Winter Sunset",
        "Deadlock: Hideout Storm",
        "Deadlock: Sandbox Sky",
        "Deadlock: New York Sunset",
        "Deadlock: Spruit Sunrise",
        "Deadlock: Overcast",
        "Deadlock: Low Moon",
        "Deadlock: Night Urban",
        "Custom image"};
    return index < kSkyChoiceCount ? labels[index] : "";
}

std::uint32_t choice_of(SkyKind kind, std::uint32_t index) noexcept {
    switch (kind) {
    case SkyKind::Procedural:
        return index < kProceduralSkyCount ? 1 + index : 0;
    case SkyKind::Stock:
        return index < kStockSkyCount ? 1 + kProceduralSkyCount + index : 0;
    case SkyKind::Custom:
        return kSkyChoiceCount - 1;
    default:
        return 0;
    }
}

Wire encode(const Settings& settings, std::uint32_t sequence) noexcept {
    Wire w{};
    std::memcpy(w.magic, kWireMagic, sizeof(w.magic));
    w.sequence = sequence;
    w.abi = kWireAbi;
    w.flags = (settings.fog_on() ? kFlagFog : 0u) | (settings.sky_on() ? kFlagSky : 0u) |
              (settings.fog_clear_indoors ? kFlagClearIndoors : 0u);
    w.sky_kind = static_cast<std::uint32_t>(settings.sky_kind);
    w.sky_index = settings.sky_index;
    for (int i = 0; i < 3; ++i)
        w.fog_color[i] = settings.fog_color[i];
    w.fog_alpha = settings.fog_alpha;
    w.fog_start = settings.fog_start;
    w.fog_end = settings.fog_end;
    w.sky_yaw = settings.sky_yaw;
    w.sky_exposure = settings.sky_exposure;
    for (std::size_t i = 0; i + 1 < kPathBytes && i < settings.sky_path.size(); ++i)
        w.sky_path[i] = settings.sky_path[i];
    return w;
}

std::optional<Settings> decode(const Wire& wire) {
    if (std::memcmp(wire.magic, kWireMagic, sizeof(wire.magic)) != 0 || wire.abi != kWireAbi ||
        (wire.flags & ~(kFlagFog | kFlagSky | kFlagClearIndoors)) != 0 || wire.sky_kind > 3)
        return std::nullopt;
    Settings s;
    for (int i = 0; i < 3; ++i) {
        if (!in_range(wire.fog_color[i], 0.0f, 1.0f))
            return std::nullopt;
        s.fog_color[i] = wire.fog_color[i];
    }
    if (!in_range(wire.fog_alpha, kFogAlphaMin, kFogAlphaMax) ||
        !in_range(wire.fog_start, kFogStartMin, kFogStartMax) ||
        !in_range(wire.fog_end, kFogEndMin, kFogEndMax) || !(wire.fog_end > wire.fog_start) ||
        !in_range(wire.sky_yaw, kSkyYawMin, kSkyYawMax) ||
        !in_range(wire.sky_exposure, kSkyExposureMin, kSkyExposureMax))
        return std::nullopt;
    s.fog_alpha = wire.fog_alpha;
    s.fog_start = wire.fog_start;
    s.fog_end = wire.fog_end;
    s.sky_yaw = wire.sky_yaw;
    s.sky_exposure = wire.sky_exposure;
    s.sky_kind = static_cast<SkyKind>(wire.sky_kind);
    s.sky_index = wire.sky_index;
    const void* end = std::memchr(wire.sky_path, 0, sizeof(wire.sky_path));
    if (!end)
        return std::nullopt;
    s.sky_path.assign(wire.sky_path, static_cast<const char*>(end));
    switch (s.sky_kind) {
    case SkyKind::Off:
        if (wire.sky_index != 0 || !s.sky_path.empty())
            return std::nullopt;
        break;
    case SkyKind::Procedural:
        if (wire.sky_index >= kProceduralSkyCount || !s.sky_path.empty())
            return std::nullopt;
        break;
    case SkyKind::Stock:
        if (wire.sky_index >= kStockSkyCount || s.sky_path.empty())
            return std::nullopt;
        break;
    case SkyKind::Custom:
        if (wire.sky_index != 0 || s.sky_path.empty())
            return std::nullopt;
        break;
    }
    const bool fog_flag = (wire.flags & kFlagFog) != 0, sky_flag = (wire.flags & kFlagSky) != 0;
    if (fog_flag != s.fog_on() || sky_flag != s.sky_on())
        return std::nullopt;
    s.fog_clear_indoors = (wire.flags & kFlagClearIndoors) != 0;
    return s;
}

WireExt encode_ext(const float sky_tint[3], std::uint32_t sequence) noexcept {
    WireExt w{};
    std::memcpy(w.magic, kWireExtMagic, sizeof(w.magic));
    w.sequence = sequence;
    w.abi = kWireExtAbi;
    for (int i = 0; i < 3; ++i)
        w.sky_tint[i] = sky_tint ? std::clamp(sky_tint[i], 0.0f, 1.0f) : kSkyTintDefault[i];
    return w;
}

bool decode_ext(const WireExt& wire, float out_sky_tint[3]) noexcept {
    if (std::memcmp(wire.magic, kWireExtMagic, sizeof(wire.magic)) != 0 || wire.abi != kWireExtAbi)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!in_range(wire.sky_tint[i], 0.0f, 1.0f))
            return false;
    if (out_sky_tint)
        for (int i = 0; i < 3; ++i)
            out_sky_tint[i] = wire.sky_tint[i];
    return true;
}

bool valid_panel_value(unsigned index, double value) noexcept {
    if (!std::isfinite(value))
        return false;
    const auto within = [value](double low, double high) { return value >= low && value <= high; };
    switch (index) {
    case 0: // fog colour: the colour rides in the pose
        return value == 0.0;
    case 1: // opacity in percent
        return within(kFogAlphaMin * 100.0, kFogAlphaMax * 100.0);
    case 2:
        return within(kFogStartMin, kFogStartMax);
    case 3:
        return within(kFogEndMin, kFogEndMax);
    case 4:
        return value == std::floor(value) && within(0, kSkyChoiceCount - 1);
    case 5:
        return within(kSkyYawMin, kSkyYawMax);
    case 6:
        return within(kSkyExposureMin, kSkyExposureMax);
    case 7:
        return value == 0.0 || value == 1.0;
    default:
        return false;
    }
}

bool valid_fog_color(const double pose[7]) noexcept {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(pose[i]) || pose[i] < 0.0 || pose[i] > 1.0)
            return false;
    if (pose[3] != 0.0 && pose[3] != 1.0)
        return false;
    for (int i = 4; i < 7; ++i)
        if (pose[i] != 0.0)
            return false;
    return true;
}

float fog_amount(const Settings& s, float distance, float rise) noexcept {
    if (!(s.fog_alpha > 0.0f) || !(distance > s.fog_start))
        return 0.0f;
    const float span = std::max(s.fog_end - s.fog_start, 1.0f);
    const float fogged = distance - s.fog_start;
    // The ray's rise over its fogged part: fog thins above the camera, thickens below it.
    const float x = std::clamp(kFogHeightFalloff * rise * (fogged / std::max(distance, 1e-3f)),
                               -4.0f, 60.0f);
    const float f = std::abs(x) < 1e-4f ? 1.0f - 0.5f * x : (1.0f - std::exp(-x)) / x;
    const float tau = 3.0f / span * fogged * f;
    return s.fog_alpha * (1.0f - std::exp(-tau));
}

Image procedural_sky(std::uint32_t index, std::uint32_t width, std::uint32_t height) {
    Image image;
    width = std::clamp<std::uint32_t>(width, 8, 4096);
    height = std::clamp<std::uint32_t>(height, 4, 2048);
    index = std::min(index, kProceduralSkyCount - 1);
    image.width = width;
    image.height = height;
    image.rgba.resize(std::size_t(width) * height * 4);
    for (std::uint32_t y = 0; y < height; ++y) {
        const float v = (float(y) + 0.5f) / float(height);
        const float theta = v * kPi;
        for (std::uint32_t x = 0; x < width; ++x) {
            const float u = (float(x) + 0.5f) / float(width);
            const float phi = (0.5f - u) * 2.0f * kPi; // +X in the middle column
            const Vec3 dir{std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi),
                           std::cos(theta)};
            const Vec3 c = sky_color(index, dir, u, v);
            float* out = &image.rgba[(std::size_t(y) * width + x) * 4];
            out[0] = c.x;
            out[1] = c.y;
            out[2] = c.z;
            out[3] = 1.0f;
        }
    }
    return image;
}

bool parse_hdr(const std::uint8_t* data, std::size_t size, Image& out, std::string* error) {
    const auto fail = [&](const char* text) {
        if (error)
            *error = text;
        return false;
    };
    if (!data || size < 11 || (std::memcmp(data, "#?RADIANCE", 10) != 0 &&
                               std::memcmp(data, "#?RGBE", 6) != 0))
        return fail("not a Radiance .hdr file");
    // Header lines up to a blank line, then the resolution line.
    std::size_t pos = 0;
    bool format_ok = true;
    for (;;) {
        const std::size_t start = pos;
        while (pos < size && data[pos] != '\n')
            ++pos;
        if (pos >= size)
            return fail("truncated .hdr header");
        const std::string line(reinterpret_cast<const char*>(data + start), pos - start);
        ++pos;
        if (line.empty() || line == "\r")
            break;
        if (line.rfind("FORMAT=", 0) == 0 && line.find("32-bit_rle_rgbe") == std::string::npos)
            format_ok = false;
    }
    if (!format_ok)
        return fail("only 32-bit RGBE .hdr files are supported");
    const std::size_t start = pos;
    while (pos < size && data[pos] != '\n')
        ++pos;
    if (pos >= size)
        return fail("truncated .hdr resolution");
    const std::string res(reinterpret_cast<const char*>(data + start), pos - start);
    ++pos;
    unsigned w = 0, h = 0;
    {
        // "-Y <height> +X <width>"
        const char* c = res.c_str();
        const auto number = [&c](unsigned& out) {
            while (*c == ' ')
                ++c;
            if (*c < '0' || *c > '9')
                return false;
            out = 0;
            while (*c >= '0' && *c <= '9' && out < 1000000)
                out = out * 10 + unsigned(*c++ - '0');
            return true;
        };
        if (std::strncmp(c, "-Y", 2) != 0)
            return fail("only -Y H +X W .hdr layouts are supported");
        c += 2;
        if (!number(h))
            return fail("only -Y H +X W .hdr layouts are supported");
        while (*c == ' ')
            ++c;
        if (std::strncmp(c, "+X", 2) != 0)
            return fail("only -Y H +X W .hdr layouts are supported");
        c += 2;
        if (!number(w))
            return fail("only -Y H +X W .hdr layouts are supported");
    }
    if (w == 0 || h == 0 || w > 16384 || h > 8192)
        return fail("the .hdr image size is not supported");
    std::vector<std::uint8_t> line(std::size_t(w) * 4);
    out.width = w;
    out.height = h;
    out.rgba.assign(std::size_t(w) * h * 4, 0.0f);
    for (unsigned y = 0; y < h; ++y) {
        if (w >= 8 && w < 32768 && pos + 4 <= size && data[pos] == 2 && data[pos + 1] == 2 &&
            ((data[pos + 2] << 8) | data[pos + 3]) == int(w) && (data[pos + 2] & 0x80) == 0) {
            pos += 4;
            for (int c = 0; c < 4; ++c) {
                unsigned x = 0;
                while (x < w) {
                    if (pos >= size)
                        return fail("truncated .hdr pixels");
                    unsigned count = data[pos++];
                    if (count > 128) {
                        count -= 128;
                        if (count > w - x || pos >= size)
                            return fail("bad .hdr run");
                        const std::uint8_t value = data[pos++];
                        for (unsigned i = 0; i < count; ++i)
                            line[(x++) * 4 + c] = value;
                    } else {
                        if (count == 0 || count > w - x || pos + count > size)
                            return fail("bad .hdr run");
                        for (unsigned i = 0; i < count; ++i)
                            line[(x++) * 4 + c] = data[pos++];
                    }
                }
            }
        } else {
            // Flat RGBE pixels.
            if (pos + std::size_t(w) * 4 > size)
                return fail("truncated .hdr pixels");
            std::memcpy(line.data(), data + pos, std::size_t(w) * 4);
            pos += std::size_t(w) * 4;
        }
        for (unsigned x = 0; x < w; ++x) {
            const std::uint8_t* p = &line[x * 4];
            float* o = &out.rgba[(std::size_t(y) * w + x) * 4];
            if (p[3]) {
                const float scale = std::ldexp(1.0f, int(p[3]) - (128 + 8));
                o[0] = (p[0] + 0.5f) * scale;
                o[1] = (p[1] + 0.5f) * scale;
                o[2] = (p[2] + 0.5f) * scale;
            }
            o[3] = 1.0f;
        }
    }
    return true;
}

std::size_t Cube::mip_bytes(std::uint32_t mip) const noexcept { return bc6h_bytes(mip_size(mip)); }

std::uint32_t Cube::mip_size(std::uint32_t mip) const noexcept {
    return std::max<std::uint32_t>(1, face >> mip);
}

bool parse_cache(const std::uint8_t* data, std::size_t size, Cube& out, std::string* error) {
    const auto fail = [&](const char* text) {
        if (error)
            *error = text;
        return false;
    };
    if (!data || size < 28 || std::memcmp(data, kCacheMagic, 8) != 0)
        return fail("not a Dolly sky cache file");
    const std::uint32_t format = rd32(data + 8), face = rd32(data + 12), mips = rd32(data + 16),
                        faces = rd32(data + 20);
    if (format != kCacheFormatBc6hCube || faces != 6 || face < 4 || face > 4096 ||
        (face & (face - 1)) != 0 || mips == 0 || mips > 13 || (face >> (mips - 1)) < 4)
        return fail("unsupported sky cache layout");
    Cube cube;
    cube.face = face;
    cube.mips = mips;
    std::size_t cursor = 28;
    for (std::uint32_t m = 0; m < mips; ++m) {
        for (int f = 0; f < 6; ++f) {
            cube.offsets.push_back(cursor - 28);
            cursor += cube.mip_bytes(m);
        }
    }
    if (cursor != size)
        return fail("the sky cache file is truncated");
    cube.data.assign(data + 28, data + size);
    out = std::move(cube);
    return true;
}

std::uint16_t to_half(float value) noexcept {
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    if (!std::isfinite(value))
        return std::uint16_t(sign | (std::isnan(value) ? 0x7e00u : 0x7c00u));
    float magnitude = std::fabs(value);
    if (magnitude >= 65504.0f)
        return std::uint16_t(sign | 0x7bffu);
    if (magnitude < 6.103515625e-05f) {
        // Subnormal half.
        const auto mant = std::uint32_t(std::lround(magnitude / 5.9604644775390625e-08f));
        return std::uint16_t(sign | mant);
    }
    int exponent = 0;
    const float mantissa = std::frexp(magnitude, &exponent); // 0.5 <= m < 1
    std::uint32_t m = std::uint32_t(std::lround((mantissa * 2.0f - 1.0f) * 1024.0f));
    int e = exponent - 1 + 15;
    if (m == 1024) {
        m = 0;
        ++e;
    }
    if (e >= 31)
        return std::uint16_t(sign | 0x7bffu);
    return std::uint16_t(sign | (std::uint32_t(e) << 10) | m);
}

} // namespace atmosphere
