// DX11 WARP verification for W3-1:
//   - Weighted shutter profiles (Box / Trapezoid / Bell) & centered window math
//   - Scene-linear RGBA32F GPU shutter accumulation preserving >1.0 HDR radiance
//   - Simultaneous Beauty HDR RGBA16F readback + ODT SDR resolve (Deadlock / AgX / ACES / LUT)
//   - NaN / Inf / negative linear input sanitization
//   - Pre-tonemap Post-FX reading GPU RGBA16F SRV directly with AgX ODT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <d3d11.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "dolly_exr_writer.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_linear_accum_dx11.hpp"
#include "dolly_odt_hlsl.hpp"
#include "dolly_post_fx_dx11.hpp"
#include "dolly_shutter.hpp"

using Microsoft::WRL::ComPtr;

namespace {

int gFailures = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++gFailures;
    }
}

bool create_warp_device(ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1,
                                       D3D11_SDK_VERSION, &dev, nullptr, &ctx));
}

ComPtr<ID3D11ShaderResourceView> make_hdr_srv(ID3D11Device* dev, std::uint32_t w, std::uint32_t h,
                                              const std::vector<std::uint16_t>& rgba16f,
                                              ComPtr<ID3D11Texture2D>& out_tex) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba16f.data();
    init.SysMemPitch = w * 8u;
    if (FAILED(dev->CreateTexture2D(&td, &init, &out_tex)))
        return {};
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(dev->CreateShaderResourceView(out_tex.Get(), nullptr, &srv)))
        return {};
    return srv;
}

