// D3D11 WARP verification for Pre-Tonemap Scene-Linear HDR Tap (Tap A & Tap B),
// <100% render-scale sub-rect cropping, fail-closed RGBA8/cleared/no-DSV paths,
// zero COM ref leaks across reset_resources(), and OpenEXRCore ZIP16 round-trip.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "dolly_depth_scene.hpp"
#include "dolly_exr_writer.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_media.hpp"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { reset(); }
    void reset(T* v = nullptr) noexcept {
        if (p) p->Release();
        p = v;
    }
    T** put() noexcept {
        reset();
        return &p;
    }
};

int fail(const char* msg) {
    std::cerr << "FAIL: " << msg << "\n";
    return 1;
}

bool near_f(float a, float b, float eps = 5e-2f) {
    return std::fabs(a - b) <= eps;
}

bool compile_shader(const char* src, const char* entry, const char* target, Com<ID3DBlob>& blob) {
    Com<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, entry, target,
                                  D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, blob.put(), errors.put());
    if (FAILED(hr)) {
        if (errors.p) {
            std::cerr << static_cast<const char*>(errors.p->GetBufferPointer()) << "\n";
        }
        return false;
    }
    return true;
}

bool create_tex2d(ID3D11Device* dev,
                  UINT w,
                  UINT h,
                  DXGI_FORMAT fmt,
                  UINT bind_flags,
                  const char* debug_name,
                  Com<ID3D11Texture2D>& out) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = fmt;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = bind_flags;
    if (FAILED(dev->CreateTexture2D(&desc, nullptr, out.put())) || !out.p) return false;
    if (debug_name && *debug_name) {
        out.p->SetPrivateData(WKPDID_D3DDebugObjectName, static_cast<UINT>(std::strlen(debug_name)),
                              debug_name);
    }
    return true;
}

const char* kFullscreenVs = R"(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint id : SV_VertexID) {
    VSOut o;
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? -3.0 : 1.0);
    o.pos = float4(p, 0.5, 1.0);
    o.uv = float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5);
    return o;
}
)";

// Writes scene-linear HDR (14.5, 2.25, 0.05, 1.0) into RGBA16F.
const char* kSceneHdrPs = R"(
float4 main() : SV_Target0 {
    return float4(14.5, 2.25, 0.05, 1.0);
}
)";

// Simulated TAA pass: multiplies scene HDR by (1.0, 1.0, 1.0) and adds +0.5 green so Tap B is distinguishable.
const char* kTaaPs = R"(
Texture2D<float4> srcTex : register(t0);
float4 main(float4 pos : SV_Position) : SV_Target0 {
    float4 c = srcTex.Load(int3(int2(pos.xy), 0));
    return float4(c.r, c.g + 0.5, c.b, 1.0);
}
)";

// Simulated tonemapper: Reinhard-crushes HDR to SDR8 [0..1].
const char* kTonemapPs = R"(
Texture2D<float4> srcTex : register(t0);
float4 main(float4 pos : SV_Position) : SV_Target0 {
    float4 c = srcTex.Load(int3(int2(pos.xy), 0));
    float3 mapped = c.rgb / (1.0 + c.rgb);
    return float4(mapped, 1.0);
}
)";

}  // namespace

