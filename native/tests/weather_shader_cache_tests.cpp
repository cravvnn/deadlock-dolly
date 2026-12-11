// Weather shader cache: canonical keys, the embedded DXBC table, the disk cache and its
// corruption handling, parallel precompiles, the env permutation selection, startup timing,
// the noise volume cache and the map grid's atomic save and parallel passes.

#include "dolly_atmosphere_dx11.hpp"
#include "dolly_env_render_dx11.hpp"
#include "dolly_lens_rain_dx11.hpp"
#include "dolly_map_grid.hpp"
#include "dolly_precip_dx11.hpp"
#include "dolly_shader_cache.hpp"
#include "dolly_weather_view_dx11.hpp"
#include "dolly_wind_fluid_dx11.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
namespace sh = dolly::shaders;

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #expr);                         \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

namespace {

using Key = std::array<uint8_t, 32>;

Key key_of(const sh::ShaderRequest& r, uint32_t abi = sh::kShaderCacheAbiVersion) {
    Key k{};
    CHECK(sh::compute_key(r, k.data(), abi));
    return k;
}

double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

std::vector<fs::path> files_in(const fs::path& dir, const wchar_t* ext) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ext)
            out.push_back(it->path());
    return out;
}

std::vector<uint8_t> read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write_file(const fs::path& p, const std::vector<uint8_t>& bytes) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

// A small pixel shader; `nonce` makes its key unique to this run.
const char kTestShader[] = "cbuffer C : register(b0) { float4 tint; };\n"
                           "float4 main(float4 pos : SV_Position) : SV_Target {\n"
                           "    return tint * (TEST_NONCE + 1.0) + pos.xyxy * 0.0;\n"
                           "}\n";

struct TestShader {
    std::string nonce;
    sh::ShaderMacro macro{};
    sh::ShaderRequest request;
    explicit TestShader(std::string value) : nonce(std::move(value)) {
        macro = {"TEST_NONCE", nonce.c_str()};
        request.source_name = "cache_test.hlsl";
        request.source_utf8 = kTestShader;
        request.source_bytes = sizeof(kTestShader) - 1;
        request.entry_point = "main";
        request.target = "ps_5_0";
        request.defines = &macro;
        request.define_count = 1;
        request.compile_flags = sh::kFlagsO3;
    }
    TestShader(const TestShader&) = delete;
};

// The disk entry's file name: SHA-256 over (key, compiler version, "DISK"), each with a
// uint32 length prefix (dolly_shader_cache_win.cpp disk_key).
fs::path disk_entry(const fs::path& dir, const Key& key) {
    std::vector<uint8_t> buf;
    const auto field = [&](const void* data, uint32_t n) {
        const auto* b = static_cast<const uint8_t*>(data);
        buf.insert(buf.end(), reinterpret_cast<const uint8_t*>(&n),
                   reinterpret_cast<const uint8_t*>(&n) + 4);
        buf.insert(buf.end(), b, b + n);
    };
    const uint64_t ver = sh::compiler_version();
    field(key.data(), 32);
    field(&ver, 8);
    field("DISK", 4);
    uint8_t name[32];
    CHECK(sh::sha256(buf.data(), buf.size(), name));
    char hex[65];
    for (int i = 0; i < 32; ++i)
        std::snprintf(hex + i * 2, 3, "%02x", name[i]);
    return dir / (std::string(hex) + ".dxbc");
}

bool create_any(ID3D11Device* device, const char* target, const void* data, size_t size) {
    if (std::strncmp(target, "vs_", 3) == 0) {
        ComPtr<ID3D11VertexShader> vs;
        return SUCCEEDED(device->CreateVertexShader(data, size, nullptr, &vs));
    }
    if (std::strncmp(target, "ps_", 3) == 0) {
        ComPtr<ID3D11PixelShader> ps;
        return SUCCEEDED(device->CreatePixelShader(data, size, nullptr, &ps));
    }
    ComPtr<ID3D11ComputeShader> cs;
    return SUCCEEDED(device->CreateComputeShader(data, size, nullptr, &cs));
}

