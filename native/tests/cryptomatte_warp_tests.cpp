#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include "dolly_crypto_dx11.hpp"
#include "dolly_cryptomatte.hpp"
#include "dolly_exr_writer.hpp"
#include "dolly_player_material_matte.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

#define CHECK(x)                                                               \
    do {                                                                       \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "FAILED line %d: %s\n", __LINE__, #x);        \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

namespace {

ComPtr<ID3DBlob> compile_hlsl(const char* src, const char* entry, const char* profile) {
    ComPtr<ID3DBlob> blob, err;
    const HRESULT hr = D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr, entry, profile,
                                  0, 0, &blob, &err);
    if (FAILED(hr) || !blob) {
        if (err && err->GetBufferPointer())
            std::fprintf(stderr, "HLSL error: %s\n", static_cast<const char*>(err->GetBufferPointer()));
        CHECK(false);
    }
    return blob;
}

std::uint32_t float_bits(float v) noexcept {
    std::uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    return u;
}

void test_murmur3_and_spec() {
    // Canonical Austin Appleby MurmurHash3_32(seed=0) vectors.
    CHECK(dolly::crypto::murmur3_32("", 0, 0) == 0x00000000u);
    CHECK(dolly::crypto::murmur3_32("hello", 5, 0) == 0x248bfa47u);
    CHECK(dolly::crypto::murmur3_32("hello, world", 12, 0) == 0x149bbb7fu);

    // Exponent guard: 0x00 (subnormal/zero) and 0xFF (NaN/Inf) flip bit 23.
    const std::uint32_t sub = dolly::crypto::hash_to_float_bits(0x00001234u);
    CHECK(((sub >> 23) & 0xFFu) == 0x01u);
    const std::uint32_t nan_like = dolly::crypto::hash_to_float_bits(0x7F801234u);
    CHECK(((nan_like >> 23) & 0xFFu) == 0xFEu);
    const std::uint32_t normal = dolly::crypto::hash_to_float_bits(0x3F800000u);
    CHECK(normal == 0x3F800000u);

    // Verify 7-hex layer prefix uses raw hash WITHOUT exponent bit-flip.
    const std::uint32_t raw_hero = dolly::crypto::murmur3_32("CryptoHero", 10, 0);
    char expected_prefix[16]{};
    std::snprintf(expected_prefix, sizeof(expected_prefix), "%08x", raw_hero);
    CHECK(dolly::crypto::layer_prefix_7hex("CryptoHero") == std::string(expected_prefix, 7u));

    // Handle reuse generation tracking: reusing handle 7 for a new fingerprint bumps _g1.
    dolly::crypto::IdRegistry reg(3u);
    const std::string n0 = reg.handles().qualify_name("Hero/Abrams#7", 7u, 0xAAAAull);
    const std::string n1 = reg.handles().qualify_name("Hero/Abrams#7", 7u, 0xAAAAull);
    const std::string n2 = reg.handles().qualify_name("Hero/Abrams#7", 7u, 0xBBBBull);
    CHECK(n0 == "Hero/Abrams#7");
    CHECK(n1 == "Hero/Abrams#7");
    CHECK(n2 == "Hero/Abrams#7_g1");

    // Overflow fail-closed test.
    const auto u1 = reg.register_triple(n0, "Obj/1", "Mat/a");
    const auto u2 = reg.register_triple(n2, "Obj/2", "Mat/b");
    const auto u3 = reg.register_triple("Hero/Ivy#2", "Obj/3", "Mat/c");
    CHECK(u1 == 1u && u2 == 2u && u3 == 3u && !reg.overflow());
    CHECK(reg.register_triple(n0, "Obj/1", "Mat/a") == 1u);
    const auto u4 = reg.register_triple("Hero/Seven#4", "Obj/4", "Mat/d");
    CHECK(u4 == 0u && reg.overflow());
}

void test_warp_multisample_and_exr() {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                      D3D11_SDK_VERSION, &dev, nullptr, &ctx)));

    constexpr std::uint32_t W = 32, H = 32;

    // Compile full-screen triangle VS and two PSs: opaque + alpha-cutout discard.
    auto vs_blob = compile_hlsl(
        "struct VOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };"
        "VOut main(uint i : SV_VertexID) {"
        "  float2 p[3] = { float2(-1,-1), float2(-1,3), float2(3,-1) };"
        "  VOut o; o.pos = float4(p[i], 0.5, 1.0);"
        "  o.uv = float2(p[i].x * 0.5 + 0.5, 0.5 - p[i].y * 0.5);"
        "  return o;"
        "}",
        "main", "vs_5_0");
    auto opaque_ps_blob = compile_hlsl(
        "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0 {"
        "  return float4(uv, 0.0, 1.0);"
        "}",
        "main", "ps_5_0");
    // Discards right half (uv.x >= 0.5), simulating foliage/hair alpha-test cutout.
    auto cutout_ps_blob = compile_hlsl(
        "float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target0 {"
        "  clip(0.5 - uv.x);"
        "  return float4(1.0, 1.0, 1.0, 1.0);"
        "}",
        "main", "ps_5_0");

    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> opaque_ps, cutout_ps;
    CHECK(SUCCEEDED(dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                            nullptr, &vs)));
    CHECK(SUCCEEDED(dev->CreatePixelShader(opaque_ps_blob->GetBufferPointer(),
                                           opaque_ps_blob->GetBufferSize(), nullptr, &opaque_ps)));
    CHECK(SUCCEEDED(dev->CreatePixelShader(cutout_ps_blob->GetBufferPointer(),
                                           cutout_ps_blob->GetBufferSize(), nullptr, &cutout_ps)));

    // Verify DXBC classifier & patcher: pure opaque PS skips custom patching on hot path,
    // while alpha-cutout discard PS requires patching to preserve sub-pixel silhouettes.
    CHECK(!dolly::player_capture::dxbc_ps_needs_custom_ps(opaque_ps_blob->GetBufferPointer(),
                                                          opaque_ps_blob->GetBufferSize()));
    CHECK(dolly::player_capture::dxbc_ps_needs_custom_ps(cutout_ps_blob->GetBufferPointer(),
                                                         cutout_ps_blob->GetBufferSize()));
    unsigned slot_a = 99, slot_b = 99;
    const auto patched_a = dolly::player_capture::material_crypto_id(
        opaque_ps_blob->GetBufferPointer(), opaque_ps_blob->GetBufferSize(), slot_a);
    const auto patched_b = dolly::player_capture::material_crypto_id(
        cutout_ps_blob->GetBufferPointer(), cutout_ps_blob->GetBufferSize(), slot_b);
    CHECK(!patched_a.empty() && slot_a == 13u);
    CHECK(!patched_b.empty() && slot_b == 13u);

    D3D11_VIEWPORT vp{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
    ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(), nullptr, 0);

    dolly::crypto_dx11::Accumulator acc;
    CHECK(acc.prepare(dev.Get(), W, H));

    // Register 8 distinct UIDs; UIDs 1 and 2 share Hero/Abrams#1 to verify
    // cross-object hero hash merging during CryptoResolveCS!
    dolly::crypto::IdRegistry reg;
    std::uint32_t uids[8]{};
    uids[0] = reg.register_triple("Hero/Abrams#1", "Stage/AbramsBody#1", "Mat/coat");
    uids[1] = reg.register_triple("Hero/Abrams#1", "Stage/AbramsGun#2", "Mat/steel");
    uids[2] = reg.register_triple("Hero/Ivy#2", "Stage/Ivy#3", "Mat/stone");
    uids[3] = reg.register_triple("Hero/Seven#3", "Stage/Seven#4", "Mat/arc");
    uids[4] = reg.register_triple("Hero/Haze#4", "Stage/Haze#5", "Mat/smoke");
    uids[5] = reg.register_triple("Hero/Vindicta#5", "Stage/Vindicta#6", "Mat/rifle");
    uids[6] = reg.register_triple("Hero/Lash#6", "Stage/Lash#7", "Mat/whip");
    uids[7] = reg.register_triple("Hero/Pocket#7", "Stage/Pocket#8", "Mat/cloak");
    for (int i = 0; i < 8; ++i)
        CHECK(uids[i] == static_cast<std::uint32_t>(i + 1));

    // Deposit 16 samples across the 8 UIDs with known counts:
    //   UID 1: 4 samples (cutout PS -> left half only!)
    //   UID 2: 3 samples (opaque PS -> full image)
    //   UID 3: 3 samples (opaque PS)
    //   UID 4: 2 samples (opaque PS)
    //   UID 5: 1 sample  (opaque PS)
    //   UID 6: 1 sample  (opaque PS)
    //   UID 7: 1 sample  (opaque PS)
    //   UID 8: 1 sample  (opaque PS)
    // Total = 16 samples.
    // On left half (x < 16): UID1 (4) + UID2 (3) = 7/16 for Hero/Abrams#1!
    // On right half (x >= 16): UID1 discarded by clip(), so Hero/Abrams#1 = 3/16!
    const int counts[8] = {4, 3, 3, 2, 1, 1, 1, 1};
    CHECK(acc.begin_frame(ctx.Get()));
    int total_samples = 0;
    for (int k = 0; k < 8; ++k) {
        ID3D11PixelShader* ps = (k == 0) ? cutout_ps.Get() : opaque_ps.Get();
        ID3DBlob* blob = (k == 0) ? cutout_ps_blob.Get() : opaque_ps_blob.Get();
        for (int s = 0; s < counts[k]; ++s) {
            CHECK(acc.begin_sample(ctx.Get()));
            dolly::crypto_dx11::DrawStateGuard guard;
            CHECK(acc.bind_draw(dev.Get(), ctx.Get(), uids[k], 1.0f, ps,
                                blob->GetBufferPointer(), blob->GetBufferSize(), guard));
            ctx->Draw(3, 0);
            guard.restore();
            CHECK(acc.deposit_sample(ctx.Get(), 1.0f));
            ++total_samples;
        }
    }
    CHECK(total_samples == 16);

    dolly::crypto::LayerFrame hero_lf, obj_lf, mat_lf;
    CHECK(acc.resolve_layer(ctx.Get(), dolly::crypto::LayerKind::Hero,
                            reg.build_uid_lut(dolly::crypto::LayerKind::Hero), 16.0f, hero_lf));
    CHECK(acc.resolve_layer(ctx.Get(), dolly::crypto::LayerKind::Object,
                            reg.build_uid_lut(dolly::crypto::LayerKind::Object), 16.0f, obj_lf));
    CHECK(acc.resolve_layer(ctx.Get(), dolly::crypto::LayerKind::Material,
                            reg.build_uid_lut(dolly::crypto::LayerKind::Material), 16.0f, mat_lf));
    hero_lf.metadata = reg.build_exr_metadata(dolly::crypto::LayerKind::Hero);
    obj_lf.metadata = reg.build_exr_metadata(dolly::crypto::LayerKind::Object);
    mat_lf.metadata = reg.build_exr_metadata(dolly::crypto::LayerKind::Material);

    const std::uint32_t abrams_hash = dolly::crypto::crypto_hash_u32("Hero/Abrams#1");
    const std::uint32_t body_hash = dolly::crypto::crypto_hash_u32("Stage/AbramsBody#1");

    // Check left-half pixel (x=4, y=16): Hero/Abrams#1 must be rank 0 with merged coverage 7/16.
    const std::size_t left_idx = (16u * W + 4u) * 4u;
    CHECK(float_bits(hero_lf.planes[0][left_idx + 0]) == abrams_hash);
    CHECK(std::fabs(hero_lf.planes[0][left_idx + 1] - (7.0f / 16.0f)) < 1e-4f);
    // In CryptoObject, Stage/AbramsBody#1 is rank 0 with 4/16 (unmerged from Gun#2!).
    CHECK(float_bits(obj_lf.planes[0][left_idx + 0]) == body_hash);
    CHECK(std::fabs(obj_lf.planes[0][left_idx + 1] - (4.0f / 16.0f)) < 1e-4f);

    // Check right-half pixel (x=24, y=16): cutout PS discarded UID 1!
    // So Stage/AbramsBody#1 is ABSENT, and Hero/Abrams#1 has coverage 3/16 (from Gun#2 only).
    const std::size_t right_idx = (16u * W + 24u) * 4u;
    bool found_body_right = false;
    bool found_abrams_right = false;
    float abrams_right_cov = 0.0f;
    float prev_cov = 2.0f;
    float sum_cov = 0.0f;
    for (int r = 0; r < 6; ++r) {
        const std::uint32_t p = static_cast<std::uint32_t>(r / 2);
        const std::uint32_t off = static_cast<std::uint32_t>((r % 2) * 2);
        const std::uint32_t oh = float_bits(obj_lf.planes[p][right_idx + off]);
        if (oh == body_hash)
            found_body_right = true;
        const std::uint32_t hh = float_bits(hero_lf.planes[p][right_idx + off]);
        const float hc = hero_lf.planes[p][right_idx + off + 1];
        CHECK(hc <= prev_cov + 1e-6f);
        prev_cov = hc;
        sum_cov += hc;
        if (hh == abrams_hash) {
            found_abrams_right = true;
            abrams_right_cov = hc;
        }
    }
    CHECK(!found_body_right);
    CHECK(found_abrams_right && std::fabs(abrams_right_cov - (3.0f / 16.0f)) < 1e-4f);
    CHECK(sum_cov <= 1.0f + 1e-5f);

    // Verify fullscreen blended or depth-disabled post passes are rejected by bind_draw
    // and never wipe underlying opaque 3D Cryptomatte IDs.
    {
        D3D11_TEXTURE2D_DESC dsv_td{};
        dsv_td.Width = W;
        dsv_td.Height = H;
        dsv_td.MipLevels = 1;
        dsv_td.ArraySize = 1;
        dsv_td.Format = DXGI_FORMAT_D32_FLOAT;
        dsv_td.SampleDesc = {1, 0};
        dsv_td.Usage = D3D11_USAGE_DEFAULT;
        dsv_td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11Texture2D> dsv_tex;
        ComPtr<ID3D11DepthStencilView> dsv;
        CHECK(SUCCEEDED(dev->CreateTexture2D(&dsv_td, nullptr, &dsv_tex)));
        CHECK(SUCCEEDED(dev->CreateDepthStencilView(dsv_tex.Get(), nullptr, &dsv)));
        ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 0.5f, 0);

        D3D11_TEXTURE2D_DESC rtv_td = dsv_td;
        rtv_td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        rtv_td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> hdr_tex;
        ComPtr<ID3D11RenderTargetView> hdr_rtv;
        CHECK(SUCCEEDED(dev->CreateTexture2D(&rtv_td, nullptr, &hdr_tex)));
        CHECK(SUCCEEDED(dev->CreateRenderTargetView(hdr_tex.Get(), nullptr, &hdr_rtv)));
        ID3D11RenderTargetView* rtvs[1] = {hdr_rtv.Get()};
        ctx->OMSetRenderTargets(1, rtvs, dsv.Get());

        D3D11_DEPTH_STENCIL_DESC ds_off{};
        ds_off.DepthEnable = FALSE;
        ds_off.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        ds_off.DepthFunc = D3D11_COMPARISON_ALWAYS;
        ComPtr<ID3D11DepthStencilState> ds_disabled_state;
        CHECK(SUCCEEDED(dev->CreateDepthStencilState(&ds_off, &ds_disabled_state)));

        D3D11_BLEND_DESC blend_add{};
        blend_add.RenderTarget[0].BlendEnable = TRUE;
        blend_add.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        blend_add.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
        blend_add.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        blend_add.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        blend_add.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
        blend_add.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        blend_add.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        ComPtr<ID3D11BlendState> blend_add_state;
        CHECK(SUCCEEDED(dev->CreateBlendState(&blend_add, &blend_add_state)));

        // Depth-disabled fullscreen pass must be rejected.
        ctx->OMSetDepthStencilState(ds_disabled_state.Get(), 0);
        dolly::crypto_dx11::DrawStateGuard g_no_depth;
        CHECK(!acc.bind_draw(dev.Get(), ctx.Get(), uids[7], 1.0f, opaque_ps.Get(),
                             opaque_ps_blob->GetBufferPointer(), opaque_ps_blob->GetBufferSize(),
                             g_no_depth));

        // Additive blended pass must be rejected even with default depth enabled.
        ctx->OMSetDepthStencilState(nullptr, 0);
        const float bf[4] = {0, 0, 0, 0};
        ctx->OMSetBlendState(blend_add_state.Get(), bf, 0xFFFFFFFFu);
        dolly::crypto_dx11::DrawStateGuard g_blended;
        CHECK(!acc.bind_draw(dev.Get(), ctx.Get(), uids[7], 1.0f, opaque_ps.Get(),
                             opaque_ps_blob->GetBufferPointer(), opaque_ps_blob->GetBufferSize(),
                             g_blended));

        // Source 2 Z-prepass opaque premultiplied-over (`ONE, INV_SRC_ALPHA` + `EQUAL`)
        // must be accepted, while non-writing `GREATER_EQUAL` translucent must be rejected.
        D3D11_BLEND_DESC blend_over = blend_add;
        blend_over.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        blend_over.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        ComPtr<ID3D11BlendState> blend_over_state;
        CHECK(SUCCEEDED(dev->CreateBlendState(&blend_over, &blend_over_state)));

        D3D11_DEPTH_STENCIL_DESC ds_eq{};
        ds_eq.DepthEnable = TRUE;
        ds_eq.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        ds_eq.DepthFunc = D3D11_COMPARISON_EQUAL;
        ComPtr<ID3D11DepthStencilState> ds_eq_state;
        CHECK(SUCCEEDED(dev->CreateDepthStencilState(&ds_eq, &ds_eq_state)));

        D3D11_DEPTH_STENCIL_DESC ds_ge = ds_eq;
        ds_ge.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
        ComPtr<ID3D11DepthStencilState> ds_ge_state;
        CHECK(SUCCEEDED(dev->CreateDepthStencilState(&ds_ge, &ds_ge_state)));

        ctx->OMSetBlendState(blend_over_state.Get(), bf, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(ds_ge_state.Get(), 0);
        dolly::crypto_dx11::DrawStateGuard g_translucent;
        CHECK(!acc.bind_draw(dev.Get(), ctx.Get(), uids[7], 1.0f, opaque_ps.Get(),
                             opaque_ps_blob->GetBufferPointer(), opaque_ps_blob->GetBufferSize(),
                             g_translucent));

        ctx->OMSetDepthStencilState(ds_eq_state.Get(), 0);
        dolly::crypto_dx11::DrawStateGuard g_zprepass;
        CHECK(acc.bind_draw(dev.Get(), ctx.Get(), uids[7], 1.0f, opaque_ps.Get(),
                            opaque_ps_blob->GetBufferPointer(), opaque_ps_blob->GetBufferSize(),
                            g_zprepass));
        g_zprepass.restore();

        // Depth-read-only GREATER_EQUAL opaque pass (skybox) must be rejected so sky
        // remains clean background ID=0, while depth-writing G-buffer cutout passes
        // (`DepthWriteMask=ALL, DepthFunc=GREATER_EQUAL`) must be accepted.
        ctx->OMSetBlendState(nullptr, bf, 0xFFFFFFFFu);
        ctx->OMSetDepthStencilState(ds_ge_state.Get(), 0);
        dolly::crypto_dx11::DrawStateGuard g_skybox;
        CHECK(!acc.bind_draw(dev.Get(), ctx.Get(), uids[7], 1.0f, opaque_ps.Get(),
                             opaque_ps_blob->GetBufferPointer(), opaque_ps_blob->GetBufferSize(),
                             g_skybox));

        D3D11_DEPTH_STENCIL_DESC ds_ge_write = ds_ge;
        ds_ge_write.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
        ComPtr<ID3D11DepthStencilState> ds_ge_write_state;
        CHECK(SUCCEEDED(dev->CreateDepthStencilState(&ds_ge_write, &ds_ge_write_state)));
        ctx->OMSetDepthStencilState(ds_ge_write_state.Get(), 0);
        dolly::crypto_dx11::DrawStateGuard g_gbuf_write;
        CHECK(acc.bind_draw(dev.Get(), ctx.Get(), uids[7], 1.0f, cutout_ps.Get(),
                            cutout_ps_blob->GetBufferPointer(), cutout_ps_blob->GetBufferSize(),
                            g_gbuf_write));
        g_gbuf_write.restore();

        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->OMSetBlendState(nullptr, bf, 0xFFFFFFFFu);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }

    // Write multi-part FLOAT32 ZIP16 OpenEXR and verify lossless round-trip.
    const auto tmp_path =
        (std::filesystem::temp_directory_path() / "dolly_crypto_warp_test.exr").string();
    std::vector<dolly::exr::PartSpec> parts;
    for (const auto* lf : {&hero_lf, &obj_lf, &mat_lf}) {
        dolly::exr::PartSpec part;
        const std::string lname = dolly::crypto::layer_name(lf->kind);
        part.name = lname;
        part.width = W;
        part.height = H;
        part.compression = dolly::exr::Compression::Zip;
        part.write_rec709_chromaticities = false;
        part.string_attrs = lf->metadata;
        const std::size_t row_bytes = W * 16u;
        const char* suf[3] = {"00", "01", "02"};
        for (int p = 0; p < 3; ++p) {
            const auto* base = reinterpret_cast<const std::uint8_t*>(lf->planes[p].data());
            const std::string pref = lname + suf[p];
            part.channels.push_back({pref + ".R", dolly::exr::PixelType::Float, base + 0, 16, row_bytes, true});
            part.channels.push_back({pref + ".G", dolly::exr::PixelType::Float, base + 4, 16, row_bytes, true});
            part.channels.push_back({pref + ".B", dolly::exr::PixelType::Float, base + 8, 16, row_bytes, true});
            part.channels.push_back({pref + ".A", dolly::exr::PixelType::Float, base + 12, 16, row_bytes, true});
        }
        parts.push_back(std::move(part));
    }

    std::string err;
    CHECK(dolly::exr::write_exr_file(tmp_path, parts, &err));

    int part_count = 0;
    CHECK(dolly::exr::query_exr_part_count(tmp_path, part_count, &err) && part_count == 3);

    dolly::exr::ReadPart rp0{};
    CHECK(dolly::exr::read_exr_part(tmp_path, 0, rp0, &err));
    CHECK(rp0.name == "CryptoHero");
    CHECK(rp0.channels.size() == 12u);
    const std::string key_pref = "cryptomatte/" + dolly::crypto::layer_prefix_7hex("CryptoHero") + "/";
    std::string val;
    CHECK(rp0.find_string_attr(key_pref + "name", val) && val == "CryptoHero");
    CHECK(rp0.find_string_attr(key_pref + "hash", val) && val == "MurmurHash3_32");
    CHECK(rp0.find_string_attr(key_pref + "conversion", val) && val == "uint32_to_float32");
    CHECK(rp0.find_string_attr(key_pref + "manifest", val) &&
          val.find("\"Hero/Abrams#1\":\"" + dolly::crypto::format_hash_8hex(abrams_hash) + "\"") !=
              std::string::npos);

    const auto* ch_r = rp0.find_channel("CryptoHero00.R");
    const auto* ch_g = rp0.find_channel("CryptoHero00.G");
    CHECK(ch_r && ch_r->type == dolly::exr::PixelType::Float);
    CHECK(ch_g && ch_g->type == dolly::exr::PixelType::Float);
    CHECK(float_bits(ch_r->float_pixels[16u * W + 4u]) == abrams_hash);
    CHECK(std::fabs(ch_g->float_pixels[16u * W + 4u] - (7.0f / 16.0f)) < 1e-6f);

    std::error_code ec;
    std::filesystem::remove(tmp_path, ec);
    acc.release();
}

}  // namespace

int main() {
    test_murmur3_and_spec();
    test_warp_multisample_and_exr();
    std::printf("cryptomatte_warp_tests passed\n");
    return 0;
}
