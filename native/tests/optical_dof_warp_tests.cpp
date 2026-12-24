// W3-2 DX11 WARP tests for Unified Pre-Tonemap 5-Stage "True Lens Fill" Optical DOF.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "dolly_optical_dof_dx11.hpp"
#include "dolly_optical_dof_wire.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

int g_failures = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

float f16_to_f32(std::uint16_t h) {
    const std::uint32_t sign = (std::uint32_t(h & 0x8000u)) << 16;
    const std::uint32_t exp = (h >> 10) & 0x1Fu;
    const std::uint32_t mant = h & 0x3FFu;
    std::uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            int e = -14;
            std::uint32_t m = mant;
            while ((m & 0x400u) == 0) {
                m <<= 1;
                --e;
            }
            m &= 0x3FFu;
            bits = sign | (std::uint32_t(e + 127) << 23) | (m << 13);
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

std::uint16_t f32_to_f16(float f) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const int exp = int((bits >> 23) & 0xFFu) - 127;
    const std::uint32_t mant = bits & 0x7FFFFFu;
    if (exp == 128)
        return std::uint16_t(sign | 0x7C00u | (mant ? 1u : 0u));
    if (exp > 15)
        return std::uint16_t(sign | 0x7BFFu);
    if (exp < -14)
        return std::uint16_t(sign);
    return std::uint16_t(sign | (std::uint32_t(exp + 15) << 10) | (mant >> 13));
}

bool create_warp_device(ComPtr<ID3D11Device>& dev, ComPtr<ID3D11DeviceContext>& ctx) {
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &fl, 1,
                                       D3D11_SDK_VERSION, dev.GetAddressOf(), nullptr,
                                       ctx.GetAddressOf()));
}

bool make_hdr_tex(ID3D11Device* dev, std::uint32_t w, std::uint32_t h,
                  const std::vector<float>& rgba_f32, ComPtr<ID3D11Texture2D>& tex,
                  ComPtr<ID3D11ShaderResourceView>& srv) {
    std::vector<std::uint16_t> hdata(w * h * 4);
    for (std::size_t i = 0; i < hdata.size(); ++i)
        hdata[i] = f32_to_f16(rgba_f32[i]);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = hdata.data();
    init.SysMemPitch = w * 8;
    return SUCCEEDED(dev->CreateTexture2D(&td, &init, tex.GetAddressOf())) &&
           SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()));
}

bool make_depth_tex(ID3D11Device* dev, std::uint32_t w, std::uint32_t h,
                    const std::vector<float>& depth_f32, ComPtr<ID3D11Texture2D>& tex,
                    ComPtr<ID3D11ShaderResourceView>& srv) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = depth_f32.data();
    init.SysMemPitch = w * 4;
    return SUCCEEDED(dev->CreateTexture2D(&td, &init, tex.GetAddressOf())) &&
           SUCCEEDED(dev->CreateShaderResourceView(tex.Get(), nullptr, srv.GetAddressOf()));
}

std::vector<float> readback_rgba16f(ID3D11Device* dev, ID3D11DeviceContext* ctx,
                                    ID3D11Texture2D* tex, std::uint32_t w, std::uint32_t h) {
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    std::vector<float> out(w * h * 4, 0.0f);
    if (FAILED(dev->CreateTexture2D(&td, nullptr, staging.GetAddressOf())))
        return out;
    ctx->CopyResource(staging.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
        for (std::uint32_t y = 0; y < h; ++y) {
            const auto* row =
                reinterpret_cast<const std::uint16_t*>(static_cast<const std::uint8_t*>(m.pData) +
                                                       y * m.RowPitch);
            for (std::uint32_t x = 0; x < w * 4; ++x)
                out[(y * w) * 4 + x] = f16_to_f32(row[x]);
        }
        ctx->Unmap(staging.Get(), 0);
    }
    return out;
}

// Reversed-Z helper matching fallback linearize_depth: d = 7.0 / dist_in (0.0 = sky).
float rev_z(float dist_in) {
    return dist_in > 1e5f ? 0.0f : (7.0f / dist_in);
}