dolly::map_grid::MapGrid make_grid(uint32_t n) {
    dolly::map_grid::MapGrid g;
    g.width = g.height = n;
    g.cell_units = 32.0f;
    g.origin_x = g.origin_y = -0.5f * n * g.cell_units;
    g.span_units = n * g.cell_units;
    const size_t total = size_t(n) * n;
    g.tops.assign(total, 0.0f);
    g.street_z.assign(total, 0.0f);
    g.air_map.assign(total, 127u);
    g.roof_cover.assign(total, 0u);
    g.floor_z.assign(total, {0.0f, dolly::map_grid::kNoFloorZ, dolly::map_grid::kNoFloorZ,
                             dolly::map_grid::kNoFloorZ});
    g.floor_slab_count.assign(total, 1u);
    // A few buildings and a raised deck so the passes have something to do.
    std::mt19937 rng(7);
    for (int b = 0; b < 24; ++b) {
        const uint32_t x0 = rng() % (n - 8), y0 = rng() % (n - 8), w = 2 + rng() % 6, h = 2 + rng() % 6;
        const float top = 100.0f + float(rng() % 400);
        for (uint32_t y = y0; y < y0 + h; ++y)
            for (uint32_t x = x0; x < x0 + w; ++x) {
                const size_t i = size_t(y) * n + x;
                g.air_map[i] = 255u;
                g.tops[i] = top;
                g.roof_cover[i] = 255u;
            }
    }
    for (uint32_t y = n / 3; y < n / 3 + 6; ++y)
        for (uint32_t x = 4; x < n - 4; ++x) {
            const size_t i = size_t(y) * n + x;
            g.floor_z[i][1] = g.floor_z[i][0];
            g.floor_z[i][0] = 160.0f;
            g.floor_slab_count[i] = 2u;
        }
    return g;
}

} // namespace

