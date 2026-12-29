// Post-FX (B-14): the .cube parser and built-in presets, the custom-LUT file
// rules, the DLYPFX01 block, and the real HLSL on DX11 WARP (every stage, the
// all-off no-op, the layered-export warp hold and idle VRAM reclamation).
//
//   post_fx_tests                                    the checks
//   post_fx_tests --render-sample <in.png> <out.png>  Original | graded, side by side
//   post_fx_tests --reference-luts <dir>              compare presets to <dir>/*.cube
#include "dolly_collab_wire.hpp"
#include "dolly_cube_lut.hpp"
#include "dolly_dx11_device_sentinel.hpp"
#include "dolly_lens_rain_wire.hpp"
#include "dolly_post_fx_dx11.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_protocol.hpp"

#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace pfx = post_fx;

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

// ---------------------------------------------------------------- .cube parser
std::string cube_text(int n, const char* header = "", float scale = 1.0f) {
    std::ostringstream out;
    out << "# generated\nTITLE \"Test cube\"\n" << header << "LUT_3D_SIZE " << n << "\n\n";
    for (int b = 0; b < n; ++b)
        for (int g = 0; g < n; ++g)
            for (int r = 0; r < n; ++r)
                out << float(r) / float(n - 1) * scale << ' ' << float(g) / float(n - 1) * scale
                    << ' ' << float(b) / float(n - 1) * scale << '\n';
    return out.str();
}

void parser_tests() {
    for (int n : {17, 33, 65}) {
        pfx::CubeLut lut;
        std::string error;
        const bool ok = pfx::parse_cube(cube_text(n), lut, &error);
        expect(ok && lut.size == n && lut.valid(), "a standard .cube parses (17 / 33 / 65)");
        const float in[3] = {0.25f, 0.6f, 0.9f};
        float out[3];
        pfx::sample(lut, in, out);
        expect(std::fabs(out[0] - 0.25f) < 1e-4f && std::fabs(out[1] - 0.6f) < 1e-4f &&
                   std::fabs(out[2] - 0.9f) < 1e-4f,
               "an identity .cube samples back its input");
    }
    {
        pfx::CubeLut lut;
        const bool ok = pfx::parse_cube(
            cube_text(2, "DOMAIN_MIN 0.0 0.0 0.0\r\nDOMAIN_MAX 2.0 2.0 2.0\r\n", 2.0f), lut);
        expect(ok && lut.domain_max[0] == 2.0f && lut.domain_min[2] == 0.0f,
               "DOMAIN_MIN / DOMAIN_MAX are honoured (CRLF too)");
        const float in[3] = {1.0f, 0.5f, 1.5f};
        float out[3];
        pfx::sample(lut, in, out);
        expect(std::fabs(out[0] - 1.0f) < 1e-4f && std::fabs(out[2] - 1.5f) < 1e-4f,
               "sampling maps through the domain");
    }
    {
        pfx::CubeLut lut;
        expect(pfx::parse_cube(cube_text(2, "LUT_3D_INPUT_RANGE 0 1\n"), lut),
               "LUT_3D_INPUT_RANGE is accepted");
        expect(pfx::parse_cube("\xEF\xBB\xBF" + cube_text(2), lut), "a UTF-8 BOM is skipped");
    }
    struct Bad {
        std::string text;
        const char* what;
    };
    std::string missing_row = cube_text(3);
    missing_row.erase(missing_row.find_last_of('\n', missing_row.size() - 2) + 1);
    std::string nan_row = cube_text(2);
    nan_row.replace(nan_row.rfind("1 1 1"), 5, "nan 1 1");
    std::string inf_row = cube_text(2);
    inf_row.replace(inf_row.rfind("1 1 1"), 5, "1 inf 1");
    std::string bad_token = cube_text(2);
    bad_token.replace(bad_token.rfind("1 1 1"), 5, "1 1x 1");
    std::string four = cube_text(2);
    four.replace(four.rfind("1 1 1"), 5, "1 1 1 1");
    const Bad bad[] = {
        {missing_row, "a short row count"},
        {cube_text(2) + "0 0 0\n", "an extra row"},
        {nan_row, "a NaN value"},
        {inf_row, "an infinite value"},
        {bad_token, "a malformed token"},
        {four, "a four-value row"},
        {"LUT_1D_SIZE 1024\n0 0 0\n", "a 1D LUT"},
        {cube_text(2, "LUT_1D_SIZE 4\n"), "a 1D keyword in a 3D file"},
        {"LUT_3D_SIZE 66\n", "a size above 65"},
        {"LUT_3D_SIZE 1\n0 0 0\n", "a size below 2"},
        {"LUT_3D_SIZE 2.5\n", "a fractional size"},
        {"0 0 0\nLUT_3D_SIZE 2\n", "rows before the size"},
        {cube_text(2, "DOMAIN_MIN 1 1 1\nDOMAIN_MAX 1 1 1\n"), "an empty domain"},
        {cube_text(2, "DOMAIN_MAX 1 1\n"), "a short DOMAIN_MAX"},
        {cube_text(2, "BOGUS_KEYWORD 3\n"), "an unknown keyword"},
        {std::string("LUT_3D_SIZE 2\n0 0 0\0\n", 22), "a NUL byte"},
        {"", "an empty file"},
    };
    for (const auto& b : bad) {
        pfx::CubeLut lut;
        lut.size = 7;
        std::string error;
        const bool ok = pfx::parse_cube(b.text, lut, &error);
        char what[96];
        std::snprintf(what, sizeof(what), "rejects %s", b.what);
        expect(!ok && !error.empty() && lut.size == 7, what);
    }
}

void basename_tests() {
    for (const char* good : {"my_look.cube", "Look 2.CUBE", "a.cube", "K\xC3\xA9lvin warm.cube"})
        expect(pfx::valid_lut_basename(good), "a plain .cube basename is allowed");
    const std::string long_name = std::string(59, 'a') + ".cube"; // 64 bytes
    for (const std::string bad :
         {std::string(""), std::string("../evil.cube"), std::string("..\\evil.cube"),
          std::string("a/b.cube"), std::string("a\\b.cube"), std::string("C:evil.cube"),
          std::string(".cube"), std::string(".hidden.cube"), std::string("look.cube."),
          std::string("look.cube "), std::string("look.txt"), std::string("con.cube"),
          std::string("LPT1.cube"), std::string("a..b.cube"), std::string("tab\there.cube"),
          std::string("q?.cube"), std::string("nul\0x.cube", 10), long_name})
        expect(!pfx::valid_lut_basename(bad), "a path, device or oversized name is refused");
    expect(pfx::valid_lut_basename(std::string(58, 'a') + ".cube"), "a 63-byte name is allowed");

    // load_cube_file resolves strictly inside the folder.
    std::error_code ec;
    const auto root = std::filesystem::temp_directory_path() / "dolly_post_fx_tests";
    std::filesystem::remove_all(root, ec);
    const auto luts = root / "luts";
    std::filesystem::create_directories(luts, ec);
    {
        std::ofstream(luts / "ok.cube", std::ios::binary) << cube_text(2);
        std::ofstream(root / "outside.cube", std::ios::binary) << cube_text(2);
        std::ofstream(luts / "broken.cube", std::ios::binary) << "LUT_3D_SIZE 2\n0 0 0\n";
    }
    pfx::CubeLut lut;
    std::string error;
    expect(pfx::load_cube_file(luts, "ok.cube", lut, &error) && lut.size == 2,
           "a .cube inside the LUT folder loads");
    expect(!pfx::load_cube_file(luts, "../outside.cube", lut, &error),
           "a traversal out of the LUT folder is refused");
    expect(!pfx::load_cube_file(luts, "missing.cube", lut, &error), "a missing file is refused");
    expect(!pfx::load_cube_file(luts, "broken.cube", lut, &error) && !error.empty(),
           "a malformed file reports why");
    expect(!pfx::load_cube_file({}, "ok.cube", lut, &error), "no LUT folder refuses");
    std::filesystem::remove_all(root, ec);
    const auto user = pfx::user_lut_directory();
    expect(user.empty() || (user.filename() == "luts" && user.parent_path().filename() == "DeadlockDolly"),
           "the user LUT folder is %LOCALAPPDATA%\\DeadlockDolly\\luts");
}

