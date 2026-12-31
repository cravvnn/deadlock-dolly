// DX11 WARP ResizeBuffers + Export Fault-Injection E2E CTest:
//   (a) Real DX11 WARP device + DXGI swapchain exercising weather_runtime,
//       post_fx_runtime, lens_rain_runtime, hero_relight, custom_mesh_dx11,
//       pip_dx11::Resources, and player_capture::crypto_* (verifying exact
//       AddRef/Release refcounts on gCryptoSceneDsvTex), then triggering full
//       GPU pipeline release + IDXGISwapChain::ResizeBuffers to a new
//       resolution and asserting SUCCEEDED(hr) + post-resize recovery.
//   (b) custom_mesh_dx11 AsyncMeshWorker + PrecompiledMeshShaders enqueue,
//       shutdown(), re-enqueue + async completion, and rapid shutdown cycles
//       under a deadlock watchdog.
//   (c) dolly_video_win fault injection:
//       - Mid-take video::reset_resources() on an open-ended (max_frames == 0)
//         active recording transitions to State::failed (never State::completed)
//         with DXGI_ERROR_MODE_CHANGE_IN_PROGRESS and publishes no truncated MP4.
//       - Blocking directories at .shot.json, .camera-track.json, and
//         aov_manifest.json cause State::failed with descriptive error messages,
//         while non-camera/non-AOV exports still reach State::completed.
//       - Lifted max_frames bound accepts >65535 (e.g. 70000) and refuses
//         kMaxFrames + 1 with a descriptive status().error and E_INVALIDARG.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>

#include "dolly_atmosphere.hpp"
#include "dolly_camera_pip_dx11.hpp"
#include "dolly_custom_mesh_dx11.hpp"
#include "dolly_depth_scene.hpp"
#include "dolly_editor.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_hero_relight_dx11.hpp"
#include "dolly_lens_rain_runtime.hpp"
#include "dolly_lens_rain_wire.hpp"
#include "dolly_media.hpp"
#include "dolly_player_capture.hpp"
#include "dolly_post_fx_runtime.hpp"
#include "dolly_post_fx_wire.hpp"
#include "dolly_protocol.hpp"
#include "dolly_scene_sandbox.hpp"
#include "dolly_video.hpp"
#include "dolly_weather_runtime.hpp"
#include "dolly_weather_state.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

// Minimal stubs for editor symbols referenced by dolly_post_fx_runtime_win.cpp.
namespace dolly {
video::Status editor_recording_status() noexcept {
    return video::status();
}
std::shared_ptr<const wave2::PostFxExt> editor_wave2_post_fx() noexcept {
    return {};
}
}  // namespace dolly

namespace {

using Microsoft::WRL::ComPtr;

void require(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        std::fflush(stderr);
        std::exit(1);
    }
}

ULONG refcount_of(IUnknown* obj) noexcept {
    if (!obj)
        return 0;
    obj->AddRef();
    return obj->Release();
}

bool terminal(dolly::video::State s) noexcept {
    using dolly::video::State;
    return s == State::completed || s == State::failed || s == State::cancelled;
}

bool wait_terminal(DWORD timeout_ms = 15000) noexcept {
    const auto until = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < until) {
        if (terminal(dolly::video::status().state))
            return true;
        Sleep(5);
    }
    return false;
}

bool file_exists(const std::wstring& path) noexcept {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void remove_tree_quiet(const std::wstring& path) noexcept {
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(path), ec);
}

struct SceneTargets {
    ComPtr<ID3D11Texture2D> depth_tex;
    ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11ShaderResourceView> depth_srv;
    ComPtr<ID3D11Texture2D> hdr_tex;
    ComPtr<ID3D11RenderTargetView> hdr_rtv;
    ComPtr<ID3D11Texture2D> matte_tex;
    ComPtr<ID3D11ShaderResourceView> matte_srv;
};

