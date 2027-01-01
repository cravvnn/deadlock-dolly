#include "dolly_depth_scene.hpp"
#include "dolly_hdr_tap.hpp"
#include "dolly_optical_sampler.hpp"
#include "dolly_render_class.hpp"
#include "dolly_player_capture.hpp"
#include <d3d11.h>
#include <MinHook.h>
#include <array>
#include <atomic>
#include <mutex>
#include <vector>

namespace dolly::depth {
namespace {
std::shared_ptr<SceneTracker> active;
std::atomic<bool> gHasActiveTracker{false};
// Software command-list playback (WARP and non-DriverCommandLists D3D11
// drivers) re-enters the immediate context's hooked Draw/Clear vtable during
// ExecuteCommandList. Suppress duplicate SceneTracker observation while
// ExecuteCommandList is running because tracker->execute() is the single
// authoritative consumer of the command list's recorded events.
thread_local int gInExecuteCommandList = 0;
struct ExecuteDepthGuard {
    ExecuteDepthGuard() noexcept { ++gInExecuteCommandList; }
    ~ExecuteDepthGuard() noexcept { --gInExecuteCommandList; }
};
std::mutex install_mutex;
// Public ID3D11DeviceContext ABI, shared by Context1/2/3/4. Both immediate
// and deferred implementations are installed; their entry points may differ.
// Slot 14 = Map, Slot 15 = Unmap (C2-1/C2-2 shadow-buffer CBV shear), Slot 48 = UpdateSubresource.
constexpr std::array<unsigned, 14> slots{12, 13, 20, 21, 38, 39, 40, 50, 53, 58, 114, 14, 48, 15};
std::array<std::array<void*, 14>, 2> originals{}, targets{};
bool installed = false;
bool vendor_multidraw_installed = false;
std::atomic<bool> gWhiteClear{false};
struct WhiteTarget {
    std::atomic<ID3D11RenderTargetView*> view{nullptr};
    std::atomic<std::uint64_t> draws{0};
    std::atomic<unsigned> format{0};
};
std::array<WhiteTarget, 4> gSceneTargets{};
std::atomic<ID3D11RenderTargetView*> gWhiteTarget{nullptr};
std::atomic<ID3D11RenderTargetView*> gRememberedTarget{nullptr};
bool preferred_target_format(unsigned format) noexcept {
    return format >= 9 && format <= 14;
}
bool fallback_target_format(unsigned format) noexcept {
    switch (format) {
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
    case 8:
    case 26:
    case 27:
    case 28:
    case 29:
    case 30:
    case 31:
    case 32:
        return true;
    default:
        return false;
    }
}
void note_scene_color_target(ID3D11DeviceContext* context) noexcept {
    try {
        ID3D11DepthStencilView* dsv = nullptr;
        context->OMGetRenderTargets(0, nullptr, &dsv);
        if (!dsv)
            return;
        ID3D11Resource* resource = nullptr;
        dsv->GetResource(&resource);
        dsv->Release();
        if (!resource)
            return;
        ID3D11Texture2D* texture = nullptr;
        const bool is_texture = SUCCEEDED(resource->QueryInterface(
            __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture)));
        resource->Release();
        if (!is_texture)
            return;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        char name[160]{};
        UINT size = sizeof(name) - 1;
        const bool named =
            SUCCEEDED(texture->GetPrivateData(WKPDID_D3DDebugObjectName, &size, name));
        texture->Release();
        name[159] = 0;
        if (!named || !scene_target_name(name, desc.Width, desc.Height))
            return;
        ID3D11RenderTargetView* view = nullptr;
        context->OMGetRenderTargets(1, &view, nullptr);
        if (!view)
            return;
        for (auto& slot : gSceneTargets) {
            if (slot.view.load(std::memory_order_relaxed) == view) {
                slot.draws.fetch_add(1, std::memory_order_relaxed);
                view->Release();
                return;
            }
        }
        unsigned format = 0;
        ID3D11Resource* target_resource = nullptr;
        view->GetResource(&target_resource);
        if (target_resource) {
            ID3D11Texture2D* target_texture = nullptr;
            if (SUCCEEDED(target_resource->QueryInterface(
                    __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&target_texture))) &&
                target_texture) {
                D3D11_TEXTURE2D_DESC target_desc{};
                target_texture->GetDesc(&target_desc);
                format = unsigned(target_desc.Format);
                target_texture->Release();
            }
            target_resource->Release();
        }
        for (auto& slot : gSceneTargets) {
            ID3D11RenderTargetView* expected = nullptr;
            if (slot.view.compare_exchange_strong(expected, view, std::memory_order_relaxed)) {
                slot.draws.store(1, std::memory_order_relaxed);
                slot.format.store(format, std::memory_order_relaxed);
                view->Release();
                return;
            }
        }
        view->Release();
    } catch (...) {
    }
}
void select_white_target() noexcept {
    ID3D11RenderTargetView* chosen = nullptr;
    // The players pass fills the HDR target quickly, but a layer with only
    // particles can stay sparse, so the preferred target locks early.
    std::uint64_t best = 3;
    for (auto& slot : gSceneTargets) {
        const auto count = slot.draws.load(std::memory_order_relaxed);
        if (count <= best || !preferred_target_format(slot.format.load(std::memory_order_relaxed)))
            continue;
        best = count;
        chosen = slot.view.load(std::memory_order_relaxed);
    }
    if (!chosen) {
        best = 31;
        for (auto& slot : gSceneTargets) {
            const auto count = slot.draws.load(std::memory_order_relaxed);
            if (count <= best ||
                !fallback_target_format(slot.format.load(std::memory_order_relaxed)))
                continue;
            best = count;
            chosen = slot.view.load(std::memory_order_relaxed);
        }
    }
    if (!chosen)
        return;
    chosen->AddRef();
    gWhiteTarget.store(chosen, std::memory_order_relaxed);
    ID3D11RenderTargetView* expected = nullptr;
    gRememberedTarget.compare_exchange_strong(expected, chosen, std::memory_order_relaxed);
}
void observe_draw(ID3D11DeviceContext* context) noexcept {
    if (player_capture::crypto_in_draw())
        return;
    // Track pre-tonemap scene-linear RGBA16F independently of gWhiteTarget so
    // gWhiteTarget latching on frame 1 never starves HDR capture.
    if (hdr_tap::is_armed())
        hdr_tap::observe_scene_draw(context);
    if (gWhiteClear.load(std::memory_order_relaxed) &&
        !gWhiteTarget.load(std::memory_order_relaxed)) {
        note_scene_color_target(context);
        select_white_target();
    }
    if (gInExecuteCommandList == 0 && gHasActiveTracker.load(std::memory_order_acquire)) {
        if (auto tracker = std::atomic_load(&active))
            tracker->draw(context);
    }
}
template <unsigned I>
void STDMETHODCALLTYPE indexed(ID3D11DeviceContext* c, UINT n, UINT start, INT base) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, INT);
    const bool keep = !n || player_capture::allow_draw(c, 1, 0);
    if (n && keep)
        player_capture::draw(c, 0, n, 1, 0);
    if (n && keep)
        classify::draw(c, 0);
    if (!keep)
        return;
    reinterpret_cast<Fn>(originals[I][0])(c, n, start, base);
    if (n && player_capture::crypto_is_armed())
        player_capture::crypto_after_draw_indexed(c, n, start, base,
                                                  reinterpret_cast<Fn>(originals[I][0]));
    if (n)
        observe_draw(c);
}
template <unsigned I> void STDMETHODCALLTYPE draw(ID3D11DeviceContext* c, UINT n, UINT start) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
    const bool keep = !n || player_capture::allow_draw(c, 1, 0);
    if (n && keep)
        player_capture::draw(c, 1, n, 1, 0);
    if (n && keep)
        classify::draw(c, 1);
    if (!keep)
        return;
    reinterpret_cast<Fn>(originals[I][1])(c, n, start);
    if (n && player_capture::crypto_is_armed())
        player_capture::crypto_after_draw(c, n, start, reinterpret_cast<Fn>(originals[I][1]));
    if (n)
        observe_draw(c);
}
template <unsigned I>
void STDMETHODCALLTYPE indexed_instanced(ID3D11DeviceContext* c, UINT n, UINT instances, UINT start,
                                         INT base, UINT first) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, INT, UINT);
    const bool keep = !(n && instances) || player_capture::allow_draw(c, instances, first);
    if (!keep)
        return;
    if (n && instances)
        player_capture::draw(c, 2, n, instances, first);
    if (n && instances)
        classify::draw(c, 2);
    player_capture::redirect_indexed(c, n, instances, start, base, first,
                                     reinterpret_cast<Fn>(originals[I][2]));
    if (n && instances &&
        (player_capture::crypto_is_armed() || player_capture::hero_matte_is_armed()))
        player_capture::crypto_after_draw_indexed_instanced(
            c, n, instances, start, base, first, reinterpret_cast<Fn>(originals[I][2]));
    if (n && instances)
        observe_draw(c);
}
template <unsigned I>
void STDMETHODCALLTYPE instanced(ID3D11DeviceContext* c, UINT n, UINT instances, UINT start,
                                 UINT first) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, UINT, UINT);
    const bool keep = !(n && instances) || player_capture::allow_draw(c, instances, first);
    if (n && instances && keep)
        player_capture::draw(c, 3, n, instances, first);
    if (n && instances && keep)
        classify::draw(c, 3);
    if (!keep)
        return;
    reinterpret_cast<Fn>(originals[I][3])(c, n, instances, start, first);
    if (n && instances && player_capture::crypto_is_armed())
        player_capture::crypto_after_draw_instanced(c, n, instances, start, first,
                                                    reinterpret_cast<Fn>(originals[I][3]));
    if (n && instances)
        observe_draw(c);
}
template <unsigned I> void STDMETHODCALLTYPE automatic(ID3D11DeviceContext* c) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*);
    player_capture::draw(c, 4, 0, 0, 0);
    classify::draw(c, 4);
    reinterpret_cast<Fn>(originals[I][4])(c);
    observe_draw(c);
}
template <unsigned I, unsigned M>
void STDMETHODCALLTYPE indirect(ID3D11DeviceContext* c, ID3D11Buffer* args, UINT offset) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Buffer*, UINT);
    player_capture::draw(c, M, 0, 0, 0);
    classify::draw(c, M);
    auto orig = reinterpret_cast<Fn>(originals[I][M]);
    orig(c, args, offset);
    if (c && args && player_capture::crypto_is_armed()) {
        struct Args {
            Fn fn;
            ID3D11DeviceContext* ctx;
            ID3D11Buffer* buf;
            UINT off;
        } a{orig, c, args, offset};
        player_capture::crypto_after_draw_indirect(
            c,
            [](void* u) noexcept {
                const auto* p = static_cast<const Args*>(u);
                p->fn(p->ctx, p->buf, p->off);
            },
            &a);
    }
    observe_draw(c);
}

