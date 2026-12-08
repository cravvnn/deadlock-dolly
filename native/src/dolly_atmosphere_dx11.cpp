#include "dolly_atmosphere_dx11.hpp"

#include <d3dcompiler.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <iterator>
#include <vector>

namespace atmosphere {
namespace {

template <typename T> using Ptr = Microsoft::WRL::ComPtr<T>;

constexpr char kShaders[] = R"HLSL(
cbuffer Constants : register(b0) {
    row_major float4x4 invViewProj;
    float4 cameraPos;  // xyz world position, w 1 = reversed-Z
    float4 screenInfo; // x width, y height, z 1/width, w 1/height
    float4 mode;       // x 1 = gpuView, y sky source (1 panorama, 2 cube), z 1 = tone-map, w 1 = encode
    float4 extraA;     // sky: x yaw (radians), y exposure. fog: rgb colour, a opacity
    float4 extraB;     // fog: x start, y end, z height falloff (per unit), w 1 = clear indoors
    float4 extraC;     // sky: rgb tint. fog: xy grid origin, zw grid inv span
};
Texture2D<float> sceneDepth : register(t0);
Texture2D<float4> panorama : register(t1);
TextureCube<float4> cube : register(t2);
struct ViewData {
    row_major float4x4 viewProj;
    row_major float4x4 invViewProj;
    float4 cameraPos;
    float4 right;
    float4 up;
};
StructuredBuffer<ViewData> gpuView : register(t3);
Texture2D<float> airMap : register(t4);
SamplerState wrapSampler : register(s0);
SamplerState clampSampler : register(s1);

static float4x4 gInvViewProj;
static float3 gCamPos;

bool LoadView() {
    if (mode.x > 0.5) {
        ViewData v = gpuView[0];
        gInvViewProj = v.invViewProj;
        gCamPos = v.cameraPos.xyz;
        return v.cameraPos.w > 0.5;
    }
    gInvViewProj = invViewProj;
    gCamPos = cameraPos.xyz;
    return true;
}

struct VSOut {
    float4 pos : SV_Position;
};
VSOut FullscreenVS(uint id : SV_VertexID) {
    VSOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

bool IsSky(float d) {
    return cameraPos.w > 0.5 ? (d <= 1e-6) : (d >= 1.0 - 1e-6);
}
float ReadDepthPx(float2 px) {
    uint dw, dh;
    sceneDepth.GetDimensions(dw, dh);
    int2 q = clamp(int2((px + 0.5) * float2(dw, dh) * screenInfo.zw), int2(0, 0), int2(dw, dh) - 1);
    return sceneDepth.Load(int3(q, 0));
}
float3 WorldFromPixelDepth(float2 px, float d) {
    float2 uv = (px + 0.5) * screenInfo.zw;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 world = mul(gInvViewProj, float4(ndc, d, 1.0));
    return world.xyz / max(abs(world.w), 1e-6) * (world.w < 0.0 ? -1.0 : 1.0);
}
float3 RayDir(float2 px) {
    float farZ = cameraPos.w > 0.5 ? 1e-5 : (1.0 - 1e-5);
    return normalize(WorldFromPixelDepth(px, farZ) - gCamPos);
}

float3 Aces(float3 x) {
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}
float3 EncodeSrgb(float3 c) {
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

static const float kPi = 3.14159265358979;

float4 SkyPS(VSOut i) : SV_Target {
    float2 px = floor(i.pos.xy);
    if (!LoadView())
        discard;
    if (!IsSky(ReadDepthPx(px)))
        discard;
    float3 d = RayDir(px);
    // Turn the sky about world up by the yaw.
    float s, c;
    sincos(extraA.x, s, c);
    float3 r = float3(c * d.x + s * d.y, -s * d.x + c * d.y, d.z);
    float3 color;
    if (mode.y > 1.5) {
        // Source 2 sky cubes are authored Z-up and looked up with the world direction as
        // is (checked against the stock skies: horizon level, zenith up).
        color = cube.SampleLevel(wrapSampler, r, 0).rgb;
    } else {
        // The usual panorama layout: world +X (forward at yaw 0) in the middle column,
        // turning right (toward -Y) to the right.
        float az = (abs(r.x) + abs(r.y) > 1e-6) ? atan2(r.y, r.x) : 0.0;
        float u = frac(0.5 - az / (2.0 * kPi) + 1.0);
        float v = acos(clamp(r.z, -1.0, 1.0)) / kPi;
        // One level: the seam at u = 0 must not pick a tiny mip.
        color = panorama.SampleLevel(wrapSampler, float2(u, v), 0).rgb;
    }
    color = max(color, 0.0) * extraA.y * extraC.rgb;
    if (mode.z > 0.5)
        color = Aces(color);
    if (mode.w > 0.5)
        color = EncodeSrgb(color);
    return float4(color, 1.0);
}

float4 FogPS(VSOut i) : SV_Target {
    float2 px = floor(i.pos.xy);
    if (!LoadView())
        discard;
    float depth = ReadDepthPx(px);
    float3 ray = RayDir(px);
    float start = extraB.x, end = extraB.y;
    bool sky = IsSky(depth);
    float3 worldPos = sky ? float3(0.0, 0.0, 0.0) : WorldFromPixelDepth(px, depth);
    float dist = sky ? start + 2.0 * (end - start) : length(worldPos - gCamPos);
    float fogged = dist - start;
    if (!(fogged > 0.0))
        discard;
    float rise = ray.z * dist;
    float x = clamp(extraB.z * rise * (fogged / max(dist, 1e-3)), -4.0, 60.0);
    float f = abs(x) < 1e-4 ? 1.0 - 0.5 * x : (1.0 - exp(-x)) / x;
    float tau = 3.0 / max(end - start, 1.0) * fogged * f;
    float amount = extraA.a * (1.0 - exp(-tau));
    if (extraB.w > 0.5 && !sky) {
        float2 uv = (worldPos.xy - extraC.xy) * extraC.zw;
        if (all(uv >= 0.0) && all(uv <= 1.0)) {
            float m = airMap.SampleLevel(clampSampler, uv, 0);
            float open = m > 0.5 ? 0.0 : saturate(m * 255.0 / 127.0);
            amount *= smoothstep(0.08, 0.55, open);
        }
    }
    if (!(amount > 0.0))
        discard;
    return float4(extraA.rgb, amount);
}
)HLSL";

struct Constants {
    float inv_view_proj[16];
    float camera_pos[4];
    float screen_info[4];
    float mode[4];
    float extra[12];
};
static_assert(sizeof(Constants) % 16 == 0, "Constants are 16-byte aligned");

// Saves and restores exactly the context state the passes touch.
class StateScope {
public:
    explicit StateScope(ID3D11DeviceContext* c) : c_(c) {
        c->IAGetPrimitiveTopology(&topology_);
        c->IAGetInputLayout(&layout_);
        c->VSGetShader(&vs_, nullptr, nullptr);
        c->GSGetShader(&gs_, nullptr, nullptr);
        c->HSGetShader(&hs_, nullptr, nullptr);
        c->DSGetShader(&ds_, nullptr, nullptr);
        c->PSGetShader(&ps_, nullptr, nullptr);
        c->PSGetConstantBuffers(0, 1, &ps_cb_);
        c->PSGetShaderResources(0, 5, ps_srv_);
        c->PSGetSamplers(0, 2, ps_samplers_);
        c->RSGetState(&raster_);
        viewport_count_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        c->RSGetViewports(&viewport_count_, viewports_);
        c->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs_, &dsv_);
        c->OMGetBlendState(&blend_, blend_factor_, &sample_mask_);
        c->OMGetDepthStencilState(&depth_, &stencil_ref_);
    }
    ~StateScope() {
        c_->IASetPrimitiveTopology(topology_);
        c_->IASetInputLayout(layout_);
        c_->VSSetShader(vs_, nullptr, 0);
        c_->GSSetShader(gs_, nullptr, 0);
        c_->HSSetShader(hs_, nullptr, 0);
        c_->DSSetShader(ds_, nullptr, 0);
        c_->PSSetShader(ps_, nullptr, 0);
        c_->PSSetConstantBuffers(0, 1, &ps_cb_);
        // Restore RTVs before SRVs so D3D11 never sees an RTV/SRV hazard if the
        // previous target is among the saved shader resources.
        c_->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs_, dsv_);
        c_->PSSetShaderResources(0, 5, ps_srv_);
        c_->PSSetSamplers(0, 2, ps_samplers_);
        c_->RSSetState(raster_);
        c_->RSSetViewports(viewport_count_, viewports_);
        c_->OMSetBlendState(blend_, blend_factor_, sample_mask_);
        c_->OMSetDepthStencilState(depth_, stencil_ref_);
        auto release = [](auto*& p) {
            if (p)
                p->Release();
            p = nullptr;
        };
        release(layout_);
        release(vs_);
        release(gs_);
        release(hs_);
        release(ds_);
        release(ps_);
        release(ps_cb_);
        for (auto*& srv : ps_srv_)
            release(srv);
        for (auto*& sampler : ps_samplers_)
            release(sampler);
        release(raster_);
        for (auto*& rtv : rtvs_)
            release(rtv);
        release(dsv_);
        release(blend_);
        release(depth_);
    }
    StateScope(const StateScope&) = delete;
    StateScope& operator=(const StateScope&) = delete;

private:
    ID3D11DeviceContext* c_;
    D3D11_PRIMITIVE_TOPOLOGY topology_{};
    ID3D11InputLayout* layout_ = nullptr;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11GeometryShader* gs_ = nullptr;
    ID3D11HullShader* hs_ = nullptr;
    ID3D11DomainShader* ds_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11Buffer* ps_cb_ = nullptr;
    ID3D11ShaderResourceView* ps_srv_[5]{};
    ID3D11SamplerState* ps_samplers_[2]{};
    ID3D11RasterizerState* raster_ = nullptr;
    UINT viewport_count_ = 0;
    D3D11_VIEWPORT viewports_[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    ID3D11RenderTargetView* rtvs_[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
    ID3D11DepthStencilView* dsv_ = nullptr;
    ID3D11BlendState* blend_ = nullptr;
    float blend_factor_[4]{};
    UINT sample_mask_ = 0;
    ID3D11DepthStencilState* depth_ = nullptr;
    UINT stencil_ref_ = 0;
};

bool compile(const char* entry, const char* target, Ptr<ID3DBlob>& code, std::string* error) {
    Ptr<ID3DBlob> messages;
    if (SUCCEEDED(D3DCompile(kShaders, sizeof(kShaders) - 1, "dolly_atmosphere.hlsl", nullptr,
                             nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code,
                             &messages)))
        return true;
    if (error)
        *error = messages ? std::string(static_cast<const char*>(messages->GetBufferPointer()),
                                        messages->GetBufferSize())
                          : std::string("atmosphere shader compile failed");
    return false;
}

bool set_error(std::string* error, const char* text) {
    if (error)
        *error = text;
    return false;
}

float srgb_to_linear(float c) {
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

} // namespace

bool format_needs_encode(DXGI_FORMAT format) noexcept {
    switch (format) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        return false;
    default:
        return true;
    }
}

bool load_image_file(const std::wstring& path, Image& out, bool& hdr, std::string* error) {
    hdr = false;
    std::wstring lower = path;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](wchar_t ch) { return wchar_t(std::towlower(ch)); });
    if (lower.size() >= 4 && lower.compare(lower.size() - 4, 4, L".hdr") == 0) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file)
            return set_error(error, "the sky image could not be opened");
        const std::streamoff size = file.tellg();
        if (size <= 0)
            return set_error(error, "the sky image is empty");
        if (size > 512LL * 1024LL * 1024LL)
            return set_error(error, "the sky image is too large");
        std::vector<std::uint8_t> bytes;
        bytes.resize(static_cast<std::size_t>(size));
        file.seekg(0, std::ios::beg);
        if (!file.read(reinterpret_cast<char*>(bytes.data()), size))
            return set_error(error, "the sky image could not be read");
        hdr = true;
        return parse_hdr(bytes.data(), bytes.size(), out, error);
    }
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(init);
    bool ok = false;
    {
        Ptr<IWICImagingFactory> factory;
        Ptr<IWICBitmapDecoder> decoder;
        Ptr<IWICBitmapFrameDecode> frame;
        Ptr<IWICFormatConverter> converter;
        UINT w = 0, h = 0;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory))) ||
            FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                      WICDecodeMetadataCacheOnDemand,
                                                      &decoder)) ||
            FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) || !w || !h ||
            w > 16384 || h > 8192 || FAILED(factory->CreateFormatConverter(&converter)) ||
            FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                         WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom))) {
            set_error(error, "the sky image could not be decoded");
        } else {
            std::vector<std::uint8_t> pixels(std::size_t(w) * h * 4);
            if (FAILED(converter->CopyPixels(nullptr, w * 4, UINT(pixels.size()), pixels.data()))) {
                set_error(error, "the sky image could not be decoded");
            } else {
                float table[256];
                for (int i = 0; i < 256; ++i)
                    table[i] = srgb_to_linear(float(i) / 255.0f);
                out.width = w;
                out.height = h;
                out.rgba.resize(pixels.size());
                for (std::size_t i = 0; i < pixels.size(); i += 4) {
                    out.rgba[i] = table[pixels[i]];
                    out.rgba[i + 1] = table[pixels[i + 1]];
                    out.rgba[i + 2] = table[pixels[i + 2]];
                    out.rgba[i + 3] = 1.0f;
                }
                ok = true;
            }
        }
    }
    if (uninit)
        CoUninitialize();
    return ok;
}

