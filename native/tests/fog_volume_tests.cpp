// Native C++ and DX11 WARP tests for Localized Fog Volumes (L3-11):
//   1. DLYSCN01 fog volume wire decode, collect_fog_volumes, collect_fog_scatter_lights.
//   2. Pure C++ analytic SDF box/sphere density, soft edge falloff, height falloff, rotation.
//   3. Native-first capability gate (build-6913 pin vs verified pin vs DX11 SDF fallback).
//   4. Live DX11 WARP EnvRendererDX11 raymarch of box & sphere fog volumes with Weather Off,
//      depth occlusion against scene depth, and Stage light volumetric scattering.
#include "dolly_env_render_dx11.hpp"
#include "dolly_fog_volume.hpp"
#include "dolly_map_grid.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_wind_fluid_dx11.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void close_to(float a, float b, float eps, const char* msg) {
    if (!(std::fabs(a - b) <= eps)) {
        std::fprintf(stderr, "FAIL: %s (got %.6f, expected %.6f)\n", msg, a, b);
        ++g_failures;
    }
}

void test_sdf_math() {
    dolly::fog::FogVolume box{};
    box.shape = dolly::fog::Shape::Box;
    box.center[0] = 0.0f;
    box.center[1] = 0.0f;
    box.center[2] = 0.0f;
    box.half_extents[0] = 100.0f;
    box.half_extents[1] = 100.0f;
    box.half_extents[2] = 100.0f;
    box.density = 1.0f;
    box.edge_falloff = 0.5f;
    box.height_falloff = 0.0f;

    const float p_center[3] = {0.0f, 0.0f, 0.0f};
    const float p_mid[3] = {75.0f, 0.0f, 0.0f};
    const float p_out[3] = {105.0f, 0.0f, 0.0f};
    close_to(dolly::fog::evaluate_sdf_density(box, p_center), 1.0f, 1e-4f, "box center density");
    close_to(dolly::fog::evaluate_sdf_density(box, p_mid), 0.5f, 1e-4f, "box mid-feather density");
    close_to(dolly::fog::evaluate_sdf_density(box, p_out), 0.0f, 1e-6f, "box outside density");

    dolly::fog::FogVolume sphere = box;
    sphere.shape = dolly::fog::Shape::Sphere;
    sphere.density = 2.0f;
    sphere.edge_falloff = 0.25f;
    sphere.height_falloff = 0.5f;
    const float p_low[3] = {0.0f, 0.0f, -50.0f};
    const float p_high[3] = {0.0f, 0.0f, 50.0f};
    const float p_corner[3] = {80.0f, 80.0f, 0.0f};
    const float d_low = dolly::fog::evaluate_sdf_density(sphere, p_low);
    const float d_mid = dolly::fog::evaluate_sdf_density(sphere, p_center);
    const float d_high = dolly::fog::evaluate_sdf_density(sphere, p_high);
    check(d_low > d_mid && d_mid > d_high && d_high > 0.0f, "sphere height falloff monotonic");
    close_to(dolly::fog::evaluate_sdf_density(sphere, p_corner), 0.0f, 1e-6f,
             "sphere corner outside");
}

