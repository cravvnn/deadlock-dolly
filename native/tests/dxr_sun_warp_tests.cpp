// DX11 WARP + Live Hardware DXR 1.1 CTest for C8-3 Differential Sun Visibility
// & Adjustable Sun Shadows (DLYDXR01, Action 287).
//
// Part A (WARP DX11 — always runs on CI & locally):
//   1. DLYDXR01 wire layout (128 B), encode/decode, range rejection, and presets.
//   2. Renders a 3D architectural courtyard (buildings + tall pillar + ground plaza)
//      under Baseline, Golden Hour (low sun long shadows), and High Noon.
//   3. Verifies shadow pixels darken measurably while sun-lit pixels lift & warm,
//      sky pixels remain untouched bit-for-bit, and release_gpu() recovers cleanly.
//   4. Saves 960x420 showcase triptych to <dir>\warp_c83_sun_shadows.png when
//      DOLLY_WRITE_SHOWCASE_PNG env var is set.
//
// Part B (Live Hardware DXR 1.1 Phase 0 Spike — e.g. NVIDIA GeForce RTX 4070):
//   1. Enumerates hardware DXGI adapter; skips gracefully with exit 0 if no DXR 1.1 GPU.
//   2. Creates real 1920x1080 hardware DX11 + DX12 shared-handle/fence interop,
//      builds a real multi-building + hero BLAS/TLAS (>= 4,000 triangles),
//      verifies exact RayQuery shadow mask accuracy (vis_sun < 0.1 inside shadow
//      vs vis_sun > 0.9 in open sun), and prints 25-frame avg & p95 ms vs <= 2.5 ms gate!

#include "dolly_dxr_sun_dx11.hpp"
#include "dolly_dxr_sun_wire.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

void require(bool cond, const char* msg) {
    if (!cond)
        throw std::runtime_error(msg);
}

struct Mat4 {
    float m[16]{};
};

Mat4 mat_mul(const Mat4& a, const Mat4& b) noexcept {
    Mat4 r{};
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k)
                s += a.m[row * 4 + k] * b.m[k * 4 + col];
            r.m[row * 4 + col] = s;
        }
    return r;
}

bool mat_inv(const Mat4& in, Mat4& out) noexcept {
    const float* m = in.m;
    const float a00 = m[0], a01 = m[1], a02 = m[2], a03 = m[3];
    const float a10 = m[4], a11 = m[5], a12 = m[6], a13 = m[7];
    const float a20 = m[8], a21 = m[9], a22 = m[10], a23 = m[11];
    const float a30 = m[12], a31 = m[13], a32 = m[14], a33 = m[15];
    const float b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10;
    const float b02 = a00 * a13 - a03 * a10, b03 = a01 * a12 - a02 * a11;
    const float b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
    const float b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30;
    const float b08 = a20 * a33 - a23 * a30, b09 = a21 * a32 - a22 * a31;
    const float b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
    const float det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
    if (std::fabs(det) < 1e-25f)
        return false;
    const float inv = 1.0f / det;
    out.m[0] = (a11 * b11 - a12 * b10 + a13 * b09) * inv;
    out.m[1] = (a02 * b10 - a01 * b11 - a03 * b09) * inv;
    out.m[2] = (a31 * b05 - a32 * b04 + a33 * b03) * inv;
    out.m[3] = (a22 * b04 - a21 * b05 - a23 * b03) * inv;
    out.m[4] = (a12 * b08 - a10 * b11 - a13 * b07) * inv;
    out.m[5] = (a00 * b11 - a02 * b08 + a03 * b07) * inv;
    out.m[6] = (a32 * b02 - a30 * b05 - a33 * b01) * inv;
    out.m[7] = (a20 * b05 - a22 * b02 + a23 * b01) * inv;
    out.m[8] = (a10 * b10 - a11 * b08 + a13 * b06) * inv;
    out.m[9] = (a01 * b08 - a00 * b10 - a03 * b06) * inv;
    out.m[10] = (a30 * b04 - a31 * b02 + a33 * b00) * inv;
    out.m[11] = (a21 * b02 - a20 * b04 - a23 * b00) * inv;
    out.m[12] = (a11 * b07 - a10 * b09 - a12 * b06) * inv;
    out.m[13] = (a00 * b09 - a01 * b07 + a02 * b06) * inv;
    out.m[14] = (a31 * b01 - a30 * b03 - a32 * b00) * inv;
    out.m[15] = (a20 * b03 - a21 * b01 + a22 * b00) * inv;
    return true;
}

