#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "dolly_hdr_tap.hpp"

#include "dolly_depth_scene.hpp"
#include "dolly_depth_viewport.hpp"
#include "dolly_dx11_device_sentinel.hpp"
#include "dolly_exr_writer.hpp"
#include "dolly_media.hpp"
#include "dolly_player_capture.hpp"

#include <MinHook.h>
#include <d3d11.h>
#include <dxgi.h>
#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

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
std::atomic<OmObserver> gOmObserver{nullptr};

std::atomic<bool> gRecordingArmed{false};
std::atomic<bool> gLiveFxArmed{false};
std::atomic<bool> gProbeArmed{false};
std::atomic<bool> gArmed{false};
std::atomic<std::uint32_t> gProbeTapMode{aov::kTapModeAuto};
std::atomic<bool> gProbeRequireProof{true};

// Fast-path per-frame guards so non-post-process calls exit with 1 atomic load.
std::atomic<bool> gHasSceneCandidate{false};
std::atomic<bool> gFrameTapsDone{false};
std::atomic<bool> gSceneRtvBound{false};
std::atomic<bool> gSceneOmPairBound{false};
std::atomic<bool> gHdrChainActive{false};
std::atomic<bool> gTapACapturedAtomic{false};
std::atomic<ID3D11RenderTargetView*> gFastSceneRtv{nullptr};
std::atomic<ID3D11DepthStencilView*> gFastSceneDsv{nullptr};
std::atomic<ID3D11RenderTargetView*> gFastRejectedRtv{nullptr};
std::atomic<ID3D11DepthStencilView*> gFastRejectedDsv{nullptr};
std::atomic<std::uint64_t> gFastSceneDraws{0};
std::atomic<std::uint64_t> gTotalSceneColorDraws{0};
std::atomic<std::uint32_t> gFastVpW{0}, gFastVpH{0};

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

struct ChainEntry {
    Com<ID3D11Texture2D> tex;
    D3D11_TEXTURE2D_DESC desc{};
    depth::DepthViewportRect vp{};
    bool cleared = false;
};

struct ViewPairCacheEntry {
    Com<ID3D11RenderTargetView> rtv;
    Com<ID3D11DepthStencilView> dsv;
    Com<ID3D11Texture2D> color_tex;
    Com<ID3D11Texture2D> dsv_tex;
    D3D11_TEXTURE2D_DESC color_desc{};
    bool accepted = false;
};

struct FrameState {
    std::array<SceneCandidate, 8> candidates{};
    std::array<ViewPairCacheEntry, 16> view_cache{};
    std::size_t view_cache_count = 0;
    Com<ID3D11Texture2D> scene_tex;
    Com<ID3D11Texture2D> scene_dsv_tex;
    D3D11_TEXTURE2D_DESC scene_desc{};
    depth::DepthViewportRect scene_vp{};
    std::uint64_t scene_draws = 0;
    bool scene_cleared = false;

    bool tap_a_captured = false;
    bool tap_a_dirty = false;
    std::uint32_t tap_a_w = 0;
    std::uint32_t tap_a_h = 0;

    std::array<ChainEntry, 8> hdr_chain{};
    std::size_t hdr_chain_count = 0;
    Com<ID3D11Texture2D> resolved_tex;
    D3D11_TEXTURE2D_DESC resolved_desc{};
    depth::DepthViewportRect resolved_vp{};
    bool tap_b_captured = false;
    std::uint32_t tap_b_w = 0;
    std::uint32_t tap_b_h = 0;
    bool tonemap_tapped = false;

    void clear_hdr_chain() noexcept {
        for (auto& e : hdr_chain) {
            e.tex.reset();
            e.desc = {};
            e.vp = {};
            e.cleared = false;
        }
        hdr_chain_count = 0;
        resolved_tex.reset();
        resolved_desc = {};
        resolved_vp = {};
        tap_b_captured = false;
        tap_b_w = 0;
        tap_b_h = 0;
        gHdrChainActive.store(false, std::memory_order_release);
    }

    void clear_per_frame() noexcept {
        for (auto& c : candidates) {
            c.tex.reset();
            c.dsv_tex.reset();
            c.desc = {};
            c.vp = {};
            c.draws = 0;
            c.cleared = false;
        }
        for (std::size_t i = 0; i < view_cache_count; ++i) {
            view_cache[i].rtv.reset();
            view_cache[i].dsv.reset();
            view_cache[i].color_tex.reset();
            view_cache[i].dsv_tex.reset();
            view_cache[i].color_desc = {};
            view_cache[i].accepted = false;
        }
        view_cache_count = 0;
        scene_tex.reset();
        scene_dsv_tex.reset();
        scene_desc = {};
        scene_vp = {};
        scene_draws = 0;
        scene_cleared = false;
        tap_a_captured = false;
        tap_a_dirty = false;
        tap_a_w = 0;
        tap_a_h = 0;
        clear_hdr_chain();
        tonemap_tapped = false;
        gHasSceneCandidate.store(false, std::memory_order_release);
        gFrameTapsDone.store(false, std::memory_order_release);
        gSceneRtvBound.store(false, std::memory_order_release);
        gSceneOmPairBound.store(false, std::memory_order_release);
        gTapACapturedAtomic.store(false, std::memory_order_release);
        gFastSceneRtv.store(nullptr, std::memory_order_release);
        gFastSceneDsv.store(nullptr, std::memory_order_release);
        gFastRejectedRtv.store(nullptr, std::memory_order_release);
        gFastRejectedDsv.store(nullptr, std::memory_order_release);
        gFastSceneDraws.store(0, std::memory_order_relaxed);
        gFastVpW.store(0, std::memory_order_relaxed);
        gFastVpH.store(0, std::memory_order_relaxed);
    }

    ChainEntry* find_in_chain_mut(ID3D11Texture2D* tex) noexcept {
        if (!tex) return nullptr;
        for (std::size_t i = 0; i < hdr_chain_count; ++i) {
            if (hdr_chain[i].tex.p == tex) return &hdr_chain[i];
        }
        return nullptr;
    }

    const ChainEntry* find_in_chain(ID3D11Texture2D* tex) const noexcept {
        if (!tex) return nullptr;
        for (std::size_t i = 0; i < hdr_chain_count; ++i) {
            if (hdr_chain[i].tex.p == tex) return &hdr_chain[i];
        }
        return nullptr;
    }

