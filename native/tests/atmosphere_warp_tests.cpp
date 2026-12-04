// Atmosphere passes on DX11 WARP: the fog layer at opacity 0 never touches the frame and
// tints only far pixels when on, the sky swap writes only far-depth pixels and turns with
// its yaw, the fog composites over the swapped sky, and context state is restored.
#include "dolly_atmosphere_dx11.hpp"

#include <d3d11.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

constexpr UINT kWidth = 192, kHeight = 96;
constexpr float kNear = 7.0f, kFar = 16000.0f;
// Columns: [0, 64) geometry 100 u away (before the fog starts), [64, 128) geometry 3000 u
// away, [128, 192) sky (reversed-Z far plane).
constexpr float kNearDistance = 100.0f, kFarDistance = 3000.0f;

struct Gpu {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
};

bool make_gpu(Gpu& gpu) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    return SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 1,
                                       D3D11_SDK_VERSION, &gpu.device, nullptr, &gpu.context));
}

// Column-vector convention, row-major storage: clip = M * (x, y, z, 1).
void multiply(const float a[16], const float b[16], float out[16]) {
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
                sum += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = sum;
        }
}

bool invert(const float m[16], float out[16]) {
    double a[4][8];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 8; ++c)
            a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1.0 : 0.0);
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r)
            if (std::abs(a[r][col]) > std::abs(a[pivot][col]))
                pivot = r;
        if (std::abs(a[pivot][col]) < 1e-12)
            return false;
        for (int c = 0; c < 8; ++c)
            std::swap(a[col][c], a[pivot][c]);
        const double d = a[col][col];
        for (int c = 0; c < 8; ++c)
            a[col][c] /= d;
        for (int r = 0; r < 4; ++r)
            if (r != col) {
                const double f = a[r][col];
                for (int c = 0; c < 8; ++c)
                    a[r][c] -= f * a[col][c];
            }
    }
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = float(a[r][c + 4]);
    return true;
}

// A camera at the origin looking down world +X (Z up, +Y to the left), reversed-Z.
dolly::env::EnvCamera camera() {
    dolly::env::EnvCamera cam{};
    cam.width = kWidth;
    cam.height = kHeight;
    cam.reversed_z = true;
    cam.near_clip = kNear;
    cam.far_clip = kFar;
    // View space: x right (-Y world), y up (+Z), z forward (+X).
    const float view[16] = {0, -1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1};
    const float sx = 1.0f / std::tan(0.5f * 1.6f), sy = sx * float(kWidth) / float(kHeight);
    const float a = -kNear / (kFar - kNear), b = kNear * kFar / (kFar - kNear);
    const float proj[16] = {sx, 0, 0, 0, 0, sy, 0, 0, 0, 0, a, b, 0, 0, 1, 0};
    multiply(proj, view, cam.view_proj);
    invert(cam.view_proj, cam.inv_view_proj);
    return cam;
}

// Reversed-Z depth of a point `forward` units in front of the camera.
float depth_at(float forward) {
    const float a = -kNear / (kFar - kNear), b = kNear * kFar / (kFar - kNear);
    return (a * forward + b) / forward;
}

int region(UINT x) { return x < 64 ? 0 : (x < 128 ? 1 : 2); }

ComPtr<ID3D11ShaderResourceView> make_depth(Gpu& gpu) {
    std::vector<float> depth(kWidth * kHeight);
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < kWidth; ++x) {
            const int r = region(x);
            depth[y * kWidth + x] =
                r == 0 ? depth_at(kNearDistance) : (r == 1 ? depth_at(kFarDistance) : 0.0f);
        }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kWidth;
    desc.Height = kHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{depth.data(), kWidth * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    gpu.device->CreateTexture2D(&desc, &init, &texture);
    if (texture)
        gpu.device->CreateShaderResourceView(texture.Get(), nullptr, &view);
    return view;
}

struct Target {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
};

Target make_target(Gpu& gpu) {
    std::vector<std::uint32_t> pixels(kWidth * kHeight);
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < kWidth; ++x) {
            const std::uint32_t g = 60 + (x * 7 + y * 3) % 90;
            pixels[y * kWidth + x] = g | ((g + 20) << 8) | ((g + 10) << 16) | 0xff000000u;
        }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = kWidth;
    desc.Height = kHeight;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{pixels.data(), kWidth * 4, 0};
    Target t;
    gpu.device->CreateTexture2D(&desc, &init, &t.texture);
    if (t.texture)
        gpu.device->CreateRenderTargetView(t.texture.Get(), nullptr, &t.rtv);
    return t;
}