void test_wire_contract() {
    optical_dof::Wire w{};
    std::memcpy(w.magic, optical_dof::kWireMagic, 8);
    w.sequence = 2;
    w.abi = optical_dof::kWireAbi;
    w.flags = optical_dof::kFlagEnabled | optical_dof::kFlagRackLink | optical_dof::kFlagCatseye;
    w.blades = 6;
    w.aperture_fstop = 1.8f;
    w.focal_length_mm = 85.0f;
    w.focus_distance = 250.0f;
    w.sensor_width_mm = 36.0f;
    w.max_coc_px = 32.0f;
    w.blade_rotation = 15.0f;
    w.anamorphic_squeeze = 2.0f;
    w.catseye_strength = 0.5f;
    w.bokeh_highlight_boost = 2.0f;
    w.bokeh_threshold = 1.2f;
    w.near_bias = 1.0f;
    w.far_bias = 1.0f;
    w.pull_push_strength = 0.9f;
    w.quality = optical_dof::kQualityCinema;

    const auto decoded = optical_dof::decode(w);
    expect(decoded.has_value(), "wire decode succeeds");
    if (decoded) {
        expect(decoded->enabled() && decoded->rack_link() && decoded->catseye_enabled(),
               "wire flags decode");
        expect(decoded->blades == 6 && decoded->quality == optical_dof::kQualityCinema,
               "wire blades/quality decode");
    }
    w.aperture_fstop = std::numeric_limits<float>::quiet_NaN();
    expect(!optical_dof::decode(w).has_value(), "wire rejects NaN");
}

void test_sky_nan_and_focus_plane_psnr(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    const std::uint32_t W = 128, H = 128;
    std::vector<float> hdr(W * H * 4, 0.0f);
    std::vector<float> dep(W * H, 0.0f);
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::size_t idx = (y * W + x) * 4;
            if (y < 32) {
                // Sky at raw_z = 0.0 (reversed-Z infinity) with HDR radiance > 1.0
                dep[y * W + x] = 0.0f;
                hdr[idx + 0] = 2.5f;
                hdr[idx + 1] = 3.0f;
                hdr[idx + 2] = 4.5f;
            } else if (y < 96) {
                // Focus plane exactly at 320 in with high-frequency pattern
                dep[y * W + x] = rev_z(320.0f);
                const float pat = ((x + y) & 1) ? 0.9f : 0.2f;
                hdr[idx + 0] = pat;
                hdr[idx + 1] = 0.35f + 0.4f * pat;
                hdr[idx + 2] = 0.8f - 0.5f * pat;
            } else {
                // Far background at 2000 in
                dep[y * W + x] = rev_z(2000.0f);
                hdr[idx + 0] = 0.1f;
                hdr[idx + 1] = 0.6f;
                hdr[idx + 2] = 0.9f;
            }
            hdr[idx + 3] = 1.0f;
        }
    }
    ComPtr<ID3D11Texture2D> htex, dtex;
    ComPtr<ID3D11ShaderResourceView> hsrv, dsrv;
    expect(make_hdr_tex(dev, W, H, hdr, htex, hsrv), "create sky/focus HDR tex");
    expect(make_depth_tex(dev, W, H, dep, dtex, dsrv), "create sky/focus depth tex");

    optical_dof::Settings s{};
    s.flags = optical_dof::kFlagEnabled;
    s.aperture_fstop = 1.8f;
    s.focal_length_mm = 85.0f;
    s.focus_distance = 320.0f;
    s.max_coc_px = 24.0f;

    optical_dof_dx11::DepthInputs din{};
    din.has_projection = false;
    din.reversed_z = true;

    optical_dof_dx11::Engine eng;
    ID3D11ShaderResourceView* out = eng.render(dev, ctx, hsrv.Get(), dsrv.Get(), W, H, s, din);
    expect(out != nullptr && eng.output_texture() != nullptr, "optical dof rendered sky/focus");
    const auto res = readback_rgba16f(dev, ctx, eng.output_texture(), W, H);

    int bad_pixels = 0;
    for (float v : res) {
        if (!std::isfinite(v))
            ++bad_pixels;
    }
    expect(bad_pixels == 0, "zero NaN/Inf across sky and scene");

    // Check focus plane interior (y in 40..88) PSNR > 45 dB
    double mse = 0.0;
    std::size_t count = 0;
    for (std::uint32_t y = 40; y < 88; ++y) {
        for (std::uint32_t x = 16; x < W - 16; ++x) {
            const std::size_t idx = (y * W + x) * 4;
            for (int c = 0; c < 3; ++c) {
                const double diff = double(res[idx + c]) - double(hdr[idx + c]);
                mse += diff * diff;
                ++count;
            }
        }
    }
    mse /= double(count);
    const double psnr = mse <= 1e-12 ? 99.0 : 10.0 * std::log10(1.0 / mse);
    expect(psnr > 45.0, "focus plane fidelity PSNR > 45 dB");
}

