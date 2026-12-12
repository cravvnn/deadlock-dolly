// DX11 Screen-Space Volumetric Sandstorm / Ground-Fog Raymarch & Surface Coating Pass.
//
// Adapted from Wockstajit/SourceMVM under the MIT License:
//   Copyright (c) 2021 advancedfx.org
//   Copyright (c) 2026 Wockstajit (SOURCE:MVM)
// Depth-based edge-preserving normal reconstruction follows Turanszki (2019) /
// atyuwen (2021) as adapted in SourceMVM EnvironmentCoatingShaders.h.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.

#include "dolly_env_render_dx11.hpp"

#include "dolly_shader_cache.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dolly::env {
using Microsoft::WRL::ComPtr;

namespace {

// The HLSL lives in native/shaders/dolly_env_render.hlsl (embedded at build time).

struct EmitterGPU {
    float pos_radius[4];
    float dir_speed[4];
    float color_density[4];
    float cone_height_active[4];
};

struct FogVolumeGPU {
    float center_shape[4];     // xyz world center, w = 0 (box) or 1 (sphere)
    float axis_x_density[4];   // xyz orthonormal local X, w = density * active_weight
    float axis_y_edge[4];      // xyz orthonormal local Y, w = edge_falloff
    float axis_z_height[4];    // xyz orthonormal local Z, w = height_falloff
    float half_extents_pad[4]; // xyz scaled half-extents, w = bounding radius
    float color_pad[4];        // rgb scatter albedo, w = reserved
};

struct FogLightGPU {
    float pos_radius[4];      // xyz world position, w = radius
    float color_intensity[4]; // rgb tint, w = intensity
};

struct EnvConstants {
    float inv_view_proj[16];
    float view_proj[16];
    float camera_pos[4];
    float screen_info[4];
    float grid_window[4];
    float wind_time[4];
    float style_a[4];
    float style_b[4];
    float sun_dir[4];
    float sun_color[4];
    float ambient_color[4];
    float thin_color[4];
    float dense_color[4];
    float coating_info[4];
    float volume_bounds[4];
    float floor_decode[4];
    float net_info[4];
    float trail_info[4];
    float quality_info[4];
    EmitterGPU emitters[kMaxFluidEmitters];
    float heroes[EnvRenderParams::kMaxCoatingHeroes][4];
    float wet_info[4];
    float ripples[kMaxFootRipples][4];
    float ripple_style[kMaxFootRipples][4];
    float fog_info[4]; // x fog volume count, y stage scatter light count, zw reserved
    FogVolumeGPU fog_volumes[fog::kMaxFogVolumes];
    FogLightGPU fog_lights[fog::kMaxFogScatterLights];
};
static_assert(sizeof(EnvConstants) % 16 == 0, "EnvConstants must be 16-byte aligned");

void preset_colors(AtmospherePreset preset, float thin[3], float dense[3]) noexcept {
    switch (preset) {
    case AtmospherePreset::Sandstorm:
        thin[0] = 0.78f;
        thin[1] = 0.62f;
        thin[2] = 0.40f;
        dense[0] = 0.94f;
        dense[1] = 0.79f;
        dense[2] = 0.54f;
        break;
    case AtmospherePreset::DustHaze:
        thin[0] = 0.70f;
        thin[1] = 0.62f;
        thin[2] = 0.48f;
        dense[0] = 0.84f;
        dense[1] = 0.75f;
        dense[2] = 0.60f;
        break;
    case AtmospherePreset::GroundFog:
        thin[0] = 0.74f;
        thin[1] = 0.80f;
        thin[2] = 0.86f;
        dense[0] = 0.90f;
        dense[1] = 0.93f;
        dense[2] = 0.96f;
        break;
    case AtmospherePreset::AshEmbers:
        thin[0] = 0.28f;
        thin[1] = 0.26f;
        thin[2] = 0.25f;
        dense[0] = 0.56f;
        dense[1] = 0.50f;
        dense[2] = 0.45f;
        break;
    case AtmospherePreset::Rain:
        thin[0] = 0.44f;
        thin[1] = 0.47f;
        thin[2] = 0.52f;
        dense[0] = 0.82f;
        dense[1] = 0.85f;
        dense[2] = 0.90f;
        break;
    case AtmospherePreset::Snow:
        thin[0] = 0.82f;
        thin[1] = 0.84f;
        thin[2] = 0.88f;
        dense[0] = 0.97f;
        dense[1] = 0.98f;
        dense[2] = 0.99f;
        break;
    default:
        thin[0] = thin[1] = thin[2] = 0.0f;
        dense[0] = dense[1] = dense[2] = 0.0f;
        break;
    }
}

} // namespace

struct EnvRendererDX11::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11VertexShader> vs;
    // Every specialization, created up front so switching weather never compiles.
    ComPtr<ID3D11PixelShader> composite_ps[kEnvCompositePermutations];
    ComPtr<ID3D11PixelShader> half_ps[kEnvHalfPermutations];
    ComPtr<ID3D11ComputeShader> bake_cs[kEnvSunBakePermutations];
    ComPtr<ID3D11Texture2D> half_tex;
    ComPtr<ID3D11RenderTargetView> half_rtv;
    ComPtr<ID3D11ShaderResourceView> half_srv;
    uint32_t half_w = 0, half_h = 0;
    ComPtr<ID3D11Texture3D> sun_bake;
    ComPtr<ID3D11ShaderResourceView> sun_bake_srv;
    ComPtr<ID3D11UnorderedAccessView> sun_bake_uav;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> linear_clamp;
    ComPtr<ID3D11SamplerState> linear_wrap;
    ComPtr<ID3D11RasterizerState> rs_state;
    ComPtr<ID3D11DepthStencilState> ds_state;
    ComPtr<ID3D11BlendState> blend_state;
    ComPtr<ID3D11Texture2D> drift_tex;
    ComPtr<ID3D11ShaderResourceView> drift_srv;
    ComPtr<ID3D11Texture2D> reach_tex;
    ComPtr<ID3D11ShaderResourceView> reach_srv;
    // Hero trails: the recorded segments and the per-frame trail map they are stamped into.
    ComPtr<ID3D11VertexShader> trail_vs;
    ComPtr<ID3D11PixelShader> trail_ps;
    ComPtr<ID3D11BlendState> trail_blend;
    ComPtr<ID3D11Texture2D> trail_tex;
    ComPtr<ID3D11RenderTargetView> trail_rtv;
    ComPtr<ID3D11ShaderResourceView> trail_srv;
    ComPtr<ID3D11Texture2D> kick_tex;
    ComPtr<ID3D11RenderTargetView> kick_rtv;
    ComPtr<ID3D11ShaderResourceView> kick_srv;
    // The coarse kick maps (the latest kick near each 32 u and each 256 u cell) and the
    // passes that build them from the kick map.
    ComPtr<ID3D11PixelShader> kick_pool_ps, kick_far_ps;
    ComPtr<ID3D11Texture2D> kick_near_tex, kick_far_tex;
    ComPtr<ID3D11RenderTargetView> kick_near_rtv, kick_far_rtv;
    ComPtr<ID3D11ShaderResourceView> kick_near_srv, kick_far_srv;
    ComPtr<ID3D11Buffer> trail_buf;
    ComPtr<ID3D11ShaderResourceView> trail_buf_srv;
    uint32_t trail_count = 0;
    uint32_t trail_capacity = 0; // segments the buffer holds; trail_count are in use
    // The footstep segments among the trails (is_footstep), sorted by time_b: the wet
    // ground's ripple rings come from here.
    std::vector<TrailSegment> steps;
    std::array<fog::FogVolume, fog::kMaxFogVolumes> fog_volumes{};
    uint32_t fog_volume_count = 0;
    std::array<fog::StageLightScatter, fog::kMaxFogScatterLights> fog_lights{};
    uint32_t fog_light_count = 0;
    bool forced = false;
    EnvShaderSelection forced_selection{};
    EnvShaderSelection last_selection{};
    bool initialized = false;
};

