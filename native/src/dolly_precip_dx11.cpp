#include "dolly_precip_dx11.hpp"

#include "dolly_shader_cache.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace dolly::env {
using Microsoft::WRL::ComPtr;

namespace {

// Flake model. Each flake falls through world-anchored layers of height H; on
// crossing a layer boundary it reappears at a new random spot. Boundaries are
// offset per flake so no common plane of popping flakes is visible. Within a
// layer the flake drifts with the wind field from its spawn point, integrated
// through the current fluid state. The shown copy is the one inside a box that
// follows the camera, and alpha fades out toward the box faces.
//
// LOOK (a compile-time define, one shader pair per look) selects the particle look:
//   0  the first look. Its code is everything outside the `#if LOOK >= 1` blocks and
//      must stay exactly as it is, so its frames never move.
//   1  varied sizes (a few big flakes among many small), per-flake speed and opacity,
//      streaks that dim as they lengthen and taper to a point, particles that dissolve
//      into the haze with distance, soft out-of-focus flakes near the lens.
//   2  look 1 with most particles turned into fine near-round specks and fewer big ones.
//   3  photorealistic optical particles: 3D curl turbulence, screen-space Gaussian shutter
//      capsules and analytical DoF with 1/area energy conservation. Snow is soft organic
//      feathered flakes that melt into round lens bokeh only right at the lens; sand is fine
//      grit and silky wind streaks; ash is small charcoal flecks and pinpoint embers; rain is
//      crisp glistening needles.
// Rain uses the Gaussian optical shutter capsule in look 3; earlier looks stay identical.
// The HLSL lives in native/shaders/dolly_precip.hlsl (the shipped look is embedded at
// build time; the test looks compile on first use).

struct PrecipConstants {
    float view_proj[16];
    float inv_view_proj[16];
    float camera_pos[4];
    float camera_right[4];
    float camera_up[4];
    float screen_info[4];
    float grid_window[4];
    float time_wind[4];
    float volume[4];
    float kind_a[4];
    float kind_b[4];
    float albedo[4];
    float sun_dir[4];
    float sun_color[4];
    float ambient_color[4];
    float look_a[4];
    float look_fog[4];
    float look_b[4];
    float quality_info[4];
};
static_assert(sizeof(PrecipConstants) % 16 == 0, "PrecipConstants must be 16-byte aligned");

struct KindStyle {
    float base_flakes;
    float box_size, box_height, sand_life;
    float fall, jitter, size, exposure;
    float follow, sway, opacity, ember;
    float albedo[3];
    float near_fade;
};

KindStyle kind_style(PrecipitationKind kind) noexcept {
    switch (kind) {
    case PrecipitationKind::Snow:
        return {28000.0f,
                1800.0f,
                1400.0f,
                0.0f,
                95.0f,
                0.35f,
                2.6f,
                0.03f,
                0.95f,
                14.0f,
                0.85f,
                0.0f,
                {0.95f, 0.96f, 0.98f},
                40.0f};
    case PrecipitationKind::Rain:
        return {26000.0f,
                1800.0f,
                1600.0f,
                0.0f,
                1050.0f,
                0.15f,
                0.55f,
                0.045f,
                0.55f,
                0.0f,
                0.32f,
                0.0f,
                {0.70f, 0.74f, 0.80f},
                70.0f};
    case PrecipitationKind::Sand:
        return {22000.0f,
                1800.0f,
                1400.0f,
                2.2f,
                0.0f,
                0.0f,
                1.1f,
                0.035f,
                1.0f,
                22.0f,
                0.6f,
                0.0f,
                {0.86f, 0.70f, 0.48f},
                16.0f};
    case PrecipitationKind::Ash:
        return {24000.0f,
                1800.0f,
                1400.0f,
                0.0f,
                60.0f,
                0.4f,
                2.0f,
                0.02f,
                0.9f,
                18.0f,
                0.8f,
                0.06f,
                {0.46f, 0.43f, 0.41f},
                30.0f};
    default:
        return {};
    }
}

// What looks 1 and 2 change per kind. Look 0 reads none of it.
struct LookStyle {
    float count;      // flakes, times the look-0 count
    float exposure;   // streak exposure, times the kind's
    float aspect;     // longest streak, in flake radii
    float extinction; // 1/u: how fast particles dissolve into the haze with distance
    float fog[3];     // the haze albedo they dissolve into
    float fine_share; // look 2: share of particles that are fine specks
    float fine_size;  // their radius, times the kind's size
    float fine_alpha, big_alpha;
    float blur_floor; // a streak never dims below this share of its flake's opacity
    float opacity;    // times the kind's opacity
    float size;       // times the kind's size
};

LookStyle look_style(PrecipitationKind kind, uint32_t look, float rate,
                     bool high_quality = false) noexcept {
    LookStyle s{1.0f, 1.0f, 64.0f, 0.0f, {0.0f, 0.0f, 0.0f}, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};
    if (look == 0)
        return s;
    const bool two = look >= 2;
    switch (kind) {
    case PrecipitationKind::Snow:
        // A heavier fall has a thicker veil behind it.
        s = {two ? 3.4f : 1.8f, 0.9f, 5.6f, 0.00028f + 0.00014f * std::clamp(rate, 0.0f, 2.0f),
             {0.80f, 0.84f, 0.90f}, 0.70f, 0.45f, 0.98f, 1.0f, 0.65f, 1.8f, 1.15f};
        break;
    case PrecipitationKind::Sand:
        // Readable, varied, wind-streaked sand grains; High adds a finer micro-silt layer.
        s = {(two ? 5.0f : 2.4f) * (high_quality ? 1.3f : 1.0f), 1.25f, 11.5f, 0.00038f,
             {0.76f, 0.62f, 0.42f}, high_quality ? 0.74f : 0.68f, 0.58f, 0.92f, 0.96f, 0.66f,
             high_quality ? 3.9f : 3.6f, 1.18f};
        break;
    case PrecipitationKind::Ash:
        s = {two ? 3.1f : 1.7f, 0.9f, 4.0f, 0.00045f,
             {0.36f, 0.35f, 0.36f}, 0.65f, 0.48f, 0.98f, 1.0f, 0.65f, 1.7f, 1.15f};
        break;
    default:
        break;
    }
    return s;
}

const char* const kLookText[kPrecipitationLooks] = {"0", "1", "2", "3"};
static_assert(kShippedPrecipitationLook < kPrecipitationLooks, "shipped look");

shaders::ShaderRequest precip_request(const char* entry, const char* target, uint32_t look,
                                      shaders::ShaderMacro& macro) {
    macro = {"LOOK", kLookText[look]};
    return shaders::make_request(shaders::Source::Precip, entry, target, shaders::kFlagsStrictO3,
                                 &macro, 1);
}

void unproject(const float* m, float x, float y, float z, float out[3]) noexcept {
    const float rx = m[0] * x + m[1] * y + m[2] * z + m[3];
    const float ry = m[4] * x + m[5] * y + m[6] * z + m[7];
    const float rz = m[8] * x + m[9] * y + m[10] * z + m[11];
    const float rw = m[12] * x + m[13] * y + m[14] * z + m[15];
    out[0] = rx / rw;
    out[1] = ry / rw;
    out[2] = rz / rw;
}

void normalized_delta(const float a[3], const float b[3], float out[4]) noexcept {
    const float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float l = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    for (int i = 0; i < 3; ++i)
        out[i] = l > 1e-9f ? d[i] / l : 0.0f;
}

} // namespace