bool RendererDX11::initialize(ID3D11Device* device, std::string* error) {
    if (device_.Get() == device && ready())
        return true;
    shutdown();
    if (!device)
        return set_error(error, "no device");
    Ptr<ID3DBlob> vs, sky, fog;
    if (!compile("FullscreenVS", "vs_5_0", vs, error) || !compile("SkyPS", "ps_5_0", sky, error) ||
        !compile("FogPS", "ps_5_0", fog, error))
        return false;
    D3D11_BLEND_DESC opaque{};
    opaque.RenderTarget[0].RenderTargetWriteMask =
        D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
    D3D11_BLEND_DESC over = opaque;
    auto& rt = over.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ZERO;
    rt.DestBlendAlpha = D3D11_BLEND_ONE;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC depth{};
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    D3D11_SAMPLER_DESC clamp_sampler = sampler;
    clamp_sampler.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(Constants);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr,
                                          &vs_)) ||
        FAILED(device->CreatePixelShader(sky->GetBufferPointer(), sky->GetBufferSize(), nullptr,
                                         &sky_ps_)) ||
        FAILED(device->CreatePixelShader(fog->GetBufferPointer(), fog->GetBufferSize(), nullptr,
                                         &fog_ps_)) ||
        FAILED(device->CreateBlendState(&opaque, &opaque_)) ||
        FAILED(device->CreateBlendState(&over, &over_)) ||
        FAILED(device->CreateRasterizerState(&raster, &raster_)) ||
        FAILED(device->CreateDepthStencilState(&depth, &no_depth_)) ||
        FAILED(device->CreateSamplerState(&sampler, &wrap_)) ||
        FAILED(device->CreateSamplerState(&clamp_sampler, &clamp_)) ||
        FAILED(device->CreateBuffer(&constants, nullptr, &constants_))) {
        shutdown();
        return set_error(error, "atmosphere resources could not be created");
    }
    device_ = device;
    return true;
}