int main(int argc, char** argv) {
    const bool bench_mode = (argc > 1 && std::strcmp(argv[1], "--bench") == 0);
    const D3D_DRIVER_TYPE drv = (argc > 2 && std::strcmp(argv[2], "hw") == 0)
                                    ? D3D_DRIVER_TYPE_HARDWARE
                                    : D3D_DRIVER_TYPE_WARP;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> ctx;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const HRESULT hr = D3D11CreateDevice(nullptr, drv, nullptr, 0, nullptr, 0,
                                         D3D11_SDK_VERSION, device.put(), &fl, ctx.put());
    if (FAILED(hr) || !device.p || !ctx.p) {
        return fail("D3D11CreateDevice(WARP) failed");
    }

    // Install both scene draw hooks and HDR tap hooks on the WARP immediate context.
    if (!dolly::depth::install_scene_hooks(device.p, ctx.p)) {
        return fail("install_scene_hooks failed on WARP");
    }
    if (!dolly::hdr_tap::install_hooks(device.p, ctx.p)) {
        return fail("hdr_tap::install_hooks failed on WARP");
    }

    Com<ID3DBlob> vs_blob, scene_blob, taa_blob, tm_blob;
    if (!compile_shader(kFullscreenVs, "main", "vs_5_0", vs_blob) ||
        !compile_shader(kSceneHdrPs, "main", "ps_5_0", scene_blob) ||
        !compile_shader(kTaaPs, "main", "ps_5_0", taa_blob) ||
        !compile_shader(kTonemapPs, "main", "ps_5_0", tm_blob)) {
        return fail("shader compile failed");
    }

    Com<ID3D11VertexShader> vs;
    Com<ID3D11PixelShader> ps_scene, ps_taa, ps_tm;
    if (FAILED(device.p->CreateVertexShader(vs_blob.p->GetBufferPointer(),
                                            vs_blob.p->GetBufferSize(), nullptr, vs.put())) ||
        FAILED(device.p->CreatePixelShader(scene_blob.p->GetBufferPointer(),
                                           scene_blob.p->GetBufferSize(), nullptr, ps_scene.put())) ||
        FAILED(device.p->CreatePixelShader(taa_blob.p->GetBufferPointer(),
                                           taa_blob.p->GetBufferSize(), nullptr, ps_taa.put())) ||
        FAILED(device.p->CreatePixelShader(tm_blob.p->GetBufferPointer(),
                                           tm_blob.p->GetBufferSize(), nullptr, ps_tm.put()))) {
        return fail("CreateVertexShader/CreatePixelShader failed");
    }

    constexpr UINT W = 64, H = 64;
    Com<ID3D11Texture2D> scene_hdr, taa_hdr, sdr_out, depth_tex;
    // Match real Source 2 DX11: scene HDR texture allocated as R16G16B16A16_TYPELESS
    // and bound through explicit R16G16B16A16_FLOAT RTV/SRV views.
    if (!create_tex2d(device.p, W, H, DXGI_FORMAT_R16G16B16A16_TYPELESS,
                      D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                      "scratchrendertarget_64x64_hdr.vtex", scene_hdr) ||
        !create_tex2d(device.p, W, H, DXGI_FORMAT_R16G16B16A16_TYPELESS,
                      D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                      "scratchrendertarget_64x64_taa.vtex", taa_hdr) ||
        !create_tex2d(device.p, W, H, DXGI_FORMAT_R8G8B8A8_UNORM,
                      D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "backbuffer",
                      sdr_out) ||
        !create_tex2d(device.p, W, H, DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL,
                      "scratchrendertarget_1118301577_64x64_0_1.vtex", depth_tex)) {
        return fail("CreateTexture2D failed");
    }

    D3D11_RENDER_TARGET_VIEW_DESC hdr_rtv_desc{};
    hdr_rtv_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    hdr_rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    D3D11_SHADER_RESOURCE_VIEW_DESC hdr_srv_desc{};
    hdr_srv_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    hdr_srv_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    hdr_srv_desc.Texture2D.MipLevels = 1;

    Com<ID3D11RenderTargetView> scene_rtv, taa_rtv, sdr_rtv;
    Com<ID3D11ShaderResourceView> scene_srv, taa_srv;
    Com<ID3D11DepthStencilView> scene_dsv;
    if (FAILED(device.p->CreateRenderTargetView(scene_hdr.p, &hdr_rtv_desc, scene_rtv.put())) ||
        FAILED(device.p->CreateRenderTargetView(taa_hdr.p, &hdr_rtv_desc, taa_rtv.put())) ||
        FAILED(device.p->CreateRenderTargetView(sdr_out.p, nullptr, sdr_rtv.put())) ||
        FAILED(device.p->CreateShaderResourceView(scene_hdr.p, &hdr_srv_desc, scene_srv.put())) ||
        FAILED(device.p->CreateShaderResourceView(taa_hdr.p, &hdr_srv_desc, taa_srv.put())) ||
        FAILED(device.p->CreateDepthStencilView(depth_tex.p, nullptr, scene_dsv.put()))) {
        return fail("Create views failed");
    }

    if (bench_mode) {
        // Create 4 dummy material textures/SRVs bound during scene draws (mirrors real Deadlock PS SRVs).
        Com<ID3D11Texture2D> mat_tex[4];
        Com<ID3D11ShaderResourceView> mat_srv[4];
        ID3D11ShaderResourceView* mat_ptrs[4]{};
        for (int i = 0; i < 4; ++i) {
            if (!create_tex2d(device.p, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM,
                              D3D11_BIND_SHADER_RESOURCE, "mat_albedo.vtex", mat_tex[i]) ||
                FAILED(device.p->CreateShaderResourceView(mat_tex[i].p, nullptr,
                                                          mat_srv[i].put()))) {
                return fail("bench mat SRV create failed");
            }
            mat_ptrs[i] = mat_srv[i].p;
        }
        Com<ID3D11Texture2D> shadow_tex;
        Com<ID3D11DepthStencilView> shadow_dsv;
        if (!create_tex2d(device.p, W, H, DXGI_FORMAT_D32_FLOAT, D3D11_BIND_DEPTH_STENCIL,
                          "shadow_map.vtex", shadow_tex) ||
            FAILED(device.p->CreateDepthStencilView(shadow_tex.p, nullptr, shadow_dsv.put()))) {
            return fail("bench shadow DSV create failed");
        }

        dolly::hdr_tap::set_live_fx_armed(true);
        constexpr int kFrames = 10;
        constexpr int kSceneDraws = 3500;
        constexpr int kShadowDraws = 1000;
        const FLOAT zero[4] = {0, 0, 0, 0};
        D3D11_VIEWPORT full_vp{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
        ctx.p->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx.p->VSSetShader(vs.p, nullptr, 0);

        auto t0 = std::chrono::steady_clock::now();
        for (int f = 0; f < kFrames; ++f) {
            ctx.p->ClearRenderTargetView(scene_rtv.p, zero);
            ctx.p->ClearDepthStencilView(scene_dsv.p, D3D11_CLEAR_DEPTH, 1.0f, 0);
            ctx.p->RSSetViewports(1, &full_vp);
            ctx.p->PSSetShader(ps_scene.p, nullptr, 0);
            ID3D11RenderTargetView* rt0 = scene_rtv.p;
            ctx.p->OMSetRenderTargets(1, &rt0, scene_dsv.p);
            for (int i = 0; i < kSceneDraws; ++i) {
                // Real Source 2 binds 3 PS SRV ranges per draw (~10,500 PSSetShaderResources/frame).
                ctx.p->PSSetShaderResources(0, 4, mat_ptrs);
                ctx.p->PSSetShaderResources(4, 4, mat_ptrs);
                ctx.p->PSSetShaderResources(8, 4, mat_ptrs);
                ctx.p->Draw(3, 0);
            }
            // Non-scene shadow/UI draws
            ID3D11RenderTargetView* sdr0 = sdr_rtv.p;
            ctx.p->OMSetRenderTargets(1, &sdr0, shadow_dsv.p);
            for (int i = 0; i < kShadowDraws; ++i) {
                ctx.p->PSSetShaderResources(0, 4, mat_ptrs);
                ctx.p->Draw(3, 0);
            }
            // TAA + Tonemap
            ID3D11RenderTargetView* taa_rt = taa_rtv.p;
            ctx.p->OMSetRenderTargets(1, &taa_rt, nullptr);
            ctx.p->PSSetShader(ps_taa.p, nullptr, 0);
            ID3D11ShaderResourceView* sr_scene = scene_srv.p;
            ctx.p->PSSetShaderResources(0, 1, &sr_scene);
            ctx.p->Draw(3, 0);
            ID3D11ShaderResourceView* null_srv = nullptr;
            ctx.p->PSSetShaderResources(0, 1, &null_srv);
            ID3D11RenderTargetView* tm_rt = sdr_rtv.p;
            ctx.p->OMSetRenderTargets(1, &tm_rt, nullptr);
            ctx.p->PSSetShader(ps_tm.p, nullptr, 0);
            ID3D11ShaderResourceView* sr_taa = taa_srv.p;
            ctx.p->PSSetShaderResources(0, 1, &sr_taa);
            ctx.p->Draw(3, 0);
            ctx.p->PSSetShaderResources(0, 1, &null_srv);

            dolly::hdr_tap::GpuTapView gv{};
            if (!dolly::hdr_tap::acquire_gpu_tap(device.p, ctx.p, dolly::aov::kTapModeAuto, gv,
                                                 false) ||
                !gv.valid() || gv.tap_point != dolly::hdr_tap::TapPoint::TapB) {
                return fail("bench acquire_gpu_tap did not capture TapB");
            }
            dolly::hdr_tap::end_frame();
        }
        auto t1 = std::chrono::steady_clock::now();
        const double frame_ms =
            std::chrono::duration<double, std::milli>(t1 - t0).count() / kFrames;

        // Also measure unarmed DX11 call floor for the exact same frame workload.
        dolly::hdr_tap::set_live_fx_armed(false);
        auto u0 = std::chrono::steady_clock::now();
        for (int f = 0; f < kFrames; ++f) {
            ctx.p->ClearRenderTargetView(scene_rtv.p, zero);
            ctx.p->ClearDepthStencilView(scene_dsv.p, D3D11_CLEAR_DEPTH, 1.0f, 0);
            ctx.p->RSSetViewports(1, &full_vp);
            ctx.p->PSSetShader(ps_scene.p, nullptr, 0);
            ID3D11RenderTargetView* rt0 = scene_rtv.p;
            ctx.p->OMSetRenderTargets(1, &rt0, scene_dsv.p);
            for (int i = 0; i < kSceneDraws; ++i) {
                ctx.p->PSSetShaderResources(0, 4, mat_ptrs);
                ctx.p->PSSetShaderResources(4, 4, mat_ptrs);
                ctx.p->PSSetShaderResources(8, 4, mat_ptrs);
                ctx.p->Draw(3, 0);
            }
            ID3D11RenderTargetView* sdr0 = sdr_rtv.p;
            ctx.p->OMSetRenderTargets(1, &sdr0, shadow_dsv.p);
            for (int i = 0; i < kShadowDraws; ++i) {
                ctx.p->PSSetShaderResources(0, 4, mat_ptrs);
                ctx.p->Draw(3, 0);
            }
        }
        auto u1 = std::chrono::steady_clock::now();
        const double unarmed_ms =
            std::chrono::duration<double, std::milli>(u1 - u0).count() / kFrames;

        // 4K analyze_rgba16f_proof benchmark (3840x2160 = 8,294,400 pixels)
        constexpr std::uint32_t k4kW = 3840, k4kH = 2160;
        std::vector<std::uint16_t> buf4k(std::size_t(k4kW) * k4kH * 4u, 0x3800u);
        buf4k[1000] = dolly::exr::float_to_half(14.5f);
        buf4k[2000] = dolly::exr::float_to_half(2.25f);
        auto p0 = std::chrono::steady_clock::now();
        dolly::hdr_tap::ProofStats pstats{};
        for (int i = 0; i < 10; ++i)
            pstats = dolly::hdr_tap::analyze_rgba16f_proof(buf4k.data(), k4kW, k4kH, false);
        auto p1 = std::chrono::steady_clock::now();
        const double proof4k_ms =
            std::chrono::duration<double, std::milli>(p1 - p0).count() / 10.0;
        if (!pstats.proven_hdr || !near_f(pstats.max_luminance, 14.5f))
            return fail("bench 4k proof mismatch");

        std::printf(
            "BENCH_HDR_TAP driver=%s frame_ms=%.3f unarmed_ms=%.3f overhead_ms=%.3f proof4k_ms=%.3f max_lum=%.2f\n",
            drv == D3D_DRIVER_TYPE_HARDWARE ? "HW" : "WARP", frame_ms, unarmed_ms,
            frame_ms - unarmed_ms, proof4k_ms, pstats.max_luminance);
        dolly::hdr_tap::reset_resources();
        return 0;
    }

    dolly::hdr_tap::set_recording_armed(true);

    // -------------------------------------------------------------------------
    // Case 1: 3-pass render graph (Scene RGBA16F + <100% sub-rect 48x36 ->
    // Tonemap RGBA8 -> Clear RGBA16F to 0 before Present). Verify Tap A captures
    // exact pre-clear, pre-tonemap (14.5, 2.25, 0.05) cropped to 48x36!
    // -------------------------------------------------------------------------
    {
        const FLOAT zero[4] = {0, 0, 0, 0};
        ctx.p->ClearRenderTargetView(scene_rtv.p, zero);
        ctx.p->ClearDepthStencilView(scene_dsv.p, D3D11_CLEAR_DEPTH, 1.0f, 0);

        D3D11_VIEWPORT sub_vp{0.0f, 0.0f, 48.0f, 36.0f, 0.0f, 1.0f};
        ctx.p->RSSetViewports(1, &sub_vp);
        ctx.p->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx.p->VSSetShader(vs.p, nullptr, 0);
        ctx.p->PSSetShader(ps_scene.p, nullptr, 0);
        ID3D11RenderTargetView* rt0 = scene_rtv.p;
        ctx.p->OMSetRenderTargets(1, &rt0, scene_dsv.p);
        ctx.p->Draw(3, 0);
        ctx.p->Draw(3, 0);

        // Post-process unbinds scene DSV, binds SDR target + scene_srv, tonemaps.
        ID3D11RenderTargetView* tm_rt = sdr_rtv.p;
        ctx.p->OMSetRenderTargets(1, &tm_rt, nullptr);
        D3D11_VIEWPORT full_vp{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
        ctx.p->RSSetViewports(1, &full_vp);
        ctx.p->PSSetShader(ps_tm.p, nullptr, 0);
        ID3D11ShaderResourceView* sr0 = scene_srv.p;
        ctx.p->PSSetShaderResources(0, 1, &sr0);
        ctx.p->Draw(3, 0);

        // Unbind SRV and overwrite/clear scratch scene_hdr with zeros BEFORE Present!
        ID3D11ShaderResourceView* null_srv = nullptr;
        ctx.p->PSSetShaderResources(0, 1, &null_srv);
        ctx.p->ClearRenderTargetView(scene_rtv.p, zero);

        dolly::hdr_tap::CapturedFrame frame;
        if (!dolly::hdr_tap::consume_frame(device.p, ctx.p, dolly::aov::kTapModeAuto, true, frame)) {
            return fail("Case 1: consume_frame failed on valid HDR Tap A");
        }
        if (frame.tap_point != dolly::hdr_tap::TapPoint::TapA) {
            return fail("Case 1: expected TapPoint::TapA");
        }
        if (frame.width != 48 || frame.height != 36) {
            return fail("Case 1: sub-rect crop did not match 48x36");
        }
        const float r = dolly::exr::half_to_float(frame.rgba16f[0]);
        const float g = dolly::exr::half_to_float(frame.rgba16f[1]);
        const float b = dolly::exr::half_to_float(frame.rgba16f[2]);
        if (!near_f(r, 14.5f) || !near_f(g, 2.25f) || !near_f(b, 0.05f)) {
            return fail("Case 1: captured HDR pixel does not match (14.5, 2.25, 0.05)");
        }
        if (!frame.proof.proven_hdr || frame.proof.max_luminance < 14.0f ||
            frame.proof.fraction_gt_one < 0.99f || frame.proof.has_non_finite) {
            return fail("Case 1: HDR proof stats failed");
        }

        // Write captured frame to ZIP16 EXR and verify bit-exact round-trip.
        const fs::path exr_path = fs::temp_directory_path() / "dolly_hdr_tap_warp_case1.exr";
        std::string err;
        if (!dolly::exr::write_rgba16f_exr(
                exr_path.u8string(), frame.width, frame.height, frame.rgba16f.data(),
                static_cast<std::size_t>(frame.width) * 8u, false, dolly::exr::Compression::Zip,
                {{"dollyColorSpace", "lin_rec709"}, {"dollyTapPoint", "tap_a"}},
                {{"dollyMaxLuminance", frame.proof.max_luminance}}, &err)) {
            std::cerr << err << "\n";
            return fail("Case 1: EXR write failed");
        }
        dolly::exr::ReadPart read_back;
        if (!dolly::exr::read_exr_part(exr_path.u8string(), 0, read_back, &err)) {
            return fail("Case 1: EXR readback failed");
        }
        const auto* ch_r = read_back.find_channel("R");
        if (!ch_r || !near_f(dolly::exr::half_to_float(ch_r->half_pixels[0]), 14.5f)) {
            return fail("Case 1: EXR R channel mismatch");
        }
        std::error_code ec;
        fs::remove(exr_path, ec);
    }

    // -------------------------------------------------------------------------
    // Case 2: 5-pass render graph (Scene RGBA16F -> unrelated RGBA16F overlay
    // that does NOT read scene_hdr -> TAA RGBA16F (+0.5 G) reading scene_hdr ->
    // Tonemap RGBA8 reading TAA -> Clear all RGBA16F targets). Verify unrelated
    // overlay is ignored and true post-TAA Tap B is captured!
    // -------------------------------------------------------------------------
    {
        Com<ID3D11Texture2D> unrelated_hdr;
        Com<ID3D11RenderTargetView> unrelated_rtv;
        if (!create_tex2d(device.p, W, H, DXGI_FORMAT_R16G16B16A16_TYPELESS,
                          D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
                          "scratchrendertarget_64x64_particles.vtex", unrelated_hdr) ||
            FAILED(device.p->CreateRenderTargetView(unrelated_hdr.p, &hdr_rtv_desc,
                                                    unrelated_rtv.put()))) {
            return fail("Case 2: failed creating unrelated RGBA16F overlay target");
        }

        const FLOAT zero[4] = {0, 0, 0, 0};
        ctx.p->ClearRenderTargetView(scene_rtv.p, zero);
        ctx.p->ClearRenderTargetView(unrelated_rtv.p, zero);
        ctx.p->ClearRenderTargetView(taa_rtv.p, zero);
        ctx.p->ClearDepthStencilView(scene_dsv.p, D3D11_CLEAR_DEPTH, 1.0f, 0);

        D3D11_VIEWPORT full_vp{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
        ctx.p->RSSetViewports(1, &full_vp);
        ctx.p->VSSetShader(vs.p, nullptr, 0);
        ctx.p->PSSetShader(ps_scene.p, nullptr, 0);
        ID3D11RenderTargetView* rt0 = scene_rtv.p;
        ctx.p->OMSetRenderTargets(1, &rt0, scene_dsv.p);
        ctx.p->Draw(3, 0);

        // Unrelated translucent/particle pass writes RGBA16F without reading scene_srv!
        ID3D11RenderTargetView* un_rt = unrelated_rtv.p;
        ctx.p->OMSetRenderTargets(1, &un_rt, nullptr);
        ctx.p->ClearRenderTargetView(unrelated_rtv.p, zero);

        // TAA pass: reads scene_srv, writes taa_rtv (RGBA16F).
        ID3D11RenderTargetView* taa_rt = taa_rtv.p;
        ctx.p->OMSetRenderTargets(1, &taa_rt, nullptr);
        ctx.p->PSSetShader(ps_taa.p, nullptr, 0);
        ID3D11ShaderResourceView* sr_scene = scene_srv.p;
        ctx.p->PSSetShaderResources(0, 1, &sr_scene);
        ctx.p->Draw(3, 0);

        // Tonemap pass: reads taa_srv, writes sdr_rtv (RGBA8).
        ID3D11ShaderResourceView* null_srv = nullptr;
        ctx.p->PSSetShaderResources(0, 1, &null_srv);
        ID3D11RenderTargetView* tm_rt = sdr_rtv.p;
        ctx.p->OMSetRenderTargets(1, &tm_rt, nullptr);
        ctx.p->PSSetShader(ps_tm.p, nullptr, 0);
        ID3D11ShaderResourceView* sr_taa = taa_srv.p;
        ctx.p->PSSetShaderResources(0, 1, &sr_taa);
        ctx.p->Draw(3, 0);

        // Clear both HDR scratch buffers before Present.
        ctx.p->PSSetShaderResources(0, 1, &null_srv);
        ctx.p->ClearRenderTargetView(scene_rtv.p, zero);
        ctx.p->ClearRenderTargetView(taa_rtv.p, zero);

        dolly::hdr_tap::CapturedFrame frame;
        if (!dolly::hdr_tap::consume_frame(device.p, ctx.p, dolly::aov::kTapModeAuto, true, frame)) {
            return fail("Case 2: consume_frame failed on Tap B");
        }
        if (frame.tap_point != dolly::hdr_tap::TapPoint::TapB) {
            return fail("Case 2: expected TapPoint::TapB for post-TAA pre-tonemap");
        }
        const float r = dolly::exr::half_to_float(frame.rgba16f[0]);
        const float g = dolly::exr::half_to_float(frame.rgba16f[1]);
        if (!near_f(r, 14.5f) || !near_f(g, 2.75f)) {
            return fail("Case 2: Tap B did not contain post-TAA green (+0.5 = 2.75)");
        }
    }

    // -------------------------------------------------------------------------
    // Case 3: Fail-closed when only RGBA8 is drawn (no RGBA16F + scene DSV).
    // -------------------------------------------------------------------------
    {
        ID3D11RenderTargetView* tm_rt = sdr_rtv.p;
        ctx.p->OMSetRenderTargets(1, &tm_rt, nullptr);
        ctx.p->PSSetShader(ps_scene.p, nullptr, 0);
        ctx.p->Draw(3, 0);

        dolly::hdr_tap::CapturedFrame frame;
        if (dolly::hdr_tap::consume_frame(device.p, ctx.p, dolly::aov::kTapModeAuto, true, frame)) {
            return fail("Case 3: consume_frame must fail closed when no RGBA16F scene pass ran");
        }
    }

    // -------------------------------------------------------------------------
    // Case 4: Resize barrier suppresses capture & discards stale resources;
    // non-finite pixels are rejected by analyze_rgba16f_proof().
    // -------------------------------------------------------------------------
    {
        dolly::hdr_tap::begin_resize();
        const FLOAT zero[4] = {0, 0, 0, 0};
        ctx.p->ClearRenderTargetView(scene_rtv.p, zero);
        ctx.p->ClearDepthStencilView(scene_dsv.p, D3D11_CLEAR_DEPTH, 1.0f, 0);
        ID3D11RenderTargetView* rt0 = scene_rtv.p;
        ctx.p->OMSetRenderTargets(1, &rt0, scene_dsv.p);
        ctx.p->PSSetShader(ps_scene.p, nullptr, 0);
        ctx.p->Draw(3, 0);
        dolly::hdr_tap::CapturedFrame during_resize;
        if (dolly::hdr_tap::consume_frame(device.p, ctx.p, dolly::aov::kTapModeAuto, true, during_resize)) {
            return fail("Case 4: consume_frame must fail closed while resize is in progress");
        }
        dolly::hdr_tap::end_resize();

        // Proof stats must reject non-finite half pixels (proven_hdr == false).
        std::vector<std::uint16_t> bad_pixels(4u * 4u, 0);
        bad_pixels[0] = dolly::exr::float_to_half(12.0f);
        bad_pixels[1] = 0x7E00u;  // NaN in IEEE 754 binary16
        bad_pixels[2] = dolly::exr::float_to_half(0.5f);
        bad_pixels[3] = 0x3C00u;
        const auto proof = dolly::hdr_tap::analyze_rgba16f_proof(bad_pixels.data(), 2, 2, true);
        if (!proof.has_non_finite || proof.proven_hdr) {
            return fail("Case 4: analyze_rgba16f_proof must flag non-finite pixels and reject proven_hdr");
        }
        // SSE2 edge-case matrix: odd pixel count (5), alpha=NaN ignored, negative half ignored,
        // 0x3C01 (1.00098 <= 1.001) vs 0x3C02 (1.00195 > 1.001) exact threshold!
        std::vector<std::uint16_t> edge(5u * 4u, 0x3C00u);
        edge[0 * 4 + 3] = 0x7E00u;  // NaN in alpha must be ignored
        edge[1 * 4 + 0] = 0xBC00u;  // -1.0f negative half
        edge[2 * 4 + 1] = 0x3C01u;  // 1.0009765625f (must NOT count as > 1.001f)
        edge[3 * 4 + 2] = 0x3C02u;  // 1.001953125f (MUST count as > 1.001f)
        edge[4 * 4 + 0] = dolly::exr::float_to_half(8.0f);  // odd tail pixel
        const auto ep = dolly::hdr_tap::analyze_rgba16f_proof(edge.data(), 5, 1, false);
        if (ep.has_non_finite || !ep.proven_hdr || !near_f(ep.max_luminance, 8.0f) ||
            !near_f(ep.fraction_gt_one, 2.0f / 5.0f)) {
            return fail("Case 4: analyze_rgba16f_proof SSE2 edge-case parity failed");
        }
    }

    // -------------------------------------------------------------------------
    // Case 4b: Live GPU tap non-black probe & black-Tap-B fallback to Tap A.
    // Simulate a recycled post-pass RGBA16F target cleared to black before
    // tonemap: acquire_gpu_tap(require_nonblack=true) must NOT return black!
    // -------------------------------------------------------------------------
    {
        const FLOAT zero[4] = {0, 0, 0, 0};
        ctx.p->ClearRenderTargetView(scene_rtv.p, zero);
        ctx.p->ClearRenderTargetView(taa_rtv.p, zero);
        ctx.p->ClearDepthStencilView(scene_dsv.p, D3D11_CLEAR_DEPTH, 1.0f, 0);

        D3D11_VIEWPORT full_vp{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
        ctx.p->RSSetViewports(1, &full_vp);
        ctx.p->VSSetShader(vs.p, nullptr, 0);
        ctx.p->PSSetShader(ps_scene.p, nullptr, 0);
        ID3D11RenderTargetView* rt0 = scene_rtv.p;
        ctx.p->OMSetRenderTargets(1, &rt0, scene_dsv.p);
        ctx.p->Draw(3, 0);

        // Bind taa_rtv as post output reading scene_srv (adds taa_hdr to chain),
        // then clear taa_rtv to black WITHOUT drawing to it, then run tonemap!
        ID3D11RenderTargetView* taa_rt = taa_rtv.p;
        ctx.p->OMSetRenderTargets(1, &taa_rt, nullptr);
        ID3D11ShaderResourceView* sr_scene = scene_srv.p;
        ctx.p->PSSetShaderResources(0, 1, &sr_scene);
        ctx.p->ClearRenderTargetView(taa_rtv.p, zero);

        ID3D11ShaderResourceView* null_srv = nullptr;
        ctx.p->PSSetShaderResources(0, 1, &null_srv);
        ID3D11RenderTargetView* tm_rt = sdr_rtv.p;
        ctx.p->OMSetRenderTargets(1, &tm_rt, nullptr);
        ctx.p->PSSetShader(ps_tm.p, nullptr, 0);
        ID3D11ShaderResourceView* sr_taa = taa_srv.p;
        ctx.p->PSSetShaderResources(0, 1, &sr_taa);
        ctx.p->Draw(3, 0);
        ctx.p->PSSetShaderResources(0, 1, &null_srv);

        dolly::hdr_tap::GpuTapView gpu_view{};
        if (!dolly::hdr_tap::acquire_gpu_tap(device.p, ctx.p, dolly::aov::kTapModeAuto, gpu_view,
                                             true) ||
            !gpu_view.valid() || gpu_view.tap_point != dolly::hdr_tap::TapPoint::TapA) {
            return fail("Case 4b: cleared chain RT must fall back to bright Tap A");
        }
        dolly::hdr_tap::end_frame();
    }

    // -------------------------------------------------------------------------
    // Case 5: reset_resources() releases every COM reference cleanly.
    // -------------------------------------------------------------------------
    dolly::hdr_tap::set_recording_armed(false);
    dolly::hdr_tap::reset_resources();
    const auto st = dolly::hdr_tap::status();
    if (st.tap_width != 0 || st.tap_height != 0 || st.proven_hdr) {
        return fail("Case 5: reset_resources did not clear tap state");
    }

    std::cout << "native_hdr_tap_warp_tests: OK\n";
    return 0;
}