uint32_t precipitation_flake_count(const PrecipitationParams& params) noexcept {
    if (params.kind == PrecipitationKind::None || !(params.rate > 0.0f))
        return 0;
    const double n = static_cast<double>(kind_style(params.kind).base_flakes) * params.rate;
    const uint32_t look = std::min(params.look, kPrecipitationLooks - 1);
    if (look == 0)
        return static_cast<uint32_t>(std::min<double>(n, kMaxPrecipitationFlakes));
    return static_cast<uint32_t>(std::min<double>(
        n * look_style(params.kind, look, params.rate, params.high_quality).count,
        kMaxPrecipitationFlakesStyled));
}

struct PrecipitationRendererDX11::Impl {
    ComPtr<ID3D11Device> device; // creates the test looks on first use
    ComPtr<ID3D11VertexShader> vs[kPrecipitationLooks];
    ComPtr<ID3D11PixelShader> ps[kPrecipitationLooks];
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> linear_clamp;
    ComPtr<ID3D11RasterizerState> rs_state;
    ComPtr<ID3D11DepthStencilState> ds_state;
    ComPtr<ID3D11BlendState> blend_state;
    bool initialized = false;
};

PrecipitationRendererDX11::PrecipitationRendererDX11() : impl_(std::make_unique<Impl>()) {}
PrecipitationRendererDX11::~PrecipitationRendererDX11() = default;

