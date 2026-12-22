#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "dolly_hdr_tap.hpp"

#include "dolly_depth_scene.hpp"
#include "dolly_depth_viewport.hpp"
#include "dolly_exr_writer.hpp"
#include "dolly_media.hpp"

#include <MinHook.h>
#include <d3d11.h>
#include <dxgi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace dolly::hdr_tap {
namespace {

template <class T> struct Com {
    T* p = nullptr;
    Com() = default;
    ~Com() { reset(); }
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    void reset(T* v = nullptr) noexcept {
        if (p) p->Release();
        p = v;
    }
    void assign_addref(T* v) noexcept {
        if (v == p) return;
        if (v) v->AddRef();
        if (p) p->Release();
        p = v;
    }
};

// Public ID3D11DeviceContext vtable indices (shared across Context..Context4):
//   8  = PSSetShaderResources
//   33 = OMSetRenderTargets
//   34 = OMSetRenderTargetsAndUnorderedAccessViews
//   67 = CSSetShaderResources
//   68 = CSSetUnorderedAccessViews
constexpr std::array<unsigned, 5> kTapSlots{8, 33, 34, 67, 68};

std::mutex gInstallMutex;
bool gHooksInstalled = false;
std::array<std::array<void*, 5>, 2> gOriginals{};
std::array<std::array<void*, 5>, 2> gTargets{};
std::atomic<ID3D11DeviceContext*> gImmediateCtx{nullptr};

std::atomic<bool> gRecordingArmed{false};
std::atomic<bool> gProbeArmed{false};
std::atomic<bool> gArmed{false};
std::atomic<std::uint32_t> gProbeTapMode{aov::kTapModeAuto};
std::atomic<bool> gProbeRequireProof{true};

// Fast-path per-frame guards so non-post-process calls exit with 1 atomic load.
std::atomic<bool> gHasSceneCandidate{false};
std::atomic<bool> gFrameTapsDone{false};

std::mutex gTapMutex;
bool gResizing = false;
bool gSessionProvenHdr = false;

struct SceneCandidate {
    Com<ID3D11Texture2D> tex;
    Com<ID3D11Texture2D> dsv_tex;
    D3D11_TEXTURE2D_DESC desc{};
    depth::DepthViewportRect vp{};
    std::uint64_t draws = 0;
    bool cleared = false;
};

struct FrameState {
    std::array<SceneCandidate, 8> candidates{};
    Com<ID3D11Texture2D> scene_tex;
    Com<ID3D11Texture2D> scene_dsv_tex;
    D3D11_TEXTURE2D_DESC scene_desc{};
    depth::DepthViewportRect scene_vp{};
    std::uint64_t scene_draws = 0;
    bool scene_cleared = false;

    bool tap_a_captured = false;
    std::uint32_t tap_a_w = 0;
    std::uint32_t tap_a_h = 0;

    Com<ID3D11Texture2D> resolved_tex;
    D3D11_TEXTURE2D_DESC resolved_desc{};
    depth::DepthViewportRect resolved_vp{};
    bool tap_b_captured = false;
    std::uint32_t tap_b_w = 0;
    std::uint32_t tap_b_h = 0;

    void clear_per_frame() noexcept {
        for (auto& c : candidates) {
            c.tex.reset();
            c.dsv_tex.reset();
            c.desc = {};
            c.vp = {};
            c.draws = 0;
            c.cleared = false;
        }
        scene_tex.reset();
        scene_dsv_tex.reset();
        scene_desc = {};
        scene_vp = {};
        scene_draws = 0;
        scene_cleared = false;
        tap_a_captured = false;
        tap_a_w = 0;
        tap_a_h = 0;
        resolved_tex.reset();
        resolved_desc = {};
        resolved_vp = {};
        tap_b_captured = false;
        tap_b_w = 0;
        tap_b_h = 0;
        gHasSceneCandidate.store(false, std::memory_order_release);
        gFrameTapsDone.store(false, std::memory_order_release);
    }

    void promote_best_candidate_locked() noexcept {
        const SceneCandidate* best = nullptr;
        for (const auto& c : candidates) {
            if (!c.tex.p || c.draws == 0) continue;
            if (!best || c.draws > best->draws) {
                best = &c;
            }
        }
        if (!best) return;
        scene_tex.assign_addref(best->tex.p);
        scene_dsv_tex.assign_addref(best->dsv_tex.p);
        scene_desc = best->desc;
        scene_vp = best->vp;
        scene_draws = best->draws;
        scene_cleared = best->cleared;
    }
};

struct GpuBuffers {
    Com<ID3D11Texture2D> tap_a;
    std::uint32_t tap_a_w = 0, tap_a_h = 0;

    Com<ID3D11Texture2D> tap_b;
    std::uint32_t tap_b_w = 0, tap_b_h = 0;

    Com<ID3D11Texture2D> msaa_resolve;
    std::uint32_t msaa_w = 0, msaa_h = 0;

    Com<ID3D11Texture2D> staging;
    std::uint32_t staging_w = 0, staging_h = 0;

