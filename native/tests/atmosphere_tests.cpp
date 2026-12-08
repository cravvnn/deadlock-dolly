// Atmosphere model: the editor block, the sky choices, the fog curve and the sky images.
#include "dolly_atmosphere.hpp"
#include "dolly_weather_state.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

atmosphere::Settings sample() {
    atmosphere::Settings s;
    s.fog_color[0] = 0.25f;
    s.fog_color[1] = 0.5f;
    s.fog_color[2] = 0.75f;
    s.fog_alpha = 0.6f;
    s.fog_start = 150.0f;
    s.fog_end = 2500.0f;
    s.sky_kind = atmosphere::SkyKind::Stock;
    s.sky_index = 3;
    s.sky_yaw = 90.0f;
    s.sky_exposure = 1.5f;
    s.sky_path = "C:\\cache\\skybox\\stock_midtown_halloween.dlysky";
    return s;
}

void test_wire() {
    using namespace atmosphere;
    static_assert(kWireOffset + sizeof(Wire) <= 2 * 1024 * 1024 + 61440);
    // The weather block keeps its slot (and ABI); the atmosphere does not overlap it.
    expect(kWireOffset >= dolly::weather::kWireOffset + sizeof(dolly::weather::Wire),
           "the atmosphere block follows the weather block");
    expect(dolly::weather::kWireAbi == 1, "the weather block ABI is unchanged");
    const Settings s = sample();
    const Wire w = encode(s, 9);
    expect(std::memcmp(w.magic, "DLYATMO1", 8) == 0 && w.sequence == 9 && w.abi == 1,
           "header fields");
    expect(w.flags == (kFlagFog | kFlagSky), "flags follow the values");
    const auto back = decode(w);
    expect(back.has_value(), "a valid block decodes");
    if (back) {
        expect(back->fog_alpha == s.fog_alpha && back->fog_end == s.fog_end &&
                   back->sky_kind == s.sky_kind && back->sky_index == 3 &&
                   back->sky_path == s.sky_path && back->sky_exposure == 1.5f,
               "round trip keeps every value");
    }
    expect(!decode(Wire{}).has_value(), "a zeroed block is rejected");
    const Settings defaults;
    const auto off = decode(encode(defaults, 2));
    expect(off.has_value() && !off->active(), "the defaults decode as inactive");

    auto bad = [&](auto mutate, const char* what) {
        Wire copy = encode(s, 3);
        mutate(copy);
        expect(!decode(copy).has_value(), what);
    };
    bad([](Wire& c) { c.abi = 2; }, "a wrong ABI is rejected");
    bad([](Wire& c) { c.flags |= 8; }, "unknown flags are rejected");
    bad([](Wire& c) { c.flags &= ~kFlagFog; }, "a fog flag that disagrees is rejected");
    bad([](Wire& c) { c.fog_color[1] = 1.5f; }, "a colour out of range is rejected");
    bad([](Wire& c) { c.fog_alpha = std::nanf(""); }, "a NaN opacity is rejected");
    bad([](Wire& c) { c.fog_end = c.fog_start; }, "a fog end not past its start is rejected");
    bad([](Wire& c) { c.sky_exposure = 5.0f; }, "an exposure out of range is rejected");
    bad([](Wire& c) { c.sky_index = kStockSkyCount; }, "a stock index out of range is rejected");
    bad([](Wire& c) { c.sky_kind = 4; }, "an unknown sky kind is rejected");
    bad([](Wire& c) { std::memset(c.sky_path, 'a', sizeof(c.sky_path)); },
        "a path without its NUL is rejected");
    bad([](Wire& c) { c.sky_path[0] = 0; }, "a stock sky without a file is rejected");
    Settings procedural = sample();
    procedural.sky_kind = SkyKind::Procedural;
    procedural.sky_index = 1;
    procedural.sky_path.clear();
    expect(decode(encode(procedural, 1)).has_value(), "a procedural sky needs no file");
    procedural.sky_path = "x";
    expect(!decode(encode(procedural, 1)).has_value(), "a procedural sky carries no file");
}