    void add_to_chain(ID3D11Texture2D* tex,
                      const D3D11_TEXTURE2D_DESC& desc,
                      const depth::DepthViewportRect& vp) noexcept {
        if (!tex || tex == scene_tex.p) return;
        for (std::size_t i = 0; i < hdr_chain_count; ++i) {
            if (hdr_chain[i].tex.p == tex) {
                hdr_chain[i].desc = desc;
                hdr_chain[i].vp = vp;
                hdr_chain[i].cleared = false;
                resolved_tex.assign_addref(tex);
                resolved_desc = desc;
                resolved_vp = vp;
                return;
            }
        }
        std::size_t slot = hdr_chain_count;
        if (slot >= hdr_chain.size()) {
            // Shift left, keeping the most recent chain entries.
            for (std::size_t i = 1; i < hdr_chain.size(); ++i) {
                hdr_chain[i - 1].tex.assign_addref(hdr_chain[i].tex.p);
                hdr_chain[i - 1].desc = hdr_chain[i].desc;
                hdr_chain[i - 1].vp = hdr_chain[i].vp;
                hdr_chain[i - 1].cleared = hdr_chain[i].cleared;
            }
            slot = hdr_chain.size() - 1;
        } else {
            ++hdr_chain_count;
        }
        hdr_chain[slot].tex.assign_addref(tex);
        hdr_chain[slot].desc = desc;
        hdr_chain[slot].vp = vp;
        hdr_chain[slot].cleared = false;
        resolved_tex.assign_addref(tex);
        resolved_desc = desc;
        resolved_vp = vp;
        gHdrChainActive.store(true, std::memory_order_release);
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
        const bool switched = (scene_tex.p != best->tex.p);
        scene_tex.assign_addref(best->tex.p);
        scene_dsv_tex.assign_addref(best->dsv_tex.p);
        scene_desc = best->desc;
        scene_vp = best->vp;
        scene_draws = best->draws;
        scene_cleared = best->cleared;
        if (switched) {
            // A higher-draw main scene target overtook an earlier helper RT:
            // invalidate any stale Tap A / chain captured from the helper RT.
            tap_a_captured = false;
            tap_a_dirty = true;
            tap_a_w = 0;
            tap_a_h = 0;
            gTapACapturedAtomic.store(false, std::memory_order_release);
            clear_hdr_chain();
        }
    }
};

struct TapProbe {
    Com<ID3D11Texture2D> staging;
    bool pending = false;
    bool has_result = false;
    bool nonblack = false;
    float max_lum = 0.0f;

    void reset() noexcept {
        staging.reset();
        pending = false;
        has_result = false;
        nonblack = false;
        max_lum = 0.0f;
    }
};

struct GpuBuffers {
    Com<ID3D11Texture2D> tap_a;
    Com<ID3D11ShaderResourceView> tap_a_srv;
    std::uint32_t tap_a_w = 0, tap_a_h = 0;

    Com<ID3D11Texture2D> tap_b;
    Com<ID3D11ShaderResourceView> tap_b_srv;
    std::uint32_t tap_b_w = 0, tap_b_h = 0;

    Com<ID3D11Texture2D> msaa_resolve;
    std::uint32_t msaa_w = 0, msaa_h = 0;

    Com<ID3D11Texture2D> staging;
    std::uint32_t staging_w = 0, staging_h = 0;

    TapProbe probe_a;
    TapProbe probe_b;

    void release_all() noexcept {
        tap_a_srv.reset();
        tap_a.reset();
        tap_a_w = tap_a_h = 0;
        tap_b_srv.reset();
        tap_b.reset();
        tap_b_w = tap_b_h = 0;
        msaa_resolve.reset();
        msaa_w = msaa_h = 0;
        staging.reset();
        staging_w = staging_h = 0;
        probe_a.reset();
        probe_b.reset();
    }
};

FrameState gFrame;
GpuBuffers gGpu;
StatusSnapshot gStatus{};