    void release_all() noexcept {
        tap_a.reset();
        tap_a_w = tap_a_h = 0;
        tap_b.reset();
        tap_b_w = tap_b_h = 0;
        msaa_resolve.reset();
        msaa_w = msaa_h = 0;
        staging.reset();
        staging_w = staging_h = 0;
    }
};

FrameState gFrame;
GpuBuffers gGpu;
StatusSnapshot gStatus{};

void update_armed_flag() noexcept {
    const bool armed = gRecordingArmed.load(std::memory_order_acquire) ||
                       gProbeArmed.load(std::memory_order_acquire);
    gArmed.store(armed, std::memory_order_release);
    if (!armed) {
        std::lock_guard<std::mutex> lock(gTapMutex);
        gStatus.tap_state = aov::kTapStateIdle;
    } else {
        std::lock_guard<std::mutex> lock(gTapMutex);
        if (gStatus.tap_state == aov::kTapStateIdle) {
            gStatus.tap_state = aov::kTapStateArmed;
        }
    }
}

void set_status_message_locked(const char* text) noexcept {
    std::snprintf(gStatus.message, sizeof(gStatus.message), "%s", text ? text : "");
}

ID3D11Texture2D* view_to_tex2d(ID3D11View* view) noexcept {
    if (!view) return nullptr;
    ID3D11Resource* res = nullptr;
    view->GetResource(&res);
    if (!res) return nullptr;
    ID3D11Texture2D* tex = nullptr;
    const HRESULT hr = res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex));
    res->Release();
    return SUCCEEDED(hr) ? tex : nullptr;
}

bool is_scene_hdr_tex_format(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_R16G16B16A16_FLOAT || fmt == DXGI_FORMAT_R16G16B16A16_TYPELESS;
}

bool is_scene_hdr_rtv(ID3D11RenderTargetView* rtv, const D3D11_TEXTURE2D_DESC& tex_desc) noexcept {
    if (!is_scene_hdr_tex_format(tex_desc.Format)) return false;
    if (tex_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) return true;
    if (!rtv) return false;
    D3D11_RENDER_TARGET_VIEW_DESC vd{};
    rtv->GetDesc(&vd);
    return vd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

bool is_scene_hdr_uav(ID3D11UnorderedAccessView* uav, const D3D11_TEXTURE2D_DESC& tex_desc) noexcept {
    if (!is_scene_hdr_tex_format(tex_desc.Format)) return false;
    if (tex_desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) return true;
    if (!uav) return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC vd{};
    uav->GetDesc(&vd);
    return vd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

bool is_sdr_output_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            return true;
        default:
            return false;
    }
}

depth::DepthViewportRect current_viewport_for_texture(ID3D11DeviceContext* ctx,
                                                    std::uint32_t tex_w,
                                                    std::uint32_t tex_h) noexcept {
    D3D11_VIEWPORT vp{};
    UINT count = 1;
    ctx->RSGetViewports(&count, &vp);
    if (count == 1 && vp.Width >= 1.0f && vp.Height >= 1.0f && vp.TopLeftX >= 0.0f &&
        vp.TopLeftY >= 0.0f) {
        const auto x = static_cast<std::uint32_t>(std::lround(vp.TopLeftX));
        const auto y = static_cast<std::uint32_t>(std::lround(vp.TopLeftY));
        const auto w = static_cast<std::uint32_t>(std::lround(vp.Width));
        const auto h = static_cast<std::uint32_t>(std::lround(vp.Height));
        if (w > 0 && h > 0 && x + w <= tex_w && y + h <= tex_h) {
            depth::DepthViewportRect rect{};
            rect.vp_x = x;
            rect.vp_y = y;
            rect.vp_w = w;
            rect.vp_h = h;
            rect.tex_w = tex_w;
            rect.tex_h = tex_h;
            return rect;
        }
    }
    return depth::DepthViewportRect::full(tex_w, tex_h);
}

bool ensure_default_rgba16f(ID3D11Device* device,
                            Com<ID3D11Texture2D>& target,
                            std::uint32_t& cur_w,
                            std::uint32_t& cur_h,
                            std::uint32_t w,
                            std::uint32_t h) noexcept {
    if (!device || w == 0 || h == 0) return false;
    if (target.p && cur_w == w && cur_h == h) return true;
    target.reset();
    cur_w = cur_h = 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &tex)) || !tex) {
        return false;
    }
    target.reset(tex);
    cur_w = w;
    cur_h = h;
    return true;
}

bool ensure_staging_rgba16f(ID3D11Device* device, std::uint32_t w, std::uint32_t h) noexcept {
    if (!device || w == 0 || h == 0) return false;
    if (gGpu.staging.p && gGpu.staging_w == w && gGpu.staging_h == h) return true;
    gGpu.staging.reset();
    gGpu.staging_w = gGpu.staging_h = 0;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &tex)) || !tex) {
        return false;
    }
    gGpu.staging.reset(tex);
    gGpu.staging_w = w;
    gGpu.staging_h = h;
    return true;
}