void test_choices() {
    using namespace atmosphere;
    expect(kSkyChoiceCount == 20, "Off, five procedural, thirteen stock and Custom");
    expect(std::string(choice_label(0)) == "Off (map sky)", "Off comes first");
    expect(std::string(choice_label(1)) == "Studio Neutral", "procedural skies follow Off");
    expect(std::string(choice_label(6)) == "Deadlock: Deadlock Dusk", "stock skies follow");
    expect(std::string(choice_label(kSkyChoiceCount - 1)) == "Custom image", "Custom is last");
    expect(choice_label(kSkyChoiceCount)[0] == 0, "out of range has no label");
    for (std::uint32_t i = 0; i < kStockSkyCount; ++i)
        expect(std::string(choice_label(1 + kProceduralSkyCount + i)) ==
                   std::string("Deadlock: ") + kStockSkies[i],
               "stock labels match the list");
    expect(choice_of(SkyKind::Procedural, 4) == 5 && choice_of(SkyKind::Stock, 0) == 6 &&
               choice_of(SkyKind::Custom, 0) == 19 && choice_of(SkyKind::Off, 0) == 0 &&
               choice_of(SkyKind::Stock, 99) == 0,
           "choice indices");
    expect(valid_panel_value(0, 0) && !valid_panel_value(0, 1), "fog colour value is 0");
    expect(valid_panel_value(1, 50) && valid_panel_value(1, 100) && !valid_panel_value(1, 101),
           "opacity range (percent)");
    expect(valid_panel_value(4, 19) && !valid_panel_value(4, 20) && !valid_panel_value(4, 1.5),
           "sky choice range");
    expect(valid_panel_value(7, 1) && !valid_panel_value(7, 2), "reset 0 fog / 1 sky");
    expect(!valid_panel_value(8, 0), "no ninth control");
    const double ok[7] = {0.1, 0.2, 0.3, 1, 0, 0, 0}, bad[7] = {0.1, 1.2, 0.3, 0, 0, 0, 0};
    expect(valid_fog_color(ok) && !valid_fog_color(bad), "fog colour pose");
}

void test_fog_curve() {
    atmosphere::Settings s;
    expect(atmosphere::fog_amount(s, 5000.0f, 0.0f) == 0.0f, "opacity 0 is no fog");
    s.fog_alpha = 1.0f;
    expect(atmosphere::fog_amount(s, 150.0f, 0.0f) == 0.0f, "no fog before its start");
    const float mid = atmosphere::fog_amount(s, 2000.0f, 0.0f),
                end = atmosphere::fog_amount(s, 4000.0f, 0.0f);
    expect(mid > 0.0f && mid < end && end > 0.94f && end <= 1.0f, "fog grows to ~95% at its end");
    expect(atmosphere::fog_amount(s, 2000.0f, 900.0f) < mid &&
               atmosphere::fog_amount(s, 2000.0f, -900.0f) > mid,
           "fog thins above the camera and thickens below");
    s.fog_alpha = 0.5f;
    expect(atmosphere::fog_amount(s, 1e6f, 0.0f) <= 0.5f + 1e-6f, "opacity caps the fog");
}