void RendererDX11::shutdown() {
    clear_sky();
    vs_.Reset();
    sky_ps_.Reset();
    fog_ps_.Reset();
    opaque_.Reset();
    over_.Reset();
    raster_.Reset();
    no_depth_.Reset();
    wrap_.Reset();
    clamp_.Reset();
    constants_.Reset();
    device_.Reset();
}

void RendererDX11::clear_sky() {
    panorama_.Reset();
    cube_.Reset();
    sky_kind_ = 0;
    sky_hdr_ = false;
}

bool pack_panorama_half(const Image& image, PackedPanorama& out, std::string* error) {
    out = {};
    if (image.width < 2 || image.height < 2 ||
        image.rgba.size() != std::size_t(image.width) * image.height * 4)
        return set_error(error, "the sky image is empty");
    // Very large panoramas are box-filtered down to at most 4096 x 2048 first.
    std::uint32_t w = image.width, h = image.height, step = 1;
    while (w / step > 4096 || h / step > 2048)
        ++step;
    w = std::max<std::uint32_t>(1, image.width / step);
    h = std::max<std::uint32_t>(1, image.height / step);
    out.width = w;
    out.height = h;
    out.texels.resize(std::size_t(w) * h * 4);
    const float inv_area = 1.0f / float(step * step);
    for (std::uint32_t y = 0; y < h; ++y)
        for (std::uint32_t x = 0; x < w; ++x)
            for (int c = 0; c < 4; ++c) {
                float sum = 0.0f;
                for (std::uint32_t dy = 0; dy < step; ++dy)
                    for (std::uint32_t dx = 0; dx < step; ++dx)
                        sum += image.rgba[((std::size_t(y) * step + dy) * image.width +
                                           std::size_t(x) * step + dx) *
                                              4 +
                                          c];
                out.texels[(std::size_t(y) * w + x) * 4 + c] = to_half(sum * inv_area);
            }
    return true;
}

