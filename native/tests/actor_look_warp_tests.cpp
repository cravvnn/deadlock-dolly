// DX11 WARP CTest for C8-2 Per-Instance Native Actor Look & In-Game Shader Editor (DLYMAT01).
//
// Proves:
//   a) DLYMAT01 wire decode() validation & rejection of bad magic/abi/seqlock/NaN/ranges/counts.
//   b) Bit-for-bit untouched background (slot 0) and non-targeted hero slots.
//   c) Distinct pixel outputs for Cel NPR + Ink Outline, Metallic Chrome, Neon Hologram,
//      Matte Clay, Gold Statue, Unlit, and Per-Hero Grade (exposure + saturation).
//   d) release_gpu() + re-render recovery produces identical output.
//   e) Renders a 960x360 6-sphere hero showcase PNG (Default | Cel NPR | Chrome | Hologram |
//      Gold | Clay) when DOLLY_WRITE_SHOWCASE_PNG is set.

#include "dolly_actor_look_dx11.hpp"
#include "dolly_actor_look_wire.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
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

std::uint8_t to_u8(float v) noexcept {
    const float c = (std::clamp)(v, 0.0f, 1.0f);
    return static_cast<std::uint8_t>(std::lround(c * 255.0f));
}

// Self-contained RFC 1950/1951 RGBA PNG writer (no WIC/COM dependency).
void write_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

std::uint32_t crc32_calc(const std::uint8_t* data, std::size_t len) noexcept {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xEDB88320u : 0u);
    }
    return crc ^ 0xFFFFFFFFu;
}

void append_png_chunk(std::vector<std::uint8_t>& out, const char type[4],
                      const std::uint8_t* data, std::size_t len) {
    write_be32(out, static_cast<std::uint32_t>(len));
    const std::size_t crc_start = out.size();
    for (int i = 0; i < 4; ++i)
        out.push_back(static_cast<std::uint8_t>(type[i]));
    out.insert(out.end(), data, data + len);
    const std::uint32_t crc = crc32_calc(out.data() + crc_start, 4 + len);
    write_be32(out, crc);
}

bool write_rgba_png(const std::string& path, std::uint32_t w, std::uint32_t h,
                    const std::uint8_t* rgba) {
    const std::size_t stride = static_cast<std::size_t>(w) * 4;
    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<std::size_t>(h) * (stride + 1));
    std::uint32_t s1 = 1, s2 = 0;
    for (std::uint32_t y = 0; y < h; ++y) {
        raw.push_back(0u); // Filter type 0 (None)
        s1 = (s1 + 0u) % 65521u;
        s2 = (s2 + s1) % 65521u;
        const std::uint8_t* row = rgba + static_cast<std::size_t>(y) * stride;
        raw.insert(raw.end(), row, row + stride);
        for (std::size_t i = 0; i < stride; ++i) {
            s1 = (s1 + row[i]) % 65521u;
            s2 = (s2 + s1) % 65521u;
        }
    }

    // Wrap raw scanlines in uncompressed zlib stored deflate blocks.
    std::vector<std::uint8_t> zlib;
    zlib.reserve(raw.size() + (raw.size() / 65535 + 2) * 5 + 6);
    zlib.push_back(0x78u); // CMF: deflate, 32K window
    zlib.push_back(0x01u); // FLG: no dict, check bits valid (0x7801 % 31 == 0)
    std::size_t off = 0;
    while (off < raw.size()) {
        const std::size_t remain = raw.size() - off;
        const std::uint16_t chunk =
            static_cast<std::uint16_t>((std::min)(remain, static_cast<std::size_t>(65535u)));
        const bool last = (off + chunk == raw.size());
        zlib.push_back(last ? 0x01u : 0x00u);
        zlib.push_back(static_cast<std::uint8_t>(chunk & 0xFFu));
        zlib.push_back(static_cast<std::uint8_t>((chunk >> 8) & 0xFFu));
        const std::uint16_t nchunk = static_cast<std::uint16_t>(~chunk);
        zlib.push_back(static_cast<std::uint8_t>(nchunk & 0xFFu));
        zlib.push_back(static_cast<std::uint8_t>((nchunk >> 8) & 0xFFu));
        zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(off),
                    raw.begin() + static_cast<std::ptrdiff_t>(off + chunk));
        off += chunk;
    }
    write_be32(zlib, (s2 << 16) | s1);

    std::vector<std::uint8_t> png;
    static constexpr std::uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<std::uint8_t> ihdr;
    write_be32(ihdr, w);
    write_be32(ihdr, h);
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(6u); // RGBA
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    append_png_chunk(png, "IHDR", ihdr.data(), ihdr.size());
    append_png_chunk(png, "IDAT", zlib.data(), zlib.size());
    append_png_chunk(png, "IEND", nullptr, 0);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return out.good();
}