float chroma(const float c[3]) {
    return (std::max)({c[0], c[1], c[2]}) - (std::min)({c[0], c[1], c[2]});
}

void preset_tests() {
    const auto neutral = pfx::builtin_preset(pfx::kPresetNeutral);
    expect(neutral.size == pfx::kBuiltinLutSize && neutral.valid(), "Neutral is a 33-point cube");
    float worst = 0.0f;
    for (int i = 0; i < 200; ++i) {
        const float in[3] = {float((i * 37) % 101) / 100.0f, float((i * 53) % 97) / 96.0f,
                             float((i * 71) % 89) / 88.0f};
        float out[3];
        pfx::sample(neutral, in, out);
        for (int c = 0; c < 3; ++c)
            worst = (std::max)(worst, std::fabs(out[c] - in[c]));
    }
    expect(worst < 1e-5f, "Neutral is an exact identity");
    for (int preset = 0; preset < pfx::kBuiltinPresetCount; ++preset) {
        const auto lut = pfx::builtin_preset(preset);
        bool bounded = lut.valid();
        for (float v : lut.rgb)
            bounded = bounded && std::isfinite(v) && v >= 0.0f && v <= 1.0f;
        expect(bounded, "every built-in preset is finite and inside 0..1");
        // Luminance rises with the input grey: no preset inverts the picture.
        float last = -1.0f;
        bool rising = true;
        for (int i = 0; i <= 10; ++i) {
            const float g = float(i) / 10.0f, in[3] = {g, g, g};
            float out[3];
            pfx::sample(lut, in, out);
            const float l = 0.2126f * out[0] + 0.7152f * out[1] + 0.0722f * out[2];
            rising = rising && l >= last - 1e-4f;
            last = l;
        }
        expect(rising, "every built-in preset keeps the grey ramp monotonic");
    }
    auto at = [](int preset, float r, float g, float b, float out[3]) {
        static pfx::CubeLut cache[pfx::kBuiltinPresetCount];
        if (!cache[preset].valid())
            cache[preset] = pfx::builtin_preset(preset);
        const float in[3] = {r, g, b};
        pfx::sample(cache[preset], in, out);
    };
    float o[3];
    at(pfx::kPresetPrintFilmWarm, 0.8f, 0.8f, 0.8f, o);
    expect(o[0] > o[2] + 0.02f, "Print Film Warm warms the highlights");
    at(pfx::kPresetPrintFilmWarm, 0.12f, 0.12f, 0.12f, o);
    expect(o[2] > o[0], "Print Film Warm keeps teal-leaning shadows");
    at(pfx::kPresetTealAmber, 0.15f, 0.15f, 0.15f, o);
    expect(o[2] > o[0] + 0.02f, "Teal & Amber pushes the shadows teal");
    at(pfx::kPresetTealAmber, 0.85f, 0.85f, 0.85f, o);
    expect(o[0] > o[2] + 0.02f, "Teal & Amber pushes the highlights amber");
    const float red[3] = {0.8f, 0.3f, 0.2f};
    at(pfx::kPresetBleachBypass, red[0], red[1], red[2], o);
    expect(chroma(o) < chroma(red) * 0.75f, "Bleach Bypass desaturates");
    at(pfx::kPresetCoolNocturne, 0.5f, 0.5f, 0.5f, o);
    expect(o[2] > o[0] + 0.02f, "Cool Nocturne cools the midtones");
    expect(std::strcmp(pfx::preset_label(1), "Print Film Warm") == 0 &&
               std::strcmp(pfx::preset_label(5), "Custom .cube") == 0,
           "preset labels in wire order");
    // Half floats for the Texture3D upload.
    expect(pfx::float_to_half(0.0f) == 0x0000 && pfx::float_to_half(1.0f) == 0x3c00 &&
               pfx::float_to_half(0.5f) == 0x3800 && pfx::float_to_half(-2.0f) == 0xc000 &&
               pfx::float_to_half(65504.0f) == 0x7bff && pfx::float_to_half(1e9f) == 0x7bff,
           "float to half conversion");
    const auto texels = pfx::to_rgba16f(neutral);
    expect(texels.size() == std::size_t(33) * 33 * 33 * 4 && texels[3] == 0x3c00 &&
               texels[texels.size() - 4] == 0x3c00,
           "RGBA16F texels, red fastest, alpha one");
}

// ---------------------------------------------------------------- wire
bool overlaps(std::size_t a, std::size_t an, std::size_t b, std::size_t bn) {
    return a < b + bn && b < a + an;
}