void build_perspective_revz(const float eye[3], const float target[3], float fov_y_deg,
                            float aspect, float near_z, Mat4& out_vp, Mat4& out_ivp) noexcept {
    float f[3] = {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
    const float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    f[0] /= fl; f[1] /= fl; f[2] /= fl;
    const float up_ref[3] = {0.0f, 0.0f, 1.0f};
    float r[3] = {f[1] * up_ref[2] - f[2] * up_ref[1],
                  f[2] * up_ref[0] - f[0] * up_ref[2],
                  f[0] * up_ref[1] - f[1] * up_ref[0]};
    const float rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
    r[0] /= rl; r[1] /= rl; r[2] /= rl;
    float u[3] = {r[1] * f[2] - r[2] * f[1],
                  r[2] * f[0] - r[0] * f[2],
                  r[0] * f[1] - r[1] * f[0]};

    Mat4 V{};
    V.m[0] = r[0]; V.m[1] = r[1]; V.m[2] = r[2];
    V.m[3] = -(r[0] * eye[0] + r[1] * eye[1] + r[2] * eye[2]);
    V.m[4] = u[0]; V.m[5] = u[1]; V.m[6] = u[2];
    V.m[7] = -(u[0] * eye[0] + u[1] * eye[1] + u[2] * eye[2]);
    V.m[8] = f[0]; V.m[9] = f[1]; V.m[10] = f[2];
    V.m[11] = -(f[0] * eye[0] + f[1] * eye[1] + f[2] * eye[2]);
    V.m[15] = 1.0f;

    const float fy = 1.0f / std::tan(fov_y_deg * 0.5f * 3.14159265f / 180.0f);
    const float fx = fy / aspect;
    Mat4 P{};
    P.m[0] = fx;
    P.m[5] = fy;
    P.m[11] = near_z;
    P.m[14] = 1.0f;

    out_vp = mat_mul(P, V);
    mat_inv(out_vp, out_ivp);
}

struct SceneBox {
    float bmin[3];
    float bmax[3];
    float albedo[3];
};

// Courtyard scene: buildings, tall foreground obelisk, low parapet wall, hero stand-in.
static constexpr SceneBox kCourtyardBoxes[] = {
    // Tall right-side tower casting dramatic westward shadow across central plaza when sun is +X!
    {{ 75.0f, -15.0f, 0.0f}, {165.0f,  95.0f, 220.0f}, {0.62f, 0.58f, 0.53f}},
    // Left-side architectural building with setback roof.
    {{-230.0f,  40.0f, 0.0f}, {-125.0f, 165.0f, 175.0f}, {0.55f, 0.56f, 0.60f}},
    // Central slim stone pillar casting a crisp readable shadow across the open plaza.
    {{-18.0f, -85.0f, 0.0f}, { 18.0f, -49.0f, 145.0f}, {0.66f, 0.62f, 0.56f}},
    // Hero silhouette block near the plaza center-left.
    {{-78.0f, -72.0f, 0.0f}, {-50.0f, -44.0f,  76.0f}, {0.54f, 0.44f, 0.42f}},
    // Rear bridge / lintel span across back courtyard.
    {{-130.0f, 130.0f, 90.0f}, { 95.0f, 175.0f, 128.0f}, {0.58f, 0.55f, 0.50f}},
};

struct RayHit {
    bool hit = false;
    float t = 1e9f;
    float n[3]{};
};

RayHit ray_aabb(const float ro[3], const float rd[3], const float bmin[3],
                const float bmax[3]) noexcept {
    RayHit out{};
    float tmin = 0.001f;
    float tmax = 1e9f;
    int axis = -1;
    float sgn = 1.0f;
    for (int a = 0; a < 3; ++a) {
        const float d = std::fabs(rd[a]) < 1e-7f ? (rd[a] >= 0.0f ? 1e-7f : -1e-7f) : rd[a];
        float t0 = (bmin[a] - ro[a]) / d;
        float t1 = (bmax[a] - ro[a]) / d;
        float s = -1.0f;
        if (t0 > t1) {
            std::swap(t0, t1);
            s = 1.0f;
        }
        if (t0 > tmin) {
            tmin = t0;
            axis = a;
            sgn = s;
        }
        tmax = std::min(tmax, t1);
        if (tmax <= tmin)
            return out;
    }
    if (axis < 0)
        return out;
    out.hit = true;
    out.t = tmin;
    out.n[axis] = sgn;
    return out;
}

void synthesize_courtyard_buffers(UINT w, UINT h, const float eye[3], const Mat4& vp,
                                  const Mat4& ivp, std::vector<std::uint8_t>& out_rgba,
                                  std::vector<float>& out_depth) {
    out_rgba.assign(static_cast<std::size_t>(w) * h * 4u, 0);
    out_depth.assign(static_cast<std::size_t>(w) * h, 0.0f);

    for (UINT y = 0; y < h; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
        const float ndc_y = 1.0f - v * 2.0f;
        for (UINT x = 0; x < w; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            const float ndc_x = u * 2.0f - 1.0f;

            auto unproj = [&](float zn, float out[3]) {
                const float xw = ivp.m[0] * ndc_x + ivp.m[1] * ndc_y + ivp.m[2] * zn + ivp.m[3];
                const float yw = ivp.m[4] * ndc_x + ivp.m[5] * ndc_y + ivp.m[6] * zn + ivp.m[7];
                const float zw = ivp.m[8] * ndc_x + ivp.m[9] * ndc_y + ivp.m[10] * zn + ivp.m[11];
                const float ww = ivp.m[12] * ndc_x + ivp.m[13] * ndc_y + ivp.m[14] * zn + ivp.m[15];
                out[0] = xw / ww; out[1] = yw / ww; out[2] = zw / ww;
            };
            float pn[3]{}, pf[3]{};
            unproj(0.95f, pn);
            unproj(0.05f, pf);
            float rd[3] = {pf[0] - pn[0], pf[1] - pn[1], pf[2] - pn[2]};
            const float rl = std::sqrt(rd[0] * rd[0] + rd[1] * rd[1] + rd[2] * rd[2]);
            rd[0] /= rl; rd[1] /= rl; rd[2] /= rl;

            // Clear twilight-blue gradient sky (unchanged by differential sun pass).
            const float sky_t = std::clamp(1.0f - v * 1.4f, 0.0f, 1.0f);
            float col[3] = {
                0.28f - 0.14f * sky_t,
                0.38f - 0.12f * sky_t,
                0.56f - 0.06f * sky_t,
            };

            float best_t = 1e9f;
            float hit_p[3]{};
            bool has_hit = false;

            // Plaza ground plane (z = 0).
            if (rd[2] < -1e-5f) {
                const float tg = (0.0f - eye[2]) / rd[2];
                if (tg > 0.0f && tg < 3500.0f) {
                    best_t = tg;
                    hit_p[0] = eye[0] + rd[0] * tg;
                    hit_p[1] = eye[1] + rd[1] * tg;
                    hit_p[2] = 0.0f;
                    has_hit = true;
                    const int tx = static_cast<int>(std::floor(hit_p[0] / 48.0f));
                    const int ty = static_cast<int>(std::floor(hit_p[1] / 48.0f));
                    const float checker = ((tx + ty) & 1) ? 0.04f : -0.02f;
                    col[0] = 0.44f + checker;
                    col[1] = 0.44f + checker;
                    col[2] = 0.46f + checker;
                }
            }

            // Architectural boxes.
            for (const auto& box : kCourtyardBoxes) {
                const RayHit bh = ray_aabb(eye, rd, box.bmin, box.bmax);
                if (bh.hit && bh.t < best_t) {
                    best_t = bh.t;
                    hit_p[0] = eye[0] + rd[0] * bh.t;
                    hit_p[1] = eye[1] + rd[1] * bh.t;
                    hit_p[2] = eye[2] + rd[2] * bh.t;
                    has_hit = true;
                    // Neutral flat hemisphere ambient base so sun/shadow modulation reads clearly.
                    const float hemi = 0.78f + 0.14f * bh.n[2] + 0.04f * bh.n[0];
                    col[0] = box.albedo[0] * hemi;
                    col[1] = box.albedo[1] * hemi;
                    col[2] = box.albedo[2] * hemi;
                }
            }

            if (has_hit) {
                const float cz = vp.m[8] * hit_p[0] + vp.m[9] * hit_p[1] + vp.m[10] * hit_p[2] + vp.m[11];
                const float cw = vp.m[12] * hit_p[0] + vp.m[13] * hit_p[1] + vp.m[14] * hit_p[2] + vp.m[15];
                out_depth[static_cast<std::size_t>(y) * w + x] =
                    std::clamp(cz / std::max(cw, 1e-4f), 0.0f, 1.0f);
            }
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4u;
            out_rgba[i + 0] = static_cast<std::uint8_t>(std::clamp(col[0], 0.0f, 1.0f) * 255.0f + 0.5f);
            out_rgba[i + 1] = static_cast<std::uint8_t>(std::clamp(col[1], 0.0f, 1.0f) * 255.0f + 0.5f);
            out_rgba[i + 2] = static_cast<std::uint8_t>(std::clamp(col[2], 0.0f, 1.0f) * 255.0f + 0.5f);
            out_rgba[i + 3] = 255u;
        }
    }
}

// Subdivide every courtyard box into a >= 4,000-triangle mesh for real DXR 1.1 BLAS/TLAS.
void append_subdivided_box(const float bmin[3], const float bmax[3], std::uint32_t segs,
                           std::vector<float>& pos, std::vector<std::uint32_t>& idx) {
    auto add_face = [&](int u_axis, int v_axis, int w_axis, float w_val, bool flip) {
        const std::uint32_t base_v = static_cast<std::uint32_t>(pos.size() / 3u);
        for (std::uint32_t j = 0; j <= segs; ++j) {
            const float tv = static_cast<float>(j) / static_cast<float>(segs);
            const float v_coord = bmin[v_axis] + (bmax[v_axis] - bmin[v_axis]) * tv;
            for (std::uint32_t i = 0; i <= segs; ++i) {
                const float tu = static_cast<float>(i) / static_cast<float>(segs);
                const float u_coord = bmin[u_axis] + (bmax[u_axis] - bmin[u_axis]) * tu;
                float p[3]{};
                p[u_axis] = u_coord;
                p[v_axis] = v_coord;
                p[w_axis] = w_val;
                pos.push_back(p[0]);
                pos.push_back(p[1]);
                pos.push_back(p[2]);
            }
        }
        const std::uint32_t stride = segs + 1u;
        for (std::uint32_t j = 0; j < segs; ++j) {
            for (std::uint32_t i = 0; i < segs; ++i) {
                const std::uint32_t v00 = base_v + j * stride + i;
                const std::uint32_t v10 = v00 + 1u;
                const std::uint32_t v01 = v00 + stride;
                const std::uint32_t v11 = v01 + 1u;
                if (!flip) {
                    idx.push_back(v00); idx.push_back(v10); idx.push_back(v11);
                    idx.push_back(v00); idx.push_back(v11); idx.push_back(v01);
                } else {
                    idx.push_back(v00); idx.push_back(v11); idx.push_back(v10);
                    idx.push_back(v00); idx.push_back(v01); idx.push_back(v11);
                }
            }
        }
    };
    add_face(0, 1, 2, bmax[2], false);
    add_face(0, 1, 2, bmin[2], true);
    add_face(0, 2, 1, bmax[1], true);
    add_face(0, 2, 1, bmin[1], false);
    add_face(1, 2, 0, bmax[0], false);
    add_face(1, 2, 0, bmin[0], true);
}

void build_courtyard_mesh(std::vector<float>& pos, std::vector<std::uint32_t>& idx) {
    pos.clear();
    idx.clear();
    // 5 boxes x 6 faces x 8x8 quads x 2 tris = 3,840 tris + ground plane 16x16x2 = 512 -> 4,352 tris!
    for (const auto& box : kCourtyardBoxes)
        append_subdivided_box(box.bmin, box.bmax, 8u, pos, idx);
    // Add subdivided ground plaza slab slightly below z = 0 (-2..0).
    const float gmin[3] = {-900.0f, -900.0f, -4.0f};
    const float gmax[3] = { 900.0f,  900.0f,  0.0f};
    append_subdivided_box(gmin, gmax, 6u, pos, idx);
}

bool save_png_rgba(const std::filesystem::path& path, const std::vector<std::uint8_t>& rgba,
                   UINT w, UINT h) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic))))
        return false;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    std::vector<std::uint8_t> bgra(rgba.size());
    for (std::size_t i = 0; i + 3 < rgba.size(); i += 4) {
        bgra[i + 0] = rgba[i + 2];
        bgra[i + 1] = rgba[i + 1];
        bgra[i + 2] = rgba[i + 0];
        bgra[i + 3] = 255u;
    }
    if (FAILED(wic->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(w, h)) || FAILED(frame->SetPixelFormat(&format)) ||
        format != GUID_WICPixelFormat32bppBGRA ||
        FAILED(frame->WritePixels(h, w * 4, static_cast<UINT>(bgra.size()), bgra.data())) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        return false;
    return true;
}