namespace {
constexpr UINT kTrailTexels = 1024; // matches kTrailTexels in the shader
constexpr UINT kKickCells = 64;     // matches kKickCells in the shader
constexpr UINT kKickFarCells = 8;   // matches kKickFarCells in the shader

// The shaders' requests (native/shaders/dolly_env_render.hlsl). Each is embedded at build time
// (tools/compile_weather_shaders.py builds the same list); a request that is not is compiled
// once per process by dolly_shader_cache, which precompile() runs on a worker thread.
using shaders::ShaderMacro;
using shaders::ShaderRequest;
constexpr uint32_t kEnvFlags = shaders::kFlagsStrictO3;
const ShaderMacro kCompositeDefines[kEnvCompositePermutations][4] = {
    {{"ENV_COAT_SOLID", "0"}, {"ENV_COAT_WET", "1"}, {"ENV_AIR_VOL", "0"}, {"ENV_PLUMES", "0"}},
    {{"ENV_COAT_SOLID", "0"}, {"ENV_COAT_WET", "0"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "0"}},
    {{"ENV_COAT_SOLID", "1"}, {"ENV_COAT_WET", "0"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "0"}},
    {{"ENV_COAT_SOLID", "0"}, {"ENV_COAT_WET", "1"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "0"}},
    {{"ENV_COAT_SOLID", "1"}, {"ENV_COAT_WET", "1"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "0"}},
    {{"ENV_COAT_SOLID", "0"}, {"ENV_COAT_WET", "0"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "1"}},
    {{"ENV_COAT_SOLID", "1"}, {"ENV_COAT_WET", "0"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "1"}},
    {{"ENV_COAT_SOLID", "0"}, {"ENV_COAT_WET", "1"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "1"}},
    {{"ENV_COAT_SOLID", "1"}, {"ENV_COAT_WET", "1"}, {"ENV_AIR_VOL", "1"}, {"ENV_PLUMES", "1"}},
};
const ShaderMacro kHalfDefines[kEnvHalfPermutations][2] = {
    {{"ENV_PLUMES", "0"}, {"ENV_KICKUP", "0"}},
    {{"ENV_PLUMES", "0"}, {"ENV_KICKUP", "1"}},
    {{"ENV_PLUMES", "1"}, {"ENV_KICKUP", "0"}},
    {{"ENV_PLUMES", "1"}, {"ENV_KICKUP", "1"}},
};
const ShaderMacro kBakeDefines[kEnvSunBakePermutations][1] = {{{"ENV_PLUMES", "0"}},
                                                             {{"ENV_PLUMES", "1"}}};

ShaderRequest env_request(const char* entry, const char* target, const ShaderMacro* defines = nullptr,
                          uint32_t count = 0) {
    return shaders::make_request(shaders::Source::EnvRender, entry, target, kEnvFlags, defines,
                                 count);
}
ShaderRequest composite_request(uint32_t i) {
    return env_request("EnvCompositePS", "ps_5_0", kCompositeDefines[i], 4);
}
ShaderRequest half_request(uint32_t i) {
    return env_request("EnvHalfPS", "ps_5_0", kHalfDefines[i], 2);
}
ShaderRequest bake_request(uint32_t i) {
    return env_request("BakeSunCS", "cs_5_0", kBakeDefines[i], 1);
}

std::vector<ShaderRequest> env_requests() {
    std::vector<ShaderRequest> out;
    out.push_back(env_request("FullscreenVS", "vs_5_0"));
    for (uint32_t i = 0; i < kEnvCompositePermutations; ++i)
        out.push_back(composite_request(i));
    for (uint32_t i = 0; i < kEnvHalfPermutations; ++i)
        out.push_back(half_request(i));
    for (uint32_t i = 0; i < kEnvSunBakePermutations; ++i)
        out.push_back(bake_request(i));
    out.push_back(env_request("TrailStampVS", "vs_5_0"));
    out.push_back(env_request("TrailStampPS", "ps_5_0"));
    out.push_back(env_request("KickPoolPS", "ps_5_0"));
    out.push_back(env_request("KickFarPS", "ps_5_0"));
    return out;
}

std::atomic<bool> gEnvPrecompiled{false};
} // namespace

void EnvRendererDX11::precompile() noexcept {
    try {
        const auto requests = env_requests();
        shaders::precompile_batch(requests.data(), requests.size());
    } catch (...) {
    }
    gEnvPrecompiled.store(true);
}

bool EnvRendererDX11::precompiled() noexcept {
    return gEnvPrecompiled.load();
}

EnvShaderSelection select_env_shaders(const EnvRenderParams& params, uint32_t emitter_count,
                                      bool has_trails_gpu,
                                      uint32_t fog_volume_count) noexcept {
    const bool weather_marches =
        params.preset != AtmospherePreset::Off && params.intensity > 0.001f;
    const uint32_t clamped_emitters = (params.enable_emitter_plumes && emitter_count > 0)
                                          ? std::min(emitter_count, kMaxFluidEmitters)
                                          : 0u;
    const uint32_t clamped_fog = std::min(fog_volume_count, fog::kMaxFogVolumes);
    const bool plumes =
        (clamped_emitters > 0 && (weather_marches || params.standalone_plumes)) ||
        clamped_fog > 0;
    // The shader's coat test: styleB.y * coatingInfo.x > 0.001 with sunDir.w (enable_coating).
    const float coat = params.enable_coating ? std::clamp(params.coating_strength, 0.0f, 1.0f) *
                                                   std::clamp(params.coating_growth, 0.0f, 1.0f)
                                             : 0.0f;
    const float wet = effective_wet_ground(params);
    const bool rain = params.preset == AtmospherePreset::Rain;
    const bool coat_solid = weather_marches && coat > 0.001f && !rain;
    const bool coat_wet = (weather_marches && coat > 0.001f && rain) || wet > 0.0f;
    const bool covers = params.preset == AtmospherePreset::Snow ||
                        params.preset == AtmospherePreset::Sandstorm ||
                        params.preset == AtmospherePreset::DustHaze ||
                        params.preset == AtmospherePreset::AshEmbers;
    const bool trails = params.hero_trails && params.enable_coating && covers && has_trails_gpu;
    const bool splashes =
        wet > 0.0f && !covers && params.hero_trails && params.hero_kickup && has_trails_gpu;
    const bool kickup = (trails && params.hero_kickup) || splashes;
    const bool air = weather_marches || plumes || splashes;
    EnvShaderSelection sel;
    if (!coat_solid && !coat_wet && !air)
        sel.composite_index = kEnvPassthrough;
    else if (!air)
        sel.composite_index = 0; // coat_solid implies the weather marches: wet only
    else
        sel.composite_index =
            static_cast<uint8_t>(1 + (coat_solid ? 1 : 0) + (coat_wet ? 2 : 0) + (plumes ? 4 : 0));
    sel.half_index = static_cast<uint8_t>((plumes ? 2 : 0) | (kickup ? 1 : 0));
    sel.sun_bake_index = plumes ? 1 : 0;
    sel.needs_sun_bake = weather_marches || plumes;
    return sel;
}