bool PrecipitationRendererDX11::initialize(ID3D11Device* device, std::string* out_error) {
    shutdown();
    if (!device) {
        if (out_error)
            *out_error = "null D3D11 device";
        return false;
    }
    impl_->device = device;
    // Only the shipped look is created here (embedded at build time); the others are
    // created by render() the first time a test asks for them.
    if (!ensure_look(kShippedPrecipitationLook, out_error)) {
        shutdown();
        return false;
    }
    bool ok = true;

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(PrecipConstants);
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ok = ok && SUCCEEDED(device->CreateBuffer(&cb, nullptr, &impl_->constants));

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ok = ok && SUCCEEDED(device->CreateSamplerState(&sd, &impl_->linear_clamp));

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    ok = ok && SUCCEEDED(device->CreateRasterizerState(&rd, &impl_->rs_state));

    D3D11_DEPTH_STENCIL_DESC dd{};
    dd.DepthEnable = FALSE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ok = ok && SUCCEEDED(device->CreateDepthStencilState(&dd, &impl_->ds_state));

    D3D11_BLEND_DESC bd{};
    auto& rt = bd.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
    rt.DestBlendAlpha = D3D11_BLEND_ONE;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    ok = ok && SUCCEEDED(device->CreateBlendState(&bd, &impl_->blend_state));

    if (!ok) {
        if (out_error)
            *out_error = "failed to create precipitation pipeline objects";
        shutdown();
        return false;
    }
    impl_->initialized = true;
    return true;
}

void PrecipitationRendererDX11::shutdown() {
    impl_ = std::make_unique<Impl>();
}

bool PrecipitationRendererDX11::ensure_look(uint32_t look, std::string* out_error) {
    if (look >= kPrecipitationLooks || !impl_->device)
        return false;
    if (impl_->vs[look] && impl_->ps[look])
        return true;
    shaders::ShaderMacro vs_macro{}, ps_macro{};
    std::string error;
    if (!shaders::create_vertex_shader(impl_->device.Get(),
                                       precip_request("PrecipVS", "vs_5_0", look, vs_macro),
                                       &impl_->vs[look], &error) ||
        !shaders::create_pixel_shader(impl_->device.Get(),
                                      precip_request("PrecipPS", "ps_5_0", look, ps_macro),
                                      &impl_->ps[look], &error)) {
        impl_->vs[look].Reset();
        impl_->ps[look].Reset();
        if (out_error)
            *out_error = error;
        return false;
    }
    return true;
}