bool copy_subrect_to_tap_locked(ID3D11DeviceContext* ctx,
                                ID3D11Texture2D* src,
                                const D3D11_TEXTURE2D_DESC& src_desc,
                                const depth::DepthViewportRect& vp,
                                Com<ID3D11Texture2D>& dst,
                                std::uint32_t& dst_w,
                                std::uint32_t& dst_h) noexcept {
    if (!ctx || !src || vp.vp_w == 0 || vp.vp_h == 0) return false;
    ID3D11Device* device = nullptr;
    ctx->GetDevice(&device);
    if (!device) return false;

    const bool ok_dst = ensure_default_rgba16f(device, dst, dst_w, dst_h, vp.vp_w, vp.vp_h);
    if (!ok_dst) {
        device->Release();
        return false;
    }

    ID3D11Texture2D* copy_source = src;
    if (src_desc.SampleDesc.Count > 1) {
        if (!ensure_default_rgba16f(device, gGpu.msaa_resolve, gGpu.msaa_w, gGpu.msaa_h,
                                    src_desc.Width, src_desc.Height)) {
            device->Release();
            return false;
        }
        ctx->ResolveSubresource(gGpu.msaa_resolve.p, 0, src, 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
        copy_source = gGpu.msaa_resolve.p;
    }
    device->Release();

    D3D11_BOX box{};
    box.left = vp.vp_x;
    box.top = vp.vp_y;
    box.front = 0;
    box.right = vp.vp_x + vp.vp_w;
    box.bottom = vp.vp_y + vp.vp_h;
    box.back = 1;
    ctx->CopySubresourceRegion(dst.p, 0, 0, 0, 0, copy_source, 0, &box);
    return true;
}

bool scene_dsv_currently_bound(ID3D11DeviceContext* ctx, ID3D11Texture2D* scene_dsv_tex) noexcept {
    if (!ctx || !scene_dsv_tex) return false;
    ID3D11DepthStencilView* dsv = nullptr;
    ctx->OMGetRenderTargets(0, nullptr, &dsv);
    if (!dsv) return false;
    ID3D11Texture2D* cur = view_to_tex2d(dsv);
    dsv->Release();
    const bool match = (cur == scene_dsv_tex);
    if (cur) cur->Release();
    return match;
}

void maybe_latch_resolved_target_from_om_locked(ID3D11DeviceContext* ctx) noexcept {
    if (!gFrame.tap_a_captured || gFrame.tap_b_captured || gFrame.resolved_tex.p) return;
    ID3D11RenderTargetView* rtv = nullptr;
    ctx->OMGetRenderTargets(1, &rtv, nullptr);
    if (!rtv) return;
    ID3D11Texture2D* tex = view_to_tex2d(rtv);
    if (tex && tex != gFrame.scene_tex.p) {
        D3D11_TEXTURE2D_DESC desc{};
        tex->GetDesc(&desc);
        if (is_scene_hdr_rtv(rtv, desc) && desc.SampleDesc.Count == 1 &&
            desc.Width >= gFrame.tap_a_w && desc.Height >= gFrame.tap_a_h) {
            gFrame.resolved_tex.assign_addref(tex);
            gFrame.resolved_desc = desc;
            gFrame.resolved_vp = current_viewport_for_texture(ctx, desc.Width, desc.Height);
        }
    }
    if (tex) tex->Release();
    rtv->Release();
}

void latch_tap_a_locked(ID3D11DeviceContext* ctx) noexcept {
    if (gResizing || gFrame.tap_a_captured || gFrame.scene_cleared || !gFrame.scene_tex.p ||
        gFrame.scene_draws == 0) {
        return;
    }
    if (copy_subrect_to_tap_locked(ctx, gFrame.scene_tex.p, gFrame.scene_desc, gFrame.scene_vp,
                                   gGpu.tap_a, gGpu.tap_a_w, gGpu.tap_a_h)) {
        gFrame.tap_a_captured = true;
        gFrame.tap_a_w = gGpu.tap_a_w;
        gFrame.tap_a_h = gGpu.tap_a_h;
        ++gStatus.tap_a_count;
        maybe_latch_resolved_target_from_om_locked(ctx);
    }
}

void latch_tap_b_locked(ID3D11DeviceContext* ctx) noexcept {
    if (gResizing || gFrame.tap_b_captured || !gFrame.resolved_tex.p) return;
    if (copy_subrect_to_tap_locked(ctx, gFrame.resolved_tex.p, gFrame.resolved_desc,
                                   gFrame.resolved_vp, gGpu.tap_b, gGpu.tap_b_w, gGpu.tap_b_h)) {
        gFrame.tap_b_captured = true;
        gFrame.tap_b_w = gGpu.tap_b_w;
        gFrame.tap_b_h = gGpu.tap_b_h;
        ++gStatus.tap_b_count;
        gFrameTapsDone.store(true, std::memory_order_release);
    }
}

void inspect_srv_views_for_tap(ID3D11DeviceContext* ctx,
                               UINT num_views,
                               ID3D11ShaderResourceView* const* views) noexcept {
    if (!ctx || !views || num_views == 0) return;
    if (!gArmed.load(std::memory_order_relaxed)) return;
    if (!gHasSceneCandidate.load(std::memory_order_acquire)) return;
    if (gFrameTapsDone.load(std::memory_order_acquire)) return;
    if (ctx != gImmediateCtx.load(std::memory_order_relaxed)) return;

    std::lock_guard<std::mutex> lock(gTapMutex);
    if (gResizing || !gFrame.scene_tex.p) return;

    const UINT limit = std::min<UINT>(num_views, 32u);
    for (UINT i = 0; i < limit; ++i) {
        if (!views[i]) continue;
        ID3D11Texture2D* tex = view_to_tex2d(views[i]);
        if (!tex) continue;

        if (!gFrame.tap_a_captured && tex == gFrame.scene_tex.p) {
            // Only tap once scene geometry finished and unbound the scene DSV.
            if (!scene_dsv_currently_bound(ctx, gFrame.scene_dsv_tex.p)) {
                latch_tap_a_locked(ctx);
            }
        } else if (gFrame.tap_a_captured && !gFrame.tap_b_captured && gFrame.resolved_tex.p &&
                   tex == gFrame.resolved_tex.p) {
            latch_tap_b_locked(ctx);
        }
        tex->Release();
        if (gFrame.tap_a_captured && gFrame.tap_b_captured) break;
    }
}

void inspect_om_bind_for_tap(ID3D11DeviceContext* ctx,
                             UINT num_views,
                             ID3D11RenderTargetView* const* rtvs,
                             ID3D11DepthStencilView* dsv,
                             UINT num_uavs,
                             ID3D11UnorderedAccessView* const* uavs) noexcept {
    if (!ctx) return;
    if (!gArmed.load(std::memory_order_relaxed)) return;
    if (!gHasSceneCandidate.load(std::memory_order_acquire)) return;
    if (gFrameTapsDone.load(std::memory_order_acquire)) return;
    if (ctx != gImmediateCtx.load(std::memory_order_relaxed)) return;

    std::lock_guard<std::mutex> lock(gTapMutex);
    if (gResizing || !gFrame.scene_tex.p) return;

    // Handle the reverse DX11 bind order where PSSetShaderResources(scene_tex)
    // ran before OMSetRenderTargets unbound the scene DSV.
    if (!gFrame.tap_a_captured && gFrame.scene_draws > 0 && !gFrame.scene_cleared) {
        bool dsv_is_scene = false;
        if (dsv && gFrame.scene_dsv_tex.p) {
            ID3D11Texture2D* dsv_tex = view_to_tex2d(dsv);
            dsv_is_scene = (dsv_tex == gFrame.scene_dsv_tex.p);
            if (dsv_tex) dsv_tex->Release();
        }
        bool rtv0_is_scene = false;
        if (rtvs && num_views > 0 && rtvs[0]) {
            ID3D11Texture2D* rtv_tex = view_to_tex2d(rtvs[0]);
            rtv0_is_scene = (rtv_tex == gFrame.scene_tex.p);
            if (rtv_tex) rtv_tex->Release();
        }
        if (!dsv_is_scene && !rtv0_is_scene) {
            ID3D11ShaderResourceView* bound[16]{};
            ctx->PSGetShaderResources(0, 16, bound);
            bool scene_in_srv = false;
            for (auto* srv : bound) {
                if (!srv) continue;
                ID3D11Texture2D* t = view_to_tex2d(srv);
                if (t == gFrame.scene_tex.p) scene_in_srv = true;
                if (t) t->Release();
                srv->Release();
            }
            if (scene_in_srv) {
                latch_tap_a_locked(ctx);
            }
        }
    }

    // If Tap A already fired and we have not yet spotted a resolved post-TAA RGBA16F
    // output target, check newly bound RTV0 or UAVs.
    if (gFrame.tap_a_captured && !gFrame.tap_b_captured) {
        if (!gFrame.resolved_tex.p) {
            if (rtvs && num_views > 0 && rtvs[0]) {
                ID3D11Texture2D* tex = view_to_tex2d(rtvs[0]);
                if (tex) {
                    if (tex != gFrame.scene_tex.p) {
                        D3D11_TEXTURE2D_DESC desc{};
                        tex->GetDesc(&desc);
                        if (is_scene_hdr_rtv(rtvs[0], desc) && desc.SampleDesc.Count == 1 &&
                            desc.Width >= gFrame.tap_a_w && desc.Height >= gFrame.tap_a_h) {
                            gFrame.resolved_tex.assign_addref(tex);
                            gFrame.resolved_desc = desc;
                            gFrame.resolved_vp =
                                current_viewport_for_texture(ctx, desc.Width, desc.Height);
                        }
                    }
                    tex->Release();
                }
            }
            if (!gFrame.resolved_tex.p && uavs && num_uavs > 0) {
                const UINT ulimit = std::min<UINT>(num_uavs, 8u);
                for (UINT i = 0; i < ulimit; ++i) {
                    if (!uavs[i]) continue;
                    ID3D11Texture2D* tex = view_to_tex2d(uavs[i]);
                    if (!tex) continue;
                    if (tex != gFrame.scene_tex.p) {
                        D3D11_TEXTURE2D_DESC desc{};
                        tex->GetDesc(&desc);
                        if (is_scene_hdr_uav(uavs[i], desc) && desc.SampleDesc.Count == 1 &&
                            desc.Width >= gFrame.tap_a_w && desc.Height >= gFrame.tap_a_h) {
                            gFrame.resolved_tex.assign_addref(tex);
                            gFrame.resolved_desc = desc;
                            gFrame.resolved_vp =
                                current_viewport_for_texture(ctx, desc.Width, desc.Height);
                            tex->Release();
                            break;
                        }
                    }
                    tex->Release();
                }
            }
        } else if (rtvs && num_views > 0 && rtvs[0]) {
            // If engine binds a smaller-res bloom RT or 8-bit/10-bit tonemap RT after
            // writing resolved_tex, latch Tap B now before bloom/tonemap overwrites it.
            ID3D11Texture2D* tex = view_to_tex2d(rtvs[0]);
            if (tex) {
                if (tex != gFrame.resolved_tex.p) {
                    D3D11_TEXTURE2D_DESC desc{};
                    tex->GetDesc(&desc);
                    const bool smaller_bloom =
                        desc.Width < gFrame.resolved_desc.Width || desc.Height < gFrame.resolved_desc.Height;
                    if (is_sdr_output_format(desc.Format) || smaller_bloom) {
                        latch_tap_b_locked(ctx);
                    }
                }
                tex->Release();
            }
        }
    }
    (void)dsv;
}

template <unsigned I>
void STDMETHODCALLTYPE hook_ps_set_srvs(ID3D11DeviceContext* c,
                                        UINT start_slot,
                                        UINT num_views,
                                        ID3D11ShaderResourceView* const* views) {
    inspect_srv_views_for_tap(c, num_views, views);
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT,
                                        ID3D11ShaderResourceView* const*);
    reinterpret_cast<Fn>(gOriginals[I][0])(c, start_slot, num_views, views);
}