void wire_tests() {
    static_assert(sizeof(pfx::Wire) == 152, "DLYPFX01 size");
    expect(pfx::kWireOffset == 2273536, "DLYPFX01 offset");
    // Every neighbouring block in the shared mapping, none overlapping DLYPFX01.
    struct Block {
        std::size_t offset, size;
        const char* name;
    } blocks[] = {
        {dolly::kEditorAnimWaveOffset, pfx::kAnimWaveBlockBytes, "DLYWAV01"},
        {dolly::kEditorCollabOffset, sizeof(dolly::CollabWireBlock), "DLYPER01"},
        {dolly::kEditorCollabOffset, dolly::kEditorCollabPageBytes, "Collab page"},
        {dolly::kEditorSceneAnimOffset, dolly::kEditorSceneAnimPageBytes, "Anim page"},
        {dolly::kEditorSceneRigOffset, dolly::kEditorSceneRigPageBytes, "Rig page"},
        {dolly::kEditorSceneSandboxOffset, dolly::kEditorSceneSandboxPageBytes, "Sandbox page"},
        {lens_rain::kWireOffset, sizeof(lens_rain::WireExtras), "DLYLENS1"},
        {0, dolly::kControlBytes + 61440, "control and editor tail"},
    };
    for (const auto& b : blocks) {
        char what[96];
        std::snprintf(what, sizeof(what), "DLYPFX01 does not overlap %s", b.name);
        expect(!overlaps(pfx::kWireOffset, sizeof(pfx::Wire), b.offset, b.size), what);
    }
    expect(pfx::kWireOffset + sizeof(pfx::Wire) <= dolly::kMappingBytes, "DLYPFX01 fits the mapping");

    pfx::Settings s;
    expect(!s.any_active() && s.on(pfx::kToggleWarpAutoZoom) && s.preset == 1,
           "the default is everything off, auto-zoom on, Print Film Warm");
    s.flags |= pfx::kFlagLut | pfx::kFlagGrain;
    s.warp = pfx::kWarpPanini;
    s.preset = pfx::kPresetCustom;
    std::snprintf(s.lut_file, sizeof(s.lut_file), "%s", "my look.cube");
    s.values[pfx::kGrainSize] = 2.5f;
    const auto wire = pfx::encode(s, 42);
    const auto back = pfx::decode(wire);
    expect(back && back->flags == s.flags && back->warp == s.warp && back->preset == s.preset &&
               std::strcmp(back->lut_file, "my look.cube") == 0 &&
               back->values[pfx::kGrainSize] == 2.5f && wire.sequence == 42,
           "the block round-trips");
    auto bad = wire;
    bad.values[pfx::kHalationSpread] = 9.0f;
    bad.values[pfx::kVignetteSoftness] = -3.0f;
    const auto clamped = pfx::decode(bad);
    expect(clamped && clamped->values[pfx::kHalationSpread] == 2.0f &&
               clamped->values[pfx::kVignetteSoftness] == 0.2f,
           "out-of-range values are clamped");
    bad = wire;
    bad.values[3] = std::numeric_limits<float>::quiet_NaN();
    expect(!pfx::decode(bad), "a NaN value is refused");
    bad = wire;
    bad.values[3] = std::numeric_limits<float>::infinity();
    expect(!pfx::decode(bad), "an infinite value is refused");
    bad = wire;
    bad.magic[7] = '2';
    expect(!pfx::decode(bad), "the wrong magic is refused");
    bad = wire;
    bad.abi = 2;
    expect(!pfx::decode(bad), "the wrong ABI is refused");
    bad = wire;
    bad.flags |= 1u << 7;
    expect(!pfx::decode(bad), "unknown flag bits are refused");
    bad = wire;
    bad.flags |= pfx::kFlagWarpHold;
    expect(pfx::decode(bad).has_value(), "the warp hold bit is accepted");
    bad = wire;
    bad.warp = 4;
    expect(!pfx::decode(bad), "an unknown warp mode is refused");
    {
        pfx::Settings eq;
        eq.warp = pfx::kWarpEquisolid;
        eq.values[pfx::kWarpStrength] = 0.85f;
        const auto eq_wire = pfx::encode(eq, 44);
        const auto eq_back = pfx::decode(eq_wire);
        expect(eq.any_active() && eq_back && eq_back->warp == pfx::kWarpEquisolid &&
                   std::fabs(eq_back->values[pfx::kWarpStrength] - 0.85f) < 1e-6f,
               "kWarpEquisolid round-trips through DLYPFX01");
    }
    bad = wire;
    bad.preset = 6;
    expect(!pfx::decode(bad), "an unknown preset is refused");
    bad = wire;
    std::memset(bad.lut_file, 'a', sizeof(bad.lut_file));
    expect(!pfx::decode(bad), "an unterminated file name is refused");
    bad = wire;
    bad.lut_file[40] = 'x';
    expect(!pfx::decode(bad), "bytes after the file name's NUL are refused");
    pfx::Wire zero{};
    expect(!pfx::decode(zero), "a zeroed (unpublished) block is refused");

    expect(pfx::valid_toggle(0, 1) && pfx::valid_toggle(5, 0) && !pfx::valid_toggle(6, 1) &&
               !pfx::valid_toggle(1, 0.5) && !pfx::valid_toggle(-1, 1) && !pfx::valid_toggle(1.5, 1),
           "SetPostFxToggle payloads");
    expect(pfx::valid_scalar(0, 0.85) && pfx::valid_scalar(12, 3.0) && !pfx::valid_scalar(12, 3.5) &&
               !pfx::valid_scalar(15, 0.5) && !pfx::valid_scalar(2, 0.4) &&
               !pfx::valid_scalar(1, std::numeric_limits<double>::quiet_NaN()),
           "SetPostFxScalar payloads");
    expect(pfx::valid_warp_mode(2) && pfx::valid_warp_mode(3) && !pfx::valid_warp_mode(4) &&
               pfx::valid_preset(5) && !pfx::valid_preset(6) && !pfx::valid_preset(1.5),
           "SetPostFxWarpMode / SetPostFxLutPreset payloads");
}

// ---------------------------------------------------------------- GPU (WARP)
struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
};

bool make_gpu(Gpu& gpu) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1,
                                       D3D11_SDK_VERSION, &gpu.device, nullptr, &gpu.context));
}

using Image = std::vector<std::uint32_t>; // RGBA8, R in the low byte

ComPtr<ID3D11Texture2D> upload(Gpu& gpu, const Image& pixels, UINT w, UINT h,
                               DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{pixels.data(), w * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    gpu.device->CreateTexture2D(&desc, &init, &texture);
    return texture;
}

Image download(Gpu& gpu, ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    Image out;
    if (FAILED(gpu.device->CreateTexture2D(&desc, nullptr, &staging)))
        return out;
    gpu.context->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return out;
    out.resize(std::size_t(desc.Width) * desc.Height);
    for (UINT y = 0; y < desc.Height; ++y)
        std::memcpy(&out[std::size_t(y) * desc.Width],
                    static_cast<const std::uint8_t*>(mapped.pData) + std::size_t(y) * mapped.RowPitch,
                    desc.Width * 4u);
    gpu.context->Unmap(staging.Get(), 0);
    return out;
}

// A test plate: a colour gradient, a checker and two hot lights.
Image plate(UINT w, UINT h) {
    Image px(std::size_t(w) * h);
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            std::uint32_t r = 30 + (x * 150) / w, g = 40 + (y * 120) / h,
                          b = 60 + ((x / 20 + y / 20) & 1) * 60;
            const float d1 = std::hypot(float(x) - w * 0.3f, float(y) - h * 0.35f);
            const float d2 = std::hypot(float(x) - w * 0.72f, float(y) - h * 0.55f);
            if (d1 < 6.0f || d2 < 4.0f)
                r = g = b = 255;
            px[std::size_t(y) * w + x] = r | (g << 8) | (b << 16) | 0xff000000u;
        }
    return px;
}

int channel(std::uint32_t p, int c) {
    return int((p >> (8 * c)) & 0xffu);
}

struct Diff {
    double mean = 0;
    int max = 0;
};
Diff compare(const Image& a, const Image& b) {
    Diff d;
    if (a.size() != b.size() || a.empty())
        return {1e9, 255};
    double total = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        for (int c = 0; c < 3; ++c) {
            const int e = std::abs(channel(a[i], c) - channel(b[i], c));
            total += e;
            d.max = (std::max)(d.max, e);
        }
    d.mean = total / double(a.size() * 3);
    return d;
}

bool not_black(const Image& img) {
    double total = 0;
    for (auto p : img)
        total += channel(p, 0) + channel(p, 1) + channel(p, 2);
    return !img.empty() && total / double(img.size() * 3) > 10.0;
}

