#include "dolly_post_fx_dx11.hpp"
#include "dolly_post_fx_wire.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

int fail(const char* msg) {
    std::cerr << "FAIL: " << msg << "\n";
    return 1;
}

bool create_warp(ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx) {
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1,
                                       D3D11_SDK_VERSION, &dev, nullptr, &ctx));
}

bool make_rt(ID3D11Device* dev, UINT w, UINT h, const std::vector<std::uint8_t>& init,
             ComPtr<ID3D11Texture2D>& tex) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{init.data(), w * 4, 0};
    return SUCCEEDED(dev->CreateTexture2D(&d, &sd, &tex));
}

std::vector<std::uint8_t> readback(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                                   ID3D11Texture2D* tex, UINT w, UINT h) {
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &st)))
        return {};
    ctx->CopyResource(st.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m)))
        return {};
    std::vector<std::uint8_t> out(std::size_t(w) * h * 4u);
    for (UINT y = 0; y < h; ++y)
        std::memcpy(&out[std::size_t(y) * w * 4u],
                    static_cast<const std::uint8_t*>(m.pData) + std::size_t(y) * m.RowPitch,
                    std::size_t(w) * 4u);
    ctx->Unmap(st.Get(), 0);
    return out;
}

}  // namespace

int main() {
    // 1. Wire round-trip and rejection checks.
    post_fx::OpticsSettings opt{};
    opt.flags = post_fx::kOpticsFlagMoustache | post_fx::kOpticsFlagGlassEdge |
                post_fx::kOpticsFlagStillWarp;
    opt.k1 = -0.22f;
    opt.k2 = 0.14f;
    opt.edge_ca = 0.65f;
    opt.edge_softness = 0.45f;
    opt.glass_rim = 0.50f;
    opt.barrel_ring = 0.40f;
    auto wire = post_fx::encode_optics(opt, 42u);
    auto dec = post_fx::decode_optics(wire);
    if (!dec || !dec->moustache_active() || !dec->glass_active() || !dec->still_warp())
        return fail("DLYPFX03 encode/decode round-trip failed");
    if (std::fabs(dec->k1 - opt.k1) > 1e-6f || std::fabs(dec->k2 - opt.k2) > 1e-6f)
        return fail("DLYPFX03 k1/k2 mismatch");
    wire.flags |= 0x80u;
    if (post_fx::decode_optics(wire).has_value())
        return fail("DLYPFX03 accepted unknown flag bit");
    wire = post_fx::encode_optics(opt, 44u);
    wire.pad[3] = 1.0f;
    if (post_fx::decode_optics(wire).has_value())
        return fail("DLYPFX03 accepted non-zero padding");

    // 2. Analytic moustache auto-zoom prevents out-of-bounds sampling.
    const float z_zoom = post_fx::compute_moustache_auto_zoom(0.30f, 0.20f, 16.0f / 9.0f, true);
    if (!(z_zoom > 0.35f && z_zoom < 1.0f))
        return fail("moustache auto_zoom did not shrink for positive barrel k1/k2");
    const float z_off = post_fx::compute_moustache_auto_zoom(0.30f, 0.20f, 16.0f / 9.0f, false);
    if (z_off != 1.0f)
        return fail("moustache auto_zoom off did not return 1.0");

    // 3. WARP pixel test: lateral CA separates R/B at outer edges, barrel rim darkens corners.
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!create_warp(dev, ctx))
        return fail("WARP device creation failed");
    const UINT W = 128, H = 72;
    std::vector<std::uint8_t> pattern(std::size_t(W) * H * 4u, 0);
    for (UINT y = 0; y < H; ++y) {
        for (UINT x = 0; x < W; ++x) {
            const std::uint8_t v = ((x / 8) % 2 == 0) ? 220 : 40;
            const std::size_t idx = (std::size_t(y) * W + x) * 4u;
            pattern[idx + 0] = v;
            pattern[idx + 1] = v;
            pattern[idx + 2] = v;
            pattern[idx + 3] = 255;
        }
    }
    ComPtr<ID3D11Texture2D> rt;
    if (!make_rt(dev.Get(), W, H, pattern, rt))
        return fail("RT creation failed");

    post_fx::Renderer renderer;
    post_fx::Settings base{};
    post_fx::FrameInputs frame{};
    frame.horizontal_fov_deg = 90.0f;
    frame.allow_warp = true;

    post_fx::OpticsSettings ca_opt{};
    ca_opt.flags = post_fx::kOpticsFlagMoustache | post_fx::kOpticsFlagGlassEdge;
    ca_opt.k1 = -0.20f;
    ca_opt.k2 = 0.12f;
    ca_opt.edge_ca = 0.90f;
    ca_opt.glass_rim = 0.70f;
    if (!renderer.render(dev.Get(), ctx.Get(), rt.Get(), base, frame, nullptr, ca_opt))
        return fail("Renderer::render failed for moustache + glass-edge optics");
    const auto out = readback(dev.Get(), ctx.Get(), rt.Get(), W, H);
    if (out.size() != pattern.size())
        return fail("Readback failed");

    int max_rb_diff = 0;
    for (UINT y = 4; y < H - 4; ++y) {
        for (UINT x = 2; x < 24; ++x) {
            const std::size_t idx = (std::size_t(y) * W + x) * 4u;
            const int diff = std::abs(int(out[idx + 0]) - int(out[idx + 2]));
            if (diff > max_rb_diff)
                max_rb_diff = diff;
        }
    }
    if (max_rb_diff < 15)
        return fail("Lateral chromatic aberration did not separate R and B channels near edge");

    // Corner (bright stripe x=0) darkened by glass_rim relative to center bright stripe (x=64).
    const int corner_luma = out[0] + out[1] + out[2];
    const std::size_t mid_idx = (std::size_t(H / 2) * W + (W / 2)) * 4u;
    const int center_luma = out[mid_idx + 0] + out[mid_idx + 1] + out[mid_idx + 2];
    if (corner_luma >= center_luma)
        return fail("Barrel rim did not darken corner relative to center");

    renderer.release();
    std::cout << "post_fx_lens_warp_tests OK (max_rb_diff=" << max_rb_diff << ")\n";
    return 0;
}