template <unsigned I>
void STDMETHODCALLTYPE hook_om_set_rts(ID3D11DeviceContext* c,
                                       UINT num_views,
                                       ID3D11RenderTargetView* const* rtvs,
                                       ID3D11DepthStencilView* dsv) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT,
                                        ID3D11RenderTargetView* const*, ID3D11DepthStencilView*);
    reinterpret_cast<Fn>(gOriginals[I][1])(c, num_views, rtvs, dsv);
    inspect_om_bind_for_tap(c, num_views, rtvs, dsv, 0, nullptr);
}

template <unsigned I>
void STDMETHODCALLTYPE hook_om_set_rts_uavs(ID3D11DeviceContext* c,
                                            UINT num_rtvs,
                                            ID3D11RenderTargetView* const* rtvs,
                                            ID3D11DepthStencilView* dsv,
                                            UINT uav_start,
                                            UINT num_uavs,
                                            ID3D11UnorderedAccessView* const* uavs,
                                            const UINT* initial_counts) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT,
                                        ID3D11RenderTargetView* const*, ID3D11DepthStencilView*,
                                        UINT, UINT, ID3D11UnorderedAccessView* const*, const UINT*);
    reinterpret_cast<Fn>(gOriginals[I][2])(c, num_rtvs, rtvs, dsv, uav_start, num_uavs, uavs,
                                           initial_counts);
    inspect_om_bind_for_tap(c, num_rtvs, rtvs, dsv, num_uavs, uavs);
}