SceneTargets create_scene_targets(ID3D11Device* dev, UINT w, UINT h, const char* dsv_debug_name) {
    SceneTargets out{};

    std::vector<float> init_depth(static_cast<std::size_t>(w) * h, 0.05f);
    D3D11_TEXTURE2D_DESC dd{};
    dd.Width = w;
    dd.Height = h;
    dd.MipLevels = 1;
    dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_R32_TYPELESS;
    dd.SampleDesc.Count = 1;
    dd.Usage = D3D11_USAGE_DEFAULT;
    dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA dinit{init_depth.data(), w * 4u, 0};
    require(SUCCEEDED(dev->CreateTexture2D(&dd, &dinit, &out.depth_tex)),
            "Create scene depth texture");
    if (dsv_debug_name && *dsv_debug_name) {
        require(SUCCEEDED(out.depth_tex->SetPrivateData(
                    WKPDID_D3DDebugObjectName, static_cast<UINT>(std::strlen(dsv_debug_name)),
                    dsv_debug_name)),
                "Tag scene depth texture with Source 2 debug name");
    }

    D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
    dsvd.Format = DXGI_FORMAT_D32_FLOAT;
    dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    require(SUCCEEDED(dev->CreateDepthStencilView(out.depth_tex.Get(), &dsvd, &out.dsv)),
            "Create scene DSV");

    D3D11_SHADER_RESOURCE_VIEW_DESC dsrvd{};
    dsrvd.Format = DXGI_FORMAT_R32_FLOAT;
    dsrvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    dsrvd.Texture2D.MipLevels = 1;
    require(SUCCEEDED(dev->CreateShaderResourceView(out.depth_tex.Get(), &dsrvd, &out.depth_srv)),
            "Create scene depth SRV");

    D3D11_TEXTURE2D_DESC hd{};
    hd.Width = w;
    hd.Height = h;
    hd.MipLevels = 1;
    hd.ArraySize = 1;
    hd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    hd.SampleDesc.Count = 1;
    hd.Usage = D3D11_USAGE_DEFAULT;
    hd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    require(SUCCEEDED(dev->CreateTexture2D(&hd, nullptr, &out.hdr_tex)), "Create HDR texture");
    require(SUCCEEDED(dev->CreateRenderTargetView(out.hdr_tex.Get(), nullptr, &out.hdr_rtv)),
            "Create HDR RTV");

    std::vector<std::uint8_t> init_matte(static_cast<std::size_t>(w) * h, 1u);
    D3D11_TEXTURE2D_DESC md{};
    md.Width = w;
    md.Height = h;
    md.MipLevels = 1;
    md.ArraySize = 1;
    md.Format = DXGI_FORMAT_R8_UINT;
    md.SampleDesc.Count = 1;
    md.Usage = D3D11_USAGE_DEFAULT;
    md.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA minit{init_matte.data(), w, 0};
    require(SUCCEEDED(dev->CreateTexture2D(&md, &minit, &out.matte_tex)),
            "Create hero matte texture");
    D3D11_SHADER_RESOURCE_VIEW_DESC msrvd{};
    msrvd.Format = DXGI_FORMAT_R8_UINT;
    msrvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    msrvd.Texture2D.MipLevels = 1;
    require(SUCCEEDED(dev->CreateShaderResourceView(out.matte_tex.Get(), &msrvd, &out.matte_srv)),
            "Create hero matte SRV");

    return out;
}

void populate_runtime_shm(std::vector<unsigned char>& shm) {
    shm.assign(dolly::kMappingBytes, 0u);

    // Enable Atmosphere fog so weather_runtime allocates GPU passes.
    atmosphere::Wire atmo{};
    std::memcpy(atmo.magic, atmosphere::kWireMagic, sizeof(atmo.magic));
    atmo.sequence = 2u;
    atmo.abi = atmosphere::kWireAbi;
    atmo.flags = 0u;
    atmo.sky_kind = static_cast<std::uint32_t>(atmosphere::SkyKind::Off);
    atmo.sky_index = 0u;
    atmo.fog_color[0] = 0.25f;
    atmo.fog_color[1] = 0.30f;
    atmo.fog_color[2] = 0.40f;
    atmo.fog_alpha = 0.45f;
    atmo.fog_start = 200.0f;
    atmo.fog_end = 4000.0f;
    atmo.sky_yaw = 0.0f;
    atmo.sky_exposure = 1.0f;
    std::memcpy(shm.data() + atmosphere::kWireOffset, &atmo, sizeof(atmo));

    // Enable Lens Rain so lens_rain_runtime allocates DX11 resources.
    lens_rain::WireExtras lr{};
    std::memcpy(lr.magic, lens_rain::kWireMagic, sizeof(lr.magic));
    lr.sequence = 2u;
    lr.abi = lens_rain::kWireAbiExtras;
    lr.flags = lens_rain::kWireFlagEnabled;
    lr.start_tick = 1;
    lr.amount = 0.6f;
    lr.size = 1.0f;
    lr.slide = 1.0f;
    lr.trails = 0.4f;
    lr.refraction = 0.7f;
    lr.softness = 0.5f;
    lr.motion_reaction = 0.0f;
    lr.wet_ground = 0.0f;
    std::memcpy(shm.data() + lens_rain::kWireOffset, &lr, sizeof(lr));

    // Enable Post-FX vignette + grain so post_fx_runtime allocates DX11 resources.
    post_fx::Wire pfx{};
    std::memcpy(pfx.magic, post_fx::kWireMagic, sizeof(pfx.magic));
    pfx.sequence = 2u;
    pfx.abi = post_fx::kWireAbi;
    pfx.flags = post_fx::kFlagVignette | post_fx::kFlagGrain;
    pfx.warp = post_fx::kWarpOff;
    pfx.preset = post_fx::kDefaultPreset;
    for (unsigned i = 0; i < post_fx::kParamCount; ++i)
        pfx.values[i] = post_fx::kDefaults[i];
    std::memcpy(shm.data() + post_fx::kWireOffset, &pfx, sizeof(pfx));
}