bool project_world_to_pixel(const Mat4& vp, UINT w, UINT h, const float p[3], UINT& ox,
                            UINT& oy) noexcept {
    const float cx = vp.m[0] * p[0] + vp.m[1] * p[1] + vp.m[2] * p[2] + vp.m[3];
    const float cy = vp.m[4] * p[0] + vp.m[5] * p[1] + vp.m[6] * p[2] + vp.m[7];
    const float cw = vp.m[12] * p[0] + vp.m[13] * p[1] + vp.m[14] * p[2] + vp.m[15];
    if (cw <= 1e-4f)
        return false;
    const float u = (cx / cw) * 0.5f + 0.5f;
    const float v = 0.5f - (cy / cw) * 0.5f;
    if (u < 0.0f || u >= 1.0f || v < 0.0f || v >= 1.0f)
        return false;
    ox = std::min<UINT>(static_cast<UINT>(u * static_cast<float>(w)), w - 1u);
    oy = std::min<UINT>(static_cast<UINT>(v * static_cast<float>(h)), h - 1u);
    return true;
}

std::string read_env_var(const char* name) {
    char buf[1024]{};
    const DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
    return (n > 0 && n < sizeof(buf)) ? std::string(buf, n) : std::string{};
}

void run_part_a_warp() {
    using namespace dolly::dxr_sun_wire;
    using namespace dolly::dxr_sun_dx11;

    // 1. DLYDXR01 wire round-trip & preset checks.
    {
        for (std::uint32_t p = kPresetCustom; p < kPresetCount; ++p) {
            const Config cfg = preset_config(p, true);
            const Wire w = encode(cfg, 10 + p * 2);
            Config dec{};
            require(decode(w, dec), "DLYDXR01 preset decode failed");
            require(dec.preset == p && dec.enabled(), "DLYDXR01 preset/enabled mismatch");
        }
        Wire bad = encode(preset_config(kPresetGolden, true), 4);
        bad.elevation_deg = 95.0f;
        Config dec{};
        require(!decode(bad, dec), "DLYDXR01 accepted elevation > 85 deg");
        bad = encode(preset_config(kPresetGolden, true), 4);
        bad.sequence = 5;  // inject odd seqlock sequence directly
        require(!decode(bad, dec), "DLYDXR01 accepted odd sequence");
    }

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL lvl = D3D_FEATURE_LEVEL_11_0;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &lvl, 1,
                                        D3D11_SDK_VERSION, &dev, nullptr, &ctx)),
            "WARP DX11 creation failed");

    constexpr UINT PW = 320, PH = 420;
    const float eye[3] = {-30.0f, -430.0f, 185.0f};
    const float tgt[3] = {0.0f, 10.0f, 45.0f};
    Mat4 vp{}, ivp{};
    build_perspective_revz(eye, tgt, 46.0f, static_cast<float>(PW) / static_cast<float>(PH), 8.0f,
                           vp, ivp);

    std::vector<std::uint8_t> base_rgba;
    std::vector<float> base_depth;
    synthesize_courtyard_buffers(PW, PH, eye, vp, ivp, base_rgba, base_depth);

    D3D11_TEXTURE2D_DESC bb_desc{};
    bb_desc.Width = PW;
    bb_desc.Height = PH;
    bb_desc.MipLevels = 1;
    bb_desc.ArraySize = 1;
    bb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bb_desc.SampleDesc.Count = 1;
    bb_desc.Usage = D3D11_USAGE_DEFAULT;
    bb_desc.BindFlags = D3D11_BIND_RENDER_TARGET;

    ComPtr<ID3D11Texture2D> bb, staging, dtex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> dsrv;
    require(SUCCEEDED(dev->CreateTexture2D(&bb_desc, nullptr, &bb)), "Create BB failed");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv)), "Create RTV failed");
    D3D11_TEXTURE2D_DESC st_desc = bb_desc;
    st_desc.Usage = D3D11_USAGE_STAGING;
    st_desc.BindFlags = 0;
    st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    require(SUCCEEDED(dev->CreateTexture2D(&st_desc, nullptr, &staging)), "Create staging failed");

    D3D11_TEXTURE2D_DESC d_desc{};
    d_desc.Width = PW;
    d_desc.Height = PH;
    d_desc.MipLevels = 1;
    d_desc.ArraySize = 1;
    d_desc.Format = DXGI_FORMAT_R32_FLOAT;
    d_desc.SampleDesc.Count = 1;
    d_desc.Usage = D3D11_USAGE_IMMUTABLE;
    d_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA d_init{base_depth.data(), PW * 4, 0};
    require(SUCCEEDED(dev->CreateTexture2D(&d_desc, &d_init, &dtex)), "Create depth failed");
    require(SUCCEEDED(dev->CreateShaderResourceView(dtex.Get(), nullptr, &dsrv)),
            "Create depth SRV failed");

    auto render_panel = [&](const Config& cfg) {
        ctx->UpdateSubresource(bb.Get(), 0, nullptr, base_rgba.data(), PW * 4, 0);
        if (cfg.enabled()) {
            require(render_explicit(dev.Get(), ctx.Get(), rtv.Get(), dsrv.Get(), PW, PH, ivp.m,
                                    eye, true, cfg, 1, vp.m),
                    "WARP render_explicit failed");
        }
        ctx->CopyResource(staging.Get(), bb.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        require(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)), "Map failed");
        std::vector<std::uint8_t> px(PW * PH * 4);
        for (UINT y = 0; y < PH; ++y) {
            const auto* row = static_cast<const std::uint8_t*>(map.pData) + y * map.RowPitch;
            std::memcpy(px.data() + static_cast<std::size_t>(y) * PW * 4u, row, PW * 4u);
        }
        ctx->Unmap(staging.Get(), 0);
        return px;
    };

    Config cfg_base = preset_config(kPresetGolden, false);
    Config cfg_golden = preset_config(kPresetGolden, true);
    cfg_golden.azimuth_deg = 12.0f;  // Sun from right (+X): tower & pillar cast long shadows left!
    cfg_golden.elevation_deg = 22.0f;
    cfg_golden.shadow_darkness = 0.80f;
    cfg_golden.sun_intensity = 1.65f;

    Config cfg_noon = preset_config(kPresetNoon, true);
    cfg_noon.azimuth_deg = 45.0f;
    cfg_noon.elevation_deg = 72.0f;
    cfg_noon.shadow_darkness = 0.65f;
    cfg_noon.sun_intensity = 1.45f;

    const auto px_base = render_panel(cfg_base);
    const auto px_golden = render_panel(cfg_golden);
    const auto px_noon = render_panel(cfg_noon);

    const BackendStatus st = backend_status();
    require(st.backend == BackendKind::DepthRaymarch,
            "WARP should cleanly select DepthRaymarch backend");

    // Pick a ground pixel directly in the tower's westward shadow vs an open sunlit plaza pixel.
    // Tower spans x=[75..165], y=[-15..95], z=[0..220]. At az=12 deg, el=22 deg, sun ray goes (+0.907, +0.193, +0.375).
    // Point (-40, 15, 0) shooting along sunDir hits tower at t ~ 127 (x=75, y=39, z=48)!
    // Point (20, -170, 0) is completely open in front of the pillar and sunlit!
    const float pt_shadow[3] = {-40.0f, 15.0f, 0.0f};
    const float pt_lit[3] = {20.0f, -170.0f, 0.0f};
    UINT sx = 0, sy = 0, lx = 0, ly = 0;
    require(project_world_to_pixel(vp, PW, PH, pt_shadow, sx, sy), "Shadow probe out of frame");
    require(project_world_to_pixel(vp, PW, PH, pt_lit, lx, ly), "Lit probe out of frame");

    auto luma_at = [&](const std::vector<std::uint8_t>& px, UINT x, UINT y) {
        const std::size_t i = (static_cast<std::size_t>(y) * PW + x) * 4u;
        return 0.2126 * px[i] + 0.7152 * px[i + 1] + 0.0722 * px[i + 2];
    };

    const double base_sh = luma_at(px_base, sx, sy);
    const double gold_sh = luma_at(px_golden, sx, sy);
    const double base_lt = luma_at(px_base, lx, ly);
    const double gold_lt = luma_at(px_golden, lx, ly);
    std::printf("WARP Part A — Shadow pixel luma: base=%.1f -> golden=%.1f | Lit pixel luma: base=%.1f -> golden=%.1f\n",
                base_sh, gold_sh, base_lt, gold_lt);
    require(gold_sh < base_sh - 18.0, "Directional shadow did not measurably darken!");
    require(gold_lt > base_lt + 12.0, "Sun-lit ground did not measurably brighten!");

    // Sky pixel (top-left) untouched bit-for-bit.
    require(px_golden[0] == px_base[0] && px_golden[1] == px_base[1] && px_golden[2] == px_base[2],
            "Sky pixel was altered by sun shadow pass!");

    // release_gpu() recovery.
    release_gpu();
    const auto px_rec = render_panel(cfg_golden);
    require(luma_at(px_rec, sx, sy) < base_sh - 18.0, "Recovery render after release_gpu() failed");

    // 4. FSR resolution scaling (half-res depth on full-res RTV) + _UNORM_SRGB typeless RTV
    //    + affect_heroes=false hero-matte preservation regression checks.
    {
        constexpr UINT RW = 160, RH = 90, DW = 80, DH = 45;
        std::vector<float> h_depth(DW * DH, 0.0f);
        for (UINT y = DH / 2; y < DH; ++y)
            for (UINT x = 0; x < DW; ++x)
                h_depth[y * DW + x] = 0.08f;  // ground plane in lower half, sky (0.0) in upper half

        D3D11_TEXTURE2D_DESC dtd{};
        dtd.Width = DW; dtd.Height = DH; dtd.MipLevels = 1; dtd.ArraySize = 1;
        dtd.Format = DXGI_FORMAT_R32_FLOAT; dtd.SampleDesc.Count = 1;
        dtd.Usage = D3D11_USAGE_IMMUTABLE; dtd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA dinit{h_depth.data(), DW * 4u, 0};
        ComPtr<ID3D11Texture2D> dtex;
        ComPtr<ID3D11ShaderResourceView> h_dsrv;
        require(SUCCEEDED(dev->CreateTexture2D(&dtd, &dinit, &dtex)) &&
                    SUCCEEDED(dev->CreateShaderResourceView(dtex.Get(), nullptr, &h_dsrv)),
                "FSR depth SRV creation failed");

        // Hero matte covering right half of lower ground (x >= RW/2, y >= RH/2).
        std::vector<std::uint8_t> matte_px(RW * RH, 0u);
        for (UINT y = RH / 2; y < RH; ++y)
            for (UINT x = RW / 2; x < RW; ++x)
                matte_px[y * RW + x] = 1u;
        D3D11_TEXTURE2D_DESC mtd{};
        mtd.Width = RW; mtd.Height = RH; mtd.MipLevels = 1; mtd.ArraySize = 1;
        mtd.Format = DXGI_FORMAT_R8_UINT; mtd.SampleDesc.Count = 1;
        mtd.Usage = D3D11_USAGE_IMMUTABLE; mtd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA minit{matte_px.data(), RW, 0};
        ComPtr<ID3D11Texture2D> mtex;
        ComPtr<ID3D11ShaderResourceView> msrv;
        require(SUCCEEDED(dev->CreateTexture2D(&mtd, &minit, &mtex)) &&
                    SUCCEEDED(dev->CreateShaderResourceView(mtex.Get(), nullptr, &msrv)),
                "Hero matte SRV creation failed");

        // Distinct quadrant colors in a TYPELESS texture viewed as _UNORM_SRGB RTV.
        std::vector<std::uint8_t> init_srgb(RW * RH * 4u, 255u);
        for (UINT y = 0; y < RH; ++y) {
            for (UINT x = 0; x < RW; ++x) {
                const std::size_t idx = (static_cast<std::size_t>(y) * RW + x) * 4u;
                const bool right = (x >= RW / 2);
                const bool bottom = (y >= RH / 2);
                init_srgb[idx + 0] = right ? 200u : 80u;
                init_srgb[idx + 1] = bottom ? 150u : 110u;
                init_srgb[idx + 2] = (right ^ bottom) ? 180u : 90u;
                init_srgb[idx + 3] = 255u;
            }
        }
        D3D11_TEXTURE2D_DESC rtd{};
        rtd.Width = RW; rtd.Height = RH; rtd.MipLevels = 1; rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS; rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D11_USAGE_DEFAULT;
        rtd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA rinit{init_srgb.data(), RW * 4u, 0};
        ComPtr<ID3D11Texture2D> rtex, rstage;
        ComPtr<ID3D11RenderTargetView> srgb_rtv;
        D3D11_RENDER_TARGET_VIEW_DESC rtvd{};
        rtvd.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        rtvd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        require(SUCCEEDED(dev->CreateTexture2D(&rtd, &rinit, &rtex)) &&
                    SUCCEEDED(dev->CreateRenderTargetView(rtex.Get(), &rtvd, &srgb_rtv)),
                "SRGB typeless RTV creation failed");
        rtd.Usage = D3D11_USAGE_STAGING; rtd.BindFlags = 0; rtd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        require(SUCCEEDED(dev->CreateTexture2D(&rtd, nullptr, &rstage)), "SRGB staging failed");

        Config cfg_no_hero = preset_config(kPresetGolden, true);
        cfg_no_hero.flags &= ~kFlagAffectHeroes;
        require(render_explicit(dev.Get(), ctx.Get(), srgb_rtv.Get(), h_dsrv.Get(), DW, DH,
                                ivp.m, eye, true, cfg_no_hero, 1u, vp.m, msrv.Get(), RW, RH),
                "FSR + SRGB + affect_heroes=false render failed");

        ctx->CopyResource(rstage.Get(), rtex.Get());
        D3D11_MAPPED_SUBRESOURCE smap{};
        require(SUCCEEDED(ctx->Map(rstage.Get(), 0, D3D11_MAP_READ, 0, &smap)), "SRGB map failed");
        auto check_exact = [&](UINT px, UINT py, const char* label) {
            const auto* row = static_cast<const std::uint8_t*>(smap.pData) + py * smap.RowPitch;
            const std::size_t si = (static_cast<std::size_t>(py) * RW + px) * 4u;
            for (int c = 0; c < 3; ++c) {
                const int diff = std::abs(int(row[px * 4u + c]) - int(init_srgb[si + c]));
                require(diff <= 1, label);
            }
        };
        // Top-right sky pixel (beyond half-res DW!) must preserve its exact SRGB quadrant color
        // (proving both zero double-gamma AND zero FSR top-left cropping).
        check_exact(RW - 12, 12, "FSR/SRGB top-right sky pixel was cropped or double-gamma-encoded");
        // Bottom-right hero matte pixel must stay untouched when affect_heroes=false.
        check_exact(RW - 12, RH - 12, "affect_heroes=false modified hero-masked pixel");
        ctx->Unmap(rstage.Get(), 0);
    }

    // Save 960x420 3-panel showcase PNG (Baseline | Golden Hour | High Noon) when requested.
    if (const std::string env_out = read_env_var("DOLLY_WRITE_SHOWCASE_PNG"); !env_out.empty()) {
        std::filesystem::path p(env_out);
        if (p.extension() != ".png")
            p /= "warp_c83_sun_shadows.png";
        constexpr UINT TW = PW * 3;
        std::vector<std::uint8_t> trip(TW * PH * 4, 255u);
        auto blit = [&](const std::vector<std::uint8_t>& src, UINT x_off) {
            for (UINT y = 0; y < PH; ++y) {
                std::memcpy(trip.data() + (static_cast<std::size_t>(y) * TW + x_off) * 4u,
                            src.data() + static_cast<std::size_t>(y) * PW * 4u, PW * 4u);
            }
        };
        blit(px_base, 0);
        blit(px_golden, PW);
        blit(px_noon, PW * 2);
        // Clean 2 px dark hairline separators between the 3 panels.
        for (UINT y = 0; y < PH; ++y) {
            for (UINT sep : {PW - 1, PW, PW * 2 - 1, PW * 2}) {
                const std::size_t i = (static_cast<std::size_t>(y) * TW + sep) * 4u;
                trip[i + 0] = 24; trip[i + 1] = 26; trip[i + 2] = 32; trip[i + 3] = 255;
            }
        }
        require(save_png_rgba(p, trip, TW, PH), "Failed to save C8-3 showcase PNG");
        std::printf("C8-3 WARP showcase PNG written to %s\n", p.string().c_str());
    }

    release_gpu();
}