std::vector<std::uint32_t> read(Gpu& gpu, ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    gpu.device->CreateTexture2D(&desc, nullptr, &staging);
    gpu.context->CopyResource(staging.Get(), texture);
    std::vector<std::uint32_t> out(kWidth * kHeight);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(gpu.context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
        for (UINT y = 0; y < kHeight; ++y)
            std::memcpy(&out[y * kWidth],
                        static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, kWidth * 4);
        gpu.context->Unmap(staging.Get(), 0);
    }
    return out;
}

int channel(std::uint32_t pixel, int c) { return int((pixel >> (8 * c)) & 0xff); }

// An equirectangular test sky: red on the half facing world +X (the middle columns), blue
// on the half facing -X.
atmosphere::Image test_sky() {
    atmosphere::Image image;
    image.width = 64;
    image.height = 32;
    image.rgba.resize(64 * 32 * 4);
    for (std::uint32_t y = 0; y < 32; ++y)
        for (std::uint32_t x = 0; x < 64; ++x) {
            const float u = (float(x) + 0.5f) / 64.0f;
            const bool toward_x = u > 0.25f && u < 0.75f;
            float* p = &image.rgba[(y * 64 + x) * 4];
            p[0] = toward_x ? 0.9f : 0.05f;
            p[1] = 0.05f;
            p[2] = toward_x ? 0.05f : 0.9f;
            p[3] = 1.0f;
        }
    return image;
}

void test_fog_off_is_a_no_op(Gpu& gpu) {
    atmosphere::RendererDX11 renderer;
    std::string error;
    expect(renderer.initialize(gpu.device.Get(), &error), "renderer initializes on WARP");
    auto depth = make_depth(gpu);
    Target target = make_target(gpu);
    const auto before = read(gpu, target.texture.Get());
    atmosphere::FogParams fog;
    fog.color[0] = 1.0f;
    fog.color[1] = 0.0f;
    fog.color[2] = 0.0f;
    fog.alpha = 0.0f;
    expect(!renderer.render_fog(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), fog),
           "fog at opacity 0 does not draw");
    expect(read(gpu, target.texture.Get()) == before, "fog at opacity 0 keeps every pixel");
    expect(!renderer.render_sky(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), {}),
           "no sky image: the sky pass does not draw");
    expect(read(gpu, target.texture.Get()) == before, "no sky image keeps every pixel");
}

void test_fog_tints_far_pixels(Gpu& gpu) {
    atmosphere::RendererDX11 renderer;
    renderer.initialize(gpu.device.Get());
    auto depth = make_depth(gpu);
    Target target = make_target(gpu);
    const auto before = read(gpu, target.texture.Get());
    atmosphere::FogParams fog;
    fog.color[0] = 1.0f;
    fog.color[1] = 0.1f;
    fog.color[2] = 0.1f;
    fog.alpha = 0.8f;
    fog.start = 200.0f;
    fog.end = 4000.0f;
    expect(renderer.render_fog(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), fog),
           "fog draws");
    const auto after = read(gpu, target.texture.Get());
    bool near_clean = true, far_red = true, alpha_kept = true;
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < kWidth; ++x) {
            const std::uint32_t a = before[y * kWidth + x], b = after[y * kWidth + x];
            if (channel(a, 3) != channel(b, 3))
                alpha_kept = false;
            if (region(x) == 0) {
                if (a != b)
                    near_clean = false;
            } else if (!(channel(b, 0) > channel(a, 0) + 40 && channel(b, 1) < channel(a, 1))) {
                far_red = false;
            }
        }
    expect(near_clean, "pixels nearer than the fog start keep their exact values");
    expect(far_red, "far pixels and the sky take the fog colour");
    expect(alpha_kept, "the fog keeps the frame's alpha");

    // A far pixel on the horizon row matches the CPU model of the fog.
    atmosphere::Settings s;
    s.fog_alpha = fog.alpha;
    s.fog_start = fog.start;
    s.fog_end = fog.end;
    const UINT x = 96, y = kHeight / 2;
    // The pixel's ray: through its centre, at the far wall plane (forward = 3000).
    const float sx = 1.0f / std::tan(0.5f * 1.6f), sy = sx * float(kWidth) / float(kHeight);
    const float ndc_x = ((float(x) + 0.5f) / kWidth) * 2.0f - 1.0f;
    const float ndc_y = 1.0f - ((float(y) + 0.5f) / kHeight) * 2.0f;
    const float side = ndc_x / sx * kFarDistance, up = ndc_y / sy * kFarDistance;
    const float distance = std::sqrt(kFarDistance * kFarDistance + side * side + up * up);
    const float amount = atmosphere::fog_amount(s, distance, up);
    const std::uint32_t a = before[y * kWidth + x], b = after[y * kWidth + x];
    const float expected = float(channel(a, 0)) * (1.0f - amount) + 255.0f * amount;
    expect(std::abs(float(channel(b, 0)) - expected) <= 2.0f,
           "the fog amount matches atmosphere::fog_amount");
    // Fog thins upward: the sky's top row is less fogged than its horizon row.
    const auto implied = [&](UINT px, UINT py) {
        const float r0 = float(channel(before[py * kWidth + px], 0)),
                    r1 = float(channel(after[py * kWidth + px], 0));
        return (r1 - r0) / (255.0f - r0);
    };
    expect(implied(160, 0) + 0.05f < implied(160, y), "fog thins with height");
}