void gpu_tests() {
    Gpu gpu;
    if (!make_gpu(gpu)) {
        std::printf("FAIL: no WARP device\n");
        ++failures;
        return;
    }
    constexpr UINT w = 320, h = 180;
    const Image input = plate(w, h);
    pfx::Renderer renderer;
    pfx::FrameInputs frame;
    frame.horizontal_fov_deg = 100.0f;
    frame.grain_frame = 7;
    const auto print_warm = pfx::make_lut_texels(pfx::builtin_preset(pfx::kPresetPrintFilmWarm), 1);
    const auto neutral = pfx::make_lut_texels(pfx::builtin_preset(pfx::kPresetNeutral), 2);

    auto run = [&](const pfx::Settings& s, const std::shared_ptr<const pfx::LutTexels>& lut,
                   bool* drew = nullptr, DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM) {
        auto target = upload(gpu, input, w, h, format);
        const bool ok = renderer.render(gpu.device.Get(), gpu.context.Get(), target.Get(), s, frame, lut);
        if (drew)
            *drew = ok;
        return download(gpu, target.Get());
    };

    // All off: nothing is drawn and the pixels stay exact.
    {
        pfx::Settings s;
        bool drew = true;
        const auto out = run(s, print_warm, &drew);
        expect(!drew && compare(out, input).max == 0, "all off is a clean no-op");
        expect(!renderer.holds_resources() && renderer.vram_bytes() == 0,
               "all off allocates no GPU memory");
    }
    // Each stage on its own changes the picture and stays bounded.
    struct Case {
        const char* name;
        void (*setup)(pfx::Settings&);
        double min_mean;
    };
    const Case cases[] = {
        {"LUT", [](pfx::Settings& s) { s.flags |= pfx::kFlagLut; s.values[pfx::kLutIntensity] = 1.0f; }, 1.0},
        {"halation", [](pfx::Settings& s) { s.flags |= pfx::kFlagHalation; s.values[pfx::kHalationAmount] = 1.0f; s.values[pfx::kHalationThreshold] = 0.3f; }, 0.05},
        {"flare and dirt", [](pfx::Settings& s) { s.flags |= pfx::kFlagFlare; s.values[pfx::kFlareIntensity] = 1.0f; s.values[pfx::kDirtAmount] = 1.0f; }, 0.05},
        {"fisheye", [](pfx::Settings& s) { s.warp = pfx::kWarpFisheye; s.values[pfx::kWarpStrength] = 1.0f; }, 1.0},
        {"panini", [](pfx::Settings& s) { s.warp = pfx::kWarpPanini; s.values[pfx::kWarpStrength] = 1.0f; }, 1.0},
        {"equisolid", [](pfx::Settings& s) { s.warp = pfx::kWarpEquisolid; s.values[pfx::kWarpStrength] = 1.0f; }, 1.0},
        {"grain", [](pfx::Settings& s) { s.flags |= pfx::kFlagGrain; s.values[pfx::kGrainAmount] = 1.0f; }, 0.5},
        {"vignette", [](pfx::Settings& s) { s.flags |= pfx::kFlagVignette; s.values[pfx::kVignetteAmount] = 1.0f; }, 1.0},
    };
    for (const auto& c : cases) {
        pfx::Settings s;
        c.setup(s);
        bool drew = false;
        const auto out = run(s, print_warm, &drew);
        const Diff d = compare(out, input);
        char what[128];
        std::snprintf(what, sizeof(what), "%s draws, changes the picture and stays bounded (mean %.2f)",
                      c.name, d.mean);
        expect(drew && d.mean >= c.min_mean && not_black(out), what);
        if (!drew)
            std::printf("  renderer error: %s\n", renderer.last_error());
    }
    // Halation spreads warm light beside a hot source.
    {
        pfx::Settings s;
        s.flags |= pfx::kFlagHalation;
        s.values[pfx::kHalationAmount] = 1.0f;
        s.values[pfx::kHalationThreshold] = 0.3f;
        const auto out = run(s, nullptr);
        const std::size_t i = std::size_t(h * 35 / 100) * w + std::size_t(w * 30 / 100 + 12);
        expect(channel(out[i], 0) - channel(input[i], 0) >= 2 &&
                   channel(out[i], 0) - channel(input[i], 0) >= channel(out[i], 2) - channel(input[i], 2),
               "halation adds a red-leaning glow beside the light");
    }
    // The flare streaks horizontally: a row through the light brightens far from it.
    {
        pfx::Settings s;
        s.flags |= pfx::kFlagFlare;
        s.values[pfx::kFlareIntensity] = 1.0f;
        s.values[pfx::kDirtAmount] = 0.0f;
        const auto out = run(s, nullptr);
        const std::size_t row = std::size_t(h * 35 / 100) * w, above = std::size_t(h * 5 / 100) * w;
        const std::size_t x = std::size_t(w * 30 / 100 + 40);
        const int along = channel(out[row + x], 2) - channel(input[row + x], 2);
        const int off = channel(out[above + x], 2) - channel(input[above + x], 2);
        expect(along >= 2 && along > off, "the anamorphic streak runs horizontally");
    }
    // The LUT on Neutral at full intensity is the identity (also on an sRGB view).
    {
        pfx::Settings s;
        s.flags |= pfx::kFlagLut;
        s.values[pfx::kLutIntensity] = 1.0f;
        expect(compare(run(s, neutral), input).max <= 2, "Neutral LUT leaves the picture intact");
        const auto srgb = run(s, neutral, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        expect(compare(srgb, input).max <= 3, "Neutral LUT is the identity on an sRGB back buffer");
        expect(compare(run(s, nullptr), input).max == 0, "the LUT alone with no table draws nothing");
    }
    // Warp: the centre holds, the corners move; Panini keeps a vertical line vertical.
    {
        pfx::Settings s;
        s.warp = pfx::kWarpPanini;
        s.values[pfx::kWarpStrength] = 1.0f;
        Image lines(std::size_t(w) * h, 0xff202020u);
        for (UINT y = 0; y < h; ++y)
            for (UINT x : {40u, 41u, 280u, 281u})
                lines[std::size_t(y) * w + x] = 0xffffffffu;
        auto target = upload(gpu, lines, w, h);
        renderer.render(gpu.device.Get(), gpu.context.Get(), target.Get(), s, frame, nullptr);
        const auto out = download(gpu, target.Get());
        auto brightest_x = [&](UINT y) {
            int best = 0, at = 0;
            for (UINT x = 0; x < w / 2; ++x)
                if (channel(out[std::size_t(y) * w + x], 0) > best) {
                    best = channel(out[std::size_t(y) * w + x], 0);
                    at = int(x);
                }
            return at;
        };
        const int top = brightest_x(10), mid = brightest_x(h / 2), bottom = brightest_x(h - 10);
        expect(std::abs(top - mid) <= 1 && std::abs(bottom - mid) <= 1 && mid != 40,
               "Panini keeps verticals straight and moves them");
        // Wide FOV with Auto-zoom off must not hit the phi = +-pi/2 singularity or fold sides.
        {
            pfx::Settings wide = s;
            wide.flags &= ~pfx::kFlagWarpAutoZoom;
            pfx::FrameInputs wide_frame = frame;
            wide_frame.horizontal_fov_deg = 160.0f;
            Image gradient(std::size_t(w) * h);
            for (UINT y = 0; y < h; ++y)
                for (UINT x = 0; x < w; ++x)
                    gradient[std::size_t(y) * w + x] =
                        0xff000000u | (x * 255u / (w - 1)) | (128u << 8) | (64u << 16);
            auto wide_tex = upload(gpu, gradient, w, h);
            renderer.render(gpu.device.Get(), gpu.context.Get(), wide_tex.Get(), wide, wide_frame,
                            nullptr);
            const auto wide_out = download(gpu, wide_tex.Get());
            // Outer-left stays dark (low R) and outer-right stays bright (high R): no fold-back or NaN black.
            const std::size_t mid_row = std::size_t(h / 2) * w;
            expect(channel(wide_out[mid_row + 2], 0) < 40 &&
                       channel(wide_out[mid_row + w - 3], 0) > 215 &&
                       channel(wide_out[mid_row + w - 3], 1) > 100,
                   "Panini at 160 deg without auto-zoom stays monotonic and finite");
        }
        s.warp = pfx::kWarpFisheye;
        auto fish = upload(gpu, lines, w, h);
        renderer.render(gpu.device.Get(), gpu.context.Get(), fish.Get(), s, frame, nullptr);
        const auto bent = download(gpu, fish.Get());
        auto brightest_bent = [&](UINT y) {
            int best = 0, at = 0;
            for (UINT x = 0; x < w / 2; ++x)
                if (channel(bent[std::size_t(y) * w + x], 0) > best) {
                    best = channel(bent[std::size_t(y) * w + x], 0);
                    at = int(x);
                }
            return at;
        };
        expect(std::abs(brightest_bent(10) - brightest_bent(h / 2)) >= 2, "Fisheye bends verticals");
        // Equisolid-angle fisheye bends verticals, differs from equidistant, and is exact identity at strength 0.
        {
            pfx::Settings eq = s;
            eq.warp = pfx::kWarpEquisolid;
            eq.values[pfx::kWarpStrength] = 1.0f;
            auto eq_tex = upload(gpu, lines, w, h);
            const bool eq_ok = renderer.render(gpu.device.Get(), gpu.context.Get(), eq_tex.Get(),
                                               eq, frame, nullptr);
            const auto eq_out = download(gpu, eq_tex.Get());
            auto brightest_eq = [&](UINT y) {
                int best = 0, at = 0;
                for (UINT x = 0; x < w / 2; ++x)
                    if (channel(eq_out[std::size_t(y) * w + x], 0) > best) {
                        best = channel(eq_out[std::size_t(y) * w + x], 0);
                        at = int(x);
                    }
                return at;
            };
            expect(eq_ok && std::abs(brightest_eq(10) - brightest_eq(h / 2)) >= 2,
                   "Equisolid bends verticals");
            expect(compare(eq_out, bent).mean > 0.05,
                   "Equisolid produces a distinct projection from equidistant fisheye");
            // Identity at strength = 0.
            eq.values[pfx::kWarpStrength] = 0.0f;
            auto eq_zero = upload(gpu, lines, w, h);
            renderer.render(gpu.device.Get(), gpu.context.Get(), eq_zero.Get(), eq, frame, nullptr);
            expect(compare(download(gpu, eq_zero.Get()), lines).max == 0,
                   "Equisolid at strength 0 is the exact identity");
            // Corner pinning with auto-zoom on leaves zero black borders on a bright plate.
            Image bright(std::size_t(w) * h, 0xffd0c0b0u);
            eq.values[pfx::kWarpStrength] = 1.0f;
            eq.flags |= pfx::kFlagWarpAutoZoom;
            auto eq_bright = upload(gpu, bright, w, h);
            renderer.render(gpu.device.Get(), gpu.context.Get(), eq_bright.Get(), eq, frame,
                            nullptr);
            const auto eq_corner = download(gpu, eq_bright.Get());
            expect(channel(eq_corner[0], 0) > 150 &&
                       channel(eq_corner[std::size_t(h - 1) * w + (w - 1)], 0) > 150,
                   "Equisolid with auto-zoom keeps corners populated with zero black borders");
        }
        // The layered-export hold: warp alone draws nothing.
        pfx::FrameInputs held = frame;
        held.allow_warp = false;
        auto plain = upload(gpu, lines, w, h);
        const bool drew = renderer.render(gpu.device.Get(), gpu.context.Get(), plain.Get(), s, held, nullptr);
        expect(!drew && compare(download(gpu, plain.Get()), lines).max == 0,
               "a layered export holds the warp so the layers line up");
        pfx::FrameInputs bad_fov = frame;
        bad_fov.horizontal_fov_deg = 0.0f;
        auto plain2 = upload(gpu, lines, w, h);
        expect(!renderer.render(gpu.device.Get(), gpu.context.Get(), plain2.Get(), s, bad_fov, nullptr),
               "no rendered FOV skips the warp");
    }
    // Grain is deterministic per frame and changes between frames.
    {
        pfx::Settings s;
        s.flags |= pfx::kFlagGrain;
        s.values[pfx::kGrainAmount] = 1.0f;
        const auto a = run(s, nullptr), b = run(s, nullptr);
        frame.grain_frame = 8;
        const auto c = run(s, nullptr);
        frame.grain_frame = 7;
        expect(compare(a, b).max == 0 && compare(a, c).max > 0,
               "grain repeats for a frame and moves between frames");
    }
    // The whole chain, then idle reclamation after 120 frames.
    {
        pfx::Settings s;
        s.flags |= pfx::kFlagLut | pfx::kFlagHalation | pfx::kFlagFlare | pfx::kFlagGrain |
                   pfx::kFlagVignette;
        s.warp = pfx::kWarpPanini;
        bool drew = false;
        const auto out = run(s, print_warm, &drew);
        expect(drew && not_black(out) && compare(out, input).mean > 1.0, "the full chain draws");
        expect(renderer.holds_resources() && renderer.vram_bytes() > 0, "the full chain holds VRAM");
        for (std::uint32_t i = 1; i < pfx::kIdleReclaimFrames; ++i)
            renderer.note_idle_frame();
        expect(renderer.holds_resources(), "VRAM stays for 119 idle frames");
        expect(renderer.note_idle_frame() && !renderer.holds_resources() && renderer.vram_bytes() == 0,
               "VRAM is reclaimed on the 120th idle frame");
        const auto again = run(s, print_warm, &drew);
        expect(drew && compare(again, out).max == 0, "targets come back identically after reclaim");
        renderer.release();
        expect(!renderer.holds_resources(), "release drops everything");
    }
    // The dirt texture is deterministic and sparse.
    {
        const auto a = pfx::generate_dirt(pfx::kDirtWidth, pfx::kDirtHeight);
        const auto b = pfx::generate_dirt(pfx::kDirtWidth, pfx::kDirtHeight);
        double mean = 0;
        for (auto v : a)
            mean += v;
        mean /= double(a.size());
        expect(a == b && a.size() == std::size_t(pfx::kDirtWidth) * pfx::kDirtHeight && mean > 2 &&
                   mean < 80,
               "lens dirt is deterministic and sparse");
    }
    // Wave 2 DX11 WARP shader verification: L3-16 God Rays + L3-04 Focus Peaking & Zebras.
    {
        auto make_depth_srv = [&](const std::vector<float>& depth_vals, UINT dw, UINT dh,
                                  ComPtr<ID3D11ShaderResourceView>& out_srv) {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = dw;
            td.Height = dh;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R32_FLOAT;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd{depth_vals.data(), dw * sizeof(float), 0};
            ComPtr<ID3D11Texture2D> tex;
            if (FAILED(gpu.device->CreateTexture2D(&td, &sd, &tex)))
                return false;
            return SUCCEEDED(gpu.device->CreateShaderResourceView(tex.Get(), nullptr, &out_srv));
        };
        // Synthetic twilight sky with bright sun disc + dark foreground pillar occluder.
        Image scene(std::size_t(w) * h, 0xff1a1612u);
        std::vector<float> depth(std::size_t(w) * h, 0.0f); // reversed-Z far sky
        for (UINT y = 0; y < h; ++y) {
            for (UINT x = 0; x < w; ++x) {
                const float u = float(x) / float(w), v = float(y) / float(h);
                const float dx = u - 0.72f, dy = v - 0.24f;
                const float d2 = dx * dx + dy * dy;
                float r = 0.08f + 0.12f * (1.0f - v), g = 0.10f + 0.12f * (1.0f - v),
                      b = 0.16f + 0.16f * (1.0f - v);
                if (d2 < 0.012f) {
                    r = 1.0f;
                    g = 0.96f;
                    b = 0.88f;
                }
                // Foreground building silhouette blocking lower-left of sun + sharp focus edge.
                if (x >= w / 3 && x <= (w * 2) / 3 && y >= h / 4) {
                    r = 0.12f;
                    g = 0.13f;
                    b = 0.15f;
                    depth[std::size_t(y) * w + x] = 0.0125f; // ~320 units linear depth (near=4)
                }
                const auto ch = [](float c) -> std::uint32_t {
                    return std::uint32_t(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
                };
                scene[std::size_t(y) * w + x] =
                    0xff000000u | ch(r) | (ch(g) << 8) | (ch(b) << 16);
            }
        }
        ComPtr<ID3D11ShaderResourceView> depth_srv;
        expect(make_depth_srv(depth, w, h, depth_srv), "Wave 2 synthetic depth SRV created");

        wave2::PostFxExt gr{};
        gr.flags = wave2::kPfx2GodRays;
        gr.god_rays_intensity = 1.1f;
        gr.god_rays_decay = 0.94f;
        gr.god_rays_sun_x = 0.72f;
        gr.god_rays_sun_y = 0.24f;
        gr.god_rays_tint = 0.25f;
        pfx::DepthParams rev_dp{};
        rev_dp.reversed_z = true;
        auto gr_tex = upload(gpu, scene, w, h);
        const bool gr_ok = renderer.render_god_rays(gpu.device.Get(), gpu.context.Get(),
                                                    gr_tex.Get(), depth_srv.Get(), gr, rev_dp);
        const auto gr_out = download(gpu, gr_tex.Get());
        expect(gr_ok && compare(gr_out, scene).mean > 0.5,
               "L3-16 DX11 WARP crepuscular god rays illuminate sky around occluder");

        // B03 regression: reversed-Z near-plane foreground (d = 0.9995) MUST occlude
        // god rays instead of being misclassified as sky by the legacy d > 0.9980 test.
        std::vector<float> near_wall(std::size_t(w) * h, 0.9995f);
        ComPtr<ID3D11ShaderResourceView> near_srv;
        expect(make_depth_srv(near_wall, w, h, near_srv), "Near-plane depth SRV created");
        auto gr_occ_tex = upload(gpu, scene, w, h);
        const bool gr_occ_ok = renderer.render_god_rays(gpu.device.Get(), gpu.context.Get(),
                                                        gr_occ_tex.Get(), near_srv.Get(), gr, rev_dp);
        const auto gr_occ_out = download(gpu, gr_occ_tex.Get());
        expect(gr_occ_ok && compare(gr_occ_out, scene).max <= 1,
               "B03: reversed-Z near-plane foreground occludes god rays completely");

        wave2::PostFxExt vf{};
        vf.flags = wave2::kPfx2FocusPeaking | wave2::kPfx2Zebras;
        vf.peaking_color = 0; // Cyan
        vf.focus_distance = 320.0f;
        vf.focus_band = 0.25f;
        vf.peaking_strength = 0.90f;
        vf.zebra_threshold = 0.90f;
        pfx::DepthParams calib_dp{};
        calib_dp.reversed_z = true;
        calib_dp.has_projection = true;
        calib_dp.inv_z[0] = 0.0f;
        calib_dp.inv_z[1] = -1.0f;
        calib_dp.inv_z[2] = 1.0f / 4.0f;
        calib_dp.inv_z[3] = 0.0f;
        calib_dp.vp_min = 0.0f;
        calib_dp.vp_max = 1.0f;
        auto vf_tex = upload(gpu, scene, w, h);
        const bool vf_ok = renderer.render_viewfinder(gpu.device.Get(), gpu.context.Get(),
                                                      vf_tex.Get(), depth_srv.Get(), vf, calib_dp);
        const auto vf_out = download(gpu, vf_tex.Get());
        expect(vf_ok && compare(vf_out, scene).mean > 0.5,
               "L3-04 DX11 WARP focus peaking & zebra viewfinder draws onto target");

        // B03 regression: focus peaking with depth but missing calibration fails closed.
        wave2::PostFxExt vf_peak_only = vf;
        vf_peak_only.flags = wave2::kPfx2FocusPeaking;
        pfx::DepthParams uncalib_dp{};
        uncalib_dp.reversed_z = true;
        uncalib_dp.has_projection = false;
        auto vf_uncalib_tex = upload(gpu, scene, w, h);
        const bool vf_uncalib_ok = renderer.render_viewfinder(
            gpu.device.Get(), gpu.context.Get(), vf_uncalib_tex.Get(), depth_srv.Get(),
            vf_peak_only, uncalib_dp);
        expect(vf_uncalib_ok && compare(download(gpu, vf_uncalib_tex.Get()), scene).max <= 1,
               "B03: uncalibrated focus peaking fails closed when depth calibration is absent");

        // B03 regression: calibrated finite-far reversed-Z Projection::linearize
        // (near=4, far=200 -> inv_z={0, -800, 196, 4}; at d=0.0125, dist=124.03 vs near/d=320).
        pfx::DepthParams finite_dp{};
        finite_dp.reversed_z = true;
        finite_dp.has_projection = true;
        finite_dp.inv_z[0] = 0.0f;
        finite_dp.inv_z[1] = -800.0f;
        finite_dp.inv_z[2] = 196.0f;
        finite_dp.inv_z[3] = 4.0f;
        finite_dp.vp_min = 0.0f;
        finite_dp.vp_max = 1.0f;
        wave2::PostFxExt vf_at_true = vf_peak_only;
        vf_at_true.focus_distance = 124.0f;
        vf_at_true.focus_band = 0.15f;
        wave2::PostFxExt vf_at_wrong = vf_peak_only;
        vf_at_wrong.focus_distance = 320.0f;
        vf_at_wrong.focus_band = 0.15f;
        auto vf_true_tex = upload(gpu, scene, w, h);
        auto vf_wrong_tex = upload(gpu, scene, w, h);
        renderer.render_viewfinder(gpu.device.Get(), gpu.context.Get(), vf_true_tex.Get(),
                                   depth_srv.Get(), vf_at_true, finite_dp);
        renderer.render_viewfinder(gpu.device.Get(), gpu.context.Get(), vf_wrong_tex.Get(),
                                   depth_srv.Get(), vf_at_wrong, finite_dp);
        const auto diff_true = compare(download(gpu, vf_true_tex.Get()), scene);
        const auto diff_wrong = compare(download(gpu, vf_wrong_tex.Get()), scene);
        expect(diff_true.mean > 0.2 && diff_wrong.max <= 1,
               "B03: focus peaking uses calibrated Projection::linearize instead of near/d");
    }
}

void device_sentinel_tests() {
    using namespace dolly::dx11;
    expect(std::strcmp(format_device_removed_reason(S_OK), "S_OK") == 0, "sentinel formats S_OK");
    expect(std::strcmp(format_device_removed_reason(DXGI_ERROR_DEVICE_HUNG),
                       "DXGI_ERROR_DEVICE_HUNG") == 0,
           "sentinel formats DXGI_ERROR_DEVICE_HUNG");
    expect(std::strcmp(format_device_removed_reason(DXGI_ERROR_DEVICE_REMOVED),
                       "DXGI_ERROR_DEVICE_REMOVED") == 0,
           "sentinel formats DXGI_ERROR_DEVICE_REMOVED");
    expect(std::strcmp(format_device_removed_reason(DXGI_ERROR_DEVICE_RESET),
                       "DXGI_ERROR_DEVICE_RESET") == 0,
           "sentinel formats DXGI_ERROR_DEVICE_RESET");
    expect(std::strcmp(format_device_removed_reason(DXGI_ERROR_DRIVER_INTERNAL_ERROR),
                       "DXGI_ERROR_DRIVER_INTERNAL_ERROR") == 0,
           "sentinel formats DXGI_ERROR_DRIVER_INTERNAL_ERROR");
    expect(std::strcmp(format_device_removed_reason(DXGI_ERROR_INVALID_CALL),
                       "DXGI_ERROR_INVALID_CALL") == 0,
           "sentinel formats DXGI_ERROR_INVALID_CALL");
    expect(std::strcmp(format_device_removed_reason(E_FAIL), "DXGI_DEVICE_LOST") == 0,
           "sentinel formats unknown HR as DXGI_DEVICE_LOST");

    Gpu gpu;
    if (!make_gpu(gpu)) {
        std::printf("FAIL: no WARP device for sentinel tests\n");
        ++failures;
        return;
    }

    DeviceSentinel s;
    char buf[192]{};
    expect(!s.is_faulted() && !s.snapshot().faulted && !s.format_status(buf, sizeof(buf)) &&
               buf[0] == '\0',
           "fresh sentinel starts healthy");
    HRESULT reason = S_OK;
    expect(!s.check_alive(nullptr, "null_pass", &reason) && reason == E_POINTER && !s.is_faulted(),
           "null device returns false without poisoning sentinel");
    expect(s.check_alive(gpu.device.Get(), "alive_pass", &reason) && reason == S_OK &&
               !s.is_faulted(),
           "live WARP device passes check_alive");
    expect(s.check_result(S_OK, gpu.device.Get(), "ok_pass") && !s.is_faulted(),
           "S_OK check_result stays healthy");
    expect(s.check_result(E_INVALIDARG, gpu.device.Get(), "non_lost") && !s.is_faulted(),
           "non-device-lost HRESULT on live device stays healthy");
    expect(!s.check_result(DXGI_ERROR_DEVICE_HUNG, nullptr, "first_pass") && s.is_faulted(),
           "DXGI_ERROR_DEVICE_HUNG latches fault");
    expect(!s.check_result(DXGI_ERROR_DEVICE_RESET, nullptr, "second_pass"),
           "subsequent fault check returns false");
    const auto snap = s.snapshot();
    expect(snap.faulted && snap.hr == DXGI_ERROR_DEVICE_HUNG &&
               std::strcmp(snap.pass, "first_pass") == 0,
           "sentinel retains first failing pass without overwrite");
    expect(!s.check_alive(gpu.device.Get(), "third_pass", &reason) &&
               reason == DXGI_ERROR_DEVICE_HUNG,
           "faulted sentinel fast-exits check_alive with latched reason");
    expect(s.format_status(buf, sizeof(buf)) &&
               std::strcmp(buf, "GPU device lost during first_pass (0x887A0006 DXGI_ERROR_DEVICE_HUNG)") == 0,
           "format_status produces expected diagnostic string");
    s.reset();
    expect(!s.is_faulted() && !s.snapshot().faulted &&
               s.check_alive(gpu.device.Get(), "after_reset", &reason) && reason == S_OK,
           "reset clears latched fault cleanly");

    // Global sentinel integrates with Post-FX Renderer::render and recovers after reset.
    device_sentinel().reset();
    expect(!device_sentinel().check_result(DXGI_ERROR_DEVICE_REMOVED, nullptr, "global_test"),
           "global sentinel latches fault");
    {
        pfx::Renderer renderer;
        pfx::Settings cfg;
        cfg.flags |= pfx::kFlagVignette;
        pfx::FrameInputs fi;
        const Image img = plate(64, 64);
        auto tex = upload(gpu, img, 64, 64);
        expect(!renderer.render(gpu.device.Get(), gpu.context.Get(), tex.Get(), cfg, fi, nullptr),
               "Post-FX skips GPU draw when global sentinel is faulted");
        device_sentinel().reset();
        expect(renderer.render(gpu.device.Get(), gpu.context.Get(), tex.Get(), cfg, fi, nullptr),
               "Post-FX resumes cleanly after global sentinel reset");
    }
}

// ---------------------------------------------------------------- PNG (WIC)
bool load_png(const std::filesystem::path& path, Image& out, UINT& w, UINT& h) {
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic))))
        return false;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                     WICBitmapDitherTypeNone, nullptr, 0.0,
                                     WICBitmapPaletteTypeCustom)) ||
        FAILED(converter->GetSize(&w, &h)))
        return false;
    out.resize(std::size_t(w) * h);
    return SUCCEEDED(converter->CopyPixels(nullptr, w * 4, UINT(out.size() * 4),
                                           reinterpret_cast<BYTE*>(out.data())));
}