void PrecipitationRendererDX11::precompile() noexcept {
    shaders::ShaderMacro vs_macro{}, ps_macro{};
    const shaders::ShaderRequest requests[2] = {
        precip_request("PrecipVS", "vs_5_0", kShippedPrecipitationLook, vs_macro),
        precip_request("PrecipPS", "ps_5_0", kShippedPrecipitationLook, ps_macro)};
    shaders::precompile_batch(requests, 2);
}

bool PrecipitationRendererDX11::ready() const noexcept {
    return impl_->initialized;
}

bool PrecipitationRendererDX11::render(ID3D11DeviceContext* ctx,
                                       ID3D11ShaderResourceView* scene_depth_srv,
                                       ID3D11RenderTargetView* out_rtv, const EnvCamera& camera,
                                       const PrecipitationParams& params,
                                       const WindFluidSolverDX11& fluid,
                                       ID3D11ShaderResourceView* scene_color_srv) {
    if (!ctx || !impl_->initialized || !scene_depth_srv || !out_rtv || camera.width == 0 ||
        camera.height == 0 || !fluid.has_grid() || !fluid.fluid_srv())
        return false;
    const uint32_t flakes = precipitation_flake_count(params);
    if (flakes == 0)
        return true;

    const KindStyle k = kind_style(params.kind);
    const uint32_t look = std::min(params.look, kPrecipitationLooks - 1);
    if (!ensure_look(look, nullptr))
        return false;
    const LookStyle ls = look_style(params.kind, look, params.rate, params.high_quality);
    const FluidGridInfo mg = fluid.map_grid_info();
    PrecipConstants cb{};
    std::memcpy(cb.view_proj, camera.view_proj, sizeof(cb.view_proj));
    std::memcpy(cb.inv_view_proj, camera.inv_view_proj, sizeof(cb.inv_view_proj));
    cb.camera_pos[0] = camera.position[0];
    cb.camera_pos[1] = camera.position[1];
    cb.camera_pos[2] = camera.position[2];
    cb.camera_pos[3] = camera.reversed_z ? 1.0f : 0.0f;

    // Camera basis from the inverse view-projection, so it matches the projection exactly.
    float c0[3], cx[3], cy[3];
    // With a GPU-built view the shader derives its own basis; the CPU matrices are unset.
    if (!camera.gpu_view) {
        unproject(camera.inv_view_proj, 0.0f, 0.0f, 0.5f, c0);
        unproject(camera.inv_view_proj, 1.0f, 0.0f, 0.5f, cx);
        unproject(camera.inv_view_proj, 0.0f, 1.0f, 0.5f, cy);
        normalized_delta(c0, cx, cb.camera_right);
        normalized_delta(c0, cy, cb.camera_up);
    }
    cb.camera_right[3] = static_cast<float>(static_cast<uint32_t>(params.kind));
    std::memcpy(&cb.camera_up[3], &params.seed, sizeof(float));

    cb.screen_info[0] = static_cast<float>(camera.width);
    cb.screen_info[1] = static_cast<float>(camera.height);
    cb.screen_info[2] = 1.0f / static_cast<float>(camera.width);
    cb.screen_info[3] = 1.0f / static_cast<float>(camera.height);
    cb.grid_window[0] = mg.origin_x;
    cb.grid_window[1] = mg.origin_y;
    cb.grid_window[2] = 1.0f / (static_cast<float>(mg.width) * mg.cell_units);
    cb.grid_window[3] = 1.0f / (static_cast<float>(mg.height) * mg.cell_units);

    // The shader works in float, so time is wrapped to keep flake motion precise. The
    // wrap (about 2.3 hours) is longer than any replay, so its jump is never reached.
    cb.time_wind[0] = static_cast<float>(std::fmod(std::max(params.time, 0.0), 8192.0));
    cb.time_wind[1] = camera.gpu_view ? 1.0f : 0.0f;
    cb.time_wind[2] = params.wind_xy[0];
    cb.time_wind[3] = params.wind_xy[1];
    cb.volume[0] = k.box_size;
    cb.volume[1] = k.box_height;
    cb.volume[2] = std::max(params.height_ceiling, 24.0f);
    cb.volume[3] = k.sand_life;
    cb.kind_a[0] = k.fall;
    cb.kind_a[1] = k.jitter;
    cb.kind_a[2] = k.size * std::clamp(params.size_scale, 0.25f, 3.0f) * ls.size;
    cb.kind_a[3] = k.exposure;
    cb.kind_b[0] = k.follow;
    cb.kind_b[1] = k.sway;
    cb.kind_b[2] = k.opacity;
    cb.kind_b[3] = k.ember;
    cb.albedo[0] = k.albedo[0];
    cb.albedo[1] = k.albedo[1];
    cb.albedo[2] = k.albedo[2];
    cb.albedo[3] = std::max(k.near_fade, camera.near_clip);
    for (int i = 0; i < 3; ++i) {
        cb.sun_dir[i] = params.sun_dir[i];
        cb.sun_color[i] = params.sun_color[i];
        cb.ambient_color[i] = params.ambient_color[i];
        cb.look_fog[i] = ls.fog[i];
    }
    cb.look_a[0] = ls.extinction;
    cb.look_a[1] = ls.exposure;
    cb.look_a[2] = ls.aspect;
    cb.look_a[3] = ls.fine_share;
    cb.look_fog[3] = ls.fine_size;
    cb.look_b[0] = ls.fine_alpha;
    cb.look_b[1] = ls.big_alpha;
    cb.look_b[2] = ls.blur_floor;
    cb.look_b[3] = ls.opacity;
    cb.quality_info[0] = params.high_quality ? 1.0f : 0.0f;
    cb.quality_info[1] = scene_color_srv ? 1.0f : 0.0f;
    cb.quality_info[2] = params.focus_distance > 10.0f ? params.focus_distance : 420.0f;
    cb.quality_info[3] = params.dof_strength > 0.0f ? std::clamp(params.dof_strength, 0.05f, 2.0f) : 0.48f;

    ctx->UpdateSubresource(impl_->constants.Get(), 0, nullptr, &cb, 0, 0);

    D3D11_VIEWPORT vp{
        0.0f, 0.0f, static_cast<float>(camera.width), static_cast<float>(camera.height),
        0.0f, 1.0f};
    ID3D11RenderTargetView* rtvs[1] = {out_rtv};
    ID3D11ShaderResourceView* vs_srvs[6] = {scene_depth_srv, fluid.fluid_srv(), fluid.tops_srv(),
                                            fluid.street_z_srv(), camera.gpu_view,
                                            scene_color_srv};
    ID3D11SamplerState* samps[1] = {impl_->linear_clamp.Get()};
    ID3D11Buffer* cbs[1] = {impl_->constants.Get()};

    ctx->OMSetRenderTargets(1, rtvs, nullptr);
    const float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    ctx->OMSetBlendState(impl_->blend_state.Get(), blend_factor, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(impl_->ds_state.Get(), 0);
    ctx->RSSetState(impl_->rs_state.Get());
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(impl_->vs[look].Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, cbs);
    ctx->VSSetSamplers(0, 1, samps);
    ctx->VSSetShaderResources(0, 6, vs_srvs);
    ctx->PSSetShader(impl_->ps[look].Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cbs);
    ctx->PSSetSamplers(0, 1, samps);
    ctx->PSSetShaderResources(0, 6, vs_srvs);

    ctx->DrawInstanced(6, flakes, 0, 0);

    ID3D11ShaderResourceView* null_srvs[6] = {};
    ID3D11RenderTargetView* null_rtvs[1] = {};
    ctx->VSSetShaderResources(0, 6, null_srvs);
    ctx->PSSetShaderResources(0, 6, null_srvs);
    ctx->OMSetRenderTargets(1, null_rtvs, nullptr);
    return true;
}

} // namespace dolly::env