// Vendor DX11 MultiDraw indirect extensions used by Source 2's static world renderer
// (NVIDIA NvAPI and AMD AGS). Intercepting these alongside standard DX11 Draw*Indirect
// guarantees Cryptomatte captures static world geometry across all GPU vendors.
// Never call observe_draw() from these hooks: static world MultiDraw batches run
// hundreds of times per frame and must stay a single atomic check + tail call
// whenever Cryptomatte is not actively recording.
using NvMultiDrawFn = int(__cdecl*)(ID3D11DeviceContext*, UINT, ID3D11Buffer*, UINT, UINT);
using AgsMultiDrawFn = int(__cdecl*)(void*, ID3D11DeviceContext*, UINT, ID3D11Buffer*, UINT, UINT);
NvMultiDrawFn orig_nv_multi_draw_indexed = nullptr;
NvMultiDrawFn orig_nv_multi_draw_instanced = nullptr;
AgsMultiDrawFn orig_ags_multi_draw_indexed = nullptr;
AgsMultiDrawFn orig_ags_multi_draw_instanced = nullptr;

int __cdecl hook_nv_multi_draw_indexed(ID3D11DeviceContext* c, UINT count, ID3D11Buffer* buf,
                                       UINT offset, UINT stride) {
    const bool crypto_on = player_capture::crypto_is_armed();
    const bool hdr_on = hdr_tap::is_armed();
    if (!crypto_on && !hdr_on)
        return orig_nv_multi_draw_indexed(c, count, buf, offset, stride);
    const int rc = orig_nv_multi_draw_indexed(c, count, buf, offset, stride);
    if (rc == 0 && count && c && buf) {
        if (crypto_on) {
            struct Args {
                ID3D11DeviceContext* ctx;
                UINT cnt;
                ID3D11Buffer* b;
                UINT off;
                UINT st;
            } a{c, count, buf, offset, stride};
            player_capture::crypto_after_draw_indirect(
                c,
                [](void* u) noexcept {
                    const auto* p = static_cast<const Args*>(u);
                    orig_nv_multi_draw_indexed(p->ctx, p->cnt, p->b, p->off, p->st);
                },
                &a);
        }
        if (hdr_on)
            hdr_tap::observe_scene_draw(c);
    }
    return rc;
}