void run_part_b_hardware_dxr11() {
    using namespace dolly::dxr_sun_wire;
    using namespace dolly::dxr_sun_dx11;

    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        std::puts("Part B [SKIP]: CreateDXGIFactory1 unavailable");
        return;
    }

    ComPtr<IDXGIAdapter1> hw_adapter;
    DXGI_ADAPTER_DESC1 desc{};
    for (UINT i = 0; factory->EnumAdapters1(i, &hw_adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        hw_adapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
            !(desc.VendorId == 0x1414u && desc.DeviceId == 0x8Cu))
            break;
        hw_adapter.Reset();
    }
    if (!hw_adapter) {
        std::puts("Part B [SKIP]: No hardware DXGI adapter present");
        return;
    }

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL lvl = D3D_FEATURE_LEVEL_11_1;
    if (FAILED(D3D11CreateDevice(hw_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &lvl, 1,
                                 D3D11_SDK_VERSION, &dev, nullptr, &ctx))) {
        std::puts("Part B [SKIP]: Hardware D3D11 device creation failed");
        return;
    }

    // Build real >= 4,000-triangle courtyard BLAS/TLAS mesh.
    std::vector<float> positions;
    std::vector<std::uint32_t> indices;
    build_courtyard_mesh(positions, indices);
    const std::uint32_t tri_count = static_cast<std::uint32_t>(indices.size() / 3u);
    require(tri_count >= 4000u, "Proxy courtyard mesh must have >= 4000 triangles");
    require(submit_proxy_geometry(positions.data(), static_cast<std::uint32_t>(positions.size() / 3u),
                                  indices.data(), static_cast<std::uint32_t>(indices.size())),
            "submit_proxy_geometry failed");

    constexpr UINT W = 1920, H = 1080;
    const float eye[3] = {-30.0f, -430.0f, 185.0f};
    const float tgt[3] = {0.0f, 10.0f, 45.0f};
    Mat4 vp{}, ivp{};
    build_perspective_revz(eye, tgt, 46.0f, static_cast<float>(W) / static_cast<float>(H), 8.0f,
                           vp, ivp);

    std::vector<std::uint8_t> base_rgba;
    std::vector<float> base_depth;
    synthesize_courtyard_buffers(W, H, eye, vp, ivp, base_rgba, base_depth);

    D3D11_TEXTURE2D_DESC bb_desc{};
    bb_desc.Width = W;
    bb_desc.Height = H;
    bb_desc.MipLevels = 1;
    bb_desc.ArraySize = 1;
    bb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    bb_desc.SampleDesc.Count = 1;
    bb_desc.Usage = D3D11_USAGE_DEFAULT;
    bb_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA bb_init{base_rgba.data(), W * 4, 0};

    ComPtr<ID3D11Texture2D> bb, staging, dtex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> dsrv;
    require(SUCCEEDED(dev->CreateTexture2D(&bb_desc, &bb_init, &bb)), "HW BB failed");
    require(SUCCEEDED(dev->CreateRenderTargetView(bb.Get(), nullptr, &rtv)), "HW RTV failed");

    D3D11_TEXTURE2D_DESC st_desc = bb_desc;
    st_desc.Usage = D3D11_USAGE_STAGING;
    st_desc.BindFlags = 0;
    st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    require(SUCCEEDED(dev->CreateTexture2D(&st_desc, nullptr, &staging)), "HW staging failed");

    D3D11_TEXTURE2D_DESC d_desc{};
    d_desc.Width = W;
    d_desc.Height = H;
    d_desc.MipLevels = 1;
    d_desc.ArraySize = 1;
    d_desc.Format = DXGI_FORMAT_R32_FLOAT;
    d_desc.SampleDesc.Count = 1;
    d_desc.Usage = D3D11_USAGE_IMMUTABLE;
    d_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA d_init{base_depth.data(), W * 4, 0};
    require(SUCCEEDED(dev->CreateTexture2D(&d_desc, &d_init, &dtex)), "HW depth failed");
    require(SUCCEEDED(dev->CreateShaderResourceView(dtex.Get(), nullptr, &dsrv)),
            "HW depth SRV failed");

    // 1. Accuracy probe using crisp debug-mask pass (R = vis_sun).
    Config cfg = preset_config(kPresetGolden, true);
    cfg.azimuth_deg = 12.0f;
    cfg.elevation_deg = 22.0f;
    cfg.flags = kFlagEnabled | kFlagPreferDxr11 | kFlagDebugMask;  // crisp 1-spp raw RayQuery mask

    require(render_explicit(dev.Get(), ctx.Get(), rtv.Get(), dsrv.Get(), W, H, ivp.m, eye, true,
                            cfg, 0, vp.m),
            "HW probe render_explicit failed");
    const BackendStatus probe = backend_status();
    if (!probe.dxr_supported || probe.backend != BackendKind::Dxr11) {
        std::printf("Part B [SKIP]: Adapter '%s' dxr_supported=%d backend=%u err='%s'\n",
                    probe.adapter_name[0] ? probe.adapter_name : "unknown",
                    probe.dxr_supported ? 1 : 0, static_cast<unsigned>(probe.backend),
                    probe.last_error);
        clear_proxy_geometry();
        release_gpu();
        return;
    }

    // Read back exact RayQuery visibility mask at shadow & sunlit plaza probes.
    ctx->CopyResource(staging.Get(), bb.Get());
    D3D11_MAPPED_SUBRESOURCE map{};
    require(SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)), "HW mask map failed");
    const float pt_shadow[3] = {-40.0f, 15.0f, 0.0f};
    const float pt_lit[3] = {20.0f, -170.0f, 0.0f};
    UINT sx = 0, sy = 0, lx = 0, ly = 0;
    require(project_world_to_pixel(vp, W, H, pt_shadow, sx, sy) &&
                project_world_to_pixel(vp, W, H, pt_lit, lx, ly),
            "HW probe pixel projection failed");
    const auto* row_s = static_cast<const std::uint8_t*>(map.pData) + sy * map.RowPitch;
    const auto* row_l = static_cast<const std::uint8_t*>(map.pData) + ly * map.RowPitch;
    const float vis_shadow = static_cast<float>(row_s[sx * 4]) / 255.0f;
    const float vis_lit = static_cast<float>(row_l[lx * 4]) / 255.0f;
    ctx->Unmap(staging.Get(), 0);

    std::printf("Part B [RTX DXR 1.1] Adapter: %s | Triangles: %u | Mask accuracy: shadow=%.3f (<0.10), lit=%.3f (>0.90)\n",
                probe.adapter_name, probe.triangle_count, vis_shadow, vis_lit);
    require(vis_shadow < 0.10f, "DXR 1.1 RayQuery shadow pixel vis_sun >= 0.10!");
    require(vis_lit > 0.90f, "DXR 1.1 RayQuery sunlit pixel vis_sun <= 0.90!");

    // 2. 25-frame 1920x1080 Phase 0 performance benchmark (soft penumbra 2 sun + 1 AO rays/px).
    cfg.flags = kFlagEnabled | kFlagPreferDxr11 | kFlagSoftPenumbra | kFlagAffectHeroes;
    // Warm up 3 frames to populate 2-frame timestamp ring.
    for (std::uint32_t f = 1; f <= 3; ++f) {
        require(render_explicit(dev.Get(), ctx.Get(), rtv.Get(), dsrv.Get(), W, H, ivp.m, eye, true,
                                cfg, f, vp.m),
                "HW warmup render failed");
    }

    std::vector<double> samples_ms;
    samples_ms.reserve(25);
    for (std::uint32_t f = 4; f < 29; ++f) {
        require(render_explicit(dev.Get(), ctx.Get(), rtv.Get(), dsrv.Get(), W, H, ivp.m, eye, true,
                                cfg, f, vp.m),
                "HW benchmark render failed");
        samples_ms.push_back(backend_status().last_ms);
    }

    std::sort(samples_ms.begin(), samples_ms.end());
    double sum = 0.0;
    for (double v : samples_ms)
        sum += v;
    const double avg_ms = sum / static_cast<double>(samples_ms.size());
    const double p95_ms = samples_ms[static_cast<std::size_t>(samples_ms.size() * 95 / 100)];
    std::printf("Part B [RTX DXR 1.1 Phase 0 @ 1920x1080, 25 frames]: avg=%.3f ms, p95=%.3f ms (gate <= 2.500 ms) -> %s\n",
                avg_ms, p95_ms, (avg_ms <= 2.5 && p95_ms <= 2.5) ? "PASS" : "ABOVE_GATE");

    clear_proxy_geometry();
    release_gpu();
}

}  // namespace

int main() try {
    run_part_a_warp();
    run_part_b_hardware_dxr11();
    std::puts("dxr_sun_warp_tests: PASSED");
    return 0;
} catch (const std::exception& ex) {
    std::fprintf(stderr, "dxr_sun_warp_tests FAILED: %s\n", ex.what());
    dolly::dxr_sun_dx11::clear_proxy_geometry();
    dolly::dxr_sun_dx11::release_gpu();
    return 1;
}