void update_armed_flag() noexcept {
    const bool armed = gRecordingArmed.load(std::memory_order_acquire) ||
                       gLiveFxArmed.load(std::memory_order_acquire) ||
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
                            Com<ID3D11ShaderResourceView>* srv_out,
                            std::uint32_t& cur_w,
                            std::uint32_t& cur_h,
                            std::uint32_t w,
                            std::uint32_t h) noexcept {
    if (!device || w == 0 || h == 0) return false;
    if (target.p && cur_w == w && cur_h == h && (!srv_out || srv_out->p)) return true;
    if (srv_out) srv_out->reset();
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
    const HRESULT tex_hr = device->CreateTexture2D(&desc, nullptr, &tex);
    if (FAILED(tex_hr) || !tex) {
        dx11::device_sentinel().check_result(tex_hr, device, "hdr_tap_alloc");
        return false;
    }
    if (srv_out) {
        D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
        sv.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels = 1;
        ID3D11ShaderResourceView* view = nullptr;
        const HRESULT srv_hr = device->CreateShaderResourceView(tex, &sv, &view);
        if (FAILED(srv_hr) || !view) {
            dx11::device_sentinel().check_result(srv_hr, device, "hdr_tap_alloc");
            tex->Release();
            return false;
        }
        srv_out->reset(view);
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
    const HRESULT stg_hr = device->CreateTexture2D(&desc, nullptr, &tex);
    if (FAILED(stg_hr) || !tex) {
        dx11::device_sentinel().check_result(stg_hr, device, "hdr_tap_staging");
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
                                Com<ID3D11ShaderResourceView>& dst_srv,
                                std::uint32_t& dst_w,
                                std::uint32_t& dst_h) noexcept {
    if (!ctx || !src || vp.vp_w == 0 || vp.vp_h == 0) return false;
    ID3D11Device* device = nullptr;
    ctx->GetDevice(&device);
    if (!device) return false;

    const std::uint32_t src_w = src_desc.Width;
    const std::uint32_t src_h = src_desc.Height;
    if (src_w == 0 || src_h == 0) return false;
    const std::uint32_t bx0 = std::min(vp.vp_x, src_w - 1u);
    const std::uint32_t by0 = std::min(vp.vp_y, src_h - 1u);
    const std::uint32_t bx1 = std::min(vp.vp_x + vp.vp_w, src_w);
    const std::uint32_t by1 = std::min(vp.vp_y + vp.vp_h, src_h);
    if (bx1 <= bx0 || by1 <= by0) return false;
    const std::uint32_t cw = bx1 - bx0;
    const std::uint32_t ch = by1 - by0;

    const bool ok_dst = ensure_default_rgba16f(device, dst, &dst_srv, dst_w, dst_h, cw, ch);
    if (!ok_dst) {
        device->Release();
        return false;
    }

    ID3D11Texture2D* copy_source = src;
    if (src_desc.SampleDesc.Count > 1) {
        if (!ensure_default_rgba16f(device, gGpu.msaa_resolve, nullptr, gGpu.msaa_w, gGpu.msaa_h,
                                    src_desc.Width, src_desc.Height)) {
            device->Release();
            return false;
        }
        ctx->ResolveSubresource(gGpu.msaa_resolve.p, 0, src, 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
        copy_source = gGpu.msaa_resolve.p;
    }
    device->Release();

    D3D11_BOX box{};
    box.left = bx0;
    box.top = by0;
    box.front = 0;
    box.right = bx1;
    box.bottom = by1;
    box.back = 1;
    ctx->CopySubresourceRegion(dst.p, 0, 0, 0, 0, copy_source, 0, &box);
    return true;
}

bool ensure_probe_staging_locked(ID3D11Device* device, TapProbe& probe) noexcept {
    if (!device) return false;
    if (probe.staging.p) return true;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 10u;
    desc.Height = 2u;
    desc.MipLevels = 1u;
    desc.ArraySize = 1u;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1u;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* tex = nullptr;
    const HRESULT prb_hr = device->CreateTexture2D(&desc, nullptr, &tex);
    if (FAILED(prb_hr) || !tex) {
        dx11::device_sentinel().check_result(prb_hr, device, "hdr_tap_probe");
        return false;
    }
    probe.staging.reset(tex);
    return true;
}

bool read_tap_probe_locked(ID3D11DeviceContext* ctx, TapProbe& probe, bool allow_block) noexcept {
    if (!ctx || !probe.staging.p || !probe.pending) return probe.has_result;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const UINT flags = allow_block ? 0u : D3D11_MAP_FLAG_DO_NOT_WAIT;
    const HRESULT hr = ctx->Map(probe.staging.p, 0, D3D11_MAP_READ, flags, &mapped);
    if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
        return probe.has_result;
    probe.pending = false;
    if (FAILED(hr) || !mapped.pData || mapped.RowPitch < 10u * 8u) {
        if (FAILED(hr))
            dx11::device_sentinel().check_result(hr, nullptr, "hdr_tap_probe_map");
        return probe.has_result;
    }
    float max_lum = 0.0f;
    bool has_non_finite = false;
    const auto* base = static_cast<const std::uint8_t*>(mapped.pData);
    for (UINT y = 0; y < 2u; ++y) {
        const auto* row = reinterpret_cast<const std::uint16_t*>(base + std::size_t(y) * mapped.RowPitch);
        for (UINT x = 0; x < 10u; ++x) {
            const float r = exr::half_to_float(row[x * 4u + 0u]);
            const float g = exr::half_to_float(row[x * 4u + 1u]);
            const float b = exr::half_to_float(row[x * 4u + 2u]);
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b)) {
                has_non_finite = true;
                continue;
            }
            const float peak = std::max(r, std::max(g, b));
            if (peak > max_lum) max_lum = peak;
        }
    }
    ctx->Unmap(probe.staging.p, 0);
    probe.has_result = true;
    probe.max_lum = max_lum;
    probe.nonblack = !has_non_finite && max_lum > 1e-5f;
    return true;
}

void update_tap_probe_locked(ID3D11Device* device,
                             ID3D11DeviceContext* ctx,
                             ID3D11Texture2D* src,
                             std::uint32_t w,
                             std::uint32_t h,
                             TapProbe& probe) noexcept {
    if (!device || !ctx || !src || w == 0 || h == 0) return;
    if (!ensure_probe_staging_locked(device, probe)) return;
    if (probe.pending)
        read_tap_probe_locked(ctx, probe, false);
    if (!probe.pending) {
        // Sample 5 distributed 2x2 patches (center + 4 quadrants) into a 10x2 staging texture.
        const std::uint32_t xs[5] = {w / 2u, w / 4u, (w * 3u) / 4u, w / 4u, (w * 3u) / 4u};
        const std::uint32_t ys[5] = {h / 2u, h / 4u, h / 4u, (h * 3u) / 4u, (h * 3u) / 4u};
        for (UINT i = 0; i < 5u; ++i) {
            const std::uint32_t pw = std::min<std::uint32_t>(2u, w);
            const std::uint32_t ph = std::min<std::uint32_t>(2u, h);
            const std::uint32_t sx = std::min(xs[i], w - pw);
            const std::uint32_t sy = std::min(ys[i], h - ph);
            D3D11_BOX box{sx, sy, 0u, sx + pw, sy + ph, 1u};
            ctx->CopySubresourceRegion(probe.staging.p, 0, i * 2u, 0, 0, src, 0, &box);
        }
        probe.pending = true;
        if (!probe.has_result)
            read_tap_probe_locked(ctx, probe, true);
    }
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

bool latch_tap_a_locked(ID3D11DeviceContext* ctx) noexcept {
    if (gResizing || gFrame.scene_cleared || !gFrame.scene_tex.p || gFrame.scene_draws == 0) {
        return false;
    }
    if (gFrame.tap_a_captured && !gFrame.tap_a_dirty) {
        return true;
    }
    const bool first_this_frame = !gFrame.tap_a_captured;
    if (copy_subrect_to_tap_locked(ctx, gFrame.scene_tex.p, gFrame.scene_desc, gFrame.scene_vp,
                                   gGpu.tap_a, gGpu.tap_a_srv, gGpu.tap_a_w, gGpu.tap_a_h)) {
        gFrame.tap_a_captured = true;
        gFrame.tap_a_dirty = false;
        gTapACapturedAtomic.store(true, std::memory_order_release);
        gFrame.tap_a_w = gGpu.tap_a_w;
        gFrame.tap_a_h = gGpu.tap_a_h;
        if (first_this_frame) {
            ++gStatus.tap_a_count;
        }
        return true;
    }
    return false;
}

bool latch_tap_b_from_entry_locked(ID3D11DeviceContext* ctx,
                                   ID3D11Texture2D* tex,
                                   const D3D11_TEXTURE2D_DESC& desc,
                                   const depth::DepthViewportRect& vp,
                                   bool is_tonemap_boundary) noexcept {
    if (gResizing || !tex) return false;
    if (gFrame.tap_b_captured && !is_tonemap_boundary) return true;
    const bool first_this_frame = !gFrame.tap_b_captured;
    if (copy_subrect_to_tap_locked(ctx, tex, desc, vp, gGpu.tap_b, gGpu.tap_b_srv, gGpu.tap_b_w,
                                   gGpu.tap_b_h)) {
        gFrame.tap_b_captured = true;
        gFrame.tap_b_w = gGpu.tap_b_w;
        gFrame.tap_b_h = gGpu.tap_b_h;
        if (first_this_frame) {
            ++gStatus.tap_b_count;
        }
        if (is_tonemap_boundary) {
            gFrame.tonemap_tapped = true;
            gFrameTapsDone.store(true, std::memory_order_release);
        }
        return true;
    }
    return false;
}

bool match_srvs_against_hdr_locked(ID3D11ShaderResourceView* const* views,
                                   UINT count,
                                   const ChainEntry*& out_chain,
                                   bool& out_reads_scene) noexcept {
    out_chain = nullptr;
    out_reads_scene = false;
    if (!views || count == 0) return false;
    const UINT limit = std::min<UINT>(count, 16u);
    std::size_t best_chain_idx = 0;
    for (UINT i = 0; i < limit; ++i) {
        if (!views[i]) continue;
        ID3D11Texture2D* tex = view_to_tex2d(views[i]);
        if (!tex) continue;
        if (tex == gFrame.scene_tex.p) {
            out_reads_scene = true;
        } else {
            for (std::size_t c = 0; c < gFrame.hdr_chain_count; ++c) {
                if (gFrame.hdr_chain[c].tex.p == tex) {
                    if (!out_chain || c >= best_chain_idx) {
                        out_chain = &gFrame.hdr_chain[c];
                        best_chain_idx = c;
                    }
                    break;
                }
            }
        }
        tex->Release();
    }
    return out_chain != nullptr || out_reads_scene;
}

bool is_sdr_uav_format(ID3D11UnorderedAccessView* uav, const D3D11_TEXTURE2D_DESC& desc) noexcept {
    if (is_sdr_output_format(desc.Format)) return true;
    if (!uav) return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC vd{};
    uav->GetDesc(&vd);
    return is_sdr_output_format(vd.Format);
}

// Evaluates a bound post-process / TAA / tonemapper state using HDR-chain
// provenance: only textures written by a pass reading scene_tex (or an earlier
// chain texture) enter hdr_chain, eliminating unrelated translucent/particle
// RGBA16F overlay buffers.
void evaluate_post_pass_locked(ID3D11DeviceContext* ctx,
                               const ChainEntry* src_chain,
                               bool src_reads_scene,
                               ID3D11RenderTargetView* om_rtv0,
                               ID3D11DepthStencilView* om_dsv,
                               bool query_om,
                               UINT num_uavs,
                               ID3D11UnorderedAccessView* const* uavs,
                               bool is_compute) noexcept {
    if (gResizing || gFrame.tonemap_tapped || !gFrame.scene_tex.p) return;
    if (!src_chain && !src_reads_scene) return;

    ID3D11RenderTargetView* fetched_rtv = nullptr;
    ID3D11DepthStencilView* fetched_dsv = nullptr;
    if (query_om && !is_compute) {
        ctx->OMGetRenderTargets(1, &fetched_rtv, &fetched_dsv);
        om_rtv0 = fetched_rtv;
        om_dsv = fetched_dsv;
    }

    bool dsv_is_scene = false;
    if (!is_compute && om_dsv && gFrame.scene_dsv_tex.p) {
        ID3D11Texture2D* dtex = view_to_tex2d(om_dsv);
        dsv_is_scene = (dtex == gFrame.scene_dsv_tex.p);
        if (dtex) dtex->Release();
    }

    const std::uint32_t min_w = gFrame.scene_vp.vp_w ? gFrame.scene_vp.vp_w : gFrame.scene_desc.Width;
    const std::uint32_t min_h = gFrame.scene_vp.vp_h ? gFrame.scene_vp.vp_h : gFrame.scene_desc.Height;

    if (!dsv_is_scene && !is_compute && om_rtv0) {
        ID3D11Texture2D* out_tex = view_to_tex2d(om_rtv0);
        if (out_tex) {
            D3D11_TEXTURE2D_DESC out_desc{};
            out_tex->GetDesc(&out_desc);
            const bool full_res = (out_desc.Width >= min_w && out_desc.Height >= min_h);
            if (is_sdr_output_format(out_desc.Format) && full_res) {
                // Tonemapper boundary (HDR -> SDR full-res output): capture the exact HDR SRV!
                if (src_chain && !src_chain->cleared) {
                    latch_tap_b_from_entry_locked(ctx, src_chain->tex.p, src_chain->desc,
                                                  src_chain->vp, true);
                } else if (src_reads_scene) {
                    if (latch_tap_a_locked(ctx)) {
                        gFrame.tonemap_tapped = true;
                        gFrameTapsDone.store(true, std::memory_order_release);
                    }
                }
            } else if (is_scene_hdr_rtv(om_rtv0, out_desc) && out_desc.SampleDesc.Count == 1 &&
                       full_res && out_tex != gFrame.scene_tex.p) {
                // Post-scene HDR pass (e.g. TAA / upscale) reading scene_tex or chain -> RGBA16F.
                if (src_reads_scene) {
                    latch_tap_a_locked(ctx);
                }
                if (src_chain && !src_chain->cleared && out_tex != src_chain->tex.p) {
                    latch_tap_b_from_entry_locked(ctx, src_chain->tex.p, src_chain->desc,
                                                  src_chain->vp, false);
                }
                const auto out_vp = current_viewport_for_texture(ctx, out_desc.Width, out_desc.Height);
                gFrame.add_to_chain(out_tex, out_desc, out_vp);
            } else if (!full_res) {
                // Smaller-res pass (e.g. bloom downsample) reading the HDR scene or resolved target.
                if (src_chain && !src_chain->cleared) {
                    latch_tap_b_from_entry_locked(ctx, src_chain->tex.p, src_chain->desc,
                                                  src_chain->vp, false);
                } else if (src_reads_scene) {
                    latch_tap_a_locked(ctx);
                }
            }
            out_tex->Release();
        }
    }

    if (uavs && num_uavs > 0) {
        const UINT ulimit = std::min<UINT>(num_uavs, 8u);
        for (UINT i = 0; i < ulimit; ++i) {
            if (!uavs[i]) continue;
            ID3D11Texture2D* out_tex = view_to_tex2d(uavs[i]);
            if (!out_tex) continue;
            D3D11_TEXTURE2D_DESC out_desc{};
            out_tex->GetDesc(&out_desc);
            const bool full_res = (out_desc.Width >= min_w && out_desc.Height >= min_h);
            if (is_sdr_uav_format(uavs[i], out_desc) && full_res) {
                // Compute-shader tonemapper boundary (HDR -> SDR full-res UAV).
                if (src_chain && !src_chain->cleared) {
                    latch_tap_b_from_entry_locked(ctx, src_chain->tex.p, src_chain->desc,
                                                  src_chain->vp, true);
                } else if (src_reads_scene) {
                    if (latch_tap_a_locked(ctx)) {
                        gFrame.tonemap_tapped = true;
                        gFrameTapsDone.store(true, std::memory_order_release);
                    }
                }
            } else if (out_tex == gFrame.scene_tex.p && !dsv_is_scene) {
                // In-place compute post-process about to overwrite scene_tex: tap before CS runs.
                latch_tap_a_locked(ctx);
            } else if (is_scene_hdr_uav(uavs[i], out_desc) && out_desc.SampleDesc.Count == 1 &&
                       full_res && out_tex != gFrame.scene_tex.p) {
                // Compute TAA / post-process reading scene_tex or chain -> RGBA16F UAV.
                if (src_reads_scene) {
                    latch_tap_a_locked(ctx);
                }
                if (src_chain && !src_chain->cleared && out_tex != src_chain->tex.p) {
                    latch_tap_b_from_entry_locked(ctx, src_chain->tex.p, src_chain->desc,
                                                  src_chain->vp, false);
                }
                gFrame.add_to_chain(out_tex, out_desc,
                                    depth::DepthViewportRect::full(out_desc.Width, out_desc.Height));
            }
            out_tex->Release();
            if (gFrame.tonemap_tapped) break;
        }
    }

    if (fetched_rtv) fetched_rtv->Release();
    if (fetched_dsv) fetched_dsv->Release();
}

void inspect_srv_views_for_tap(ID3D11DeviceContext* ctx,
                               UINT num_views,
                               ID3D11ShaderResourceView* const* views,
                               bool is_compute) noexcept {
    if (!ctx || !views || num_views == 0) return;
    if (!gArmed.load(std::memory_order_relaxed)) return;
    if (!gHasSceneCandidate.load(std::memory_order_acquire)) return;
    if (gFrameTapsDone.load(std::memory_order_acquire)) return;
    if (ctx != gImmediateCtx.load(std::memory_order_relaxed)) return;
    // DX11 forbids binding a texture as SRV while it is bound as OM RTV: when
    // scene_tex is bound as RTV0 and no post-process hdr_chain exists yet, no
    // PSSetShaderResources/CSSetShaderResources call can legally reference it.
    if (gSceneRtvBound.load(std::memory_order_acquire) &&
        !gHdrChainActive.load(std::memory_order_acquire)) {
        return;
    }

    std::lock_guard<std::mutex> lock(gTapMutex);
    if (gResizing || gFrame.tonemap_tapped || !gFrame.scene_tex.p) return;

    const ChainEntry* src_chain = nullptr;
    bool src_reads_scene = false;
    if (!match_srvs_against_hdr_locked(views, num_views, src_chain, src_reads_scene)) {
        return;
    }

    if (is_compute) {
        ID3D11UnorderedAccessView* bound_uavs[8]{};
        ctx->CSGetUnorderedAccessViews(0, 8, bound_uavs);
        evaluate_post_pass_locked(ctx, src_chain, src_reads_scene, nullptr, nullptr, false, 8,
                                  bound_uavs, true);
        for (auto* u : bound_uavs) {
            if (u) u->Release();
        }
    } else {
        evaluate_post_pass_locked(ctx, src_chain, src_reads_scene, nullptr, nullptr, true, 0,
                                  nullptr, false);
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
    if (ctx != gImmediateCtx.load(std::memory_order_relaxed)) return;

    ID3D11RenderTargetView* rtv0 = (rtvs && num_views > 0) ? rtvs[0] : nullptr;
    ID3D11RenderTargetView* fast_rtv = gFastSceneRtv.load(std::memory_order_acquire);
    ID3D11DepthStencilView* fast_dsv = gFastSceneDsv.load(std::memory_order_acquire);
    const bool binding_scene_rtv = (rtv0 != nullptr && fast_rtv != nullptr && rtv0 == fast_rtv);
    gSceneRtvBound.store(binding_scene_rtv, std::memory_order_release);
    gSceneOmPairBound.store(binding_scene_rtv && dsv != nullptr && dsv == fast_dsv,
                            std::memory_order_release);

    if (!gHasSceneCandidate.load(std::memory_order_acquire)) return;
    if (gFrameTapsDone.load(std::memory_order_acquire)) return;
    if (binding_scene_rtv && !gHdrChainActive.load(std::memory_order_acquire)) return;

    std::lock_guard<std::mutex> lock(gTapMutex);
    if (gResizing || gFrame.tonemap_tapped || !gFrame.scene_tex.p) return;

    // Handle the reverse DX11 bind order where PSSetShaderResources ran before
    // OMSetRenderTargets bound the post-process / TAA / tonemap target.
    ID3D11ShaderResourceView* bound[16]{};
    ctx->PSGetShaderResources(0, 16, bound);
    const ChainEntry* src_chain = nullptr;
    bool src_reads_scene = false;
    const bool matched = match_srvs_against_hdr_locked(bound, 16, src_chain, src_reads_scene);
    for (auto* srv : bound) {
        if (srv) srv->Release();
    }
    if (!matched) return;

    evaluate_post_pass_locked(ctx, src_chain, src_reads_scene, rtv0, dsv, false, num_uavs, uavs,
                              false);
}

template <unsigned I>
void STDMETHODCALLTYPE hook_ps_set_srvs(ID3D11DeviceContext* c,
                                        UINT start_slot,
                                        UINT num_views,
                                        ID3D11ShaderResourceView* const* views) {
    inspect_srv_views_for_tap(c, num_views, views, false);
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
    if (auto obs = gOmObserver.load(std::memory_order_acquire))
        obs(c, num_views, rtvs, dsv);
    if (!player_capture::crypto_in_draw())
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
    if (auto obs = gOmObserver.load(std::memory_order_acquire))
        obs(c, num_rtvs, rtvs, dsv);
    if (!player_capture::crypto_in_draw())
        inspect_om_bind_for_tap(c, num_rtvs, rtvs, dsv, num_uavs, uavs);
}

template <unsigned I>
void STDMETHODCALLTYPE hook_cs_set_srvs(ID3D11DeviceContext* c,
                                        UINT start_slot,
                                        UINT num_views,
                                        ID3D11ShaderResourceView* const* views) {
    inspect_srv_views_for_tap(c, num_views, views, true);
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
        if (!gResizing && !gFrame.tonemap_tapped && gFrame.scene_tex.p) {
            ID3D11ShaderResourceView* bound[16]{};
            c->CSGetShaderResources(0, 16, bound);
            const ChainEntry* src_chain = nullptr;
            bool src_reads_scene = false;
            const bool matched = match_srvs_against_hdr_locked(bound, 16, src_chain, src_reads_scene);
            for (auto* srv : bound) {
                if (srv) srv->Release();
            }
            if (matched) {
                evaluate_post_pass_locked(c, src_chain, src_reads_scene, nullptr, nullptr, false,
                                          num_uavs, uavs, true);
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

void set_om_observer(OmObserver observer) noexcept {
    gOmObserver.store(observer, std::memory_order_release);
}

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

void set_live_fx_armed(bool armed) noexcept {
    if (gLiveFxArmed.load(std::memory_order_relaxed) == armed)
        return;
    gLiveFxArmed.store(armed, std::memory_order_release);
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

void observe_execute_command_list() noexcept {
    gSceneRtvBound.store(false, std::memory_order_release);
    gSceneOmPairBound.store(false, std::memory_order_release);
}

void observe_scene_draw(ID3D11DeviceContext* context) noexcept {
    if (!context || !gArmed.load(std::memory_order_relaxed)) return;
    if (gFrameTapsDone.load(std::memory_order_acquire)) return;
    try {
        // Ultra-fast zero-COM-AddRef path on the immediate context when
        // OMSetRenderTargets already bound the promoted (scene_rtv, scene_dsv)
        // pair, Tap A is not yet latched, and viewport matches.
        if (context == gImmediateCtx.load(std::memory_order_relaxed) &&
            gSceneOmPairBound.load(std::memory_order_acquire) &&
            !gTapACapturedAtomic.load(std::memory_order_acquire) &&
            gFastSceneDraws.load(std::memory_order_relaxed) >= 64u) {
            UINT nvp = 1;
            D3D11_VIEWPORT dvp{};
            context->RSGetViewports(&nvp, &dvp);
            if (nvp == 1 &&
                static_cast<std::uint32_t>(std::lround(dvp.Width)) ==
                    gFastVpW.load(std::memory_order_relaxed) &&
                static_cast<std::uint32_t>(std::lround(dvp.Height)) ==
                    gFastVpH.load(std::memory_order_relaxed)) {
                gFastSceneDraws.fetch_add(1, std::memory_order_relaxed);
                gTotalSceneColorDraws.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        ID3D11DepthStencilView* dsv = nullptr;
        ID3D11RenderTargetView* rtv = nullptr;
        context->OMGetRenderTargets(1, &rtv, &dsv);
        if (!dsv || !rtv) {
            if (dsv) dsv->Release();
            if (rtv) rtv->Release();
            return;
        }
        // Lock-free rejected-pair fast exit (shadow maps / UI passes).
        if (rtv == gFastRejectedRtv.load(std::memory_order_acquire) &&
            dsv == gFastRejectedDsv.load(std::memory_order_acquire)) {
            rtv->Release();
            dsv->Release();
            return;
        }
        // Lock-free steady-state scene fast path for deferred or unhooked-OM contexts.
        if (rtv == gFastSceneRtv.load(std::memory_order_acquire) &&
            dsv == gFastSceneDsv.load(std::memory_order_acquire) &&
            !gTapACapturedAtomic.load(std::memory_order_acquire) &&
            gFastSceneDraws.load(std::memory_order_relaxed) >= 64u) {
            UINT nvp = 1;
            D3D11_VIEWPORT dvp{};
            context->RSGetViewports(&nvp, &dvp);
            if (nvp == 1 &&
                static_cast<std::uint32_t>(std::lround(dvp.Width)) ==
                    gFastVpW.load(std::memory_order_relaxed) &&
                static_cast<std::uint32_t>(std::lround(dvp.Height)) ==
                    gFastVpH.load(std::memory_order_relaxed)) {
                gFastSceneDraws.fetch_add(1, std::memory_order_relaxed);
                gTotalSceneColorDraws.fetch_add(1, std::memory_order_relaxed);
                rtv->Release();
                dsv->Release();
                return;
            }
        }

        std::lock_guard<std::mutex> lock(gTapMutex);
        if (gResizing || gFrame.tonemap_tapped) {
            rtv->Release();
            dsv->Release();
            return;
        }

        ViewPairCacheEntry* cached = nullptr;
        for (std::size_t i = 0; i < gFrame.view_cache_count; ++i) {
            if (gFrame.view_cache[i].rtv.p == rtv && gFrame.view_cache[i].dsv.p == dsv) {
                cached = &gFrame.view_cache[i];
                break;
            }
        }

        if (!cached) {
            ID3D11Texture2D* dsv_tex = view_to_tex2d(dsv);
            ID3D11Texture2D* color_tex = nullptr;
            D3D11_TEXTURE2D_DESC color_desc{};
            bool accepted = false;
            if (dsv_tex) {
                D3D11_TEXTURE2D_DESC dsv_desc{};
                dsv_tex->GetDesc(&dsv_desc);
                char name[160]{};
                UINT name_sz = sizeof(name) - 1;
                const bool named = SUCCEEDED(
                    dsv_tex->GetPrivateData(WKPDID_D3DDebugObjectName, &name_sz, name));
                name[159] = 0;
                if (named && depth::scene_target_name(name, dsv_desc.Width, dsv_desc.Height)) {
                    color_tex = view_to_tex2d(rtv);
                    if (color_tex) {
                        color_tex->GetDesc(&color_desc);
                        if (is_scene_hdr_rtv(rtv, color_desc) &&
                            color_desc.Width == dsv_desc.Width &&
                            color_desc.Height == dsv_desc.Height) {
                            accepted = true;
                        }
                    }
                }
            }
            std::size_t slot = gFrame.view_cache_count;
            if (slot < gFrame.view_cache.size()) {
                ++gFrame.view_cache_count;
            } else {
                slot = gFrame.view_cache.size() - 1;
            }
            cached = &gFrame.view_cache[slot];
            cached->rtv.assign_addref(rtv);
            cached->dsv.assign_addref(dsv);
            cached->color_tex.reset(accepted ? color_tex : nullptr);
            cached->dsv_tex.reset(accepted ? dsv_tex : nullptr);
            cached->color_desc = accepted ? color_desc : D3D11_TEXTURE2D_DESC{};
            cached->accepted = accepted;
            if (!accepted) {
                if (color_tex) color_tex->Release();
                if (dsv_tex) dsv_tex->Release();
            }
        }

        if (!cached->accepted) {
            gFastRejectedRtv.store(rtv, std::memory_order_release);
            gFastRejectedDsv.store(dsv, std::memory_order_release);
            rtv->Release();
            dsv->Release();
            return;
        }

        ID3D11Texture2D* color_tex = cached->color_tex.p;
        ID3D11Texture2D* dsv_tex = cached->dsv_tex.p;
        const D3D11_TEXTURE2D_DESC& color_desc = cached->color_desc;
        const auto vp = current_viewport_for_texture(context, color_desc.Width, color_desc.Height);

        bool updated = false;
        for (auto& cand : gFrame.candidates) {
            if (cand.tex.p == color_tex) {
                ++cand.draws;
                const std::uint64_t new_area =
                    std::uint64_t(vp.vp_w) * std::uint64_t(vp.vp_h);
                const std::uint64_t old_area =
                    std::uint64_t(cand.vp.vp_w) * std::uint64_t(cand.vp.vp_h);
                if (old_area == 0 || new_area >= old_area)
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
        if (gFrame.scene_tex.p == color_tex) {
            if (gFrame.tap_a_captured) {
                gFrame.tap_a_dirty = true;
            }
            gFastSceneRtv.store(rtv, std::memory_order_release);
            gFastSceneDsv.store(dsv, std::memory_order_release);
            gFastVpW.store(gFrame.scene_vp.vp_w, std::memory_order_relaxed);
            gFastVpH.store(gFrame.scene_vp.vp_h, std::memory_order_relaxed);
            gFastSceneDraws.store(gFrame.scene_draws, std::memory_order_relaxed);
            if (context == gImmediateCtx.load(std::memory_order_relaxed)) {
                gSceneRtvBound.store(true, std::memory_order_release);
                gSceneOmPairBound.store(true, std::memory_order_release);
            }
        }
        if (gFrame.scene_tex.p) {
            gHasSceneCandidate.store(true, std::memory_order_release);
        }
        gTotalSceneColorDraws.fetch_add(1, std::memory_order_relaxed);
        rtv->Release();
        dsv->Release();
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
                if (gFrame.scene_tex.p == tex) {
                    if (gFrame.scene_draws > 0 && !gFrame.scene_cleared &&
                        (!gFrame.tap_a_captured || gFrame.tap_a_dirty)) {
                        latch_tap_a_locked(context);
                    }
                    gFrame.scene_cleared = true;
                } else if (auto* ce = gFrame.find_in_chain_mut(tex)) {
                    // Never latch Tap B from ClearRenderTargetView: clearing a recycled
                    // scratch RT before drawing would poison Tap B with all-zero pixels.
                    ce->cleared = true;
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
    // IEEE-754 binary16 bit-level scan: positive finite half values are strictly
    // monotonic as uint16_t. 0x3C01 == 1.0009765625 (<= 1.001f); 0x3C02 ==
    // 1.001953125 (> 1.001f). Exponent 0x7C00 identifies Inf/NaN.
    constexpr std::uint16_t kHalfExpMask = 0x7C00u;
    constexpr std::uint16_t kHalfGtOneThreshold = 0x3C02u;
    std::uint16_t max_h = 0;
    std::size_t i = 0;
#if defined(_M_X64) || defined(__SSE2__)
    const __m128i v_rgb_mask = _mm_set_epi16(0, -1, -1, -1, 0, -1, -1, -1);
    const __m128i v_exp_mask = _mm_set1_epi16(static_cast<short>(kHalfExpMask));
    const __m128i v_thresh = _mm_set1_epi16(0x3C01);
    __m128i v_max = _mm_setzero_si128();
    const std::size_t simd_end = npix & ~std::size_t(1);
    for (; i < simd_end; i += 2) {
        const __m128i raw =
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(rgba16f + i * 4u));
        const __m128i rgb = _mm_and_si128(raw, v_rgb_mask);
        const __m128i nf = _mm_cmpeq_epi16(_mm_and_si128(rgb, v_exp_mask), v_exp_mask);
        if (_mm_movemask_epi8(nf) != 0) {
            for (std::size_t k = 0; k < 2; ++k) {
                const std::uint16_t* p = rgba16f + (i + k) * 4u;
                const std::uint16_t r = p[0], g = p[1], b = p[2];
                if ((r & kHalfExpMask) == kHalfExpMask || (g & kHalfExpMask) == kHalfExpMask ||
                    (b & kHalfExpMask) == kHalfExpMask) {
                    ++non_finite;
                    continue;
                }
                const std::uint16_t pr = (r & 0x8000u) ? 0u : r;
                const std::uint16_t pg = (g & 0x8000u) ? 0u : g;
                const std::uint16_t pb = (b & 0x8000u) ? 0u : b;
                const std::uint16_t peak =
                    (pr >= pg ? (pr >= pb ? pr : pb) : (pg >= pb ? pg : pb));
                if (peak > max_h) max_h = peak;
                if (peak >= kHalfGtOneThreshold) ++gt_one;
            }
            continue;
        }
        // Clear negative half values (sign bit 1 -> 0x0000); all remaining values
        // are in [0x0000, 0x7BFF] so signed 16-bit max/cmpgt are exact.
        const __m128i neg = _mm_srai_epi16(rgb, 15);
        const __m128i pos = _mm_andnot_si128(neg, rgb);
        v_max = _mm_max_epi16(v_max, pos);
        const int gt_mask = _mm_movemask_epi8(_mm_cmpgt_epi16(pos, v_thresh));
        if (gt_mask) {
            if (gt_mask & 0x003F) ++gt_one;
            if (gt_mask & 0x3F00) ++gt_one;
        }
    }
    alignas(16) std::uint16_t lanes[8]{};
    _mm_store_si128(reinterpret_cast<__m128i*>(lanes), v_max);
    for (std::uint16_t h : lanes) {
        if (h > max_h) max_h = h;
    }
#endif
    for (; i < npix; ++i) {
        const std::uint16_t* p = rgba16f + i * 4u;
        const std::uint16_t r = p[0], g = p[1], b = p[2];
        if ((r & kHalfExpMask) == kHalfExpMask || (g & kHalfExpMask) == kHalfExpMask ||
            (b & kHalfExpMask) == kHalfExpMask) {
            ++non_finite;
            continue;
        }
        const std::uint16_t pr = (r & 0x8000u) ? 0u : r;
        const std::uint16_t pg = (g & 0x8000u) ? 0u : g;
        const std::uint16_t pb = (b & 0x8000u) ? 0u : b;
        const std::uint16_t peak = (pr >= pg ? (pr >= pb ? pr : pb) : (pg >= pb ? pg : pb));
        if (peak > max_h) max_h = peak;
        if (peak >= kHalfGtOneThreshold) ++gt_one;
    }
    const float max_lum = max_h ? exr::half_to_float(max_h) : 0.0f;
    stats.max_luminance = max_lum;
    stats.fraction_gt_one = npix > 0 ? static_cast<float>(gt_one) / static_cast<float>(npix) : 0.0f;
    stats.has_non_finite = (non_finite > 0);
    // Reject frames with non-finite radiance (NaN/Inf) so corrupted buffers never pass HDR proof.
    stats.proven_hdr = !stats.has_non_finite && (max_lum > 1.001f || session_already_proven);
    return stats;
}

bool acquire_gpu_tap(ID3D11Device* device,
                     ID3D11DeviceContext* immediate,
                     std::uint32_t tap_mode,
                     GpuTapView& out,
                     bool require_nonblack) noexcept {
    out = GpuTapView{};
    if (!device || !immediate) return false;
    if (!dx11::device_sentinel().check_alive(device, "hdr_tap_acquire")) return false;
    std::lock_guard<std::mutex> lock(gTapMutex);
    if (gResizing) return false;
    if ((!gFrame.tap_a_captured || gFrame.tap_a_dirty) && gFrame.scene_tex.p &&
        gFrame.scene_draws > 0 && !gFrame.scene_cleared &&
        !scene_dsv_currently_bound(immediate, gFrame.scene_dsv_tex.p)) {
        latch_tap_a_locked(immediate);
    }
    const bool have_b = gFrame.tap_b_captured && gGpu.tap_b.p && gGpu.tap_b_srv.p &&
                        gFrame.tap_b_w > 0 && gFrame.tap_b_h > 0;
    const bool have_a = gFrame.tap_a_captured && gGpu.tap_a.p && gGpu.tap_a_srv.p &&
                        gFrame.tap_a_w > 0 && gFrame.tap_a_h > 0;
    if (have_b)
        update_tap_probe_locked(device, immediate, gGpu.tap_b.p, gFrame.tap_b_w, gFrame.tap_b_h,
                                gGpu.probe_b);
    if (have_a)
        update_tap_probe_locked(device, immediate, gGpu.tap_a.p, gFrame.tap_a_w, gFrame.tap_a_h,
                                gGpu.probe_a);

    const bool prefer_b = (tap_mode != aov::kTapModeTapAOnly);
    const bool b_known_black = gGpu.probe_b.has_result && !gGpu.probe_b.nonblack;
    const bool a_known_black = gGpu.probe_a.has_result && !gGpu.probe_a.nonblack;

    if (prefer_b && have_b && !(b_known_black && (have_a || require_nonblack))) {
        if (!require_nonblack || (gGpu.probe_b.has_result && gGpu.probe_b.nonblack)) {
            out.tex = gGpu.tap_b.p;
            out.srv = gGpu.tap_b_srv.p;
            out.width = gFrame.tap_b_w;
            out.height = gFrame.tap_b_h;
            out.tap_point = TapPoint::TapB;
            return true;
        }
    }
    if (have_a && !(require_nonblack && a_known_black)) {
        if (!require_nonblack || (gGpu.probe_a.has_result && gGpu.probe_a.nonblack)) {
            out.tex = gGpu.tap_a.p;
            out.srv = gGpu.tap_a_srv.p;
            out.width = gFrame.tap_a_w;
            out.height = gFrame.tap_a_h;
            out.tap_point = TapPoint::TapA;
            return true;
        }
    }
    if (require_nonblack && (have_a || have_b)) {
        char msg[192]{};
        std::snprintf(msg, sizeof(msg),
                      "Live HDR tap fail-closed (black buffer: tap_a=%.4f tap_b=%.4f draws=%llu).",
                      gGpu.probe_a.max_lum, gGpu.probe_b.max_lum,
                      static_cast<unsigned long long>(gFrame.scene_draws));
        set_status_message_locked(msg);
    }
    return false;
}

void end_frame() noexcept {
    std::lock_guard<std::mutex> lock(gTapMutex);
    gFrame.clear_per_frame();
}

void record_resolved_proof(std::uint32_t width,
                           std::uint32_t height,
                           TapPoint tap_point,
                           const ProofStats& proof) noexcept {
    std::lock_guard<std::mutex> lock(gTapMutex);
    if (proof.max_luminance > 1.001f && !proof.has_non_finite)
        gSessionProvenHdr = true;
    gStatus.tap_width = width;
    gStatus.tap_height = height;
    gStatus.tap_format = static_cast<std::uint32_t>(DXGI_FORMAT_R16G16B16A16_FLOAT);
    gStatus.tap_point = static_cast<std::uint32_t>(tap_point);
    gStatus.max_luminance = proof.max_luminance;
    gStatus.fraction_gt_one = proof.fraction_gt_one;
    gStatus.has_non_finite = proof.has_non_finite;
    gStatus.proven_hdr = proof.proven_hdr;
    if (proof.proven_hdr) {
        gStatus.tap_state =
            (tap_point == TapPoint::TapB) ? aov::kTapStateTapBReady : aov::kTapStateTapAReady;
        set_status_message_locked("Scene-linear HDR shutter resolved.");
    } else {
        gStatus.tap_state = aov::kTapStateFailedProof;
        set_status_message_locked("Resolved HDR shutter failed >1.0 scene-linear proof.");
    }
}

bool session_proven_hdr() noexcept {
    std::lock_guard<std::mutex> lock(gTapMutex);
    return gSessionProvenHdr;
}

bool consume_frame(ID3D11Device* device,
                   ID3D11DeviceContext* immediate,
                   std::uint32_t tap_mode,
                   bool require_hdr_proof,
                   CapturedFrame& out,
                   bool reset_frame) noexcept {
    out = CapturedFrame{};
    if (!device || !immediate) return false;
    if (!dx11::device_sentinel().check_alive(device, "hdr_tap_consume")) return false;

    std::uint32_t sel_w = 0, sel_h = 0;
    TapPoint sel_point = TapPoint::None;
    bool session_proven_before = false;
    {
        std::lock_guard<std::mutex> lock(gTapMutex);
        auto finish_frame = [&]() noexcept {
            if (reset_frame) gFrame.clear_per_frame();
        };

        if (gResizing) {
            finish_frame();
            return false;
        }

        // Defensive fallback: if scene geometry drew into RGBA16F and was never
        // cleared/overwritten by a post-process SRV read (e.g. direct single-pass
        // draw), still fail-closed if cleared, else tap before Present finishes.
        if ((!gFrame.tap_a_captured || gFrame.tap_a_dirty) && gFrame.scene_tex.p &&
            gFrame.scene_draws > 0 && !gFrame.scene_cleared &&
            !scene_dsv_currently_bound(immediate, gFrame.scene_dsv_tex.p)) {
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
        const HRESULT map_hr = immediate->Map(gGpu.staging.p, 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(map_hr) || !mapped.pData) {
            if (FAILED(map_hr))
                dx11::device_sentinel().check_result(map_hr, device, "hdr_tap_map");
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
    StatusSnapshot snap = gStatus;
    snap.scene_color_draws = gTotalSceneColorDraws.load(std::memory_order_relaxed);
    return snap;
}

}  // namespace dolly::hdr_tap