int main() {
    // Isolated disk cache for the whole run.
    const fs::path root = fs::temp_directory_path() /
                          ("dolly_shader_cache_test_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    CHECK(SetEnvironmentVariableW(L"DOLLY_SHADER_CACHE_DIR", root.c_str()));
    CHECK(sh::disk_cache_directory() == root);

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &device, nullptr, &ctx)));

    // 1) Startup from the embedded table: every weather-stack request, precompiled the way
    //    the runtime's prep worker does it, then every renderer created. No D3DCompile.
    {
        const sh::CacheStats before = sh::cache_stats();
        const auto t0 = std::chrono::steady_clock::now();
        dolly::env::EnvRendererDX11::precompile();
        dolly::env::WindFluidSolverDX11::precompile();
        dolly::env::PrecipitationRendererDX11::precompile();
        dolly::env::GpuViewBuilderDX11::precompile();
        atmosphere::RendererDX11::precompile();
        lens_rain::Renderer::precompile();
        const double prep_ms = ms_since(t0);
        const auto t_noise = std::chrono::steady_clock::now();
        dolly::env::WindFluidSolverDX11::precompute_gust_noise();
        const double noise_cold_ms = ms_since(t_noise);
        const auto t1 = std::chrono::steady_clock::now();
        std::string err;
        dolly::env::EnvRendererDX11 env;
        dolly::env::WindFluidSolverDX11 fluid;
        dolly::env::PrecipitationRendererDX11 precip;
        dolly::env::GpuViewBuilderDX11 view;
        atmosphere::RendererDX11 atmo;
        CHECK(env.initialize(device.Get(), &err));
        CHECK(fluid.initialize(device.Get(), &err));
        CHECK(precip.initialize(device.Get(), &err));
        CHECK(view.initialize(device.Get(), &err));
        CHECK(atmo.initialize(device.Get(), &err));
        // The lens renderer builds its shaders on first draw; create them here the same way.
        const char* lens[4][2] = {
            {"WaterVS", "vs_5_0"}, {"WaterPS", "ps_5_0"}, {"CompositeVS", "vs_5_0"}, {"CompositePS", "ps_5_0"}};
        for (auto& l : lens) {
            sh::Bytecode bc;
            CHECK(sh::acquire_shader_bytecode(
                sh::make_request(sh::Source::LensRain, l[0], l[1], sh::kFlagsO3), bc, &err));
            CHECK(bc.origin == sh::BytecodeOrigin::Embedded);
            CHECK(create_any(device.Get(), l[1], bc.data, bc.size));
        }
        const double init_ms = ms_since(t1);
        const sh::CacheStats after = sh::cache_stats();
        size_t count = 0;
        const sh::EmbeddedBlob* blobs = sh::embedded_blobs(&count);
        std::printf("weather startup from embedded DXBC: precompile %.2f ms, create all %.2f ms "
                    "(%zu blobs, %llu unpacked, %llu D3DCompile); 64^3 noise cold %.1f ms\n",
                    prep_ms, init_ms, count,
                    static_cast<unsigned long long>(after.embedded_hits - before.embedded_hits),
                    static_cast<unsigned long long>(after.compiles - before.compiles), noise_cold_ms);
        CHECK(count == 37);
        CHECK(after.compiles == before.compiles);              // nothing compiled
        CHECK(after.embedded_hits - before.embedded_hits == 37); // each unpacked once
        CHECK(after.disk_hits == before.disk_hits);
        CHECK(prep_ms + init_ms < 2000.0); // generous: WARP creates the shaders here
        // Every blob is DXBC, sorted by key, and creates its shader.
        for (size_t i = 0; i < count; ++i) {
            const sh::EmbeddedBlob& b = blobs[i];
            CHECK(sh::find_embedded(b.key_sha256) == &b);
            if (i > 0)
                CHECK(std::memcmp(blobs[i - 1].key_sha256, b.key_sha256, 32) < 0);
            CHECK(b.size >= 32 && b.stored_size > 0 && b.stored_size <= b.size);
            if (!b.packed)
                CHECK(std::memcmp(b.data, "DXBC", 4) == 0);
        }
        // Reclaim / a new device: creating everything again takes only the creates.
        const auto t2 = std::chrono::steady_clock::now();
        env.shutdown();
        fluid.shutdown();
        CHECK(env.initialize(device.Get(), &err));
        CHECK(fluid.initialize(device.Get(), &err));
        std::printf("weather re-create after reclaim: %.2f ms\n", ms_since(t2));
        CHECK(sh::cache_stats().compiles == before.compiles);
        // Precipitation test looks compile on first use only.
        const char look0[] = "0";
        const sh::ShaderMacro m{"LOOK", look0};
        Key k0 = key_of(sh::make_request(sh::Source::Precip, "PrecipPS", "ps_5_0",
                                         sh::kFlagsStrictO3, &m, 1));
        CHECK(sh::find_embedded(k0.data()) == nullptr);
        const sh::ShaderMacro m3{"LOOK", "3"};
        Key k3 = key_of(sh::make_request(sh::Source::Precip, "PrecipPS", "ps_5_0",
                                         sh::kFlagsStrictO3, &m3, 1));
        CHECK(sh::find_embedded(k3.data()) != nullptr);
        // The sources compiled in are the canonical ones.
        for (uint32_t s = 0; s < uint32_t(sh::Source::Count); ++s) {
            const sh::HlslSource& src = sh::hlsl_source(sh::Source(s));
            uint8_t digest[32];
            CHECK(src.size > 0 && std::strlen(src.text) == src.size);
            CHECK(sh::sha256(src.text, src.size, digest) && std::memcmp(digest, src.sha256, 32) == 0);
            CHECK(std::strchr(src.text, '\r') == nullptr);
        }
    }

    // 2) Canonical keys: define order does not matter; every field does.
    {
        const sh::ShaderMacro ab[2] = {{"A", "1"}, {"B", "2"}};
        const sh::ShaderMacro ba[2] = {{"B", "2"}, {"A", "1"}};
        const sh::ShaderMacro ab3[2] = {{"A", "1"}, {"B", "3"}};
        const sh::ShaderMacro nullv[1] = {{"A", nullptr}};
        const sh::ShaderMacro emptyv[1] = {{"A", ""}};
        const auto base = [&](const sh::ShaderMacro* d, uint32_t n) {
            return sh::make_request(sh::Source::EnvRender, "EnvHalfPS", "ps_5_0",
                                    sh::kFlagsStrictO3, d, n);
        };
        const Key k = key_of(base(ab, 2));
        CHECK(key_of(base(ba, 2)) == k);
        CHECK(key_of(base(ab3, 2)) != k);
        CHECK(key_of(base(nullv, 1)) == key_of(base(emptyv, 1)));
        CHECK(key_of(base(ab, 1)) != k);
        auto r = base(ab, 2);
        r.entry_point = "EnvCompositePS";
        CHECK(key_of(r) != k);
        r = base(ab, 2);
        r.target = "ps_5_1";
        CHECK(key_of(r) != k);
        r = base(ab, 2);
        r.compile_flags = sh::kFlagsO3;
        CHECK(key_of(r) != k);
        CHECK(key_of(base(ab, 2), sh::kShaderCacheAbiVersion + 1) != k);
        // One source byte.
        const sh::HlslSource& src = sh::hlsl_source(sh::Source::EnvRender);
        std::string text(src.text, src.size);
        r = base(ab, 2);
        r.source_sha256 = nullptr;
        r.source_utf8 = text.c_str();
        r.source_bytes = text.size();
        CHECK(key_of(r) == k); // computed digest equals the generated one
        text[text.size() / 2] ^= 1;
        r.source_utf8 = text.c_str();
        CHECK(key_of(r) != k);
        std::printf("canonical shader keys: order-independent defines, every field distinct\n");
    }

    // 3) Disk cache round trip, corruption fallback and the device-rejection retry.
    {
        const std::string nonce = std::to_string(GetTickCount64() % 100000) + ".25";
        TestShader t(nonce);
        const Key key = key_of(t.request);
        CHECK(sh::find_embedded(key.data()) == nullptr);
        sh::CacheStats s0 = sh::cache_stats();
        sh::Bytecode first;
        std::string err;
        CHECK(sh::acquire_shader_bytecode(t.request, first, &err));
        CHECK(first.origin == sh::BytecodeOrigin::RuntimeCompiled);
        CHECK(sh::cache_stats().compiles == s0.compiles + 1);
        const fs::path entry = disk_entry(root, key);
        CHECK(fs::is_regular_file(entry));
        CHECK(files_in(root, L".tmp").empty());
        const std::vector<uint8_t> dxbc(static_cast<const uint8_t*>(first.data),
                                        static_cast<const uint8_t*>(first.data) + first.size);
        // From memory, then (process cache cleared) from disk, byte for byte.
        sh::Bytecode again;
        CHECK(sh::acquire_shader_bytecode(t.request, again) &&
              again.origin == sh::BytecodeOrigin::RuntimeCompiled);
        sh::clear_process_cache();
        s0 = sh::cache_stats();
        CHECK(sh::acquire_shader_bytecode(t.request, again));
        CHECK(again.origin == sh::BytecodeOrigin::DiskCache);
        CHECK(sh::cache_stats().compiles == s0.compiles);
        CHECK(again.size == dxbc.size() && std::memcmp(again.data, dxbc.data(), dxbc.size()) == 0);

        const std::vector<uint8_t> good = read_file(entry);
        CHECK(good.size() == 88 + dxbc.size());
        const auto damaged_case = [&](const char* what, std::vector<uint8_t> bytes) {
            write_file(entry, bytes);
            sh::clear_process_cache();
            const sh::CacheStats before = sh::cache_stats();
            sh::Bytecode bc;
            std::string e;
            CHECK(sh::acquire_shader_bytecode(t.request, bc, &e));
            const sh::CacheStats after = sh::cache_stats();
            CHECK(bc.origin == sh::BytecodeOrigin::RuntimeCompiled);
            CHECK(after.disk_rejects == before.disk_rejects + 1);
            CHECK(after.compiles == before.compiles + 1);
            CHECK(bc.size == dxbc.size() && std::memcmp(bc.data, dxbc.data(), dxbc.size()) == 0);
            CHECK(read_file(entry) == good); // rewritten, valid
            CHECK(files_in(root, L".tmp").empty());
            std::printf("disk cache %s: deleted, recompiled, rewritten\n", what);
        };
        std::vector<uint8_t> flipped = good;
        flipped[88 + dxbc.size() / 2] ^= 0x40;
        damaged_case("payload byte flipped", flipped);
        damaged_case("truncated", std::vector<uint8_t>(good.begin(), good.begin() + good.size() / 2));
        std::vector<uint8_t> magic = good;
        magic[3] = 'X';
        damaged_case("bad magic", magic);
        std::vector<uint8_t> header_only(good.begin(), good.begin() + 40);
        damaged_case("header only", header_only);

        // An entry that passes every check but the device rejects: deleted, compiled afresh,
        // created on the retry.
        std::vector<uint8_t> bogus = good;
        for (size_t i = 88 + 4; i < bogus.size(); ++i)
            bogus[i] = uint8_t(i * 31u);
        CHECK(sh::sha256(bogus.data() + 88, bogus.size() - 88, bogus.data() + 56));
        write_file(entry, bogus);
        sh::clear_process_cache();
        const sh::CacheStats before = sh::cache_stats();
        sh::Bytecode probe;
        CHECK(sh::acquire_shader_bytecode(t.request, probe) &&
              probe.origin == sh::BytecodeOrigin::DiskCache);
        ComPtr<ID3D11PixelShader> ps;
        CHECK(sh::create_pixel_shader(device.Get(), t.request, &ps, &err) && ps);
        const sh::CacheStats after = sh::cache_stats();
        CHECK(after.create_retries == before.create_retries + 1);
        CHECK(after.compiles == before.compiles + 1);
        CHECK(read_file(entry) == good);
        std::printf("disk cache entry the device rejects: deleted, recompiled, created on retry\n");

        // With caching off nothing touches the disk, and the shader still compiles.
        CHECK(SetEnvironmentVariableW(L"DOLLY_SHADER_CACHE_DIR", L""));
        CHECK(sh::disk_cache_directory().empty());
        TestShader off(nonce + "1");
        const size_t files = files_in(root, L".dxbc").size();
        sh::Bytecode bc_off;
        CHECK(sh::acquire_shader_bytecode(off.request, bc_off) &&
              bc_off.origin == sh::BytecodeOrigin::RuntimeCompiled);
        CHECK(files_in(root, L".dxbc").size() == files);
        CHECK(SetEnvironmentVariableW(L"DOLLY_SHADER_CACHE_DIR", root.c_str()));
    }

    // 4) Parallel batch: 8 uncached requests compile once each, on several threads.
    {
        std::vector<std::unique_ptr<TestShader>> tests;
        std::vector<sh::ShaderRequest> requests;
        for (int i = 0; i < 8; ++i) {
            tests.push_back(std::make_unique<TestShader>(std::to_string(1000 + i) + "." +
                                                         std::to_string(GetTickCount64() % 997)));
            requests.push_back(tests.back()->request);
        }
        requests.push_back(requests[3]); // a duplicate compiles once
        const sh::CacheStats before = sh::cache_stats();
        const auto t0 = std::chrono::steady_clock::now();
        sh::precompile_batch(requests.data(), requests.size());
        const double batch_ms = ms_since(t0);
        const sh::CacheStats after = sh::cache_stats();
        CHECK(after.compiles == before.compiles + 8);
        CHECK(after.disk_writes == before.disk_writes + 8);
        for (const auto& r : requests) {
            sh::Bytecode bc;
            CHECK(sh::acquire_shader_bytecode(r, bc) && bc.origin == sh::BytecodeOrigin::RuntimeCompiled);
            CHECK(create_any(device.Get(), "ps_5_0", bc.data, bc.size));
        }
        CHECK(sh::cache_stats().compiles == after.compiles);
        // All embedded: returns at once, nothing compiled.
        const auto t1 = std::chrono::steady_clock::now();
        dolly::env::EnvRendererDX11::precompile();
        const double embedded_ms = ms_since(t1);
        CHECK(sh::cache_stats().compiles == after.compiles);
        std::printf("parallel precompile: 8 shaders in %.1f ms; all-embedded batch %.3f ms\n",
                    batch_ms, embedded_ms);
        CHECK(files_in(root, L".tmp").empty());
    }

    // 5) Permutation selection.
    {
        using dolly::env::AtmospherePreset;
        using dolly::env::EnvRenderParams;
        using dolly::env::EnvShaderSelection;
        const auto sel = [](AtmospherePreset preset, bool coating, float wet, uint32_t emitters,
                            bool standalone, bool trails, bool kickup) {
            EnvRenderParams p;
            p.preset = preset;
            p.intensity = preset == AtmospherePreset::Off ? 0.0f : 1.0f;
            p.enable_coating = coating;
            p.coating_strength = 0.4f;
            p.coating_growth = 1.0f;
            p.wet_ground = wet;
            p.enable_emitter_plumes = emitters > 0;
            p.standalone_plumes = standalone;
            p.hero_trails = trails;
            p.hero_kickup = kickup;
            return dolly::env::select_env_shaders(p, emitters, trails);
        };
        struct Case {
            const char* name;
            EnvShaderSelection got;
            int composite, half, bake;
            bool needs_bake;
        };
        const Case cases[] = {
            {"off", sel(AtmospherePreset::Off, false, 0.0f, 0, false, false, false), 0xFF, 0, 0, false},
            {"wet ground alone", sel(AtmospherePreset::Off, false, 0.5f, 0, false, false, false), 0, 0, 0, false},
            {"wet ground splashes", sel(AtmospherePreset::Off, false, 0.5f, 0, false, true, true), 3, 1, 0, false},
            {"haze only", sel(AtmospherePreset::Sandstorm, false, 0.0f, 0, false, false, false), 1, 0, 0, true},
            {"snow coat", sel(AtmospherePreset::Snow, true, 0.0f, 0, false, false, false), 2, 0, 0, true},
            {"snow coat + trails", sel(AtmospherePreset::Snow, true, 0.0f, 0, false, true, true), 2, 1, 0, true},
            {"snow trails no kick", sel(AtmospherePreset::Snow, true, 0.0f, 0, false, true, false), 2, 0, 0, true},
            {"rain", sel(AtmospherePreset::Rain, true, 0.0f, 0, false, false, false), 3, 0, 0, true},
            {"haze + wet", sel(AtmospherePreset::GroundFog, false, 0.5f, 0, false, false, false), 3, 0, 0, true},
            {"snow + wet", sel(AtmospherePreset::Snow, true, 0.5f, 0, false, false, false), 4, 0, 0, true},
            {"stage plumes", sel(AtmospherePreset::Off, false, 0.0f, 2, true, false, false), 5, 2, 1, true},
            {"plumes not standalone", sel(AtmospherePreset::Off, false, 0.0f, 2, false, false, false), 0xFF, 0, 0, false},
            {"sand + plumes", sel(AtmospherePreset::Sandstorm, true, 0.0f, 2, false, false, false), 6, 2, 1, true},
            {"rain + plumes", sel(AtmospherePreset::Rain, true, 0.0f, 2, false, false, false), 7, 2, 1, true},
            {"full", sel(AtmospherePreset::Snow, true, 0.5f, 2, false, true, true), 8, 3, 1, true},
        };
        for (const Case& c : cases) {
            if (c.got.composite_index != c.composite || c.got.half_index != c.half ||
                c.got.sun_bake_index != c.bake || c.got.needs_sun_bake != c.needs_bake) {
                std::fprintf(stderr, "selection %s: got %d/%d/%d/%d\n", c.name,
                             c.got.composite_index, c.got.half_index, c.got.sun_bake_index,
                             int(c.got.needs_sun_bake));
                CHECK(false);
            }
        }
        // Exhaustive: every preset x coating x wet x plumes x trails x kick-up stays in range,
        // plumes always come with the air march, and the passthrough means nothing at all.
        const AtmospherePreset presets[] = {AtmospherePreset::Off,      AtmospherePreset::Sandstorm,
                                            AtmospherePreset::DustHaze, AtmospherePreset::GroundFog,
                                            AtmospherePreset::AshEmbers, AtmospherePreset::Rain,
                                            AtmospherePreset::Snow};
        int combos = 0;
        for (AtmospherePreset preset : presets)
            for (int coat = 0; coat < 2; ++coat)
                for (int wet = 0; wet < 2; ++wet)
                    for (int plumes = 0; plumes < 2; ++plumes)
                        for (int standalone = 0; standalone < 2; ++standalone)
                            for (int trails = 0; trails < 2; ++trails)
                                for (int kick = 0; kick < 2; ++kick) {
                                    const EnvShaderSelection s =
                                        sel(preset, coat, wet ? 0.5f : 0.0f, plumes ? 3u : 0u,
                                            standalone, trails, kick);
                                    ++combos;
                                    CHECK(s.composite_index < 9 || s.composite_index == 0xFF);
                                    CHECK(s.half_index < 4 && s.sun_bake_index < 2);
                                    const bool has_plumes = s.sun_bake_index == 1;
                                    CHECK(has_plumes == ((s.half_index & 2) != 0));
                                    if (has_plumes)
                                        CHECK(s.composite_index >= 5 && s.composite_index <= 8);
                                    if (s.composite_index == 0xFF)
                                        CHECK(!wet && !s.needs_sun_bake && s.half_index == 0);
                                    if (s.composite_index == 0)
                                        CHECK(!s.needs_sun_bake && preset == AtmospherePreset::Off);
                                    if (preset != AtmospherePreset::Off)
                                        CHECK(s.needs_sun_bake && s.composite_index >= 1);
                                }
        std::printf("permutation selection: %zu named cases, %d combinations in range\n",
                    sizeof(cases) / sizeof(cases[0]), combos);
    }

    // 6) The noise volume: its digest, built once per process, kept on disk.
    {
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<uint8_t> fresh = dolly::env::generate_gust_noise_volume(64);
        const double gen_ms = ms_since(t0);
        uint8_t digest[32];
        CHECK(sh::sha256(fresh.data(), fresh.size(), digest));
        if (std::memcmp(digest, dolly::env::gust_noise_64_sha256(), 32) != 0) {
            std::fprintf(stderr, "gust noise digest:");
            for (uint8_t b : digest)
                std::fprintf(stderr, " %u,", b);
            std::fprintf(stderr, "\n");
            CHECK(false);
        }
        const auto vol = dolly::env::gust_noise_volume_64();
        CHECK(vol && *vol == fresh && dolly::env::gust_noise_volume_64() == vol);
        const fs::path file = root / "gust_noise_64_v1.bin";
        CHECK(fs::is_regular_file(file) && read_file(file) == fresh);
        std::printf("64^3 gust noise: parallel generation %.1f ms, cached on disk\n", gen_ms);
    }

    // 7) Map grid: atomic cache save, and the parallel passes match one thread exactly.
    {
        const auto grid = make_grid(160);
        CHECK(grid.valid());
        const fs::path cache = root / "grids" / "test_160.dmapgrid";
        std::string err;
        CHECK(dolly::map_grid::save_map_grid_cache(cache, grid, 0x1234u, &err));
        CHECK(dolly::map_grid::save_map_grid_cache(cache, grid, 0x1234u, &err)); // replaces
        CHECK(files_in(cache.parent_path(), L".tmp").empty());
        dolly::map_grid::MapGrid loaded;
        uint64_t fp = 0;
        CHECK(dolly::map_grid::load_map_grid_cache(cache, loaded, &fp, &err));
        CHECK(fp == 0x1234u && loaded.width == grid.width && loaded.air_map == grid.air_map &&
              loaded.roof_cover == grid.roof_cover &&
              loaded.floor_slab_count == grid.floor_slab_count);

        std::mt19937 rng(42);
        std::uniform_real_distribution<float> h(-20.0f, 400.0f);
        const uint32_t w = 300, hgt = 217;
        std::vector<std::array<float, dolly::map_grid::kFloorLayers>> floors(size_t(w) * hgt),
            nav(size_t(w) * hgt);
        for (size_t i = 0; i < floors.size(); ++i)
            for (int l = 0; l < dolly::map_grid::kFloorLayers; ++l) {
                floors[i][l] = (rng() % 3) ? h(rng) : dolly::map_grid::kNoFloorZ;
                nav[i][l] = (rng() % 4) ? dolly::map_grid::kNoFloorZ : h(rng);
            }
        auto one = floors, many = floors;
        dolly::map_grid::refine_floors_with_nav(one, nav, w, hgt, 16.0f, 1);
        dolly::map_grid::refine_floors_with_nav(many, nav, w, hgt, 16.0f, 7);
        CHECK(one.size() == many.size() &&
              std::memcmp(one.data(), many.data(), one.size() * sizeof(one[0])) == 0);
        CHECK(std::memcmp(one.data(), floors.data(), one.size() * sizeof(one[0])) != 0);

        const auto d1 = dolly::map_grid::bake_drift_potential(grid, 0.6f, 0.8f, 0.7f, 256, 1);
        const auto d8 = dolly::map_grid::bake_drift_potential(grid, 0.6f, 0.8f, 0.7f, 256, 8);
        const auto d0 = dolly::map_grid::bake_drift_potential(grid, 0.6f, 0.8f, 0.7f, 256);
        CHECK(d1.size() == 256u * 256u && d1 == d8 && d1 == d0);
        std::printf("map grid: atomic cache save, nav refine and drift bake identical on 1 and "
                    "many threads\n");
    }

    fs::remove_all(root, ec);
    std::printf("weather shader cache tests passed\n");
    return 0;
}