bool RendererDX11::set_panorama_packed(const PackedPanorama& packed, bool hdr,
                                       std::string* error) {
    if (!device_)
        return set_error(error, "the atmosphere renderer is not ready");
    if (packed.width < 2 || packed.height < 2 || packed.width > 4096 || packed.height > 2048 ||
        packed.texels.size() != std::size_t(packed.width) * packed.height * 4)
        return set_error(error, "the sky image is empty");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = packed.width;
    desc.Height = packed.height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{packed.texels.data(), packed.width * 8, 0};
    Ptr<ID3D11Texture2D> texture;
    Ptr<ID3D11ShaderResourceView> view;
    if (FAILED(device_->CreateTexture2D(&desc, &init, &texture)) ||
        FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view)))
        return set_error(error, "the sky texture could not be created");
    clear_sky();
    panorama_ = view;
    sky_kind_ = 1;
    sky_hdr_ = hdr;
    return true;
}

bool RendererDX11::set_panorama(ID3D11DeviceContext* ctx, const Image& image, bool hdr,
                                std::string* error) {
    if (!device_ || !ctx)
        return set_error(error, "the atmosphere renderer is not ready");
    PackedPanorama packed;
    if (!pack_panorama_half(image, packed, error))
        return false;
    return set_panorama_packed(packed, hdr, error);
}

