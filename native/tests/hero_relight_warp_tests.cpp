// DX11 WARP CTest for Drop 2 C3-3 Hero-Only Isolation Lights (HeroRelightPS).
// Proves:
// 1. World pixels (matte == 0) are untouched bit-for-bit.
// 2. AllHeroes mode lights every non-zero hero pixel (slots 1 and 2).
// 3. SpecificHero mode lights ONLY the matching hero slot (slot 1), leaving slot 2
//    and world pixels untouched bit-for-bit.

#include "dolly_hero_relight_dx11.hpp"

#include <d3d11.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace {

void require(bool cond, const char* msg) {
    if (!cond)
        throw std::runtime_error(msg);
}

template <class T>
void release(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

}  // namespace

int main() {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    const D3D_FEATURE_LEVEL lvl = D3D_FEATURE_LEVEL_11_0;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &lvl, 1,
                                        D3D11_SDK_VERSION, &dev, nullptr, &ctx)),
            "D3D11 WARP device creation failed");

    constexpr UINT W = 64, H = 64;

    // Create RGBA8 backbuffer texture + RTV + staging readback.
    D3D11_TEXTURE2D_DESC bb_desc{};
    bb_desc.Width = W;
    bb_desc.Height = H;
    bb_desc.MipLevels = 1;
    bb_desc.ArraySize = 1;
    bb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bb_desc.SampleDesc.Count = 1;
    bb_desc.Usage = D3D11_USAGE_DEFAULT;
    bb_desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    ID3D11Texture2D* bb = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&bb_desc, nullptr, &bb)), "Create backbuffer failed");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb, nullptr, &rtv)), "Create RTV failed");

    D3D11_TEXTURE2D_DESC st_desc = bb_desc;
    st_desc.Usage = D3D11_USAGE_STAGING;
    st_desc.BindFlags = 0;
    st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* staging = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&st_desc, nullptr, &staging)), "Create staging failed");

    // R8_UINT hero matte: left third = world (0), middle third = hero slot 1, right third = hero slot 2.
    std::vector<std::uint8_t> matte_data(W * H, 0);
    for (UINT y = 0; y < H; ++y) {
        for (UINT x = 0; x < W; ++x) {
            matte_data[y * W + x] = (x < 20) ? 0u : ((x < 44) ? 1u : 2u);
        }
    }
    D3D11_TEXTURE2D_DESC m_desc{};
    m_desc.Width = W;
    m_desc.Height = H;
    m_desc.MipLevels = 1;
    m_desc.ArraySize = 1;
    m_desc.Format = DXGI_FORMAT_R8_UINT;
    m_desc.SampleDesc.Count = 1;
    m_desc.Usage = D3D11_USAGE_IMMUTABLE;
    m_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA m_init{matte_data.data(), W, 0};
    ID3D11Texture2D* matte_tex = nullptr;
    ID3D11ShaderResourceView* matte_srv = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&m_desc, &m_init, &matte_tex)), "Create matte failed");
    require(SUCCEEDED(dev->CreateShaderResourceView(matte_tex, nullptr, &matte_srv)),
            "Create matte SRV failed");

    // R32_FLOAT depth buffer at uniform depth z=0.5 (mid-plane).
    std::vector<float> depth_data(W * H, 0.5f);
    D3D11_TEXTURE2D_DESC d_desc = m_desc;
    d_desc.Format = DXGI_FORMAT_R32_FLOAT;
    D3D11_SUBRESOURCE_DATA d_init{depth_data.data(), W * 4, 0};
    ID3D11Texture2D* depth_tex = nullptr;
    ID3D11ShaderResourceView* depth_srv = nullptr;
    require(SUCCEEDED(dev->CreateTexture2D(&d_desc, &d_init, &depth_tex)), "Create depth failed");
    require(SUCCEEDED(dev->CreateShaderResourceView(depth_tex, nullptr, &depth_srv)),
            "Create depth SRV failed");

    // Non-diagonal translated inverse view-projection mapping NDC [-1,1]x[-1,1]x[0.5]
    // to world near (1000, -500, 50) — proves row_major matrix packing in RelightCB!
    const float inv_vp[16] = {
        100.0f, 0.0f,   0.0f,   1000.0f,
        0.0f,   100.0f, 0.0f,   -500.0f,
        0.0f,   0.0f,   100.0f, 0.0f,
        0.0f,   0.0f,   0.0f,   1.0f,
    };
    const float cam_pos[3] = {1000.0f, -500.0f, -200.0f};

    auto read_pixel = [&](UINT x, UINT y, std::uint8_t out[4]) {
        ctx->CopyResource(staging, bb);
        D3D11_MAPPED_SUBRESOURCE map{};
        require(SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)), "Map staging failed");
        const auto* row = static_cast<const std::uint8_t*>(map.pData) + y * map.RowPitch;
        for (int c = 0; c < 4; ++c)
            out[c] = row[x * 4 + c];
        ctx->Unmap(staging, 0);
    };

    const float base_clear[4] = {0.1f, 0.1f, 0.1f, 1.0f};

    // Case 1: SpecificHero targeting slot 1 only.
    ctx->ClearRenderTargetView(rtv, base_clear);
    dolly::hero_relight::IsolationLight light{};
    light.position[0] = 1000.0f;
    light.position[1] = -500.0f;
    light.position[2] = -50.0f;
    light.radius = 600.0f;
    light.color[0] = 1.0f;
    light.color[1] = 0.2f;
    light.color[2] = 0.1f;
    light.intensity = 4.0f;
    light.light_type = dolly::scene_sandbox::kWireOmni;
    light.isolation_mode = 2;  // SpecificHero
    light.target_slot = 1;

    require(dolly::hero_relight::render_explicit(dev, ctx, rtv, matte_srv, depth_srv, W, H, inv_vp,
                                                 cam_pos, &light, 1),
            "render_explicit SpecificHero failed");

    std::uint8_t p_world[4]{}, p_hero1[4]{}, p_hero2[4]{};
    read_pixel(10, 32, p_world);
    read_pixel(32, 32, p_hero1);
    read_pixel(54, 32, p_hero2);

    const std::uint8_t base_u8 = static_cast<std::uint8_t>(std::lround(0.1f * 255.0f));
    require(p_world[0] == base_u8 && p_world[1] == base_u8 && p_world[2] == base_u8,
            "World pixel modified by hero-only isolation light!");
    require(p_hero1[0] > base_u8 + 40, "Targeted hero slot 1 was not illuminated");
    require(p_hero2[0] == base_u8 && p_hero2[1] == base_u8 && p_hero2[2] == base_u8,
            "Non-targeted hero slot 2 was modified by SpecificHero isolation light!");

    // Case 2: AllHeroes lights both slot 1 and slot 2, still leaving world untouched bit-for-bit.
    ctx->ClearRenderTargetView(rtv, base_clear);
    light.isolation_mode = 1;  // AllHeroes
    light.target_slot = 0;
    require(dolly::hero_relight::render_explicit(dev, ctx, rtv, matte_srv, depth_srv, W, H, inv_vp,
                                                 cam_pos, &light, 1),
            "render_explicit AllHeroes failed");
    read_pixel(10, 32, p_world);
    read_pixel(32, 32, p_hero1);
    read_pixel(54, 32, p_hero2);
    require(p_world[0] == base_u8 && p_world[1] == base_u8 && p_world[2] == base_u8,
            "World pixel modified by AllHeroes isolation light!");
    require(p_hero1[0] > base_u8 + 40 && p_hero2[0] > base_u8 + 40,
            "AllHeroes isolation light did not illuminate both hero slots");

    dolly::hero_relight::release_gpu();
    release(depth_srv);
    release(depth_tex);
    release(matte_srv);
    release(matte_tex);
    release(staging);
    release(rtv);
    release(bb);
    release(ctx);
    release(dev);
    std::puts("hero_relight_warp_tests: PASSED");
    return 0;
}