int __cdecl hook_nv_multi_draw_instanced(ID3D11DeviceContext* c, UINT count, ID3D11Buffer* buf,
                                         UINT offset, UINT stride) {
    const bool crypto_on = player_capture::crypto_is_armed();
    const bool hdr_on = hdr_tap::is_armed();
    if (!crypto_on && !hdr_on)
        return orig_nv_multi_draw_instanced(c, count, buf, offset, stride);
    const int rc = orig_nv_multi_draw_instanced(c, count, buf, offset, stride);
    if (rc == 0 && count && c && buf) {
        if (crypto_on) {
            struct Args {
                ID3D11DeviceContext* ctx;
                UINT cnt;
                ID3D11Buffer* b;
                UINT off;
                UINT st;
            } a{c, count, buf, offset, stride};
            player_capture::crypto_after_draw_indirect(
                c,
                [](void* u) noexcept {
                    const auto* p = static_cast<const Args*>(u);
                    orig_nv_multi_draw_instanced(p->ctx, p->cnt, p->b, p->off, p->st);
                },
                &a);
        }
        if (hdr_on)
            hdr_tap::observe_scene_draw(c);
    }
    return rc;
}

int __cdecl hook_ags_multi_draw_indexed(void* ags_ctx, ID3D11DeviceContext* c, UINT count,
                                        ID3D11Buffer* buf, UINT offset, UINT stride) {
    const bool crypto_on = player_capture::crypto_is_armed();
    const bool hdr_on = hdr_tap::is_armed();
    if (!crypto_on && !hdr_on)
        return orig_ags_multi_draw_indexed(ags_ctx, c, count, buf, offset, stride);
    const int rc = orig_ags_multi_draw_indexed(ags_ctx, c, count, buf, offset, stride);
    if (rc == 0 && count && c && buf) {
        if (crypto_on) {
            struct Args {
                void* ags;
                ID3D11DeviceContext* ctx;
                UINT cnt;
                ID3D11Buffer* b;
                UINT off;
                UINT st;
            } a{ags_ctx, c, count, buf, offset, stride};
            player_capture::crypto_after_draw_indirect(
                c,
                [](void* u) noexcept {
                    const auto* p = static_cast<const Args*>(u);
                    orig_ags_multi_draw_indexed(p->ags, p->ctx, p->cnt, p->b, p->off, p->st);
                },
                &a);
        }
        if (hdr_on)
            hdr_tap::observe_scene_draw(c);
    }
    return rc;
}