bool RendererDX11::set_cube(const Cube& cube, std::string* error) {
    if (!device_)
        return set_error(error, "the atmosphere renderer is not ready");
    if (!cube.face || !cube.mips || cube.mips > 13 ||
        cube.offsets.size() != std::size_t(cube.mips) * 6)
        return set_error(error, "the sky cube is empty");
    std::vector<D3D11_SUBRESOURCE_DATA> init(std::size_t(cube.mips) * 6);
    for (std::uint32_t face = 0; face < 6; ++face)
        for (std::uint32_t mip = 0; mip < cube.mips; ++mip) {
            const std::size_t offset = cube.offsets[std::size_t(mip) * 6 + face];
            if (offset + cube.mip_bytes(mip) > cube.data.size())
                return set_error(error, "the sky cube is truncated");
            auto& sub = init[std::size_t(face) * cube.mips + mip];
            sub.pSysMem = cube.data.data() + offset;
            sub.SysMemPitch = std::max<std::uint32_t>(1, (cube.mip_size(mip) + 3) / 4) * 16;
            sub.SysMemSlicePitch = UINT(cube.mip_bytes(mip));
        }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = cube.face;
    desc.MipLevels = cube.mips;
    desc.ArraySize = 6;
    desc.Format = DXGI_FORMAT_BC6H_UF16;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    Ptr<ID3D11Texture2D> texture;
    Ptr<ID3D11ShaderResourceView> view;
    if (FAILED(device_->CreateTexture2D(&desc, init.data(), &texture)) ||
        FAILED(device_->CreateShaderResourceView(texture.Get(), nullptr, &view)))
        return set_error(error, "the sky cube could not be created");
    clear_sky();
    cube_ = view;
    sky_kind_ = 2;
    sky_hdr_ = true;
    return true;
}