bool save_png(const std::filesystem::path& path, const Image& px, UINT w, UINT h) {
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic))))
        return false;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    // PNG frames take BGRA: swap red and blue, keep alpha.
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    std::vector<std::uint32_t> copy(px);
    for (auto& p : copy)
        p = (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu);
    if (FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(w, h)) || FAILED(frame->SetPixelFormat(&format)) ||
        format != GUID_WICPixelFormat32bppBGRA ||
        FAILED(frame->WritePixels(h, w * 4, UINT(copy.size() * 4),
                                  reinterpret_cast<BYTE*>(copy.data()))) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return false;
    return true;
}

// Original | the real compiled HLSL "Cinema Grade" (LUT 60 %, halation, flare
// with dirt, grain and vignette in pass order), with a 10 px gap.
int render_sample(const char* input_path, const char* output_path, const char* look = "cinema") {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Image src;
    UINT w = 0, h = 0;
    if (!load_png(std::filesystem::u8path(input_path), src, w, h)) {
        std::printf("FAIL: cannot read %s\n", input_path);
        return 1;
    }
    for (auto& p : src)
        p |= 0xff000000u;
    Gpu gpu;
    if (!make_gpu(gpu))
        return 1;
    pfx::Settings s;
    s.flags |= pfx::kFlagLut | pfx::kFlagHalation | pfx::kFlagFlare | pfx::kFlagGrain |
               pfx::kFlagVignette;
    s.preset = pfx::kPresetPrintFilmWarm;
    s.values[pfx::kLutIntensity] = 0.60f;
    s.values[pfx::kHalationAmount] = 0.45f;
    s.values[pfx::kFlareIntensity] = 0.40f;
    s.values[pfx::kDirtAmount] = 0.32f;
    s.values[pfx::kGrainAmount] = 0.40f;
    s.values[pfx::kVignetteAmount] = 0.38f;
    s.values[pfx::kVignetteSoftness] = 0.65f;
    // Single-stage looks for comparing against the design reference renders.
    if (std::strcmp(look, "cinema") != 0) {
        s = pfx::Settings{};
        if (std::strcmp(look, "lut-halation") == 0) {
            s.flags |= pfx::kFlagLut | pfx::kFlagHalation;
            s.values[pfx::kHalationAmount] = 0.65f;
        } else if (std::strcmp(look, "flare") == 0) {
            s.flags |= pfx::kFlagFlare;
            s.values[pfx::kFlareIntensity] = 0.55f;
            s.values[pfx::kDirtAmount] = 0.45f;
        } else if (std::strcmp(look, "fisheye") == 0 || std::strcmp(look, "panini") == 0) {
            s.warp = look[0] == 'f' ? pfx::kWarpFisheye : pfx::kWarpPanini;
            s.values[pfx::kWarpStrength] = 1.0f;
        } else if (std::strcmp(look, "grain") == 0) {
            s.flags |= pfx::kFlagGrain | pfx::kFlagVignette;
            s.values[pfx::kGrainAmount] = 0.55f;
            s.values[pfx::kVignetteAmount] = 0.45f;
        }
    }
    pfx::FrameInputs frame;
    frame.horizontal_fov_deg = 100.0f;
    frame.grain_frame = 1;
    pfx::Renderer renderer;
    auto target = upload(gpu, src, w, h);
    const auto lut = pfx::make_lut_texels(pfx::builtin_preset(pfx::kPresetPrintFilmWarm), 1);
    if (!renderer.render(gpu.device.Get(), gpu.context.Get(), target.Get(), s, frame, lut)) {
        std::printf("FAIL: render: %s\n", renderer.last_error());
        return 1;
    }
    const auto graded = download(gpu, target.Get());
    constexpr UINT gap = 10;
    const UINT sw = w * 2 + gap;
    Image sheet(std::size_t(sw) * h, 0xff090807u);
    for (UINT y = 0; y < h; ++y) {
        std::memcpy(&sheet[std::size_t(y) * sw], &src[std::size_t(y) * w], w * 4u);
        std::memcpy(&sheet[std::size_t(y) * sw + w + gap], &graded[std::size_t(y) * w], w * 4u);
    }
    if (!save_png(std::filesystem::u8path(output_path), sheet, sw, h)) {
        std::printf("FAIL: cannot write %s\n", output_path);
        return 1;
    }
    std::printf("Post-FX sample: %s (%ux%u, mean change %.2f)\n", output_path, sw, h,
                compare(graded, src).mean);
    return 0;
}