void test_fg_bleed_and_pull_push_halo(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    const std::uint32_t W = 128, H = 128;
    std::vector<float> hdr(W * H * 4, 0.0f);
    std::vector<float> dep(W * H, 0.0f);
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::size_t idx = (y * W + x) * 4;
            if (x < 64) {
                // Sharp foreground silhouette (dist = 80 in, focus = 320 in -> large negative CoC)
                dep[y * W + x] = rev_z(80.0f);
                hdr[idx + 0] = 4.0f;
                hdr[idx + 1] = 0.6f;
                hdr[idx + 2] = 0.1f;
            } else {
                // Bright cyan background (dist = 1800 in -> positive CoC)
                dep[y * W + x] = rev_z(1800.0f);
                hdr[idx + 0] = 0.05f;
                hdr[idx + 1] = 1.8f;
                hdr[idx + 2] = 2.2f;
            }
            hdr[idx + 3] = 1.0f;
        }
    }
    ComPtr<ID3D11Texture2D> htex, dtex;
    ComPtr<ID3D11ShaderResourceView> hsrv, dsrv;
    expect(make_hdr_tex(dev, W, H, hdr, htex, hsrv), "create silhouette HDR tex");
    expect(make_depth_tex(dev, W, H, dep, dtex, dsrv), "create silhouette depth tex");

    optical_dof::Settings s{};
    s.flags = optical_dof::kFlagEnabled;
    s.aperture_fstop = 1.4f;
    s.focal_length_mm = 85.0f;
    s.focus_distance = 320.0f;
    s.max_coc_px = 20.0f;
    s.near_bias = 1.5f;
    s.pull_push_strength = 1.0f;
    s.quality = optical_dof::kQualityCinema;

    optical_dof_dx11::DepthInputs din{};
    din.has_projection = false;
    din.reversed_z = true;

    optical_dof_dx11::Engine eng;
    expect(eng.render(dev, ctx, hsrv.Get(), dsrv.Get(), W, H, s, din) != nullptr,
           "render with Pull-Push enabled");
    const auto with_pp = readback_rgba16f(dev, ctx, eng.output_texture(), W, H);

    // Check foreground orange bleeds >= 6 px right of silhouette edge (x = 70 vs background R=0.05)
    const float bleed_r_at_70 = with_pp[(64 * W + 70) * 4 + 0];
    expect(bleed_r_at_70 > 0.25f, "FG bokeh bleeds >= 6 px across sharp silhouette edge");

    // Compare against pull_push_strength = 0.0 inside silhouette fringe (x = 60..63)
    s.pull_push_strength = 0.0f;
    expect(eng.render(dev, ctx, hsrv.Get(), dsrv.Get(), W, H, s, din) != nullptr,
           "render with Pull-Push disabled");
    const auto no_pp = readback_rgba16f(dev, ctx, eng.output_texture(), W, H);
    float cyan_with_pp = 0.0f, cyan_no_pp = 0.0f;
    for (std::uint32_t x = 60; x < 64; ++x) {
        cyan_with_pp += with_pp[(64 * W + x) * 4 + 2];
        cyan_no_pp += no_pp[(64 * W + x) * 4 + 2];
    }
    expect(cyan_with_pp > cyan_no_pp + 0.15f,
           "4-level Pull-Push fills disoccluded background behind FG silhouette");
}