bool RendererDX11::draw(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
                        ID3D11RenderTargetView* out, const dolly::env::EnvCamera& camera,
                        ID3D11PixelShader* ps, ID3D11BlendState* blend, const float extra[12],
                        bool encode_srgb, ID3D11ShaderResourceView* air_srv) {
    if (!ready() || !ctx || !depth || !out || !camera.width || !camera.height)
        return false;
    Constants k{};
    std::memcpy(k.inv_view_proj, camera.inv_view_proj, sizeof(k.inv_view_proj));
    k.camera_pos[0] = camera.position[0];
    k.camera_pos[1] = camera.position[1];
    k.camera_pos[2] = camera.position[2];
    k.camera_pos[3] = camera.reversed_z ? 1.0f : 0.0f;
    k.screen_info[0] = float(camera.width);
    k.screen_info[1] = float(camera.height);
    k.screen_info[2] = 1.0f / float(camera.width);
    k.screen_info[3] = 1.0f / float(camera.height);
    k.mode[0] = camera.gpu_view ? 1.0f : 0.0f;
    k.mode[1] = float(sky_kind_);
    k.mode[2] = sky_hdr_ ? 1.0f : 0.0f;
    k.mode[3] = encode_srgb ? 1.0f : 0.0f;
    std::memcpy(k.extra, extra, sizeof(k.extra));
    StateScope scope(ctx);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
        return false;
    std::memcpy(mapped.pData, &k, sizeof(k));
    ctx->Unmap(constants_.Get(), 0);
    ID3D11ShaderResourceView* none[5] = {};
    ctx->PSSetShaderResources(0, 5, none);
    ctx->OMSetRenderTargets(1, &out, nullptr);
    D3D11_VIEWPORT viewport{0.0f, 0.0f, float(camera.width), float(camera.height), 0.0f, 1.0f};
    ctx->RSSetViewports(1, &viewport);
    ctx->RSSetState(raster_.Get());
    ctx->OMSetDepthStencilState(no_depth_.Get(), 0);
    const float factor[4] = {};
    ctx->OMSetBlendState(blend, factor, 0xffffffffu);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->HSSetShader(nullptr, nullptr, 0);
    ctx->DSSetShader(nullptr, nullptr, 0);
    ctx->PSSetShader(ps, nullptr, 0);
    ID3D11Buffer* cb = constants_.Get();
    ctx->PSSetConstantBuffers(0, 1, &cb);
    ID3D11ShaderResourceView* views[5] = {depth, panorama_.Get(), cube_.Get(), camera.gpu_view,
                                          air_srv};
    ctx->PSSetShaderResources(0, 5, views);
    ID3D11SamplerState* samplers[2] = {wrap_.Get(), clamp_.Get()};
    ctx->PSSetSamplers(0, 2, samplers);
    ctx->Draw(3, 0);
    ctx->PSSetShaderResources(0, 5, none);
    return true;
}

bool RendererDX11::render_sky(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
                              ID3D11RenderTargetView* out, const dolly::env::EnvCamera& camera,
                              const SkyParams& params) {
    if (!has_sky() || !std::isfinite(params.yaw_degrees) || !std::isfinite(params.exposure) ||
        !(params.exposure > 0.0f))
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(params.tint[i]))
            return false;
    float extra[12]{};
    extra[0] = params.yaw_degrees * 3.14159265358979f / 180.0f;
    extra[1] = params.exposure;
    for (int i = 0; i < 3; ++i)
        extra[8 + i] = std::clamp(params.tint[i], 0.0f, 1.0f);
    return draw(ctx, depth, out, camera, sky_ps_.Get(), opaque_.Get(), extra, params.encode_srgb);
}

bool RendererDX11::render_fog(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
                              ID3D11RenderTargetView* out, const dolly::env::EnvCamera& camera,
                              const FogParams& params) {
    if (!std::isfinite(params.alpha) || !std::isfinite(params.start) || !std::isfinite(params.end) ||
        !(params.alpha > 0.0f) || !(params.end > params.start))
        return false; // fog off: the frame is not touched at all
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(params.color[i]))
            return false;
    float extra[12]{};
    for (int i = 0; i < 3; ++i)
        extra[i] = std::clamp(params.color[i], 0.0f, 1.0f);
    extra[3] = std::clamp(params.alpha, 0.0f, 1.0f);
    extra[4] = params.start;
    extra[5] = params.end;
    extra[6] = kFogHeightFalloff;
    const bool indoor_mask = params.clear_indoors && params.air_srv &&
                             std::isfinite(params.grid_origin[0]) &&
                             std::isfinite(params.grid_origin[1]) &&
                             std::isfinite(params.grid_inv_span[0]) &&
                             std::isfinite(params.grid_inv_span[1]) &&
                             params.grid_inv_span[0] > 0.0f && params.grid_inv_span[1] > 0.0f;
    extra[7] = indoor_mask ? 1.0f : 0.0f;
    if (indoor_mask) {
        extra[8] = params.grid_origin[0];
        extra[9] = params.grid_origin[1];
        extra[10] = params.grid_inv_span[0];
        extra[11] = params.grid_inv_span[1];
    }
    return draw(ctx, depth, out, camera, fog_ps_.Get(), over_.Get(), extra, false,
                indoor_mask ? params.air_srv : nullptr);
}

} // namespace atmosphere