EnvRendererDX11::EnvRendererDX11() : impl_(std::make_unique<Impl>()) {}
EnvRendererDX11::~EnvRendererDX11() = default;

bool EnvRendererDX11::initialize(ID3D11Device* device, std::string* out_error) {
    shutdown();
    if (!device) {
        if (out_error)
            *out_error = "null D3D11 device";
        return false;
    }
    impl_->device = device;

    std::string error;
    const auto fail = [&](const std::string& what) {
        if (out_error)
            *out_error = what;
        shutdown();
        return false;
    };
    if (!shaders::create_vertex_shader(device, env_request("FullscreenVS", "vs_5_0"),
                                       &impl_->vs, &error))
        return fail(error);
    for (uint32_t i = 0; i < kEnvCompositePermutations; ++i)
        if (!shaders::create_pixel_shader(device, composite_request(i), &impl_->composite_ps[i],
                                          &error))
            return fail(error);
    for (uint32_t i = 0; i < kEnvHalfPermutations; ++i)
        if (!shaders::create_pixel_shader(device, half_request(i), &impl_->half_ps[i], &error))
            return fail(error);
    for (uint32_t i = 0; i < kEnvSunBakePermutations; ++i)
        if (!shaders::create_compute_shader(device, bake_request(i), &impl_->bake_cs[i], &error))
            return fail(error);
    {
        // 256 x 256 map cells (the wind resolution) x 32 height slices of R16F.
        D3D11_TEXTURE3D_DESC td{};
        td.Width = 256;
        td.Height = 256;
        td.Depth = 32;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R16_FLOAT;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(device->CreateTexture3D(&td, nullptr, &impl_->sun_bake)) ||
            FAILED(device->CreateShaderResourceView(impl_->sun_bake.Get(), nullptr,
                                                    &impl_->sun_bake_srv)) ||
            FAILED(device->CreateUnorderedAccessView(impl_->sun_bake.Get(), nullptr,
                                                     &impl_->sun_bake_uav))) {
            if (out_error)
                *out_error = "failed to create the sun bake volume";
            shutdown();
            return false;
        }
    }

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(EnvConstants);
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(device->CreateBuffer(&cb, nullptr, &impl_->constants))) {
        if (out_error)
            *out_error = "CreateBuffer failed for EnvConstants";
        shutdown();
        return false;
    }

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device->CreateSamplerState(&sd, &impl_->linear_clamp))) {
        shutdown();
        return false;
    }
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    if (FAILED(device->CreateSamplerState(&sd, &impl_->linear_wrap))) {
        shutdown();
        return false;
    }

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    if (FAILED(device->CreateRasterizerState(&rd, &impl_->rs_state))) {
        shutdown();
        return false;
    }

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = FALSE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    if (FAILED(device->CreateDepthStencilState(&dd, &impl_->ds_state))) {
        shutdown();
        return false;
    }

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(device->CreateBlendState(&bd, &impl_->blend_state))) {
        shutdown();
        return false;
    }

    // Hero trails: stamp shaders, a MAX blend (order-independent, so deterministic), and
    // the trail map (latest trodden shot time per texel).
    {
        if (!shaders::create_vertex_shader(device, env_request("TrailStampVS", "vs_5_0"),
                                           &impl_->trail_vs, &error) ||
            !shaders::create_pixel_shader(device, env_request("TrailStampPS", "ps_5_0"),
                                          &impl_->trail_ps, &error))
            return fail("the trail stamp shaders: " + error);
        D3D11_BLEND_DESC tb{};
        auto& rt = tb.RenderTarget[0];
        rt.BlendEnable = TRUE;
        rt.SrcBlend = rt.DestBlend = D3D11_BLEND_ONE;
        rt.BlendOp = D3D11_BLEND_OP_MAX;
        rt.SrcBlendAlpha = rt.DestBlendAlpha = D3D11_BLEND_ONE;
        rt.BlendOpAlpha = D3D11_BLEND_OP_MAX;
        rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = td.Height = kTrailTexels;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateBlendState(&tb, &impl_->trail_blend)) ||
            FAILED(device->CreateTexture2D(&td, nullptr, &impl_->trail_tex)) ||
            FAILED(device->CreateRenderTargetView(impl_->trail_tex.Get(), nullptr,
                                                  &impl_->trail_rtv)) ||
            FAILED(device->CreateShaderResourceView(impl_->trail_tex.Get(), nullptr,
                                                    &impl_->trail_srv))) {
            if (out_error)
                *out_error = "failed to create the hero trail map";
            shutdown();
            return false;
        }
        td.Format = DXGI_FORMAT_R32_FLOAT;
        if (FAILED(device->CreateTexture2D(&td, nullptr, &impl_->kick_tex)) ||
            FAILED(device->CreateRenderTargetView(impl_->kick_tex.Get(), nullptr,
                                                  &impl_->kick_rtv)) ||
            FAILED(device->CreateShaderResourceView(impl_->kick_tex.Get(), nullptr,
                                                    &impl_->kick_srv))) {
            if (out_error)
                *out_error = "failed to create the kick-up map";
            shutdown();
            return false;
        }
        D3D11_TEXTURE2D_DESC fd = td;
        td.Width = td.Height = kKickCells;
        fd.Width = fd.Height = kKickFarCells;
        if (!shaders::create_pixel_shader(device, env_request("KickPoolPS", "ps_5_0"),
                                          &impl_->kick_pool_ps, &error) ||
            !shaders::create_pixel_shader(device, env_request("KickFarPS", "ps_5_0"),
                                          &impl_->kick_far_ps, &error))
            return fail("the kick-up pool shaders: " + error);
        if (FAILED(device->CreateTexture2D(&td, nullptr, &impl_->kick_near_tex)) ||
            FAILED(device->CreateRenderTargetView(impl_->kick_near_tex.Get(), nullptr,
                                                  &impl_->kick_near_rtv)) ||
            FAILED(device->CreateShaderResourceView(impl_->kick_near_tex.Get(), nullptr,
                                                    &impl_->kick_near_srv)) ||
            FAILED(device->CreateTexture2D(&fd, nullptr, &impl_->kick_far_tex)) ||
            FAILED(device->CreateRenderTargetView(impl_->kick_far_tex.Get(), nullptr,
                                                  &impl_->kick_far_rtv)) ||
            FAILED(device->CreateShaderResourceView(impl_->kick_far_tex.Get(), nullptr,
                                                    &impl_->kick_far_srv))) {
            if (out_error)
                *out_error = "failed to create the coarse kick-up maps";
            shutdown();
            return false;
        }
    }

    impl_->initialized = true;
    return true;
}

void EnvRendererDX11::shutdown() {
    const bool forced = impl_->forced;
    const EnvShaderSelection forced_selection = impl_->forced_selection;
    impl_ = std::make_unique<Impl>();
    impl_->forced = forced;
    impl_->forced_selection = forced_selection;
}