void test_images() {
    using namespace atmosphere;
    const Image a = procedural_sky(1, 64, 32), b = procedural_sky(1, 64, 32);
    expect(a.width == 64 && a.height == 32 && a.rgba.size() == 64 * 32 * 4, "procedural size");
    expect(a.rgba == b.rgba, "procedural skies are deterministic");
    bool finite = true;
    for (float v : a.rgba)
        finite = finite && std::isfinite(v) && v >= 0.0f;
    expect(finite, "procedural skies are finite and non-negative");
    // Zenith darker than the horizon for the dusk sky.
    const float zenith = a.rgba[(0 * 64 + 10) * 4 + 0], horizon = a.rgba[(15 * 64 + 10) * 4 + 0];
    expect(horizon > zenith, "the dusk horizon glows");

    // Radiance .hdr: a flat 2x1 image and an RLE 8x1 image.
    std::string flat = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1 +X 2\n";
    std::vector<std::uint8_t> bytes(flat.begin(), flat.end());
    const std::uint8_t px[8] = {128, 64, 32, 129, 0, 0, 0, 0};
    bytes.insert(bytes.end(), px, px + 8);
    Image hdr;
    std::string error;
    expect(parse_hdr(bytes.data(), bytes.size(), hdr, &error), "a flat .hdr parses");
    expect(hdr.width == 2 && hdr.height == 1 && std::abs(hdr.rgba[0] - 1.0f) < 0.01f &&
               hdr.rgba[4] == 0.0f,
           "RGBE decodes to linear radiance");
    std::string rle = "#?RADIANCE\n\n-Y 1 +X 8\n";
    std::vector<std::uint8_t> run(rle.begin(), rle.end());
    const std::uint8_t head[4] = {2, 2, 0, 8};
    run.insert(run.end(), head, head + 4);
    for (int c = 0; c < 4; ++c) {
        run.push_back(128 + 8);
        run.push_back(c == 3 ? 128 : 100);
    }
    Image hdr2;
    expect(parse_hdr(run.data(), run.size(), hdr2, &error), "an RLE .hdr parses");
    expect(hdr2.width == 8 && std::abs(hdr2.rgba[7 * 4] - 100.5f / 256.0f) < 1e-4f,
           "RLE runs fill the scanline");
    run.resize(run.size() - 1);
    expect(!parse_hdr(run.data(), run.size(), hdr2, &error), "a truncated .hdr is rejected");
    const char* bad = "P6\n1 1\n255\n";
    expect(!parse_hdr(reinterpret_cast<const std::uint8_t*>(bad), std::strlen(bad), hdr2, &error),
           "other formats are rejected");

    // Stock sky cache: 8 px faces, two mips.
    std::vector<std::uint8_t> cache(28);
    std::memcpy(cache.data(), kCacheMagic, 8);
    const std::uint32_t header[5] = {kCacheFormatBc6hCube, 8, 2, 6, 1234};
    std::memcpy(cache.data() + 8, header, sizeof(header));
    cache.resize(28 + 6 * (64 + 16), 0);
    Cube cube;
    expect(parse_cache(cache.data(), cache.size(), cube, &error), "a sky cache parses");
    expect(cube.face == 8 && cube.mips == 2 && cube.offsets.size() == 12 &&
               cube.offsets[6] == 6 * 64 && cube.mip_bytes(1) == 16,
           "cache layout: mips from the largest, six faces each");
    cache.pop_back();
    expect(!parse_cache(cache.data(), cache.size(), cube, &error), "a truncated cache is rejected");

    expect(to_half(1.0f) == 0x3c00 && to_half(-2.0f) == 0xc000 && to_half(0.0f) == 0 &&
               to_half(65504.0f) == 0x7bff && to_half(1e9f) == 0x7bff,
           "half conversion");
}

void test_b09_clear_indoors_and_ext() {
    using namespace atmosphere;
    Settings s;
    s.fog_alpha = 0.4f;
    s.fog_clear_indoors = true;
    const Wire w = encode(s, 9);
    expect((w.flags & kFlagClearIndoors) != 0, "clear indoors flag encoded");
    const auto decoded = decode(w);
    expect(decoded.has_value() && decoded->fog_clear_indoors, "clear indoors flag decoded");

    const float tint[3] = {0.9f, 0.7f, 0.5f};
    const WireExt ext = encode_ext(tint, 12);
    float out[3]{};
    expect(decode_ext(ext, out) && std::abs(out[0] - 0.9f) < 1e-6f &&
               std::abs(out[1] - 0.7f) < 1e-6f && std::abs(out[2] - 0.5f) < 1e-6f,
           "sky tint ext round trips");
    WireExt bad = ext;
    bad.sky_tint[1] = 1.5f;
    expect(!decode_ext(bad, out), "out of range sky tint rejected");
}

} // namespace

int main() {
    test_wire();
    test_b09_clear_indoors_and_ext();
    test_choices();
    test_fog_curve();
    test_images();
    if (failures) {
        std::printf("%d atmosphere check(s) failed\n", failures);
        return 1;
    }
    std::printf("atmosphere tests passed\n");
    return 0;
}