void test_sky_swap(Gpu& gpu) {
    atmosphere::RendererDX11 renderer;
    renderer.initialize(gpu.device.Get());
    std::string error;
    expect(renderer.set_panorama(gpu.context.Get(), test_sky(), false, &error),
           "a panorama uploads");
    auto depth = make_depth(gpu);
    Target target = make_target(gpu);
    const auto before = read(gpu, target.texture.Get());
    atmosphere::SkyParams sky;
    sky.encode_srgb = false;
    expect(renderer.render_sky(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), sky),
           "the sky draws");
    const auto facing = read(gpu, target.texture.Get());
    bool geometry_kept = true, sky_red = true;
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < kWidth; ++x) {
            const std::uint32_t a = before[y * kWidth + x], b = facing[y * kWidth + x];
            if (region(x) < 2) {
                if (a != b)
                    geometry_kept = false;
            } else if (!(channel(b, 0) > 200 && channel(b, 2) < 40)) {
                sky_red = false;
            }
        }
    expect(geometry_kept, "foreground pixels keep their exact values under the sky swap");
    expect(sky_red, "far-depth pixels show the sky the camera faces (+X: red)");

    // Turned half way round, the camera's view shows the other side of the sky.
    Target turned = make_target(gpu);
    sky.yaw_degrees = 180.0f;
    renderer.render_sky(gpu.context.Get(), depth.Get(), turned.rtv.Get(), camera(), sky);
    const auto rotated = read(gpu, turned.texture.Get());
    bool sky_blue = true, kept = true;
    for (UINT y = 0; y < kHeight; ++y)
        for (UINT x = 0; x < kWidth; ++x) {
            const std::uint32_t b = rotated[y * kWidth + x];
            if (region(x) < 2) {
                if (before[y * kWidth + x] != b)
                    kept = false;
            } else if (!(channel(b, 2) > 200 && channel(b, 0) < 40)) {
                sky_blue = false;
            }
        }
    expect(sky_blue, "a 180 degree yaw turns the sky round");
    expect(kept, "the turned sky still leaves geometry untouched");

    // Exposure scales the sky.
    Target dim = make_target(gpu);
    sky.yaw_degrees = 0.0f;
    sky.exposure = 0.5f;
    renderer.render_sky(gpu.context.Get(), depth.Get(), dim.rtv.Get(), camera(), sky);
    const auto dimmed = read(gpu, dim.texture.Get());
    const int full = channel(facing[40 * kWidth + 160], 0), half = channel(dimmed[40 * kWidth + 160], 0);
    expect(std::abs(half * 2 - full) <= 3, "exposure scales the sky linearly");

    // Fog composites over the swapped sky: sky first, then the fog layer.
    atmosphere::FogParams fog;
    fog.color[0] = 0.0f;
    fog.color[1] = 1.0f;
    fog.color[2] = 0.0f;
    fog.alpha = 0.5f;
    renderer.render_fog(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), fog);
    const auto fogged = read(gpu, target.texture.Get());
    const std::uint32_t s0 = facing[(kHeight / 2) * kWidth + 160],
                        s1 = fogged[(kHeight / 2) * kWidth + 160];
    expect(channel(s1, 1) > channel(s0, 1) + 40 && channel(s1, 0) < channel(s0, 0),
           "the fog blends over the swapped sky");
    expect(fogged[(kHeight / 2) * kWidth + 10] == before[(kHeight / 2) * kWidth + 10],
           "near geometry stays clean with sky and fog both on");

    // The default (sRGB-encoding) path brightens the same linear sky.
    Target encoded = make_target(gpu);
    sky = {};
    renderer.render_sky(gpu.context.Get(), depth.Get(), encoded.rtv.Get(), camera(), sky);
    const auto enc = read(gpu, encoded.texture.Get());
    expect(channel(enc[40 * kWidth + 160], 2) > channel(facing[40 * kWidth + 160], 2),
           "a non-sRGB target receives encoded sky values");
}