int __cdecl hook_ags_multi_draw_instanced(void* ags_ctx, ID3D11DeviceContext* c, UINT count,
                                          ID3D11Buffer* buf, UINT offset, UINT stride) {
    const bool crypto_on = player_capture::crypto_is_armed();
    const bool hdr_on = hdr_tap::is_armed();
    if (!crypto_on && !hdr_on)
        return orig_ags_multi_draw_instanced(ags_ctx, c, count, buf, offset, stride);
    const int rc = orig_ags_multi_draw_instanced(ags_ctx, c, count, buf, offset, stride);
    if (rc == 0 && count && c && buf) {
        if (crypto_on) {
            struct Args {
                void* ags;
                ID3D11DeviceContext* ctx;
                UINT cnt;
                ID3D11Buffer* b;
                UINT off;
                UINT st;
            } a{ags_ctx, c, count, buf, offset, stride};
            player_capture::crypto_after_draw_indirect(
                c,
                [](void* u) noexcept {
                    const auto* p = static_cast<const Args*>(u);
                    orig_ags_multi_draw_instanced(p->ags, p->ctx, p->cnt, p->b, p->off, p->st);
                },
                &a);
        }
        if (hdr_on)
            hdr_tap::observe_scene_draw(c);
    }
    return rc;
}