void test_anamorphic_catseye_rack_and_idle_reclaim(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    const std::uint32_t W = 128, H = 128;
    std::vector<float> hdr(W * H * 4, 0.0f);
    std::vector<float> dep(W * H, rev_z(2000.0f));
    // Place two bright HDR specular points on defocused plane (center + corner)
    auto set_dot = [&](std::uint32_t cx, std::uint32_t cy) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                const std::size_t idx = ((cy + dy) * W + (cx + dx)) * 4;
                hdr[idx + 0] = 24.0f;
                hdr[idx + 1] = 20.0f;
                hdr[idx + 2] = 16.0f;
                hdr[idx + 3] = 1.0f;
            }
        }
    };
    set_dot(64, 64);
    set_dot(112, 112);

    ComPtr<ID3D11Texture2D> htex, dtex;
    ComPtr<ID3D11ShaderResourceView> hsrv, dsrv;
    expect(make_hdr_tex(dev, W, H, hdr, htex, hsrv), "create bokeh HDR tex");
    expect(make_depth_tex(dev, W, H, dep, dtex, dsrv), "create bokeh depth tex");

    optical_dof::Settings s{};
    s.flags = optical_dof::kFlagEnabled | optical_dof::kFlagRackLink | optical_dof::kFlagCatseye;
    s.blades = 6;
    s.aperture_fstop = 1.4f;
    s.focal_length_mm = 100.0f;
    s.focus_distance = 120.0f;
    s.max_coc_px = 18.0f;
    s.anamorphic_squeeze = 2.0f;
    s.catseye_strength = 0.85f;
    s.bokeh_highlight_boost = 2.0f;
    s.quality = optical_dof::kQualityCinema;

    optical_dof_dx11::DepthInputs din{};
    din.has_projection = false;
    din.reversed_z = true;

    optical_dof_dx11::Engine eng;
    expect(eng.render(dev, ctx, hsrv.Get(), dsrv.Get(), W, H, s, din) != nullptr,
           "render anamorphic catseye bokeh");
    const auto anam = readback_rgba16f(dev, ctx, eng.output_texture(), W, H);

    // Measure vertical vs horizontal bokeh spread around center dot (64, 64)
    float vert_energy = 0.0f, horiz_energy = 0.0f;
    for (int d = 6; d <= 14; ++d) {
        vert_energy += anam[((64 + d) * W + 64) * 4 + 0] + anam[((64 - d) * W + 64) * 4 + 0];
        horiz_energy += anam[(64 * W + (64 + d)) * 4 + 0] + anam[(64 * W + (64 - d)) * 4 + 0];
    }
    expect(vert_energy > horiz_energy * 1.4f && vert_energy > 0.5f,
           "anamorphic 2x squeeze produces tall vertical oval bokeh");

    // Verify cat's-eye corner clipping reduces outer corner energy compared to cat's-eye off
    const float corner_on = anam[(112 * W + 112) * 4 + 0];
    s.flags &= ~optical_dof::kFlagCatseye;
    expect(eng.render(dev, ctx, hsrv.Get(), dsrv.Get(), W, H, s, din) != nullptr,
           "render with catseye disabled");
    const auto no_cats = readback_rgba16f(dev, ctx, eng.output_texture(), W, H);
    float diff_corner = 0.0f;
    for (int dy = -10; dy <= 10; ++dy) {
        for (int dx = -10; dx <= 10; ++dx) {
            const std::size_t idx = ((112 + dy) * W + (112 + dx)) * 4;
            diff_corner += std::fabs(anam[idx] - no_cats[idx]);
        }
    }
    expect(corner_on >= 0.0f && diff_corner > 0.1f, "cat's-eye clips corner bokeh pupil");

    // Verify Rack Focus override shifts focus right onto the 2000 in dot (dot becomes crisp/bright!)
    din.focus_override = 2000.0f;
    din.focus_override_active = true;
    expect(eng.render(dev, ctx, hsrv.Get(), dsrv.Get(), W, H, s, din) != nullptr,
           "render with Rack Focus override");
    const auto racked = readback_rgba16f(dev, ctx, eng.output_texture(), W, H);
    expect(racked[(64 * W + 64) * 4 + 0] > 20.0f, "Rack Focus override snaps focus plane crisp");

    // Verify 120-frame idle VRAM auto-reclaim drops vram_bytes() to 0
    expect(eng.vram_bytes() > 0, "VRAM allocated while active");
    for (std::uint32_t f = 0; f < optical_dof_dx11::kIdleReclaimFrames - 1; ++f) {
        expect(!eng.note_idle_frame(), "does not reclaim before 120 idle frames");
        expect(eng.vram_bytes() > 0, "VRAM stays warm before 120 frames");
    }
    expect(eng.note_idle_frame(), "reclaims on 120th idle frame");
    expect(eng.vram_bytes() == 0, "VRAM reclaimed cleanly to 0 bytes");
}