// The usual panorama layout: the right half of the image lies to the camera's right.
void test_panorama_layout(Gpu& gpu) {
    atmosphere::RendererDX11 renderer;
    renderer.initialize(gpu.device.Get());
    atmosphere::Image image;
    image.width = 64;
    image.height = 32;
    image.rgba.resize(64 * 32 * 4);
    for (std::uint32_t y = 0; y < 32; ++y)
        for (std::uint32_t x = 0; x < 64; ++x) {
            float* p = &image.rgba[(y * 64 + x) * 4];
            p[0] = x >= 32 ? 0.9f : 0.05f;
            p[1] = 0.05f;
            p[2] = x >= 32 ? 0.05f : 0.9f;
            p[3] = 1.0f;
        }
    renderer.set_panorama(gpu.context.Get(), image, false);
    auto depth = make_depth(gpu);
    Target target = make_target(gpu);
    atmosphere::SkyParams sky;
    sky.encode_srgb = false;
    renderer.render_sky(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), sky);
    const auto after = read(gpu, target.texture.Get());
    const std::uint32_t right = after[(kHeight / 2) * kWidth + 180];
    expect(channel(right, 0) > 200 && channel(right, 2) < 40,
           "the panorama's right half lies to the camera's right");
}

void test_procedural_and_cube(Gpu& gpu) {
    atmosphere::RendererDX11 renderer;
    renderer.initialize(gpu.device.Get());
    auto depth = make_depth(gpu);
    for (std::uint32_t index = 0; index < atmosphere::kProceduralSkyCount; ++index) {
        Target target = make_target(gpu);
        const auto before = read(gpu, target.texture.Get());
        expect(renderer.set_panorama(gpu.context.Get(), atmosphere::procedural_sky(index, 256, 128),
                                     false),
               "a procedural sky uploads");
        renderer.render_sky(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), {});
        const auto after = read(gpu, target.texture.Get());
        bool changed = false, kept = true;
        for (UINT y = 0; y < kHeight; ++y)
            for (UINT x = 0; x < kWidth; ++x) {
                if (region(x) == 2 && after[y * kWidth + x] != before[y * kWidth + x])
                    changed = true;
                if (region(x) < 2 && after[y * kWidth + x] != before[y * kWidth + x])
                    kept = false;
            }
        expect(changed && kept, "each procedural sky draws into the sky only");
    }
    // A BC6H cube of zero blocks (black) replaces the sky with black.
    atmosphere::Cube cube;
    cube.face = 8;
    cube.mips = 2;
    std::size_t offset = 0;
    for (std::uint32_t mip = 0; mip < 2; ++mip)
        for (int face = 0; face < 6; ++face) {
            cube.offsets.push_back(offset);
            offset += cube.mip_bytes(mip);
        }
    cube.data.assign(offset, 0);
    std::string error;
    expect(renderer.set_cube(cube, &error), "a BC6H sky cube uploads");
    Target target = make_target(gpu);
    const auto before = read(gpu, target.texture.Get());
    renderer.render_sky(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), {});
    const auto after = read(gpu, target.texture.Get());
    expect((after[10 * kWidth + 170] & 0xffffffu) == 0, "the cube sky draws");
    expect(after[10 * kWidth + 10] == before[10 * kWidth + 10], "the cube sky keeps geometry");
}

void test_state_restored(Gpu& gpu) {
    atmosphere::RendererDX11 renderer;
    renderer.initialize(gpu.device.Get());
    renderer.set_panorama(gpu.context.Get(), test_sky(), false);
    auto depth = make_depth(gpu);
    Target target = make_target(gpu), other = make_target(gpu);
    ID3D11RenderTargetView* bound = other.rtv.Get();
    gpu.context->OMSetRenderTargets(1, &bound, nullptr);
    D3D11_VIEWPORT viewport{3.0f, 5.0f, 77.0f, 41.0f, 0.1f, 0.9f};
    gpu.context->RSSetViewports(1, &viewport);
    atmosphere::FogParams fog;
    fog.alpha = 0.6f;
    renderer.render_sky(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), {});
    renderer.render_fog(gpu.context.Get(), depth.Get(), target.rtv.Get(), camera(), fog);
    ComPtr<ID3D11RenderTargetView> now;
    gpu.context->OMGetRenderTargets(1, &now, nullptr);
    UINT count = 1;
    D3D11_VIEWPORT after{};
    gpu.context->RSGetViewports(&count, &after);
    expect(now.Get() == other.rtv.Get(), "the bound render target is restored");
    expect(after.TopLeftX == 3.0f && after.Width == 77.0f && after.MaxDepth == 0.9f,
           "the viewport is restored");
}

} // namespace

int main() {
    Gpu gpu;
    if (!make_gpu(gpu)) {
        std::printf("SKIP: no WARP device\n");
        return 0;
    }
    test_fog_off_is_a_no_op(gpu);
    test_fog_tints_far_pixels(gpu);
    test_sky_swap(gpu);
    test_panorama_layout(gpu);
    test_procedural_and_cube(gpu);
    test_state_restored(gpu);
    if (failures) {
        std::printf("%d atmosphere WARP check(s) failed\n", failures);
        return 1;
    }
    std::printf("atmosphere WARP tests passed\n");
    return 0;
}