void test_part_a_dx11_resize_and_crypto_dsv_refs(IDXGISwapChain* chain, ID3D11Device* dev,
                                                 ID3D11DeviceContext* ctx) {
    using namespace dolly;

    ComPtr<ID3D11Texture2D> bb;
    ComPtr<ID3D11RenderTargetView> rtv;
    require(SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                       reinterpret_cast<void**>(bb.GetAddressOf()))),
            "Part A: GetBuffer(0) initial");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv)),
            "Part A: CreateRenderTargetView initial");

    const float clear_col[4] = {0.15f, 0.25f, 0.35f, 1.0f};
    ctx->ClearRenderTargetView(rtv.Get(), clear_col);

    SceneTargets st320 =
        create_scene_targets(dev, 320, 240, "scratchrendertarget_depth_320x240_test.vtex");
    SceneTargets st640 =
        create_scene_targets(dev, 640, 480, "scratchrendertarget_depth_640x480_test.vtex");

    // 1. Verify gCryptoSceneDsvTex AddRef / self-assign / replacement / reset refcounts.
    {
        const ULONG base320 = refcount_of(st320.depth_tex.Get());
        const ULONG base640 = refcount_of(st640.depth_tex.Get());

        player_capture::crypto_set_armed(true, aov::kMaskCryptoHero);
        ID3D11RenderTargetView* rtv320[1] = {st320.hdr_rtv.Get()};
        player_capture::crypto_observe_om(ctx, 1u, rtv320, st320.dsv.Get());
        require(refcount_of(st320.depth_tex.Get()) == base320 + 1u,
                "Part A: gCryptoSceneDsvTex AddRef'd matched DSV texture (+1)");

        // Repeating the same DSV must NOT double-AddRef.
        player_capture::crypto_observe_om(ctx, 1u, rtv320, st320.dsv.Get());
        require(refcount_of(st320.depth_tex.Get()) == base320 + 1u,
                "Part A: repeated crypto_observe_om on same DSV does not leak ref");

        // Replacing with a larger scene DSV must Release old and AddRef new.
        ID3D11RenderTargetView* rtv640[1] = {st640.hdr_rtv.Get()};
        player_capture::crypto_observe_om(ctx, 1u, rtv640, st640.dsv.Get());
        require(refcount_of(st320.depth_tex.Get()) == base320,
                "Part A: replacing gCryptoSceneDsvTex released previous DSV texture");
        require(refcount_of(st640.depth_tex.Get()) == base640 + 1u,
                "Part A: replacing gCryptoSceneDsvTex AddRef'd new DSV texture");

        // Reset releases the held DSV reference cleanly.
        player_capture::crypto_reset_resources();
        require(refcount_of(st640.depth_tex.Get()) == base640,
                "Part A: crypto_reset_resources released gCryptoSceneDsvTex");

        // Standalone hero matte arm + observe + reset must also release cleanly.
        player_capture::crypto_set_armed(false, 0u);
        player_capture::hero_matte_set_armed(true);
        player_capture::crypto_observe_om(ctx, 1u, rtv320, st320.dsv.Get());
        require(refcount_of(st320.depth_tex.Get()) == base320 + 1u,
                "Part A: hero matte path AddRef'd gCryptoSceneDsvTex");
        player_capture::hero_matte_reset_resources();
        require(refcount_of(st320.depth_tex.Get()) == base320,
                "Part A: hero_matte_reset_resources released gCryptoSceneDsvTex");
        player_capture::hero_matte_set_armed(false);
    }

    // 2. Exercise weather_runtime, lens_rain_runtime, post_fx_runtime,
    //    hero_relight, custom_mesh_dx11, and pip_dx11::Resources on the swapchain.
    std::vector<unsigned char> shm;
    populate_runtime_shm(shm);

    weather_runtime::poll_editor_block(shm.data());
    weather_runtime::publish_clock(1.0, 1.0 / 60.0, true, false, false);
    lens_rain_runtime::poll_editor_block(shm.data());
    const float cam_pos[3] = {100.0f, 0.0f, 64.0f};
    const float cam_ang[3] = {0.0f, 0.0f, 0.0f};
    lens_rain_runtime::publish_view(1.0, false, cam_pos, cam_ang, 1.0);
    post_fx_runtime::poll_editor_block(shm.data());
    post_fx_runtime::publish_view(90.0f, 1.0, false, 1.0);

    depth::SceneFrame scene_frame{};
    scene_frame.result = depth::SceneResult::ready;
    scene_frame.width = 320;
    scene_frame.height = 240;
    scene_frame.depth_override = st320.depth_tex.Get();

    const float identity_m[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    hero_relight::IsolationLight iso_light{};
    iso_light.position[0] = 0.0f;
    iso_light.position[1] = 0.0f;
    iso_light.position[2] = 64.0f;
    iso_light.radius = 512.0f;
    iso_light.intensity = 2.0f;
    iso_light.isolation_mode = 1u;
    require(hero_relight::render_explicit(dev, ctx, rtv.Get(), st320.matte_srv.Get(),
                                          st320.depth_srv.Get(), 320, 240, identity_m, cam_pos,
                                          &iso_light, 1u),
            "Part A: hero_relight::render_explicit succeeded");

    custom_mesh_dx11::CpuMesh text_mesh;
    require(custom_mesh_dx11::build_text3d_mesh("TEST", "Arial", 24.0f, 6.0f, 0.5f, text_mesh),
            "Part A: build_text3d_mesh succeeded");
    custom_mesh_dx11::ExplicitInstance mesh_inst{};
    mesh_inst.item.uid = 1;
    mesh_inst.item.flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
    mesh_inst.item.library_index = scene_sandbox::kText3dIndex;
    mesh_inst.item.scale = 1.0f;
    mesh_inst.mesh.uid = 1;
    mesh_inst.mesh.mesh_kind = custom_mesh_wire::kMeshKindText3d;
    mesh_inst.mesh.shader_mode = custom_mesh_wire::kShaderUnlit;
    mesh_inst.mesh.flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagDoubleSided;
    mesh_inst.mesh.tint_rgba[0] = 1.0f;
    mesh_inst.mesh.tint_rgba[1] = 0.8f;
    mesh_inst.mesh.tint_rgba[2] = 0.2f;
    mesh_inst.mesh.tint_rgba[3] = 1.0f;
    mesh_inst.override_cpu_mesh = &text_mesh;
    const float vp[16] = {
        -0.002f, 0.012f, 0.000f, 0.0f,
         0.000f, 0.000f, 0.016f, 0.0f,
         0.004f, 0.000f, 0.000f, 0.5f,
         0.000f, 0.000f, 0.000f, 1.0f,
    };
    require(custom_mesh_dx11::render_explicit(dev, ctx, rtv.Get(), st320.depth_tex.Get(), 320, 240,
                                              vp, cam_pos, true, &mesh_inst, 1u) != nullptr,
            "Part A: custom_mesh_dx11::render_explicit succeeded");

    weather_runtime::render(dev, ctx, chain, rtv.Get(), &scene_frame);
    require(lens_rain_runtime::wants_render(), "Part A: lens_rain_runtime wants render");
    lens_rain_runtime::render(dev, ctx, rtv.Get());
    require(post_fx_runtime::wants_render(), "Part A: post_fx_runtime wants render");
    post_fx_runtime::render(dev, ctx, rtv.Get());

    ::pip_dx11::Resources pip;
    require(pip.snapshot(dev, ctx, bb.Get()), "Part A: pip snapshot succeeded");
    require(pip.capture(dev, ctx, bb.Get(), 160, 90), "Part A: pip capture succeeded");

    // 3. Full GPU pipeline release matching release_gpu_pipeline_resources().
    hdr_tap::begin_resize();
    hdr_tap::reset_resources();
    player_capture::crypto_reset_resources();
    player_capture::hero_matte_reset_resources();
    hero_relight::release_gpu();
    custom_mesh_dx11::release_gpu();
    video::reset_resources();
    weather_runtime::release();
    lens_rain_runtime::release();
    post_fx_runtime::release();
    pip.release();

    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->ClearState();
    ctx->Flush();
    rtv.Reset();
    bb.Reset();

    // 4. ResizeBuffers to a new resolution MUST succeed (proves zero leaked backbuffer refs).
    const HRESULT resize_hr = chain->ResizeBuffers(1, 640, 480, DXGI_FORMAT_UNKNOWN, 0);
    hdr_tap::end_resize();
    require(SUCCEEDED(resize_hr),
            "Part A: IDXGISwapChain::ResizeBuffers(640x480) succeeded with zero leaked refs");

    // 5. Verify post-resize recovery at 640x480.
    require(SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                       reinterpret_cast<void**>(bb.GetAddressOf()))),
            "Part A: GetBuffer(0) after resize");
    D3D11_TEXTURE2D_DESC bb_desc{};
    bb->GetDesc(&bb_desc);
    require(bb_desc.Width == 640 && bb_desc.Height == 480,
            "Part A: resized backbuffer has 640x480 dimensions");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv)),
            "Part A: CreateRenderTargetView after resize");
    ctx->ClearRenderTargetView(rtv.Get(), clear_col);
    lens_rain_runtime::render(dev, ctx, rtv.Get());
    post_fx_runtime::render(dev, ctx, rtv.Get());
    require(custom_mesh_dx11::render_explicit(dev, ctx, rtv.Get(), st640.depth_tex.Get(), 640, 480,
                                              vp, cam_pos, true, &mesh_inst, 1u) != nullptr,
            "Part A: custom_mesh_dx11 recovered after resize");

    // Clean release before Part B.
    weather_runtime::release();
    lens_rain_runtime::release();
    post_fx_runtime::release();
    hero_relight::release_gpu();
    custom_mesh_dx11::release_gpu();
    ctx->ClearState();
    ctx->Flush();
}