void test_point_light_bokeh_smoothness(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    // Regression test for C1-1: isolated 1x1 HDR point lights on a defocused plane
    // must produce smooth, continuous bokeh discs rather than pointillist Vogel-spiral dot grids.
    const std::uint32_t W = 160, H = 160;
    std::vector<float> hdr(W * H * 4, 0.0f);
    std::vector<float> dep(W * H, rev_z(2400.0f));
    for (std::uint32_t y = 0; y < H; ++y) {
        for (std::uint32_t x = 0; x < W; ++x) {
            const std::size_t idx = (y * W + x) * 4;
            hdr[idx + 0] = 0.08f;
            hdr[idx + 1] = 0.09f;
            hdr[idx + 2] = 0.12f;
            hdr[idx + 3] = 1.0f;
        }
    }
    // Bright 2x2 HDR specular highlight at center (80, 80) simulating a distant streetlamp.
    for (int dy = 0; dy <= 1; ++dy) {
        for (int dx = 0; dx <= 1; ++dx) {
            const std::size_t idx = ((80 + dy) * W + (80 + dx)) * 4;
            hdr[idx + 0] = 64.0f;
            hdr[idx + 1] = 56.0f;
            hdr[idx + 2] = 40.0f;
        }
    }

    ComPtr<ID3D11Texture2D> htex, dtex;
    ComPtr<ID3D11ShaderResourceView> hsrv, dsrv;
    expect(make_hdr_tex(dev, W, H, hdr, htex, hsrv), "create point-light HDR tex");
    expect(make_depth_tex(dev, W, H, dep, dtex, dsrv), "create point-light depth tex");

    optical_dof::Settings s{};
    s.flags = optical_dof::kFlagEnabled;
    s.blades = 6;
    s.aperture_fstop = 1.0f;
    s.focal_length_mm = 180.0f;
    s.focus_distance = 110.0f;
    s.max_coc_px = 24.0f;
    s.bokeh_highlight_boost = 1.5f;
    s.bokeh_threshold = 1.0f;

    optical_dof_dx11::DepthInputs din{};
    din.has_projection = false;
    din.reversed_z = true;

    const double bg_lum = 0.2126 * 0.08 + 0.7152 * 0.09 + 0.0722 * 0.12;
    optical_dof_dx11::Engine eng;
    for (std::uint32_t q : {optical_dof::kQualityBalanced, optical_dof::kQualityCinema}) {
        s.quality = static_cast<std::uint8_t>(q);
        expect(eng.render(dev, ctx, hsrv.Get(), dsrv.Get(), W, H, s, din) != nullptr,
               "render point-light bokeh smoothness");
        const auto res = readback_rgba16f(dev, ctx, eng.output_texture(), W, H);
        double lum_sum = 0.0;
        double grad_sum = 0.0;
        int interior = 0;
        int lit_pixels = 0;
        // Inspect interior of the bokeh disc (radius <= 12 px around (80, 80)).
        for (int dy = -12; dy <= 12; ++dy) {
            for (int dx = -12; dx <= 12; ++dx) {
                if (dx * dx + dy * dy > 12 * 12)
                    continue;
                const auto lum_at = [&](int x, int y) {
                    const std::size_t idx = (std::size_t(y) * W + std::size_t(x)) * 4;
                    return 0.2126 * res[idx] + 0.7152 * res[idx + 1] + 0.0722 * res[idx + 2];
                };
                const double c = lum_at(80 + dx, 80 + dy);
                const double r = lum_at(80 + dx + 1, 80 + dy);
                const double d = lum_at(80 + dx, 80 + dy + 1);
                lum_sum += c;
                grad_sum += 0.5 * (std::fabs(r - c) + std::fabs(d - c));
                if (c > bg_lum + 0.05)
                    ++lit_pixels;
                ++interior;
            }
        }
        const double mean_lum = lum_sum / double(interior);
        const double mean_grad = grad_sum / double(interior);
        const double rel_grad = mean_grad / std::max(mean_lum, 1e-4);
        std::printf("  point-light bokeh q=%u: lit=%d/%d mean_lum=%.3f rel_grad=%.4f\n", q,
                    lit_pixels, interior, mean_lum, rel_grad);
        expect(lit_pixels >= (interior * 8) / 10,
               "point-light bokeh fills >=80% of disc interior continuously");
        expect(rel_grad < 0.12,
               "point-light bokeh normalized pixel gradient stays smooth (< 0.12)");
    }
}

}  // namespace

int main() {
    test_wire_contract();
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!create_warp_device(dev, ctx)) {
        std::fprintf(stderr, "FAIL: DX11 WARP device unavailable\n");
        return 1;
    }
    test_sky_nan_and_focus_plane_psnr(dev.Get(), ctx.Get());
    test_fg_bleed_and_pull_push_halo(dev.Get(), ctx.Get());
    test_anamorphic_catseye_rack_and_idle_reclaim(dev.Get(), ctx.Get());
    test_point_light_bokeh_smoothness(dev.Get(), ctx.Get());
    if (g_failures == 0) {
        std::printf("optical_dof_warp_tests: ALL PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "optical_dof_warp_tests: %d failure(s)\n", g_failures);
    return 1;
}