template <unsigned I>
void STDMETHODCALLTYPE hook_cs_set_srvs(ID3D11DeviceContext* c,
                                        UINT start_slot,
                                        UINT num_views,
                                        ID3D11ShaderResourceView* const* views) {
    inspect_srv_views_for_tap(c, num_views, views);
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT,
                                        ID3D11ShaderResourceView* const*);
    reinterpret_cast<Fn>(gOriginals[I][3])(c, start_slot, num_views, views);
}

template <unsigned I>
void STDMETHODCALLTYPE hook_cs_set_uavs(ID3D11DeviceContext* c,
                                        UINT start_slot,
                                        UINT num_uavs,
                                        ID3D11UnorderedAccessView* const* uavs,
                                        const UINT* initial_counts) {
    if (c && gArmed.load(std::memory_order_relaxed) &&
        gHasSceneCandidate.load(std::memory_order_acquire) &&
        !gFrameTapsDone.load(std::memory_order_acquire) &&
        c == gImmediateCtx.load(std::memory_order_relaxed) && uavs && num_uavs > 0) {
        std::lock_guard<std::mutex> lock(gTapMutex);
        if (!gResizing && gFrame.scene_tex.p) {
            const UINT ulimit = std::min<UINT>(num_uavs, 8u);
            for (UINT i = 0; i < ulimit; ++i) {
                if (!uavs[i]) continue;
                ID3D11Texture2D* tex = view_to_tex2d(uavs[i]);
                if (!tex) continue;
                if (!gFrame.tap_a_captured && tex == gFrame.scene_tex.p &&
                    !scene_dsv_currently_bound(c, gFrame.scene_dsv_tex.p)) {
                    // In-place compute post-process about to overwrite scene_tex: tap before CS runs.
                    latch_tap_a_locked(c);
                } else if (gFrame.tap_a_captured && !gFrame.tap_b_captured &&
                           !gFrame.resolved_tex.p && tex != gFrame.scene_tex.p) {
                    D3D11_TEXTURE2D_DESC desc{};
                    tex->GetDesc(&desc);
                    if (is_scene_hdr_uav(uavs[i], desc) && desc.SampleDesc.Count == 1 &&
                        desc.Width >= gFrame.tap_a_w && desc.Height >= gFrame.tap_a_h) {
                        gFrame.resolved_tex.assign_addref(tex);
                        gFrame.resolved_desc = desc;
                        gFrame.resolved_vp =
                            depth::DepthViewportRect::full(desc.Width, desc.Height);
                    }
                }
                tex->Release();
            }
        }
    }
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT,
                                        ID3D11UnorderedAccessView* const*, const UINT*);
    reinterpret_cast<Fn>(gOriginals[I][4])(c, start_slot, num_uavs, uavs, initial_counts);
}