bool EnvRendererDX11::render(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* scene_color_srv,
                             ID3D11ShaderResourceView* scene_depth_srv,
                             ID3D11RenderTargetView* out_rtv, const EnvCamera& camera,
                             const EnvRenderParams& params, const WindFluidSolverDX11& fluid,
                             const DirectionalEmitter* emitters, uint32_t emitter_count) {
    if (!ctx || !impl_->initialized || !scene_color_srv || !scene_depth_srv || !out_rtv ||
        camera.width == 0 || camera.height == 0 || !fluid.has_grid() || !fluid.fluid_srv()) {
        return false;
    }

    const FluidGridInfo mg = fluid.map_grid_info();
    EnvConstants cb{};
    std::memcpy(cb.inv_view_proj, camera.inv_view_proj, sizeof(cb.inv_view_proj));
    std::memcpy(cb.view_proj, camera.view_proj, sizeof(cb.view_proj));
    cb.camera_pos[0] = camera.position[0];
    cb.camera_pos[1] = camera.position[1];
    cb.camera_pos[2] = camera.position[2];
    cb.camera_pos[3] = camera.reversed_z ? 1.0f : 0.0f;

    cb.screen_info[0] = static_cast<float>(camera.width);
    cb.screen_info[1] = static_cast<float>(camera.height);
    cb.screen_info[2] = 1.0f / static_cast<float>(camera.width);
    cb.screen_info[3] = 1.0f / static_cast<float>(camera.height);

    cb.grid_window[0] = mg.origin_x;
    cb.grid_window[1] = mg.origin_y;
    cb.grid_window[2] = 1.0f / (static_cast<float>(mg.width) * mg.cell_units);
    cb.grid_window[3] = 1.0f / (static_cast<float>(mg.height) * mg.cell_units);

    cb.wind_time[0] = params.wind_xy[0];
    cb.wind_time[1] = params.wind_xy[1];
    cb.wind_time[2] = params.sim_time;
    cb.wind_time[3] = std::max(params.max_distance, 256.0f);

    cb.style_a[0] = static_cast<float>(static_cast<uint32_t>(params.preset));
    cb.style_a[1] = std::max(0.0f, params.intensity);
    cb.style_a[2] = std::max(24.0f, params.height_ceiling);
    // The shot's fog layer thickens a ground fog volume with its opacity.
    const float fog_tint = std::clamp(params.fog_tint_alpha, 0.0f, 1.0f);
    cb.style_a[3] = std::max(0.0f, params.density_scale) *
                    (fog_tint > 0.0f && params.preset == AtmospherePreset::GroundFog
                         ? 1.0f + 0.6f * fog_tint
                         : 1.0f);

    const uint32_t clamped_emitters = (params.enable_emitter_plumes && emitters)
                                          ? std::min(emitter_count, kMaxFluidEmitters)
                                          : 0u;

    cb.style_b[0] = std::clamp(params.wisp_strength, 0.0f, 2.0f);
    cb.style_b[1] = std::clamp(params.coating_strength, 0.0f, 1.0f);
    cb.style_b[2] = static_cast<float>(std::clamp(params.march_steps, 16, 128));
    cb.style_b[3] = static_cast<float>(clamped_emitters);

    cb.sun_dir[0] = params.sun_dir[0];
    cb.sun_dir[1] = params.sun_dir[1];
    cb.sun_dir[2] = params.sun_dir[2];
    cb.sun_dir[3] = params.enable_coating ? 1.0f : 0.0f;

    cb.sun_color[0] = params.sun_color[0];
    cb.sun_color[1] = params.sun_color[1];
    cb.sun_color[2] = params.sun_color[2];
    // The shader's PlumesOn() marches the plumes even with no weather, so only an
    // explicit standalone request turns them on for an Off preset or zero intensity.
    const bool weather_marches =
        params.preset != AtmospherePreset::Off && params.intensity > 0.001f;
    cb.sun_color[3] =
        params.enable_emitter_plumes && (weather_marches || params.standalone_plumes) ? 1.0f : 0.0f;

    cb.ambient_color[0] = params.ambient_color[0];
    cb.ambient_color[1] = params.ambient_color[1];
    cb.ambient_color[2] = params.ambient_color[2];
    cb.ambient_color[3] = camera.near_clip;

    float thin[3]{}, dense[3]{};
    preset_colors(params.preset, thin, dense);
    if (fog_tint > 0.0f) {
        // The fog layer's colour tints the preset's own haze by its opacity.
        for (int i = 0; i < 3; ++i) {
            const float tint = std::clamp(params.fog_tint[i], 0.0f, 1.0f);
            thin[i] += (tint - thin[i]) * fog_tint;
            dense[i] += (tint - dense[i]) * fog_tint;
        }
    }
    cb.thin_color[0] = thin[0];
    cb.thin_color[1] = thin[1];
    cb.thin_color[2] = thin[2];
    cb.thin_color[3] = camera.far_clip;

    cb.dense_color[0] = dense[0];
    cb.dense_color[1] = dense[1];
    cb.dense_color[2] = dense[2];
    cb.dense_color[3] = params.puddle_reflections ? 1.0f : 0.0f;

    cb.coating_info[0] = std::clamp(params.coating_growth, 0.0f, 1.0f);
    cb.coating_info[1] = std::clamp(params.coating_drift, 0.0f, 1.0f);
    cb.coating_info[3] = camera.gpu_view ? 1.0f : 0.0f;
    {
        // Nothing can be lit outside [z_lo, z_hi], where reach covers the global volume
        // and every active emitter plume across the map's floor span.
        float reach = std::max(24.0f, params.height_ceiling) * 1.7f;
        float z_lo = mg.floor_min - 24.0f;
        float z_hi = mg.floor_max + reach + 24.0f;
        for (uint32_t i = 0; i < clamped_emitters; ++i) {
            if (emitters[i].active_weight > 0.001f) {
                const float r = std::max(emitters[i].radius, 24.0f);
                reach = std::max(reach, emitters[i].height_max + 48.0f);
                reach = std::max(reach,
                                 (emitters[i].world_pos[2] - mg.floor_min) + r * 3.2f + 48.0f);
                z_lo = std::min(z_lo, emitters[i].world_pos[2] - r * 3.2f - 24.0f);
                z_hi = std::max(z_hi, emitters[i].world_pos[2] + r * 3.2f + 24.0f);
            }
        }
        const uint32_t fog_n = std::min(impl_->fog_volume_count, fog::kMaxFogVolumes);
        for (uint32_t i = 0; i < fog_n; ++i) {
            const auto& fv = impl_->fog_volumes[i];
            if (fv.active_weight > 0.001f && fv.density > 0.001f) {
                const float br = std::sqrt(fv.half_extents[0] * fv.half_extents[0] +
                                           fv.half_extents[1] * fv.half_extents[1] +
                                           fv.half_extents[2] * fv.half_extents[2]);
                reach = std::max(reach, (fv.center[2] - mg.floor_min) + br + 48.0f);
                z_lo = std::min(z_lo, fv.center[2] - br - 24.0f);
                z_hi = std::max(z_hi, fv.center[2] + br + 24.0f);
            }
        }
        z_hi = std::max(z_hi, mg.floor_max + reach + 24.0f);
        cb.volume_bounds[0] = z_lo;
        cb.volume_bounds[1] = z_hi;
        cb.volume_bounds[2] = reach;
        cb.volume_bounds[3] = impl_->reach_srv ? 1.0f : 0.0f;
        cb.floor_decode[0] = mg.floor_min;
        cb.floor_decode[1] = mg.floor_max - mg.floor_min;
        cb.floor_decode[2] = params.trails_through;
        cb.floor_decode[3] = params.trails_through >= 0.0f ? 1.0f : 0.0f;
    }
    cb.coating_info[2] =
        std::sqrt(params.wind_xy[0] * params.wind_xy[0] + params.wind_xy[1] * params.wind_xy[1]);

    for (uint32_t i = 0; i < clamped_emitters; ++i) {
        auto& dst = cb.emitters[i];
        const auto& src = emitters[i];
        dst.pos_radius[0] = src.world_pos[0];
        dst.pos_radius[1] = src.world_pos[1];
        dst.pos_radius[2] = src.world_pos[2];
        dst.pos_radius[3] = src.radius;
        dst.dir_speed[0] = src.dir_norm[0];
        dst.dir_speed[1] = src.dir_norm[1];
        dst.dir_speed[2] = src.dir_norm[2];
        dst.dir_speed[3] = src.jet_speed;
        dst.color_density[0] = src.color[0];
        dst.color_density[1] = src.color[1];
        dst.color_density[2] = src.color[2];
        dst.color_density[3] = src.density;
        dst.cone_height_active[0] = src.cone_cos;
        dst.cone_height_active[1] = src.height_min;
        dst.cone_height_active[2] = src.height_max;
        dst.cone_height_active[3] = src.active_weight;
    }

    // Above the pixel threshold (and never in exports) the air is marched at half resolution
    // and each pixel rebuilt from it, re-marching depth edges at full resolution.
    const bool net = params.allow_half_res &&
                     uint64_t(camera.width) * camera.height > params.half_res_above_pixels;
    if (net) {
        const uint32_t hw = (camera.width + 1) / 2, hh = (camera.height + 1) / 2;
        ComPtr<ID3D11Device> device;
        ctx->GetDevice(&device);
        if (!impl_->half_tex || impl_->half_w != hw || impl_->half_h != hh) {
            impl_->half_tex.Reset();
            impl_->half_rtv.Reset();
            impl_->half_srv.Reset();
            D3D11_TEXTURE2D_DESC hd{};
            hd.Width = hw;
            hd.Height = hh;
            hd.MipLevels = 1;
            hd.ArraySize = 1;
            hd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            hd.SampleDesc.Count = 1;
            hd.Usage = D3D11_USAGE_DEFAULT;
            hd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            if (FAILED(device->CreateTexture2D(&hd, nullptr, &impl_->half_tex)) ||
                FAILED(device->CreateRenderTargetView(impl_->half_tex.Get(), nullptr,
                                                      &impl_->half_rtv)) ||
                FAILED(device->CreateShaderResourceView(impl_->half_tex.Get(), nullptr,
                                                        &impl_->half_srv)))
                return false;
            impl_->half_w = hw;
            impl_->half_h = hh;
        }
    }
    cb.net_info[0] = net ? 2.0f : 0.0f;
    cb.net_info[1] = 0.08f; // relative depth change that counts as an edge
    cb.net_info[2] = impl_->drift_srv ? 1.0f : 0.0f;
    const uint32_t heroes = std::min(params.hero_count, EnvRenderParams::kMaxCoatingHeroes);
    for (uint32_t i = 0; i < heroes; ++i) {
        cb.heroes[i][0] = params.heroes[i][0];
        cb.heroes[i][1] = params.heroes[i][1];
        cb.heroes[i][2] = params.heroes[i][2];
    }
    cb.net_info[3] = static_cast<float>(heroes);
    // Trails show in snow, sand, dust and ash. Falling snow fills a track in over about two
    // minutes in a steady fall (faster when heavy); blowing sand over about a minute.
    const bool covers = params.preset == AtmospherePreset::Snow ||
                        params.preset == AtmospherePreset::Sandstorm ||
                        params.preset == AtmospherePreset::DustHaze ||
                        params.preset == AtmospherePreset::AshEmbers;
    const bool trails = params.hero_trails && params.enable_coating && covers &&
                        impl_->trail_count > 0 && impl_->trail_buf_srv;
    // Wet ground: the env pass's wetness, footstep ripples and water splashes. All of it
    // stays off (zeroed constants, no extra stamping) at wet_ground 0.
    const float wet = effective_wet_ground(params);
    const bool splashes = wet > 0.0f && !covers && params.hero_trails && params.hero_kickup &&
                          impl_->trail_count > 0 && impl_->trail_buf_srv;
    if (wet > 0.0f) {
        FootRipple rings[kMaxFootRipples]{};
        const uint32_t ring_count =
            params.hero_trails
                ? footstep_ripples(impl_->steps.data(), uint32_t(impl_->steps.size()),
                                   params.sim_time, params.trails_through, rings,
                                   kMaxFootRipples)
                : 0u;
        cb.wet_info[0] = wet;
        cb.wet_info[1] = static_cast<float>(ring_count);
        cb.wet_info[2] = splashes ? 1.0f : 0.0f;
        for (uint32_t i = 0; i < ring_count; ++i) {
            cb.ripples[i][0] = rings[i].center[0];
            cb.ripples[i][1] = rings[i].center[1];
            cb.ripples[i][2] = rings[i].center[2];
            cb.ripples[i][3] = rings[i].birth;
            cb.ripple_style[i][0] = rings[i].strength;
        }
    }
    const float fill_base = params.preset == AtmospherePreset::Snow ? 120.0f : 60.0f;
    cb.trail_info[0] = trails ? (params.hero_kickup ? 2.0f : 1.0f) : 0.0f;
    // Splash-only stamping (wet ground off a covering preset) fills the kick map but
    // leaves trail_info off, so no track is drawn into the ground.
    cb.trail_info[1] = params.trail_fill_seconds > 0.0f
                           ? params.trail_fill_seconds
                           : fill_base / std::max(params.intensity, 0.25f);
    cb.trail_info[2] = params.shot_start_time;
    cb.trail_info[3] = std::max(params.coating_build_up, 0.0f);
    cb.quality_info[0] = params.high_quality ? 1.0f : 0.0f;
    cb.quality_info[1] = params.clear_indoors ? 1.0f : 0.0f;
    cb.quality_info[2] = params.allow_color_guided_edge ? 1.0f : 0.0f;
    {
        const uint32_t fog_n = std::min(impl_->fog_volume_count, fog::kMaxFogVolumes);
        const uint32_t light_n = std::min(impl_->fog_light_count, fog::kMaxFogScatterLights);
        cb.fog_info[0] = static_cast<float>(fog_n);
        cb.fog_info[1] = static_cast<float>(light_n);
        for (uint32_t i = 0; i < fog_n; ++i) {
            const auto& src = impl_->fog_volumes[i];
            auto& dst = cb.fog_volumes[i];
            dst.center_shape[0] = src.center[0];
            dst.center_shape[1] = src.center[1];
            dst.center_shape[2] = src.center[2];
            dst.center_shape[3] = src.shape == fog::Shape::Sphere ? 1.0f : 0.0f;
            dst.axis_x_density[0] = src.axis_x[0];
            dst.axis_x_density[1] = src.axis_x[1];
            dst.axis_x_density[2] = src.axis_x[2];
            dst.axis_x_density[3] = src.density * src.active_weight;
            dst.axis_y_edge[0] = src.axis_y[0];
            dst.axis_y_edge[1] = src.axis_y[1];
            dst.axis_y_edge[2] = src.axis_y[2];
            dst.axis_y_edge[3] = std::clamp(src.edge_falloff, 0.0f, 1.0f);
            dst.axis_z_height[0] = src.axis_z[0];
            dst.axis_z_height[1] = src.axis_z[1];
            dst.axis_z_height[2] = src.axis_z[2];
            dst.axis_z_height[3] = std::clamp(src.height_falloff, 0.0f, 1.0f);
            dst.half_extents_pad[0] = std::max(src.half_extents[0], 1.0f);
            dst.half_extents_pad[1] = std::max(src.half_extents[1], 1.0f);
            dst.half_extents_pad[2] = std::max(src.half_extents[2], 1.0f);
            dst.half_extents_pad[3] = std::sqrt(
                dst.half_extents_pad[0] * dst.half_extents_pad[0] +
                dst.half_extents_pad[1] * dst.half_extents_pad[1] +
                dst.half_extents_pad[2] * dst.half_extents_pad[2]);
            dst.color_pad[0] = std::clamp(src.color[0], 0.0f, 1.0f);
            dst.color_pad[1] = std::clamp(src.color[1], 0.0f, 1.0f);
            dst.color_pad[2] = std::clamp(src.color[2], 0.0f, 1.0f);
            dst.color_pad[3] = 0.0f;
        }
        for (uint32_t i = 0; i < light_n; ++i) {
            const auto& src = impl_->fog_lights[i];
            auto& dst = cb.fog_lights[i];
            dst.pos_radius[0] = src.position[0];
            dst.pos_radius[1] = src.position[1];
            dst.pos_radius[2] = src.position[2];
            dst.pos_radius[3] = std::max(src.radius, 16.0f);
            dst.color_intensity[0] = std::clamp(src.color[0], 0.0f, 1.0f);
            dst.color_intensity[1] = std::clamp(src.color[1], 0.0f, 1.0f);
            dst.color_intensity[2] = std::clamp(src.color[2], 0.0f, 1.0f);
            dst.color_intensity[3] = std::max(src.intensity, 0.0f);
        }
    }
    ctx->UpdateSubresource(impl_->constants.Get(), 0, nullptr, &cb, 0, 0);
    ID3D11Buffer* stamp_cbs[1] = {impl_->constants.Get()};
    if (trails || splashes) {
        // Stamp every segment reached by this frame's time into the trail map, afresh.
        // Untrodden: a time long filled in (matches kTrailFade in the shader).
        const float filled = params.sim_time - 6.0f * cb.trail_info[1];
        // Far from every path (kTrailReach in the shader), so the distance field meets it.
        const float never[4] = {filled, -filled, -(7.0f + 9.0f + 6.0f), filled};
        // No kick for a long while.
        const float settled[4] = {params.sim_time - 100.0f, 0.0f, 0.0f, 0.0f};
        ID3D11RenderTargetView* trtv[2] = {impl_->trail_rtv.Get(), impl_->kick_rtv.Get()};
        ctx->ClearRenderTargetView(impl_->trail_rtv.Get(), never);
        ctx->ClearRenderTargetView(impl_->kick_rtv.Get(), settled);
        ctx->OMSetRenderTargets(2, trtv, nullptr);
        ctx->OMSetBlendState(impl_->trail_blend.Get(), nullptr, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(impl_->ds_state.Get(), 0);
        ctx->RSSetState(impl_->rs_state.Get());
        D3D11_VIEWPORT tvp{0.0f, 0.0f, float(kTrailTexels), float(kTrailTexels), 0.0f, 1.0f};
        ctx->RSSetViewports(1, &tvp);
        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(impl_->trail_vs.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, stamp_cbs);
        ID3D11ShaderResourceView* vsrvs[13] = {};
        vsrvs[8] = camera.gpu_view;
        vsrvs[12] = impl_->trail_buf_srv.Get();
        ctx->VSSetShaderResources(0, 13, vsrvs);
        ctx->PSSetShader(impl_->trail_ps.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, stamp_cbs);
        // The roof map, for open sky over each footfall.
        ID3D11ShaderResourceView* ptops[1] = {fluid.tops_srv()};
        ctx->PSSetShaderResources(4, 1, ptops);
        ID3D11SamplerState* psamps[1] = {impl_->linear_clamp.Get()};
        ctx->PSSetSamplers(0, 1, psamps);
        ctx->DrawInstanced(6, impl_->trail_count, 0, 0);
        ID3D11ShaderResourceView* null_vsrvs[13] = {};
        ctx->VSSetShaderResources(0, 13, null_vsrvs);
        ID3D11ShaderResourceView* null_ptops[1] = {};
        ctx->PSSetShaderResources(4, 1, null_ptops);
        ID3D11RenderTargetView* null_rtv[2] = {};
        ctx->OMSetRenderTargets(2, null_rtv, nullptr);
        if (params.hero_kickup) {
            // The coarse kick maps: the near map from the kick map just stamped, the far
            // map from the near map.
            ID3D11ShaderResourceView* null_kick[2] = {};
            ctx->OMSetBlendState(impl_->blend_state.Get(), nullptr, 0xFFFFFFFFu);
            ctx->VSSetShader(impl_->vs.Get(), nullptr, 0);
            ID3D11RenderTargetView* near_rtv[1] = {impl_->kick_near_rtv.Get()};
            ctx->OMSetRenderTargets(1, near_rtv, nullptr);
            D3D11_VIEWPORT kvp{0.0f, 0.0f, float(kKickCells), float(kKickCells), 0.0f, 1.0f};
            ctx->RSSetViewports(1, &kvp);
            ctx->PSSetShader(impl_->kick_pool_ps.Get(), nullptr, 0);
            ID3D11ShaderResourceView* kick_in[2] = {impl_->kick_srv.Get(), nullptr};
            ctx->PSSetShaderResources(15, 2, kick_in);
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(15, 2, null_kick);
            ID3D11RenderTargetView* far_rtv[1] = {impl_->kick_far_rtv.Get()};
            ctx->OMSetRenderTargets(1, far_rtv, nullptr);
            D3D11_VIEWPORT fvp{0.0f,           0.0f, float(kKickFarCells), float(kKickFarCells),
                               0.0f, 1.0f};
            ctx->RSSetViewports(1, &fvp);
            ctx->PSSetShader(impl_->kick_far_ps.Get(), nullptr, 0);
            ID3D11ShaderResourceView* near_in[2] = {nullptr, impl_->kick_near_srv.Get()};
            ctx->PSSetShaderResources(15, 2, near_in);
            ctx->Draw(3, 0);
            ctx->PSSetShaderResources(15, 2, null_kick);
            ctx->OMSetRenderTargets(2, null_rtv, nullptr);
        }
    }

    D3D11_VIEWPORT vp{
        0.0f, 0.0f, static_cast<float>(camera.width), static_cast<float>(camera.height),
        0.0f, 1.0f};
    ID3D11RenderTargetView* rtvs[1] = {out_rtv};
    const bool kicks = (trails && params.hero_kickup) || splashes;
    ID3D11ShaderResourceView* srvs[18] = {
        scene_color_srv,
        scene_depth_srv,
        fluid.fluid_srv(),
        fluid.air_map_srv(),
        fluid.tops_srv(),
        fluid.floor_z_srv(),
        fluid.street_z_srv(),
        fluid.noise_3d_srv(),
        camera.gpu_view,
        nullptr,
        nullptr,
        impl_->drift_srv.Get(),
        nullptr,
        trails ? impl_->trail_srv.Get() : nullptr,
        impl_->reach_srv.Get(),
        (trails || splashes) ? impl_->kick_srv.Get() : nullptr,
        kicks ? impl_->kick_near_srv.Get() : nullptr,
        kicks ? impl_->kick_far_srv.Get() : nullptr,
    };
    ID3D11SamplerState* samps[2] = {impl_->linear_clamp.Get(), impl_->linear_wrap.Get()};
    ID3D11Buffer* cbs[1] = {impl_->constants.Get()};

    // The specialized shaders for this frame (the same conditions the constants carry).
    EnvShaderSelection sel =
        select_env_shaders(params, emitters ? emitter_count : 0u,
                           impl_->trail_count > 0 && impl_->trail_buf_srv,
                           impl_->fog_volume_count);
    if (impl_->forced)
        sel = impl_->forced_selection;
    if (sel.composite_index >= kEnvCompositePermutations && sel.composite_index != kEnvPassthrough)
        sel = kEnvSupersetSelection;
    if (sel.half_index >= kEnvHalfPermutations || sel.sun_bake_index >= kEnvSunBakePermutations)
        sel = kEnvSupersetSelection;
    impl_->last_selection = sel;
    // Nothing to draw changes the frame: any permutation copies it through (its early out),
    // the cheapest has no air march.
    ID3D11PixelShader* composite_ps =
        impl_->composite_ps[sel.composite_index == kEnvPassthrough ? 0 : sel.composite_index].Get();
    ID3D11PixelShader* half_ps = impl_->half_ps[sel.half_index].Get();

    // Bake the sun optical depth for this frame's wind before the march reads it (only the
    // march reads it: without haze or plumes there is nothing to bake).
    if (sel.needs_sun_bake) {
        ctx->CSSetShader(impl_->bake_cs[sel.sun_bake_index].Get(), nullptr, 0);
        ctx->CSSetConstantBuffers(0, 1, cbs);
        ctx->CSSetSamplers(0, 2, samps);
        ctx->CSSetShaderResources(0, 9, srvs);
        ID3D11UnorderedAccessView* uavs[1] = {impl_->sun_bake_uav.Get()};
        ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
        ctx->Dispatch(256 / 8, 256 / 8, 32);
        ID3D11UnorderedAccessView* null_uav[1] = {};
        ID3D11ShaderResourceView* null_cs_srvs[9] = {};
        ctx->CSSetUnorderedAccessViews(0, 1, null_uav, nullptr);
        ctx->CSSetShaderResources(0, 9, null_cs_srvs);
        ctx->CSSetShader(nullptr, nullptr, 0);
    }
    srvs[9] = impl_->sun_bake_srv.Get();

    ctx->OMSetRenderTargets(1, rtvs, nullptr);
    ctx->OMSetBlendState(impl_->blend_state.Get(), nullptr, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(impl_->ds_state.Get(), 0);
    ctx->RSSetState(impl_->rs_state.Get());
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(impl_->vs.Get(), nullptr, 0);
    ctx->PSSetShader(composite_ps, nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetSamplers(0, 2, samps);
    if (net) {
        // Half-resolution air into its own target, then the full-resolution composite.
        D3D11_VIEWPORT hvp{0.0f, 0.0f, float(impl_->half_w), float(impl_->half_h), 0.0f, 1.0f};
        ID3D11RenderTargetView* half_rtvs[1] = {impl_->half_rtv.Get()};
        ctx->OMSetRenderTargets(1, half_rtvs, nullptr);
        ctx->RSSetViewports(1, &hvp);
        ctx->PSSetShader(half_ps, nullptr, 0);
        ctx->PSSetShaderResources(0, 18, srvs); // slot 10 (its own target) is still empty
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(1, rtvs, nullptr);
        ctx->RSSetViewports(1, &vp);
        ctx->PSSetShader(composite_ps, nullptr, 0);
        srvs[10] = impl_->half_srv.Get();
    }
    ctx->PSSetShaderResources(0, 18, srvs);

    ctx->Draw(3, 0);

    // Unbind SRVs/RTVs to prevent hazard warnings in callers
    ID3D11ShaderResourceView* null_srvs[18] = {};
    ID3D11RenderTargetView* null_rtvs[1] = {};
    ctx->PSSetShaderResources(0, 18, null_srvs);
    ctx->OMSetRenderTargets(1, null_rtvs, nullptr);
    return true;
}

bool EnvRendererDX11::ready() const noexcept {
    return impl_->initialized;
}

void EnvRendererDX11::force_shader_selection(const EnvShaderSelection* selection) noexcept {
    impl_->forced = selection != nullptr;
    if (selection)
        impl_->forced_selection = *selection;
}

EnvShaderSelection EnvRendererDX11::last_shader_selection() const noexcept {
    return impl_->last_selection;
}

bool EnvRendererDX11::has_trails_gpu() const noexcept {
    return impl_->trail_count > 0 && impl_->trail_buf_srv;
}

bool is_footstep(const TrailSegment& segment) noexcept {
    const float span = segment.time_b - segment.time_a;
    if (segment.kickup < 0.5f || !(span > 1e-4f) || !std::isfinite(segment.time_b) ||
        std::abs(double(segment.time_b)) > 1e9 || !std::isfinite(segment.a[0]) ||
        !std::isfinite(segment.a[1]) || !std::isfinite(segment.b[0]) ||
        !std::isfinite(segment.b[1]) || !std::isfinite(segment.b[2]))
        return false;
    const float dx = segment.b[0] - segment.a[0], dy = segment.b[1] - segment.a[1];
    const float speed = std::sqrt(dx * dx + dy * dy) / span;
    if (!(speed >= kFootRippleMinSpeed))
        return false;
    // Trail cells sit on the 1/15 s replay grid: every kFootRippleEveryCells-th is a step.
    const long long cell = std::llround(double(segment.time_b) * 15.0);
    return cell % kFootRippleEveryCells == 0;
}

uint32_t footstep_ripples(const TrailSegment* sorted_steps, uint32_t count, float time,
                          float through, FootRipple* out, uint32_t max_out) noexcept {
    if (!sorted_steps || !out || max_out == 0 || !std::isfinite(time))
        return 0;
    const float newest = through >= 0.0f ? std::min(time, through) : time;
    const float oldest = time - kFootRippleLife;
    // The first step born after `newest`, then back toward the oldest one still alive.
    const TrailSegment* end = std::upper_bound(
        sorted_steps, sorted_steps + count, newest,
        [](float value, const TrailSegment& step) { return value < step.time_b; });
    uint32_t written = 0;
    for (const TrailSegment* it = end; it != sorted_steps && written < max_out;) {
        --it;
        if (it->time_b <= oldest)
            break;
        const float span = std::max(it->time_b - it->time_a, 1e-4f);
        const float dx = it->b[0] - it->a[0], dy = it->b[1] - it->a[1];
        const float speed = std::sqrt(dx * dx + dy * dy) / span;
        FootRipple& ring = out[written++];
        ring.center[0] = it->b[0];
        ring.center[1] = it->b[1];
        ring.center[2] = it->b[2];
        ring.birth = it->time_b;
        ring.strength = std::clamp(speed / 320.0f, 0.3f, 1.0f);
    }
    return written;
}

float effective_wet_ground(const EnvRenderParams& params) noexcept {
    const float wet = std::isfinite(params.wet_ground) ? std::clamp(params.wet_ground, 0.0f, 1.0f)
                                                       : 0.0f;
    if (wet <= 0.0f)
        return 0.0f;
    // Falling rain soaks it further as its cover settles (smoothly, with the coating).
    if (params.preset == AtmospherePreset::Rain && params.enable_coating) {
        const float settled = std::clamp(params.coating_strength, 0.0f, 1.0f) *
                              std::clamp(params.coating_growth, 0.0f, 1.0f);
        return std::min(1.0f, wet * (1.0f + 0.6f * settled * std::min(params.intensity, 1.5f)));
    }
    return wet;
}

bool EnvRendererDX11::set_hero_trails(const TrailSegment* segments, uint32_t count) {
    impl_->trail_buf.Reset();
    impl_->trail_buf_srv.Reset();
    impl_->trail_count = 0;
    impl_->trail_capacity = 0;
    impl_->steps.clear();
    if (!impl_->initialized || !impl_->device || count > kMaxTrailSegments)
        return count == 0;
    static_assert(sizeof(TrailSegment) == 48, "TrailSeg layout in the shader");
    // Room to grow while the replay plays (new segments are appended).
    const uint32_t capacity =
        std::min(kMaxTrailSegments, std::max(4096u, count + count / 2 + 1024u));
    std::vector<TrailSegment> init_data(capacity);
    if (count > 0 && segments)
        std::copy(segments, segments + count, init_data.begin());
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = capacity * UINT(sizeof(TrailSegment));
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = sizeof(TrailSegment);
    D3D11_SUBRESOURCE_DATA init{init_data.data(), 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
    sv.Format = DXGI_FORMAT_UNKNOWN;
    sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    sv.Buffer.NumElements = capacity;
    if (FAILED(impl_->device->CreateBuffer(&bd, &init, &impl_->trail_buf)) ||
        FAILED(impl_->device->CreateShaderResourceView(impl_->trail_buf.Get(), &sv,
                                                        &impl_->trail_buf_srv))) {
        impl_->trail_buf.Reset();
        impl_->trail_buf_srv.Reset();
        return false;
    }
    impl_->trail_count = segments ? count : 0;
    impl_->trail_capacity = capacity;
    for (uint32_t i = 0; segments && i < count; ++i)
        if (is_footstep(segments[i]))
            impl_->steps.push_back(segments[i]);
    std::stable_sort(impl_->steps.begin(), impl_->steps.end(),
                     [](const TrailSegment& a, const TrailSegment& b) {
                         return a.time_b < b.time_b;
                     });
    return true;
}

bool EnvRendererDX11::append_hero_trails(ID3D11DeviceContext* ctx, const TrailSegment* segments,
                                         uint32_t count) {
    if (count == 0)
        return true;
    if (!ctx || !segments || !impl_->trail_buf || impl_->trail_count + count > impl_->trail_capacity)
        return false;
    D3D11_BOX box{};
    box.left = impl_->trail_count * UINT(sizeof(TrailSegment));
    box.right = box.left + count * UINT(sizeof(TrailSegment));
    box.bottom = 1;
    box.back = 1;
    ctx->UpdateSubresource(impl_->trail_buf.Get(), 0, &box, segments, 0, 0);
    impl_->trail_count += count;
    for (uint32_t i = 0; i < count; ++i) {
        if (!is_footstep(segments[i]))
            continue;
        // Live segments arrive newest last: usually an append at the end.
        const auto at = std::upper_bound(impl_->steps.begin(), impl_->steps.end(), segments[i],
                                         [](const TrailSegment& a, const TrailSegment& b) {
                                             return a.time_b < b.time_b;
                                         });
        impl_->steps.insert(at, segments[i]);
    }
    return true;
}

bool EnvRendererDX11::set_wall_reach(uint32_t width, uint32_t height, const uint8_t* mask) {
    impl_->reach_tex.Reset();
    impl_->reach_srv.Reset();
    if (!impl_->initialized || !impl_->device || !mask || width < 8 || height < 8 ||
        width > 8192 || height > 8192)
        return false;
    std::vector<uint8_t> texels(std::size_t(width) * height);
    for (std::size_t i = 0; i < texels.size(); ++i)
        texels[i] = mask[i] ? 255u : 0u;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{texels.data(), width, 0};
    if (FAILED(impl_->device->CreateTexture2D(&td, &init, &impl_->reach_tex)) ||
        FAILED(impl_->device->CreateShaderResourceView(impl_->reach_tex.Get(), nullptr,
                                                        &impl_->reach_srv))) {
        impl_->reach_tex.Reset();
        impl_->reach_srv.Reset();
        return false;
    }
    return true;
}

bool EnvRendererDX11::set_drift_map(uint32_t n, const float* values) {
    impl_->drift_tex.Reset();
    impl_->drift_srv.Reset();
    if (!impl_->initialized || !impl_->device || !values || n < 8 || n > 4096)
        return false;
    std::vector<uint16_t> texels(std::size_t(n) * n);
    for (std::size_t i = 0; i < texels.size(); ++i)
        texels[i] = static_cast<uint16_t>(std::lround(std::clamp(values[i] * 0.5f, 0.0f, 1.0f) *
                                                      65535.0f));
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = n;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{texels.data(), n * UINT(sizeof(uint16_t)), 0};
    if (FAILED(impl_->device->CreateTexture2D(&td, &init, &impl_->drift_tex)) ||
        FAILED(impl_->device->CreateShaderResourceView(impl_->drift_tex.Get(), nullptr,
                                                        &impl_->drift_srv))) {
        impl_->drift_tex.Reset();
        impl_->drift_srv.Reset();
        return false;
    }
    return true;
}

void EnvRendererDX11::set_fog_volumes(const fog::FogVolume* volumes, uint32_t count) noexcept {
    const uint32_t n = volumes ? std::min(count, fog::kMaxFogVolumes) : 0u;
    for (uint32_t i = 0; i < n; ++i)
        impl_->fog_volumes[i] = volumes[i];
    impl_->fog_volume_count = n;
}

void EnvRendererDX11::set_fog_scatter_lights(const fog::StageLightScatter* lights,
                                             uint32_t count) noexcept {
    const uint32_t n = lights ? std::min(count, fog::kMaxFogScatterLights) : 0u;
    for (uint32_t i = 0; i < n; ++i)
        impl_->fog_lights[i] = lights[i];
    impl_->fog_light_count = n;
}

uint32_t EnvRendererDX11::fog_volume_count() const noexcept {
    return impl_->fog_volume_count;
}

} // namespace dolly::env