std::vector<std::uint8_t> read_rgba8(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                                     ID3D11Texture2D* tex) {
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> stg;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &stg)))
        return {};
    ctx->CopyResource(stg.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(stg.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return {};
    std::vector<std::uint8_t> out(std::size_t(td.Width) * td.Height * 4u);
    const std::size_t row = std::size_t(td.Width) * 4u;
    for (std::uint32_t y = 0; y < td.Height; ++y) {
        std::memcpy(out.data() + y * row,
                    static_cast<const std::uint8_t*>(mapped.pData) + y * mapped.RowPitch, row);
    }
    ctx->Unmap(stg.Get(), 0);
    return out;
}

void test_shutter_weights_and_centered_schedule() {
    using namespace dolly::shutter;
    for (auto prof : {Profile::Box, Profile::Trapezoid, Profile::Bell}) {
        for (std::uint32_t n : {4u, 8u, 16u, 32u}) {
            double sum = 0.0;
            for (std::uint32_t k = 0; k < n; ++k) {
                const float w = weight(prof, k, n);
                const float wr = weight(prof, n - 1u - k, n);
                expect(w > 0.0f && std::isfinite(w), "shutter weight must be strictly positive");
                expect(std::fabs(w - wr) < 1e-5f, "shutter weight must be symmetric");
                sum += double(w);
            }
            expect(std::fabs(sum - 1.0) < 1e-5, "shutter weights must sum to 1.0");
        }
    }
    // Bell peak at center must exceed edges; Box must be uniform.
    expect(weight(Profile::Bell, 3, 8) > weight(Profile::Bell, 0, 8) * 3.0f,
           "bell center weight exceeds edges");
    expect(std::fabs(weight(Profile::Box, 0, 8) - 0.125f) < 1e-6f, "box weight is 1/N");

    // Centered schedule preserves open==0 and close==sub_steps-1 while centering blend window.
    const auto p180 = plan(4, 180, Profile::Bell, true);
    expect(p180.sub_steps == 8 && p180.win_start == 2 && p180.sharp == 4,
           "centered 180deg 4x plan geometry");
    const auto s0 = schedule(p180, 0);
    const auto s2 = schedule(p180, 2);
    const auto s4 = schedule(p180, 4);
    const auto s5 = schedule(p180, 5);
    const auto s7 = schedule(p180, 7);
    expect(s0.open && !s0.blend && !s0.close, "step 0 opens frame without blending");
    expect(!s2.open && s2.blend && s2.sample_index == 0, "step 2 starts centered blend window");
    expect(s4.blend && s4.sharp && s4.sample_index == 2, "step 4 is sharp middle sample");
    expect(s5.blend && s5.resolve && s5.sample_index == 3, "step 5 resolves centered window");
    expect(!s7.blend && s7.close, "step 7 closes frame for movie_audio_span lock");

    // Players 600 Hz cap admits 60 FPS 4x@180 (480 Hz), caps 8x@180 (960 Hz) down to 4x.
    expect(limit_samples(60, 1.0, 4, 180, kMaxPlayersEngineFps) == 4, "60fps 4x180 fits 600Hz");
    expect(limit_samples(60, 1.0, 8, 180, kMaxPlayersEngineFps) == 4, "60fps 8x180 caps to 4x");
    expect(limit_samples(120, 1.0, 4, 180, kMaxPlayersEngineFps) == 1, "120fps 4x180 exceeds 600Hz");
}

void test_linear_hdr_accum_and_odt(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    constexpr std::uint32_t kW = 32, kH = 32;
    linear_accum_dx11::Accumulator acc;
    expect(acc.prepare(dev, kW, kH, DXGI_FORMAT_R8G8B8A8_UNORM), "linear accumulator prepare");
    expect(acc.vram_bytes() > 0, "linear accumulator reports VRAM");

    // Create 4 sub-frames: sub-frame 1 has a super-bright >1.0 HDR emitter (12.0, 2.0, 0.5);
    // sub-frame 0/2/3 are dark linear (0.2, 0.2, 0.2). Under Box weights (0.25 each):
    // resolved R = 0.25*12 + 0.75*0.2 = 3.15 (> 1.0 HDR radiance preserved!).
    auto make_solid = [&](float r, float g, float b, float a) {
        std::vector<std::uint16_t> data(std::size_t(kW) * kH * 4u);
        const std::uint16_t hr = dolly::exr::float_to_half(r);
        const std::uint16_t hg = dolly::exr::float_to_half(g);
        const std::uint16_t hb = dolly::exr::float_to_half(b);
        const std::uint16_t ha = dolly::exr::float_to_half(a);
        for (std::size_t i = 0; i < std::size_t(kW) * kH; ++i) {
            data[i * 4 + 0] = hr;
            data[i * 4 + 1] = hg;
            data[i * 4 + 2] = hb;
            data[i * 4 + 3] = ha;
        }
        return data;
    };

    ComPtr<ID3D11Texture2D> dark_tex, bright_tex;
    auto dark_srv = make_hdr_srv(dev, kW, kH, make_solid(0.2f, 0.2f, 0.2f, 1.0f), dark_tex);
    auto bright_srv = make_hdr_srv(dev, kW, kH, make_solid(12.0f, 2.0f, 0.5f, 1.0f), bright_tex);
    expect(dark_srv && bright_srv, "create HDR input SRVs");

    // 1. Box weights + AgX ODT
    float total_w = 0.0f;
    for (std::uint32_t k = 0; k < 4; ++k) {
        const float w = dolly::shutter::weight(dolly::shutter::Profile::Box, k, 4);
        expect(acc.add_hdr(ctx, k == 1 ? bright_srv.Get() : dark_srv.Get(), w, k == 0),
               "add_hdr box sample");
        total_w += w;
    }
    expect(acc.resolve(ctx, total_w, odt_hlsl::kOdtAgX, odt_hlsl::kShaperSrgb), "resolve AgX");
    dolly::hdr_tap::CapturedFrame hdr_box{};
    expect(acc.readback_hdr(dev, ctx, dolly::hdr_tap::TapPoint::TapB, true, false, hdr_box),
           "readback_hdr Box passes >1.0 HDR proof");
    const float box_r = dolly::exr::half_to_float(hdr_box.rgba16f[0]);
    const float box_g = dolly::exr::half_to_float(hdr_box.rgba16f[1]);
    expect(std::fabs(box_r - 3.15f) < 0.03f, "Box linear HDR R == 3.15 (>1.0 streak preserved)");
    expect(std::fabs(box_g - 0.65f) < 0.02f, "Box linear HDR G == 0.65");
    expect(hdr_box.proof.proven_hdr && !hdr_box.proof.has_non_finite, "Box HDR proof valid");
    const auto sdr_agx = read_rgba8(dev, ctx, acc.resolved_sdr());
    expect(!sdr_agx.empty() && sdr_agx[0] > 180 && sdr_agx[0] <= 255 && sdr_agx[3] == 255,
           "AgX SDR output is valid bright warm tone");

    // 2. Bell weights (center samples 1 & 2 get higher weight than Box -> R > 3.15!)
    total_w = 0.0f;
    for (std::uint32_t k = 0; k < 4; ++k) {
        const float w = dolly::shutter::weight(dolly::shutter::Profile::Bell, k, 4);
        expect(acc.add_hdr(ctx, k == 1 ? bright_srv.Get() : dark_srv.Get(), w, k == 0),
               "add_hdr bell sample");
        total_w += w;
    }
    expect(acc.resolve(ctx, total_w, odt_hlsl::kOdtAces, odt_hlsl::kShaperSrgb), "resolve ACES");
    dolly::hdr_tap::CapturedFrame hdr_bell{};
    expect(acc.readback_hdr(dev, ctx, dolly::hdr_tap::TapPoint::TapB, true, false, hdr_bell),
           "readback_hdr Bell passes HDR proof");
    const float bell_r = dolly::exr::half_to_float(hdr_bell.rgba16f[0]);
    const float w1_bell = dolly::shutter::weight(dolly::shutter::Profile::Bell, 1, 4);
    const float expected_bell_r = w1_bell * 12.0f + (1.0f - w1_bell) * 0.2f;
    expect(std::fabs(bell_r - expected_bell_r) < 0.04f && bell_r > box_r + 1.0f,
           "Bell weights emphasize middle sub-frame radiance accurately");
    const auto sdr_aces = read_rgba8(dev, ctx, acc.resolved_sdr());
    expect(!sdr_aces.empty() && sdr_aces[0] > 180, "ACES SDR output valid");
    // AgX desaturates high-radiance saturated highlights more gracefully than ACES.
    expect(sdr_agx[1] != sdr_aces[1] || sdr_agx[2] != sdr_aces[2],
           "AgX and ACES produce distinct chromatic highlight roll-off");

    // 3. DeadlockMatch ODT + NaN/Inf/negative sanitization.
    std::vector<std::uint16_t> poison(std::size_t(kW) * kH * 4u, 0);
    for (std::size_t i = 0; i < std::size_t(kW) * kH; ++i) {
        poison[i * 4 + 0] = 0x7E00;  // NaN
        poison[i * 4 + 1] = 0x7C00;  // +Inf
        poison[i * 4 + 2] = dolly::exr::float_to_half(-5.0f);
        poison[i * 4 + 3] = dolly::exr::float_to_half(1.0f);
    }
    ComPtr<ID3D11Texture2D> poison_tex;
    auto poison_srv = make_hdr_srv(dev, kW, kH, poison, poison_tex);
    expect(acc.add_hdr(ctx, poison_srv.Get(), 1.0f, true), "add_hdr poison input");
    expect(acc.resolve(ctx, 1.0f, odt_hlsl::kOdtDeadlockMatch, odt_hlsl::kShaperSrgb),
           "resolve DeadlockMatch on poison input");
    dolly::hdr_tap::CapturedFrame hdr_clean{};
    expect(acc.readback_hdr(dev, ctx, dolly::hdr_tap::TapPoint::TapA, false, false, hdr_clean),
           "readback_hdr sanitized poison");
    expect(!hdr_clean.proof.has_non_finite && hdr_clean.proof.max_luminance == 0.0f,
           "NaN/Inf/negative linear inputs sanitized to finite zero");

    acc.release();
    expect(!acc.prepared() && acc.vram_bytes() == 0, "release frees VRAM cleanly");
}

void test_pre_tonemap_post_fx(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    constexpr std::uint32_t kW = 64, kH = 64;
    std::vector<std::uint16_t> hdr_data(std::size_t(kW) * kH * 4u);
    const std::uint16_t hr = dolly::exr::float_to_half(4.0f);
    const std::uint16_t hg = dolly::exr::float_to_half(1.5f);
    const std::uint16_t hb = dolly::exr::float_to_half(0.25f);
    const std::uint16_t ha = dolly::exr::float_to_half(1.0f);
    for (std::size_t i = 0; i < std::size_t(kW) * kH; ++i) {
        hdr_data[i * 4 + 0] = hr;
        hdr_data[i * 4 + 1] = hg;
        hdr_data[i * 4 + 2] = hb;
        hdr_data[i * 4 + 3] = ha;
    }
    ComPtr<ID3D11Texture2D> hdr_tex;
    auto hdr_srv = make_hdr_srv(dev, kW, kH, hdr_data, hdr_tex);
    expect(hdr_srv != nullptr, "create pre-tonemap Post-FX HDR SRV");

    D3D11_TEXTURE2D_DESC bb_desc{};
    bb_desc.Width = kW;
    bb_desc.Height = kH;
    bb_desc.MipLevels = 1;
    bb_desc.ArraySize = 1;
    bb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bb_desc.SampleDesc = {1, 0};
    bb_desc.Usage = D3D11_USAGE_DEFAULT;
    bb_desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> backbuffer;
    expect(SUCCEEDED(dev->CreateTexture2D(&bb_desc, nullptr, &backbuffer)),
           "create SDR backbuffer");

    post_fx::Renderer renderer;
    post_fx::Settings settings{};  // Even with all toggles off, HDR->AgX ODT must render!
    post_fx::FrameInputs frame{};
    frame.linear_hdr_srv = hdr_srv.Get();
    frame.linear_hdr_w = kW;
    frame.linear_hdr_h = kH;
    frame.odt_mode = odt_hlsl::kOdtAgX;
    frame.lut_shaper = odt_hlsl::kShaperAgxLog;
    expect(renderer.render(dev, ctx, backbuffer.Get(), settings, frame, nullptr),
           "pre-tonemap Post-FX renders directly from linear_hdr_srv");
    const auto out = read_rgba8(dev, ctx, backbuffer.Get());
    expect(!out.empty() && out[0] > 180 && out[1] > 100 && out[0] > out[2],
           "pre-tonemap Post-FX AgX wrote valid tonemapped SDR pixels");
    renderer.release();
}

}  // namespace

int main() {
    test_shutter_weights_and_centered_schedule();
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!create_warp_device(dev, ctx)) {
        std::fprintf(stderr, "FAIL: could not create DX11 WARP device\n");
        return 1;
    }
    test_linear_hdr_accum_and_odt(dev.Get(), ctx.Get());
    test_pre_tonemap_post_fx(dev.Get(), ctx.Get());
    if (gFailures == 0) {
        std::printf("linear_accum_warp_tests: ALL PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "linear_accum_warp_tests: %d FAILED\n", gFailures);
    return 1;
}