void install_vendor_multidraw_hooks_locked() noexcept {
    if (vendor_multidraw_installed)
        return;
    const auto init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
        return;
    // Best-effort hooks on already-loaded vendor extension DLLs (never LoadLibrary).
    if (HMODULE nvapi = GetModuleHandleW(L"nvapi64.dll")) {
        using QueryInterfaceFn = void*(__cdecl*)(std::uint32_t);
        if (auto qi = reinterpret_cast<QueryInterfaceFn>(
                GetProcAddress(nvapi, "nvapi_QueryInterface"))) {
            // Public NVAPI IDs: 0x59e890f9 = MultiDrawIndexedInstancedIndirect,
            // 0xd4e26bbf = MultiDrawInstancedIndirect.
            if (void* fn = qi(0x59e890f9u)) {
                if (MH_CreateHook(fn, reinterpret_cast<void*>(&hook_nv_multi_draw_indexed),
                                  reinterpret_cast<void**>(&orig_nv_multi_draw_indexed)) == MH_OK) {
                    MH_EnableHook(fn);
                }
            }
            if (void* fn = qi(0xd4e26bbfu)) {
                if (MH_CreateHook(fn, reinterpret_cast<void*>(&hook_nv_multi_draw_instanced),
                                  reinterpret_cast<void**>(&orig_nv_multi_draw_instanced)) ==
                    MH_OK) {
                    MH_EnableHook(fn);
                }
            }
        }
    }
    if (HMODULE ags = GetModuleHandleW(L"amd_ags_x64.dll")) {
        if (void* fn = reinterpret_cast<void*>(GetProcAddress(
                ags, "agsDriverExtensionsDX11_MultiDrawIndexedInstancedIndirect"))) {
            if (MH_CreateHook(fn, reinterpret_cast<void*>(&hook_ags_multi_draw_indexed),
                              reinterpret_cast<void**>(&orig_ags_multi_draw_indexed)) == MH_OK) {
                MH_EnableHook(fn);
            }
        }
        if (void* fn = reinterpret_cast<void*>(GetProcAddress(
                ags, "agsDriverExtensionsDX11_MultiDrawInstancedIndirect"))) {
            if (MH_CreateHook(fn, reinterpret_cast<void*>(&hook_ags_multi_draw_instanced),
                              reinterpret_cast<void**>(&orig_ags_multi_draw_instanced)) == MH_OK) {
                MH_EnableHook(fn);
            }
        }
    }
    vendor_multidraw_installed = true;
}
template <unsigned I>
void STDMETHODCALLTYPE clear_rt(ID3D11DeviceContext* c, ID3D11RenderTargetView* view,
                                const FLOAT color[4]) {
    using Fn =
        void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11RenderTargetView*, const FLOAT*);
    if (hdr_tap::is_armed())
        hdr_tap::observe_clear_rt(c, view);
    static const FLOAT white[4] = {1, 1, 1, 1};
    const FLOAT* use = color;
    if (gWhiteClear.load(std::memory_order_relaxed) &&
        view == gWhiteTarget.load(std::memory_order_relaxed))
        use = white;
    reinterpret_cast<Fn>(originals[I][7])(c, view, use);
}
template <unsigned I>
void STDMETHODCALLTYPE clear(ID3D11DeviceContext* c, ID3D11DepthStencilView* dsv, UINT flags,
                             FLOAT depth, UINT8 stencil) {
    using Fn =
        void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11DepthStencilView*, UINT, FLOAT, UINT8);
    reinterpret_cast<Fn>(originals[I][8])(c, dsv, flags, depth, stencil);
    if (gInExecuteCommandList == 0 && gHasActiveTracker.load(std::memory_order_acquire)) {
        if (auto tracker = std::atomic_load(&active))
            tracker->clear(c, dsv, flags);
    }
}
template <unsigned I>
void STDMETHODCALLTYPE execute(ID3D11DeviceContext* c, ID3D11CommandList* list, BOOL restore) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11CommandList*, BOOL);
    player_capture::command(c, list, 4);
    {
        ExecuteDepthGuard exec_guard;
        reinterpret_cast<Fn>(originals[I][9])(c, list, restore);
    }
    player_capture::command(c, list, 5);
    if (hdr_tap::is_armed())
        hdr_tap::observe_execute_command_list();
    if (gHasActiveTracker.load(std::memory_order_acquire)) {
        if (auto tracker = std::atomic_load(&active))
            tracker->execute(c, list);
    }
}
template <unsigned I>
HRESULT STDMETHODCALLTYPE finish(ID3D11DeviceContext* c, BOOL restore, ID3D11CommandList** list) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, BOOL, ID3D11CommandList**);
    const auto result = reinterpret_cast<Fn>(originals[I][10])(c, restore, list);
    if (SUCCEEDED(result) && list && *list)
        player_capture::command(c, *list, 3);
    if (SUCCEEDED(result) && list && *list && gHasActiveTracker.load(std::memory_order_acquire)) {
        if (auto tracker = std::atomic_load(&active))
            tracker->finish(c, *list);
    }
    return result;
}
template <unsigned I>
HRESULT STDMETHODCALLTYPE map_upload(ID3D11DeviceContext* c, ID3D11Resource* resource, UINT sub,
                                     D3D11_MAP kind, UINT flags, D3D11_MAPPED_SUBRESOURCE* result) {
    using Fn = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP,
                                           UINT, D3D11_MAPPED_SUBRESOURCE*);
    const auto hr = reinterpret_cast<Fn>(originals[I][11])(c, resource, sub, kind, flags, result);
    if (SUCCEEDED(hr) && result) {
        if (gHasActiveTracker.load(std::memory_order_relaxed) && kind != D3D11_MAP_READ)
            scene_note_buffer_upload();
        player_capture::mapped_upload(c, resource, sub, kind, result->pData);
        if (kind == D3D11_MAP_WRITE_DISCARD && sub == 0u && optical_sampler::cbv_patch_armed() &&
            resource && result->pData) {
            ID3D11Buffer* buf = nullptr;
            if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Buffer),
                                                   reinterpret_cast<void**>(&buf))) &&
                buf) {
                D3D11_BUFFER_DESC bd{};
                buf->GetDesc(&bd);
                buf->Release();
                if ((bd.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0u && bd.ByteWidth >= 464u &&
                    bd.ByteWidth <= 4u * 1024u * 1024u) {
                    result->pData = optical_sampler::on_map_discard(c, resource, sub,
                                                                    result->pData,
                                                                    bd.ByteWidth);
                }
            }
        }
    }
    return hr;
}
template <unsigned I>
void STDMETHODCALLTYPE unmap_upload(ID3D11DeviceContext* c, ID3D11Resource* resource, UINT sub) {
    using Fn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT);
    if (sub == 0u && resource)
        optical_sampler::on_unmap(c, resource, sub);
    reinterpret_cast<Fn>(originals[I][13])(c, resource, sub);
    if (gHasActiveTracker.load(std::memory_order_relaxed))
        scene_note_buffer_upload();
}
template <unsigned I>
void STDMETHODCALLTYPE update_upload(ID3D11DeviceContext* c, ID3D11Resource* resource, UINT sub,
                                     const D3D11_BOX* box, const void* source, UINT row,
                                     UINT depth) {
    if (gHasActiveTracker.load(std::memory_order_relaxed))
        scene_note_buffer_upload();
    const void* use_source = source;
    alignas(16) unsigned char scratch[16384];
    if (sub == 0u && source && resource && optical_sampler::cbv_patch_armed()) {
        ID3D11Buffer* buf = nullptr;
        if (SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Buffer),
                                               reinterpret_cast<void**>(&buf))) &&
            buf) {
            D3D11_BUFFER_DESC bd{};
            buf->GetDesc(&bd);
            buf->Release();
            if ((bd.BindFlags & D3D11_BIND_CONSTANT_BUFFER) != 0u) {
                const std::size_t upload_bytes =
                    box ? (box->right > box->left ? std::size_t(box->right - box->left) : 0u)
                        : std::size_t(bd.ByteWidth);
                if (upload_bytes >= 464u && upload_bytes <= sizeof(scratch)) {
                    use_source = optical_sampler::on_update_subresource(
                        resource, source, upload_bytes, scratch, sizeof(scratch));
                }
            }
        }
    }
    player_capture::update(c, resource, sub, box, use_source, row, depth,
                           reinterpret_cast<player_capture::UpdateOriginal>(originals[I][12]));
}
template <unsigned I> std::array<void*, 14> detours() {
    return {reinterpret_cast<void*>(&indexed<I>),
            reinterpret_cast<void*>(&draw<I>),
            reinterpret_cast<void*>(&indexed_instanced<I>),
            reinterpret_cast<void*>(&instanced<I>),
            reinterpret_cast<void*>(&automatic<I>),
            reinterpret_cast<void*>(&indirect<I, 5>),
            reinterpret_cast<void*>(&indirect<I, 6>),
            reinterpret_cast<void*>(&clear_rt<I>),
            reinterpret_cast<void*>(&clear<I>),
            reinterpret_cast<void*>(&execute<I>),
            reinterpret_cast<void*>(&finish<I>),
            reinterpret_cast<void*>(&map_upload<I>),
            reinterpret_cast<void*>(&update_upload<I>),
            reinterpret_cast<void*>(&unmap_upload<I>)};
}
}
void set_white_clear(bool enabled) noexcept {
    if (enabled) {
        if (!gWhiteClear.exchange(true, std::memory_order_acq_rel)) {
            gWhiteTarget.store(gRememberedTarget.load(std::memory_order_relaxed),
                               std::memory_order_relaxed);
            for (auto& slot : gSceneTargets) {
                slot.view.store(nullptr, std::memory_order_relaxed);
                slot.draws.store(0, std::memory_order_relaxed);
            }
        }
    } else {
        gWhiteClear.store(false, std::memory_order_relaxed);
    }
}
void set_scene_tracker(std::shared_ptr<SceneTracker> tracker) noexcept {
    const bool has = tracker != nullptr;
    std::atomic_store(&active, std::move(tracker));
    gHasActiveTracker.store(has, std::memory_order_release);
}
bool install_scene_hooks(ID3D11Device* device, ID3D11DeviceContext* immediate) noexcept {
    if (!device || !immediate || immediate->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return false;
    ID3D11Device* owner = nullptr;
    immediate->GetDevice(&owner);
    const bool owned = owner == device;
    if (owner)
        owner->Release();
    if (!owned)
        return false;
    ID3D11DeviceContext* deferred = nullptr;
    if (FAILED(device->CreateDeferredContext(0, &deferred)))
        return false;
    std::array<std::array<void*, 14>, 2> found{};
    auto** a = *reinterpret_cast<void***>(immediate);
    auto** b = *reinterpret_cast<void***>(deferred);
    for (unsigned m = 0; m < slots.size(); ++m) {
        found[0][m] = a[slots[m]];
        found[1][m] = b[slots[m]];
    }
    deferred->Release();
    try {
        std::lock_guard<std::mutex> lock(install_mutex);
        if (installed)
            return found == targets;
        const auto init = MH_Initialize();
        if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED)
            return false;
        const std::array<std::array<void*, 14>, 2> callbacks{detours<0>(), detours<1>()};
        std::vector<void*> created;
        created.reserve(28);
        const auto rollback = [&created]() {
            for (auto* target : created) {
                MH_DisableHook(target);
                MH_RemoveHook(target);
            }
        };
        for (unsigned i = 0; i < 2; ++i) {
            for (unsigned m = 0; m < slots.size(); ++m) {
                if (i && found[i][m] == found[0][m]) {
                    originals[i][m] = originals[0][m];
                    continue;
                }
                if (MH_CreateHook(found[i][m], callbacks[i][m], &originals[i][m]) != MH_OK) {
                    rollback();
                    return false;
                }
                created.push_back(found[i][m]);
            }
        }
        for (auto* target : created) {
            if (MH_EnableHook(target) != MH_OK) {
                rollback();
                return false;
            }
        }
        targets = found;
        installed = true;
        return true;
    } catch (...) {
        return false;
    }
}
void install_crypto_multidraw_hooks() noexcept {
    try {
        std::lock_guard<std::mutex> lock(install_mutex);
        install_vendor_multidraw_hooks_locked();
    } catch (...) {
    }
}
}