void test_wire_and_sandbox_collection() {
    using namespace dolly::scene_sandbox;
    SceneSandboxWireRow row{};
    row.uid = 17;
    const std::uint32_t hf_byte = 128u; // ~0.502
    row.flags = kRowVisible | kRowFogVolume | (hf_byte << kRowFogHeightShift);
    row.library_index = kFogVolumeIndex;
    row.light_type = kWireSpot; // sphere
    row.position[0] = 200.0f;
    row.position[1] = -80.0f;
    row.position[2] = 120.0f;
    row.angles[1] = 90.0f; // yaw 90 deg
    row.scale = 1.5f;
    row.color[0] = 0.6f;
    row.color[1] = 0.75f;
    row.color[2] = 0.9f;
    row.intensity = 1.25f;
    row.radius = 200.0f;
    row.inner_cone = 0.5f; // hy / hx
    row.outer_cone = 0.25f; // hz / hx
    row.softness = 0.4f;
    std::snprintf(row.name, sizeof(row.name), "Alley Fog");

    Item item{};
    const char* err = nullptr;
    check(decode_row(row, item, &err), "fog_volume wire row decodes");
    check(item.fog_volume() && !item.is_light && !item.plume() && !spawnable(item),
          "fog_volume decoded flags and non-spawnable");
    close_to(item.fog_height_falloff, 128.0f / 255.0f, 1e-4f, "fog_height_falloff unpacked");

    Config cfg{};
    cfg.count = 2;
    cfg.items[0] = item;
    // Also add one visible Stage light for scattering.
    SceneSandboxWireRow lrow{};
    lrow.uid = 18;
    lrow.flags = kRowVisible | kRowLight;
    lrow.library_index = kFirstLightIndex;
    lrow.light_type = kWireOmni;
    lrow.position[0] = 200.0f;
    lrow.position[1] = -80.0f;
    lrow.position[2] = 150.0f;
    lrow.scale = 1.0f;
    lrow.color[0] = 1.0f;
    lrow.color[1] = 0.4f;
    lrow.color[2] = 0.1f;
    lrow.intensity = 8.0f;
    lrow.radius = 600.0f;
    lrow.inner_cone = 20.0f;
    lrow.outer_cone = 45.0f;
    check(decode_row(lrow, cfg.items[1], &err), "scatter light row decodes");

    dolly::fog::FogVolume vols[4]{};
    const std::uint32_t vcount = collect_fog_volumes(cfg, vols, 4);
    check(vcount == 1, "collect_fog_volumes returns 1");
    check(vols[0].shape == dolly::fog::Shape::Sphere, "collected shape is sphere");
    close_to(vols[0].half_extents[0], 300.0f, 1e-3f, "scaled hx");
    close_to(vols[0].half_extents[1], 150.0f, 1e-3f, "scaled hy");
    close_to(vols[0].half_extents[2], 75.0f, 1e-3f, "scaled hz");

    dolly::fog::StageLightScatter lights[4]{};
    const std::uint32_t lcount = collect_fog_scatter_lights(cfg, lights, 4);
    check(lcount == 1, "collect_fog_scatter_lights returns 1");
    close_to(lights[0].intensity, 8.0f, 1e-4f, "scatter light intensity");

    // Reject height bits on non-fog rows.
    auto bad_light = lrow;
    bad_light.flags |= (64u << kRowFogHeightShift);
    Item bad_out{};
    check(!decode_row(bad_light, bad_out), "non-fog row rejects fog height bits");
}

void test_capability_gate() {
    using namespace dolly::fog;
    // Build 6913 bundled pin is offline-probed (live_verified == false) -> DX11 SDF fallback.
    const auto s1 = select_backend(kBuild6913FogVolumePin.client_sha256,
                                   kBuild6913FogVolumePin.scenesystem_sha256, true, false);
    check(s1.backend == Backend::Dx11SdfFallback && s1.build == 6913u &&
              std::strcmp(s1.reason, "unverified_build") == 0,
          "bundled build 6913 pin falls back until live_verified");

    // Once live_verified is true and runtime is ready -> prefers native.
    NativeFogVolumeBuildPin verified = kBuild6913FogVolumePin;
    verified.live_verified = true;
    const auto s2 = select_backend(verified.client_sha256, verified.scenesystem_sha256, true,
                                   false, &verified);
    check(s2.backend == Backend::NativeEnvVolumetricFog &&
              std::strcmp(s2.reason, "verified_native") == 0,
          "verified pin prefers native env_volumetric_fog_volume");

    // Runtime unavailable -> graceful DX11 SDF fallback.
    const auto s3 = select_backend(verified.client_sha256, verified.scenesystem_sha256, false,
                                   false, &verified);
    check(s3.backend == Backend::Dx11SdfFallback &&
              std::strcmp(s3.reason, "native_unavailable") == 0,
          "runtime unavailable falls back to DX11 SDF");

    // Unpinned future build -> graceful DX11 SDF fallback.
    const auto s4 = select_backend("deadbeef", "deadbeef", true, false, &verified);
    check(s4.backend == Backend::Dx11SdfFallback &&
              std::strcmp(s4.reason, "build_not_pinned") == 0,
          "unpinned build falls back to DX11 SDF");

    NullNativeFogVolumeHost null_host;
    check(!null_host.available(), "NullNativeFogVolumeHost reports unavailable");
}

