#include "dolly_weather_view_dx11.hpp"
#include "dolly_optical_sampler.hpp"
#include "dolly_shader_cache.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <algorithm>
#include <string>

namespace dolly::env {
using Microsoft::WRL::ComPtr;

namespace {

constexpr uint32_t kStride = 1024;
constexpr uint32_t kMinBytes = 464;

struct BuildConstants {
    uint32_t count, width, height, stride;
    uint32_t vp_x, vp_y, pad0, pad1;
};
constexpr uint32_t kViewDataBytes = 2 * 64 + 3 * 16;

}

struct GpuViewBuilderDX11::Impl {
    ComPtr<ID3D11ComputeShader> cs;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11Buffer> candidates;
    ComPtr<ID3D11ShaderResourceView> candidates_srv;
    ComPtr<ID3D11Buffer> view;
    ComPtr<ID3D11UnorderedAccessView> view_uav;
    ComPtr<ID3D11ShaderResourceView> view_srv;
    bool initialized = false;
};

namespace {
shaders::ShaderRequest build_view_request() {
    return shaders::make_request(shaders::Source::WeatherView, "BuildViewCS", "cs_5_0",
                                 shaders::kFlagsStrictO3);
}
}

void GpuViewBuilderDX11::precompile() noexcept {
    const shaders::ShaderRequest request = build_view_request();
    shaders::precompile_batch(&request, 1);
}

GpuViewBuilderDX11::GpuViewBuilderDX11() : impl_(std::make_unique<Impl>()) {}
GpuViewBuilderDX11::~GpuViewBuilderDX11() = default;

bool GpuViewBuilderDX11::initialize(ID3D11Device* device, std::string* out_error) {
    shutdown();
    if (!device) {
        if (out_error)
            *out_error = "null D3D11 device";
        return false;
    }
    std::string error;
    if (!shaders::create_compute_shader(device, build_view_request(), &impl_->cs, &error)) {
        if (out_error)
            *out_error = "BuildViewCS: " + error;
        return false;
    }
    bool ok = true;

    D3D11_BUFFER_DESC cb{};
    cb.ByteWidth = sizeof(BuildConstants);
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ok = ok && SUCCEEDED(device->CreateBuffer(&cb, nullptr, &impl_->constants));

    D3D11_BUFFER_DESC raw{};
    raw.ByteWidth = kStride * kMaxCandidates;
    raw.Usage = D3D11_USAGE_DEFAULT;
    raw.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    raw.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    ok = ok && SUCCEEDED(device->CreateBuffer(&raw, nullptr, &impl_->candidates));
    D3D11_SHADER_RESOURCE_VIEW_DESC rsv{};
    rsv.Format = DXGI_FORMAT_R32_TYPELESS;
    rsv.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
    rsv.BufferEx.NumElements = raw.ByteWidth / 4;
    rsv.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    ok = ok && SUCCEEDED(device->CreateShaderResourceView(impl_->candidates.Get(), &rsv,
                                                          &impl_->candidates_srv));

    D3D11_BUFFER_DESC vd{};
    vd.ByteWidth = kViewDataBytes;
    vd.Usage = D3D11_USAGE_DEFAULT;
    vd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    vd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    vd.StructureByteStride = kViewDataBytes;
    ok = ok && SUCCEEDED(device->CreateBuffer(&vd, nullptr, &impl_->view));
    ok = ok &&
         SUCCEEDED(device->CreateUnorderedAccessView(impl_->view.Get(), nullptr, &impl_->view_uav));
    ok = ok &&
         SUCCEEDED(device->CreateShaderResourceView(impl_->view.Get(), nullptr, &impl_->view_srv));
    if (!ok) {
        if (out_error)
            *out_error = "failed to create GPU view builder resources";
        shutdown();
        return false;
    }
    impl_->initialized = true;
    return true;
}

void GpuViewBuilderDX11::shutdown() {
    impl_ = std::make_unique<Impl>();
}

bool GpuViewBuilderDX11::ready() const noexcept {
    return impl_->initialized;
}

ID3D11ShaderResourceView* GpuViewBuilderDX11::build(ID3D11DeviceContext* ctx,
                                                    ID3D11Buffer* const* candidates,
                                                    const uint32_t* sizes, uint32_t count,
                                                    uint32_t width, uint32_t height,
                                                    uint32_t vp_x, uint32_t vp_y) {
    if (!ctx || !impl_->initialized || (count && (!candidates || !sizes)) || !width || !height)
        return nullptr;
    uint32_t used = 0;
    for (uint32_t i = 0; i < count && used < kMaxCandidates; ++i) {
        if (!candidates[i] || sizes[i] < kMinBytes)
            continue;
        const D3D11_BOX box{0, 0, 0, std::min(sizes[i], kStride), 1, 1};
        ctx->CopySubresourceRegion(impl_->candidates.Get(), 0, used * kStride, 0, 0, candidates[i],
                                   0, &box);
        ++used;
    }
    const uint32_t preserve_shear = optical_sampler::off_axis_shear_active() ? 1u : 0u;
    const BuildConstants c{used, width, height, kStride, vp_x, vp_y, preserve_shear, 0u};
    ctx->UpdateSubresource(impl_->constants.Get(), 0, nullptr, &c, 0, 0);
    ID3D11ShaderResourceView* srvs[1] = {impl_->candidates_srv.Get()};
    ID3D11UnorderedAccessView* uavs[1] = {impl_->view_uav.Get()};
    ID3D11Buffer* cbs[1] = {impl_->constants.Get()};
    ctx->CSSetShader(impl_->cs.Get(), nullptr, 0);
    ctx->CSSetConstantBuffers(0, 1, cbs);
    ctx->CSSetShaderResources(0, 1, srvs);
    ctx->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
    ctx->Dispatch(1, 1, 1);
    ID3D11ShaderResourceView* null_srv[1] = {};
    ID3D11UnorderedAccessView* null_uav[1] = {};
    ctx->CSSetShaderResources(0, 1, null_srv);
    ctx->CSSetUnorderedAccessViews(0, 1, null_uav, nullptr);
    ctx->CSSetShader(nullptr, nullptr, 0);
    return impl_->view_srv.Get();
}

}