// Compare the generated presets to reference `.cube` files of the same name.
int reference_luts(const char* dir) {
    const char* files[pfx::kBuiltinPresetCount] = {"neutral.cube", "kodak_2383_warm.cube",
                                                   "teal_amber.cube", "bleach_bypass.cube",
                                                   "cool_nocturne.cube"};
    int bad = 0;
    for (int i = 0; i < pfx::kBuiltinPresetCount; ++i) {
        pfx::CubeLut ref;
        std::string error;
        const auto path = std::filesystem::u8path(dir) / files[i];
        std::ifstream file(path, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (!pfx::parse_cube(text, ref, &error)) {
            std::printf("FAIL: %s: %s\n", files[i], error.c_str());
            ++bad;
            continue;
        }
        const auto mine = pfx::builtin_preset(i, ref.size);
        float worst = 0;
        for (std::size_t k = 0; k < ref.rgb.size(); ++k)
            worst = (std::max)(worst, std::fabs(ref.rgb[k] - mine.rgb[k]));
        std::printf("%-22s max |difference| %.6f\n", files[i], worst);
        bad += worst > 2e-4f;
    }
    return bad ? 1 : 0;
}

// Render high-res side-by-side DX11 WARP proof PNGs for L3-16 God Rays and
// L3-04 Focus Peaking + Zebras into `out_dir`.
int capture_wave2_renders(const char* out_dir) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Gpu gpu;
    if (!make_gpu(gpu)) {
        std::printf("FAIL: WARP device unavailable\n");
        return 1;
    }
    const UINT w = 480, h = 270;
    Image src(std::size_t(w) * h, 0xff0e1218u);
    std::vector<float> depth(std::size_t(w) * h, 0.0004f); // far sky (reversed-Z)
    auto px = [](float r, float g, float b) -> std::uint32_t {
        const auto ch = [](float c) -> std::uint32_t {
            return std::uint32_t(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f);
        };
        return 0xff000000u | ch(r) | (ch(g) << 8) | (ch(b) << 16);
    };
    for (UINT y = 0; y < h; ++y) {
        const float v = float(y) / float(h);
        for (UINT x = 0; x < w; ++x) {
            const float u = float(x) / float(w);
            // Warm twilight gradient sky with bright sun disc at (0.68, 0.24)
            float r = 0.08f + 0.22f * (1.0f - v);
            float g = 0.11f + 0.20f * (1.0f - v);
            float b = 0.20f + 0.26f * (1.0f - v);
            const float dx = (u - 0.68f) * (float(w) / float(h));
            const float dy = v - 0.24f;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist < 0.14f) {
                const float glow = std::pow(1.0f - dist / 0.14f, 1.5f);
                r += 0.95f * glow;
                g += 0.85f * glow;
                b += 0.62f * glow;
            }
            // Midtown gothic arches / skyline pillars + mid-ground hero silhouette (focus band)
            const bool left_tower = (u < 0.22f && v > 0.20f);
            const bool mid_arch_l = (u > 0.34f && u < 0.44f && v > 0.16f);
            const bool mid_arch_r = (u > 0.54f && u < 0.62f && v > 0.24f);
            const bool right_roof = (u > 0.80f && v > 0.32f);
            const bool street = (v > 0.78f);
            const bool hero_torso = (u > 0.45f && u < 0.53f && v > 0.42f && v < 0.78f);
            const bool hero_head =
                ((u - 0.49f) * (u - 0.49f) * 3.1f + (v - 0.36f) * (v - 0.36f) < 0.0024f);
            if (street) {
                r = 0.10f + 0.06f * (u > 0.40f && u < 0.76f ? 1.0f : 0.0f);
                g = 0.11f + 0.05f * (u > 0.40f && u < 0.76f ? 1.0f : 0.0f);
                b = 0.14f;
                depth[std::size_t(y) * w + x] = 0.008f + 0.015f * (v - 0.78f);
            }
            if (left_tower || mid_arch_l || mid_arch_r || right_roof) {
                const bool lit_win =
                    ((x % 18) > 5 && (x % 18) < 12 && (y % 24) > 7 && (y % 24) < 16 && v < 0.70f);
                r = lit_win ? 0.96f : 0.12f;
                g = lit_win ? 0.86f : 0.13f;
                b = lit_win ? 0.58f : 0.18f;
                depth[std::size_t(y) * w + x] = 0.006f; // mid-far buildings (~660 u)
            }
            if (hero_torso || hero_head) {
                const bool rim = (u > 0.505f);
                r = rim ? 0.62f : 0.22f;
                g = rim ? 0.58f : 0.25f;
                b = rim ? 0.54f : 0.33f;
                depth[std::size_t(y) * w + x] = 0.0125f; // exact focus plane (~320 u)
            }
            src[std::size_t(y) * w + x] = px(r, g, b);
        }
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{depth.data(), w * sizeof(float), 0};
    ComPtr<ID3D11Texture2D> dtex;
    ComPtr<ID3D11ShaderResourceView> dsrv;
    if (FAILED(gpu.device->CreateTexture2D(&td, &sd, &dtex)) ||
        FAILED(gpu.device->CreateShaderResourceView(dtex.Get(), nullptr, &dsrv)))
        return 1;

    auto write_pair = [&](const char* filename, const Image& right_img) -> bool {
        constexpr UINT gap = 8;
        const UINT sw = w * 2 + gap;
        Image sheet(std::size_t(sw) * h, 0xff101114u);
        for (UINT y = 0; y < h; ++y) {
            std::memcpy(&sheet[std::size_t(y) * sw], &src[std::size_t(y) * w], w * 4u);
            std::memcpy(&sheet[std::size_t(y) * sw + w + gap], &right_img[std::size_t(y) * w],
                        w * 4u);
        }
        return save_png(std::filesystem::u8path(out_dir) / filename, sheet, sw, h);
    };

    pfx::Renderer renderer;
    {
        wave2::PostFxExt gr{};
        gr.flags = wave2::kPfx2GodRays;
        gr.god_rays_intensity = 1.25f;
        gr.god_rays_decay = 0.955f;
        gr.god_rays_sun_x = 0.68f;
        gr.god_rays_sun_y = 0.24f;
        gr.god_rays_tint = 0.20f;
        auto tex = upload(gpu, src, w, h);
        if (!renderer.render_god_rays(gpu.device.Get(), gpu.context.Get(), tex.Get(), dsrv.Get(),
                                      gr) ||
            !write_pair("wave2_god_rays_warp.png", download(gpu, tex.Get())))
            return 1;
    }
    {
        wave2::PostFxExt vf{};
        vf.flags = wave2::kPfx2FocusPeaking | wave2::kPfx2Zebras;
        vf.peaking_color = 0; // Cyan
        vf.focus_distance = 320.0f;
        vf.focus_band = 0.22f;
        vf.peaking_strength = 0.95f;
        vf.zebra_threshold = 0.88f;
        auto tex = upload(gpu, src, w, h);
        if (!renderer.render_viewfinder(gpu.device.Get(), gpu.context.Get(), tex.Get(), dsrv.Get(),
                                        vf) ||
            !write_pair("wave2_viewfinder_warp.png", download(gpu, tex.Get())))
            return 1;
    }
    std::printf("Wave 2 DX11 WARP renders saved to %s\n", out_dir);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if ((argc == 4 || argc == 5) && std::strcmp(argv[1], "--render-sample") == 0)
        return render_sample(argv[2], argv[3], argc == 5 ? argv[4] : "cinema");
    if (argc == 3 && std::strcmp(argv[1], "--reference-luts") == 0)
        return reference_luts(argv[2]);
    if (argc == 3 && std::strcmp(argv[1], "--capture-wave2") == 0)
        return capture_wave2_renders(argv[2]);
    parser_tests();
    basename_tests();
    preset_tests();
    wire_tests();
    gpu_tests();
    device_sentinel_tests();
    if (failures) {
        std::printf("%d Post-FX check(s) failed.\n", failures);
        return 1;
    }
    std::printf("Post-FX: .cube parser, presets, file rules, DLYPFX01 wire and the WARP shader "
                "stages passed.\n");
    return 0;
}
