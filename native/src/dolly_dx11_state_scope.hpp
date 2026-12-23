#pragma once
// Saves and restores exactly the DX11 context state a full-screen pass touches
// (shared by the Post-FX suite and the motion-blur accumulator). Do not wrap
// this header in a namespace named `dolly`.
#include <d3d11.h>

namespace dx11_state {

constexpr UINT kStateScopeSrvSlots = 8;
constexpr UINT kStateScopeSamplerSlots = 4;

class StateScope {
public:
    explicit StateScope(ID3D11DeviceContext* context) : context_(context) {
        context->IAGetPrimitiveTopology(&topology_);
        context->IAGetInputLayout(&layout_);
        context->IAGetVertexBuffers(0, 1, &vb_, &vb_stride_, &vb_offset_);
        context->IAGetIndexBuffer(&ib_, &ib_format_, &ib_offset_);
        context->VSGetShader(&vs_, nullptr, nullptr);
        context->VSGetConstantBuffers(0, 1, &vs_cb_);
        context->GSGetShader(&gs_, nullptr, nullptr);
        context->HSGetShader(&hs_, nullptr, nullptr);
        context->DSGetShader(&ds_, nullptr, nullptr);
        context->PSGetShader(&ps_, nullptr, nullptr);
        context->PSGetConstantBuffers(0, 1, &ps_cb_);
        context->PSGetShaderResources(0, kStateScopeSrvSlots, ps_srv_);
        context->PSGetSamplers(0, kStateScopeSamplerSlots, ps_samplers_);
        context->RSGetState(&raster_);
        viewport_count_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        context->RSGetViewports(&viewport_count_, viewports_);
        scissor_count_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        context->RSGetScissorRects(&scissor_count_, scissors_);
        context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs_, &dsv_);
        context->OMGetBlendState(&blend_, blend_factor_, &sample_mask_);
        context->OMGetDepthStencilState(&depth_, &stencil_ref_);
    }
    ~StateScope() {
        auto* c = context_;
        c->IASetPrimitiveTopology(topology_);
        c->IASetInputLayout(layout_);
        c->IASetVertexBuffers(0, 1, &vb_, &vb_stride_, &vb_offset_);
        c->IASetIndexBuffer(ib_, ib_format_, ib_offset_);
        c->VSSetShader(vs_, nullptr, 0);
        c->VSSetConstantBuffers(0, 1, &vs_cb_);
        c->GSSetShader(gs_, nullptr, 0);
        c->HSSetShader(hs_, nullptr, 0);
        c->DSSetShader(ds_, nullptr, 0);
        c->PSSetShader(ps_, nullptr, 0);
        c->PSSetConstantBuffers(0, 1, &ps_cb_);
        c->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs_, dsv_);
        c->PSSetShaderResources(0, kStateScopeSrvSlots, ps_srv_);
        c->PSSetSamplers(0, kStateScopeSamplerSlots, ps_samplers_);
        c->RSSetState(raster_);
        c->RSSetViewports(viewport_count_, viewports_);
        c->RSSetScissorRects(scissor_count_, scissors_);
        c->OMSetBlendState(blend_, blend_factor_, sample_mask_);
        c->OMSetDepthStencilState(depth_, stencil_ref_);
        release(layout_, vb_, ib_, vs_, vs_cb_, gs_, hs_, ds_, ps_, ps_cb_, raster_, dsv_, blend_,
                depth_);
        for (auto*& samp : ps_samplers_)
            release(samp);
        for (auto*& srv : ps_srv_)
            release(srv);
        for (auto*& rtv : rtvs_)
            release(rtv);
    }
    StateScope(const StateScope&) = delete;
    StateScope& operator=(const StateScope&) = delete;

private:
    template <typename... T> static void release(T*&... objects) {
        ((objects ? (objects->Release(), objects = nullptr) : nullptr), ...);
    }

    ID3D11DeviceContext* context_;
    D3D11_PRIMITIVE_TOPOLOGY topology_{};
    ID3D11InputLayout* layout_ = nullptr;
    ID3D11Buffer* vb_ = nullptr;
    UINT vb_stride_ = 0, vb_offset_ = 0;
    ID3D11Buffer* ib_ = nullptr;
    DXGI_FORMAT ib_format_{};
    UINT ib_offset_ = 0;
    ID3D11VertexShader* vs_ = nullptr;
    ID3D11Buffer* vs_cb_ = nullptr;
    ID3D11GeometryShader* gs_ = nullptr;
    ID3D11HullShader* hs_ = nullptr;
    ID3D11DomainShader* ds_ = nullptr;
    ID3D11PixelShader* ps_ = nullptr;
    ID3D11Buffer* ps_cb_ = nullptr;
    ID3D11ShaderResourceView* ps_srv_[kStateScopeSrvSlots] = {};
    ID3D11SamplerState* ps_samplers_[kStateScopeSamplerSlots] = {};
    ID3D11RasterizerState* raster_ = nullptr;
    UINT viewport_count_ = 0, scissor_count_ = 0;
    D3D11_VIEWPORT viewports_[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    D3D11_RECT scissors_[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
    ID3D11RenderTargetView* rtvs_[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv_ = nullptr;
    ID3D11BlendState* blend_ = nullptr;
    FLOAT blend_factor_[4] = {};
    UINT sample_mask_ = 0;
    ID3D11DepthStencilState* depth_ = nullptr;
    UINT stencil_ref_ = 0;
};

}