template <unsigned I> std::array<void*, 5> tap_detours() {
    return {
        reinterpret_cast<void*>(&hook_ps_set_srvs<I>),
        reinterpret_cast<void*>(&hook_om_set_rts<I>),
        reinterpret_cast<void*>(&hook_om_set_rts_uavs<I>),
        reinterpret_cast<void*>(&hook_cs_set_srvs<I>),
        reinterpret_cast<void*>(&hook_cs_set_uavs<I>),
    };
}

}  // namespace

bool install_hooks(ID3D11Device* device, ID3D11DeviceContext* immediate) noexcept {
    if (!device || !immediate || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
        return false;
    }
    ID3D11DeviceContext* deferred = nullptr;
    if (FAILED(device->CreateDeferredContext(0, &deferred)) || !deferred) {
        return false;
    }
    gImmediateCtx.store(immediate, std::memory_order_release);
    std::array<std::array<void*, 5>, 2> found{};
    auto** a = *reinterpret_cast<void***>(immediate);
    auto** b = *reinterpret_cast<void***>(deferred);
    for (std::size_t m = 0; m < kTapSlots.size(); ++m) {
        found[0][m] = a[kTapSlots[m]];
        found[1][m] = b[kTapSlots[m]];
    }
    deferred->Release();
    try {
        std::lock_guard<std::mutex> lock(gInstallMutex);
        if (gHooksInstalled) {
            return found == gTargets;
        }
        const auto init = MH_Initialize();
        if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
            return false;
        }
        const std::array<std::array<void*, 5>, 2> callbacks{tap_detours<0>(), tap_detours<1>()};
        std::vector<void*> created;
        created.reserve(10);
        auto rollback = [&]() {
            for (void* t : created) {
                MH_DisableHook(t);
                MH_RemoveHook(t);
            }
        };
        for (unsigned i = 0; i < 2; ++i) {
            for (std::size_t m = 0; m < kTapSlots.size(); ++m) {
                if (i && found[i][m] == found[0][m]) {
                    gOriginals[i][m] = gOriginals[0][m];
                    continue;
                }
                if (MH_CreateHook(found[i][m], callbacks[i][m], &gOriginals[i][m]) != MH_OK) {
                    rollback();
                    return false;
                }
                created.push_back(found[i][m]);
            }
        }
        for (void* t : created) {
            if (MH_EnableHook(t) != MH_OK) {
                rollback();
                return false;
            }
        }
        gTargets = found;
        gHooksInstalled = true;
        {
            std::lock_guard<std::mutex> tlock(gTapMutex);
            gStatus.hooks_installed = true;
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool is_armed() noexcept {
    return gArmed.load(std::memory_order_relaxed);
}

void set_recording_armed(bool armed) noexcept {
    gRecordingArmed.store(armed, std::memory_order_release);
    update_armed_flag();
}

void set_probe_armed(bool armed, std::uint32_t tap_mode, bool require_hdr_proof) noexcept {
    gProbeTapMode.store(tap_mode <= aov::kTapModeMax ? tap_mode : aov::kTapModeAuto,
                        std::memory_order_release);
    gProbeRequireProof.store(require_hdr_proof, std::memory_order_release);
    gProbeArmed.store(armed, std::memory_order_release);
    update_armed_flag();
}

bool probe_armed() noexcept {
    return gProbeArmed.load(std::memory_order_acquire);
}

std::uint32_t probe_tap_mode() noexcept {
    return gProbeTapMode.load(std::memory_order_acquire);
}

bool probe_require_hdr_proof() noexcept {
    return gProbeRequireProof.load(std::memory_order_acquire);
}

void observe_scene_draw(ID3D11DeviceContext* context) noexcept {
    if (!context || !gArmed.load(std::memory_order_relaxed)) return;
    if (gFrameTapsDone.load(std::memory_order_acquire)) return;
    try {
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        context->OMGetRenderTargets(1, &rtv, &dsv);
        if (!dsv || !rtv) {
            if (dsv) dsv->Release();
            if (rtv) rtv->Release();
            return;
        }
        ID3D11Texture2D* dsv_tex = view_to_tex2d(dsv);
        dsv->Release();
        if (!dsv_tex) {
            rtv->Release();
            return;
        }
        D3D11_TEXTURE2D_DESC dsv_desc{};
        dsv_tex->GetDesc(&dsv_desc);
        char name[160]{};
        UINT name_sz = sizeof(name) - 1;
        const bool named =
            SUCCEEDED(dsv_tex->GetPrivateData(WKPDID_D3DDebugObjectName, &name_sz, name));
        name[159] = 0;
        if (!named || !depth::scene_target_name(name, dsv_desc.Width, dsv_desc.Height)) {
            dsv_tex->Release();
            rtv->Release();
            return;
        }

        ID3D11Texture2D* color_tex = view_to_tex2d(rtv);
        if (!color_tex) {
            rtv->Release();
            dsv_tex->Release();
            return;
        }
        D3D11_TEXTURE2D_DESC color_desc{};
        color_tex->GetDesc(&color_desc);
        const bool is_hdr = is_scene_hdr_rtv(rtv, color_desc);
        rtv->Release();
        if (!is_hdr || color_desc.Width != dsv_desc.Width || color_desc.Height != dsv_desc.Height) {
            color_tex->Release();
            dsv_tex->Release();
            return;
        }

        const auto vp = current_viewport_for_texture(context, color_desc.Width, color_desc.Height);
        {
            std::lock_guard<std::mutex> lock(gTapMutex);
            if (!gResizing && !gFrame.tap_a_captured) {
                bool updated = false;
                for (auto& cand : gFrame.candidates) {
                    if (cand.tex.p == color_tex) {
                        ++cand.draws;
                        cand.vp = vp;
                        cand.cleared = false;
                        updated = true;
                        break;
                    }
                }
                if (!updated) {
                    SceneCandidate* slot = nullptr;
                    for (auto& cand : gFrame.candidates) {
                        if (!cand.tex.p) {
                            slot = &cand;
                            break;
                        }
                        if (!slot || cand.draws < slot->draws) {
                            slot = &cand;
                        }
                    }
                    if (slot && (!slot->tex.p || slot->draws <= 1)) {
                        slot->tex.assign_addref(color_tex);
                        slot->dsv_tex.assign_addref(dsv_tex);
                        slot->desc = color_desc;
                        slot->vp = vp;
                        slot->draws = 1;
                        slot->cleared = false;
                    }
                }
                gFrame.promote_best_candidate_locked();
                if (gFrame.scene_tex.p) {
                    gHasSceneCandidate.store(true, std::memory_order_release);
                }
                ++gStatus.scene_color_draws;
            }
        }
        color_tex->Release();
        dsv_tex->Release();
    } catch (...) {
    }
}

void observe_clear_rt(ID3D11DeviceContext* context, ID3D11RenderTargetView* view) noexcept {
    if (!context || !view || !gArmed.load(std::memory_order_relaxed)) return;
    if (!gHasSceneCandidate.load(std::memory_order_acquire)) return;
    if (gFrameTapsDone.load(std::memory_order_acquire)) return;
    if (context != gImmediateCtx.load(std::memory_order_relaxed)) return;
    try {
        ID3D11Texture2D* tex = view_to_tex2d(view);
        if (!tex) return;
        {
            std::lock_guard<std::mutex> lock(gTapMutex);
            if (!gResizing) {
                if (!gFrame.tap_a_captured && gFrame.scene_tex.p == tex) {
                    if (gFrame.scene_draws > 0 && !gFrame.scene_cleared) {
                        latch_tap_a_locked(context);
                    }
                    gFrame.scene_cleared = true;
                } else if (gFrame.tap_a_captured && !gFrame.tap_b_captured &&
                           gFrame.resolved_tex.p == tex) {
                    latch_tap_b_locked(context);
                }
                for (auto& cand : gFrame.candidates) {
                    if (cand.tex.p == tex) {
                        cand.cleared = true;
                    }
                }
            }
        }
        tex->Release();
    } catch (...) {
    }
}

ProofStats analyze_rgba16f_proof(const std::uint16_t* rgba16f,
                                 std::uint32_t width,
                                 std::uint32_t height,
                                 bool session_already_proven) noexcept {
    ProofStats stats{};
    if (!rgba16f || width == 0 || height == 0) return stats;
    const std::size_t npix = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    std::size_t gt_one = 0;
    std::size_t non_finite = 0;
    float max_lum = 0.0f;
    for (std::size_t i = 0; i < npix; ++i) {
        const float r = exr::half_to_float(rgba16f[i * 4 + 0]);
        const float g = exr::half_to_float(rgba16f[i * 4 + 1]);
        const float b = exr::half_to_float(rgba16f[i * 4 + 2]);
        if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
            ++non_finite;
            continue;
        }
        const float peak = std::max(r, std::max(g, b));
        if (peak > max_lum) max_lum = peak;
        if (peak > 1.001f) ++gt_one;
    }
    stats.max_luminance = max_lum;
    stats.fraction_gt_one = npix > 0 ? static_cast<float>(gt_one) / static_cast<float>(npix) : 0.0f;
    stats.has_non_finite = (non_finite > 0);
    // Reject frames with non-finite radiance (NaN/Inf) so corrupted buffers never pass HDR proof.
    stats.proven_hdr = !stats.has_non_finite && (max_lum > 1.001f || session_already_proven);
    return stats;
}

bool consume_frame(ID3D11Device* device,
                   ID3D11DeviceContext* immediate,
                   std::uint32_t tap_mode,
                   bool require_hdr_proof,
                   CapturedFrame& out) noexcept {
    out = CapturedFrame{};
    if (!device || !immediate) return false;

    std::uint32_t sel_w = 0, sel_h = 0;
    TapPoint sel_point = TapPoint::None;
    bool session_proven_before = false;
    {
        std::lock_guard<std::mutex> lock(gTapMutex);
        auto finish_frame = [&]() noexcept { gFrame.clear_per_frame(); };

        if (gResizing) {
            finish_frame();
            return false;
        }

        // Defensive fallback: if scene geometry drew into RGBA16F and was never
        // cleared/overwritten by a post-process SRV read (e.g. direct single-pass
        // draw), still fail-closed if cleared, else tap before Present finishes.
        if (!gFrame.tap_a_captured && gFrame.scene_tex.p && gFrame.scene_draws > 0 &&
            !gFrame.scene_cleared && !scene_dsv_currently_bound(immediate, gFrame.scene_dsv_tex.p)) {
            latch_tap_a_locked(immediate);
        }

        ID3D11Texture2D* selected = nullptr;
        const bool prefer_b = (tap_mode != aov::kTapModeTapAOnly);
        if (prefer_b && gFrame.tap_b_captured && gGpu.tap_b.p) {
            selected = gGpu.tap_b.p;
            sel_w = gFrame.tap_b_w;
            sel_h = gFrame.tap_b_h;
            sel_point = TapPoint::TapB;
        } else if (gFrame.tap_a_captured && gGpu.tap_a.p) {
            selected = gGpu.tap_a.p;
            sel_w = gFrame.tap_a_w;
            sel_h = gFrame.tap_a_h;
            sel_point = TapPoint::TapA;
        }

        if (!selected || sel_w == 0 || sel_h == 0) {
            gStatus.tap_state = aov::kTapStateMissed;
            gStatus.tap_point = 0;
            set_status_message_locked("Pre-tonemap RGBA16F scene tap missed this frame.");
            finish_frame();
            return false;
        }

        if (!ensure_staging_rgba16f(device, sel_w, sel_h)) {
            gStatus.tap_state = aov::kTapStateMissed;
            set_status_message_locked("Could not allocate RGBA16F HDR staging readback texture.");
            finish_frame();
            return false;
        }

        immediate->CopyResource(gGpu.staging.p, selected);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(immediate->Map(gGpu.staging.p, 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) {
            gStatus.tap_state = aov::kTapStateMissed;
            set_status_message_locked("Could not map RGBA16F HDR staging readback texture.");
            finish_frame();
            return false;
        }

        const std::size_t row_bytes = static_cast<std::size_t>(sel_w) * 8u;
        if (mapped.RowPitch < row_bytes) {
            immediate->Unmap(gGpu.staging.p, 0);
            gStatus.tap_state = aov::kTapStateMissed;
            set_status_message_locked("Invalid RGBA16F staging row pitch.");
            finish_frame();
            return false;
        }

        out.width = sel_w;
        out.height = sel_h;
        out.format = static_cast<std::uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
        out.tap_point = sel_point;
        out.rgba16f.resize(static_cast<std::size_t>(sel_w) * static_cast<std::size_t>(sel_h) * 4u);
        auto* dst_bytes = reinterpret_cast<std::uint8_t*>(out.rgba16f.data());
        const auto* src_bytes = static_cast<const std::uint8_t*>(mapped.pData);
        for (std::uint32_t y = 0; y < sel_h; ++y) {
            std::memcpy(dst_bytes + static_cast<std::size_t>(y) * row_bytes,
                        src_bytes + static_cast<std::size_t>(y) * mapped.RowPitch, row_bytes);
        }
        immediate->Unmap(gGpu.staging.p, 0);
        session_proven_before = gSessionProvenHdr;
        finish_frame();
    }

    // Run CPU HDR radiance scan outside gTapMutex so media_worker_tick and
    // render threads are never blocked during full-frame pixel analysis.
    out.proof = analyze_rgba16f_proof(out.rgba16f.data(), sel_w, sel_h, session_proven_before);

    std::lock_guard<std::mutex> lock(gTapMutex);
    if (out.proof.max_luminance > 1.001f && !out.proof.has_non_finite) {
        gSessionProvenHdr = true;
    }

    gStatus.tap_width = sel_w;
    gStatus.tap_height = sel_h;
    gStatus.tap_format = out.format;
    gStatus.tap_point = static_cast<std::uint32_t>(sel_point);
    gStatus.max_luminance = out.proof.max_luminance;
    gStatus.fraction_gt_one = out.proof.fraction_gt_one;
    gStatus.has_non_finite = out.proof.has_non_finite;
    gStatus.proven_hdr = out.proof.proven_hdr;

    if (require_hdr_proof && !out.proof.proven_hdr) {
        gStatus.tap_state = aov::kTapStateFailedProof;
        set_status_message_locked("HDR tap captured RGBA16F but failed >1.0 scene-linear proof.");
        out = CapturedFrame{};
        return false;
    }

    gStatus.tap_state =
        (sel_point == TapPoint::TapB) ? aov::kTapStateTapBReady : aov::kTapStateTapAReady;
    set_status_message_locked(sel_point == TapPoint::TapB
                                  ? "Pre-tonemap HDR Tap B (post-TAA) active."
                                  : "Pre-tonemap HDR Tap A (pre-post) active.");
    return true;
}

void begin_resize() noexcept {
    std::lock_guard<std::mutex> lock(gTapMutex);
    gResizing = true;
    gFrame.clear_per_frame();
    gGpu.release_all();
    gSessionProvenHdr = false;
    gStatus.tap_width = 0;
    gStatus.tap_height = 0;
    gStatus.tap_point = 0;
    gStatus.proven_hdr = false;
    gStatus.tap_state = gArmed.load(std::memory_order_relaxed) ? aov::kTapStateArmed
                                                               : aov::kTapStateIdle;
    set_status_message_locked("HDR tap resources released for ResizeBuffers.");
}

void end_resize() noexcept {
    std::lock_guard<std::mutex> lock(gTapMutex);
    gResizing = false;
}

void reset_resources() noexcept {
    begin_resize();
    end_resize();
}

StatusSnapshot status() noexcept {
    std::lock_guard<std::mutex> lock(gTapMutex);
    return gStatus;
}

}  // namespace dolly::hdr_tap