void build_look_at_matrices(const float eye[3], const float target[3], float aspect, float fov_y,
                            float near_z, float far_z, float out_vp[16], float out_ivp[16]) {
    auto norm3 = [](float v[3]) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        v[0] /= l;
        v[1] /= l;
        v[2] /= l;
    };
    float f[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
    norm3(f);
    float up0[3] = {0.0f, 0.0f, 1.0f};
    float r[3] = {f[1] * up0[2] - f[2] * up0[1], f[2] * up0[0] - f[0] * up0[2],
                  f[0] * up0[1] - f[1] * up0[0]};
    norm3(r);
    float u[3] = {r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2],
                  r[0] * f[1] - r[1] * f[0]};

    const float sy = 1.0f / std::tan(fov_y * 0.5f);
    const float sx = sy / aspect;
    // Reversed-Z projection: z_clip = a * z_view + b, w_clip = z_view; z_ndc = 1 at near, 0 at far.
    const float a = -near_z / (far_z - near_z);
    const float b = (near_z * far_z) / (far_z - near_z);

    auto dot = [](const float p[3], const float q[3]) {
        return p[0] * q[0] + p[1] * q[1] + p[2] * q[2];
    };
    float vp[16] = {
        sx * r[0], sx * r[1], sx * r[2], -sx * dot(r, eye),
        sy * u[0], sy * u[1], sy * u[2], -sy * dot(u, eye),
        a * f[0],  a * f[1],  a * f[2],  -a * dot(f, eye) + b,
        f[0],      f[1],      f[2],      -dot(f, eye),
    };
    std::memcpy(out_vp, vp, sizeof(vp));

    // Exact inverse of the row-major column-vector VP matrix via 4x4 Gauss-Jordan.
    double aug[4][8]{};
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j)
            aug[i][j] = vp[i * 4 + j];
        aug[i][4 + i] = 1.0;
    }
    for (int col = 0; col < 4; ++col) {
        int piv = col;
        for (int row = col + 1; row < 4; ++row)
            if (std::fabs(aug[row][col]) > std::fabs(aug[piv][col]))
                piv = row;
        for (int j = 0; j < 8; ++j)
            std::swap(aug[col][j], aug[piv][j]);
        const double inv = 1.0 / aug[col][col];
        for (int j = 0; j < 8; ++j)
            aug[col][j] *= inv;
        for (int row = 0; row < 4; ++row) {
            if (row == col)
                continue;
            const double factor = aug[row][col];
            for (int j = 0; j < 8; ++j)
                aug[row][j] -= factor * aug[col][j];
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            out_ivp[i * 4 + j] = static_cast<float>(aug[i][4 + j]);
}

void test_dx11_warp_sdf_fog_volume() {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1,
                                         D3D11_SDK_VERSION, &device, nullptr, &ctx);
    check(SUCCEEDED(hr) && device && ctx, "create WARP D3D11 device");
    if (!device || !ctx)
        return;

    // Build a simple open 64x64 synthetic map grid covering [-1024..1024] x [-1024..1024].
    dolly::map_grid::MapGrid grid{};
    grid.width = 64;
    grid.height = 64;
    grid.origin_x = -1024.0f;
    grid.origin_y = -1024.0f;
    grid.span_units = 2048.0f;
    grid.cell_units = 32.0f;
    grid.world_z_p05 = 0.0f;
    grid.world_z_p95 = 256.0f;
    grid.street_z_median = 0.0f;
    const std::size_t cells = std::size_t(grid.width) * grid.height;
    grid.air_map.assign(cells, 120u); // open sky
    grid.roof_cover.assign(cells, 0u);
    grid.tops.assign(cells, 0.0f);
    grid.street_z.assign(cells, 0.0f);
    grid.floor_z.assign(cells, {0.0f, dolly::map_grid::kNoFloorZ, dolly::map_grid::kNoFloorZ,
                                dolly::map_grid::kNoFloorZ});
    grid.floor_slab_count.assign(cells, 1u);

    std::string err;
    dolly::env::WindFluidSolverDX11 solver;
    check(solver.initialize(device.Get(), &err), "initialize WindFluidSolverDX11");
    check(solver.upload_map_grid(grid, 64, &err), "upload synthetic map grid");
    dolly::env::WindFluidParams fluid_params{};
    fluid_params.intensity = 0.0f;
    solver.step_dt(ctx.Get(), 1.0f / 60.0f, 0.0, fluid_params, nullptr, 0, nullptr, 0);

    dolly::env::EnvRendererDX11 renderer;
    check(renderer.initialize(device.Get(), &err), "initialize EnvRendererDX11");

    const UINT W = 64, H = 64;
    // Scene color: dark neutral (0.05, 0.05, 0.05).
    std::vector<float> color_init(W * H * 4, 0.05f);
    for (UINT i = 0; i < W * H; ++i)
        color_init[i * 4 + 3] = 1.0f;

    D3D11_TEXTURE2D_DESC cdesc{};
    cdesc.Width = W;
    cdesc.Height = H;
    cdesc.MipLevels = 1;
    cdesc.ArraySize = 1;
    cdesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    cdesc.SampleDesc.Count = 1;
    cdesc.Usage = D3D11_USAGE_DEFAULT;
    cdesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA cdata{color_init.data(), W * 16, 0};
    ComPtr<ID3D11Texture2D> scene_color, out_tex, staging;
    ComPtr<ID3D11ShaderResourceView> color_srv;
    ComPtr<ID3D11RenderTargetView> out_rtv;
    check(SUCCEEDED(device->CreateTexture2D(&cdesc, &cdata, &scene_color)), "create scene_color");
    check(SUCCEEDED(device->CreateShaderResourceView(scene_color.Get(), nullptr, &color_srv)),
          "create color_srv");
    check(SUCCEEDED(device->CreateTexture2D(&cdesc, nullptr, &out_tex)), "create out_tex");
    check(SUCCEEDED(device->CreateRenderTargetView(out_tex.Get(), nullptr, &out_rtv)),
          "create out_rtv");

    D3D11_TEXTURE2D_DESC sdesc = cdesc;
    sdesc.Usage = D3D11_USAGE_STAGING;
    sdesc.BindFlags = 0;
    sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(SUCCEEDED(device->CreateTexture2D(&sdesc, nullptr, &staging)), "create staging");

    // Reversed-Z depth buffer: far plane (0.002 -> ~3000u) everywhere except right-half occluder
    // very close to camera (0.5 -> ~14u), so we can verify depth occlusion!
    std::vector<float> depth_far(W * H, 0.002f);
    std::vector<float> depth_near(W * H, 0.5f);
    D3D11_TEXTURE2D_DESC ddesc{};
    ddesc.Width = W;
    ddesc.Height = H;
    ddesc.MipLevels = 1;
    ddesc.ArraySize = 1;
    ddesc.Format = DXGI_FORMAT_R32_FLOAT;
    ddesc.SampleDesc.Count = 1;
    ddesc.Usage = D3D11_USAGE_DEFAULT;
    ddesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA ddata_far{depth_far.data(), W * 4, 0};
    D3D11_SUBRESOURCE_DATA ddata_near{depth_near.data(), W * 4, 0};
    ComPtr<ID3D11Texture2D> depth_far_tex, depth_near_tex;
    ComPtr<ID3D11ShaderResourceView> depth_far_srv, depth_near_srv;
    check(SUCCEEDED(device->CreateTexture2D(&ddesc, &ddata_far, &depth_far_tex)), "create far depth");
    check(SUCCEEDED(device->CreateShaderResourceView(depth_far_tex.Get(), nullptr, &depth_far_srv)),
          "create far depth srv");
    check(SUCCEEDED(device->CreateTexture2D(&ddesc, &ddata_near, &depth_near_tex)),
          "create near depth");
    check(SUCCEEDED(device->CreateShaderResourceView(depth_near_tex.Get(), nullptr, &depth_near_srv)),
          "create near depth srv");

    // Camera at (0, -400, 80) looking toward (0, 0, 80).
    dolly::env::EnvCamera cam{};
    cam.position[0] = 0.0f;
    cam.position[1] = -400.0f;
    cam.position[2] = 80.0f;
    cam.near_clip = 7.0f;
    cam.far_clip = 16000.0f;
    cam.width = W;
    cam.height = H;
    cam.reversed_z = true;
    const float target[3] = {0.0f, 0.0f, 80.0f};
    build_look_at_matrices(cam.position, target, 1.0f, 1.0472f, cam.near_clip, cam.far_clip,
                           cam.view_proj, cam.inv_view_proj);

    // Weather Off: localized fog volume should still render cleanly!
    dolly::env::EnvRenderParams params{};
    params.preset = dolly::env::AtmospherePreset::Off;
    params.intensity = 0.0f;
    params.enable_coating = false;
    params.enable_emitter_plumes = false;
    params.standalone_plumes = true;
    params.allow_half_res = false;
    params.march_steps = 48;

    dolly::fog::FogVolume vol{};
    vol.shape = dolly::fog::Shape::Box;
    vol.center[0] = 0.0f;
    vol.center[1] = 0.0f;
    vol.center[2] = 80.0f;
    vol.half_extents[0] = 140.0f;
    vol.half_extents[1] = 140.0f;
    vol.half_extents[2] = 100.0f;
    vol.color[0] = 0.4f;
    vol.color[1] = 0.7f;
    vol.color[2] = 0.95f;
    vol.density = 1.8f;
    vol.edge_falloff = 0.2f;
    vol.height_falloff = 0.1f;

    auto read_center_rgb = [&](float rgb[3]) {
        ctx->CopyResource(staging.Get(), out_tex.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "map staging");
        const auto* row = static_cast<const float*>(
            static_cast<const void*>(static_cast<const uint8_t*>(mapped.pData) +
                                     std::size_t(H / 2) * mapped.RowPitch));
        rgb[0] = row[(W / 2) * 4 + 0];
        rgb[1] = row[(W / 2) * 4 + 1];
        rgb[2] = row[(W / 2) * 4 + 2];
        ctx->Unmap(staging.Get(), 0);
    };

    // 1) Box fog volume with far depth: center pixel must brighten with blue-tinted fog.
    renderer.set_fog_volumes(&vol, 1);
    renderer.set_fog_scatter_lights(nullptr, 0);
    check(renderer.render(ctx.Get(), color_srv.Get(), depth_far_srv.Get(), out_rtv.Get(), cam,
                          params, solver, nullptr, 0),
          "WARP render box fog volume");
    float box_rgb[3]{};
    read_center_rgb(box_rgb);
    check(box_rgb[2] > 0.12f && box_rgb[2] > box_rgb[0],
          "box fog volume visibly scatters blue-tinted fog at center");

    // 2) Add warm Stage light inside the fog volume: red channel must increase noticeably!
    dolly::fog::StageLightScatter light{};
    light.position[0] = 0.0f;
    light.position[1] = -20.0f;
    light.position[2] = 80.0f;
    light.radius = 400.0f;
    light.color[0] = 1.0f;
    light.color[1] = 0.25f;
    light.color[2] = 0.05f;
    light.intensity = 6.0f;
    renderer.set_fog_scatter_lights(&light, 1);
    check(renderer.render(ctx.Get(), color_srv.Get(), depth_far_srv.Get(), out_rtv.Get(), cam,
                          params, solver, nullptr, 0),
          "WARP render box fog volume with Stage scatter light");
    float lit_rgb[3]{};
    read_center_rgb(lit_rgb);
    check(lit_rgb[0] > box_rgb[0] + 0.05f,
          "Stage light visibly scatters warm light inside localized fog volume");

    // 3) Depth occlusion: near occluder in front of the fog volume must match clean scene color.
    check(renderer.render(ctx.Get(), color_srv.Get(), depth_near_srv.Get(), out_rtv.Get(), cam,
                          params, solver, nullptr, 0),
          "WARP render depth-occluded fog volume");
    float occ_rgb[3]{};
    read_center_rgb(occ_rgb);
    close_to(occ_rgb[0], 0.05f, 0.01f, "occluded fog volume matches clean scene R");
    close_to(occ_rgb[2], 0.05f, 0.01f, "occluded fog volume matches clean scene B");

    // 4) Sphere fog volume with far depth.
    vol.shape = dolly::fog::Shape::Sphere;
    renderer.set_fog_volumes(&vol, 1);
    renderer.set_fog_scatter_lights(nullptr, 0);
    check(renderer.render(ctx.Get(), color_srv.Get(), depth_far_srv.Get(), out_rtv.Get(), cam,
                          params, solver, nullptr, 0),
          "WARP render sphere fog volume");
    float sph_rgb[3]{};
    read_center_rgb(sph_rgb);
    check(sph_rgb[2] > 0.12f && sph_rgb[2] > sph_rgb[0],
          "sphere fog volume visibly scatters blue-tinted fog at center");
}

} // namespace

int main() {
    test_sdf_math();
    test_wire_and_sandbox_collection();
    test_capability_gate();
    test_dx11_warp_sdf_fog_volume();
    if (g_failures == 0) {
        std::printf("fog_volume_tests: ALL PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "fog_volume_tests: %d FAILED\n", g_failures);
    return 1;
}