void test_part_b_custom_mesh_async_worker_shutdown(IDXGISwapChain* chain, ID3D11Device* dev,
                                                   ID3D11DeviceContext* ctx) {
    using namespace dolly;

    std::atomic<bool> done{false};
    std::thread watchdog([&]() {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!done.load(std::memory_order_acquire)) {
            if (std::chrono::steady_clock::now() >= deadline) {
                std::fprintf(stderr, "FAIL: Part B watchdog timeout in custom_mesh_dx11::shutdown\n");
                std::fflush(stderr);
                std::_Exit(2);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
    });

    ComPtr<ID3D11Texture2D> bb;
    ComPtr<ID3D11RenderTargetView> rtv;
    require(SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                       reinterpret_cast<void**>(bb.GetAddressOf()))),
            "Part B: GetBuffer(0)");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv)),
            "Part B: CreateRenderTargetView");
    D3D11_TEXTURE2D_DESC bb_desc{};
    bb->GetDesc(&bb_desc);
    SceneTargets st = create_scene_targets(dev, bb_desc.Width, bb_desc.Height, nullptr);

    depth::SceneFrame frame{};
    frame.result = depth::SceneResult::ready;
    frame.width = bb_desc.Width;
    frame.height = bb_desc.Height;
    frame.depth_override = st.depth_tex.Get();

    auto configure_text = [](std::uint32_t uid, const char* text) {
        custom_mesh_wire::Config mcfg{};
        mcfg.sequence = uid * 2u;
        mcfg.count = 1;
        mcfg.rows[0].uid = uid;
        mcfg.rows[0].mesh_kind = custom_mesh_wire::kMeshKindText3d;
        mcfg.rows[0].shader_mode = custom_mesh_wire::kShaderUnlit;
        mcfg.rows[0].flags = custom_mesh_wire::kFlagUnlitOverride | custom_mesh_wire::kFlagDoubleSided;
        mcfg.rows[0].tint_rgba[0] = 1.0f;
        mcfg.rows[0].tint_rgba[1] = 1.0f;
        mcfg.rows[0].tint_rgba[2] = 1.0f;
        mcfg.rows[0].tint_rgba[3] = 1.0f;
        mcfg.rows[0].text_size = 24.0f;
        mcfg.rows[0].text_extrude = 4.0f;
        mcfg.rows[0].text_bevel = 0.25f;
        std::snprintf(mcfg.rows[0].font_name, sizeof(mcfg.rows[0].font_name), "Arial");
        std::snprintf(mcfg.rows[0].source_text_or_path, sizeof(mcfg.rows[0].source_text_or_path),
                      "%s", text);
        custom_mesh_dx11::update_config(mcfg);

        scene_sandbox::Config scfg{};
        scfg.sequence = uid * 2u;
        scfg.active = true;
        scfg.count = 1;
        scfg.items[0].uid = uid;
        scfg.items[0].flags = scene_sandbox::kRowVisible | scene_sandbox::kRowCustomMesh;
        scfg.items[0].library_index = scene_sandbox::kText3dIndex;
        scfg.items[0].scale = 1.0f;
        custom_mesh_dx11::submit_scene(scfg);
    };

    // Cycle 1: enqueue async build + precompile, then cleanly shutdown().
    configure_text(10u, "CYCLE1");
    require(custom_mesh_dx11::wants_render(), "Part B: wants_render before Cycle 1 shutdown");
    for (int i = 0; i < 40; ++i) {
        if (custom_mesh_dx11::render(dev, ctx, rtv.Get(), &frame) != nullptr)
            break;
        Sleep(10);
    }
    custom_mesh_dx11::shutdown();
    require(!custom_mesh_dx11::wants_render() && custom_mesh_dx11::active_count() == 0,
            "Part B: shutdown() cleared active custom mesh state");

    // Cycle 2: re-enqueue after shutdown() and verify lazily restarted AsyncMeshWorker
    // actually builds and completes the mesh so render() produces effective_depth.
    configure_text(20u, "RELOAD_AFTER_SHUTDOWN");
    ID3D11Texture2D* rendered = nullptr;
    const auto wait_until = GetTickCount64() + 10000;
    while (!rendered && GetTickCount64() < wait_until) {
        rendered = custom_mesh_dx11::render(dev, ctx, rtv.Get(), &frame);
        if (!rendered)
            Sleep(10);
    }
    require(rendered != nullptr,
            "Part B: AsyncMeshWorker lazily restarted after shutdown() and completed mesh build");
    custom_mesh_dx11::shutdown();

    // Cycle 3: rapid enqueue + immediate shutdown cycles with zero hangs.
    for (std::uint32_t k = 0; k < 5; ++k) {
        char label[32]{};
        std::snprintf(label, sizeof(label), "RAPID_%u", k);
        configure_text(30u + k, label);
        (void)custom_mesh_dx11::render(dev, ctx, rtv.Get(), &frame);
        custom_mesh_dx11::shutdown();
    }

    // Cycle 4: concurrent multi-threaded stress running render() on the WARP DX11
    // thread while another thread repeatedly calls shutdown_workers() (matching
    // bridge_win.cpp::release_worker_session()). Must never UAF gGpu.mesh_depth_tex,
    // hang, or leave runaway worker threads behind.
    {
        configure_text(100u, "CONCURRENT_BASE");
        const auto warm_until = GetTickCount64() + 10000;
        ID3D11Texture2D* warmed = nullptr;
        while (!warmed && GetTickCount64() < warm_until) {
            warmed = custom_mesh_dx11::render(dev, ctx, rtv.Get(), &frame);
            if (!warmed)
                Sleep(10);
        }
        require(warmed != nullptr, "Part B Cycle 4: warmup mesh render succeeded");

        std::atomic<bool> stop_stress{false};
        std::atomic<std::uint32_t> shutdown_calls{0};
        std::thread worker_stopper([&]() {
            while (!stop_stress.load(std::memory_order_acquire)) {
                custom_mesh_dx11::shutdown_workers();
                shutdown_calls.fetch_add(1, std::memory_order_relaxed);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        for (std::uint32_t iter = 0; iter < 80; ++iter) {
            char label[32]{};
            if ((iter % 3u) == 0u) {
                configure_text(100u, "CONCURRENT_BASE");
            } else {
                std::snprintf(label, sizeof(label), "STRESS_%u", iter);
                configure_text(101u + (iter % 15u), label);
            }
            ID3D11Texture2D* depth = custom_mesh_dx11::render(dev, ctx, rtv.Get(), &frame);
            if (depth) {
                ComPtr<ID3D11Texture2D> hold = depth;
                D3D11_TEXTURE2D_DESC d{};
                hold->GetDesc(&d);
                require(d.Width == bb_desc.Width && d.Height == bb_desc.Height,
                        "Part B Cycle 4: rendered mesh_depth_tex stayed live with valid desc");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        stop_stress.store(true, std::memory_order_release);
        worker_stopper.join();
        require(shutdown_calls.load(std::memory_order_relaxed) > 0,
                "Part B Cycle 4: concurrent shutdown_workers() executed");

        custom_mesh_dx11::shutdown_workers();
        configure_text(200u, "POST_CONCURRENT_STRESS");
        ID3D11Texture2D* recovered = nullptr;
        const auto rec_until = GetTickCount64() + 10000;
        while (!recovered && GetTickCount64() < rec_until) {
            recovered = custom_mesh_dx11::render(dev, ctx, rtv.Get(), &frame);
            if (!recovered)
                Sleep(10);
        }
        require(recovered != nullptr,
                "Part B Cycle 4: custom_mesh_dx11 recovered cleanly after concurrent shutdown_workers()");
        custom_mesh_dx11::shutdown();
    }

    done.store(true, std::memory_order_release);
    watchdog.join();
    ctx->ClearState();
    ctx->Flush();
}

void test_part_c_video_fault_injection(IDXGISwapChain* chain, ID3D11Device* dev,
                                       ID3D11DeviceContext* ctx) {
    using namespace dolly::video;

    ComPtr<ID3D11Texture2D> bb;
    ComPtr<ID3D11RenderTargetView> rtv;
    require(SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                       reinterpret_cast<void**>(bb.GetAddressOf()))),
            "Part C: GetBuffer(0)");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv)),
            "Part C: CreateRenderTargetView");

    wchar_t tmp_dir[MAX_PATH]{};
    require(GetTempPathW(MAX_PATH, tmp_dir) != 0, "Part C: GetTempPathW");
    const std::wstring prefix =
        std::wstring(tmp_dir) + L"DollyDx11Fault-" + std::to_wstring(GetCurrentProcessId());

    // 1. Lifted max_frames bound + descriptive error on out-of-bounds.
    {
        const std::wstring oob_path = prefix + L"-oob.mp4";
        Options bad{};
        bad.path = oob_path.c_str();
        bad.fps = 30;
        bad.bitrate = 2000000;
        bad.max_frames = kMaxFrames + 1u;
        require(!start(bad), "Part C1: max_frames == kMaxFrames + 1 is refused");
        const Status st = status();
        require(st.error[0] != 0, "Part C1: out-of-bounds max_frames records descriptive status error");
        require(st.error_code == static_cast<std::uint32_t>(E_INVALIDARG),
                "Part C1: out-of-bounds max_frames records E_INVALIDARG");

        const std::wstring lifted_path = prefix + L"-lifted.mp4";
        Options lifted{};
        lifted.path = lifted_path.c_str();
        lifted.fps = 60;
        lifted.bitrate = 2000000;
        lifted.max_frames = 70000u;  // Strictly above legacy 65535 cap.
        require(start(lifted), "Part C1: max_frames == 70000 (> 65535) is accepted");
        stop(true);
        require(wait_terminal(), "Part C1: cancelled lifted take reaches terminal state");
        require(status().state == State::cancelled, "Part C1: lifted take cancelled cleanly");
        shutdown();
        reset_resources();
        DeleteFileW(lifted_path.c_str());
    }

    // 2. Mid-take reset_resources() on an open-ended (max_frames == 0) recording MUST fail,
    //    NEVER silently mark State::completed.
    {
        const std::wstring resize_mp4 = prefix + L"-resize-midtake.mp4";
        DeleteFileW(resize_mp4.c_str());
        Options opts{};
        opts.path = resize_mp4.c_str();
        opts.fps = 30;
        opts.bitrate = 2000000;
        opts.fixed_step = false;
        opts.max_frames = 0;
        require(start(opts), "Part C2: open-ended recording starts");

        const auto deadline = GetTickCount64() + 15000;
        while (GetTickCount64() < deadline) {
            const float color[4] = {0.2f, 0.6f, 0.8f, 1.0f};
            ctx->ClearRenderTargetView(rtv.Get(), color);
            capture(chain, dev, ctx);
            chain->Present(0, 0);
            const Status st = status();
            require(st.state != State::failed, "Part C2: recording stayed healthy prior to resize");
            if (st.state == State::recording && st.frames_written >= 2)
                break;
            Sleep(12);
        }
        require(status().state == State::recording && status().frames_written >= 2,
                "Part C2: open-ended take reached active recording with written frames");

        // Simulate window resize / DXGI device reset mid-take.
        reset_resources();
        require(wait_terminal(), "Part C2: mid-take reset_resources reaches terminal state");
        const Status st = status();
        require(st.state == State::failed,
                "Part C2: mid-take reset_resources reports State::failed (never State::completed)");
        require(st.error_code == static_cast<std::uint32_t>(DXGI_ERROR_MODE_CHANGE_IN_PROGRESS),
                "Part C2: error_code is DXGI_ERROR_MODE_CHANGE_IN_PROGRESS");
        require(st.error[0] != 0, "Part C2: error text describes resize/reset interruption");
        require(!file_exists(resize_mp4),
                "Part C2: truncated MP4 was not published after mid-take resize");

        shutdown();
        reset_resources();
        DeleteFileW(resize_mp4.c_str());
        DeleteFileW((resize_mp4 + L".shot.json").c_str());
    }

    // 2b. reset_resources() while a take is already finalizing / after quiesce_producers()
    //     MUST NOT fail or corrupt the finalizing take (OutcomeAgrees: completed <=> kept).
    {
        const std::wstring fin_mp4 = prefix + L"-resize-finalizing.mp4";
        DeleteFileW(fin_mp4.c_str());
        DeleteFileW((fin_mp4 + L".shot.json").c_str());
        Options opts{};
        opts.path = fin_mp4.c_str();
        opts.fps = 30;
        opts.bitrate = 2000000;
        opts.fixed_step = true;
        opts.max_frames = 0;
        require(start(opts), "Part C2b: finalizing-resize take starts");

        const auto start_deadline = GetTickCount64() + 10000;
        while (status().state == State::starting && GetTickCount64() < start_deadline) {
            const float color[4] = {0.2f, 0.4f, 0.7f, 1.0f};
            ctx->ClearRenderTargetView(rtv.Get(), color);
            capture(chain, dev, ctx);
            chain->Present(0, 0);
            Sleep(2);
        }
        require(status().state == State::recording, "Part C2b: entered recording");

        const auto rec_deadline = GetTickCount64() + 15000;
        while (status().frames_written < 16 && GetTickCount64() < rec_deadline) {
            const float color[4] = {0.3f, 0.5f, 0.8f, 1.0f};
            ctx->ClearRenderTargetView(rtv.Get(), color);
            capture(chain, dev, ctx);
            chain->Present(0, 0);
            require(status().state != State::failed, "Part C2b: healthy prior to stop");
            Sleep(2);
        }
        require(status().frames_written >= 16, "Part C2b: captured >= 16 frames before stop");

        // Request normal stop and drain all GPU staging slots synchronously so the
        // encoder immediately enters State::finalizing and calls quiesce_producers().
        stop(false);
        for (unsigned d = 0; d < 4; ++d) {
            capture(chain, dev, ctx);
            chain->Present(0, 0);
        }
        const auto fin_deadline = GetTickCount64() + 5000;
        State observed = status().state;
        while (observed != State::finalizing && !terminal(observed) &&
               GetTickCount64() < fin_deadline) {
            SwitchToThread();
            observed = status().state;
        }
        if (observed == State::finalizing) {
            // Allow quiesce_producers() to close ready while MF Finalize() is still running.
            Sleep(2);
        }
        reset_resources();

        require(wait_terminal(), "Part C2b: finalizing take reaches terminal state after reset_resources");
        const Status st = status();
        require(st.state == State::completed,
                "Part C2b: reset_resources() during finalization does not fail the take");
        require(st.error_code == 0, "Part C2b: finalizing take has zero error code");
        require(st.frames_dropped == 0, "Part C2b: finalizing take dropped zero frames");
        require(file_exists(fin_mp4),
                "Part C2b: finalizing MP4 was published intact after reset_resources()");

        shutdown();
        reset_resources();
        DeleteFileW(fin_mp4.c_str());
        DeleteFileW((fin_mp4 + L".shot.json").c_str());
    }

    auto run_two_frame_take = [&](const Options& opts, bool provide_hdr) {
        require(start(opts), "Part C3: bounded take starts");
        const auto start_deadline = GetTickCount64() + 10000;
        while (status().state == State::starting && GetTickCount64() < start_deadline) {
            const float color[4] = {0.1f, 0.3f, 0.5f, 1.0f};
            ctx->ClearRenderTargetView(rtv.Get(), color);
            capture(chain, dev, ctx, nullptr, -1.0, false);
            chain->Present(0, 0);
            Sleep(5);
        }
        require(status().state == State::recording, "Part C3: bounded take entered recording");

        const CameraSample cam{{10.0, 20.0, 30.0}, {0.0, 45.0, 0.0}, 90.0};
        for (unsigned i = 0; i < 2; ++i) {
            const double phase = static_cast<double>(i) / 30.0;
            const float color[4] = {0.4f, 0.2f * static_cast<float>(i + 1), 0.7f, 1.0f};
            ctx->ClearRenderTargetView(rtv.Get(), color);
            publish_path_replay_time(true, phase, false, &cam);
            if (provide_hdr) {
                dolly::hdr_tap::CapturedFrame hdr{};
                hdr.width = 16;
                hdr.height = 16;
                hdr.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                hdr.tap_point = dolly::hdr_tap::TapPoint::TapA;
                hdr.proof.max_luminance = 2.0f;
                hdr.proof.fraction_gt_one = 0.25f;
                hdr.proof.proven_hdr = true;
                hdr.rgba16f.assign(16u * 16u * 4u, 0x3C00u);  // 1.0f in IEEE binary16
                capture(chain, dev, ctx, nullptr, phase, true, &hdr);
            } else {
                capture(chain, dev, ctx, nullptr, phase, true);
            }
            chain->Present(0, 0);
            Sleep(4);
        }

        const auto drain_deadline = GetTickCount64() + 15000;
        while (!terminal(status().state) && GetTickCount64() < drain_deadline) {
            capture(chain, dev, ctx, nullptr, -1.0, false);
            chain->Present(0, 0);
            Sleep(5);
        }
        require(terminal(status().state), "Part C3: bounded take reached terminal state");
    };

    // 3a. Blocking directory at .shot.json -> State::failed.
    {
        const std::wstring mp4 = prefix + L"-shot-block.mp4";
        const std::wstring blocker = mp4 + L".shot.json";
        remove_tree_quiet(blocker);
        DeleteFileW(mp4.c_str());
        require(CreateDirectoryW(blocker.c_str(), nullptr) != 0,
                "Part C3a: create blocking directory at .shot.json");

        Options opts{};
        opts.path = mp4.c_str();
        opts.fps = 30;
        opts.bitrate = 2000000;
        opts.fixed_step = true;
        opts.shot_only = true;
        opts.max_frames = 2;
        run_two_frame_take(opts, false);

        const Status st = status();
        require(st.state == State::failed,
                "Part C3a: blocked .shot.json write reports State::failed");
        require(std::wcsstr(st.error, L"shot.json") != nullptr,
                "Part C3a: error identifies .shot.json failure");
        require(!file_exists(mp4),
                "Part C3a: blocked .shot.json publishes no orphaned MP4");
        shutdown();
        reset_resources();
        DeleteFileW(mp4.c_str());
        remove_tree_quiet(blocker);
    }

    // 3b. Blocking directory at .camera-track.json -> State::failed.
    {
        const std::wstring mp4 = prefix + L"-cam-block.mp4";
        const std::wstring blocker = mp4 + L".camera-track.json";
        remove_tree_quiet(blocker);
        DeleteFileW(mp4.c_str());
        DeleteFileW((mp4 + L".shot.json").c_str());
        require(CreateDirectoryW(blocker.c_str(), nullptr) != 0,
                "Part C3b: create blocking directory at .camera-track.json");

        Options opts{};
        opts.path = mp4.c_str();
        opts.fps = 30;
        opts.bitrate = 2000000;
        opts.fixed_step = true;
        opts.shot_only = true;
        opts.camera_track = true;
        opts.max_frames = 2;
        run_two_frame_take(opts, false);

        const Status st = status();
        require(st.state == State::failed,
                "Part C3b: blocked .camera-track.json write reports State::failed");
        require(std::wcsstr(st.error, L"camera-track.json") != nullptr,
                "Part C3b: error identifies .camera-track.json failure");
        require(!file_exists(mp4),
                "Part C3b: blocked .camera-track.json publishes no orphaned MP4");
        require(!file_exists(mp4 + L".shot.json"),
                "Part C3b: blocked .camera-track.json rolls back .shot.json created by this take");
        shutdown();
        reset_resources();
        DeleteFileW(mp4.c_str());
        DeleteFileW((mp4 + L".shot.json").c_str());
        remove_tree_quiet(blocker);
    }

    // 3c. Blocking directory at aov_manifest.json -> State::failed.
    {
        const std::wstring mp4 = prefix + L"-aov-block.mp4";
        const std::wstring aov_dir = prefix + L"-aov-dir";
        const std::wstring blocker = aov_dir + L"\\aov_manifest.json";
        remove_tree_quiet(aov_dir);
        DeleteFileW(mp4.c_str());
        DeleteFileW((mp4 + L".shot.json").c_str());
        require(CreateDirectoryW(aov_dir.c_str(), nullptr) != 0, "Part C3c: create AOV directory");
        require(CreateDirectoryW(blocker.c_str(), nullptr) != 0,
                "Part C3c: create blocking directory at aov_manifest.json");

        Options opts{};
        opts.path = mp4.c_str();
        opts.fps = 30;
        opts.bitrate = 2000000;
        opts.fixed_step = true;
        opts.shot_only = true;
        opts.max_frames = 2;
        opts.aov_mask = dolly::aov::kMaskBeautyHdr;
        opts.aov_flags = 0u;
        opts.aov_dir = aov_dir.c_str();
        run_two_frame_take(opts, true);

        const Status st = status();
        require(st.state == State::failed,
                "Part C3c: blocked aov_manifest.json write reports State::failed");
        require(std::wcsstr(st.error, L"aov_manifest.json") != nullptr,
                "Part C3c: error identifies aov_manifest.json failure");
        require(!file_exists(mp4),
                "Part C3c: blocked aov_manifest.json publishes no orphaned MP4");
        require(!file_exists(mp4 + L".shot.json"),
                "Part C3c: blocked aov_manifest.json rolls back .shot.json created by this take");
        shutdown();
        reset_resources();
        DeleteFileW(mp4.c_str());
        DeleteFileW((mp4 + L".shot.json").c_str());
        remove_tree_quiet(aov_dir);
    }

    // 3d. Non-camera, non-AOV bounded take still completes cleanly.
    {
        const std::wstring mp4 = prefix + L"-clean.mp4";
        DeleteFileW(mp4.c_str());
        DeleteFileW((mp4 + L".shot.json").c_str());

        Options opts{};
        opts.path = mp4.c_str();
        opts.fps = 30;
        opts.bitrate = 2000000;
        opts.fixed_step = true;
        opts.shot_only = true;
        opts.camera_track = false;
        opts.max_frames = 2;
        run_two_frame_take(opts, false);

        const Status st = status();
        require(st.state == State::completed && st.frames_written == 2,
                "Part C3d: clean non-camera/non-AOV export still reaches State::completed");
        require(file_exists(mp4),
                "Part C3d: clean non-camera/non-AOV export published MP4");
        shutdown();
        reset_resources();
        DeleteFileW(mp4.c_str());
        DeleteFileW((mp4 + L".shot.json").c_str());
    }
}

}  // namespace

int main() {
    HWND window = CreateWindowExW(0, L"STATIC", L"Dolly DX11 resize fault test",
                                  WS_OVERLAPPEDWINDOW, 0, 0, 320, 240, nullptr, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
    require(window != nullptr, "Create offscreen HWND");

    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferDesc.Width = 320;
    desc.BufferDesc.Height = 240;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    ComPtr<IDXGISwapChain> chain;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    const HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &desc, &chain,
        &dev, nullptr, &ctx);
    require(SUCCEEDED(hr), "Create DX11 WARP device and DXGI swapchain");

    test_part_a_dx11_resize_and_crypto_dsv_refs(chain.Get(), dev.Get(), ctx.Get());
    test_part_b_custom_mesh_async_worker_shutdown(chain.Get(), dev.Get(), ctx.Get());
    test_part_c_video_fault_injection(chain.Get(), dev.Get(), ctx.Get());

    dolly::custom_mesh_dx11::shutdown();
    dolly::video::shutdown();
    dolly::video::reset_resources();
    ctx.Reset();
    dev.Reset();
    chain.Reset();
    DestroyWindow(window);

    std::puts("DX11 WARP ResizeBuffers, custom mesh shutdown, and video fault-injection tests passed.");
    return 0;
}