// Crisp 5x7 pixel bitmap font for showcase labels drawn strictly on world pixels.
void draw_label_5x7(std::vector<std::uint8_t>& rgba, UINT w, UINT h, int cx, int y0,
                    const char* text, std::uint8_t r, std::uint8_t g, std::uint8_t b,
                    int scale = 2) {
    struct Glyph {
        char ch;
        std::uint8_t rows[7];
    };
    static constexpr Glyph kFont[] = {
        {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
        {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
        {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
        {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
        {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
        {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
        {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
        {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
        {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
        {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
        {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
        {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
        {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
        {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    };
    const int len = static_cast<int>(std::strlen(text));
    const int total_w = (len * 6 - 1) * scale;
    const int x0 = cx - total_w / 2;
    for (int i = 0; i < len; ++i) {
        const std::uint8_t* rows = nullptr;
        for (const auto& gl : kFont) {
            if (gl.ch == text[i]) {
                rows = gl.rows;
                break;
            }
        }
        if (!rows)
            continue;
        for (int gy = 0; gy < 7; ++gy) {
            for (int gx = 0; gx < 5; ++gx) {
                if (((rows[gy] >> (4 - gx)) & 1u) == 0u)
                    continue;
                for (int sy = 0; sy < scale; ++sy) {
                    for (int sx = 0; sx < scale; ++sx) {
                        const int px = x0 + (i * 6 + gx) * scale + sx;
                        const int py = y0 + gy * scale + sy;
                        if (px < 0 || py < 0 || px >= static_cast<int>(w) || py >= static_cast<int>(h))
                            continue;
                        const std::size_t idx = (static_cast<std::size_t>(py) * w + px) * 4;
                        rgba[idx + 0] = r;
                        rgba[idx + 1] = g;
                        rgba[idx + 2] = b;
                        rgba[idx + 3] = 255;
                    }
                }
            }
        }
    }
}

struct SphereDef {
    float cx;
    float cy;
    float radius;
    std::uint8_t slot;
};

struct SceneBuffers {
    UINT w = 0;
    UINT h = 0;
    std::vector<std::uint8_t> init_rgba;
    std::vector<std::uint8_t> matte;
    std::vector<float> depth;
    float inv_vp[16]{};
    float cam_pos[3]{};
};

// Builds a depth-buffered 3D orthographic scene of hero-textured spheres so
// WorldFromDepth + NormalFromDepth reconstruct true 3D surface normals.
SceneBuffers build_sphere_scene(UINT w, UINT h, const SphereDef* spheres, std::size_t count,
                                bool with_showcase_bg) {
    SceneBuffers s{};
    s.w = w;
    s.h = h;
    s.init_rgba.assign(static_cast<std::size_t>(w) * h * 4, 0);
    s.matte.assign(static_cast<std::size_t>(w) * h, 0);
    s.depth.assign(static_cast<std::size_t>(w) * h, 0.05f);

    const float half_w = static_cast<float>(w) * 0.5f;
    const float half_h = static_cast<float>(h) * 0.5f;
    // Reverse-Z orthographic: d = (z + 216.6667) / 333.3333 => z = d * 333.3333 - 216.6667.
    constexpr float kZScale = 333.33333f;
    constexpr float kZBias = -216.66667f;
    const float ivp[16] = {
        half_w, 0.0f,   0.0f,    0.0f,
        0.0f,   half_h, 0.0f,    0.0f,
        0.0f,   0.0f,   kZScale, kZBias,
        0.0f,   0.0f,   0.0f,    1.0f,
    };
    std::memcpy(s.inv_vp, ivp, sizeof(ivp));
    s.cam_pos[0] = 0.0f;
    s.cam_pos[1] = 0.0f;
    s.cam_pos[2] = 1600.0f;

    // 1. Moody Deadlock-style dark studio vignette + subtle floor reflection gradient.
    for (UINT y = 0; y < h; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(h);
        for (UINT x = 0; x < w; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(w);
            float br = 0.055f, bg = 0.062f, bb = 0.088f;
            if (with_showcase_bg) {
                const float dx = (u - 0.5f) * 1.4f;
                const float dy = (v - 0.44f) * 1.5f;
                const float vig = (std::max)(0.0f, 1.0f - (dx * dx + dy * dy) * 0.65f);
                br = 0.042f + 0.048f * vig;
                bg = 0.048f + 0.052f * vig;
                bb = 0.072f + 0.068f * vig;
                // Subtle warm floor horizon below spheres.
                if (v > 0.72f) {
                    const float floor_t = (v - 0.72f) / 0.28f;
                    const float grid = ((x % 32) == 0 || (y % 24) == 0) ? 0.022f : 0.0f;
                    br += 0.028f * (1.0f - floor_t) + grid;
                    bg += 0.022f * (1.0f - floor_t) + grid;
                    bb += 0.030f * (1.0f - floor_t) + grid * 1.2f;
                }
                // Subtle vertical panel dividers between the 6 showcases.
                if (x > 0 && (x % 160) == 0 && y > 24 && y < h - 24) {
                    br += 0.06f;
                    bg += 0.06f;
                    bb += 0.08f;
                }
            }
            const std::size_t idx = (static_cast<std::size_t>(y) * w + x) * 4;
            s.init_rgba[idx + 0] = to_u8(br);
            s.init_rgba[idx + 1] = to_u8(bg);
            s.init_rgba[idx + 2] = to_u8(bb);
            s.init_rgba[idx + 3] = 255;
        }
    }

    // 2. Render identical Deadlock-hero-like shaded 3D spheres into backbuffer + matte + depth.
    // Key light upper-left-front, cool rim/fill right-back.
    const float kx = -0.52f, ky = 0.62f, kz = 0.587f;
    const float fx = 0.70f, fy = -0.25f, fz = 0.669f;

    for (std::size_t si = 0; si < count; ++si) {
        const auto& sp = spheres[si];
        const int x_min = (std::max)(0, static_cast<int>(std::floor(sp.cx - sp.radius - 1.0f)));
        const int x_max = (std::min)(static_cast<int>(w) - 1,
                                     static_cast<int>(std::ceil(sp.cx + sp.radius + 1.0f)));
        const int y_min = (std::max)(0, static_cast<int>(std::floor(sp.cy - sp.radius - 1.0f)));
        const int y_max = (std::min)(static_cast<int>(h) - 1,
                                     static_cast<int>(std::ceil(sp.cy + sp.radius + 1.0f)));
        for (int py = y_min; py <= y_max; ++py) {
            for (int px = x_min; px <= x_max; ++px) {
                const float dx = (static_cast<float>(px) + 0.5f) - sp.cx;
                const float dy = sp.cy - (static_cast<float>(py) + 0.5f); // +Y up
                const float r2 = dx * dx + dy * dy;
                const float R2 = sp.radius * sp.radius;
                if (r2 >= R2)
                    continue;
                float dz = std::sqrt((std::max)(R2 - r2, 0.0f));
                // Add a clean sculpted visor/collar relief step on the lower third so
                // internal crease outlines and reflections catch authentic 3D geometry.
                const float ny_base = dy / sp.radius;
                const float nx_base = dx / sp.radius;
                float relief = 0.0f;
                if (ny_base > -0.18f && ny_base < 0.14f && std::abs(nx_base) < 0.72f)
                    relief = 5.5f * std::cos((ny_base + 0.02f) / 0.16f * 1.5707963f);
                dz += relief;

                const float inv_len = 1.0f / std::sqrt(dx * dx + dy * dy + dz * dz);
                const float nx = dx * inv_len;
                const float ny = dy * inv_len;
                const float nz = dz * inv_len;

                // Styled hero jacket albedo (crimson coat + slate armor band + brass trim).
                float ar = 0.68f, ag = 0.24f, ab = 0.22f;
                if (ny < -0.18f) {
                    ar = 0.22f;
                    ag = 0.27f;
                    ab = 0.38f;
                } else if (ny < 0.14f && std::abs(nx) < 0.72f) {
                    ar = 0.80f;
                    ag = 0.66f;
                    ab = 0.34f;
                }

                const float ndotl = (std::max)(0.0f, nx * kx + ny * ky + nz * kz);
                const float fill = (std::max)(0.0f, nx * fx + ny * fy + nz * fz);
                const float hx = kx, hy = ky, hz = kz + 1.0f;
                const float hlen = std::sqrt(hx * hx + hy * hy + hz * hz);
                const float ndoth = (std::max)(0.0f, (nx * hx + ny * hy + nz * hz) / hlen);
                const float spec = std::pow(ndoth, 28.0f) * 0.28f;

                const float lr = ar * (0.14f + 0.92f * ndotl + 0.22f * fill) + spec;
                const float lg = ag * (0.14f + 0.88f * ndotl + 0.26f * fill) + spec;
                const float lb = ab * (0.16f + 0.82f * ndotl + 0.34f * fill) + spec;

                const std::size_t pidx = static_cast<std::size_t>(py) * w + px;
                s.init_rgba[pidx * 4 + 0] = to_u8(std::pow((std::clamp)(lr, 0.0f, 1.0f), 1.0f / 2.2f));
                s.init_rgba[pidx * 4 + 1] = to_u8(std::pow((std::clamp)(lg, 0.0f, 1.0f), 1.0f / 2.2f));
                s.init_rgba[pidx * 4 + 2] = to_u8(std::pow((std::clamp)(lb, 0.0f, 1.0f), 1.0f / 2.2f));
                s.init_rgba[pidx * 4 + 3] = 255;
                s.matte[pidx] = sp.slot;
                s.depth[pidx] = (dz - kZBias) / kZScale;
            }
        }
    }

    if (with_showcase_bg && w == 960 && h == 360) {
        static constexpr const char* kLabels[6] = {
            "DEFAULT", "CEL NPR", "CHROME", "HOLOGRAM", "GOLD", "CLAY"
        };
        for (int i = 0; i < 6; ++i)
            draw_label_5x7(s.init_rgba, w, h, 80 + i * 160, 292, kLabels[i], 214, 222, 236, 2);
    }
    return s;
}

struct WarpTarget {
    ID3D11Texture2D* bb = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
    ID3D11Texture2D* staging = nullptr;
    ID3D11Texture2D* matte_tex = nullptr;
    ID3D11ShaderResourceView* matte_srv = nullptr;
    ID3D11Texture2D* depth_tex = nullptr;
    ID3D11ShaderResourceView* depth_srv = nullptr;
    UINT w = 0;
    UINT h = 0;

    void create(ID3D11Device* dev, const SceneBuffers& s) {
        w = s.w;
        h = s.h;

        D3D11_TEXTURE2D_DESC bb_desc{};
        bb_desc.Width = w;
        bb_desc.Height = h;
        bb_desc.MipLevels = 1;
        bb_desc.ArraySize = 1;
        bb_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        bb_desc.SampleDesc.Count = 1;
        bb_desc.Usage = D3D11_USAGE_DEFAULT;
        bb_desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        require(SUCCEEDED(dev->CreateTexture2D(&bb_desc, nullptr, &bb)), "Create BB failed");
        require(SUCCEEDED(dev->CreateRenderTargetView(bb, nullptr, &rtv)), "Create RTV failed");

        D3D11_TEXTURE2D_DESC st_desc = bb_desc;
        st_desc.Usage = D3D11_USAGE_STAGING;
        st_desc.BindFlags = 0;
        st_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        require(SUCCEEDED(dev->CreateTexture2D(&st_desc, nullptr, &staging)),
                "Create staging failed");

        D3D11_TEXTURE2D_DESC m_desc{};
        m_desc.Width = w;
        m_desc.Height = h;
        m_desc.MipLevels = 1;
        m_desc.ArraySize = 1;
        m_desc.Format = DXGI_FORMAT_R8_UINT;
        m_desc.SampleDesc.Count = 1;
        m_desc.Usage = D3D11_USAGE_IMMUTABLE;
        m_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA m_init{s.matte.data(), w, 0};
        require(SUCCEEDED(dev->CreateTexture2D(&m_desc, &m_init, &matte_tex)),
                "Create matte tex failed");
        require(SUCCEEDED(dev->CreateShaderResourceView(matte_tex, nullptr, &matte_srv)),
                "Create matte SRV failed");

        D3D11_TEXTURE2D_DESC d_desc = m_desc;
        d_desc.Format = DXGI_FORMAT_R32_FLOAT;
        D3D11_SUBRESOURCE_DATA d_init{s.depth.data(), w * 4, 0};
        require(SUCCEEDED(dev->CreateTexture2D(&d_desc, &d_init, &depth_tex)),
                "Create depth tex failed");
        require(SUCCEEDED(dev->CreateShaderResourceView(depth_tex, nullptr, &depth_srv)),
                "Create depth SRV failed");
    }

    void reset_backbuffer(ID3D11DeviceContext* ctx, const SceneBuffers& s) {
        ctx->UpdateSubresource(bb, 0, nullptr, s.init_rgba.data(), w * 4, 0);
    }

    std::vector<std::uint8_t> readback(ID3D11DeviceContext* ctx) {
        ctx->CopyResource(staging, bb);
        D3D11_MAPPED_SUBRESOURCE map{};
        require(SUCCEEDED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)), "Map staging failed");
        std::vector<std::uint8_t> out(static_cast<std::size_t>(w) * h * 4);
        for (UINT y = 0; y < h; ++y) {
            const auto* src = static_cast<const std::uint8_t*>(map.pData) + y * map.RowPitch;
            std::memcpy(out.data() + static_cast<std::size_t>(y) * w * 4, src, w * 4);
        }
        ctx->Unmap(staging, 0);
        return out;
    }

    void destroy() {
        release(depth_srv);
        release(depth_tex);
        release(matte_srv);
        release(matte_tex);
        release(staging);
        release(rtv);
        release(bb);
    }
};

struct RegionStats {
    double mean_r = 0.0;
    double mean_g = 0.0;
    double mean_b = 0.0;
    double mean_luma = 0.0;
    double max_luma = 0.0;
    double min_luma = 255.0;
    std::size_t count = 0;
};

RegionStats stats_for_slot(const std::vector<std::uint8_t>& rgba, const std::vector<std::uint8_t>& matte,
                           std::uint8_t slot) {
    RegionStats st{};
    for (std::size_t i = 0; i < matte.size(); ++i) {
        if (matte[i] != slot)
            continue;
        const double r = rgba[i * 4 + 0];
        const double g = rgba[i * 4 + 1];
        const double b = rgba[i * 4 + 2];
        const double l = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        st.mean_r += r;
        st.mean_g += g;
        st.mean_b += b;
        st.mean_luma += l;
        if (l > st.max_luma) st.max_luma = l;
        if (l < st.min_luma) st.min_luma = l;
        ++st.count;
    }
    if (st.count > 0) {
        st.mean_r /= static_cast<double>(st.count);
        st.mean_g /= static_cast<double>(st.count);
        st.mean_b /= static_cast<double>(st.count);
        st.mean_luma /= static_cast<double>(st.count);
    }
    return st;
}

double mean_abs_diff_for_slot(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b,
                              const std::vector<std::uint8_t>& matte, std::uint8_t slot) {
    double sum = 0.0;
    std::size_t n = 0;
    for (std::size_t i = 0; i < matte.size(); ++i) {
        if (matte[i] != slot)
            continue;
        sum += std::abs(static_cast<int>(a[i * 4 + 0]) - static_cast<int>(b[i * 4 + 0]));
        sum += std::abs(static_cast<int>(a[i * 4 + 1]) - static_cast<int>(b[i * 4 + 1]));
        sum += std::abs(static_cast<int>(a[i * 4 + 2]) - static_cast<int>(b[i * 4 + 2]));
        n += 3;
    }
    return n ? (sum / static_cast<double>(n)) : 0.0;
}

void require_slot_bit_exact(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b,
                            const std::vector<std::uint8_t>& matte, std::uint8_t slot,
                            const char* msg) {
    for (std::size_t i = 0; i < matte.size(); ++i) {
        if (matte[i] != slot)
            continue;
        if (std::memcmp(&a[i * 4], &b[i * 4], 4) != 0)
            throw std::runtime_error(msg);
    }
}

void test_wire_decode_and_presets() {
    namespace aw = dolly::actor_look_wire;

    aw::Config cfg{};
    cfg.count = aw::kPresetCount;
    for (std::uint32_t p = 0; p < aw::kPresetCount; ++p) {
        const std::uint32_t uid = (p == 0) ? 0u : ((p == 7) ? (aw::kUidReplayBit | 5u) : (100u + p));
        cfg.rows[p] = aw::preset_row(p, uid);
    }
    require(cfg.enabled_count() == aw::kPresetCount - 1u, "Presets 1..7 should be enabled");

    const aw::WireBlock blk = aw::encode(cfg, 42);
    aw::Config back{};
    require(aw::decode(blk, back), "Valid DLYMAT01 block failed decode");
    require(back.sequence == 42u && back.count == aw::kPresetCount, "Decoded header mismatch");
    require(back.find(aw::kUidReplayBit | 5u) != nullptr, "Replay UID row missing after decode");
    require(back.find(0u) != nullptr, "All-Heroes UID 0 row missing after decode");

    // Bad magic
    {
        aw::WireBlock bad = blk;
        bad.header.magic[0] = 'X';
        require(!aw::decode(bad, back), "Bad magic must be rejected");
    }
    // Bad ABI
    {
        aw::WireBlock bad = blk;
        bad.header.abi = 99;
        require(!aw::decode(bad, back), "Bad ABI must be rejected");
    }
    // Odd seqlock sequence
    {
        aw::WireBlock bad = blk;
        bad.header.sequence = 43;
        require(!aw::decode(bad, back), "Odd seqlock must be rejected");
    }
    // Out-of-range count
    {
        aw::WireBlock bad = blk;
        bad.header.count = static_cast<std::uint32_t>(aw::kMaxSlots + 1);
        require(!aw::decode(bad, back), "Out-of-range count must be rejected");
    }
    // Unknown header flags / reserved
    {
        aw::WireBlock bad = blk;
        bad.header.flags = 0x80u;
        require(!aw::decode(bad, back), "Unknown header flags must be rejected");
        bad = blk;
        bad.header.reserved[1] = 1u;
        require(!aw::decode(bad, back), "Non-zero header reserved must be rejected");
    }
    // NaN & Inf floats
    {
        aw::WireBlock bad = blk;
        bad.rows[1].metallic = std::numeric_limits<float>::quiet_NaN();
        require(!aw::decode(bad, back), "NaN metallic must be rejected");
        bad = blk;
        bad.rows[1].exposure = std::numeric_limits<float>::infinity();
        require(!aw::decode(bad, back), "Inf exposure must be rejected");
    }
    // Out-of-range float & invalid toon_bands & duplicate UID
    {
        aw::WireBlock bad = blk;
        bad.rows[2].contrast = 0.1f;
        require(!aw::decode(bad, back), "Out-of-range contrast must be rejected");
        bad = blk;
        bad.rows[1].toon_bands = 1u;
        require(!aw::decode(bad, back), "toon_bands=1 must be rejected");
        bad = blk;
        bad.rows[2].uid = bad.rows[1].uid;
        require(!aw::decode(bad, back), "Duplicate UID must be rejected");
    }

    // State update / muted / clear checks
    dolly::actor_look_dx11::update_config(back);
    require(dolly::actor_look_dx11::wants_render(), "Active config must want render");
    require(dolly::actor_look_dx11::active_count() == aw::kPresetCount - 1u,
            "active_count mismatch");
    back.flags = aw::kHeaderFlagMuted;
    dolly::actor_look_dx11::update_config(back);
    require(!dolly::actor_look_dx11::wants_render(), "Muted config must not want render");
    dolly::actor_look_dx11::clear();
    require(dolly::actor_look_dx11::active_count() == 0u, "clear() must zero active_count");
}

void test_isolation_and_look_modes(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    namespace aw = dolly::actor_look_wire;
    namespace al = dolly::actor_look_dx11;

    constexpr UINT W = 256, H = 128;
    const SphereDef spheres[2] = {
        {64.0f, 64.0f, 44.0f, 1u},
        {192.0f, 64.0f, 44.0f, 2u},
    };
    const SceneBuffers scene = build_sphere_scene(W, H, spheres, 2, false);
    WarpTarget rt{};
    rt.create(dev, scene);

    auto run_slots = [&](const std::vector<al::ResolvedSlot>& slots, float t = 0.25f) {
        rt.reset_backbuffer(ctx, scene);
        require(al::render_explicit(dev, ctx, rt.rtv, rt.matte_srv, rt.depth_srv, W, H,
                                    scene.inv_vp, scene.cam_pos, slots.data(),
                                    static_cast<std::uint32_t>(slots.size()), t),
                "render_explicit failed");
        return rt.readback(ctx);
    };

    const RegionStats base1 = stats_for_slot(scene.init_rgba, scene.matte, 1u);

    // 1. Specific-slot targeting (slot 1 = Cel NPR + Ink Outline):
    //    slot 0 (world) and slot 2 (other hero) must be 100% bit-for-bit untouched.
    const auto out_cel = run_slots({al::ResolvedSlot{1u, aw::preset_row(aw::kPresetCelNpr, 10)}});
    require_slot_bit_exact(scene.init_rgba, out_cel, scene.matte, 0u,
                           "World pixels modified by Cel NPR!");
    require_slot_bit_exact(scene.init_rgba, out_cel, scene.matte, 2u,
                           "Untargeted hero slot 2 modified by specific slot 1 override!");
    require(mean_abs_diff_for_slot(scene.init_rgba, out_cel, scene.matte, 1u) > 8.0,
            "Cel NPR did not noticeably alter targeted hero slot 1");
    // Check silhouette ink darkening near right border of sphere 1 (cx + radius - 1 = 107, y = 64).
    const std::size_t edge_px = static_cast<std::size_t>(64) * W + 107;
    require(scene.matte[edge_px] == 1u, "Expected silhouette pixel inside slot 1");
    const double edge_luma = 0.2126 * out_cel[edge_px * 4 + 0] +
                             0.7152 * out_cel[edge_px * 4 + 1] +
                             0.0722 * out_cel[edge_px * 4 + 2];
    require(edge_luma < 45.0, "Cel NPR ink outline did not darken silhouette boundary pixel");

    // 2. All-Heroes fallback (slot 0 = Gold Statue) + specific override (slot 1 = Hologram):
    //    slot 1 must get Hologram (cyan), slot 2 must get Gold Statue, world untouched bit-for-bit.
    const auto out_combo = run_slots({
        al::ResolvedSlot{0u, aw::preset_row(aw::kPresetGoldStatue, 0)},
        al::ResolvedSlot{1u, aw::preset_row(aw::kPresetHologram, 10)},
    });
    require_slot_bit_exact(scene.init_rgba, out_combo, scene.matte, 0u,
                           "World pixels modified by All-Heroes + Specific combo!");
    const RegionStats st_holo = stats_for_slot(out_combo, scene.matte, 1u);
    const RegionStats st_gold = stats_for_slot(out_combo, scene.matte, 2u);
    require(st_holo.mean_b > st_holo.mean_r + 40.0,
            "Specific slot 1 Hologram did not override All-Heroes Gold Statue");
    require(st_gold.mean_r > st_gold.mean_g && st_gold.mean_g > st_gold.mean_b + 30.0,
            "All-Heroes Gold Statue fallback did not tint slot 2 golden");

    // Verify Hologram scanlines produce measurable row-to-row modulation across sphere center.
    double scan_delta = 0.0;
    for (UINT y = 46; y <= 80; ++y) {
        const std::size_t p0 = (static_cast<std::size_t>(y) * W + 64) * 4;
        const std::size_t p1 = (static_cast<std::size_t>(y + 1) * W + 64) * 4;
        scan_delta += std::abs(static_cast<int>(out_combo[p0 + 2]) -
                               static_cast<int>(out_combo[p1 + 2]));
    }
    require(scan_delta > 80.0, "Hologram scanlines did not modulate adjacent rows");

    // 3. Metallic Chrome: strong desaturated reflective contrast & high specular peak.
    const auto out_chrome = run_slots({al::ResolvedSlot{1u, aw::preset_row(aw::kPresetChrome, 10)}});
    require_slot_bit_exact(scene.init_rgba, out_chrome, scene.matte, 0u,
                           "World pixels modified by Chrome!");
    const RegionStats st_chrome = stats_for_slot(out_chrome, scene.matte, 1u);
    require(st_chrome.max_luma > 180.0 && (st_chrome.max_luma - st_chrome.min_luma) > 100.0,
            "Metallic Chrome lacks reflective specular contrast");
    require(std::abs(st_chrome.mean_r - st_chrome.mean_g) < 25.0,
            "Metallic Chrome should read near-achromatic silver");

    // 4. Matte Clay: warm soft chalky tone distinct from baseline and chrome.
    const auto out_clay = run_slots({al::ResolvedSlot{1u, aw::preset_row(aw::kPresetMatteClay, 10)}});
    const RegionStats st_clay = stats_for_slot(out_clay, scene.matte, 1u);
    require(st_clay.mean_r >= st_clay.mean_g && st_clay.mean_g >= st_clay.mean_b,
            "Matte Clay should have warm neutral balance");
    require(mean_abs_diff_for_slot(out_clay, out_chrome, scene.matte, 1u) > 20.0,
            "Matte Clay output must be distinct from Chrome");

    // 5. Unlit: flattens shading ratio between lit upper sphere and shadowed lower sphere.
    aw::Row unlit_row = aw::default_row(10);
    unlit_row.flags = aw::kFlagEnabled | aw::kFlagUnlit;
    unlit_row.tint_rgb[0] = 0.85f;
    unlit_row.tint_rgb[1] = 0.45f;
    unlit_row.tint_rgb[2] = 0.25f;
    unlit_row.tint_strength = 0.65f;
    const auto out_unlit = run_slots({al::ResolvedSlot{1u, unlit_row}});
    const std::size_t top_px = (static_cast<std::size_t>(42) * W + 52) * 4;
    const std::size_t bot_px = (static_cast<std::size_t>(92) * W + 82) * 4;
    const double base_diff = std::abs(static_cast<double>(scene.init_rgba[top_px]) -
                                      static_cast<double>(scene.init_rgba[bot_px]));
    const double unlit_diff = std::abs(static_cast<double>(out_unlit[top_px]) -
                                       static_cast<double>(out_unlit[bot_px]));
    require(unlit_diff < base_diff * 0.5, "Unlit mode did not flatten shading contrast");

    // 6. Per-Hero Grade: exposure boost + zero saturation -> brighter neutral grayscale.
    aw::Row grade_row = aw::default_row(10);
    grade_row.flags = aw::kFlagEnabled;
    grade_row.exposure = 1.1f;
    grade_row.saturation = 0.0f;
    grade_row.contrast = 1.0f;
    const auto out_grade = run_slots({al::ResolvedSlot{1u, grade_row}});
    const RegionStats st_grade = stats_for_slot(out_grade, scene.matte, 1u);
    require(st_grade.mean_luma > base1.mean_luma + 25.0,
            "Per-hero exposure grade did not brighten hero");
    require(std::abs(st_grade.mean_r - st_grade.mean_g) < 1.5 &&
                std::abs(st_grade.mean_g - st_grade.mean_b) < 1.5,
            "Per-hero saturation=0 grade did not desaturate to neutral gray");

    // 7. release_gpu() + re-render recovery must produce bit-for-bit identical result.
    al::release_gpu();
    const auto out_cel_after_release =
        run_slots({al::ResolvedSlot{1u, aw::preset_row(aw::kPresetCelNpr, 10)}});
    require(out_cel_after_release == out_cel,
            "Re-render after release_gpu() diverged from initial render!");

    rt.destroy();
}

std::string get_env_str(const char* name) {
    char* raw = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&raw, &len, name) != 0 || !raw)
        return {};
    std::string out(raw);
    std::free(raw);
    return out;
}

void test_showcase_six_spheres(ID3D11Device* dev, ID3D11DeviceContext* ctx) {
    namespace aw = dolly::actor_look_wire;
    namespace al = dolly::actor_look_dx11;

    constexpr UINT W = 960, H = 360;
    const SphereDef spheres[6] = {
        { 80.0f, 162.0f, 62.0f, 1u}, // Default (untargeted)
        {240.0f, 162.0f, 62.0f, 2u}, // Cel NPR
        {400.0f, 162.0f, 62.0f, 3u}, // Chrome
        {560.0f, 162.0f, 62.0f, 4u}, // Hologram
        {720.0f, 162.0f, 62.0f, 5u}, // Gold Statue
        {880.0f, 162.0f, 62.0f, 6u}, // Matte Clay
    };
    const SceneBuffers scene = build_sphere_scene(W, H, spheres, 6, true);
    WarpTarget rt{};
    rt.create(dev, scene);
    rt.reset_backbuffer(ctx, scene);

    const std::array<al::ResolvedSlot, 5> slots = {{
        al::ResolvedSlot{2u, aw::preset_row(aw::kPresetCelNpr, 2)},
        al::ResolvedSlot{3u, aw::preset_row(aw::kPresetChrome, 3)},
        al::ResolvedSlot{4u, aw::preset_row(aw::kPresetHologram, 4)},
        al::ResolvedSlot{5u, aw::preset_row(aw::kPresetGoldStatue, 5)},
        al::ResolvedSlot{6u, aw::preset_row(aw::kPresetMatteClay, 6)},
    }};

    require(al::render_explicit(dev, ctx, rt.rtv, rt.matte_srv, rt.depth_srv, W, H, scene.inv_vp,
                                scene.cam_pos, slots.data(),
                                static_cast<std::uint32_t>(slots.size()), 0.35f),
            "Showcase render_explicit failed");
    const auto pixels = rt.readback(ctx);

    // Background (slot 0) and Default sphere (slot 1) must be 100% bit-for-bit untouched.
    require_slot_bit_exact(scene.init_rgba, pixels, scene.matte, 0u,
                           "Showcase background modified!");
    require_slot_bit_exact(scene.init_rgba, pixels, scene.matte, 1u,
                           "Showcase Default sphere modified!");
    for (std::uint8_t s = 2; s <= 6; ++s) {
        require(mean_abs_diff_for_slot(scene.init_rgba, pixels, scene.matte, s) > 8.0,
                "Showcase stylized sphere did not change from Default");
    }

    const std::string env = get_env_str("DOLLY_WRITE_SHOWCASE_PNG");
    if (!env.empty() && env != "0") {
        const std::string out_path =
            (env == "1") ? "warp_c82_actor_shader_showcase.png" : env;
        require(write_rgba_png(out_path, W, H, pixels.data()),
                "Failed writing 6-sphere showcase PNG");
        std::printf("Showcase PNG written to %s\n", out_path.c_str());
    }

    rt.destroy();
}

}  // namespace

int main() {
    test_wire_decode_and_presets();

    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    const D3D_FEATURE_LEVEL lvl = D3D_FEATURE_LEVEL_11_0;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &lvl, 1,
                                        D3D11_SDK_VERSION, &dev, nullptr, &ctx)),
            "D3D11 WARP device creation failed");

    test_isolation_and_look_modes(dev, ctx);
    test_showcase_six_spheres(dev, ctx);

    dolly::actor_look_dx11::release_gpu();
    release(ctx);
    release(dev);
    std::puts("actor_look_warp_tests: PASSED");
    return 0;
}
